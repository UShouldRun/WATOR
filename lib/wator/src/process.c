#include "wator_private.h"

#include <stdlib.h>

#ifdef WATOR_STATS
#include <time.h>

static f64 __process_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
#endif

// ====================# PRIVATE #====================

// Thread body: runs every sub-step of the simulation.
static void* __process_worker_main(void* arg) {
  Process* p = arg;
  World* w = p->world;
  i32 s_total = 2 * w->p.s_gen;

  // Sub-step s: even = rabbits (A -> B), odd = foxes (B -> A).
  for (i32 s = 0; s < s_total; s++) {
#ifdef WATOR_STATS
    f64 t_wait = __process_now_ms();
#endif
    __sync_wait(p, s);
#ifdef WATOR_STATS
    f64 t_work = __process_now_ms();
    p->stat_wait_ms += t_work - t_wait;
#endif

    Cell* src = w->buf[s & 1];
    Cell* dst = w->buf[(s + 1) & 1];

    if ((s & 1) == 0)
      __rules_rabbit_substep(p, s >> 1, src, dst);
    else
      __rules_fox_substep(p, s >> 1, src, dst);

    __sync_publish(p, s + 1);

#ifdef WATOR_STATS
    p->stat_work_ms += __process_now_ms() - t_work;
    if (p->stat_first_gen < 0 && __balance_count_animals(p) > 0)
      p->stat_first_gen = s >> 1;
#endif

    // TODO: every s_rebalance_every generations -> barrier + __balance_rebalance
  }

  return NULL;
}

// (Re)assigns contiguous row strips; also the hook for 2-D blocks later.
void __process_assign_zones(Process* procs, const i32 s_rows, const i32 s_threads) {
  for (i32 i = 0; i < s_threads; i++) {
    procs[i].row_begin = (i32) ((i64) s_rows * i / s_threads);
    procs[i].row_end   = (i32) ((i64) s_rows * (i + 1) / s_threads);
  }
}

// Sets up s_threads workers over w: links neighbours, allocates
// animals_per_row and fills it from the loaded grid.
bool __process_init_all(Process* procs, World* w, const i32 s_threads) {
  for (i32 i = 0; i < s_threads; i++) {
    procs[i].id    = i;
    procs[i].world = w;
    procs[i].up    = i > 0 ? &procs[i - 1] : NULL;
    procs[i].down  = i < s_threads - 1 ? &procs[i + 1] : NULL;

    procs[i].animals_per_row = (u8*)calloc(w->s_rows ? w->s_rows : 1, sizeof(u8));
    if (procs[i].animals_per_row == NULL) {
      __process_destroy_all(procs, s_threads);
      return false;
    }

    atomic_init(&procs[i].progress, 0);
#ifdef WATOR_STATS
    procs[i].stat_first_gen = -1;
#endif
  }
  __process_assign_zones(procs, w->s_rows, s_threads);

  for (i32 i = 0; i < s_threads; i++) {
    i64 s_dirs = (i64) (procs[i].row_end - procs[i].row_begin + 2) * w->s_cols;
    procs[i].dirs = (i8*)calloc(s_dirs, sizeof(i8));
    if (procs[i].dirs == NULL) {
      __process_destroy_all(procs, s_threads);
      return false;
    }
  }

  // Initial animals-per-row of each zone, from the loaded grid.
  for (i32 i = 0; i < s_threads; i++)
    for (i32 row = procs[i].row_begin; row < procs[i].row_end; row++) {
      i32 n_animals = 0;

      for (i32 col = 0; col < w->s_cols; col++) {
        u8 t = __wator_cell_at(w->buf[0], w->s_cols, row, col)->type;

        if (t == WATOR_RABBIT || t == WATOR_FOX)
          n_animals++;
      }

      procs[i].animals_per_row[row] = n_animals > 255 ? 255 : (u8)n_animals;
    }

  return true;
}

void __process_destroy_all(Process* procs, const i32 s_threads) {
  for (i32 i = 0; i < s_threads; i++) {
    free(procs[i].animals_per_row);
    free(procs[i].dirs);
    procs[i].animals_per_row = NULL;
    procs[i].dirs = NULL;
  }
}

// Runs the whole simulation: sequentially on the calling thread when
// s_threads <= 1, otherwise on s_threads pthreads.
bool __process_run(World* w, const i32 s_threads) {
  Process* procs = (Process*)calloc(s_threads, sizeof(Process));
  if (procs == NULL)
    return false;

  if (!__process_init_all(procs, w, s_threads)) {
    free(procs);
    return false;
  }

  bool ok = true;
  i32 n_created = 0;
  if (s_threads == 1) {
    // No neighbours: run the whole simulation on the calling thread.
    __process_worker_main(&procs[0]);

  }
#ifndef WATOR_SEQUENTIAL  // the sequential build never creates a thread
  else {
    for (i32 i = 0; i < s_threads; i++) {
      i32 err = pthread_create(
        &procs[i].thread, NULL,
        __process_worker_main, &procs[i]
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
      __sync_publish(&procs[i], 2 * w->p.s_gen);

    for (i32 i = 0; i < n_created; i++)
      pthread_join(procs[i].thread, NULL);
  }
#else
  (void) n_created;
#endif

#ifdef WATOR_STATS
  for (i32 i = 0; i < s_threads; i++) {
    const Process* p = &procs[i];
    f64 total = p->stat_work_ms + p->stat_wait_ms;
    fprintf(stderr,
            "stats: worker %2d rows [%4d, %4d) work %10.3f ms wait %10.3f ms"
            " (%5.1f%%) first animals at gen %d\n",
            p->id, p->row_begin, p->row_end, p->stat_work_ms, p->stat_wait_ms,
            total > 0 ? 100 * p->stat_wait_ms / total : 0.0, p->stat_first_gen);
  }
#endif

  __process_destroy_all(procs, s_threads);
  free(procs);

  return ok;
}
