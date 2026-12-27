#!/bin/sh
# Signs the native libraries an app carries among its resources (a hosted guest built with
# `rae build --target hosted --native --ios`, docs/hosted-target.md "On iOS"), with the identity
# Xcode signs the app with. iOS loads no unsigned code, and only code signed by the app's own team;
# Xcode signs the app itself after this, so the app's seal covers the signed libraries.
#
# Run by the app's Xcode build (gen-ios.sh adds it as a post-build step of the target): Xcode's
# build settings are in the environment. A build that does not sign (the simulator's) signs nothing.
set -eu
app="${TARGET_BUILD_DIR:?}/${WRAPPER_NAME:?}"
identity="${EXPANDED_CODE_SIGN_IDENTITY:-}"
if [ -z "$identity" ] || [ "${CODE_SIGNING_ALLOWED:-YES}" = "NO" ]; then
  exit 0
fi
find "$app" -type f \( -name '*.dylib' -o -name '*.so' \) | while IFS= read -r library; do
  codesign --force --sign "$identity" --timestamp=none "$library"
  echo "sign-bundled-code: signed ${library#"$app/"}"
done
