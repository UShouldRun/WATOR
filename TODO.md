# TODO

Delivery: ZIP by **December 13**, oral presentation December 15-18.

## Open decisions

- **Dynamic load balancing: required or argued?** The assignment says
  efficient solutions "should be adaptive". Held for now; zones are
  static runs of tiles. With tiles it is cheap to add: a zone is only a
  slot range, so rebalancing rewrites `tile_begin/tile_end`, the tiles'
  `owner` and the neighbour lists, and moves no data (fill the parent
  tree from the tiles' occupancy roots, cut its prefix sum into T runs,
  behind a barrier). Data so far (`make STATS=1`, dev machine, Ryzen
  8-core/16-thread):
  - row strips (main, before the tiles): every 16-thread strip of the
    unbalanced inputs has animals by generation ~330 of 10 000 (~3%),
    so the animal imbalance is short-lived; waiting was 3-9% at 4
    threads and 30-44% at 16, on the balanced input too (short
    sub-steps, 2 threads per core), not from animal density;
  - tiles, unbal01 at 4 workers: waits 10-16% per worker, every zone
    has animals by generation ~270;
  - spinning instead of `sched_yield` in the sync wait changed nothing.

## To do

- [ ] Lab machine: build (`-Werror` with the lab gcc), `make test`, core
      count, then the final benchmark (commands in README, Performance):
      it rewrites `docs/results*.csv`, and recompiling the report updates
      its tables and speedup chart
- [ ] Report, after the lab run: replace the red TODO in Results (Setup)
      with the lab CPU / cores / gcc; check the Discussion paragraph and
      the row-strips vs tiles table (dev machine; row strips = commit
      1077509 on main); it is at 5 pages, so anything added must replace
      something
- [ ] Before submitting: build once from the ZIP itself
      (`git archive -o wator.zip HEAD`, unzip, `make`)
- [ ] Optional: tune `WATOR_TILES_MIN` (tile size) on the benchmark
- [ ] Optional: block-wide words (`u32` grid, `u64` claims per 4x4
      block, see report) instead of the byte layouts
- [x] Sequential baseline: `ecosystem-seq` (`-DWATOR_SEQUENTIAL`: no
      threads, no sync, no atomics)
- [x] Tiled world, quad trees and the claims kernel ported from the
      design (pass 1 choose, pass 2 solve, two publishes per sub-step);
      outputs identical to main on every example and on random worlds
- [x] Speedup chart in the report (from the same CSVs)

## Special builds

- `make STATS=1` (after `make clean`): per-worker work and wait times,
  tiles owned, neighbour count and first generation with animals,
  printed to stderr
- `make tsan`: tests under the thread sanitizer
