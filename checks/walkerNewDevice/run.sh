#!/bin/sh
# checks/walkerNewDevice with its comparison: the check run twice, without and with the hang, and
# the two frames at its afterFrame compared. Passes when no pixel differs by more than 3 in any
# channel outside the fps and memory text at the top right (it differs between any two runs).
#   sh checks/walkerNewDevice/run.sh
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
out=$(mktemp -d -t walkerNewDevice_XXXXXX)
trap 'rm -rf "$out"' EXIT
mkdir -p "$out/still" "$out/lost"
# run <folder> <no hang: 1, or empty>
run() {
  perl -e 'alarm shift; exec @ARGV' 600 env RAE_CHECK_OUT="$1" WALKER_CHECK_NO_HANG="$2" \
    compiler/bin/rae run --target compiled --project checks/walkerNewDevice \
    checks/walkerNewDevice/Main.rae > "$1/log" 2>&1 || { tail -20 "$1/log"; exit 1; }
  grep -E 'PLAYED ON|frames, device' "$1/log"
}
echo "without the hang:"
run "$out/still" 1
echo "with the hang:"
run "$out/lost" ""
python3 - "$out/still/after.bmp" "$out/lost/after.bmp" <<'PY'
import struct, sys
a = open(sys.argv[1], 'rb').read()
b = open(sys.argv[2], 'rb').read()
if len(a) != len(b) or len(a) < 1000:
    print("FAIL: the two frames are missing or of different sizes")
    sys.exit(1)
off = struct.unpack('<I', a[10:14])[0]
width, height = struct.unpack('<ii', a[18:26])
differ = 0
for i in range(off, len(a), 4):
    if max(abs(a[i + k] - b[i + k]) for k in range(3)) > 3:
        pixel = (i - off) // 4
        x = pixel % width
        y = height - 1 - pixel // width
        if x >= width * 78 // 100 and y < height // 8:
            continue
        differ += 1
print(f"{differ} pixels differ by more than 3 between the frames without and with the loss")
if differ:
    print("FAIL: the frame after the loss is not the frame without it")
    sys.exit(1)
print("SAME FRAME: the walker kit drew it again on a new device after a loss")
PY
