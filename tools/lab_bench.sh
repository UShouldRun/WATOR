#!/usr/bin/env bash
# Full benchmark for the lab machine: static zones and recut zones, 1 to 128
# workers, on the course inputs and on larger generated worlds; resumable.
#
# How it is run (from another computer, the laptop):
#   make lab-zip                          # build/lab/: wator-lab.zip + this script
#   rsync -av build/lab/ LOGIN@MACHINE:lab/
#   ssh LOGIN@MACHINE
#   cd lab && SEND_TO=USER@LAPTOP:wator-results/ nohup bash lab_bench.sh >> lab_bench.log 2>&1 &
# The script unzips wator-lab.zip into wator-lab/ and runs there. It zips
# the results after the standard inputs and again after the extra worlds,
# and rsyncs each zip back to SEND_TO over SSH (the laptop must accept SSH
# from the machine). If it cannot, fetch them from the laptop instead:
#   rsync -av LOGIN@MACHINE:lab/wator-lab/lab-results/ ./wator-results/
#
# What it does, all inside one output directory (default bench-<host>/):
#   1. records the machine (CPU, cores, NUMA, gcc) in machine.txt;
#   2. builds three binaries from this checkout into bin/:
#        ecosystem-seq     sequential baseline (-DWATOR_SEQUENTIAL)
#        ecosystem-static  zones fixed at the start   (make REBALANCE=0)
#        ecosystem-recut   zones recut every $RECUT generations (default build)
#   3. puts the inputs in worlds/: the course examples (text, stdin/stdout)
#      with their reference outputs, plus generated worlds in the binary
#      format (build/genworld -b; ecosystem -b -i ... -o ...): the larger
#      worlds of the report (LARGE) and extra, varied ones (EXTRA: up to
#      10000x10000, packed, wide, tall), whose reference output is the
#      sequential build's;
#   4. runs every (input, worker count), static and recut back to back so
#      both see the same machine state, diffing every output against the
#      reference, into results-seq.csv, results-static.csv, results-recut.csv;
#   5. writes summary.txt (static vs recut side by side) and zips the
#      results into lab-results/ in the checkout, twice:
#        wator-lab-<host>-<id>-1-standard.zip  the course examples and LARGE
#        wator-lab-<host>-<id>-2-all.zip       everything, EXTRA included
#      (<id> is random, so zips from two machines never share a name) and
#      rsyncs each to SEND_TO over SSH.
#
# Checkpoints: each (build, input, workers) row is appended to its CSV as
# soon as its repetitions finish, and every step skips what is already in
# the output directory. After a crash, a reboot or a lost session, run the
# same command again: it resumes at the first unfinished row. The binaries
# are kept, so a resumed run uses the same builds, with a warning if the
# sources changed since (RESET=1 starts over).
#
# Usage: from the project (tools/lab_bench.sh), or as a lone file next to
# wator-lab.zip (bash lab_bench.sh [zip]), which unzips it first:
#   tools/lab_bench.sh                       # everything, resumable
#   THREADS="1 8 64" REPS=1 tools/lab_bench.sh
#   CASES="100x100 200x200" tools/lab_bench.sh   # only these (names without "input")
#   LARGE=0 tools/lab_bench.sh               # without the report's larger worlds
#   EXTRA=0 tools/lab_bench.sh               # without the extra, varied worlds
#   RECUT=5 tools/lab_bench.sh               # recut period of the recut build
#   OUT=mydir tools/lab_bench.sh             # another output directory
#   RESET=1 tools/lab_bench.sh               # discard the checkpoints, start over
#   SEND_TO=me@laptop:wator/ tools/lab_bench.sh  # rsync each zip there (SSH)
#   WORK=~/w bash lab_bench.sh my.zip        # unzip my.zip into ~/w
#   TIMEOUT=900 tools/lab_bench.sh           # seconds per run before it counts as hung
#
# Long run (a few hours on 16 hardware threads with the defaults, most of
# it the EXTRA worlds; EXTRA=0 for about an hour): start it
# detached so a dropped SSH session does not kill it, e.g.
#   nohup bash lab_bench.sh >> lab_bench.log 2>&1 &
#
# A world has at most as many workers as tiles (wator_run caps T): 5x5 runs
# at most 4, 10x10 9, 20x20 25 workers; 100x100 and 200x200 have 169 tiles.
#
# To feed the report afterwards (its tables use the recut build, 1-16 workers):
#   unzip the zip into docs/lab/<host>-<id>/, then
#   cp docs/lab/<host>-<id>/results-recut.csv docs/results.csv
#   cp docs/lab/<host>-<id>/results-seq.csv   docs/results-seq.csv
#   typst compile docs/report.typ

set -u

# The project to measure: the one holding this script, or else the zip of
# `make lab-zip` (first argument, default ./wator-lab.zip), unzipped into
# WORK (default ./wator-lab) once; a resumed run reuses that folder. Then
# run the project's script from a private copy (removed at exit), so the
# file can change on disk without breaking the run.
if [[ -z ${LAB_BENCH_ROOT:-} ]]; then
  here=$(cd "$(dirname "$0")" && pwd)
  if [[ -f $here/../makefile && -d $here/../lib/wator ]]; then
    LAB_BENCH_ROOT=$(cd "$here/.." && pwd)
  else
    zip=${1:-wator-lab.zip}
    LAB_BENCH_ROOT=${WORK:-$PWD/wator-lab}
    if [[ ! -f $LAB_BENCH_ROOT/makefile ]]; then
      [[ -f $zip ]] || { echo "ERROR: $zip not found (make lab-zip builds it; rsync it here)"; exit 1; }
      echo "unzipping $zip into $LAB_BENCH_ROOT"
      mkdir -p "$LAB_BENCH_ROOT"
      if command -v unzip > /dev/null; then
        unzip -q -o "$zip" -d "$LAB_BENCH_ROOT"
      else
        python3 -m zipfile -e "$zip" "$LAB_BENCH_ROOT"
      fi || { echo "ERROR: cannot unzip $zip"; exit 1; }
    else
      echo "using $LAB_BENCH_ROOT (already unzipped)"
    fi
  fi

  copy=$(mktemp) && cp "$LAB_BENCH_ROOT/tools/lab_bench.sh" "$copy" || exit 1
  LAB_BENCH_ROOT=$LAB_BENCH_ROOT LAB_BENCH_COPY=$copy LAB_BENCH_CWD=$PWD exec bash "$copy"
fi

ROOT=$LAB_BENCH_ROOT
cd "$ROOT"

HOST=$(hostname -s)
THREADS=${THREADS:-"1 2 4 8 16 32 64 128"}
REPS=${REPS:-3}
RECUT=${RECUT:-10}
LARGE=${LARGE:-1}
EXTRA=${EXTRA:-1}
CASES=${CASES:-}
SEND_TO=${SEND_TO:-}
RESET=${RESET:-0}
TIMEOUT=${TIMEOUT:-1800}
OUT=${OUT:-bench-$HOST}

log()  { printf '[%s] %s\n' "$(date '+%F %T')" "$*"; }
die()  { log "ERROR: $*"; exit 1; }

HEAD=$(git rev-parse --short HEAD 2>/dev/null || echo none)
# Fingerprint of the measured code (not the report or the results), so
# commits that touch only docs, like this script's own, do not count.
CODE=$(cat lib/*/src/*.c lib/*/include/*.h src/*.c tools/genworld.c makefile 2>/dev/null | cksum | cut -d' ' -f1)

[[ $RESET == 1 ]] && rm -rf "$OUT"
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)

# A resumed run keeps the binaries it built first, so every row measures
# the same code; say so if the sources have changed since.
if [[ -f $OUT/code ]]; then
  log "resuming in $OUT"
  [[ $(cat "$OUT/code") == "$CODE" ]] ||
    log "WARNING: the sources changed since this run started (at $(cat "$OUT/commit")); it keeps measuring the binaries built then (RESET=1 to rebuild and start over)"
else
  echo "$HEAD" > "$OUT/commit"
  echo "$CODE" > "$OUT/code"
  log "starting in $OUT"
fi

# This run's id, random and kept in $OUT: it names the zips, so zips from
# two machines (even with the same host name) never collide.
[[ -s $OUT/run-id ]] || od -An -N3 -tx1 /dev/urandom | tr -d ' \n' > "$OUT/run-id"
RUN="$HOST-$(cat "$OUT/run-id")"
ZIPS="$ROOT/lab-results"

# Checked up front, so a long run does not end in a surprise.
if [[ -z $SEND_TO ]]; then
  log "WARNING: SEND_TO not set: the result zips stay in $ZIPS"
else
  command -v rsync > /dev/null || log "WARNING: rsync not found: the zips will stay in $ZIPS"
  if [[ $SEND_TO == *:* ]] && ! timeout 30 ssh -o BatchMode=yes "${SEND_TO%%:*}" true 2> /dev/null; then
    log "WARNING: cannot log in to ${SEND_TO%%:*} without a password now: the zips stay in $ZIPS if sending fails"
  fi
fi

# ---------- 1. machine ----------
if [[ ! -s $OUT/machine.txt ]]; then
  {
    echo "host:  $(hostname)"
    echo "date:  $(date -Is)"
    echo "nproc: $(nproc)"
    echo "gcc:   $(${CC:-gcc} --version | head -n 1)"
    echo "git:   $HEAD"
    echo
    lscpu 2>/dev/null
    echo
    command -v numactl > /dev/null && numactl --hardware
    echo
    free -h 2>/dev/null
  } > "$OUT/machine.txt"
fi
log "machine: $(nproc) hardware threads, $(grep -m1 'Model name' "$OUT/machine.txt" | sed 's/.*: *//')"

# ---------- 2. builds ----------
B="$OUT/bin"
mkdir -p "$B"
build() {  # build <REBALANCE value> <name for ecosystem>
  make clean > /dev/null
  if ! make -j"$(nproc)" REBALANCE="$1" ecosystem build/ecosystem-seq build/genworld > "$OUT/build-$2.log" 2>&1; then
    die "build failed (REBALANCE=$1), see $OUT/build-$2.log"
  fi
  cp ecosystem "$B/ecosystem-$2.tmp" && mv "$B/ecosystem-$2.tmp" "$B/ecosystem-$2"
}
if [[ ! -x $B/ecosystem-static || ! -x $B/ecosystem-recut || ! -x $B/ecosystem-seq || ! -x $B/genworld ]]; then
  log "building static (REBALANCE=0)"
  build 0 static
  log "building recut (REBALANCE=$RECUT)"
  build "$RECUT" recut
  cp build/ecosystem-seq "$B/" && cp build/genworld "$B/"
else
  log "builds: kept from the first run"
fi

# ---------- 3. worlds ----------
W="$OUT/worlds"
mkdir -p "$W"
cp -n examples/input* examples/output* "$W/" 2> /dev/null

# Generated worlds, binary (genworld -b, read with ecosystem -i, written
# with -o -b): parsing and printing text would dominate them. Each line:
# set name R C GEN SEED [TOP]. LARGE: the larger worlds of the report.
# EXTRA: more, varied worlds (bigger, packed, skinny), only in these runs.
# Their reference is the sequential build's output.
gen_world() {  # gen_world <name> <genworld args...>
  local name=$1; shift
  if [[ -n $CASES && " $CASES " != *" $name "* ]]; then return 0; fi
  [[ -s $W/input$name.bin && -s $W/output$name.bin ]] && return 0
  log "generating $name ($*) and its reference (sequential run)"
  "$B/genworld" -b "$@" > "$W/input$name.bin.tmp" && mv "$W/input$name.bin.tmp" "$W/input$name.bin" ||
    die "genworld $name failed"
  "$B/ecosystem-seq" -b -i "$W/input$name.bin" -o "$W/output$name.bin.tmp" 2> "$W/seq-$name.log" &&
    mv "$W/output$name.bin.tmp" "$W/output$name.bin" || die "reference run of $name failed (see $W/seq-$name.log)"
}
WORLDS='
large 1000x1000         1000  1000  1000 1
large 1000x1000_top20   1000  1000  1000 2 0.2
large 2000x2000         2000  2000  300  3
extra 4000x4000         4000  4000  100  4
extra 4000x4000_top10   4000  4000  100  5 0.1
extra 1000x16000_wide   1000  16000 100  6
extra 16000x1000_tall   16000 1000  100  7
extra 10000x10000       10000 10000 20   8
'

# Generates the worlds of one set (large or extra); fills `names` with
# those to run (CASES filters them).
gen_set() {  # gen_set <large|extra>
  local set name args
  names=()
  while read -r set name args; do
    [[ $set != "$1" ]] && continue
    # shellcheck disable=SC2086
    gen_world "$name" $args
    if [[ -z $CASES || " $CASES " == *" $name "* ]]; then names+=("$name"); fi
  done <<< "$WORLDS"
}

# Fills `names` with the course examples to run (CASES filters them).
course_names() {
  local inp n
  names=()
  for inp in "$W"/input*; do
    n=${inp#"$W"/input}
    [[ $n == *.tmp || $n == *.bin ]] && continue
    if [[ -z $CASES || " $CASES " == *" $n "* ]]; then names+=("$n"); fi
  done
}

# ---------- 4. runs ----------
HEADER='case,threads,reps,avg_ms,min_ms,speedup,status,times_ms'
TMP_OUT=$(mktemp); TMP_ERR=$(mktemp)
trap 'rm -f "$TMP_OUT" "$TMP_ERR" "${LAB_BENCH_COPY:-}"' EXIT

# One checkpoint row: REPS runs of <binary> on <case> with <workers>,
# appended to <csv> in the format of tools/bench.sh (speedup against the
# same build on 1 worker when that row exists). Skipped if already there.
run_one() {  # run_one <binary> <csv> <case> <workers>
  local bin=$1 csv=$2 name=$3 t=$4
  local inp="$W/input$name" ref="$W/output$name" bin_io=0
  if [[ -f $W/input$name.bin ]]; then  # a generated world: binary files
    inp="$W/input$name.bin" ref="$W/output$name.bin" bin_io=1
  fi

  [[ -s $csv ]] || echo "$HEADER" > "$csv"
  grep -q "^$name,$t," "$csv" && return 0

  if [[ ! -f $inp || ! -f $ref ]]; then
    log "skip $name: missing input or reference"
    return 0
  fi

  local r ms runs="" sum=0 min="" bad=0 rc
  for ((r = 1; r <= REPS; r++)); do
    if (( bin_io )); then
      timeout "$TIMEOUT" "$bin" "$t" -b -i "$inp" -o "$TMP_OUT" 2> "$TMP_ERR"
    else
      timeout "$TIMEOUT" "$bin" "$t" < "$inp" > "$TMP_OUT" 2> "$TMP_ERR"
    fi
    rc=$?
    ms=$(sed -n 's/.*simulation time: \([0-9.][0-9.]*\) ms.*/\1/p' "$TMP_ERR")
    [[ -z $ms ]] && ms=0
    if (( rc != 0 )) || ! cmp -s "$TMP_OUT" "$ref"; then
      bad=$((bad + 1))
      log "  !! $(basename "$bin") $name t=$t rep $r: exit $rc, output $(cmp -s "$TMP_OUT" "$ref" && echo ok || echo differs)"
    fi
    sum=$(awk -v a="$sum" -v b="$ms" 'BEGIN { printf "%.6f", a + b }')
    runs+="${runs:+ }$ms"
    if [[ -z $min ]] || awk -v a="$ms" -v b="$min" 'BEGIN { exit !(a < b) }'; then min=$ms; fi
  done

  local avg base speedup status
  avg=$(awk -v s="$sum" -v n="$REPS" 'BEGIN { printf "%.3f", s / n }')
  base=$(awk -F, -v c="$name" '$1 == c && $2 == "1" { print $4 }' "$csv")
  speedup=$(awk -v a="${base:-$avg}" -v b="$avg" 'BEGIN { printf "%.2f", (b > 0 ? a / b : 0) }')
  status=$( (( bad == 0 )) && echo OK || echo "MISMATCH($bad)")

  # One printf, one line: a crash leaves the row whole or absent.
  printf '%s,%s,%s,%s,%s,%s,%s,"%s"\n' \
    "$name" "$t" "$REPS" "$avg" "$min" "$speedup" "$status" "$runs" >> "$csv"
  printf '%-18s %-7s %4s workers  min %11s ms  %6sx  %s\n' \
    "$name" "$(basename "$bin" | sed 's/ecosystem-//')" "$t" "$min" "$speedup" "$status"
}

run_names() {  # run_names <name>...
  local name t
  log "$# inputs, workers: $THREADS, $REPS reps; $(( $# * (1 + 2 * $(wc -w <<< "$THREADS")) )) rows (done rows are skipped)"
  for name in "$@"; do
    run_one "$B/ecosystem-seq" "$OUT/results-seq.csv" "$name" 1
    for t in $THREADS; do
      run_one "$B/ecosystem-static" "$OUT/results-static.csv" "$name" "$t"
      run_one "$B/ecosystem-recut"  "$OUT/results-recut.csv"  "$name" "$t"
    done
  done
}

# ---------- 5. summary, zip, send ----------
# Zips the results so far into $ZIPS/wator-lab-<host>-<id>-<label>.zip and,
# with SEND_TO, copies it there with rsync over SSH.
__zip() {  # __zip <label>
  local zip="$ZIPS/wator-lab-$RUN-$1.zip"
  local files=("$OUT"/results-*.csv "$OUT/summary.txt" "$OUT/machine.txt")
  local logf
  for logf in "${LAB_BENCH_CWD:-$ROOT}/lab_bench.log" "$ROOT/lab_bench.log"; do
    if [[ -f $logf ]]; then
      files+=("$logf")
      break
    fi
  done

  mkdir -p "$ZIPS"
  rm -f "$zip"
  if command -v zip > /dev/null; then
    zip -q -j "$zip" "${files[@]}"
  else
    python3 -m zipfile -c "$zip" "${files[@]}"
  fi || { log "could not create $zip; the results are in $OUT"; return 1; }
  log "results zipped: $zip"

  [[ -z $SEND_TO ]] && return 0
  if rsync -a -e "ssh -o BatchMode=yes" "$zip" "$SEND_TO"; then
    log "sent to $SEND_TO"
  else
    log "could not send to $SEND_TO; the zip stays in $ZIPS"
  fi
}

publish() {  # publish <phase label>
  # Best-of-REPS times; speedups against the sequential build.
  awk -F, '
    FNR == 1 { file++; next }
    file == 1 { seq[$1] = $5; next }
    file == 2 { st[$1 "," $2] = $5; bad[$1 "," $2] = $7; keys[++n] = $1 "," $2; next }
    file == 3 { rc[$1 "," $2] = $5; if ($7 != "OK") bad[$1 "," $2] = $7 }
    END {
      printf "%-18s %7s %11s %11s %11s %8s %8s %7s  %s\n",
        "case", "workers", "seq ms", "static ms", "recut ms", "x static", "x recut", "st/rc", "status"
      for (i = 1; i <= n; i++) {
        split(keys[i], k, ",")
        s = seq[k[1]]; a = st[keys[i]]; b = rc[keys[i]]
        printf "%-18s %7s %11.3f %11.3f %11.3f %8.2f %8.2f %7.2f  %s\n",
          k[1], k[2], s, a, b, (a > 0 ? s / a : 0), (b > 0 ? s / b : 0), (b > 0 ? a / b : 0), bad[keys[i]]
      }
    }' "$OUT/results-seq.csv" "$OUT/results-static.csv" "$OUT/results-recut.csv" > "$OUT/summary.txt"
  cat "$OUT/summary.txt"

  mismatch=0
  grep -q MISMATCH "$OUT"/results-*.csv && mismatch=1
  (( mismatch )) && log "WARNING: some outputs differ from the reference (see the MISMATCH rows)"

  __zip "$1"
}

# ---------- phases ----------
# 1. standard: the course examples and the report's larger worlds (LARGE).
log "phase 1: standard inputs"
course_names
standard=("${names[@]+"${names[@]}"}")
if [[ $LARGE == 1 ]]; then
  gen_set large
  standard+=("${names[@]+"${names[@]}"}")
fi

run_names "${standard[@]+"${standard[@]}"}"
publish "1-standard"
status=$mismatch

# 2. extra: the bigger and uneven worlds (EXTRA), generated only now.
if [[ $EXTRA == 1 ]]; then
  log "phase 2: extra worlds"
  gen_set extra
  if (( ${#names[@]} )); then
    run_names "${names[@]}"
    publish "2-all"
    (( mismatch )) && status=1
  fi
fi

log "done: $OUT"
exit $status
