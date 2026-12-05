/* playBilling on Android: one JNI call into RaePlayBilling (packages/playBilling/native/java) a
 * function (docs/play-billing.md). Platform reason: the Play Billing Library is Java only. Texts
 * go to Java as bytes; results come back as UTF-8 JSON bytes. */
#include "rae_play_billing.h"
#include <jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL_system.h>

static jclass rae_pb_class = NULL;
static jmethodID rae_pb_connect, rae_pb_products, rae_pb_purchase, rae_pb_purchases, rae_pb_acknowledge,
    rae_pb_consume, rae_pb_poll, rae_pb_result, rae_pb_release, rae_pb_take_update;
static pthread_mutex_t rae_pb_lock = PTHREAD_MUTEX_INITIALIZER;
/* the update rae_play_billing_update_length took, until rae_play_billing_update_take copies it */
static uint8_t* rae_pb_update = NULL;
static int64_t rae_pb_update_bytes = 0;

static int rae_pb_failed(JNIEnv* env) {
  if ((*env)->ExceptionCheck(env)) {
    (*env)->ExceptionClear(env);
    return 1;
  }
  return 0;
}

/* RaePlayBilling through the activity's class loader, once; the JNIEnv of this thread */
static JNIEnv* rae_pb_env(void) {
  JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
  if (!env) return NULL;
  pthread_mutex_lock(&rae_pb_lock);
  if (!rae_pb_class) {
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (activity) {
      jclass activityClass = (*env)->GetObjectClass(env, activity);
      jmethodID getLoader = (*env)->GetMethodID(env, activityClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
      jobject loader = (*env)->CallObjectMethod(env, activity, getLoader);
      jclass loaderClass = (*env)->GetObjectClass(env, loader);
      jmethodID loadClass = (*env)->GetMethodID(env, loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
      jstring name = (*env)->NewStringUTF(env, "org.rae.playbilling.RaePlayBilling");
      jclass found = (jclass)(*env)->CallObjectMethod(env, loader, loadClass, name);
      if (!rae_pb_failed(env) && found) {
        rae_pb_connect = (*env)->GetStaticMethodID(env, found, "connect", "(Landroid/content/Context;)J");
        rae_pb_products = (*env)->GetStaticMethodID(env, found, "products", "([BI)J");
        rae_pb_purchase = (*env)->GetStaticMethodID(env, found, "purchase", "(Landroid/app/Activity;[B[B)J");
        rae_pb_purchases = (*env)->GetStaticMethodID(env, found, "purchases", "(I)J");
        rae_pb_acknowledge = (*env)->GetStaticMethodID(env, found, "acknowledge", "([B)J");
        rae_pb_consume = (*env)->GetStaticMethodID(env, found, "consume", "([B)J");
        rae_pb_poll = (*env)->GetStaticMethodID(env, found, "poll", "(J)I");
        rae_pb_result = (*env)->GetStaticMethodID(env, found, "result", "(J)[B");
        rae_pb_release = (*env)->GetStaticMethodID(env, found, "release", "(J)V");
        rae_pb_take_update = (*env)->GetStaticMethodID(env, found, "takeUpdate", "()[B");
        if (!rae_pb_failed(env)) rae_pb_class = (jclass)(*env)->NewGlobalRef(env, found);
        (*env)->DeleteLocalRef(env, found);
      }
      (*env)->DeleteLocalRef(env, name);
      (*env)->DeleteLocalRef(env, loaderClass);
      (*env)->DeleteLocalRef(env, loader);
      (*env)->DeleteLocalRef(env, activityClass);
      (*env)->DeleteLocalRef(env, activity);
    }
  }
  int ready = rae_pb_class != NULL;
  pthread_mutex_unlock(&rae_pb_lock);
  return ready ? env : NULL;
}

static jbyteArray rae_pb_bytes(JNIEnv* env, const uint8_t* bytes, int64_t length) {
  jsize count = (jsize)(length > 0 ? length : 0);
  jbyteArray array = (*env)->NewByteArray(env, count);
  if (count > 0) (*env)->SetByteArrayRegion(env, array, 0, count, (const jbyte*)bytes);
  return array;
}

int64_t rae_play_billing_available(void) { return 1; }

int64_t rae_play_billing_connect(void) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jlong id = (*env)->CallStaticLongMethod(env, rae_pb_class, rae_pb_connect, activity);
  if (rae_pb_failed(env)) id = 0;
  (*env)->DeleteLocalRef(env, activity);
  return id;
}

int64_t rae_play_billing_products(const uint8_t* ids, int64_t length, int64_t subscriptions) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  jbyteArray array = rae_pb_bytes(env, ids, length);
  jlong id = (*env)->CallStaticLongMethod(env, rae_pb_class, rae_pb_products, array, (jint)subscriptions);
  if (rae_pb_failed(env)) id = 0;
  (*env)->DeleteLocalRef(env, array);
  return id;
}

int64_t rae_play_billing_purchase(const uint8_t* productId, int64_t length, const uint8_t* offerToken,
                                  int64_t tokenLength) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  jobject activity = (jobject)SDL_GetAndroidActivity();
  jbyteArray product = rae_pb_bytes(env, productId, length);
  jbyteArray token = rae_pb_bytes(env, offerToken, tokenLength);
  jlong id = (*env)->CallStaticLongMethod(env, rae_pb_class, rae_pb_purchase, activity, product, token);
  if (rae_pb_failed(env)) id = 0;
  (*env)->DeleteLocalRef(env, token);
  (*env)->DeleteLocalRef(env, product);
  (*env)->DeleteLocalRef(env, activity);
  return id;
}

int64_t rae_play_billing_purchases(int64_t subscriptions) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  jlong id = (*env)->CallStaticLongMethod(env, rae_pb_class, rae_pb_purchases, (jint)subscriptions);
  if (rae_pb_failed(env)) id = 0;
  return id;
}

static int64_t rae_pb_token_call(jmethodID method, const uint8_t* token, int64_t length) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  jbyteArray array = rae_pb_bytes(env, token, length);
  jlong id = (*env)->CallStaticLongMethod(env, rae_pb_class, method, array);
  if (rae_pb_failed(env)) id = 0;
  (*env)->DeleteLocalRef(env, array);
  return id;
}

int64_t rae_play_billing_acknowledge(const uint8_t* token, int64_t length) {
  if (!rae_pb_env()) return 0;
  return rae_pb_token_call(rae_pb_acknowledge, token, length);
}

int64_t rae_play_billing_consume(const uint8_t* token, int64_t length) {
  if (!rae_pb_env()) return 0;
  return rae_pb_token_call(rae_pb_consume, token, length);
}

int64_t rae_play_billing_poll(int64_t request) {
  JNIEnv* env = rae_pb_env();
  if (!env) return -1;
  jint state = (*env)->CallStaticIntMethod(env, rae_pb_class, rae_pb_poll, (jlong)request);
  return rae_pb_failed(env) ? -1 : state;
}

int64_t rae_play_billing_result_length(int64_t request) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  jbyteArray json = (jbyteArray)(*env)->CallStaticObjectMethod(env, rae_pb_class, rae_pb_result, (jlong)request);
  if (rae_pb_failed(env) || !json) return 0;
  int64_t length = (*env)->GetArrayLength(env, json);
  (*env)->DeleteLocalRef(env, json);
  return length;
}

void rae_play_billing_result_copy(int64_t request, uint8_t* into) {
  JNIEnv* env = rae_pb_env();
  if (!env) return;
  jbyteArray json = (jbyteArray)(*env)->CallStaticObjectMethod(env, rae_pb_class, rae_pb_result, (jlong)request);
  if (rae_pb_failed(env) || !json) return;
  jsize length = (*env)->GetArrayLength(env, json);
  if (length > 0) (*env)->GetByteArrayRegion(env, json, 0, length, (jbyte*)into);
  (*env)->DeleteLocalRef(env, json);
}

void rae_play_billing_release(int64_t request) {
  JNIEnv* env = rae_pb_env();
  if (!env) return;
  (*env)->CallStaticVoidMethod(env, rae_pb_class, rae_pb_release, (jlong)request);
  rae_pb_failed(env);
}

int64_t rae_play_billing_update_length(void) {
  JNIEnv* env = rae_pb_env();
  if (!env) return 0;
  pthread_mutex_lock(&rae_pb_lock);
  if (!rae_pb_update) {
    jbyteArray json = (jbyteArray)(*env)->CallStaticObjectMethod(env, rae_pb_class, rae_pb_take_update);
    if (!rae_pb_failed(env) && json) {
      jsize length = (*env)->GetArrayLength(env, json);
      if (length > 0) {
        rae_pb_update = (uint8_t*)malloc((size_t)length);
        if (rae_pb_update) {
          (*env)->GetByteArrayRegion(env, json, 0, length, (jbyte*)rae_pb_update);
          rae_pb_update_bytes = length;
        }
      }
      (*env)->DeleteLocalRef(env, json);
    }
  }
  int64_t length = rae_pb_update ? rae_pb_update_bytes : 0;
  pthread_mutex_unlock(&rae_pb_lock);
  return length;
}

void rae_play_billing_update_take(uint8_t* into) {
  pthread_mutex_lock(&rae_pb_lock);
  if (rae_pb_update) {
    memcpy(into, rae_pb_update, (size_t)rae_pb_update_bytes);
    free(rae_pb_update);
    rae_pb_update = NULL;
    rae_pb_update_bytes = 0;
  }
  pthread_mutex_unlock(&rae_pb_lock);
}
