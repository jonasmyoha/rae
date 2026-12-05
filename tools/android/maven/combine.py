#!/usr/bin/env python3
"""Combine lock files (resolve.py's) into one, for an app that needs several: Firebase for push
notifications and a package's own libraries (docs/android-maven.md). Each library appears once, at
the highest version any lock pins, so d8 never sees two copies of a class.

    python3 -I tools/android/maven/combine.py <lock>... > combined.lock
"""
import re
import sys


def versionKey(version):
    return [int(part) if part.isdigit() else -1 for part in re.split(r"[.-]", version)]


chosen = {}
for path in sys.argv[1:]:
    for line in open(path):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        coordinate, digest = line.split()
        group, artifact, version, kind = coordinate.split(":")
        key = (group, artifact)
        if key not in chosen or versionKey(version) > versionKey(chosen[key][0]):
            chosen[key] = (version, kind, digest)
print("# combined by combine.py: " + " ".join(sys.argv[1:]))
for (group, artifact), (version, kind, digest) in sorted(chosen.items()):
    print(f"{group}:{artifact}:{version}:{kind} {digest}")
