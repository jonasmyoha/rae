/* The whisper package's C glue (rae_whisper.h, docs/whisper.md): whisper.cpp, loaded at run time.
 * native/build.sh compiles this with RAE_WHISPER_DEFAULT_LIBRARY, the absolute path of the
 * libwhisper it built, and RAE_WHISPER_INSTALL, the folder it built into. Every whisper.cpp call
 * goes through a pointer found with dlsym, typed by whisper.h. */
#include "rae_whisper.h"
#include "whisper.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RAE_WHISPER_DEFAULT_LIBRARY
#define RAE_WHISPER_DEFAULT_LIBRARY "libwhisper.dylib"
#endif
#ifndef RAE_WHISPER_INSTALL
#define RAE_WHISPER_INSTALL ""
#endif

#define RAE_WHISPER_SLOTS 8

static struct whisper_context_params (*p_context_default_params)(void);
static struct whisper_context* (*p_init_from_file_with_params)(const char*, struct whisper_context_params);
static void (*p_free)(struct whisper_context*);
static struct whisper_full_params (*p_full_default_params)(enum whisper_sampling_strategy);
static int (*p_full)(struct whisper_context*, struct whisper_full_params, const float*, int);
static int (*p_full_n_segments)(struct whisper_context*);
static const char* (*p_full_get_segment_text)(struct whisper_context*, int);
static struct whisper_vad_context_params (*p_vad_default_context_params)(void);
static struct whisper_vad_context* (*p_vad_init_from_file_with_params)(const char*, struct whisper_vad_context_params);
static bool (*p_vad_detect_speech_no_reset)(struct whisper_vad_context*, const float*, int);
static void (*p_vad_reset_state)(struct whisper_vad_context*);
static int (*p_vad_n_probs)(struct whisper_vad_context*);
static float* (*p_vad_probs)(struct whisper_vad_context*);
static void (*p_vad_free)(struct whisper_vad_context*);
static void (*p_log_set)(ggml_log_callback, void*);

static void* rae_whisper_library = NULL;
static struct whisper_context* rae_whisper_models[RAE_WHISPER_SLOTS];
static struct whisper_vad_context* rae_whisper_vads[RAE_WHISPER_SLOTS];
static char rae_whisper_error[1024];
static char* rae_whisper_text = NULL;
static size_t rae_whisper_text_size = 0;

static void rae_whisper_fail(const char* text) {
  snprintf(rae_whisper_error, sizeof rae_whisper_error, "%s", text);
}

/* whisper.cpp's own log lines, kept quiet (an error is said through the results) */
static void rae_whisper_quiet(enum ggml_log_level level, const char* text, void* user) {
  (void)level;
  (void)text;
  (void)user;
}

#define RAE_WHISPER_FIND(name, symbol)                                    \
  do {                                                                    \
    *(void**)(&name) = dlsym(rae_whisper_library, symbol);                \
    if (!name) {                                                          \
      rae_whisper_fail("libwhisper has no " symbol);                      \
      return -1;                                                          \
    }                                                                     \
  } while (0)

int64_t rae_whisper_load(void) {
  if (rae_whisper_library) return 0;
  const char* path = getenv("RAE_WHISPER_LIBRARY");
  if (!path || !path[0]) path = RAE_WHISPER_DEFAULT_LIBRARY;
  rae_whisper_library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!rae_whisper_library) {
    snprintf(rae_whisper_error, sizeof rae_whisper_error, "cannot load %s: %s", path, dlerror());
    return -1;
  }
  RAE_WHISPER_FIND(p_context_default_params, "whisper_context_default_params");
  RAE_WHISPER_FIND(p_init_from_file_with_params, "whisper_init_from_file_with_params");
  RAE_WHISPER_FIND(p_free, "whisper_free");
  RAE_WHISPER_FIND(p_full_default_params, "whisper_full_default_params");
  RAE_WHISPER_FIND(p_full, "whisper_full");
  RAE_WHISPER_FIND(p_full_n_segments, "whisper_full_n_segments");
  RAE_WHISPER_FIND(p_full_get_segment_text, "whisper_full_get_segment_text");
  RAE_WHISPER_FIND(p_vad_default_context_params, "whisper_vad_default_context_params");
  RAE_WHISPER_FIND(p_vad_init_from_file_with_params, "whisper_vad_init_from_file_with_params");
  RAE_WHISPER_FIND(p_vad_detect_speech_no_reset, "whisper_vad_detect_speech_no_reset");
  RAE_WHISPER_FIND(p_vad_reset_state, "whisper_vad_reset_state");
  RAE_WHISPER_FIND(p_vad_n_probs, "whisper_vad_n_probs");
  RAE_WHISPER_FIND(p_vad_probs, "whisper_vad_probs");
  RAE_WHISPER_FIND(p_vad_free, "whisper_vad_free");
  RAE_WHISPER_FIND(p_log_set, "whisper_log_set");
  if (!getenv("RAE_WHISPER_LOG")) p_log_set(rae_whisper_quiet, NULL);
  return 0;
}

int64_t rae_whisper_install_length(void) { return (int64_t)strlen(RAE_WHISPER_INSTALL); }
void rae_whisper_install_copy(uint8_t* into) { memcpy(into, RAE_WHISPER_INSTALL, strlen(RAE_WHISPER_INSTALL)); }

int64_t rae_whisper_model_open(uint8_t* pathZ, int64_t gpu) {
  if (rae_whisper_load() != 0) return 0;
  for (int i = 1; i < RAE_WHISPER_SLOTS; i++) {
    if (rae_whisper_models[i]) continue;
    struct whisper_context_params params = p_context_default_params();
    params.use_gpu = gpu ? true : false;
    struct whisper_context* ctx = p_init_from_file_with_params((const char*)pathZ, params);
    if (!ctx) {
      snprintf(rae_whisper_error, sizeof rae_whisper_error, "whisper.cpp could not load the model %s", (const char*)pathZ);
      return 0;
    }
    rae_whisper_models[i] = ctx;
    return i;
  }
  rae_whisper_fail("too many whisper models are open");
  return 0;
}

void rae_whisper_model_close(int64_t model) {
  if (model > 0 && model < RAE_WHISPER_SLOTS && rae_whisper_models[model]) {
    p_free(rae_whisper_models[model]);
    rae_whisper_models[model] = NULL;
  }
}

static void rae_whisper_text_add(const char* text) {
  size_t have = rae_whisper_text ? strlen(rae_whisper_text) : 0;
  size_t add = strlen(text);
  if (have + add + 1 > rae_whisper_text_size) {
    rae_whisper_text_size = (have + add + 1) * 2;
    rae_whisper_text = (char*)realloc(rae_whisper_text, rae_whisper_text_size);
  }
  memcpy(rae_whisper_text + have, text, add + 1);
}

int64_t rae_whisper_transcribe(int64_t model, float* samples, int64_t count, uint8_t* languageZ, uint8_t* promptZ, int64_t threads) {
  if (model <= 0 || model >= RAE_WHISPER_SLOTS || !rae_whisper_models[model]) {
    rae_whisper_fail("no such whisper model");
    return -1;
  }
  if (rae_whisper_text) rae_whisper_text[0] = 0;
  rae_whisper_text_add("");
  struct whisper_full_params params = p_full_default_params(WHISPER_SAMPLING_GREEDY);
  params.print_progress = false;
  params.print_realtime = false;
  params.print_timestamps = false;
  params.print_special = false;
  params.no_timestamps = true;
  params.no_context = true;
  params.single_segment = false;
  params.language = (const char*)languageZ;
  params.detect_language = false;
  if (promptZ && promptZ[0]) params.initial_prompt = (const char*)promptZ;
  if (threads > 0) params.n_threads = (int)threads;
  if (p_full(rae_whisper_models[model], params, samples, (int)count) != 0) {
    rae_whisper_fail("whisper.cpp could not recognize the samples");
    return -1;
  }
  int segments = p_full_n_segments(rae_whisper_models[model]);
  for (int i = 0; i < segments; i++) rae_whisper_text_add(p_full_get_segment_text(rae_whisper_models[model], i));
  return 0;
}

int64_t rae_whisper_text_length(void) { return rae_whisper_text ? (int64_t)strlen(rae_whisper_text) : 0; }
void rae_whisper_text_copy(uint8_t* into) {
  if (rae_whisper_text) memcpy(into, rae_whisper_text, strlen(rae_whisper_text));
}

int64_t rae_whisper_vad_open(uint8_t* pathZ) {
  if (rae_whisper_load() != 0) return 0;
  for (int i = 1; i < RAE_WHISPER_SLOTS; i++) {
    if (rae_whisper_vads[i]) continue;
    struct whisper_vad_context_params params = p_vad_default_context_params();
    params.use_gpu = false;
    struct whisper_vad_context* vctx = p_vad_init_from_file_with_params((const char*)pathZ, params);
    if (!vctx) {
      snprintf(rae_whisper_error, sizeof rae_whisper_error, "whisper.cpp could not load the voice detector %s", (const char*)pathZ);
      return 0;
    }
    rae_whisper_vads[i] = vctx;
    return i;
  }
  rae_whisper_fail("too many voice detectors are open");
  return 0;
}

void rae_whisper_vad_close(int64_t vad) {
  if (vad > 0 && vad < RAE_WHISPER_SLOTS && rae_whisper_vads[vad]) {
    p_vad_free(rae_whisper_vads[vad]);
    rae_whisper_vads[vad] = NULL;
  }
}

int64_t rae_whisper_vad_probs(int64_t vad, float* samples, int64_t count, int64_t reset) {
  if (vad <= 0 || vad >= RAE_WHISPER_SLOTS || !rae_whisper_vads[vad]) {
    rae_whisper_fail("no such voice detector");
    return -1;
  }
  if (reset) p_vad_reset_state(rae_whisper_vads[vad]);
  if (!p_vad_detect_speech_no_reset(rae_whisper_vads[vad], samples, (int)count)) {
    rae_whisper_fail("the voice detector could not read the samples");
    return -1;
  }
  return p_vad_n_probs(rae_whisper_vads[vad]);
}

double rae_whisper_vad_prob(int64_t vad, int64_t index) {
  if (vad <= 0 || vad >= RAE_WHISPER_SLOTS || !rae_whisper_vads[vad]) return 0.0;
  if (index < 0 || index >= p_vad_n_probs(rae_whisper_vads[vad])) return 0.0;
  return (double)p_vad_probs(rae_whisper_vads[vad])[index];
}

int64_t rae_whisper_error_length(void) { return (int64_t)strlen(rae_whisper_error); }
void rae_whisper_error_copy(uint8_t* into) { memcpy(into, rae_whisper_error, strlen(rae_whisper_error)); }
