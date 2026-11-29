#!/usr/bin/env bash
# The gate of examples/155_fileBrowser, from the repo root:
#   bash examples/155_fileBrowser/tools/gate.sh [steps|memory] [<built app>]
# In a temporary folder it makes (and removes), with the app's state, the trash and every operation
# held there (RAE_FILE_BROWSER_STATE_DIR, RAE_FILES_TRASH, RAE_FILES_ONLY_IN):
#   steps (the default): the scripted run (RAE_FILE_BROWSER_SCRIPT=gate): walk into a folder, split,
#     copy to the other pane, rename, trash, undo; each step's line is compared with
#     tools/gate-expected.txt and its screenshot must not be blank; nothing is written outside;
#   memory: the memory test (RAE_FILE_BROWSER_SCRIPT=walk): a tree of 60 folders of 300 files walked
#     in and out for RAE_FILE_BROWSER_WALK_SECONDS (60); the live counts must level off.
# Without a built app it runs the example with `rae run`.
set -u
MODE="${1:-steps}"
APP="${2:-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
cd "$REPO" || exit 1
TEMPORARY="${TMPDIR:-/tmp}"
TMP="$(mktemp -d "${TEMPORARY%/}/rae-155-gate.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT
run() {
  if [ -n "$APP" ]; then
    perl -e 'alarm shift; exec @ARGV or die $!' "$1" "$APP"
  else
    perl -e 'alarm shift; exec @ARGV or die $!' "$1" compiler/bin/rae run examples/155_fileBrowser/Main.rae
  fi
}
OK=1

if [ "$MODE" = steps ]; then
# ----- the scripted run
ROOT="$TMP/gate/root"
mkdir -p "$ROOT/Notes/Old" "$ROOT/Photos" "$TMP/gate/state" "$TMP/gate/trash" "$TMP/gate/shots"
for f in Notes/todo.txt Notes/ideas.md Notes/Old/2025.txt Photos/cover.txt readme.txt; do
  printf '%s\n' "$f" > "$ROOT/$f"
done
# what is outside the folder before: the default state folder of a run without the env
BEFORE="$(ls -la .rae 2>/dev/null | grep -c fileBrowser)"
if ! (RAE_FILE_BROWSER_SCRIPT=gate RAE_FILE_BROWSER_ROOT="$ROOT" RAE_FILE_BROWSER_STATE_DIR="$TMP/gate/state" \
      RAE_FILE_BROWSER_SHOTS="$TMP/gate/shots" RAE_FILES_TRASH="$TMP/gate/trash" RAE_FILES_ONLY_IN="$TMP/gate" \
      RAE_HEADLESS_FRAMES=4000 run 240) > "$TMP/gate.log" 2>&1; then
  echo "  the scripted run did not end well:"; tail -8 "$TMP/gate.log" | sed 's/^/    /'; OK=0
fi
grep -a '^\[fileBrowser\] step\|^\[fileBrowser\] gate done' "$TMP/gate.log" | sed "s#$TMP/gate/root#ROOT#g" > "$TMP/gate.lines"
if ! diff -u "$HERE/gate-expected.txt" "$TMP/gate.lines" > "$TMP/gate.diff"; then
  echo "  the steps differ from tools/gate-expected.txt:"; sed 's/^/    /' "$TMP/gate.diff" | head -40; OK=0
fi
for n in 0 1 2 3 4 5 6 7 8 9; do
  if ! python3 compiler/tools/assert_nonblank_bmp.py "$TMP/gate/shots/$n.bmp" --min-colors=20 > "$TMP/shot-$n.log" 2>&1; then
    echo "  the screenshot of step $n:"; sed 's/^/    /' "$TMP/shot-$n.log" | tail -3; OK=0
  fi
done
if [ ! -s "$TMP/gate/state/fileBrowser.155.json" ]; then
  echo "  the app kept nothing in its state folder"; OK=0
fi
AFTER="$(ls -la .rae 2>/dev/null | grep -c fileBrowser)"
if [ "$BEFORE" != "$AFTER" ]; then
  echo "  the app wrote outside its temporary folder (.rae)"; OK=0
fi
fi

if [ "$MODE" = memory ]; then
# ----- the memory test
BIG="$TMP/walk/root"
mkdir -p "$TMP/walk/state"
for d in $(seq -w 1 60); do
  mkdir -p "$BIG/folder $d"
  for f in $(seq -w 1 300); do : > "$BIG/folder $d/file $f.txt"; done
done
SECONDS_WALKED="${RAE_FILE_BROWSER_WALK_SECONDS:-60}"
if ! (RAE_FILE_BROWSER_SCRIPT=walk RAE_FILE_BROWSER_WALK_SECONDS="$SECONDS_WALKED" RAE_FILE_BROWSER_ROOT="$BIG" \
      RAE_FILE_BROWSER_STATE_DIR="$TMP/walk/state" RAE_FILES_TRASH="$TMP/walk/trash" RAE_FILES_ONLY_IN="$TMP/walk" \
      RAE_HEADLESS_FRAMES=10000000 RAE_MEM_STATS=1 RAE_MEM_STATS_EVERY_MS=5000 \
      run $((SECONDS_WALKED + 120))) > "$TMP/walk.log" 2>&1; then
  echo "  the walk did not end well:"; tail -8 "$TMP/walk.log" | sed 's/^/    /'; OK=0
fi
# the outstanding counts after a third of the walk (every folder seen once) to the last one
if ! awk -v warm="$((SECONDS_WALKED * 1000 / 3))" -v least="$((SECONDS_WALKED * 1000 * 2 / 3))" '
      function field(line, key) { sub(".*" key "=", "", line); sub(/ .*/, "", line); return line + 0 }
      /^\[mem:live\]/ {
        t = field($0, "t"); strings = field($0, "strings"); bufs = field($0, "bufs")
        if (!based && t >= warm) { based = 1; baseStrings = strings; baseBufs = bufs }
        lastT = t; lastStrings = strings; lastBufs = bufs
      }
      END { exit !(based && lastT >= least && lastStrings - baseStrings <= 64 && lastBufs - baseBufs <= 64) }
    ' "$TMP/walk.log"; then
  echo "  the memory did not level off while walking (outstanding strings and buffers):"
  grep -a '^\[mem:live\]\|walked' "$TMP/walk.log" | sed 's/^/    /'; OK=0
fi
grep -a 'walked' "$TMP/walk.log" | sed 's/^/  /'
fi
[ "$OK" = 1 ]
