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
The tiled kernel costs $O(A dot log_4 (R dot C))$ for $A$ animals, and produces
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
    [recut every $N$ generations], [1], [5], [10], [100], [1000],
    [static ÷ recut, mean], [0.93], [1.00], [1.02], [1.03], [0.97],
    [static ÷ recut, worst / best], [0.62 / 1.02], [0.86 / 1.10], [0.95 / 1.18], [0.92 / 1.24], [0.90 / 1.02],
  ),
  caption: [Choosing the recut period $N$: time with static zones ÷ time
    when recutting every $N$ generations (above 1: recutting is faster).
    Geometric mean, worst and best of 12 runs: 100x100, unbal01, unbal02
    (the two unbalanced 100x100 course inputs) and 200x200, each at 4, 8
    and 16 workers, best of 3.],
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
#let speedup-chart(series, ws: threads, ymax: 16, ticks: (0, 4, 8, 12, 16), W: 250pt, H: 140pt, R: 96pt, legend: true, title: none) = {
  let L = 24pt           // left margin (y ticks)
  let T = 14pt           // top margin (y title)
  let B = 26pt           // bottom margin (x ticks + title)
  let ink = luma(25)
  let ink2 = luma(105)
  let grid-ink = luma(225)
  let n = ws.len()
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
    for v in ticks {
      place(top + left, line(start: (L, ypos(v)), end: (L + W, ypos(v)), stroke: 0.4pt + grid-ink))
      place(top + left, dy: ypos(v) - 4pt, box(width: L - 5pt, align(right, text(7.5pt, fill: ink2, str(v)))))
    }
    place(top + left, dx: 0pt, dy: 0pt, text(7.5pt, fill: ink2)[speedup (×)])
    if title != none { place(top + left, dx: L + 40pt, dy: -1pt, text(8pt, weight: "bold", fill: ink, title)) }
    if legend {
    // Legend: the end labels of close lines sit near each other.
    place(top + left, dx: L + 40pt, dy: -1pt, stack(dir: ltr, spacing: 10pt,
      ..series.map(((name, colour, vals)) => [
        #box(baseline: -2.6pt, line(length: 10pt, stroke: 1.5pt + colour))#h(3pt)#text(7.5pt, fill: ink, name)
      ]),
      [#box(baseline: -2.6pt, line(length: 10pt, stroke: (paint: ink2, thickness: 0.8pt, dash: (3pt, 2pt))))#h(3pt)#text(7.5pt, fill: ink, [ideal])],
    ))
    }
    // x ticks.
    for (i, t) in ws.enumerate() {
      place(top + left, dx: xs.at(i) - 10pt, dy: T + H + 4pt, box(width: 20pt, align(center, text(7.5pt, fill: ink2, t))))
    }
    place(top + left, dx: L, dy: T + H + 15pt, box(width: W, align(center, text(7.5pt, fill: ink2)[workers])))

    // Ideal speedup: reference line, dashed, secondary ink.
    for i in range(n - 1) {
      if int(ws.at(i + 1)) > ymax { continue }
      place(top + left, line(
        start: (xs.at(i), ypos(int(ws.at(i)))),
        end: (xs.at(i + 1), ypos(int(ws.at(i + 1)))),
        stroke: (paint: ink2, thickness: 0.8pt, dash: (3pt, 2pt)),
      ))
    }
    let top-i = ws.map(int).filter(t => t <= ymax).len() - 1
    place(top + left, dx: xs.at(top-i) - 30pt, dy: ypos(int(ws.at(top-i))) - 2pt, text(7.5pt, fill: ink2)[ideal])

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
  ("200x200",         "200x200", rgb("#f2a600")),
)
#let course-series = chart-cases.map(((c, label, colour)) => {
  let s = ms(seq-rows, c, "1")
  let vals = threads.map(t => ms(par-rows, c, t))
  if s == none or vals.any(v => v == none) { none } else { (label, colour, vals.map(v => s / v)) }
}).filter(x => x != none)
#let world-series = (
  // Generated worlds (docs/lab/laptop-extra): sequential ms, then 1--16 workers.
  ("4000²",         rgb("#257de0"), 35301, (36889, 19103, 10242, 5912, 4671)),
  ("top 10%",       rgb("#f47230"), 3025,  (3170, 1669, 910, 522, 432)),
  ("10000²",        rgb("#f2a600"), 27775, (29812, 17172, 8968, 5364, 4607)),
).map(((name, colour, sq, xs)) => (name, colour, xs.map(x => sq / x)))

*Setup.* A laptop, AMD Ryzen 7 7840HS (8 cores, 16 hardware threads,
gcc 13.3), and hyrax64, 4 AMD Opteron 6380 (64 cores,
2.5 GHz, 8 NUMA nodes, gcc 14.2) for @hyrax and @hyrax-chart; `-O2`. Times are the simulation only (`clock_gettime` around `wator_run`, input and output
excluded), best of 3 runs, all outputs identical to the references. The 5x5 and 10x10 inputs run in under 1 ms and are omitted.

#figure(
  grid(
    columns: 2,
    column-gutter: 0.6em,
    speedup-chart(course-series, W: 150pt, H: 92pt, R: 58pt, legend: false, title: [course inputs]),
    speedup-chart(world-series, W: 150pt, H: 92pt, R: 58pt, legend: false, title: [generated worlds]),
  ),
  caption: [Laptop: speedup of the default build (recut every 10
    generations) over the sequential build, best of 3. Dashed: ideal.
    Left: course inputs (the unbalanced ones track 100x100, @speedups).
    Right: generated worlds, 100 generations (10000²: 20); top 10%: a
    4000² world with every animal in the top 10% of the rows. The wide
    and tall worlds track 4000² within 3% (@larger).],
) <chart>

#grid(
  columns: (0.9fr, 1.1fr),
  column-gutter: 1em,
  align: top,
  [#show table: set text(8pt)
  #show figure.where(kind: table): set figure.caption(position: bottom)
  #set table(inset: (x: 0.35em, y: 0.3em))
  #figure(
    table(
      columns: 6,
      align: (left,) + (right,) * 5,
      [workers], ..labels,
      [sequential], ..cases.map(c => fmt-ms(ms(seq-rows, c, "1"))),
      ..threads.map(t => ([#t], ..cases.map(c => fmt-ms(ms(par-rows, c, t))))).flatten(),
    ),
    caption: [Time in ms, best of 3, by workers; first row: the sequential build. unbal01/02: the unbalanced 100x100 inputs.],
  ) <times>],
  [#show table: set text(8pt)
  #show figure.where(kind: table): set figure.caption(position: bottom)
  #set table(inset: (x: 0.35em, y: 0.3em))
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
    caption: [Speedup from @times: over the sequential build / over 1 worker.],
  ) <speedups>],
)

#let hyrax-seq = (9032, 6782, 34919, 69730)
#let hyrax-ms = (
  (10683, 5741, 3213, 1793, 1107, 748, 4950, 5278),
  (8064, 4448, 2501, 1427, 915, 726, 4188, 1699),
  (46756, 23982, 12898, 6938, 3926, 2325, 2559, 3365),
  (121145, 57778, 29308, 15513, 8107, 4700, 4526, 4422),
)
#grid(
  columns: (0.95fr, 1.05fr),
  column-gutter: 1em,
  align: top,
  [#show table: set text(8pt)
  #set table(inset: (x: 0.35em, y: 0.3em))
  #figure(
    table(
      columns: 5,
      align: (left, right, right, right, right),
      [input], [workers], [strips (ms)], [tiles (ms)], [strips ÷ tiles],
      [100x100], [1], [4362], [3995], [1.09],
      [100x100], [16], [558], [513], [1.09],
      [unbal01], [1], [3655], [2962], [1.23],
      [unbal01], [16], [508], [425], [1.20],
      [200x200], [1], [16774], [15072], [1.11],
      [200x200], [16], [1958], [2049], [0.96],
    ),
    caption: [Row strips (v2) against tiles, static zones: time in ms, best of 3.],
  ) <versions>],
  [#figure(
    speedup-chart(
      (("100x100", rgb("#f47230")), ("unbal01", rgb("#00b894")), ("200x200", rgb("#f2a600")), ("1000²", rgb("#257de0")))
        .enumerate().map(((k, (name, colour))) => (name, colour, hyrax-ms.at(k).map(x => hyrax-seq.at(k) / x))),
      ws: ("1", "2", "4", "8", "16", "32", "64", "128"),
      ymax: 16,
      W: 150pt,
      R: 68pt,
      H: 88pt,
      legend: false,
      title: [hyrax64],
    ),
    caption: [hyrax64: speedup of the default build over the sequential
      build, from @hyrax. Dashed: ideal, up to 16.],
  ) <hyrax-chart>],
)



#figure(
  table(
    columns: 7,
    align: (left,) + (right,) * 6,
    table.header(
      table.cell(rowspan: 2, align: bottom)[world],
      table.cell(rowspan: 2, align: bottom)[sequential],
      table.cell(colspan: 2, align: center)[8 workers],
      table.cell(colspan: 2, align: center)[16 workers],
      table.cell(rowspan: 2, align: bottom)[strips, 16 w.],
      [static], [recut], [static], [recut],
    ),
    [1000², balanced],       [27173], [3802], [3859], [2868], [2963], [4021],
    [1000², top 20%],        [9530],  [3882], [1620], [3033], [1485], [3949],
    [2000², balanced],       [34698], [4878], [4795], [3710], [3720], [4536],
    table.hline(stroke: 0.5pt),
    [4000², balanced],       [35301], [6090], [5912], [4782], [4671], [--],
    [4000², top 10%],        [3025],  [1772], [522],  [1420], [432],  [--],
    [1000 #sym.times 16000], [34858], [5880], [5901], [4626], [4646], [--],
    [16000 #sym.times 1000], [35746], [6083], [5924], [4710], [4634], [--],
    [10000²],                [27775], [5330], [5364], [4901], [4607], [--],
  ),
  caption: [Larger worlds from `tools/genworld`: simulation time in ms.
    static: zones fixed at the start; recut: zones recut every 10
    generations; strips: the previous version (v2), static zones. Top
    20% / 10%: every animal starts in the top 20% / 10% of the rows.
    Above the line, the report's worlds: 1000² for 1000 generations,
    2000² for 300 (sequential and strips one run, others best of 3).
    Below, the extra worlds, in the binary format (`genworld -b`): 100
    generations, 10000² 20, best of 3, every output identical to the
    sequential build's. Seeds 1--8 in table order.],
) <larger>

#figure(
  table(
    columns: 6,
    align: (left,) + (right,) * 5,
    [workers], [100x100], [unbal01], [unbal02], [200x200], [1000²],
    [seq. (ms)], [9032], [6782], [8739], [34919], [69730],
    [1],   [0.85 / 1.00], [0.84 / 1.00], [0.84 / 1.00], [0.75 / 1.00], [0.58 / 1.00],
    [2],   [1.57 / 1.86], [1.52 / 1.81], [1.56 / 1.85], [1.46 / 1.95], [1.21 / 2.10],
    [4],   [2.81 / 3.32], [2.71 / 3.22], [2.74 / 3.25], [2.71 / 3.62], [2.38 / 4.13],
    [8],   [5.04 / 5.96], [4.75 / 5.65], [4.90 / 5.80], [5.03 / 6.74], [4.50 / 7.81],
    [16],  [8.16 / 9.65], [7.41 / 8.81], [8.37 / 9.92], [8.89 / 11.91], [8.60 / 14.94],
    [32],  [12.07 / 14.28], [9.34 / 11.11], [12.55 / 14.87], [15.02 / 20.11], [14.84 / 25.78],
    [64],  [1.82 / 2.16], [1.62 / 1.93], [8.63 / 10.23], [13.64 / 18.27], [15.41 / 26.77],
    [128], [1.71 / 2.02], [3.99 / 4.75], [3.84 / 4.55], [10.38 / 13.89], [15.77 / 27.39],
  ),
  caption: [hyrax64, default build (recut every 10 generations): speedup
    over the sequential build / over 1 worker, best of 3; first row: the
    sequential time in ms. 1000² as in @larger.],
) <hyrax>




*Discussion.* On the laptop the sequential build and one worker take
about the same time (@times): uncontended atomics cost little. The
speedup grows with the world (@chart, @speedups): $20 times 20$ is 25
tiles, too little work to cover two synchronisation points per pass,
while $100 times 100$ and $200 times 200$ reach 6--6.5#sym.times at 8
workers and flatten past 8, the physical cores. Against the row strips
(@versions) the tiles are 1.1--1.2#sym.times faster on one worker, and
the tiled build at 16 workers is 7.5--8.5#sym.times faster than the
strips on one. Larger worlds (@larger) have more work per pass:
7.4--9.3#sym.times at 16 workers on the balanced ones, whatever their
shape, except $10000^2$ (6.0#sym.times, bound by memory traffic). There
static and recut zones are within 6%; with every animal in the top rows,
static zones stall (most workers own empty tiles) and recutting is
2.0--2.4#sym.times faster on 1000² top 20% and 3.3#sym.times on 4000²
top 10%.

*hyrax64* (@hyrax, @hyrax-chart) differs in three ways. Its cores are
2.3--2.6#sym.times slower and its atomics far costlier: one worker is
18--74% slower than the sequential build (most on 1000², with the most
claims), so the two speedups part: 14.8#sym.times over the sequential
build, 25.8#sym.times over one worker on 1000² at 32 workers. Its 64
cores are 32 modules of two sharing the instruction fetch and the L2:
the speedup grows to 32 workers and stays flat beyond, where the small
inputs collapse (under 3 tiles per worker, on a shared machine).
Recutting helps as on the laptop (2.4#sym.times on 1000² top 20%, 8
workers).
