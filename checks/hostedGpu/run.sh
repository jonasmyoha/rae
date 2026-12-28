#!/usr/bin/env bash
# checks/hostedGpu — a GPU command list (docs/hosted-target.md "Raw GPU: a command list"):
# examples/162_gpu_cube natively (it replays its own list) and hosted, built as a native library and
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

if ! RAE_GPU_CUBE_ANGLE=0.6 RAE_HEADLESS_FRAMES=30 RAE_GPU2D_SCREENSHOT="$TMP/native.bmp" run "$RAE" run examples/162_gpu_cube/Main.rae \
    > "$TMP/native.log" 2>&1 || [ ! -s "$TMP/native.bmp" ]; then
  echo "HOSTED GPU FAILED: the native cube gave no picture"; tail -8 "$TMP/native.log"; exit 1
fi
if ! run "$RAE" build --target hosted --native --out "$TMP/cube.$library" examples/162_gpu_cube/Main.rae > "$TMP/build-native.log" 2>&1; then
  echo "HOSTED GPU FAILED: the cube did not build as a native library"; tail -8 "$TMP/build-native.log"; exit 1
fi
if ! run "$RAE" build --target hosted --out "$TMP/cube.wasm" examples/162_gpu_cube/Main.rae > "$TMP/build-wasm.log" 2>&1; then
  echo "HOSTED GPU FAILED: the cube did not build hosted"; tail -8 "$TMP/build-wasm.log"; exit 1
fi
if ! RAE_HOSTED_HELLO="$TMP/cube.$library" RAE_HOSTED_COUNTER="$TMP/cube.wasm" RAE_HEADLESS_FRAMES=60 \
    RAE_GPU2D_SCREENSHOT="$TMP/hosted.bmp" run "$RAE" run examples/156_hosted_host/Main.rae > "$TMP/hosted.log" 2>&1 \
    || [ ! -s "$TMP/hosted.bmp" ]; then
  echo "HOSTED GPU FAILED: the host gave no picture"; tail -8 "$TMP/hosted.log"; exit 1
fi
if grep -q "FAIL\|not drawn" "$TMP/hosted.log"; then
  echo "HOSTED GPU FAILED: the host said:"; grep "FAIL\|not drawn" "$TMP/hosted.log" | head -5; exit 1
fi
RAE_GPU_CHECK_NATIVE="$TMP/native.bmp" RAE_GPU_CHECK_HOSTED="$TMP/hosted.bmp" run "$RAE" run checks/hostedGpu/Main.rae 2>&1 | grep -v '^@@RAE_'
exit "${PIPESTATUS[0]}"
