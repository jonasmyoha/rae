#!/usr/bin/env python3
"""The sample color tables of lib/ColorLutFiles' case, made from simple math (never a table taken
from a product): run it beside them to make them again.

  warm_9.cube, warm_9.3dl  the same 9-point table both ways: red lifted and raised a little,
                           blue lowered (r*1.08+0.02, g, b*0.9; clamped to 0..1)
  gamma_1d.cube            a 1D table of 256 points: each channel to the power 1/2.2
  shaper_9.cube            a 64-point shaper over 0..2 (each channel halved) before a 9-point
                           identity table: 0..2 in, 0..1 out
"""
import os

here = os.path.dirname(os.path.abspath(__file__))


def number(value):
    return "%.6f" % value


def warm(r, g, b):
    return (min(1.0, r * 1.08 + 0.02), g, b * 0.9)


def write(name, lines):
    with open(os.path.join(here, name), "w") as out:
        out.write("\n".join(lines) + "\n")


size = 9
last = size - 1
cube = ['TITLE "Warm sample"', "# made by makeLuts.py", "LUT_3D_SIZE %d" % size]
for b in range(size):
    for g in range(size):
        for r in range(size):
            cube.append(" ".join(number(v) for v in warm(r / last, g / last, b / last)))
write("warm_9.cube", cube)

# .3dl: a 10-bit input line, 12-bit colors, blue fastest
dl = ["# Warm sample, made by makeLuts.py", "3DMESH", "Mesh 10 12",
      " ".join(str(round(1023 * i / last)) for i in range(size))]
for r in range(size):
    for g in range(size):
        for b in range(size):
            dl.append(" ".join(str(round(v * 4095)) for v in warm(r / last, g / last, b / last)))
write("warm_9.3dl", dl)

points = 256
gamma = ['TITLE "Gamma 2.2 sample"', "# made by makeLuts.py", "LUT_1D_SIZE %d" % points]
for i in range(points):
    v = (i / (points - 1)) ** (1 / 2.2)
    gamma.append(" ".join(number(v) for _ in range(3)))
write("gamma_1d.cube", gamma)

shaper = ['TITLE "Shaper sample"', "# made by makeLuts.py", "LUT_1D_SIZE 64",
          "LUT_1D_INPUT_RANGE 0.0 2.0", "LUT_3D_SIZE %d" % size]
for i in range(64):
    v = (2.0 * i / 63) / 2.0
    shaper.append(" ".join(number(v) for _ in range(3)))
for b in range(size):
    for g in range(size):
        for r in range(size):
            shaper.append(" ".join(number(v) for v in (r / last, g / last, b / last)))
write("shaper_9.cube", shaper)
