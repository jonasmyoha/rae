#!/usr/bin/env python3
"""The check's 40 cells (checks/gpu2dAtlas): solid PNGs in five sizes, each its own color, written
to cells/ with tools/pack-atlas.py's PNG writer, and their colors to colors.json. Then pack them:

    python3 checks/gpu2dAtlas/makeCells.py
    python3 tools/pack-atlas.py checks/gpu2dAtlas/cells checks/gpu2dAtlas/pages
"""
import colorsys
import importlib.util
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("packAtlas", os.path.join(HERE, "..", "..", "tools", "pack-atlas.py"))
packAtlas = importlib.util.module_from_spec(spec)
spec.loader.exec_module(packAtlas)

sizes = [(24, 24), (32, 20), (16, 40), (40, 16), (28, 28)]
os.makedirs(os.path.join(HERE, "cells"), exist_ok=True)
colors = {}
for i in range(40):
    w, h = sizes[i % len(sizes)]
    r, g, b = colorsys.hsv_to_rgb((i * 0.618) % 1.0, 0.75 + 0.25 * (i % 2), 0.55 + 0.45 * ((i // 2) % 2))
    pixel = bytes((int(r * 255), int(g * 255), int(b * 255), 255))
    packAtlas.write_png(os.path.join(HERE, "cells", f"cell{i:02d}.png"), w, h, bytearray(pixel * (w * h)))
    colors[f"cell{i:02d}"] = [pixel[0], pixel[1], pixel[2]]
# each cell's color, for the check to compare its pixels with
with open(os.path.join(HERE, "colors.json"), "w") as handle:
    json.dump(colors, handle, indent=1, sort_keys=True)
    handle.write("\n")
print("40 cells written")
