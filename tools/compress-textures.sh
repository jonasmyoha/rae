#!/bin/sh
# Encode PNGs as GPU-compressed textures beside them (docs/compressed-textures.md): each `art.png`
# gets `art.astc` (ARM's astcenc, linear LDR, so the texture reads as the PNG's RGBA8Unorm does),
# which the 2D canvas loads instead of the PNG where the device takes ASTC. An .astc newer than its
# PNG is kept. Run at build time; the app never encodes.
#
#   sh tools/compress-textures.sh <folder or PNG>... [--block 6x6] [--quality -medium]
#
# astcenc: $ASTCENC, else `astcenc` on the PATH, else astcenc/bin/astcenc in the folder above this
# checkout (ARM's release zip unpacked there). --block: 4x4 (1 byte a pixel, the sharpest), 6x6
# (0.44, the default), 8x8 (0.25). --quality: astcenc's -fast, -medium (default), -thorough.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
encoder=${ASTCENC:-}
if [ -z "$encoder" ]; then
  if command -v astcenc >/dev/null 2>&1; then
    encoder=astcenc
  elif [ -x "$root/../astcenc/bin/astcenc" ]; then
    encoder="$root/../astcenc/bin/astcenc"
  else
    echo "error: no astcenc (set ASTCENC, or unpack ARM's release into astcenc/ beside this checkout)" >&2
    exit 1
  fi
fi
block=6x6
quality=-medium
targets=""
while [ $# -gt 0 ]; do
  case "$1" in
    --block) block=$2; shift 2 ;;
    --quality) quality=$2; shift 2 ;;
    *) targets="$targets
$1"; shift ;;
  esac
done
[ -n "$targets" ] || { echo "usage: sh tools/compress-textures.sh <folder or PNG>... [--block 6x6] [--quality -medium]" >&2; exit 1; }
encoded=0
kept=0
pngBytes=0
astcBytes=0
printf '%s\n' "$targets" | while IFS= read -r target; do
  [ -n "$target" ] || continue
  if [ -d "$target" ]; then find "$target" -name '*.png' -type f; else printf '%s\n' "$target"; fi
done | sort | {
  while IFS= read -r png; do
    astc="${png%.png}.astc"
    if [ -f "$astc" ] && [ "$astc" -nt "$png" ]; then
      kept=$((kept + 1))
    else
      "$encoder" -cl "$png" "$astc" "$block" "$quality" -silent
      encoded=$((encoded + 1))
    fi
    pngBytes=$((pngBytes + $(wc -c < "$png")))
    astcBytes=$((astcBytes + $(wc -c < "$astc")))
  done
  echo "compress-textures: $encoded encoded, $kept up to date; PNG files $((pngBytes / 1024)) KB, ASTC files $((astcBytes / 1024)) KB"
}
