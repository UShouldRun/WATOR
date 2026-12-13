#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "wator.h"
#include "wator_io.h"
#include "journal.h"

/*
  Usage: ecosystem [n_threads] [-i input] [-o output] [-b] [-c] [-v] [< input]

  The course run is `ecosystem n_threads < input > output`: text on stdin
  and stdout. The options are for the extra, larger worlds:
    n_threads  workers (default 1), also used to read and write
    -i input   read this file instead of stdin (text or binary, detected)
    -o output  write this file instead of stdout
    -b         write the binary format (wator_format.h) instead of text
    -c         convert only: read, write, no simulation
    -v         verbose: read / write times, with call sites
  The simulation time (I/O excluded) goes to stderr.
*/

static void __main_usage(const char* name) {
  JOURNAL_ERROR("usage: %s [n_threads] [-i input] [-o output] [-b] [-c] [-v] [< input]", name);
}

i32 main(const i32 argc, const char* argv[]) {
  i32  n_threads = 1;
  const char* in_path  = NULL;
  const char* out_path = NULL;
  bool binary = false, convert = false, verbose = false, bad = false;

  for (i32 i = 1; i < argc; i++) {
    const char* a = argv[i];
    if      (strcmp(a, "-i") == 0 && i + 1 < argc) in_path  = argv[++i];
    else if (strcmp(a, "-o") == 0 && i + 1 < argc) out_path = argv[++i];
    else if (strcmp(a, "-b") == 0) binary  = true;
    else if (strcmp(a, "-c") == 0) convert = true;
    else if (strcmp(a, "-v") == 0) verbose = true;
    else {
      char* end;
      const i64 v = strtoll(a, &end, 10);
      if (end == a || *end != '\0' || v < 1 || v > 1 << 20)
        bad = true;  // not a whole, positive number
      else
        n_threads = (i32)v;
    }
  }

  if (!journal_init(verbose)) {
    fprintf(stderr, "ecosystem: cannot create the journal\n");
    return 1;
  }

  if (bad || n_threads < 1) {
    __main_usage(argv[0]);
    journal_destroy();
    return 1;
  }

  i32 status = 1;
  Wator* w = wator_create();
  if (w == NULL) {
    JOURNAL_FATAL("cannot allocate the world");
    goto done;
  }

  if (!wator_io_read(w, in_path, n_threads))
    goto done;

  journal_flush();

  if (!convert) {
    struct timespec t_start, t_end;
    clock_gettime(CLOCK_MONOTONIC, &t_start);

    if (!wator_run(w, n_threads)) {
      JOURNAL_FATAL("the simulation failed (out of memory or threads)");
      goto done;
    }

    clock_gettime(CLOCK_MONOTONIC, &t_end);
    const f64 elapsed_ms =
      (f64)(t_end.tv_sec - t_start.tv_sec) * 1e3 +
      (f64)(t_end.tv_nsec - t_start.tv_nsec) / 1e6;

    // Read by tools/bench.sh and tools/lab_bench.sh: keep the wording.
    fprintf(stderr, "simulation time: %.3f ms\n", elapsed_ms);
  }

  if (!wator_io_write(w, out_path, binary ? WATOR_IO_BINARY : WATOR_IO_TEXT, n_threads))
    goto done;

  status = 0;

done:
  wator_destroy(w);
  journal_destroy();

  return status;
}
