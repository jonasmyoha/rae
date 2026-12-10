#!/usr/bin/env python3
"""Markdown rows of the examples' profiler captures, one row an example (docs/ecs-refactor-perf.md).

    tools/perf-table.py <captures> [--after <captures>] [example ...]

Reads the captures tools/perf-examples.sh writes (<captures>/<example>-<run>.json and its
.allocs.txt) and summarizes each with tools/perf-frames.py. Each number is given per run, joined
with " / ": the frame time median and p95, the main thread's work a frame (median), the GPU's busy
time a frame, the allocations a frame (median); then the top three main-thread zones and the top
three allocation sites of the first run. With --after, a second table compares the medians of the
runs: before, after and the change in percent, the allocations in absolute numbers too. Without
examples, every example with a capture in <captures>. `--frame-zone 121_ui_editor=render` counts an
example's frames from that zone (an event-driven loop whose passes are not all frames)."""
import argparse
import os
import re
import statistics
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


FRAME_ZONES = {}


def summarize(path):
    """perf-frames.py's numbers for one capture, or None when it has too few frames"""
    command = [sys.executable, os.path.join(HERE, "perf-frames.py"), path]
    example = re.sub(r"-\d+\.json$", "", os.path.basename(path))
    if example in FRAME_ZONES:
        command += ["--frame-zone", FRAME_ZONES[example]]
    if os.path.exists(path + ".allocs.txt"):
        command += ["--allocs", path + ".allocs.txt"]
    result = subprocess.run(command, capture_output=True, text=True)
    text = result.stdout
    if result.returncode != 0 or "frames:" not in text:
        return None
    numbers = {}
    found = re.search(r"frames: (\d+), median ([\d.]+) ms, p95 ([\d.]+) ms", text)
    numbers["frames"] = int(found.group(1))
    numbers["median"] = float(found.group(2))
    numbers["p95"] = float(found.group(3))
    found = re.search(r"work ([\d.]+) ms, waiting ([\d.]+) ms", text)
    numbers["work"] = float(found.group(1)) if found else None
    found = re.search(r"GPU: busy ([\d.]+) ms", text)
    numbers["gpu"] = float(found.group(1)) if found else None
    found = re.search(r"allocations a frame: median (\d+), p95 (\d+)", text)
    numbers["allocations"] = int(found.group(1)) if found else None
    found = re.search(r"main thread zones \(median ms\): (.*)", text)
    numbers["zones"] = ", ".join(found.group(1).split(", ")[:3]) if found else ""
    found = re.search(r"allocation sites: (.*?)(?: \(\d+ allocations seen.*)?$", text, re.M)
    sites = found.group(1).split(", ")[:3] if found else []
    numbers["sites"] = ", ".join(re.sub(r"^rae_", "", site) for site in sites)
    return numbers


def runs(folder, example):
    paths = []
    run = 1
    while os.path.exists(os.path.join(folder, f"{example}-{run}.json")):
        paths.append(os.path.join(folder, f"{example}-{run}.json"))
        run += 1
    return [numbers for numbers in (summarize(path) for path in paths) if numbers]


def joined(values, digits):
    shown = ["-" if value is None else (f"{value:.{digits}f}" if digits else f"{value}") for value in values]
    return " / ".join(shown)


def middle(values):
    values = [value for value in values if value is not None]
    return statistics.median(values) if values else None


def examplesIn(folder):
    names = set()
    for name in os.listdir(folder):
        found = re.match(r"(.+)-\d+\.json$", name)
        if found:
            names.add(found.group(1))
    return sorted(names)


def table(folder, examples):
    print("| example | frames | frame median ms | frame p95 ms | main thread work ms | GPU busy ms "
          "| allocations a frame | top zones (ms) | top allocation sites |")
    print("|---|---|---|---|---|---|---|---|---|")
    for example in examples:
        measured = runs(folder, example)
        if not measured:
            print(f"| {example} | no capture | | | | | | | |")
            continue
        print(f"| {example} | {joined([m['frames'] for m in measured], 0)} "
              f"| {joined([m['median'] for m in measured], 1)} | {joined([m['p95'] for m in measured], 1)} "
              f"| {joined([m['work'] for m in measured], 1)} | {joined([m['gpu'] for m in measured], 1)} "
              f"| {joined([m['allocations'] for m in measured], 0)} | {measured[0]['zones']} "
              f"| {measured[0]['sites']} |")


def change(before, after):
    if before is None or after is None:
        return "-"
    if before == 0:
        return "-" if after == 0 else "new"
    return f"{100.0 * (after - before) / before:+.0f}%"


def comparison(beforeFolder, afterFolder, examples):
    print("| example | frame median ms | frame p95 ms | main thread work ms | GPU busy ms | allocations a frame |")
    print("|---|---|---|---|---|---|")
    for example in examples:
        before = runs(beforeFolder, example)
        after = runs(afterFolder, example)
        if not before or not after:
            print(f"| {example} | no capture | | | | |")
            continue
        cells = []
        for key, digits in (("median", 1), ("p95", 1), ("work", 1), ("gpu", 1), ("allocations", 0)):
            old = middle([m[key] for m in before])
            new = middle([m[key] for m in after])
            if old is None or new is None:
                cells.append("-")
                continue
            cells.append(f"{old:.{digits}f} → {new:.{digits}f} ({change(old, new)})")
        print(f"| {example} | " + " | ".join(cells) + " |")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("captures")
    parser.add_argument("--after", default="")
    parser.add_argument("--frame-zone", action="append", default=[])
    parser.add_argument("examples", nargs="*")
    args = parser.parse_args()
    for pair in args.frame_zone:
        example, _, zone = pair.partition("=")
        FRAME_ZONES[example] = zone
    examples = args.examples or examplesIn(args.captures)
    if args.after:
        comparison(args.captures, args.after, examples)
    else:
        table(args.captures, examples)
    return 0


if __name__ == "__main__":
    sys.exit(main())
