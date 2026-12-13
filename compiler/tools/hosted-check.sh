#!/usr/bin/env bash
# hosted-check.sh — a hosted guest (docs/hosted-target.md): tests/hostedGuest, a mainLoop program,
# is built with `rae build --target hosted` and run by the Rae host in tests/hostedHost through
# lib/hosted/Host (lib/wasm's direct calls): created on a phone-sized surface, five frames on a
# test clock, a wake it asked for, its state kept across frames, its loop's end seen by the host;
# the host's output must be tests/hostedHost/expected.txt. With wamrc the same guest is built with
# `--aot <this CPU>` and must print the same. The same program built natively runs its five frames
# on its own (tests/hostedGuest/expected.txt). Then three programs a guest cannot be must fail to
# build, naming why: one without a mainLoop, one that spawns, one with raw WebGPU. Then examples
# 104 and 105 (Gpu2d and lib/ui) built hosted and run by tests/hostedDrawHost. SKIP without wasi-sdk ($WASI_SDK, default ~/.local/wasi-sdk) or without the
# WAMR library (tools/wamr/build.sh). One pre-suite case of every full run; `make hosted-check`
# alone.
set -u
cd "$(dirname "$0")/.." || exit 1     # -> compiler/
RAE="${RAE_BIN:-bin/rae}"
[ -x "$RAE" ] || { echo "error: $RAE not built (make -C compiler build)" >&2; exit 1; }
export RAE_FORMAT=check RAE_PROGRESS=off RAE_TOOLCHAIN_CHECK=off
WASI_SDK="${WASI_SDK:-$HOME/.local/wasi-sdk}"
if [ ! -x "$WASI_SDK/bin/clang" ]; then echo "SKIP: hosted-check (no wasi-sdk at $WASI_SDK)"; exit 0; fi
WAMR_LIB="${RAE_WAMR:-$HOME/.cache/rae/wamr/install}/lib/librae_wamr.a"
if [ ! -f "$WAMR_LIB" ]; then echo "SKIP: hosted-check (no $WAMR_LIB: tools/wamr/build.sh)"; exit 0; fi
TMP="$(mktemp -d -t rae_hosted_XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
run() { perl -e 'alarm shift; exec @ARGV' 300 "$@"; }

if ! run "$RAE" build --target hosted --out "$TMP/guest.wasm" tests/hostedGuest/Main.rae > "$TMP/build.log" 2>&1; then
  echo "FAIL: hosted-check (the guest did not build hosted)"; tail -10 "$TMP/build.log" | sed 's/^/    /'; exit 1
fi
host() {
  if ! RAE_HOSTED_GUEST="$1" run "$RAE" run tests/hostedHost/Main.rae > "$TMP/host.raw" 2>&1; then
    echo "FAIL: hosted-check (the host failed on $2)"; tail -10 "$TMP/host.raw" | sed 's/^/    /'; exit 1
  fi
  grep -v '^@@RAE_' "$TMP/host.raw" > "$TMP/host.txt"
  if ! diff -q "$TMP/host.txt" tests/hostedHost/expected.txt > /dev/null; then
    echo "FAIL: hosted-check (the host's output on $2 differs from tests/hostedHost/expected.txt)"
    diff "$TMP/host.txt" tests/hostedHost/expected.txt | head -12 | sed 's/^/    /'; exit 1
  fi
}
host "$TMP/guest.wasm" "the .wasm"
AOT="the AOT build skipped (no wamrc: ./rae toolchain deps wamrc)"
case "$(uname -m)" in arm64|aarch64) CPU=arm64 ;; x86_64) CPU=x86_64 ;; *) CPU="" ;; esac
if [ -n "$CPU" ] && [ -x "${RAE_WAMRC:-$HOME/.cache/rae/wamrc/install}/bin/wamrc" ]; then
  if ! run "$RAE" build --target hosted --aot "$CPU" --out "$TMP/aot.wasm" tests/hostedGuest/Main.rae > "$TMP/aot.log" 2>&1 \
      || [ ! -f "$TMP/aot.$CPU.aot" ]; then
    echo "FAIL: hosted-check (the guest did not build with --aot $CPU)"; tail -10 "$TMP/aot.log" | sed 's/^/    /'; exit 1
  fi
  host "$TMP/aot.$CPU.aot" "the .aot"
  AOT="the same from its $CPU AOT build"
fi

if ! run "$RAE" run tests/hostedGuest/Main.rae > "$TMP/native.raw" 2>&1; then
  echo "FAIL: hosted-check (the guest's native build failed)"; tail -10 "$TMP/native.raw" | sed 's/^/    /'; exit 1
fi
grep -v '^@@RAE_' "$TMP/native.raw" > "$TMP/native.txt"
if ! diff -q "$TMP/native.txt" tests/hostedGuest/expected.txt > /dev/null; then
  echo "FAIL: hosted-check (the guest's native run differs from tests/hostedGuest/expected.txt)"
  diff "$TMP/native.txt" tests/hostedGuest/expected.txt | head -12 | sed 's/^/    /'; exit 1
fi

refused() {
  local name="$1" source="$2" expect="$3"
  mkdir -p "$TMP/$name"
  printf '%s\n' "$source" > "$TMP/$name/Main.rae"
  if RAE_FORMAT=off run "$RAE" build --target hosted --out "$TMP/$name/guest.wasm" "$TMP/$name/Main.rae" > "$TMP/$name/build.log" 2>&1; then
    echo "FAIL: hosted-check (the $name program built hosted)"; exit 1
  fi
  if ! grep -q "$expect" "$TMP/$name/build.log" || [ -f "$TMP/$name/guest.wasm" ]; then
    echo "FAIL: hosted-check (the $name program failed without saying: $expect, or left a module)"
    tail -5 "$TMP/$name/build.log" | sed 's/^/    /'; exit 1
  fi
}
refused noMainLoop 'func main() ret Int {
  log("no frames")
  ret 0
}' "ends main with \`mainLoop"
refused spawns 'func work() ret Int {
  ret 1
}

type Loop {
  frames: Int
}

func main() ret Int {
  let task: Task(Int) = spawn work()
  var state: Loop = { frames: 0 }
  mainLoop state {
    state.frames = state.frames + 1
    if state.frames > 2 {
      break
    }
  }
  ret 0
}' "cannot \`spawn\`"
refused rawWebgpu 'open webgpu/Webgpu

type Loop {
  frames: Int
}

func main() ret Int {
  var state: Loop = { frames: 0 }
  mainLoop state {
    state.frames = state.frames + 1
  }
  ret 0
}' "raw WebGPU"

# Gpu2d and lib/ui in a guest: examples 104 and 105 built hosted, their assets in a folder the host
# grants (read only), run by tests/hostedDrawHost: the first frame's render list passes
# renderListCheck with the font atlases the guest named, at rest it draws boxes and text, a tap on a
# button changes what it draws and a tap where there is nothing does not
draws() {
  local example="$1" press="$2" aot="$3"
  mkdir -p "$TMP/$example/folder/examples/$example"
  cp -R "../examples/$example/assets" "$TMP/$example/folder/examples/$example/"
  local guest="$TMP/$example/guest.wasm"
  local flags=""
  [ -n "$aot" ] && flags="--aot $aot"
  if ! run "$RAE" build --target hosted $flags --out "$guest" "../examples/$example/Main.rae" > "$TMP/$example/build.log" 2>&1; then
    echo "FAIL: hosted-check ($example did not build hosted)"; tail -10 "$TMP/$example/build.log" | sed 's/^/    /'; exit 1
  fi
  [ -n "$aot" ] && guest="$TMP/$example/guest.$aot.aot"
  for tap in "$press:changes" "3,3:same"; do
    if ! RAE_HOSTED_GUEST="$guest" RAE_HOSTED_FOLDER="$TMP/$example/folder" RAE_HOSTED_PRESS="${tap%%:*}" \
        RAE_HOSTED_EXPECT="${tap##*:}" run "$RAE" run tests/hostedDrawHost/Main.rae > "$TMP/$example/host.log" 2>&1; then
      echo "FAIL: hosted-check ($example hosted, a tap at ${tap%%:*})"; grep -v '^@@RAE_' "$TMP/$example/host.log" | tail -8 | sed 's/^/    /'; exit 1
    fi
  done
}
WGPU_HEADERS="${WGPU_NATIVE:-$HOME/.local/wgpu-native}/include/webgpu/webgpu.h"
DRAWS="Gpu2d skipped (no WebGPU headers at $WGPU_HEADERS)"
if [ -f "$WGPU_HEADERS" ]; then
  AOT_CPU=""
  [ -n "$CPU" ] && [ -x "${RAE_WAMRC:-$HOME/.cache/rae/wamrc/install}/bin/wamrc" ] && AOT_CPU="$CPU"
  draws 104_ui_hello 85,128 "$AOT_CPU"
  draws 105_ui_counter 85,284 ""
  DRAWS="examples 104 (from its AOT build where wamrc is) and 105 drawn hosted: their render lists checked, a button's tap seen and a tap on nothing not"
fi

echo "PASS: hosted-check (a mainLoop program built --target hosted and run by a Rae host: created on the host's surface, five frames with its state kept, a wake, its end; $AOT; natively the same program on its own; no mainLoop, spawn and raw WebGPU refused by name; $DRAWS)"
