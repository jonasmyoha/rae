/* The C of lib/NativeLibrary (docs/hosted-target.md "The native library"): a shared library opened
 * in this process (dlopen, its symbols local to it), a function of it found by name and called with
 * 8-byte Ints, and memory at a native address read and written. Included by the library's
 * `cheader`; self-contained (static functions), so only a program that uses it has it. Not in a
 * WASM build: a module cannot load native code. */
#ifndef RAE_RUNTIME_NATIVE_LIBRARY_H
#define RAE_RUNTIME_NATIVE_LIBRARY_H

#include <stdint.h>
#include <string.h>

#if !defined(__wasm__) && !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <dlfcn.h>

/* Why the last open or lookup on this thread failed */
static _Thread_local char rae_native_library_message[1024];

static void rae_native_library_note(const char* message) {
  snprintf(rae_native_library_message, sizeof rae_native_library_message, "%s", message ? message : "");
}

/* A handle (0 when it could not be opened: rae_native_library_error says why) */
static int64_t rae_native_library_open(const uint8_t* pathZ) {
  void* handle = dlopen((const char*)pathZ, RTLD_NOW | RTLD_LOCAL);
  if (!handle) {
    rae_native_library_note(dlerror());
    return 0;
  }
  return (int64_t)(intptr_t)handle;
}

/* The function's address, 0 when the library has no such symbol */
static int64_t rae_native_library_symbol(int64_t library, const uint8_t* nameZ) {
  if (!library) return 0;
  dlerror();
  void* found = dlsym((void*)(intptr_t)library, (const char*)nameZ);
  if (!found) rae_native_library_note(dlerror());
  return (int64_t)(intptr_t)found;
}

static void rae_native_library_close(int64_t library) {
  if (library) dlclose((void*)(intptr_t)library);
}
#elif defined(_WIN32)
/* Platform reason: Windows' own loader calls (a .dll), where there is no dlopen. Declared here under
 * names of their own: this header is in the program's C, where windows.h' macros (near, far, small)
 * would change the program's names */
#include <stdio.h>
#include <wchar.h>
void* rae_kernel_load_library(const wchar_t* path) __asm__("LoadLibraryW");
void* rae_kernel_symbol(void* library, const char* name) __asm__("GetProcAddress");
int rae_kernel_free_library(void* library) __asm__("FreeLibrary");
unsigned long rae_kernel_full_path(const wchar_t* path, unsigned long size, wchar_t* full, wchar_t** file) __asm__("GetFullPathNameW");
int rae_kernel_to_wide(unsigned page, unsigned long flags, const char* text, int bytes, wchar_t* wide, int size) __asm__("MultiByteToWideChar");
unsigned long rae_kernel_last_error(void) __asm__("GetLastError");
unsigned long rae_kernel_message(unsigned long flags, const void* source, unsigned long code, unsigned long language,
                                 char* text, unsigned long size, void* arguments) __asm__("FormatMessageA");

/* Why the last open or lookup on this thread failed */
static _Thread_local char rae_native_library_message[1024];

static void rae_native_library_note(const char* what, const uint8_t* name) {
  unsigned long code = rae_kernel_last_error();
  char reason[512] = "";
  /* 0x1200: the system's message, with no inserts */
  rae_kernel_message(0x1200, NULL, code, 0, reason, sizeof reason, NULL);
  reason[strcspn(reason, "\r\n")] = 0;
  snprintf(rae_native_library_message, sizeof rae_native_library_message, "%s %s: %s (error %lu)", what,
           (const char*)name, reason, code);
}

/* By its full path: LoadLibrary looks for a relative one in other folders first. 65001: UTF-8 */
static int64_t rae_native_library_open(const uint8_t* pathZ) {
  wchar_t given[4096], full[4096];
  void* handle = NULL;
  if (rae_kernel_to_wide(65001, 0, (const char*)pathZ, -1, given, 4096) > 0) {
    unsigned long length = rae_kernel_full_path(given, 4096, full, NULL);
    if (length > 0 && length < 4096) handle = rae_kernel_load_library(full);
  }
  if (!handle) rae_native_library_note("cannot load", pathZ);
  return (int64_t)(intptr_t)handle;
}

static int64_t rae_native_library_symbol(int64_t library, const uint8_t* nameZ) {
  if (!library) return 0;
  void* found = rae_kernel_symbol((void*)(intptr_t)library, (const char*)nameZ);
  if (!found) rae_native_library_note("no function", nameZ);
  return (int64_t)(intptr_t)found;
}

static void rae_native_library_close(int64_t library) {
  if (library) rae_kernel_free_library((void*)(intptr_t)library);
}
#else
static char rae_native_library_message[1024] = "this platform cannot load a native library";
static int64_t rae_native_library_open(const uint8_t* pathZ) { (void)pathZ; return 0; }
static int64_t rae_native_library_symbol(int64_t library, const uint8_t* nameZ) {
  (void)library; (void)nameZ; return 0;
}
static void rae_native_library_close(int64_t library) { (void)library; }
#endif

/* The message's length, and up to `cap` of its bytes copied into `into` */
static int64_t rae_native_library_error(uint8_t* into, int64_t cap) {
  int64_t length = (int64_t)strlen(rae_native_library_message);
  if (into && cap > 0) memcpy(into, rae_native_library_message, (size_t)(length < cap ? length : cap));
  return length;
}

/* A call of a function that takes no argument or one 8-byte Int and gives an 8-byte Int */
static int64_t rae_native_call0(int64_t function) {
  return function ? ((int64_t (*)(void))(intptr_t)function)() : 0;
}

static int64_t rae_native_call1(int64_t function, int64_t argument) {
  return function ? ((int64_t (*)(int64_t))(intptr_t)function)(argument) : 0;
}

/* Memory at a native address */
static void* rae_native_pointer(int64_t address) { return (void*)(intptr_t)address; }

static int64_t rae_native_address(const void* pointer) { return (int64_t)(intptr_t)pointer; }

/* The length of the NUL-terminated text at a native address (0 for none) */
static int64_t rae_native_text_length(int64_t address) {
  return address ? (int64_t)strlen((const char*)(intptr_t)address) : 0;
}

static void rae_native_copy_in(int64_t address, const uint8_t* bytes, int64_t count) {
  if (address && bytes && count > 0) memcpy((void*)(intptr_t)address, bytes, (size_t)count);
}

static void rae_native_copy_out(int64_t address, uint8_t* into, int64_t count) {
  if (address && into && count > 0) memcpy(into, (const void*)(intptr_t)address, (size_t)count);
}

/* `count` bytes at a native address into a list's buffer, `offset` bytes into it */
static void rae_native_copy_out_at(int64_t address, void* into, int64_t offset, int64_t count) {
  if (address && into && offset >= 0 && count > 0)
    memcpy((uint8_t*)into + offset, (const void*)(intptr_t)address, (size_t)count);
}

#endif
