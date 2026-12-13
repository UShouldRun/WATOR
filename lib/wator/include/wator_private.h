/**
 * @file wator_private.h
 * @brief Wa-Tor internals: concrete structs and private prototypes
 *
 * Includes the public API, then defines the data layouts (params, world,
 * wator, process) and declares every internal function. Not part of the
 * public interface: only translation units of the library and its tests
 * include this header.
 */
#ifndef __WATOR_PRIVATE_H__
#define __WATOR_PRIVATE_H__

#include "wator.h"
#include "quadtree.h"

#include <pthread.h>
#include <stdatomic.h>

/* ====================# DATA LAYOUT #==================== */

// One grid cell type: 0..3, 2 bits. The grid packs 4 cells per byte: one
// 2x2 quad per byte, so a 4x4 block is 4 bytes (one byte per quad).
enum wator_type {
  WATOR_EMPTY  = 0,
  WATOR_ROCK   = 1,
  WATOR_RABBIT = 2,
  WATOR_FOX    = 3,
};

typedef enum   wator_type    WatorType;

// Directions, clockwise from north: index into WatorTile.neighbour, and
// the bit of a claimant in a claim nibble.
enum wator_dir {
  WATOR_DIR_N = 0,
  WATOR_DIR_E = 1,
  WATOR_DIR_S = 2,
  WATOR_DIR_W = 3,
};

typedef struct wator_params  WatorParams;
typedef struct wator_world   WatorWorld;
typedef struct wator_tile    WatorTile;
typedef struct wator_tiling  WatorTiling;
typedef struct wator_process WatorProcess;

struct wator_params {
  i32
    s_gen_proc_rabbits,  // generations until a rabbit can procreate
    s_gen_proc_foxes,    // generations until a fox can procreate
    s_gen_food_foxes,    // generations before a fox starves
    s_gen,               // generations to simulate
    s_rebalance_every;   // generations between zone cuts; 0 = static zones
};

// Default s_rebalance_every (make REBALANCE=N; 0 keeps the zones static).
// 10 measured best of 1, 5, 10, 100 and 1000 (see the report).
#ifndef WATOR_REBALANCE_EVERY
#define WATOR_REBALANCE_EVERY 10
#endif

#define WATOR_TILE_T_MIN  2   // smallest tile: 4x4 cells, one leaf
#define WATOR_TILE_T_MAX  7   // largest tile: 128x128 cells, ~155 KB
#define WATOR_TILES_MIN   64  // tiles wanted: 4 per worker at 16 workers
#define WATOR_TILE_ALIGN  64  // cache line: alignment of every tile block

/*
  TILE LAYOUT

  The world is cut into square tiles of 2^t x 2^t cells, t chosen at load
  from (s_rows, s_cols) (see "Choosing t"):
    s_tile_rows = ceil(s_rows / 2^t), s_tile_cols = ceil(s_cols / 2^t),
    s_tiles     = s_tile_rows * s_tile_cols   (k, the real tiles).
  Only the edge tiles are padded, by less than one tile per edge; padded
  cells stay WATOR_EMPTY and are never read as neighbours (the world's
  edge is checked on global coordinates).

  Tiles: real tiles are stored densely, sorted by morton(trow, tcol) (the
  leaf order of the parent tree, padded positions skipped), each at a slot
  0 .. s_tiles - 1;
    slot_of[trow * s_tile_cols + tcol] = slot.
  A contiguous run of slots is then a compact 2-D region: the zones.

  Inside a tile: Z / Morton order. The tile is split into 4 quadrants,
  each into 4, down to single cells; every quad at every level is one
  contiguous run, its children in the order
    0 = (top, left), 1 = (top, right), 2 = (bottom, left), 3 = (bottom, right).
  Local cell (lrow, lcol) = (r & (2^t - 1), c & (2^t - 1)) has the local index
    l = morton(lrow, lcol)   bits of lrow at odd positions, bits of lcol at even
  the interleaving of the quad tree (quadtree.h), so
    - a 2x2 quad  is 4 consecutive cells  = one grid byte,
    - a 4x4 block is 16 consecutive cells, l >> 4 = morton(lrow >> 2, lcol >> 2):
      the leaf of the tile's quad trees, and l & 15 the cell in the block,
    - any subtree of a tile's trees is one contiguous range of l.

  Cell address: a cell is (tile, l) (see __wator_tile_of and
  __wator_tile_local). Each tile owns one contiguous block holding all of
  its arrays and trees (see struct wator_tile). A neighbour in the same
  tile is the fast path; one across a tile edge goes through the tile's
  neighbour[].

  Allocation: one block, wator->mem (see __wator_alloc), aligned to
  WATOR_TILE_ALIGN:
    tile blocks   s_tiles * __wator_tile_stride(t), in slot order
    tiles         s_tiles WatorTile
    slot_of       s_tiles i32
    parent nodes  quadtree_s_nodes(s_tile_rows, s_tile_cols) u32
  A worker's zone, a run of slots, is therefore one contiguous range of
  the tile blocks. Tile strides are cache-line multiples, so two workers
  never share a line of cell data. The block is calloc-ed: large blocks
  come as fresh zero pages, placed on the NUMA node of the thread that
  first writes them.

  Per tile: one occupancy tree and one claims tree of depth t - 2 (leaves
  are the 4x4 blocks). Tile sizes, per world: grid 4^t / 4 bytes,
  proc_age and food_age 4^t u16 each; claims (one copy) 4^t / 2 bytes.

  Who writes what in a sub-step (only N, E, S, W neighbours ever meet:
  animals move orthogonally):
    - pass 1, the owner of an animal's cell: picks its direction, writes
      the cell's own dst (stays, dies, leaves empty or a newborn: none of
      it depends on the other movers) and sets the animal's bit in the
      claim nibble of its destination, possibly in another worker's tile;
    - pass 2, the owner of a claimed cell: reads the claimants from src,
      picks the winner and writes the cell's dst. The losers are gone:
      their sources were emptied in pass 1.
  So every dst cell has one writer, its owner, and the grid and ages need
  no atomics. The only cross-worker writes are in pass 1: the claim nibble
  (fetch_or) and the claims-tree count (fetch_add) of a destination across
  a zone edge.

  Choosing t: WATOR_TILE_T_MIN <= t <= WATOR_TILE_T_MAX (4x4 leaves at
  the bottom, a tile's arrays within L1/L2 at the top); the largest t with
  s_tiles >= WATOR_TILES_MIN, so there are a few tiles per worker for any
  thread count up to 16. t depends on (s_rows, s_cols) only: the world is
  allocated at load, before the thread count is known, and every thread
  count then runs on the same layout, which keeps the speedups comparable.
  Small t means more cells on tile edges (~4 / 2^t of them).
*/

// One side of the double buffer: everything a sub-step reads (src) or
// writes (dst). Sub-step s reads world[s & 1] and writes world[(s + 1) & 1].
struct wator_world {
  /*
    Grid of one tile: 4^t cells (see TILE LAYOUT), 2 bits per cell,
    4^t / 4 bytes. Local index l lives in grid byte l >> 2 (one 2x2 quad)
    at bit shift 2 * (l & 3). Access through
    __wator_world_grid_get / __wator_world_grid_set.
  */
  u8
    * grid;      // WATOR_* per cell, 4 cells per byte

  /*
    Ages of one tile, one u16 per cell: indexed by the local index l.
    Meaningful only where the grid holds an animal. u16 because the GEN
    parameters are not bounded by the assignment: load rejects one above
    UINT16_MAX, and proc_age saturates at its parameter, so it never wraps.
  */
  u16
    * proc_age,  // breeding age of the animal in the cell
    * food_age;  // starvation age of the animal in the cell
};

/*
  One 2^t x 2^t tile (see TILE LAYOUT): everything a sub-step touches for
  it, in one contiguous block `mem` of __wator_tile_stride(t) bytes, laid
  out widest element first, so every array is aligned:
    occupancy nodes     4 * (4^(t-1) - 1) / 3   (u32)
    claims_tree nodes   4 * (4^(t-1) - 1) / 3   (u32)
    world[0].proc_age   2 * 4^t                 (u16)
    world[0].food_age   2 * 4^t
    world[1].proc_age   2 * 4^t
    world[1].food_age   2 * 4^t
    world[0].grid       4^t / 4                 (u8)
    world[1].grid       4^t / 4
    claims              4^t / 2
    padding to WATOR_TILE_ALIGN
  Cells are addressed by the local index l = morton(lrow, lcol) inside
  world[*] and claims.

  Claims: one nibble per cell, two cells per byte: l is in byte l >> 1
  (the top or bottom half of a 2x2 quad) at nibble shift 4 * (l & 1). Bit
  d of the nibble is set when the neighbour in direction d (WATOR_DIR_*)
  moves into the cell. Written in pass 1 and read in pass 2 of the same
  sub-step, then cleared by the owner: not double-buffered.
*/
struct wator_tile {
  i32
    trow, tcol,  // tile coordinates in the tile grid
    slot,        // id: position in the parent's Morton order, index in tiles[]
    owner;       // id of the worker that owns it

  WatorWorld world[2];  // double buffer of this tile, indexed by l
  u8*        claims;    // claim nibbles of this tile, byte l >> 1

  QuadTree
    occupancy,    // count tree, depth t - 2: animals per 4x4 block, of the
                  // last completed sub-step (the block's type mask is its
                  // 4 grid bytes)
    claims_tree;  // count tree, depth t - 2: claimed cells per block

  // Slot of the N, E, S, W tile (WATOR_DIR_*); -1 outside the world.
  i32 neighbour[4];

  void* mem;  // the tile's block; every pointer above points into it
};

/*
  The tile grid of the whole world (see TILE LAYOUT): the tiles, the slot
  table and the parent tree. Everything but the tile blocks is a few words
  per tile. Every pointer points into wator->mem.
*/
struct wator_tiling {
  i32
    t,            // tile side 2^t, WATOR_TILE_T_MIN <= t <= WATOR_TILE_T_MAX
    s_tile_rows,  // ceil(s_rows / 2^t)
    s_tile_cols,  // ceil(s_cols / 2^t)
    s_tiles;      // real tiles: s_tile_rows * s_tile_cols

  WatorTile* tiles;    // s_tiles tiles, in slot order
  i32*       slot_of;  // s_tiles entries: [trow * s_tile_cols + tcol] -> slot
  u8*        blocks;   // the tile blocks, s_tiles * __wator_tile_stride(t)

  // Quad tree over the tile grid (depth m): its leaf order is the slot
  // order. Only its shape is used (to order the slots); the balancer sums
  // the tiles' occupancy roots in slot order directly, so it stays 0.
  QuadTree parent;
};

// struct wator is opaque in wator.h; this is its concrete layout.
struct wator {
  i32
    s_rows,  // grid rows    (R of the input)
    s_cols;  // grid columns (C of the input)

  WatorParams params;

  // The world: tiles, each with its double buffer, claims and trees (see
  // TILE LAYOUT and struct wator_tiling).
  WatorTiling tiling;

  // The single allocation behind tiling (raw pointer from calloc, before
  // the WATOR_TILE_ALIGN alignment); free this.
  void* mem;

  // Set by a successful wator_run: wator_write then writes N_GEN = 0 (no
  // generations left, as the format wants), and a world written without
  // a run (ecosystem -c, a conversion) keeps its N_GEN.
  bool run;
};

/*
  A worker thread: owns the tiles [tile_begin, tile_end) (slots, a compact
  2-D region in Morton order) and is the only thread that writes their
  grids, ages and occupancy trees.
*/
struct wator_process {
  i32
    id,
    tile_begin,
    tile_end;

  pthread_t thread;

  Wator* wator;  // shared by every worker

  // Passes completed: 2 per sub-step (choose, solve), so sub-step s is
  // done at 2s + 2. See __wator_process_sync_wait for the window rule.
  _Atomic i32 progress;

  // Workers owning a tile N, E, S or W of one of the zone's tiles: the
  // only ones whose cells this worker reads or whose claims it writes.
  struct wator_process** neighbours;
  i32 s_neighbours;

  // Every worker (the array this one is in), for the rebalance.
  struct wator_process* procs;
  i32 s_threads;

  // procs[0] only: passes completed when the current zones were cut. The
  // other workers wait for it at a rebalance (see wator_balance.c).
  _Atomic i32 zones_at;

#ifdef WATOR_STATS  // make STATS=1: per-worker timings, printed after the run
  f64 stat_work_ms,    // computing passes
      stat_wait_ms;    // blocked in __wator_process_sync_wait
  i32 stat_first_gen;  // first generation the zone held an animal, -1 never
#endif
};

/* ====================# GRID (TILES, MORTON INSIDE) #==================== */

// Spreads the low 32 bits of x to the even bit positions of a u64: each
// step moves the upper half of every group up by half the group width.
static inline u64 __wator_morton_spread(const u32 x) {
  u64 v = x;
  v = (v | (v << 16)) & 0x0000FFFF0000FFFFull;
  v = (v | (v <<  8)) & 0x00FF00FF00FF00FFull;
  v = (v | (v <<  4)) & 0x0F0F0F0F0F0F0F0Full;
  v = (v | (v <<  2)) & 0x3333333333333333ull;
  v = (v | (v <<  1)) & 0x5555555555555555ull;
  return v;
}

// Morton code of (row, col): bits of row at odd positions, bits of col at
// even, the interleaving of the quad tree (quadtree.h).
static inline u64 __wator_morton(const u32 row, const u32 col) {
  return (__wator_morton_spread(row) << 1) | __wator_morton_spread(col);
}

/*
  The tile holding cell (row, col): row >> t, col >> t are its tile
  coordinates, then one table load. Inside a tile, prefer neighbour[] to
  calling this per cell.
*/
static inline WatorTile* __wator_tile_of(const Wator* wator, const i32 row, const i32 col) {
  const WatorTiling* tiling = &wator->tiling;
  const i64 index = (i64)(row >> tiling->t) * tiling->s_tile_cols + (col >> tiling->t);
  return &tiling->tiles[tiling->slot_of[index]];
}

/*
  Local index l of cell (row, col) inside its tile:
  morton(row & (2^t - 1), col & (2^t - 1)), the mask keeping the low t
  bits. l indexes the tile's ages directly; the grid (byte l >> 2) and the
  claims (byte l >> 1) derive their byte from it; l >> 4 is the leaf of
  the cell's 4x4 block.
*/
static inline u32 __wator_tile_local(const i32 t, const i32 row, const i32 col) {
  const u32 mask = (1u << t) - 1;
  return (u32)__wator_morton((u32)row & mask, (u32)col & mask);
}

// WATOR_* type of the cell with local index l: byte l >> 2, 2 bits at
// shift 2 * (l & 3).
static inline u8 __wator_world_grid_get(const u8* grid, const u32 l) {
  return (grid[l >> 2] >> ((l & 3) * 2)) & 3;
}

/*
  Sets the type of the cell with local index l: clears its 2 bits in the
  byte, then ors the type in. A plain read-modify-write: only the tile's
  owner writes its grid (see "Who writes what" in TILE LAYOUT).
*/
static inline void __wator_world_grid_set(u8* grid, const u32 l, const u8 type) {
  const u8 shift = (u8)((l & 3) * 2);
  grid[l >> 2] = (u8)((grid[l >> 2] & ~(3u << shift)) | ((u32)type << shift));
}

/* ====================# TILES #==================== */

// Cells of a tile: 4^t = 1 << 2t.
static inline u64 __wator_tile_cells(const i32 t) {
  return 1ull << (2 * t);
}

// Nodes of one of a tile's trees (depth t - 2): (4^(t-1) - 1) / 3.
static inline u64 __wator_tile_tree_nodes(const i32 t) {
  return ((1ull << (2 * (t - 1))) - 1) / 3;
}

// Bytes of one tile's block, rounded up to a WATOR_TILE_ALIGN multiple
// (see struct wator_tile). 158 400 at t = 7, about 9.7 bytes per cell.
static inline u64 __wator_tile_stride(const i32 t) {
  const u64
    cells = __wator_tile_cells(t),
    bytes =
        2 * __wator_tile_tree_nodes(t) * sizeof(u32)  /* occupancy + claims_tree */
      + 2 * 2 * cells * sizeof(u16)                   /* proc_age + food_age x 2 */
      + 2 * (cells / 4)                               /* grid x 2                */
      + cells / 2;                                    /* claims                  */
  return (bytes + WATOR_TILE_ALIGN - 1) / WATOR_TILE_ALIGN * WATOR_TILE_ALIGN;
}

/* ====================# WORLD #==================== */

/*
  Chooses t and allocates the tiling of an s_rows x s_cols world in one
  zeroed block, wator->mem (see "Allocation" in TILE LAYOUT): the tiles in
  slot order, their neighbour links, the slot table and the parent tree.
  False on allocation failure or a world too large for the tile grid;
  wator is then left without buffers.
*/
bool __wator_alloc       (Wator* wator, const i32 s_rows, const i32 s_cols);
void __wator_free        (Wator* wator);
// Rebuilds every tile's occupancy tree from world[0] (load, and tests
// that edit the grid directly).
void __wator_count_tiles (Wator* wator);
// The same for the tiles in slots [slot_begin, slot_end) only (parallel load).
void __wator_count_tiles_range (Wator* wator, const i32 slot_begin, const i32 slot_end);

/* ====================# PROCESS #==================== */

// Runs the whole simulation: on the calling thread when s_threads == 1,
// otherwise on s_threads pthreads. False on failure.
bool __wator_process_run             (Wator* wator, const i32 s_threads);
// Sets up s_threads workers over wator: zones, owners, neighbour lists.
bool __wator_process_init_all        (WatorProcess* procs, Wator* wator, const i32 s_threads);
void __wator_process_destroy_all     (WatorProcess* procs, const i32 s_threads);
// Rebuilds every worker's neighbour list from the tiles' owners.
void __wator_process_link_all        (WatorProcess* procs, Wator* wator, const i32 s_threads);

/* ====================# RULES #==================== */

/*
  The two passes of sub-step `substep` (even: rabbits, odd: foxes, of
  generation substep >> 1) over p's tiles; src = world[substep & 1],
  dst = world[(substep + 1) & 1].
    choose: copies the tile's grid to dst, moves or keeps every animal of
            the species and claims the destinations; carries the other
            species' ages.
    solve:  resolves every claimed cell of p's tiles, then clears the claims.
  solve must not start before every neighbour finished choose.
*/
void __wator_process_choose          (WatorProcess* p, const i32 substep);
void __wator_process_solve           (WatorProcess* p, const i32 substep);

/* ====================# SYNC #==================== */

// Blocks until every neighbour of p has completed `passes` passes.
void __wator_process_sync_wait       (const WatorProcess* p, const i32 passes);
// Marks `passes` passes as done for p.
void __wator_process_sync_publish    (WatorProcess* p, const i32 passes);

/* ====================# BALANCE #==================== */

// Total animals in p's zone: the roots of its tiles' occupancy trees.
i64  __wator_process_count_animals   (const WatorProcess* p);
/*
  Cuts the slots into s_threads runs and sets every tile's owner: of equal
  length when static (params.s_rebalance_every == 0), otherwise of about
  equal weight, a tile weighing its animals + 1. Every run keeps a tile.
*/
void __wator_process_assign_zones    (WatorProcess* procs, Wator* wator, const i32 s_threads);
/*
  Called by every worker after `passes` passes: once all of them are
  there, worker 0 recuts the zones by weight and relinks the neighbours,
  then every worker goes on with its new zone.
*/
void __wator_process_rebalance       (WatorProcess* p, const i32 passes);

#endif // !__WATOR_PRIVATE_H__
