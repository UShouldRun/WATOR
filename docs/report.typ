// The project report: problem statement, the two implementations (pull
// kernel, bucket rewrite), and their data-flow DAGs. Build:
//   typst compile docs/report.typ
// generation.svg comes from generation.dot:
//   dot -Tsvg docs/generation.dot -o docs/generation.svg

#import "template.typ": report, note-box, step-block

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
    We simulate a predator-prey ecosystem -- foxes, rabbits and rocks on an
    $R times C$ grid -- for `N_GEN` generations, with pthreads as the
    parallel model. Two implementations are presented. The first computes
    each new cell by _pulling_ the choices of its neighbours: correct and
    simple, but $O(R dot C)$ per sub-step whatever the density. The second,
    the _bucket_ rewrite, indexes the animals with a quad tree and splits
    each sub-step into two passes -- choose, then solve -- over a packed
    claim array, for a cost that follows the animal count. Both are the
    same program: with one worker the parallel code is the sequential run.
    The report states the rules and their conflict resolution, walks the
    data-flow DAGs of a generation and of a single cell, presents the
    parallel decomposition and its synchronisation, and closes with the
    evaluation plan.
  ],
)

#pagebreak()

= Introduction

Predator and prey keep each other in check: too many rabbits and the foxes
thrive; too many foxes and the rabbits crash, followed by the foxes. A
cellular simulation of that loop -- Wa-Tor, after A. K. Dewdney's
_"Water Torus"_ planet -- is a small system with exactly this dynamic, and
it is a good parallel-programming exercise for three reasons. The rules are
local (an animal sees only its four neighbours), so the work divides
naturally across a grid; the generations are a strictly sequential chain, so
the parallelism must be found *inside* a generation, not across them; and
the population drifts -- early generations are dense, long runs end sparse
-- so a fixed division of the world ages badly. Any implementation must
respect all three at once.

This report documents our solution for a shared-memory machine: a C11
library (`libwator`) behind a thin `ecosystem` program, pthreads for the
workers, and the two kernel designs we built, in the order we built them.

#pagebreak()

= Problem statement

The world is a matrix of $R$ rows and $C$ columns; a cell is free or holds
a rock, a rabbit or a fox. From an initial population the simulation
builds `N_GEN` generations, rabbits first and foxes second in each
generation. Three parameters rule the animals: `GEN_PROC_RABBITS` and
`GEN_PROC_FOXES`, the ages at which the species procreates, and
`GEN_FOOD_FOXES`, the age at which a fox starves.

*Movement.* Rabbits and foxes move one cell, horizontally or vertically,
never diagonally. A rabbit moves to an empty neighbour if it has one; a fox
prefers a neighbour holding a rabbit (which it eats), and falls back to an
empty cell. An animal with no admissible neighbour stays.

*Selection.* When several neighbours are admissible, the animal numbers
them $0 .. P-1$ clockwise from north and picks index
$(G + X + Y) mod P$, where $G$ is the current generation and $(X, Y)$ its
coordinates. The choice is deterministic and, by depending on the
position, spreads conflicts over the grid instead of concentrating them.

*Life events.* A fox that finds no adjacent rabbit first checks
`food_age + 1 >= GEN_FOOD_FOXES` and dies of starvation _before_ trying to
move; this ordering is the one subtlety of the rules. An animal old enough
to procreate that _moves_ leaves a newborn in its old cell, and both
ages reset to zero. Rocks never move and never host an animal.

*Conflicts.* All animals of a species move as if at the same time: several
may claim one cell. Only the claimant with the older procreation age
survives; the others die. For foxes, a tie on age goes to the least hungry
(age compared after the move, so a procreator competes as a newborn).
The order in which the program visits the animals must not matter -- the
conflict rule, not a visiting order, decides who lives.

*Input and output.* Both are the same format: a parameter line
(`GEN_PROC_RABBITS GEN_PROC_FOXES GEN_FOOD_FOXES N_GEN R C N`), then $N$
object lines (`ROCK|RABBIT|FOX X Y`). Input is read from stdin, the final
world is written to stdout in the same format.

#pagebreak()

= How the data flows

Every rule above has a data dependency, and making them explicit is what
both our designs rest on. An arrow $A -> B$ below means "$B$ needs $A$".

#figure(
  image("generation.svg", width: 96%),
  caption: [Data flow of one generation. Blue: the world between sub-steps.
    Grey dashed boxes: inputs (the parameters, the generation $G$ and the
    coordinates $X, Y$). Dashed arrows: values copied unchanged.],
) <generation>

@generation is the contract both implementations must satisfy. Its reading
drives everything that follows:

- *Direction needs only types.* Whether an animal moves, and where, depends
  on the _types_ of its four neighbours, on $G$ and on its own $(X, Y)$.
  Ages enter later: to settle conflicts and to procreate, never to choose.
- *The fox sub-step waits for the whole rabbit sub-step.* Foxes hunt in
  the world the rabbits left, never in the world at $G$. That is the only
  ordering the rules impose between the sub-steps.
- *Conflicts need everyone's choice first.* A cell knows who arrives only
  after all its neighbours have chosen, so "claims" sits after "direction"
  for every animal -- this is what makes the simultaneous-move semantics
  implementable.
- *Starvation precedes movement.* The starvation check is a gate before
  the move attempt, not a consequence of it.
- *Procreation needs the movement outcome.* A baby is left only by an
  animal that moved; one that stays just grows older.

== One cell

#grid(
  columns: (auto, 1fr),
  gutter: 14pt,
  align: horizon,
  {
    let r = 2
    let cell(dx, dy) = {
      let d = calc.abs(dx) + calc.abs(dy)
      let fill = if d == 0 { rgb("#4338ca") } else if d == 1 { rgb("#a5b4fc") } else if d == 2 { rgb("#e0e7ff") } else { white }
      let txt  = if d == 0 { text(fill: white, weight: "bold")[c] } else if d <= 2 { text(size: 8pt)[#d] } else { [] }
      box(width: 18pt, height: 18pt, fill: fill, stroke: 0.5pt + rgb("#94a3b8"), align(center + horizon, txt))
    }
    grid(
      columns: 5, gutter: 0pt,
      ..range(-r, r + 1).map(dy => range(-r, r + 1).map(dx => cell(dx, dy))).flatten()
    )
  },
  [
    *Distance 1* (N, E, S, W): the animals that could move into `c`.
    *Distance 2*: _their_ neighbours, because whether a neighbour moves
    into `c` depends on what that neighbour sees around itself.

    A cell of the new world depends on the 13 cells within Manhattan
    distance 2 of it in the old world, and on nothing else. Rows are two
    deep in each direction -- that is why a worker reads up to two rows of
    its neighbour zones, and why every zone keeps at least two rows.
  ],
)

The new world is written to a separate grid (the double buffer: sub-step
$s$ reads `buf[s & 1]` and writes `buf[(s + 1) & 1]`), so no result can
disturb another cell's inputs within a sub-step. All cells of a sub-step
are independent -- that is the parallelism. Chaining sub-steps is strictly
sequential: $2 dot.c$ `N_GEN` of them, each needing the previous one.

#align(center, text(size: 9.5pt)[
  World $G = 0$ #sym.arrow rabbits #sym.arrow foxes #sym.arrow World 1 #sym.arrow rabbits #sym.arrow foxes #sym.arrow #sym.dots #sym.arrow World `N_GEN`
])

The critical path of a run is therefore load #sym.arrow init #sym.arrow
$2 dot.c$ `N_GEN` sub-steps #sym.arrow join #sym.arrow print, whatever the
worker count $T$ is: more workers make each sub-step shorter, not the
chain.

#pagebreak()

= Implementation 1: the pull kernel

The first version computes each new cell by _pulling_: every cell of `dst`
asks, for each of its four neighbours, "would _you_ move into me?" -- and
answers the question by re-running that neighbour's direction logic on
the neighbour's own four neighbours. Rocks and empty cells that receive
nobody are copied unchanged; an occupied cell writes its departure (empty,
a newborn, or itself if it stayed).

#figure(
  image("workers.svg", width: 100%),
  caption: [Task DAG with 3 workers and 2 generations. $R(i, s)$ / $F(i, s)$:
    worker $i$ running sub-step $s$ on its rows. No global barrier: a worker
    waits only on its two neighbours (`__wator_process_sync_wait`), so distant strips can
    drift a few sub-steps apart.],
) <workers>

*Correct by construction.* A cell's answer uses only `src`, which nobody
writes during the sub-step, so every worker can compute its rows without
touching anyone else's -- there is no shared write at all in the kernel.
The cost is that the 13-cell window is re-derived per cell: each of the
four neighbour checks re-reads the neighbour's window, so a cell costs
roughly 20--50 reads, empty or not.

*Zones.* $T$ workers own horizontal strips of rows
(`[row_begin, row_end)`); a strip's sub-step $s$ needs its own $s-1$ and
the boundary rows of its neighbours at $s-1$ (the two-deep window again).
Each worker publishes its progress in an atomic counter; a worker waits
until both neighbours reached the sub-step it is about to run
(`__wator_process_sync_wait` / `__wator_process_sync_publish`). Neighbours therefore differ by at most
one sub-step, and there is no global barrier -- the schedule of @workers.
Zones are capped at $R\/2$ rows each so the two-row window always fits.

*Skipping empty regions.* Each worker keeps `animals_per_row`: the count
of animals in each of its rows, updated as it writes `dst`. A row whose
neighbourhood is all zero is `memcpy`-ed instead of computed, which makes
sparse generations cheap on the _write_ side. The read side still walks
the whole world.

#pagebreak()

= Implementation 2: the bucket rewrite

The pull kernel's cost follows the area of the world. The rewrite makes
it follow the animals instead, with three ideas: a quad tree to find the
animals, a packed claim array to record their choices, and a two-pass
sub-step (choose, then solve) that keeps the simultaneous-move semantics.
It is the same program with any worker count -- with $T = 1$ it _is_ the
sequential run; the pull kernel survives only as an independent oracle in
the tests.

== Data structures

The world is a grid of tiles (@layout), and each tile is a struct of
arrays; the ages live in their own arrays because pass 1 scans cells
without needing them. A tile's `WatorWorld` holds everything a sub-step
reads or writes there, and each tile keeps two of them -- the double
buffer:

```c
struct wator_world {   // WatorWorld: one side of a tile's double buffer
  u8  *grid;                 // WATOR_* per cell, 2 bits, Morton order
  u16 *proc_age, *food_age;  // ages of the animal in the cell
};

struct wator_tile {    // WatorTile: one 2^t x 2^t tile
  i32 trow, tcol, slot, owner;  // position, Morton rank, owning worker
  WatorWorld world[2];   // sub-step s: world[s & 1] -> world[(s + 1) & 1]
  u8*        claims;     // claim bits: two cells per byte
  QuadTree   occupancy, claims_tree;
  i32        neighbour[4];  // slots of the N, E, S, W tiles, -1 at the edge
  void*      mem;        // the tile's block: every pointer above
};

struct wator_tiling {  // WatorTiling: the tile grid
  i32 t, s_tile_rows, s_tile_cols, s_tiles;
  WatorTile* tiles;      // in slot (Morton) order
  i32*       slot_of;    // [trow * s_tile_cols + tcol] -> slot
  u8*        blocks;     // the tile blocks, back to back
  QuadTree   parent;     // animals per tile
};

struct wator {         // Wator, opaque in wator.h
  i32 s_rows, s_cols;
  WatorParams params;
  WatorTiling tiling;
  void*       mem;       // the one allocation behind all of the above
};
```

The claims are written in pass 1 and read in pass 2 of the same
sub-step, so a single array per tile serves both buffers.

The quad trees are instantiated per tile -- one occupancy and one claims
tree for each, same shape, separate lifetimes -- plus one parent tree over
the tiles (@layout). All of them share one node shape:

```c
struct quad_tree {
  u32 s_nodes;  // node count, root included
  u32* nodes;   // occupancy tree: leaf = 4x4 type mask, internal = animal count
                // claims tree:    leaf and internal = claimed-cell count
                // parent tree:    leaf = animals in a tile, internal = sum
};
```

A cell `(r, c)` is addressed by its tile and a local index. The tile is
`tiles[slot_of[(r >> t) * s_tile_cols + (c >> t)]]`, one table load,
needed only when a neighbour lies across a tile edge; inside the tile,
the local index is `l = morton(r & (2^t - 1), c & (2^t - 1))` --
`morton` puts the bits of the row at the odd positions and those of the
column at the even ones, the same interleaving as the quad tree -- which
indexes the ages directly. The grid packs two bits per cell, four cells
per byte: cell $l$ is in byte $l \/ 4$ -- one $2 times 2$ quad per byte,
four bytes per $4 times 4$ block -- at shift $2 (l mod 4)$; a read is a
shift-mask, a write a read-modify-write of the byte. The claims pack four
bits per cell, two cells per byte: byte $l \/ 2$, shift $4 (l mod 2)$.
A block is 16 consecutive cells, and $l \/ 16$ is its leaf in the tile's
trees. The world is stored as given, rows by columns: the tiles are
symmetric in both axes, so nothing is gained by transposing tall worlds.
The word variants
-- `u32*` grid, `u64*` claims, one word per block -- are the
considerations of @layout, not the choice: the grid's four bytes per
block already _are_ the block's `u32` in memory, so that variant only
changes the access width; with `u64*`, a whole block's claims are one
atomic RMW instead of eight. Whether they pay off is a Results question.

Sub-step $s$ reads `world[s & 1]` and writes `world[(s + 1) & 1]` of
every tile, grid and ages alike. The ages are `u16`: the assignment does
not bound the `GEN` parameters, so the input is rejected when one does
not fit, and an age saturates at its parameter instead of wrapping. The claims and the claims tree are `memset`-cleared
before pass 1; the occupancy tree persists, kept
current by pass 2.

== The claim array

Each cell keeps four claim bits -- one per neighbour direction that chose
to move into it (for the fox sub-step, a bit is also set when a fox
targets the rabbit it eats). Two adjacent cells share one byte, two
nibbles:

#grid(
  columns: (auto, 1fr),
  column-gutter: 14pt,
  align: horizon,
  table(
    columns: 8,
    inset: (x: 5pt, y: 4pt),
    align: center,
    table.header(
      table.cell(colspan: 4)[claims of cell $(r, c)$],
      table.cell(colspan: 4)[claims of cell $(r, c+1)$],
    ),
    ..("N", "E", "S", "W", "N", "E", "S", "W").map(t => box(
      width: 14pt,
      height: 14pt,
      fill: if t == "N" { rgb("#eef2f7") } else { white },
      stroke: 0.5pt + rgb("#94a3b8"),
      align(center + horizon, text(size: 8pt)[#t]),
    )).flatten(),
  ),
  [
    A byte holds the claims of two horizontal neighbours of the same
    $2 times 2$ quad, $(r, c)$ and $(r, c+1)$ with $c$ even -- the top or
    the bottom half of the quad: two nibbles, four direction bits each --
    an optimal layout, with every bit of every byte allocated. A quad's
    claims are 2 consecutive bytes and a block's 8; the cell with index
    $i$ is in byte $i \/ 2$, nibble shift $4 (c mod 2)$.

    A claim byte is written by up to three workers: the east and west
    claimants of the home row, and the north and south claimants from the
    cells above and below -- which, near a zone boundary, live in the
    neighbouring worker's zone. Interior bytes of a zone are
    single-writer.
  ],
)

Bits are all a claim needs to carry. When a cell resolves its nibble, the
claimant's position follows from the direction and the cell's coordinate
(one add), and its ages are read from `src`, immutable between the
passes -- including the post-move rule (a procreator competes as a
newborn), derived from the `src` age and the `GEN_PROC` parameter.

== The quad trees

Each tile has two trees, one per pass, and they share one node shape: a
flat array of `u32`, one word per node, depth $t - 2$ (the leaves are the
tile's $4 times 4$ blocks). In both, a node with
`value == 0` has nothing below it, so the descent skips it without
touching its children.

- *The occupancy tree* (for pass 1): the word's meaning is fixed by the
  node's level, which the descent already knows. At the leaf level it
  is the $4 times 4$ type mask (two bits per cell: empty, rock, rabbit,
  fox); above the leaves it is the number of animals in the subtree.
  A leaf holding only rocks and empty cells is skipped by its parent's
  zero count. Pass 1 descends from each root and visits only leaves
  with animals -- it walks animals, not cells, $O(A)$ visited nodes
  under the $log_4 N$ descent.
- *The claims tree* (for pass 2): every node is a count. A leaf's
  `value` is the number of _claimed_ cells in the block -- cells some
  animal chose to move into, whether or not another chose the same
  one; an internal node sums its children. Pass 2 goes block by
  block, descending only into blocks with claims and resolving each
  claimed cell's direction bits in turn. Indexing claims rather than
  conflicts matters: a cell with a single claimant still needs pass 2
  (to eat, reset ages, or leave a newborn), and "conflict" is a
  property pass 2 discovers, not one it can be indexed by.

Pass 2 keeps the occupancy tree current: for every animal that moves
it rewrites the two cells' fields of the type masks of the leaf the
animal left and the leaf it arrived in, and adjusts the counts on both
paths up -- it already touches both cells as a mover; an animal that
dies only clears its cell. The claims counts reset with one `memset`
per tile per sub-step, by the tile's owner: a $128 times 128$ tile has
1 024 leaves plus 341 internal nodes, about 5.5 KB of `u32`, which fits
in L1 -- which is why no epoch or double-buffering scheme is worth its
code here.

A block's claims may come from up to four neighbouring blocks -- a cell
in a block's corner can be claimed from the block's north, east, south
and west neighbours -- so pass 2 may need to load a neighbouring block:
up to three, in the corner cases. A neighbour block in the same tile is
index arithmetic on the Morton code; one across a tile edge goes through
the tile's `neighbour` link to the neighbouring tile, and may belong to
another worker. About $4 \/ 2^t$ of the cells sit on a tile edge, which is what
keeps $t$ from being small (@layout).

#note-box(label: "Worker count")[
  The four in the tree is the fan-out of every quad (and the claim
  nibble width), not a constraint on the worker count. A zone is a run
  of tile slots, of any length, cut by the load balancer (@balance), so
  any $T$ fits; the tile count only has to be a few times $T$. Zones are
  whole tiles, so no two workers share a tile's grid bytes, claim bytes
  or trees -- except for writes across a tile edge into a neighbour's
  tile (claims in pass 1, departures in pass 2), which are atomic. Only
  the N, E, S and W tiles are ever involved: animals move orthogonally.
]

== Memory layout: tiles of quads <layout>

The cell array, the ages and the claim array are stored in tiles of
$2^t times 2^t$ cells, each tile in quad (Z / Morton) order. Inside a
tile, the cells are cut into four quadrants, each quadrant into four, and
so on down to single cells; at every level a quad is one contiguous run,
its four children in the order top-left, top-right, bottom-left,
bottom-right. No level is a row-major matrix of blocks: a $2 times 2$
quad is one grid byte, a $4 times 4$ block is a 4-byte run of the grid
(and an 8-byte run of the claims) covering 16 cells, and every larger
quad is the four quads below it back to back. This is the order of the
tile's quad-tree leaves, so the arrays and the trees index each other
with no translation, and every subtree is one sequential stream of the
grid, the ages and the claims.

*Why tiles, not one square.* A single quad tree over the whole world
needs a $2^k times 2^k$ square, and so would every array: a
$1100 times 1100$ world would pay for $2048 times 2048$ (3.5$times$), a
$100 times 10 000$ one for $16 384^2$ (268$times$). With tiles, only the
edge tiles are padded, by less than one tile per edge:

#align(center, table(
  columns: 4,
  align: (left, right, right, right),
  inset: (x: 7pt, y: 4pt),
  table.header([*World*], [*One square*], [*Tiles, $t = 5$*], [*Tiles, $t = 7$*]),
  [$200 times 200$],       [1.64$times$], [1.25$times$], [1.64$times$],
  [$1100 times 1100$],     [3.47$times$], [1.04$times$], [1.10$times$],
  [$20 000 times 20 000$], [2.68$times$], [1.00$times$], [1.01$times$],
))

*The parent tree.* The tile grid -- $ceil(R \/ 2^t) times ceil(C \/ 2^t)$
tiles -- is itself indexed by a quad tree, a count tree whose leaf is the
animal count of a tile (the root of that tile's occupancy tree). The
parent is padded to a power-of-two square too, but a padded tile costs one
zero word in the parent and no cell memory: the real tiles are stored
densely in the parent's Morton order, padded positions skipped -- the
slots are assigned by walking the tile quads in that order and skipping
the quads outside the grid, $O(k)$ for $k$ tiles even for a very
elongated world -- and a row-major slot table, one entry per real tile,
maps `(trow, tcol)` to the tile's slot. A contiguous run of slots is
therefore a compact 2-D region of the world -- which is what makes runs
of slots good zones (@balance).

*One allocation.* Everything the simulation keeps lives in one zeroed,
64-byte-aligned block, carved as

#align(center, text(size: 9pt)[
  tile blocks (slot order) #sym.bar `WatorTile[k]` #sym.bar `slot_of[k]` #sym.bar parent nodes
])

and each tile block holds, widest element first so every array stays
aligned, its two trees, the four age arrays, the two grids and the
claims, padded to a cache line -- 158 400 bytes at $t = 7$. A worker's
zone, a run of slots, is therefore one contiguous range of that block:
the memory the worker is attributed, never sharing a cache line with
another worker's. The block comes from `calloc`, which hands large blocks
back as fresh zero pages; a page lands on the NUMA node of the thread
that first writes it, so a worker that touches its zone first gets it
local -- loading writes only the tiles that hold an object. A
$20 000 times 20 000$ world reserves its 3.9 GB but, until the run
starts, occupies about 5 MB.

*Choosing $t$.* $t$ is fixed at load from $R$ and $C$ alone, and trades
the balancer's granularity against the cost at tile edges. A neighbour
inside the tile is index arithmetic; one across an edge is a branch plus
a link to the neighbouring tile, and about $4 \/ 2^t$ of the cells are
on an edge -- 23% at $t = 4$, 6% at $t = 6$. Hence $2 <= t <= 7$
($4 times 4$ leaves at the bottom, a tile's arrays within L1/L2 at the
top), and the largest $t$ that gives at least 64 tiles -- four per worker
at the most workers we run, 16 (to be tuned). $T$ does not enter: the
world is allocated when it is loaded, before the worker count is known,
and every $T$ then runs on the same layout, which keeps the speedups
comparable. The $20 000 times 20 000$ benchmark worlds take $t = 7$:
$157 times 157$ tiles; the assignment's $200 times 200$ inputs take
$t = 4$, $13 times 13$ tiles, where the edge cost is highest -- but at
40 000 cells, synchronisation dominates anyway. The worker count is
capped at the tile count, so every zone has at least one tile.

Two packing options sit on top of this layout, and the choice between
them is a consideration rather than a decision:

- *Cell array as `u32[]`*: one word per block -- the same two bits per
  cell as the byte grid, so the $4 times 4$ type mask is the word.
  Reads a whole block at once, and the leaf `value` is the loaded
  word; single-cell access stays a shift-mask / read-modify-write, as
  with bytes.
- *Claim array as `u64[]`*: one word per block -- one nibble per cell,
  all 16 cells' direction bits in a single word. The same $4 times 4$
  grain as the cell array, so the two layouts map one-to-one; a
  block's claims are one atomic RMW instead of eight.

The byte layouts -- four cells per grid byte, two per claim byte -- are
the alternative: narrower atomics and single-row access, more operations
per block. The tree makes the word layouts cheap to use, because the
leaves already work at block grain; whether they pay off in the
benchmark is a Results question.

== The two passes

#step-block(1, "Pass 1 -- choose", [
  Each worker walks the occupancy trees of its tiles, skipping empty
  tiles (a zero leaf in the parent) and empty leaves. For each animal, compute its direction (five reads of `src`,
  the starvation check before the fall-back for foxes) and record:
  - *stays* / *dies*: a departure status in the worker's own scratch --
    the animal does not touch the claim array;
  - *moves*: set its direction's bit in the destination's nibble with
    `atomic_fetch_or` on the destination's claim byte (the tiled index
    above), shifted by $4 (c mod 2)$. The OR is idempotent, so
    redundant sets from different claimants are harmless. If the value
    `fetch_or` returns shows the nibble was zero, this claimant is the
    cell's first: it increments the destination leaf's count in the
    claims tree of the destination's tile, and the counts on its path up
    to that tile's root, with
    `atomic_fetch_add`, so pass 2 finds the cell. Later claimants see a
    non-zero nibble and leave the tree alone, so each claimed cell is
    counted exactly once.

  Pass 1 therefore _builds_ the claims tree as a by-product: it is the
  one pass that knows every destination. The claim bytes and the claims
  tree are the only shared structures written. Atomicity covers the
  zone-boundary case -- a claim across a tile edge into another worker's
  tile; interior bytes are uncontended and the fetch-or is a single
  cached RMW. The trees stop at the tile roots, so there is no shared
  root for every worker to hammer.
])

#step-block(2, "Pass 2 -- solve", [
  Each worker walks the claims trees of its tiles, visiting only blocks
  with claimed cells. For each non-zero nibble: read each claimant from
  `src` by coordinate, resolve oldest-after-the-move wins (ties to the
  least hungry fox), write `dst`, and apply departures and procreation
  at the source cells. The destination's owner does all of it, even when
  a source sits in a neighbour tile: a source holds a mover of the
  current species, so nothing else claims it this sub-step and its `dst`
  has no other writer, and the source's owner never needs the outcome.
  This keeps every cross-tile access orthogonal -- no diagonal tile
  takes part. Update the occupancy tree for every animal that
  moved or died: the type-mask fields of the cells it left and entered,
  and the animal counts on their paths up. The claims tree needs no
  upkeep: it is only read here and cleared before the next pass 1.

  Pass 2 no longer scans the claim bytes: the claims tree indexes
  exactly the blocks that can have received an animal, so pass 2 is
  $O(A)$ visited work under the same $log_4 N$ descent. A claimed cell
  on a block edge may have claimants in a neighbouring block; the
  block-by-block order loads them by their tiled index, as above -- at
  most three neighbour blocks, in the corner cases, possibly in a
  neighbouring tile.
])

#note-box(label: "Sequential is T = 1")[
  Nothing changes with one worker: the atomics are uncontended, the tree
  is walked whole, and the one zone is every tile. The sequential run is this
  same algorithm, so one implementation serves every worker count, and
  the old pull kernel stays in the test suite as an independent oracle.
]

== Synchronisation

The two-pass form also halves the cross-worker window. A claim bit
written into my zone comes from a neighbour of the cell -- distance 1,
not distance 2 -- so pass 2's read window is one cell into the
neighbouring zone, where the pull kernel needed two (a neighbour's _choice_ depended
on its own neighbours). The `__wator_process_sync_wait` / `__wator_process_sync_publish` protocol is
reused with two publishes per sub-step:

#align(center, text(size: 9pt)[
  pass 1 #sym.arrow `progress_pass1++` #sym.arrow wait neighbours' `pass1` #sym.arrow pass 2 #sym.arrow `progress_substep++`
])

A worker's pass 2 reads claim bits its neighbours wrote in their pass 1,
so waiting for their `progress_pass1` is the old window rule one level
down. There is still no global barrier, and the "at least two rows per
zone" constraint becomes "at least one tile". With zones as runs of
tiles, a worker's neighbours are the owners of the tiles adjacent to its
own, on all four sides, not just the strips above and below: each worker
keeps a neighbour list, recomputed whenever the balancer moves the
zones. The simpler alternative -- one barrier per pass -- is the first
version to build, and the window version is worth its code only if the
barriers show up in the measurements.

== Load balancing <balance>

The zones follow the animals, not the area. Every `s_rebalance_every`
generations, after a barrier, the parent tree is rebuilt from the tiles'
occupancy roots, its leaves are walked in slot order with a running sum,
and the sum is cut into $T$ runs of about $A \/ T$ animals each: $O(k)$
for $k$ tiles. A zone is only its slot range `[tile_begin, tile_end)`,
so rebalancing moves no data -- the tiles stay where they are, and only
their owners change. Since slots follow the parent's Morton order, a run
is a compact region with a short boundary, which keeps the cross-zone
claims, the only atomics that contend, few. The granularity is one tile:
a zone's load is within one tile's count of $A \/ T$, which is why $t$ must
leave a few tiles per worker.

== Cost

Per sub-step, both passes are animal-indexed: pass 1 is
$O(A dot log_4 N)$, and pass 2 -- with the claims tree replacing the
claim-byte scan -- is $O(A dot log_4 N)$ too, worst case; the byte scan
that made it $O(R dot C\/8)$ is gone. Against the pull kernel's
$O(R dot C)$ with a heavy constant, the win grows with sparsity -- and
with `N_GEN`, because the foxes thin the rabbits out and long runs spend
most of their generations in the sparse regime. The price is the two
trees per tile (one `u32` per $4 times 4$ leaf plus a third more for the
internal nodes: about $N'\/3$ bytes each over all tiles) and the claim
array (four bits per cell, $N'\/2$ bytes), where $N' = k dot 4^t$ is the
cell count of the tiles, within a few percent of $R dot C$; the parent
tree and the slot table are a few words per tile.

In total that is about 9.7 bytes per cell: two worlds of grid
(0.25 bytes each) and ages (two `u16`, 4 bytes each), the claims (0.5)
and the trees (0.67). A $20 000 times 20 000$ world needs about 3.9 GB,
and the ages are 8 of the 9.7 bytes: narrowing them to `u8` when every
`GEN` parameter is below 255 would bring it down to about 2.3 GB.

#pagebreak()

= Results

#note-box(label: "TBD")[
  The benchmark has not been run yet; this section holds the evaluation
  plan until the numbers exist. It will compare the two kernels on the
  assignment inputs, on the unbalanced variants and on large worlds
  ($20 000 times 20 000$, about 3.9 GB), on the machines made available,
  for
  $T in {1, 2, 4, 8, 16}$ workers, reporting the time of the computation
  only (I/O excluded) with speedups against the sequential run and
  against one worker. Three measurements matter beyond the headline
  speedups: the dense-to-sparse drift over the 10 000 generation runs
  (where the animal-indexed cost should hold while the area-indexed one
  decays to `memcpy` overhead), the boundary between the atomic fetch-or
  and a scratch-exchange variant (each worker claiming into a private
  array, merged after the wait -- no atomic at all, at the price of $T$
  claim arrays), and the leaf size ($4 times 4$ against $8 times 8$).
  The tile layout adds three more: the tile size $t$ (edge-cell cost
  against balancing granularity), the load balancer on the unbalanced
  inputs (zone loads before and after a rebalance, and its period
  `s_rebalance_every`), and one barrier per pass against the
  neighbour-window synchronisation.
]

#pagebreak()

= Conclusion

The rules of Wa-Tor are local, but their conflict semantics force care:
"everyone moves at the same time" only holds if conflicts are resolved by
age rather than by visiting order, and starvation gates movement rather
than following it. Implementation 1 buys correctness from structure --
every cell computed from the immutable old world, no shared writes -- at
an area-indexed cost. Implementation 2 keeps the exact same semantics
while making the cost follow the animals: a quad tree to find them, four
claim bits packed two-cells-per-byte to record their choices, and a
choose/solve split whose only cross-worker dependency is one boundary
row instead of two. The sequential run is the $T = 1$ case of the same
code, which is how we think a shared-memory program should be built: one
algorithm, any worker count, and the interesting work in the data layout.
