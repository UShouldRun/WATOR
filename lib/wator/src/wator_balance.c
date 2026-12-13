#define _POSIX_C_SOURCE 200809L

#include "wator_private.h"

#include <sched.h>

/* ====================# PRIVATE #==================== */

// Work of a tile: its animals, plus 1 for the grid copy and the walk.
static inline i64 __balance_weight(const Wator* wator, const i32 slot) {
  return (i64)quadtree_total(&wator->tiling.tiles[slot].occupancy) + 1;
}

/* ====================# PUBLIC #==================== */

i64 __wator_process_count_animals(const WatorProcess* p) {
  i64 total = 0;

  for (i32 slot = p->tile_begin; slot < p->tile_end; slot++)
    total += quadtree_total(&p->wator->tiling.tiles[slot].occupancy);

  return total;
}

/*
  Runs of slots in Morton order, so each zone stays a compact region. The
  weighted cut walks the slots with a running sum and ends run i at the
  tile whose middle passes (i + 1) / T of the total weight, leaving at
  least one tile for every later run.
*/
void __wator_process_assign_zones(WatorProcess* procs, Wator* wator, const i32 s_threads) {
  const i32 s_tiles = wator->tiling.s_tiles;

  if (wator->params.s_rebalance_every == 0) {
    for (i32 i = 0; i < s_threads; i++) {
      procs[i].tile_begin = (i32)((i64)s_tiles * i / s_threads);
      procs[i].tile_end   = (i32)((i64)s_tiles * (i + 1) / s_threads);
    }

  } else {
    i64 total = 0;
    for (i32 slot = 0; slot < s_tiles; slot++)
      total += __balance_weight(wator, slot);

    i64 sum  = 0;
    i32 slot = 0;
    for (i32 i = 0; i < s_threads; i++) {
      const i64 target = total * (i + 1) / s_threads;
      const i32 last   = s_tiles - (s_threads - 1 - i);  // one tile per later run

      procs[i].tile_begin = slot;
      do
        sum += __balance_weight(wator, slot++);
      while (slot < last && 2 * sum + __balance_weight(wator, slot) <= 2 * target);

      procs[i].tile_end = i == s_threads - 1 ? s_tiles : slot;
    }
  }

  for (i32 i = 0; i < s_threads; i++)
    for (i32 slot = procs[i].tile_begin; slot < procs[i].tile_end; slot++)
      wator->tiling.tiles[slot].owner = i;
}

/*
  A barrier only at the rebalance: worker 0 waits until every worker has
  completed `passes` passes (so nobody reads or writes a tile under the
  old owners any more), recuts and relinks, and publishes `passes` in
  zones_at (release); the others wait for it (acquire) before going on.
  A worker that never started is published as finished, so it does not
  block worker 0.
*/
void __wator_process_rebalance(WatorProcess* p, const i32 passes) {
  WatorProcess* procs = p->procs;
  const i32 s_threads = p->s_threads;

  if (p->id == 0) {
    for (i32 i = 1; i < s_threads; i++)
      while (atomic_load_explicit(&procs[i].progress, memory_order_acquire) < passes)
        sched_yield();

    __wator_process_assign_zones(procs, p->wator, s_threads);
    __wator_process_link_all(procs, p->wator, s_threads);
    atomic_store_explicit(&procs[0].zones_at, passes, memory_order_release);

  } else {
    while (atomic_load_explicit(&procs[0].zones_at, memory_order_acquire) < passes)
      sched_yield();
  }
}
