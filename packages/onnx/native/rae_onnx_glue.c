/* The onnx package's C glue (rae_onnx.h, docs/onnx.md): ONNX Runtime's C API, loaded at run time.
 * native/build.sh compiles this with RAE_ONNX_DEFAULT_LIBRARY, the absolute path of the library it
 * installed, and ONNX Runtime's headers (its types only: nothing here links against it). */
#include "rae_onnx.h"
#include "onnxruntime_c_api.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef RAE_ONNX_DEFAULT_LIBRARY
#define RAE_ONNX_DEFAULT_LIBRARY "libonnxruntime.dylib"
#endif

#define RAE_ONNX_SESSIONS 16
#define RAE_ONNX_IO 16

typedef struct {
  OrtSession* session;
  OrtValue* inputs[RAE_ONNX_IO];
  char* inputNames[RAE_ONNX_IO];
  void* inputData[RAE_ONNX_IO];
  int64_t inputCount;
  OrtValue* outputs[RAE_ONNX_IO];
  int64_t outputCount;
} RaeOnnxSession;

static const OrtApi* rae_onnx_api = NULL;
static OrtEnv* rae_onnx_env = NULL;
static OrtMemoryInfo* rae_onnx_memory = NULL;
static RaeOnnxSession rae_onnx_sessions[RAE_ONNX_SESSIONS];
static char rae_onnx_error[1024];
static char rae_onnx_version[64];

static void rae_onnx_fail(const char* text) {
  snprintf(rae_onnx_error, sizeof rae_onnx_error, "%s", text);
}

/* A status turned into the error text: 0 when it was fine */
static int rae_onnx_status(OrtStatus* status, const char* what) {
  if (!status) return 0;
  snprintf(rae_onnx_error, sizeof rae_onnx_error, "%s: %s", what, rae_onnx_api->GetErrorMessage(status));
  rae_onnx_api->ReleaseStatus(status);
  return -1;
}

int64_t rae_onnx_open(void) {
  if (rae_onnx_env) return 0;
  const char* path = getenv("RAE_ONNX_LIBRARY");
  if (!path || !path[0]) path = RAE_ONNX_DEFAULT_LIBRARY;
  void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!library) {
    snprintf(rae_onnx_error, sizeof rae_onnx_error, "ONNX Runtime did not load from %s: %s", path, dlerror());
    return -1;
  }
  const OrtApiBase* (*getBase)(void) = (const OrtApiBase* (*)(void))dlsym(library, "OrtGetApiBase");
  if (!getBase) {
    rae_onnx_fail("the library has no OrtGetApiBase: it is not ONNX Runtime");
    return -1;
  }
  const OrtApiBase* base = getBase();
  snprintf(rae_onnx_version, sizeof rae_onnx_version, "%s", base->GetVersionString());
  rae_onnx_api = base->GetApi(ORT_API_VERSION);
  if (!rae_onnx_api) {
    snprintf(rae_onnx_error, sizeof rae_onnx_error, "ONNX Runtime %s does not serve API version %d", rae_onnx_version, ORT_API_VERSION);
    return -1;
  }
  if (rae_onnx_status(rae_onnx_api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "rae", &rae_onnx_env), "CreateEnv")) return -1;
  if (rae_onnx_status(rae_onnx_api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &rae_onnx_memory), "CreateCpuMemoryInfo")) return -1;
  return 0;
}

int64_t rae_onnx_version_length(void) { return (int64_t)strlen(rae_onnx_version); }
void rae_onnx_version_copy(uint8_t* into) { memcpy(into, rae_onnx_version, strlen(rae_onnx_version)); }

static RaeOnnxSession* rae_onnx_session_at(int64_t session) {
  if (session < 1 || session > RAE_ONNX_SESSIONS || !rae_onnx_sessions[session - 1].session) {
    rae_onnx_fail("no such session");
    return NULL;
  }
  return &rae_onnx_sessions[session - 1];
}

static void rae_onnx_clear_inputs(RaeOnnxSession* s) {
  for (int64_t i = 0; i < s->inputCount; i++) {
    rae_onnx_api->ReleaseValue(s->inputs[i]);
    free(s->inputNames[i]);
    free(s->inputData[i]);
  }
  s->inputCount = 0;
}

static void rae_onnx_clear_outputs(RaeOnnxSession* s) {
  for (int64_t i = 0; i < s->outputCount; i++) {
    if (s->outputs[i]) rae_onnx_api->ReleaseValue(s->outputs[i]);
    s->outputs[i] = NULL;
  }
  s->outputCount = 0;
}

int64_t rae_onnx_session_open(uint8_t* pathZ, int64_t threads) {
  if (rae_onnx_open() != 0) return 0;
  int slot = -1;
  for (int i = 0; i < RAE_ONNX_SESSIONS && slot < 0; i++)
    if (!rae_onnx_sessions[i].session) slot = i;
  if (slot < 0) {
    rae_onnx_fail("too many sessions open (16)");
    return 0;
  }
  OrtSessionOptions* options = NULL;
  if (rae_onnx_status(rae_onnx_api->CreateSessionOptions(&options), "CreateSessionOptions")) return 0;
  if (threads > 0 && rae_onnx_status(rae_onnx_api->SetIntraOpNumThreads(options, (int)threads), "SetIntraOpNumThreads")) {
    rae_onnx_api->ReleaseSessionOptions(options);
    return 0;
  }
  OrtSession* session = NULL;
  int failed = rae_onnx_status(rae_onnx_api->CreateSession(rae_onnx_env, (const ORTCHAR_T*)pathZ, options, &session), "the model");
  rae_onnx_api->ReleaseSessionOptions(options);
  if (failed) return 0;
  memset(&rae_onnx_sessions[slot], 0, sizeof rae_onnx_sessions[slot]);
  rae_onnx_sessions[slot].session = session;
  return slot + 1;
}

void rae_onnx_session_close(int64_t session) {
  RaeOnnxSession* s = rae_onnx_session_at(session);
  if (!s) return;
  rae_onnx_clear_inputs(s);
  rae_onnx_clear_outputs(s);
  rae_onnx_api->ReleaseSession(s->session);
  s->session = NULL;
}

static int64_t rae_onnx_input(int64_t session, uint8_t* nameZ, const void* data, size_t elementSize, int64_t count,
                              int64_t* shape, int64_t rank, ONNXTensorElementDataType type) {
  RaeOnnxSession* s = rae_onnx_session_at(session);
  if (!s) return -1;
  if (s->inputCount >= RAE_ONNX_IO) {
    rae_onnx_fail("too many inputs (16)");
    return -1;
  }
  int64_t elements = 1;
  for (int64_t i = 0; i < rank; i++) elements *= shape[i];
  if (elements != count) {
    snprintf(rae_onnx_error, sizeof rae_onnx_error, "input %s: its shape holds %lld elements, %lld given", (const char*)nameZ,
             (long long)elements, (long long)count);
    return -1;
  }
  size_t bytes = (size_t)count * elementSize;
  void* copy = malloc(bytes ? bytes : 1);
  if (bytes) memcpy(copy, data, bytes);
  OrtValue* value = NULL;
  if (rae_onnx_status(rae_onnx_api->CreateTensorWithDataAsOrtValue(rae_onnx_memory, copy, bytes, shape, (size_t)rank, type, &value),
                      "an input tensor")) {
    free(copy);
    return -1;
  }
  s->inputs[s->inputCount] = value;
  s->inputNames[s->inputCount] = strdup((const char*)nameZ);
  s->inputData[s->inputCount] = copy;
  s->inputCount++;
  return 0;
}

int64_t rae_onnx_input_float(int64_t session, uint8_t* nameZ, float* data, int64_t count, int64_t* shape, int64_t rank) {
  return rae_onnx_input(session, nameZ, data, sizeof(float), count, shape, rank, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
}

int64_t rae_onnx_input_int64(int64_t session, uint8_t* nameZ, int64_t* data, int64_t count, int64_t* shape, int64_t rank) {
  return rae_onnx_input(session, nameZ, data, sizeof(int64_t), count, shape, rank, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64);
}

int64_t rae_onnx_run(int64_t session, uint8_t* namesZ, int64_t outputCount) {
  RaeOnnxSession* s = rae_onnx_session_at(session);
  if (!s) return -1;
  rae_onnx_clear_outputs(s);
  if (outputCount < 1 || outputCount > RAE_ONNX_IO) {
    rae_onnx_clear_inputs(s);
    rae_onnx_fail("a run asks for 1 to 16 outputs");
    return -1;
  }
  const char* outputNames[RAE_ONNX_IO];
  const char* at = (const char*)namesZ;
  for (int64_t i = 0; i < outputCount; i++) {
    outputNames[i] = at;
    at += strlen(at) + 1;
  }
  const OrtValue* inputs[RAE_ONNX_IO];
  for (int64_t i = 0; i < s->inputCount; i++) inputs[i] = s->inputs[i];
  int failed = rae_onnx_status(rae_onnx_api->Run(s->session, NULL, (const char* const*)s->inputNames, inputs, (size_t)s->inputCount,
                                                 outputNames, (size_t)outputCount, s->outputs),
                               "the run");
  rae_onnx_clear_inputs(s);
  if (failed) return -1;
  s->outputCount = outputCount;
  return 0;
}

static OrtValue* rae_onnx_output_at(int64_t session, int64_t output) {
  RaeOnnxSession* s = rae_onnx_session_at(session);
  if (!s || output < 0 || output >= s->outputCount) return NULL;
  return s->outputs[output];
}

/* The output's shape: its element count, rank and dimensions (into `dims`, up to 16) */
static int64_t rae_onnx_shape(OrtValue* value, int64_t* rank, int64_t* dims) {
  OrtTensorTypeAndShapeInfo* info = NULL;
  if (rae_onnx_status(rae_onnx_api->GetTensorTypeAndShape(value, &info), "an output's shape")) return -1;
  size_t count = 0, dimensions = 0;
  if (rae_onnx_status(rae_onnx_api->GetTensorShapeElementCount(info, &count), "an output's element count") ||
      rae_onnx_status(rae_onnx_api->GetDimensionsCount(info, &dimensions), "an output's rank")) {
    rae_onnx_api->ReleaseTensorTypeAndShapeInfo(info);
    return -1;
  }
  if (dimensions > 16) dimensions = 16;
  if (dims && rae_onnx_status(rae_onnx_api->GetDimensions(info, dims, dimensions), "an output's dimensions")) {
    rae_onnx_api->ReleaseTensorTypeAndShapeInfo(info);
    return -1;
  }
  if (rank) *rank = (int64_t)dimensions;
  rae_onnx_api->ReleaseTensorTypeAndShapeInfo(info);
  return (int64_t)count;
}

int64_t rae_onnx_output_count(int64_t session, int64_t output) {
  OrtValue* value = rae_onnx_output_at(session, output);
  return value ? rae_onnx_shape(value, NULL, NULL) : -1;
}

int64_t rae_onnx_output_rank(int64_t session, int64_t output) {
  OrtValue* value = rae_onnx_output_at(session, output);
  int64_t rank = -1;
  if (value) rae_onnx_shape(value, &rank, NULL);
  return rank;
}

int64_t rae_onnx_output_dimension(int64_t session, int64_t output, int64_t index) {
  OrtValue* value = rae_onnx_output_at(session, output);
  int64_t rank = 0, dims[16];
  if (!value || rae_onnx_shape(value, &rank, dims) < 0 || index < 0 || index >= rank) return -1;
  return dims[index];
}

int64_t rae_onnx_output_float(int64_t session, int64_t output, float* into, int64_t capacity) {
  OrtValue* value = rae_onnx_output_at(session, output);
  if (!value) return -1;
  int64_t count = rae_onnx_shape(value, NULL, NULL);
  if (count < 0) return -1;
  float* data = NULL;
  if (rae_onnx_status(rae_onnx_api->GetTensorMutableData(value, (void**)&data), "an output's data")) return -1;
  int64_t n = count < capacity ? count : capacity;
  if (n > 0) memcpy(into, data, (size_t)n * sizeof(float));
  return count;
}

int64_t rae_onnx_error_length(void) { return (int64_t)strlen(rae_onnx_error); }
void rae_onnx_error_copy(uint8_t* into) { memcpy(into, rae_onnx_error, strlen(rae_onnx_error)); }
