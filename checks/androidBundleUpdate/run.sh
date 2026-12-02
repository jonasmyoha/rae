#!/bin/sh
# checks/androidBundleUpdate on an Android device: an APK with assets/old.txt, then one without it
# installed over the first. Passes when the first run finds old.txt and the second does not, and
# both find keep.txt.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
here="$root/checks/androidBundleUpdate"
package=com.rae.androidBundleUpdate
trap 'rm -f "$here/assets/old.txt"' EXIT
cd "$root"
found() {
  sh tools/android/gen-android.sh checks/androidBundleUpdate >/dev/null
  adb install -r --no-incremental build/android/androidBundleUpdate/androidBundleUpdate.apk >/dev/null
  adb shell am force-stop $package
  adb logcat -c
  adb shell am start -n $package/org.rae.app.RaeActivity >/dev/null 2>&1 || true
  line=""
  for i in 1 2 3 4 5 6 7 8 9 10; do
    line=$(adb logcat -d -s rae:I | grep "\[bundle\]" | tail -1 || true)
    [ -n "$line" ] && break
    sleep 1
  done
  adb shell am force-stop $package
  echo "$line" | sed 's/^.*\[bundle\]/[bundle]/'
}
printf 'a file only the first build has\n' > "$here/assets/old.txt"
first=$(found)
echo "with old.txt: $first"
rm -f "$here/assets/old.txt"
second=$(found)
echo "without it:   $second"
adb uninstall $package >/dev/null 2>&1 || true
case "$first" in *"keep.txt true, old.txt true"*) ;; *) echo "BUNDLE UPDATE FAILED: the first build's run did not find both files"; exit 1 ;; esac
case "$second" in *"keep.txt true, old.txt false"*) ;; *) echo "BUNDLE UPDATE FAILED: the second build's run still found old.txt (or lost keep.txt)"; exit 1 ;; esac
echo "BUNDLE UPDATE OK"
