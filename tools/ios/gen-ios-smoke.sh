#!/bin/sh
# Smoke test of gen-ios.sh's bundle: what the app ships is exactly the
# project's assets now, never a file deleted since an earlier build.
#
#   sh tools/ios/gen-ios-smoke.sh
#
# It generates a throwaway project twice (no xcodebuild, no device, no
# signing): between the runs one asset is deleted from the project and an
# earlier build's .app holding it is faked. Checked after each run:
#   - the staging folder holds the project's assets and the stdlib's (the
#     Material icon atlas, a lib/assets picture), and nothing else of the
#     project's;
#   - a folder outside assets/ that the project's pack names (`assets: "assets
#     dist/assets"`) is staged at its own path, and one it does not name is not;
#     the same for an Android APK (gen-android.sh runs the same stager into
#     apk/assets);
#   - the generated project lists the deleted asset no more;
#   - the earlier build's .app is gone, so the next build assembles the
#     bundle from the current list;
#   - Info.plist gets NSLocalNetworkUsageDescription and NSBonjourServices
#     only when RAE_IOS_LOCAL_NETWORK_USAGE / RAE_IOS_BONJOUR_SERVICES ask,
#     and Bonjour without the text, or a malformed service type, is refused.
#   - the xcframeworks are linked by the slice of the project's SDK (CMake parses no
#     .xcframework's Info.plist), and ten configures in a row all finish;
#   - Info.plist gets NSLocationWhenInUseUsageDescription only when
#     RAE_IOS_LOCATION_USAGE asks, and an app without lib/Location does not
#     link CoreLocation.
# Needs the compiler and the two iOS xcframeworks, like gen-ios.sh.
set -eu

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$here/../.." && pwd)
build_name=genIosSmoke
gen="$root/build/ios/$build_name"
project=$(mktemp -d "${TMPDIR:-/tmp}/rae-gen-ios-smoke.XXXXXX")
trap 'rm -rf "$project" "$gen"' EXIT

mkdir -p "$project/assets/scenes"
cat > "$project/Main.rae" <<'EOF'
func main() {
  log("gen-ios smoke")
}
EOF
printf 'kept\n' > "$project/assets/scenes/Kept.raescene"
# a data document nested in folders of its own beside the scenes (lib/DataScene): staged like any asset
mkdir -p "$project/assets/data/levels"
printf '{ "type": "Data", "version": 1, "schema": "levels", "schemaVersion": 1, "data": {} }\n' \
  > "$project/assets/data/levels/Levels.raescene"
# a folder the app reads at run time outside assets/ (game proto4's dist/assets/layout), and one
# it does not name
mkdir -p "$project/dist/assets/layout" "$project/dist/other"
printf 'converted\n' > "$project/dist/assets/layout/Level.raescene"
printf 'not staged\n' > "$project/dist/other/notes.txt"
printf 'deleted\n' > "$project/assets/scenes/Deleted.raescene"

# A package with declared assets, and a folder it does not declare
package=$(mktemp -d "${TMPDIR:-/tmp}/rae-gen-ios-smoke-package.XXXXXX")
trap 'rm -rf "$project" "$gen" "$package"' EXIT
mkdir -p "$package/assets/deep" "$package/private"
printf 'hello\n' > "$package/assets/deep/hello.txt"
printf 'not staged\n' > "$package/private/secret.txt"
printf 'pack Tiny {\n  format: "raepack"\n  version: 1\n  meta: { version: "1.0.0" }\n  assets: "assets"\n}\n' > "$package/Tiny.raepack"
cat > "$project/App.raepack" <<EOF
pack App {
  format: "raepack"
  version: 1
  defaultTarget: compiled
  assets: "assets dist/assets"
  dependencies: { dep tiny: { path: "$package" } }
  targets: {
    target compiled: {
      label: "Compiled"
      entry: "Main.rae"
      sources: { source: { path: ".", emit: compiled } }
    }
  }
}
EOF

failures=0
check() {
  if eval "$2"; then
    echo "PASS: $1"
  else
    echo "FAIL: $1"
    failures=$((failures + 1))
  fi
}

generate() {
  RAE_IOS_BUILD_NAME=$build_name sh "$here/gen-ios.sh" "$project" > "$gen.log" 2>&1 \
    || { cat "$gen.log" >&2; echo "FAIL: gen-ios.sh exited non-zero" >&2; exit 1; }
}

mkdir -p "$(dirname "$gen")"
generate
check "first run stages both assets" \
  '[ -f "$gen/bundle/assets/scenes/Kept.raescene" ] && [ -f "$gen/bundle/assets/scenes/Deleted.raescene" ]'
check "a folder the project's pack names is staged at its own path" \
  '[ -f "$gen/bundle/dist/assets/layout/Level.raescene" ]'
check "a folder the pack does not name is not staged" '[ ! -e "$gen/bundle/dist/other" ]'
apk="$project.apk"
sh "$root/tools/stage-app-assets.sh" "$project" "$gen/app.c" "$apk/assets"
check "the Android APK's assets have it at its own path too" \
  '[ -f "$apk/assets/dist/assets/layout/Level.raescene" ] && [ ! -e "$apk/assets/dist/other" ]'
check "a nested data document is staged in the bundle and the APK" \
  '[ -f "$gen/bundle/assets/data/levels/Levels.raescene" ] && [ -f "$apk/assets/assets/data/levels/Levels.raescene" ]'
rm -rf "$apk"
check "a package's declared assets are staged at packages/<name>/" \
  '[ -f "$gen/bundle/packages/tiny/assets/deep/hello.txt" ]'
check "what a package does not declare is not" \
  '[ ! -e "$gen/bundle/packages/tiny/private" ]'
check "the stdlib's icon atlas is staged" \
  '[ -f "$gen/bundle/lib/assets/fonts/MaterialIconsRound-Regular.mtsdf.json" ] && [ -f "$gen/bundle/lib/assets/fonts/MaterialIconsRound-Regular.mtsdf.png" ]'
check "a lib/assets picture is staged" '[ -f "$gen/bundle/lib/assets/grass/meadowTuft.png" ]'

# an earlier build's .app that still holds the asset, then the asset deleted
app="$gen/proj/Release-iphoneos/RaeApp.app"
mkdir -p "$app/assets/scenes"
printf 'deleted\n' > "$app/assets/scenes/Deleted.raescene"
rm "$project/assets/scenes/Deleted.raescene"
generate
check "the deleted asset is not staged" '[ ! -e "$gen/bundle/assets/scenes/Deleted.raescene" ]'
check "the kept asset is still staged" '[ -f "$gen/bundle/assets/scenes/Kept.raescene" ]'
check "the project no longer lists the deleted asset" '! grep -q "Deleted.raescene" "$gen/CMakeLists.txt"'
check "the earlier build's .app is removed" '[ ! -e "$app" ]'
# (Kept.raescene and the nested data document)
check "the staging holds no other project file" \
  '[ "$(find "$gen/bundle/assets" -type f | wc -l | tr -d " ")" = "2" ]'
check "no local network key unless asked" '! grep -q "NSLocalNetworkUsageDescription" "$gen/CMakeLists.txt"'
check "no Bonjour key unless asked" '! grep -q "NSBonjourServices" "$gen/CMakeLists.txt"'
check "no location key unless asked" '! grep -q "NSLocationWhenInUseUsageDescription" "$gen/CMakeLists.txt"'
check "CoreLocation is not linked by an app without lib/Location" '! grep -q "CoreLocation" "$gen/CMakeLists.txt"'
check "UserNotifications is not linked by an app without lib/LocalNotification" '! grep -q "UserNotifications" "$gen/CMakeLists.txt"'

# the local network permission, asked for
export RAE_IOS_LOCAL_NETWORK_USAGE="Sync talks to your Mac on this network."
export RAE_IOS_BONJOUR_SERVICES="_sumu._tcp _sumu._udp"
export RAE_IOS_LOCATION_USAGE="The weather is shown for where you are."
generate
unset RAE_IOS_LOCAL_NETWORK_USAGE RAE_IOS_BONJOUR_SERVICES RAE_IOS_LOCATION_USAGE
check "the location text is in Info.plist" \
  'grep -q "<key>NSLocationWhenInUseUsageDescription</key><string>The weather is shown for where you are.</string>" "$gen/CMakeLists.txt"'

check "the local network text is in Info.plist" \
  'grep -q "<key>NSLocalNetworkUsageDescription</key><string>Sync talks to your Mac on this network.</string>" "$gen/CMakeLists.txt"'
check "the Bonjour services are in Info.plist" \
  'grep -q "<key>NSBonjourServices</key><array><string>_sumu._tcp</string><string>_sumu._udp</string></array>" "$gen/CMakeLists.txt"'
check "Bonjour services without the text are refused" \
  '! RAE_IOS_BUILD_NAME=$build_name RAE_IOS_BONJOUR_SERVICES="_sumu._tcp" sh "$here/gen-ios.sh" "$project" > "$gen.log" 2>&1'
check "a malformed Bonjour type is refused" \
  '! RAE_IOS_BUILD_NAME=$build_name RAE_IOS_LOCAL_NETWORK_USAGE="x" RAE_IOS_BONJOUR_SERVICES="sumu" sh "$here/gen-ios.sh" "$project" > "$gen.log" 2>&1'
rm -f "$gen.log"

# The xcframeworks are linked by the slice of the project's SDK, so CMake parses no xcframework's
# Info.plist (its configure hung there now and then); and ten configures in a row, fresh and again,
# each finish within 120 s, for the device and the Simulator
check "the device project links the device slices, no .xcframework" \
  'grep -q "SDL3.xcframework/ios-arm64/libSDL3.a" "$gen/CMakeLists.txt" && grep -q "wgpu_native.xcframework/ios-arm64/libwgpu_native.a" "$gen/CMakeLists.txt" && ! grep -q "xcframework\"" "$gen/CMakeLists.txt"'
RAE_IOS_SDK=iphonesimulator generate
check "the Simulator project links the Simulator slices" \
  'grep -q "SDL3.xcframework/ios-arm64-simulator/libSDL3.a" "$gen/CMakeLists.txt" && ! grep -q "ios-arm64/Headers" "$gen/CMakeLists.txt"'
configured=0
for round in 1 2 3 4 5 6 7 8 9 10; do
  sdk=iphonesimulator
  [ $((round % 4)) -eq 0 ] && sdk=iphoneos
  # odd rounds start from no project, even ones configure the one there again
  [ $((round % 2)) -eq 1 ] && rm -rf "$gen/proj"
  if RAE_IOS_SDK=$sdk RAE_IOS_CONFIGURE_SECONDS=120 RAE_IOS_BUILD_NAME=$build_name \
    sh "$here/gen-ios.sh" "$project" > "$gen.log" 2>&1 && ! grep -q "trying once more" "$gen.log"; then
    configured=$((configured + 1))
  else
    cat "$gen.log" >&2
  fi
done
rm -f "$gen.log"
check "ten configures in a row finish, none stopped by the time limit ($configured of 10)" '[ "$configured" -eq 10 ]'

if [ "$failures" -gt 0 ]; then
  echo "gen-ios-smoke: $failures check(s) failed"
  exit 1
fi
echo "gen-ios-smoke: all checks passed"
