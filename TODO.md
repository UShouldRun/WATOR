# TODO

Delivery: ZIP by **December 13**, oral presentation December 15-18.

## Open decisions

- **Dynamic load balancing: required or argued?** The assignment says
  efficient solutions "should be adaptive". Held for now. Data so far
  (`make STATS=1`, 100x100, 8-core/16-thread Ryzen, dev machine):
  - unbalanced inputs start with every animal in rows 0-19, but every
    16-thread strip has animals by generation ~330 of 10 000 (~3%), so
    the animal imbalance is short-lived;
  - waiting is 3-9% of a worker's time at 4 threads and ~30-44% at 16
    threads, **on the balanced input too**: it comes from 100 rows / 16
    = 6 or 7 rows per strip (the 7-row workers wait least), from short
    sub-steps (~35 us) and from 2 threads per core, not from animal
    density;
  - spinning instead of `sched_yield` in `__sync_wait` changes nothing.

## To do

- [ ] Lab machine: build (`-Werror` with the lab gcc), `make test`, core
      count, then the final benchmark (`tools/bench.sh`) for v1 (commit
      9328565) and the current version
- [ ] Sequential baseline: say T = 1 is the sequential run, or add a
      separate build without threads and atomics
- [ ] Report: cut to 5 pages, fill Results with the lab numbers, add
      difficulties; the bucket design becomes one "future work" paragraph
- [ ] Packaging: zip with sources, makefile and report.pdf; check it
      builds from a clean unzip on the lab machine
- [ ] Optional: cheaper kernel (rock border instead of bounds checks,
      cheaper `% P`)

## Special builds

- `make STATS=1` (after `make clean`): per-worker work and wait times,
  rows owned and first generation with animals, printed to stderr
- `make tsan`: tests under the thread sanitizer
