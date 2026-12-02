#!/bin/sh
# checks/androidTextureMemory on an Android device: builds and installs the app, runs it, and reads
# its GL mtrack (dumpsys meminfo) before the load and after it. wgpu's Vulkan allocator reserves
# 128 MB at a time, so 157 MB of images take at least 2 blocks (256 MB; a Mali-G57 measured 258).
# Passes when the growth is at most those 2 blocks and 64 MB more; a third block is the staging
# copies kept, as before 0.4.215 (386 MB).
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
sh tools/android/gen-android.sh checks/androidTextureMemory >/dev/null
adb install -r --no-incremental build/android/androidTextureMemory/androidTextureMemory.apk >/dev/null
package=com.rae.androidTextureMemory
adb shell am force-stop $package
adb shell am start -W -n $package/org.rae.app.RaeActivity --es raeEnv "'RAE_TEXTURE_CHECK_SECONDS=30'" >/dev/null 2>&1
pid=$(adb shell pidof $package | tr -d '\r')
glMb() { adb shell dumpsys meminfo "$pid" | awk '$1 == "GL" && $2 == "mtrack" { printf "%d", $3 / 1024 }'; }
sleep 6
before=$(glMb)
sleep 16
after=$(glMb)
adb shell am force-stop $package
growth=$((after - before))
echo "GL mtrack ${before} MB before the load, ${after} MB after: +${growth} MB for 157 MB of images"
if [ "$growth" -gt 320 ]; then
  echo "TEXTURE MEMORY FAILED: the load took a third 128 MB block: the staging copies were kept"
  exit 1
fi
echo "TEXTURE MEMORY OK"
