#define _POSIX_C_SOURCE 200809L

#include "wator_private.h"

#include <sched.h>

// Window rule: to run sub-step s, each neighbour must have completed at
// least s sub-steps (so the cells I read are final). The neighbour applies
// the same rule to me, so it cannot overwrite what I am reading before I
// finish. Net effect: neighbours differ by at most one sub-step, and zones
// k apart can drift up to k sub-steps apart.
// ====================# PUBLIC #====================

// The sequential build (WATOR_SEQUENTIAL) has one worker and nothing to
// wait for: both calls compile to nothing, so it runs no atomic at all.
void __sync_wait(const Process* p, const i32 substep) {
#ifdef WATOR_SEQUENTIAL
  (void) p;
  (void) substep;
#else
  const Process* nb[2] = { p->up, p->down };

  for (i32 i = 0; i < 2; i++) {
    if (!nb[i])
      continue;
    while (atomic_load_explicit(&nb[i]->progress, memory_order_acquire) < substep)
      sched_yield();  // pure spinning measured no faster (see TODO.md)
  }
#endif
}

// Marks `substep` sub-steps as done for p.
void __sync_publish(Process* p, const i32 substep) {
#ifdef WATOR_SEQUENTIAL
  (void) p;
  (void) substep;
#else
  atomic_store_explicit(&p->progress, substep, memory_order_release);
#endif
}
