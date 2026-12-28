#!/bin/bash
# Fetch ONNX Runtime and build the onnx package's glue (docs/onnx.md).
#
# `rae` runs this for a program that uses the package, once per version of it, with
# RAE_PACKAGE_INSTALL (where the result goes) and RAE_PACKAGE_CACHE (its folder for the rest).
#
#   - Downloads this platform's prebuilt ONNX Runtime (native/pin: macOS arm64, Linux x86-64 or
#     arm64) into that folder and checks its SHA-256. No ONNX Runtime file enters this repository.
#   - Installs its library into lib/, its C headers into include/, and its LICENSE and
#     ThirdPartyNotices.txt into licenses/.
#   - Compiles native/rae_onnx_glue.c into lib/librae_onnx.a with the library's absolute path
#     compiled in: the glue loads ONNX Runtime at run time (dlopen), so a program links only the
#     glue and nothing searches for the library.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/pin"
CACHE="$RAE_PACKAGE_CACHE"
INSTALL="$RAE_PACKAGE_INSTALL"
case "$(uname -s)-$(uname -m)" in
  Darwin-arm64) NAME="$ORT_MACOS_ARM64"; SHA="$ORT_MACOS_ARM64_SHA256"; LIBRARY=libonnxruntime.dylib ;;
  Linux-x86_64) NAME="$ORT_LINUX_X64"; SHA="$ORT_LINUX_X64_SHA256"; LIBRARY=libonnxruntime.so ;;
  Linux-aarch64|Linux-arm64) NAME="$ORT_LINUX_ARM64"; SHA="$ORT_LINUX_ARM64_SHA256"; LIBRARY=libonnxruntime.so ;;
  *) echo "onnx: no ONNX Runtime for $(uname -s) $(uname -m) (macOS arm64, Linux x86-64 and arm64)" >&2; exit 1 ;;
esac
ARCHIVE="$CACHE/$NAME.tgz"
mkdir -p "$CACHE"
if [ ! -f "$ARCHIVE" ]; then
  curl -sSfL -o "$ARCHIVE.part" "$ORT_BASE/$NAME.tgz"
  mv "$ARCHIVE.part" "$ARCHIVE"
fi
got=$( (shasum -a 256 "$ARCHIVE" 2>/dev/null || sha256sum "$ARCHIVE") | awk '{print $1}')
if [ "$got" != "$SHA" ]; then
  echo "onnx: $ARCHIVE has SHA-256 $got, expected $SHA" >&2
  rm -f "${ARCHIVE:?}"
  exit 1
fi
rm -rf "${CACHE:?}/${NAME:?}"
tar -xzf "$ARCHIVE" -C "$CACHE"
SRC="$CACHE/$NAME"

rm -rf "${INSTALL:?}"
mkdir -p "$INSTALL/include" "$INSTALL/lib" "$INSTALL/licenses"
cp -P "$SRC"/lib/libonnxruntime* "$INSTALL/lib/" 2>/dev/null || true
rm -rf "$INSTALL"/lib/*.dSYM
[ -e "$INSTALL/lib/$LIBRARY" ] || { echo "onnx: the archive has no lib/$LIBRARY" >&2; exit 1; }
cp "$SRC"/include/*.h "$INSTALL/include/"
cp "$HERE/rae_onnx.h" "$INSTALL/include/"
cp "$SRC/LICENSE" "$INSTALL/licenses/ONNX-RUNTIME-LICENSE"
cp "$SRC/ThirdPartyNotices.txt" "$INSTALL/licenses/"
cc -O2 -fPIC -I"$INSTALL/include" -DRAE_ONNX_DEFAULT_LIBRARY="\"$INSTALL/lib/$LIBRARY\"" -c "$HERE/rae_onnx_glue.c" -o "$CACHE/rae_onnx_glue.o"
ar rcs "$INSTALL/lib/librae_onnx.a" "$CACHE/rae_onnx_glue.o"
echo "$ORT_VERSION" > "$INSTALL/VERSION"
echo "onnx: ONNX Runtime $ORT_VERSION ($NAME) and the glue in $INSTALL"
