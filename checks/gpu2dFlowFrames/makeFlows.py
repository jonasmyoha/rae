#!/usr/bin/env python3
# Writes the check's two flows as 16-bit PNGs in Rae's flow encoding (docs/flow-frames.md): red
# 32768 + 64 dx, green 32768 + 64 dy (frame pixels), blue and alpha 0 and 65535, at a quarter of
# the 256 x 128 frame: forward.png +40 px, backward.png -40 px. Standard library only.
import struct
import zlib


def write_png(path, width, height, dx, dy):
    red = 32768 + int(round(64 * dx))
    green = 32768 + int(round(64 * dy))
    pixel = struct.pack(">HHHH", red, green, 0, 65535)
    raw = b"".join(b"\x00" + pixel * width for _ in range(height))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", width, height, 16, 6, 0, 0, 0)
    with open(path, "wb") as out:
        out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


write_png("forward.png", 64, 32, 40.0, 0.0)
write_png("backward.png", 64, 32, -40.0, 0.0)
