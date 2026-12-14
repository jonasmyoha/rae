/* lib/wasm's glue over WAMR (compiler/runtime/runtime_wasm_embed.h). WAMR calls are one each; the
 * worker thread and the host-call mailbox are what a callback-free Rae needs
 * to answer imports (see runtime_wasm_embed.h). */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/random.h>
#endif

#include "wasm_export.h"
#include "runtime_wasm_embed.h"

#define RAE_WASM_MAX_VALUES 32
#define RAE_WASM_ERROR_BYTES 256

static pthread_mutex_t rae_wasm_global = PTHREAD_MUTEX_INITIALIZER;
static int rae_wasm_ready = 0;
static __thread char rae_wasm_error[RAE_WASM_ERROR_BYTES];

static void rae_wasm_set_error(const char* text) {
  snprintf(rae_wasm_error, sizeof rae_wasm_error, "%s", text ? text : "");
}

int64_t rae_wasm_init(void) {
  pthread_mutex_lock(&rae_wasm_global);
  if (!rae_wasm_ready) {
    RuntimeInitArgs args;
    memset(&args, 0, sizeof args);
    args.mem_alloc_type = Alloc_With_System_Allocator;
    rae_wasm_ready = wasm_runtime_full_init(&args) ? 1 : 0;
  }
  pthread_mutex_unlock(&rae_wasm_global);
  return rae_wasm_ready;
}

int64_t rae_wasm_last_error_length(void) { return (int64_t)strlen(rae_wasm_error); }
void rae_wasm_last_error_copy(uint8_t* into) { memcpy(into, rae_wasm_error, strlen(rae_wasm_error)); }

/* ----- modules ----- */

typedef struct RaeWasmModule {
  wasm_module_t module;
  /* the bytes as given, and the copy the current load uses (WAMR's loader
   * may write into its buffer, which must live until the module is unloaded) */
  uint8_t* bytes;
  uint8_t* loaded;
  uint32_t size;
  /* the trampoline's registry id of each function import granted; -1 not */
  int64_t* granted;
  int32_t import_count;
} RaeWasmModule;

/* How a direct call (rae_wasm_call_direct, on the caller's thread) answers an
 * import: lib/wasm decides by its name (wasm/Wasm wasmDirectAnswerCode, the
 * same answers wasm/WasiMinimal gives through wasmCall); NEEDS_HOST traps,
 * as only wasmCall can ask the program's host. */
enum {
  RAE_WASM_ANSWER_NEEDS_HOST = 0,
  RAE_WASM_ANSWER_FD_WRITE = 1,
  RAE_WASM_ANSWER_ZERO_SIZES = 2,
  RAE_WASM_ANSWER_SUCCESS = 3,
  RAE_WASM_ANSWER_CLOCK_TIME = 4,
  RAE_WASM_ANSWER_CLOCK_RES = 5,
  RAE_WASM_ANSWER_RANDOM = 6,
  RAE_WASM_ANSWER_EXIT = 7,
  RAE_WASM_ANSWER_BAD_FILE = 8,
  RAE_WASM_ANSWER_NOT_SUPPORTED = 9,
  RAE_WASM_ANSWER_REFUSED = 10,
  /* the files capability (rae_wasm_grant_folder): one folder, read only */
  RAE_WASM_ANSWER_PRESTAT_GET = 11,
  RAE_WASM_ANSWER_PRESTAT_DIR_NAME = 12,
  RAE_WASM_ANSWER_PATH_OPEN = 13,
  RAE_WASM_ANSWER_FD_READ = 14,
  RAE_WASM_ANSWER_FD_SEEK = 15,
  RAE_WASM_ANSWER_FD_CLOSE = 16,
  RAE_WASM_ANSWER_FDSTAT_GET = 17,
  RAE_WASM_ANSWER_FDSTAT_SET_FLAGS = 18,
  RAE_WASM_ANSWER_FILESTAT_GET = 19,
  RAE_WASM_ANSWER_PATH_FILESTAT_GET = 20
};

static wasm_module_t rae_wasm_load_bytes(RaeWasmModule* m) {
  char error[RAE_WASM_ERROR_BYTES] = "";
  free(m->loaded);
  m->loaded = (uint8_t*)malloc(m->size > 0 ? m->size : 1);
  if (!m->loaded) { rae_wasm_set_error("out of memory"); return NULL; }
  memcpy(m->loaded, m->bytes, m->size);
  wasm_module_t module = wasm_runtime_load(m->loaded, m->size, error, sizeof error);
  if (!module) {
#if !defined(WASM_ENABLE_AOT) || WASM_ENABLE_AOT == 0
    if (m->size >= 4 && memcmp(m->loaded, "\0aot", 4) == 0)
      snprintf(error, sizeof error, "an AOT module, and this program's WASM runtime has no AOT loader (an iOS build interprets the .wasm)");
#endif
    rae_wasm_set_error(error);
  }
  return module;
}

int64_t rae_wasm_load(uint8_t* bytes, int64_t offset, int64_t count) {
  if (!rae_wasm_init()) { rae_wasm_set_error("the WASM runtime could not start"); return 0; }
  RaeWasmModule* m = (RaeWasmModule*)calloc(1, sizeof *m);
  if (!m) return 0;
  m->size = (uint32_t)count;
  m->bytes = (uint8_t*)malloc(count > 0 ? (size_t)count : 1);
  if (!m->bytes) { free(m); return 0; }
  memcpy(m->bytes, bytes + offset, (size_t)count);
  m->module = rae_wasm_load_bytes(m);
  if (!m->module) { free(m->loaded); free(m->bytes); free(m); return 0; }
  m->import_count = wasm_runtime_get_import_count(m->module);
  m->granted = (int64_t*)malloc(sizeof(int64_t) * (size_t)(m->import_count > 0 ? m->import_count : 1));
  for (int32_t i = 0; i < m->import_count; i++) m->granted[i] = -1;
  return (int64_t)(intptr_t)m;
}

void rae_wasm_unload(int64_t handle) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  if (!m) return;
  if (m->module) wasm_runtime_unload(m->module);
  free(m->granted);
  free(m->loaded);
  free(m->bytes);
  free(m);
}

static int rae_wasm_import(int64_t handle, int64_t index, wasm_import_t* import) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  if (!m || index < 0 || index >= m->import_count) return 0;
  wasm_runtime_get_import_type(m->module, (int32_t)index, import);
  return 1;
}

int64_t rae_wasm_import_count(int64_t handle) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  return m ? m->import_count : 0;
}

int64_t rae_wasm_import_kind(int64_t handle, int64_t index) {
  wasm_import_t import;
  if (!rae_wasm_import(handle, index, &import)) return -1;
  switch (import.kind) {
    case WASM_IMPORT_EXPORT_KIND_FUNC: return 0;
    case WASM_IMPORT_EXPORT_KIND_TABLE: return 1;
    case WASM_IMPORT_EXPORT_KIND_MEMORY: return 2;
    case WASM_IMPORT_EXPORT_KIND_GLOBAL: return 3;
    default: return -1;
  }
}

int64_t rae_wasm_import_module_length(int64_t handle, int64_t index) {
  wasm_import_t import;
  return rae_wasm_import(handle, index, &import) ? (int64_t)strlen(import.module_name) : 0;
}
void rae_wasm_import_module_copy(int64_t handle, int64_t index, uint8_t* into) {
  wasm_import_t import;
  if (rae_wasm_import(handle, index, &import)) memcpy(into, import.module_name, strlen(import.module_name));
}
int64_t rae_wasm_import_name_length(int64_t handle, int64_t index) {
  wasm_import_t import;
  return rae_wasm_import(handle, index, &import) ? (int64_t)strlen(import.name) : 0;
}
void rae_wasm_import_name_copy(int64_t handle, int64_t index, uint8_t* into) {
  wasm_import_t import;
  if (rae_wasm_import(handle, index, &import)) memcpy(into, import.name, strlen(import.name));
}

static int64_t rae_wasm_kind_of(wasm_valkind_t kind) {
  switch (kind) {
    case WASM_I32: return 0;
    case WASM_I64: return 1;
    case WASM_F32: return 2;
    case WASM_F64: return 3;
    default: return -1;
  }
}

int64_t rae_wasm_import_param_count(int64_t handle, int64_t index) {
  wasm_import_t import;
  if (!rae_wasm_import(handle, index, &import) || import.kind != WASM_IMPORT_EXPORT_KIND_FUNC) return 0;
  return wasm_func_type_get_param_count(import.u.func_type);
}
int64_t rae_wasm_import_param_kind(int64_t handle, int64_t index, int64_t param) {
  wasm_import_t import;
  if (!rae_wasm_import(handle, index, &import) || import.kind != WASM_IMPORT_EXPORT_KIND_FUNC) return -1;
  return rae_wasm_kind_of(wasm_func_type_get_param_valkind(import.u.func_type, (uint32_t)param));
}
int64_t rae_wasm_import_result_count(int64_t handle, int64_t index) {
  wasm_import_t import;
  if (!rae_wasm_import(handle, index, &import) || import.kind != WASM_IMPORT_EXPORT_KIND_FUNC) return 0;
  return wasm_func_type_get_result_count(import.u.func_type);
}
int64_t rae_wasm_import_result_kind(int64_t handle, int64_t index, int64_t result) {
  wasm_import_t import;
  if (!rae_wasm_import(handle, index, &import) || import.kind != WASM_IMPORT_EXPORT_KIND_FUNC) return -1;
  return rae_wasm_kind_of(wasm_func_type_get_result_valkind(import.u.func_type, (uint32_t)result));
}

/* ----- the trampoline's registry: (module name, field name) -> id ----- */

typedef struct RaeWasmName {
  char* module;
  char* name;
} RaeWasmName;

static RaeWasmName* rae_wasm_names = NULL;
static int64_t rae_wasm_name_count = 0;

static void rae_wasm_trampoline(wasm_exec_env_t exec_env, uint64_t* args);

/* The registry id of (module, name), registering the trampoline under it
 * the first time (WAMR keeps the NativeSymbol, so it is never freed) */
static int64_t rae_wasm_register(const char* module, const char* name) {
  pthread_mutex_lock(&rae_wasm_global);
  for (int64_t i = 0; i < rae_wasm_name_count; i++) {
    if (strcmp(rae_wasm_names[i].module, module) == 0 && strcmp(rae_wasm_names[i].name, name) == 0) {
      pthread_mutex_unlock(&rae_wasm_global);
      return i;
    }
  }
  RaeWasmName* grown = (RaeWasmName*)realloc(rae_wasm_names, sizeof(RaeWasmName) * (size_t)(rae_wasm_name_count + 1));
  if (!grown) { pthread_mutex_unlock(&rae_wasm_global); return -1; }
  rae_wasm_names = grown;
  int64_t id = rae_wasm_name_count++;
  rae_wasm_names[id].module = strdup(module);
  rae_wasm_names[id].name = strdup(name);
  NativeSymbol* symbol = (NativeSymbol*)calloc(1, sizeof(NativeSymbol));
  symbol->symbol = rae_wasm_names[id].name;
  symbol->func_ptr = (void*)rae_wasm_trampoline;
  symbol->signature = NULL;
  symbol->attachment = (void*)(intptr_t)(id + 1);
  wasm_runtime_register_natives_raw(rae_wasm_names[id].module, symbol, 1);
  pthread_mutex_unlock(&rae_wasm_global);
  return id;
}

int64_t rae_wasm_grant(int64_t handle, int64_t index) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  wasm_import_t import;
  if (!m || !rae_wasm_import(handle, index, &import) || import.kind != WASM_IMPORT_EXPORT_KIND_FUNC) return -1;
  m->granted[index] = rae_wasm_register(import.module_name, import.name);
  return m->granted[index] >= 0 ? 0 : -1;
}

/* The custom section `name` of a loaded module, as WAMR keeps it: an AOT
 * module's are the ones wamrc was told to emit (--emit-custom-sections). Its
 * length, -1 when the module has none of that name or WAMR keeps none (a
 * build without the AOT loader keeps none: lib/wasm reads a .wasm's itself) */
int64_t rae_wasm_section_length(int64_t handle, uint8_t* nameZ) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  uint32_t length = 0;
  if (!m || !m->module) return -1;
#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
  const uint8_t* section = wasm_runtime_get_custom_section(m->module, (const char*)nameZ, &length);
  return section ? (int64_t)length : -1;
#else
  (void)nameZ; (void)length;
  return -1;
#endif
}
void rae_wasm_section_copy(int64_t handle, uint8_t* nameZ, uint8_t* into) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  uint32_t length = 0;
  if (!m || !m->module) return;
#if WASM_ENABLE_LOAD_CUSTOM_SECTION != 0
  const uint8_t* section = wasm_runtime_get_custom_section(m->module, (const char*)nameZ, &length);
  if (section && length > 0) memcpy(into, section, length);
#else
  (void)nameZ; (void)into; (void)length;
#endif
}

int64_t rae_wasm_link(int64_t handle) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  if (!m) return -1;
  wasm_runtime_unload(m->module);
  m->module = NULL;
  m->module = rae_wasm_load_bytes(m);
  return m->module ? 0 : -1;
}

/* ----- instances ----- */

#define RAE_WASM_FILES 32
#define RAE_WASM_PREOPEN_FD 3

enum { RAE_WASM_IDLE, RAE_WASM_CALL, RAE_WASM_RUNNING, RAE_WASM_HOST, RAE_WASM_FINISHED, RAE_WASM_TRAPPED, RAE_WASM_QUIT };

typedef struct RaeWasmInstance {
  RaeWasmModule* module;
  wasm_module_inst_t inst;
  wasm_exec_env_t exec_env;
  uint32_t stack_bytes;
  pthread_t worker;
  pthread_mutex_t lock;
  pthread_cond_t changed;
  int state;
  int started;
  /* the call */
  char function[256];
  wasm_val_t args[RAE_WASM_MAX_VALUES];
  uint32_t arg_count;
  wasm_val_t results[RAE_WASM_MAX_VALUES];
  uint32_t result_count;
  char error[RAE_WASM_ERROR_BYTES];
  /* the waiting host call */
  int64_t host_import;
  wasm_val_t host_args[RAE_WASM_MAX_VALUES];
  uint32_t host_arg_count;
  wasm_val_t host_results[RAE_WASM_MAX_VALUES];
  uint32_t host_result_count;
  int host_trap;
  char host_message[RAE_WASM_ERROR_BYTES];
  /* a direct call: its execution environment, made on (and only used on) the
   * thread that made it; set while one runs; what it wrote to stdout and
   * stderr, until lib/wasm takes it */
  wasm_exec_env_t direct_env;
  pthread_t direct_thread;
  int direct;
  /* how a direct call answers each import (RAE_WASM_ANSWER_*), and the trap
   * text of one that is refused; set by lib/wasm (rae_wasm_direct_answer) */
  int8_t* answers;
  char** answer_messages;
  char* log;
  size_t log_length;
  size_t log_capacity;
  /* the export the last call prepared, and its parameters' kinds: the next
   * call of the same name skips the lookup (a frame calls one export over
   * and over) */
  wasm_function_inst_t prepared;
  wasm_valkind_t prepared_kinds[RAE_WASM_MAX_VALUES];
  /* the files capability: the folder granted (its real path, "" for none), which the guest sees
   * as the preopened "." at fd 3, and the files it opened (guest fd 4 + i, -1 when free) */
  char files_root[PATH_MAX];
  int files[RAE_WASM_FILES];
} RaeWasmInstance;

static wasm_valkind_t rae_wasm_valkind(int64_t kind) {
  switch (kind) {
    case 1: return WASM_I64;
    case 2: return WASM_F32;
    case 3: return WASM_F64;
    default: return WASM_I32;
  }
}

static void rae_wasm_run_call(RaeWasmInstance* c) {
  wasm_function_inst_t function = wasm_runtime_lookup_function(c->inst, c->function);
  int ok = function && wasm_runtime_call_wasm_a(c->exec_env, function, c->result_count, c->results,
                                                c->arg_count, c->args);
  pthread_mutex_lock(&c->lock);
  if (ok) {
    c->state = RAE_WASM_FINISHED;
  } else {
    const char* exception = wasm_runtime_get_exception(c->inst);
    snprintf(c->error, sizeof c->error, "%s", exception ? exception : "the call failed");
    wasm_runtime_clear_exception(c->inst);
    c->state = RAE_WASM_TRAPPED;
  }
  pthread_cond_broadcast(&c->changed);
  pthread_mutex_unlock(&c->lock);
}

static void* rae_wasm_worker(void* argument) {
  RaeWasmInstance* c = (RaeWasmInstance*)argument;
  wasm_runtime_init_thread_env();
  c->exec_env = wasm_runtime_create_exec_env(c->inst, c->stack_bytes);
  pthread_mutex_lock(&c->lock);
  c->started = c->exec_env ? 1 : -1;
  pthread_cond_broadcast(&c->changed);
  for (;;) {
    while (c->state != RAE_WASM_CALL && c->state != RAE_WASM_QUIT) pthread_cond_wait(&c->changed, &c->lock);
    if (c->state == RAE_WASM_QUIT) break;
    c->state = RAE_WASM_RUNNING;
    pthread_mutex_unlock(&c->lock);
    rae_wasm_run_call(c);
    pthread_mutex_lock(&c->lock);
  }
  pthread_mutex_unlock(&c->lock);
  if (c->exec_env) wasm_runtime_destroy_exec_env(c->exec_env);
  wasm_runtime_destroy_thread_env();
  return NULL;
}

/* ----- a direct call's answers (on the caller's thread, no Rae host) ----- */

static void rae_wasm_log_append(RaeWasmInstance* c, const uint8_t* bytes, size_t count) {
  if (c->log_length + count > c->log_capacity) {
    size_t capacity = c->log_capacity ? c->log_capacity * 2 : 256;
    while (capacity < c->log_length + count) capacity *= 2;
    char* grown = (char*)realloc(c->log, capacity);
    if (!grown) return;
    c->log = grown;
    c->log_capacity = capacity;
  }
  memcpy(c->log + c->log_length, bytes, count);
  c->log_length += count;
}

static int rae_wasm_app_bytes(wasm_module_inst_t inst, uint64_t address, uint64_t count, uint8_t** native) {
  if (!wasm_runtime_validate_app_addr(inst, address, count)) {
    wasm_runtime_clear_exception(inst);
    return 0;
  }
  *native = (uint8_t*)wasm_runtime_addr_app_to_native(inst, address);
  return 1;
}

static void rae_wasm_store_u32(wasm_module_inst_t inst, uint64_t address, uint32_t value) {
  uint8_t* native;
  if (rae_wasm_app_bytes(inst, address, 4, &native)) memcpy(native, &value, 4);
}

static void rae_wasm_store_u64(wasm_module_inst_t inst, uint64_t address, uint64_t value) {
  uint8_t* native;
  if (rae_wasm_app_bytes(inst, address, 8, &native)) memcpy(native, &value, 8);
}

static void rae_wasm_errno(uint64_t* args, int32_t code) { memcpy(&args[0], &code, sizeof code); }

/* The clock Rae's nowNs reads (the runtime's rae_ext_nowNs, in the program
 * this glue is linked into): the same answer wasm/WasiMinimal gives */
int64_t rae_ext_nowNs(void);

/* ----- the files capability: one granted folder, read only (docs/wasm-embedding.md "Files") -----
 * WASI preview1's errno codes: 8 EBADF, 28 EINVAL, 44 ENOENT, 76 ENOTCAPABLE, 2 EACCES */

/* `path` (not NUL-terminated, `length` bytes) inside the granted folder, as a host path in `out`;
 * 0 when it is not allowed: absolute, a `..` that leaves the folder, or (followed) outside it.
 * Its parts are resolved first, by name: `.` is nothing, `..` takes back the part before it
 * ("packages/theme/scenes/../fonts/x" is "packages/theme/fonts/x"), and one with nothing before
 * it would leave the folder. The link check after it still holds what the names point at. */
static int rae_wasm_file_path(RaeWasmInstance* c, const uint8_t* path, uint32_t length, char* out, size_t cap) {
  if (!c->files_root[0] || length == 0 || length >= PATH_MAX - 1 || path[0] == '/') return 0;
  char relative[PATH_MAX];
  memcpy(relative, path, length);
  relative[length] = '\0';
  if (memchr(relative, '\0', length)) return 0;
  char resolved[PATH_MAX];
  size_t resolved_length = 0;
  for (char* part = relative; part && *part; ) {
    char* slash = strchr(part, '/');
    size_t part_length = slash ? (size_t)(slash - part) : strlen(part);
    if (part_length == 2 && part[0] == '.' && part[1] == '.') {
      if (resolved_length == 0) return 0;
      while (resolved_length > 0 && resolved[resolved_length - 1] != '/') resolved_length--;
      if (resolved_length > 0) resolved_length--;
    } else if (part_length > 0 && !(part_length == 1 && part[0] == '.')) {
      if (resolved_length > 0) resolved[resolved_length++] = '/';
      memcpy(resolved + resolved_length, part, part_length);
      resolved_length += part_length;
    }
    part = slash ? slash + 1 : NULL;
  }
  if (resolved_length == 0) return 0;
  resolved[resolved_length] = '\0';
  int written = snprintf(out, cap, "%s/%s", c->files_root, resolved);
  if (written < 0 || (size_t)written >= cap) return 0;
  char real[PATH_MAX];
  if (realpath(out, real)) {
    size_t root_length = strlen(c->files_root);
    if (strncmp(real, c->files_root, root_length) != 0 || (real[root_length] != '/' && real[root_length] != '\0')) return 0;
  }
  return 1;
}

static int rae_wasm_file_slot(RaeWasmInstance* c, int32_t fd) {
  int slot = fd - RAE_WASM_PREOPEN_FD - 1;
  return slot >= 0 && slot < RAE_WASM_FILES && c->files[slot] >= 0 ? slot : -1;
}

/* a WASI filestat (64 bytes) at `address` */
static void rae_wasm_store_filestat(wasm_module_inst_t inst, uint32_t address, const struct stat* st) {
  uint8_t* out;
  if (!rae_wasm_app_bytes(inst, address, 64, &out)) return;
  memset(out, 0, 64);
  uint64_t value = (uint64_t)st->st_dev; memcpy(out, &value, 8);
  value = (uint64_t)st->st_ino; memcpy(out + 8, &value, 8);
  out[16] = S_ISDIR(st->st_mode) ? 3 : 4;
  value = (uint64_t)st->st_nlink; memcpy(out + 24, &value, 8);
  value = (uint64_t)st->st_size; memcpy(out + 32, &value, 8);
  value = (uint64_t)st->st_mtime * 1000000000ull;
  memcpy(out + 40, &value, 8); memcpy(out + 48, &value, 8); memcpy(out + 56, &value, 8);
}

static void rae_wasm_answer_file(RaeWasmInstance* c, wasm_module_inst_t inst, int answer, uint64_t* args) {
  int32_t fd = (int32_t)args[0];
  switch (answer) {
    case RAE_WASM_ANSWER_PRESTAT_GET: {
      if (fd != RAE_WASM_PREOPEN_FD || !c->files_root[0]) { rae_wasm_errno(args, 8); return; }
      uint8_t* out;
      if (!rae_wasm_app_bytes(inst, (uint32_t)args[1], 8, &out)) { rae_wasm_errno(args, 28); return; }
      memset(out, 0, 8);
      uint32_t name_length = 1;
      memcpy(out + 4, &name_length, 4);
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_PRESTAT_DIR_NAME: {
      if (fd != RAE_WASM_PREOPEN_FD || !c->files_root[0]) { rae_wasm_errno(args, 8); return; }
      uint8_t* out;
      if ((uint32_t)args[2] < 1 || !rae_wasm_app_bytes(inst, (uint32_t)args[1], 1, &out)) { rae_wasm_errno(args, 28); return; }
      out[0] = '.';
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_PATH_OPEN: {
      /* (dirfd, dirflags, path, path_len, oflags, rights_base, rights_inheriting, fdflags, fd_out) */
      uint32_t oflags = (uint32_t)args[4], fdflags = (uint32_t)args[7];
      if (fd != RAE_WASM_PREOPEN_FD || !c->files_root[0]) { rae_wasm_errno(args, 8); return; }
      /* creat 1, excl 4, trunc 8; append 1, dsync 2, rsync 8, sync 16: writing, which is refused */
      if ((oflags & (1 | 4 | 8)) || (fdflags & (1 | 2 | 8 | 16))) { rae_wasm_errno(args, 76); return; }
      uint8_t* path;
      uint32_t length = (uint32_t)args[3];
      if (!rae_wasm_app_bytes(inst, (uint32_t)args[2], length, &path)) { rae_wasm_errno(args, 28); return; }
      char host[PATH_MAX];
      if (!rae_wasm_file_path(c, path, length, host, sizeof host)) { rae_wasm_errno(args, 76); return; }
      int slot = -1;
      for (int i = 0; i < RAE_WASM_FILES && slot < 0; i++) if (c->files[i] < 0) slot = i;
      if (slot < 0) { rae_wasm_errno(args, 33); return; }  /* EMFILE */
      int file = open(host, O_RDONLY | O_CLOEXEC);
      if (file < 0) { rae_wasm_errno(args, 44); return; }
      c->files[slot] = file;
      rae_wasm_store_u32(inst, (uint32_t)args[8], (uint32_t)(RAE_WASM_PREOPEN_FD + 1 + slot));
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_FD_READ: {
      int slot = rae_wasm_file_slot(c, fd);
      if (slot < 0) { rae_wasm_errno(args, 8); return; }
      uint32_t iovs = (uint32_t)args[1], count = (uint32_t)args[2], total = 0;
      for (uint32_t i = 0; i < count; i++) {
        uint8_t* entry;
        if (!rae_wasm_app_bytes(inst, (uint64_t)iovs + (uint64_t)i * 8, 8, &entry)) { rae_wasm_errno(args, 28); return; }
        uint32_t address, length;
        memcpy(&address, entry, 4);
        memcpy(&length, entry + 4, 4);
        if (length == 0) continue;
        uint8_t* bytes;
        if (!rae_wasm_app_bytes(inst, address, length, &bytes)) { rae_wasm_errno(args, 28); return; }
        ssize_t got = read(c->files[slot], bytes, length);
        if (got < 0) { rae_wasm_errno(args, 29); return; }  /* EIO */
        total += (uint32_t)got;
        if ((uint32_t)got < length) break;
      }
      rae_wasm_store_u32(inst, (uint32_t)args[3], total);
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_FD_SEEK: {
      int slot = rae_wasm_file_slot(c, fd);
      if (slot < 0) { rae_wasm_errno(args, 8); return; }
      int whence = (int)(uint8_t)args[2];
      off_t at = lseek(c->files[slot], (off_t)(int64_t)args[1], whence == 1 ? SEEK_CUR : whence == 2 ? SEEK_END : SEEK_SET);
      if (at < 0) { rae_wasm_errno(args, 28); return; }
      rae_wasm_store_u64(inst, (uint32_t)args[3], (uint64_t)at);
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_FD_CLOSE: {
      int slot = rae_wasm_file_slot(c, fd);
      if (slot < 0) { rae_wasm_errno(args, 8); return; }
      close(c->files[slot]);
      c->files[slot] = -1;
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_FDSTAT_GET: {
      int slot = rae_wasm_file_slot(c, fd);
      int preopen = fd == RAE_WASM_PREOPEN_FD && c->files_root[0];
      if (slot < 0 && !preopen) { rae_wasm_errno(args, 8); return; }
      uint8_t* out;
      if (!rae_wasm_app_bytes(inst, (uint32_t)args[1], 24, &out)) { rae_wasm_errno(args, 28); return; }
      memset(out, 0, 24);
      out[0] = preopen ? 3 : 4;
      uint64_t rights = ~(uint64_t)0;
      memcpy(out + 8, &rights, 8);
      memcpy(out + 16, &rights, 8);
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_FDSTAT_SET_FLAGS:
      rae_wasm_errno(args, rae_wasm_file_slot(c, fd) >= 0 ? 0 : 8);
      return;
    case RAE_WASM_ANSWER_FILESTAT_GET: {
      int slot = rae_wasm_file_slot(c, fd);
      struct stat st;
      if (slot >= 0 ? fstat(c->files[slot], &st) != 0
                    : !(fd == RAE_WASM_PREOPEN_FD && c->files_root[0] && stat(c->files_root, &st) == 0)) {
        rae_wasm_errno(args, 8);
        return;
      }
      rae_wasm_store_filestat(inst, (uint32_t)args[1], &st);
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_PATH_FILESTAT_GET: {
      /* (dirfd, flags, path, path_len, buf) */
      if (fd != RAE_WASM_PREOPEN_FD || !c->files_root[0]) { rae_wasm_errno(args, 8); return; }
      uint8_t* path;
      uint32_t length = (uint32_t)args[3];
      if (!rae_wasm_app_bytes(inst, (uint32_t)args[2], length, &path)) { rae_wasm_errno(args, 28); return; }
      char host[PATH_MAX];
      struct stat st;
      if (!rae_wasm_file_path(c, path, length, host, sizeof host)) { rae_wasm_errno(args, 76); return; }
      if (stat(host, &st) != 0) { rae_wasm_errno(args, 44); return; }
      rae_wasm_store_filestat(inst, (uint32_t)args[4], &st);
      rae_wasm_errno(args, 0);
      return;
    }
  }
}

/* Grant the instance the folder `folderZ` for its direct calls' file reads; "" takes it away.
 * 0 when it is not a folder */
int64_t rae_wasm_grant_folder(int64_t handle, uint8_t* folderZ) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return 0;
  c->files_root[0] = '\0';
  if (!folderZ || !folderZ[0]) return 1;
  char real[PATH_MAX];
  struct stat st;
  if (!realpath((const char*)folderZ, real) || stat(real, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;
  snprintf(c->files_root, sizeof c->files_root, "%s", real);
  return 1;
}

static void rae_wasm_answer_direct(RaeWasmInstance* c, wasm_module_inst_t inst, int64_t import, uint64_t* args) {
  int answer = c->answers ? c->answers[import] : RAE_WASM_ANSWER_NEEDS_HOST;
  switch (answer) {
    case RAE_WASM_ANSWER_FD_WRITE: {
      int32_t fd = (int32_t)args[0];
      uint32_t iovs = (uint32_t)args[1], count = (uint32_t)args[2], written = (uint32_t)args[3];
      if (fd != 1 && fd != 2) { rae_wasm_errno(args, 8); return; }
      uint32_t total = 0;
      for (uint32_t i = 0; i < count; i++) {
        uint8_t* entry;
        if (!rae_wasm_app_bytes(inst, (uint64_t)iovs + (uint64_t)i * 8, 8, &entry)) {
          wasm_runtime_set_exception(inst, "fd_write: an iovec outside the memory");
          return;
        }
        uint32_t address, length;
        memcpy(&address, entry, 4);
        memcpy(&length, entry + 4, 4);
        if (length == 0) continue;
        uint8_t* bytes;
        if (!rae_wasm_app_bytes(inst, address, length, &bytes)) {
          wasm_runtime_set_exception(inst, "fd_write: an iovec outside the memory");
          return;
        }
        rae_wasm_log_append(c, bytes, length);
        total += length;
      }
      rae_wasm_store_u32(inst, written, total);
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_ZERO_SIZES:
      rae_wasm_store_u32(inst, (uint32_t)args[0], 0);
      rae_wasm_store_u32(inst, (uint32_t)args[1], 0);
      rae_wasm_errno(args, 0);
      return;
    case RAE_WASM_ANSWER_SUCCESS: rae_wasm_errno(args, 0); return;
    case RAE_WASM_ANSWER_CLOCK_TIME:
      rae_wasm_store_u64(inst, (uint32_t)args[2], (uint64_t)rae_ext_nowNs());
      rae_wasm_errno(args, 0);
      return;
    case RAE_WASM_ANSWER_CLOCK_RES:
      rae_wasm_store_u64(inst, (uint32_t)args[1], 1000);
      rae_wasm_errno(args, 0);
      return;
    case RAE_WASM_ANSWER_RANDOM: {
      uint8_t* bytes;
      uint32_t length = (uint32_t)args[1];
      if (!rae_wasm_app_bytes(inst, (uint32_t)args[0], length, &bytes)) {
        wasm_runtime_set_exception(inst, "random_get: outside the memory");
        return;
      }
#if defined(__APPLE__)
      arc4random_buf(bytes, length);
#else
      if (getrandom(bytes, length, 0) != (ssize_t)length) {
        wasm_runtime_set_exception(inst, "random_get: no random bytes");
        return;
      }
#endif
      rae_wasm_errno(args, 0);
      return;
    }
    case RAE_WASM_ANSWER_EXIT: {
      char message[64];
      snprintf(message, sizeof message, "exit %d", (int32_t)args[0]);
      wasm_runtime_set_exception(inst, message);
      return;
    }
    case RAE_WASM_ANSWER_BAD_FILE: rae_wasm_errno(args, 8); return;
    case RAE_WASM_ANSWER_NOT_SUPPORTED: rae_wasm_errno(args, 52); return;
    case RAE_WASM_ANSWER_PRESTAT_GET: case RAE_WASM_ANSWER_PRESTAT_DIR_NAME: case RAE_WASM_ANSWER_PATH_OPEN:
    case RAE_WASM_ANSWER_FD_READ: case RAE_WASM_ANSWER_FD_SEEK: case RAE_WASM_ANSWER_FD_CLOSE:
    case RAE_WASM_ANSWER_FDSTAT_GET: case RAE_WASM_ANSWER_FDSTAT_SET_FLAGS: case RAE_WASM_ANSWER_FILESTAT_GET:
    case RAE_WASM_ANSWER_PATH_FILESTAT_GET:
      rae_wasm_answer_file(c, inst, answer, args);
      return;
    case RAE_WASM_ANSWER_REFUSED:
      wasm_runtime_set_exception(inst, c->answer_messages[import] ? c->answer_messages[import] : "refused");
      return;
    default: {
      char message[RAE_WASM_ERROR_BYTES];
      wasm_import_t type;
      wasm_runtime_get_import_type(c->module->module, (int32_t)import, &type);
      snprintf(message, sizeof message, "%s.%s needs the program's host: call it with wasmCall, not wasmCallDirect",
               type.module_name, type.name);
      wasm_runtime_set_exception(inst, message);
      return;
    }
  }
}

/* A granted import called: post the host call and wait for Rae's answer */
static void rae_wasm_trampoline(wasm_exec_env_t exec_env, uint64_t* args) {
  wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
  RaeWasmInstance* c = (RaeWasmInstance*)wasm_runtime_get_custom_data(inst);
  int64_t id = (int64_t)(intptr_t)wasm_runtime_get_function_attachment(exec_env) - 1;
  int64_t import = -1;
  for (int32_t i = 0; c && i < c->module->import_count; i++) {
    if (c->module->granted[i] == id) { import = i; break; }
  }
  if (!c || import < 0) {
    wasm_runtime_set_exception(inst, "an import that was not granted was called");
    return;
  }
  if (c->direct) {
    rae_wasm_answer_direct(c, inst, import, args);
    return;
  }
  /* The files capability answers here on the worker's thread too, with the direct calls' answers
   * (one implementation): a folder is granted (wasmGrantFolder, which also gives the instance its
   * answer table) and this import is one of the file calls. Without a folder the program's host
   * answers them (wasm/WasiMinimal: no such file). */
  if (c->files_root[0] && c->answers) {
    int answer = c->answers[import];
    if (answer >= RAE_WASM_ANSWER_PRESTAT_GET && answer <= RAE_WASM_ANSWER_PATH_FILESTAT_GET) {
      rae_wasm_answer_file(c, inst, answer, args);
      return;
    }
  }
  uint32_t params = (uint32_t)rae_wasm_import_param_count((int64_t)(intptr_t)c->module, import);
  uint32_t results = (uint32_t)rae_wasm_import_result_count((int64_t)(intptr_t)c->module, import);
  pthread_mutex_lock(&c->lock);
  c->host_import = import;
  c->host_arg_count = params;
  for (uint32_t i = 0; i < params && i < RAE_WASM_MAX_VALUES; i++) {
    wasm_valkind_t kind = rae_wasm_valkind(rae_wasm_import_param_kind((int64_t)(intptr_t)c->module, import, i));
    c->host_args[i].kind = kind;
    memcpy(&c->host_args[i].of, &args[i], sizeof(uint64_t));
  }
  c->host_result_count = results;
  for (uint32_t i = 0; i < results && i < RAE_WASM_MAX_VALUES; i++) {
    c->host_results[i].kind = rae_wasm_valkind(rae_wasm_import_result_kind((int64_t)(intptr_t)c->module, import, i));
    c->host_results[i].of.i64 = 0;
  }
  c->host_trap = 0;
  c->state = RAE_WASM_HOST;
  pthread_cond_broadcast(&c->changed);
  while (c->state == RAE_WASM_HOST) pthread_cond_wait(&c->changed, &c->lock);
  int trap = c->host_trap;
  if (!trap && results > 0) memcpy(&args[0], &c->host_results[0].of, sizeof(uint64_t));
  pthread_mutex_unlock(&c->lock);
  if (trap) wasm_runtime_set_exception(inst, c->host_message);
}

int64_t rae_wasm_instantiate(int64_t handle, int64_t stackBytes, int64_t heapBytes, int64_t maxMemoryPages) {
  RaeWasmModule* m = (RaeWasmModule*)(intptr_t)handle;
  if (!m) return 0;
  RaeWasmInstance* c = (RaeWasmInstance*)calloc(1, sizeof *c);
  if (!c) return 0;
  for (int i = 0; i < RAE_WASM_FILES; i++) c->files[i] = -1;
  c->module = m;
  c->stack_bytes = (uint32_t)stackBytes;
  char error[RAE_WASM_ERROR_BYTES] = "";
  InstantiationArgs args;
  memset(&args, 0, sizeof args);
  args.default_stack_size = (uint32_t)stackBytes;
  args.host_managed_heap_size = (uint32_t)heapBytes;
  args.max_memory_pages = (uint32_t)maxMemoryPages;
  c->inst = wasm_runtime_instantiate_ex(m->module, &args, error, sizeof error);
  if (!c->inst) { rae_wasm_set_error(error); free(c); return 0; }
  wasm_runtime_set_custom_data(c->inst, c);
  pthread_mutex_init(&c->lock, NULL);
  pthread_cond_init(&c->changed, NULL);
  c->state = RAE_WASM_IDLE;
  pthread_mutex_lock(&c->lock);
  if (pthread_create(&c->worker, NULL, rae_wasm_worker, c) != 0) {
    pthread_mutex_unlock(&c->lock);
    wasm_runtime_deinstantiate(c->inst);
    rae_wasm_set_error("no thread for the instance");
    free(c);
    return 0;
  }
  while (c->started == 0) pthread_cond_wait(&c->changed, &c->lock);
  int started = c->started;
  pthread_mutex_unlock(&c->lock);
  if (started < 0) {
    rae_wasm_set_error("the instance's execution environment could not be made");
    rae_wasm_destroy((int64_t)(intptr_t)c);
    return 0;
  }
  return (int64_t)(intptr_t)c;
}

void rae_wasm_destroy(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return;
  pthread_mutex_lock(&c->lock);
  c->state = RAE_WASM_QUIT;
  pthread_cond_broadcast(&c->changed);
  pthread_mutex_unlock(&c->lock);
  pthread_join(c->worker, NULL);
  if (c->direct_env) wasm_runtime_destroy_exec_env(c->direct_env);
  free(c->log);
  for (int i = 0; i < RAE_WASM_FILES; i++) if (c->files[i] >= 0) close(c->files[i]);
  for (int32_t i = 0; c->answer_messages && i < c->module->import_count; i++) free(c->answer_messages[i]);
  free(c->answer_messages);
  free(c->answers);
  wasm_runtime_deinstantiate(c->inst);
  pthread_mutex_destroy(&c->lock);
  pthread_cond_destroy(&c->changed);
  free(c);
}

void rae_wasm_arg(int64_t handle, int64_t index, int64_t kind, int64_t integer, double real) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= RAE_WASM_MAX_VALUES) return;
  wasm_val_t* value = &c->args[index];
  value->kind = rae_wasm_valkind(kind);
  switch (value->kind) {
    case WASM_I32: value->of.i32 = (int32_t)integer; break;
    case WASM_I64: value->of.i64 = integer; break;
    case WASM_F32: value->of.f32 = (float)real; break;
    default: value->of.f64 = real; break;
  }
}

/* Look up the export and fit the arguments set by rae_wasm_arg to its
 * parameters (with c->lock held): 0, or -1 no such function, -2 wrong
 * arguments */
static int64_t rae_wasm_prepare(RaeWasmInstance* c, uint8_t* nameZ, int64_t count, wasm_function_inst_t* found) {
  wasm_function_inst_t function = NULL;
  if (c->prepared && strcmp(c->function, (const char*)nameZ) == 0) {
    function = c->prepared;
    if ((int64_t)c->arg_count != count) return -2;
  } else {
    function = wasm_runtime_lookup_function(c->inst, (const char*)nameZ);
    if (!function) return -1;
    uint32_t params = wasm_func_get_param_count(function, c->inst);
    uint32_t results = wasm_func_get_result_count(function, c->inst);
    if ((int64_t)params != count || params > RAE_WASM_MAX_VALUES || results > RAE_WASM_MAX_VALUES) return -2;
    wasm_func_get_param_types(function, c->inst, c->prepared_kinds);
    wasm_valkind_t result_kinds[RAE_WASM_MAX_VALUES];
    wasm_func_get_result_types(function, c->inst, result_kinds);
    for (uint32_t i = 0; i < results; i++) c->results[i].kind = result_kinds[i];
    snprintf(c->function, sizeof c->function, "%s", (const char*)nameZ);
    c->arg_count = params;
    c->result_count = results;
    c->prepared = function;
  }
  for (uint32_t i = 0; i < c->arg_count; i++) {
    wasm_valkind_t kind = c->prepared_kinds[i];
    if (kind != c->args[i].kind) {
      /* the caller's number in the kind the function takes */
      wasm_val_t value = c->args[i];
      double real = value.kind == WASM_F32 ? value.of.f32 : value.kind == WASM_F64 ? value.of.f64 : 0;
      int64_t integer = value.kind == WASM_I32 ? value.of.i32 : value.kind == WASM_I64 ? value.of.i64 : (int64_t)real;
      if (value.kind == WASM_I32 || value.kind == WASM_I64) real = (double)integer;
      c->args[i].kind = kind;
      if (kind == WASM_I32) c->args[i].of.i32 = (int32_t)integer;
      else if (kind == WASM_I64) c->args[i].of.i64 = integer;
      else if (kind == WASM_F32) c->args[i].of.f32 = (float)real;
      else c->args[i].of.f64 = real;
    }
  }
  c->error[0] = '\0';
  *found = function;
  return 0;
}

int64_t rae_wasm_call_start(int64_t handle, uint8_t* nameZ, int64_t count) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return -1;
  pthread_mutex_lock(&c->lock);
  if (c->state == RAE_WASM_CALL || c->state == RAE_WASM_RUNNING || c->state == RAE_WASM_HOST) {
    pthread_mutex_unlock(&c->lock);
    return -3;
  }
  wasm_function_inst_t function;
  int64_t prepared = rae_wasm_prepare(c, nameZ, count, &function);
  if (prepared != 0) { pthread_mutex_unlock(&c->lock); return prepared; }
  c->state = RAE_WASM_CALL;
  pthread_cond_broadcast(&c->changed);
  pthread_mutex_unlock(&c->lock);
  return 0;
}

/* How a direct call on this instance answers import `index`
 * (RAE_WASM_ANSWER_*), and the trap text when it is refused */
void rae_wasm_direct_answer(int64_t handle, int64_t index, int64_t answer, uint8_t* messageZ) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->module->import_count) return;
  size_t count = (size_t)(c->module->import_count > 0 ? c->module->import_count : 1);
  if (!c->answers) c->answers = (int8_t*)calloc(count, sizeof(int8_t));
  if (!c->answer_messages) c->answer_messages = (char**)calloc(count, sizeof(char*));
  if (!c->answers || !c->answer_messages) return;
  c->answers[index] = (int8_t)answer;
  free(c->answer_messages[index]);
  c->answer_messages[index] = strdup(messageZ ? (const char*)messageZ : "");
}

/* WAMR's per-thread state, made once on each thread that calls directly */
static __thread int rae_wasm_thread_ready = 0;

/* Run the export on the caller's thread: no worker, no hand-off, no
 * watchdog (rae_wasm_terminate still stops it from another thread). Imports
 * are answered here as lib/wasm set (rae_wasm_direct_answer). 2 finished, 3
 * trapped (the results and the error as after rae_wasm_call_wait), or -1 no
 * such function, -2 wrong arguments, -3 a call is running, -4 no execution
 * environment for this thread. */
int64_t rae_wasm_call_direct(int64_t handle, uint8_t* nameZ, int64_t count) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return -1;
  pthread_mutex_lock(&c->lock);
  if (c->state == RAE_WASM_CALL || c->state == RAE_WASM_RUNNING || c->state == RAE_WASM_HOST) {
    pthread_mutex_unlock(&c->lock);
    return -3;
  }
  wasm_function_inst_t function;
  int64_t prepared = rae_wasm_prepare(c, nameZ, count, &function);
  if (prepared != 0) { pthread_mutex_unlock(&c->lock); return prepared; }
  c->state = RAE_WASM_RUNNING;
  pthread_mutex_unlock(&c->lock);
  if (!rae_wasm_thread_ready) {
    wasm_runtime_init_thread_env();
    rae_wasm_thread_ready = 1;
  }
  if (c->direct_env && !pthread_equal(c->direct_thread, pthread_self())) {
    wasm_runtime_destroy_exec_env(c->direct_env);
    c->direct_env = NULL;
  }
  if (!c->direct_env) {
    c->direct_env = wasm_runtime_create_exec_env(c->inst, c->stack_bytes);
    c->direct_thread = pthread_self();
  }
  if (!c->direct_env) {
    pthread_mutex_lock(&c->lock);
    c->state = RAE_WASM_IDLE;
    pthread_mutex_unlock(&c->lock);
    return -4;
  }
  c->direct = 1;
  int ok = wasm_runtime_call_wasm_a(c->direct_env, function, c->result_count, c->results, c->arg_count, c->args);
  c->direct = 0;
  pthread_mutex_lock(&c->lock);
  if (ok) {
    c->state = RAE_WASM_FINISHED;
  } else {
    const char* exception = wasm_runtime_get_exception(c->inst);
    snprintf(c->error, sizeof c->error, "%s", exception ? exception : "the call failed");
    wasm_runtime_clear_exception(c->inst);
    c->state = RAE_WASM_TRAPPED;
  }
  int state = c->state;
  pthread_mutex_unlock(&c->lock);
  return state == RAE_WASM_FINISHED ? 2 : 3;
}

/* What direct calls wrote to stdout and stderr since it was last taken */
int64_t rae_wasm_log_length(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  return c ? (int64_t)c->log_length : 0;
}
void rae_wasm_log_take(int64_t handle, uint8_t* into) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return;
  if (c->log_length > 0) memcpy(into, c->log, c->log_length);
  c->log_length = 0;
}

int64_t rae_wasm_call_wait(int64_t handle, int64_t timeoutMs) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return 3;
  struct timeval now;
  gettimeofday(&now, NULL);
  int64_t nanoseconds = (int64_t)now.tv_usec * 1000 + (timeoutMs % 1000) * 1000000;
  struct timespec deadline;
  deadline.tv_sec = now.tv_sec + (time_t)(timeoutMs / 1000) + (time_t)(nanoseconds / 1000000000);
  deadline.tv_nsec = (long)(nanoseconds % 1000000000);
  pthread_mutex_lock(&c->lock);
  while (c->state == RAE_WASM_CALL || c->state == RAE_WASM_RUNNING) {
    if (timeoutMs <= 0 || pthread_cond_timedwait(&c->changed, &c->lock, &deadline) != 0) break;
  }
  int state = c->state;
  pthread_mutex_unlock(&c->lock);
  if (state == RAE_WASM_HOST) return 1;
  if (state == RAE_WASM_FINISHED) return 2;
  if (state == RAE_WASM_TRAPPED) return 3;
  return 0;
}

int64_t rae_wasm_result_count(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  return c ? c->result_count : 0;
}
int64_t rae_wasm_result_kind(int64_t handle, int64_t index) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->result_count) return -1;
  return rae_wasm_kind_of(c->results[index].kind);
}
int64_t rae_wasm_result_int(int64_t handle, int64_t index) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->result_count) return 0;
  return c->results[index].kind == WASM_I32 ? c->results[index].of.i32 : c->results[index].of.i64;
}
double rae_wasm_result_float(int64_t handle, int64_t index) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->result_count) return 0;
  return c->results[index].kind == WASM_F32 ? c->results[index].of.f32 : c->results[index].of.f64;
}
int64_t rae_wasm_error_length(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  return c ? (int64_t)strlen(c->error) : 0;
}
void rae_wasm_error_copy(int64_t handle, uint8_t* into) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (c) memcpy(into, c->error, strlen(c->error));
}
void rae_wasm_terminate(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (c) wasm_runtime_terminate(c->inst);
}

/* ----- the waiting host call ----- */

int64_t rae_wasm_host_import(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  return c ? c->host_import : -1;
}
int64_t rae_wasm_host_arg_int(int64_t handle, int64_t index) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->host_arg_count) return 0;
  return c->host_args[index].kind == WASM_I32 ? c->host_args[index].of.i32 : c->host_args[index].of.i64;
}
double rae_wasm_host_arg_float(int64_t handle, int64_t index) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->host_arg_count) return 0;
  return c->host_args[index].kind == WASM_F32 ? c->host_args[index].of.f32 : c->host_args[index].of.f64;
}
void rae_wasm_host_result(int64_t handle, int64_t index, int64_t integer, double real) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || index < 0 || index >= c->host_result_count) return;
  wasm_val_t* value = &c->host_results[index];
  if (value->kind == WASM_I32) value->of.i32 = (int32_t)integer;
  else if (value->kind == WASM_I64) value->of.i64 = integer;
  else if (value->kind == WASM_F32) value->of.f32 = (float)real;
  else value->of.f64 = real;
}
static void rae_wasm_host_release(RaeWasmInstance* c) {
  pthread_mutex_lock(&c->lock);
  if (c->state == RAE_WASM_HOST) c->state = RAE_WASM_RUNNING;
  pthread_cond_broadcast(&c->changed);
  pthread_mutex_unlock(&c->lock);
}
void rae_wasm_host_answer(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (c) rae_wasm_host_release(c);
}
void rae_wasm_host_trap(int64_t handle, uint8_t* messageZ) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return;
  snprintf(c->host_message, sizeof c->host_message, "%s", (const char*)messageZ);
  c->host_trap = 1;
  rae_wasm_host_release(c);
}

/* ----- linear memory ----- */

int64_t rae_wasm_memory_size(int64_t handle) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c) return 0;
  wasm_memory_inst_t memory = wasm_runtime_get_default_memory(c->inst);
  if (!memory) return 0;
  return (int64_t)wasm_memory_get_cur_page_count(memory) * (int64_t)wasm_memory_get_bytes_per_page(memory);
}
int64_t rae_wasm_memory_read(int64_t handle, int64_t address, int64_t count, uint8_t* into) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || address < 0 || count < 0) return -1;
  if (count == 0) return 0;
  if (!wasm_runtime_validate_app_addr(c->inst, (uint64_t)address, (uint64_t)count)) {
    wasm_runtime_clear_exception(c->inst);
    return -1;
  }
  memcpy(into, wasm_runtime_addr_app_to_native(c->inst, (uint64_t)address), (size_t)count);
  return 0;
}
int64_t rae_wasm_memory_write(int64_t handle, int64_t address, uint8_t* from, int64_t offset, int64_t count) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || address < 0 || count < 0) return -1;
  if (count == 0) return 0;
  if (!wasm_runtime_validate_app_addr(c->inst, (uint64_t)address, (uint64_t)count)) {
    wasm_runtime_clear_exception(c->inst);
    return -1;
  }
  memcpy(wasm_runtime_addr_app_to_native(c->inst, (uint64_t)address), from + offset, (size_t)count);
  return 0;
}

/* 1 when `count` bytes at `address` are inside the instance's memory */
int64_t rae_wasm_memory_valid(int64_t handle, int64_t address, int64_t count) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || address < 0 || count < 0) return 0;
  if (!wasm_runtime_validate_app_addr(c->inst, (uint64_t)address, (uint64_t)(count > 0 ? count : 1))) {
    wasm_runtime_clear_exception(c->inst);
    return 0;
  }
  return 1;
}

/* A view of `count` bytes of the memory at `address`, read in place: its
 * native address (valid until the next call into the instance, which may
 * grow the memory), or 0 when the range is outside the memory */
void* rae_wasm_memory_pointer(int64_t handle, int64_t address, int64_t count) {
  RaeWasmInstance* c = (RaeWasmInstance*)(intptr_t)handle;
  if (!c || address < 0 || count < 0) return NULL;
  if (!wasm_runtime_validate_app_addr(c->inst, (uint64_t)address, (uint64_t)(count > 0 ? count : 1))) {
    wasm_runtime_clear_exception(c->inst);
    return NULL;
  }
  return wasm_runtime_addr_app_to_native(c->inst, (uint64_t)address);
}

/* One value at `offset` bytes into a view's native address (lib/wasm checks
 * the offset against the view's length first) */
int64_t rae_wasm_view_u8(void* pointer, int64_t offset) { return ((const uint8_t*)pointer)[offset]; }
int64_t rae_wasm_view_i32(void* pointer, int64_t offset) {
  int32_t value;
  memcpy(&value, (const uint8_t*)pointer + offset, 4);
  return value;
}
int64_t rae_wasm_view_i64(void* pointer, int64_t offset) {
  int64_t value;
  memcpy(&value, (const uint8_t*)pointer + offset, 8);
  return value;
}
double rae_wasm_view_f32(void* pointer, int64_t offset) {
  float value;
  memcpy(&value, (const uint8_t*)pointer + offset, 4);
  return value;
}
double rae_wasm_view_f64(void* pointer, int64_t offset) {
  double value;
  memcpy(&value, (const uint8_t*)pointer + offset, 8);
  return value;
}

