#!/bin/bash
# Build WAMR for lib/wasm (docs/wasm-embedding.md).
#
# usage: tools/wamr/build.sh
#
#   - Clones the pinned WAMR (tools/wamr/pin, Apache-2.0 with LLVM exception)
#     into a cache OUTSIDE the repo ($RAE_WAMR_CACHE, default
#     ~/.cache/rae/wamr). No WAMR source enters this repository.
#   - Builds its fast interpreter with lib/wasm's glue
#     (tools/wamr/rae_wasm_glue.c), and for this machine (macOS, Linux) its AOT
#     loader too (the iOS libraries: the interpreter only), no JIT, into the
#     install directory ($RAE_WAMR,
#     default <cache>/install), which `rae` links when a program imports
#     wasm/...:
#       lib/librae_wamr.a               this machine (macOS or Linux)
#       lib/ios/librae_wamr.a           iPhone (arm64), when Xcode is there
#       lib/ios-simulator/librae_wamr.a the iOS simulator (arm64)
#     plus COMMIT, and builtFrom/: a copy of the files of this checkout the
#     library was built from (the glue, its header compiler/runtime/
#     runtime_wasm_embed.h, CMakeLists.txt, the pin and the patches it applies
#     to WAMR, tools/wamr/*.patch). `rae` and the gates
#     compare them with the checkout's (tools/wamr/check-install.sh) and stop
#     when one changed, so a library built from older glue is never linked.
#     The AOT compiler, wamrc, is tools/wamr/build-wamrc.sh.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/pin"
CACHE="${RAE_WAMR_CACHE:-$HOME/.cache/rae/wamr}"
SRC="$CACHE/src"
INSTALL="${RAE_WAMR:-$CACHE/install}"
start=$(date +%s)

# What the library was built from, kept beside it
record_sources() {
  echo "$WAMR_COMMIT" > "$INSTALL/COMMIT"
  mkdir -p "$INSTALL/builtFrom"
  cp "$HERE/rae_wasm_glue.c" "$HERE/CMakeLists.txt" "$HERE/pin" "$HERE/signal-handler-once.patch" \
    "$HERE/../../compiler/runtime/runtime_wasm_embed.h" "$INSTALL/builtFrom/"
}

# Windows has no WAMR yet: its library answers that WASM modules do not run (rae_wasm_none.c)
case "$(uname -s)" in
  MINGW*|MSYS*|CLANG*|UCRT*)
    rm -rf "${INSTALL:?}"
    mkdir -p "$INSTALL/lib"
    work="$(mktemp -d)"
    cc -O2 -I"$HERE/../../compiler/runtime" -c "$HERE/rae_wasm_none.c" -o "$work/rae_wasm_none.o"
    ar rcs "$INSTALL/lib/librae_wamr.a" "$work/rae_wasm_none.o"
    rm -rf "${work:?}"
    record_sources
    echo "wamr: not built on Windows yet; WASM modules do not run there ($INSTALL)"
    exit 0
    ;;
esac

mkdir -p "$CACHE"
if [ ! -d "$SRC/.git" ]; then
  git clone --quiet --depth 1 --branch "$WAMR_TAG" "$WAMR_URL" "$SRC"
fi
if [ "$(git -C "$SRC" rev-parse --short=9 HEAD)" != "$WAMR_COMMIT" ]; then
  git -C "$SRC" fetch --quiet --depth 1 origin "refs/tags/$WAMR_TAG:refs/tags/$WAMR_TAG"
  git -C "$SRC" checkout --quiet --detach "$WAMR_TAG"
fi
# Rae's patches to the release (docs/wasm-embedding.md "WAMR's patches"), on a clean tree each build
git -C "$SRC" checkout --quiet -- .
for patch in "$HERE"/*.patch; do
  git -C "$SRC" apply "$patch" || { echo "wamr: $(basename "$patch") does not apply to $WAMR_TAG" >&2; exit 1; }
done

rm -rf "${INSTALL:?}"
mkdir -p "$INSTALL/lib"

# build <out dir> <cmake options...>
build() {
  out="$1"; shift
  work="$(mktemp -d)"
  cmake -S "$HERE" -B "$work" -DWAMR_ROOT_DIR="$SRC" -DCMAKE_BUILD_TYPE=Release "$@" > "$work/configure.log" 2>&1 \
    || { tail -20 "$work/configure.log" >&2; exit 1; }
  cmake --build "$work" --target rae_wamr -j 8 > "$work/build.log" 2>&1 \
    || { tail -30 "$work/build.log" >&2; exit 1; }
  mkdir -p "$out"
  cp "$work/librae_wamr.a" "$out/"
  rm -rf "${work:?}"
}

case "$(uname -s)" in
  Darwin) platform=darwin ;;
  Linux) platform=linux ;;
  *) echo "wamr: no WAMR platform for $(uname -s)" >&2; exit 1 ;;
esac
case "$(uname -m)" in
  arm64|aarch64) target=AARCH64 ;;
  x86_64|amd64) target=X86_64 ;;
  *) echo "wamr: no WAMR target for $(uname -m)" >&2; exit 1 ;;
esac
build "$INSTALL/lib" -DWAMR_BUILD_PLATFORM=$platform -DWAMR_BUILD_TARGET=$target -DRAE_WAMR_AOT=ON

if [ "$platform" = darwin ]; then
  developer="${DEVELOPER_DIR:-/Applications/Xcode.app/Contents/Developer}"
  if [ -d "$developer" ]; then
    export DEVELOPER_DIR="$developer"
    build "$INSTALL/lib/ios" -DWAMR_BUILD_PLATFORM=darwin -DWAMR_BUILD_TARGET=AARCH64 \
      -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
    build "$INSTALL/lib/ios-simulator" -DWAMR_BUILD_PLATFORM=darwin -DWAMR_BUILD_TARGET=AARCH64 \
      -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphonesimulator -DCMAKE_OSX_ARCHITECTURES=arm64 \
      -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
  else
    echo "wamr: Xcode not found at $developer; skipped the iOS libraries"
  fi
fi
record_sources

end=$(date +%s)
echo "wamr: $WAMR_TAG built into $INSTALL in $((end - start)) s"
for lib in "$INSTALL"/lib/librae_wamr.a "$INSTALL"/lib/*/librae_wamr.a; do
  [ -f "$lib" ] && echo "  ${lib#"$INSTALL"/}: $(( $(wc -c < "$lib") / 1024 )) KiB"
done
