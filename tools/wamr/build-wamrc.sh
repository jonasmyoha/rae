#!/bin/bash
# Build wamrc, WAMR's AOT compiler, for `rae build --target wasm --aot <cpu>`
# (docs/wasm-modules.md "AOT"; a toolchain's shared build: ./rae toolchain deps
# wamrc).
#
# usage: tools/wamr/build-wamrc.sh
#
#   - The pinned WAMR (tools/wamr/pin, Apache-2.0 with LLVM exception), cloned
#     into a cache outside the repo ($RAE_WAMRC_CACHE, default
#     ~/.cache/rae/wamrc), its wamr-compiler built against an LLVM 18 that is
#     already built: $RAE_LLVM (an LLVM install folder), else Homebrew's
#     llvm@18 (brew install llvm@18), else llvm-config-18 on PATH. Building
#     LLVM itself takes hours; this takes seconds.
#   - Why not WAMR's own prebuilt wamrc: its release has none for arm64
#     macOS, and its x86_64 macOS one loads Homebrew's Intel zstd from
#     /usr/local, which an arm64 Mac does not have.
#   - Built without libc-wasi, pthread and wasi-threads. A wamrc that has a
#     native library knows its imports' signatures and compiles a call to
#     one as a direct call in WAMR's plain native calling convention, which
#     the program's runtime does not use: lib/wasm answers every import with
#     one raw trampoline, which must be reached through aot_invoke_native
#     (WASI included). libc-builtin stays (WAMR 2.4.5's wamr-compiler does
#     not build without it); it covers only the module "env", which the
#     compiler's import check never lets a Rae module import.
#   - Installs <install>/bin/wamrc ($RAE_WAMRC, default <cache>/install),
#     where the compiler looks for it. A build tool only: nothing of it ships
#     in a program.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/pin"
CACHE="${RAE_WAMRC_CACHE:-$HOME/.cache/rae/wamrc}"
SRC="$CACHE/src"
INSTALL="${RAE_WAMRC:-$CACHE/install}"
start=$(date +%s)

llvm_dir=""
if [ -n "${RAE_LLVM:-}" ]; then
  llvm_dir="$RAE_LLVM/lib/cmake/llvm"
elif command -v brew >/dev/null 2>&1 && brew --prefix llvm@18 >/dev/null 2>&1; then
  llvm_dir="$(brew --prefix llvm@18)/lib/cmake/llvm"
elif command -v llvm-config-18 >/dev/null 2>&1; then
  llvm_dir="$(llvm-config-18 --cmakedir)"
fi
if [ -z "$llvm_dir" ] || [ ! -d "$llvm_dir" ]; then
  echo "wamrc: needs an LLVM 18 that is built: set RAE_LLVM to its install folder, or brew install llvm@18 (macOS), or install llvm-18-dev (Linux)" >&2
  exit 1
fi

mkdir -p "$CACHE"
if [ ! -d "$SRC/.git" ]; then
  git clone --quiet --depth 1 --branch "$WAMR_TAG" "$WAMR_URL" "$SRC"
fi
if [ "$(git -C "$SRC" rev-parse --short=9 HEAD)" != "$WAMR_COMMIT" ]; then
  git -C "$SRC" fetch --quiet --depth 1 origin "refs/tags/$WAMR_TAG:refs/tags/$WAMR_TAG"
  git -C "$SRC" checkout --quiet --detach "$WAMR_TAG"
fi

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cmake -S "$SRC/wamr-compiler" -B "$work" -DWAMR_BUILD_WITH_CUSTOM_LLVM=1 -DLLVM_DIR="$llvm_dir" \
  -DWAMR_BUILD_LIBC_WASI=0 -DWAMR_BUILD_LIBC_UVWASI=0 -DWAMR_BUILD_LIBC_BUILTIN=1 \
  -DWAMR_BUILD_LIB_PTHREAD=0 -DWAMR_BUILD_LIB_WASI_THREADS=0 \
  -DCMAKE_BUILD_TYPE=Release > "$work/configure.log" 2>&1 || { tail -20 "$work/configure.log" >&2; exit 1; }
cmake --build "$work" -j 8 > "$work/build.log" 2>&1 || { tail -30 "$work/build.log" >&2; exit 1; }
mkdir -p "$INSTALL/bin"
cp "$work/wamrc-"* "$INSTALL/bin/wamrc"
# The compiler reads this line: a wamrc without it was built with native
# libraries it must not have (see the top) and is refused
echo "$WAMR_COMMIT raw-imports" > "$INSTALL/COMMIT"
echo "wamrc: $("$INSTALL/bin/wamrc" --version) (LLVM from $llvm_dir) into $INSTALL in $(( $(date +%s) - start )) s"
