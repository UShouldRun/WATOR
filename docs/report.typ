// The project report (at most 5 pages). Build:
//   typst compile docs/report.typ
// The Results tables and chart are read from docs/results.csv and
// docs/results-seq.csv, written by tools/bench.sh (see the Results
// section), so re-running the benchmark and recompiling updates them.
// The design notes of the unfinished bucket rewrite are in bucket.typ and
// dag.typ; the long first version of this report is in the git history.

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
    We simulate foxes, rabbits and rocks on an $R times C$ grid for `N_GEN`
    generations with pthreads. Every cell of the next world is computed
    from the previous one only (double buffer), so a generation is a set of
    independent cells; workers own horizontal strips of rows and wait only
    for their two neighbours, with no global barrier. The kernel went
    through two versions: the first recomputes every neighbour's move from
    each cell, the second chooses each animal's move once and then updates
    the cells. We report times and speedups for 1--16 workers against a
    sequential build of the same kernel.
  ],
)

= The problem and the approach

Each generation moves the rabbits first and the foxes second. An animal
numbers its admissible neighbours $0..P-1$ clockwise from north and picks
$(G + X + Y) mod P$; a fox prefers a cell with a rabbit, and starves
_before_ trying an empty cell. An animal old enough to procreate that moves
leaves a newborn behind. All animals of a species move at the same time:
when several reach one cell, the oldest procreation age wins (ties: the
least hungry fox), comparing the age _after_ the move, so a procreating
animal competes as a newborn.

Because the moves are simultaneous, the next world must not depend on the
order in which cells are visited. We compute it into a second grid: one
generation is two *sub-steps* (rabbits, then foxes); sub-step $s$ reads
`buf[s & 1]` and writes `buf[(s + 1) & 1]`. Within a sub-step every cell
of the new grid is a function of the old grid only, so all cells are
independent -- that is the parallelism. Sub-steps are a strict chain.

A new cell depends on the old cells at Manhattan distance up to 2: its
four neighbours may move into it, and whether they do depends on _their_
neighbours. This 2-row reach fixes how workers must synchronise.

= Algorithm and implementation

== Data structures

```c
typedef struct cell {        // 4 bytes, the grid is a flat array
  u8  type;                  // EMPTY, ROCK, RABBIT, FOX
  u8  proc_age;              // generations since last procreation
  u16 food_age;              // generations since last meal (foxes)
} Cell;

typedef struct process {     // one worker
  i32 row_begin, row_end;    // owns rows [row_begin, row_end)
  _Atomic i32 progress;      // sub-steps completed, read by neighbours
  struct process *up, *down; // neighbouring workers, NULL at the edges
  u8* animals_per_row;       // animals in each row, to skip empty rows
  i8* dirs;                  // pass 1 directions: zone + 1-row halo
} Process;
```

The world holds $R$, $C$, the parameters and the two grids `buf[2]`. The
code is a small library (`libwator`: `world.c` for I/O, `rules.c` for the
kernel, `process.c` for the workers, `sync.c`, `balance.c`) behind
`src/main.c`.

== The kernel, version 1: pull

`__rules_cell_update` builds one cell of the new grid. If the old cell
holds an animal of the moving species, it decides whether that animal
leaves (empty, or a newborn if it procreates), stays (ages) or starves.
If the cell can receive the species, it asks each of its four neighbours
"would you move into me?" by running that neighbour's direction logic
(`__rules_animal_dir`) and keeps the winner of the conflict. Simple and
correct by construction -- no shared writes at all -- but each animal's
direction is computed up to five times per sub-step.

== The kernel, version 2: choose, then update

The final version splits each sub-step in two passes over the worker's
zone (`__rules_substep`):

+ *Choose* (`__rules_choose`): every animal of the moving species computes
  its direction once and stores it in the worker's `dirs` array.
+ *Update* (`__rules_cell_update`): every cell reads the stored directions
  of itself and its neighbours to know who arrives, and resolves conflicts
  exactly as before.

A cell on the edge of a zone needs the directions of the row just outside
it. Each worker computes that 1-row halo itself rather than waiting for
the neighbour to publish it: the halo reads the old grid at most two rows
out, the same reach as version 1, so the synchronisation does not change.
`dirs` is private to its worker, so no two threads write the same lines.

*Skipping empty rows.* Each worker keeps `animals_per_row` for its rows,
updated as it writes. Pass 1 skips rows with no animals; pass 2 copies a
row with `memcpy` when it and both its neighbours are empty, since no
animal can reach it.

== Division of work and synchronisation

$T$ workers own equal horizontal strips (`__process_assign_zones`: worker
$i$ gets rows $[R i\/T, R(i+1)\/T)$). A worker only writes its own rows of
the new grid. Each publishes the number of sub-steps it has completed in an
atomic counter (`__sync_publish`, release store), and before sub-step $s$
it waits until both neighbours have completed $s$ sub-steps (`__sync_wait`,
acquire loads, `sched_yield` while waiting):

- the rows it reads in the neighbours' zones are final (they finished
  $s - 1$);
- a neighbour cannot overwrite them early: to run $s + 1$, which writes the
  grid read at $s$, it must wait for this worker to finish $s$.

Neighbours therefore differ by at most one sub-step and distant strips can
drift further apart: there is no global barrier (@workers). Since a worker
reads two rows into a neighbour, every strip needs at least two rows:
`wator_world_run` caps $T$ at $R\/2$.

#figure(
  image("workers.svg", width: 92%),
  caption: [Three workers, two generations. $R(i, s)$ / $F(i, s)$: worker
    $i$ running a rabbit / fox sub-step. Dashed: a worker waits only for
    its neighbours.],
) <workers>

*Sequential baseline.* `make` also builds `ecosystem-seq`: the same
sources compiled with `-DWATOR_SEQUENTIAL`, which always uses one worker
over the whole grid, never creates a thread, and compiles the
synchronisation calls to nothing. With one worker, `ecosystem` runs that
same worker on the calling thread too, so the two differ only by one
uncontended atomic store per sub-step.

== Load balancing

The strips are static. Two mechanisms keep this acceptable on the
assignment inputs, which we measured with `make STATS=1` (per-worker time
computing and waiting):

- *Empty regions are cheap*, because of the row skipping above. The
  unbalanced inputs start with every animal in rows 0--19, but on
  $100 times 100$ the animals reach every one of 16 strips by generation
  $~330$ of 10 000: the imbalance lasts about 3% of the run.
- *The remaining waiting is not caused by density.* At 4 workers each one
  waits 3--9% of its time; at 16, 28--44% -- on the balanced input as
  well. The causes are granularity, not animals: 100 rows over 16 workers
  gives strips of 6 or 7 rows (the 7-row workers wait the least), each
  sub-step lasts only about 35 µs, and our machine has 8 cores for 16
  threads. Spinning instead of yielding while waiting changed nothing.

A dynamic scheme that moves strip boundaries by animal count would thus
gain at most a few percent here; splitting in two dimensions would be
needed to fix the granularity.

== Correctness

The test program (`make test`, also under ThreadSanitizer with
`make tsan`) checks the course example sequentially and in parallel,
compares the rabbit sub-step against an independent "push" reference on
3000 random worlds with random worker counts, and covers the conflict and
single-row corner cases. `tools/bench.sh` diffs every run against the
reference outputs.

= Results

#let par-rows = csv("results.csv", row-type: dictionary)
#let seq-rows = csv("results-seq.csv", row-type: dictionary)
#let cases = ("20x20", "100x100", "100x100_unbal01", "100x100_unbal02", "200x200")
#let labels = ("20x20", "100x100", "unbal01", "unbal02", "200x200")
#let threads = ("1", "2", "4", "8", "16")
#let ms(rows, c, t) = {
  let r = rows.filter(x => x.case == c and x.threads == t)
  if r.len() == 0 { none } else { float(r.first().avg_ms) }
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
simulation only (`clock_gettime` around `wator_world_run`, input and
output excluded), averaged over 3 runs, all outputs identical to the
references. The 5x5 and 10x10 inputs run in under 1 ms and are omitted.

#figure(
  speedup-chart(chart-series),
  caption: [Speedup against the sequential build (`ecosystem-seq`); unbal02
    follows unbal01. Dashed: ideal speedup.],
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

#figure(
  table(
    columns: 5,
    align: (left, right, right, right, right),
    [case], [workers], [v1 (ms)], [v2 (ms)], [v1 / v2],
    [100x100], [1],  [5347],  [4361],  [1.23],
    [100x100], [16], [803],   [577],   [1.39],
    [200x200], [1],  [20224], [16787], [1.20],
    [200x200], [16], [2931],  [2005],  [1.46],
  ),
  caption: [Version 1 (pull) against version 2 (choose, then update),
    development machine (8 cores, 16 threads).],
) <versions>

*Discussion.* The sequential build and one worker take the same time
(@times): the parallel machinery costs nothing when there is nothing to
wait for. The speedup grows with the world (@chart, @speedups): a $20 times 20$
world gives each worker one to ten rows per sub-step, too little work to
cover the waits, while $100 times 100$ and $200 times 200$ reach
6.5--7#sym.times at 8 workers. Past 8 workers the gain stops: these runs
had 8 physical cores, so 16 workers share cores, and their strips are
only 6 or 7 rows deep. The unbalanced inputs behave like the balanced
one, as the load-balancing measurements predicted. Version 2 is 1.2--1.5#sym.times
faster than version 1 (@versions) -- less than its removed redundancy
suggests: these worlds stay dense (3531 objects in 10 000 cells at the end
of the $100 times 100$ run), so few rows are skipped and the remaining cost
per cell is most likely the data-dependent branches on the cell types.

= Difficulties and future work

*The rules.* Our first sequential version matched the $5 times 5$ and
$10 times 10$ examples but not $20 times 20$. A bisection tool
(`tools/bisect_gen.py`) compared our run with the per-generation
reference snapshots and found the first diverging generation, which
exposed two subtleties: a fox starves _before_ trying an empty cell, and a
conflict compares the age _after_ the move, so a procreating animal (age
reset to 0) loses to a younger one that is not procreating.

*Synchronisation.* Avoiding a global barrier meant making the read window
exact: two rows deep, which is why strips need at least two rows and why
the version 2 halo is recomputed locally instead of exchanged.

*Ambition.* We designed a rewrite indexed by the animals instead of the
cells -- a quad tree of occupied blocks and packed "claim" bits written by
each animal, resolved in a second pass -- whose cost would follow the
population. It was not finished in time; the two-pass version 2 is its
first step and kept the code simple. Finishing it, splitting the world in
two dimensions to fix the strip granularity, and moving strip boundaries
at run time are the natural next steps.
