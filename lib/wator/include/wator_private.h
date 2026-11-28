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

// Tile neighbours, clockwise from north: index into WatorTile.neighbour.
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
    s_threads,           // requested worker threads
    s_rebalance_every;   // generations between load-balancing barriers
};

#define WATOR_TILE_T_MIN  2   // smallest tile: 4x4 cells, one leaf
#define WATOR_TILE_T_MAX  7   // largest tile: 128x128 cells, ~155 KB
#define WATOR_TILES_MIN   64  // tiles wanted: 4 per worker at 16 workers
#define WATOR_TILE_ALIGN  64  // cache line: alignment of every tile block

/*
  TILE LAYOUT

  The world is cut into square tiles of 2^t x 2^t cells, t chosen at load
  from (s_rows, s_cols, s_threads) (see __wator_alloc):
    s_tile_rows = ceil(s_rows / 2^t), s_tile_cols = ceil(s_cols / 2^t),
    s_tiles     = s_tile_rows * s_tile_cols   (k, the real tiles).
  Only the edge tiles are padded, by less than one tile per edge; padded
  cells stay WATOR_EMPTY.

  Tiles: the tile grid is indexed by a parent quad tree (a count tree,
  padded to 2^m x 2^m tiles, 2^m >= max(s_tile_rows, s_tile_cols)) whose
  leaf (trow, tcol) is the animal count of tile (trow, tcol). Padded
  tiles cost one zero word in the parent and no cell memory: real tiles
  are stored densely, sorted by morton(trow, tcol) (the parent's leaf
  order, padded positions skipped), each at a slot 0 .. s_tiles - 1;
    slot_of[trow * s_tile_cols + tcol] = slot.
  A contiguous run of slots is then a compact 2-D region: the zones.

  Inside a tile: Z / Morton order. The tile is split into 4 quadrants,
  each into 4, down to single cells; every quad at every level is one
  contiguous run, its children in the order
    0 = (top, left), 1 = (top, right), 2 = (bottom, left), 3 = (bottom, right).
  Local cell (lrow, lcol) = (r & (2^t - 1), c & (2^t - 1)) has the local index
    l = morton(lrow, lcol)   bits of lrow at odd positions, bits of lcol at even
  the interleaving of the quad tree (quadtree_private.h), so
    - a 2x2 quad  is 4 consecutive cells  = one grid byte,
    - a 4x4 block is 16 consecutive cells, l / 16 = morton(lrow / 4, lcol / 4):
      the leaf of the tile's quad trees,
    - any subtree of a tile's trees is one contiguous range of l.

  Cell address: a cell is (tile, l) (see __wator_tile_of and
  __wator_tile_local). Each tile owns one contiguous block holding all of
  its arrays and trees (see struct wator_tile). A neighbour in the same
  tile is the fast path; one across a tile edge goes through the tile's
  neighbour[] (the world's edge is out of bounds).

  Allocation: one block, wator->mem (see __wator_alloc), aligned to
  WATOR_TILE_ALIGN:
    tile blocks   s_tiles * __wator_tile_stride(t), in slot order
    tiles         s_tiles WatorTile
    slot_of       s_tiles i32
    parent nodes  quadtree_s_nodes(s_tile_rows, s_tile_cols) u32
  A worker's zone, a run of slots, is therefore one contiguous range of
  the tile blocks: the memory the worker is attributed. Tile strides are
  cache-line multiples, so two workers never share a line. The block is
  calloc-ed: large blocks come as fresh zero pages, placed on the NUMA
  node of the thread that first writes them, so a worker that touches its
  own zone first gets it local (load only touches the tiles it writes).

  Per tile: one occupancy tree and one claims tree of depth t - 2 (leaves
  are the 4x4 blocks). Tile sizes, per world: grid 4^t / 4 bytes,
  proc_age and food_age 4^t u16 each; claims (one copy) 4^t / 2 bytes.

  Neighbour tiles: only N, E, S, W. Animals move orthogonally, so a
  cell's neighbours, its claimants and its claim targets are all in its
  own tile or in one of the 4 orthogonal tiles. This holds because a move
  is resolved entirely by the owner of the destination cell:
    - it reads the claimants (the destination's orthogonal neighbours)
      from src, picks the winner, and writes dst at the destination;
    - it also writes dst at the winner's source cell (empty, or the
      newborn of a procreating move) and at every loser's source (empty:
      the losers die), even when those sources sit in a neighbour tile.
  That second write is safe: a source cell holds a mover of the current
  species in src, so no animal of that species can claim it in the same
  sub-step, and its dst is written by nobody else. The source's owner
  then never needs the outcome, so nothing depends on a diagonal tile.
  Cells nothing touched (rocks, the other species, animals that stay) are
  copied src -> dst by their own owner.

  Ownership: each tile belongs to one worker thread (WatorTile.owner); a
  zone is a run of tiles in slot order. Every thread can read every tile,
  so the only cross-worker effects are writes into an orthogonal tile
  owned by another worker, and those must be atomic:
    - pass 1: the claim nibble (fetch_or) and the claims-tree count
      (fetch_add) of a destination in that tile;
    - pass 2: the dst grid byte of a source in that tile (the byte's other
      cells may be written by their own owner at the same time: fetch_and
      / fetch_or, or one fetch_xor), and the occupancy-tree update of that
      tile.
  The ages need no atomics: one u16 per cell, and each cell's dst has a
  single writer. Rebalancing moves no data: it only rewrites the owners
  and the zones.

  Choosing t: WATOR_TILE_T_MIN <= t <= WATOR_TILE_T_MAX (4x4 leaves at
  the bottom, a tile's arrays within L1/L2 at the top); the largest t with
  s_tiles >= WATOR_TILES_MIN, so the balancer has a few tiles per worker
  for any thread count up to 16. t depends on (s_rows, s_cols) only: the
  world is allocated at load, before the thread count is known, and every
  thread count then runs on the same layout, which keeps the speedups
  comparable. Small t means more cells on tile edges (~4 / 2^t of them).
  TODO: WATOR_TILES_MIN is to be tuned on the benchmark.
*/

// One side of the double buffer: everything a sub-step reads (src) or
// writes (dst). Sub-step s reads world[s & 1] and writes world[(s + 1) & 1].
struct wator_world {
  /*
    Grid of one tile: 4^t cells (see TILE LAYOUT), 2 bits per cell,
    4^t / 4 bytes. Local index l lives in grid byte l / 4 (one 2x2 quad)
    at bit shift 2 * (l % 4). Access through
    __wator_world_grid_get / __wator_world_grid_set.
  */
  u8
    * grid;      // WATOR_* per cell, 4 cells per byte

  /*
    Ages of one tile, one u16 per cell: indexed by the local index l.
    u16 because the GEN parameters are not bounded by the assignment.
    An age only has to tell "has reached GEN_*", so the increment
    saturates at the parameter and never wraps: load must reject a GEN_*
    parameter above UINT16_MAX (or saturate the ages there).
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

  Claims: one nibble per cell, two cells per byte: l is in byte l / 2
  (the top or bottom half of a 2x2 quad) at nibble shift 4 * (l % 2). The
  nibble holds one bit per neighbour direction that chose to move into
  the cell (and the eat bit for the fox sub-step). Written in pass 1 and
  read in pass 2 of the same sub-step, then cleared: not double-buffered.
*/
struct wator_tile {
  i32
    trow, tcol,  // tile coordinates in the tile grid
    slot,        // id: position in the parent's Morton order, index in tiles[]
    owner;       // id of the worker that owns it (rewritten by the balancer)

  WatorWorld world[2];  // double buffer of this tile, indexed by l
  u8*        claims;    // claim nibbles of this tile, byte l / 2

  QuadTree
    occupancy,    // mask tree, depth t - 2: leaf = 4x4 type mask
    claims_tree;  // count tree, depth t - 2: claimed cells per block

  // Slot of the N, E, S, W tile (WATOR_DIR_*); -1 outside the world.
  // Only orthogonal tiles are ever touched (see "Neighbour tiles").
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

  // Count tree over the tile grid (depth m): leaf = animals in the tile
  // (the root of its occupancy tree). Rebuilt from the tiles' roots after
  // the barrier, before each rebalance.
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
};

/*
  A worker thread: owns rows [row_begin, row_end) of the grid and is the
  only thread that writes there.
  TODO(tiles): the zone becomes [tile_begin, tile_end) below, and up /
  down give way to neighbours[]; row_begin / row_end, up and down stay
  until process.c and sync.c are ported.
*/
struct wator_process {
  i32
    id,
    row_begin,
    row_end;

  pthread_t thread;

  Wator* wator;  // shared by every worker

  // Sub-steps completed: 2 * gen + (0 = start, 1 = rabbits done).
  // See __wator_process_sync_wait for the window rule neighbours must respect.
  _Atomic i32 progress;

  struct wator_process
    * up,
    * down;  // neighbouring workers, NULL when none

  /*
    Zone: the tiles [tile_begin, tile_end) (slots, i.e. indices into
    wator->tiling.tiles), cut by the balancer from the prefix
    sum of animals per tile (see balance.c). A run of slots in Morton order
    is a compact 2-D region.
  */
  i32
    tile_begin,
    tile_end;

  // Workers owning a tile N, E, S or W of one of the zone's tiles,
  // recomputed with the zones (see sync.c).
  struct wator_process** neighbours;
  i32 s_neighbours;
};

/* ====================# GRID (TILES, MORTON INSIDE) #==================== */

// Spreads the low 32 bits of x to the even bit positions of a u64.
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
// even, the interleaving of the quad tree (quadtree_private.h).
static inline u64 __wator_morton(const u32 row, const u32 col) {
  return (__wator_morton_spread(row) << 1) | __wator_morton_spread(col);
}

/*
  The tile holding cell (row, col): one table load. Inside a tile,
  prefer neighbour[] to calling this per cell.
*/
static inline WatorTile* __wator_tile_of(const Wator* wator, const i32 row, const i32 col) {
  const WatorTiling* tiling = &wator->tiling;
  const i64 index = (i64)(row >> tiling->t) * tiling->s_tile_cols + (col >> tiling->t);
  return &tiling->tiles[tiling->slot_of[index]];
}

/*
  Local index l of cell (row, col) inside its tile:
  morton(row & (2^t - 1), col & (2^t - 1)). l indexes the tile's ages
  directly; the grid (byte l / 4) and the claims (byte l / 2) derive their
  byte from it; l / 16 is the leaf of the cell's 4x4 block.
*/
static inline u32 __wator_tile_local(const i32 t, const i32 row, const i32 col) {
  const u32 mask = (1u << t) - 1;
  return (u32)__wator_morton((u32)row & mask, (u32)col & mask);
}

// WATOR_* type of the cell with local index l in a tile's grid.
static inline u8 __wator_world_grid_get(const u8* grid, const u32 l) {
  return (grid[l >> 2] >> ((l & 3) * 2)) & 3;
}

/*
  Sets the type of the cell with local index l. A plain read-modify-write
  of the byte: the byte's 4 cells are one 2x2 quad inside one tile, so
  only the tile's owner may call it; a write into another worker's tile
  needs the atomic form (see "Ownership" in TILE LAYOUT).
*/
static inline void __wator_world_grid_set(u8* grid, const u32 l, const u8 type) {
  const u8 shift = (u8)((l & 3) * 2);
  grid[l >> 2] = (u8)((grid[l >> 2] & ~(3u << shift)) | ((u32)type << shift));
}

/* ====================# TILES #==================== */

// Cells of a tile: 4^t.
static inline u64 __wator_tile_cells(const i32 t) {
  return 1ull << (2 * t);
}

// Nodes of one of a tile's trees (depth t - 2): (4^(t-1) - 1) / 3.
static inline u64 __wator_tile_tree_nodes(const i32 t) {
  return ((1ull << (2 * (t - 1))) - 1) / 3;
}

// Bytes of one tile's block, padded to WATOR_TILE_ALIGN (see struct
// wator_tile). 158 400 at t = 7, about 9.7 bytes per cell.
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
  Chooses t and allocates the tiling of an s_rows x s_cols world in one zeroed block, wator->mem (see "Allocation" in TILE
  LAYOUT): the tiles in slot order, their neighbour links, the slot table
  and the parent tree. False on allocation failure or a world too large
  for the tile grid; wator is then left without buffers.
*/
bool __wator_alloc       (Wator* wator, const i32 s_rows, const i32 s_cols);
void __wator_free        (Wator* wator);

/* ====================# PROCESS #==================== */

// Runs the whole simulation: sequentially on the calling thread when
// s_threads <= 1, otherwise on s_threads pthreads. False on failure.
bool __wator_process_run             (Wator* wator, const i32 s_threads);
// Sets up s_threads workers over wator: links neighbours, assigns zones.
bool __wator_process_init_all        (WatorProcess* procs, Wator* wator, const i32 s_threads);
void __wator_process_destroy_all     (WatorProcess* procs, const i32 s_threads);
// (Re)assigns the zones: row strips for now; runs of tile slots with
// the tile layout (see balance.c).
void __wator_process_assign_zones    (WatorProcess* procs, const i32 s_rows, const i32 s_threads);

/* ====================# RULES #==================== */

/*
  One sub-step of the given species: reads src, writes dst, touching only
  the zone owned by p (reads may reach the neighbours' boundary cells).
  `gen` is the generation G used by the (G + X + Y) mod P selection rule.
*/
void __wator_process_rabbit_substep    (WatorProcess* p, const i32 gen, const WatorWorld* src, WatorWorld* dst);
void __wator_process_fox_substep       (WatorProcess* p, const i32 gen, const WatorWorld* src, WatorWorld* dst);

/* ====================# SYNC #==================== */

// Blocks until it is safe for p to run sub-step number `substep`
// (0-based; sub-step s reads world[s & 1] and writes world[(s + 1) & 1]).
void __wator_process_sync_wait               (const WatorProcess* p, const i32 substep);
// Marks `substep` sub-steps as done for p.
void __wator_process_sync_publish            (WatorProcess* p, const i32 substep);

/* ====================# BALANCE #==================== */

// Total animals in p's zone.
i64  __wator_process_count_animals   (const WatorProcess* p);
// Barrier hook: rebalance zones when the load is badly skewed.
void __wator_process_rebalance       (WatorProcess* procs, const i32 s_threads);

#endif // !__WATOR_PRIVATE_H__
