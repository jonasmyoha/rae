/* librae_wamr.a on Windows, where WAMR is not built yet (tools/wamr/build.sh): the functions of
 * compiler/runtime/runtime_wasm_embed.h with no WASM behind them. Loading a module fails with a
 * reason a program can show, so a program that imports wasm still builds and runs; without a
 * module there is no instance, and every other answer is "nothing". A hosted guest built --native
 * needs none of this. */
#include "runtime_wasm_embed.h"

#include <stddef.h>
#include <string.h>

static const char rae_wasm_error[] = "WASM modules do not run on Windows yet";

int64_t rae_wasm_init(void) { return 1; }
int64_t rae_wasm_last_error_length(void) { return (int64_t)strlen(rae_wasm_error); }
void rae_wasm_last_error_copy(uint8_t* into) { memcpy(into, rae_wasm_error, strlen(rae_wasm_error)); }

/* ----- modules ----- */
int64_t rae_wasm_load(uint8_t* bytes, int64_t offset, int64_t count) { (void)bytes; (void)offset; (void)count; return 0; }
int64_t rae_wasm_section_length(int64_t module, uint8_t* nameZ) { (void)module; (void)nameZ; return -1; }
void rae_wasm_section_copy(int64_t module, uint8_t* nameZ, uint8_t* into) { (void)module; (void)nameZ; (void)into; }
void rae_wasm_unload(int64_t module) { (void)module; }
int64_t rae_wasm_import_count(int64_t module) { (void)module; return 0; }
int64_t rae_wasm_import_kind(int64_t module, int64_t index) { (void)module; (void)index; return 0; }
int64_t rae_wasm_import_module_length(int64_t module, int64_t index) { (void)module; (void)index; return 0; }
void rae_wasm_import_module_copy(int64_t module, int64_t index, uint8_t* into) { (void)module; (void)index; (void)into; }
int64_t rae_wasm_import_name_length(int64_t module, int64_t index) { (void)module; (void)index; return 0; }
void rae_wasm_import_name_copy(int64_t module, int64_t index, uint8_t* into) { (void)module; (void)index; (void)into; }
int64_t rae_wasm_import_param_count(int64_t module, int64_t index) { (void)module; (void)index; return 0; }
int64_t rae_wasm_import_param_kind(int64_t module, int64_t index, int64_t param) { (void)module; (void)index; (void)param; return 0; }
int64_t rae_wasm_import_result_count(int64_t module, int64_t index) { (void)module; (void)index; return 0; }
int64_t rae_wasm_import_result_kind(int64_t module, int64_t index, int64_t result) { (void)module; (void)index; (void)result; return 0; }
int64_t rae_wasm_grant(int64_t module, int64_t index) { (void)module; (void)index; return 0; }
int64_t rae_wasm_link(int64_t module) { (void)module; return 0; }

/* ----- instances and calls ----- */
int64_t rae_wasm_instantiate(int64_t module, int64_t stackBytes, int64_t heapBytes, int64_t maxMemoryPages) {
  (void)module; (void)stackBytes; (void)heapBytes; (void)maxMemoryPages; return 0;
}
void rae_wasm_destroy(int64_t instance) { (void)instance; }
void rae_wasm_arg(int64_t instance, int64_t index, int64_t kind, int64_t integer, double real) {
  (void)instance; (void)index; (void)kind; (void)integer; (void)real;
}
int64_t rae_wasm_call_start(int64_t instance, uint8_t* nameZ, int64_t count) { (void)instance; (void)nameZ; (void)count; return -1; }
int64_t rae_wasm_call_wait(int64_t instance, int64_t timeoutMs) { (void)instance; (void)timeoutMs; return 3; }
int64_t rae_wasm_result_count(int64_t instance) { (void)instance; return 0; }
int64_t rae_wasm_result_kind(int64_t instance, int64_t index) { (void)instance; (void)index; return 0; }
int64_t rae_wasm_result_int(int64_t instance, int64_t index) { (void)instance; (void)index; return 0; }
double rae_wasm_result_float(int64_t instance, int64_t index) { (void)instance; (void)index; return 0.0; }
int64_t rae_wasm_error_length(int64_t instance) { (void)instance; return rae_wasm_last_error_length(); }
void rae_wasm_error_copy(int64_t instance, uint8_t* into) { (void)instance; rae_wasm_last_error_copy(into); }
int64_t rae_wasm_call_direct(int64_t instance, uint8_t* nameZ, int64_t count) { (void)instance; (void)nameZ; (void)count; return -1; }
void rae_wasm_direct_answer(int64_t instance, int64_t index, int64_t answer, uint8_t* messageZ) {
  (void)instance; (void)index; (void)answer; (void)messageZ;
}
int64_t rae_wasm_grant_folder(int64_t instance, uint8_t* folderZ) { (void)instance; (void)folderZ; return 0; }
int64_t rae_wasm_log_length(int64_t instance) { (void)instance; return 0; }
void rae_wasm_log_take(int64_t instance, uint8_t* into) { (void)instance; (void)into; }
void rae_wasm_terminate(int64_t instance) { (void)instance; }

/* ----- host calls ----- */
int64_t rae_wasm_host_import(int64_t instance) { (void)instance; return -1; }
int64_t rae_wasm_host_arg_int(int64_t instance, int64_t index) { (void)instance; (void)index; return 0; }
double rae_wasm_host_arg_float(int64_t instance, int64_t index) { (void)instance; (void)index; return 0.0; }
void rae_wasm_host_result(int64_t instance, int64_t index, int64_t integer, double real) {
  (void)instance; (void)index; (void)integer; (void)real;
}
void rae_wasm_host_answer(int64_t instance) { (void)instance; }
void rae_wasm_host_trap(int64_t instance, uint8_t* messageZ) { (void)instance; (void)messageZ; }

/* ----- memory ----- */
int64_t rae_wasm_memory_size(int64_t instance) { (void)instance; return 0; }
int64_t rae_wasm_memory_read(int64_t instance, int64_t address, int64_t count, uint8_t* into) {
  (void)instance; (void)address; (void)count; (void)into; return -1;
}
int64_t rae_wasm_memory_write(int64_t instance, int64_t address, uint8_t* from, int64_t offset, int64_t count) {
  (void)instance; (void)address; (void)from; (void)offset; (void)count; return -1;
}
int64_t rae_wasm_memory_valid(int64_t instance, int64_t address, int64_t count) { (void)instance; (void)address; (void)count; return 0; }
void* rae_wasm_memory_pointer(int64_t instance, int64_t address, int64_t count) { (void)instance; (void)address; (void)count; return NULL; }
/* (plain reads at a native address, as the glue's: a native guest's memory is read with them too) */
int64_t rae_wasm_view_u8(void* pointer, int64_t offset) { return ((const uint8_t*)pointer)[offset]; }
int64_t rae_wasm_view_i32(void* pointer, int64_t offset) { int32_t value; memcpy(&value, (const uint8_t*)pointer + offset, 4); return value; }
int64_t rae_wasm_view_i64(void* pointer, int64_t offset) { int64_t value; memcpy(&value, (const uint8_t*)pointer + offset, 8); return value; }
double rae_wasm_view_f32(void* pointer, int64_t offset) { float value; memcpy(&value, (const uint8_t*)pointer + offset, 4); return value; }
double rae_wasm_view_f64(void* pointer, int64_t offset) { double value; memcpy(&value, (const uint8_t*)pointer + offset, 8); return value; }
