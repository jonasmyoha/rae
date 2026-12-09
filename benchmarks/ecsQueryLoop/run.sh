#!/bin/sh
# benchmarks/ecsQueryLoop: the ECS query loop over two and three tables, 10 000
# entities, 1000 frames (Main.rae). Builds the release profile and prints, per
# scenario, the time a frame (best of three runs) and the allocations a frame.
# docs/ecs-refactor-perf.md has the numbers before and after the allocation-free
# lowering of the multi-table query loop.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
RAE_ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
BUILD="$HERE/build"
mkdir -p "$BUILD"
t() { seconds=$1; shift; perl -e 'alarm shift; exec @ARGV' "$seconds" "$@"; }
echo "load: $(uptime | sed 's/.*load averages*:[ ]*//')"
t 300 "$RAE_ROOT/compiler/bin/rae" build --target compiled --profile release \
  --entry "$HERE/Main.rae" --out "$BUILD/ecsQueryLoop" >/dev/null
t 300 "$BUILD/ecsQueryLoop" | grep 'RESULT,' | sed 's/.*RESULT,//' | awk -F, '{
  printf "%-30s %9.1f us a frame  %6d allocations a frame\n", $1, $2 / 1000.0, $3 }'
