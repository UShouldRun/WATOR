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
      count, then the final benchmark (commands in README, Performance):
      it rewrites `docs/results*.csv`, and recompiling the report updates
      its tables and speedup chart
- [ ] Report, after the lab run: replace the red TODO in Results (Setup)
      with the lab CPU / cores / gcc; check that the Discussion paragraph
      and the load-balancing numbers (dev machine) still hold; optionally
      redo the v1/v2 table on the lab (v1 = commit 9328565); it is at
      exactly 5 pages, so anything added must replace something
- [x] Sequential baseline: `ecosystem-seq` (`-DWATOR_SEQUENTIAL`)
- [x] Report cut to 5 pages; the bucket design is one "future work"
      paragraph (full design in `docs/bucket.typ`, `docs/dag.typ`)
- [x] Code cleanup: empty rebalance hook and unused params removed,
      `rules.c` in the house style
- [x] Speedup chart in the report (from the same CSVs)
- [ ] Before submitting: build once from the ZIP itself
      (`git archive -o wator.zip HEAD`, unzip, `make`)
- [ ] Optional: cheaper kernel (rock border instead of bounds checks,
      cheaper `% P`)

## Special builds

- `make STATS=1` (after `make clean`): per-worker work and wait times,
  rows owned and first generation with animals, printed to stderr
- `make tsan`: tests under the thread sanitizer
