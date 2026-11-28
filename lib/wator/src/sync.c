// TODO(refactor): port to WatorProcess and add the pass-1 progress counter
// for the two-pass sub-step.

#define _POSIX_C_SOURCE 200809L

#include "wator_private.h"

#include <sched.h>

/*
  Window rule: to run sub-step s, each neighbour must have completed at
  least s sub-steps (so the cells I read are final). The neighbour applies
  the same rule to me, so it cannot overwrite what I am reading before I
  finish. Net effect: neighbours differ by at most one sub-step, and zones
  k apart can drift up to k sub-steps apart.
*/

/*
  TODO(refactor): Process -> WatorProcess. The two-pass sub-step needs a
  second counter (progress_pass1 in the report) or a progress that counts
  passes (2 per sub-step); add the field to struct wator_process and a
  wait/publish pair for it. With the two passes the read window is one
  cell, so the "at least two rows per zone" rule relaxes to one tile.
  With zones as runs of tiles (see the zone TODO in process.c) up / down
  no longer covers the neighbours: wait on the zone's neighbour list (the
  owners of adjacent tiles), or start with one barrier per pass and
  measure before writing the window version.
*/

/* ====================# PUBLIC #==================== */

void __wator_process_sync_wait(const Process* p, const i32 substep) {
  const Process* nb[2] = { p->up, p->down };

  for (i32 i = 0; i < 2; i++) {
    if (!nb[i])
      continue;
    while (atomic_load_explicit(&nb[i]->progress, memory_order_acquire) < substep)
      sched_yield();  // TODO: try pure spin / condvar and compare
  }
}

// Marks `substep` sub-steps as done for p.
void __wator_process_sync_publish(Process* p, const i32 substep) {
  atomic_store_explicit(&p->progress, substep, memory_order_release);
}
