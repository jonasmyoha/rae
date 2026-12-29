/* runtime_crash_windows.c - the crash handler on Windows, included by runtime_core_memory.c.
 *
 * Windows reports a bad access as an exception, not a signal: an unhandled-exception filter prints
 * the same lines as the POSIX handler and ends the process with the same exit code (128 + the
 * signal's number). The frames are module + offset, for `llvm-addr2line -e <program> <address>`. */

static const char* g_rae_program_name = "program";

/* See runtime_core_memory.c: what a phone's log pipe reads last */
void (*rae_crash_last_call)(void) = NULL;

static void rae_crash_write(const char* s) { if (s) _write(2, s, (unsigned)strlen(s)); }

static void rae_crash_write_hex(uintptr_t value) {
  char text[19] = "0x";
  for (int i = 0; i < 16; i++) text[2 + i] = "0123456789abcdef"[(value >> ((15 - i) * 4)) & 0xF];
  text[18] = '\0';
  rae_crash_write(text);
}

static void rae_crash_write_frames(void) {
  void* frames[48];
  USHORT count = CaptureStackBackTrace(0, 48, frames, NULL);
  for (USHORT i = 0; i < count; i++) {
    HMODULE module = NULL;
    char name[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)frames[i], &module);
    if (module) GetModuleFileNameA(module, name, sizeof name);
    const char* base = strrchr(name, '\\');
    rae_crash_write("[rae crash]   ");
    rae_crash_write(base ? base + 1 : name);
    rae_crash_write(" +");
    rae_crash_write_hex((uintptr_t)frames[i] - (uintptr_t)module);
    rae_crash_write("\n");
  }
}

static void rae_crash_exit(int sig) {
  if (rae_crash_last_call) rae_crash_last_call();
  _exit(128 + sig);
}

static LONG WINAPI rae_crash_filter(EXCEPTION_POINTERS* exception) {
  DWORD code = exception->ExceptionRecord->ExceptionCode;
  if (code == EXCEPTION_STACK_OVERFLOW) {
    rae_crash_write("rae: stack overflow (deep recursion?) in ");
    rae_crash_write(g_rae_program_name);
    rae_crash_write("\n");
    rae_crash_exit(SIGSEGV);
  }
  int sig = SIGSEGV;
  const char* what = "segmentation fault (invalid memory access)";
  if (code == EXCEPTION_ILLEGAL_INSTRUCTION) { sig = SIGILL; what = "illegal instruction"; }
  if (code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_INT_OVERFLOW || code == EXCEPTION_FLT_DIVIDE_BY_ZERO) {
    sig = SIGFPE;
    what = "arithmetic fault";
  }
  rae_crash_write("rae: ");
  rae_crash_write(what);
  rae_crash_write(" in ");
  rae_crash_write(g_rae_program_name);
  rae_crash_write("\n[rae crash] exception ");
  rae_crash_write_hex(code);
  rae_crash_write(" at ");
  rae_crash_write_hex((uintptr_t)exception->ExceptionRecord->ExceptionAddress);
  if (code == EXCEPTION_ACCESS_VIOLATION) {
    rae_crash_write(" fault address=");
    rae_crash_write_hex((uintptr_t)exception->ExceptionRecord->ExceptionInformation[1]);
  }
  rae_crash_write("\n[rae crash] on thread ");
  rae_crash_write(g_rae_thread_label ? g_rae_thread_label : "(no name)");
  rae_crash_write("\n");
  rae_crash_write_frames();
  rae_crash_exit(sig);
  return EXCEPTION_EXECUTE_HANDLER;
}

static void rae_crash_abort(int sig) {
  rae_crash_write("rae: abort in ");
  rae_crash_write(g_rae_program_name);
  rae_crash_write("\n");
  rae_crash_write_frames();
  rae_crash_exit(sig);
}

/* Room for the filter to run in after this thread's stack overflowed */
void rae_thread_install_altstack(void) {
  static __thread int installed = 0;
  if (installed) return;
  installed = 1;
  ULONG bytes = 64 * 1024;
  SetThreadStackGuarantee(&bytes);
}

__attribute__((constructor))
static void rae_install_crash_handler(void) {
#ifdef RAE_HOSTED_NATIVE
  return;
#endif
  if (getenv("RAE_NO_CRASH_HANDLER")) return;
  const char* program = getenv("RAE_PROGRAM");
  if (program && program[0]) g_rae_program_name = program;
  rae_thread_install_altstack();
  SetUnhandledExceptionFilter(rae_crash_filter);
  signal(SIGABRT, rae_crash_abort);
}
