/* Android's half of lib/Haptics: one call into tools/android/java's RaeHaptics.play, which plays
 * the kind through View.performHapticFeedback on the UI thread (the system's touch-feedback
 * setting followed, no permission). Answers 1 when it is played, 0 when not.
 *
 * Platform reason: View.performHapticFeedback and HapticFeedbackConstants are Java only.
 *
 * Header-only: included (`cheader`) by a program whose Rae imports lib/Haptics. Empty off
 * Android. */
#ifndef RAE_RUNTIME_HAPTICS_ANDROID_H
#define RAE_RUNTIME_HAPTICS_ANDROID_H

#if defined(__ANDROID__)
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <SDL3/SDL_system.h>

static jclass rae_haptics_class = NULL;
static jmethodID rae_haptics_play = NULL;
static pthread_mutex_t rae_haptics_class_lock = PTHREAD_MUTEX_INITIALIZER;

/* RaeHaptics through the activity's class loader (a thread that did not start in Java finds only
 * the system's classes with FindClass), once */
static int rae_haptics_find_class(JNIEnv* env) {
  pthread_mutex_lock(&rae_haptics_class_lock);
  if (!rae_haptics_class) {
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (activity) {
      jclass activityClass = (*env)->GetObjectClass(env, activity);
      jmethodID getLoader = (*env)->GetMethodID(env, activityClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
      jobject loader = (*env)->CallObjectMethod(env, activity, getLoader);
      jclass loaderClass = (*env)->GetObjectClass(env, loader);
      jmethodID loadClass = (*env)->GetMethodID(env, loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
      jstring name = (*env)->NewStringUTF(env, "org.rae.app.RaeHaptics");
      jclass found = (jclass)(*env)->CallObjectMethod(env, loader, loadClass, name);
      if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        found = NULL;
      }
      if (found) {
        rae_haptics_play = (*env)->GetStaticMethodID(env, found, "play", "(I)I");
        rae_haptics_class = (jclass)(*env)->NewGlobalRef(env, found);
        (*env)->DeleteLocalRef(env, found);
      }
      (*env)->DeleteLocalRef(env, name);
      (*env)->DeleteLocalRef(env, loaderClass);
      (*env)->DeleteLocalRef(env, loader);
      (*env)->DeleteLocalRef(env, activityClass);
      (*env)->DeleteLocalRef(env, activity);
    }
  }
  pthread_mutex_unlock(&rae_haptics_class_lock);
  return rae_haptics_class && rae_haptics_play ? 1 : 0;
}

/* lib/Haptics's kind (0-6 an impact's slot, 10 selection, 20-22 a notification) played */
static inline int64_t rae_ext_Haptics_android_play(int64_t kind) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_haptics_find_class(env)) return 0;
  jint played = (*env)->CallStaticIntMethod(env, rae_haptics_class, rae_haptics_play, (jint)kind);
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return 0;
  }
  return (int64_t)played;
}
#endif

#endif
