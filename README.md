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
make          # build libwator.a, ecosystem, ecosystem-seq and the tests
make test     # run the test program
make tsan     # rebuild with -fsanitize=thread and run the tests
make clean && make STATS=1   # print per-worker work / wait times to stderr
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

The simulation divides the world into horizontal zones, each owned by a worker thread:

- **Zone Assignment**: Each worker owns rows `[row_begin, row_end)` of the grid
- **Communication**: Workers synchronize boundary rows with neighbors
- **Load Balancing**: zones are static strips of equal height; rows with
  no animals nearby are copied instead of computed (measurements and
  reasoning in the report)

The implementation follows a two-phase generation:
1. **Rabbit sub-step**: All rabbits move and reproduce
2. **Fox sub-step**: Foxes hunt, move, and reproduce

This ordering ensures foxes see the updated rabbit positions after each generation.

Each sub-step runs in two passes over the worker's zone:
1. **Choose**: every animal computes its direction once and stores it in
   the worker's `dirs` array (its rows plus a 1-row halo it recomputes
   itself, so no extra sync is needed)
2. **Update**: every cell reads the stored directions of its neighbours
   to see who arrives, and resolves conflicts by age and hunger

The first version recomputed each neighbour's direction from inside every
cell (up to 5 times per animal); caching them is 1.2-1.5x faster.

## Test Files

The `examples/` directory includes:
- Small worlds (`5x5`, `10x10`, `20x20`)
- Large worlds (`100x100`, `200x200`)
- Balanced and unbalanced test cases

`ecosystem-seq` is the sequential baseline: the same sources built with
`-DWATOR_SEQUENTIAL` (one worker, no threads, no atomics); it ignores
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
