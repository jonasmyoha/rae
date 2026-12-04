/* Android's half of lib/LocalNotification: the notification permission, for the ask and
 * answer (and so lib/PushNotification's, which shares them), and the scheduling below.
 *
 * Platform reason: Android 13 (API 33) asks the person for POST_NOTIFICATIONS
 * at run time, through the activity (SDL_RequestAndroidPermission, one call);
 * before 13 notifications need no question and are allowed. The answer comes
 * to a callback later, so it waits here. What it means is Rae's.
 *
 * Header-only: included (`cheader`) by a program whose Rae imports
 * lib/LocalNotification. tools/android/gen-android.sh declares the permission
 * for such an app. Empty off Android. */
#ifndef RAE_RUNTIME_LOCAL_NOTIFICATION_ANDROID_H
#define RAE_RUNTIME_LOCAL_NOTIFICATION_ANDROID_H

#if defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <stdatomic.h>
#include <stdint.h>
#include "rae_runtime.h"

/* The last answer: -1 none yet, 0 no, 1 yes */
static _Atomic int rae_local_notification_android_answer = -1;

static void SDLCALL rae_local_notification_android_answered(void* userdata, const char* permission, bool granted) {
  (void)userdata; (void)permission;
  atomic_store(&rae_local_notification_android_answer, granted ? 1 : 0);
}

int64_t rae_ext_LocalNotification_androidAsk(void) {
  if (SDL_GetAndroidSDKVersion() < 33) {
    atomic_store(&rae_local_notification_android_answer, 1);
    return 1;
  }
  return SDL_RequestAndroidPermission("android.permission.POST_NOTIFICATIONS",
                                      rae_local_notification_android_answered, NULL) ? 1 : 0;
}

int64_t rae_ext_LocalNotification_androidAnswer(void) {
  return (int64_t)atomic_load(&rae_local_notification_android_answer);
}

/* Scheduling, over tools/android/java's RaeLocalNotifications (an AlarmManager alarm whose
 * receiver posts the notification; platform reason: AlarmManager and notifications are Java only).
 * One call each; texts go to Java as UTF-8 bytes. */
#include <jni.h>
#include <pthread.h>

static jclass rae_ln_class = NULL;
static jmethodID rae_ln_schedule = NULL;
static jmethodID rae_ln_cancel = NULL;
static jmethodID rae_ln_cancel_all = NULL;
static jmethodID rae_ln_clear_delivered = NULL;
static pthread_mutex_t rae_ln_class_lock = PTHREAD_MUTEX_INITIALIZER;

static int rae_ln_failed_call(JNIEnv* env) {
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return 1;
  }
  return 0;
}

/* RaeLocalNotifications through the activity's class loader, once */
static int rae_ln_find_class(JNIEnv* env) {
  pthread_mutex_lock(&rae_ln_class_lock);
  if (!rae_ln_class) {
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (activity) {
      jclass activityClass = (*env)->GetObjectClass(env, activity);
      jmethodID getLoader = (*env)->GetMethodID(env, activityClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
      jobject loader = (*env)->CallObjectMethod(env, activity, getLoader);
      jclass loaderClass = (*env)->GetObjectClass(env, loader);
      jmethodID loadClass = (*env)->GetMethodID(env, loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
      jstring name = (*env)->NewStringUTF(env, "org.rae.app.RaeLocalNotifications");
      jclass found = (jclass)(*env)->CallObjectMethod(env, loader, loadClass, name);
      if (!rae_ln_failed_call(env) && found) {
        rae_ln_schedule = (*env)->GetStaticMethodID(env, found, "schedule", "(Landroid/content/Context;[BJ[B[B)I");
        rae_ln_cancel = (*env)->GetStaticMethodID(env, found, "cancel", "(Landroid/content/Context;[B)I");
        rae_ln_cancel_all = (*env)->GetStaticMethodID(env, found, "cancelAll", "(Landroid/content/Context;)I");
        rae_ln_clear_delivered = (*env)->GetStaticMethodID(env, found, "clearDelivered", "(Landroid/content/Context;)I");
        rae_ln_class = (jclass)(*env)->NewGlobalRef(env, found);
        (*env)->DeleteLocalRef(env, found);
      }
      (*env)->DeleteLocalRef(env, name);
      (*env)->DeleteLocalRef(env, loaderClass);
      (*env)->DeleteLocalRef(env, loader);
      (*env)->DeleteLocalRef(env, activityClass);
      (*env)->DeleteLocalRef(env, activity);
    }
  }
  int found = rae_ln_class && rae_ln_schedule && rae_ln_cancel && rae_ln_cancel_all && rae_ln_clear_delivered;
  pthread_mutex_unlock(&rae_ln_class_lock);
  return found;
}

static jbyteArray rae_ln_bytes(JNIEnv* env, rae_String text) {
  jsize length = (jsize)(text.len > 0 ? text.len : 0);
  jbyteArray bytes = (*env)->NewByteArray(env, length);
  if (length > 0) (*env)->SetByteArrayRegion(env, bytes, 0, length, (const jbyte*)text.data);
  return bytes;
}

/* One notification `seconds` from now; the same id replaces it: 1, or 0 */
int64_t rae_ext_LocalNotification_schedule(rae_String id, double seconds, rae_String title, rae_String body) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_ln_find_class(env)) return 0;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jbyteArray idBytes = rae_ln_bytes(env, id);
  jbyteArray titleBytes = rae_ln_bytes(env, title);
  jbyteArray bodyBytes = rae_ln_bytes(env, body);
  jint done = (*env)->CallStaticIntMethod(env, rae_ln_class, rae_ln_schedule, activity, idBytes,
                                          (jlong)(seconds * 1000.0), titleBytes, bodyBytes);
  if (rae_ln_failed_call(env)) done = 0;
  (*env)->DeleteLocalRef(env, bodyBytes);
  (*env)->DeleteLocalRef(env, titleBytes);
  (*env)->DeleteLocalRef(env, idBytes);
  (*env)->DeleteLocalRef(env, activity);
  return done;
}

int64_t rae_ext_LocalNotification_cancel(rae_String id) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_ln_find_class(env)) return 0;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jbyteArray idBytes = rae_ln_bytes(env, id);
  jint done = (*env)->CallStaticIntMethod(env, rae_ln_class, rae_ln_cancel, activity, idBytes);
  if (rae_ln_failed_call(env)) done = 0;
  (*env)->DeleteLocalRef(env, idBytes);
  (*env)->DeleteLocalRef(env, activity);
  return done;
}

static int64_t rae_ln_call_context(jmethodID method) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_ln_find_class(env)) return 0;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jint done = (*env)->CallStaticIntMethod(env, rae_ln_class, method, activity);
  if (rae_ln_failed_call(env)) done = 0;
  (*env)->DeleteLocalRef(env, activity);
  return done;
}

int64_t rae_ext_LocalNotification_cancelAll(void) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_ln_find_class(env)) return 0;
  return rae_ln_call_context(rae_ln_cancel_all);
}

int64_t rae_ext_LocalNotification_clearDelivered(void) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_ln_find_class(env)) return 0;
  return rae_ln_call_context(rae_ln_clear_delivered);
}
#endif

#endif /* RAE_RUNTIME_LOCAL_NOTIFICATION_ANDROID_H */
