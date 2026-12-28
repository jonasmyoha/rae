#!/bin/sh
# A Mac app bundle for a built Rae program (docs/app-links.md, "On the Mac"): Name.app with the
# program inside, an Info.plist (its bundle id and name, and a URL scheme the app opens, so
# lib/AppLinks gets a link like myapp://...), registered with Launch Services, so `open
# myapp://...` (a browser's link) starts the app or hands the link to it while it runs.
#
# The bundle's executable is a small launcher that changes to the program's working folder, sets
# its environment and runs the program inside the bundle (Contents/MacOS/): a program that reads
# its assets relative to its folder, or needs settings a terminal gave it, runs the same when
# Launch Services starts it from "/" with nothing set.
#
#   RAE_MACOS_PROGRAM=<built program>   required
#   RAE_MACOS_APP=<folder>/Name.app     where the bundle goes (required); made again each time
#   RAE_MACOS_BUNDLE_ID=com.example.app required
#   RAE_MACOS_NAME=<name>               default: the bundle's name
#   RAE_MACOS_SCHEME=<scheme>           a URL scheme the app opens (lowercase letters, digits, . + -)
#   RAE_MACOS_WORKDIR=<folder>          the program's working folder (default: Contents/Resources)
#   RAE_MACOS_ENV=<file>                NAME=value lines the launcher exports (no other shell)
#   RAE_MACOS_LOG=<file>                when not started from a terminal, its output goes here
#   RAE_MACOS_ICON=<file.icns>          the Dock's icon
#   RAE_MACOS_MICROPHONE_USAGE=<words>  why it listens (NSMicrophoneUsageDescription: lib/Speech)
#   RAE_MACOS_SPEECH_USAGE=<words>      why it recognizes speech (NSSpeechRecognitionUsageDescription)
#   RAE_MACOS_CAMERA_USAGE=<words>      why it uses the camera (NSCameraUsageDescription: lib/Camera)
set -eu
die() { echo "make-app: $*" >&2; exit 1; }
program="${RAE_MACOS_PROGRAM:-}"; app="${RAE_MACOS_APP:-}"; bundleId="${RAE_MACOS_BUNDLE_ID:-}"
[ -x "$program" ] || die "RAE_MACOS_PROGRAM=<a built program> (got '$program')"
case "$app" in *.app) ;; *) die "RAE_MACOS_APP=<folder>/Name.app (got '$app')" ;; esac
[ -n "$bundleId" ] || die "RAE_MACOS_BUNDLE_ID=com.example.app"
name="${RAE_MACOS_NAME:-$(basename "$app" .app)}"
scheme="${RAE_MACOS_SCHEME:-}"
case "$scheme" in *[!a-z0-9.+-]*) die "RAE_MACOS_SCHEME is lowercase letters, digits, . + -: $scheme" ;; esac
for text in "$name" "$bundleId"; do
  case "$text" in *'<'*|*'>'*|*'&'*|*'"'*) die "no < > & \" in a name or bundle id: $text" ;; esac
done
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
cp "$program" "$app/Contents/MacOS/program"
workdir="${RAE_MACOS_WORKDIR:-}"
# the launcher: the folder, the settings, the log, then the program (the same process: exec)
launcher="$app/Contents/MacOS/launcher"
{
  echo '#!/bin/sh'
  echo '# Made by Rae'"'"'s tools/macos/make-app.sh: runs the program in its folder with its settings'
  echo 'here=$(cd "$(dirname "$0")" && pwd)'
  if [ -n "$workdir" ]; then
    printf 'cd %s || exit 1\n' "'$(printf '%s' "$workdir" | sed "s/'/'\\\\''/g")'"
  else
    echo 'cd "$here/../Resources" || exit 1'
  fi
  if [ -n "${RAE_MACOS_ENV:-}" ]; then
    [ -f "$RAE_MACOS_ENV" ] || die "no RAE_MACOS_ENV file $RAE_MACOS_ENV"
    while IFS= read -r line; do
      case "$line" in ''|'#'*) continue ;; esac
      key=${line%%=*}; value=${line#*=}
      case "$key" in *[!A-Za-z0-9_]*|'') die "RAE_MACOS_ENV: not NAME=value: $line" ;; esac
      printf 'export %s=%s\n' "$key" "'$(printf '%s' "$value" | sed "s/'/'\\\\''/g")'"
    done < "$RAE_MACOS_ENV"
  fi
  if [ -n "${RAE_MACOS_LOG:-}" ]; then
    printf 'if [ ! -t 1 ]; then mkdir -p "$(dirname %s)"; exec >>%s 2>&1; fi\n' \
      "'${RAE_MACOS_LOG}'" "'${RAE_MACOS_LOG}'"
  fi
  echo 'exec "$here/program" "$@"'
} > "$launcher"
chmod 755 "$launcher"
icon=""
if [ -n "${RAE_MACOS_ICON:-}" ]; then
  cp "$RAE_MACOS_ICON" "$app/Contents/Resources/app.icns"
  icon="<key>CFBundleIconFile</key><string>app</string>"
fi
usages=""
for pair in "NSMicrophoneUsageDescription=${RAE_MACOS_MICROPHONE_USAGE:-}" "NSSpeechRecognitionUsageDescription=${RAE_MACOS_SPEECH_USAGE:-}" "NSCameraUsageDescription=${RAE_MACOS_CAMERA_USAGE:-}"; do
  key="${pair%%=*}"; words="${pair#*=}"
  [ -n "$words" ] || continue
  case "$words" in *'<'*|*'>'*|*'&'*) die "a purpose string may not contain < > &: $words" ;; esac
  usages="$usages<key>$key</key><string>$words</string>"
done
urls=""
if [ -n "$scheme" ]; then
  urls="<key>CFBundleURLTypes</key><array><dict><key>CFBundleURLName</key><string>$bundleId</string><key>CFBundleURLSchemes</key><array><string>$scheme</string></array></dict></array>"
fi
cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>$bundleId</string>
<key>CFBundleName</key><string>$name</string>
<key>CFBundleDisplayName</key><string>$name</string>
<key>CFBundleExecutable</key><string>launcher</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
<key>CFBundleShortVersionString</key><string>1.0</string>
<key>NSHighResolutionCapable</key><true/>
$icon$urls$usages
</dict></plist>
PLIST
plutil -lint -s "$app/Contents/Info.plist" || die "the Info.plist does not read"
# signed for this Mac alone (ad hoc), so the system runs the copied program
codesign --force --sign - "$app/Contents/MacOS/program" >/dev/null 2>&1 || true
codesign --force --sign - "$app" >/dev/null 2>&1 || true
lsregister=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
"$lsregister" -f "$app" || die "Launch Services did not register $app"
echo "make-app: $app ($bundleId${scheme:+, opens $scheme://})"
