#!/usr/bin/env python3
"""Measure the impostor test's pictures (tools/impostorTest/Main.rae) against the mesh's.

  compare.py folder [size ...]     needs numpy

For each drawing and size, over the six directions:
  outline  how much of the mesh's outline and the drawing's do not overlap (% of the mesh's area)
  color    the mean difference of the pixels inside both outlines (0-255, after a 2 pixel blur, so a
           detail that moved by a pixel counts little and a lost or doubled one counts)
  bright   how much lighter or darker the drawing is on the whole (0-255)
  sharp    its fine detail over the mesh's (1.00 the same, below 1 blurry, above 1 noisy)
"""
import os
import sys

import numpy as np


def picture(path):
    data = open(path, "rb").read()
    offset = int.from_bytes(data[10:14], "little")
    width = int.from_bytes(data[18:22], "little", signed=True)
    height = int.from_bytes(data[22:26], "little", signed=True)
    depth = int.from_bytes(data[28:30], "little") // 8
    stride = (width * depth + 3) // 4 * 4
    rows = np.frombuffer(data, np.uint8, stride * abs(height), offset).reshape(abs(height), stride)
    pixels = rows[:, : width * depth].reshape(abs(height), width, depth)[..., 2::-1].astype(np.float32)
    return pixels[::-1] if height > 0 else pixels


def blur(pixels):
    for axis in (0, 1):
        pixels = (np.roll(pixels, 1, axis) + 2 * pixels + np.roll(pixels, -1, axis)) / 4
    return pixels


def detail(pixels, mask):
    light = pixels.mean(-1)
    fine = light - blur(light)
    return float(np.sqrt((fine[mask] ** 2).mean()))


def above_ground(shape, size):
    """The rows the subject itself is in: its shadow, on the ground, is left out."""
    height = shape[0]
    rows = np.zeros(shape[:2], bool)
    rows[max(0, int(height / 2 - size * 0.75)) : int(height / 2 + size * 0.47)] = True
    return rows


def measure(folder, name, size, direction):
    mesh, empty, drawn = (picture(f"{folder}/{one}_{size}_{direction}.bmp") for one in ("mesh", "empty", name))
    rows = above_ground(mesh.shape, size)
    # the subject: where the picture is not the empty ground's
    outline = (np.abs(mesh - empty).max(-1) > 10) & rows
    shown = (np.abs(drawn - empty).max(-1) > 10) & rows
    both = outline & shown
    if not both.any():
        return 100.0, 255.0, 0.0, 0.0
    return (
        100.0 * (outline ^ shown).sum() / outline.sum(),
        float(np.abs(blur(blur(mesh)) - blur(blur(drawn)))[both].mean()),
        float((drawn - mesh)[both].mean()),
        detail(drawn, both) / max(detail(mesh, both), 0.001),
    )


def main():
    folder = sys.argv[1]
    files = [f[:-4].rsplit("_", 2) for f in os.listdir(folder) if f.endswith(".bmp")]
    sizes = [int(s) for s in sys.argv[2:]] or sorted({int(f[1]) for f in files}, reverse=True)
    names = sorted({f[0] for f in files} - {"mesh", "empty"})
    directions = sorted({f[2] for f in files})
    print(f"{'':14}{'pixels':>7}{'outline %':>11}{'color':>8}{'bright':>8}{'sharp':>7}")
    for name in names:
        for size in sizes:
            rows = np.array([measure(folder, name, size, d) for d in directions]).mean(0)
            print(f"{name:14}{size:7}{rows[0]:11.1f}{rows[1]:8.1f}{rows[2]:8.1f}{rows[3]:7.2f}")


main()
