#include "wator_private.h"

/* ====================# PUBLIC #==================== */

/*
  Total animals in p's zone: the root of each of its tiles' occupancy
  trees. Zones are static runs of tiles; the report's load-balancing
  section explains why.
*/
i64 __wator_process_count_animals(const WatorProcess* p) {
  i64 total = 0;

  for (i32 slot = p->tile_begin; slot < p->tile_end; slot++)
    total += quadtree_total(&p->wator->tiling.tiles[slot].occupancy);

  return total;
}
