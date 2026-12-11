#include "wator_private.h"

#include <string.h>

// ====================# PRIVATE #====================

// Clockwise from north: N, E, S, W.
static const i32 drow[4] = { -1, 0, 1,  0 };
static const i32 dcol[4] = {  0, 1, 0, -1 };

enum {
  DIR_STAY = -1,
  DIR_DIE  = -2,
};

static inline bool __rules_in_grid(const World* w, const i32 r, const i32 c) {
  return r >= 0 && r < w->s_rows && c >= 0 && c < w->s_cols;
}

static inline Cell __rules_get(const World* w, const Cell* g, const i32 r, const i32 c) {
  return g[(i64) r * w->s_cols + c];
}

static inline u8 __rules_age_inc(const u8 age) {
  return age < 255 ? age + 1 : 255;
}

// Where does the animal of species `species` (WATOR_RABBIT or WATOR_FOX) at
// (row, col) go in generation `gen`? Returns 0..3 (index into drow/dcol),
// DIR_STAY when it has nowhere to go, or DIR_DIE for a fox that starves.
//   rabbit: moves to an empty neighbour
//   fox:    moves to a rabbit neighbour if any; else starves if too hungry;
//           else moves to an empty neighbour
static i32 __rules_animal_dir(
  const World* w,   const Cell* src,
  const i32    row, const i32   col,
  const i32    gen, const u8    species
) {
  i32 rabbit[4], empty[4], n_rabbit = 0, n_empty = 0;

  for (i32 dir = 0; dir < 4; dir++) {
    i32 rrow = row + drow[dir], ccol = col + dcol[dir];

    if (!__rules_in_grid(w, rrow, ccol))
      continue;

    u8 t = __rules_get(w, src, rrow, ccol).type;
    if (t == WATOR_EMPTY)
      empty[n_empty++] = dir;
    else if (t == WATOR_RABBIT && species == WATOR_FOX)
      rabbit[n_rabbit++] = dir;
  }

  const i32* pool = empty;
  i32 P = n_empty;
  if (species == WATOR_FOX) {
    if (n_rabbit > 0) {
      pool = rabbit;
      P = n_rabbit;

    } else if (__rules_get(w, src, row, col).food_age >= w->p.s_gen_food_foxes - 1) {
      // starves after not finding a rabbit, before trying to move
      return DIR_DIE;
    }
  }

  return P > 0 ? pool[(gen + row + col) % P] : DIR_STAY;
}

// Direction stored by pass 1 for the animal at (row, col); row must be in
// [row_begin - 1, row_end + 1).
static inline i8* __rules_dir_at(const Process* p, const i32 row, const i32 col) {
  return &p->dirs[(i64) (row - p->row_begin + 1) * p->world->s_cols + col];
}

// Pass 1: stores the direction of every animal of `species` in p's zone and
// in the 1-row halo around it. The halo duplicates the neighbours' work so
// that pass 2 needs no extra sync: it reads src up to 2 rows out, the same
// window as before.
static void __rules_choose(
  Process*    p,
  const i32   gen, const u8 species,
  const Cell* src
) {
  const World* w = p->world;
  i32 r0 = p->row_begin > 0 ? p->row_begin - 1 : 0,
      r1 = p->row_end < w->s_rows ? p->row_end + 1 : w->s_rows;

  for (i32 row = r0; row < r1; row++) {
    // Own row with nobody to move: pass 2 never reads its dirs.
    bool own = row >= p->row_begin && row < p->row_end;
    if (own && p->animals_per_row[row] == 0)
      continue;

    for (i32 col = 0; col < w->s_cols; col++)
      if (__rules_get(w, src, row, col).type == species)
        *__rules_dir_at(p, row, col) = (i8) __rules_animal_dir(w, src, row, col, gen, species);
  }
}

// Pass 2: new content of cell (row, col) after the sub-step of species
// `species`. A cell looks at who could end up in it, using only src and the
// directions of pass 1, so every worker can write only its own zone.
static Cell __rules_cell_update(
  const Process* p,   const Cell* src,
  const i32      row, const i32   col,
  const u8       species
) {
  const World* w = p->world;
  i32 PG = species == WATOR_RABBIT ? w->p.s_gen_proc_rabbits : w->p.s_gen_proc_foxes;

  Cell cur = __rules_get(w, src, row, col);

  // The cell holds an animal of this species: it leaves, stays or dies.
  if (cur.type == species) {
    i32 dir = *__rules_dir_at(p, row, col);

    if (dir == DIR_DIE)
      return CELL_EMPTY;

    // Stuck: stays and keeps ageing (a stuck fox gets hungrier).
    if (dir == DIR_STAY)
      return (Cell) {
        .type     = species,
        .proc_age = __rules_age_inc(cur.proc_age),
        .food_age = species == WATOR_FOX ? cur.food_age + 1 : 0,
      };

    // Moved away and procreated: a newborn is left behind.
    if (cur.proc_age >= PG)
      return (Cell) { .type = species, .proc_age = 0, .food_age = 0 };

    return CELL_EMPTY;
  }

  // The cell can receive this species: it is empty, or (for foxes) holds a
  // rabbit to eat. Neighbours of this species that chose to move here
  // compete for the cell: the oldest procreation age after the move wins,
  // ties go to the least hungry fox.
  if (cur.type == WATOR_EMPTY || (species == WATOR_FOX && cur.type == WATOR_RABBIT)) {
    i32 best_age = -1, best_food = 0;

    for (i32 dir = 0; dir < 4; dir++) {
      i32 qrow = row + drow[dir], qcol = col + dcol[dir];

      if (!__rules_in_grid(w, qrow, qcol))
        continue;

      Cell q = __rules_get(w, src, qrow, qcol);
      if (q.type != species)
        continue;

      // q reaches (row, col) iff it moves in the opposite direction of dir.
      if (*__rules_dir_at(p, qrow, qcol) != ((dir + 2) & 3))
        continue;

      // A fox that lands on a rabbit eats it; otherwise it is one
      // generation hungrier.
      i32 food = species != WATOR_FOX        ? 0
               : cur.type == WATOR_RABBIT    ? 0
               :                               q.food_age + 1;

      // Compare the age the animal will have *after* moving. An animal that
      // is procreating resets to 0, so it competes as a newborn: the one it
      // leaves behind and the one that arrives are both age 0.
      i32 age = q.proc_age >= PG ? 0 : __rules_age_inc(q.proc_age);
      if (age > best_age || (age == best_age && food < best_food)) {
        best_age  = age;
        best_food = food;
      }
    }

    // Nobody arrives: unchanged.
    if (best_age < 0)
      return cur;

    return (Cell) {
      .type     = species,
      .proc_age = (u8) best_age,
      .food_age = (u16) best_food,
    };
  }

  // Rocks, and the other species: untouched.
  return cur;
}

// Sub-step of species `species` for generation `gen`: reads src, writes only
// the rows [row_begin, row_end) of dst. Reads reach up to 2 rows into the
// neighbouring zones (a neighbour animal's choice depends on its own
// neighbours), so every zone needs at least 2 rows.
//
// animals_per_row[r] is kept equal to the number of animals in row r of the
// result (saturating at 255); a row is copied as-is when rows r - 1, r and
// r + 1 of src (all inside the zone) had no animals.
static void __rules_substep(
  Process*    p,
  const i32   gen, const u8 species,
  const Cell* src, Cell*    dst
) {
  const World* w = p->world;

  __rules_choose(p, gen, species, src);

  // src animal counts of rows r - 1 and r (animals_per_row[r - 1] has
  // already been overwritten with the result).
  u8 prev_src = 0,
     cur_src  = 0;

  for (i32 row = p->row_begin; row < p->row_end; prev_src = cur_src, row++) {
    u8 next_src = row + 1 < p->row_end ? p->animals_per_row[row + 1] : 0;

    cur_src = p->animals_per_row[row];

    // animals_per_row[row] is already 0 for a copied row.
    bool interior = row > p->row_begin && row < p->row_end - 1;
    if (interior && prev_src == 0 && cur_src == 0 && next_src == 0) {
      i64 s_row = (i64) row * w->s_cols;
      memcpy(&dst[s_row], &src[s_row], (i64) w->s_cols * sizeof(Cell));
      continue;
    }

    i32 n_animals = 0;

    for (i32 col = 0; col < w->s_cols; col++) {
      Cell out = __rules_cell_update(p, src, row, col, species);
      dst[(i64) row * w->s_cols + col] = out;

      n_animals += out.type == WATOR_RABBIT || out.type == WATOR_FOX;
    }

    p->animals_per_row[row] = n_animals > 255 ? 255 : (u8) n_animals;
  }
}

// ====================# PUBLIC #====================

void __rules_rabbit_substep(Process* p, const i32 gen, const Cell* src, Cell* dst) {
  __rules_substep(p, gen, WATOR_RABBIT, src, dst);
}

void __rules_fox_substep(Process* p, const i32 gen, const Cell* src, Cell* dst) {
  __rules_substep(p, gen, WATOR_FOX, src, dst);
}
