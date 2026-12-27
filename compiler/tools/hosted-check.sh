#!/usr/bin/env bash
# hosted-check.sh — a hosted guest (docs/hosted-target.md): tests/hostedGuest, a mainLoop program,
# is built with `rae build --target hosted` and run by the Rae host in tests/hostedHost through
# lib/hosted/Host (lib/wasm's direct calls): created on a phone-sized surface, five frames on a
# test clock, a wake it asked for, its state kept across frames, its loop's end seen by the host;
# the host's output must be tests/hostedHost/expected.txt. With wamrc the same guest is built with
# `--aot <this CPU>`, and as a native library (`--native`), and must print the same. The same
# program built natively runs its five frames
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
# The atlas guest (tests/hostedAtlasGuest): lodepng decodes a 3.6 MB PNG in the module, as a lib/ui
# guest loads its theme. Once as the module, and its AOT build 20 times in a row: an AOT build that
# used arm64's x18 (Apple's systems may clear it at any moment) failed the PNG's CRC in most runs.
# Then a fault in the host after it: it must crash at once, not hang in WAMR's signal handler
# (tools/wamr/signal-handler-once.patch).
mkdir -p "$TMP/atlas/folder"
cp ../lib/assets/fonts/MaterialIconsRound-Regular.mtsdf.png "$TMP/atlas/folder/icons.png"
atlas_flags=""
[ -n "$CPU" ] && [ -x "${RAE_WAMRC:-$HOME/.cache/rae/wamrc/install}/bin/wamrc" ] && atlas_flags="--aot $CPU"
if ! run "$RAE" build --target hosted $atlas_flags --out "$TMP/atlas/guest.wasm" tests/hostedAtlasGuest/Main.rae > "$TMP/atlas/build.log" 2>&1 \
    || ! run "$RAE" build --out "$TMP/atlas/host" tests/hostedAtlasHost/Main.rae > "$TMP/atlas/host-build.log" 2>&1; then
  echo "FAIL: hosted-check (the atlas guest or its host did not build)"; tail -10 "$TMP/atlas/build.log" "$TMP/atlas/host-build.log" | sed 's/^/    /'; exit 1
fi
atlas_run() {
  if ! RAE_HOSTED_GUEST="$1" RAE_HOSTED_FOLDER="$TMP/atlas/folder" run "$TMP/atlas/host" > "$TMP/atlas/run.log" 2>&1; then
    echo "FAIL: hosted-check (the atlas guest's $2 did not load its atlas)"; tail -6 "$TMP/atlas/run.log" | sed 's/^/    /'; exit 1
  fi
}
atlas_run "$TMP/atlas/guest.wasm" "module"
ATLAS="a guest's 3.6 MB PNG decoded as a module"
atlas_guest="$TMP/atlas/guest.wasm"
if [ -n "$atlas_flags" ]; then
  atlas_guest="$TMP/atlas/guest.$CPU.aot"
  for round in $(seq 1 20); do atlas_run "$atlas_guest" "AOT build (run $round of 20)"; done
  ATLAS="$ATLAS and by its AOT build 20 times"
fi
RAE_HOSTED_FAULT=1 RAE_HOSTED_GUEST="$atlas_guest" RAE_HOSTED_FOLDER="$TMP/atlas/folder" \
  perl -e 'alarm shift; exec @ARGV' 30 "$TMP/atlas/host" > "$TMP/atlas/fault.log" 2>&1
fault=$?
if [ "$fault" -eq 0 ] || [ "$fault" -eq 142 ] || ! grep -q "segmentation fault\|SIGSEGV" "$TMP/atlas/fault.log"; then
  echo "FAIL: hosted-check (a fault in the host after a guest ran did not crash it at once: exit $fault)"
  tail -6 "$TMP/atlas/fault.log" | sed 's/^/    /'; exit 1
fi
ATLAS="$ATLAS; a fault in the host after it crashed it at once"

# the native library (--target hosted --native): the same guest in the host's process, the same output
case "$(uname -s)" in Darwin) LIB=dylib ;; *) LIB=so ;; esac
if ! run "$RAE" build --target hosted --native --out "$TMP/guest.$LIB" tests/hostedGuest/Main.rae > "$TMP/native-build.log" 2>&1; then
  echo "FAIL: hosted-check (the guest did not build as a native library)"; tail -10 "$TMP/native-build.log" | sed 's/^/    /'; exit 1
fi
host "$TMP/guest.$LIB" "the native library"
AOT="$AOT; the same from its native library"

# --native --ios: the same guest as an iOS device library (arm64, platform iOS), built with Xcode's
# iOS SDK; a host app bundles it and tools/ios signs it (sign-bundled-code.sh). Built and looked
# at here, not run (no device). Without the iOS SDK it is said and passed over.
if [ "$(uname -s)" = Darwin ] && xcrun --sdk iphoneos --show-sdk-path > /dev/null 2>&1; then
  if ! run "$RAE" build --target hosted --native --ios --out "$TMP/guest.ios-arm64.dylib" tests/hostedGuest/Main.rae > "$TMP/ios-build.log" 2>&1; then
    echo "FAIL: hosted-check (the guest did not build as an iOS library)"; tail -10 "$TMP/ios-build.log" | sed 's/^/    /'; exit 1
  fi
  if ! file "$TMP/guest.ios-arm64.dylib" | grep -q "dynamically linked shared library arm64" || \
     ! otool -l "$TMP/guest.ios-arm64.dylib" | grep -A3 LC_BUILD_VERSION | grep -q "platform 2"; then
    echo "FAIL: hosted-check (the --ios library is not an arm64 iOS library)"; file "$TMP/guest.ios-arm64.dylib" | sed 's/^/    /'; exit 1
  fi
  if run "$RAE" build --target hosted --ios --out "$TMP/refused.wasm" tests/hostedGuest/Main.rae > "$TMP/ios-refused.log" 2>&1 || \
     ! grep -q "use it with --target hosted --native" "$TMP/ios-refused.log"; then
    echo "FAIL: hosted-check (--ios without --native was not refused)"; exit 1
  fi
  AOT="$AOT; built as an iOS library (arm64, iOS)"
else
  AOT="$AOT; no iOS SDK here: its iOS library not built"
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
  # "native": its native library (--target hosted --native)
  if [ "$aot" = native ]; then flags="--native"; guest="$TMP/$example/guest.$LIB"; fi
  if ! run "$RAE" build --target hosted $flags --out "$guest" "../examples/$example/Main.rae" > "$TMP/$example/build.log" 2>&1; then
    echo "FAIL: hosted-check ($example did not build hosted)"; tail -10 "$TMP/$example/build.log" | sed 's/^/    /'; exit 1
  fi
  [ -n "$aot" ] && [ "$aot" != native ] && guest="$TMP/$example/guest.$aot.aot"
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
  draws 104_ui_hello 85,128 native
  draws 105_ui_counter 85,284 ""
  DRAWS="examples 104 (from its AOT build where wamrc is, and from its native library) and 105 drawn hosted: their render lists checked, a button's tap seen and a tap on nothing not"
fi

# Sound and network (docs/hosted-target.md "Sound and network"): tests/hostedChannelGuest built hosted
# (its pack names one host, 127.0.0.1:47613) and run by tests/hostedChannelHost: its tone.wav played on
# an offline audio engine and stopped (sound, then silence), a sound on a bus that is not one refused,
# its request to its host answered with the served file and its request to another host refused by
# name; the host's output must be tests/hostedChannelHost/expected.txt. Then tests/hostedAudioGuest, a
# program that plays with packages/audio's own API, built hosted and run by the same host: its output
# must be tests/hostedChannelHost/expected-audio.txt. Skipped without python3 (it
# makes the tone and serves the file), or when the port is taken.
CHANNEL="sound and network skipped (no python3)"
if command -v python3 > /dev/null 2>&1; then
  mkdir -p "$TMP/channel/folder" "$TMP/channel/served"
  python3 -c "
import math, struct, wave
w = wave.open('$TMP/channel/folder/tone.wav', 'wb'); w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000)
w.writeframes(b''.join(struct.pack('<h', int(12000 * math.sin(2 * math.pi * 440 * i / 48000))) for i in range(48000)))
w.close()"
  echo "hello from the host's network" > "$TMP/channel/served/hello.txt"
  if python3 -c "import socket; s = socket.socket(); s.bind(('127.0.0.1', 47613)); s.close()" 2> /dev/null; then
    (cd "$TMP/channel/served" && exec python3 -m http.server 47613 --bind 127.0.0.1) > "$TMP/channel/server.log" 2>&1 &
    SERVER=$!
    for _ in 1 2 3 4 5 6 7 8 9 10; do
      python3 -c "import socket; socket.create_connection(('127.0.0.1', 47613), 0.2).close()" 2> /dev/null && break
      sleep 0.2
    done
    # one guest's project, built as a module or (flag --native) a native library, run by the channel
    # host: its output must be `expected`
    channel_run() {
      local project="$1" name="$2" expected="$3" flags="$4" file="$5"
      [ "$status" -eq 0 ] || return
      if ! run "$RAE" build --target hosted $flags --project "tests/$project" --out "$TMP/channel/$file" \
          "tests/$project/Main.rae" > "$TMP/channel/$file.build.log" 2>&1; then
        status=1; echo "FAIL: hosted-check ($name did not build: $file)"; tail -8 "$TMP/channel/$file.build.log" | sed 's/^/    /'
      elif ! RAE_HOSTED_GUEST="$TMP/channel/$file" RAE_HOSTED_FOLDER="$TMP/channel/folder" \
          run "$RAE" run --project tests/hostedChannelHost tests/hostedChannelHost/Main.rae > "$TMP/channel/$file.raw" 2>&1; then
        status=1; echo "FAIL: hosted-check (the host of $name failed: $file)"; tail -8 "$TMP/channel/$file.raw" | sed 's/^/    /'
      else
        grep -v '^@@RAE_' "$TMP/channel/$file.raw" > "$TMP/channel/$file.txt"
        if ! diff -q "$TMP/channel/$file.txt" "tests/hostedChannelHost/$expected" > /dev/null; then
          status=1; echo "FAIL: hosted-check ($name's output ($file) differs from tests/hostedChannelHost/$expected)"
          diff "$TMP/channel/$file.txt" "tests/hostedChannelHost/$expected" | head -12 | sed 's/^/    /'
        fi
      fi
    }
    status=0
    channel_run hostedChannelGuest "the channel guest" expected.txt "" guest.wasm
    channel_run hostedChannelGuest "the channel guest" expected.txt --native "guest.$LIB"
    # the audio package's own API in a guest (tests/hostedAudioGuest), played by the same host
    channel_run hostedAudioGuest "the audio package's guest" expected-audio.txt "" audio.wasm
    channel_run hostedAudioGuest "the audio package's guest" expected-audio.txt --native "audio.$LIB"
    kill "$SERVER" 2> /dev/null; wait "$SERVER" 2> /dev/null
    [ "$status" -eq 0 ] || exit 1
    CHANNEL="a guest's sound played and stopped on the host's audio engine, its request to its host answered and one to another host refused; a guest using the audio package's own API (play, pan, voice and bus gain, fade, stop) heard the same way; both as modules and as native libraries"
  else
    CHANNEL="sound and network skipped (port 47613 is taken)"
  fi
fi

echo "PASS: hosted-check (a mainLoop program built --target hosted and run by a Rae host: created on the host's surface, five frames with its state kept, a wake, its end; $AOT; $ATLAS; natively the same program on its own; no mainLoop, spawn and raw WebGPU refused by name; $DRAWS; $CHANNEL)"
