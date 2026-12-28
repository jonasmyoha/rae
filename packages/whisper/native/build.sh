#!/bin/bash
# Build whisper.cpp and the whisper package's glue (docs/whisper.md).
#
# `rae` runs this for a program that uses the package, once per version of it, with
# RAE_PACKAGE_INSTALL (where the result goes) and RAE_PACKAGE_CACHE (its folder for the rest).
#
#   - Downloads whisper.cpp's source (native/pin) into that folder and checks its SHA-256. No
#     whisper.cpp file enters this repository.
#   - Builds it as shared libraries (CMake: libwhisper and ggml's; Metal and Accelerate on macOS,
#     the CPU elsewhere) into lib/, its headers into include/, its LICENSE into licenses/, and its
#     sample recording (samples/jfk.wav, a public domain speech) into samples/ for the tests.
#   - Compiles native/rae_whisper_glue.c into lib/librae_whisper.a with libwhisper's absolute path
#     compiled in: the glue loads it at run time (dlopen), so a program links only the glue and
#     whisper.cpp brings its own libraries and frameworks.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/pin"
CACHE="$RAE_PACKAGE_CACHE"
INSTALL="$RAE_PACKAGE_INSTALL"
case "$(uname -s)" in
  Darwin) LIBRARY=libwhisper.dylib; GPU="-DGGML_METAL=ON -DGGML_METAL_EMBED_LIBRARY=ON" ;;
  Linux) LIBRARY=libwhisper.so; GPU="-DGGML_METAL=OFF" ;;
  *) echo "whisper: no build for $(uname -s) (macOS and Linux)" >&2; exit 1 ;;
esac
command -v cmake >/dev/null || { echo "whisper: building whisper.cpp needs cmake (brew install cmake, apt install cmake)" >&2; exit 1; }
ARCHIVE="$CACHE/whisper.cpp-$WHISPER_VERSION.tar.gz"
mkdir -p "$CACHE"
if [ ! -f "$ARCHIVE" ]; then
  curl -sSfL -o "$ARCHIVE.part" "$WHISPER_URL"
  mv "$ARCHIVE.part" "$ARCHIVE"
fi
got=$( (shasum -a 256 "$ARCHIVE" 2>/dev/null || sha256sum "$ARCHIVE") | awk '{print $1}')
if [ "$got" != "$WHISPER_SHA256" ]; then
  echo "whisper: $ARCHIVE has SHA-256 $got, expected $WHISPER_SHA256" >&2
  rm -f "${ARCHIVE:?}"
  exit 1
fi
SRC="$CACHE/whisper.cpp-$WHISPER_VERSION"
rm -rf "${SRC:?}" "${CACHE:?}/build"
tar -xzf "$ARCHIVE" -C "$CACHE"
rm -rf "${INSTALL:?}"
mkdir -p "$INSTALL/include" "$INSTALL/lib" "$INSTALL/licenses" "$INSTALL/samples"
# shellcheck disable=SC2086
cmake -S "$SRC" -B "$CACHE/build" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
  -DWHISPER_BUILD_EXAMPLES=OFF -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_SERVER=OFF \
  -DGGML_OPENMP=OFF -DGGML_NATIVE=ON $GPU \
  -DCMAKE_INSTALL_PREFIX="$INSTALL" -DCMAKE_INSTALL_RPATH="$INSTALL/lib" -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON \
  > "$CACHE/cmake.log" 2>&1 || { tail -30 "$CACHE/cmake.log" >&2; exit 1; }
cmake --build "$CACHE/build" --config Release -j 8 > "$CACHE/build.log" 2>&1 || { tail -40 "$CACHE/build.log" >&2; exit 1; }
cmake --install "$CACHE/build" > "$CACHE/install.log" 2>&1 || { tail -20 "$CACHE/install.log" >&2; exit 1; }
[ -e "$INSTALL/lib/$LIBRARY" ] || { echo "whisper: the build made no lib/$LIBRARY" >&2; exit 1; }
cp "$HERE/rae_whisper.h" "$INSTALL/include/"
cp "$SRC/LICENSE" "$INSTALL/licenses/WHISPER-CPP-LICENSE"
cp "$SRC/samples/jfk.wav" "$INSTALL/samples/"
cc -O2 -fPIC -I"$INSTALL/include" -DRAE_WHISPER_DEFAULT_LIBRARY="\"$INSTALL/lib/$LIBRARY\"" \
  -DRAE_WHISPER_INSTALL="\"$INSTALL\"" -c "$HERE/rae_whisper_glue.c" -o "$CACHE/rae_whisper_glue.o"
ar rcs "$INSTALL/lib/librae_whisper.a" "$CACHE/rae_whisper_glue.o"
echo "$WHISPER_VERSION" > "$INSTALL/VERSION"
echo "whisper: whisper.cpp $WHISPER_VERSION and the glue in $INSTALL"
