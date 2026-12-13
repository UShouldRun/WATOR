#define _POSIX_C_SOURCE 200809L

#include "wator_private.h"

#include <sched.h>

/*
  Window rule, per pass: to run pass n (2s = choose, 2s + 1 = solve of
  sub-step s), every neighbour must have completed n passes.
    choose s: the neighbours finished sub-step s - 1, so the src cells I
              read are final, nobody still reads the dst I overwrite, and
              my claims were cleared;
    solve s:  the neighbours finished choose s, so every claim on my cells
              is in.
  A neighbour waits on me by the same rule, so it cannot start sub-step
  s + 1 (and overwrite my src) before I finish solve s. There is no global
  barrier: zones k apart can drift up to k passes apart.
*/

/* ====================# PUBLIC #==================== */

void __wator_process_sync_wait(const WatorProcess* p, const i32 passes) {
#ifdef WATOR_SEQUENTIAL  // one worker: nobody to wait for
  (void) p;
  (void) passes;
#else
  for (i32 i = 0; i < p->s_neighbours; i++)
    while (atomic_load_explicit(&p->neighbours[i]->progress, memory_order_acquire) < passes)
      sched_yield();  // pure spinning measured no faster (see TODO.md)
#endif
}

void __wator_process_sync_publish(WatorProcess* p, const i32 passes) {
#ifdef WATOR_SEQUENTIAL
  (void) p;
  (void) passes;
#else
  atomic_store_explicit(&p->progress, passes, memory_order_release);
#endif
}
