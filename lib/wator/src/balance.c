#include "wator_private.h"

// ====================# PUBLIC #====================

// Total animals in p's zone, from animals_per_row.
i64 __balance_count_animals(const Process* p) {
  i64 total = 0;

  for (i32 r = p->row_begin; r < p->row_end; r++)
    total += p->animals_per_row[r];

  return total;
}
