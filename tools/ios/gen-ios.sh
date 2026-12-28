#!/bin/sh
# Generate an iOS Xcode project for ONE Rae example (#520; seed of the multi-target
# generator #521). Reuses the compiler's `--emit-c`, links the two iOS xcframeworks
# (build them first: build-wgpu-ios.sh, build-sdl3-ios.sh), bundles the example's
# assets preserving relative paths, and produces build/ios/<name>/RaeApp.xcodeproj
# (<name>: RAE_IOS_BUILD_NAME, default the project folder's name).
#
#   sh tools/ios/gen-ios.sh <project-dir> [bundle-id] [display-name]
#   e.g. sh tools/ios/gen-ios.sh examples/102_gpu2d_animated
#
# <project-dir> is an in-repo example (entry main.rae, assets read by repo-root
# path too) OR an out-of-tree game repo (entry src/main.rae, assets/ and lib/*
# read CWD-relative). Both are handled; RAE_IOS_ENTRY overrides the entry file.
#
# Then: open build/ios/<name>/proj/RaeApp.xcodeproj, pick your team (Signing &
# Capabilities → Automatic), select the device, and Run. (Signing needs you —
# it can't be scripted headlessly.)
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
# In the store, the shared builds of this version (tools/toolchain-prepare.sh)
[ ! -f "$root/.deps" ] || . "$root/.deps"
ex_arg=${1:?usage: gen-ios.sh <example-dir> [bundle-id] [name]}
if [ -d "$root/$ex_arg" ]; then
  ex_dir=$(CDPATH= cd -- "$root/$ex_arg" && pwd)
elif [ -d "$ex_arg" ]; then
  ex_dir=$(CDPATH= cd -- "$ex_arg" && pwd)
else
  echo "error: example dir not found: $ex_arg" >&2; exit 1
fi
name=$(basename "$ex_dir")
# The build folder's name, build/ios/<name> (RAE_IOS_BUILD_NAME, default the
# project folder's name): two projects whose folders share a generic name
# (`shell`, `app`) set it so they do not overwrite each other's Xcode project.
build_name=${RAE_IOS_BUILD_NAME:-$name}
case "$build_name" in
  ""|*/*|.|..) echo "error: RAE_IOS_BUILD_NAME must be one folder name, not '$build_name'" >&2; exit 1 ;;
esac
# Bundle id / display name: positional args win, else RAE_IOS_BUNDLE_ID /
# RAE_IOS_NAME (so run-ios.sh, which regenerates with no positionals, can still
# carry a project's chosen id), else a default derived from the dir name.
bundle_id=${2:-${RAE_IOS_BUNDLE_ID:-com.rae.$(printf '%s' "$name" | tr -cd 'a-zA-Z0-9')}}
disp=${3:-${RAE_IOS_NAME:-$name}}
# The orientations the app turns to (Info.plist): `any` (the default: portrait
# and both landscapes, phone and iPad — the app follows how the device is
# held), `portrait` (phone upright only, iPad either way up) or `landscape` (on
# its side only, either side up, phone and iPad), for an app designed for one
# shape. SDL follows the device within them; the window is resizable, so the
# app sees a resize and re-lays out.
# The oldest iOS the app runs on. 15.0 is the oldest current Xcode builds for
# (Xcode 27 refuses anything older); RAE_IOS_DEPLOYMENT_TARGET overrides it.
deployment_target=${RAE_IOS_DEPLOYMENT_TARGET:-15.0}
# The app icon: RAE_IOS_ICON names a square PNG, 1024x1024 and opaque (the App
# Store refuses alpha). It becomes the AppIcon set of an asset catalog, in the
# single-size form (Xcode makes every other size from it). Unset, the app has
# the system's blank icon.
icon=${RAE_IOS_ICON:-}
if [ -n "$icon" ] && [ ! -f "$icon" ]; then
  echo "error: RAE_IOS_ICON is not a file: $icon" >&2; exit 1
fi
# The launch screen: RAE_IOS_LAUNCH_IMAGE names a PNG (lib/Splash's picture), which iOS shows from
# the tap on the icon until the app's first frame, filling the screen (cropped to its shape, never
# stretched), on RAE_IOS_LAUNCH_COLOR (hex RRGGBB, default black) round it. Unset, the launch
# screen is black. iOS keeps an app's launch screen: a changed picture may show only after the app
# is deleted and installed again.
launch_image=${RAE_IOS_LAUNCH_IMAGE:-}
if [ -n "$launch_image" ] && [ ! -f "$launch_image" ]; then
  echo "error: RAE_IOS_LAUNCH_IMAGE is not a file: $launch_image" >&2; exit 1
fi
launch_color=${RAE_IOS_LAUNCH_COLOR:-000000}
printf '%s' "$launch_color" | grep -Eq '^[0-9A-Fa-f]{6}$' \
  || { echo "error: RAE_IOS_LAUNCH_COLOR is six hex digits (RRGGBB), not '$launch_color'" >&2; exit 1; }
# The version the App Store shows (CFBundleShortVersionString, e.g. 0.1.0) and
# the build number (CFBundleVersion), which must grow with every upload of the
# same version.
version=${RAE_IOS_VERSION:-1.0}
build_number=${RAE_IOS_BUILD:-1}
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+){0,2}$' \
  || { echo "error: RAE_IOS_VERSION is one to three numbers with dots, not '$version'" >&2; exit 1; }
printf '%s' "$build_number" | grep -Eq '^[0-9]+(\.[0-9]+){0,2}$' \
  || { echo "error: RAE_IOS_BUILD is one to three numbers with dots, not '$build_number'" >&2; exit 1; }
# RAE_IOS_EXEMPT_ENCRYPTION=1 declares that the app uses no encryption beyond
# what is exempt (none, or the system's HTTPS): ITSAppUsesNonExemptEncryption
# NO, so App Store Connect stops asking at every upload. The app's own call.
extra_plist=""
if [ "${RAE_IOS_EXEMPT_ENCRYPTION:-0}" = "1" ]; then
  extra_plist='<key>ITSAppUsesNonExemptEncryption</key><false/>'
fi
# What the log's first lines say is running (ios_bootstrap.c): the Rae that
# built the app, and the app's own commit (tools/app-commit.sh).
rae_version=$(sh "$root/tools/app-commit.sh" rae)
app_commit=$(sh "$root/tools/app-commit.sh" app "$ex_dir")
extra_plist="$extra_plist<key>RaeVersion</key><string>$rae_version</string>"
extra_plist="$extra_plist<key>RaeAppCommit</key><string>$app_commit</string>"
# RAE_IOS_HIGH_REFRESH=1 lets the app present above 60 Hz on a ProMotion
# iPhone (CADisableMinimumFrameDurationOnPhone): iOS otherwise holds every
# app to 60. Off by default (it costs battery); used to measure GPU headroom
# that a 60 Hz cap hides (forward-rae-4).
if [ "${RAE_IOS_HIGH_REFRESH:-0}" = "1" ]; then
  extra_plist="$extra_plist<key>CADisableMinimumFrameDurationOnPhone</key><true/>"
fi
# RAE_IOS_DISPLAY_LINK=0 builds the app without the CAMetalDisplayLink that
# paces its frames (runtime_gpu2d_ios_display_link.c), however it is launched:
# for an app that misbehaves with it (black frames every other frame and a GPU
# hang on one app on iOS 27, while another held 120 with it). On by default.
if [ "${RAE_IOS_DISPLAY_LINK:-1}" = "0" ]; then
  extra_plist="$extra_plist<key>RaeMetalDisplayLink</key><false/>"
fi
# Purpose strings. SDL3 links the camera (AVCaptureDevice), Bluetooth
# (CBCentralManager, for controllers) and microphone recording, and App Store
# Connect refuses a build whose binary references those without a purpose
# string in Info.plist (ITMS-90683): the build is dropped after upload and
# never reaches TestFlight. iOS shows one only if the app actually asks for
# that access. RAE_IOS_BLUETOOTH_USAGE / RAE_IOS_CAMERA_USAGE /
# RAE_IOS_MICROPHONE_USAGE word them for the app (plain text, no < & >).
bluetooth_usage=${RAE_IOS_BLUETOOTH_USAGE:-Bluetooth connects game controllers.}
camera_usage=${RAE_IOS_CAMERA_USAGE:-The camera is used only when you turn on a feature that needs it.}
microphone_usage=${RAE_IOS_MICROPHONE_USAGE:-The microphone is used only when you turn on a feature that needs it.}
for usage in "$bluetooth_usage" "$camera_usage" "$microphone_usage"; do
  case "$usage" in
    *'<'*|*'>'*|*'&'*|*'"'*) echo "error: a purpose string may not contain < > & or \": $usage" >&2; exit 1 ;;
  esac
done
extra_plist="$extra_plist<key>NSBluetoothAlwaysUsageDescription</key><string>$bluetooth_usage</string>"
extra_plist="$extra_plist<key>NSCameraUsageDescription</key><string>$camera_usage</string>"
extra_plist="$extra_plist<key>NSMicrophoneUsageDescription</key><string>$microphone_usage</string>"
# The local network (an address like 192.168.1.20 or a name like
# mymac.local): iOS refuses such a connection, without asking the person,
# unless Info.plist says why the app needs it. Written only when
# RAE_IOS_LOCAL_NETWORK_USAGE is set, so other apps are unchanged.
# RAE_IOS_BONJOUR_SERVICES lists the Bonjour service types the app browses or
# publishes, space-separated ("_sumu._tcp"); browsing asks the same question,
# so it needs the text too.
local_network_usage=${RAE_IOS_LOCAL_NETWORK_USAGE:-}
bonjour_services=${RAE_IOS_BONJOUR_SERVICES:-}
if [ -n "$local_network_usage" ]; then
  case "$local_network_usage" in
    *'<'*|*'>'*|*'&'*|*'"'*) echo "error: a purpose string may not contain < > & or \": $local_network_usage" >&2; exit 1 ;;
  esac
  extra_plist="$extra_plist<key>NSLocalNetworkUsageDescription</key><string>$local_network_usage</string>"
fi
if [ -n "$bonjour_services" ]; then
  if [ -z "$local_network_usage" ]; then
    echo "error: RAE_IOS_BONJOUR_SERVICES needs RAE_IOS_LOCAL_NETWORK_USAGE (iOS asks the person with that text)" >&2
    exit 1
  fi
  services=""
  for service in $bonjour_services; do
    case "$service" in
      _*._tcp|_*._udp) ;;
      *) echo "error: a Bonjour service type is written _name._tcp or _name._udp, not: $service" >&2; exit 1 ;;
    esac
    case "$service" in
      *[!A-Za-z0-9._-]*) echo "error: a Bonjour service type may hold only letters, digits, - and _: $service" >&2; exit 1 ;;
    esac
    services="$services<string>$service</string>"
  done
  extra_plist="$extra_plist<key>NSBonjourServices</key><array>$services</array>"
fi
# The privacy manifest (PrivacyInfo.xcprivacy): Rae's own by default, which
# declares what the runtime and SDL3 do; RAE_IOS_PRIVACY_MANIFEST replaces it.
privacy_manifest=${RAE_IOS_PRIVACY_MANIFEST:-$here/PrivacyInfo.xcprivacy}
[ -f "$privacy_manifest" ] || { echo "error: no privacy manifest at $privacy_manifest" >&2; exit 1; }
orientations=${RAE_IOS_ORIENTATIONS:-any}
portrait='<string>UIInterfaceOrientationPortrait</string>'
upsideDown='<string>UIInterfaceOrientationPortraitUpsideDown</string>'
landscape='<string>UIInterfaceOrientationLandscapeLeft</string><string>UIInterfaceOrientationLandscapeRight</string>'
case "$orientations" in
  portrait) phone_orientations="$portrait"; pad_orientations="$portrait$upsideDown" ;;
  landscape) phone_orientations="$landscape"; pad_orientations="$landscape" ;;
  any) phone_orientations="$portrait$upsideDown$landscape"; pad_orientations="$portrait$upsideDown$landscape" ;;
  *) echo "error: RAE_IOS_ORIENTATIONS is portrait, landscape or any, not '$orientations'" >&2; exit 1 ;;
esac

rae="$root/compiler/bin/rae"
runtime_dir="$root/compiler/runtime"
frameworks="$here/frameworks"
gen="$root/build/ios/$build_name"
# Entry: in-repo examples keep main.rae at the dir root; a game project that
# lives in its own repo (e.g. the game) keeps it at src/main.rae. Accept either,
# or an explicit RAE_IOS_ENTRY override.
entry=${RAE_IOS_ENTRY:-}
if [ -z "$entry" ]; then
  if [ -f "$ex_dir/src/main.rae" ]; then entry="$ex_dir/src/main.rae"
  else entry="$ex_dir/main.rae"; fi
fi

[ -x "$rae" ] || { echo "error: build the compiler first ($rae)" >&2; exit 1; }
[ -f "$entry" ] || { echo "error: no main.rae (looked at $ex_dir/src/main.rae and $ex_dir/main.rae)" >&2; exit 1; }
[ -d "$frameworks/SDL3.xcframework" ] || { echo "error: SDL3.xcframework missing — run tools/ios/build-sdl3-ios.sh" >&2; exit 1; }
[ -d "$frameworks/wgpu_native.xcframework" ] || { echo "error: wgpu_native.xcframework missing — run tools/ios/build-wgpu-ios.sh" >&2; exit 1; }

mkdir -p "$gen"

# 1. Emit the app C, then prepend <SDL3/SDL_main.h> so the generated `int main`
#    becomes SDL_main and SDL owns the iOS UIApplication entry.
echo "gen-ios: emitting C for $name..."
"$rae" build --entry "$entry" --project "$ex_dir" --out "$gen/app.c" --target compiled --emit-c --target-os ios --target-arch arm64
{ printf '#include <SDL3/SDL_main.h>\n'; cat "$gen/app.c"; } > "$gen/app_ios.c"

# Where the device is (lib/Location): iOS asks the person for it only with a
# purpose string in Info.plist (NSLocationWhenInUseUsageDescription), and App
# Store Connect refuses a build that uses Core Location without one. An app
# whose C includes the Location shim links CoreLocation and must set
# RAE_IOS_LOCATION_USAGE (plain text, no < & >: why it needs the location);
# the text is written whenever it is set.
location_usage=${RAE_IOS_LOCATION_USAGE:-}
location_link=""
if grep -q 'runtime_location_apple.h' "$gen/app.c"; then
  if [ -z "$location_usage" ]; then
    echo "error: the app uses lib/Location: set RAE_IOS_LOCATION_USAGE to the words iOS shows when it asks (why the app needs the location)" >&2
    exit 1
  fi
  location_link=' "-framework CoreLocation"'
fi
if [ -n "$location_usage" ]; then
  case "$location_usage" in
    *'<'*|*'>'*|*'&'*|*'"'*) echo "error: a purpose string may not contain < > & or \": $location_usage" >&2; exit 1 ;;
  esac
  extra_plist="$extra_plist<key>NSLocationWhenInUseUsageDescription</key><string>$location_usage</string>"
fi

# Speech recognition (lib/Speech, docs/speech.md): iOS ends an app that asks without
# NSSpeechRecognitionUsageDescription (and NSMicrophoneUsageDescription, written above), so an app
# whose C includes the shim must set RAE_IOS_SPEECH_USAGE (plain text: why it recognizes speech),
# and links Speech.
speech_usage=${RAE_IOS_SPEECH_USAGE:-}
speech_link=""
if grep -q 'runtime_speech_apple.h' "$gen/app.c"; then
  if [ -z "$speech_usage" ]; then
    echo "error: the app uses lib/Speech: set RAE_IOS_SPEECH_USAGE to the words iOS shows when it asks (why the app recognizes speech)" >&2
    exit 1
  fi
  speech_link=' "-framework Speech"'
fi
if [ -n "$speech_usage" ]; then
  case "$speech_usage" in
    *'<'*|*'>'*|*'&'*|*'"'*) echo "error: a purpose string may not contain < > & or \": $speech_usage" >&2; exit 1 ;;
  esac
  extra_plist="$extra_plist<key>NSSpeechRecognitionUsageDescription</key><string>$speech_usage</string>"
fi

# App Tracking Transparency (lib/AppTracking, docs/app-tracking.md): iOS ends an app
# that asks without NSUserTrackingUsageDescription, so an app whose C includes the shim
# must set RAE_IOS_TRACKING_USAGE (plain text: what the tracking is for), and links
# AppTrackingTransparency, AdSupport and StoreKit (SKAdNetwork).
tracking_usage=${RAE_IOS_TRACKING_USAGE:-}
tracking_link=""
if grep -q 'runtime_app_tracking_apple.h' "$gen/app.c"; then
  if [ -z "$tracking_usage" ]; then
    echo "error: the app uses lib/AppTracking: set RAE_IOS_TRACKING_USAGE to the words iOS shows when it asks (what the tracking is for)" >&2
    exit 1
  fi
  tracking_link=' "-framework AppTrackingTransparency" "-framework AdSupport" "-framework StoreKit"'
fi
if [ -n "$tracking_usage" ]; then
  case "$tracking_usage" in
    *'<'*|*'>'*|*'&'*|*'"'*) echo "error: a purpose string may not contain < > & or \": $tracking_usage" >&2; exit 1 ;;
  esac
  extra_plist="$extra_plist<key>NSUserTrackingUsageDescription</key><string>$tracking_usage</string>"
fi

# The Focus status (packages/audio's focusStatus, docs/audio-design.md §9.2):
# iOS ends an app that asks for it without this purpose string, so it is
# written when RAE_IOS_FOCUS_USAGE gives the words iOS shows when it asks.
focus_usage=${RAE_IOS_FOCUS_USAGE:-}
if [ -n "$focus_usage" ]; then
  case "$focus_usage" in
    *'<'*|*'>'*|*'&'*|*'"'*) echo "error: a purpose string may not contain < > & or \": $focus_usage" >&2; exit 1 ;;
  esac
  extra_plist="$extra_plist<key>NSFocusStatusUsageDescription</key><string>$focus_usage</string>"
fi

# Sound that goes on in the background (packages/audio's streams with the
# `music` intent, Now Playing and the lock screen's buttons, docs/audio-design.md
# §9.1): RAE_IOS_BACKGROUND_AUDIO=1 adds the `audio` background mode. Without
# it iOS stops the app's sound when it leaves the foreground.
if [ "${RAE_IOS_BACKGROUND_AUDIO:-}" = "1" ]; then
  extra_plist="$extra_plist<key>UIBackgroundModes</key><array><string>audio</string></array>"
fi

# Notifications at a later time (lib/LocalNotification): an app whose C includes the shim
# links UserNotifications. iOS needs no purpose string for them.
notification_link=""
if grep -q 'runtime_local_notification_apple.h\|runtime_push_notification.h' "$gen/app.c"; then
  notification_link=' "-framework UserNotifications"'
fi

# The links that open this app (docs/app-links.md). RAE_APP_LINKS lists hosts
# (host or host/path; iOS takes the paths from the website's
# apple-app-site-association, so only the host is used here): each becomes an
# applinks: associated domain in an entitlements file, a capability the team's
# App ID must allow. RAE_APP_SCHEME registers a custom scheme in Info.plist.
# RAE_IOS_COMMUNICATION_NOTIFICATIONS=1 adds the Communication Notifications
# capability (com.apple.developer.usernotifications.communication), which iOS
# wants before it tells an app whether a Focus is on (packages/audio's
# focusStatus, docs/audio-design.md §9.2). Both go in one entitlements file.
entitlements_line=""
entitlement_keys=""
if [ -n "${RAE_APP_LINKS:-}" ]; then
  domains=""
  for link in $RAE_APP_LINKS; do
    case "$link" in
      *'<'*|*'>'*|*'&'*|*'"'*|*://*) echo "error: an RAE_APP_LINKS entry is host or host/path, no scheme: $link" >&2; exit 1 ;;
    esac
    domains="$domains<string>applinks:${link%%/*}</string>"
  done
  entitlement_keys="$entitlement_keys<key>com.apple.developer.associated-domains</key><array>$domains</array>"
fi
# Push notifications (lib/PushNotification, docs/push-notifications.md): an app whose C
# includes the shim gets the aps-environment entitlement, a capability the team's App ID
# must allow. RAE_IOS_PUSH_ENVIRONMENT is development (the default, the sandbox APNs that a
# build run from Xcode talks to) or production (TestFlight and the App Store).
if grep -q 'runtime_push_notification.h' "$gen/app.c"; then
  push_environment="${RAE_IOS_PUSH_ENVIRONMENT:-development}"
  case "$push_environment" in
    development|production) ;;
    *) echo "error: RAE_IOS_PUSH_ENVIRONMENT is development or production: $push_environment" >&2; exit 1 ;;
  esac
  entitlement_keys="$entitlement_keys<key>aps-environment</key><string>$push_environment</string>"
fi
if [ "${RAE_IOS_COMMUNICATION_NOTIFICATIONS:-}" = "1" ]; then
  entitlement_keys="$entitlement_keys<key>com.apple.developer.usernotifications.communication</key><true/>"
fi
if [ -n "$entitlement_keys" ]; then
  cat > "$gen/RaeApp.entitlements" <<ENTITLEMENTS
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>$entitlement_keys</dict></plist>
ENTITLEMENTS
  entitlements_line="XCODE_ATTRIBUTE_CODE_SIGN_ENTITLEMENTS \"$gen/RaeApp.entitlements\""
fi
if [ -n "${RAE_APP_SCHEME:-}" ]; then
  case "$RAE_APP_SCHEME" in
    *[!a-z0-9.+-]*) echo "error: RAE_APP_SCHEME is lowercase letters, digits, . + -: $RAE_APP_SCHEME" >&2; exit 1 ;;
  esac
  extra_plist="$extra_plist<key>CFBundleURLTypes</key><array><dict><key>CFBundleURLName</key><string>$bundle_id</string><key>CFBundleURLSchemes</key><array><string>$RAE_APP_SCHEME</string></array></dict></array>"
fi

# 2. Stage the files the app reads at run time (tools/stage-app-assets.sh,
#    shared with tools/android): each at the relative path the app names it
#    by, so the reads resolve after the chdir shim.
stage="$gen/bundle"
sh "$root/tools/stage-app-assets.sh" "$ex_dir" "$gen/app.c" "$stage"

# Box3D (the C-library physics track, lib/box3d): on the desktop `rae` links
# the host's prebuilt libbox3d.a, which is no use on a device, so an app whose
# C includes box3d compiles the pinned Box3D sources (tools/box3d/build.sh's
# clone) and the Rae glue into the iOS target instead.
box3d_sources=""; box3d_includes=""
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
  echo "gen-ios: compiling Box3D $BOX3D_COMMIT from source into the app"
  for file in "$box3d_src"/src/*.c "$root/tools/box3d/rae_glue.c"; do
    box3d_sources="${box3d_sources}  \"$file\"\n"
  done
  box3d_includes="  \"$box3d_install/include\"\n  \"$box3d_src/src\"\n"
fi

wamr_install=""
if grep -q 'runtime_wasm_embed.h' "$gen/app.c"; then
  wamr_install=${RAE_WAMR:-${RAE_WAMR_CACHE:-$HOME/.cache/rae/wamr}/install}
  if [ ! -f "$wamr_install/lib/ios/librae_wamr.a" ]; then
    echo "error: this app imports wasm; run tools/wamr/build.sh first (builds WAMR for iOS)" >&2; exit 1
  fi
  sh "$(dirname "$0")/../wamr/check-install.sh" "$wamr_install" || exit 1
  echo "gen-ios: linking WAMR $(cat "$wamr_install/COMMIT") (fast interpreter) into the app"
fi
# WAMR (lib/wasm): an app whose C includes the glue header links the iOS
# builds of the fast interpreter tools/wamr/build.sh installed (interpreter
# only: iOS allows no JIT), the device's or the simulator's by SDK.
wamr_cmake=""
if [ -n "$wamr_install" ]; then
  wamr_cmake="set_property(TARGET \${APP} PROPERTY XCODE_ATTRIBUTE_LIBRARY_SEARCH_PATHS[sdk=iphoneos*] \"$wamr_install/lib/ios\")\n"
  wamr_cmake="${wamr_cmake}set_property(TARGET \${APP} PROPERTY XCODE_ATTRIBUTE_LIBRARY_SEARCH_PATHS[sdk=iphonesimulator*] \"$wamr_install/lib/ios-simulator\")\n"
  wamr_cmake="${wamr_cmake}target_link_libraries(\${APP} \"-lrae_wamr\")\n"
fi

# The packages with C (a `native` block, docs/toolchain-and-packages-decision.md): an app whose C
# includes a package's header compiles its sources into the app, with its options.
package_definitions=""
project_swift=""
package_lines=$(cd "$ex_dir" && "$rae" tree --native 2>/dev/null || true)
if [ -n "$package_lines" ]; then
  tab=$(printf '\t')
  while IFS="$tab" read -r package_name package_header package_install package_sources package_defines; do
    grep -q "$package_header" "$gen/app.c" || continue
    if [ -z "$package_sources" ]; then
      echo "error: package $package_name has no sourcesDevice, so it cannot build for a device" >&2
      exit 1
    fi
    echo "gen-ios: compiling package $package_name from source into the app"
    for package_source in $package_sources; do
      box3d_sources="${box3d_sources}  \"$package_install/$package_source\"\n"
      # A package's Swift (the storeKit package's glue over StoreKit 2, which has no C API):
      # the project compiles Swift too, and Xcode links the Swift runtime
      case "$package_source" in *.swift) project_swift=" Swift" ;; esac
    done
    box3d_includes="${box3d_includes}  \"$package_install/include\"\n"
    if [ -n "$package_defines" ]; then
      package_definitions="$package_definitions $(sed 's/-D//g' "$package_install/$package_defines")"
    fi
  done <<EOF
$package_lines
EOF
fi

asset_lines=""; pkg_lines=""
while IFS= read -r f; do
  [ -n "$f" ] || continue
  rel=${f#"$stage/"}; reldir=$(dirname "$rel")
  asset_lines="${asset_lines}  \"$f\"\n"
  pkg_lines="${pkg_lines}set_source_files_properties(\"$f\" PROPERTIES MACOSX_PACKAGE_LOCATION \"$reldir\")\n"
done <<EOF
$(find "$stage" -type f)
EOF

# The icon's asset catalog, compiled by Xcode's actool into the bundle (a
# RESOURCE of the target), named by ASSETCATALOG_COMPILER_APPICON_NAME.
# The privacy manifest goes to the bundle's root.
mkdir -p "$gen/privacy"
cp "$privacy_manifest" "$gen/privacy/PrivacyInfo.xcprivacy"
resources="$gen/privacy/PrivacyInfo.xcprivacy"
icon_source=""; icon_properties=""
catalog="$gen/Assets.xcassets"
rm -rf "$catalog"
if [ -n "$icon" ] || [ -n "$launch_image" ]; then
  mkdir -p "$catalog"
  printf '{ "info": { "author": "rae", "version": 1 } }\n' > "$catalog/Contents.json"
  icon_source="  \"$catalog\"\n"
  resources="$resources;$catalog"
fi
if [ -n "$icon" ]; then
  mkdir -p "$catalog/AppIcon.appiconset"
  cp "$icon" "$catalog/AppIcon.appiconset/AppIcon-1024.png"
  cat > "$catalog/AppIcon.appiconset/Contents.json" <<EOF
{
  "images": [
    { "filename": "AppIcon-1024.png", "idiom": "universal", "platform": "ios", "size": "1024x1024" }
  ],
  "info": { "author": "rae", "version": 1 }
}
EOF
  icon_properties="set_target_properties(\${APP} PROPERTIES
  XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME \"AppIcon\")\n"
fi

# The launch screen (RAE_IOS_LAUNCH_IMAGE): the picture as the catalog's LaunchImage, and a launch
# storyboard whose one image view fills the screen with it (Xcode compiles the storyboard). Without
# one the plist's empty UILaunchScreen stays (black; it also makes iOS draw at the device's native
# resolution, as a launch storyboard does).
launch_plist='<key>UILaunchScreen</key><dict/>'
if [ -n "$launch_image" ]; then
  mkdir -p "$catalog/LaunchImage.imageset"
  cp "$launch_image" "$catalog/LaunchImage.imageset/LaunchImage.png"
  cat > "$catalog/LaunchImage.imageset/Contents.json" <<EOF
{
  "images": [ { "filename": "LaunchImage.png", "idiom": "universal" } ],
  "info": { "author": "rae", "version": 1 }
}
EOF
  launch_width=$(sips -g pixelWidth "$launch_image" 2>/dev/null | awk '/pixelWidth/ {print $2}')
  launch_height=$(sips -g pixelHeight "$launch_image" 2>/dev/null | awk '/pixelHeight/ {print $2}')
  color=""
  for part in red:1 green:3 blue:5; do
    value=$(printf '%d' "0x$(printf '%s' "$launch_color" | cut -c${part#*:}-$((${part#*:} + 1)))")
    color="$color ${part%%:*}=\"$(awk -v v="$value" 'BEGIN { printf "%.4f", v / 255 }')\""
  done
  mkdir -p "$gen/launch"
  cat > "$gen/launch/LaunchScreen.storyboard" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<document type="com.apple.InterfaceBuilder3.CocoaTouch.Storyboard.XIB" version="3.0" toolsVersion="23504" targetRuntime="iOS.CocoaTouch" propertyAccessControl="none" useAutolayout="YES" launchScreen="YES" useTraitCollections="YES" useSafeAreas="YES" colorMatched="YES" initialViewController="rae-launch-vc">
  <device id="retina6_12" orientation="portrait" appearance="light"/>
  <dependencies>
    <plugIn identifier="com.apple.InterfaceBuilder.IBCocoaTouchPlugin" version="23506"/>
    <capability name="documents saved in the Xcode 8 format" minToolsVersion="8.0"/>
  </dependencies>
  <scenes>
    <scene sceneID="rae-launch-scene">
      <objects>
        <viewController id="rae-launch-vc" sceneMemberID="viewController">
          <view key="view" contentMode="scaleToFill" id="rae-launch-view">
            <rect key="frame" x="0.0" y="0.0" width="393" height="852"/>
            <autoresizingMask key="autoresizingMask" widthSizable="YES" heightSizable="YES"/>
            <subviews>
              <imageView clipsSubviews="YES" userInteractionEnabled="NO" contentMode="scaleAspectFill" image="LaunchImage" translatesAutoresizingMaskIntoConstraints="NO" id="rae-launch-image">
                <rect key="frame" x="0.0" y="0.0" width="393" height="852"/>
              </imageView>
            </subviews>
            <color key="backgroundColor" $color alpha="1" colorSpace="custom" customColorSpace="sRGB"/>
            <constraints>
              <constraint firstItem="rae-launch-image" firstAttribute="top" secondItem="rae-launch-view" secondAttribute="top" id="rae-launch-top"/>
              <constraint firstItem="rae-launch-image" firstAttribute="bottom" secondItem="rae-launch-view" secondAttribute="bottom" id="rae-launch-bottom"/>
              <constraint firstItem="rae-launch-image" firstAttribute="leading" secondItem="rae-launch-view" secondAttribute="leading" id="rae-launch-leading"/>
              <constraint firstItem="rae-launch-image" firstAttribute="trailing" secondItem="rae-launch-view" secondAttribute="trailing" id="rae-launch-trailing"/>
            </constraints>
          </view>
        </viewController>
        <placeholder placeholderIdentifier="IBFirstResponder" id="rae-launch-responder" sceneMemberID="firstResponder"/>
      </objects>
      <point key="canvasLocation" x="0" y="0"/>
    </scene>
  </scenes>
  <resources>
    <image name="LaunchImage" width="$launch_width" height="$launch_height"/>
  </resources>
</document>
EOF
  icon_source="$icon_source  \"$gen/launch/LaunchScreen.storyboard\"\n"
  resources="$resources;$gen/launch/LaunchScreen.storyboard"
  launch_plist='<key>UILaunchStoryboardName</key><string>LaunchScreen</string>'
fi

# The C options and definitions. With a Swift source they are limited to C and Objective-C (the
# Swift compiler takes neither `-w` nor the C definitions); without one they stay plain, so a
# project with no Swift is generated exactly as before.
if [ -n "$project_swift" ]; then
  swift_definitions=""
  for definition in $package_definitions; do swift_definitions="$swift_definitions;$definition"; done
  compile_settings="target_compile_definitions(\${APP} PRIVATE \"\$<\$<COMPILE_LANGUAGE:C,OBJC>:RAE_HAS_SDL3;RAE_HAS_WEBGPU$swift_definitions>\")\n"
  compile_settings="${compile_settings}target_compile_options(\${APP} PRIVATE \"\$<\$<COMPILE_LANGUAGE:C,OBJC>:-w;-ffp-contract=off;-g>\")"
else
  compile_settings="target_compile_definitions(\${APP} PRIVATE RAE_HAS_SDL3 RAE_HAS_WEBGPU $package_definitions)\n"
  compile_settings="${compile_settings}target_compile_options(\${APP} PRIVATE -w -ffp-contract=off -g)"
fi

# The SDK the project is for. RAE_IOS_SDK=iphonesimulator configures it for the iOS Simulator
# instead of a device; one project builds for one of the two. The xcframeworks are linked by the
# slice for that SDK (its static library and its headers), not as .xcframework: for a linked
# .xcframework CMake's configure parses its Info.plist (cmParseXcFrameworkPlist, a plutil child),
# and that configure hung now and then for good on game proto4's Simulator builds.
ios_sdk=${RAE_IOS_SDK:-iphoneos}
case "$ios_sdk" in
  iphoneos) ios_slice=ios-arm64 ;;
  iphonesimulator) ios_slice=ios-arm64-simulator ;;
  *) echo "error: RAE_IOS_SDK is iphoneos or iphonesimulator, not '$ios_sdk'" >&2; exit 1 ;;
esac
for slice_library in "$frameworks/SDL3.xcframework/$ios_slice/libSDL3.a" \
  "$frameworks/wgpu_native.xcframework/$ios_slice/libwgpu_native.a"; do
  [ -f "$slice_library" ] || { echo "error: $slice_library missing — run tools/ios/build-sdl3-ios.sh and build-wgpu-ios.sh" >&2; exit 1; }
done

# 3. Emit CMakeLists.
# OBJC as well as C: a package's device sources may be Objective-C (.m), as
# the audio package's are (miniaudio's iOS code and AVAudioSession); and Swift
# when one is Swift (the storeKit package's).
cat > "$gen/CMakeLists.txt" <<EOF
cmake_minimum_required(VERSION 3.28)
project(RaeApp C OBJC$project_swift)

set(APP RaeApp)
set(RAE_IOS_PHONE_ORIENTATIONS "$phone_orientations")
set(RAE_IOS_PAD_ORIENTATIONS "$pad_orientations")
set(RAE_IOS_EXTRA_PLIST "$extra_plist")
set(RAE_IOS_LAUNCH_PLIST "$launch_plist")
add_executable(\${APP} MACOSX_BUNDLE
  "$gen/app_ios.c"
  "$runtime_dir/rae_runtime.c"
  "$here/ios_bootstrap.c"
  "$root/tools/device_log.c"
  "$gen/privacy/PrivacyInfo.xcprivacy"
$(printf "%b" "$box3d_sources")$(printf "%b" "$icon_source")$(printf "%b" "$asset_lines"))

$(printf "%b" "${pkg_lines:-}")

$(printf "%b" "$compile_settings")
target_include_directories(\${APP} PRIVATE
  "$runtime_dir"
  "$frameworks/SDL3.xcframework/$ios_slice/Headers"
  "$frameworks/wgpu_native.xcframework/$ios_slice/Headers"
$(printf "%b" "$box3d_includes"))

target_link_libraries(\${APP}
  "$frameworks/SDL3.xcframework/$ios_slice/libSDL3.a"
  "$frameworks/wgpu_native.xcframework/$ios_slice/libwgpu_native.a"
  "-framework UIKit" "-framework Foundation" "-framework CoreFoundation"
  "-framework Metal" "-framework QuartzCore" "-framework CoreGraphics"
  "-framework ImageIO" "-framework CoreMotion" "-framework GameController" "-framework Network"
  "-framework AVFoundation" "-framework AudioToolbox" "-framework CoreHaptics"
  "-framework CoreText" "-framework UniformTypeIdentifiers"
  "-framework CoreBluetooth" "-framework CoreMedia" "-framework CoreVideo"
  "-framework OpenGLES" "-framework Security"$location_link$notification_link$tracking_link$speech_link)

# A real Info.plist (with UILaunchScreen for native resolution + portrait lock);
# CMake's INFOPLIST_KEY_* build settings do not apply to a MACOSX_BUNDLE target.
set_target_properties(\${APP} PROPERTIES
  MACOSX_BUNDLE_GUI_IDENTIFIER "$bundle_id"
  MACOSX_BUNDLE_BUNDLE_NAME "$disp"
  MACOSX_BUNDLE_INFO_PLIST "$here/Info.plist.in"
  MACOSX_BUNDLE_SHORT_VERSION_STRING "$version"
  MACOSX_BUNDLE_BUNDLE_VERSION "$build_number"
  RESOURCE "$resources"
  XCODE_ATTRIBUTE_MARKETING_VERSION "$version"
  XCODE_ATTRIBUTE_CURRENT_PROJECT_VERSION "$build_number"
  # An archive keeps the app only if it is installed into Applications
  XCODE_ATTRIBUTE_SKIP_INSTALL "NO"
  # Debug symbols beside the app, so crash reports (TestFlight's too) name
  # the functions
  XCODE_ATTRIBUTE_DEBUG_INFORMATION_FORMAT "dwarf-with-dsym"
  XCODE_ATTRIBUTE_GCC_GENERATE_DEBUGGING_SYMBOLS "YES"
  XCODE_ATTRIBUTE_INSTALL_PATH "\$(LOCAL_APPS_DIR)"
  XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "$bundle_id"
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
  XCODE_ATTRIBUTE_CODE_SIGN_STYLE "Automatic"
  $entitlements_line
  XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "$deployment_target"
  XCODE_ATTRIBUTE_SWIFT_VERSION "5.0")
$(printf "%b" "$icon_properties")
$(printf "%b" "$wamr_cmake")
# The native libraries among the app's files (a hosted guest's, --native --ios) are signed with
# the app's identity before Xcode signs the app (sign-bundled-code.sh)
add_custom_command(TARGET \${APP} POST_BUILD COMMAND /bin/sh "$here/sign-bundled-code.sh" VERBATIM)
EOF

# 4. Configure the Xcode project.
echo "gen-ios: configuring Xcode project..."
# Under a time limit (RAE_IOS_CONFIGURE_SECONDS, 300 by default; a configure takes seconds), tried
# once more when it runs out, so a hung configure cannot hold a build until its own timeout.
configure_seconds=${RAE_IOS_CONFIGURE_SECONDS:-300}
configure_project() {
  perl -e 'alarm shift; exec @ARGV' "$configure_seconds" cmake -S "$gen" -B "$gen/proj" -G Xcode \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT="$ios_sdk" \
    -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$deployment_target" >/dev/null
}
configure_status=0
configure_project || configure_status=$?
if [ "$configure_status" -eq 142 ]; then
  echo "gen-ios: the Xcode project's configure took more than ${configure_seconds} s and was stopped; trying once more" >&2
  configure_status=0
  configure_project || configure_status=$?
fi
if [ "$configure_status" -ne 0 ]; then
  if [ "$configure_status" -eq 142 ]; then
    echo "error: the Xcode project's configure (cmake -G Xcode in $gen/proj) took more than ${configure_seconds} s twice" >&2
  else
    echo "error: the Xcode project's configure (cmake -G Xcode in $gen/proj) failed" >&2
  fi
  exit 1
fi

# The .app an earlier build assembled. The staging folder above starts empty
# and the project lists exactly its files, but Xcode's copy of the resources
# into an existing .app only adds and updates: a file deleted from the
# project's assets since then stayed in every later build. Removing the
# bundle makes the next build assemble it from the current list (the object
# files stay, so it only copies, links and signs again). A link left by
# upload-ios.sh's archive is removed as a link.
for built_app in "$gen"/proj/*/RaeApp.app; do
  [ -e "$built_app" ] || [ -L "$built_app" ] || continue
  rm -rf "$built_app"
done

# 5. Metadata for run-ios.sh (bundle id, project, signed .app path).
cat > "$gen/meta.env" <<EOF
RAE_IOS_NAME="$name"
RAE_IOS_BUILD_NAME="$build_name"
RAE_IOS_BUNDLE_ID="$bundle_id"
RAE_IOS_PROJ="$gen/proj/RaeApp.xcodeproj"
RAE_IOS_APP="$gen/proj/Release-$ios_sdk/RaeApp.app"
RAE_IOS_SDK="$ios_sdk"
RAE_IOS_ARCHIVE="$gen/RaeApp.xcarchive"
EOF

echo ""
echo "gen-ios: project at $gen/proj/RaeApp.xcodeproj (meta: $gen/meta.env)"
run_env=""
[ "$build_name" = "$name" ] || run_env="RAE_IOS_BUILD_NAME=$build_name "
echo "  headless run: ${run_env}RAE_IOS_TEAM=<team> sh tools/ios/run-ios.sh $ex_dir"
echo "  or GUI: open '$gen/proj/RaeApp.xcodeproj'"
