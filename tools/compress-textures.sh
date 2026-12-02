#!/bin/sh
# Encode PNGs as GPU-compressed textures beside them (docs/compressed-textures.md): each `art.png`
# gets `art.astc` (ARM's astcenc, linear LDR, so the texture reads as the PNG's RGBA8Unorm does)
# and, with --formats astc,etc2, `art.ktx2` (ETC2 RGBA8 with EAC alpha, 1 byte a pixel; Google's
# etc2comp),
# for the GPUs without ASTC (older Android ones). The 2D canvas loads the .astc where the device
# takes ASTC, else the .ktx2 where it takes ETC2, else the PNG. A file newer than its PNG is kept.
# Run at build time; the app never encodes.
#
#   sh tools/compress-textures.sh <folder or PNG>... [--formats astc] [--block 6x6] [--quality -medium]
#     [--effort 70]
#
# --formats: astc (the default), etc2, or astc,etc2.
# astcenc: $ASTCENC, else `astcenc` on the PATH, else astcenc/bin/astcenc in the folder above this
# checkout (ARM's release zip unpacked there). --block: 4x4 (1 byte a pixel, the sharpest), 6x6
# (0.44, the default), 8x8 (0.25). --quality: astcenc's -fast, -medium (default), -thorough.
# etc2comp: $ETCTOOL, else `EtcTool` on the PATH, else etc2comp/bin/EtcTool in the folder above
# this checkout (built from github.com/google/etc2comp, docs/compressed-textures.md says how).
# --effort: etc2comp's 0-100 (70 by default: about 2 s for a 416 x 600 frame; 40 is 6x faster and
# a little worse at hard edges). Its error metric is `rgba` (color weighted by alpha). ETC2 also
# needs python3 (tools/ktx1ToKtx2.py: etc2comp writes KTX1, the canvas reads KTX2).
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
findTool() {
  # $1 the environment's choice, $2 the command, $3 the binary beside the checkout
  if [ -n "$1" ]; then
    echo "$1"
  elif command -v "$2" >/dev/null 2>&1; then
    echo "$2"
  elif [ -x "$root/../$3" ]; then
    echo "$root/../$3"
  fi
}
formats=astc
block=6x6
quality=-medium
effort=70
targets=""
while [ $# -gt 0 ]; do
  case "$1" in
    --formats) formats=$2; shift 2 ;;
    --block) block=$2; shift 2 ;;
    --quality) quality=$2; shift 2 ;;
    --effort) effort=$2; shift 2 ;;
    *) targets="$targets
$1"; shift ;;
  esac
done
[ -n "$targets" ] || { echo "usage: sh tools/compress-textures.sh <folder or PNG>... [--formats astc,etc2] [--block 6x6] [--quality -medium] [--effort 70]" >&2; exit 1; }
wantAstc=false
wantEtc2=false
for format in $(echo "$formats" | tr ',' ' '); do
  case "$format" in
    astc) wantAstc=true ;;
    etc2) wantEtc2=true ;;
    *) echo "error: unknown format '$format' (astc, etc2)" >&2; exit 1 ;;
  esac
done
astcenc=""
if $wantAstc; then
  astcenc=$(findTool "${ASTCENC:-}" astcenc astcenc/bin/astcenc)
  [ -n "$astcenc" ] || { echo "error: no astcenc (set ASTCENC, or unpack ARM's release into astcenc/ beside this checkout)" >&2; exit 1; }
fi
etcTool=""
if $wantEtc2; then
  etcTool=$(findTool "${ETCTOOL:-}" EtcTool etc2comp/bin/EtcTool)
  [ -n "$etcTool" ] || { echo "error: no etc2comp (set ETCTOOL, or build it into etc2comp/bin/ beside this checkout)" >&2; exit 1; }
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
encodeEtc2() {
  # $1 the PNG, $2 the .ktx2: etc2comp (whole 4x4 blocks, the real size in the header), then KTX2
  "$etcTool" "$1" -format RGBA8 -errormetric rgba -effort "$effort" -j 8 -output "$work/blocks.ktx" >/dev/null
  python3 -I "$root/tools/ktx1ToKtx2.py" "$work/blocks.ktx" "$2"
}
encoded=0
kept=0
pngBytes=0
packedBytes=0
printf '%s\n' "$targets" | while IFS= read -r target; do
  [ -n "$target" ] || continue
  if [ -d "$target" ]; then find "$target" -name '*.png' -type f; else printf '%s\n' "$target"; fi
done | sort | {
  while IFS= read -r png; do
    pngBytes=$((pngBytes + $(wc -c < "$png")))
    if $wantAstc; then
      astc="${png%.png}.astc"
      if [ -f "$astc" ] && [ "$astc" -nt "$png" ]; then
        kept=$((kept + 1))
      else
        "$astcenc" -cl "$png" "$astc" "$block" "$quality" -silent
        encoded=$((encoded + 1))
      fi
      packedBytes=$((packedBytes + $(wc -c < "$astc")))
    fi
    if $wantEtc2; then
      ktx2="${png%.png}.ktx2"
      if [ -f "$ktx2" ] && [ "$ktx2" -nt "$png" ]; then
        kept=$((kept + 1))
      else
        encodeEtc2 "$png" "$ktx2"
        encoded=$((encoded + 1))
      fi
      packedBytes=$((packedBytes + $(wc -c < "$ktx2")))
    fi
  done
  echo "compress-textures: $encoded encoded, $kept up to date; PNG files $((pngBytes / 1024)) KB, compressed files ($formats) $((packedBytes / 1024)) KB"
}
