#include "wator_private.h"

#include <stdlib.h>
#include <string.h>

/* ====================# HELPERS #==================== */

// WATOR_* type of cell (row, col) in world[0].
static inline u8 __wator_cell_get(const Wator* wator, const i32 row, const i32 col) {
  const WatorTile* tile = __wator_tile_of(wator, row, col);
  return 
    __wator_world_grid_get(
      tile->world[0].grid, 
      __wator_tile_local(wator->tiling.t, row, col)
    );
}

// Sets the type of cell (row, col) in world[0] (load only: single thread).
static inline void __wator_cell_set(Wator* wator, const i32 row, const i32 col, const u8 type) {
  WatorTile* tile = __wator_tile_of(wator, row, col);
  __wator_world_grid_set(
    tile->world[0].grid,
    __wator_tile_local(wator->tiling.t, row, col),
    type
  );
}

/* ====================# PUBLIC #==================== */

/**
 * @brief Creates a world without buffers: s_rows = s_cols = 0, zeroed params.
 * @return a new world, or NULL on allocation failure.
 */
Wator* wator_create(void) {
  return (Wator*)calloc(1, sizeof(struct wator));
}

/**
 * @brief Frees the buffers (if any) and the world.
 * @return false if wator was NULL.
 */
bool wator_destroy(Wator* wator) {
  if (wator == NULL)
    return false;

  __wator_free(wator);
  free(wator);

  return true;
}

/**
 * @brief Runs params.s_gen generations on s_threads workers, clamped to
 *        the tile count so that every zone keeps at least one tile; one
 *        worker runs on the calling thread.
 * @return false on allocation or thread-creation failure.
 */
bool wator_run(Wator* wator, const i32 s_threads) {
#ifdef WATOR_SEQUENTIAL
  i32 T = 1;  // the sequential build ignores the requested thread count
  (void) s_threads;
#else
  i32 T = s_threads;
#endif
  if (T > wator->tiling.s_tiles)
    T = wator->tiling.s_tiles;
  if (T < 1)
    T = 1;

  return __wator_process_run(wator, T);
}

/**
 * @brief Prints world[0] in the input format: params, s_gen printed as 0,
 *        then the final state, N the object count, listed row-major.
 *
 * A run is 2 * s_gen sub-steps, an even count, so the final state is
 * always in world[0].
 */
void wator_print(const Wator* wator, FILE* out) {
  const WatorParams* p = &wator->params;
  const WatorTiling* tiling = &wator->tiling;

  // Objects: non-empty cells, counted straight from the tiles' grids
  // (padded cells are always empty).
  const u64 s_grid_bytes = __wator_tile_cells(tiling->t) / 4;
  i64 n_objects = 0;
  for (i32 s = 0; s < tiling->s_tiles; s++) {
    const u8* grid = tiling->tiles[s].world[0].grid;
    for (u64 b = 0; b < s_grid_bytes; b++)
      for (u32 shift = 0; shift < 8; shift += 2)
        n_objects += ((grid[b] >> shift) & 3) != WATOR_EMPTY;
  }

  fprintf(out, "%d %d %d 0 %d %d %lld\n",
          p->s_gen_proc_rabbits, p->s_gen_proc_foxes, p->s_gen_food_foxes,
          wator->s_rows, wator->s_cols, (long long) n_objects);

  static const char* const names[] = {
    [WATOR_ROCK]   = "ROCK",
    [WATOR_RABBIT] = "RABBIT",
    [WATOR_FOX]    = "FOX",
  };

  for (i32 x = 0; x < wator->s_rows; x++)
    for (i32 y = 0; y < wator->s_cols; y++) {
      const u8 type = __wator_cell_get(wator, x, y);
      if (type != WATOR_EMPTY)
        fprintf(out, "%s %d %d\n", names[type], x, y);
    }
}

/**
 * @brief Parses parameters + initial entities from in into world[0].
 *
 * First line: S_GEN_PROC_RABBITS S_GEN_PROC_FOXES S_GEN_FOOD_FOXES
 * S_GEN S_ROWS S_COLS S_OBJECTS, then one OBJECT X Y line per object,
 * OBJECT in {ROCK, RABBIT, FOX}, X the row and Y the column. The GEN_*
 * parameters must fit the u16 ages (0 .. UINT16_MAX).
 *
 * @return false on malformed input or allocation failure, freeing the
 *         buffers in that case.
 */
bool wator_load(Wator* wator, FILE* in) {
  WatorParams* p = &wator->params;
  i32 s_rows, s_cols, s_objects;

  if (fscanf(in, "%d %d %d %d %d %d %d",
             &p->s_gen_proc_rabbits, &p->s_gen_proc_foxes, &p->s_gen_food_foxes,
             &p->s_gen, &s_rows, &s_cols, &s_objects) != 7)
    return false;
  p->s_rebalance_every = WATOR_REBALANCE_EVERY;

  if (s_rows <= 0 || s_cols <= 0 || s_objects < 0 || p->s_gen < 0)
    return false;

  // Ages are u16 and saturate at the parameter (see struct wator_world).
  if (p->s_gen_proc_rabbits < 0 || p->s_gen_proc_rabbits > UINT16_MAX ||
      p->s_gen_proc_foxes   < 0 || p->s_gen_proc_foxes   > UINT16_MAX ||
      p->s_gen_food_foxes   < 0 || p->s_gen_food_foxes   > UINT16_MAX)
    return false;

  __wator_free(wator);  // a second load replaces the first world
  if (!__wator_alloc(wator, s_rows, s_cols))
    return false;

  for (i32 i = 0; i < s_objects; i++) {
    char name[16];
    i32 x, y;

    if (fscanf(in, "%15s %d %d", name, &x, &y) != 3)
      goto fail;

    if (x < 0 || x >= s_rows || y < 0 || y >= s_cols)
      goto fail;

    u8 type;
    if      (strcmp(name, "ROCK")   == 0) type = WATOR_ROCK;
    else if (strcmp(name, "RABBIT") == 0) type = WATOR_RABBIT;
    else if (strcmp(name, "FOX")    == 0) type = WATOR_FOX;
    else
      goto fail;

    if (__wator_cell_get(wator, x, y) != WATOR_EMPTY)
      goto fail;  // two objects on the same cell

    __wator_cell_set(wator, x, y, type);
    // Ages start at 0 (the block is zeroed).
  }

  __wator_count_tiles(wator);

  return true;

fail:
  __wator_free(wator);
  return false;
}

/* ====================# PRIVATE #==================== */

/*
  Largest t in [WATOR_TILE_T_MIN, WATOR_TILE_T_MAX] whose tile grid has at
  least WATOR_TILES_MIN tiles; WATOR_TILE_T_MIN for worlds too small for
  that (see "Choosing t" in TILE LAYOUT).
*/
static i32 __wator_tiling_choose_t(const i32 s_rows, const i32 s_cols) {
  for (i32 t = WATOR_TILE_T_MAX; t > WATOR_TILE_T_MIN; t--) {
    const i64
      side    = 1ll << t,
      s_tiles = ((s_rows + side - 1) / side) * ((s_cols + side - 1) / side);

    if (s_tiles >= WATOR_TILES_MIN)
      return t;
  }
  return WATOR_TILE_T_MIN;
}

/*
  Assigns slots in Z (Morton) order: visits the size x size quad of tiles
  at (trow, tcol) in the parent's child order (top-left, top-right,
  bottom-left, bottom-right), skipping quads wholly outside the tile grid,
  so only the tiles that exist get a slot, and each tile's coordinates are
  set on the way. O(s_tiles) quads visited per level.
*/
static void __wator_tiling_order(WatorTiling* tiling, const i32 trow, const i32 tcol, const i32 size, i32* next) {
  if (trow >= tiling->s_tile_rows || tcol >= tiling->s_tile_cols)
    return;

  if (size == 1) {
    const i32 slot = (*next)++;
    tiling->slot_of[(i64)trow * tiling->s_tile_cols + tcol] = slot;
    tiling->tiles[slot].trow = trow;
    tiling->tiles[slot].tcol = tcol;
    tiling->tiles[slot].slot = slot;
    return;
  }

  const i32 half = size / 2;
  __wator_tiling_order(tiling, trow,        tcol,        half, next);
  __wator_tiling_order(tiling, trow,        tcol + half, half, next);
  __wator_tiling_order(tiling, trow + half, tcol,        half, next);
  __wator_tiling_order(tiling, trow + half, tcol + half, half, next);
}

/*
  Points a tile's arrays and trees into its (zeroed) block, in the order of
  struct wator_tile: trees, ages, grids, claims.
*/
static void __wator_tile_bind(WatorTile* tile, u8* block, const i32 t) {
  const u64
    cells = __wator_tile_cells(t),
    nodes = __wator_tile_tree_nodes(t);
  const u32 s_leaves = 1u << (t - 2);  // 4x4 blocks per tile side

  u8* p = block;

  u32* occupancy_nodes   = (u32*)p;  p += nodes * sizeof(u32);
  u32* claims_tree_nodes = (u32*)p;  p += nodes * sizeof(u32);

  for (i32 w = 0; w < 2; w++) {
    tile->world[w].proc_age = (u16*)p;  p += cells * sizeof(u16);
    tile->world[w].food_age = (u16*)p;  p += cells * sizeof(u16);
  }

  for (i32 w = 0; w < 2; w++) {
    tile->world[w].grid = p;  p += cells / 4;
  }

  tile->claims = p;

  tile->occupancy   = quadtree_init(occupancy_nodes,   s_leaves, s_leaves);
  tile->claims_tree = quadtree_init(claims_tree_nodes, s_leaves, s_leaves);

  tile->mem = block;
}

/*
  Chooses t, then carves one zeroed, aligned allocation into (see
  "Allocation" in TILE LAYOUT)
    tile blocks | tiles | slot_of | parent nodes
  and links it up: slots in Morton order, each tile bound to its block,
  its N, E, S, W neighbours resolved, the parent tree over the tile grid.
  Every tile starts owned by worker 0; process init assigns the zones.
*/
bool __wator_alloc(Wator* wator, const i32 s_rows, const i32 s_cols) {
  const i32 t = __wator_tiling_choose_t(s_rows, s_cols);

  const i64
    side        = 1ll << t,
    s_tile_rows = (s_rows + side - 1) / side,
    s_tile_cols = (s_cols + side - 1) / side,
    s_tiles     = s_tile_rows * s_tile_cols;
  if (s_tiles > INT32_MAX)
    return false;

  const u64 s_parent_nodes = quadtree_s_nodes((u32)s_tile_rows, (u32)s_tile_cols);
  if (s_parent_nodes == 0)
    return false;

  // Offsets inside the aligned block; each region keeps its alignment:
  // strides are WATOR_TILE_ALIGN multiples, sizeof(WatorTile) a multiple
  // of 8, slot_of a multiple of 4.
  const u64
    blocks_offset = 0,
    tiles_offset  = blocks_offset + (u64)s_tiles * __wator_tile_stride(t),
    slots_offset  = tiles_offset  + (u64)s_tiles * sizeof(WatorTile),
    parent_offset = slots_offset  + (u64)s_tiles * sizeof(i32),
    s_mem         = parent_offset + s_parent_nodes * sizeof(u32);

  void* mem = calloc(1, s_mem + WATOR_TILE_ALIGN - 1);
  if (mem == NULL)
    return false;

  u8* const base = (u8*)(((uintptr_t)mem + WATOR_TILE_ALIGN - 1) & ~(uintptr_t)(WATOR_TILE_ALIGN - 1));

  WatorTiling* tiling = &wator->tiling;
  *tiling = (WatorTiling){
    .t           = t,
    .s_tile_rows = (i32)s_tile_rows,
    .s_tile_cols = (i32)s_tile_cols,
    .s_tiles     = (i32)s_tiles,
    .tiles       = (WatorTile*)&base[tiles_offset],
    .slot_of     = (i32*)&base[slots_offset],
    .blocks      = &base[blocks_offset],
    .parent      = quadtree_init((u32*)&base[parent_offset], (u32)s_tile_rows, (u32)s_tile_cols),
  };

  wator->mem    = mem;
  wator->s_rows = s_rows;
  wator->s_cols = s_cols;

  i32 next = 0;
  __wator_tiling_order(tiling, 0, 0, 1 << tiling->parent.depth, &next);

  for (i32 s = 0; s < tiling->s_tiles; s++) {
    WatorTile* tile = &tiling->tiles[s];
    const i32 trow = tile->trow, tcol = tile->tcol;

    __wator_tile_bind(tile, &tiling->blocks[(u64)s * __wator_tile_stride(t)], t);

    tile->owner = 0;
    tile->neighbour[WATOR_DIR_N] = trow > 0
      ? tiling->slot_of[(i64)(trow - 1) * s_tile_cols + tcol] : -1;
    tile->neighbour[WATOR_DIR_E] = tcol < s_tile_cols - 1
      ? tiling->slot_of[(i64)trow * s_tile_cols + tcol + 1] : -1;
    tile->neighbour[WATOR_DIR_S] = trow < s_tile_rows - 1
      ? tiling->slot_of[(i64)(trow + 1) * s_tile_cols + tcol] : -1;
    tile->neighbour[WATOR_DIR_W] = tcol > 0
      ? tiling->slot_of[(i64)trow * s_tile_cols + tcol - 1] : -1;
  }

  return true;
}

void __wator_count_tiles(Wator* wator) {
  const WatorTiling* tiling = &wator->tiling;
  const u32 s_blocks = (u32)(__wator_tile_cells(tiling->t) >> 4);  // 16 cells each

  for (i32 s = 0; s < tiling->s_tiles; s++) {
    WatorTile* tile = &tiling->tiles[s];
    quadtree_clear(&tile->occupancy);

    for (u32 b = 0; b < s_blocks; b++) {
      i32 n_animals = 0;
      for (u32 l = b << 4; l < (b + 1) << 4; l++)
        n_animals += __wator_world_grid_get(tile->world[0].grid, l) >= WATOR_RABBIT;  // rabbit or fox

      // Block b = morton(brow, bcol): odd bits are the row, even the column.
      u32 brow = 0, bcol = 0;
      for (u32 bit = 0; bit < 16; bit++) {
        brow |= ((b >> (2 * bit + 1)) & 1u) << bit;
        bcol |= ((b >> (2 * bit))     & 1u) << bit;
      }
      if (n_animals > 0)
        quadtree_add(&tile->occupancy, brow, bcol, n_animals);
    }
  }
}

// Frees the single block and clears the tiling, so a second call (load's
// fail path, then wator_destroy) is harmless.
void __wator_free(Wator* wator) {
  wator->tiling = (WatorTiling){ 0 };

  free(wator->mem);
  wator->mem = NULL;
}
