#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wator_io.h"
#include "wator_private.h"
#include "quadtree_private.h"

/* ====================# WORLD #==================== */

static const char* EXAMPLE =
    "2 4 3 6 5 5 9\n"
    "ROCK 0 0\n"
    "RABBIT 0 2\n"
    "FOX 0 4\n"
    "FOX 1 0\n"
    "FOX 1 4\n"
    "ROCK 2 4\n"
    "RABBIT 3 0\n"
    "RABBIT 4 0\n"
    "FOX 4 4\n";

// Same objects, row-major order, S_GEN printed as 0.
static const char* EXPECTED =
    "2 4 3 0 5 5 9\n"
    "ROCK 0 0\n"
    "RABBIT 0 2\n"
    "FOX 0 4\n"
    "FOX 1 0\n"
    "FOX 1 4\n"
    "ROCK 2 4\n"
    "RABBIT 3 0\n"
    "RABBIT 4 0\n"
    "FOX 4 4\n";

// After the 6 generations of EXAMPLE, the world must look like this.
static const char* FINAL_5X5 =
    "2 4 3 0 5 5 5\n"
    "ROCK 0 0\n"
    "ROCK 2 4\n"
    "RABBIT 3 0\n"
    "FOX 4 0\n"
    "FOX 4 3\n";

static bool __test_load_str(Wator* w, const char* s) {
  FILE* f = fmemopen((void*) s, strlen(s), "r");
  assert(f);

  bool ok = wator_io_load(w, f);
  fclose(f);

  return ok;
}

static char* __test_print_to_str(const Wator* w) {
  char* buf = NULL;
  size_t len = 0;
  FILE* out = open_memstream(&buf, &len);
  assert(out);

  wator_io_print(w, out);
  fclose(out);

  return buf;
}

// Tile and local index of cell (r, c).
static WatorTile* __test_at(const Wator* w, const i32 r, const i32 c, u32* l) {
  *l = __wator_tile_local(w->tiling.t, r, c);
  return __wator_tile_of(w, r, c);
}

static u8 __test_type(const Wator* w, const i32 r, const i32 c) {
  u32 l;
  WatorTile* tile = __test_at(w, r, c, &l);
  return __wator_world_grid_get(tile->world[0].grid, l);
}

static void __test_runs_to(const char* in, const i32 s_threads, const char* expected) {
  Wator* w = wator_create();
  assert(w);
  assert(__test_load_str(w, in));
  assert(wator_run(w, s_threads));

  char* out = __test_print_to_str(w);
  assert(strcmp(out, expected) == 0);
  free(out);

  assert(wator_destroy(w));
}

/* ====================# REFERENCE #==================== */

// Row-major cell of the reference simulation.
typedef struct {
  u8  type;
  u16 proc, food;
} RefCell;

/*
  Independent "push" reference of one sub-step, on a row-major grid: every
  animal of the species picks its destination from src, the movers compete
  for it (oldest after the move, then least hungry), the rest is copied.
*/
static void __test_ref_substep(
  const i32 R, const i32 C, const WatorParams* params,
  const i32 gen, const u8 species,
  const RefCell* src, RefCell* dst
) {
  static const i32 dr[4] = { -1, 0, 1,  0 };
  static const i32 dc[4] = {  0, 1, 0, -1 };
  const i32 PG = species == WATOR_RABBIT ? params->s_gen_proc_rabbits : params->s_gen_proc_foxes;
  const i64 s_grid = (i64) R * C;

  i32* best_age  = malloc((size_t) s_grid * sizeof(i32));
  i32* best_food = malloc((size_t) s_grid * sizeof(i32));
  assert(best_age && best_food);
  for (i64 i = 0; i < s_grid; i++) {
    best_age[i] = -1;
    dst[i] = src[i];
  }

  for (i32 r = 0; r < R; r++)
    for (i32 c = 0; c < C; c++) {
      const i64 i = (i64) r * C + c;
      const RefCell cur = src[i];
      if (cur.type != species)
        continue;

      i64 empty[4], rabbit[4];
      i32 n_empty = 0, n_rabbit = 0;
      for (i32 d = 0; d < 4; d++) {
        const i32 rr = r + dr[d], cc = c + dc[d];
        if (rr < 0 || rr >= R || cc < 0 || cc >= C)
          continue;
        const u8 t = src[(i64) rr * C + cc].type;
        if (t == WATOR_EMPTY)                           empty[n_empty++]   = (i64) rr * C + cc;
        if (t == WATOR_RABBIT && species == WATOR_FOX)  rabbit[n_rabbit++] = (i64) rr * C + cc;
      }

      const i64* pool = n_rabbit > 0 ? rabbit : empty;
      const i32  P    = n_rabbit > 0 ? n_rabbit : n_empty;
      if (species == WATOR_FOX && n_rabbit == 0 && cur.food >= params->s_gen_food_foxes - 1) {
        dst[i] = (RefCell){ WATOR_EMPTY, 0, 0 };  // starves
        continue;
      }
      if (P == 0) {
        dst[i].proc = cur.proc < PG ? cur.proc + 1 : cur.proc;
        dst[i].food = species == WATOR_FOX ? cur.food + 1 : 0;
        continue;
      }

      const i64 to = pool[(gen + r + c) % P];
      dst[i] = cur.proc >= PG ? (RefCell){ species, 0, 0 } : (RefCell){ WATOR_EMPTY, 0, 0 };

      const i32 age  = cur.proc >= PG ? 0 : cur.proc + 1;
      const i32 food = species == WATOR_FOX && src[to].type != WATOR_RABBIT ? cur.food + 1 : 0;
      if (age > best_age[to] || (age == best_age[to] && food < best_food[to])) {
        best_age[to]  = age;
        best_food[to] = food;
      }
    }

  for (i64 i = 0; i < s_grid; i++)
    if (best_age[i] >= 0)
      dst[i] = (RefCell){ species, (u16) best_age[i], (u16) best_food[i] };

  free(best_age);
  free(best_food);
}

/* ====================# TESTS #==================== */

static void test_quadtree(void) {
  printf("quadtree: sizes, Morton leaves, counts up the path\n");

  assert(quadtree_s_nodes(1, 1) == 1);
  assert(quadtree_s_nodes(4, 3) == 21);       // depth 2: 1 + 4 + 16
  assert(__quadtree_morton(1, 0) == 2);        // row bits at the odd positions
  assert(__quadtree_morton(3, 5) == 0x1B);     // (row, col) bit pairs 01 10 11

  u32 nodes[21] = { 0 };
  QuadTree tree = quadtree_init(nodes, 4, 3);
  assert(tree.depth == 2 && quadtree_leaf_base(&tree) == 5);

  assert(quadtree_add(&tree, 3, 2, 2) == 0);
  assert(quadtree_add(&tree, 3, 2, -1) == 2);
  quadtree_add(&tree, 0, 0, 1);
  assert(quadtree_total(&tree) == 2);
  assert(nodes[4] == 1 && nodes[1] == 1);      // quadrants BR and TL

  quadtree_clear(&tree);
  assert(quadtree_total(&tree) == 0);
}

static void test_world_roundtrip(void) {
  printf("world: round-trip load + print\n");

  Wator* w = wator_create();
  assert(w);
  assert(__test_load_str(w, EXAMPLE));
  assert(w->s_rows == 5 && w->s_cols == 5);
  assert(w->params.s_gen_proc_rabbits == 2 && w->params.s_gen_proc_foxes == 4);
  assert(w->params.s_gen_food_foxes == 3 && w->params.s_gen == 6);
  assert(__test_type(w, 0, 2) == WATOR_RABBIT);
  assert(__test_type(w, 2, 4) == WATOR_ROCK);
  assert(__test_type(w, 4, 4) == WATOR_FOX);

  char* out = __test_print_to_str(w);
  assert(strcmp(out, EXPECTED) == 0);
  free(out);

  assert(wator_destroy(w));
}

static void test_world_invalid(void) {
  printf("world: reject malformed input\n");

  Wator* w = wator_create();
  assert(w);
  assert(!__test_load_str(w, ""));
  assert(!__test_load_str(w, "1 1 1 1 2 2 1\nROCK 5 0\n"));           // out of bounds
  assert(!__test_load_str(w, "1 1 1 1 2 2 1\nTREE 0 0\n"));           // unknown object
  assert(!__test_load_str(w, "1 1 1 1 2 2 2\nROCK 0 0\nFOX 0 0\n"));  // same cell
  assert(!__test_load_str(w, "1 1 1 1 2 2 3\nROCK 0 0\n"));           // truncated
  assert(!__test_load_str(w, "65536 1 1 1 2 2 0\n"));                 // age above u16

  assert(wator_destroy(w));
}

static void test_world_tiling(void) {
  printf("world: tile size, slots and neighbour links\n");

  // t: the largest with at least WATOR_TILES_MIN tiles.
  const i32 cases[][3] = {
    {    5,    5, 2 },  // too small: the smallest tile
    {  100,  100, 3 },  // 13 x 13 tiles of 8
    {  200,  200, 4 },  // 13 x 13 tiles of 16
    { 2000, 2000, 7 },  // 16 x 16 tiles of 128
    {    1,  300, 2 },
  };

  for (u32 k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
    Wator* w = wator_create();
    assert(w);
    assert(__wator_alloc(w, cases[k][0], cases[k][1]));

    const WatorTiling* tiling = &w->tiling;
    assert(tiling->t == cases[k][2]);

    // Every slot is a distinct tile, its links point back.
    for (i32 s = 0; s < tiling->s_tiles; s++) {
      const WatorTile* tile = &tiling->tiles[s];
      assert(tile->slot == s);
      assert(tiling->slot_of[(i64) tile->trow * tiling->s_tile_cols + tile->tcol] == s);
      for (i32 d = 0; d < 4; d++)
        if (tile->neighbour[d] >= 0)
          assert(tiling->tiles[tile->neighbour[d]].neighbour[(d + 2) & 3] == s);
    }

    assert(wator_destroy(w));
  }
}

static void test_zones(void) {
  printf("process: zones cover every tile once, neighbours are symmetric\n");

  Wator* w = wator_create();
  assert(w);
  assert(__wator_alloc(w, 37, 53));

  // Animals in the top-left corner only: the weighted cut must still give
  // every worker a tile.
  srand(99);
  for (i32 i = 0; i < 60; i++) {
    u32 l;
    WatorTile* tile = __test_at(w, rand() % 8, rand() % 8, &l);
    __wator_world_grid_set(tile->world[0].grid, l, WATOR_RABBIT);
  }
  __wator_count_tiles(w);

  for (i32 cut = 0; cut < 2; cut++)
  for (i32 T = 1; T <= 16 && T <= w->tiling.s_tiles; T++) {
    w->params.s_rebalance_every = cut;  // 0: equal runs, 1: weighted
    WatorProcess procs[16] = { 0 };
    assert(__wator_process_init_all(procs, w, T));

    i32 next = 0;
    for (i32 i = 0; i < T; i++) {
      assert(procs[i].tile_begin == next && procs[i].tile_end > next);
      next = procs[i].tile_end;
      for (i32 s = procs[i].tile_begin; s < procs[i].tile_end; s++)
        assert(w->tiling.tiles[s].owner == i);

      for (i32 n = 0; n < procs[i].s_neighbours; n++) {
        const WatorProcess* q = procs[i].neighbours[n];
        bool back = false;
        for (i32 m = 0; m < q->s_neighbours; m++)
          back |= q->neighbours[m] == &procs[i];
        assert(q != &procs[i] && back);
      }
    }
    assert(next == w->tiling.s_tiles);

    __wator_process_destroy_all(procs, T);
  }

  assert(wator_destroy(w));
}

static void test_simulation_example(void) {
  printf("simulation: course example, 1 and 2 workers\n");

  __test_runs_to(EXAMPLE, 1, FINAL_5X5);
  __test_runs_to(EXAMPLE, 2, FINAL_5X5);
}

// A 1-row world still runs, on as many workers as it has tiles.
static void test_simulation_single_row(void) {
  printf("simulation: 1-row world runs with any thread count\n");

  __test_runs_to("4 1 1 3 1 5 1\nRABBIT 0 0\n", 4, "4 1 1 0 1 5 1\nRABBIT 0 3\n");
}

// Regression: when two rabbits move to the same cell, the winner is the one
// with the older age *after* the move. A rabbit that is procreating resets to
// 0, so it loses to a younger rabbit that is not procreating.
static void test_rabbit_conflict_post_move_age(void) {
  printf("simulation: procreating rabbit competes with its post-move age\n");

  // 2x3 world:
  //   A . B        A = rabbit age 1 (procreating), B = rabbit age 0.
  //   * . *        Rocks block every other neighbour, so both A and B can
  //                only move to the centre cell (0, 1).
  Wator* w = wator_create();
  assert(w);
  assert(__test_load_str(w,
      "1 1 1 1 2 3 4\n"
      "RABBIT 0 0\n"
      "RABBIT 0 2\n"
      "ROCK 1 0\n"
      "ROCK 1 2\n"));

  u32 l;
  WatorTile* tile = __test_at(w, 0, 0, &l);
  tile->world[0].proc_age[l] = 1;

  assert(wator_run(w, 1));

  // B (0 -> 1) wins the centre; A resets to 0 and leaves a baby at (0, 0).
  tile = __test_at(w, 0, 1, &l);
  assert(__test_type(w, 0, 1) == WATOR_RABBIT && tile->world[0].proc_age[l] == 1);
  tile = __test_at(w, 0, 0, &l);
  assert(__test_type(w, 0, 0) == WATOR_RABBIT && tile->world[0].proc_age[l] == 0);
  assert(__test_type(w, 0, 2) == WATOR_EMPTY);

  assert(wator_destroy(w));
}

/*
  Random worlds (tall, wide, sizes that pad the edge tiles, random ages)
  run on a random worker count must match the reference generation by
  generation: types, ages and the occupancy trees.
*/
static void test_simulation_matches_reference(void) {
  printf("simulation: random worlds match the push reference\n");

  srand(12345);
  for (i32 iter = 0; iter < 1500; iter++) {
    const i32
      R = iter % 50 == 0 ? 1 + rand() % 80 : 1 + rand() % 18,
      C = iter % 50 == 1 ? 1 + rand() % 80 : 1 + rand() % 18;

    Wator* w = wator_create();
    assert(w);
    assert(__wator_alloc(w, R, C));
    w->params = (WatorParams){
      .s_gen_proc_rabbits = rand() % 5,
      .s_gen_proc_foxes   = rand() % 6,
      .s_gen_food_foxes   = rand() % 6,
      .s_gen              = 1,
    };

    RefCell* ref = calloc((size_t) R * C, sizeof(RefCell));
    RefCell* tmp = calloc((size_t) R * C, sizeof(RefCell));
    assert(ref && tmp);

    const i32 density = (i32[]){ 10, 30, 60, 90 }[rand() % 4];
    for (i32 r = 0; r < R; r++)
      for (i32 c = 0; c < C; c++) {
        if (rand() % 100 >= density)
          continue;
        const u8 type = (u8[]){ WATOR_ROCK, WATOR_RABBIT, WATOR_RABBIT, WATOR_FOX }[rand() % 4];
        RefCell cell = { type, 0, 0 };
        if (type != WATOR_ROCK)
          cell.proc = (u16)(rand() % 7);
        if (type == WATOR_FOX)
          cell.food = (u16)(rand() % (w->params.s_gen_food_foxes + 1));
        ref[(i64) r * C + c] = cell;

        u32 l;
        WatorTile* tile = __test_at(w, r, c, &l);
        __wator_world_grid_set(tile->world[0].grid, l, type);
        tile->world[0].proc_age[l] = cell.proc;
        tile->world[0].food_age[l] = cell.food;
      }
    __wator_count_tiles(w);

    const i32 s_threads = 1 + rand() % 8;
    for (i32 gen = 0; gen < 4; gen++) {
      __test_ref_substep(R, C, &w->params, gen, WATOR_RABBIT, ref, tmp);
      __test_ref_substep(R, C, &w->params, gen, WATOR_FOX,    tmp, ref);

      // Drive the workers pass by pass, every choose before any solve:
      // the order the sync guarantees.
      const i32 T = s_threads < w->tiling.s_tiles ? s_threads : w->tiling.s_tiles;
      WatorProcess procs[8] = { 0 };
      assert(__wator_process_init_all(procs, w, T));
      for (i32 s = 2 * gen; s < 2 * gen + 2; s++) {
        for (i32 i = 0; i < T; i++)
          __wator_process_choose(&procs[i], s);
        for (i32 i = 0; i < T; i++)
          __wator_process_solve(&procs[i], s);
      }
      __wator_process_destroy_all(procs, T);

      for (i32 r = 0; r < R; r++)
        for (i32 c = 0; c < C; c++) {
          const RefCell want = ref[(i64) r * C + c];
          u32 l;
          const WatorTile* tile = __test_at(w, r, c, &l);
          assert(__wator_world_grid_get(tile->world[0].grid, l) == want.type);
          if (want.type == WATOR_RABBIT || want.type == WATOR_FOX)
            assert(tile->world[0].proc_age[l] == want.proc && tile->world[0].food_age[l] == want.food);
        }

      // The occupancy trees must still count world[0]: compare with a rebuild.
      const u64 s_nodes = w->tiling.tiles[0].occupancy.s_nodes;
      u32* kept = malloc((size_t) w->tiling.s_tiles * s_nodes * sizeof(u32));
      assert(kept);
      for (i32 s = 0; s < w->tiling.s_tiles; s++) {
        memcpy(&kept[s * s_nodes], w->tiling.tiles[s].occupancy.nodes, s_nodes * sizeof(u32));
        assert(quadtree_total(&w->tiling.tiles[s].claims_tree) == 0);
      }
      __wator_count_tiles(w);
      for (i32 s = 0; s < w->tiling.s_tiles; s++)
        assert(memcmp(&kept[s * s_nodes], w->tiling.tiles[s].occupancy.nodes, s_nodes * sizeof(u32)) == 0);
      free(kept);
    }

    free(ref);
    free(tmp);
    assert(wator_destroy(w));
  }
}

// Threads end to end: the same random world on 1 and on up to 16 workers.
static void test_simulation_threads_agree(void) {
  printf("simulation: every worker count and rebalance prints the same world\n");

  srand(777);
  for (i32 iter = 0; iter < 40; iter++) {
    const i32 R = 1 + rand() % 60, C = 1 + rand() % 60;
    char* in = NULL;
    size_t len = 0;
    FILE* f = open_memstream(&in, &len);
    assert(f);

    i32 n = 0;
    char body[1 << 16] = "";
    for (i32 r = 0; r < R; r++)
      for (i32 c = 0; c < C; c++) {
        const i32 x = rand() % 10;
        if (x > 3)
          continue;
        const char* name = x == 0 ? "ROCK" : x == 3 ? "FOX" : "RABBIT";
        snprintf(body + strlen(body), sizeof(body) - strlen(body), "%s %d %d\n", name, r, c);
        n++;
      }
    fprintf(f, "%d %d %d 30 %d %d %d\n%s", 1 + rand() % 4, 1 + rand() % 6, 1 + rand() % 6, R, C, n, body);
    fclose(f);

    // Static zones, then recut every generation and every 7.
    char* want = NULL;
    for (i32 run = 0; run < 15; run++) {
      const i32 T = 1 << (run % 5), every = (i32[]){ 0, 1, 7 }[run / 5];
      Wator* w = wator_create();
      assert(w && __test_load_str(w, in));
      w->params.s_rebalance_every = every;
      assert(wator_run(w, T));
      char* out = __test_print_to_str(w);
      if (want == NULL)
        want = out;
      else {
        assert(strcmp(out, want) == 0);
        free(out);
      }
      assert(wator_destroy(w));
    }
    free(want);
    free(in);
  }
}

/* ====================# MAIN #==================== */

int main(void) {
  test_quadtree();
  test_world_roundtrip();
  test_world_invalid();
  test_world_tiling();
  test_zones();
  test_simulation_example();
  test_simulation_single_row();
  test_rabbit_conflict_post_move_age();
  test_simulation_matches_reference();
  test_simulation_threads_agree();

  puts("wator tests passed");
  return 0;
}
