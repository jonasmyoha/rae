# Android libraries from Maven, without Gradle

Rae builds Android apps with the SDK's own tools (javac, d8, aapt2, `tools/android/gen-android.sh`)
and no Gradle. Some Android features exist only as Java libraries from Google's Maven repository,
each with its own dependencies: Firebase Cloud Messaging (lib/PushNotification) and the Play Billing
Library (packages/playBilling). `tools/android/maven/` does for them what Gradle would.

- **`resolve.py <group:artifact:version> <lock>`**, run by hand when a pinned version changes:
  reads the POMs from Google's Maven repository and Maven Central, follows the compile and runtime
  dependencies, keeps the highest version of each artifact, and writes the lock: one line per
  artifact, `group:artifact:version:aar|jar sha256`.
- **`combine.py <lock>...`**: one lock for an app that needs several (Firebase and a package): each
  artifact once, at the highest version any lock pins, so d8 never sees a class twice.
- **`fetch.sh <lock>`**: downloads each artifact, checks it against its sha256 (a mismatch stops the
  build), and unpacks it into `~/.cache/rae/android-maven/<hash of the lock>/` (`RAE_ANDROID_MAVEN_CACHE`):
  `jars/` (every class jar), `res/<n>/` (an AAR's resources), `manifests/<n>.xml` and
  `packages.txt` (the AARs' packages, for their R classes). A finished folder is reused.
- **`merge-manifest.py`**: the AARs' permissions, `<queries>`, activities, services, receivers,
  providers and meta-data merged into the app's manifest, `${applicationId}` replaced.

gen-android.sh gathers the locks an app needs: Firebase's (`tools/android/firebase/artifacts.lock`,
when the app uses lib/PushNotification and names its google-services.json) and the
`android/maven.lock` of each package whose header the app's C includes (a package's native
build copies it into its install folder). It combines and fetches them once, compiles the
libraries' resources as overlays, links their R classes (`aapt2 link --java --extra-packages`),
merges their manifests, puts their jars on the Java classpath and dexes them into the app. An app
that uses none builds as before.

A package that needs a Maven library: run `resolve.py` into `native/android/maven.lock`, and have
`native/build.sh` copy it to `$RAE_PACKAGE_INSTALL/android/maven.lock` (packages/playBilling is the
model).
