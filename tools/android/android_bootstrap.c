/* Android launch shim (tools/android).
 *
 * SDLActivity (SDL's Java half) loads libSDL3.so and the app's libmain.so and
 * calls SDL_main on its own thread. The app's emitted C is compiled with
 * `-Dmain=rae_android_app_main`, so this file's SDL_main runs first:
 *
 *   1. stdout and stderr go to logcat (tag "rae", which has its own times): an
 *      Android app's stdout is /dev/null, and the app's log is how a run is
 *      read (`adb logcat -s rae`); and, each line with its time, to rae.log in
 *      the app's external files folder (tools/device_log.c), with the last
 *      runs' logs beside it: logcat drops old lines;
 *   2. the launch intent's "raeEnv" extra sets environment variables
 *      (`am start ... --es raeEnv "RAE_WALKER_PHYSICS_TEST=1 RAE_X=2"`), the
 *      way a desktop run sets them on the command line;
 *   3. the files the app reads (staged by tools/stage-app-assets.sh, packed
 *      into the APK's assets/) are copied to the app's internal storage once
 *      per APK: Rae reads files with fopen, and an APK's assets are not files.
 *      raeAssets.txt lists them; its first line is the bundle's stamp, and a
 *      copy is skipped when the stamp matches the last one. A new stamp also
 *      removes the files the new list does not name (a file an earlier APK
 *      had, such as a server address, is gone with it);
 *   4. the working directory becomes that copy, so every relative read
 *      ("assets/...", "lib/...") resolves as at the repo root;
 * then the app's main runs, and its exit code is logged as
 * "@@RAE_APP_EXIT@@ code=N" (what tools/android/run-android.sh waits for).
 */
#include "../device_log.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <android/log.h>
#include <jni.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ftw.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>

int rae_android_app_main(int argc, char** argv);

static void rae_android_logcat_line(const char* text) {
  __android_log_write(ANDROID_LOG_INFO, "rae", text);
}

static const char* rae_android_property(const char* name, char out[PROP_VALUE_MAX]) {
  if (__system_property_get(name, out) <= 0) snprintf(out, PROP_VALUE_MAX, "unknown");
  return out;
}

/* The external files folder (/sdcard/Android/data/<package>/files): adb reads
 * it without the app being debuggable. Internal storage without one. */
static void rae_android_start_log(void) {
  const char* folder = SDL_GetAndroidExternalStoragePath();
  if (!folder || !*folder || !device_log_start(folder, rae_android_logcat_line)) {
    device_log_start(SDL_GetAndroidInternalStoragePath(), rae_android_logcat_line);
  }
  /* What was built: gen-android.sh's lines, packed last into the APK */
  char lines[1024];
  size_t size = 0;
  char* built = (char*)SDL_LoadFile("raeRun.txt", &size);
  char maker[PROP_VALUE_MAX], model[PROP_VALUE_MAX], release[PROP_VALUE_MAX], build[PROP_VALUE_MAX];
  snprintf(lines, sizeof(lines), "%.*s[run] device %s %s, Android %s (%s), process %d\n",
           built ? (int)size : 0, built ? built : "", rae_android_property("ro.product.manufacturer", maker),
           rae_android_property("ro.product.model", model),
           rae_android_property("ro.build.version.release", release),
           rae_android_property("ro.build.id", build), (int)getpid());
  SDL_free(built);
  device_log_identity(lines);
}

/* The launch intent's "raeEnv" extra: KEY=VALUE pairs separated by spaces */
static void rae_android_env_from_intent(void) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  jobject activity = (jobject)SDL_GetAndroidActivity();
  if (!env || !activity) return;
  jclass activityClass = (*env)->GetObjectClass(env, activity);
  jmethodID getIntent = (*env)->GetMethodID(env, activityClass, "getIntent", "()Landroid/content/Intent;");
  jobject intent = getIntent ? (*env)->CallObjectMethod(env, activity, getIntent) : NULL;
  if (intent) {
    jclass intentClass = (*env)->GetObjectClass(env, intent);
    jmethodID getStringExtra = (*env)->GetMethodID(env, intentClass, "getStringExtra",
                                                   "(Ljava/lang/String;)Ljava/lang/String;");
    jstring key = (*env)->NewStringUTF(env, "raeEnv");
    jstring value = (jstring)(*env)->CallObjectMethod(env, intent, getStringExtra, key);
    if (value) {
      const char* text = (*env)->GetStringUTFChars(env, value, NULL);
      char* pairs = strdup(text ? text : "");
      char* save = NULL;
      for (char* pair = strtok_r(pairs, " ", &save); pair; pair = strtok_r(NULL, " ", &save)) {
        char* equals = strchr(pair, '=');
        if (!equals) continue;
        *equals = 0;
        setenv(pair, equals + 1, 1);
        printf("[android] %s=%s\n", pair, equals + 1);
      }
      free(pairs);
      (*env)->ReleaseStringUTFChars(env, value, text);
      (*env)->DeleteLocalRef(env, value);
    }
    (*env)->DeleteLocalRef(env, key);
    (*env)->DeleteLocalRef(env, intentClass);
    (*env)->DeleteLocalRef(env, intent);
  }
  (*env)->DeleteLocalRef(env, activityClass);
  (*env)->DeleteLocalRef(env, activity);
  if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
}

static void rae_android_make_parents(const char* path) {
  char partial[1024];
  snprintf(partial, sizeof(partial), "%s", path);
  for (char* slash = strchr(partial + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
    *slash = 0;
    mkdir(partial, 0700);
    *slash = '/';
  }
}

static int rae_android_compare_names(const void* a, const void* b) {
  return strcmp(*(const char* const*)a, *(const char* const*)b);
}

/* The new list's files, sorted, and the bundle's folder, for the walk below (nftw takes no
 * context) */
static char** g_rae_android_listed = NULL;
static size_t g_rae_android_listed_count = 0;
static size_t g_rae_android_bundle_length = 0;
static int g_rae_android_removed = 0;

/* One entry of the bundle, children first: a file the list does not name is removed, and a
 * folder that is left empty (rmdir fails on one that is not) */
static int rae_android_prune_entry(const char* path, const struct stat* info, int kind, struct FTW* walk) {
  (void)info;
  (void)walk;
  if (strlen(path) <= g_rae_android_bundle_length) return 0;
  const char* name = path + g_rae_android_bundle_length + 1;
  if (kind == FTW_DP) {
    rmdir(path);
    return 0;
  }
  if (strcmp(name, ".raeStamp") == 0) return 0;
  if (bsearch(&name, g_rae_android_listed, g_rae_android_listed_count, sizeof(char*),
              rae_android_compare_names)) return 0;
  if (unlink(path) == 0) g_rae_android_removed++;
  return 0;
}

/* Remove what is in `bundle` and not among the `count` files of `listed` */
static int rae_android_prune(const char* bundle, char** listed, size_t count) {
  qsort(listed, count, sizeof(char*), rae_android_compare_names);
  g_rae_android_listed = listed;
  g_rae_android_listed_count = count;
  g_rae_android_bundle_length = strlen(bundle);
  g_rae_android_removed = 0;
  nftw(bundle, rae_android_prune_entry, 16, FTW_DEPTH | FTW_PHYS);
  g_rae_android_listed = NULL;
  return g_rae_android_removed;
}

/* Copy the APK's bundled files to <internal storage>/bundle, and remove the ones the APK no longer
 * has; false when the bundle could not be made */
static int rae_android_unpack(const char* bundle) {
  size_t listSize = 0;
  char* list = (char*)SDL_LoadFile("raeAssets.txt", &listSize);  /* from the APK's assets/ */
  if (!list) {
    printf("[android] no raeAssets.txt in the APK: %s\n", SDL_GetError());
    return 0;
  }
  char* save = NULL;
  char* stamp = strtok_r(list, "\n", &save);
  char stampPath[1024];
  snprintf(stampPath, sizeof(stampPath), "%s/.raeStamp", bundle);
  size_t oldSize = 0;
  char* oldStamp = (char*)SDL_LoadFile(stampPath, &oldSize);
  int current = oldStamp && stamp && strcmp(oldStamp, stamp) == 0;
  SDL_free(oldStamp);
  if (current) {
    SDL_free(list);
    return 1;
  }
  int copied = 0, failed = 0;
  Uint64 started = SDL_GetTicks();
  size_t listedCap = 256, listedCount = 0;
  char** listed = (char**)malloc(listedCap * sizeof(char*));
  for (char* file = strtok_r(NULL, "\n", &save); file; file = strtok_r(NULL, "\n", &save)) {
    if (listed && listedCount == listedCap) {
      listedCap *= 2;
      char** grown = (char**)realloc(listed, listedCap * sizeof(char*));
      if (!grown) {
        free(listed);
        listed = NULL;
      } else {
        listed = grown;
      }
    }
    if (listed) listed[listedCount++] = file;
    size_t size = 0;
    void* data = SDL_LoadFile(file, &size);
    char target[1024];
    snprintf(target, sizeof(target), "%s/%s", bundle, file);
    rae_android_make_parents(target);
    if (!data || !SDL_SaveFile(target, data, size)) {
      printf("[android] could not unpack %s: %s\n", file, SDL_GetError());
      failed++;
    } else {
      copied++;
    }
    SDL_free(data);
  }
  /* only with the whole list in hand: a partial one would remove files the APK still has */
  int removed = listed ? rae_android_prune(bundle, listed, listedCount) : 0;
  free(listed);
  if (failed == 0 && stamp) SDL_SaveFile(stampPath, stamp, strlen(stamp) + 1);
  printf("[android] unpacked %d files into %s in %llu ms (%d failed, %d no longer in the APK removed)\n",
         copied, bundle, (unsigned long long)(SDL_GetTicks() - started), failed, removed);
  SDL_free(list);
  return failed == 0;
}

int SDL_main(int argc, char** argv) {
  rae_android_start_log();
  rae_android_env_from_intent();
  const char* internal = SDL_GetAndroidInternalStoragePath();
  if (internal && *internal) {
    char bundle[1024];
    snprintf(bundle, sizeof(bundle), "%s/bundle", internal);
    mkdir(bundle, 0700);
    rae_android_unpack(bundle);
    if (chdir(bundle) != 0) printf("[android] chdir %s failed: %s\n", bundle, strerror(errno));
    /* A home for what the app writes (settings, screenshots, logs) */
    if (!getenv("HOME")) setenv("HOME", internal, 1);
  }
  const char* cache = SDL_GetAndroidCachePath();
  if (cache && *cache && !getenv("TMPDIR")) setenv("TMPDIR", cache, 1);
  int code = rae_android_app_main(argc, argv);
  printf("@@RAE_APP_EXIT@@ code=%d\n", code);
  fflush(stdout);
  return code;
}

/* A link that opened the app (tools/android/RaeActivity.java, lib/AppLinks):
 * SDLActivity loaded this library before RaeActivity calls this. */
void rae_app_links_push(const char* url);
void rae_ext_EventLoop_wake(void);

JNIEXPORT void JNICALL Java_org_rae_app_RaeActivity_nativeOpenLink(JNIEnv* env, jclass cls, jstring url) {
  (void)cls;
  const char* text = (*env)->GetStringUTFChars(env, url, NULL);
  if (!text) return;
  rae_app_links_push(text);
  (*env)->ReleaseStringUTFChars(env, url, text);
  rae_ext_EventLoop_wake();
}
