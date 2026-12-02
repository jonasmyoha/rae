#!/usr/bin/env python3
# Writes the check's art.png: 202 x 150 (not whole 6x6 blocks), RGBA8, color gradients, a disc with a
# hard edge, a dark 2 px stripe at x 190 (where an image squeezed into its whole-block texture would
# be 2 px off) and an alpha ramp along the bottom. Standard library only. Then
# `sh tools/compress-textures.sh checks/gpu2dCompressedImage` writes art.astc beside it.
import math
import struct
import zlib

width, height = 202, 150
rows = []
for y in range(height):
    row = bytearray(b"\x00")
    for x in range(width):
        r = int(255 * x / (width - 1))
        g = int(255 * y / (height - 1))
        b = 160
        a = 255
        if math.hypot(x - 70, y - 70) < 40:
            r, g, b = 250, 240, 40
        if 190 <= x < 192:
            r, g, b = 20, 20, 30
        if y >= 120:
            a = int(255 * x / (width - 1))
        row += bytes((r, g, b, a))
    rows.append(bytes(row))


def chunk(kind, data):
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)


with open("art.png", "wb") as out:
    out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
              + chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b""))
