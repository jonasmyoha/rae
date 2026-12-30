#!/bin/bash
# Rae PARALLEL test runner (#824).
#
# Runs every unit case through the official per-case protocol of
# tools/run_tests.sh (same discovery, config.cmd handling, expected.txt
# comparison and skip list — this script never re-implements a comparison),
# but JOBS cases at a time. Each case is one `run_tests.sh <name>` invocation
# writing its own log; verdicts are echoed as they land and counted at the end,
# so the interleaving that makes a naive `make test &` unreliable never happens.
#
# Why parallel CASES are safe:
#   * `rae run` builds in its OWN scratch dir ($TMPDIR/rae_run_XXXXXX: the
#     generated C, the binary AND the runtime copies the C includes). It used
#     to write rae_compiled_<pid>.{c,bin} into $TMPDIR itself, which looked
#     pid-unique - but the runtime headers were copied next to them, shared by
#     every concurrent run, and a run could read a half-rewritten
#     rae_runtime.h (~1 in 100 under 20-way concurrency).
#   * a case's build cache lives in ITS OWN dir (tests/cases/<x>/.rae/).
#   * the one shared write — stats/test_history.json (+ a `git log` per passed
#     test) at the end of every run_tests.sh call — is disabled per case
#     (RAE_TEST_NO_HISTORY=1) and done ONCE here at the end.
#   * RAE_TEST_APPLY_SKIPS=1 makes the filtered per-case run skip EXACTLY what
#     the full loop skips (deprecated Live-only / hot-reload cases), so the
#     verdict set is identical to the sequential run.
# NOT part of the default run: the example smoke tests (run_examples.sh) open
# real SDL/GPU windows and take screenshots, and take minutes. They are OFF
# unless RAE_RUN_EXAMPLES=1 is exported (`make test-examples` does that); the
# default `make test` is the non-visual unit suite only. RAE_SKIP_EXAMPLES=1
# is still accepted and always wins.
#
# Usage:  bash tools/watch-tests.sh                        # visible in devtools
#         bash tools/run_tests_parallel.sh                  # direct; JOBS = CPU count
#         RAE_RUN_EXAMPLES=1 bash tools/run_tests_parallel.sh   # + the visual example gates
# Exit code: 1 if any case (or example) failed.
set -u
cd "$(dirname "$0")/.."
# `make test TEST=<case>` passes the case name as $1. One case has no parallel
# form: delegate straight to the sequential runner (it also skips the examples
# for a single-name run), so the Makefile's RAE_TEST_PARALLEL switch is safe to
# leave on for single-test runs too.
if [ -n "${1:-}" ]; then exec bash tools/run_tests.sh "$1"; fi
BIN="bin/rae"; TEST_DIR="tests/cases"
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)}"
[ -f "$BIN" ] || { echo "Error: $BIN not found. Run 'make build' first."; exit 1; }

OUT=$(mktemp -d -t rae_ptest_XXXXXX); export OUT
# Every stage's wall time, one "[stage time]" line each (and a summary at
# the end), so a slow suite shows where its minutes go
STAGE_TIMES=""
stage_time() {
  local seconds=$(( $(date +%s) - $2 ))
  STAGE_TIMES="$STAGE_TIMES
  ${seconds}s $1"
  echo "[stage time] $1: ${seconds}s"
}
NAMES=$(find "$TEST_DIR" -name .rae -prune -o \( -name "Main.rae" -o -name "main.rae" \) -print | sort | while read -r f; do
  d=$(dirname "$f"); [[ "$d" == */helpers/* ]] && continue
  [ -f "$d/.raetesthelper" ] && continue
  basename "$d"
done)
TOTAL=$(printf '%s\n' "$NAMES" | wc -l | tr -d ' ')
# #919: the whole-tree format check comes BEFORE the suite (one extra "case").
TREE_CHECK=1
if [ -f tools/format-check-tree.sh ]; then
  stage_start=$(date +%s)
  if bash tools/format-check-tree.sh; then TREE_CHECK=0; fi
  stage_time "tools/format-check-tree.sh" "$stage_start"
  echo
fi
# #1016: the banned-terms gate is one more pre-suite "case" (SKIP counts as a
# pass: a machine without the term list is not a failure).
TERMS_CHECK=1
if [ -f tools/banned-terms-gate.sh ]; then
  stage_start=$(date +%s)
  if bash tools/banned-terms-gate.sh; then TERMS_CHECK=0; fi
  stage_time "tools/banned-terms-gate.sh" "$stage_start"
  echo
fi
# Example files that copy another example's or a lib/ file, outside the
# allowlist (tools/example-copy-gate.sh, AGENTS.md "Example families").
COPY_CHECK=1
if [ -f tools/example-copy-gate.sh ]; then
  stage_start=$(date +%s)
  if bash tools/example-copy-gate.sh; then COPY_CHECK=0; fi
  stage_time "tools/example-copy-gate.sh" "$stage_start"
  echo
fi
# One UI coordinate model (tools/ui-model-gate.sh): no program's own design
# resolution outside its allowlist, no scene unit, no unitScale in programs.
UI_MODEL_CHECK=1
if [ -f tools/ui-model-gate.sh ]; then
  stage_start=$(date +%s)
  if bash tools/ui-model-gate.sh; then UI_MODEL_CHECK=0; fi
  stage_time "tools/ui-model-gate.sh" "$stage_start"
  echo
fi
# A WASM build's stack is of a native build's order (tools/wasm-stack-check.sh; SKIP without
# wasi-sdk or node).
WASM_STACK_CHECK=1
if [ -f tools/wasm-stack-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/wasm-stack-check.sh; then WASM_STACK_CHECK=0; fi
  stage_time "tools/wasm-stack-check.sh" "$stage_start"
  echo
fi
# A game reads the world's input, never the device (tools/world-input-gate.sh).
WORLD_INPUT_CHECK=1
if [ -f tools/world-input-gate.sh ]; then
  stage_start=$(date +%s)
  if bash tools/world-input-gate.sh; then WORLD_INPUT_CHECK=0; fi
  stage_time "tools/world-input-gate.sh" "$stage_start"
  echo
fi
# The tools that work per file also work per module folder
# (tools/module-folder-tools-check.sh, docs/module-model-options.md).
MODULE_TOOLS_CHECK=1
if [ -f tools/module-folder-tools-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/module-folder-tools-check.sh; then MODULE_TOOLS_CHECK=0; fi
  stage_time "tools/module-folder-tools-check.sh" "$stage_start"
  echo
fi
# The stress cases (docs/stress-tests.md): one more pre-suite "case". A
# "footgun" case that stops reproducing FAILS here on purpose (the ratchet).
STRESS_CHECK=1
if [ -f ../stress/run.sh ]; then
  stage_start=$(date +%s)
  if bash ../stress/run.sh; then STRESS_CHECK=0; fi
  stage_time "../stress/run.sh" "$stage_start"
  echo
fi
# The threaded fixtures under ThreadSanitizer (tools/tsan-check.sh): one more
# pre-suite "case"; any TSan report fails it (SKIP without a TSan runtime).
TSAN_CHECK=1
if [ -f tools/tsan-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/tsan-check.sh; then TSAN_CHECK=0; fi
  stage_time "tools/tsan-check.sh" "$stage_start"
  echo
fi
# The C side of realtime / noAlloc (tools/realtime-sanitize-check.sh): clang's
# function effects and RealtimeSanitizer; one more pre-suite "case" (the
# sanitizer part SKIPs without LLVM's clang).
REALTIME_CHECK=1
if [ -f tools/realtime-sanitize-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/realtime-sanitize-check.sh; then REALTIME_CHECK=0; fi
  stage_time "tools/realtime-sanitize-check.sh" "$stage_start"
  echo
fi
# Every benchmark program still compiles (tools/benchmarks-compile-check.sh):
# one more pre-suite "case"; their run.sh builds are not run on every change.
BENCH_CHECK=1
if [ -f tools/benchmarks-compile-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/benchmarks-compile-check.sh; then BENCH_CHECK=0; fi
  stage_time "tools/benchmarks-compile-check.sh" "$stage_start"
  echo
fi
# lib/Float8's x86-64 and wasm lowerings (tools/float8-lowerings-check.sh):
# one more pre-suite "case".
FLOAT8_CHECK=1
if [ -f tools/float8-lowerings-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/float8-lowerings-check.sh; then FLOAT8_CHECK=0; fi
  stage_time "tools/float8-lowerings-check.sh" "$stage_start"
  echo
fi
# The memory-boundary fixtures under AddressSanitizer (tools/asan-check.sh):
# one more pre-suite "case" (SKIP without an ASan runtime).
ASAN_CHECK=1
if [ -f tools/asan-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/asan-check.sh; then ASAN_CHECK=0; fi
  stage_time "tools/asan-check.sh" "$stage_start"
  echo
fi
# The type matrix: every type x source x position, values, leaks and
# AddressSanitizer (tools/typeMatrix.py, docs/generic-instances-design.md 8).
TYPE_MATRIX=1
if [ -f tools/typeMatrix.py ]; then
  stage_start=$(date +%s)
  if python3 tools/typeMatrix.py; then TYPE_MATRIX=0; fi
  stage_time "tools/typeMatrix.py" "$stage_start"
  echo
fi
# lib/'s `when` branches type-checked for every real target
# (tools/check-targets.sh, docs/platform-conditional-code.md §3.4).
TARGETS_CHECK=1
if [ -f tools/check-targets.sh ]; then
  stage_start=$(date +%s)
  if bash tools/check-targets.sh; then TARGETS_CHECK=0; fi
  stage_time "tools/check-targets.sh" "$stage_start"
  echo
fi
# The generated C compiles without warnings (tools/c-warnings-gate.sh).
WARNINGS_CHECK=1
if [ -f tools/c-warnings-gate.sh ]; then
  stage_start=$(date +%s)
  if bash tools/c-warnings-gate.sh; then WARNINGS_CHECK=0; fi
  stage_time "tools/c-warnings-gate.sh" "$stage_start"
  echo
fi
# A WASM module build, called from a Node host (tools/wasm-module-check.sh,
# docs/wasm-modules.md); SKIP without wasi-sdk or node.
MODULE_CHECK=1
if [ -f tools/wasm-module-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/wasm-module-check.sh; then MODULE_CHECK=0; fi
  stage_time "tools/wasm-module-check.sh" "$stage_start"
  echo
fi
# A hosted guest built --target hosted and run by a Rae host (tools/hosted-check.sh,
# docs/hosted-target.md); SKIP without wasi-sdk or the WAMR library.
HOSTED_CHECK=1
if [ -f tools/hosted-check.sh ]; then
  stage_start=$(date +%s)
  if bash tools/hosted-check.sh; then HOSTED_CHECK=0; fi
  stage_time "tools/hosted-check.sh" "$stage_start"
  echo
fi
# Both Rae HTTP benchmark servers against every spec/Http.md rule
# (benchmarks/servers/check.sh --rae, decision F7): correctness, never speed.
SERVER_CHECK=1
if [ -f ../benchmarks/servers/check.sh ]; then
  stage_start=$(date +%s)
  if sh ../benchmarks/servers/check.sh --rae; then SERVER_CHECK=0; fi
  stage_time "../benchmarks/servers/check.sh" "$stage_start"
  echo
fi
echo "Running Rae tests (PARALLEL: $TOTAL cases, $JOBS jobs)..."
echo
START=$(date +%s)

# One case per slot. Each finished case echoes its verdict line at once (one
# short line — atomic on a pipe), so watch-tests.sh / the devtools Test Runner
# show live progress; FAIL details are printed in the summary pass below.
# The name is passed as $1, NOT via xargs -I{}: BSD xargs caps an -I
# substituted argument at 255 bytes, so a command mentioning {} several times
# silently fails for every case whose name is not very short.
printf '%s\n' "$NAMES" | xargs -P "$JOBS" -n 1 bash -c '
  n="$1"
  case_start=$(date +%s)
  RAE_TEST_NO_HISTORY=1 RAE_TEST_APPLY_SKIPS=1 bash tools/run_tests.sh "$n" > "$OUT/$n.log" 2>&1 </dev/null
  echo $? > "$OUT/$n.rc"
  echo "$(( $(date +%s) - case_start ))s $n" > "$OUT/$n.time"
  grep -m1 -E "^(PASS|FAIL|SKIP): " "$OUT/$n.log" || true' _

END=$(date +%s)
stage_time "unit cases ($TOTAL, $JOBS jobs)" "$START"
echo "Slowest unit cases:"
cat "$OUT"/*.time 2>/dev/null | sort -rn | head -15 | sed 's/^/  /'
PASSED=0; FAILED=0; SKIPPED=0; PASSED_NAMES=""
for n in $NAMES; do
  log="$OUT/$n.log"; rc=$(cat "$OUT/$n.rc" 2>/dev/null || echo 1)
  if grep -qE "^PASS: " "$log"; then PASSED=$((PASSED+1)); PASSED_NAMES="$PASSED_NAMES $n.rae"
  elif grep -qE "^FAIL: " "$log"; then FAILED=$((FAILED+1)); echo; sed -n '/^FAIL: /,/^$/p' "$log"
  elif [ "$rc" = "0" ]; then SKIPPED=$((SKIPPED+1))   # no verdict + clean exit: the full loop skips it too
  else FAILED=$((FAILED+1)); echo; echo "FAIL: $n (runner died, rc=$rc)"; tail -5 "$log" | sed 's/^/    /'
  fi
done

if [ "$TREE_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$TERMS_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$COPY_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$MODULE_TOOLS_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$UI_MODEL_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$WORLD_INPUT_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$WASM_STACK_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$STRESS_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$TSAN_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$REALTIME_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$TYPE_MATRIX" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$ASAN_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$FLOAT8_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$BENCH_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$SERVER_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$TARGETS_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$WARNINGS_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$MODULE_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
if [ "$HOSTED_CHECK" = "0" ]; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
# #917: the format-CLI behavior checks (traversal, --check/--json, mtime,
# permissions, atomic write, over-cap) — one extra "case" folded into the run.
if [ -f tools/test-format-cli.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-format-cli.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-format-cli.sh" "$stage_start"
fi

if [ -f tools/test-packages-cli.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-packages-cli.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-packages-cli.sh" "$stage_start"
fi

if [ -f tools/test-version-tags.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-version-tags.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-version-tags.sh" "$stage_start"
fi
# The browser build (rae build --target wasm, Emscripten + EmdawnWebGPU):
# 132 and 134 as pages and an embeddable module, ~50 s. It prints SKIP and
# passes on a machine without emcc. It broke once unnoticed for every WebGPU
# app (wgpu-native's webgpu/wgpu.h; docs/physics-performance-plan.md §10g).
if [ -f tools/wasm_webgpu_smoke.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/wasm_webgpu_smoke.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/wasm_webgpu_smoke.sh" "$stage_start"
fi
# A browser player in a relay session with a native UDP host
# (tools/wasm_relay_smoke.sh: checks/webRelay in headless Chrome over the
# page's WebSocket). SKIP without emcc or Chrome.
if [ -f tools/wasm_relay_smoke.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/wasm_relay_smoke.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/wasm_relay_smoke.sh" "$stage_start"
fi
# The compiler's speed on one standard program (tools/compiler-speed.sh): a
# measurement, not a case, so it never changes the pass/fail count.
if [ -f tools/compiler-speed.sh ]; then
  echo
  stage_start=$(date +%s)
  bash tools/compiler-speed.sh || true
  stage_time "tools/compiler-speed.sh" "$stage_start"
fi
# #44411932: native file-open dialog binding, env-driven headless path.
if [ -f tools/test-sdl-file-dialog.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-sdl-file-dialog.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-sdl-file-dialog.sh" "$stage_start"
fi
# `rae watch` restarts on a `.raescene` change too (the scene is app data no
# build sees; the supervisor is the one dev loop). Runs a real supervisor on a
# tiny CLI program — a few seconds.
if [ -f tools/test-watch-scene-data.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-watch-scene-data.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-watch-scene-data.sh" "$stage_start"
fi
# File, asset and console policy (docs/runtime-c-audit.md row 7) with stdin,
# $RAE_STDLIB and a scratch directory, which a single-file case cannot set.
if [ -f tools/test-files-io.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-files-io.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-files-io.sh" "$stage_start"
fi
# Sys.freeSpace on an exFAT disk image (macOS: hdiutil; SKIP elsewhere)
if [ -f tools/test-free-space-exfat.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-free-space-exfat.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-free-space-exfat.sh" "$stage_start"
fi
# Where `rae build --emit-c --out` writes: new folders, and errors that say why
if [ -f tools/test-build-out.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-build-out.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-build-out.sh" "$stage_start"
fi
# The test clock (RAE_NOW), which a single-file case cannot set
if [ -f tools/test-test-clock.sh ]; then
  echo
  stage_start=$(date +%s)
  if bash tools/test-test-clock.sh; then PASSED=$((PASSED+1)); else FAILED=$((FAILED+1)); fi
  stage_time "tools/test-test-clock.sh" "$stage_start"
fi
echo
echo "=========================================="
echo "Results: $PASSED passed, $FAILED failed"
echo "($SKIPPED skipped; $((END-START)) s wall at $JOBS jobs)"
echo "=========================================="
echo "Stage times, slowest first:"
printf '%s\n' "$STAGE_TIMES" | grep -v '^$' | sort -rn
[ -f tools/update_test_history.py ] && ./tools/update_test_history.py $PASSED_NAMES >/dev/null 2>&1
if [ "${RAE_TEST_KEEP_LOGS:-0}" = "1" ]; then echo "(per-case logs kept in $OUT)"; else rm -rf "$OUT"; fi
RC=0; [ "$FAILED" -gt 0 ] && RC=1

if [ "${RAE_RUN_EXAMPLES:-0}" = "1" ] && [ "${RAE_SKIP_EXAMPLES:-0}" != "1" ]; then
  echo; echo "Example smoke tests run SEQUENTIALLY (windows/screenshots):"
  ./tools/run_examples.sh || RC=1
else
  echo; echo "Example smoke tests (visual) not run — RAE_RUN_EXAMPLES=1 or 'make test-examples' runs them."
fi
exit $RC
