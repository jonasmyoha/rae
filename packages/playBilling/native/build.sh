#!/bin/bash
# Build the playBilling package's native part (docs/play-billing.md).
#
# `rae` runs this for a program that uses the package, once per version of it, with
# RAE_PACKAGE_INSTALL (where the result goes) and RAE_PACKAGE_CACHE (its folder for the rest).
#
#   - lib/libraeplaybilling.a: the stub (no Play here: nothing starts), for a program built for
#     this machine.
#   - include/rae_play_billing.h, and src/ (the sources an app build compiles itself: the stub for
#     iOS, the JNI glue and RaePlayBilling.java for Android).
#   - android/maven.lock: the Play Billing Library and what it depends on, pinned with their
#     sha256 (tools/android/maven/resolve.py), which tools/android/gen-android.sh downloads, checks
#     and builds into an app that uses this package.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
INSTALL="$RAE_PACKAGE_INSTALL"

rm -rf "${INSTALL:?}"
mkdir -p "$INSTALL/include" "$INSTALL/lib" "$INSTALL/src/java/org/rae/playbilling" "$INSTALL/android"
cp "$HERE/rae_play_billing.h" "$INSTALL/include/"
cp "$HERE/rae_play_billing.h" "$HERE/rae_play_billing_stub.c" "$HERE/rae_play_billing_android.c" "$INSTALL/src/"
cp "$HERE/java/org/rae/playbilling/RaePlayBilling.java" "$INSTALL/src/java/org/rae/playbilling/"
cp "$HERE/android/maven.lock" "$INSTALL/android/"
${CC:-cc} -O2 -c -I"$HERE" "$HERE/rae_play_billing_stub.c" -o "$INSTALL/lib/rae_play_billing_stub.o"
ar rcs "$INSTALL/lib/libraeplaybilling.a" "$INSTALL/lib/rae_play_billing_stub.o"
rm -f "$INSTALL/lib/rae_play_billing_stub.o"
echo "playBilling: the stub for this machine; the Android sources and maven.lock for an app build"
