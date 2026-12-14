#!/usr/bin/env python3
"""Draws lib/assets/grass/grassTufts.png: the pictures of the grass's tuft cards (GrassShape.tufts,
lib/grass_render.wgsl). Four tufts side by side, each a clump of curved, tapered blades from a
narrow root to spread tips. The picture is data, not color: red is how far up its blade a pixel is
(0 at the root, 1 at the tip), green the blade's own shade (0 darker, 1 lighter), alpha its cover.
The renderer colors a tuft with the grass's own palette from these, as it colors a painted blade.
The texture array decodes sRGB, so the values are written sRGB-encoded and read back as written.

    python3 tools/grass-tufts.py [output.png]

Deterministic (a fixed seed); needs only the standard library."""
import math, random, struct, sys, zlib

SIZE = 512
TUFTS = 4
COLUMN = SIZE // TUFTS
BLADES = 14


def srgbEncode(value):
    value = min(max(value, 0.0), 1.0)
    if value <= 0.0031308:
        return value * 12.92
    return 1.055 * value ** (1.0 / 2.4) - 0.055


def drawTuft(pixels, column, rng):
    left = column * COLUMN
    blades = []
    for blade in range(BLADES):
        # roots close together near the middle, tips spread wide, the outer blades shorter
        side = (blade + rng.random()) / BLADES * 2.0 - 1.0
        root = 0.5 + side * 0.16 + rng.uniform(-0.03, 0.03)
        tip = 0.5 + side * 0.40 + rng.uniform(-0.06, 0.06)
        height = (0.98 - abs(side) * 0.30) * rng.uniform(0.82, 1.0)
        bow = rng.uniform(-0.10, 0.10) + side * 0.06
        width = rng.uniform(0.055, 0.080)
        shade = rng.random()
        blades.append((rng.random(), root, tip, height, bow, width, shade))
    # back to front: the order is the blades' own random depth
    blades.sort()
    for _, root, tip, height, bow, width, shade in blades:
        top = int((1.0 - height) * (SIZE - 1))
        for row in range(top, SIZE):
            along = (SIZE - 1 - row) / max((SIZE - 1) - top, 1)
            middle = root + (tip - root) * along * along + bow * math.sin(along * math.pi)
            half = width * 0.5 * (1.0 - along) ** 0.75 + 0.004
            start = int(math.floor((middle - half) * COLUMN))
            end = int(math.ceil((middle + half) * COLUMN))
            for x in range(max(start, 0), min(end, COLUMN)):
                center = (x + 0.5) / COLUMN
                cover = min(max((half - abs(center - middle)) * COLUMN + 0.5, 0.0), 1.0)
                if cover <= 0.0:
                    continue
                index = (row * SIZE + left + x) * 4
                if cover >= pixels[index + 3] / 255.0:
                    pixels[index] = round(srgbEncode(along) * 255)
                    pixels[index + 1] = round(srgbEncode(shade) * 255)
                    pixels[index + 2] = 0
                    pixels[index + 3] = max(pixels[index + 3], round(cover * 255))


def writePng(path, pixels):
    rows = b"".join(b"\x00" + bytes(pixels[row * SIZE * 4:(row + 1) * SIZE * 4]) for row in range(SIZE))
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff)
    header = struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0)
    with open(path, "wb") as out:
        out.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "lib/assets/grass/grassTufts.png"
    pixels = bytearray(SIZE * SIZE * 4)
    rng = random.Random(7)
    for column in range(TUFTS):
        drawTuft(pixels, column, rng)
    writePng(path, pixels)
    print(f"wrote {path}")


if __name__ == "__main__":
    main()
