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
make          # build libwator.a, libquadtree.a, ecosystem, ecosystem-seq and the tests
make test     # run the test program
make tsan     # rebuild with -fsanitize=thread and run the tests
make clean && make STATS=1   # print per-worker work / wait times to stderr
make clean && make REBALANCE=N   # recut the zones by load every N generations
```

Open items and decisions are tracked in `TODO.md`.

## Usage

```
./ecosystem [n_threads] < input_file > output_file
```

- `n_threads`: number of parallel workers (default: 1, run on the calling thread)
- `input_file`: the initial ecosystem state
- `output_file`: the final ecosystem state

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
neighbours to finish the pass before (see `sync.c`).

## Test Files

The `examples/` directory includes:
- Small worlds (`5x5`, `10x10`, `20x20`)
- Large worlds (`100x100`, `200x200`)
- Balanced and unbalanced test cases

Larger worlds (same density, optionally with every animal packed into
the top rows) come from `tools/genworld R C GEN SEED [TOP]` (built by
`make`); the report's larger-worlds table uses `1000 1000 1000 1`,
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
BIN=./ecosystem-seq THREADS=1 CSV=docs/results-seq.csv REPS=3 tools/bench.sh
typst compile docs/report.typ
```

# Authors

- António Lanção
- David Sá
- Henrique Teixeira
