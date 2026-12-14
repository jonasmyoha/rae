#!/bin/sh
# Is the WAMR library at <install> (default $RAE_WAMR, else ~/.cache/rae/wamr/install) built from
# this checkout's glue? tools/wamr/build.sh keeps a copy of the files it built from in
# <install>/builtFrom; compiler/src/main.c (wamr_install_current) makes the same comparison when
# `rae` links a program that imports wasm. Exit 0 when every file is the same; otherwise print
# what to run and exit 1. A missing library is the caller's to report (exit 0 here).
#
# usage: sh tools/wamr/check-install.sh [<install>]
HERE="$(cd "$(dirname "$0")" && pwd)"
INSTALL="${1:-${RAE_WAMR:-$HOME/.cache/rae/wamr/install}}"
[ -f "$INSTALL/lib/librae_wamr.a" ] || exit 0
for file in "$HERE/rae_wasm_glue.c" "$HERE/CMakeLists.txt" "$HERE/pin" "$HERE/signal-handler-once.patch" \
  "$HERE/../../compiler/runtime/runtime_wasm_embed.h"; do
  if ! cmp -s "$file" "$INSTALL/builtFrom/$(basename "$file")"; then
    rebuild="tools/wamr/build.sh"
    [ "$INSTALL" = "$HOME/.cache/rae/wamr/install" ] || rebuild="RAE_WAMR=$INSTALL tools/wamr/build.sh"
    echo "WAMR's glue changed: run $rebuild (the library at $INSTALL was built from another $(basename "$file"))" >&2
    exit 1
  fi
done
exit 0
