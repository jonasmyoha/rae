#!/bin/sh
# checks/androidClipScale on an Android device: the app draws its clips at render scale 1.5 for a
# minute while it is sent to the background (the settings app opened) and brought back 6 times, so
# its surface is lost and made again. Passes when the log has no wgpu error and no crash.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
package=com.rae.androidClipScale
sh tools/android/gen-android.sh checks/androidClipScale >/dev/null
adb install -r --no-incremental build/android/androidClipScale/androidClipScale.apk >/dev/null
adb shell am force-stop $package
adb logcat -c
adb shell am start -n $package/org.rae.app.RaeActivity --es raeEnv "'RAE_CLIP_CHECK_SECONDS=60'" >/dev/null 2>&1 || true
sleep 6
for round in 1 2 3 4 5 6; do
  adb shell am start -a android.settings.SETTINGS >/dev/null 2>&1 || true
  sleep 2
  adb shell am start -n $package/org.rae.app.RaeActivity >/dev/null 2>&1 || true
  sleep 5
done
sleep 10
log=$(adb logcat -d -s rae:I libc:F DEBUG:F)
adb shell am force-stop $package
adb uninstall $package >/dev/null 2>&1 || true
echo "$log" | grep -E "clip check|wgpu\] error|rae crash\] caught|not contained" | sed 's/^.*: //' | head -8
if echo "$log" | grep -qE "wgpu\] error|rae crash\] caught|not contained"; then
  echo "CLIP SCALE FAILED: a wgpu error or a crash"
  exit 1
fi
echo "CLIP SCALE OK"
