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

// Speedup over the sequential build, one panel per machine, every input.
// Colour = the world (categorical slots 1-7 of the dataviz reference
// palette, fixed order); dashed = the same world with every animal in its
// top rows. Workers evenly spaced (doubling); a run not measured (none) is
// skipped, so a panel grows as results arrive. The ideal is dotted.
#let speedup-panel(series, ws, title, W: 196pt, H: 160pt, ymax: 16) = {
  let L = 22pt
  let T = 14pt
  let B = 24pt
  let ink = luma(25)
  let ink2 = luma(105)
  let grid-ink = luma(225)
  let n = ws.len()
  let xs = range(n).map(i => L + i * W / (n - 1))
  let ypos(v) = T + H - calc.min(v, ymax) / ymax * H
  block(width: L + W + 6pt, height: T + H + B, {
    for v in (0, 4, 8, 12, 16) {
      place(top + left, line(start: (L, ypos(v)), end: (L + W, ypos(v)), stroke: 0.4pt + grid-ink))
      place(top + left, dy: ypos(v) - 4pt, box(width: L - 5pt, align(right, text(7.5pt, fill: ink2, str(v)))))
    }
    place(top + left, dx: 0pt, dy: 0pt, text(7.5pt, fill: ink2)[speedup (×)])
    place(top + left, dx: L + 44pt, dy: -1pt, text(8pt, weight: "bold", fill: ink, title))
    for (i, t) in ws.enumerate() {
      place(top + left, dx: xs.at(i) - 10pt, dy: T + H + 4pt, box(width: 20pt, align(center, text(7.5pt, fill: ink2, t))))
    }
    place(top + left, dx: L, dy: T + H + 14pt, box(width: W, align(center, text(7.5pt, fill: ink2)[workers])))
    // Ideal, while it stays on the chart.
    for i in range(n - 1) {
      if int(ws.at(i + 1)) > ymax { continue }
      place(top + left, line(start: (xs.at(i), ypos(int(ws.at(i)))), end: (xs.at(i + 1), ypos(int(ws.at(i + 1)))),
        stroke: (paint: ink2, thickness: 0.7pt, dash: "dotted")))
    }
    for (name, colour, dashed, vals) in series {
      let st = if dashed { (paint: colour, thickness: 1.2pt, dash: (3pt, 1.6pt)) } else { 1.2pt + colour }
      for i in range(n - 1) {
        if vals.at(i) == none or vals.at(i + 1) == none { continue }
        place(top + left, line(start: (xs.at(i), ypos(vals.at(i))), end: (xs.at(i + 1), ypos(vals.at(i + 1))), stroke: st))
      }
    }
    for (name, colour, dashed, vals) in series {
      for i in range(n) {
        if vals.at(i) == none { continue }
        let r = 2.2pt
        place(top + left, dx: xs.at(i) - r, dy: ypos(vals.at(i)) - r,
          if dashed { circle(radius: r, fill: white, stroke: 1pt + colour) } else { circle(radius: r, fill: colour, stroke: 0.6pt + white) })
      }
    }
  })
}

// The inputs drawn, in legend order: (case, label, colour, dashed).
// unbal01/02 track 100x100, the wide and tall worlds track 4000² (tables).
#let chart-inputs = (
  ("20x20",           "20x20",     rgb("#257de0"), false),
  ("100x100",         "100x100",   rgb("#f47230"), false),
  ("200x200",         "200x200",   rgb("#00b894"), false),
  ("1000x1000",       "1000²",     rgb("#f2a600"), false),
  ("1000x1000_top20", "1000², top 20%", rgb("#f2a600"), true),
  ("2000x2000",       "2000²",     rgb("#ee7fac"), false),
  ("4000x4000",       "4000²",     rgb("#008a17"), false),
  ("4000x4000_top10", "4000², top 10%", rgb("#008a17"), true),
  ("10000x10000",     "10000²",    rgb("#6a4ce2"), false),
)
#let chart-legend = {
  let item(label, colour, dashed) = box[
    #box(baseline: -2.6pt, line(length: 12pt, stroke: if dashed { (paint: colour, thickness: 1.2pt, dash: (3pt, 1.6pt)) } else { 1.4pt + colour }))#h(3pt)#text(7.5pt, fill: luma(25), label)
  ]
  align(center, stack(dir: ltr, spacing: 9pt,
    ..chart-inputs.map(((c, label, colour, dashed)) => item(label, colour, dashed)),
    box[#box(baseline: -2.6pt, line(length: 12pt, stroke: (paint: luma(105), thickness: 0.7pt, dash: "dotted")))#h(3pt)#text(7.5pt, fill: luma(25))[ideal]],
  ))
}
#let series-of(seq, par, ws) = chart-inputs.map(((c, label, colour, dashed)) => {
  let s = ms(seq, c, "1")
  (label, colour, dashed, ws.map(t => { let x = ms(par, c, t); if s == none or x == none { none } else { s / x } }))
})

// Laptop: course inputs from the bench CSVs; the extra worlds from
// docs/lab/laptop-extra; 1000² and 2000² only at 8 and 16 workers (@larger).
#let laptop-large-seq = (
  (case: "1000x1000", threads: "1", min_ms: "27173"),
  (case: "1000x1000_top20", threads: "1", min_ms: "9530"),
  (case: "2000x2000", threads: "1", min_ms: "34698"),
)
#let laptop-large-par = (
  (case: "1000x1000", threads: "8", min_ms: "3859"), (case: "1000x1000", threads: "16", min_ms: "2963"),
  (case: "1000x1000_top20", threads: "8", min_ms: "1620"), (case: "1000x1000_top20", threads: "16", min_ms: "1485"),
  (case: "2000x2000", threads: "8", min_ms: "4795"), (case: "2000x2000", threads: "16", min_ms: "3720"),
)
#let laptop-seq = seq-rows + laptop-large-seq + csv("lab/laptop-extra/results-seq.csv", row-type: dictionary)
#let laptop-par = par-rows + laptop-large-par + csv("lab/laptop-extra/results-recut.csv", row-type: dictionary)
// hyrax64: lab_bench's CSVs, as they arrive.
#let hyrax-threads = ("1", "2", "4", "8", "16", "32", "64", "128")
#let hyrax-seq = csv("lab/hyrax64/results-seq.csv", row-type: dictionary)
#let hyrax-par = csv("lab/hyrax64/results-recut.csv", row-type: dictionary)

*Setup.* A laptop, AMD Ryzen 7 7840HS (8 cores, 16 hardware threads,
gcc 13.3), and hyrax64, a 4-socket server with 4 AMD Opteron 6380 (64 cores,
2.5 GHz, 8 NUMA nodes, gcc 14.2) for @hyrax and the right of @chart; `-O2`. Times are the simulation only (`clock_gettime` around `wator_run`, input and output
excluded), best of 3 runs, all outputs identical to the references. The 5x5 and 10x10 inputs run in under 1 ms and are omitted.

#figure(
  {
    grid(
      columns: 2,
      column-gutter: 1em,
      speedup-panel(series-of(laptop-seq, laptop-par, threads), threads, [laptop, 16 threads]),
      speedup-panel(series-of(hyrax-seq, hyrax-par, hyrax-threads), hyrax-threads, [hyrax64, 64 cores]),
    )
    v(-2pt)
    chart-legend
  },
  caption: [Speedup of the default build (recut every 10 generations)
    over the sequential build: sequential time ÷ time, best of 3 (@times,
    @larger, @hyrax). Dashed: every animal starts in the top 20% / 10% of
    the rows. Not drawn: unbal01/02, which track 100x100, and the wide and
    tall worlds, which track 4000²; the laptop ran 1000² and 2000² only
    at 8 and 16 workers, hyrax64 not the 4000² and 10000² worlds (too
    long on one worker).],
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

#[
#show table: set text(8pt)
#set table(inset: (x: 0.4em, y: 0.3em))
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
) <versions>
]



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

#let hyrax-cases = (
  ("100x100", [100x100]), ("100x100_unbal01", [unbal01]), ("100x100_unbal02", [unbal02]),
  ("200x200", [200x200]), ("1000x1000", [1000²]), ("1000x1000_top20", [1000², top 20%]),
  ("2000x2000", [2000²]),
)
#[
#show table: set text(8pt)
#set table(inset: (x: 0.35em, y: 0.3em))
#figure(
  table(
    columns: 1 + hyrax-cases.len(),
    align: (left,) + (right,) * hyrax-cases.len(),
    [workers], ..hyrax-cases.map(((c, l)) => l),
    [seq. (ms)], ..hyrax-cases.map(((c, l)) => fmt-ms(ms(hyrax-seq, c, "1"))),
    ..hyrax-threads.map(t => ([#t], ..hyrax-cases.map(((c, l)) => {
      let s = ms(hyrax-seq, c, "1")
      let one = ms(hyrax-par, c, "1")
      let x = ms(hyrax-par, c, t)
      if s == none or one == none or x == none { [--] } else [#fmt-x(s / x) / #fmt-x(one / x)]
    }))).flatten(),
  ),
  caption: [hyrax64, default build (recut every 10 generations): speedup
    over the sequential build / over 1 worker, best of 3; first row: the
    sequential time in ms. Larger worlds as in @larger.],
) <hyrax>
]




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

*hyrax64* (@hyrax, @chart) differs in three ways. Its cores are
2.3--2.6#sym.times slower and its atomics far costlier: one worker is
18--74% slower than the sequential build (most on 1000², with the most
claims), so the two speedups part: 14.8#sym.times over the sequential
build, 25.8#sym.times over one worker on 1000² at 32 workers. Its 64
cores are 32 modules of two sharing the instruction fetch and the L2:
the speedup grows to 32 workers and stays flat beyond, where the small
inputs collapse (under 3 tiles per worker, on a shared machine).
Recutting helps as on the laptop: 1.9--2.4#sym.times on 1000² top 20%
at 8--32 workers, and nothing at 64, where 1000²'s 64 tiles leave one
per worker (the worker count is capped at the tile count).
