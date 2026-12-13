#!/usr/bin/env bash
# checks/hostedReplay — a host draws hosted guests (docs/hosted-target.md "The host draws a guest"):
# examples 104 and 105 built with --target hosted, run side by side by examples/156_hosted_host
# (lib/hosted: frames, input, the render list replayed with the guests' atlases mapped to the
# host's), headless, against the same two examples' native builds:
#
#   1. each native build's picture (440 x 880, headless, 151 frames);
#   2. the host's frame 150: each half must be its native picture, at most 0.1% of the pixels
#      differing (checks/gpu2dRecordReplay's share) by at most 4 of 255 (the guest's text placed
#      by WASM's math library: 104 matches to the pixel, 105 on all but 50 glyph-edge pixels), and
#      mostly drawn;
#   3. a click on a button of each guest (frames 160 and 161, in its units, through the frame
#      block as the window's would go): each draws something else once at rest;
#   4. the same again with 104 from its native library (--target hosted --native, a .dylib or
#      .so run in the host's process; Mac and Linux).
#
# Exit 0 when all holds. From the repository root: bash checks/hostedReplay/run.sh
# Needs wasi-sdk and the WAMR library (tools/wamr/build.sh), like compiler/tools/hosted-check.sh.
set -u
cd "$(dirname "$0")/../.." || exit 1     # -> repo root
RAE="${RAE_BIN:-compiler/bin/rae}"
export RAE_FORMAT=check RAE_PROGRESS=off RAE_TOOLCHAIN_CHECK=off
TMP="$(mktemp -d -t rae_hosted_replay_XXXXXX)"
trap '[ -n "${RAE_HOSTED_KEEP:-}" ] && cp "$TMP"/*.bmp "$RAE_HOSTED_KEEP"/ ; rm -rf "$TMP"' EXIT
run() { perl -e 'alarm shift; exec @ARGV' 600 "$@"; }

# the guests' assets, and lib's fonts they load (the icon font), as an app's bundle would hold them
mkdir -p "$TMP/folder/lib/assets"
cp -R lib/assets/fonts "$TMP/folder/lib/assets/"
for example in 104_ui_hello 105_ui_counter; do
  mkdir -p "$TMP/folder/examples/$example"
  cp -R "examples/$example/assets" "$TMP/folder/examples/$example/"
  if ! run "$RAE" build --target hosted --out "$TMP/$example.wasm" "examples/$example/Main.rae" > "$TMP/$example.build.log" 2>&1; then
    echo "HOSTED REPLAY FAILED: $example did not build hosted"; tail -8 "$TMP/$example.build.log"; exit 1
  fi
  if ! run "$RAE" build --target hosted --native --out "$TMP/$example.dylib" "examples/$example/Main.rae" > "$TMP/$example.native-build.log" 2>&1; then
    echo "HOSTED REPLAY FAILED: $example did not build as a native library"; tail -8 "$TMP/$example.native-build.log"; exit 1
  fi
  if ! RAE_HEADLESS_FRAMES=151 RAE_GPU2D_SCREENSHOT="$TMP/$example.bmp" run "$RAE" run "examples/$example/Main.rae" \
      > "$TMP/$example.native.log" 2>&1 || [ ! -s "$TMP/$example.bmp" ]; then
    echo "HOSTED REPLAY FAILED: $example's native build gave no picture"; tail -8 "$TMP/$example.native.log"; exit 1
  fi
done
RAE_HOSTED_CHECK=1 RAE_HEADLESS_FRAMES=100000 RAE_GPU2D_SCREENSHOT="$TMP/host.bmp" \
  RAE_HOSTED_FOLDER="$TMP/folder" RAE_HOSTED_HELLO="$TMP/104_ui_hello.wasm" RAE_HOSTED_COUNTER="$TMP/105_ui_counter.wasm" \
  RAE_HOSTED_NATIVE_HELLO="$TMP/104_ui_hello.bmp" RAE_HOSTED_NATIVE_COUNTER="$TMP/105_ui_counter.bmp" \
  run "$RAE" run examples/156_hosted_host/Main.rae > "$TMP/host.log" 2>&1
code=$?
grep -v '^@@RAE_' "$TMP/host.log"
if [ "$code" -ne 0 ] || ! grep -q "HOSTED HOST OK" "$TMP/host.log"; then
  echo "HOSTED REPLAY FAILED (exit $code)"; exit 1
fi
# again with 104 from its native library (--target hosted --native) and 105 from its module: the
# same picture and the same click
RAE_HOSTED_CHECK=1 RAE_HEADLESS_FRAMES=100000 RAE_GPU2D_SCREENSHOT="$TMP/host-native.bmp" \
  RAE_HOSTED_FOLDER="$TMP/folder" RAE_HOSTED_HELLO="$TMP/104_ui_hello.dylib" RAE_HOSTED_COUNTER="$TMP/105_ui_counter.wasm" \
  RAE_HOSTED_NATIVE_HELLO="$TMP/104_ui_hello.bmp" RAE_HOSTED_NATIVE_COUNTER="$TMP/105_ui_counter.bmp" \
  run "$RAE" run examples/156_hosted_host/Main.rae > "$TMP/host-native.log" 2>&1
code=$?
grep -v '^@@RAE_' "$TMP/host-native.log" | sed 's/^/native library: /'
if [ "$code" -ne 0 ] || ! grep -q "HOSTED HOST OK" "$TMP/host-native.log"; then
  echo "HOSTED REPLAY FAILED with 104's native library (exit $code)"; exit 1
fi
echo "HOSTED REPLAY OK"
