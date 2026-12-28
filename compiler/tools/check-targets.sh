#!/bin/bash
# check-targets.sh (docs/platform-conditional-code.md §3.4): one pre-suite
# case. `rae build --check-targets` type-checks tests/checkTargets/Main.rae
# for every real (Os, Arch) target, so the `when` branches of lib/ that this
# machine never selects are still compiled somewhere and cannot rot. That
# entry must import every lib/ module that uses `when`: this script lists
# them and fails if one is missing. Seconds.
set -u
cd "$(dirname "$0")/.." || exit 1
BIN="${RAE_BIN:-bin/rae}"
ENTRY="tests/checkTargets/Main.rae"
missing=""
for file in $(find ../lib -name '*.rae' -type f | xargs grep -lE '^[[:space:]]*when [^#]* \{[[:space:]]*$' 2>/dev/null | sort); do
  module="${file#../lib/}"
  module="${module%.rae}"
  # a file of a module folder (the deepest PascalCase folder of its path) is that module
  module="$(printf '%s' "$module" | sed -E 's#^(.*/)?([A-Z][^/]*)/.*$#\1\2#')"
  if ! grep -qE "^(import|open) ${module}\$" "$ENTRY"; then
    missing="$missing $module"
  fi
done
if [ -n "$missing" ]; then
  echo "FAIL: check-targets — lib/ modules use \`when\` but $ENTRY does not import them:$missing"
  echo "    add an \`import\` for each to $ENTRY"
  exit 1
fi
OUT=$("$BIN" build --check-targets "$ENTRY" 2>&1)
status=$?
if [ $status -ne 0 ]; then
  echo "FAIL: check-targets"
  printf '%s\n' "$OUT" | sed 's/^/    /'
  exit 1
fi
# The runtime's C for Android at its oldest API (tools/android/env.sh's RAE_ANDROID_API default):
# bionic declares some POSIX calls only from a later API (posix_spawn_file_actions_addchdir_np
# from 34), so a call written for the host can break every Android build. A syntax-only compile
# with the NDK's clang finds it; without an NDK it is skipped and the line says so.
ANDROID_NOTE="the runtime for Android not checked (no NDK)"
ANDROID_SDK="${ANDROID_HOME:-}"
if [ -z "$ANDROID_SDK" ]; then
  for candidate in "$HOME/Library/Android/sdk" /opt/homebrew/share/android-commandlinetools "$HOME/Android/Sdk"; do
    if [ -d "$candidate/ndk" ]; then ANDROID_SDK=$candidate; break; fi
  done
fi
NDK="${RAE_ANDROID_NDK:-$(ls -d "$ANDROID_SDK"/ndk/* 2>/dev/null | sort -V | tail -1)}"
ANDROID_CC=$(ls "$NDK"/toolchains/llvm/prebuilt/*/bin/aarch64-linux-android28-clang 2>/dev/null | head -1)
if [ -n "$ANDROID_CC" ]; then
  ANDROID_OUT=$("$ANDROID_CC" -std=c11 -fsyntax-only -w -Iruntime runtime/rae_runtime.c 2>&1)
  if [ $? -ne 0 ]; then
    echo "FAIL: check-targets — the runtime does not compile for Android (API 28, $ANDROID_CC)"
    printf '%s\n' "$ANDROID_OUT" | grep -E 'error' | head -10 | sed 's/^/    /'
    exit 1
  fi
  ANDROID_NOTE="the runtime compiles for Android API 28"
fi
echo "PASS: check-targets ($(printf '%s\n' "$OUT" | tail -1 | sed 's/^checked //'), every lib/ module that uses \`when\`; $ANDROID_NOTE)"
