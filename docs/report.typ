// The project report (at most 5 pages). Build:
//   typst compile docs/report.typ
// The Results tables and chart are read from docs/results.csv and
// docs/results-seq.csv, written by tools/bench.sh (see the Results
// section), so re-running the benchmark and recompiling updates them.
// The long design version of this report and the row-strip kernels are in
// the git history (branches feature/bucket-grid and main).

#import "template.typ": report, note-box, todo

#show: report.with(
  title: "Ecosystem Simulation",
  subtitle: "Foxes and rabbits on a shared-memory Wa-Tor world",
  authors: (
    (name: "António Lanção",    id: "up202205416"),
    (name: "David Sá",          id: "up202303580"),
    (name: "Henrique Teixeira", id: "up202306640"),
  ),
  course: "Parallel Computing 2026/27",
  institution: "Faculty of Sciences · University of Porto",
  abstract: [
    We simulate foxes, rabbits and rocks on a grid of $R$ rows and $C$
    columns for `N_GEN` generations with pthreads. The world is stored as square tiles in Z
    (Morton) order, indexed by quad trees, so the work follows the animals
    rather than the area. Each sub-step has two passes: every animal
    _chooses_ its move and claims its destination, then every claimed cell
    _solves_ its conflict. Workers own compact runs of tiles, recut by load
    every 10 generations, and otherwise wait only for the owners of
    adjacent tiles. We report
    times and speedups for 1--16 workers against a sequential build of the
    same code.
  ],
)

= The problem and the approach

Each generation moves the rabbits first and the foxes second. In generation $G$,
an animal at row $X$, column $Y$ numbers the $P$ neighbours it may move to
$0..P-1$ clockwise from north and picks $(G + X + Y) mod P$; a fox prefers a cell with a rabbit, and starves
_before_ trying an empty cell. An animal old enough to procreate that moves
leaves a newborn behind. All animals of a species move at the same time:
when several reach one cell, the oldest procreation age wins (ties: the
least hungry fox), comparing the age _after_ the move, so a procreating
animal competes as a newborn; the losers disappear.

Because the moves are simultaneous, the next world must not depend on the
order in which cells are visited. We compute it into a second buffer: one
generation is two *sub-steps* (rabbits, then foxes); sub-step $s$ reads
`world[s & 1]` and writes `world[(s + 1) & 1]`. Sub-steps are a strict
chain; inside one, the work is split in two passes:

+ *Choose*: each animal of the moving species picks its direction from the
  old world. What happens to its _own_ cell does not depend on the other
  movers -- it stays (and ages), starves, or leaves the cell empty or with
  a newborn -- so the animal writes it at once, and records its move as a
  bit in its destination's *claim* nibble.
+ *Solve*: each claimed cell reads its claimants (at most four, its
  neighbours) from the old world and writes the winner.

Both passes read the old world at distance 1, and every cell of the new
world has exactly one writer. That is the parallelism, and it fixes the
synchronisation: a solve needs the neighbours' chooses, nothing more.

= Algorithm and implementation

== Data structures

The world is cut into square tiles of $2^t times 2^t$ cells, with $t$ the
largest value in $2..7$ that still gives at least 64 tiles (a few per
worker at 16 workers): $t = 3$ for $100 times 100$, $t = 4$ for
$200 times 200$. Only the edge tiles are padded, so there are
$k = ceil(R\/2^t) dot ceil(C\/2^t)$ tiles. Inside a tile, cells are in Z
order: the local index of the cell at row $"lrow"$, column $"lcol"$ of its
tile interleaves their bits
(row at the odd positions), so a $2 times 2$ quad is 4 consecutive cells
and a $4 times 4$ block 16. Each tile is a struct of arrays:

```c
struct wator_world {            // WatorWorld: one side of the double buffer
  u8  *grid;                    // 2 bits per cell, 4 cells (one quad) per byte
  u16 *proc_age, *food_age;     // ages, by local index
};
struct wator_tile {             // WatorTile: one 2^t x 2^t tile
  i32 trow, tcol, slot, owner;  // position, Morton rank, owning worker
  WatorWorld world[2];          // sub-step s: world[s & 1] -> world[(s+1) & 1]
  u8* claims;                   // 4 claim bits per cell, 2 cells per byte
  QuadTree occupancy,           // animals per 4x4 block
           claims_tree;         // claimed cells per 4x4 block
  i32 neighbour[4];             // slots of the N, E, S, W tiles, -1 at the edge
};
struct wator_process {          // WatorProcess: one worker
  i32 tile_begin, tile_end;     // owns slots [tile_begin, tile_end)
  _Atomic i32 progress;         // passes completed, read by neighbours
  struct wator_process** neighbours;  // owners of adjacent tiles
};
```

Tiles are stored in the Morton order of the tile grid (their *slot*), and
everything -- tiles, slot table, all arrays -- lives in one 64-byte-aligned
allocation, each tile's arrays contiguous and padded to a cache line. A
`QuadTree` (a small library, `libquadtree`) is a flat array of `u32` counts,
children of node $i$ at $4i + 1..4i + 4$, leaves in Z order; a node with 0
has nothing below it. Neighbour indices inside a tile need no decoding: one
coordinate of a Morton index is stepped by filling the other coordinate's
bits so the carry (or borrow) runs through them. The code is a library
(`libwator`: `wator_world.c` for the layout, `wator_rules.c` for the kernel,
`wator_process.c` for the workers, `wator_sync.c`, `wator_balance.c`;
`libwator_io` for the text and binary I/O; `libjournal` for the log)
behind `src/main.c`.

== The kernel

*Pass 1, choose* (`__wator_process_choose`), per tile of the zone: copy
the 2-bit grid to the new buffer (rocks, empty cells and the other species
carry over), then descend the occupancy tree, visiting only blocks with
animals. An animal of the other species just copies its ages; one of the
moving species reads its four neighbours, picks its direction and writes
its own cell. A mover sets the bit $d$ of its direction (N, E, S or W) in its
destination's nibble with an
atomic `fetch_or` (the destination may be in a neighbour's tile); if the
nibble was empty, it is the cell's first claim and also increments the
destination block's leaf of the claims tree, so pass 2 can find it.

*Pass 2, solve* (`__wator_process_solve`): descend the claims tree,
visiting only blocks with claims; each claimed cell takes the winner of
its claimants, then the block's claim bytes and the tree are cleared. Both
passes keep the occupancy tree current (a departure or a death subtracts
one, an arrival on an empty cell adds one), so the next pass 1 skips the
empty blocks again. All writes except the claims stay in the worker's own
tiles, so the grid and the ages need no atomics.

*Earlier versions.* The first two kernels used row strips and a 4-byte
`Cell` per cell: v1 _pulled_ -- each cell recomputed the moves of its four
neighbours, up to five direction computations per animal; v2 chose each
move once into a per-worker array (with a 1-row halo recomputed locally)
and was 1.2--1.5#sym.times faster. Both cost $O(R dot C)$ per sub-step.
The tiled kernel costs $O(A dot log_4 (R C))$ for $A$ animals, and produces
the same output (@versions).

== Division of work and synchronisation

$T$ workers own runs of slots of about equal load
(`__wator_process_assign_zones`, see Load balancing); a run in Morton
order is a compact 2-D region with a short boundary. A worker's
*neighbours* are the owners of the tiles N, E, S and W of its own -- only
they share cells within distance 1 with it. Each worker publishes the
number of passes it has completed (`__wator_process_sync_publish`, release
store) and, before pass $n$ ($2s$ = choose, $2s + 1$ = solve of sub-step
$s$), waits until every neighbour has completed $n$ passes
(`__wator_process_sync_wait`, acquire loads, `sched_yield` while waiting):

- before choose $s$: the neighbours finished sub-step $s - 1$, so the old
  cells read are final, nobody still reads the buffer about to be
  overwritten, and the claims were cleared;
- before solve $s$: every claim on the worker's cells is in;
- a neighbour cannot start sub-step $s + 1$ (overwriting the old world)
  before this worker finishes solve $s$, by the same rule.

Between recuts there is no global barrier: neighbours differ by at most
one pass and distant zones drift further apart (@workers). `wator_run` caps $T$ at the
tile count, so every zone has a tile.

#figure(
  image("workers.svg", width: 92%),
  caption: [Three workers, two generations. $R(i, s)$ / $F(i, s)$: worker
    $i$ running a rabbit / fox sub-step (two passes). Dashed: a worker
    waits only for its neighbours.],
) <workers>

*Sequential baseline.* `make` also builds `ecosystem-seq`: the same
sources compiled with `-DWATOR_SEQUENTIAL`, which uses one worker over all
the tiles, never creates a thread, compiles the synchronisation to nothing
and the atomics to plain read-modify-writes. With one worker, `ecosystem`
runs that same worker on the calling thread.

== Load balancing

A tile's load is its animal count plus one (the grid copy and the tree
walk), read from the root of its occupancy tree. The zones are cut by
walking the slots with a running sum and ending run $i$ where the sum
passes $(i + 1)\/T$ of the total, keeping at least one tile per run. The
cut is made at the start and again every $N$ generations
(`__wator_process_rebalance`): worker 0 waits until every worker has
finished the generation, recuts and rebuilds the neighbour lists, and
releases the others. A recut moves no data -- a zone is only a slot
range and a tile's `owner` -- so it costs one pass over the $k$ tiles
plus one global wait.

#figure(
  table(
    columns: 6,
    align: (left,) + (right,) * 5,
    [recut every $N$ gen.], [1], [5], [10], [100], [1000],
    [mean speedup], [0.93], [1.00], [1.02], [1.03], [0.97],
    [worst / best], [0.62 / 1.02], [0.86 / 1.10], [0.95 / 1.18], [0.92 / 1.24], [0.90 / 1.02],
  ),
  caption: [Speedup of recutting over static equal runs: 100x100,
    unbal01, unbal02 (the two unbalanced 100x100 course inputs) and 200x200 at 4, 8 and 16 workers (geometric mean
    of the 12 runs, best of 3 each).],
) <rebalance>

@rebalance shows the trade-off. Recutting every generation pays a global
wait 10 000 times and loses up to 38%; recutting rarely is worse than
not recutting, because the first cut packs the zones around the
starting animals, which spread within a few hundred generations (with
static zones, every one of 16 zones has animals by generation 372 of
10 000). $N = 10$ has the mildest worst case and was ahead in an earlier
session too; in a direct comparison, alternating the two builds over 5
runs each, it was 1--6% faster than static zones in 11 of the 12 cases
(200x200 at 16 workers varied between 0.89 and 1.03#sym.times across
sessions). It is the default (`make REBALANCE=N` changes it, 0 keeps
the zones static).

The gain is small because the imbalance is not where the time goes:
with static zones, at 16 workers each worker waits 21--51% of its time
on unbal01 and 22--54% on the balanced input. The sub-steps are short
(tens of µs), each costs two synchronisation points, and our machine has
8 cores for 16 threads; recutting cannot remove that.

== Correctness

The test program (`make test`, also under ThreadSanitizer with
`make tsan`) checks the course example, the quad tree, the tile layout and
zones (equal and weighted cuts), and compares every generation (types,
ages and occupancy counts)
against an independent row-major "push" reference on 1500 random worlds:
tall, wide, padded edge tiles, random ages and worker counts. A fuzz run
compared 300 random inputs against the row-strip version, byte for byte,
and the test program checks that every worker count, with and without
recuts, prints the same world.
`tools/bench.sh` diffs every run against the reference outputs.

= Results

#let par-rows = csv("results.csv", row-type: dictionary)
#let seq-rows = csv("results-seq.csv", row-type: dictionary)
#let cases = ("20x20", "100x100", "100x100_unbal01", "100x100_unbal02", "200x200")
#let labels = ("20x20", "100x100", "unbal01", "unbal02", "200x200")
#let threads = ("1", "2", "4", "8", "16")
#let ms(rows, c, t) = {
  let r = rows.filter(x => x.case == c and x.threads == t)
  if r.len() == 0 { none } else { float(r.first().min_ms) }
}
// x rounded to d decimals, trailing zeros kept (str(5.0) would give "5")
#let fixed(x, d) = {
  let s = str(calc.round(x, digits: d))
  if d == 0 { return s }
  let parts = s.split(".")
  let frac = if parts.len() > 1 { parts.at(1) } else { "" }
  parts.at(0) + "." + frac + "0" * (d - frac.len())
}
#let fmt-ms(x) = if x == none { [--] } else if x < 100 { fixed(x, 1) } else { fixed(x, 0) }
#let fmt-x(x) = fixed(x, 2)

// Speedup against the sequential build, one line per input, plus the
// ideal line. Workers are evenly spaced (1, 2, 4, 8, 16). Colours: the
// first four categorical slots of the dataviz reference palette, in fixed
// order (validated: CVD and normal-vision separation pass; contrast is
// below 3:1, so every line carries a direct label and Table 2 holds the
// numbers).
#let speedup-chart(series) = {
  let W = 250pt          // plot width
  let H = 140pt          // plot height
  let L = 24pt           // left margin (y ticks)
  let T = 14pt           // top margin (y title)
  let B = 26pt           // bottom margin (x ticks + title)
  let R = 96pt           // right margin (end labels)
  let ymax = 16
  let ink = luma(25)
  let ink2 = luma(105)
  let grid-ink = luma(225)
  let n = threads.len()
  let xs = range(n).map(i => L + i * W / (n - 1))
  let ypos(v) = T + H - v / ymax * H

  // End labels, pushed apart top-down so close lines stay readable.
  let ends = series.map(s => (s.at(0), s.at(1), s.at(2).last()))
  ends = ends.sorted(key: e => -e.at(2))
  let label-ys = ()
  for e in ends {
    let y = ypos(e.at(2))
    if label-ys.len() > 0 { y = calc.max(y, label-ys.last() + 10pt) }
    label-ys.push(y)
  }

  block(width: L + W + R, height: T + H + B, {
    // Grid and y ticks.
    for v in (0, 4, 8, 12, 16) {
      place(top + left, line(start: (L, ypos(v)), end: (L + W, ypos(v)), stroke: 0.4pt + grid-ink))
      place(top + left, dy: ypos(v) - 4pt, box(width: L - 5pt, align(right, text(7.5pt, fill: ink2, str(v)))))
    }
    place(top + left, dx: 0pt, dy: 0pt, text(7.5pt, fill: ink2)[speedup])
    // Legend: the end labels of close lines sit near each other.
    place(top + left, dx: L + 40pt, dy: -1pt, stack(dir: ltr, spacing: 10pt,
      ..series.map(((name, colour, vals)) => [
        #box(baseline: -2.6pt, line(length: 10pt, stroke: 1.5pt + colour))#h(3pt)#text(7.5pt, fill: ink, name)
      ]),
      [#box(baseline: -2.6pt, line(length: 10pt, stroke: (paint: ink2, thickness: 0.8pt, dash: (3pt, 2pt))))#h(3pt)#text(7.5pt, fill: ink, [ideal])],
    ))
    // x ticks.
    for (i, t) in threads.enumerate() {
      place(top + left, dx: xs.at(i) - 10pt, dy: T + H + 4pt, box(width: 20pt, align(center, text(7.5pt, fill: ink2, t))))
    }
    place(top + left, dx: L, dy: T + H + 15pt, box(width: W, align(center, text(7.5pt, fill: ink2)[workers])))

    // Ideal speedup: reference line, dashed, secondary ink.
    for i in range(n - 1) {
      place(top + left, line(
        start: (xs.at(i), ypos(int(threads.at(i)))),
        end: (xs.at(i + 1), ypos(int(threads.at(i + 1)))),
        stroke: (paint: ink2, thickness: 0.8pt, dash: (3pt, 2pt)),
      ))
    }
    place(top + left, dx: xs.last() - 30pt, dy: ypos(16) - 2pt, text(7.5pt, fill: ink2)[ideal])

    // Series lines, then markers with a surface ring.
    for (name, colour, vals) in series {
      for i in range(n - 1) {
        place(top + left, line(start: (xs.at(i), ypos(vals.at(i))), end: (xs.at(i + 1), ypos(vals.at(i + 1))), stroke: 1.3pt + colour))
      }
    }
    for (name, colour, vals) in series {
      for i in range(n) {
        place(top + left, dx: xs.at(i) - 2.6pt, dy: ypos(vals.at(i)) - 2.6pt, circle(radius: 2.6pt, fill: colour, stroke: 0.8pt + white))
      }
    }

    // Direct labels with leader lines, in text ink.
    for (k, e) in ends.enumerate() {
      let (name, colour, v) = e
      let x0 = xs.last() + 5pt
      let ly = label-ys.at(k)
      place(top + left, line(start: (x0, ypos(v)), end: (x0 + 9pt, ly), stroke: 0.5pt + colour))
      place(top + left, dx: x0 + 11pt, dy: ly - 4pt, text(7.5pt, fill: ink)[#name #h(2pt) #text(fill: ink2)[#fixed(v, 1)#sym.times]])
    }
  })
}

#let chart-cases = (
  ("20x20",           "20x20",   rgb("#257de0")),
  ("100x100",         "100x100", rgb("#f47230")),
  ("100x100_unbal01", "unbal01", rgb("#00b894")),
  ("200x200",         "200x200", rgb("#f2a600")),
)
#let chart-series = chart-cases.map(((c, label, colour)) => {
  let s = ms(seq-rows, c, "1")
  let vals = threads.map(t => ms(par-rows, c, t))
  if s == none or vals.any(v => v == none) { none } else { (label, colour, vals.map(v => s / v)) }
}).filter(x => x != none)

*Setup.* #todo[lab machine: CPU, cores, gcc version] Times are the
simulation only (`clock_gettime` around `wator_run`, input and output
excluded), best of 3 runs, all outputs identical to the references. The 5x5 and 10x10 inputs run in under 1 ms and are omitted.

#figure(
  speedup-chart(chart-series),
  caption: [Speedup against the sequential build (`ecosystem-seq`); unbal02
    is in Table 2. Dashed: ideal speedup.],
) <chart>

#figure(
  table(
    columns: 6,
    align: (left,) + (right,) * 5,
    [workers], ..labels,
    [seq], ..cases.map(c => fmt-ms(ms(seq-rows, c, "1"))),
    ..threads.map(t => ([#t], ..cases.map(c => fmt-ms(ms(par-rows, c, t))))).flatten(),
  ),
  caption: [Execution time (ms). "seq" is `ecosystem-seq`.],
) <times>

#figure(
  table(
    columns: 6,
    align: (left,) + (right,) * 5,
    [workers], ..labels,
    ..threads.map(t => ([#t], ..cases.map(c => {
      let s = ms(seq-rows, c, "1")
      let one = ms(par-rows, c, "1")
      let x = ms(par-rows, c, t)
      if s == none or one == none or x == none { [--] } else [#fmt-x(s / x) / #fmt-x(one / x)]
    }))).flatten(),
  ),
  caption: [Speedup against the sequential build / against 1 worker.],
) <speedups>

#grid(
  columns: (1.15fr, 1fr),
  column-gutter: 10pt,
  [#figure(
    table(
      columns: 5,
      align: (left, right, right, right, right),
      [case], [workers], [strips], [tiles], [ratio],
      [100x100], [1], [4362], [3995], [1.09],
      [100x100], [16], [558], [513], [1.09],
      [unbal01], [1], [3655], [2962], [1.23],
      [unbal01], [16], [508], [425], [1.20],
      [200x200], [1], [16774], [15072], [1.11],
      [200x200], [16], [1958], [2049], [0.96],
    ),
    caption: [Row strips (v2) against tiles with static zones, ms,
      best of 3; ratio = strips / tiles.],
  ) <versions>],
  [#figure(
    table(
      columns: 4,
      align: (left,) + (right,) * 3,
      [workers], [16], [32], [64],
      [100x100],          [527],  [1033], [965],
      [unbal01],          [398],  [733],  [794],
      [200x200],          [1883], [2824], [2389],
      [1000², balanced],  [3006], [4240], [3577],
      [1000², top 20%],   [1483], [2090], [2367],
      [2000², balanced],  [3798], [5089], [4473],
    ),
    caption: [Past the 16 hardware threads, ms (assignment inputs
      best of 3, larger worlds one run).],
  ) <oversub>],
)

#figure(
  table(
    columns: 7,
    align: (left,) + (right,) * 6,
    [world], [seq], [8 static], [8 recut], [16 static], [16 recut], [strips 16],
    [1000², balanced], [27173], [3802], [3859], [2868], [2963], [4021],
    [1000², top 20%],  [9530],  [3882], [1620], [3033], [1485], [3949],
    [2000², balanced], [34698], [4878], [4795], [3710], [3720], [4536],
  ),
  caption: [Larger worlds from `tools/genworld` (1000² for 1000
    generations, seeds 1 and 2; 2000² for 300, seed 3), ms, best of 3
    (seq, strips: one run).],
) <larger>

#figure(
  table(
    columns: 6,
    align: (left,) + (right,) * 5,
    [world], [seq], [8 static], [8 recut], [16 static], [16 recut],
    [4000², balanced],     [35301], [6090], [5912], [4782], [4671],
    [4000², top 10%],      [3025],  [1772], [522],  [1420], [432],
    [1000 #sym.times 16000], [34858], [5880], [5901], [4626], [4646],
    [16000 #sym.times 1000], [35746], [6083], [5924], [4710], [4634],
    [10000²],              [27775], [5330], [5364], [4901], [4607],
  ),
  caption: [Extra worlds, generated and read in the binary format
    (`tools/genworld -b`; 4000² and the skinny ones for 100 generations,
    10000² for 20; seeds 4--8), ms, best of 3; every output identical to
    the sequential build's.],
) <extra>


*Discussion.* The sequential build and one worker take about the same
time (@times): with nothing to wait for, the parallel machinery costs
only its uncontended atomics. The speedup grows with the world (@chart,
@speedups): a $20 times 20$ world is 25 tiles of $4 times 4$, too little
work per pass to cover two synchronisation points, while the
$100 times 100$ and $200 times 200$ worlds reach 6--6.5#sym.times at 8
workers. Past 8 workers the gain flattens: these runs had 8 physical
cores, so 16 workers share them, and each one waits a quarter to a half
of its time. The unbalanced inputs behave like the balanced one, as the
load-balancing measurements predicted. Against the row-strip kernel
(@versions), the tiles are 1.1--1.2#sym.times faster on one worker, most
on the unbalanced input, where whole blocks are empty; at 16 workers they
stay ahead on $100 times 100$ but fall slightly behind on $200 times 200$,
where the second synchronisation point per sub-step costs more than the
index saves. On larger worlds (@larger) each pass has more work per
synchronisation point: 7--7.2#sym.times at 8 workers and 9.2--9.3#sym.times
at 16 on the balanced ones, and the tiles beat the row strips by
1.2--2.7#sym.times. With every animal in the top 20% of a 1000² world, they
take hundreds of generations to reach the bottom zones, and recutting is
2.4#sym.times faster than static zones at 8 workers and 2.0#sym.times at
16; on the balanced worlds both are within 3%. The extra worlds
(@extra) confirm both points at a larger scale. The balanced ones reach
7.4--7.7#sym.times at 16 workers whatever their shape, wide or tall,
since the tiles favour neither direction; $10000^2$ reaches only
5.7--6.0#sym.times, as 20 generations over $10^8$ cells are bound by
memory traffic. With every animal in the top 10% of a $4000^2$ world,
static zones stall at 2.1#sym.times (most workers own empty tiles and
wait for the one or two that hold the animals), while recutting reaches
7.0#sym.times: 3.3#sym.times faster. Past the 16 hardware threads every input slows down
(@oversub): workers wait for descheduled neighbours, and each recut for
all of them.

= Difficulties and future work

*The rules.* Our first sequential version matched the $5 times 5$ and
$10 times 10$ examples but not $20 times 20$. A bisection tool
(`tools/bisect_gen.py`) compared our run with the per-generation
reference snapshots and found the first diverging generation, which
exposed two subtleties: a fox starves _before_ trying an empty cell, and a
conflict compares the age _after_ the move, so a procreating animal (age
reset to 0) loses to a younger one that is not procreating.

*One writer per cell.* The design first had the destination's owner also
write the movers' source cells, possibly in another worker's tile; that
lets a worker two zones away read a cell still being written.
Noticing that a source's outcome never depends on the conflict (a loser
just disappears) moved those writes to pass 1, by the source's owner:
every cell then has one writer, and only the claim bits cross zones.

*Performance of the index.* The first tiled build was 20% slower than the
row strips; profiling showed 16% of the time in a bit-by-bit Morton
encoding inside every tree update, replaced by the usual mask-and-shift
spread.

*Future work.* Weighing tiles by their measured pass time instead of
their animals, recutting only when the imbalance is large, tuning the
tile size, and the block-wide layouts the tiles allow
-- one `u32` of grid and one `u64` of claims per $4 times 4$ block, so a
block's claims are one atomic operation instead of eight.
