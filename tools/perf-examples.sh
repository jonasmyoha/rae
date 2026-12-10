#!/bin/bash
# tools/perf-examples.sh <captures> [example ...]: build the examples and take profiler captures of
# their frame loops in real, visible windows, the same way every time (docs/ecs-refactor-perf.md,
# docs/profiling.md). macOS.
#
# Each example is built with `rae build --target compiled` into <captures>/bin, then run RUNS times
# (default 2), one app at a time, from the repository root, with:
#   RAE_PROFILE=1 RAE_PROFILE_AFTER=8 RAE_PROFILE_SECONDS=10 RAE_PROFILE_ALLOC_SITES=256
#   RAE_DRS=off RAE_RENDER_SCALE=1 RAE_PRESENT_MODE=immediate
# (past loading, ten seconds, one allocation in 256 traced; the resolution scaler held still;
# presenting without vsync where the surface allows it). The window is put at (40, 40) of the main
# screen and raised to the front when it opens and again when the capture begins (System Events' AXRaise; a hidden or covered window draws
# at a background rate and its numbers mean nothing), and a screenshot of the main display is taken
# in the middle of the capture (<example>-<run>.png) to show it was visible. 106 and 121 draw only on
# input, so they get the runtime's test pointer, sweeping a column of the window
# (RAE_GPU2D_TEST_POINTER; while it is set, waitEvents does not sleep, as a moving pointer would
# wake it). Summarize 121 with `tools/perf-table.py --frame-zone 121_ui_editor=render`. An app runs 30 s and is ended then. The captures are
# <captures>/<example>-<run>.json and .allocs.txt; tools/perf-table.py turns them into the doc's
# rows. Keep <captures> outside the repository; do not use the machine during a run. Without
# examples, the ones docs/ecs-refactor-perf.md measures. BUILD=0 reuses the binaries.
set -u
out=${1:?usage: tools/perf-examples.sh <captures> [example ...]}
shift
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
runs=${RUNS:-2}
examples=("$@")
if [ ${#examples[@]} -eq 0 ]; then
  examples=(136_walker_character 137_walker_forward 143_walker_forest 148_walker_game
    138_procgen_showcase 140_water_lake 141_ocean_fft 145_tile_streaming
    106_mobile_ui 121_ui_editor 134_metaballs_deferred)
fi
mkdir -p "$out/bin"
cd "$root" || exit 1
t() { seconds=$1; shift; perl -e 'alarm shift; exec @ARGV' "$seconds" "$@"; }
pause() { perl -e "select(undef,undef,undef,$1)"; }
# the window at (40, 40) of the main screen, wholly on it (an app may open it half off a screen of
# another size), and raised to the front
raise() {
  pid=$(pgrep -f "$out/bin/$1\$" | head -1)
  [ -n "$pid" ] && osascript -e "tell application \"System Events\" to tell (first process whose unix id is $pid) to set position of window 1 to {40, 40}" >/dev/null 2>&1
  pid=$(pgrep -f "$out/bin/$1\$" | head -1)
  [ -n "$pid" ] && osascript -e "tell application \"System Events\" to tell (first process whose unix id is $pid) to perform action \"AXRaise\" of window 1" >/dev/null 2>&1
}
pointer() {
  case "$1" in
    106_mobile_ui) echo "sweep:196,120,780,90" ;;
    121_ui_editor) echo "sweep:500,80,640,90" ;;
    *) echo "" ;;
  esac
}
if [ "${BUILD:-1}" != 0 ]; then
  for name in "${examples[@]}"; do
    entry="examples/$name/Main.rae"
    [ -f "$entry" ] || entry="examples/$name/main.rae"
    if t 400 compiler/bin/rae build --target compiled --entry "$entry" --out "$out/bin/$name" \
      > "$out/$name.build.log" 2>&1; then
      echo "$name built"
    else
      echo "$name BUILD FAILED (see $out/$name.build.log)"
    fi
  done
fi
for name in "${examples[@]}"; do
  for run in $(seq 1 "$runs"); do
    capture="$out/$name-$run.json"
    rm -f "$capture" "$capture.allocs.txt"
    RAE_PROFILE=1 RAE_PROFILE_AFTER=8 RAE_PROFILE_SECONDS=10 RAE_PROFILE_ALLOC_SITES=256 \
      RAE_PROFILE_OUT="$capture" RAE_DRS=off RAE_RENDER_SCALE=1 RAE_PRESENT_MODE=immediate \
      RAE_GPU2D_TEST_POINTER="$(pointer "$name")" \
      t 30 "$out/bin/$name" > "$out/$name-$run.log" 2>&1 &
    pause 4; raise "$name"
    pause 5; raise "$name"
    pause 5; screencapture -x -D 1 "$out/$name-$run.png"
    wait
    pkill -f "$out/bin/$name\$" 2>/dev/null
    if [ -s "$capture" ]; then echo "$name run $run captured"; else echo "$name run $run NO CAPTURE"; fi
    pause 2
  done
done
