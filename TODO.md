# TODO

Delivery: ZIP by **December 13**, oral presentation December 15-18.

## Decisions

- **Dynamic load balancing: done, recut every 10 generations.** The
  assignment says efficient solutions "should be adaptive". Zones are cut
  by load (animals + 1 per tile, from the occupancy roots) at the start
  and every N generations; worker 0 waits for all, recuts, relinks the
  neighbours and releases them; no data moves. Measured (dev machine,
  plugged in, best of 3, 12 runs: 100x100, unbal01, unbal02, 200x200 at
  4/8/16 workers), speedup over static equal runs, geometric mean
  (worst / best):
  N=1 0.93 (0.62 / 1.02), N=5 1.00 (0.86 / 1.10), N=10 1.02
  (0.95 / 1.18), N=100 1.03 (0.92 / 1.24), N=1000 0.97 (0.90 / 1.02).
  N=10 has the mildest worst case and was ahead in an earlier session
  too; interleaved 5-run A/B vs static: 1-6% faster in 11 of 12 cases,
  200x200 at 16 workers 0.89-1.03x across sessions (noise). The gain is
  small because the waiting comes from short sub-steps, two sync points
  each, and 16 threads on 8 cores, not from the animals (static zones,
  16 workers: waits 21-54%, every zone has animals by gen 372).
  `make REBALANCE=0` keeps the zones static.

## To do

- [ ] Lab machine: build (`-Werror` with the lab gcc), `make test`, core
      count, then the final benchmark (commands in README, Performance):
      it rewrites `docs/results*.csv`, and recompiling the report updates
      its tables and speedup chart
- [ ] Report, after the lab run: replace the red TODO in Results (Setup)
      with the lab CPU / cores / gcc; check the Discussion paragraph and
      the row-strips vs tiles table and the recut table (dev machine;
      row strips = commit 1077509); it is at 5 pages, so anything added
      must replace something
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
- [x] Dynamic load balancing (`make REBALANCE=N`, default 10)
- [x] Larger worlds (`tools/genworld`, up to 2000x2000, 1-64
      threads): outputs identical to the row strips; recuts 2.4x / 2.0x
      faster than static zones at 8 / 16 threads on the unbalanced
      1000x1000, within 3% on the balanced worlds (report, larger worlds)

## Special builds

- `make STATS=1` (after `make clean`): per-worker work and wait times,
  tiles owned, neighbour count and first generation with animals,
  printed to stderr
- `make REBALANCE=N` (after `make clean`): recut every N generations,
  0 = static zones
- `make tsan`: tests under the thread sanitizer
