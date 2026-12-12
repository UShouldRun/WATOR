#include "wator_private.h"

#include <string.h>

/* ====================# PRIVATE #==================== */

// Steps, clockwise from north (WATOR_DIR_*).
static const i32 drow[4] = { -1, 0, 1,  0 };
static const i32 dcol[4] = {  0, 1, 0, -1 };

enum {
  DIR_STAY = -1,
  DIR_DIE  = -2,
};

// Bits of a local index (TILE LAYOUT): the column at the even positions,
// the row at the odd ones.
#define MORTON_COL 0x55555555u
#define MORTON_ROW 0xAAAAAAAAu

// What a sub-step needs at every cell.
typedef struct {
  Wator* wator;
  i32
    src, dst,  // world[] sides: substep & 1, (substep + 1) & 1
    gen,       // generation G of the (G + X + Y) mod P rule
    PG;        // GEN_PROC of the species
  u8 species;  // WATOR_RABBIT or WATOR_FOX
} Step;

// A cell: its tile and local index, plus the coordinates the rules need.
typedef struct {
  WatorTile* tile;
  u32 l;
  i32
    lrow, lcol,  // inside the tile
    row,  col;   // in the world
} Pos;

// Atomic in the threaded build: a claim byte may be shared with a
// neighbour's tile edge. The sequential build has one thread.
static inline u8 __rules_fetch_or(u8* byte, const u8 bits) {
#ifdef WATOR_SEQUENTIAL
  const u8 old = *byte;
  *byte = (u8)(old | bits);
  return old;
#else
  return __atomic_fetch_or(byte, bits, __ATOMIC_RELAXED);
#endif
}

static Step __rules_step_of(WatorProcess* p, const i32 substep) {
  const WatorParams* params = &p->wator->params;
  const u8 species = (substep & 1) == 0 ? WATOR_RABBIT : WATOR_FOX;

  return (Step){
    .wator   = p->wator,
    .src     = substep & 1,
    .dst     = (substep + 1) & 1,
    .gen     = substep >> 1,
    .PG      = species == WATOR_RABBIT ? params->s_gen_proc_rabbits : params->s_gen_proc_foxes,
    .species = species,
  };
}

/*
  Local index of the neighbour in direction dir, in the same tile (the
  caller checks the tile edge). To step one coordinate in place, set the
  other coordinate's bits to 1 (for +1) or 0 (for -1) so the carry or
  borrow runs through them, add or subtract 1, keep this coordinate's bits
  and put the other coordinate back.
*/
static inline u32 __rules_local_step(const u32 l, const i32 dir) {
  switch (dir) {
    case WATOR_DIR_N: return (((l & MORTON_ROW) - 1) & MORTON_ROW) | (l & MORTON_COL);
    case WATOR_DIR_E: return (((l | MORTON_ROW) + 1) & MORTON_COL) | (l & MORTON_ROW);
    case WATOR_DIR_S: return (((l | MORTON_COL) + 1) & MORTON_ROW) | (l & MORTON_COL);
    default:          return (((l & MORTON_COL) - 1) & MORTON_COL) | (l & MORTON_ROW);
  }
}

/*
  The neighbour of p in direction dir; false outside the world. Bounds
  are compared as u32, so a negative coordinate fails the same `<` test.
*/
static inline bool __rules_neighbour(const Wator* wator, const Pos* p, const i32 dir, Pos* q) {
  const i32 t = wator->tiling.t, side = 1 << t;

  q->row = p->row + drow[dir];
  q->col = p->col + dcol[dir];
  if ((u32)q->row >= (u32)wator->s_rows || (u32)q->col >= (u32)wator->s_cols)
    return false;

  q->lrow = p->lrow + drow[dir];
  q->lcol = p->lcol + dcol[dir];
  if ((u32)q->lrow < (u32)side && (u32)q->lcol < (u32)side) {
    q->tile = p->tile;
    q->l    = __rules_local_step(p->l, dir);
    return true;
  }

  // Across a tile edge: wrap the local coordinate (keep its low t bits).
  q->tile  = &wator->tiling.tiles[p->tile->neighbour[dir]];
  q->lrow &= side - 1;
  q->lcol &= side - 1;
  q->l     = __wator_tile_local(t, q->lrow, q->lcol);
  return true;
}

/*
  Position of cell i (0..15) of the 4x4 block b = (brow, bcol) of a tile.
  i is a 4-bit Morton code: bits 1 and 3 are the row, bits 0 and 2 the
  column.
*/
static inline Pos __rules_block_cell(
  const Step* s,    WatorTile* tile,
  const u32   brow, const u32  bcol,
  const u32   b,    const u32  i
) {
  const i32 t = s->wator->tiling.t;
  const i32
    lrow = (i32)((brow << 2) | ((i >> 1) & 1) | ((i >> 2) & 2)),
    lcol = (i32)((bcol << 2) | (i & 1)        | ((i >> 1) & 2));

  return (Pos){
    .tile = tile,
    .l    = (b << 4) | i,
    .lrow = lrow,
    .lcol = lcol,
    .row  = (tile->trow << t) | lrow,
    .col  = (tile->tcol << t) | lcol,
  };
}

/*
  Where does the animal at p go? Returns 0..3 (WATOR_DIR_*), with *to set
  to the destination, DIR_STAY when it has nowhere to go, or DIR_DIE for a
  fox that starves.
    rabbit: moves to an empty neighbour
    fox:    moves to a rabbit neighbour if any; else starves if too hungry;
            else moves to an empty neighbour
*/
static i32 __rules_animal_dir(const Step* s, const Pos* p, Pos* to) {
  Pos nb[4];
  i32 rabbit[4], empty[4], n_rabbit = 0, n_empty = 0;

  for (i32 dir = 0; dir < 4; dir++) {
    if (!__rules_neighbour(s->wator, p, dir, &nb[dir]))
      continue;

    const u8 type = __wator_world_grid_get(nb[dir].tile->world[s->src].grid, nb[dir].l);
    if (type == WATOR_EMPTY)
      empty[n_empty++] = dir;
    else if (type == WATOR_RABBIT && s->species == WATOR_FOX)
      rabbit[n_rabbit++] = dir;
  }

  const i32* pool = empty;
  i32 P = n_empty;
  if (s->species == WATOR_FOX) {
    if (n_rabbit > 0) {
      pool = rabbit;
      P = n_rabbit;

    } else if (p->tile->world[s->src].food_age[p->l] >= s->wator->params.s_gen_food_foxes - 1) {
      // starves after not finding a rabbit, before trying to move
      return DIR_DIE;
    }
  }

  if (P == 0)
    return DIR_STAY;

  const i32 dir = pool[(s->gen + p->row + p->col) % P];
  *to = nb[dir];
  return dir;
}

/*
  Claims cell `to` for the animal arriving from direction `from`: sets bit
  `from` of the cell's nibble (byte l >> 1, shift 4 * (l & 1)). The first
  claim of a cell (the nibble was 0) also counts it in its block's leaf of
  the claims tree, so pass 2 finds it.
*/
static inline void __rules_claim(const Pos* to, const i32 from) {
  const u32 shift = (to->l & 1) * 4;
  const u8  old   = __rules_fetch_or(&to->tile->claims[to->l >> 1], (u8)(1u << (from + shift)));

  if (((old >> shift) & 0xF) == 0)
    quadtree_add(&to->tile->claims_tree, (u32)to->lrow >> 2, (u32)to->lcol >> 2, 1);
}

/*
  Pass 1 on block b = (brow, bcol) of one of p's tiles: every animal of
  the species picks its direction and writes its own cell's dst; every
  other animal keeps its ages (the grid was copied whole).
*/
static void __rules_choose_block(
  const Step* s,    WatorTile* tile,
  const u32   brow, const u32  bcol,
  const u32   b
) {
  const WatorWorld* src = &tile->world[s->src];
  WatorWorld*       dst = &tile->world[s->dst];

  for (u32 i = 0; i < 16; i++) {
    const u32 l    = (b << 4) | i;
    const u8  type = __wator_world_grid_get(src->grid, l);

    if (type != WATOR_RABBIT && type != WATOR_FOX)
      continue;

    const u16 proc = src->proc_age[l], food = src->food_age[l];
    if (type != s->species) {
      dst->proc_age[l] = proc;
      dst->food_age[l] = food;
      continue;
    }

    const Pos p = __rules_block_cell(s, tile, brow, bcol, b, i);
    Pos to;
    const i32 dir = __rules_animal_dir(s, &p, &to);

    if (dir == DIR_DIE) {
      __wator_world_grid_set(dst->grid, l, WATOR_EMPTY);
      quadtree_add(&tile->occupancy, brow, bcol, -1);
      continue;
    }

    // Stuck: stays and keeps ageing (a stuck fox gets hungrier). proc_age
    // saturates at GEN_PROC: past it, only ">= GEN_PROC" matters.
    if (dir == DIR_STAY) {
      dst->proc_age[l] = proc < s->PG ? proc + 1 : proc;
      dst->food_age[l] = s->species == WATOR_FOX ? food + 1 : 0;
      continue;
    }

    // Moves: procreating leaves a newborn behind, otherwise the cell is
    // left empty. Neither depends on who wins the destination: a loser
    // just disappears.
    if (proc >= s->PG) {
      dst->proc_age[l] = 0;
      dst->food_age[l] = 0;
    } else {
      __wator_world_grid_set(dst->grid, l, WATOR_EMPTY);
      quadtree_add(&tile->occupancy, brow, bcol, -1);
    }

    // Seen from the destination, the mover comes from the opposite side.
    __rules_claim(&to, (dir + 2) & 3);
  }
}

/*
  Pass 2 on block b = (brow, bcol): every claimed cell takes the winner of
  its claimants, the oldest procreation age after the move, ties to the
  least hungry fox. Then the block's claims are cleared.
*/
static void __rules_solve_block(
  const Step* s,    WatorTile* tile,
  const u32   brow, const u32  bcol,
  const u32   b
) {
  u8* claims = &tile->claims[b << 3];  // 16 nibbles = 8 bytes per block
  WatorWorld* dst = &tile->world[s->dst];

  for (u32 i = 0; i < 16; i++) {
    const u32 nibble = (claims[i >> 1] >> ((i & 1) * 4)) & 0xF;
    if (nibble == 0)
      continue;

    const Pos p   = __rules_block_cell(s, tile, brow, bcol, b, i);
    const u8  cur = __wator_world_grid_get(tile->world[s->src].grid, p.l);
    i32 best_age = -1, best_food = 0;

    for (i32 dir = 0; dir < 4; dir++) {
      if (!(nibble & (1u << dir)))
        continue;

      Pos q;
      if (!__rules_neighbour(s->wator, &p, dir, &q))
        continue;  // never: a claimant is in the world
      const WatorWorld* qsrc = &q.tile->world[s->src];
      const i32 proc = qsrc->proc_age[q.l], food = qsrc->food_age[q.l];

      // A fox that lands on a rabbit eats it; otherwise it is one
      // generation hungrier.
      const i32 food_after = s->species != WATOR_FOX ? 0
                           : cur == WATOR_RABBIT     ? 0
                           :                           food + 1;

      // The age *after* the move: a procreator competes as a newborn.
      const i32 age = proc >= s->PG ? 0 : proc + 1;
      if (age > best_age || (age == best_age && food_after < best_food)) {
        best_age  = age;
        best_food = food_after;
      }
    }

    __wator_world_grid_set(dst->grid, p.l, s->species);
    dst->proc_age[p.l] = (u16)best_age;
    dst->food_age[p.l] = (u16)best_food;

    // An eaten rabbit is replaced one for one: the count only grows on an
    // empty cell.
    if (cur == WATOR_EMPTY)
      quadtree_add(&tile->occupancy, brow, bcol, 1);
  }

  memset(claims, 0, 8);
}

typedef void (*BlockFn)(const Step*, WatorTile*, const u32, const u32, const u32);

/*
  Calls fn on every block under `node` whose count is not 0. Child k of
  node i is node 4i + 1 + k, at block (2 * brow + (k >> 1), 2 * bcol + (k & 1))
  one level down; a leaf minus leaf_base is its block's Morton code b.
*/
static void __rules_walk(
  const Step*     s,     WatorTile* tile,
  const QuadTree* tree,  const u32  node, const u32 level,
  const u32       brow,  const u32  bcol,
  const u32       leaf_base,
  const BlockFn   fn
) {
  if (tree->nodes[node] == 0)
    return;

  if (level == tree->depth) {
    fn(s, tile, brow, bcol, node - leaf_base);
    return;
  }

  for (u32 k = 0; k < 4; k++)
    __rules_walk(s, tile, tree, 4 * node + 1 + k, level + 1,
                 2 * brow + (k >> 1), 2 * bcol + (k & 1), leaf_base, fn);
}

/* ====================# PUBLIC #==================== */

void __wator_process_choose(WatorProcess* p, const i32 substep) {
  const Step s = __rules_step_of(p, substep);
  const u64 s_grid_bytes = __wator_tile_cells(p->wator->tiling.t) / 4;

  for (i32 slot = p->tile_begin; slot < p->tile_end; slot++) {
    WatorTile* tile = &p->wator->tiling.tiles[slot];

    // Rocks, empty cells and the other species carry over as they are.
    memcpy(tile->world[s.dst].grid, tile->world[s.src].grid, s_grid_bytes);

    const QuadTree* tree = &tile->occupancy;
    __rules_walk(&s, tile, tree, 0, 0, 0, 0, quadtree_leaf_base(tree), __rules_choose_block);
  }
}

void __wator_process_solve(WatorProcess* p, const i32 substep) {
  const Step s = __rules_step_of(p, substep);

  for (i32 slot = p->tile_begin; slot < p->tile_end; slot++) {
    WatorTile* tile = &p->wator->tiling.tiles[slot];
    QuadTree*  tree = &tile->claims_tree;

    if (quadtree_total(tree) == 0)
      continue;

    __rules_walk(&s, tile, tree, 0, 0, 0, 0, quadtree_leaf_base(tree), __rules_solve_block);
    quadtree_clear(tree);
  }
}
