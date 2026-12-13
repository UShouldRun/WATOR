/*
  Random input world with the density of examples/input100x100: 1% rocks
  everywhere, 5% rabbits and 1% foxes overall. With TOP < 1 the same
  number of animals is packed into the top TOP fraction of the rows (an
  unbalanced world). The generator is seeded splitmix64, so a seed gives
  the same world on every machine.

  Usage: tools/genworld R C GEN SEED [TOP] > input
    e.g. tools/genworld 1000 1000 1000 2 0.2 > in1000_unbal
*/

#include <stdio.h>
#include <stdlib.h>

#include "utils.h"

/* ====================# RANDOM #==================== */

// splitmix64: add a constant, then mix the bits with shifts and multiplies.
static u64 __genworld_next(u64* state) {
  u64 z = (*state += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

// Uniform in [0, 1): the top 53 bits, the mantissa width of a double.
static f64 __genworld_uniform(u64* state) {
  return (f64)(__genworld_next(state) >> 11) * 0x1.0p-53;
}

/* ====================# WORLD #==================== */

/*
  Visits every cell in row-major order: prints its object when `print`,
  and returns the number of objects. Two calls with the same seed visit
  the same world, so the count can go in the header before the objects.
*/
static i64 __genworld_cells(const i32 R, const i32 C, const u64 seed, const f64 top, const bool print) {
  u64 state = seed;
  i64 n_objects = 0;

  for (i32 r = 0; r < R; r++)
    for (i32 c = 0; c < C; c++) {
      const f64 x = __genworld_uniform(&state);
      const f64 y = __genworld_uniform(&state) * top;  // packed rows are denser
      const char* name = x < 0.01           ? "ROCK"
                       : r >= top * R       ? NULL
                       : y < 0.05           ? "RABBIT"
                       : y < 0.06           ? "FOX"
                       :                      NULL;
      if (name == NULL)
        continue;

      n_objects++;
      if (print)
        printf("%s %d %d\n", name, r, c);
    }

  return n_objects;
}

i32 main(const i32 argc, const char* argv[]) {
  if (argc != 5 && argc != 6) {
    fprintf(stderr, "usage: %s R C GEN SEED [TOP] > input\n", argv[0]);
    return 1;
  }

  const i32
    R   = atoi(argv[1]),
    C   = atoi(argv[2]),
    GEN = atoi(argv[3]);
  const u64 seed = strtoull(argv[4], NULL, 10);
  const f64 top  = argc == 6 ? atof(argv[5]) : 1.0;

  if (R <= 0 || C <= 0 || GEN < 0 || !(top > 0.0 && top <= 1.0)) {
    fprintf(stderr, "%s: need R, C > 0, GEN >= 0 and 0 < TOP <= 1\n", argv[0]);
    return 1;
  }

  printf("3 20 10 %d %d %d %lld\n", GEN, R, C, (long long)__genworld_cells(R, C, seed, top, false));
  __genworld_cells(R, C, seed, top, true);

  return 0;
}
