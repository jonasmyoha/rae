#!/usr/bin/env python3
"""Pack a folder of single PNGs into atlas pages and a JSON of named rects (docs/gpu2d-quality.md
"Many images"; lib/Atlas.rae draws a name).

    python3 tools/pack-atlas.py <folder of PNGs> <out folder> [--name atlas] [--max 2048]
        [--gutter 2] [--compress astc|astc,etc2]

Each PNG becomes a cell named by its file name without `.png` (a file in a subfolder is named
`sub/name`). The cells are packed on shelves, tallest first, into square power-of-two pages no
larger than --max; a cell's gutter (--gutter pixels on each side, 2 by default) repeats its edge
pixels, so a cell drawn smaller or larger than its pixels never filters in its neighbor's. Writes
<out>/<name>0.png, <name>1.png, ... and <out>/<name>.json:

    {"pages": ["atlas0.png"], "cells": {"gem": {"page": 0, "x": 2, "y": 2, "w": 64, "h": 64}}}

x, y, w, h are the cell's own pixels in its page (the gutter is outside them). With --compress the
pages are encoded by tools/compress-textures.sh beside them (.astc, .ktx2), which the 2D canvas
loads where the device takes them. Needs only Python's standard library: 8-bit and 16-bit PNGs of
every color type (gray, gray+alpha, RGB, RGBA, palette) are read; the pages are written as RGBA.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))


def read_png(path):
    """(width, height, rows of RGBA bytes) of a non-interlaced PNG"""
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: not a PNG")
    at = 8
    width = height = depth = color = interlace = 0
    palette = b""
    alphas = b""
    compressed = b""
    while at < len(data):
        length, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + length]
        at += 12 + length
        if kind == b"IHDR":
            width, height, depth, color, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            alphas = body
        elif kind == b"IDAT":
            compressed += body
        elif kind == b"IEND":
            break
    if interlace:
        raise ValueError(f"{path}: an interlaced PNG is not read; save it without interlacing")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[color]
    bits = depth * channels
    stride = (width * bits + 7) // 8
    step = max(1, bits // 8)
    raw = zlib.decompress(compressed)
    rows = []
    previous = bytearray(stride)
    at = 0
    for _ in range(height):
        kind = raw[at]
        line = bytearray(raw[at + 1:at + 1 + stride])
        at += 1 + stride
        for i in range(stride):
            left = line[i - step] if i >= step else 0
            up = previous[i]
            corner = previous[i - step] if i >= step else 0
            if kind == 1:
                line[i] = (line[i] + left) & 255
            elif kind == 2:
                line[i] = (line[i] + up) & 255
            elif kind == 3:
                line[i] = (line[i] + (left + up) // 2) & 255
            elif kind == 4:
                estimate = left + up - corner
                pa, pb, pc = abs(estimate - left), abs(estimate - up), abs(estimate - corner)
                guess = left if pa <= pb and pa <= pc else (up if pb <= pc else corner)
                line[i] = (line[i] + guess) & 255
        rows.append(bytes(line))
        previous = line
    out = []
    for line in rows:
        rgba = bytearray(width * 4)
        for x in range(width):
            if depth == 8:
                sample = line[x * channels:(x + 1) * channels]
            elif depth == 16:
                sample = bytes(line[(x * channels + c) * 2] for c in range(channels))
            else:
                # 1, 2 or 4 bits a sample: gray or a palette index
                per = 8 // depth
                value = (line[x // per] >> ((per - 1 - x % per) * depth)) & ((1 << depth) - 1)
                if color == 0:
                    value = value * 255 // ((1 << depth) - 1)
                sample = bytes([value])
            if color == 0:
                r = g = b = sample[0]
                a = 255
            elif color == 4:
                r = g = b = sample[0]
                a = sample[1]
            elif color == 2:
                r, g, b = sample[0], sample[1], sample[2]
                a = 255
            elif color == 6:
                r, g, b, a = sample[0], sample[1], sample[2], sample[3]
            else:
                index = sample[0]
                r, g, b = palette[index * 3:index * 3 + 3]
                a = alphas[index] if index < len(alphas) else 255
            rgba[x * 4:x * 4 + 4] = bytes((r, g, b, a))
        out.append(bytes(rgba))
    return width, height, out


def write_png(path, width, height, pixels):
    """an RGBA PNG of `pixels` (a bytearray of width * height * 4)"""
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        raw += pixels[y * width * 4:(y + 1) * width * 4]

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    data = b"\x89PNG\r\n\x1a\n"
    data += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    data += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    data += chunk(b"IEND", b"")
    with open(path, "wb") as handle:
        handle.write(data)


def find_pngs(folder):
    found = []
    for root, _, files in os.walk(folder):
        for name in sorted(files):
            if name.lower().endswith(".png"):
                path = os.path.join(root, name)
                cell = os.path.relpath(path, folder)[:-4].replace(os.sep, "/")
                found.append((cell, path))
    return sorted(found)


def pack_into(cells, order, gutter, side):
    """shelf packing into pages of `side`: [(page, x, y)] and each page's used extent"""
    places = [None] * len(cells)
    extents = []
    page = x = y = shelf = used = 0
    for i in order:
        _, w, h = cells[i]
        outer_w, outer_h = w + 2 * gutter, h + 2 * gutter
        if x + outer_w > side:
            x, y, shelf = 0, y + shelf, 0
        if y + outer_h > side:
            extents.append(used)
            page, x, y, shelf, used = page + 1, 0, 0, 0, 0
        places[i] = (page, x + gutter, y + gutter)
        x += outer_w
        shelf = max(shelf, outer_h)
        used = max(used, x, y + shelf)
    extents.append(used)
    return places, extents


def pack(cells, gutter, largest):
    """[(page, x, y)] for `cells` [(name, w, h)] in their order, and each page's side: shelves,
    tallest first, in the smallest square power-of-two page that holds them all, else in pages of
    `largest`; each page then as small a power of two as holds what is in it"""
    order = sorted(range(len(cells)), key=lambda i: (-cells[i][2], -cells[i][1], cells[i][0]))
    for name, w, h in cells:
        if w + 2 * gutter > largest or h + 2 * gutter > largest:
            raise ValueError(f"{name}: {w} x {h} does not fit a page of {largest} with its gutter")
    side = 16
    while True:
        places, extents = pack_into(cells, order, gutter, min(side, largest))
        if len(extents) == 1 or side >= largest:
            break
        side *= 2
    sides = []
    for extent in extents:
        size = 1
        while size < extent:
            size *= 2
        sides.append(size)
    return places, sides


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("folder")
    parser.add_argument("out")
    parser.add_argument("--name", default="atlas")
    parser.add_argument("--max", type=int, default=2048)
    parser.add_argument("--gutter", type=int, default=2)
    parser.add_argument("--compress", default="")
    args = parser.parse_args()
    pngs = find_pngs(args.folder)
    if not pngs:
        print(f"pack-atlas: no PNG in {args.folder}", file=sys.stderr)
        return 1
    images = [(name,) + read_png(path) for name, path in pngs]
    cells = [(name, w, h) for name, w, h, _ in images]
    places, sides = pack(cells, args.gutter, args.max)
    os.makedirs(args.out, exist_ok=True)
    pages = [bytearray(side * side * 4) for side in sides]
    record = {"pages": [f"{args.name}{i}.png" for i in range(len(sides))], "cells": {}}
    g = args.gutter
    for (name, w, h, rows), (page, px, py) in zip(images, places):
        side = sides[page]
        target = pages[page]
        # the cell and its gutter: each gutter pixel repeats the nearest edge pixel
        for oy in range(-g, h + g):
            sy = min(max(oy, 0), h - 1)
            row = rows[sy]
            for ox in range(-g, w + g):
                sx = min(max(ox, 0), w - 1)
                at = ((py + oy) * side + px + ox) * 4
                target[at:at + 4] = row[sx * 4:sx * 4 + 4]
        record["cells"][name] = {"page": page, "x": px, "y": py, "w": w, "h": h}
    for i, side in enumerate(sides):
        write_png(os.path.join(args.out, record["pages"][i]), side, side, pages[i])
    with open(os.path.join(args.out, f"{args.name}.json"), "w") as handle:
        json.dump(record, handle, indent=1, sort_keys=True)
        handle.write("\n")
    print(f"pack-atlas: {len(images)} images into {len(sides)} page(s) of {', '.join(str(s) for s in sides)} pixels")
    if args.compress:
        paths = [os.path.join(args.out, page) for page in record["pages"]]
        return subprocess.call(["sh", os.path.join(HERE, "compress-textures.sh")] + paths + ["--formats", args.compress])
    return 0


if __name__ == "__main__":
    sys.exit(main())
