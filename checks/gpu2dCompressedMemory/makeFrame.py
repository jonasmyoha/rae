#!/usr/bin/env python3
# Writes the check's assets/frame.png: 416 x 600 RGBA8, the size of a boss frame, a figure-like
# picture on a transparent ground (a body, a head, a crown with hard edges, soft shading). Standard
# library only. Then `sh tools/compress-textures.sh checks/gpu2dCompressedMemory` writes
# assets/frame.astc beside it.
import math
import struct
import zlib

width, height = 416, 600


def pixel(x, y):
    # body: a rounded trapezoid, shaded left to right
    if 120 + (y - 260) * 0.15 < x < 296 - (y - 260) * 0.15 and 260 <= y < 580:
        shade = 0.6 + 0.4 * (x - 120) / 176
        return int(150 * shade), int(30 * shade), int(60 * shade), 255
    # head: a disc with a soft highlight
    distance = math.hypot(x - 208, y - 190)
    if distance < 80:
        light = 1.0 - 0.5 * math.hypot(x - 185, y - 165) / 110
        return int(240 * light), int(190 * light), int(150 * light), 255
    # crown: three gold points
    if 100 <= y < 120 + 0 and 150 <= x < 266:
        return 230, 190, 40, 255
    for left in (150, 193, 236):
        if 60 <= y < 120 and abs(x - (left + 15)) < (y - 60) * 0.25:
            return 230, 190, 40, 255
    # a soft shadow under the figure, half transparent
    if math.hypot((x - 208) / 2.2, y - 585) < 60:
        return 0, 0, 0, 90
    return 0, 0, 0, 0


rows = []
for y in range(height):
    row = bytearray(b"\x00")
    for x in range(width):
        row += bytes(pixel(x, y))
    rows.append(bytes(row))


def chunk(kind, data):
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)


png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
png += chunk(b"IEND", b"")
open("assets/frame.png", "wb").write(png)
