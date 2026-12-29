/* Core process diagnostics, crash handling, stdout flushing, and memory statistics. Permanent C kernel/debug boundary.
 *
 * Split from rae_runtime.c by runtime migration task #288.
 * This module is included by rae_runtime.c into one translation unit.
 * No behavior or ABI changes are intended here.
 */

#ifdef __APPLE__
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <mach/task.h>
#include <mach/task_info.h>
#include <malloc/malloc.h>
#include <CoreFoundation/CoreFoundation.h>
#endif

#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif
#if defined(__linux__) || defined(__GLIBC__) || defined(__EMSCRIPTEN__)
#include <malloc.h>
#endif

void rae_flush_stdout(void) {
  fflush(stdout);
}

/* Crash handler — runs on SIGSEGV / SIGBUS / SIGFPE / SIGABRT and prints a
 * C-level backtrace to stderr before letting the signal kill the process.
 * The backtrace points at compiler-emitted symbols, not Rae source lines,
 * but it's a much better starting point than the kernel's silent kill.
 * Re-raising the signal lets the OS still record the crash + dump core.
 * (WASM has no POSIX signals; the host runtime reports traps itself.) */
#if defined(_WIN32)
#include "runtime_crash_windows.c"
#elif !defined(__wasm__)
/* The program's name for the crash lines, set by rae_runtime_set_args (a
 * pointer into argv, so it is valid for the whole run and needs no
 * allocation in the handler). "program" until main has run. */
static const char* g_rae_program_name = "program";

/* The main thread's stack, recorded at install time, so the handler can tell
 * a stack overflow (a fault in or just below the stack) from any other bad
 * address. The guard page sits below `lo`; RAE_STACK_SLOP widens the test to
 * cover a frame that jumped past it. */
static uintptr_t g_rae_main_stack_lo = 0;
static uintptr_t g_rae_main_stack_hi = 0;
#define RAE_STACK_SLOP (1u << 20)

static void rae_record_main_stack(void) {
#if defined(__APPLE__)
  pthread_t self = pthread_self();
  uintptr_t hi = (uintptr_t)pthread_get_stackaddr_np(self);
  uintptr_t size = (uintptr_t)pthread_get_stacksize_np(self);
  g_rae_main_stack_hi = hi;
  g_rae_main_stack_lo = hi - size;
#elif defined(__linux__) || defined(__GLIBC__)
  pthread_attr_t attr;
  if (pthread_getattr_np(pthread_self(), &attr) == 0) {
    void* addr = NULL; size_t size = 0;
    if (pthread_attr_getstack(&attr, &addr, &size) == 0) {
      g_rae_main_stack_lo = (uintptr_t)addr;
      g_rae_main_stack_hi = (uintptr_t)addr + size;
    }
    pthread_attr_destroy(&attr);
  }
#endif
}

/* The faulting thread's stack pointer from the signal context, so a worker
 * thread's overflow (whose stack bounds were never recorded) is recognized by
 * the fault landing just below its SP. 0 where the register is not known. */
static uintptr_t rae_context_sp(void* uctx) {
  if (!uctx) return 0;
  ucontext_t* uc = (ucontext_t*)uctx;
#if defined(__APPLE__) && defined(__aarch64__)
  return (uintptr_t)uc->uc_mcontext->__ss.__sp;
#elif defined(__APPLE__) && defined(__x86_64__)
  return (uintptr_t)uc->uc_mcontext->__ss.__rsp;
#elif defined(__linux__) && defined(__aarch64__)
  return (uintptr_t)uc->uc_mcontext.sp;
#elif defined(__linux__) && defined(__x86_64__)
  return (uintptr_t)uc->uc_mcontext.gregs[REG_RSP];
#else
  (void)uc;
  return 0;
#endif
}

static int rae_fault_is_stack_overflow(int sig, siginfo_t* info, void* uctx) {
  if (sig != SIGSEGV && sig != SIGBUS) return 0;
  uintptr_t addr = info ? (uintptr_t)info->si_addr : 0;
  if (g_rae_main_stack_hi && addr >= g_rae_main_stack_lo - RAE_STACK_SLOP
      && addr < g_rae_main_stack_hi) return 1;
  uintptr_t sp = rae_context_sp(uctx);
  if (sp && addr >= sp - RAE_STACK_SLOP && addr <= sp + 4096) return 1;
  return 0;
}

/* Called last by the crash handler, when set: an app on a phone logs through a
 * pipe (tools/device_log.c) and reads what is left in it here. It must be
 * async-signal-safe. */
void (*rae_crash_last_call)(void) = NULL;

/* Ends the process from the crash handler */
static void rae_crash_exit(int sig) {
  if (rae_crash_last_call) rae_crash_last_call();
  _exit(128 + sig);
}

/* Async-signal-safe: write(2) only, strings precomputed or constant. */
static void rae_crash_write(const char* s) { if (s) write(STDERR_FILENO, s, strlen(s)); }

/* A value as 0x + 16 hex digits, async-signal-safe. */
static void rae_crash_write_hex(uintptr_t value) {
  char text[19];
  text[0] = '0';
  text[1] = 'x';
  for (int i = 0; i < 16; i++) {
    unsigned digit = (unsigned)((value >> ((15 - i) * 4)) & 0xF);
    text[2 + i] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
  }
  text[18] = '\0';
  rae_crash_write(text);
}

static void rae_crash_write_named(const char* name, uintptr_t value) {
  rae_crash_write(name);
  rae_crash_write("=");
  rae_crash_write_hex(value);
}

/* What faulted: the address the access tried, the instruction's address, the
 * stack pointer, the main thread's recorded stack and (where known) the
 * general registers — enough to tell a null or freed pointer from a stack
 * overflow, and to find the instruction with `atos` / a disassembly, on a
 * device where no debugger is attached. */
static void rae_crash_write_context(siginfo_t* info, void* uctx) {
  rae_crash_write("[rae crash] ");
  rae_crash_write_named("fault address", info ? (uintptr_t)info->si_addr : 0);
  rae_crash_write(" ");
  rae_crash_write_named("sp", rae_context_sp(uctx));
  rae_crash_write(" ");
  rae_crash_write_named("main stack", g_rae_main_stack_lo);
  rae_crash_write("..");
  rae_crash_write_hex(g_rae_main_stack_hi);
  rae_crash_write("\n");
#if defined(__APPLE__) && defined(__aarch64__)
  if (uctx) {
    ucontext_t* uc = (ucontext_t*)uctx;
    rae_crash_write("[rae crash] ");
    rae_crash_write_named("pc", (uintptr_t)uc->uc_mcontext->__ss.__pc);
    rae_crash_write(" ");
    rae_crash_write_named("lr", (uintptr_t)uc->uc_mcontext->__ss.__lr);
    rae_crash_write(" ");
    rae_crash_write_named("fp", (uintptr_t)uc->uc_mcontext->__ss.__fp);
    rae_crash_write("\n");
    static const char* names[29] = {
      "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
      "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21", "x22", "x23", "x24", "x25",
      "x26", "x27", "x28"};
    for (int i = 0; i < 29; i++) {
      rae_crash_write(i % 4 == 0 ? "[rae crash] " : " ");
      rae_crash_write_named(names[i], (uintptr_t)uc->uc_mcontext->__ss.__x[i]);
      if (i % 4 == 3 || i == 28) rae_crash_write("\n");
    }
  }
#elif defined(__APPLE__) && defined(__x86_64__)
  if (uctx) {
    ucontext_t* uc = (ucontext_t*)uctx;
    rae_crash_write("[rae crash] ");
    rae_crash_write_named("pc", (uintptr_t)uc->uc_mcontext->__ss.__rip);
    rae_crash_write("\n");
  }
#elif defined(__ANDROID__) && defined(__aarch64__)
  /* Android has no backtrace(): the instruction and the return address, each as its library and
   * the offset in it, for `llvm-addr2line -e <the unstripped library> <offset>` */
  if (uctx) {
    ucontext_t* uc = (ucontext_t*)uctx;
    uintptr_t addresses[2] = {(uintptr_t)uc->uc_mcontext.pc, (uintptr_t)uc->uc_mcontext.regs[30]};
    const char* labels[2] = {"pc", "lr"};
    for (int i = 0; i < 2; i++) {
      Dl_info where;
      rae_crash_write("[rae crash] ");
      rae_crash_write_named(labels[i], addresses[i]);
      if (dladdr((void*)addresses[i], &where) && where.dli_fname) {
        rae_crash_write(" in ");
        rae_crash_write(where.dli_fname);
        rae_crash_write(" +");
        rae_crash_write_hex(addresses[i] - (uintptr_t)where.dli_fbase);
      }
      rae_crash_write("\n");
    }
  }
#endif
}

/* `[rae crash] on thread <name>`: the crashing thread's name as Rae gave it (a `spawn
 * thread`'s function, "rae spawn", "rae worker N"), else as the system knows it (a platform's
 * own, such as Java's "rae-network" on Android), or "main". With no backtrace on Android this
 * says where. */
static void rae_crash_write_thread(void) {
  if (g_rae_thread_label) {
    rae_crash_write("[rae crash] on thread ");
    rae_crash_write(g_rae_thread_label);
    rae_crash_write("\n");
    return;
  }
  char name[64] = {0};
#if defined(__APPLE__)
  if (pthread_main_np()) strcpy(name, "main");
  else pthread_getname_np(pthread_self(), name, sizeof name);
#elif defined(__linux__)
  if (getpid() == (pid_t)syscall(SYS_gettid)) strcpy(name, "main");
  else prctl(PR_GET_NAME, (unsigned long)name, 0, 0, 0);
#endif
  rae_crash_write("[rae crash] on thread ");
  rae_crash_write(name[0] ? name : "(no name)");
  rae_crash_write("\n");
}

static void rae_crash_handler(int sig, siginfo_t* info, void* uctx) {
  /* A stack overflow gets ONE plain line and no backtrace: the frames are
   * ten thousand copies of the same function, and the handler is running
   * on the small alternate stack. This is the case that used to die silent
   * — without sigaltstack the handler itself had no stack to run on. */
  if (rae_fault_is_stack_overflow(sig, info, uctx)) {
    rae_crash_write("rae: stack overflow (deep recursion?) in ");
    rae_crash_write(g_rae_program_name);
    rae_crash_write("\n");
    rae_crash_exit(sig);
  }
  const char* name = "signal";
  switch (sig) {
    case SIGSEGV: name = "SIGSEGV (invalid memory access)"; break;
    case SIGBUS:  name = "SIGBUS (bus error / misaligned access)"; break;
    case SIGFPE:  name = "SIGFPE (arithmetic error)"; break;
    case SIGILL:  name = "SIGILL (illegal instruction)"; break;
    case SIGABRT: name = "SIGABRT (abort)"; break;
  }
  /* One Rae-worded line first, the same shape as the stack-overflow line,
   * then the C-level detail. */
  rae_crash_write("rae: ");
  rae_crash_write(sig == SIGSEGV ? "segmentation fault (invalid memory access)"
                  : sig == SIGBUS ? "bus error (misaligned or unmapped access)"
                  : sig == SIGFPE ? "arithmetic fault"
                  : sig == SIGILL ? "illegal instruction"
                  : sig == SIGABRT ? "abort" : "fatal signal");
  rae_crash_write(" in ");
  rae_crash_write(g_rae_program_name);
  rae_crash_write("\n");
  const char* prefix = "\n[rae crash] caught ";
  write(STDERR_FILENO, prefix, strlen(prefix));
  write(STDERR_FILENO, name, strlen(name));
  rae_crash_write("\n");
  rae_crash_write_thread();
  rae_crash_write_context(info, uctx);
  const char* suffix =
    "[rae crash] C-level backtrace (Rae source lines are not in here;\n"
    "[rae crash] cross-reference symbols via `atos` or `addr2line` on the\n"
    "[rae crash] generated binary if you need the call site):\n";
  write(STDERR_FILENO, suffix, strlen(suffix));
#ifdef RAE_HAVE_BACKTRACE
  void* frames[64];
  int n = backtrace(frames, 64);
  backtrace_symbols_fd(frames, n, STDERR_FILENO);
#else
  const char* msg = "[rae crash] (backtrace() not available on this platform)\n";
  write(STDERR_FILENO, msg, strlen(msg));
#endif
  /* Exit with the conventional signal exit code so a parent process /
   * supervisor sees a non-zero status and can restart. On macOS,
   * `raise(sig)` after restoring SIG_DFL doesn't reliably terminate for
   * synchronously-delivered SIGSEGV/SIGBUS, so we just `_exit` here. */
  rae_crash_exit(sig);
}

/* Every spawned worker calls this first (the emitted spawn thunk): the
 * alternate signal stack is per thread, and a worker without one would
 * overflow silently — exactly the main-thread bug this file just fixed.
 * Thread-local storage, so nothing to free at thread exit. */
void rae_thread_install_altstack(void) {
  /* Once per thread: a pool worker runs many tasks, each thunk asking */
  static __thread int installed = 0;
  if (installed) return;
  installed = 1;
  static __thread char alt_stack[64 * 1024];
  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_sp = alt_stack;
  ss.ss_size = sizeof(alt_stack);
  ss.ss_flags = 0;
  sigaltstack(&ss, NULL);
}

__attribute__((constructor))
static void rae_install_crash_handler(void) {
#ifdef RAE_HOSTED_NATIVE
  /* a hosted guest's native library runs in its host's process: the signals are the host's */
  return;
#endif
  /* Skip if user explicitly disables (e.g. when running under a debugger
   * that wants the raw signal). */
  if (getenv("RAE_NO_CRASH_HANDLER")) return;
  /* `rae run` executes a temporary binary; it passes the source entry it
   * stands for in RAE_PROGRAM so the crash line names the program the
   * reader has open, not rae_compiled.bin. A `rae build` binary has
   * no such variable and is named after argv[0] (rae_runtime_set_args). */
  const char* program = getenv("RAE_PROGRAM");
  if (program && program[0]) g_rae_program_name = program;
  rae_record_main_stack();
  /* An alternate signal stack: a stack overflow leaves no room for the
   * handler on the thread's own stack, so without this the kernel killed
   * the process before a byte was written — exit 1, nothing on stderr. */
  static char alt_stack[64 * 1024];
  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_sp = alt_stack;
  ss.ss_size = sizeof(alt_stack);
  ss.ss_flags = 0;
  sigaltstack(&ss, NULL);
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = rae_crash_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_NODEFER | SA_RESETHAND | SA_SIGINFO | SA_ONSTACK;
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGBUS,  &sa, NULL);
  sigaction(SIGFPE,  &sa, NULL);
  sigaction(SIGILL,  &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
}
#else
void rae_thread_install_altstack(void) {}
#endif /* !__wasm__ (crash handler) */

/* ---- Allocation stats (opt-in via RAE_MEM_STATS=1) ----
 *
 * Tracks String body and List/Map buf allocations *per call site* so
 * a stress run can pinpoint which helper produces the strings that
 * never get freed. Per-site counters are gated on g_mem_stats_enabled
 * so disabled runs pay zero overhead. When enabled, a side hash
 * table maps ptr → site so the three free paths (str_free, str_interp
 * owned-input cleanup, pool_flush) can attribute back to the alloc
 * site. Output goes to stderr at process exit (atexit) and on demand
 * via rae_ext_rae_mem_stats_dump().
 */

typedef enum {
  RAE_SITE_FROM_CSTR = 0,
  RAE_SITE_FROM_BUF,
  RAE_SITE_COPY,
  RAE_SITE_INTERP,
  RAE_SITE_CONCAT,
  RAE_SITE_SUB,
  RAE_SITE_INT_TO_STR,
  RAE_SITE_FLOAT_TO_STR,
  RAE_SITE_BOOL_TO_STR,
  RAE_SITE_CHAR_TO_STR,
  RAE_SITE_STR_STRING,    /* rae_ext_rae_str_string deep-copy */
  RAE_SITE_FORMAT_TS,
  RAE_SITE_FORMAT_DATE,
  RAE_SITE_READ_LINE,
  RAE_SITE_READ_FILE,
  RAE_SITE_JSON_GET_STR,
  RAE_SITE_JSON_GET_OBJ,
  RAE_SITE_JSON_EXTRACT,
  RAE_SITE_UNKNOWN,       /* ptr seen at free time that wasn't tracked */
  RAE_SITE__COUNT
} RaeMemSite;

static const char* const g_rae_site_names[RAE_SITE__COUNT] = {
  "from_cstr", "from_buf", "copy", "interp", "concat", "sub",
  "int_to_str", "float_to_str", "bool_to_str", "char_to_str",
  "str_string", "format_ts", "format_date", "read_line", "read_file",
  "json_get_str", "json_get_obj", "json_extract", "unknown"
};

/* The counters: one slot each in a RaeMemCounter block. The per-site String
 * counters are four RAE_SITE__COUNT ranges at the end. */
typedef enum {
  RAE_MC_ALLOC_TOTAL_N = 0,  /* always on, see below (#356) */
  RAE_MC_BUF_ALLOC_N,
  RAE_MC_BUF_ALLOC_B,
  RAE_MC_BUF_FREE_N,
  RAE_MC_BUF_FREE_B,
  RAE_MC_BUF_RESIZE_N,
  RAE_MC_POOL_REGISTER_N,
  RAE_MC_POOL_REMOVE_N,
  RAE_MC_POOL_FLUSH_CALLS,
  RAE_MC_POOL_FLUSH_FREED,
  RAE_MC_SITE_ALLOC_N,
  RAE_MC_SITE_ALLOC_B = RAE_MC_SITE_ALLOC_N + RAE_SITE__COUNT,
  RAE_MC_SITE_FREE_N  = RAE_MC_SITE_ALLOC_B + RAE_SITE__COUNT,
  RAE_MC_SITE_FREE_B  = RAE_MC_SITE_FREE_N + RAE_SITE__COUNT,
  RAE_MC__COUNT       = RAE_MC_SITE_FREE_B + RAE_SITE__COUNT
} RaeMemCounter;

/* Thread safety, and why the counters are PER THREAD. Every thread that
 * allocates or frees (the main thread, the parallelLoop workers, spawn'd
 * threads) bumps them, on every String and List allocation. One shared set of
 * atomics is one cache line every core writes: at 8 workers the physics rain
 * scene spent most of its samples inside rae_ext_rae_buf_alloc/free fighting
 * over it (docs/physics-performance-plan.md §2b). So each thread owns a block
 * (RaeMemCounterBlock, padded off its neighbors' lines) and only that thread
 * writes it: RAE_STAT_ADD is a relaxed load and a relaxed store, a plain add
 * on the thread's own line. Readers (the exit report, rae_ext_rae_mem_*) sum
 * every live block plus g_mem_retired under g_mem_blocks_lock; the slots are
 * _Atomic so those cross-thread reads are not data races. A thread that exits
 * folds its block into g_mem_retired under the same lock (the pthread key's
 * destructor), so a sum never misses or double-counts it: the leak check stays
 * exact. The ptr -> site hash table below is not a counter; it is guarded by
 * g_mem_hash_lock. g_mem_stats_enabled is set once by a constructor before
 * any thread exists. Checked under -fsanitize=thread by
 * compiler/tools/tsan-check.sh. */
typedef struct RaeMemCounterBlock {
  char pad_before[64];
  _Atomic int64_t value[RAE_MC__COUNT];
  struct RaeMemCounterBlock* next;
  char pad_after[64];
} RaeMemCounterBlock;

static RaeMemCounterBlock g_mem_retired;  /* exited threads' counts */
static RaeMemCounterBlock* g_mem_blocks;  /* live threads' blocks */
static pthread_mutex_t g_mem_blocks_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread RaeMemCounterBlock* t_mem_block;

#if !defined(__wasm__) || defined(RAE_WASM_THREADS)
static pthread_key_t g_mem_block_key;
static pthread_once_t g_mem_block_key_once = PTHREAD_ONCE_INIT;

static void rae_mem_block_retire(void* data) {
  RaeMemCounterBlock* block = (RaeMemCounterBlock*)data;
  RAE_LOCK_UNCHECKED(&g_mem_blocks_lock);
  for (int k = 0; k < RAE_MC__COUNT; k++) {
    int64_t sum = atomic_load_explicit(&g_mem_retired.value[k], memory_order_relaxed) +
                  atomic_load_explicit(&block->value[k], memory_order_relaxed);
    atomic_store_explicit(&g_mem_retired.value[k], sum, memory_order_relaxed);
  }
  for (RaeMemCounterBlock** link = &g_mem_blocks; *link; link = &(*link)->next) {
    if (*link == block) { *link = block->next; break; }
  }
  RAE_UNLOCK(&g_mem_blocks_lock);
  /* A free in a later thread-exit destructor registers a fresh block. */
  t_mem_block = NULL;
  free(block);
}

static void rae_mem_block_key_create(void) {
  pthread_key_create(&g_mem_block_key, rae_mem_block_retire);
}
#endif

static RaeMemCounterBlock* rae_mem_block_register(void) {
  RaeMemCounterBlock* block = (RaeMemCounterBlock*)calloc(1, sizeof(RaeMemCounterBlock));
  if (!block) return &g_mem_retired;  /* out of memory: count racily, never crash */
#if !defined(__wasm__) || defined(RAE_WASM_THREADS)
  pthread_once(&g_mem_block_key_once, rae_mem_block_key_create);
  pthread_setspecific(g_mem_block_key, block);
#endif
  RAE_LOCK_UNCHECKED(&g_mem_blocks_lock);
  block->next = g_mem_blocks;
  g_mem_blocks = block;
  RAE_UNLOCK(&g_mem_blocks_lock);
  t_mem_block = block;
  return block;
}

/* rae_runtime.h: get a thread C made ready for Rae code; its recorder lane is
 * "attached thread" (runtime_perf_hooks.c) */
void rae_thread_attach(void) {
  rae_thread_attach_named("attached thread");
}

/* The same, its lane named `name` (a string that lives as long as the program) */
void rae_thread_attach_named(const char* name) {
  rae_thread_install_altstack();
  if (!t_mem_block) (void)rae_mem_block_register();
  rae_perf_name_thread(name);
}

static inline void rae_mem_stat_add(int counter, int64_t amount) {
  RaeMemCounterBlock* block = t_mem_block;
  if (!block) block = rae_mem_block_register();
  _Atomic int64_t* slot = &block->value[counter];
  atomic_store_explicit(slot, atomic_load_explicit(slot, memory_order_relaxed) + amount,
                        memory_order_relaxed);
}
#define RAE_STAT_ADD(counter, n) rae_mem_stat_add((counter), (n))

/* Every counter summed over all threads, live and exited. */
static void rae_mem_counters_read(int64_t* out) {
  RAE_LOCK_UNCHECKED(&g_mem_blocks_lock);
  for (int k = 0; k < RAE_MC__COUNT; k++) {
    out[k] = atomic_load_explicit(&g_mem_retired.value[k], memory_order_relaxed);
  }
  for (RaeMemCounterBlock* block = g_mem_blocks; block; block = block->next) {
    for (int k = 0; k < RAE_MC__COUNT; k++) {
      out[k] += atomic_load_explicit(&block->value[k], memory_order_relaxed);
    }
  }
  RAE_UNLOCK(&g_mem_blocks_lock);
}

/* One counter summed over all threads. */
static int64_t rae_mem_counter_read(int counter) {
  RAE_LOCK_UNCHECKED(&g_mem_blocks_lock);
  int64_t total = atomic_load_explicit(&g_mem_retired.value[counter], memory_order_relaxed);
  for (RaeMemCounterBlock* block = g_mem_blocks; block; block = block->next) {
    total += atomic_load_explicit(&block->value[counter], memory_order_relaxed);
  }
  RAE_UNLOCK(&g_mem_blocks_lock);
  return total;
}

static int g_mem_stats_enabled = 0;

/* ---- Always-on cumulative allocation counter (#356) ----
 *
 * The per-site machinery above is opt-in because the side hash table is
 * expensive. That makes it the wrong tool for an ACCEPTANCE CRITERION: a
 * test that asserts "this path allocates nothing" must fail loudly on a
 * regression, and one gated behind an env var silently reports zeros when
 * the env var is absent — passing for the wrong reason.
 *
 * This counter is a single unconditional increment per allocation, so it
 * is always correct and costs nothing measurable (RAE_MC_ALLOC_TOTAL_N, in
 * the calling thread's own counter block). It counts CUMULATIVE
 * allocations, not outstanding ones: a path that allocates a scratch list
 * per object and frees it again has still allocated per object, which is
 * exactly the regression the deferred renderer's per-object path must not
 * have. `rae_ext_rae_mem_stats_outstanding` cannot see that; this can.
 */

/* Side hash table: ptr → site. Allocated only when mem-stats is on.
 * 4M slots sized for ~2M outstanding allocations (peak observed in
 * the 20K mobile-UI stress is ~1.2M). Two parallel arrays keep the
 * key array dense (better cache behavior for the probe scan). */
#define RAE_MEM_HASH_BITS 22
#define RAE_MEM_HASH_N    (1u << RAE_MEM_HASH_BITS)
#define RAE_MEM_HASH_MASK (RAE_MEM_HASH_N - 1)

static void**   g_mem_hash_keys;   /* NULL = empty slot */
static uint8_t* g_mem_hash_sites;  /* parallel array, valid when key != NULL */
static int64_t  g_mem_hash_size;   /* current occupancy */
static int64_t  g_mem_hash_full_drops; /* allocs we couldn't tag because table was full */
/* Guards the table and the two fields above (the stats-only path). */
static pthread_mutex_t g_mem_hash_lock = PTHREAD_MUTEX_INITIALIZER;

static int64_t rae_malloc_size_safe(void* p) {
  if (!p) return 0;
#if defined(__APPLE__)
  return (int64_t)malloc_size(p);
#elif defined(__linux__) || defined(__GLIBC__) || defined(__EMSCRIPTEN__)
  /* Emscripten's allocators (dlmalloc, emmalloc) answer this too. Without
   * it the browser answered 0, and every size-checked copy into a Rae List
   * (rae_wgpu_read_copy: a GPU readback's bytes) was refused. */
  return (int64_t)malloc_usable_size(p);
#elif defined(_WIN32)
  return (int64_t)_msize(p);
#else
  return 0;
#endif
}

static inline uint32_t rae_mem_hash_ix(void* ptr) {
  uint64_t x = (uint64_t)(uintptr_t)ptr;
  /* Mix high and low bits — malloc returns 16-byte aligned blocks on
   * macOS, so the low 4 bits are usually 0; shifting + xor avoids
   * clustering on the bottom of the table. */
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  return (uint32_t)(x & RAE_MEM_HASH_MASK);
}

/* Insert ptr → site. If table is full, the lookup at free time will
 * miss and the free is attributed to RAE_SITE_UNKNOWN; we track the
 * drop count so we can warn about under-attribution. */
static void rae_mem_hash_insert(void* ptr, uint8_t site) {
  if (!ptr || !g_mem_hash_keys) return;
  /* Cap load factor at ~75% to keep linear probing snappy. */
  if (g_mem_hash_size * 4 >= (int64_t)RAE_MEM_HASH_N * 3) {
    g_mem_hash_full_drops++;
    return;
  }
  uint32_t ix = rae_mem_hash_ix(ptr);
  for (uint32_t i = 0; i < RAE_MEM_HASH_N; i++) {
    uint32_t k = (ix + i) & RAE_MEM_HASH_MASK;
    if (g_mem_hash_keys[k] == NULL) {
      g_mem_hash_keys[k] = ptr;
      g_mem_hash_sites[k] = site;
      g_mem_hash_size++;
      return;
    }
    if (g_mem_hash_keys[k] == ptr) {
      /* Reinsert (e.g. realloc returned same ptr) — overwrite site. */
      g_mem_hash_sites[k] = site;
      return;
    }
  }
  g_mem_hash_full_drops++;
}

/* Lookup + remove. Returns the site that was recorded, or
 * RAE_SITE_UNKNOWN if the ptr wasn't tracked. Linear probing requires
 * the standard tombstone dance: on delete, walk forward and re-insert
 * any contiguous keys whose natural slot might lie before the gap. */
static uint8_t rae_mem_hash_remove(void* ptr) {
  if (!ptr || !g_mem_hash_keys) return RAE_SITE_UNKNOWN;
  uint32_t ix = rae_mem_hash_ix(ptr);
  for (uint32_t i = 0; i < RAE_MEM_HASH_N; i++) {
    uint32_t k = (ix + i) & RAE_MEM_HASH_MASK;
    if (g_mem_hash_keys[k] == NULL) return RAE_SITE_UNKNOWN;
    if (g_mem_hash_keys[k] == ptr) {
      uint8_t site = g_mem_hash_sites[k];
      g_mem_hash_keys[k] = NULL;
      g_mem_hash_size--;
      /* Compact the cluster so later lookups don't get stuck on the
       * gap. Walk forward; for each contiguous key whose natural
       * index is <= our hole, move it into the hole. */
      uint32_t hole = k;
      for (uint32_t j = 1; j < RAE_MEM_HASH_N; j++) {
        uint32_t kk = (hole + j) & RAE_MEM_HASH_MASK;
        if (g_mem_hash_keys[kk] == NULL) break;
        uint32_t nat = rae_mem_hash_ix(g_mem_hash_keys[kk]);
        /* Does the natural slot lie in the range (hole, kk] going
         * forward? If not, moving the entry into the hole is safe. */
        uint32_t dist_hole = (kk - hole) & RAE_MEM_HASH_MASK;
        uint32_t dist_nat  = (kk - nat) & RAE_MEM_HASH_MASK;
        if (dist_nat >= dist_hole) {
          g_mem_hash_keys[hole]  = g_mem_hash_keys[kk];
          g_mem_hash_sites[hole] = g_mem_hash_sites[kk];
          g_mem_hash_keys[kk]    = NULL;
          hole = kk;
        }
      }
      return site;
    }
  }
  return RAE_SITE_UNKNOWN;
}

/* The byte size of one tracked block, the SAME on the alloc and the free
 * side: the allocator's own block size where it can report it. Allocation
 * used to count the requested size and release the rounded-up block (or a
 * String's capacity), so every alloc/free pair drifted negative — a balanced
 * run ended at -18 MB of buffers — and a byte-level leak could never show.
 * The hint is only the fallback for a platform without malloc_size. */
static inline int64_t rae_mem_block_bytes(void* ptr, int64_t hint) {
  int64_t measured = rae_malloc_size_safe(ptr);
  return measured > 0 ? measured : hint;
}

static inline void rae_mem_str_tag(void* ptr, int64_t bytes, uint8_t site) {
  /* Counted BEFORE the opt-in gate: see RAE_MC_ALLOC_TOTAL_N. Every String
   * body allocation in the runtime funnels through here, so this is a
   * complete count of Rae's string heap traffic. */
  RAE_REALTIME_GUARD("rae_mem_str_tag", site < RAE_SITE__COUNT ? g_rae_site_names[site] : "a String");
  RAE_STAT_ADD(RAE_MC_ALLOC_TOTAL_N, 1);
  rae_alloc_site_note(0);
  if (!g_mem_stats_enabled) return;
  RAE_STAT_ADD(RAE_MC_SITE_ALLOC_N + site, 1);
  RAE_STAT_ADD(RAE_MC_SITE_ALLOC_B + site, rae_mem_block_bytes(ptr, bytes));
  RAE_LOCK_UNCHECKED(&g_mem_hash_lock);
  rae_mem_hash_insert(ptr, site);
  RAE_UNLOCK(&g_mem_hash_lock);
}

static inline void rae_mem_str_untag(void* ptr, int64_t bytes_hint) {
  RAE_REALTIME_GUARD("rae_mem_str_untag", "a String free");
  if (!g_mem_stats_enabled) return;
  RAE_LOCK_UNCHECKED(&g_mem_hash_lock);
  uint8_t site = rae_mem_hash_remove(ptr);
  RAE_UNLOCK(&g_mem_hash_lock);
  RAE_STAT_ADD(RAE_MC_SITE_FREE_N + site, 1);
  /* Measured exactly as rae_mem_str_tag measured it (rae_mem_block_bytes). */
  RAE_STAT_ADD(RAE_MC_SITE_FREE_B + site, rae_mem_block_bytes(ptr, bytes_hint));
}

static void rae_mem_stats_print(void) {
  if (!g_mem_stats_enabled) return;
  int64_t counts[RAE_MC__COUNT];
  rae_mem_counters_read(counts);
  int64_t tot_an = 0, tot_ab = 0, tot_fn = 0, tot_fb = 0;
  for (int i = 0; i < RAE_SITE__COUNT; i++) {
    tot_an += counts[RAE_MC_SITE_ALLOC_N + i];
    tot_ab += counts[RAE_MC_SITE_ALLOC_B + i];
    tot_fn += counts[RAE_MC_SITE_FREE_N + i];
    tot_fb += counts[RAE_MC_SITE_FREE_B + i];
  }
  fprintf(stderr, "\n[rae mem-stats] cumulative since process start:\n");
  for (int i = 0; i < RAE_SITE__COUNT; i++) {
    if (counts[RAE_MC_SITE_ALLOC_N + i] == 0 && counts[RAE_MC_SITE_FREE_N + i] == 0) continue;
    int64_t out_n = counts[RAE_MC_SITE_ALLOC_N + i] - counts[RAE_MC_SITE_FREE_N + i];
    int64_t out_b = counts[RAE_MC_SITE_ALLOC_B + i] - counts[RAE_MC_SITE_FREE_B + i];
    fprintf(stderr, "  [mem:string:%-13s] alloc=%lld free=%lld outstanding=%lld bytes=%lld (alloc_b=%lld free_b=%lld)\n",
      g_rae_site_names[i],
      (long long)counts[RAE_MC_SITE_ALLOC_N + i], (long long)counts[RAE_MC_SITE_FREE_N + i],
      (long long)out_n, (long long)out_b,
      (long long)counts[RAE_MC_SITE_ALLOC_B + i], (long long)counts[RAE_MC_SITE_FREE_B + i]);
  }
  fprintf(stderr, "  [mem:string:TOTAL          ] alloc=%lld free=%lld outstanding=%lld bytes=%lld\n",
    (long long)tot_an, (long long)tot_fn,
    (long long)(tot_an - tot_fn), (long long)(tot_ab - tot_fb));
  fprintf(stderr, "  [mem:buf               ] alloc=%lld (%lld B) free=%lld (%lld B) outstanding=%lld (%lld B) resize=%lld\n",
    (long long)counts[RAE_MC_BUF_ALLOC_N], (long long)counts[RAE_MC_BUF_ALLOC_B],
    (long long)counts[RAE_MC_BUF_FREE_N],  (long long)counts[RAE_MC_BUF_FREE_B],
    (long long)(counts[RAE_MC_BUF_ALLOC_N] - counts[RAE_MC_BUF_FREE_N]),
    (long long)(counts[RAE_MC_BUF_ALLOC_B] - counts[RAE_MC_BUF_FREE_B]),
    (long long)counts[RAE_MC_BUF_RESIZE_N]);
  fprintf(stderr, "  [mem:pool              ] register=%lld remove=%lld flush_calls=%lld flush_freed=%lld\n",
    (long long)counts[RAE_MC_POOL_REGISTER_N], (long long)counts[RAE_MC_POOL_REMOVE_N],
    (long long)counts[RAE_MC_POOL_FLUSH_CALLS], (long long)counts[RAE_MC_POOL_FLUSH_FREED]);
  RAE_LOCK_UNCHECKED(&g_mem_hash_lock);
  int64_t full_drops = g_mem_hash_full_drops;
  RAE_UNLOCK(&g_mem_hash_lock);
  if (full_drops) {
    fprintf(stderr, "  [mem:hash              ] WARNING: %lld allocations dropped (table full) — per-site free counts under-report by this much\n",
      (long long)full_drops);
  }
  fflush(stderr);
}

/* Priority 200: before the default-priority constructors, so the exit
 * handlers they register (the real-time check's, runtime_realtime.c) run
 * before this report */
__attribute__((constructor(200)))
static void rae_install_mem_stats(void) {
  const char* v = getenv("RAE_MEM_STATS");
  if (v && v[0] && v[0] != '0') {
    g_mem_stats_enabled = 1;
    g_mem_hash_keys  = (void**)  calloc(RAE_MEM_HASH_N, sizeof(void*));
    g_mem_hash_sites = (uint8_t*)calloc(RAE_MEM_HASH_N, sizeof(uint8_t));
    if (!g_mem_hash_keys || !g_mem_hash_sites) {
      fprintf(stderr, "[rae mem-stats] WARNING: failed to allocate %lu-slot hash table; per-site free attribution disabled\n",
        (unsigned long)RAE_MEM_HASH_N);
      free(g_mem_hash_keys);
      free(g_mem_hash_sites);
      g_mem_hash_keys = NULL;
      g_mem_hash_sites = NULL;
    }
    atexit(rae_mem_stats_print);
  }
}

/* The `rae` driver links this runtime too, so under RAE_MEM_STATS=1 the
 * constructor above armed an exit report in the driver as well. Its counters
 * are all zero (the program runs in a child process), and printing them
 * AFTER the program's report made a reader that takes the last block — the
 * test runner's leak check — see no leaks at all. The driver calls this
 * first thing in main; the environment is untouched, so the program it runs
 * still reports. */
void rae_mem_stats_silence_exit_report(void) {
  g_mem_stats_enabled = 0;
}

/* Exposed so Rae code can sample the counters mid-run (e.g. the
 * 98_mobile_ui stress loop can print stats at iter 5k / 50k / 100k
 * and compute outstanding-allocations slope per window). No-op when
 * mem-stats is disabled. */
void rae_ext_rae_mem_stats_dump(void) {
  rae_mem_stats_print();
}

/* Live snapshots (RAE_MEM_STATS_EVERY_MS=N, with RAE_MEM_STATS=1). The exit
 * dump runs AFTER the app has torn its world down, so memory piling up in a
 * List/Map that is still in use — a history that only grows, a pool that
 * never recycles — is freed at teardown and reads outstanding=0 there, and
 * `leaks` calls it reachable. A series taken WHILE the app runs shows it:
 *   [mem:live] t=<ms since first tick> strings=<n> bufs=<n> buf_bytes=<n>
 * every N ms. Ticked from the frame loop (Gpu2d.pollClose), i.e. between
 * frames, when no frame's temporaries are alive. */
int64_t rae_ext_nowNs(void);
int64_t rae_ext_rae_mem_stats_outstanding(void);
static int64_t g_mem_live_every_ms = -1;  /* -1 env not read yet, 0 off */
static int64_t g_mem_live_start_ms;
static int64_t g_mem_live_next_ms;

void rae_mem_stats_live_tick(void) {
  if (!g_mem_stats_enabled || g_mem_live_every_ms == 0) return;
  int64_t now_ms = rae_ext_nowNs() / 1000000;
  if (g_mem_live_every_ms < 0) {
    const char* v = getenv("RAE_MEM_STATS_EVERY_MS");
    g_mem_live_every_ms = (v && v[0]) ? atoll(v) : 0;
    if (g_mem_live_every_ms <= 0) { g_mem_live_every_ms = 0; return; }
    g_mem_live_start_ms = now_ms;
    g_mem_live_next_ms = now_ms;
  }
  if (now_ms < g_mem_live_next_ms) return;
  g_mem_live_next_ms = now_ms + g_mem_live_every_ms;
  int64_t counts[RAE_MC__COUNT];
  rae_mem_counters_read(counts);
  fprintf(stderr, "[mem:live] t=%lld strings=%lld bufs=%lld buf_bytes=%lld\n",
    (long long)(now_ms - g_mem_live_start_ms),
    (long long)rae_ext_rae_mem_stats_outstanding(),
    (long long)(counts[RAE_MC_BUF_ALLOC_N] - counts[RAE_MC_BUF_FREE_N]),
    (long long)(counts[RAE_MC_BUF_ALLOC_B] - counts[RAE_MC_BUF_FREE_B]));
}

/* Returns the total outstanding String allocation count (alloc -
 * free) across all sites. Lets leak-regression tests measure exact
 * heap state instead of indirect RSS, which is noisy when the
 * mem-stats side-hash table is itself allocated. Returns 0 when
 * mem-stats is disabled. */
int64_t rae_ext_rae_mem_stats_outstanding(void) {
  if (!g_mem_stats_enabled) return 0;
  int64_t counts[RAE_MC__COUNT];
  rae_mem_counters_read(counts);
  int64_t total = 0;
  for (int i = 0; i < RAE_SITE__COUNT; i++) {
    if (i == RAE_SITE_UNKNOWN) continue;
    total += counts[RAE_MC_SITE_ALLOC_N + i] - counts[RAE_MC_SITE_FREE_N + i];
  }
  return total;
}

/* #761: count frees of pointers that were NOT tracked at alloc time — the
 * signature of freeing a String produced by an untagged allocator (the toJson
 * over-free was such: an untagged heap freed once via a local drop shows here,
 * NOT in _outstanding, which deliberately skips UNKNOWN). A clean program frees
 * only what it tagged, so this stays flat. */
int64_t rae_ext_rae_mem_stats_unknown_frees(void) {
  if (!g_mem_stats_enabled) return 0;
  return rae_mem_counter_read(RAE_MC_SITE_FREE_N + RAE_SITE_UNKNOWN);
}

/* Total heap allocations made through Rae semantics since process start:
 * String bodies plus List/Buffer storage (allocs and resizes both count —
 * a growing list reallocates, and that is an allocation).
 *
 * Unlike the *_outstanding counters this is ALWAYS live, with no env var
 * to forget, which is what lets it back a hard "allocates nothing" test.
 * Sample it either side of the work under test and assert the delta. */
int64_t rae_ext_rae_mem_alloc_total(void) {
  return rae_mem_counter_read(RAE_MC_ALLOC_TOTAL_N) + rae_mem_counter_read(RAE_MC_BUF_ALLOC_N);
}

/* The calling thread's own allocations since it started (String bodies and buffers, as
 * rae_ext_rae_mem_alloc_total counts them, from this thread's counter block): the event recorder's
 * allocations in a frame (lib/Profile). Always counted. */
rae_Bool rae_ext_rae_mem_stats_on(void) {
  return g_mem_stats_enabled ? 1 : 0;
}

int64_t rae_ext_rae_mem_thread_alloc_total(void) {
  RaeMemCounterBlock* block = t_mem_block;
  if (!block) return 0;
  return atomic_load_explicit(&block->value[RAE_MC_ALLOC_TOTAL_N], memory_order_relaxed) +
         atomic_load_explicit(&block->value[RAE_MC_BUF_ALLOC_N], memory_order_relaxed);
}

/* The buffers alive now and their bytes, over all threads. The count is always kept; the bytes
 * only under RAE_MEM_STATS (rae_mem_buf_bytes measures each allocation then). */
int64_t rae_ext_rae_mem_live_buffers(void) {
  return rae_mem_counter_read(RAE_MC_BUF_ALLOC_N) - rae_mem_counter_read(RAE_MC_BUF_FREE_N);
}

int64_t rae_ext_rae_mem_live_buffer_bytes(void) {
  return rae_mem_counter_read(RAE_MC_BUF_ALLOC_B) - rae_mem_counter_read(RAE_MC_BUF_FREE_B);
}

int64_t rae_ext_rae_mem_stats_buf_outstanding(void) {
  if (!g_mem_stats_enabled) return 0;
  return rae_mem_counter_read(RAE_MC_BUF_ALLOC_N) - rae_mem_counter_read(RAE_MC_BUF_FREE_N);
}

int64_t rae_ext_rae_mem_stats_buf_outstanding_bytes(void) {
  if (!g_mem_stats_enabled) return 0;
  return rae_mem_counter_read(RAE_MC_BUF_ALLOC_B) - rae_mem_counter_read(RAE_MC_BUF_FREE_B);
}
