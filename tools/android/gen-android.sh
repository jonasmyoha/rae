#!/bin/sh
# Build a signed debug APK of ONE compiled Rae app for Android arm64
# (tools/android/README.md). No Gradle and no Android Studio: the NDK's clang
# builds libmain.so, javac and d8 build SDL's Java half, aapt2 packs the
# manifest, the icon and the assets, and apksigner signs with the debug key.
#
#   sh tools/android/gen-android.sh <project-dir>
#   e.g. sh tools/android/gen-android.sh examples/143_walker_forest
#
# Writes build/android/<name>/<name>.apk and meta.env (for run-android.sh); with
# RAE_ANDROID_BUNDLE=1 also <name>.aab, the App Bundle Google Play takes.
# Needs tools/android/build-sdl3-android.sh and build-wgpu-android.sh run once.
#
# Settings, as environment variables:
#   RAE_ANDROID_PACKAGE   the application id (default com.rae.<name, letters
#                         and digits>, a leading digit prefixed with "app")
#   RAE_ANDROID_NAME      the label under the icon (default the dir name)
#   RAE_ANDROID_ENTRY     the entry file (default Main.rae or src/Main.rae)
#   RAE_ANDROID_ICON      a square PNG (default the project's appIcon.png)
#   RAE_ANDROID_LAUNCH_IMAGE  a PNG (lib/Splash's picture) the window shows from
#                         the tap on the icon until the app's first frame: the
#                         launch theme's window background, at its own pixels in
#                         the middle, on RAE_ANDROID_LAUNCH_COLOR (RRGGBB, default
#                         000000). Unset, the window is black until then
#   RAE_ANDROID_ORIENTATION  any (default) | landscape | portrait
#   RAE_ANDROID_PARTS     parts of the app's packages to add, by name: a
#                         package's android/parts/<name>/manifest.xml goes
#                         inside <application> and its res/ is compiled in
#                         (e.g. "midiLoopback": packages/audio's MIDI loopback
#                         device, for tests). A normal app names none.
#   RAE_ANDROID_PERMISSIONS  more permissions the app asks for, by their short
#                         names, separated by spaces (e.g. "RECORD_AUDIO" for
#                         packages/audio's recording); INTERNET and VIBRATE are
#                         always there
#   RAE_APP_LINKS / RAE_APP_SCHEME  the links that open the app (docs/app-links.md)
#   RAE_ANDROID_VERSION / RAE_ANDROID_BUILD  versionName / versionCode
#   RAE_ANDROID_GOOGLE_SERVICES  the app's google-services.json, for push
#                         notifications through Firebase (lib/PushNotification,
#                         docs/push-notifications.md); kept outside the repository.
#                         Without it an app using lib/PushNotification builds
#                         without Firebase, and registering answers false
#   RAE_ANDROID_KEYSTORE  the signing keystore (default ~/.android/debug.keystore,
#                         made when missing; password "android", alias
#                         androiddebugkey, as Android Studio's). For Google Play:
#                         the upload keystore, with
#   RAE_ANDROID_KEY_ALIAS its key's alias (default androiddebugkey)
#   RAE_ANDROID_STORE_PASSWORD / RAE_ANDROID_KEY_PASSWORD  the keystore's and the
#                         key's passwords (default "android"; the key's defaults to
#                         the keystore's). Read from the environment by apksigner
#                         and jarsigner themselves (env:NAME), so they are never on
#                         a command line a process listing shows
#   RAE_ANDROID_BUNDLE=1  also an Android App Bundle for Google Play,
#                         build/android/<name>/<name>.aab, signed with the same key
#                         (bundletool: $RAE_BUNDLETOOL, else `bundletool` on the
#                         PATH, `brew install bundletool`)
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
# In the store, the shared builds of this version (tools/toolchain-prepare.sh)
[ ! -f "$root/.deps" ] || . "$root/.deps"
. "$here/env.sh"
ex_arg=${1:?usage: gen-android.sh <project-dir>}
if [ -d "$root/$ex_arg" ]; then ex_dir=$(CDPATH= cd -- "$root/$ex_arg" && pwd)
elif [ -d "$ex_arg" ]; then ex_dir=$(CDPATH= cd -- "$ex_arg" && pwd)
else echo "error: project dir not found: $ex_arg" >&2; exit 1; fi
name=$(basename "$ex_dir")
default_package="com.rae.$(printf '%s' "$name" | tr -cd 'a-zA-Z0-9' | sed 's/^\([0-9]\)/app\1/')"
package=${RAE_ANDROID_PACKAGE:-$default_package}
label=${RAE_ANDROID_NAME:-$name}
version=${RAE_ANDROID_VERSION:-1.0}
build_number=${RAE_ANDROID_BUILD:-1}
case "${RAE_ANDROID_ORIENTATION:-any}" in
  any) orientation="fullUser" ;;
  landscape) orientation="sensorLandscape" ;;
  portrait) orientation="sensorPortrait" ;;
  *) echo "error: RAE_ANDROID_ORIENTATION is any, landscape or portrait" >&2; exit 1 ;;
esac
icon=${RAE_ANDROID_ICON:-$ex_dir/appIcon.png}
launch_image=${RAE_ANDROID_LAUNCH_IMAGE:-}
if [ -n "$launch_image" ] && [ ! -f "$launch_image" ]; then
  echo "error: RAE_ANDROID_LAUNCH_IMAGE is not a file: $launch_image" >&2; exit 1
fi
launch_color=${RAE_ANDROID_LAUNCH_COLOR:-000000}
printf '%s' "$launch_color" | grep -Eq '^[0-9A-Fa-f]{6}$' \
  || { echo "error: RAE_ANDROID_LAUNCH_COLOR is six hex digits (RRGGBB), not '$launch_color'" >&2; exit 1; }
entry=${RAE_ANDROID_ENTRY:-}
if [ -z "$entry" ]; then
  if [ -f "$ex_dir/src/Main.rae" ]; then entry="$ex_dir/src/Main.rae"; else entry="$ex_dir/Main.rae"; fi
fi
keystore=${RAE_ANDROID_KEYSTORE:-$HOME/.android/debug.keystore}
key_alias=${RAE_ANDROID_KEY_ALIAS:-androiddebugkey}
# the signers read the passwords from these variables by name (env:NAME)
export RAE_ANDROID_STORE_PASSWORD="${RAE_ANDROID_STORE_PASSWORD:-android}"
export RAE_ANDROID_KEY_PASSWORD="${RAE_ANDROID_KEY_PASSWORD:-$RAE_ANDROID_STORE_PASSWORD}"
bundle=${RAE_ANDROID_BUNDLE:-0}
bundletool=${RAE_BUNDLETOOL:-}
if [ "$bundle" = 1 ]; then
  [ -n "$bundletool" ] || bundletool=$(command -v bundletool || true)
  [ -n "$bundletool" ] || { echo "error: RAE_ANDROID_BUNDLE=1 needs bundletool (brew install bundletool, or RAE_BUNDLETOOL)" >&2; exit 1; }
  [ -f "$keystore" ] || [ -z "${RAE_ANDROID_KEYSTORE:-}" ] || { echo "error: no keystore $keystore" >&2; exit 1; }
fi

rae="$root/compiler/bin/rae"
runtime_dir="$root/compiler/runtime"
gen="$root/build/android/$name"
[ -x "$rae" ] || { echo "error: build the compiler first ($rae)" >&2; exit 1; }
[ -f "$entry" ] || { echo "error: no entry file $entry" >&2; exit 1; }
[ -f "$deps/sdl3/lib/libSDL3.so" ] || { echo "error: run tools/android/build-sdl3-android.sh first" >&2; exit 1; }
[ -f "$deps/wgpu/lib/libwgpu_native.a" ] || { echo "error: run tools/android/build-wgpu-android.sh first" >&2; exit 1; }
rm -rf "$gen"; mkdir -p "$gen/objects" "$gen/apk/lib/arm64-v8a" "$gen/classes"

# 1. The app's C, for Android
echo "gen-android: emitting C for $name..."
"$rae" build --entry "$entry" --project "$ex_dir" --out "$gen/app.c" --target compiled --emit-c \
  --target-os android --target-arch arm64

# 2. The files it reads at run time, in the APK's assets/, listed in
#    raeAssets.txt under a stamp of their names and contents (the launch
#    shim unpacks them once per stamp)
sh "$root/tools/stage-app-assets.sh" "$ex_dir" "$gen/app.c" "$gen/apk/assets"
(
  cd "$gen/apk/assets"
  files=$(find . -type f | sed 's|^\./||' | LC_ALL=C sort)
  stamp=$(printf '%s\n' "$files" | while IFS= read -r file; do [ -n "$file" ] && shasum "$file"; done | shasum | cut -c1-16)
  { echo "$stamp"; printf '%s\n' "$files"; } > raeAssets.txt
)
echo "gen-android: $(($(wc -l < "$gen/apk/assets/raeAssets.txt") - 1)) files to bundle"

# Push notifications (lib/PushNotification, docs/push-notifications.md): an app whose C
# includes the shim gets Firebase Cloud Messaging when RAE_ANDROID_GOOGLE_SERVICES names
# its google-services.json: the pinned libraries (tools/android/firebase/artifacts.lock),
# their resources and manifests, and the app's Firebase values as string resources.
firebase=""
# The Maven libraries the app needs: Firebase's lock, and each used package's android/maven.lock
# (packages/playBilling's Play Billing Library), combined into one set below (docs/android-maven.md)
maven_locks=""
if grep -q 'runtime_push_notification.h' "$gen/app.c"; then
  if [ -n "${RAE_ANDROID_GOOGLE_SERVICES:-}" ]; then
    [ -f "$RAE_ANDROID_GOOGLE_SERVICES" ] || { echo "error: no file $RAE_ANDROID_GOOGLE_SERVICES (RAE_ANDROID_GOOGLE_SERVICES)" >&2; exit 1; }
    echo "gen-android: push notifications through Firebase (tools/android/firebase/artifacts.lock)"
    firebase=1
  else
    echo "gen-android: note: this app uses lib/PushNotification; without RAE_ANDROID_GOOGLE_SERVICES it builds without Firebase"
  fi
fi

# 3. libmain.so: the app, the runtime, the launch shim (and Box3D, compiled
#    from its pinned sources when the app uses it), linked to libSDL3.so and
#    wgpu-native. Objects compile in parallel.
cflags="-std=c11 -fPIC -O2 -w -ffp-contract=off -g -DRAE_HAS_SDL3 -DRAE_HAS_WEBGPU
  -I$runtime_dir -I$deps/sdl3/include -I$deps/wgpu/include"
# The app fills the whole screen (0.4.218) and draws into the display cutout; the safe area keeps
# the UI clear of what covers it. RAE_ANDROID_SYSTEM_BARS says which system bars show over it:
#   hidden  (the default) none: sticky immersive, a swipe from an edge shows them for a moment
#   status  the status bar (the clock, the battery), the navigation bar hidden as above
#   shown   both, as an iPhone shows its status bar and home indicator: the app draws under them
# RAE_ANDROID_FULLSCREEN=0 keeps the older window, laid out between the bars.
case "${RAE_ANDROID_SYSTEM_BARS:-hidden}" in
  hidden) ;;
  status) cflags="$cflags -DRAE_ANDROID_SYSTEM_BARS=1" ;;
  shown) cflags="$cflags -DRAE_ANDROID_SYSTEM_BARS=2" ;;
  *) echo "error: RAE_ANDROID_SYSTEM_BARS is hidden, status or shown, not '$RAE_ANDROID_SYSTEM_BARS'" >&2; exit 1 ;;
esac
if [ "${RAE_ANDROID_FULLSCREEN:-1}" = "0" ]; then
  cflags="$cflags -DRAE_ANDROID_WINDOWED"
fi
sources="$gen/app.c $runtime_dir/rae_runtime.c $here/android_bootstrap.c $root/tools/device_log.c"
if grep -q 'box3d/box3d.h' "$gen/app.c"; then
  . "$root/tools/box3d/pin"
  box3d_cache=${RAE_BOX3D_CACHE:-$HOME/.cache/rae/box3d}
  box3d_install=${RAE_BOX3D:-$box3d_cache/install}
  box3d_src="$box3d_cache/src"
  if [ ! -d "$box3d_src/src" ] || [ ! -f "$box3d_install/include/box3d/rae_glue.h" ]; then
    echo "error: this app imports box3d; run tools/box3d/build.sh first (clones the pinned Box3D)" >&2; exit 1
  fi
  if [ "$(git -C "$box3d_src" rev-parse --short=7 HEAD)" != "$BOX3D_COMMIT" ]; then
    echo "error: $box3d_src is not at the Box3D pin $BOX3D_COMMIT; run tools/box3d/build.sh" >&2; exit 1
  fi
  echo "gen-android: compiling Box3D $BOX3D_COMMIT from source into the app"
  cflags="$cflags -I$box3d_install/include -I$box3d_src/src"
  sources="$sources $(ls "$box3d_src"/src/*.c | tr '\n' ' ') $root/tools/box3d/rae_glue.c"
fi
# The packages with C (a `native` block, docs/toolchain-and-packages-decision.md): an app whose C
# includes a package's header compiles its sources into the app, with its options. A package's
# `.java` sources (its Android half, as packages/audio's session) go with the app's Java instead.
package_java=""
package_installs=""
package_lines=$(cd "$ex_dir" && "$rae" tree --native-android 2>/dev/null || true)
if [ -n "$package_lines" ]; then
  tab=$(printf '\t')
  while IFS="$tab" read -r package_name package_header package_install package_sources package_defines; do
    grep -q "$package_header" "$gen/app.c" || continue
    if [ -z "$package_sources" ]; then
      echo "error: package $package_name has no sourcesDevice, so it cannot build for a device" >&2
      exit 1
    fi
    echo "gen-android: compiling package $package_name from source into the app"
    package_installs="$package_installs $package_install"
    cflags="$cflags -I$package_install/include"
    for package_source in $package_sources; do
      case "$package_source" in
        *.java) package_java="$package_java $package_install/$package_source" ;;
        *) sources="$sources $package_install/$package_source" ;;
      esac
    done
    if [ -n "$package_defines" ]; then
      cflags="$cflags $(cat "$package_install/$package_defines")"
    fi
    if [ -f "$package_install/android/maven.lock" ]; then
      maven_locks="$maven_locks $package_install/android/maven.lock"
    fi
  done <<EOF
$package_lines
EOF
fi
# One set of Maven libraries for the whole app: the locks combined (each library once, at the
# highest version any of them pins), downloaded, checked and unpacked once (tools/android/maven)
[ -z "$firebase" ] || maven_locks="$here/firebase/artifacts.lock $maven_locks"
maven=""
if [ -n "$(echo $maven_locks)" ]; then
  python3 -I "$here/maven/combine.py" $maven_locks > "$gen/maven.lock"
  maven=$(sh "$here/maven/fetch.sh" "$gen/maven.lock")
  echo "gen-android: $(grep -vc '^#' "$gen/maven.lock") Maven libraries ($maven)"
fi
echo "gen-android: compiling $(echo $sources | wc -w | tr -d ' ') C files (NDK $(basename "$ndk"), API $api)..."
jobs=$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)
export cc cflags gen
# shellcheck disable=SC2016
printf '%s\n' $sources | xargs -P "$jobs" -n 1 sh -c '
  source="$0"; object="$gen/objects/$(printf "%s" "$source" | shasum | cut -c1-12).o"
  extra=""; case "$source" in */app.c) extra="-Dmain=rae_android_app_main" ;; esac
  $cc $cflags $extra -c "$source" -o "$object" || { echo "gen-android: $source failed" >&2; exit 255; }'
"$cc" -shared -o "$gen/apk/lib/arm64-v8a/libmain.so" "$gen"/objects/*.o \
  -L"$deps/sdl3/lib" -lSDL3 "$deps/wgpu/lib/libwgpu_native.a" \
  -llog -landroid -lm -ldl -Wl,-z,max-page-size=16384 -Wl,--no-undefined -Wl,--build-id=sha1
cp "$deps/sdl3/lib/libSDL3.so" "$gen/apk/lib/arm64-v8a/"
"$toolchain/bin/llvm-strip" --strip-debug "$gen/apk/lib/arm64-v8a/libmain.so" -o "$gen/apk/lib/arm64-v8a/libmain.so.stripped"
mv "$gen/apk/lib/arm64-v8a/libmain.so.stripped" "$gen/apk/lib/arm64-v8a/libmain.so"
# (the unstripped objects stay in $gen/objects; ndk-stack -sym wants a
# library with symbols: link it again without the strip step)

# What the app's log says is running (android_bootstrap.c). Not in raeAssets.txt: a new commit
# alone is no reason to unpack the files again.
build_id=$("$toolchain/bin/llvm-readelf" -n "$gen/apk/lib/arm64-v8a/libmain.so" | sed -n 's/.*Build ID: //p' | head -1)
cat > "$gen/apk/assets/raeRun.txt" <<EOF
[run] app $label $version ($build_number), $package, commit $(sh "$root/tools/app-commit.sh" app "$ex_dir")
[run] libmain.so build id ${build_id:-unknown}
[run] Rae $(sh "$root/tools/app-commit.sh" rae)
EOF

# 4. The manifest and the icon, packed by aapt2 with the assets; and the
#    package parts the build names (RAE_ANDROID_PARTS): their manifest lines
#    and their compiled resources
part_manifest=""
part_resources=""
for part in ${RAE_ANDROID_PARTS:-}; do
  found_part=""
  for package_install in $package_installs; do
    part_dir="$package_install/android/parts/$part"
    [ -d "$part_dir" ] || continue
    found_part=1
    if [ -f "$part_dir/manifest.xml" ]; then
      part_manifest="$part_manifest
$(cat "$part_dir/manifest.xml")"
    fi
    if [ -d "$part_dir/res" ]; then
      "$build_tools/aapt2" compile -o "$gen/part-$part.zip" --dir "$part_dir/res"
      part_resources="$part_resources $gen/part-$part.zip"
    fi
  done
  [ -n "$found_part" ] || { echo "error: no package of this app has the Android part $part" >&2; exit 1; }
done
mkdir -p "$gen/res/mipmap"
icon_attribute=""
if [ -f "$icon" ]; then
  cp "$icon" "$gen/res/mipmap/ic_launcher.png"
  icon_attribute='android:icon="@mipmap/ic_launcher"'
fi
# The launch theme (RAE_ANDROID_LAUNCH_IMAGE): the activity's window background is the picture, so
# Android draws it at the tap, before the app's code runs; the app's first frame covers it
launch_theme='@android:style/Theme.NoTitleBar.Fullscreen'
if [ -n "$launch_image" ]; then
  mkdir -p "$gen/res/drawable-nodpi" "$gen/res/drawable" "$gen/res/values"
  cp "$launch_image" "$gen/res/drawable-nodpi/rae_launch_image.png"
  cat > "$gen/res/drawable/rae_launch.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<layer-list xmlns:android="http://schemas.android.com/apk/res/android">
  <item><color android:color="#FF$launch_color" /></item>
  <item><bitmap android:src="@drawable/rae_launch_image" android:gravity="center" /></item>
</layer-list>
EOF
  cat > "$gen/res/values/rae_launch.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<resources>
  <style name="RaeLaunch" parent="@android:style/Theme.NoTitleBar.Fullscreen">
    <item name="android:windowBackground">@drawable/rae_launch</item>
  </style>
</resources>
EOF
  launch_theme='@style/RaeLaunch'
fi
if [ -f "$icon" ] || [ -n "$launch_image" ]; then
  "$build_tools/aapt2" compile -o "$gen/resources.zip" --dir "$gen/res"
fi
# The links that open this app (docs/app-links.md): one verified https filter
# per RAE_APP_LINKS entry (host or host/pathPrefix), one for RAE_APP_SCHEME
link_filters=""
for link in ${RAE_APP_LINKS:-}; do
  case "$link" in
    *'<'*|*'>'*|*'&'*|*'"'*|*://*) echo "error: an RAE_APP_LINKS entry is host or host/path, no scheme: $link" >&2; exit 1 ;;
  esac
  link_host=${link%%/*}
  link_path=""
  case "$link" in */*) link_path=" android:pathPrefix=\"/${link#*/}\"" ;; esac
  link_filters="$link_filters
      <intent-filter android:autoVerify=\"true\">
        <action android:name=\"android.intent.action.VIEW\" />
        <category android:name=\"android.intent.category.DEFAULT\" />
        <category android:name=\"android.intent.category.BROWSABLE\" />
        <data android:scheme=\"https\" android:host=\"$link_host\"$link_path />
      </intent-filter>"
done
if [ -n "${RAE_APP_SCHEME:-}" ]; then
  case "$RAE_APP_SCHEME" in
    *[!a-z0-9.+-]*) echo "error: RAE_APP_SCHEME is lowercase letters, digits, . + -: $RAE_APP_SCHEME" >&2; exit 1 ;;
  esac
  link_filters="$link_filters
      <intent-filter>
        <action android:name=\"android.intent.action.VIEW\" />
        <category android:name=\"android.intent.category.DEFAULT\" />
        <category android:name=\"android.intent.category.BROWSABLE\" />
        <data android:scheme=\"$RAE_APP_SCHEME\" />
      </intent-filter>"
fi
extra_permissions=""
notification_receiver=""
# The notification question of Android 13 (lib/LocalNotification's ask), and the receiver that
# posts a scheduled one and arms them again after a reboot (RaeNotificationReceiver). Exact alarms
# are the app's choice: RAE_ANDROID_PERMISSIONS=SCHEDULE_EXACT_ALARM (Google Play asks why)
if grep -q 'runtime_local_notification_android.h' "$gen/app.c"; then
  extra_permissions="$extra_permissions
  <uses-permission android:name=\"android.permission.POST_NOTIFICATIONS\" />
  <uses-permission android:name=\"android.permission.RECEIVE_BOOT_COMPLETED\" />"
  notification_receiver='
    <receiver android:name="org.rae.app.RaeNotificationReceiver" android:exported="false">
      <intent-filter>
        <action android:name="android.intent.action.BOOT_COMPLETED" />
        <action android:name="android.intent.action.MY_PACKAGE_REPLACED" />
      </intent-filter>
    </receiver>'
fi
for permission in ${RAE_ANDROID_PERMISSIONS:-}; do
  case "$permission" in
    *[!A-Z_]*) echo "error: RAE_ANDROID_PERMISSIONS names are like RECORD_AUDIO: $permission" >&2; exit 1 ;;
  esac
  extra_permissions="$extra_permissions
  <uses-permission android:name=\"android.permission.$permission\" />"
done
cat > "$gen/AndroidManifest.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="$package"
    android:versionCode="$build_number"
    android:versionName="$version"
    android:installLocation="auto">
  <!-- wgpu draws through Vulkan 1.1 -->
  <uses-feature android:name="android.hardware.vulkan.version" android:version="0x401000" android:required="true" />
  <uses-feature android:name="android.hardware.touchscreen" android:required="false" />
  <uses-feature android:name="android.hardware.gamepad" android:required="false" />
  <uses-permission android:name="android.permission.INTERNET" />
  <uses-permission android:name="android.permission.VIBRATE" />$extra_permissions
  <application android:label="$label" $icon_attribute
      android:theme="$launch_theme"
      android:hardwareAccelerated="true"
      android:extractNativeLibs="true"
      android:enableOnBackInvokedCallback="false">
    <activity android:name="org.rae.app.RaeActivity"
        android:label="$label"
        android:alwaysRetainTaskState="true"
        android:launchMode="singleInstance"
        android:screenOrientation="$orientation"
        android:configChanges="layoutDirection|locale|grammaticalGender|fontScale|fontWeightAdjustment|orientation|uiMode|screenLayout|screenSize|smallestScreenSize|keyboard|keyboardHidden|navigation"
        android:preferMinimalPostProcessing="true"
        android:exported="true">
      <intent-filter>
        <action android:name="android.intent.action.MAIN" />
        <category android:name="android.intent.category.LAUNCHER" />
      </intent-filter>$link_filters
    </activity>$notification_receiver$part_manifest
  </application>
</manifest>
EOF
# The Maven libraries: their resources (overlays, so two may share a name), the R classes of their
# packages, their manifests merged in; with Firebase also the app's Firebase values and
# RaePushService taking the messages
maven_resources=""
if [ -n "$maven" ]; then
  mkdir -p "$gen/rjava"
fi
if [ -n "$firebase" ]; then
  mkdir -p "$gen/firebaseValues/values"
  python3 -I "$here/firebase/google-services-values.py" "$RAE_ANDROID_GOOGLE_SERVICES" "$package" \
    "$gen/firebaseValues/values/values.xml"
  "$build_tools/aapt2" compile -o "$gen/firebaseValues.zip" --dir "$gen/firebaseValues"
  maven_resources="$gen/firebaseValues.zip"
  push_service='    <service android:name="org.rae.app.push.RaePushService" android:exported="false">
      <intent-filter>
        <action android:name="com.google.firebase.MESSAGING_EVENT" />
      </intent-filter>
    </service>
  </application>'
  python3 -I -c 'import sys; path = sys.argv[1]; text = open(path).read(); open(path, "w").write(text.replace("  </application>", sys.argv[2], 1))' \
    "$gen/AndroidManifest.xml" "$push_service"
fi
if [ -n "$maven" ]; then
  for library_res in "$maven"/res/*; do
    [ -d "$library_res" ] || continue
    "$build_tools/aapt2" compile -o "$gen/maven-$(basename "$library_res").zip" --dir "$library_res"
    maven_resources="$maven_resources $gen/maven-$(basename "$library_res").zip"
  done
  python3 -I "$here/maven/merge-manifest.py" "$gen/AndroidManifest.xml" "$package" "$maven"/manifests/*.xml
fi
target_sdk=$(basename "$platform" | sed 's/android-//')
set -- -o "$gen/unsigned.apk" --manifest "$gen/AndroidManifest.xml" -I "$platform/android.jar" \
  --min-sdk-version "$api" --target-sdk-version "$target_sdk" -A "$gen/apk/assets"
[ -f "$gen/resources.zip" ] && set -- "$@" "$gen/resources.zip"
for part_zip in $part_resources; do set -- "$@" "$part_zip"; done
if [ -n "$maven" ]; then
  set -- "$@" --auto-add-overlay --java "$gen/rjava" --extra-packages "$(grep -v '^$' "$maven/packages.txt" | sort -u | paste -sd: -)"
  for maven_zip in $maven_resources; do set -- "$@" -R "$maven_zip"; done
fi
"$build_tools/aapt2" link "$@"
# The bundle's resources: the same link in the protobuf form bundletool takes
if [ "$bundle" = 1 ]; then
  shift 2
  "$build_tools/aapt2" link --proto-format -o "$gen/proto.zip" "$@"
fi
# 5. SDL's Java half (org.libsdl.app) and RaeActivity (the link that opened
#    the app, lib/AppLinks), compiled against the platform and turned into
#    classes.dex; with Firebase, its jars, the R classes of its libraries
#    (written by the link above) and RaePushService too, into classes*.dex
echo "gen-android: compiling SDL's Java half..."
{ find "$deps/sdl3/java" -name '*.java'; find "$here/java" -name '*.java'; printf '%s\n' $package_java
  if [ -n "$firebase" ]; then find "$here/firebase/java" -name '*.java'; fi
  if [ -n "$maven" ]; then find "$gen/rjava" -name '*.java'; fi; } \
  | grep -v '^$' > "$gen/javaSources.txt"
classpath="$platform/android.jar"
dex_inputs=""
if [ -n "$maven" ]; then
  for jar in "$maven"/jars/*.jar; do classpath="$classpath:$jar"; dex_inputs="$dex_inputs $jar"; done
fi
javac -nowarn -Xlint:none --release 11 -cp "$classpath" -d "$gen/classes" @"$gen/javaSources.txt" 2>&1 \
  | grep -v '^Note:' || true
"$build_tools/d8" --release --min-api "$api" --lib "$platform/android.jar" --output "$gen/apk" \
  $(find "$gen/classes" -name '*.class') $dex_inputs
(cd "$gen/apk" && zip -q -r "$gen/unsigned.apk" classes*.dex lib)

# 6. Aligned (16 KB pages, Android 15) and signed
"$build_tools/zipalign" -f -P 16 4 "$gen/unsigned.apk" "$gen/aligned.apk"
if [ ! -f "$keystore" ] && [ -n "${RAE_ANDROID_KEYSTORE:-}" ]; then
  # a keystore named but missing is never replaced by a new debug key
  echo "error: no keystore $keystore (RAE_ANDROID_KEYSTORE)" >&2; exit 1
fi
if [ ! -f "$keystore" ]; then
  mkdir -p "$(dirname "$keystore")"
  keytool -genkeypair -keystore "$keystore" -storepass android -keypass android -alias androiddebugkey \
    -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=Android Debug,O=Android,C=US" >/dev/null 2>&1
fi
"$build_tools/apksigner" sign --ks "$keystore" --ks-pass env:RAE_ANDROID_STORE_PASSWORD \
  --key-pass env:RAE_ANDROID_KEY_PASSWORD --ks-key-alias "$key_alias" --out "$gen/$name.apk" "$gen/aligned.apk"
rm -f "$gen/unsigned.apk" "$gen/aligned.apk"

# 7. The App Bundle (RAE_ANDROID_BUNDLE=1): the base module laid out as bundletool wants it
#    (manifest/, dex/, res/ and resources.pb from the protobuf link, assets/, lib/), built into
#    an .aab and signed with jarsigner (a bundle is a signed jar, not an APK)
aab=""
if [ "$bundle" = 1 ]; then
  echo "gen-android: building the App Bundle..."
  module="$gen/bundleModule"
  rm -rf "$module" "$gen/protoOut" "$gen/base.zip"
  mkdir -p "$module/manifest" "$module/dex" "$gen/protoOut"
  (cd "$gen/protoOut" && unzip -q "$gen/proto.zip")
  mv "$gen/protoOut/AndroidManifest.xml" "$module/manifest/"
  mv "$gen/protoOut/resources.pb" "$module/"
  [ ! -d "$gen/protoOut/res" ] || mv "$gen/protoOut/res" "$module/"
  [ ! -d "$gen/protoOut/assets" ] || mv "$gen/protoOut/assets" "$module/"
  cp "$gen"/apk/classes*.dex "$module/dex/"
  cp -R "$gen/apk/lib" "$module/lib"
  (cd "$module" && zip -q -r "$gen/base.zip" .)
  aab="$gen/$name.aab"
  "$bundletool" build-bundle --modules="$gen/base.zip" --output="$aab" --overwrite
  jarsigner -keystore "$keystore" -storepass:env RAE_ANDROID_STORE_PASSWORD \
    -keypass:env RAE_ANDROID_KEY_PASSWORD -sigalg SHA256withRSA -digestalg SHA-256 \
    "$aab" "$key_alias" >/dev/null
  rm -rf "$module" "$gen/protoOut" "$gen/proto.zip" "$gen/base.zip"
fi

cat > "$gen/meta.env" <<EOF
RAE_ANDROID_APP_NAME="$name"
RAE_ANDROID_APP_PACKAGE="$package"
RAE_ANDROID_APK="$gen/$name.apk"
RAE_ANDROID_AAB="$aab"
EOF
echo "gen-android: wrote $gen/$name.apk ($(du -h "$gen/$name.apk" | cut -f1 | tr -d ' '))"
[ -z "$aab" ] || echo "gen-android: wrote $aab ($(du -h "$aab" | cut -f1 | tr -d ' '))"
echo "  run it: sh tools/android/run-android.sh $name"
