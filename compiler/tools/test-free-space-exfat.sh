#!/bin/bash
# test-free-space-exfat.sh — Sys.freeSpace on an external exFAT disk (macOS). Such a volume gives
# its capacity for important use as 0, so a program that checks for room before a large write
# refused on a disk with plenty free. freeSpace then takes the volume's available capacity, then
# statfs' free blocks. A tests/cases fixture cannot make and mount a disk, so this makes a 64 MB
# exFAT disk image (hdiutil), mounts it in a temporary folder, and checks that freeSpace there is
# what df says is free, and that the boot volume still gives a size. SKIP off macOS or without
# hdiutil. Prints PASS/FAIL lines; exits non-zero if any failed. Run from compiler/.
set -u
BIN="${RAE_BIN:-$PWD/bin/rae}"
[ -x "$BIN" ] || BIN="$PWD/bin/rae"
if [ "$(uname -s)" != "Darwin" ] || ! command -v hdiutil >/dev/null 2>&1; then
  echo "SKIP: free-space-exfat (macOS with hdiutil only)"
  exit 0
fi
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS: free-space-exfat/$1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL: free-space-exfat/$1 — $2"; }

WORK=$(mktemp -d)
MOUNT="$WORK/disk"
cleanup() {
  hdiutil detach "$MOUNT" -quiet -force >/dev/null 2>&1
  rm -rf "$WORK"
}
trap cleanup EXIT
mkdir -p "$MOUNT"
if ! perl -e 'alarm shift; exec @ARGV' 60 hdiutil create -size 64m -fs ExFAT -volname RaeExfat \
     -quiet "$WORK/disk.dmg" \
   || ! perl -e 'alarm shift; exec @ARGV' 60 hdiutil attach "$WORK/disk.dmg" -nobrowse \
     -mountpoint "$MOUNT" -quiet; then
  bad "image" "could not make or mount an exFAT disk image"
  echo "free-space-exfat: $PASS passed, $FAIL failed"
  exit 1
fi

cat > "$WORK/Main.rae" <<RAE
func main() {
  log("important {Sys.volumeCapacity(path: "$MOUNT", which: 0)}")
  log("free {Sys.freeSpace(path: "$MOUNT")}")
  log("boot {Sys.freeSpace(path: "/")}")
}
RAE
OUT=$(cd "$WORK" && perl -e 'alarm shift; exec @ARGV' 300 "$BIN" run Main.rae 2>&1 | grep -v '^@@')
IMPORTANT=$(printf '%s\n' "$OUT" | sed -n 's/^important //p')
FREE=$(printf '%s\n' "$OUT" | sed -n 's/^free //p')
BOOT=$(printf '%s\n' "$OUT" | sed -n 's/^boot //p')
DF=$(( $(df -k "$MOUNT" | tail -1 | awk '{print $4}') * 1024 ))

echo "free-space-exfat: important-use capacity $IMPORTANT, freeSpace $FREE, df $DF"
if [ -z "$FREE" ]; then
  bad "run" "the program did not run: $OUT"
else
  # df and freeSpace read the same volume a moment apart: they may differ by a few blocks
  DIFF=$(( FREE > DF ? FREE - DF : DF - FREE ))
  if [ "$FREE" -gt 0 ] && [ "$DIFF" -le 1048576 ]; then ok "exfat-disk"
  else bad "exfat-disk" "freeSpace $FREE, df says $DF"; fi
  if [ -n "$BOOT" ] && [ "$BOOT" -gt 0 ]; then ok "boot-volume"
  else bad "boot-volume" "freeSpace of / is ${BOOT:-nothing}"; fi
fi
echo "free-space-exfat: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
