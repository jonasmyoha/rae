#!/usr/bin/env bash
# checks/hostedGpu — a GPU command list (docs/hosted-target.md "Raw GPU: a command list"):
# examples/162_gpu_cube and 163_gpu_shadow (textures, a sampler, a pass into a shadow map before the
# scene's) natively (each replays its own list) and hosted, built as a native library and
# as a WASM module and run side by side by examples/156_hosted_host (the host checks the list,
# replays it into each guest's texture and draws it under the guest's render list), headless; then
# checks/hostedGpu/Main.rae reads both pictures and checks the host's shader check (naga).
#
# Exit 0 when all holds. From the repository root: bash checks/hostedGpu/run.sh
# Needs wasi-sdk and the WAMR library (tools/wamr/build.sh), like checks/hostedReplay, and naga
# (cargo install naga-cli).
set -u
cd "$(dirname "$0")/../.." || exit 1     # -> repo root
RAE="${RAE_BIN:-compiler/bin/rae}"
export RAE_FORMAT=check RAE_PROGRESS=off RAE_TOOLCHAIN_CHECK=off
TMP="$(mktemp -d -t rae_hosted_gpu_XXXXXX)"
trap '[ -n "${RAE_HOSTED_KEEP:-}" ] && cp "$TMP"/*.bmp "$RAE_HOSTED_KEEP"/ ; rm -rf "$TMP"' EXIT
run() { perl -e 'alarm shift; exec @ARGV' 600 "$@"; }
case "$(uname -s)" in Darwin) library=dylib ;; *) library=so ;; esac

# scene <name> <example> <angle variable>: its native picture, its native library and WASM module,
# and the host's picture of both, into $TMP/<name>-native.bmp and $TMP/<name>-hosted.bmp
scene() {
  local name="$1" example="$2" angle="$3"
  if ! (export "$angle=0.6" RAE_HEADLESS_FRAMES=30 RAE_GPU2D_SCREENSHOT="$TMP/$name-native.bmp"
      run "$RAE" run "$example/Main.rae" > "$TMP/$name-native.log" 2>&1) || [ ! -s "$TMP/$name-native.bmp" ]; then
    echo "HOSTED GPU FAILED: $name natively gave no picture"; tail -8 "$TMP/$name-native.log"; exit 1
  fi
  if ! run "$RAE" build --target hosted --native --out "$TMP/$name.$library" "$example/Main.rae" > "$TMP/$name-build-native.log" 2>&1; then
    echo "HOSTED GPU FAILED: $name did not build as a native library"; tail -8 "$TMP/$name-build-native.log"; exit 1
  fi
  if ! run "$RAE" build --target hosted --out "$TMP/$name.wasm" "$example/Main.rae" > "$TMP/$name-build-wasm.log" 2>&1; then
    echo "HOSTED GPU FAILED: $name did not build hosted"; tail -8 "$TMP/$name-build-wasm.log"; exit 1
  fi
  if ! RAE_HOSTED_HELLO="$TMP/$name.$library" RAE_HOSTED_COUNTER="$TMP/$name.wasm" RAE_HEADLESS_FRAMES=60 \
      RAE_GPU2D_SCREENSHOT="$TMP/$name-hosted.bmp" run "$RAE" run examples/156_hosted_host/Main.rae > "$TMP/$name-hosted.log" 2>&1 \
      || [ ! -s "$TMP/$name-hosted.bmp" ]; then
    echo "HOSTED GPU FAILED: the host gave no picture of $name"; tail -8 "$TMP/$name-hosted.log"; exit 1
  fi
  if grep -q "FAIL\|not drawn" "$TMP/$name-native.log" "$TMP/$name-hosted.log"; then
    echo "HOSTED GPU FAILED: $name:"; grep "FAIL\|not drawn" "$TMP/$name-native.log" "$TMP/$name-hosted.log" | head -5; exit 1
  fi
}
scene cube examples/162_gpu_cube RAE_GPU_CUBE_ANGLE
scene shadow examples/163_gpu_shadow RAE_GPU_SHADOW_ANGLE
RAE_GPU_CHECK_NATIVE="$TMP/cube-native.bmp" RAE_GPU_CHECK_HOSTED="$TMP/cube-hosted.bmp" \
  RAE_GPU_CHECK_SHADOW_NATIVE="$TMP/shadow-native.bmp" RAE_GPU_CHECK_SHADOW_HOSTED="$TMP/shadow-hosted.bmp" run "$RAE" run checks/hostedGpu/Main.rae 2>&1 | grep -v '^@@RAE_'
exit "${PIPESTATUS[0]}"
