# tools/android — running Rae on Android

A compiled Rae app (emit C → binary) builds for Android arm64 the way it does
for iOS (`tools/ios`): the emitted `app.c` and the amalgamated
`rae_runtime.c` compile with the NDK's clang into `libmain.so`, linked to
SDL3 (`libSDL3.so`, the window, input and the app lifecycle) and wgpu-native
(drawing through Vulkan). SDL's Java half (`org.libsdl.app.SDLActivity`) is
the activity. The files the app reads are packed into the APK's `assets/`.
No Gradle and no Android Studio: the APK is put together with the SDK's
command-line tools (`aapt2`, `d8`, `zipalign`, `apksigner`).

## One-time setup

1. **The SDK.** `ANDROID_HOME` names it. When unset, the scripts look in
   `~/Library/Android/sdk`, `/opt/homebrew/share/android-commandlinetools`
   (Homebrew: `brew install --cask android-commandlinetools`) and
   `~/Android/Sdk`. It needs these parts:

   ```sh
   sdkmanager --install "platform-tools" "build-tools;35.0.0" "platforms;android-35" "ndk;29.0.14206865"
   ```

   A JDK (`javac`, `keytool`; 17 or newer, e.g. `brew install openjdk@21`),
   `cmake` and `ninja` must be on the `PATH`.

2. **The dependencies**, built into `tools/android/deps/` (git-ignored; run
   the scripts again to remake them):

   ```sh
   sh tools/android/build-sdl3-android.sh   # SDL release-3.4.10 from source: libSDL3.so + its Java half
   sh tools/android/build-wgpu-android.sh   # wgpu-native's Android release, the pinned version
   ```

3. **Box3D**, for an app that uses physics (143 does): `tools/box3d/build.sh`
   once, as for the desktop. Its pinned sources compile into the app.

4. **A device or an emulator** that `adb devices` lists. A phone needs
   developer options and USB debugging on. For the emulator, an arm64 system
   image (`sdkmanager --install "system-images;android-35;google_apis;arm64-v8a"`,
   `avdmanager create avd -n rae -k "system-images;android-35;google_apis;arm64-v8a"`)
   started with the host GPU, so it has Vulkan:

   ```sh
   $ANDROID_HOME/emulator/emulator -avd rae -gpu host -no-snapshot -no-audio &
   ```

## Build and run one app

```sh
sh tools/android/gen-android.sh examples/143_walker_forest
sh tools/android/run-android.sh 143_walker_forest 60
```

`gen-android.sh` writes `build/android/<name>/<name>.apk` (about 12 MB for
143, a signed debug build). `run-android.sh` installs it, starts it, prints
its log, and stops it when the app ends by itself or after the given seconds,
so nothing is left running. The log is kept in `build/android/<name>/run.log`,
and a screenshot from just before the stop in `screen.png`.

Environment variables reach the app through the launch intent:

```sh
RAE_ANDROID_ENV="RAE_WALKER_PHYSICS_TEST=1" sh tools/android/run-android.sh 143_walker_forest 180
RAE_ANDROID_ENV="RAE_FRAME_TIMING=1" sh tools/android/run-android.sh 143_walker_forest 60
```

By hand, the same: `adb shell am start -n <package>/org.rae.app.RaeActivity
--es raeEnv "'RAE_X=1 RAE_Y=2'"`. The app's output is in logcat under the tag
`rae` (`adb logcat -s rae`).

`gen-android.sh` settings (environment variables): `RAE_ANDROID_PACKAGE` (the
application id, default `com.rae.<name>`), `RAE_ANDROID_NAME` (the label),
`RAE_ANDROID_ENTRY` (default `Main.rae` or `src/Main.rae`), `RAE_ANDROID_ICON`
(default the project's `appIcon.png`), `RAE_ANDROID_LAUNCH_IMAGE` (a PNG the
window shows from the tap until the app's first frame, as its launch theme's
background, on `RAE_ANDROID_LAUNCH_COLOR`; give it lib/Splash's picture),
`RAE_ANDROID_ORIENTATION`
(`any`, `landscape` or `portrait`), `RAE_ANDROID_VERSION` / `RAE_ANDROID_BUILD`,
`RAE_ANDROID_KEYSTORE` (default `~/.android/debug.keystore`, made when
missing), `RAE_ANDROID_API` (the oldest Android, default 28 = Android 9) and
`RAE_ANDROID_NDK`.

## How it works

- `rae build --emit-c --target-os android --target-arch arm64` emits the
  app's C for Android: `Target.os` is `Os.android` in it. The NDK builds
  Android's C on every desktop host, so this is not a check-only build.
- `tools/stage-app-assets.sh` (shared with `tools/ios`) stages the files the
  app reads at run time, each at the relative path the app names it by: the
  project's `assets/`, the stdlib's shared data (`lib/assets`, `lib/data`,
  `lib/app3d/scenes`, `lib/ui/fileBrowser/scenes`, the WGSL), and other examples' assets that the C names.
- `android_bootstrap.c` is the C entry SDL calls (`SDL_main`). The app's own
  `main` is compiled as `rae_android_app_main`. The bootstrap:
  1. sends stdout and stderr to logcat, and to `rae.log` in the app's external
     files folder, each line with its time, with the last runs' logs beside it
     (`tools/device_log.c`; the files are those of tools/ios/README.md, "The
     app's log"): logcat drops old lines. To get them:
     `adb pull /sdcard/Android/data/<package>/files/rae.previous.log`;
  2. sets the `raeEnv` variables;
  3. copies the APK's assets into the app's internal storage, once for each
     build of the APK (Rae reads files with `fopen`; an APK's assets are not
     files), and removes the files there that the new APK no longer has (since
     0.4.216: a file one build had, such as a server address, used to stay in
     the next; `checks/androidBundleUpdate/run.sh` checks it);
  4. changes into that folder.

  Then it runs the app, and it logs `@@RAE_APP_EXIT@@ code=N` when the app
  returns.
- The runtime makes the wgpu surface from the window's `ANativeWindow`
  (`runtime_gpu2d_platform.c`). Android destroys that window when the app
  goes to the background, so the surface is released then and made again
  when the app comes back. The lifecycle event watcher does this, and a
  check before every surface configure catches a window that is already
  gone.

## Status

- 143 runs in the emulator (API 35, arm64, Vulkan through the host GPU).
  It passes its physics self-test (`RAE_WALKER_PHYSICS_TEST=1`, exit code
  0). It draws the forest, the walker and the touch controls. It survives
  going to the home screen and back.
- In the emulator a frame takes about 80–120 ms. The emulator translates
  Vulkan to Metal, so this says nothing about a phone.
- On a phone: a Xiaomi Redmi Note 9 5G-class (M2007J22G, Android 10, Mali-G57) runs
  `checks/androidNetwork` (HTTP GETs on three `spawn thread` workers, POSTs on a fourth and a
  WebSocket on the main loop, a minute against `checks/androidNetwork/server.py` through
  `adb reverse tcp:8765 tcp:8765`): 26,538 requests answered and 544 of 544 echoes (0.4.213).
  Before 0.4.213 it aborted within seconds: Java ending a connection and Rae letting go of it
  could both free it, and bionic's FORTIFY stops a lock of the destroyed mutex.
- GPU memory: wgpu's Vulkan allocator reserves memory 128 MB at a time, and on that phone
  (Mali-G57) `dumpsys meminfo`'s GL mtrack counts what it reserved. The canvas flushes its image
  uploads every 16 MB (0.4.215), so a load of many images keeps no staging copies: 157 MB of
  images took 258 MB (two blocks) where they took 386 MB. Images of some sizes take more than
  their pixels there (520 x 520: three blocks for 157 MB; sides that are multiples of 128 take
  about their size): `checks/androidTextureMemory/measure.sh` measures a load.
- `run-android.sh` installs with `--no-incremental`: on that phone adb's incremental install
  stalled at "Serving..." for good.
- A crash names its thread (`[rae crash] on thread requestLoop`): Android has no
  `backtrace()`, and a thread that calls into Java is renamed "Thread-N" there, so the runtime
  keeps the name Rae gave it (a `spawn thread`'s function, "rae spawn", "rae worker N").

## A release for Google Play: the App Bundle and the upload key

Google Play takes an Android App Bundle (`.aab`), signed with the app's upload key, and a new
build of an app already in Play must have a higher `versionCode`.

```sh
export RAE_ANDROID_KEYSTORE=$HOME/keys/upload.jks   # outside the repository
export RAE_ANDROID_KEY_ALIAS=upload
export RAE_ANDROID_STORE_PASSWORD=...               # the key's defaults to it
RAE_ANDROID_BUNDLE=1 RAE_ANDROID_BUILD=121 RAE_ANDROID_VERSION=1.21 sh tools/android/gen-android.sh <app>
```

- The APK and the bundle are both signed with that key: `apksigner` and `jarsigner` read the
  passwords from the environment by the variable's name (`env:RAE_ANDROID_STORE_PASSWORD`), so a
  password is never on a command line (`ps` shows every argument). A keystore named by
  `RAE_ANDROID_KEYSTORE` that is missing stops the build (only the default debug keystore is made
  when missing).
- `RAE_ANDROID_BUNDLE=1` also writes `build/android/<app>/<app>.aab`: `aapt2 link --proto-format`
  links the manifest, resources and assets again in the form bundletool takes; the base module
  (`manifest/`, `dex/`, `res/`, `resources.pb`, `assets/`, `lib/arm64-v8a/`) becomes the bundle
  with `bundletool build-bundle` (`brew install bundletool`, or `RAE_BUNDLETOOL`), and `jarsigner`
  signs it (SHA256withRSA). `meta.env` names it (`RAE_ANDROID_AAB`).
- `RAE_ANDROID_BUILD` is the `versionCode` (Play's number; it must grow) and
  `RAE_ANDROID_VERSION` the `versionName` people see.
- To try the bundle as Play would install it, on an emulator or a phone:

  ```sh
  bundletool validate --bundle=<app>.aab
  bundletool build-apks --bundle=<app>.aab --output=app.apks --local-testing \
    --ks=$RAE_ANDROID_KEYSTORE --ks-key-alias=upload --ks-pass=file:<a file with the password>
  bundletool install-apks --apks=app.apks
  ```

  Checked (0.4.231) with `examples/102_gpu2d_animated` and a fresh upload key: `bundletool
  validate` passes, the bundle and the APK carry the upload key's certificate, the bundle's
  manifest has the versionCode and versionName given, and `build-apks --local-testing` plus
  `install-apks` put a base APK and its arm64 split on the API 35 emulator, where the app starts
  (`am start -n <package>/org.rae.app.RaeActivity`) and draws.

## The whole screen, and the safe area

An app fills the whole screen, as on an iPhone (0.4.218). The window is fullscreen, so SDL keeps
the status and navigation bars hidden (sticky immersive: a swipe from an edge shows them for a
moment), and `RaeActivity` lets the app draw into the display cutout (the camera's hole or notch,
`LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES`). The safe area (`Gpu2d.safeTop` / `safeBottom` /
`safeLeft` / `safeRight`, ui/safeAreaSystem) is the cutout and the system bars while they show:
on an emulated tall cutout (Android 15, 1080 x 2400) top 126 px and 0 elsewhere. SDL's own safe
area counted the gesture areas too (the back swipe's edges, 78 px a side there), which cover
nothing, and before Android 11 it sent none; `RaeActivity`'s surface sends this one instead.

`RAE_ANDROID_SYSTEM_BARS` (gen-android.sh, 0.4.220) says which system bars show over the
whole-screen app; the app draws under them and the safe area keeps the UI clear of them:

- `hidden` (the default): none. A swipe up from the bottom edge (or down from the top) shows the
  bars for a few seconds; Home and Back are there then.
- `status`: the status bar (the clock, the battery), the navigation bar hidden as above. On a
  Redmi Note 9 5G: safe top 99 px, bottom 0.
- `shown`: both, as an iPhone shows its status bar and home indicator, so Home and Back are always
  there. On that Redmi: safe top 99, bottom 130 (its three-button bar).

`RAE_ANDROID_FULLSCREEN=0` keeps the older window, laid out between the bars.

A check run by adb can start the app with `--ez raeWake true` to turn the screen on and show it
over the lock screen (an app opened by a person never does it). MIUI does not allow it unless the
app may "show on the lock screen" in its settings.

## Links that open the app

`RAE_APP_LINKS` (`https` hosts and paths: verified app links) and
`RAE_APP_SCHEME` (a custom scheme) add intent filters to `RaeActivity`, the
app's activity (`java/org/rae/app/RaeActivity.java`), which passes the URL to
lib/AppLinks. docs/app-links.md lists the file the website must serve.

## Push notifications

An app that imports lib/PushNotification gets Firebase Cloud Messaging when it is built with
`RAE_ANDROID_GOOGLE_SERVICES=<its google-services.json>` (kept outside the repository). The
build downloads the pinned Firebase libraries once (`firebase/artifacts.lock`, through `maven/fetch.sh`: docs/android-maven.md)
and adds their classes, resources and manifests without Gradle. docs/push-notifications.md has the
rest.
