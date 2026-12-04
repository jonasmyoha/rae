/* Android's half of lib/Keychain (docs/keychain.md): the same four functions as
 * runtime_keychain_apple.h, over tools/android/java's RaeKeychain (a secret encrypted with an
 * AES-GCM key in the Android Keystore, kept in the app's no-backup folder).
 *
 * Platform reason: the Android Keystore and javax.crypto are Java only. Each function makes one
 * call into RaeKeychain and answers its status (Apple's OSStatus numbers, which lib/Keychain maps):
 * 0, errSecItemNotFound -25300, errSecIO -36, errSecDecode -26275, errSecUnimplemented -4 (a
 * secret that asks for the person: BiometricPrompt is not here). The service and account are the
 * names; Android has one account form and no separate protected keychain, so `accountBytes`,
 * `protectedItem` and `accessibility` do not change where an item is.
 *
 * Header-only: included (`cheader`) by a program whose Rae imports lib/Keychain. Empty off
 * Android. */
#ifndef RAE_RUNTIME_KEYCHAIN_ANDROID_H
#define RAE_RUNTIME_KEYCHAIN_ANDROID_H

#if defined(__ANDROID__)
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <SDL3/SDL_system.h>

static jclass rae_kc_class = NULL;
static jmethodID rae_kc_store = NULL;
static jmethodID rae_kc_read = NULL;
static jmethodID rae_kc_last_status = NULL;
static jmethodID rae_kc_delete = NULL;
static pthread_mutex_t rae_kc_class_lock = PTHREAD_MUTEX_INITIALIZER;

static int rae_kc_failed_call(JNIEnv* env) {
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return 1;
  }
  return 0;
}

/* RaeKeychain through the activity's class loader (a thread that did not start in Java finds only
 * the system's classes with FindClass), once */
static int rae_kc_find_class(JNIEnv* env) {
  pthread_mutex_lock(&rae_kc_class_lock);
  if (!rae_kc_class) {
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (activity) {
      jclass activityClass = (*env)->GetObjectClass(env, activity);
      jmethodID getLoader = (*env)->GetMethodID(env, activityClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
      jobject loader = (*env)->CallObjectMethod(env, activity, getLoader);
      jclass loaderClass = (*env)->GetObjectClass(env, loader);
      jmethodID loadClass = (*env)->GetMethodID(env, loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
      jstring name = (*env)->NewStringUTF(env, "org.rae.app.RaeKeychain");
      jclass found = (jclass)(*env)->CallObjectMethod(env, loader, loadClass, name);
      if (!rae_kc_failed_call(env) && found) {
        rae_kc_store = (*env)->GetStaticMethodID(env, found, "store",
                                                 "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;[B)I");
        rae_kc_read = (*env)->GetStaticMethodID(env, found, "read",
                                                "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)[B");
        rae_kc_last_status = (*env)->GetStaticMethodID(env, found, "lastStatus", "()I");
        rae_kc_delete = (*env)->GetStaticMethodID(env, found, "delete",
                                                  "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)I");
        rae_kc_class = (jclass)(*env)->NewGlobalRef(env, found);
        (*env)->DeleteLocalRef(env, found);
      }
      (*env)->DeleteLocalRef(env, name);
      (*env)->DeleteLocalRef(env, loaderClass);
      (*env)->DeleteLocalRef(env, loader);
      (*env)->DeleteLocalRef(env, activityClass);
      (*env)->DeleteLocalRef(env, activity);
    }
  }
  int found = rae_kc_class != NULL && rae_kc_store && rae_kc_read && rae_kc_last_status && rae_kc_delete;
  pthread_mutex_unlock(&rae_kc_class_lock);
  return found;
}

/* Store `count` bytes of `bytes` from `offset` (RaeKeychain.store) */
int64_t rae_ext_Keychain_add(uint8_t* serviceZ, uint8_t* accountZ, uint8_t* bytes, int64_t offset, int64_t count,
                             int64_t userPresence, int64_t accessibility, int64_t accountBytes) {
  (void)accessibility; (void)accountBytes;
  if (userPresence) return -4;
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_kc_find_class(env)) return -36;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jstring service = (*env)->NewStringUTF(env, (const char*)serviceZ);
  jstring account = (*env)->NewStringUTF(env, (const char*)accountZ);
  jbyteArray secret = (*env)->NewByteArray(env, (jsize)(count > 0 ? count : 0));
  if (count > 0) (*env)->SetByteArrayRegion(env, secret, 0, (jsize)count, (const jbyte*)(bytes + offset));
  jint status = (*env)->CallStaticIntMethod(env, rae_kc_class, rae_kc_store, activity, service, account, secret);
  if (rae_kc_failed_call(env)) status = -36;
  (*env)->DeleteLocalRef(env, secret);
  (*env)->DeleteLocalRef(env, account);
  (*env)->DeleteLocalRef(env, service);
  (*env)->DeleteLocalRef(env, activity);
  return status;
}

/* Delete the item (RaeKeychain.delete) */
int64_t rae_ext_Keychain_delete(uint8_t* serviceZ, uint8_t* accountZ, int64_t protectedItem, int64_t accountBytes) {
  (void)protectedItem; (void)accountBytes;
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_kc_find_class(env)) return -36;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jstring service = (*env)->NewStringUTF(env, (const char*)serviceZ);
  jstring account = (*env)->NewStringUTF(env, (const char*)accountZ);
  jint status = (*env)->CallStaticIntMethod(env, rae_kc_class, rae_kc_delete, activity, service, account);
  if (rae_kc_failed_call(env)) status = -36;
  (*env)->DeleteLocalRef(env, account);
  (*env)->DeleteLocalRef(env, service);
  (*env)->DeleteLocalRef(env, activity);
  return status;
}

/* Read the item (RaeKeychain.read) into `into`, up to `capacity` bytes: its length, or the negative
 * status */
int64_t rae_ext_Keychain_read(uint8_t* serviceZ, uint8_t* accountZ, int64_t protectedItem, uint8_t* promptZ,
                              int64_t interactive, uint8_t* into, int64_t capacity, int64_t accountBytes) {
  (void)protectedItem; (void)promptZ; (void)interactive; (void)accountBytes;
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env || !rae_kc_find_class(env)) return -36;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jstring service = (*env)->NewStringUTF(env, (const char*)serviceZ);
  jstring account = (*env)->NewStringUTF(env, (const char*)accountZ);
  jbyteArray secret = (jbyteArray)(*env)->CallStaticObjectMethod(env, rae_kc_class, rae_kc_read, activity, service,
                                                                  account);
  int64_t answer = -36;
  if (!rae_kc_failed_call(env)) {
    if (secret) {
      answer = (int64_t)(*env)->GetArrayLength(env, secret);
      if (answer <= capacity && answer > 0) (*env)->GetByteArrayRegion(env, secret, 0, (jsize)answer, (jbyte*)into);
    } else {
      answer = (int64_t)(*env)->CallStaticIntMethod(env, rae_kc_class, rae_kc_last_status);
      if (rae_kc_failed_call(env) || answer >= 0) answer = -36;
    }
  }
  if (secret) (*env)->DeleteLocalRef(env, secret);
  (*env)->DeleteLocalRef(env, account);
  (*env)->DeleteLocalRef(env, service);
  (*env)->DeleteLocalRef(env, activity);
  return answer;
}

/* Words for the statuses above (Apple's SecCopyErrorMessageString has no Android twin) */
int64_t rae_ext_Keychain_errorMessage(int64_t status, uint8_t* into, int64_t capacity) {
  const char* text = "";
  switch (status) {
    case -25300: text = "The item could not be found in the Keystore-backed storage."; break;
    case -36: text = "The secret's file could not be written or read."; break;
    case -26275: text = "The secret could not be decrypted (its Keystore key is gone or the file is damaged)."; break;
    case -4: text = "Android does not ask for the person here (requireUserPresence)."; break;
    default: return 0;
  }
  int64_t length = (int64_t)strlen(text);
  if (length > capacity) length = capacity;
  memcpy(into, text, (size_t)length);
  return length;
}
#endif

#endif /* RAE_RUNTIME_KEYCHAIN_ANDROID_H */
