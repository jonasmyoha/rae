#!/usr/bin/env bash
# tsan-check.sh — run the threaded fixtures under ThreadSanitizer and fail on
# any report (docs/concurrency-model.md §5, docs/physics-performance-plan.md
# §5 item 1).
#
# The cases: every threaded fixture, plus 106_mobile_ui's real workers (below).
# Each fixture case is the fixture's own program — the C the compiler emits plus the
# runtime — built with clang -fsanitize=thread and run with RAE_MEM_STATS=1
# (so the allocation counters, which every thread bumps, are exercised too).
# A case fails if TSan reports anything, if the program exits non-zero, or if
# its output differs from the fixture's expected.txt. One line per case, a
# summary line; exit 1 on any failure. `make tsan` runs it alone; a full suite
# run (watch-tests.sh / make test) runs it as one pre-suite case.
#
# RAE_TSAN_FILTER="541_channel_worker 941_file_notify" scopes the run.
# A machine whose C compiler has no TSan runtime prints SKIP and passes.
set -u
cd "$(dirname "$0")/.." || exit 1     # -> compiler/
RAE="${RAE_BIN:-bin/rae}"
[ -x "$RAE" ] || { echo "error: $RAE not built (make -C compiler build)" >&2; exit 1; }
export RAE_FORMAT=check RAE_PROGRESS=off RAE_TOOLCHAIN_CHECK=off
CC="${RAE_TSAN_CC:-clang}"
TIMEOUT_S="${RAE_TSAN_TIMEOUT:-120}"
TMP="$(mktemp -d -t rae_tsan_XXXXXX)"
trap 'rm -rf "$TMP"' EXIT

# Every fixture that starts a thread: spawn'd workers (one pthread each),
# Channel producers, the file-notification thread, the parallelLoop worker pool.
CASES="511_spawn_raytracer_bands 512_spawn_string_workers 513_spawn_own_list_copy \
541_channel_worker 646_list_of_tasks 848_channel_struct_payload 941_file_notify \
944_parallel_loop_results 946_parallel_chunk_scratch \
997_physics_parallel_step 1033_task_try_get 1036_file_notify_rae 1040_net_ecs_http 1061_spawn_thread_cap 1062_ret_opt_passthrough 1064_task_get_temporary \
1073_spawn_pool_fork_join 1074_spawn_pool_many 1075_spawn_resumable 1076_spawn_resumable_one_worker \
1077_spawn_lend_view 1080_spawn_socket_waits \
1081_spawn_blocking_extern 1626_places_thread 1627_search_thread 1629_name_taken_thread 1727_text_peek_thread 1083_spawn_file_wrappers 1288_sql_sqlite 1289_net_poller_wake 1290_network_connection 1720_websocket_upgrade_refused 1292_wasm_embed 1302_wasm_capabilities 1756_wasm_direct_call 1757_wasm_memory_view 1760_wasm_files 1396_spsc_ring_threads 1399_realtime_check_clean 1408_c_export_calls \
1426_spawn_thread 1431_list_of_tasks_joined 1433_view_list_of_tasks 1434_list_of_void_tasks 1631_list_of_tasks_removed 1634_optional_task 1638_list_of_optional_tasks 1652_map_of_optional_tasks 1658_spawn_generic_function 1665_task_result_once 1666_call_result_not_kept 1669_text_of_optional_call 1671_array_that_owns_memory 1672_spawn_statement 1674_defer_block 1676_local_hides_outer 1679_any_owns 1435_realtime_team \
1447_audio_parallel_render 1572_files_listing_thread 1590_thumbnails 1595_folder_listing_thread 1599_file_operation_thread 1458_perf_recorder 1462_perf_runtime_threads 1463_perf_thread_lanes 1466_perf_video_events 1683_type_matrix_finds 1691_results_everywhere 1709_spawn_in_generic_function"
if [ -n "${RAE_TSAN_FILTER:-}" ]; then CASES="$RAE_TSAN_FILTER"; fi

# The toolchain probe: a compiler without the TSan runtime cannot run this gate.
printf 'int main(void){return 0;}\n' > "$TMP/probe.c"
if ! "$CC" -fsanitize=thread "$TMP/probe.c" -o "$TMP/probe" >/dev/null 2>&1; then
  echo "SKIP: tsan-check ($CC has no -fsanitize=thread runtime)"
  exit 0
fi

FRAMEWORKS=""
if [ "$(uname)" = "Darwin" ]; then
  FRAMEWORKS="-framework Foundation -framework ImageIO -framework CoreGraphics"
fi

# One fixture case: emit, build under TSan, run, compare. Prints a FAIL line
# with details and returns 1 on failure; prints nothing on success.
tsan_case() {
  local name="$1"
  dir="tests/cases/$name"
  work="$TMP/$name"
  mkdir -p "$work"
  if ! perl -e 'alarm shift; exec @ARGV' 300 "$RAE" build --target compiled --emit-c \
      --project "$dir" --out "$work/out.c" "$dir/Main.rae" > "$work/emit.log" 2>&1; then
    echo "FAIL: tsan $name (emit failed)"; sed 's/^/    /' "$work/emit.log" | tail -5
    return 1
  fi
  # A case's own C beside its Main.rae (as `rae run` links it)
  case_c=()
  for c_file in "$dir"/*.c; do [ -f "$c_file" ] && case_c+=("$c_file"); done
  # A case that imports lib/sql links SQLite (tools/sqlite/build.sh), as
  # `rae run` does; the library itself is not TSan-instrumented
  if grep -q 'rae_sql.h' "$work/out.c"; then
    sqlite="${RAE_SQLITE:-$HOME/.cache/rae/sqlite/install}"
    case_c+=("-I$sqlite/include" "$sqlite/lib/libsqlite3.a")
  fi
  # lib/wasm: WAMR (tools/wamr/build.sh), as `rae run` links it, and like it only when the library
  # was built from this checkout's glue
  if grep -q 'runtime_wasm_embed.h' "$work/out.c"; then
    if ! glue_note=$(sh ../tools/wamr/check-install.sh 2>&1); then
      echo "FAIL: tsan $name ($glue_note)"
      return 1
    fi
    case_c+=("${RAE_WAMR:-$HOME/.cache/rae/wamr/install}/lib/librae_wamr.a")
  fi
  # packages/audio (a case's git dependency, fetched by the emit): its C glue,
  # built here with TSan too (Objective-C on Apple, as its native build does)
  if grep -q 'rae_audio.h' "$work/out.c"; then
    audio_native="$dir/.rae/deps/audio/packages/audio/native"
    if [ "$(uname)" = "Darwin" ]; then
      case_c+=("-I$audio_native" "-x" "objective-c" "$audio_native/rae_audio_glue.c" "-x" "none")
    else
      case_c+=("-I$audio_native" "$audio_native/rae_audio_glue.c" "-ldl")
    fi
  fi
  # lib/net/NetworkConnection: Network.framework, as `rae run` links it
  if grep -q 'runtime_network_apple.h' "$work/out.c"; then
    case_c+=("-framework" "Network" "-framework" "Security")
  fi
  # -O1 -g: TSan's recommended level; -fno-omit-frame-pointer for its stacks.
  # shellcheck disable=SC2086
  if ! perl -e 'alarm shift; exec @ARGV' 300 "$CC" -std=c11 -O1 -g -fno-omit-frame-pointer \
      -fsanitize=thread -ffp-contract=off -w "$work/out.c" "$TMP/rae_runtime_tsan.o" ${case_c[@]+"${case_c[@]}"} \
      -I"$work" -I/opt/homebrew/include $FRAMEWORKS -lm -lpthread \
      -o "$work/app" > "$work/cc.log" 2>&1; then
    echo "FAIL: tsan $name (TSan build failed)"; sed 's/^/    /' "$work/cc.log" | tail -5
    return 1
  fi
  # The case's own environment (config.env, as run_tests.sh applies it), so a
  # case like 1061's thread cap runs the same path under TSan
  case_env=()
  if [ -f "$dir/config.env" ]; then
    while IFS= read -r env_line || [ -n "$env_line" ]; do
      case "$env_line" in ''|'#'*) ;; *) case_env+=("$env_line") ;; esac
    done < "$dir/config.env"
  fi
  (cd "$dir" && env ${case_env[@]+"${case_env[@]}"} RAE_MEM_STATS=1 TSAN_OPTIONS="halt_on_error=0 exitcode=66 second_deadlock_stack=1" \
    perl -e 'alarm shift; exec @ARGV' "$TIMEOUT_S" "$work/app") > "$work/stdout" 2> "$work/stderr"
  rc=$?
  if grep -q "ThreadSanitizer" "$work/stderr"; then
    reports=$(grep -c "WARNING: ThreadSanitizer" "$work/stderr")
    echo "FAIL: tsan $name ($reports TSan report(s))"
    grep -A12 "WARNING: ThreadSanitizer" "$work/stderr" | head -40 | sed 's/^/    /'
    return 1
  fi
  if [ "$rc" != "0" ]; then
    echo "FAIL: tsan $name (exit $rc)"; tail -5 "$work/stderr" | sed 's/^/    /'
    return 1
  fi
  # Trailing blank lines differ between `rae run` (what expected.txt holds)
  # and the bare binary; nothing else may. The runtime's own `[rae] ...`
  # notices go to stderr, which expected.txt holds too but stdout does not.
  trim() { grep -v '^@@RAE_' "$1" | grep -v '^\[rae\] ' | perl -0pe 's/\n+\z/\n/'; }
  if [ -f "$dir/expected.txt" ] && ! diff -q <(trim "$work/stdout") <(trim "$dir/expected.txt") >/dev/null; then
    echo "FAIL: tsan $name (output differs from expected.txt)"
    diff <(trim "$work/stdout") <(trim "$dir/expected.txt") | head -10 | sed 's/^/    /'
    return 1
  fi
  return 0
}
export -f tsan_case

# The runtime is the same C for every case (the emit copies runtime/ beside
# out.c), so it is built under TSan once, here, and linked into each case
if ! perl -e 'alarm shift; exec @ARGV' 300 "$CC" -std=c11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=thread -ffp-contract=off -w -c runtime/rae_runtime.c -Iruntime -I/opt/homebrew/include \
    -o "$TMP/rae_runtime_tsan.o" > "$TMP/runtime_cc.log" 2>&1; then
  echo "FAIL: tsan-check (the runtime does not build under TSan)"; tail -5 "$TMP/runtime_cc.log" | sed 's/^/    /'
  exit 1
fi
export RAE CC TIMEOUT_S TMP FRAMEWORKS

# 106_mobile_ui's real workers (the Spotify poller thread, the artwork fetch
# workers, EventLoop.wake from both): the app built like the example gate
# (SDL3 + WebGPU) plus TSan, run headless for 6 s with Spotify ON so the poller
# runs. Skipped where SDL3 or wgpu-native is missing; excluded by a filter.
APP106=""
WGPU="${WGPU_NATIVE:-$HOME/.local/wgpu-native}"
if [ -z "${RAE_TSAN_FILTER:-}" ] || echo " $RAE_TSAN_FILTER " | grep -q " 106_mobile_ui "; then
  if [ -f "$WGPU/lib/libwgpu_native.dylib" ] && [ -f /opt/homebrew/lib/libSDL3.dylib ]; then
    APP106=1
  else
    echo "SKIP: tsan 106_mobile_ui (needs SDL3 and wgpu-native)"
  fi
fi
# Its runtime has SDL3 and WebGPU on, so it builds its own copy
tsan_app106() {
  local work="$TMP/106_mobile_ui"
  if ! perl -e 'alarm shift; exec @ARGV' 300 "$RAE" build --target compiled --emit-c \
      --project ../examples/106_mobile_ui --out "$work/out.c" ../examples/106_mobile_ui/Main.rae \
      > "$work/emit.log" 2>&1; then
    echo "FAIL: tsan 106_mobile_ui (emit failed)"; return 1
  fi
  if ! perl -e 'alarm shift; exec @ARGV' 600 "$CC" -std=c11 -O1 -g -fno-omit-frame-pointer \
      -fsanitize=thread -ffp-contract=off -w -o "$work/app" "$work/out.c" "$work/rae_runtime.c" \
      -I"$work" -I/opt/homebrew/include -L/opt/homebrew/lib -DRAE_HAS_SDL3 -DRAE_HAS_WEBGPU \
      -I"$WGPU/include" -L"$WGPU/lib" -lwgpu_native -Wl,-rpath,"$WGPU/lib" \
      -framework Metal -framework QuartzCore -lSDL3 $FRAMEWORKS > "$work/cc.log" 2>&1; then
    echo "FAIL: tsan 106_mobile_ui (TSan build failed)"; tail -5 "$work/cc.log" | sed 's/^/    /'
    return 1
  fi
  (cd .. && RAE_UI_SCREEN=home RAE_AUTO_EXIT_SEC=6 RAE_SDL_HEADLESS_MS=6000 RAE_MEM_STATS=1 \
    TSAN_OPTIONS="halt_on_error=0 exitcode=66" \
    perl -e 'alarm shift; exec @ARGV' "$TIMEOUT_S" "$work/app") > "$work/stdout" 2> "$work/stderr"
  local rc=$?
  if grep -q "ThreadSanitizer" "$work/stderr"; then
    echo "FAIL: tsan 106_mobile_ui ($(grep -c 'WARNING: ThreadSanitizer' "$work/stderr") TSan report(s))"
    grep -A12 "WARNING: ThreadSanitizer" "$work/stderr" | head -40 | sed 's/^/    /'
    return 1
  fi
  if [ "$rc" != "0" ]; then
    echo "FAIL: tsan 106_mobile_ui (exit $rc)"; tail -5 "$work/stderr" | sed 's/^/    /'
    return 1
  fi
  return 0
}
export -f tsan_app106
export WGPU

# Every program runs in parallel (TSan builds and runs are single-threaded;
# one after another they took 157 s), 106_mobile_ui first because it is the
# longest. Each writes its verdict to its own file, and the lines are printed
# in order after all of them end.
PROGRAMS=""
if [ -n "$APP106" ]; then PROGRAMS="106_mobile_ui"; fi
for name in $CASES; do
  if [ "$name" != "106_mobile_ui" ]; then PROGRAMS="$PROGRAMS $name"; fi
done
JOBS="${JOBS:-$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)}"
printf '%s\n' $PROGRAMS | xargs -P "$JOBS" -n 1 bash -c '
  mkdir -p "$TMP/$1"
  if [ "$1" = "106_mobile_ui" ]; then program=tsan_app106; else program=tsan_case; fi
  if "$program" "$1" > "$TMP/$1/verdict" 2>&1; then echo 0; else echo 1; fi > "$TMP/$1/rc"' _
passed=0; failed=0
for name in $PROGRAMS; do
  cat "$TMP/$name/verdict" 2>/dev/null
  if [ "$(cat "$TMP/$name/rc" 2>/dev/null)" = "0" ]; then
    passed=$((passed + 1))
  else
    failed=$((failed + 1))
  fi
done

if [ "$failed" = "0" ]; then
  echo "PASS: tsan-check ($passed threaded programs, no ThreadSanitizer report)"
  exit 0
fi
echo "FAIL: tsan-check ($failed of $((passed + failed)) threaded programs)"
exit 1
