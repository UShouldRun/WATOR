# WATOR - Parallel Ecosystem Simulation

A parallel simulation of a predator-prey ecosystem,
originally created by Alexander K. Dewdney for
Scientific American (December 1984).

## Overview

Simulate an ecosystem of **rabbits** (prey) and **foxes**
(predators) on a grid world. Foxes hunt rabbits, rabbits
reproduce, and the population dynamics evolve over
generations according to deterministic rules.

The simulation runs in parallel across multiple worker
threads, each responsible for a zone of the world grid.

## The Name: Wa-Tor

**Wa-Tor** is the name of the planet the animals live on.
It comes from **Water Torus**: the world is a torus
(donut-shaped surface), so an animal walking off the top
edge reappears at the bottom, and off the left edge
reappears at the right.

The simulation was devised by A. K. Dewdney and
published in Scientific American (December 1984) in
his "Computer Recreations" column, under the title
"Sharks and fish wage an ecological war on the toroidal
planet Wa-Tor". Our version replaces the original
sharks and fish with foxes and rabbits.

## Rules

### Rabbits
- Move to empty adjacent cells (north, east, south, west)
- Procreate every `GEN_PROC_RABBITS` generations: when old enough and
  moving, they leave a newborn behind and both ages reset

### Foxes
- Try to eat a rabbit in an adjacent cell
- If no rabbits, try to move to an empty cell
- Starve and die after `GEN_FOOD_FOXES` generations without eating
- Procreate every `GEN_PROC_FOXES` generations (same rule as rabbits)

### Rocks
- Static obstacles that no animal can occupy

### Movement Selection
The candidate cells are numbered clockwise from north, `0..P-1`, and the
animal picks `(generation + row + col) mod P`. Animals that land on the
same cell are resolved by oldest procreation age, then (foxes) least
hungry.

## Building

```
make          # build the components, ./ecosystem and build/{ecosystem-seq,twator,genworld}
make test     # run the test program
make tsan     # rebuild with -fsanitize=thread and run the tests
make clean && make STATS=1   # print per-worker work / wait times to stderr
make clean && make REBALANCE=N   # recut the zones by load every N generations
```

The code is four components, each `lib/<name>/{include,src,build}` with a
public and a private header, built as a static `lib<name>.a`: `wator` (the
world and the simulation), `quadtree` (the occupancy and claims trees),
`wator_io` (reading and writing worlds: `wator_io_text.c` and
`wator_io_binary.c`, two codecs behind one interface) and `journal` (the
log). `src/main.c` uses them. `make` puts `ecosystem` in the root (the
course runs `./ecosystem`) and every other program in `build/`.

Errors and diagnostics go through the journal (`lib/journal`)
on top of the author's C libraries (github.com/UShouldRun): **OdenJournal**
(logging), **CString8** (strings), **Arena-Allocator** (arenas) and
**CVector** (header only). The makefile uses, in order: `lib/vendor/` if it
exists (it is committed); the installed copies (`make install` in each repo) if the compiler
finds `<logger/logger.h>`; otherwise it clones the pinned commits into
`lib/vendor/` on the first build (git and network needed once; `make vendor`
does the same on purpose, for an offline copy).

## Usage

```
./ecosystem [n_threads] < input_file > output_file
```

- `n_threads`: number of parallel workers (default: 1, run on the calling thread)
- `input_file`: the initial ecosystem state
- `output_file`: the final ecosystem state

That is the course interface (text on stdin and stdout). For larger worlds
there are options; reading and writing then use `n_threads` threads too:

```
./ecosystem [n_threads] [-i input] [-o output] [-b] [-c] [-v]
```

- `-i input` / `-o output`: files instead of stdin / stdout (a regular file
  is mapped and parsed in parallel, and written with parallel `pwrite`s)
- `-b`: write the binary format instead of text; the input format is
  detected, so binary input needs no flag
- `-c`: convert only: read and write, no simulation (N_GEN is kept)
- `-v`: verbose: read and write times, with call sites

The simulation time (I/O excluded) is printed to stderr either way.

### Binary format

For the extra, larger worlds (`lib/wator_io/include/wator_format.h`): a 48-byte
header (magic `WATORBN1`, the 6 parameters, the object count) and the grid
itself, row-major, 2 bits per cell (0 empty, 1 rock, 2 rabbit, 3 fox): a
10000x10000 world is 25 MB instead of 111 MB of text, and is read and
written with no parsing. On that world, end to end with N_GEN = 0, the old
`fscanf`/`fprintf` I/O took 1.86 s; the new text I/O 0.83 s on 1 thread and
0.18 s on 16; binary 0.10 s on 16.

```
build/genworld -b 10000 10000 20 8 > world.bin             # generate (binary)
./ecosystem 16 -b -i world.bin -o final.bin                # run
./ecosystem 16 -c -i final.bin -o final.txt                # back to text
./ecosystem 1 -c -b < examples/input200x200 > in.bin       # text to binary
```

### Example

```
./ecosystem 4 < examples/input5x5 > examples/output5x5
```

### Input Format
```
GEN_PROC_RABBITS GEN_PROC_FOXES GEN_FOOD_FOXES N_GEN R C N
ROCK X Y
RABBIT X Y
FOX X Y
...
```

### Output Format
Same format as input, showing final state.

## Parallel Implementation

The world is stored as square tiles of `2^t x 2^t` cells (`t` from the
world size: the largest tile that still gives 64 tiles), cells inside a
tile in Z (Morton) order: 2 bits of type per cell, `u16` ages in their
own arrays, everything in one aligned allocation. Each tile has two
quad trees over its 4x4 blocks: the *occupancy* tree (animals per
block) and the *claims* tree (claimed cells per block), so both passes
skip empty blocks.

- **Zone Assignment**: each worker owns a run of tiles in Morton order
  (a compact 2-D region), `[tile_begin, tile_end)`
- **Communication**: a worker reads its neighbours' boundary cells and
  writes claim bits into their tiles; its neighbours are the owners of
  the tiles N, E, S, W of its own
- **Load Balancing**: the zones are cut by load (animals + 1 per tile)
  at the start and recut every 10 generations (`make REBALANCE=N`; 0 =
  static): worker 0 waits for all, recuts, relinks the neighbours and
  releases them. No data moves; measurements in the report

The implementation follows a two-phase generation:
1. **Rabbit sub-step**: All rabbits move and reproduce
2. **Fox sub-step**: Foxes hunt, move, and reproduce

This ordering ensures foxes see the updated rabbit positions after each generation.

Each sub-step runs in two passes, with a publish after each:
1. **Choose**: every animal picks its direction, writes its own cell
   (stays, dies, leaves it empty or leaves a newborn) and sets its bit in
   the destination's claim nibble (atomic `fetch_or`, the only write
   that may cross into another worker's tile)
2. **Solve**: after the neighbours' choose, every claimed cell takes the
   oldest claimant (after the move), ties to the least hungry fox

Between recuts there is no global barrier: a worker only waits for its
neighbours to finish the pass before (see `wator_sync.c`).

## Test Files

The `examples/` directory includes:
- Small worlds (`5x5`, `10x10`, `20x20`)
- Large worlds (`100x100`, `200x200`)
- Balanced and unbalanced test cases

Larger worlds (same density, optionally with every animal packed into
the top rows) come from `build/genworld R C GEN SEED [TOP]` (built by
`make` from `tools/genworld.c`); the report's larger-worlds table uses `1000 1000 1000 1`,
`1000 1000 1000 2 0.2` and `2000 2000 300 3`.

`ecosystem-seq` is the sequential baseline: the same sources built with
`-DWATOR_SEQUENTIAL` (one worker, no threads, no sync, no atomics); it ignores
`n_threads`.

## Performance

`tools/bench.sh` runs every example for 1, 2, 4, 8 and 16 workers,
diffs the output against the reference and writes a CSV of the
simulation times (I/O excluded). The report's Results tables and
speedup chart are read from these two CSVs, so after benchmarking just
recompile the report:

```
CSV=docs/results.csv REPS=3 tools/bench.sh
BIN=./build/ecosystem-seq THREADS=1 CSV=docs/results-seq.csv REPS=3 tools/bench.sh
typst compile docs/report.typ
```

`tools/lab_bench.sh` is the full run for the lab machine: it builds the
sequential, static-zone (`REBALANCE=0`) and recut (`REBALANCE=10`)
binaries, generates the larger worlds of the report, runs every input
for 1 to 128 workers, checks every output, and writes the CSVs, a
static-vs-recut summary and the machine description. Every finished
(build, input, workers) row is a checkpoint: after a crash or a lost
session, run the same command again and it resumes where it stopped.

`make lab-zip` puts in `build/lab/` the script and `wator-lab.zip`, only
what the run needs (sources, vendored libraries, examples, `.git`).
Copy that folder to the machine, start the script there detached, and it
unzips the project, runs, and after the standard inputs and again after
the extra worlds rsyncs a zip of the results to `SEND_TO` over SSH:

```
rsync -av build/lab/ LOGIN@MACHINE:lab/
ssh LOGIN@MACHINE 'cd lab && SEND_TO=USER@LAPTOP:wator-results/ nohup bash lab_bench.sh >> lab_bench.log 2>&1 &'
```

Options are at the top of the script.

# Authors

- António Lanção
- David Sá
- Henrique Teixeira
