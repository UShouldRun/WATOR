/*
  TODO(refactor): port to WatorProcess; count animals from the occupancy
  tree instead of animals_per_row; zones as runs of tile slots.
  QuadTree (lib/quadtree) is not implemented yet.
*/

#include "wator_private.h"

/* ====================# PUBLIC #==================== */

/*
  Total animals in p's zone, from animals_per_row.

  TODO(refactor): Process -> WatorProcess. animals_per_row is gone: the
  zone's count is the sum of the parent tree's leaves over its tile slots
  (each leaf = the root of that tile's occupancy tree). Depends on
  QuadTree, not implemented yet.
*/
i64 __wator_process_count_animals(const Process* p) {
  i64 total = 0;

  for (i32 r = p->row_begin; r < p->row_end; r++)
    total += p->animals_per_row[r];

  return total;
}

/*
  Barrier hook, called every s_rebalance_every generations: count animals
  per worker and, if the imbalance is large, resize the zones and move the
  animals_per_row data.

  TODO(tiles): after the barrier, rebuild the parent tree from the tiles'
  occupancy roots, walk its leaves in Morton order (slot order) with a
  running sum, and cut it into s_threads runs of ~total / s_threads
  animals: O(s_tiles). Nothing moves in memory, a zone is just its slot
  range; then recompute the neighbour lists (process.c).
*/
void __wator_process_rebalance(Process* procs, const i32 s_threads) {
  /*
    TODO: barrier across all workers, compare __wator_process_count_animals()
          per worker, and if the discrepancy is large shift the zone
          boundaries (row_begin / row_end), moving animals_per_row data
          and keeping the buffers consistent with the new ownership.
  */
  (void) procs;
  (void) s_threads;
}
