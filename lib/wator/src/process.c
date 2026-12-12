#include "wator_private.h"

#include <stdlib.h>

#ifdef WATOR_STATS
#include <time.h>

static f64 __wator_process_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

// Runs `call`, adding its time to `into`.
#define __WATOR_TIMED(into, call)                     \
  do {                                                \
    f64 __t0 = __wator_process_now_ms();              \
    call;                                             \
    (into) += __wator_process_now_ms() - __t0;        \
  } while (0)
#else
#define __WATOR_TIMED(into, call) call
#endif

/* ====================# PRIVATE #==================== */

/*
  Thread body: runs every sub-step of the simulation, two passes each.
  Sub-step s: even = rabbits, odd = foxes; world[s & 1] -> world[(s + 1) & 1].
*/
static void* __wator_process_worker_main(void* arg) {
  WatorProcess* p = arg;
  const i32
    s_total = 2 * p->wator->params.s_gen,
    every   = p->wator->params.s_rebalance_every;

  for (i32 s = 0; s < s_total; s++) {
    __WATOR_TIMED(p->stat_wait_ms, __wator_process_sync_wait(p, 2 * s));
    __WATOR_TIMED(p->stat_work_ms, __wator_process_choose(p, s));
    __wator_process_sync_publish(p, 2 * s + 1);

    __WATOR_TIMED(p->stat_wait_ms, __wator_process_sync_wait(p, 2 * s + 1));
    __WATOR_TIMED(p->stat_work_ms, __wator_process_solve(p, s));
    __wator_process_sync_publish(p, 2 * s + 2);

    // Every `every` generations (after the fox sub-step), but not after
    // the last one.
    const i32 gen = s >> 1;
    if (every > 0 && p->s_threads > 1 && (s & 1) && (gen + 1) % every == 0 && s + 1 < s_total)
      __WATOR_TIMED(p->stat_wait_ms, __wator_process_rebalance(p, 2 * s + 2));

#ifdef WATOR_STATS
    if (p->stat_first_gen < 0 && __wator_process_count_animals(p) > 0)
      p->stat_first_gen = s >> 1;
#endif
  }

  return NULL;
}

// Adds q to p's neighbour list unless it is p or already listed.
static void __wator_process_link(WatorProcess* p, WatorProcess* q) {
  if (q == p)
    return;

  for (i32 i = 0; i < p->s_neighbours; i++)
    if (p->neighbours[i] == q)
      return;

  p->neighbours[p->s_neighbours++] = q;
}

/* ====================# PUBLIC #==================== */

void __wator_process_link_all(WatorProcess* procs, Wator* wator, const i32 s_threads) {
  for (i32 i = 0; i < s_threads; i++)
    procs[i].s_neighbours = 0;

  // Neighbours: the owners of the N, E, S, W tiles of every zone tile.
  for (i32 i = 0; i < s_threads; i++)
    for (i32 slot = procs[i].tile_begin; slot < procs[i].tile_end; slot++)
      for (i32 dir = 0; dir < 4; dir++) {
        const i32 nb = wator->tiling.tiles[slot].neighbour[dir];
        if (nb >= 0)
          __wator_process_link(&procs[i], &procs[wator->tiling.tiles[nb].owner]);
      }
}

bool __wator_process_init_all(WatorProcess* procs, Wator* wator, const i32 s_threads) {
  for (i32 i = 0; i < s_threads; i++) {
    procs[i].id        = i;
    procs[i].wator     = wator;
    procs[i].procs     = procs;
    procs[i].s_threads = s_threads;

    // At most every other worker is a neighbour.
    procs[i].neighbours = (WatorProcess**)calloc(s_threads, sizeof(WatorProcess*));
    if (procs[i].neighbours == NULL) {
      __wator_process_destroy_all(procs, s_threads);
      return false;
    }

    atomic_init(&procs[i].progress, 0);
    atomic_init(&procs[i].zones_at, 0);
#ifdef WATOR_STATS
    procs[i].stat_first_gen = -1;
#endif
  }
  __wator_process_assign_zones(procs, wator, s_threads);
  __wator_process_link_all(procs, wator, s_threads);

  return true;
}

void __wator_process_destroy_all(WatorProcess* procs, const i32 s_threads) {
  for (i32 i = 0; i < s_threads; i++) {
    free(procs[i].neighbours);
    procs[i].neighbours = NULL;
  }
}

bool __wator_process_run(Wator* wator, const i32 s_threads) {
  WatorProcess* procs = (WatorProcess*)calloc(s_threads, sizeof(WatorProcess));
  if (procs == NULL)
    return false;

  if (!__wator_process_init_all(procs, wator, s_threads)) {
    free(procs);
    return false;
  }

  bool ok = true;
  if (s_threads == 1) {
    // No neighbours: run the whole simulation on the calling thread.
    __wator_process_worker_main(&procs[0]);
  }
#ifndef WATOR_SEQUENTIAL  // the sequential build never creates a thread
  else {
    i32 n_created = 0;
    for (i32 i = 0; i < s_threads; i++) {
      i32 err = pthread_create(
        &procs[i].thread, NULL,
        __wator_process_worker_main, &procs[i]
      );

      if (err != 0) {
        ok = false;
        break;
      }

      n_created = i + 1;
    }

    // If a create failed, mark the missing workers as finished so the
    // started ones never wait on them, then join before freeing procs.
    // The result is garbage on this path; we only report the failure.
    for (i32 i = n_created; i < s_threads; i++)
      __wator_process_sync_publish(&procs[i], 4 * wator->params.s_gen);

    for (i32 i = 0; i < n_created; i++)
      pthread_join(procs[i].thread, NULL);
  }
#endif

#ifdef WATOR_STATS
  for (i32 i = 0; i < s_threads; i++) {
    const WatorProcess* p = &procs[i];
    f64 total = p->stat_work_ms + p->stat_wait_ms;
    fprintf(stderr,
            "stats: worker %2d tiles [%4d, %4d) neighbours %2d work %10.3f ms"
            " wait %10.3f ms (%5.1f%%) first animals at gen %d\n",
            p->id, p->tile_begin, p->tile_end, p->s_neighbours,
            p->stat_work_ms, p->stat_wait_ms,
            total > 0 ? 100 * p->stat_wait_ms / total : 0.0, p->stat_first_gen);
  }
#endif

  __wator_process_destroy_all(procs, s_threads);
  free(procs);

  return ok;
}
