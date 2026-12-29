/* main.c - Rae compiler entry point */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <stdint.h>
#include <ctype.h>
#include <limits.h>
#include <dirent.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>  /* _NSGetExecutablePath — for compiler-relative stdlib */
#endif
#ifndef RAE_RUNTIME_SOURCE_DIR
#define RAE_RUNTIME_SOURCE_DIR "runtime"
#endif

/* C emission retains parsed AST and generated specializations together. Large
 * applications can legitimately exceed a smaller budget by adding a single
 * feature module (e.g. a full water/ocean subsystem on top of an already-large
 * renderer client tips it over): the substitute_type_ref specialization nodes
 * for one more heavily-generic module graph run to tens of MiB. Raised 128 -> 512
 * MiB so production-sized module graphs have real headroom; it is a one-shot
 * malloc freed after emit, and only touched pages become resident. Raised
 * 512 MiB -> 2 GiB when the walker kit's networking, QR and seasons met in
 * one program (143 emits with 515 MiB). */
#define RAE_C_BACKEND_ARENA_CAPACITY (2048ULL * 1024ULL * 1024ULL)
#include "pack_target.h"
#include "arena.h"
#include "str.h"
#include "diag.h"
#include "lexer.h"
#include "parser.h"
#include "ast.h"
#include "pretty.h"
#include "rae_format.h"
#include "rae_version.h"
#include "rae_deps.h"
#include "c_split.h"
#include "emit_cache.h"
#include "dir_listing.h"
#include "import_case.h"
#include "module_folder.h"
#include "rae_pack_edit.h"
#include "rae_toolchain.h"
#include "rae_package_native.h"
#include "../build/version_gen.h"
#include "c_backend.h"
#include "c_module_exports.h"
#include "sema.h"
#include "runtime_cache.h"
#include "shader_compose.h"
#include "mangler.h"
#include "bindgen.h"
#include "raepack.h"
#include "raepack.h"
#include "sys_thread.h"
#include "progress.h"
#include "may_wait.h"
#include "realtime_check.h"
#include "when_resolve.h"
#include "../runtime/rae_runtime.h"

typedef struct {
  const char* input_path;
  const char* project_path;
  bool watch;
  int timeout;
  int target;
  int profile;
  bool no_implicit;
  bool zero_config;  // entry was inferred from the cwd (folder `rae run`/`watch`)
  // #995: everything after the first `--`, handed verbatim to the built app
  // (argv[1..] of the child). NULL/0 when there is no `--`.
  int app_argc;
  char** app_argv;
} RunOptions;
/* `--target <name>` naming a target of the project's pack rather than a backend (compiled, wasm,
 * hosted): the target whose sources and entry the build takes (pack_target.c) */
static const char* g_pack_target_name = NULL;
static bool dir_has_raepack(const char* dir, char* out);

typedef struct {
  const char* entry_path;
  const char* out_path;
  const char* project_path;
  bool emit_c;
  int target;
  int profile;
  bool no_implicit;
  /* --aot <cpu>: also compile the WASM module ahead of time with wamrc */
  const char* aot_cpu;
  /* --native with --target hosted: the guest as a native shared library, not a WASM module */
  bool hosted_native;
  /* --ios with --native: the library for an iOS device (arm64), not for this machine */
  bool hosted_native_ios;
} BuildOptions;

typedef struct {
  const char* file_path;
  const char* target_id;
  bool json;
} PackOptions;

typedef enum {
  BUILD_TARGET_COMPILED = 0,
  BUILD_TARGET_WASM,
  /* a hosted guest (docs/hosted-target.md): a mainLoop program as a WASM module a host runs */
  BUILD_TARGET_HOSTED
} BuildTarget;

typedef enum {
  BUILD_PROFILE_RELEASE = 0,
  BUILD_PROFILE_DEV
} BuildProfile;


typedef struct ModuleNode {
  char* module_path;
  char* file_path;
  char* canonical_path;
  AstModule* module;
  /* The module name its declarations take when it is one file of a module folder (`Gpu2d` for
   * lib/Gpu2d/Images.rae); NULL for a module of its own (docs/module-model-options.md) */
  char* logical_name;
  bool is_auto_loaded;
  bool is_prelude_import;  // loaded for every file but NOT opened: reached qualified only (`Target.os`)   // intentional stdlib prelude (core/string/math/io/sys) — implicitly opened everywhere; NOT incidentally-discovered deps (docs/module-namespacing.md)
  struct ModuleNode* next;
} ModuleNode;

typedef struct {
  ModuleNode* head;
  ModuleNode* tail;
  /* Set just before loading a file of a module folder: the module name its node takes */
  const char* pending_logical;
  char* root_path;
  // True when root_path came from an EXPLICIT `--project` (scanned wholesale,
  // so an entry deep in it sees every file). False when it is the entry
  // file's own folder, which the implicit scan covers from the entry.
  // (docs/module-namespacing.md)
  bool explicit_root;
  Arena* arena;
} ModuleGraph;

/* ---- Build timing (devtools "Run all", perf tracking) -------------------
 *
 * Every compiled build prints ONE machine-readable line to stderr when the C
 * compiler finishes:
 *
 *   @@RAE_BUILD_TIME@@ entry=<path> total_ms=<n> emit_ms=<n> cc_ms=<n>
 *       lines=<n> project_lines=<n> modules=<n> ms_per_kloc=<n.n>
 *
 * emit_ms is the Rae front end + C emission (parse, sema, codegen over the
 * whole module graph); cc_ms is the system C compiler + link, which dominates
 * and scales with -O. `lines` counts every source line the build actually
 * processed (project + stdlib + deps) — the honest denominator for a
 * "ms per 1,000 lines" figure that survives an example growing;
 * `project_lines` is the subset under the project root, for the reader who
 * wants to know how big the app itself is. `rae run` adds two more lines
 * around the app itself, so a driver can budget the build and the run
 * separately:
 *
 *   @@RAE_APP_START@@ entry=<path>
 *   @@RAE_APP_EXIT@@ entry=<path> code=<n> run_ms=<n>
 *
 * With RAE_PROGRESS=lines the build also streams its progress estimate
 * (progress.h): `@@RAE_BUILD_PROGRESS@@ phase=<k> fraction=<f> elapsed_ms=<n>`.
 *
 * They go to stderr, unbuffered, so they never interleave with the program's
 * own stdout; the test runner strips the `@@RAE_` lines before comparing. */
static long long g_build_total_lines = 0;
static long long g_build_project_lines = 0;
static long long g_build_modules = 0;
static long long g_build_emit_ms = 0;

static long long rae_now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (long long)tv.tv_sec * 1000 + (long long)tv.tv_usec / 1000;
}

static long long count_source_lines(const char* source, size_t len) {
  long long lines = 0;
  for (size_t i = 0; i < len; i++) if (source[i] == '\n') lines++;
  if (len > 0 && source[len - 1] != '\n') lines++;
  return lines;
}

static void build_timing_reset(void) {
  g_build_total_lines = 0;
  g_build_project_lines = 0;
  g_build_modules = 0;
  g_build_emit_ms = 0;
}

static void build_timing_print(const char* entry, long long cc_ms) {
  long long total_ms = g_build_emit_ms + cc_ms;
  double per_kloc = g_build_total_lines > 0
      ? (double)total_ms * 1000.0 / (double)g_build_total_lines
      : 0.0;
  fprintf(stderr,
          "@@RAE_BUILD_TIME@@ entry=%s total_ms=%lld emit_ms=%lld cc_ms=%lld lines=%lld "
          "project_lines=%lld modules=%lld ms_per_kloc=%.1f\n",
          entry, total_ms, g_build_emit_ms, cc_ms, g_build_total_lines,
          g_build_project_lines, g_build_modules, per_kloc);
  fflush(stderr);
}

typedef struct ModuleStack {
  const char* module_path;
  struct ModuleStack* next;
} ModuleStack;

static void module_stack_print_chain(const ModuleStack* stack) {
  if (!stack) return;
  module_stack_print_chain(stack->next);
  if (stack->module_path) {
    fprintf(stderr, "    -> %s\n", stack->module_path);
  }
}

static void module_stack_print_trace(const ModuleStack* stack, const char* leaf_module) {
  if (!stack && !leaf_module) {
    return;
  }
  fprintf(stderr, "  import trace:\n");
  module_stack_print_chain(stack);
  if (leaf_module) {
    fprintf(stderr, "    -> %s\n", leaf_module);
  }
}

typedef struct {
  char** files;
  size_t file_count;
  size_t file_capacity;
  char** dirs;
  size_t dir_count;
  size_t dir_capacity;
} WatchSources;

static uint64_t hash_bytes(const char* data, size_t length);
static void watch_sources_init(WatchSources* sources);
static void watch_sources_clear(WatchSources* sources);
static void watch_sources_move(WatchSources* dest, WatchSources* src);
static bool watch_sources_add_file(WatchSources* sources, const char* path);
static bool module_graph_collect_watch_sources(const ModuleGraph* graph, WatchSources* sources);
static bool build_c_backend_output(const char* entry_file,
                                   const char* project_root,
                                   const char* out_file,
                                   bool no_implicit,
                                   bool* out_uses_sdl3,
                                   bool* out_uses_webgpu,
                                   WatchSources* out_sources,
                                   ProgressPhase progress_last);
static void watch_channel_id(const char* project_root, const char* entry,
                             char* out, size_t out_size);
static bool ensure_directory_p(const char* path);
static bool ensure_directory_tree(const char* dir_path);
static bool ensure_parent_directory(const char* file_path);
/* `--float4-scalar`: compile lib/Float4 with its scalar definitions instead of
 * NEON / SSE2 / wasm SIMD128 (-DRAE_FLOAT4_SCALAR, runtime_float4.h), so the
 * bit-exactness fixture can run both lowerings. */
static bool g_float4_scalar = false;
/* `--sanitize realtime` (docs/realtime-language-design.md §5): the program is
 * compiled by LLVM's clang with -fsanitize=realtime (RealtimeSanitizer: an
 * allocation, lock or blocking call inside a `realtime` function stops the
 * program with its stack), and its own C with -Wfunction-effects as an error
 * (the `realtime` / `noAlloc` promises, checked again by clang). Apple's
 * clang has no RealtimeSanitizer: RAE_RTSAN_CC, else Homebrew's LLVM. */
static bool g_sanitize_realtime = false;

/* `#line N "file.rae"` in the generated C (c_lines.c): a dev build and a --sanitize build have
 * them, a release build only with --line-directives; RAE_LINE_DIRECTIVES=1 or 0 says so for any */
static bool g_profile_dev = false;
/* (the command line, for the emit cache's key) */
static int g_main_argc = 0;
/* (gcc_link_c_to_binary links for a `rae run`, whose binary goes when the run ends) */
static bool g_linking_for_run = false;
static char** g_main_argv = NULL;

/* The profile when no flag names one: RAE_BUILD_PROFILE=dev makes it dev (a suite run with dev
 * builds), anything else or nothing release */
static int default_build_profile(void) {
  const char* setting = getenv("RAE_BUILD_PROFILE");
  if (setting && strcmp(setting, "dev") == 0) {
    g_profile_dev = true;
    return BUILD_PROFILE_DEV;
  }
  return BUILD_PROFILE_RELEASE;
}
static bool g_line_directives_flag = false;

static bool line_directives_wanted(void) {
  const char* forced = getenv("RAE_LINE_DIRECTIVES");
  if (forced && forced[0]) return strcmp(forced, "0") != 0;
  return g_profile_dev || g_sanitize_realtime || g_line_directives_flag;
}

/* The LLVM clang that builds a `--sanitize realtime` program, or NULL */
static const char* rtsan_compiler(void) {
  const char* chosen = getenv("RAE_RTSAN_CC");
  if (chosen && *chosen) return chosen;
  static const char* const candidates[] = { "/opt/homebrew/opt/llvm/bin/clang", "/usr/local/opt/llvm/bin/clang" };
  for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
    if (access(candidates[i], X_OK) == 0) return candidates[i];
  }
  return NULL;
}

/* `--sanitize <what>`: only `realtime` exists */
static bool parse_sanitize(int argc, char** argv, int* i) {
  if (*i + 1 >= argc || strcmp(argv[*i + 1], "realtime") != 0) {
    fprintf(stderr, "error: --sanitize expects `realtime` (RealtimeSanitizer)\n");
    return false;
  }
  g_sanitize_realtime = true;
  *i += 2;
  return true;
}
/* `rae build --report-waits`: run sema, print the may-wait report
 * (docs/lightweight-spawn-design.md §4.1) and stop before emitting C. */
static bool g_report_waits = false;
static bool g_report_waits_lib = false;  /* --report-waits-lib: lib/'s counts too */
/* `rae build --report-realtime`: every function marked realtime / noAlloc,
 * clean or what it reaches, and the C it trusts (realtime_check.c) */
static bool g_report_realtime = false;

/* The target the program is built for (lib/Target.rae,
 * docs/platform-conditional-code.md §3.1): the host for a native build,
 * web/wasm32 for --target wasm, or a check-only --target-os/--target-arch.
 * NULL means the host. */
static const char* g_target_os = NULL;
static const char* g_target_arch = NULL;
static bool g_target_check_only = false;  /* a faked target: type-check, emit nothing */
static bool g_emit_c_written = false;     /* `--emit-c` on the command line itself */
static bool g_print_target = false;       /* --print-target: print Target's values, emit nothing */
static bool g_check_targets = false;      /* --check-targets: check-only build per real target */
static bool g_quiet_check = false;        /* no "checked for" line (--check-targets prints its own) */

/* Every real (Os, Arch) pair Rae targets: what `rae build --check-targets`
 * type-checks a program against (docs/platform-conditional-code.md §3.4), so
 * a `when` branch for a platform this machine does not build for cannot rot.
 * `web` exists only with wasm32, and wasm32 only with `web`. */
static const struct { const char* os; const char* arch; } k_check_targets[] = {
  { "macos", "arm64" },   { "macos", "x64" },
  { "ios", "arm64" },     { "tvos", "arm64" },   { "watchos", "arm64" }, { "visionos", "arm64" },
  { "android", "arm64" }, { "android", "x64" },  { "sailfish", "arm64" },
  { "linux", "arm64" },   { "linux", "x64" },
  { "freebsd", "x64" },   { "openbsd", "x64" },  { "netbsd", "x64" },
  { "windows", "x64" },   { "windows", "arm64" },
  { "web", "wasm32" },
};

static const char* const k_target_os_names[] = {
  "macos", "ios", "tvos", "watchos", "visionos", "android", "sailfish",
  "linux", "freebsd", "openbsd", "netbsd", "windows", "web"
};
static const char* const k_target_arch_names[] = { "arm64", "x64", "wasm32" };

static const char* host_target_os(void) {
#if defined(__APPLE__)
  return "macos";
#elif defined(__ANDROID__)
  return "android";
#elif defined(__linux__)
  return "linux";
#elif defined(__FreeBSD__)
  return "freebsd";
#elif defined(__OpenBSD__)
  return "openbsd";
#elif defined(__NetBSD__)
  return "netbsd";
#elif defined(_WIN32)
  return "windows";
#else
  return "linux";
#endif
}

static const char* host_target_arch(void) {
#if defined(__aarch64__) || defined(__arm64__)
  return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
  return "x64";
#else
  return "arm64";
#endif
}

/* Whether this host can hand C emitted for `os` to a toolchain that builds
 * it: an Apple OS's C on a macOS host goes into Xcode (tools/ios). */
static bool host_builds_target_c(const char* os) {
  /* Android's C is built by the NDK, which runs on every desktop host
   * (tools/android) */
  if (strcmp(os, "android") == 0) return true;
  if (strcmp(host_target_os(), "macos") != 0) return false;
  return strcmp(os, "ios") == 0 || strcmp(os, "tvos") == 0 || strcmp(os, "watchos") == 0 ||
         strcmp(os, "visionos") == 0;
}

static bool target_name_known(const char* name, const char* const* names, size_t count) {
  for (size_t i = 0; i < count; i++) if (strcmp(names[i], name) == 0) return true;
  return false;
}

/* A hosted guest's build (--target hosted): Target.hostedGuest is true */
static bool g_hosted_guest = false;

/* Write the build's target into lib/Target.rae's three per-build consts, in
 * the parsed AST (the file's own values are placeholders) */
static void apply_build_target(AstModule* module) {
  const char* os = g_target_os ? g_target_os : host_target_os();
  const char* arch = g_target_arch ? g_target_arch : host_target_arch();
  for (AstDecl* d = module->decls; d; d = d->next) {
    if (d->kind != AST_DECL_GLOBAL_LET || !d->as.let_decl.value) continue;
    AstExpr* value = d->as.let_decl.value;
    if (str_eq_cstr(d->as.let_decl.name, "os") && value->kind == AST_EXPR_MEMBER) {
      value->as.member.member = str_from_cstr(os);
    } else if (str_eq_cstr(d->as.let_decl.name, "arch") && value->kind == AST_EXPR_MEMBER) {
      value->as.member.member = str_from_cstr(arch);
    } else if (str_eq_cstr(d->as.let_decl.name, "simd") && value->kind == AST_EXPR_BOOL) {
      value->as.boolean = !g_float4_scalar;
    } else if (str_eq_cstr(d->as.let_decl.name, "hostedGuest") && value->kind == AST_EXPR_BOOL) {
      value->as.boolean = g_hosted_guest;
    }
  }
}
/* The project pack's meta (name, version), "" without one: written into
 * lib/Pack.rae's two consts for every build (apply_pack_meta) */
static char g_pack_name[256] = "";
static char g_pack_version[64] = "";
/* The pack's `web: { sharedMemory: true }` (load_pack_meta): the browser build
 * links with shared memory (wasm workers, an AudioWorklet that runs Wasm) and
 * its page waits for cross-origin isolation (docs/audio-design.md §11 step 3) */
static bool g_web_shared_memory = false;

/* Write the project pack's meta into lib/Pack.rae's consts, in the parsed
 * AST (the file's own values are the "" a build without a pack keeps) */
static void apply_pack_meta(AstModule* module) {
  for (AstDecl* d = module->decls; d; d = d->next) {
    if (d->kind != AST_DECL_GLOBAL_LET || !d->as.let_decl.value) continue;
    AstExpr* value = d->as.let_decl.value;
    if (value->kind != AST_EXPR_STRING) continue;
    if (str_eq_cstr(d->as.let_decl.name, "name")) value->as.string_lit = str_from_cstr(g_pack_name);
    else if (str_eq_cstr(d->as.let_decl.name, "version")) value->as.string_lit = str_from_cstr(g_pack_version);
  }
}
static bool copy_runtime_assets(const char* dest_dir);
typedef struct {
  WatchSources sources;
  time_t* file_mtimes;
  time_t* dir_mtimes;
  const char* fallback_path;
  time_t fallback_mtime;
} WatchState;
static void watch_state_init(WatchState* state, const char* fallback_path);
static void watch_state_free(WatchState* state);
static bool watch_state_apply_sources(WatchState* state, WatchSources* new_sources);
static const char* watch_state_poll_change(WatchState* state);
static void watch_state_absorb_formatted(WatchState* state, const char* build_dir);
static int run_compiled_file(const RunOptions* run_opts, const char* project_root);


static bool file_exists(const char* path);  // defined below

// Zero-config entry inference for `rae run` / `rae watch` with no file arg:
// extract the "entry" string from a devtools.json manifest in the cwd. Not a
// full JSON parser — finds the first "entry" key + its quoted value, which is
// all the well-formed example manifests need. Returns a static buffer or NULL.
static const char* manifest_entry_in_cwd(void) {
  FILE* f = fopen("devtools.json", "rb");
  if (!f) return NULL;
  static char buf[8192];
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  buf[n] = '\0';
  char* k = strstr(buf, "\"entry\"");
  if (!k) return NULL;
  char* colon = strchr(k + 7, ':'); if (!colon) return NULL;
  char* q1 = strchr(colon, '"'); if (!q1) return NULL;
  q1 += 1;
  char* q2 = strchr(q1, '"'); if (!q2) return NULL;
  size_t len = (size_t)(q2 - q1);
  static char entry[PATH_MAX];
  if (len == 0 || len >= sizeof(entry)) return NULL;
  memcpy(entry, q1, len); entry[len] = '\0';
  return entry;
}

static bool parse_run_args(int argc, char** argv, RunOptions* opts) {
  opts->watch = false;
  opts->input_path = NULL;
  opts->project_path = NULL;
  opts->timeout = 0;
  // The Live (bytecode VM) target is frozen/deprecated, so `rae run` / `rae
  // watch` default to Compiled (C backend). Live only runs on an explicit
  // `--target live` (which warns). Previously the default was Live and only the
  // zero-config path below flipped it to Compiled, so passing an explicit file
  // (`rae watch main.rae`) silently used the frozen VM.
  opts->target = BUILD_TARGET_COMPILED;
  opts->profile = default_build_profile();
  opts->no_implicit = false;
  opts->zero_config = false;
  opts->app_argc = 0;
  opts->app_argv = NULL;

  int i = 0;
  while (i < argc) {
    const char* arg = argv[i];
    if (strcmp(arg, "--") == 0) {
      /* #995: the rest belongs to the program, not to `rae run`. */
      opts->app_argc = argc - (i + 1);
      opts->app_argv = argv + (i + 1);
      break;
    }
    if (strcmp(arg, "--no-implicit") == 0) {
      opts->no_implicit = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--check-format") == 0) {
      /* #919: refuse to rewrite non-canonical sources; fail with the list. */
      rae_preflight_set_mode(RAE_PREFLIGHT_CHECK);
      i += 1;
      continue;
    }
    if (strcmp(arg, "--float4-scalar") == 0) {
      g_float4_scalar = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--sanitize") == 0) {
      if (!parse_sanitize(argc, argv, &i)) return false;
      continue;
    }
    if (strcmp(arg, "--line-directives") == 0) {
      g_line_directives_flag = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--check-toolchain") == 0) {
      /* #931: consumed by toolchain_check (which rescans argv); recognized
       * here so the arg parser does not reject it as unknown. */
      i += 1;
      continue;
    }
    // Build profile for the compiled target: release (-O2 -DNDEBUG) or
    // dev/debug (-O0 -g). Ignored by the live (bytecode) target. The
    // `--release` / `--debug` aliases mirror the common convention.
    if (strcmp(arg, "--release") == 0) {
      opts->profile = BUILD_PROFILE_RELEASE;
      g_profile_dev = false;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--debug") == 0) {
      g_profile_dev = true;
      opts->profile = BUILD_PROFILE_DEV;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--profile") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: --profile expects dev or release\n");
        return false;
      }
      const char* value = argv[i + 1];
      if (strcmp(value, "dev") == 0 || strcmp(value, "debug") == 0) {
        g_profile_dev = true;
        opts->profile = BUILD_PROFILE_DEV;
      } else if (strcmp(value, "release") == 0) {
        opts->profile = BUILD_PROFILE_RELEASE;
        g_profile_dev = false;
      } else {
        fprintf(stderr, "error: unknown profile '%s' (expected dev|release)\n", value);
        return false;
      }
      i += 2;
      continue;
    }
    if (strcmp(arg, "--watch") == 0 || strcmp(arg, "-w") == 0) {
      opts->watch = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--project") == 0 || strcmp(arg, "-p") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: %s expects a directory\n", arg);
        return false;
      }
      opts->project_path = argv[i + 1];
      i += 2;
      continue;
    }
    if (strcmp(arg, "--timeout") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: --timeout expects an integer value in seconds\n");
        return false;
      }
      opts->timeout = atoi(argv[i+1]);
      i += 2;
      continue;
    }
    if (strcmp(arg, "--target") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: --target expects a target name (compiled)\n");
        return false;
      }
      if (strcmp(argv[i+1], "compiled") == 0) {
        opts->target = BUILD_TARGET_COMPILED;
      } else if (strcmp(argv[i+1], "wasm") == 0 || strcmp(argv[i+1], "hosted") == 0) {
        fprintf(stderr, "error: run builds the compiled target; build a '%s' target with rae build\n", argv[i+1]);
        return false;
      } else {
        /* a target of the project's pack (its sources and entry) */
        opts->target = BUILD_TARGET_COMPILED;
        g_pack_target_name = argv[i+1];
      }
      i += 2;
      continue;
    }
    if (arg[0] == '-') {
      fprintf(stderr, "error: unknown run option '%s'\n", arg);
      return false;
    }
    if (opts->input_path) {
      fprintf(stderr, "error: multiple input files provided ('%s' and '%s')\n", opts->input_path, arg);
      return false;
    }
    opts->input_path = arg;
    i += 1;
  }

  if (!opts->input_path && g_pack_target_name) {
    /* the named target's entry, chosen with its pack (pack_target_select) */
    return true;
  }
  if (!opts->input_path) {
    // Zero-config: infer the entry from the current directory so `rae run` /
    // `rae watch` work from inside a project/example folder (cargo-style). Use
    // main.rae, else the devtools.json manifest's "entry". The target already
    // defaults to Compiled above (Live is frozen); an explicit --target wins.
    const char* entry = NULL;
    // `main.rae` is the `Main` module (module files are PascalCase), so prefer
    // `Main.rae`; keep accepting a lowercase `main.rae` so un-migrated projects
    // still run (#803).
    if (file_exists("Main.rae")) {
      entry = "Main.rae";
    } else if (file_exists("main.rae")) {
      entry = "main.rae";
    } else {
      const char* me = manifest_entry_in_cwd();
      if (me && file_exists(me)) entry = me;
    }
    if (entry) {
      // The cwd (the project/example folder) is the module root, so bare
      // sibling imports (e.g. 53's `import scene`) resolve against it — exactly
      // like the devtools' `--project {{ENTRY_DIR}}`. The entry is made
      // absolute so it's independent of the exec cwd. stdlib `lib/` + assets
      // resolve from the repo root, which run_compiled_file chdir's into.
      static char abs_entry[PATH_MAX];
      opts->input_path = realpath(entry, abs_entry) ? abs_entry : entry;
      opts->zero_config = true;
      if (!opts->project_path) {
        static char proj_dir[PATH_MAX];
        if (realpath(".", proj_dir)) opts->project_path = proj_dir;
      }
    }
  }

  if (!opts->input_path) {
    /* a pack here: its default target's entry (apply_pack_target), or the error says so there */
    char pack_here[PATH_MAX];
    if (dir_has_raepack(".", pack_here)) return true;
    fprintf(stderr, "error: run requires a file argument, or a Main.rae / "
                    "devtools.json in the current directory\n");
    return false;
  }
  return true;
}

static bool parse_build_args(int argc, char** argv, BuildOptions* opts) {
  opts->entry_path = NULL;
  opts->out_path = NULL;
  opts->project_path = NULL;
  opts->emit_c = false;
  opts->target = BUILD_TARGET_COMPILED;
  opts->profile = default_build_profile();
  opts->no_implicit = false;
  opts->aot_cpu = NULL;
  opts->hosted_native = false;
  opts->hosted_native_ios = false;

  const char* entry_from_flag = NULL;
  const char* entry_positional = NULL;

  int i = 0;
  while (i < argc) {
    const char* arg = argv[i];
    if (strcmp(arg, "--no-implicit") == 0) {
      opts->no_implicit = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--check-format") == 0) {
      /* #919: refuse to rewrite non-canonical sources; fail with the list. */
      rae_preflight_set_mode(RAE_PREFLIGHT_CHECK);
      i += 1;
      continue;
    }
    if (strcmp(arg, "--float4-scalar") == 0) {
      g_float4_scalar = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--sanitize") == 0) {
      if (!parse_sanitize(argc, argv, &i)) return false;
      continue;
    }
    if (strcmp(arg, "--line-directives") == 0) {
      g_line_directives_flag = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--check-toolchain") == 0) {
      /* #931: consumed by toolchain_check (which rescans argv); recognized
       * here so the arg parser does not reject it as unknown. */
      i += 1;
      continue;
    }
    if (strcmp(arg, "--emit-c") == 0) {
      opts->emit_c = true;
      g_emit_c_written = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--target-os") == 0 || strcmp(arg, "--target-arch") == 0) {
      bool is_os = strcmp(arg, "--target-os") == 0;
      if (i + 1 >= argc) {
        fprintf(stderr, "error: %s expects a value\n", arg);
        return false;
      }
      const char* value = argv[i + 1];
      bool known = is_os ? target_name_known(value, k_target_os_names, sizeof k_target_os_names / sizeof *k_target_os_names)
                         : target_name_known(value, k_target_arch_names, sizeof k_target_arch_names / sizeof *k_target_arch_names);
      if (!known) {
        fprintf(stderr, "error: unknown %s '%s' (see enum %s in lib/Target.rae)\n", is_os ? "target OS" : "target architecture",
                value, is_os ? "Os" : "Arch");
        return false;
      }
      if (is_os) g_target_os = value; else g_target_arch = value;
      opts->emit_c = true;
      i += 2;
      continue;
    }
    if (strcmp(arg, "--quiet-check") == 0) {
      /* --check-targets' children: errors only, no "checked for" line */
      g_quiet_check = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--check-targets") == 0) {
      g_check_targets = true;
      opts->emit_c = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--print-target") == 0) {
      g_print_target = true;
      opts->emit_c = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--report-realtime") == 0) {
      g_report_realtime = true;
      opts->emit_c = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--report-waits") == 0 || strcmp(arg, "--report-waits-lib") == 0) {
      g_report_waits = true;
      g_report_waits_lib = strcmp(arg, "--report-waits-lib") == 0;
      opts->emit_c = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--target") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: --target expects one of compiled|wasm\n");
        return false;
      }
      const char* value = argv[i + 1];
      if (strcmp(value, "compiled") == 0) {
        opts->target = BUILD_TARGET_COMPILED;
      } else if (strcmp(value, "wasm") == 0) {
        opts->target = BUILD_TARGET_WASM;
      } else if (strcmp(value, "hosted") == 0) {
        opts->target = BUILD_TARGET_HOSTED;
        g_hosted_guest = true;
      } else {
        /* a target of the project's pack (its sources and entry) */
        opts->target = BUILD_TARGET_COMPILED;
        g_pack_target_name = value;
      }
      i += 2;
      continue;
    }
    if (strcmp(arg, "--native") == 0) {
      opts->hosted_native = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--ios") == 0) {
      opts->hosted_native_ios = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--aot") == 0) {
      if (i + 1 >= argc || (strcmp(argv[i + 1], "arm64") != 0 && strcmp(argv[i + 1], "x86_64") != 0)) {
        fprintf(stderr, "error: --aot expects a CPU: arm64 or x86_64\n");
        return false;
      }
      opts->aot_cpu = argv[i + 1];
      i += 2;
      continue;
    }
    if (strcmp(arg, "--profile") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: --profile expects dev or release\n");
        return false;
      }
      const char* value = argv[i + 1];
      if (strcmp(value, "dev") == 0) {
        g_profile_dev = true;
        opts->profile = BUILD_PROFILE_DEV;
      } else if (strcmp(value, "release") == 0) {
        opts->profile = BUILD_PROFILE_RELEASE;
        g_profile_dev = false;
      } else {
        fprintf(stderr, "error: unknown profile '%s' (expected dev|release)\n", value);
        return false;
      }
      i += 2;
      continue;
    }
    if (strcmp(arg, "--out") == 0 || strcmp(arg, "--output") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: %s expects a file path\n", arg);
        return false;
      }
      opts->out_path = argv[i + 1];
      i += 2;
      continue;
    }
    if (strcmp(arg, "--project") == 0 || strcmp(arg, "-p") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: %s expects a directory\n", arg);
        return false;
      }
      opts->project_path = argv[i + 1];
      i += 2;
      continue;
    }
    if (strcmp(arg, "--entry") == 0 || strcmp(arg, "-e") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: %s expects a file path\n", arg);
        return false;
      }
      if (entry_from_flag) {
        fprintf(stderr, "error: --entry specified multiple times ('%s' and '%s')\n",
                entry_from_flag, argv[i + 1]);
        return false;
      }
      entry_from_flag = argv[i + 1];
      i += 2;
      continue;
    }
    if (arg[0] == '-') {
      fprintf(stderr, "error: unknown build option '%s'\n", arg);
      return false;
    }
    if (entry_positional) {
      fprintf(stderr, "error: multiple entry files provided ('%s' and '%s')\n", entry_positional,
              arg);
      return false;
    }
    entry_positional = arg;
    i += 1;
  }

  if (entry_from_flag && entry_positional) {
    fprintf(stderr, "error: specify entry file either positionally or via --entry, not both\n");
    return false;
  }
  opts->entry_path = entry_from_flag ? entry_from_flag : entry_positional;
  if (!opts->entry_path && !g_pack_target_name) {
    fprintf(stderr, "error: build command requires an entry file argument\n");
    return false;
  }
  if (opts->aot_cpu && opts->target != BUILD_TARGET_WASM && opts->target != BUILD_TARGET_HOSTED) {
    fprintf(stderr, "error: --aot compiles a WASM module: use it with --target wasm or --target hosted\n");
    return false;
  }
  if (opts->hosted_native && opts->target != BUILD_TARGET_HOSTED) {
    fprintf(stderr, "error: --native builds a hosted guest as a native library: use it with --target hosted\n");
    return false;
  }
  if (opts->hosted_native_ios && !opts->hosted_native) {
    fprintf(stderr, "error: --ios builds a hosted guest's native library for an iOS device: use it with --target hosted --native\n");
    return false;
  }
  if (opts->hosted_native && opts->aot_cpu) {
    fprintf(stderr, "error: --native builds a native library and --aot a WASM module's AOT file: give one of them\n");
    return false;
  }
  if (!opts->out_path) {
    switch (opts->target) {
      case BUILD_TARGET_WASM:
        opts->out_path = "build/web/index.html";
        break;
      case BUILD_TARGET_HOSTED:
#if defined(__APPLE__)
        opts->out_path = opts->hosted_native_ios ? "build/hosted/guest.ios-arm64.dylib"
                         : opts->hosted_native ? "build/hosted/guest.dylib" : "build/hosted/guest.wasm";
#else
        opts->out_path = opts->hosted_native ? "build/hosted/guest.so" : "build/hosted/guest.wasm";
#endif
        break;
      case BUILD_TARGET_COMPILED:
      default:
        /* the C with --emit-c, else the program */
        opts->out_path = opts->emit_c ? "build/out.c" : "build/app";
        break;
    }
  }
  return true;
}

static bool parse_pack_args(int argc, char** argv, PackOptions* opts) {
  opts->file_path = NULL;
  opts->target_id = NULL;
  opts->json = false;

  int i = 0;
  while (i < argc) {
    const char* arg = argv[i];
    if (strcmp(arg, "--json") == 0) {
      opts->json = true;
      i += 1;
      continue;
    }
    if (strcmp(arg, "--target") == 0) {
      if (i + 1 >= argc) {
        fprintf(stderr, "error: --target expects a target id\n");
        return false;
      }
      opts->target_id = argv[i + 1];
      i += 2;
      continue;
    }
    if (arg[0] == '-') {
      fprintf(stderr, "error: unknown pack option '%s'\n", arg);
      return false;
    }
    if (opts->file_path) {
      fprintf(stderr, "error: multiple pack files provided ('%s' and '%s')\n",
              opts->file_path,
              arg);
      return false;
    }
    opts->file_path = arg;
    i += 1;
  }

  if (!opts->file_path) {
    fprintf(stderr, "error: pack command requires a file argument\n");
    return false;
  }
  return true;
}

static bool file_exists(const char* path) {
  if (!path) return false;
  struct stat st;
  return stat(path, &st) == 0;
}

static bool directory_exists(const char* path) {
  if (!path) return false;
  struct stat st;
  if (stat(path, &st) != 0) {
    return false;
  }
  return S_ISDIR(st.st_mode);
}

static bool ensure_directory_component(const char* path) {
  if (!path || path[0] == '\0' || strcmp(path, ".") == 0 || strcmp(path, "..") == 0) {
    return true;
  }
  struct stat st;
  if (stat(path, &st) == 0) {
    if (S_ISDIR(st.st_mode)) {
      return true;
    }
    fprintf(stderr, "error: '%s' exists but is not a directory\n", path);
    return false;
  }
  if (mkdir(path, 0755) == 0) {
    return true;
  }
  if (errno == EEXIST) {
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
      return true;
    }
  }
  fprintf(stderr, "error: could not create directory '%s': %s\n", path, strerror(errno));
  return false;
}

static bool ensure_directory_tree(const char* dir_path) {
  if (!dir_path || dir_path[0] == '\0') {
    return true;
  }
  char path_copy[PATH_MAX];
  size_t len = strlen(dir_path);
  if (len >= sizeof(path_copy)) {
    fprintf(stderr, "error: directory path too long\n");
    return false;
  }
  memcpy(path_copy, dir_path, len + 1);
  for (char* cursor = path_copy + 1; *cursor; ++cursor) {
    if (*cursor == '/') {
      *cursor = '\0';
      if (!ensure_directory_component(path_copy)) {
        return false;
      }
      *cursor = '/';
    }
  }
  return ensure_directory_component(path_copy);
}

static bool ensure_parent_directory(const char* file_path) {
  if (!file_path || file_path[0] == '\0') {
    return false;
  }
  const char* slash = strrchr(file_path, '/');
  if (!slash) {
    return true;
  }
  size_t dir_len = (size_t)(slash - file_path);
  if (dir_len == 0) {
    return true;
  }
  char dir_path[PATH_MAX];
  if (dir_len >= sizeof(dir_path)) {
    fprintf(stderr, "error: output path too long\n");
    return false;
  }
  memcpy(dir_path, file_path, dir_len);
  dir_path[dir_len] = '\0';
  return ensure_directory_tree(dir_path);
}

static bool copy_stream(FILE* src, FILE* dest) {
  char buffer[4096];
  while (!feof(src)) {
    size_t read_bytes = fread(buffer, 1, sizeof(buffer), src);
    if (read_bytes > 0) {
      if (fwrite(buffer, 1, read_bytes, dest) != read_bytes) {
        return false;
      }
    }
    if (ferror(src)) {
      return false;
    }
  }
  return fflush(dest) == 0;
}

static bool copy_file_to(const char* src_path, const char* dest_path) {
  FILE* src = fopen(src_path, "rb");
  if (!src) {
    fprintf(stderr, "error: could not open runtime source '%s': %s\n", src_path, strerror(errno));
    return false;
  }
  FILE* dest = fopen(dest_path, "wb");
  if (!dest) {
    fprintf(stderr, "error: could not open '%s' for writing: %s\n", dest_path, strerror(errno));
    fclose(src);
    return false;
  }
  bool ok = copy_stream(src, dest);
  fclose(src);
  fclose(dest);
  return ok;
}

static bool copy_runtime_assets(const char* out_dir) {
  char src_h[PATH_MAX];
  char src_c[PATH_MAX];
  char dst_h[PATH_MAX];
  char dst_c[PATH_MAX];

  snprintf(src_h, sizeof(src_h), "%s/rae_runtime.h", RAE_RUNTIME_SOURCE_DIR);
  snprintf(src_c, sizeof(src_c), "%s/rae_runtime.c", RAE_RUNTIME_SOURCE_DIR);
  snprintf(dst_h, sizeof(dst_h), "%s/rae_runtime.h", out_dir);
  snprintf(dst_c, sizeof(dst_c), "%s/rae_runtime.c", out_dir);

  if (!copy_file_to(src_h, dst_h)) return false;
  if (!copy_file_to(src_c, dst_c)) return false;

  DIR* runtime_dir = opendir(RAE_RUNTIME_SOURCE_DIR);
  if (!runtime_dir) {
    fprintf(stderr, "error: could not open runtime source dir '%s': %s\n", RAE_RUNTIME_SOURCE_DIR, strerror(errno));
    return false;
  }
  struct dirent* ent;
  while ((ent = readdir(runtime_dir)) != NULL) {
    const char* name = ent->d_name;
    size_t len = strlen(name);
    // Both .c and .h: runtime modules may share a header, and
    // an emitted project that got the .c files but not their headers fails to
    // compile with a missing-include error that points at the copy step rather
    // than at anything the user wrote.
    bool is_c = (len >= 3 && strcmp(name + len - 2, ".c") == 0);
    bool is_h = (len >= 3 && strcmp(name + len - 2, ".h") == 0);
    if (strncmp(name, "runtime_", 8) != 0 || (!is_c && !is_h)) {
      continue;
    }
    char mod_src[PATH_MAX];
    char mod_dst[PATH_MAX];
    snprintf(mod_src, sizeof(mod_src), "%s/%s", RAE_RUNTIME_SOURCE_DIR, name);
    snprintf(mod_dst, sizeof(mod_dst), "%s/%s", out_dir, name);
    if (!copy_file_to(mod_src, mod_dst)) {
      closedir(runtime_dir);
      return false;
    }
  }
  closedir(runtime_dir);

  // rae_runtime.c #includes the vendored lodepng (PNG codec, Rae Image API),
  // so the emitted standalone project needs both files alongside it.
  char lp_src[PATH_MAX];
  char lp_dst[PATH_MAX];
  snprintf(lp_src, sizeof(lp_src), "%s/lodepng.h", RAE_RUNTIME_SOURCE_DIR);
  snprintf(lp_dst, sizeof(lp_dst), "%s/lodepng.h", out_dir);
  if (!copy_file_to(lp_src, lp_dst)) return false;
  snprintf(lp_src, sizeof(lp_src), "%s/lodepng.c", RAE_RUNTIME_SOURCE_DIR);
  snprintf(lp_dst, sizeof(lp_dst), "%s/lodepng.c", out_dir);
  if (!copy_file_to(lp_src, lp_dst)) return false;
  // Vendored Monocypher (lib/crypto) — included by rae_runtime.c through
  // runtime_crypto_monocypher.c the same way as lodepng.
  static const char* const monocypher_files[] = {
    "monocypher.c", "monocypher.h", "monocypher-ed25519.c", "monocypher-ed25519.h"
  };
  for (size_t mi = 0; mi < sizeof(monocypher_files) / sizeof(monocypher_files[0]); mi++) {
    snprintf(lp_src, sizeof(lp_src), "%s/%s", RAE_RUNTIME_SOURCE_DIR, monocypher_files[mi]);
    snprintf(lp_dst, sizeof(lp_dst), "%s/%s", out_dir, monocypher_files[mi]);
    if (!copy_file_to(lp_src, lp_dst)) return false;
  }
  // Vendored stb_image (JPEG decode for gpu2d, #228 / design #217) —
  // included by rae_runtime.c the same way as lodepng.
  snprintf(lp_src, sizeof(lp_src), "%s/stb_image.h", RAE_RUNTIME_SOURCE_DIR);
  snprintf(lp_dst, sizeof(lp_dst), "%s/stb_image.h", out_dir);
  return copy_file_to(lp_src, lp_dst);
}

static bool module_graph_has_module(const ModuleGraph* graph, const char* module_path) {
  for (ModuleNode* node = graph->head; node; node = node->next) {
    if (strcmp(node->module_path, module_path) == 0) {
      return true;
    }
  }
  return false;
}

static bool module_graph_append(ModuleGraph* graph,
                                const char* module_path,
                                const char* file_path,
                                AstModule* module) {
  ModuleNode* node = calloc(1, sizeof(ModuleNode));
  if (!node) {
    fprintf(stderr, "error: out of memory while building module graph\n");
    return false;
  }
  node->module_path = module_path ? strdup(module_path) : NULL;
  node->file_path = strdup(file_path);
  
  char canonical[PATH_MAX];
  if (realpath(file_path, canonical)) {
      node->canonical_path = strdup(canonical);
  } else {
      node->canonical_path = strdup(file_path);
  }

  node->module = module;
  if (module) {
      module->file_path = node->file_path;
      if (module_path && strcmp(module_path, "Target") == 0) apply_build_target(module);
      if (module_path && strcmp(module_path, "Pack") == 0) apply_pack_meta(module);
  }
  if ((module_path && !node->module_path) || !node->file_path || !node->canonical_path) {
    fprintf(stderr, "error: out of memory while duplicating module paths\n");
    if (node->module_path) free(node->module_path);
    free(node->file_path);
    if (node->canonical_path) free(node->canonical_path);
    free(node);
    return false;
  }
  if (!graph->head) {
    graph->head = graph->tail = node;
  } else {
    graph->tail->next = node;
    graph->tail = node;
  }
  return true;
}

static ModuleNode* module_graph_find(const ModuleGraph* graph, const char* module_path) {
  for (ModuleNode* node = graph->head; node; node = node->next) {
    if (strcmp(node->module_path, module_path) == 0) {
      return node;
    }
  }
  return NULL;
}

static bool module_stack_contains(const ModuleStack* stack, const char* module_path) {
  while (stack) {
    if (strcmp(stack->module_path, module_path) == 0) {
      return true;
    }
    stack = stack->next;
  }
  return false;
}

typedef struct {
  char** items;
  size_t count;
  size_t capacity;
} SegmentBuffer;

static void segment_buffer_free(SegmentBuffer* buf) {
  for (size_t i = 0; i < buf->count; ++i) {
    free(buf->items[i]);
  }
  free(buf->items);
  buf->items = NULL;
  buf->count = buf->capacity = 0;
}

static bool segment_buffer_push_copy(SegmentBuffer* buf, const char* start, size_t len) {
  if (len == 0) return true;
  if (buf->count == buf->capacity) {
    size_t new_capacity = buf->capacity ? buf->capacity * 2 : 8;
    char** new_items = realloc(buf->items, new_capacity * sizeof(char*));
    if (!new_items) {
      return false;
    }
    buf->items = new_items;
    buf->capacity = new_capacity;
  }
  char* copy = malloc(len + 1);
  if (!copy) {
    return false;
  }
  memcpy(copy, start, len);
  copy[len] = '\0';
  buf->items[buf->count++] = copy;
  return true;
}

static bool segment_buffer_pop(SegmentBuffer* buf) {
  if (buf->count == 0) {
    return false;
  }
  free(buf->items[buf->count - 1]);
  buf->count -= 1;
  return true;
}

static char* segment_buffer_join(const SegmentBuffer* buf) {
  if (buf->count == 0) return NULL;
  size_t total = 0;
  for (size_t i = 0; i < buf->count; ++i) {
    total += strlen(buf->items[i]);
  }
  total += buf->count - 1;
  char* result = malloc(total + 1);
  if (!result) {
    return NULL;
  }
  size_t offset = 0;
  for (size_t i = 0; i < buf->count; ++i) {
    size_t len = strlen(buf->items[i]);
    memcpy(result + offset, buf->items[i], len);
    offset += len;
    if (i + 1 < buf->count) {
      result[offset++] = '/';
    }
  }
  result[offset] = '\0';
  return result;
}

static bool segment_buffer_append_path(SegmentBuffer* buf, const char* path, bool include_last) {
  if (!path || !*path) return true;
  size_t len = strlen(path);
  size_t limit = len;
  if (!include_last) {
    const char* last = strrchr(path, '/');
    if (!last) {
      return true;
    }
    limit = (size_t)(last - path);
  }
  size_t i = 0;
  while (i < limit) {
    while (i < limit && path[i] == '/') i++;
    size_t start = i;
    while (i < limit && path[i] != '/') i++;
    size_t part_len = i - start;
    if (part_len > 0) {
      if (!segment_buffer_push_copy(buf, path + start, part_len)) {
        return false;
      }
    }
  }
  return true;
}

static char* sanitize_import_spec(const char* spec) {
  size_t len = strlen(spec);
  size_t start = 0;
  while (start < len && isspace((unsigned char)spec[start])) {
    start += 1;
  }
  size_t end = len;
  while (end > start && isspace((unsigned char)spec[end - 1])) {
    end -= 1;
  }
  size_t out_len = end - start;
  char* copy = malloc(out_len + 1);
  if (!copy) {
    return NULL;
  }
  for (size_t i = 0; i < out_len; ++i) {
    char c = spec[start + i];
    if (c == '\\') c = '/';
    copy[i] = c;
  }
  copy[out_len] = '\0';
  return copy;
}

static bool is_relative_spec(const char* spec) {
  if (!spec || !spec[0]) return false;
  if (spec[0] == '/') return false;
  if (spec[0] == '.') return true;
  return strncmp(spec, "./", 2) == 0 || strncmp(spec, "../", 3) == 0;
}

static char* normalize_import_path(const char* current_module_path, const char* spec) {
  char* sanitized = sanitize_import_spec(spec);
  if (!sanitized) {
    fprintf(stderr, "error: out of memory while normalizing module path\n");
    return NULL;
  }
  if (sanitized[0] == '\0') {
    fprintf(stderr, "error: empty module path is not allowed\n");
    free(sanitized);
    return NULL;
  }

  // #779: strip a trailing `.rae` up front so the `.`->`/` separator conversion
  // below never mangles the extension (derive_module_path passes real file paths
  // like `lib/ui/Theme.rae`). The per-segment strip further down then no-ops.
  {
    size_t szn = strlen(sanitized);
    if (szn > 4 && strcmp(sanitized + szn - 4, ".rae") == 0) sanitized[szn - 4] = '\0';
  }

  SegmentBuffer segments = {0};
  const char* cursor = sanitized;
#ifdef _WIN32
  /* an absolute file path: C:/a/b is the module a/b, as /a/b is elsewhere */
  if (isalpha((unsigned char)cursor[0]) && cursor[1] == ':') cursor += 2;
#endif
  bool treat_as_relative = false;
  if (cursor[0] == '/') {
    while (*cursor == '/') cursor++;
  } else {
    treat_as_relative = is_relative_spec(cursor);
  }

  // #779: absolute imports accept `.` OR `/` as the package/module separator, so
  // `import ui.Theme` == `import ui/Theme`. Relative specs (leading `.`/`..`) keep
  // `/` so `../bb` still means the parent package. The internal module_path stays
  // `/`-separated, so sema/mangler are unchanged.
  if (!treat_as_relative) {
    for (char* p = (char*)cursor; *p; ++p) { if (*p == '.') *p = '/'; }
  }

  if (treat_as_relative) {
    if (!current_module_path) {
      fprintf(stderr, "error: relative import '%s' is invalid here\n", spec);
      segment_buffer_free(&segments);
      free(sanitized);
      return NULL;
    }
    if (!segment_buffer_append_path(&segments, current_module_path, false)) {
      segment_buffer_free(&segments);
      free(sanitized);
      fprintf(stderr, "error: out of memory while normalizing module path\n");
      return NULL;
    }
  }

  while (*cursor) {
    while (*cursor == '/') cursor++;
    if (!*cursor) break;
    const char* start = cursor;
    while (*cursor && *cursor != '/') cursor++;
    size_t part_len = cursor - start;
    if (part_len == 0 || (part_len == 1 && start[0] == '.')) {
      continue;
    }
    if (part_len == 2 && start[0] == '.' && start[1] == '.') {
      if (!segment_buffer_pop(&segments)) {
        fprintf(stderr, "error: module path '%s' escapes project root\n", spec);
        segment_buffer_free(&segments);
        free(sanitized);
        return NULL;
      }
      continue;
    }
    if (!segment_buffer_push_copy(&segments, start, part_len)) {
      segment_buffer_free(&segments);
      free(sanitized);
      fprintf(stderr, "error: out of memory while normalizing module path\n");
      return NULL;
    }
  }

  if (segments.count == 0) {
    fprintf(stderr, "error: module path '%s' resolves to nothing\n", spec);
    segment_buffer_free(&segments);
    free(sanitized);
    return NULL;
  }

  char* last = segments.items[segments.count - 1];
  size_t last_len = strlen(last);
  if (last_len > 4 && strcmp(last + last_len - 4, ".rae") == 0) {
    last[last_len - 4] = '\0';
    last_len -= 4;
    if (last_len == 0) {
      fprintf(stderr, "error: module path '%s' is invalid\n", spec);
      segment_buffer_free(&segments);
      free(sanitized);
      return NULL;
    }
  }

  char* joined = segment_buffer_join(&segments);
  if (!joined) {
    fprintf(stderr, "error: out of memory while normalizing module path\n");
  }
  segment_buffer_free(&segments);
  free(sanitized);
  return joined;
}

static char* resolve_module_file(const char* root, const char* module_path) {
  if (!root) {
    size_t mod_len = strlen(module_path);
    size_t total = mod_len + 5;
    char* buffer = malloc(total);
    if (!buffer) return NULL;
    snprintf(buffer, total, "%s.rae", module_path);
    return buffer;
  }
  size_t root_len = strlen(root);
  size_t mod_len = strlen(module_path);
  size_t total = root_len + mod_len + 6;
  char* buffer = malloc(total);
  if (!buffer) {
    return NULL;
  }
  if (root_len > 0 && (root[root_len - 1] == '/' || root[root_len - 1] == '\\')) {
    root_len -= 1;
  }
  snprintf(buffer, total, "%.*s/%s.rae", (int)root_len, root, module_path);
  return buffer;
}

static char* derive_module_path(const char* root, const char* file_path) {
  if (!root) {
    return normalize_import_path(NULL, file_path);
  }
  size_t root_len = strlen(root);
  if (root_len > 0 && (root[root_len - 1] == '/' || root[root_len - 1] == '\\')) {
    root_len -= 1;
  }
  if (strncmp(file_path, root, root_len) != 0) {
    /* a source of the pack target outside the root (../products/x/src): its module path is the
     * file's path under that source folder */
    const char* source_root = pack_target_source_root_of(file_path);
    if (source_root) return derive_module_path(source_root, file_path);
    fprintf(stderr, "error: file '%s' is outside project root '%s'\n", file_path, root);
    return NULL;
  }
  const char* relative = file_path + root_len;
  if (*relative == '/' || *relative == '\\') {
    relative += 1;
  }
  if (*relative == '\0') {
    fprintf(stderr, "error: unable to derive module path for '%s'\n", file_path);
    return NULL;
  }
  char* normalized = normalize_import_path(NULL, relative);
  return normalized;
}


// Set by the CLI dispatch when the project root came from an explicit
// `--project` (as opposed to an ascended lib/core.rae marker). Process-wide:
// one invocation is either --project'd or not. Read into graph->explicit_root
// so the implicit scan knows whether root_path is safe to scan wholesale.
static bool s_explicit_project_root = false;

static bool module_graph_init(ModuleGraph* graph, Arena* arena, const char* project_root) {
  memset(graph, 0, sizeof(*graph));
  graph->arena = arena;
  graph->explicit_root = s_explicit_project_root;
  char* resolved = NULL;
  bool root_from_cwd = (project_root == NULL || project_root[0] == '\0');
  if (!root_from_cwd) {
    resolved = realpath(project_root, NULL);
    if (!resolved) {
      fprintf(stderr, "error: unable to resolve project path '%s'\n", project_root);
      return false;
    }
    graph->root_path = resolved;
  } else {
    graph->root_path = NULL; // No strict root for CWD-based runs
  }
  
  if (graph->root_path) {
    size_t len = strlen(graph->root_path);
    while (len > 1 && (graph->root_path[len - 1] == '/' || graph->root_path[len - 1] == '\\')) {
      graph->root_path[len - 1] = '\0';
      len -= 1;
    }
  }
  return true;
}

static void module_graph_free(ModuleGraph* graph) {
  ModuleNode* node = graph->head;
  while (node) {
    ModuleNode* next = node->next;
    free(node->module_path);
    free(node->file_path);
    free(node);
    node = next;
  }
  graph->head = graph->tail = NULL;
  free(graph->root_path);
  graph->root_path = NULL;
}

static void watch_sources_init(WatchSources* sources) {
  sources->files = NULL;
  sources->file_count = 0;
  sources->file_capacity = 0;
  sources->dirs = NULL;
  sources->dir_count = 0;
  sources->dir_capacity = 0;
}

static void watch_sources_clear(WatchSources* sources) {
  if (!sources) return;
  for (size_t i = 0; i < sources->file_count; ++i) {
    free(sources->files[i]);
  }
  for (size_t i = 0; i < sources->dir_count; ++i) {
    free(sources->dirs[i]);
  }
  free(sources->files);
  free(sources->dirs);
  watch_sources_init(sources);
}

static void watch_sources_move(WatchSources* dest, WatchSources* src) {
  watch_sources_clear(dest);
  *dest = *src;
  watch_sources_init(src);
}

static bool string_list_contains(char** list, size_t count, const char* path) {
  for (size_t i = 0; i < count; ++i) {
    if (strcmp(list[i], path) == 0) {
      return true;
    }
  }
  return false;
}

static bool watch_sources_ensure_capacity(char*** list, size_t* capacity, size_t required) {
  if (required <= *capacity) {
    return true;
  }
  size_t new_cap = *capacity == 0 ? 8 : (*capacity * 2);
  while (new_cap < required) {
    new_cap *= 2;
  }
  char** resized = realloc(*list, new_cap * sizeof(char*));
  if (!resized) {
    return false;
  }
  *list = resized;
  *capacity = new_cap;
  return true;
}

static bool watch_sources_add_dir(WatchSources* sources, const char* dir_path) {
  if (string_list_contains(sources->dirs, sources->dir_count, dir_path)) {
    return true;
  }
  if (!watch_sources_ensure_capacity(&sources->dirs, &sources->dir_capacity,
                                     sources->dir_count + 1)) {
    return false;
  }
  sources->dirs[sources->dir_count] = strdup(dir_path);
  if (!sources->dirs[sources->dir_count]) {
    return false;
  }
  sources->dir_count += 1;
  return true;
}

static bool watch_sources_add_file(WatchSources* sources, const char* path) {
  if (string_list_contains(sources->files, sources->file_count, path)) {
    return true;
  }
  if (!watch_sources_ensure_capacity(&sources->files, &sources->file_capacity,
                                     sources->file_count + 1)) {
    return false;
  }
  sources->files[sources->file_count] = strdup(path);
  if (!sources->files[sources->file_count]) {
    return false;
  }
  sources->file_count += 1;

  char dir_buffer[PATH_MAX];
  strncpy(dir_buffer, path, sizeof(dir_buffer) - 1);
  dir_buffer[sizeof(dir_buffer) - 1] = '\0';
  char* slash = strrchr(dir_buffer, '/');
#ifdef _WIN32
  char* win_slash = strrchr(dir_buffer, '\\');
  if (!slash || (win_slash && win_slash > slash)) {
    slash = win_slash;
  }
#endif
  if (slash) {
    if (slash == dir_buffer) {
      slash[1] = '\0';
    } else {
      *slash = '\0';
    }
  } else {
    strcpy(dir_buffer, ".");
  }
  return watch_sources_add_dir(sources, dir_buffer);
}

/* The WGSL parts the last build_c_backend_output composed shaders from
 * (shader_compose.h), for the `.deps` sidecar `rae watch` reads: the emit
 * runs in a subprocess, so this is how the parts reach the supervisor. */
static char** g_last_shader_parts = NULL;
static size_t g_last_shader_part_count = 0;
static void record_shader_parts(const CompilerContext* ctx) {
  for (size_t i = 0; i < g_last_shader_part_count; i++) free(g_last_shader_parts[i]);
  free(g_last_shader_parts);
  g_last_shader_parts = NULL;
  g_last_shader_part_count = 0;
  if (!ctx->shader_part_count) return;
  g_last_shader_parts = malloc(sizeof(char*) * ctx->shader_part_count);
  if (!g_last_shader_parts) return;
  for (size_t i = 0; i < ctx->shader_part_count; i++) {
    g_last_shader_parts[i] = strdup(ctx->shader_parts[i]);
    if (!g_last_shader_parts[i]) break;
    g_last_shader_part_count = i + 1;
  }
}

/* The `shader <path>` lines of a build's `.deps` sidecar, into the watch set. */
static void watch_collect_shader_parts(const char* build_dir, WatchSources* sources) {
  if (!build_dir || !build_dir[0]) return;
  char deps_path[PATH_MAX];
  snprintf(deps_path, sizeof(deps_path), "%s/app.c.deps", build_dir);
  FILE* df = fopen(deps_path, "r");
  if (!df) return;
  char line[PATH_MAX + 16];
  while (fgets(line, sizeof(line), df)) {
    if (strncmp(line, "shader ", 7) != 0) continue;
    char* path = line + 7;
    size_t n = strlen(path);
    while (n > 0 && (path[n - 1] == '\n' || path[n - 1] == '\r')) path[--n] = '\0';
    if (n) watch_sources_add_file(sources, path);
  }
  fclose(df);
}

static bool module_graph_collect_watch_sources(const ModuleGraph* graph, WatchSources* sources) {
  for (ModuleNode* node = graph->head; node; node = node->next) {
    if (!watch_sources_add_file(sources, node->file_path)) {
      return false;
    }
  }
  return true;
}

// The compiler's own bundled stdlib directory, so any project can use
// the single canonical stdlib without a per-project `lib/` symlink or
// copy — the same way gcc finds its headers and rustc its sysroot.
//
// Resolution order (computed once, cached):
//   1. $RAE_STDLIB (explicit override), if it contains core.rae.
//   2. Relative to the `rae` executable: the binary lives at
//      <repo>/compiler/bin/rae and the stdlib at <repo>/lib, so
//      <exedir>/../../lib. We also probe <exedir>/../lib and
//      <exedir>/lib so a relocated/installed binary still finds it.
// Returns NULL when no directory containing core.rae is found.
static const char* compiler_stdlib_dir(void) {
  static char cached[PATH_MAX];
  static int computed = 0;
  if (computed) {
    return cached[0] ? cached : NULL;
  }
  computed = 1;
  cached[0] = '\0';

  const char* env = getenv("RAE_STDLIB");
  if (env && env[0]) {
    char probe[PATH_MAX];
    snprintf(probe, sizeof(probe), "%s/core/Core.rae", env);  /* #818: core is a package */
    if (file_exists(probe)) {
      snprintf(cached, sizeof(cached), "%s", env);
      return cached;
    }
  }

  char exe[PATH_MAX];
#ifdef __APPLE__
  uint32_t size = sizeof(exe);
  if (_NSGetExecutablePath(exe, &size) != 0) {
    return NULL;
  }
#elif defined(__linux__) || defined(_WIN32)
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (n <= 0) {
    return NULL;
  }
  exe[n] = '\0';
#else
  return NULL;
#endif
  char real[PATH_MAX];
  if (!realpath(exe, real)) {
    snprintf(real, sizeof(real), "%s", exe);
  }
  char* slash = strrchr(real, '/');
  if (!slash) {
    return NULL;
  }
  *slash = '\0';  // `real` is now the executable's directory.

  const char* suffixes[] = { "/../../lib", "/../lib", "/lib", NULL };
  for (int i = 0; suffixes[i]; i++) {
    char cand[PATH_MAX];
    snprintf(cand, sizeof(cand), "%s%s", real, suffixes[i]);
    char probe[PATH_MAX];
    snprintf(probe, sizeof(probe), "%s/core/Core.rae", cand);  /* #818: core is a package */
    if (file_exists(probe)) {
      if (!realpath(cand, cached)) {
        snprintf(cached, sizeof(cached), "%s", cand);
      }
      return cached;
    }
  }
  cached[0] = '\0';
  return NULL;
}

static char* try_resolve_lib_module(const char* root, const char* normalized) {
  // #933: a declared dependency owns its import prefix (`import codec/Foo`
  // -> <depdir>/Foo.rae) ahead of any lib/ or stdlib fallback.
  {
    char* dep_file = rae_deps_resolve_module_file(normalized);
    if (dep_file) return dep_file;
  }
  // Check root/lib/normalized.rae
  if (root) {
    size_t root_len = strlen(root);
    size_t mod_len = strlen(normalized);
    size_t total = root_len + mod_len + 10; // /lib/ .rae
    char* buffer = malloc(total);
    if (buffer) {
      if (root_len > 0 && (root[root_len - 1] == '/' || root[root_len - 1] == '\\')) {
        root_len -= 1;
      }
      snprintf(buffer, total, "%.*s/lib/%s.rae", (int)root_len, root, normalized);
      if (file_exists(buffer)) {
        return buffer;
      }
      free(buffer);
    }
  }

  // Fallback: Check relative to compiler location (e.g. from tests/ or bin/)
  size_t mod_len = strlen(normalized);
  size_t total_fallback = mod_len + 16;
  char* b2 = malloc(total_fallback);
  if (b2) {
      snprintf(b2, total_fallback, "../lib/%s.rae", normalized);
      if (file_exists(b2)) return b2;
      
      snprintf(b2, total_fallback, "lib/%s.rae", normalized);
      if (file_exists(b2)) return b2;

      free(b2);
  }

  // Final fallback: the compiler's own bundled stdlib (relative to the
  // `rae` binary, or $RAE_STDLIB). This is what lets a sibling project
  // like game proto4 use the one stdlib without a `lib/` symlink —
  // it only kicks in when the project doesn't ship its own stdlib.
  const char* stdlib = compiler_stdlib_dir();
  if (stdlib) {
    size_t total = strlen(stdlib) + strlen(normalized) + 8; // "/" + ".rae"
    char* b3 = malloc(total);
    if (b3) {
      snprintf(b3, total, "%s/%s.rae", stdlib, normalized);
      if (file_exists(b3)) return b3;
      free(b3);
    }
  }

  return NULL;
}

// #786: resolve `import math` where `math` is a DIRECTORY (folder import) rather
// than a `math.rae` file. Mirrors try_resolve_lib_module's search order but checks
// for a directory. Returns a malloc'd path to the folder, or NULL.
static char* try_resolve_folder(const char* root, const char* normalized) {
  {
    char* dep_dir = rae_deps_resolve_folder(normalized);  /* #933 */
    if (dep_dir) return dep_dir;
  }
  if (root) {
    const char* fmts[2] = { "%s/%s", "%s/lib/%s" };
    for (int i = 0; i < 2; i++) {
      size_t total = strlen(root) + strlen(normalized) + 8;
      char* b = malloc(total);
      if (!b) return NULL;
      snprintf(b, total, fmts[i], root, normalized);
      if (directory_exists(b)) return b;
      free(b);
    }
  }
  size_t nl = strlen(normalized);
  char* b2 = malloc(nl + 16);
  if (b2) {
    snprintf(b2, nl + 16, "../lib/%s", normalized); if (directory_exists(b2)) return b2;
    snprintf(b2, nl + 16, "lib/%s", normalized); if (directory_exists(b2)) return b2;
    free(b2);
  }
  const char* stdlib = compiler_stdlib_dir();
  if (stdlib) {
    size_t total = strlen(stdlib) + nl + 4;
    char* b3 = malloc(total);
    if (b3) { snprintf(b3, total, "%s/%s", stdlib, normalized); if (directory_exists(b3)) return b3; free(b3); }
  }
  return NULL;
}

/* realpath of the paths the module loader asks about, kept for one build (module_graph_build resets
 * it): every import of every module asks, and most name the same files (6 % of a dev build of 106) */
typedef struct {
  char* path;
  char* canonical; /* NULL: realpath failed */
} CanonicalPath;
static CanonicalPath* g_canonical_paths = NULL;
static size_t g_canonical_cap = 0, g_canonical_count = 0;

static uint64_t canonical_hash(const char* path) {
  uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char* c = (const unsigned char*)path; *c; c++) hash = (hash ^ *c) * 1099511628211ULL;
  return hash;
}

static void canonical_paths_reset(void) {
  for (size_t i = 0; i < g_canonical_cap; i++) {
    free(g_canonical_paths[i].path);
    free(g_canonical_paths[i].canonical);
  }
  free(g_canonical_paths);
  g_canonical_paths = NULL;
  g_canonical_cap = g_canonical_count = 0;
}

static CanonicalPath* canonical_slot(CanonicalPath* slots, size_t cap, const char* path) {
  for (size_t i = (size_t)canonical_hash(path) & (cap - 1);; i = (i + 1) & (cap - 1)) {
    if (!slots[i].path || strcmp(slots[i].path, path) == 0) return &slots[i];
  }
}

/* realpath(path), from the build's table; NULL when it fails */
static const char* canonical_path_of(const char* path) {
  if ((g_canonical_count + 1) * 2 > g_canonical_cap) {
    size_t cap = g_canonical_cap ? g_canonical_cap * 2 : 1024;
    CanonicalPath* slots = calloc(cap, sizeof(CanonicalPath));
    for (size_t i = 0; i < g_canonical_cap; i++) {
      if (g_canonical_paths[i].path) *canonical_slot(slots, cap, g_canonical_paths[i].path) = g_canonical_paths[i];
    }
    free(g_canonical_paths);
    g_canonical_paths = slots;
    g_canonical_cap = cap;
  }
  CanonicalPath* slot = canonical_slot(g_canonical_paths, g_canonical_cap, path);
  if (!slot->path) {
    char resolved[PATH_MAX];
    slot->path = strdup(path);
    slot->canonical = realpath(path, resolved) ? strdup(resolved) : NULL;
    g_canonical_count++;
  }
  return slot->canonical;
}

static bool module_graph_load_module(ModuleGraph* graph,
                                     const char* module_path,
                                     const char* file_path,
                                     ModuleStack* stack,
                                     uint64_t* hash_out,
                                     bool no_implicit) {
    char canonical_path[PATH_MAX];
    const char* path_to_check = file_path;
    const char* known = canonical_path_of(file_path);
    if (known) {
      snprintf(canonical_path, sizeof canonical_path, "%s", known);
      path_to_check = canonical_path;
    }
  
    // Check by canonical path first (most reliable)
    for (ModuleNode* node = graph->head; node; node = node->next) {
      if (node->canonical_path && strcmp(node->canonical_path, path_to_check) == 0) {
        return true;
      }
    }
  
    if (module_graph_has_module(graph, module_path)) {
      return true;
    }
  
  if (module_stack_contains(stack, module_path)) {
    // Cyclic import: this module is already being loaded higher up the stack and
    // WILL be appended to the graph once that frame finishes its imports. Rae
    // compiles by MERGING every loaded module into one AstModule and running one
    // global sema/codegen pass over it (see merge_module_graph), so load order is
    // irrelevant to name/type resolution and mutual references across modules are
    // safe. The recursive loader must only avoid re-entering an in-progress module
    // (which would infinitely recurse); returning true here breaks the recursion
    // and lets the outer frame complete the append. This is what lets two ECS
    // systems reference each other's types without an artificial shared "types"
    // module or dependency inversion (#743).
    return true;
  }
  /* a file of a module folder takes the folder's module name (module_folder.c); taken before
   * this file's own imports load, which must not inherit it */
  char* logical_name = graph->pending_logical ? strdup(graph->pending_logical) : NULL;
  graph->pending_logical = NULL;
  size_t file_size = 0;
  char* source = read_file(file_path, &file_size);
  if (!source) {
    free(logical_name);
    fprintf(stderr, "error: could not read module file '%s'\n", file_path);
    module_stack_print_trace(stack, module_path);
    return false;
  }
  /* #919: the formatter runs FIRST — the build lexes the canonical bytes. */
  /* #933: dependency sources are vendored/cloned, not this project's — the
   * canonical-format preflight neither rewrites nor check-fails them. */
  if (!rae_deps_owns_path(file_path) && !rae_preflight_source(file_path, &source, &file_size)) {
    free(source);
    return false;
  }
  if (hash_out) {
    uint64_t module_hash = hash_bytes(source, file_size);
    *hash_out ^= module_hash + 0x9e3779b97f4a7c15ull + (*hash_out << 6) + (*hash_out >> 2);
  }
  {
    long long lines = count_source_lines(source, file_size);
    g_build_total_lines += lines;
    g_build_modules++;
    progress_module_loaded((int)g_build_modules);
    if (graph->root_path && strncmp(path_to_check, graph->root_path, strlen(graph->root_path)) == 0) {
      g_build_project_lines += lines;
    }
  }

  // Default mode: every stdlib module (core, string, math, io, sys, char)
  // is auto-loaded unless this file opts out via `import "nostdlib"` or
  // the compiler was invoked with `--no-implicit`. The old trigger-
  // symbol scanner (needs_math, needs_string, …) was a brittle
  // hand-picked allowlist — e.g. it caught `.concat()` and `.sub()` but
  // not `.length()` or `.equals()`, forcing every caller of those to
  // write an explicit `import string`. Dead-code elimination at the C
  // backend / VM mangler level handles the unused-symbol cost.
  bool use_stdlib = true;
  {
    TokenList tokens = lexer_tokenize(graph->arena, file_path, source, file_size, true);
    if (tokens.had_error) {
        free(source);
        return false;
    }
    for (size_t i = 0; i < tokens.count; i++) {
        Token* t = &tokens.data[i];
        if (t->kind == TOK_KW_IMPORT || t->kind == TOK_KW_EXPORT) {
            if (i + 1 < tokens.count) {
                Token* next = &tokens.data[i+1];
                if (next->kind == TOK_IDENT && str_eq_cstr(next->lexeme, "nostdlib")) {
                    use_stdlib = false;
                }
                if (next->kind == TOK_STRING || next->kind == TOK_STRING_START || next->kind == TOK_RAW_STRING) {
                    Str s = next->lexeme;
                    if (next->kind == TOK_STRING || next->kind == TOK_STRING_START) {
                        if (s.len >= 10 && strncmp(s.data + 1, "nostdlib", 8) == 0 && (s.data[9] == '"' || s.data[9] == ' ' || s.data[9] == '\0' || s.data[9] == '}')) {
                            use_stdlib = false;
                        }
                    } else {
                        if (s.len == 8 && strncmp(s.data, "nostdlib", 8) == 0) {
                            use_stdlib = false;
                        }
                    }
                }
            }
        }
    }
  }

  ModuleStack frame = {.module_path = module_path, .next = stack};
  // Auto-load every stdlib module unless this file is itself one of them
  // (the self-exclude list below prevents cycles — e.g. lib/string.rae
  // depends on lib/core.rae but lib/core.rae must NOT auto-load
  // lib/string.rae). All other files get the full stdlib for free.
  if (use_stdlib && !no_implicit &&
      (!module_path || (strncmp(module_path, "core/", 5) != 0 &&
                        strcmp(module_path, "Math") != 0 &&
                        strcmp(module_path, "Io") != 0 &&
                        strcmp(module_path, "String") != 0 &&
                        strcmp(module_path, "Sys") != 0 &&
                        strcmp(module_path, "Target") != 0 &&
                        strcmp(module_path, "Pack") != 0))) {
    // Prelude: auto-loaded => auto-opened for every file. `core/Core` pulls in
    // its sibling `core/List` (the generic List(T)), which is a fundamental type
    // used pervasively via bare/UFCS (.add/.get) — requiring a per-file
    // `open core/List` would be impractical and break "list operations keep
    // working" (docs/module-namespacing.md).
    static const char* stdlib_modules[] = { "core/Core", "String", "Math", "Io", "Sys" };
    for (size_t i = 0; i < sizeof(stdlib_modules) / sizeof(stdlib_modules[0]); i++) {
      const char* name = stdlib_modules[i];
      if (module_graph_has_module(graph, name)) continue;
      if (module_stack_contains(&frame, name)) continue;
      char* path = try_resolve_lib_module(graph->root_path, name);
      if (!path) continue;
      if (!module_graph_load_module(graph, name, path, &frame, hash_out, no_implicit)) {
        free(path);
        return false;
      }
      free(path);
      // Mark the intentional prelude so resolution treats it as opened
      // everywhere — distinct from modules incidentally discovered via imports.
      ModuleNode* loaded = module_graph_find(graph, name);
      if (loaded) loaded->is_auto_loaded = true;
      // #818: a package prelude entry (`core/Core`) auto-loads its siblings via
      // the isMain rule; auto-OPEN the whole folder so every sibling's decls
      // (List, the maps) are bare-callable everywhere, exactly as the single
      // core.rae was before the split.
      const char* pkgslash = strrchr(name, '/');
      if (pkgslash) {
        size_t folder_len = (size_t)(pkgslash - name) + 1;  // include the '/'
        for (ModuleNode* n = graph->head; n; n = n->next) {
          if (n->module_path && strncmp(n->module_path, name, folder_len) == 0)
            n->is_auto_loaded = true;
        }
      }
    }
    /* Target (docs/platform-conditional-code.md): loaded for every file, but
     * only IMPORTED there, so its names are written qualified (`Target.os`)
     * and a bare `os` or `simd` is never taken */
    if (!module_graph_has_module(graph, "Target") && !module_stack_contains(&frame, "Target")) {
      char* target_path = try_resolve_lib_module(graph->root_path, "Target");
      if (target_path) {
        bool loaded_ok = module_graph_load_module(graph, "Target", target_path, &frame, hash_out, no_implicit);
        free(target_path);
        if (!loaded_ok) return false;
        ModuleNode* target_node = module_graph_find(graph, "Target");
        if (target_node) target_node->is_prelude_import = true;
      }
    }
    /* Pack: the program's own pack's meta (Pack.name, Pack.version), seen
     * like Target, qualified */
    if (!module_graph_has_module(graph, "Pack") && !module_stack_contains(&frame, "Pack")) {
      char* pack_module_path = try_resolve_lib_module(graph->root_path, "Pack");
      if (pack_module_path) {
        bool loaded_ok = module_graph_load_module(graph, "Pack", pack_module_path, &frame, hash_out, no_implicit);
        free(pack_module_path);
        if (!loaded_ok) return false;
        ModuleNode* pack_node = module_graph_find(graph, "Pack");
        if (pack_node) pack_node->is_prelude_import = true;
      }
    }
  }

  TokenList tokens = lexer_tokenize(graph->arena, file_path, source, file_size, true);
  if (tokens.had_error) {
      free(source);
      return false;
  }
  AstModule* module = parse_module(graph->arena, file_path, tokens);
  if (!module || module->had_error) {
    free(source);
    return false;
  }

  // #787: if this file is a folder import MAIN module (its basename == PascalCase
  // of its folder's last component, e.g. renderSystem/RenderSystem), also load the
  // sibling .rae files in the same folder, so `import pkg.Main` exposes the whole
  // package. Exporting siblings merge into this main module; the rest become their
  // own modules. A plain module (not named after its folder) does not pull siblings.
  // A file of a module folder never does: the folder loads all its files itself, with
  // the folder's module name (docs/module-model-options.md); a sibling pulled here would
  // load first without it.
  if (module_path && !logical_name) {
    const char* mp = module_path;
    const char* lastSlash = strrchr(mp, '/');
    if (lastSlash && lastSlash > mp) {
      const char* base = lastSlash + 1;
      const char* folderStart = mp;
      for (const char* p = mp; p < lastSlash; p++) if (*p == '/') folderStart = p + 1;
      size_t compLen = (size_t)(lastSlash - folderStart);
      bool isMain = compLen > 0 && strlen(base) == compLen
        && (char)toupper((unsigned char)folderStart[0]) == base[0]
        && (compLen == 1 || strncmp(folderStart + 1, base + 1, compLen - 1) == 0);
      if (isMain) {
        size_t folderLen = (size_t)(lastSlash - mp);
        char dir[PATH_MAX]; snprintf(dir, sizeof dir, "%s", file_path);
        char* ds = strrchr(dir, '/'); if (ds) *ds = '\0'; else { dir[0] = '.'; dir[1] = '\0'; }
        char thisname[520]; snprintf(thisname, sizeof thisname, "%s.rae", base);
        DIR* dh = opendir(dir);
        if (dh) {
          struct dirent* ent;
          while ((ent = readdir(dh)) != NULL) {
            const char* nm = ent->d_name;
            size_t nlen = strlen(nm);
            if (nlen <= 4 || strcmp(nm + nlen - 4, ".rae") != 0) continue;
            if (strcmp(nm, thisname) == 0) continue;  // skip the main file itself
            char childmod[1024]; char childfile[PATH_MAX];
            snprintf(childmod, sizeof childmod, "%.*s/%.*s", (int)folderLen, mp, (int)(nlen - 4), nm);
            snprintf(childfile, sizeof childfile, "%s/%s", dir, nm);
            module_graph_load_module(graph, childmod, childfile, &frame, NULL, no_implicit);
          }
          closedir(dh);
        }
      }
    }
  }

  for (AstImport* import = module->imports; import; import = import->next) {
    char* raw = str_to_cstr(import->path);
    if (!raw) {
      fprintf(stderr, "error: out of memory while reading import path\n");
      return false;
    }
    if (strcmp(raw, "nostdlib") == 0) {
      free(raw);
      continue;
    }
    // #23184735: imports are package paths (`import ui/Theme`), never
    // file-relative (`./x`, `../x`): the project's own files are visible with
    // no import at all (docs/module-namespacing.md, "Project folders"), so a
    // relative path is never needed — and reads as a path, not a module.
    if (is_relative_spec(raw)) {
      char message[1024];
      snprintf(message, sizeof message,
        "relative import '%s' is not supported: the project's own files are visible without "
        "an import, and a lib/ or dependency package is imported by its package path "
        "(`import ui/Theme`)", raw);
      diag_error(file_path, (int)import->line, (int)import->column, message);
      free(raw);
      return false;
    }
    char* normalized = normalize_import_path(module_path, raw);
    free(raw);
    if (!normalized) {
      return false;
    }
    /* docs/module-model-options.md rule 8: spelled as on disk, on every system */
    {
      char case_message[PATH_MAX + 512];
      if (!import_case_check(normalized, import->is_open ? "open" : "import", graph->root_path,
                             compiler_stdlib_dir(), case_message, sizeof case_message)) {
        diag_error(file_path, (int)import->line, (int)import->column, case_message);
        free(normalized);
        return false;
      }
    }
    /* docs/module-model-options.md: a module is a PascalCase file or a PascalCase folder */
    {
      char folder_dir[PATH_MAX];
      char folder_message[PATH_MAX * 3];
      int folder = module_folder_resolve(normalized, graph->root_path, compiler_stdlib_dir(),
                                         folder_dir, sizeof folder_dir, folder_message,
                                         sizeof folder_message);
      if (folder < 0) {
        diag_error(file_path, (int)import->line, (int)import->column, folder_message);
        free(normalized);
        return false;
      }
      if (folder > 0) {
        ModuleFolderFiles files;
        if (!module_folder_list(folder_dir, &files, folder_message, sizeof folder_message)) {
          diag_error(file_path, (int)import->line, (int)import->column, folder_message);
          module_folder_files_free(&files);
          free(normalized);
          return false;
        }
        for (int i = 0; i < files.count; i++) {
          char part_path[2048];
          snprintf(part_path, sizeof part_path, "%s/%s", normalized, files.items[i].stem);
          graph->pending_logical = normalized;
          bool loaded = module_graph_load_module(graph, part_path, files.items[i].path, &frame,
                                                 hash_out, no_implicit);
          graph->pending_logical = NULL;
          if (!loaded) {
            module_folder_files_free(&files);
            free(normalized);
            return false;
          }
        }
        module_folder_files_free(&files);
        free(normalized);
        continue;
      }
      char owner[1024];
      if (module_folder_owner(normalized, owner, sizeof owner)) {
        snprintf(folder_message, sizeof folder_message,
                 "'%s' is a file of the module folder '%s', not a module of its own: write "
                 "`%s %s` (docs/module-model-options.md)", normalized, owner,
                 import->is_open ? "open" : "import", owner);
        diag_error(file_path, (int)import->line, (int)import->column, folder_message);
        free(normalized);
        return false;
      }
    }
    char* child_file = resolve_module_file(graph->root_path, normalized);
    if (!child_file || !file_exists(child_file)) {
      char* lib_file = try_resolve_lib_module(graph->root_path, normalized);
      if (lib_file) {
        free(child_file);
        child_file = lib_file;
      } else {
        // #786: folder import import — `import math` where `math/` is a directory
        // (no `math.rae`) loads every module in it (math/Vec3, math/Trig, ...). They
        // become reachable as `math.Vec3.func()` (the `import math` node registers
        // package `math` for visibility). A file `math.rae` takes precedence above.
        char* folder = try_resolve_folder(graph->root_path, normalized);
        if (folder) {
          DIR* dh = opendir(folder);
          if (dh) {
            struct dirent* ent;
            while ((ent = readdir(dh)) != NULL) {
              const char* nm = ent->d_name;
              size_t nlen = strlen(nm);
              if (nlen > 4 && strcmp(nm + nlen - 4, ".rae") == 0) {
                char childmod[1024];
                char childfile[PATH_MAX];
                snprintf(childmod, sizeof childmod, "%s/%.*s", normalized, (int)(nlen - 4), nm);
                snprintf(childfile, sizeof childfile, "%s/%s", folder, nm);
                module_graph_load_module(graph, childmod, childfile, &frame, NULL, no_implicit);
              }
            }
            closedir(dh);
          }
          free(folder);
          free(normalized);
          free(child_file);
          continue;
        }
        fprintf(stderr, "error: imported module '%s' not found (required by '%s')\n", normalized,
                module_path ? module_path : "<entry>");
        module_stack_print_trace(&frame, normalized);
        free(normalized);
        free(child_file);
        return false;
      }
    }
    if (!module_graph_load_module(graph, normalized, child_file, &frame, hash_out, no_implicit)) {
      free(normalized);
      free(child_file);
      return false;
    }
    free(normalized);
    free(child_file);
  }
  if (!module_graph_append(graph, module_path, file_path, module)) {
    free(source);
    free(logical_name);
    return false;
  }
  graph->tail->logical_name = logical_name;
  free(source);
  return true;
}

static bool load_nested_module_folders(ModuleGraph* graph, const char* dir_path, const char* skip_file,
                                       uint64_t* hash_out, bool no_implicit);

/* A PascalCase folder of a program's own tree (docs/module-model-options.md option B): its files
 * and those of its camelCase subfolders are one module, named by the folder's path from the
 * project root (`Hud`, `screens/Hud`), and each PascalCase folder under it is a module of its own.
 * A file and a folder of one name beside it is an error. */
static bool load_project_module_folder(ModuleGraph* graph, const char* parent, const char* name,
                                       const char* skip_file, uint64_t* hash_out, bool no_implicit) {
  char folder[PATH_MAX];
  char file[PATH_MAX];
  snprintf(folder, sizeof folder, "%s/%s", parent, name);
  snprintf(file, sizeof file, "%s/%s.rae", parent, name);
  if (module_folder_exists_exact(file, false)) {
    fprintf(stderr, "error: '%s' is both a file and a folder (%s and %s/): a module is one of them, "
            "so remove the file or move it into the folder (docs/module-model-options.md rule 1)\n",
            name, diag_simplify_path(file), diag_simplify_path(folder));
    return false;
  }
  char* logical = derive_module_path(graph->root_path, file);
  if (!logical) return false;
  ModuleFolderFiles files;
  char message[PATH_MAX * 3];
  if (!module_folder_list(folder, &files, message, sizeof message)) {
    fprintf(stderr, "error: %s\n", message);
    module_folder_files_free(&files);
    free(logical);
    return false;
  }
  bool ok = true;
  for (int i = 0; i < files.count && ok; i++) {
    if (skip_file && strcmp(files.items[i].path, skip_file) == 0) continue;
    char part_path[2048];
    snprintf(part_path, sizeof part_path, "%s/%s", logical, files.items[i].stem);
    if (module_graph_has_module(graph, part_path)) continue;
    graph->pending_logical = logical;
    ok = module_graph_load_module(graph, part_path, files.items[i].path, NULL, hash_out, no_implicit);
    graph->pending_logical = NULL;
  }
  module_folder_files_free(&files);
  free(logical);
  if (!ok) return false;
  /* the PascalCase folders under it, below camelCase subfolders too: modules of their own */
  return load_nested_module_folders(graph, folder, skip_file, hash_out, no_implicit);
}

static bool load_nested_module_folders(ModuleGraph* graph, const char* dir_path, const char* skip_file,
                                       uint64_t* hash_out, bool no_implicit) {
  DIR* dir = opendir(dir_path);
  if (!dir) return true;
  bool ok = true;
  struct dirent* entry;
  while (ok && (entry = readdir(dir)) != NULL) {
    if (entry->d_name[0] == '.') continue;
    char child[PATH_MAX];
    snprintf(child, sizeof child, "%s/%s", dir_path, entry->d_name);
    struct stat st;
    if (stat(child, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
    if (module_folder_name_is_module(entry->d_name, strlen(entry->d_name))) {
      ok = load_project_module_folder(graph, dir_path, entry->d_name, skip_file, hash_out, no_implicit);
    } else {
      ok = load_nested_module_folders(graph, child, skip_file, hash_out, no_implicit);
    }
  }
  closedir(dir);
  return ok;
}

static bool scan_directory_for_modules(ModuleGraph* graph,
                                       const char* dir_path,
                                       const char* skip_file,
                                       uint64_t* hash_out,
                                       bool no_implicit) {
  DIR* dir = opendir(dir_path);
  if (!dir) {
    return true;
  }
  struct dirent* entry;
  while ((entry = readdir(dir))) {
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
      continue;
    }
    char child_path[PATH_MAX];
    int written = snprintf(child_path, sizeof(child_path), "%s/%s", dir_path, entry->d_name);
    if (written <= 0 || (size_t)written >= sizeof(child_path)) {
      continue;
    }
    struct stat st;
    if (stat(child_path, &st) != 0) {
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      // #665: never auto-scan a `lib/` directory. `lib` is the external/stdlib
      // PACKAGE space (sema keys visibility on `/lib/` anywhere in the path),
      // reached only through `import`/prelude, which resolve + de-duplicate each
      // module once. A downstream project that symlinks this repo's `lib/` under
      // its own `--project` root would otherwise have the project scan (a) compile
      // un-imported sibling packages (e.g. ui/legacy_raylib) and (b) re-include a
      // module already loaded by import under a second module path -> `redefinition`
      // C errors. Skipping `lib` keeps the scan to the project's OWN source.
      if (strcmp(entry->d_name, "lib") == 0) {
        continue;
      }
      // #933: a dot-directory is never project source (`.git`, `build` caches,
      // and `.rae/deps/<name>` — cloned dependencies, reachable only through the
      // dep resolver under their own import prefix, never as `.rae/deps/...`).
      if (entry->d_name[0] == '.') {
        continue;
      }
      // #64888955: a path dependency's folder inside the project tree
      // (`vendor/sdk`) is its own package, loaded only through its `dep` name
      // (`import sdk/Greeting`), never as project source under its folder path
      if (rae_deps_owns_path(child_path)) {
        continue;
      }
      /* docs/module-model-options.md option B: a PascalCase folder in a program's own tree is a
       * module folder, as in lib/ and packages; the program still sees it with no import */
      if (module_folder_name_is_module(entry->d_name, strlen(entry->d_name))) {
        if (!load_project_module_folder(graph, dir_path, entry->d_name, skip_file, hash_out, no_implicit)) {
          closedir(dir);
          return false;
        }
        continue;
      }
      if (!scan_directory_for_modules(graph, child_path, skip_file, hash_out, no_implicit)) {
        closedir(dir);
        return false;
      }
      continue;
    }
    if (!S_ISREG(st.st_mode)) {
      continue;
    }
    size_t len = strlen(child_path);
    if (len < 4 || strcmp(child_path + len - 4, ".rae") != 0) {
      continue;
    }
    if (skip_file && strcmp(child_path, skip_file) == 0) {
      continue;
    }
    char* module_path = derive_module_path(graph->root_path, child_path);
    if (!module_path) {
      closedir(dir);
      return false;
    }
    if (!module_graph_has_module(graph, module_path)) {
      if (!module_graph_load_module(graph, module_path, child_path, NULL, hash_out, no_implicit)) {
        free(module_path);
        closedir(dir);
        return false;
      }
    }
    free(module_path);
  }
  closedir(dir);
  return true;
}

static bool auto_import_directory(ModuleGraph* graph, const char* entry_file_path, uint64_t* hash_out, bool no_implicit) {
  char* dir_copy = strdup(entry_file_path);
  if (!dir_copy) {
    fprintf(stderr, "error: out of memory while scanning project directory\n");
    return false;
  }
  char* slash = strrchr(dir_copy, '/');
  if (!slash) {
    free(dir_copy);
    return true;
  }
  *slash = '\0';
  bool ok = scan_directory_for_modules(graph, dir_copy, entry_file_path, hash_out, no_implicit);
  free(dir_copy);
  return ok;
}

static bool module_graph_build(ModuleGraph* graph, const char* entry_file, uint64_t* hash_out, bool no_implicit) {
  dir_listing_reset();  /* (the folders are read again for this build) */
  canonical_paths_reset();
  char* resolved_entry = realpath(entry_file, NULL);
  if (!resolved_entry) {
    fprintf(stderr, "error: unable to resolve entry file '%s'\n", entry_file);
    return false;
  }
  char* module_path = derive_module_path(graph->root_path, resolved_entry);
  if (!module_path) {
    free(resolved_entry);
    return false;
  }
  bool ok = module_graph_load_module(graph, module_path, resolved_entry, NULL, hash_out, no_implicit);
  if (!ok) {
    free(module_path);
    free(resolved_entry);
    return false;
  }

  // Load core library explicitly if it exists in the project root
  if (graph->root_path && !no_implicit) {
      char core_path[PATH_MAX];
      snprintf(core_path, sizeof(core_path), "%s/lib/core/Core.rae", graph->root_path);  /* #818 */
      if (file_exists(core_path)) {
          // Don't realpath() here: when <project>/lib/ is a symlink
          // into a sibling stdlib checkout (the rae-port pattern), the
          // realpath resolves outside graph->root_path and
          // derive_module_path then rejects it as "outside project
          // root". The unresolved <project>/lib/core.rae path always
          // sits inside root, which is what we need for the relative
          // module-name derivation.
          char* core_module_path = derive_module_path(graph->root_path, core_path);
          if (core_module_path) {
              module_graph_load_module(graph, core_module_path, core_path, NULL, hash_out, no_implicit);
              free(core_module_path);
          }
      }
  }

  ModuleNode* entry_node = module_graph_find(graph, module_path);
  // Implicitly import the project's .rae files (recursively). Scan from the
  // PROJECT ROOT when it was set EXPLICITLY (`--project`), so an entry deep in
  // the tree (game/ui/hud.rae) still sees every project file (game/**). Without
  // an explicit --project, `root_path` is a lib-marker root discovered by
  // ascending to a `lib/core.rae` (often a repo root far above the project), so
  // scanning it would pull in unrelated files — fall back to the entry file's
  // own directory, exactly as before. (docs/module-namespacing.md)
  if (entry_node && !no_implicit && g_pack_target.narrow) {
    /* the pack target's sources are the compiled set: each folder scanned as the root is, each
     * file loaded */
    for (size_t i = 0; i < g_pack_target.source_count; i++) {
      const char* source = g_pack_target.sources[i];
      bool ok = true;
      if (g_pack_target.source_is_dir[i]) {
        ok = scan_directory_for_modules(graph, source, entry_node->file_path, hash_out, no_implicit);
      } else if (strcmp(source, entry_node->file_path) != 0) {
        size_t n = strlen(source);
        if (n > 4 && strcmp(source + n - 4, ".rae") == 0) {
          char* source_module = derive_module_path(graph->root_path, source);
          ok = source_module != NULL;
          if (ok && !module_graph_has_module(graph, source_module))
            ok = module_graph_load_module(graph, source_module, source, NULL, hash_out, no_implicit);
          free(source_module);
        }
      }
      if (!ok) {
        free(module_path);
        free(resolved_entry);
        return false;
      }
    }
  } else if (entry_node && !no_implicit) {
    bool scanned = (graph->explicit_root && graph->root_path)
      ? scan_directory_for_modules(graph, graph->root_path, entry_node->file_path, hash_out, no_implicit)
      : auto_import_directory(graph, entry_node->file_path, hash_out, no_implicit);
    if (!scanned) {
      free(module_path);
      free(resolved_entry);
      return false;
    }
  }
  free(module_path);
  free(resolved_entry);
  /* #919: --check-format / RAE_FORMAT=check — the closure is loaded, now
   * refuse the build if any of it was not canonical. */
  if (rae_preflight_report() > 0) return false;
  return true;
}

static AstModule merge_module_graph(const ModuleGraph* graph) {
  AstModule merged = {.file_path = NULL, .imports = NULL, .decls = NULL};
  if (graph->tail && graph->tail->module) {
      merged.file_path = graph->tail->module->file_path;
  }
  AstDecl* head = NULL;
  AstDecl* tail = NULL;
  // Per-file import/open directives are flattened away by the merge; register
  // them keyed by file first so sema can resolve aliases + import/open per file
  // (docs/module-namespacing.md).
  sema_reset_file_scopes();
  for (ModuleNode* node = graph->head; node; node = node->next) {
    if (node->module) sema_register_file_imports(graph->arena, node->module->file_path, node->module->imports);
    // Prelude (auto-load set) is opened for every file. Driven by the load
    // mechanism's flag, not a hardcoded resolver list.
    if (node->is_auto_loaded && node->module_path) sema_register_global_open(graph->arena, node->module_path);
    if (node->is_prelude_import && node->module_path) sema_register_global_import(graph->arena, node->module_path);
  }
  // Collision guard: namespaced extern symbols are rae_ext_<module-path>_<name>
  // with '/'->'_'. Two DISTINCT module paths must never map to the same prefix
  // (e.g. a hypothetical `map/int` vs top-level `map_int`), or their externs
  // would silently bind to the same C symbol. Reject that at build time so the
  // encoding is provably collision-safe (docs/module-namespacing.md).
  for (ModuleNode* a = graph->head; a; a = a->next) {
    if (!a->module_path) continue;
    char pa[512]; rae_mangle_module_path(a->module_path, pa, sizeof(pa));
    for (ModuleNode* b = a->next; b; b = b->next) {
      if (!b->module_path || strcmp(a->module_path, b->module_path) == 0) continue;
      char pb[512]; rae_mangle_module_path(b->module_path, pb, sizeof(pb));
      if (strcmp(pa, pb) == 0) {
        fprintf(stderr,
          "error: module paths '%s' and '%s' both mangle to the C-symbol prefix "
          "'rae_ext_%s_*' — rename one so namespaced externs cannot collide\n",
          a->module_path, b->module_path, pa);
        merged.had_error = true;
        return merged;
      }
    }
  }
  for (ModuleNode* node = graph->head; node; node = node->next) {
    // #787: a file with a bare `export` directive belongs to the folder import's
    // same-named MAIN module: its decls' logical module_name is retargeted from
    // `pkg/Helper` to `pkg/PascalCase(pkg)` (e.g. renderSystem/Helper -> renderSystem/
    // RenderSystem), so importing/opening the main module exposes them too.
    const char* target_module_name = node->logical_name ? node->logical_name : node->module_path;
    if (!node->logical_name && node->module->export_to_main && node->module_path) {
      const char* mp = node->module_path;
      const char* lastSlash = strrchr(mp, '/');
      if (lastSlash && lastSlash > mp) {
        size_t folderLen = (size_t)(lastSlash - mp);
        const char* folderStart = mp;
        for (const char* p = mp; p < lastSlash; p++) if (*p == '/') folderStart = p + 1;
        size_t compLen = (size_t)(lastSlash - folderStart);
        char* built = malloc(folderLen + 2 + compLen);
        if (built) {
          memcpy(built, mp, folderLen);
          built[folderLen] = '/';
          memcpy(built + folderLen + 1, folderStart, compLen);
          built[folderLen + 1] = (char)toupper((unsigned char)folderStart[0]);
          built[folderLen + 1 + compLen] = '\0';
          target_module_name = built;  // persists for the compile (freed at process exit)
        }
      }
    }
    // Stamp each decl with its origin file so sema can answer "did
    // this call come from stdlib?" after the merge — module->file_path
    // alone only remembers the LAST file, not per-decl provenance.
    for (AstDecl* d = node->module->decls; d; d = d->next) {
      if (!d->origin_file) d->origin_file = node->module->file_path;
      // Remember the logical module (e.g. "math", "filesystem") so sema can
      // resolve namespace-qualified calls like `math.sin(x)` after the merge
      // flattens everything (docs/module-namespacing.md).
      if (!d->module_name) d->module_name = target_module_name;
      // Mirror onto the func decl so the mangler (which only sees AstFuncDecl)
      // can build namespace-qualified extern C symbols.
      if (d->kind == AST_DECL_FUNC && !d->as.func_decl.module_name) {
        d->as.func_decl.module_name = target_module_name;
        d->as.func_decl.origin_file = d->origin_file;
      }
    }
    // Copy the declaration list head
    AstDecl* current = node->module->decls;
    // A module with no declarations (only directives / comments) contributes
    // nothing to the merged list; splicing its NULL head would leave `tail`
    // unset and crash on the next module.
    if (!current) continue;
    if (!head) {
      head = current;
    } else {
      tail->next = current;
    }

    // Find the new tail
    while (current->next) {
      current = current->next;
    }
    tail = current;
  }
  merged.decls = head;
  // Collect C header directives (`cheader "..."`) from every merged file so the
  // backend emits their #includes once. Flattened like imports; deduped by path
  // (general FFI, #497 — library-agnostic).
  {
    AstCHeader* hdr_head = NULL; AstCHeader* hdr_tail = NULL;
    for (ModuleNode* node = graph->head; node; node = node->next) {
      if (!node->module) continue;
      for (AstCHeader* h = node->module->c_headers; h; h = h->next) {
        bool dup = false;
        for (AstCHeader* e = hdr_head; e; e = e->next) if (str_eq(e->path, h->path)) { dup = true; break; }
        if (dup) continue;
        AstCHeader* copy = arena_alloc(graph->arena, sizeof(AstCHeader));
        copy->path = h->path; copy->next = NULL;
        if (!hdr_head) hdr_head = copy; else hdr_tail->next = copy;
        hdr_tail = copy;
      }
    }
    merged.c_headers = hdr_head;
  }
  return merged;
}

static uint64_t hash_bytes(const char* data, size_t length) {
  const uint64_t fnv_offset = 1469598103934665603ull;
  const uint64_t fnv_prime = 1099511628211ull;
  uint64_t hash = fnv_offset;
  for (size_t i = 0; i < length; ++i) {
    hash ^= (uint64_t)(uint8_t)data[i];
    hash *= fnv_prime;
  }
  return hash;
}

static void print_usage(const char* prog) {
  fprintf(stderr, "Usage: %s <command> <file>\n", prog);
  fprintf(stderr, "\nCommands:\n");
  fprintf(stderr, "  lex <file>      Tokenize Rae source file\n");
  fprintf(stderr, "  parse <file>    Parse Rae source file and dump AST\n");
  fprintf(stderr, "  format <files|dirs>\n");
  fprintf(stderr, "                  Canonically format Rae source, in place by default.\n");
  fprintf(stderr, "                  Options: --check (list unformatted, non-zero exit),\n");
  fprintf(stderr, "                  --stdout, --write/-w, --stdin, --json, --rules --json.\n");
  fprintf(stderr, "  run [opts] [file] [-- <args...>]\n");
  fprintf(stderr, "                  Build and run Rae source. Everything after the first\n");
  fprintf(stderr, "                  `--` is passed verbatim to the program (Sys.argCount /\n");
  fprintf(stderr, "                  Sys.argAt); `rae watch` forwards it on every restart.\n");
  fprintf(stderr, "                  With no file, infers\n");
  fprintf(stderr, "                  the entry from the current folder (Main.rae, or a\n");
  fprintf(stderr, "                  devtools.json 'entry') and defaults to --target compiled.\n");
  fprintf(stderr, "                  Options: --project <dir>, --watch, --check-format\n");
  fprintf(stderr, "                  (refuse to rewrite non-canonical sources; RAE_FORMAT=check|off),\n");
  fprintf(stderr, "                           --check-toolchain (strict: require a tagged Rae\n");
  fprintf(stderr, "                           matching the project's rae.raepack requirement;\n");
  fprintf(stderr, "                           RAE_TOOLCHAIN_CHECK=off skips the non-strict check),\n");
  fprintf(stderr, "                           --target compiled, or --target <name>: a target of the\n");
  fprintf(stderr, "                           project's pack, its sources the compiled set and its\n");
  fprintf(stderr, "                           entry the program when no file is given (with no\n");
  fprintf(stderr, "                           --target, the pack's defaultTarget),\n");
  fprintf(stderr, "                           --profile <dev|release> (or --debug/--release;\n");
  fprintf(stderr, "                           compiled target: dev=-O0 -g, release=-O2 -DNDEBUG),\n");
  fprintf(stderr, "                           --sanitize realtime (LLVM clang with RealtimeSanitizer, and\n"
                  "                           -Wfunction-effects on the program's C: brew install llvm)\n");
  fprintf(stderr, "                           --float4-scalar (lib/Float4 on its scalar\n");
  fprintf(stderr, "                           definitions instead of NEON/SSE2/wasm SIMD)\n");
  fprintf(stderr, "  pack <file>     Validate and summarize a .raepack file\n");
  fprintf(stderr, "                 (options: --json, --target <id>)\n");
  fprintf(stderr,
          "  build [opts]    Build Rae source (Compiled C, Live, Hybrid, or browser WASM)\n");
  fprintf(stderr,
          "                  Options: --entry <file>, --project <dir>, --out <file>\n");
  fprintf(stderr,
          "                           --target <compiled|wasm|hosted|name>, --profile <dev|release>\n"
          "                           (a name: a target of the project's pack, docs/raepack-targets-proposal.md)\n"
          "                           (hosted: a mainLoop program as a WASM module a host runs\n"
          "                           frame by frame, docs/hosted-target.md)\n"
          "                           --aot <arm64|x86_64> (a wasm module also compiled\n"
          "                           ahead of time by wamrc: <name>.<cpu>.aot next to it)\n"
          "                           --native (with --target hosted: the guest as a native\n"
          "                           shared library, .dylib or .so, not a WASM module)\n"
          "                           --ios (with --native: the library for an iOS device,\n"
          "                           arm64, with Xcode's iOS SDK; a host app bundles and signs it)\n");
  fprintf(stderr,
          "                  --target compiled: with --emit-c the C at --out, else the\n"
          "                  program at --out (default build/app), compiled as `run` does\n"
          "                  it and not run\n");
  fprintf(stderr,
          "                           --report-waits (print which functions may wait and\n"
          "                           would get a resumable twin; emits nothing;\n"
          "                           --report-waits-lib adds lib/'s counts)\n"
          "                           --report-realtime (print each function marked realtime\n"
          "                           or noAlloc, what it reaches, and the C it trusts; and\n"
          "                           each function off the main thread that reaches a\n"
          "                           mainThread call)\n");
  fprintf(stderr,
          "                           --target-os <os> --target-arch <arch> (type-check\n"
          "                           for another target, lib/Target.rae; emits nothing,\n"
          "                           except an Apple OS's C with --emit-c on macOS),\n"
          "                           --print-target (print Target's values; emits nothing),\n"
          "                           --check-targets (type-check for every real target)\n");
  fprintf(stderr,
          "  watch <file>    Compiled hot-reload supervisor. Builds and runs <file>,\n");
  fprintf(stderr,
          "                  rebuilds + restarts on source changes. The running app\n");
  fprintf(stderr,
          "                  can preserve state across reloads via lib/hot_reload.\n");
  fprintf(stderr,
          "  init            Scaffold src/, assets/, src/Main.rae, Makefile in the\n");
  fprintf(stderr,
          "                  current directory and download Roboto-Regular.ttf into\n");
  fprintf(stderr,
          "                  assets/. Idempotent — never overwrites existing files.\n");
  fprintf(stderr, "  toolchain <status|pin|update|path|deps|gc|list>\n");
  fprintf(stderr, "                  The Rae this project pins, and the store of them\n");
  fprintf(stderr, "                  `use <req>` checks out + rebuilds a matching tag)\n");
  fprintf(stderr, "  add <name> --path <dir> | --git <url> [--rev <rev>]\n");
  fprintf(stderr, "                  Add a dependency to the project's .raepack\n");
  fprintf(stderr, "  fetch           Resolve dependencies into .rae/deps, and write their hashes into the pack\n");
  fprintf(stderr, "  update [<name>] Move dependencies to their newest versions in the pack\n");
  fprintf(stderr, "  tree            Print the resolved dependency graph\n");
  fprintf(stderr, "  --version, -v   Print the compiler version (--json for tooling)\n");
}

static void dump_tokens(const TokenList* tokens) {
  for (size_t i = 0; i < tokens->count; ++i) {
    const Token* tok = &tokens->data[i];
    const char* name = token_kind_name(tok->kind);
    printf("%s \"", name);
    fwrite(tok->lexeme.data, 1, tok->lexeme.len, stdout);
    printf("\" at %zu:%zu\n", tok->line, tok->column);
  }
}

static void print_str(Str value) {
  if (value.len == 0 || !value.data) return;
  fwrite(value.data, 1, value.len, stdout);
}

static void print_json_string(Str value) {
  putchar('"');
  for (size_t i = 0; i < value.len; ++i) {
    unsigned char c = (unsigned char)value.data[i];
    switch (c) {
      case '"':
        fputs("\\\"", stdout);
        break;
      case '\\':
        fputs("\\\\", stdout);
        break;
      case '\n':
        fputs("\\n", stdout);
        break;
      case '\r':
        fputs("\\r", stdout);
        break;
      case '\t':
        fputs("\\t", stdout);
        break;
      default:
        if (c < 0x20) {
          printf("\\u%04x", c);
        } else {
          putchar(c);
        }
        break;
    }
  }
  putchar('"');
}

/* #930: build the full compiler version string ("0.1.0", "0.2.0-dev.14",
 * with "+dirty" appended on an uncommitted tree). RAE_* come from the
 * generated build/version_gen.h. */
static void build_compiler_version_string(char* out, size_t out_len) {
  const char* dirty_suffix = RAE_GIT_DIRTY ? "+dirty" : "";
  if (RAE_IS_RELEASE) {
    snprintf(out, out_len, "%s%s", RAE_VERSION_BASE, dirty_suffix);
  } else {
    snprintf(out, out_len, "%s-dev.%d%s", RAE_VERSION_BASE, RAE_COMMITS_SINCE_TAG,
             dirty_suffix);
  }
}

/* #930: `rae --version` / `-v`, plain and `--json`. RAE_* come from the
 * generated build/version_gen.h (VERSION file + git state at build time —
 * see tools/gen-version-header.sh and docs/versioning-and-toolchain.md §1). */
static void print_version(bool json) {
  char version[160];
  build_compiler_version_string(version, sizeof(version));
  if (json) {
    printf("{\n");
    printf("  \"version\": ");
    print_json_string(str_from_cstr(version));
    printf(",\n");
    printf("  \"tag\": ");
    print_json_string(str_from_cstr(RAE_GIT_TAG));
    printf(",\n");
    printf("  \"commit\": ");
    print_json_string(str_from_cstr(RAE_GIT_COMMIT));
    printf(",\n");
    printf("  \"date\": ");
    print_json_string(str_from_cstr(RAE_GIT_DATE));
    printf(",\n");
    printf("  \"dirty\": %s\n", RAE_GIT_DIRTY ? "true" : "false");
    printf("}\n");
  } else {
    printf("rae %s (%s %s)\n", version, RAE_GIT_COMMIT, RAE_GIT_DATE);
  }
}

static void dump_raepack(const RaePack* pack) {
  if (!pack) return;
  printf("Pack ");
  print_str(pack->name);
  printf("\n");
  printf("Format: ");
  print_str(pack->format);
  printf("\n");
  printf("Version: %lld\n", (long long)pack->version);
  printf("Default target: ");
  print_str(pack->default_target);
  printf("\n");
  printf("Targets:\n");
  for (const RaePackTarget* target = pack->targets; target; target = target->next) {
    printf("- ");
    print_str(target->id);
    printf(" (");
    print_str(target->label);
    printf(")\n");
    printf("  entry: ");
    print_str(target->entry);
    printf("\n");
    printf("  sources:\n");
    for (const RaePackSource* source = target->sources; source; source = source->next) {
      printf("    - ");
      print_str(source->path);
      printf(" [%s]\n", raepack_emit_name(source->emit));
    }
  }
}

static void dump_raepack_json(const RaePack* pack, const RaePackTarget* selected_target) {
  if (!pack) return;
  printf("{\n");
  printf("  \"name\": ");
  print_json_string(pack->name);
  printf(",\n");
  printf("  \"format\": ");
  print_json_string(pack->format);
  printf(",\n");
  printf("  \"version\": %lld,\n", (long long)pack->version);
  printf("  \"defaultTarget\": ");
  print_json_string(pack->default_target);
  printf(",\n");
  printf("  \"targets\": [\n");
  for (const RaePackTarget* target = pack->targets; target; target = target->next) {
    printf("    {\n");
    printf("      \"id\": ");
    print_json_string(target->id);
    printf(",\n");
    printf("      \"label\": ");
    print_json_string(target->label);
    printf(",\n");
    printf("      \"entry\": ");
    print_json_string(target->entry);
    printf(",\n");
    printf("      \"sources\": [\n");
    for (const RaePackSource* source = target->sources; source; source = source->next) {
      printf("        {\"path\": ");
      print_json_string(source->path);
      printf(", \"emit\": ");
      print_json_string(str_from_cstr(raepack_emit_name(source->emit)));
      printf("}%s\n", source->next ? "," : "");
    }
    printf("      ]\n");
    printf("    }%s\n", target->next ? "," : "");
  }
  printf("  ]");
  if (selected_target) {
    printf(",\n  \"selectedTarget\": ");
    print_json_string(selected_target->id);
  }
  printf("\n}\n");
}

static int run_raepack_file(const PackOptions* opts) {
  if (!opts || !opts->file_path) return 1;
  RaePack pack;
  if (!raepack_parse_file(opts->file_path, &pack, true)) {
    return 1;
  }
  const RaePackTarget* selected = NULL;
  if (opts->target_id && opts->target_id[0] != '\0') {
    selected = raepack_find_target(&pack, str_from_cstr(opts->target_id));
    if (!selected) {
      fprintf(stderr, "error: target '%s' not found in '%s'\n",
              opts->target_id,
              opts->file_path);
      raepack_free(&pack);
      return 1;
    }
  }
  if (opts->json) {
    dump_raepack_json(&pack, selected);
  } else {
    dump_raepack(&pack);
  }
  raepack_free(&pack);
  return 0;
}

static bool build_c_backend_output(const char* entry_file,
                                   const char* project_root,
                                   const char* out_file,
                                   bool no_implicit,
                                   bool* out_uses_sdl3,
                                   bool* out_uses_webgpu,
                                   WatchSources* out_sources,
                                   ProgressPhase progress_last) {
  diag_reset();
  build_timing_reset();
  long long emit_started_ms = rae_now_ms();
  /* The terminal progress display (progress.h) runs from here through
   * `progress_last`; the caller that ends the pipeline ends it
   * (gcc_link_c_to_binary, or the --emit-c build that stops after emission).
   * Every failure exit below ends it first so no error is printed over the
   * bar. Its last-build record lives in the app's own `.rae/apps/<app>/`
   * directory, the one `rae run` and `rae watch` already give each app. */
  {
    char cwd_abs[PATH_MAX];
    if (!getcwd(cwd_abs, sizeof(cwd_abs))) snprintf(cwd_abs, sizeof(cwd_abs), ".");
    char channel_id[128];
    watch_channel_id(project_root, entry_file, channel_id, sizeof(channel_id));
    char record_dir[PATH_MAX];
    snprintf(record_dir, sizeof(record_dir), "%s/.rae/apps/%s", cwd_abs, channel_id);
    /* The channel is named after the project root, which is the cwd for a
     * plain `rae run <file>` — so the file name also carries a hash of the
     * entry path, or every example run from the repo root would share one
     * estimate. */
    char abs_entry[PATH_MAX];
    const char* hashed = realpath(entry_file, abs_entry) ? abs_entry : entry_file;
    unsigned long long entry_hash = 1469598103934665603ull;
    for (const unsigned char* c = (const unsigned char*)hashed; *c; c++) {
      entry_hash = (entry_hash ^ *c) * 1099511628211ull;
    }
    char record_path[PATH_MAX];
    snprintf(record_path, sizeof(record_path), "%s/build-progress-%08llx", record_dir,
             entry_hash & 0xffffffffull);
    progress_begin(ensure_directory_p(record_dir) ? record_path : NULL, progress_last);
  }
  Arena* arena = arena_create(RAE_C_BACKEND_ARENA_CAPACITY);
  if (!arena) {
    diag_fatal("could not allocate arena");
  }
  ModuleGraph graph;
  if (!module_graph_init(&graph, arena, project_root)) {
    arena_destroy(arena);
    progress_end(false);
    return false;
  }
  if (!module_graph_build(&graph, entry_file, NULL, no_implicit)) {
    module_graph_free(&graph);
    arena_destroy(arena);
    progress_end(false);
    return false;
  }
  WatchSources collected_sources;
  watch_sources_init(&collected_sources);
  if (out_sources) {
    if (!module_graph_collect_watch_sources(&graph, &collected_sources)) {
      watch_sources_clear(&collected_sources);
      module_graph_free(&graph);
      arena_destroy(arena);
      progress_end(false);
      return false;
    }
  }
  
  AstModule merged = merge_module_graph(&graph);
  

  bool uses_sdl3 = false;
  for (ModuleNode* node = graph.head; node; node = node->next) {
      // sdl3 and filesystem both define functions in the RAE_HAS_SDL3 runtime
      // block, so either one requires linking libSDL3. A file of a module
      // folder (lib/Gpu2d/Window.rae) is tested by its module's name.
      if (node->logical_name && (strcmp(node->logical_name, "Gpu2d") == 0 || strcmp(node->logical_name, "Gpu3d") == 0
                                 || strcmp(node->logical_name, "Device") == 0 || strcmp(node->logical_name, "Display") == 0)) {
          uses_sdl3 = true;
          break;
      }
      if (node->module_path && (strcmp(node->module_path, "Sdl3") == 0 || strstr(node->module_path, "/Sdl3.rae") || strstr(node->module_path, "\\Sdl3.rae")
                                || strcmp(node->module_path, "Filesystem") == 0 || strstr(node->module_path, "/Filesystem.rae") || strstr(node->module_path, "\\Filesystem.rae")
                                // Gpu2d owns an SDL3 window (its surface wraps the SDL Metal layer)
                                || strcmp(node->module_path, "Gpu2d") == 0
                                // Gpu3d renders through the same SDL3 window/surface
                                || strcmp(node->module_path, "Gpu3d") == 0
                                // Device / Display ask SDL3 for input devices and display scale
                                || strcmp(node->module_path, "Device") == 0
                                || strcmp(node->module_path, "Display") == 0)) {
          uses_sdl3 = true;
          break;
      }
  }
  if (out_uses_sdl3) *out_uses_sdl3 = uses_sdl3;

  bool uses_webgpu = false;
  for (ModuleNode* node = graph.head; node; node = node->next) {
      if (node->logical_name && (strcmp(node->logical_name, "Gpu2d") == 0 || strcmp(node->logical_name, "Gpu3d") == 0)) {
          uses_webgpu = true;
          break;
      }
      // lib/webgpu.rae (raytracer-specific) OR lib/gpu.rae (generic compute) —
      // both need wgpu-native linked. strstr("gpu.rae") matches both filenames.
      // The generated low-level bindings live under lib/webgpu/ (module paths
      // "webgpu/webgpu", "webgpu/webgpu_types", …), so a plain substring match
      // on "webgpu" catches every generated binding module (#501).
      if (node->module_path && (strstr(node->module_path, "webgpu") || strstr(node->module_path, "Webgpu") ||
                                strcmp(node->module_path, "Gpu") == 0 ||
                                // Gpu2d — presents through wgpu-native (its own render surface)
                                strcmp(node->module_path, "Gpu2d") == 0 ||
                                // Gpu3d — the 3D renderer (MSAA/depth/PBR) on wgpu-native
                                strcmp(node->module_path, "Gpu3d") == 0)) {
          uses_webgpu = true;
          break;
      }
  }
  // General fallback: any module that declares a `cheader` for a wgpu-native
  // header pulls in wgpu-native, even without going through a lib/webgpu module
  // (e.g. a program that binds the C ABI directly). Keeps the detection
  // library-driven rather than hard-coding module names.
  if (!uses_webgpu) {
      for (AstCHeader* hdr = merged.c_headers; hdr; hdr = hdr->next) {
          if (!hdr->path.data) continue;
          char* hpath = str_to_cstr(hdr->path);
          bool is_wgpu = strstr(hpath, "wgpu") != NULL || strstr(hpath, "webgpu") != NULL;
          free(hpath);
          if (is_wgpu) { uses_webgpu = true; break; }
      }
  }
  if (out_uses_webgpu) *out_uses_webgpu = uses_webgpu;

  /* A build whose inputs are as in a build before takes that build's C (emit_cache.c): the
   * module graph above says which files those are */
  bool cacheable = !g_report_realtime && !g_report_waits && !g_print_target && !g_target_check_only;
  if (cacheable) {
    size_t file_count = 0;
    for (ModuleNode* node = graph.head; node; node = node->next) file_count++;
    const char** files = malloc((file_count + 1) * sizeof(char*));
    size_t at = 0;
    for (ModuleNode* node = graph.head; node; node = node->next) files[at++] = node->file_path;
    emit_cache_begin(files, file_count, g_main_argc, g_main_argv);
    free(files);
    EmitCacheShaderParts cached_parts;
    if (ensure_parent_directory(out_file) && emit_cache_fetch(out_file, &cached_parts)) {
      bool ok = true;
      for (size_t i = 0; i < g_last_shader_part_count; i++) free(g_last_shader_parts[i]);
      free(g_last_shader_parts);
      g_last_shader_parts = cached_parts.paths;
      g_last_shader_part_count = cached_parts.count;
      cached_parts.paths = NULL;
      cached_parts.count = 0;
      for (size_t i = 0; ok && out_sources && i < g_last_shader_part_count; i++)
        ok = watch_sources_add_file(&collected_sources, g_last_shader_parts[i]);
      char out_dir[PATH_MAX];
      snprintf(out_dir, sizeof out_dir, "%s", out_file);
      char* last_slash = strrchr(out_dir, '/');
      if (last_slash) *last_slash = '\0';
      else snprintf(out_dir, sizeof out_dir, ".");
      ok = ok && copy_runtime_assets(out_dir);
      module_graph_free(&graph);
      arena_destroy(arena);
      if (ok && out_sources) watch_sources_move(out_sources, &collected_sources);
      watch_sources_clear(&collected_sources);
      g_build_emit_ms = rae_now_ms() - emit_started_ms;
      if (getenv("RAE_BUILD_TIME")) fprintf(stderr, "@@RAE_EMIT_CACHE@@ hit\n");
      if (!ok) progress_end(false);
      return ok;
    }
  }

  CompilerContext ctx;
  compiler_init(&ctx, arena);
  ctx.line_directives = line_directives_wanted();
  /* `shader(files: [...])` resolves its parts against the project root and
   * the toolchain stdlib (shader_compose.h). */
  ctx.project_root = graph.root_path;
  ctx.stdlib_dir = compiler_stdlib_dir();
  
  /* Compile-time `when` (docs/platform-conditional-code.md): only the
   * selected branches go on to sema and the backend */
  if (!when_resolve_module(arena, &merged)) {
      module_graph_free(&graph);
      arena_destroy(arena);
      progress_end(false);
      return false;
  }
  progress_phase(PROGRESS_SEMA);
  if (!sema_analyze_module(&ctx, &merged)) {
      module_graph_free(&graph);
      arena_destroy(arena);
      progress_end(false);
      return false;
  }
  if (g_report_realtime) {
    /* As for --report-waits: the discovery pass finds the specializations
     * (and runs the check, so its errors print too) */
    bool emitted = c_backend_emit_module(&ctx, &merged, "/dev/null");
    bool reported = realtime_report(&ctx, &merged, entry_file, stdout) && emitted;
    module_graph_free(&graph);
    arena_destroy(arena);
    progress_end(reported);
    return reported;
  }
  if (g_report_waits) {
    /* The backend's discovery pass instantiates the generics; its output is
     * thrown away, the report reads the specializations it found */
    bool reported = c_backend_emit_module(&ctx, &merged, "/dev/null") &&
                    may_wait_report(&ctx, &merged, entry_file, g_report_waits_lib, stdout);
    module_graph_free(&graph);
    arena_destroy(arena);
    progress_end(reported);
    return reported;
  }
  if (g_print_target || g_target_check_only) {
    /* A check-only build for another target, or --print-target: sema has
     * run (every error is reported above); nothing is emitted */
    const char* os = g_target_os ? g_target_os : host_target_os();
    const char* arch = g_target_arch ? g_target_arch : host_target_arch();
    /* The browser's checks that need the whole program (a sleep a mainLoop
     * body can reach, docs/web-frame-loop.md §7) run in the backend: its
     * discovery and the wait graph, the output thrown away */
    if (g_target_check_only && strcmp(os, "web") == 0 && !c_backend_emit_module(&ctx, &merged, "/dev/null")) {
      module_graph_free(&graph);
      arena_destroy(arena);
      progress_end(false);
      return false;
    }
    if (g_print_target) {
      printf("target %s/%s\n", os, arch);
      for (const AstDecl* d = merged.decls; d; d = d->next) {
        if (d->kind != AST_DECL_GLOBAL_LET || !d->as.let_decl.is_const || !d->module_name ||
            strcmp(d->module_name, "Target") != 0 || !d->as.let_decl.value) continue;
        const AstExpr* value = d->as.let_decl.value;
        printf("  Target.%.*s = ", (int)d->as.let_decl.name.len, d->as.let_decl.name.data);
        if (value->kind == AST_EXPR_BOOL) printf("%s\n", value->as.boolean ? "true" : "false");
        else if (value->kind == AST_EXPR_MEMBER) printf("%.*s\n", (int)value->as.member.member.len, value->as.member.member.data);
        else printf("?\n");
      }
    }
    if (g_target_check_only && !g_quiet_check)
      printf("checked for %s/%s: no errors (a check-only build emits nothing)\n", os, arch);
    module_graph_free(&graph);
    arena_destroy(arena);
    progress_end(true);
    return true;
  }
  /* Every WGSL part a shader was composed of is a build input: `rae watch`
   * rebuilds when one changes, exactly as for a `.rae` file. */
  record_shader_parts(&ctx);
  if (out_sources) {
    for (size_t i = 0; i < ctx.shader_part_count; i++) {
      if (!watch_sources_add_file(&collected_sources, ctx.shader_parts[i])) {
        watch_sources_clear(&collected_sources);
        module_graph_free(&graph);
        arena_destroy(arena);
        progress_end(false);
        return false;
      }
    }
  }

  int errs_before_emit = diag_error_count();
  progress_phase(PROGRESS_EMIT);
  /* `--out a/b/out.c`: the folders are made, as for every other output */
  bool ok = ensure_parent_directory(out_file) && c_backend_emit_module(&ctx, &merged, out_file);
  /* The backend reports semantic errors it can only see with full type
   * information (a reference returned to a temporary, for one). Emission
   * still writes a file, so without this the pipeline would hand invalid
   * C to the C compiler and bury the Rae diagnostic under its noise. */
  if (diag_error_count() > errs_before_emit) ok = false;
  if (ok && cacheable)
    emit_cache_store(out_file, (const char* const*)ctx.shader_parts, ctx.shader_part_count, diag_warning_count() > 0);
  if (ok) {
    char out_dir[PATH_MAX];
    strncpy(out_dir, out_file, sizeof(out_dir) - 1);
    out_dir[sizeof(out_dir) - 1] = '\0';
    char* last_slash = strrchr(out_dir, '/');
    if (last_slash) {
      *last_slash = '\0';
      ok = copy_runtime_assets(out_dir);
    } else {
      ok = copy_runtime_assets(".");
    }
  }
  module_graph_free(&graph);
  arena_destroy(arena);
  if (ok && out_sources) {
    watch_sources_move(out_sources, &collected_sources);
  }
  watch_sources_clear(&collected_sources);
  g_build_emit_ms = rae_now_ms() - emit_started_ms;
  if (!ok) progress_end(false);
  return ok;
}

// Invoke GCC to link a Rae-generated `.c` (produced by build_c_backend_output)
// into a runnable binary. Picks up companion `.c` files next to the entry
// `.rae` (excluding the runtime + previous compiled outputs). Legacy Raylib
// is linked only when dependency discovery found an explicit Raylib import.
//
// Shared by `rae run --target compiled` and `rae watch`. Returns true on
// success; on failure, prints to stderr and returns false. The caller owns
// the .c file (we don't unlink it here).
/* Defined with the watch supervisor below; used by the plain `run` path to give
 * each app its own directory (hot-reload channel + window geometry). */
#define RAE_HOT_RELOAD_DIR_ENV "RAE_HOT_RELOAD_DIR"
/* Whether the generated C at `c_path` #includes `header` (the `cheader`
 * directives come first, so the start of the file is enough). */
static bool c_output_includes(const char* c_path, const char* header) {
  FILE* f = fopen(c_path, "r");
  if (!f) return false;
  char needle[256];
  snprintf(needle, sizeof(needle), "#include \"%s\"", header);
  char line[1024];
  bool found = false;
  for (int i = 0; i < 4000 && fgets(line, sizeof(line), f); i++) {
    if (strstr(line, needle)) { found = true; break; }
  }
  fclose(f);
  return found;
}

/* Upstream Box3D's C library (the C-library physics track, lib/box3d,
 * docs/physics-two-implementations.md §4): a program whose C includes its
 * header links the static library tools/box3d/build.sh installed at
 * $RAE_BOX3D (default ~/.cache/rae/box3d/install) - lib/libbox3d.a (SIMD), or
 * lib/scalar/libbox3d.a with RAE_BOX3D_SCALAR=1 (the oracle's build). Fills
 * `flags` (empty when the program does not use it); false when it does but the
 * library is missing. */
static bool box3d_link_flags(const char* c_path, char* flags, size_t cap) {
  flags[0] = '\0';
  if (!c_output_includes(c_path, "box3d/box3d.h")) return true;
  const char* root = getenv("RAE_BOX3D");
  char rootbuf[PATH_MAX];
  if (!root || !*root) {
    const char* home = getenv("HOME"); if (!home) home = ".";
    snprintf(rootbuf, sizeof(rootbuf), "%s/.cache/rae/box3d/install", home);
    root = rootbuf;
  }
  const char* scalar = getenv("RAE_BOX3D_SCALAR");
  bool use_scalar = scalar && strcmp(scalar, "1") == 0;
  char lib[PATH_MAX + 32];
  snprintf(lib, sizeof(lib), "%s/lib/%slibbox3d.a", root, use_scalar ? "scalar/" : "");
  struct stat st;
  if (stat(lib, &st) != 0) {
    fprintf(stderr, "error: this program imports box3d, but %s is missing; run tools/box3d/build.sh (or ./rae toolchain deps box3d, or set RAE_BOX3D)\n", lib);
    return false;
  }
  snprintf(flags, cap, "-I%s/include %s", root, lib);
  return true;
}

/* What Sys.packageAssetPath needs in a program `rae` runs: each package's folder, and which of
 * its folders it declares, so a file it did not declare fails here as it would on a phone. */
static void package_assets_export(void) {
  for (int i = 0; i < rae_deps_count(); ++i) {
    const char* assets = rae_deps_assets(i);
    if (!assets[0]) continue;
    char name[192];
    char value[sizeof(name) + 1024];
    snprintf(name, sizeof(name), "RAE_PACKAGE_%s", rae_deps_name(i));
    setenv(name, rae_deps_dir(i), 1);
    snprintf(name, sizeof(name), "RAE_PACKAGE_ASSETS_%s", rae_deps_name(i));
    snprintf(value, sizeof(value), " %s ", assets);
    setenv(name, value, 1);
  }
}

/* The packages with C (rae_package_native.h) this program uses: those whose header its C
 * includes. Adds their include flag and library, the browser's library when `browser`, to
 * `flags`; a build that needs one and has none builds it. False when one could not be had. */
static bool package_native_flags(const char* c_path, bool browser, bool shared_memory, char* flags, size_t cap) {
  size_t at = 0;
  flags[0] = '\0';
  for (int i = 0; i < rae_deps_count(); ++i) {
    RaeDepNative native;
    if (!rae_deps_native_at(i, &native) || !c_output_includes(c_path, native.header)) continue;
    char install[3 * PATH_MAX];
    if (!rae_package_native_install(i, install, sizeof(install))) return false;
    const char* relative = browser ? (shared_memory ? native.link_browser_shared : native.link_browser)
                                   : native.link;
    char library[4 * PATH_MAX];
    snprintf(library, sizeof(library), "%s/%s", install, relative);
    struct stat st;
    if (!relative[0] || stat(library, &st) != 0) {
      fprintf(stderr, "error: package %s has no %s library (%s); its build may need a tool it did not find\n",
              native.name, browser ? (shared_memory ? "shared-memory browser" : "browser") : "native", library);
      return false;
    }
#if defined(__linux__)
    const char* system_flags = native.link_linux;
#else
    const char* system_flags = "";
#endif
    at += (size_t)snprintf(flags + at, cap - at, " -I%s/%s %s %s", install, native.include, library, system_flags);
    if (at >= cap) {
      fprintf(stderr, "error: the flags of this program's packages are too long\n");
      return false;
    }
  }
  return true;
}

/* Two files with the same bytes (false when either cannot be read) */
static bool wamr_files_same(const char* a, const char* b) {
  FILE* fa = fopen(a, "rb");
  if (!fa) return false;
  FILE* fb = fopen(b, "rb");
  if (!fb) { fclose(fa); return false; }
  bool same = true;
  for (;;) {
    int ca = fgetc(fa), cb = fgetc(fb);
    if (ca != cb) { same = false; break; }
    if (ca == EOF) break;
  }
  fclose(fa);
  fclose(fb);
  return same;
}

/* The WAMR install at `root` was built from this checkout's glue: tools/wamr/build.sh keeps a copy
 * of the files it built from in <root>/builtFrom (tools/wamr/check-install.sh, the gates' form of
 * this check). A library built from older glue links and runs, but answers as the old glue did
 * (0.4.271's `..` inside a granted folder came back refused), so it is never linked. Without the
 * checkout's tools/wamr (a compiler moved away from its source) there is nothing to compare. */
static bool wamr_install_current(const char* root) {
  static const char* const files[] = {
    "tools/wamr/rae_wasm_glue.c", "tools/wamr/CMakeLists.txt", "tools/wamr/pin",
    "tools/wamr/signal-handler-once.patch", "compiler/runtime/runtime_wasm_embed.h"};
  char glue[PATH_MAX];
  snprintf(glue, sizeof glue, "%s/../../tools/wamr/rae_wasm_glue.c", RAE_RUNTIME_SOURCE_DIR);
  struct stat st;
  if (stat(glue, &st) != 0) return true;
  for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
    char source[PATH_MAX], built[PATH_MAX];
    snprintf(source, sizeof source, "%s/../../%s", RAE_RUNTIME_SOURCE_DIR, files[i]);
    const char* name = strrchr(files[i], '/') + 1;
    snprintf(built, sizeof built, "%s/builtFrom/%s", root, name);
    if (!wamr_files_same(source, built)) {
      const char* home = getenv("HOME"); if (!home) home = ".";
      char fallback[PATH_MAX];
      snprintf(fallback, sizeof fallback, "%s/.cache/rae/wamr/install", home);
      if (strcmp(root, fallback) == 0) {
        fprintf(stderr, "error: WAMR's glue changed: run tools/wamr/build.sh (the library at %s was built from another %s)\n", root, name);
      } else {
        fprintf(stderr, "error: WAMR's glue changed: run RAE_WAMR=%s tools/wamr/build.sh (the library there was built from another %s)\n", root, name);
      }
      return false;
    }
  }
  return true;
}

/* WAMR (lib/wasm, docs/wasm-embedding.md): a program whose C includes the
 * glue header links the fast interpreter tools/wamr/build.sh installed at
 * $RAE_WAMR (default ~/.cache/rae/wamr/install), when it was built from this checkout's glue. */
static bool wamr_link_flags(const char* c_path, char* flags, size_t cap) {
  flags[0] = '\0';
  if (!c_output_includes(c_path, "runtime_wasm_embed.h")) return true;
  const char* configured = getenv("RAE_WAMR");
  char root[PATH_MAX];
  if (configured && *configured) {
    snprintf(root, sizeof root, "%s", configured);
  } else {
    const char* home = getenv("HOME"); if (!home) home = ".";
    snprintf(root, sizeof root, "%s/.cache/rae/wamr/install", home);
  }
  char lib[PATH_MAX + 32];
  snprintf(lib, sizeof lib, "%s/lib/librae_wamr.a", root);
  struct stat st;
  if (stat(lib, &st) != 0) {
    fprintf(stderr, "error: this program imports wasm, but %s is missing; run tools/wamr/build.sh (or ./rae toolchain deps wamr, or set RAE_WAMR)\n", lib);
    return false;
  }
  if (!wamr_install_current(root)) return false;
#if defined(__linux__)
  snprintf(flags, cap, "%s -lpthread -lm -ldl", lib);
#else
  snprintf(flags, cap, "%s", lib);
#endif
  return true;
}

static bool gcc_link_c_to_binary(const char* entry_rae_file,
                                 const char* c_path,
                                 const char* out_bin,
                                 bool uses_sdl3,
                                 bool uses_webgpu,
                                 int profile) {
  char runtime_dir[PATH_MAX];
  snprintf(runtime_dir, sizeof(runtime_dir), "%s", RAE_RUNTIME_SOURCE_DIR);

  // What every program links: Apple's frameworks, or the C library's parts that
  // are libraries of their own (last on the line, after what uses them).
#if defined(__APPLE__)
  const char* system_flags = "-I/opt/homebrew/include -L/opt/homebrew/lib -framework Foundation -framework ImageIO -framework CoreGraphics";
  const char* system_libraries = "";
  const char* wgpu_system_flags =
      "-framework Metal -framework QuartzCore -framework CoreFoundation -framework Foundation -framework ImageIO -framework CoreGraphics";
#elif defined(_WIN32)
  /* (Winsock and avrt, a real-time thread's priority; and every thread's stack: 64 MB of address space, what a pool worker needs, runtime_threads.c; only its used pages take memory) */
  const char* system_flags = "-Wl,--stack,67108864";
  const char* system_libraries = " -lm -lpthread -lws2_32 -lavrt";
  const char* wgpu_system_flags = "";
#else
  const char* system_flags = "";
  const char* system_libraries = " -lm -lpthread -ldl";
  const char* wgpu_system_flags = "";
#endif
  // SDL3 (lib/sdl3.rae): define the runtime block + link libSDL3 only when the
  // program imports it (brew-installed at /opt/homebrew, not toolchain-bundled).
  const char* sdl3_flags = uses_sdl3 ? "-DRAE_HAS_SDL3 -lSDL3" : "";
  // Native WebGPU (lib/webgpu.rae): link wgpu-native + the macOS frameworks it
  // needs, only when imported. Vendored at $WGPU_NATIVE (default ~/.local/
  // wgpu-native); dylib + rpath so the binary finds it at run time.
  char wgpu_flags[PATH_MAX * 2] = {0};
  if (uses_webgpu) {
    const char* wg = getenv("WGPU_NATIVE");
    char wgbuf[PATH_MAX];
    if (!wg || !*wg) {
      const char* home = getenv("HOME"); if (!home) home = ".";
      snprintf(wgbuf, sizeof(wgbuf), "%s/.local/wgpu-native", home);
      wg = wgbuf;
    }
#ifdef _WIN32
    struct stat wgpu_folder;
    if (stat(wg, &wgpu_folder) != 0) {
      /* none there: MSYS2's package (mingw-w64-clang-x86_64-wgpu-native), which clang finds itself */
      snprintf(wgpu_flags, sizeof(wgpu_flags), "-DRAE_HAS_WEBGPU -lwgpu_native %s", wgpu_system_flags);
    } else {
      /* No rpath on Windows: the program finds wgpu_native.dll beside itself or on PATH, so the one
       * `rae run` starts gets the folder on its PATH */
      snprintf(wgpu_flags, sizeof(wgpu_flags), "-DRAE_HAS_WEBGPU -I%s/include -L%s/lib -lwgpu_native %s",
               wg, wg, wgpu_system_flags);
      const char* old_path = getenv("PATH");
      static char new_path[32768];
      if (snprintf(new_path, sizeof new_path, "%s/lib;%s", wg, old_path ? old_path : "") < (int)sizeof new_path)
        setenv("PATH", new_path, 1);
    }
#else
    snprintf(wgpu_flags, sizeof(wgpu_flags),
             "-DRAE_HAS_WEBGPU -I%s/include -L%s/lib -lwgpu_native -Wl,-rpath,%s/lib %s",
             wg, wg, wg, wgpu_system_flags);
#endif
  }
  // release: optimize and strip asserts; dev/debug: no opt + symbols so
  // a profiler/debugger reads the generated C and runtime cleanly.
  // -ffp-contract=off: never fuse a * b + c into an FMA, so a float result
  // is the same on every machine (rae_runtime.h has the matching pragma).
  // release also raises clang's inline threshold from 225 to 400: at 225 the
  // small helpers a Rae program is made of (struct-valued math like the
  // physics solver's applyWideImpulse / multiplySym3Wide) stay out of line
  // and pass their structs through memory. Measured (docs/float4-design.md
  // §6.3): the scalar contact solver 1.14x -> 1.00x of C, the Float4 one
  // 1.40x -> 1.16x of C NEON; the 77 examples compile 20% slower with 22%
  // more code. 400 is where the gain stops (500/1000/3000 add cost only).
  // `-mllvm` is clang's; the C compiler below is the one that built `rae`.
#ifdef __clang__
#define RAE_RELEASE_INLINE_FLAGS " -mllvm -inline-threshold=400"
#else
#define RAE_RELEASE_INLINE_FLAGS ""
#endif
  const char* opt_flags = (profile == BUILD_PROFILE_DEV)
                              ? "-O0 -g -ffp-contract=off"
                              : "-O2 -DNDEBUG -ffp-contract=off" RAE_RELEASE_INLINE_FLAGS;

  char extra_c_files[PATH_MAX * 4] = {0};
  {
    char src_dir[PATH_MAX];
    snprintf(src_dir, sizeof(src_dir), "%s", entry_rae_file);
    char* last_sep = strrchr(src_dir, '/');
    if (last_sep) *last_sep = '\0'; else snprintf(src_dir, sizeof(src_dir), ".");
    DIR* d = opendir(src_dir);
    if (d) {
      struct dirent* ent;
      size_t pos = 0;
      while ((ent = readdir(d)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        if (nlen > 2 && strcmp(ent->d_name + nlen - 2, ".c") == 0 &&
            strcmp(ent->d_name, "rae_runtime.c") != 0 && strcmp(ent->d_name, "monocypher.c") != 0 &&
            strcmp(ent->d_name, "lodepng.c") != 0 &&  /* #included by rae_runtime.c — never a standalone TU */
            strncmp(ent->d_name, "rae_compiled_", 13) != 0 && strcmp(ent->d_name, "out.c") != 0) {
          pos += snprintf(extra_c_files + pos, sizeof(extra_c_files) - pos, " %s/%s", src_dir, ent->d_name);
        }
      }
      closedir(d);
    }
  }

  // RAE_EXTRA_CFLAGS: appended to the C compile, for measuring a flag across
  // every program before it becomes a default (docs/float4-design.md §6.3).
  const char* extra_cflags = getenv("RAE_EXTRA_CFLAGS");
  if (!extra_cflags) extra_cflags = "";
  char box3d_flags[PATH_MAX * 2 + 64];
  if (!box3d_link_flags(c_path, box3d_flags, sizeof(box3d_flags))) return false;
  char package_flags[PATH_MAX * 8];
  if (!package_native_flags(c_path, false, false, package_flags, sizeof(package_flags))) return false;
  char wamr_flags[PATH_MAX * 2 + 64];
  if (!wamr_link_flags(c_path, wamr_flags, sizeof(wamr_flags))) return false;
  /* lib/net/NetworkConnection: Apple's Network.framework, linked only for a
   * program whose C includes its shim (runtime_network_apple.h) */
#if defined(__APPLE__)
  /* lib/Keychain: Security.framework, for a program whose C includes its
   * shim (runtime_keychain_apple.h) */
  const char* network_only_flags = c_output_includes(c_path, "runtime_network_apple.h")
      ? " -framework Network -framework Security"
      : (c_output_includes(c_path, "runtime_keychain_apple.h") ? " -framework Security" : "");
  /* lib/Location: CoreLocation.framework, for a program whose C includes its
   * shim (runtime_location_apple.h) */
  /* lib/Battery: IOKit.framework (the power sources), for a program whose C
   * includes its shim (runtime_battery_apple.h) */
  /* lib/Camera: AVFoundation (the capture session, its preview layer) and QuartzCore, for a
   * program whose C includes its shim (runtime_camera_apple.h) */
  /* lib/Speech: Speech.framework and AVFoundation (the audio engine's microphone), for a program
   * whose C includes its shim (runtime_speech_apple.h) */
  char network_flags[360];
  snprintf(network_flags, sizeof network_flags, "%s%s%s%s%s", network_only_flags,
           c_output_includes(c_path, "runtime_location_apple.h") ? " -framework CoreLocation" : "",
           c_output_includes(c_path, "runtime_battery_apple.h") ? " -framework IOKit" : "",
           c_output_includes(c_path, "runtime_camera_apple.h") ? " -framework AVFoundation -framework CoreMedia -framework QuartzCore" : "",
           c_output_includes(c_path, "runtime_speech_apple.h") ? " -framework Speech -framework AVFoundation" : "");
#else
  const char* network_flags = "";
#endif
  // Rae builds from source for the machine it runs on, so an x86-64 CPU with
  // AVX2 compiles with it: lib/Float8 is then one 256-bit register
  // (runtime_float8.h, docs/float4-design.md §10). The choice is the
  // compiler's, at build time; there is no runtime dispatch. RAE_X86_AVX2=0
  // builds without it (to compare). Floats are unchanged: -ffp-contract=off
  // still keeps a * b + c unfused.
  const char* cpu_flags = "";
#if defined(__x86_64__) || defined(_M_X64)
  const char* avx2_setting = getenv("RAE_X86_AVX2");
  if (__builtin_cpu_supports("avx2") && !(avx2_setting && strcmp(avx2_setting, "0") == 0)) cpu_flags = " -mavx2";
#endif
  long long cc_started_ms = rae_now_ms();
  progress_phase(PROGRESS_CC);
  // The C runtime is compiled once per set of flags and runtime content and
  // linked from a cache (runtime_cache.c): it was most of every program's C
  // compile. Its command carries every flag that reaches it.
  /* `--sanitize realtime`: LLVM's clang, RealtimeSanitizer, and the program's
   * own C checked with -Wfunction-effects instead of -w */
#ifdef _WIN32
  const char* c_compiler = "clang";
#else
  const char* c_compiler = "gcc";
#endif
  const char* program_warnings = "-w";
  const char* runtime_sanitize = "";
  if (g_sanitize_realtime) {
    c_compiler = rtsan_compiler();
    if (!c_compiler) {
      progress_end(false);
      fprintf(stderr, "error: --sanitize realtime needs LLVM's clang (Apple's has no -fsanitize=realtime): "
                      "brew install llvm, or set RAE_RTSAN_CC\n");
      return false;
    }
    /* (-g: a report names the Rae lines, which the program's `#line`s give, c_lines.c) */
    program_warnings = "-Wno-everything -Wfunction-effects -Werror=function-effects -fsanitize=realtime -g";
    runtime_sanitize = " -fsanitize=realtime -g";
  }
  char runtime_command[PATH_MAX * 4];
  snprintf(runtime_command, sizeof(runtime_command), "%s -std=c11 %s%s%s %s -w%s %s %s -I%s -I/opt/homebrew/include",
           c_compiler, opt_flags, g_float4_scalar ? " -DRAE_FLOAT4_SCALAR" : "", cpu_flags, extra_cflags,
           runtime_sanitize, sdl3_flags, wgpu_flags, runtime_dir);
  char runtime_object[PATH_MAX];
  if (!runtime_cached_object(runtime_command, runtime_dir, runtime_object, sizeof(runtime_object))) {
    progress_end(false);
    fprintf(stderr, "error: failed to compile the C runtime (%s/rae_runtime.c)\n", runtime_dir);
    return false;
  }
  /* A dev build's C in several files, compiled at once (c_split.c): the program's own C is then
   * the parts' objects */
  static char split_paths[C_SPLIT_MAX_PARTS][PATH_MAX];
  /* A release build is split too when the C compiler is clang (ThinLTO): the parts are made for it
   * and the link takes the release inline threshold and a larger import limit, so the program runs
   * as fast as from one file (docs/split-c-compile-experiment.md). RAE_C_THIN_LTO=0 keeps one file. */
  bool dev_split = profile == BUILD_PROFILE_DEV;
  const char* thin_setting = getenv("RAE_C_THIN_LTO");
#ifdef __clang__
  bool thin_lto = !dev_split && !(thin_setting && strcmp(thin_setting, "0") == 0);
#else
  bool thin_lto = false;
  (void)thin_setting;
#endif
  int split_parts = g_sanitize_realtime ? 1 : c_split_parts_for(c_path, dev_split, thin_lto);
  long long split_started_ms = rae_now_ms();
  int split_cached = 0;
  if (split_parts > 1) split_parts = c_split_write(c_path, runtime_dir, split_parts, thin_lto, split_paths);
  if (split_parts <= 1) thin_lto = false;
  const char* lto_compile = thin_lto ? " -flto=thin" : "";
  /* (ThinLTO's own cache keeps each part's optimized object, so a rebuild after an edit runs the
   * backend only for the parts it changed and the ones that import from them) */
  char lto_link[PATH_MAX + 160] = "";
  if (thin_lto) {
    char lto_cache[PATH_MAX];
    const char* xdg = getenv("XDG_CACHE_HOME");
    const char* home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(lto_cache, sizeof lto_cache, "%s/rae/lto", xdg);
    else snprintf(lto_cache, sizeof lto_cache, "%s/.cache/rae/lto", home ? home : ".");
#if defined(__APPLE__)
    const char* cache_flag = " -Wl,-cache_path_lto,";
#else
    const char* cache_flag = " -Wl,--thinlto-cache-dir=";
#endif
    snprintf(lto_link, sizeof lto_link,
             " -flto=thin -Wl,-mllvm,-inline-threshold=400 -Wl,-mllvm,-import-instr-limit=400%s%s",
             cache_flag, lto_cache);
  }
  long long split_written_ms = rae_now_ms();
  char program_inputs[PATH_MAX * (C_SPLIT_MAX_PARTS + 1)];
  snprintf(program_inputs, sizeof program_inputs, "%s", c_path);
  if (split_parts > 1) {
    static char part_commands[C_SPLIT_MAX_PARTS][PATH_MAX * 6];
    const char* commands[C_SPLIT_MAX_PARTS];
    program_inputs[0] = '\0';
    for (int k = 0; k < split_parts; k++) {
      snprintf(part_commands[k], sizeof part_commands[k],
               "%s -std=c11 %s%s%s%s %s %s %s %s -I%s %s%s %s %s %s -c %s -o %s.o",
               c_compiler, opt_flags, lto_compile, g_float4_scalar ? " -DRAE_FLOAT4_SCALAR" : "", cpu_flags, extra_cflags,
               program_warnings, sdl3_flags, wgpu_flags, runtime_dir, system_flags, network_flags, box3d_flags,
               package_flags, wamr_flags, split_paths[k], split_paths[k]);
      commands[k] = part_commands[k];
    }
    /* (the flags: the command without this build's part paths, which change from run to run) */
    char part_flags[PATH_MAX * 6];
    snprintf(part_flags, sizeof part_flags, "%s", part_commands[0]);
    char* files_at = strstr(part_flags, " -c ");
    if (files_at) *files_at = '\0';
    static char split_objects[C_SPLIT_MAX_PARTS][PATH_MAX];
#ifdef __clang__
    bool use_pch = dev_split;
#else
    bool use_pch = false;
#endif
    split_cached = c_split_compile(commands, part_flags, c_path, runtime_dir, split_parts, use_pch, split_paths, split_objects);
    size_t used = 0;
    for (int k = 0; k < split_parts; k++)
      used += (size_t)snprintf(program_inputs + used, sizeof program_inputs - used, "%s%s", k ? " " : "", split_objects[k]);
    bool compiled = split_cached >= 0;
    split_written_ms = rae_now_ms() - split_written_ms;
    if (!compiled) {
      progress_end(false);
      c_split_remove(c_path, split_parts);
      fprintf(stderr, "error: failed to compile C output\n");
      return false;
    }
  }
  char cmd[PATH_MAX * (C_SPLIT_MAX_PARTS + 8)];
  snprintf(cmd, sizeof(cmd), "%s -std=c11 %s%s%s%s %s %s %s %s -I%s %s%s %s %s%s %s %s %s%s -o %s",
           c_compiler, opt_flags, lto_link, g_float4_scalar ? " -DRAE_FLOAT4_SCALAR" : "", cpu_flags, extra_cflags, program_warnings, sdl3_flags, wgpu_flags, runtime_dir,
           system_flags, network_flags, program_inputs, runtime_object, extra_c_files, box3d_flags, package_flags, wamr_flags,
           system_libraries, out_bin);

  long long link_started_ms = rae_now_ms();
  int cc_rc = system(cmd);
  long long linked_ms = rae_now_ms();
  /* (compiled and linked in one command, clang writes the .dSYM itself; from objects it is made here,
   * before the objects that hold the debug information go) */
  /* (a `rae run` whose binary is not kept links the parts from the object cache, whose files stay:
   * the debugger reads them through the binary's debug map, so no .dSYM is made, 0.22 s of a dev
   * rebuild of 106) */
  const char* part_cache = getenv("RAE_C_PART_CACHE");
  bool wants_dsym = !g_linking_for_run || getenv("RAE_RUN_KEEP_BINARY") || (part_cache && strcmp(part_cache, "off") == 0);
  if (cc_rc == 0 && split_parts > 1 && dev_split && wants_dsym) c_split_debug_info(out_bin);
  if (split_parts > 1) {
    if (!getenv("RAE_C_SPLIT_KEEP")) c_split_remove(c_path, split_parts);
    /* RAE_BUILD_TIME: where the split build's time went */
    if (getenv("RAE_BUILD_TIME"))
      fprintf(stderr, "@@RAE_C_SPLIT@@ parts=%d cached=%d split_ms=%lld compile_ms=%lld link_ms=%lld debug_info_ms=%lld\n",
              split_parts, split_cached, link_started_ms - split_started_ms - split_written_ms, split_written_ms,
              linked_ms - link_started_ms, rae_now_ms() - linked_ms);
  }
  progress_end(cc_rc == 0);
  if (cc_rc != 0) {
    fprintf(stderr, "error: failed to compile C output\n");
    return false;
  }
  build_timing_print(entry_rae_file, rae_now_ms() - cc_started_ms);
  return true;
}

static bool find_project_pack(const char* entry_path, const char* project_root, char* out);

/* The `exports` of the project pack's wasm target (empty when there is no
 * pack, no wasm target or no exports: a program, not a module) */
static void wasm_module_exports_of(const char* entry_path, const char* project_root, char* out, size_t cap,
                                   char* requests, size_t requests_cap, char* imports, size_t imports_cap) {
  out[0] = '\0';
  requests[0] = '\0';
  imports[0] = '\0';
  char pack_path[PATH_MAX];
  if (!find_project_pack(entry_path, project_root, pack_path)) return;
  RaePack pack;
  diag_set_quiet(true);
  bool parsed = raepack_parse_file(pack_path, &pack, false);
  diag_set_quiet(false);
  if (!parsed) return;
  const RaePackTarget* target = raepack_find_target(&pack, str_from_cstr("wasm"));
  if (target && target->exports.len > 0) {
    snprintf(out, cap, "%.*s", (int)target->exports.len, target->exports.data);
    snprintf(requests, requests_cap, "%.*s", (int)target->requests.len, target->requests.data ? target->requests.data : "");
    snprintf(imports, imports_cap, "%.*s", (int)target->imports.len, target->imports.data ? target->imports.data : "");
  }
  raepack_free(&pack);
}

/* A hosted guest's capabilities (docs/hosted-target.md): its pack's `hosted` target's `requests`,
 * else log, clock, random and files (what a frame loop takes: its log, the time, a seed, reading
 * its own assets in the folder its host grants) */
static void hosted_requests_of(const char* entry_path, const char* project_root, char* requests, size_t cap,
                               char* hosts, size_t hosts_cap) {
  snprintf(requests, cap, "log, clock, random, files");
  hosts[0] = '\0';
  char pack_path[PATH_MAX];
  if (!find_project_pack(entry_path, project_root, pack_path)) return;
  RaePack pack;
  diag_set_quiet(true);
  bool parsed = raepack_parse_file(pack_path, &pack, false);
  diag_set_quiet(false);
  if (!parsed) return;
  const RaePackTarget* target = raepack_find_target(&pack, str_from_cstr("hosted"));
  if (target && target->requests.len > 0)
    snprintf(requests, cap, "%.*s", (int)target->requests.len, target->requests.data);
  if (target && target->hosts.len > 0)
    snprintf(hosts, hosts_cap, "%.*s", (int)target->hosts.len, target->hosts.data);
  raepack_free(&pack);
}

/* The guest's custom section `rae.hosted` (JSON): the hosts it may send network requests to
 * (its pack's `hosted` target `hosts`), which its host reads (lib/hosted/Host), appended to its C */
static bool hosted_append_native_section(const char* c_path, const char* hosts);
static bool hosted_append_section(const char* c_path, const char* hosts, bool native) {
  if (native) return hosted_append_native_section(c_path, hosts);
  FILE* c = fopen(c_path, "a");
  if (!c) return false;
  /* `.ascii "<json>"` inside a C string: each JSON quote is \\\" in the C literal */
  fprintf(c, "\n/* the hosted guest's section (docs/hosted-target.md) */\n");
  fprintf(c, "__asm__(\".section .custom_section.rae.hosted,\\\"\\\",@\\n.ascii \\\"{\\\\\\\"version\\\\\\\":1,\\\\\\\"hosts\\\\\\\":[");
  int first = 1;
  const char* p = hosts;
  while (*p) {
    while (*p == ',' || *p == ' ' || *p == '\t') p++;
    const char* start = p;
    while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
    if (p > start) {
      fprintf(c, "%s\\\\\\\"", first ? "" : ",");
      for (const char* q = start; q < p; q++) {
        if (*q == '"' || *q == '\\') continue;
        fputc(*q, c);
      }
      fprintf(c, "\\\\\\\"");
      first = 0;
    }
  }
  fprintf(c, "]}\\\"\\n.text\\n\");\n");
  fclose(c);
  return true;
}

/* The same JSON in a native library: a string its export guestSection names (runtime_hosted.c) */
static bool hosted_append_native_section(const char* c_path, const char* hosts) {
  FILE* c = fopen(c_path, "a");
  if (!c) return false;
  fprintf(c, "\n/* the hosted guest's section (docs/hosted-target.md \"The native library\") */\n");
  fprintf(c, "const char rae_hosted_section_text[] = \"{\\\"version\\\":1,\\\"hosts\\\":[");
  int first = 1;
  const char* p = hosts;
  while (*p) {
    while (*p == ',' || *p == ' ' || *p == '\t') p++;
    const char* start = p;
    while (*p && *p != ',' && *p != ' ' && *p != '\t') p++;
    if (p > start) {
      fprintf(c, "%s\\\"", first ? "" : ",");
      for (const char* q = start; q < p; q++) {
        if (*q == '"' || *q == '\\') continue;
        fputc(*q, c);
      }
      fprintf(c, "\\\"");
      first = 0;
    }
  }
  fprintf(c, "]}\";\n");
  fclose(c);
  return true;
}

static bool file_contains_text(const char* path, const char* needle);

/* What a hosted guest cannot use, found in its C: "" when there is nothing, else the message
 * (docs/hosted-target.md "What a guest cannot use") */
static void hosted_refusals(const char* c_path, char* message, size_t cap) {
  message[0] = '\0';
  if (!file_contains_text(c_path, "RAE_FRAME_CALLBACK_ENTRY")) {
    snprintf(message, cap, "a hosted program ends main with `mainLoop state { ... }` (docs/web-frame-loop.md §5): the host runs its body once a frame");
    return;
  }
  /* every spawn site makes its task with rae_task_new (a thread's or a scheduled task's) */
  if (file_contains_text(c_path, "rae_task_new(") || file_contains_text(c_path, "rae_task_start(")) {
    snprintf(message, cap, "a hosted guest cannot `spawn`: it runs on its host's thread, one frame at a time (do the work across frames)");
    return;
  }
  for (int i = 0; i < rae_deps_count(); ++i) {
    RaeDepNative native;
    if (rae_deps_native_at(i, &native) && c_output_includes(c_path, native.header)) {
      snprintf(message, cap, "a hosted guest cannot use package %s: it brings its own C, which a guest module cannot carry", native.name);
      return;
    }
  }
}

/* Whether one of the program's own .rae files (under `root`, not its packages or build
 * folders) imports or opens a module of `prefix` (webgpu/ or gpu/): raw WebGPU, which a hosted
 * guest has no device for. Gpu2d's own use of them, in lib/, is the record back end's. */
static bool hosted_source_uses(const char* root, const char* prefix, char* file, size_t file_cap) {
  DIR* dir = opendir(root);
  if (!dir) return false;
  struct dirent* entry;
  bool found = false;
  while (!found && (entry = readdir(dir)) != NULL) {
    const char* name = entry->d_name;
    if (name[0] == '.' || strcmp(name, "build") == 0 || strcmp(name, "node_modules") == 0) continue;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", root, name);
    struct stat st;
    if (stat(path, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      found = hosted_source_uses(path, prefix, file, file_cap);
      continue;
    }
    size_t length = strlen(name);
    if (length < 5 || strcmp(name + length - 4, ".rae") != 0) continue;
    FILE* f = fopen(path, "r");
    if (!f) continue;
    char line[1024];
    size_t prefix_length = strlen(prefix);
    while (fgets(line, sizeof line, f)) {
      const char* rest = NULL;
      if (strncmp(line, "import ", 7) == 0) rest = line + 7;
      else if (strncmp(line, "open ", 5) == 0) rest = line + 5;
      if (rest && strncmp(rest, prefix, prefix_length) == 0) {
        snprintf(file, file_cap, "%s", path);
        found = true;
        break;
      }
    }
    fclose(f);
  }
  closedir(dir);
  return found;
}

/* A hosted guest's raw WebGPU, refused by name: "" or the message */
static void hosted_raw_webgpu(const char* project_root, char* message, size_t cap) {
  message[0] = '\0';
  char file[PATH_MAX];
  if (hosted_source_uses(project_root, "webgpu/", file, sizeof file) || hosted_source_uses(project_root, "gpu/", file, sizeof file))
    snprintf(message, cap, "a hosted guest draws with Gpu2d, which records for its host; raw WebGPU (%s imports webgpu/ or gpu/) has no device in a guest (docs/hosted-target.md)", file);
}

/* Build a WASM module (docs/wasm-modules.md): the generated C and the Rae
 * runtime with wasi-sdk's clang, as a WASI reactor (no main, `_initialize`
 * and the named exports). No --allow-undefined: a symbol the code uses and
 * nothing defines fails the link instead of becoming a host import. */
/* A hosted guest as a native library (--target hosted --native, docs/hosted-target.md "The native
 * library"): the program's C and its own Rae runtime in one shared library, compiled with the
 * system's C compiler as a native program is, every symbol hidden but the guest functions
 * (runtime_hosted.c's RAE_HOSTED_VISIBLE), so two Rae runtimes in one process never meet.
 * `extra` holds the guest's defines (the same as a module's). */
static bool hosted_link_native_library(const char* c_path, const char* out_path, int profile, const char* extra,
                                       bool ios) {
  if (!out_path || !*out_path) {
    fprintf(stderr, "error: a native library needs --out <file>\n");
    return false;
  }
  if (!ensure_parent_directory(out_path)) return false;
  const char* opt_flags = profile == BUILD_PROFILE_DEV ? "-O0 -g -ffp-contract=off" : "-O2 -DNDEBUG -ffp-contract=off";
  char system_flags[PATH_MAX + 256];
  /* the C compiler: this machine's, or (--ios) Xcode's for an iOS device, at the deployment target
   * tools/ios builds apps for (RAE_IOS_DEPLOYMENT_TARGET, 15.0 by default), with UIKit, which the
   * runtime's iOS calls use */
  char compiler[256];
  snprintf(compiler, sizeof compiler, "cc");
  const char* homebrew = "-I/opt/homebrew/include";
  if (ios) {
#if defined(__APPLE__)
    const char* deployment = getenv("RAE_IOS_DEPLOYMENT_TARGET");
    if (!deployment || !*deployment) deployment = "15.0";
    snprintf(compiler, sizeof compiler, "xcrun --sdk iphoneos clang -arch arm64 -miphoneos-version-min=%s", deployment);
    homebrew = "";
    const char* base = strrchr(out_path, '/');
    snprintf(system_flags, sizeof system_flags, "-dynamiclib -Wl,-install_name,@rpath/%s "
             "-framework Foundation -framework ImageIO -framework CoreGraphics -framework UIKit",
             base ? base + 1 : out_path);
#else
    fprintf(stderr, "error: --ios needs a Mac with Xcode (its iOS SDK)\n");
    return false;
#endif
  } else {
#if defined(__APPLE__)
    /* (the frameworks a native program's runtime links: the image decoders, the platform calls) */
    const char* base = strrchr(out_path, '/');
    snprintf(system_flags, sizeof system_flags, "-dynamiclib -Wl,-install_name,@rpath/%s "
             "-framework Foundation -framework ImageIO -framework CoreGraphics", base ? base + 1 : out_path);
#elif defined(_WIN32)
    /* (-static: MSYS2's own libraries are not on a user's PATH; the rest is what a program links) */
    snprintf(system_flags, sizeof system_flags, "-shared -static -lm -lpthread -lws2_32 -lavrt");
#else
    snprintf(system_flags, sizeof system_flags, "-shared -lm -lpthread -ldl");
#endif
  }
  char cmd[PATH_MAX * 6];
  snprintf(cmd, sizeof cmd,
           "%s -std=c11 -fPIC -fvisibility=hidden %s -w -DRAE_HOSTED_NATIVE %s -I\"%s\" %s "
           "\"%s\" \"%s/rae_runtime.c\" %s -o \"%s\"",
           compiler, opt_flags, extra, RAE_RUNTIME_SOURCE_DIR, homebrew, c_path, RAE_RUNTIME_SOURCE_DIR, system_flags,
           out_path);
  if (system(cmd) != 0) {
    fprintf(stderr, "error: building the native library failed\n");
    return false;
  }
  return true;
}

static bool wasi_link_module_with(const char* c_path, const char* out_path, int profile, const char* extra);
static bool wasi_link_module(const char* c_path, const char* out_path, int profile) {
  return wasi_link_module_with(c_path, out_path, profile, "");
}

/* The same with `extra` compiler flags (a hosted guest's defines) */
static bool wasi_link_module_with(const char* c_path, const char* out_path, int profile, const char* extra) {
  const char* sdk = getenv("WASI_SDK");
  char sdk_default[PATH_MAX];
  if (!sdk || !*sdk) {
    const char* home = getenv("HOME"); if (!home) home = ".";
    snprintf(sdk_default, sizeof sdk_default, "%s/.local/wasi-sdk", home);
    sdk = sdk_default;
  }
  char clang[PATH_MAX + 16];
  snprintf(clang, sizeof clang, "%s/bin/clang", sdk);
  struct stat clang_stat;
  if (stat(clang, &clang_stat) != 0) {
    fprintf(stderr, "error: a WASM module is built with wasi-sdk, not found at %s (set WASI_SDK)\n", sdk);
    return false;
  }
  if (!out_path || !*out_path) {
    fprintf(stderr, "error: a WASM module needs --out <file.wasm>\n");
    return false;
  }
  if (!ensure_parent_directory(out_path)) return false;
  char cmd[PATH_MAX * 6];
  snprintf(cmd, sizeof cmd,
           "\"%s\" --target=wasm32-wasip1 --sysroot=\"%s/share/wasi-sysroot\" -mexec-model=reactor "
           /* the module's C stack in its linear memory: 1 MB, not wasi-sdk's 64 KB (a host caps
            * a module's memory, docs/wasm-modules.md "The stack") */
           "-Wl,-z,stack-size=1048576 %s %s "
           "-ffp-contract=off -w \"%s\" \"%s/rae_runtime.c\" -I\"%s\" -o \"%s\"",
           clang, sdk, profile == BUILD_PROFILE_DEV ? "-O0 -g" : "-O2", extra, c_path, RAE_RUNTIME_SOURCE_DIR, RAE_RUNTIME_SOURCE_DIR,
           out_path);
  int rc = system(cmd);
  if (rc != 0) {
    fprintf(stderr, "error: building the WASM module failed\n");
    return false;
  }
  return true;
}

/* --aot <cpu> (docs/wasm-modules.md "AOT"): the module at `wasm_path`
 * compiled ahead of time for `cpu` by WAMR's wamrc, written next to it as
 * <name>.<cpu>.aot (a name without .wasm gets .<cpu>.aot added). wamrc is
 * tools/wamr/build-wamrc.sh's ($RAE_WAMRC, default ~/.cache/rae/wamrc/install;
 * ./rae toolchain deps wamrc), built without WAMR's native libraries: one that
 * has them compiles WASI calls in a convention lib/wasm does not answer, so
 * its COMMIT must say raw-imports. The module's `rae.interface` is kept. */
static bool wamrc_compile_module(const char* wasm_path, const char* cpu) {
  const char* configured = getenv("RAE_WAMRC");
  char root[PATH_MAX];
  if (configured && *configured) {
    snprintf(root, sizeof root, "%s", configured);
  } else {
    const char* home = getenv("HOME"); if (!home) home = ".";
    snprintf(root, sizeof root, "%s/.cache/rae/wamrc/install", home);
  }
  char wamrc[PATH_MAX + 16], commit_path[PATH_MAX + 16], commit[128] = "";
  snprintf(wamrc, sizeof wamrc, "%s/bin/wamrc", root);
  snprintf(commit_path, sizeof commit_path, "%s/COMMIT", root);
  struct stat st;
  if (stat(wamrc, &st) != 0) {
    fprintf(stderr, "error: --aot needs wamrc, missing at %s; run ./rae toolchain deps wamrc (or tools/wamr/build-wamrc.sh, or set RAE_WAMRC)\n", wamrc);
    return false;
  }
  FILE* commit_file = fopen(commit_path, "r");
  if (commit_file) {
    if (!fgets(commit, sizeof commit, commit_file)) commit[0] = '\0';
    fclose(commit_file);
  }
  if (!strstr(commit, "raw-imports")) {
    fprintf(stderr, "error: the wamrc at %s was built with WAMR's native libraries, whose WASI calls lib/wasm cannot answer; rebuild it with tools/wamr/build-wamrc.sh\n", wamrc);
    return false;
  }
  char aot_path[PATH_MAX];
  size_t length = strlen(wasm_path);
  if (length > 5 && strcmp(wasm_path + length - 5, ".wasm") == 0)
    snprintf(aot_path, sizeof aot_path, "%.*s.%s.aot", (int)(length - 5), wasm_path, cpu);
  else
    snprintf(aot_path, sizeof aot_path, "%s.%s.aot", wasm_path, cpu);
  /* no WASM SIMD: Rae's modules have none, and the runtime is built without it */
  /* arm64: x18 left alone. wamrc makes ELF code for a Linux triple (aarch64v8-pc-linux-gnu), whose
   * LLVM may use x18 as any other register; on Apple's platforms x18 is reserved and the system
   * may clear it at any moment, so a module's values in it were lost at random (a font's PNG
   * failed its CRC in most runs of a hosted guest's AOT build, never on the interpreter).
   * --cpu=generic: the features ARMv8.0 has, for every Mac and iPhone; wamrc wants a CPU named
   * with --cpu-features. Reserving it costs nothing measurable; compiler/tools/hosted-check.sh runs a
   * guest that decodes a big PNG on AOT many times. */
  const bool arm = strcmp(cpu, "arm64") == 0;
  const char* target = arm ? "aarch64v8" : "x86_64";
  const char* features = arm ? " --cpu=generic --cpu-features=+reserve-x18" : "";
  char cmd[PATH_MAX * 4];
  snprintf(cmd, sizeof cmd,
           "\"%s\" --target=%s%s --disable-simd --emit-custom-sections=rae.interface -o \"%s\" \"%s\" > /dev/null",
           wamrc, target, features, aot_path, wasm_path);
  if (system(cmd) != 0) {
    fprintf(stderr, "error: wamrc could not compile %s for %s\n", wasm_path, cpu);
    unlink(aot_path);
    return false;
  }
  return true;
}

/* Link generated C into an Emscripten browser bundle. This is deliberately
 * separate from tools/wasm_build.sh, which targets standalone WASI rather
 * than the browser's SDL3 + WebGPU APIs. */
/* Does the file at `path` contain `needle`? (The generated C is scanned for
 * mainLoop's marker; a read failure answers no.) */
static bool file_contains_text(const char* path, const char* needle) {
  FILE* file = fopen(path, "rb");
  if (!file) return false;
  size_t needle_len = strlen(needle);
  char buffer[65536];
  size_t carry = 0;
  bool found = false;
  for (;;) {
    size_t got = fread(buffer + carry, 1, sizeof(buffer) - carry - 1, file);
    if (got == 0) break;
    size_t len = carry + got;
    buffer[len] = 0;
    if (strstr(buffer, needle)) { found = true; break; }
    carry = needle_len < len ? needle_len - 1 : 0;
    if (carry) memmove(buffer, buffer + len - carry, carry);
  }
  fclose(file);
  return found;
}


/* Emscripten's launcher runs `$EMSDK_PYTHON`, else the first `python3` on
 * PATH, and refuses anything older than 3.10. On macOS that first python3 is
 * often Apple's 3.9 (/usr/bin, CommandLineTools) — a shell, an IDE or the
 * devtools test runner can put it ahead of Homebrew's — and the browser build
 * then fails with "emscripten requires python 3.10 or above". Unless the user
 * chose one, point EMSDK_PYTHON at the first python >= 3.10 found. */
static bool python_is_recent(const char* python) {
  char command[PATH_MAX + 96];
  snprintf(command, sizeof(command),
           "'%s' -c 'import sys; sys.exit(0 if sys.version_info >= (3, 10) else 1)' >/dev/null 2>&1",
           python);
  return system(command) == 0;
}

static void choose_emscripten_python(void) {
  const char* chosen = getenv("EMSDK_PYTHON");
  if (chosen && chosen[0]) return;
  static const char* const candidates[] = {
    "/opt/homebrew/bin/python3", "/usr/local/bin/python3", "python3",
  };
  for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
    if (candidates[i][0] == '/' && access(candidates[i], X_OK) != 0) continue;
    if (python_is_recent(candidates[i])) {
      setenv("EMSDK_PYTHON", candidates[i], 1);
      return;
    }
  }
}

/* A shared-memory page (`web: { sharedMemory: true }`) needs cross-origin
 * isolation (COOP/COEP headers) for its SharedArrayBuffer. A static server
 * rarely sends them, so the page gets them from a service worker of its own,
 * rae-coi.js beside it, that adds them to every response: the shell loads
 * the program only once the page is isolated, and the first visit registers
 * the worker and reloads once. Writes the shell to a temporary file (its
 * path in `out`) and the worker beside `out_path`. */
static bool web_shell_shared(const char* shell_path, const char* out_path, char* out, size_t cap) {
  FILE* in = fopen(shell_path, "rb");
  if (!in) return false;
  char text[16384];
  size_t length = fread(text, 1, sizeof text - 1, in);
  fclose(in);
  text[length] = '\0';
  const char* marker = strstr(text, "{{{ SCRIPT }}}");
  if (!marker) return false;
  static const char loader[] =
    "<template id=\"rae-program\">{{{ SCRIPT }}}</template>\n"
    "  <script>\n"
    "    /* shared memory needs cross-origin isolation: rae-coi.js (a service\n"
    "     * worker) adds the COOP/COEP headers; the program loads once the page\n"
    "     * has them (docs/audio-design.md, the web) */\n"
    "    (() => {\n"
    "      const start = () => {\n"
    "        sessionStorage.removeItem('raeIsolationReload');\n"
    "        const original = document.getElementById('rae-program').content.querySelector('script');\n"
    "        const script = document.createElement('script');\n"
    "        script.src = original.getAttribute('src');\n"
    "        document.body.appendChild(script);\n"
    "      };\n"
    "      if (window.crossOriginIsolated) { start(); return; }\n"
    "      const say = (text) => { console.error(text); status.textContent = text; };\n"
    "      if (!window.isSecureContext || !('serviceWorker' in navigator)) {\n"
    "        say('This page needs shared memory: serve it over https or from localhost');\n"
    "        return;\n"
    "      }\n"
    "      if (sessionStorage.getItem('raeIsolationReload')) {\n"
    "        say('This page needs shared memory, and its service worker did not give it cross-origin isolation');\n"
    "        return;\n"
    "      }\n"
    "      navigator.serviceWorker.register('rae-coi.js').then(() => {\n"
    "        sessionStorage.setItem('raeIsolationReload', '1');\n"
    "        if (navigator.serviceWorker.controller) location.reload();\n"
    "        else navigator.serviceWorker.addEventListener('controllerchange', () => location.reload());\n"
    "      }, (error) => say('This page needs shared memory; its service worker failed: ' + error));\n"
    "    })();\n"
    "  </script>";
  static const char worker[] =
    "/* Cross-origin isolation for a Rae page with shared memory: the COOP/COEP\n"
    " * headers on every response of its scope (written by rae build) */\n"
    "self.addEventListener('install', () => self.skipWaiting());\n"
    "self.addEventListener('activate', (event) => event.waitUntil(self.clients.claim()));\n"
    "self.addEventListener('fetch', (event) => {\n"
    "  if (event.request.cache === 'only-if-cached' && event.request.mode !== 'same-origin') return;\n"
    "  event.respondWith(fetch(event.request).then((response) => {\n"
    "    if (response.status === 0) return response;\n"
    "    const headers = new Headers(response.headers);\n"
    "    headers.set('Cross-Origin-Opener-Policy', 'same-origin');\n"
    "    headers.set('Cross-Origin-Embedder-Policy', 'require-corp');\n"
    "    headers.set('Cross-Origin-Resource-Policy', 'cross-origin');\n"
    "    return new Response(response.body, { status: response.status, statusText: response.statusText, headers });\n"
    "  }));\n"
    "});\n";
  char folder[PATH_MAX];
  snprintf(folder, sizeof folder, "%s", out_path);
  char* slash = strrchr(folder, '/');
  if (slash) *slash = '\0'; else snprintf(folder, sizeof folder, ".");
  char worker_path[PATH_MAX + 16];
  snprintf(worker_path, sizeof worker_path, "%s/rae-coi.js", folder);
  FILE* worker_file = fopen(worker_path, "wb");
  if (!worker_file) return false;
  fputs(worker, worker_file);
  fclose(worker_file);
  snprintf(out, cap, "%s/.rae-shell-shared.html", folder);
  FILE* shell = fopen(out, "wb");
  if (!shell) return false;
  fwrite(text, 1, (size_t)(marker - text), shell);
  fputs(loader, shell);
  fputs(marker + strlen("{{{ SCRIPT }}}"), shell);
  fclose(shell);
  return true;
}

static bool emcc_link_c_to_web(const char* entry_rae_file,
                               const char* c_path,
                               const char* out_path,
                               bool uses_sdl3,
                               bool uses_webgpu,
                               int profile) {
  if (!ensure_parent_directory(out_path)) return false;

  size_t out_len = strlen(out_path);
  bool emits_html = out_len >= 5 && strcmp(out_path + out_len - 5, ".html") == 0;
  bool emits_module =
      (out_len >= 3 && strcmp(out_path + out_len - 3, ".js") == 0) ||
      (out_len >= 4 && strcmp(out_path + out_len - 4, ".mjs") == 0);
  if (!emits_html && !emits_module) {
    fprintf(stderr, "error: browser WASM output must end in .html, .js, or .mjs\n");
    return false;
  }

  char runtime_c[PATH_MAX];
  char shell_html[PATH_MAX];
  char include_flag[PATH_MAX + 3];
  char assets_path[PATH_MAX];
  char preload_assets[PATH_MAX * 2 + 4];
  /* Shared data the STDLIB reads at runtime, by cwd-relative path. A browser
   * bundle preloading only the example's own assets/ leaves every one of these
   * missing, and each fails quietly in its own way: the settings dialog and
   * camera bar refuse to mount (their .raescene is not there) and a Hosek sky
   * cooks from an empty table. That is why 111 and 112 rendered a scene in
   * Chrome but an empty settings panel. Shaders are NOT on this list: a
   * `shader(files:)` composition is embedded at build (shader_compose.h).
   *
   * Mapped to the SAME path they are read from, so lib code needs no notion of
   * running in a browser. Anything absent is skipped rather than failing the
   * build -- a project that uses none of this should not have to have lib/. */
  static const char* lib_runtime_paths[] = {
    "lib/app3d/scenes",
    /* the file browser's scenes (ui/fileBrowser/FileBrowser) */
    "lib/ui/fileBrowser/scenes",
    "lib/data",
    /* the Material icon atlas every `mat:` icon draws from (ui/MaterialIconFont) */
    "lib/assets/fonts/MaterialIconsRound-Regular.mtsdf.json",
    "lib/assets/fonts/MaterialIconsRound-Regular.mtsdf.png",
    /* the walker kit's shared text font (lib/assets/walker: 137, 138, 140, 143, 150 load it;
     * without it their text does not draw in the browser) */
    "lib/assets/walker/Roboto-Regular.mtsdf.json",
    "lib/assets/walker/Roboto-Regular.mtsdf.raw"
  };
  char preload_lib[sizeof(lib_runtime_paths) / sizeof(lib_runtime_paths[0])][PATH_MAX * 2 + 4];
  int preload_lib_count = 0;
  snprintf(runtime_c, sizeof(runtime_c), "%s/rae_runtime.c", RAE_RUNTIME_SOURCE_DIR);
  snprintf(shell_html, sizeof(shell_html), "%s/web_shell.html", RAE_RUNTIME_SOURCE_DIR);
  snprintf(include_flag, sizeof(include_flag), "-I%s", RAE_RUNTIME_SOURCE_DIR);
  /* runtime/web resolves wgpu-native's "webgpu/wgpu.h" (the generated
   * bindings' cheader) to the browser's standard webgpu.h; browser-only, so
   * it never shadows the real header in a native build. */
  char web_include_flag[PATH_MAX + 8];
  snprintf(web_include_flag, sizeof(web_include_flag), "-I%s/web", RAE_RUNTIME_SOURCE_DIR);

  char extra_paths[32][PATH_MAX];
  int extra_count = 0;
  char src_dir[PATH_MAX];
  snprintf(src_dir, sizeof(src_dir), "%s", entry_rae_file);
  char* last_sep = strrchr(src_dir, '/');
  if (last_sep) *last_sep = '\0'; else snprintf(src_dir, sizeof(src_dir), ".");
  snprintf(assets_path, sizeof(assets_path), "%s/assets", src_dir);
  struct stat assets_stat;
  bool has_assets = stat(assets_path, &assets_stat) == 0 && S_ISDIR(assets_stat.st_mode);
  for (size_t i = 0; i < sizeof(lib_runtime_paths) / sizeof(lib_runtime_paths[0]); i++) {
    struct stat lib_stat;
    if (stat(lib_runtime_paths[i], &lib_stat) != 0) continue;
    snprintf(preload_lib[preload_lib_count], sizeof(preload_lib[0]), "%s@/%s",
             lib_runtime_paths[i], lib_runtime_paths[i]);
    preload_lib_count++;
  }
  if (has_assets) {
    /* Preserve the source-relative path expected by Compiled applications.
     * This makes `.raescene`, fonts, images, and other project assets
     * available through the same filesystem API in browser WASM. */
    snprintf(preload_assets, sizeof(preload_assets), "%s@/%s", assets_path, assets_path);
  }
  DIR* d = opendir(src_dir);
  if (d) {
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL && extra_count < 32) {
      size_t nlen = strlen(ent->d_name);
      if (nlen > 2 && strcmp(ent->d_name + nlen - 2, ".c") == 0 &&
          strcmp(ent->d_name, "rae_runtime.c") != 0 &&
          strcmp(ent->d_name, "monocypher.c") != 0 &&
          strcmp(ent->d_name, "lodepng.c") != 0 &&
          strncmp(ent->d_name, "rae_compiled_", 13) != 0 &&
          strcmp(ent->d_name, "out.c") != 0) {
        snprintf(extra_paths[extra_count], PATH_MAX, "%s/%s", src_dir, ent->d_name);
        extra_count++;
      }
    }
    closedir(d);
  }

  const char* args[96];
  int n = 0;
  args[n++] = "emcc";
  /* The runtime uses POSIX helpers such as clock_gettime/getline. Emscripten's
   * strict C11 mode hides those declarations, while its GNU C11 mode exposes
   * the same portable libc surface used by native Compiled builds. */
  args[n++] = "-std=gnu11";
  args[n++] = "-ffp-contract=off";  /* same floats on every machine (rae_runtime.h) */
  if (g_float4_scalar) args[n++] = "-DRAE_FLOAT4_SCALAR";
  if (profile == BUILD_PROFILE_DEV) {
    args[n++] = "-O0";
    args[n++] = "-gsource-map";
  } else {
    args[n++] = "-O2";
    args[n++] = "-DNDEBUG";
  }
  args[n++] = "-sALLOW_MEMORY_GROWTH=1";
  /* The main thread's stack as a native process has it (8 MB): Emscripten's
   * 64 KB default overflows into the heap ("memory access out of bounds") as
   * soon as a program keeps a large struct on the stack (the physics world's
   * step contexts in the playgrounds). */
  args[n++] = "-sSTACK_SIZE=8388608";
  args[n++] = "-sASYNCIFY";
  /* A mainLoop program (docs/web-frame-loop.md): the browser calls its
   * frame, so nothing yields per frame. Asyncify stays only for the waits
   * that are still blocking (the WebGPU device request before the loop, GPU
   * readbacks), which are direct calls, so indirect calls need no
   * instrumentation: most of Asyncify's code goes. */
  if (file_contains_text(c_path, "RAE_FRAME_CALLBACK_ENTRY")) {
    args[n++] = "-DRAE_WEB_FRAME_CALLBACK";
    args[n++] = "-sASYNCIFY_IGNORE_INDIRECT=1";
  }
  /* WebAssembly SIMD, as the WASI build has always had: lib/Float4 lowers to
   * wasm_simd128 with it and to scalar code without. Every current browser
   * runs it (Chrome 91, Firefox 89, Safari 16.4). Without it the physics
   * playground's step was 1.7x slower in Chrome (docs/web-frame-loop.md). */
  args[n++] = "-msimd128";
  /* `web: { sharedMemory: true }`: shared memory, wasm workers and an
   * AudioWorklet that runs Wasm (packages/audio renders there); the page
   * needs cross-origin isolation, which web_shell_shared waits for */
  char shared_shell[PATH_MAX];
  if (g_web_shared_memory) {
    args[n++] = "-sAUDIO_WORKLET";
    args[n++] = "-sWASM_WORKERS";
    /* the libc with pthread's calls (the runtime's mutexes); the runtime
     * keeps its single-thread kernel (that is RAE_WASM_THREADS) */
    args[n++] = "-pthread";
    args[n++] = "-DRAE_WEB_SHARED_MEMORY";
    if (emits_html) {
      if (!web_shell_shared(shell_html, out_path, shared_shell, sizeof shared_shell)) return false;
      snprintf(shell_html, sizeof shell_html, "%s", shared_shell);
    }
  }
  if (emits_html) {
    args[n++] = "--shell-file";
    args[n++] = shell_html;
  } else {
    /* Modular output lets tooling provide its own canvas and lifecycle instead
     * of opening an Emscripten-owned HTML page. */
    args[n++] = "-sMODULARIZE=1";
    args[n++] = "-sEXPORT_ES6=1";
    args[n++] = "-sEXPORT_NAME=createRaeApp";
    /* SDL3 replaces this hook while creating its browser window. Exporting it
     * keeps the modularized Module property writable instead of a legacy
     * read-only compatibility getter. */
    args[n++] = "-sEXPORTED_RUNTIME_METHODS=requestFullscreen";
  }
  /* Browser WebSockets (compiler/runtime/runtime_web_socket.c,
   * lib/webSocket/WebSocketBrowser): Emscripten's library for them */
  if (file_contains_text(c_path, "rae_ext_WebSocketWeb_")) {
    args[n++] = "-lwebsocket.js";
  }
  if (uses_sdl3) {
    args[n++] = "-DRAE_HAS_SDL3";
    args[n++] = "-sUSE_SDL=3";
    /* Emscripten's notice that its SDL3 port is experimental: about the
     * port, not this program, and printed on every build */
    args[n++] = "-Wno-experimental";
  }
  if (uses_webgpu) {
    args[n++] = "-DRAE_HAS_WEBGPU";
    args[n++] = "--use-port=emdawnwebgpu";
    args[n++] = web_include_flag;
    /* A `Ptr` stored in a chained-struct field (`nextInChain: sourceList.data`)
     * is a pointer-type mismatch clang only warns about natively; Emscripten's
     * newer clang makes it an error. Keep it the warning it is natively. */
    args[n++] = "-Wno-error=incompatible-pointer-types";
  }
  if (has_assets) {
    args[n++] = "--preload-file";
    args[n++] = preload_assets;
  }
  for (int i = 0; i < preload_lib_count; i++) {
    args[n++] = "--preload-file";
    args[n++] = preload_lib[i];
  }
  /* Each package's declared folders, at the path Sys.packageAssetPath reads in a browser */
  static char preload_packages[12][PATH_MAX * 3];
  int preload_package_count = 0;
  /* The project's own folders read at run time (its pack's `assets`), at their own paths beside
   * assets/ (stage-app-assets.sh does the same for a device) */
  {
    char words[1024];
    snprintf(words, sizeof(words), "%s", rae_deps_project_assets());
    char* saved = NULL;
    for (char* word = strtok_r(words, " ", &saved); word; word = strtok_r(NULL, " ", &saved)) {
      if (strcmp(word, "assets") == 0 && has_assets) continue;
      if (preload_package_count >= 12) {
        fprintf(stderr, "error: more than 12 asset folders for a browser build\n");
        return false;
      }
      snprintf(preload_packages[preload_package_count], sizeof(preload_packages[0]), "%s/%s@/%s/%s", src_dir,
               word, src_dir, word);
      args[n++] = "--preload-file";
      args[n++] = preload_packages[preload_package_count++];
    }
  }
  for (int i = 0; i < rae_deps_count(); ++i) {
    char words[1024];
    snprintf(words, sizeof(words), "%s", rae_deps_assets(i));
    char* saved = NULL;
    for (char* word = strtok_r(words, " ", &saved); word; word = strtok_r(NULL, " ", &saved)) {
      if (preload_package_count >= 12) {
        fprintf(stderr, "error: more than 12 package asset folders for a browser build\n");
        return false;
      }
      snprintf(preload_packages[preload_package_count], sizeof(preload_packages[0]), "%s/%s@/packages/%s/%s",
               rae_deps_dir(i), word, rae_deps_name(i), word);
      args[n++] = "--preload-file";
      args[n++] = preload_packages[preload_package_count++];
    }
  }
  /* Upstream Box3D (the C-library physics track): its headers and the
   * Emscripten build of the library tools/box3d/build.sh installs. */
  char box3d_include[PATH_MAX + 4];
  char box3d_library[PATH_MAX + 48];
  if (c_output_includes(c_path, "box3d/box3d.h")) {
    const char* box3d_root = getenv("RAE_BOX3D");
    char box3d_rootbuf[PATH_MAX];
    if (!box3d_root || !*box3d_root) {
      const char* home = getenv("HOME"); if (!home) home = ".";
      snprintf(box3d_rootbuf, sizeof(box3d_rootbuf), "%s/.cache/rae/box3d/install", home);
      box3d_root = box3d_rootbuf;
    }
    snprintf(box3d_include, sizeof(box3d_include), "-I%s/include", box3d_root);
    snprintf(box3d_library, sizeof(box3d_library), "%s/lib/emscripten/libbox3d.a", box3d_root);
    struct stat box3d_stat;
    if (stat(box3d_library, &box3d_stat) != 0) {
      fprintf(stderr, "error: this program imports box3d, but %s is missing; run tools/box3d/build.sh with emcc installed (or ./rae toolchain deps box3d, or set RAE_BOX3D)\n", box3d_library);
      return false;
    }
    args[n++] = box3d_include;
    args[n++] = box3d_library;
  }
  /* The packages with C, each its include folder and its browser library */
  char package_flags[PATH_MAX * 8];
  if (!package_native_flags(c_path, true, g_web_shared_memory, package_flags, sizeof(package_flags))) return false;
  for (char* word = strtok(package_flags, " "); word && n < 90; word = strtok(NULL, " ")) {
    args[n++] = word;
  }
  args[n++] = c_path;
  args[n++] = runtime_c;
  for (int i = 0; i < extra_count; i++) args[n++] = extra_paths[i];
  args[n++] = include_flag;
  args[n++] = "-o";
  args[n++] = out_path;
  args[n] = NULL;

  choose_emscripten_python();
#ifdef _WIN32
  pid_t pid = rae_win_spawn(args, NULL);
  if (pid < 0) {
    fprintf(stderr, "error: emcc not found; install Emscripten and ensure emcc is on PATH\n");
    return false;
  }
#else
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "error: could not start emcc: %s\n", strerror(errno));
    return false;
  }
  if (pid == 0) {
    execvp("emcc", (char* const*)args);
    fprintf(stderr, "error: emcc not found; install Emscripten and ensure emcc is on PATH\n");
    _exit(127);
  }
#endif
  int status = 0;
  bool built = waitpid(pid, &status, 0) >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
  if (g_web_shared_memory && emits_html) unlink(shared_shell);
  if (!built) {
    fprintf(stderr, "error: Emscripten browser build failed\n");
    return false;
  }
  fprintf(stderr, "built WASM browser bundle: %s\n", out_path);
  return true;
}

// The lib-root: the nearest ancestor of project_root that contains
// lib/core.rae (the repo root for examples, or a standalone `rae init` project
// dir). Used as the exec cwd for run/watch so the `lib/` fallback and
// root-relative asset paths resolve — matching how the devtools runs
// (cwd = repo root, --project = the example dir). Empty out if none.
static void find_lib_root(const char* project_root, char* out, size_t cap) {
  out[0] = '\0';
  if (!project_root || !project_root[0]) return;
  if (!realpath(project_root, out)) snprintf(out, cap, "%s", project_root);
  for (int i = 0; i < 8; i++) {
    char probe[PATH_MAX];
    snprintf(probe, sizeof(probe), "%s/lib/core/Core.rae", out);  /* #818 */
    if (file_exists(probe)) return;
    char* parent = strrchr(out, '/');
    if (!parent || parent == out) break;
    *parent = '\0';
  }
}

/* The app `rae run` is waiting for, and the stop signal the driver received
 * while waiting (0: none). A driver stopped by a timeout (`alarm`, SIGALRM),
 * `kill` (SIGTERM) or a closed terminal (SIGHUP) must not leave its app
 * running on its own — a window app never exits by itself, and orphaned apps
 * once piled up for hours (17 of them, the fans at full speed). So the driver
 * hands the signal on as SIGTERM, waits for the app, and only then stops the
 * same way. SIGINT is not forwarded: Ctrl-C already reaches the whole
 * foreground process group, app included. */
static volatile sig_atomic_t g_run_app_pid = 0;
static volatile sig_atomic_t g_run_stop_signal = 0;

static void forward_stop_to_app(int sig) {
  g_run_stop_signal = sig;
  if (g_run_app_pid > 0) kill((pid_t)g_run_app_pid, SIGTERM);
}

/* #995: run `bin_path` with the program arguments after the `--` of `rae run`
 * as its argv[1..] and wait for it. Returns the raw wait status (0 on a clean
 * exit), like system() did before arguments existed; execv (no shell) is what
 * lets an argument carry spaces or quotes verbatim. A stop signal received
 * meanwhile is passed on to the app (forward_stop_to_app); an app that has not
 * exited 2 s later is killed. The caller re-raises `g_run_stop_signal` once it
 * has cleaned up. */
#ifdef _WIN32
/* The app's argv: the binary, then the arguments after `--`; the caller frees it */
static const char** app_argument_list(const char* bin_path, int app_argc, char** app_argv) {
  const char** list = calloc((size_t)app_argc + 2, sizeof(char*));
  if (!list) return NULL;
  list[0] = bin_path;
  for (int i = 0; i < app_argc; i++) list[i + 1] = app_argv[i];
  return list;
}
#endif

static int spawn_app_and_wait(const char* bin_path, int app_argc, char** app_argv) {
  struct sigaction forward;
  memset(&forward, 0, sizeof(forward));
  forward.sa_handler = forward_stop_to_app;
  sigemptyset(&forward.sa_mask);
  static const int stop_signals[] = { SIGALRM, SIGTERM, SIGHUP };
  struct sigaction previous[3];
#ifdef _WIN32
  char driver_text[32];
  snprintf(driver_text, sizeof(driver_text), "%d", (int)getpid());
  setenv("RAE_RUN_PARENT_PID", driver_text, 1);
  const char** app_arguments = app_argument_list(bin_path, app_argc, app_argv);
  pid_t pid = app_arguments ? rae_win_spawn(app_arguments, NULL) : -1;
  free(app_arguments);
  if (pid < 0) {
    fprintf(stderr, "error: could not run '%s' (%s)\n", bin_path, strerror(errno));
    return 1;
  }
#else
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "error: fork failed (%s)\n", strerror(errno));
    return 1;
  }
  if (pid == 0) {
    char** child_argv = calloc((size_t)app_argc + 2, sizeof(char*));
    if (!child_argv) _exit(127);
    child_argv[0] = (char*)bin_path;
    for (int i = 0; i < app_argc; i++) child_argv[i + 1] = app_argv[i];
    child_argv[app_argc + 1] = NULL;
    /* The app exits on its own if this driver dies without forwarding a
     * signal (SIGKILL): runtime_args.c watches for its parent going away. */
    char parent_text[32];
    snprintf(parent_text, sizeof(parent_text), "%d", (int)getppid());
    setenv("RAE_RUN_PARENT_PID", parent_text, 1);
    execv(bin_path, child_argv);
    fprintf(stderr, "error: could not run '%s' (%s)\n", bin_path, strerror(errno));
    _exit(127);
  }
#endif
  g_run_app_pid = (sig_atomic_t)pid;
  for (int i = 0; i < 3; i++) sigaction(stop_signals[i], &forward, &previous[i]);
  int status = 0;
  long long forwarded_at = 0;
  for (;;) {
    pid_t done = waitpid(pid, &status, g_run_stop_signal ? WNOHANG : 0);
    if (done == pid) break;
    if (done < 0 && errno != EINTR) { status = 1; break; }
    if (g_run_stop_signal) {
      if (forwarded_at == 0) forwarded_at = rae_now_ms();
      if (rae_now_ms() - forwarded_at > 2000) kill(pid, SIGKILL);
      usleep(20000);
    }
  }
  g_run_app_pid = 0;
  for (int i = 0; i < 3; i++) sigaction(stop_signals[i], &previous[i], NULL);
  return status;
}

/* Remove a `rae run` scratch directory: its files (the generated C, the
 * binary, the runtime copies), then the directory. */
static void remove_run_dir(const char* dir) {
  DIR* d = opendir(dir);
  if (d) {
    struct dirent* ent;
    while ((ent = readdir(d)) != NULL) {
      if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
      char path[PATH_MAX];
      snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
      unlink(path);
    }
    closedir(d);
  }
  rmdir(dir);
}

/* Where a build's temporary C goes */
static const char* temporary_folder(void) {
#ifdef _WIN32
  const char* folder = getenv("TMPDIR");
  return folder && folder[0] ? folder : ".";
#else
  return "/tmp";
#endif
}

static int run_compiled_file(const RunOptions* run_opts, const char* project_root) {
  char temp_c[PATH_MAX];
  char temp_bin[PATH_MAX];

  const char* tmp_dir = getenv("TMPDIR");
  if (!tmp_dir) tmp_dir = "/tmp";

  /* A private scratch directory per run. The backend writes the generated C
   * here AND copies the runtime sources and headers next to it (the C file
   * includes "rae_runtime.h" from its own directory). Writing those into the
   * shared temp dir made concurrent runs - the test runner's parallel jobs -
   * rewrite each other's rae_runtime.h while gcc read it: a truncated header
   * failed the build with "unknown type name 'rae_String'" (seen ~1 run in
   * 100 under 20-way concurrency). */
  char run_dir[PATH_MAX];
  snprintf(run_dir, sizeof(run_dir), "%s/rae_run_XXXXXX", tmp_dir);
  if (!mkdtemp(run_dir)) {
    fprintf(stderr, "error: could not create a scratch directory in '%s' (%s)\n", tmp_dir, strerror(errno));
    return 1;
  }
  snprintf(temp_c, sizeof(temp_c), "%s/rae_compiled.c", run_dir);
  snprintf(temp_bin, sizeof(temp_bin), "%s/rae_compiled.bin", run_dir);

  // Resolve the entry to an absolute path, then run the WHOLE pipeline (compile
  // + run) with cwd = project root. Module resolution and asset reads are both
  // cwd-relative, so this makes `rae run` behave identically whether invoked
  // from the repo root, from inside the project/example folder, or by the
  // devtools (which runs from the root). temp_* are absolute, so safe.
  char abs_entry[PATH_MAX];
  const char* file_path = realpath(run_opts->input_path, abs_entry) ? abs_entry : run_opts->input_path;

  // The exec cwd is the lib-root: the nearest ancestor of project_root that
  // contains lib/core.rae (the repo root for examples, or the project dir for a
  // standalone `rae init` project). That makes the `lib/` fallback and
  // root-relative asset paths resolve regardless of where `rae run` was invoked
  // — matching how the devtools runs (cwd = repo root, --project = ENTRY_DIR).
  // Only the zero-config folder mode (`cd <folder>; rae run`) relocates the cwd
  // to the lib-root; explicit `rae run <file>` keeps the invoker's cwd so the
  // test harness and existing scripts are byte-for-byte unchanged.
  char lib_root[PATH_MAX] = {0};
  if (run_opts->zero_config) find_lib_root(project_root, lib_root, sizeof(lib_root));
  char saved_cwd[PATH_MAX];
  bool have_saved = (getcwd(saved_cwd, sizeof(saved_cwd)) != NULL);
  bool chdired = false;
  if (lib_root[0] && strcmp(lib_root, ".") != 0) {
    if (chdir(lib_root) == 0) chdired = true;
    else fprintf(stderr, "warning: could not chdir to '%s' (%s)\n",
                 lib_root, strerror(errno));
  }

  bool uses_sdl3 = false;
  bool uses_webgpu = false;
  if (!build_c_backend_output(file_path, project_root, temp_c, run_opts->no_implicit, &uses_sdl3, &uses_webgpu, NULL, PROGRESS_CC)) {
    remove_run_dir(run_dir);
    if (chdired && have_saved) { if (chdir(saved_cwd) != 0) {} }
    return 1;
  }

  g_linking_for_run = true;
  bool linked = gcc_link_c_to_binary(file_path, temp_c, temp_bin, uses_sdl3, uses_webgpu, run_opts->profile);
  g_linking_for_run = false;
  if (!linked) {
    remove_run_dir(run_dir);
    if (chdired && have_saved) { if (chdir(saved_cwd) != 0) {} }
    return 1;
  }

  /* RAE_RUN_KEEP_BINARY=<path>: also keep a copy of the linked program there,
   * since the scratch directory is removed after the run. For a benchmark
   * that reruns one build under different environments (pool sizes:
   * benchmarks/physics_scaling) instead of rebuilding for each. */
  {
    const char* keep_path = getenv("RAE_RUN_KEEP_BINARY");
    if (keep_path && keep_path[0]) {
      if (copy_file_to(temp_bin, keep_path)) {
        chmod(keep_path, 0755);
        /* and its debug information: on macOS a -g build's DWARF is the .dSYM the C compiler
         * made beside the program (the objects it would point to are gone), so a debugger finds
         * the Rae lines of the kept copy */
        char dsym[PATH_MAX + 8], keep_dsym[PATH_MAX + 8];
        snprintf(dsym, sizeof dsym, "%s.dSYM", temp_bin);
        snprintf(keep_dsym, sizeof keep_dsym, "%s.dSYM", keep_path);
        struct stat dsym_stat;
#ifndef _WIN32  /* (the debug information is in the program there) */
        if (stat(dsym, &dsym_stat) == 0 && S_ISDIR(dsym_stat.st_mode)) {
          pid_t copier = fork();
          if (copier == 0) {
            execl("/bin/rm", "rm", "-rf", keep_dsym, (char*)NULL);
            _exit(127);
          }
          if (copier > 0) waitpid(copier, NULL, 0);
          copier = fork();
          if (copier == 0) {
            execl("/bin/cp", "cp", "-R", dsym, keep_dsym, (char*)NULL);
            _exit(127);
          }
          if (copier > 0) waitpid(copier, NULL, 0);
        }
#else
        (void)dsym_stat;
#endif
      } else {
        fprintf(stderr, "warning: could not keep the binary at '%s'\n", keep_path);
      }
    }
  }

  /* Give this run the same per-app directory `rae watch` gives its children.
   * Nothing writes a reload signal for a plain run, so the hot-reload half is
   * inert — but the WINDOW GEOMETRY lives there too, and without this two
   * examples running side by side share one geometry file and land on top of
   * each other. */
  {
    char cwd_abs[PATH_MAX];
    if (!getcwd(cwd_abs, sizeof(cwd_abs))) snprintf(cwd_abs, sizeof(cwd_abs), ".");
    char channel_id[128];
    watch_channel_id(project_root, file_path, channel_id, sizeof(channel_id));
    char channel_dir[PATH_MAX];
    snprintf(channel_dir, sizeof(channel_dir), "%s/.rae/apps/%s", cwd_abs, channel_id);
    if (ensure_directory_p(channel_dir)) setenv(RAE_HOT_RELOAD_DIR_ENV, channel_dir, 1);
  }
  /* #935: hand the child the toolchain stdlib dir so its runtime shader reads
   * (the lib WGSL assets via rae_ext_rae_gb_read_shader) resolve even when cwd has no
   * local lib/ — matching how #933 lets .rae imports resolve through the
   * toolchain. Do not overwrite a caller-set RAE_STDLIB (the `0`). */
  {
    const char* stdlib = compiler_stdlib_dir();
    if (stdlib && stdlib[0]) setenv("RAE_STDLIB", stdlib, 0);
    package_assets_export();
  }
  /* The crash handler names the program in its one-line report; the temp
   * binary's own name would say nothing, so hand it the entry (relative as
   * the user wrote it) — see runtime_core_memory.c rae_install_crash_handler. */
  setenv("RAE_PROGRAM", run_opts->input_path ? run_opts->input_path : file_path, 1);
  /* and the compiler that built it, for a capture's header (lib/perf/PerfFile) */
  setenv("RAE_VERSION", RAE_VERSION_BASE, 1);
  fprintf(stderr, "@@RAE_APP_START@@ entry=%s\n", file_path);
  fflush(stderr);
  long long app_started_ms = rae_now_ms();
  int result = spawn_app_and_wait(temp_bin, run_opts->app_argc, run_opts->app_argv);
  fprintf(stderr, "@@RAE_APP_EXIT@@ entry=%s code=%d run_ms=%lld\n",
          file_path, (result == 0) ? 0 : 1, rae_now_ms() - app_started_ms);
  fflush(stderr);

  if (chdired && have_saved) { if (chdir(saved_cwd) != 0) { /* best effort */ } }
  remove_run_dir(run_dir);

  /* Stopped while the app ran: the app is gone; now stop the way we were asked. */
  if (g_run_stop_signal) {
    signal(g_run_stop_signal, SIG_DFL);
    raise(g_run_stop_signal);
  }
  return (result == 0) ? 0 : 1;
}

/* ===================================================================
 * `rae watch` — Phase 3 compiled-mode hot-reload supervisor.
 *
 * High-level shape (see docs/hot-reload-plan.md §4 / §7):
 *
 *   1. Build the entry .rae to `.rae/build/app` and fork+exec it.
 *   2. Snapshot mtimes of the transitive source set via WatchState.
 *   3. Loop: poll mtimes; on a change, rebuild into a side-path
 *      (`.rae/build/app.new`). If that fails, leave the running
 *      child alone — failed builds must not break the dev loop.
 *      If it succeeds, write `.rae/reload.signal` with verb "reload",
 *      wait for the child to exit (it should, after seeing the
 *      signal via lib/hot_reload `pollReloadSignal`), atomically
 *      rename the new binary into place, and fork+exec a new child.
 *   4. SIGINT / SIGTERM: kill the child and exit.
 *
 * Phase 3 deliberately leaves out: content-addressed binaries,
 * previous/current symlink fallback, health-window checks
 * (Phase 4); Live-mode under the same supervisor (Phase 5).
 * The state-file (.rae/state.json) is never touched by the
 * supervisor — apps own that via the stdlib `lib/hot_reload`
 * helpers, and it survives the binary swap because we never
 * delete it.
 * =================================================================== */

extern char g_rae_executable_path[PATH_MAX];

static volatile sig_atomic_t g_watch_stop = 0;
static void watch_sigint_handler(int sig) {
  // Diagnostic line so the devtools / terminal log shows the
  // signal actually reached us. Plain printf is NOT async-signal-
  // safe; use write() to a small fixed buffer so this is safe
  // inside a signal handler. Choosing stderr so it interleaves
  // with the supervisor's main-loop trace.
  const char* msg = "rae watch: SIGINT received, stopping\n";
  if (sig == SIGTERM) msg = "rae watch: SIGTERM received, stopping\n";
  if (sig == SIGHUP)  msg = "rae watch: SIGHUP received, stopping\n";
  ssize_t _w = write(STDERR_FILENO, msg, strlen(msg));
  (void)_w;
  g_watch_stop = 1;
}

// A file `rae watch` restarts the app for: a `.rae` source, or a `.raescene`
// — the program's scene DATA. A scene is loaded by the running app, not
// compiled in, but `rae watch` is the one dev loop ("edit anything, see it"),
// so a scene edit restarts the app just like a source edit; an app never
// needs its own FileWatch over its own scenes.
static bool watch_is_watched_file(const char* name) {
  size_t nlen = strlen(name);
  if (nlen > 4 && strcmp(name + nlen - 4, ".rae") == 0) return true;
  if (nlen > 9 && strcmp(name + nlen - 9, ".raescene") == 0) return true;
  return false;
}

// Recursively scan `dir` for `*.rae` / `*.raescene` files, adding each to
// `sources`. Bounded to a reasonable depth to avoid runaway on symlink loops.
static void watch_collect_rae_sources(const char* dir, WatchSources* sources, int depth) {
  if (depth > 12) return;
  DIR* d = opendir(dir);
  if (!d) return;
  struct dirent* ent;
  while ((ent = readdir(d)) != NULL) {
    if (ent->d_name[0] == '.') continue;
    if (strcmp(ent->d_name, "build") == 0) continue;
    if (strcmp(ent->d_name, "node_modules") == 0) continue;
    char child[PATH_MAX];
    snprintf(child, sizeof(child), "%s/%s", dir, ent->d_name);
    struct stat st;
    if (stat(child, &st) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      watch_collect_rae_sources(child, sources, depth + 1);
    } else if (S_ISREG(st.st_mode)) {
      if (watch_is_watched_file(ent->d_name)) {
        watch_sources_add_file(sources, child);
      }
    }
  }
  closedir(d);
}

// Walk companion `lib/` directories outside the watch root so edits
// to imported stdlib modules (`lib/ui/*.rae`, etc.) trigger rebuilds.
// `try_resolve_lib_module` probes the same locations at compile time;
// without this, the supervisor's glob only saw the project dir and
// silently dropped lib-side change events.
//
// Probes (each walked recursively if it exists):
//   <cwd>/lib                  — repo-root lib when run from there
//   <watch_root>/../lib        — sibling lib next to the example
//   <watch_root>/../../lib     — grand-sibling lib (nested examples)
//
// Dedup happens inside watch_sources_add_file, so it's safe even when
// these paths overlap with the project-root walk.
static void watch_collect_companion_libs(const char* watch_root, WatchSources* sources) {
  const char* candidates[3];
  char cwd_lib[PATH_MAX];
  char sibling_lib[PATH_MAX];
  char grand_lib[PATH_MAX];

  char cwd[PATH_MAX];
  if (getcwd(cwd, sizeof(cwd))) {
    snprintf(cwd_lib, sizeof(cwd_lib), "%s/lib", cwd);
    candidates[0] = cwd_lib;
  } else {
    candidates[0] = NULL;
  }

  snprintf(sibling_lib, sizeof(sibling_lib), "%s/../lib", watch_root);
  candidates[1] = sibling_lib;
  snprintf(grand_lib, sizeof(grand_lib), "%s/../../lib", watch_root);
  candidates[2] = grand_lib;

  for (int i = 0; i < 3; i++) {
    if (!candidates[i]) continue;
    struct stat st;
    if (stat(candidates[i], &st) != 0) continue;
    if (!S_ISDIR(st.st_mode)) continue;
    watch_collect_rae_sources(candidates[i], sources, 0);
  }
}

// Build the entry .rae to a C source via a fresh `rae build` subprocess.
// Returns true on success; on failure prints a build-error tag (the
// subprocess's stderr is inherited so the actual error is visible above).
static bool watch_subprocess_emit_c(const char* entry, const char* project_root, const char* out_c) {
  if (!g_rae_executable_path[0]) {
    fprintf(stderr, "rae watch: cannot locate rae binary path (argv[0] was empty)\n");
    return false;
  }
  char cmd[PATH_MAX * 4];
  /* the pack target this watch builds (its sources), else the compiled backend */
  const char* target = g_pack_target.selected && g_pack_target.backend == PACK_TARGET_BACKEND_COMPILED
                       ? g_pack_target.id : "compiled";
  snprintf(cmd, sizeof(cmd),
           "%s build --target '%s' --emit-c --out %s --project %s %s",
           g_rae_executable_path, target, out_c, project_root, entry);
  int rc = system(cmd);
  return rc == 0;
}

// mkdir -p equivalent. The runtime's rae_ext_rae_sys_make_dir only
// creates one level; the supervisor needs nested ".rae/build".
static bool ensure_directory_p(const char* path) {
  if (!path || !*path) return false;
  char tmp[PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s", path);
  size_t len = strlen(tmp);
  if (len == 0) return false;
  if (tmp[len-1] == '/') tmp[len-1] = '\0';
  for (char* p = tmp + 1; *p; ++p) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
      *p = '/';
    }
  }
  if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
  return true;
}

// Atomic file write via tmp + rename.
static bool watch_write_file_atomic(const char* path, const char* body) {
  char tmp[PATH_MAX];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  FILE* f = fopen(tmp, "wb");
  if (!f) return false;
  fputs(body, f);
  fclose(f);
  if (rename(tmp, path) != 0) { unlink(tmp); return false; }
  return true;
}

// Atomically write "<verb> <build_id> <epoch-ms>" + newline to
// `<dotrae>/reload.signal`. Children see the mtime advance on the
// next `pollReloadSignal` poll.
static bool watch_write_reload_signal(const char* dotrae_dir,
                                      const char* verb,
                                      const char* build_id) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/reload.signal", dotrae_dir);
  char body[256];
  long long ts_ms = (long long)time(NULL) * 1000;
  snprintf(body, sizeof(body), "%s %s %lld\n", verb, build_id, ts_ms);
  return watch_write_file_atomic(path, body);
}

// Phase 6: surface the last build's outcome to the running app via a
// well-known file. Apps read it with `lib/hot_reload.readBuildStatus`.
//
// Format (newline-separated):
//   line 1: "ok" or "error"
//   line 2: short message (e.g. build id, or a one-line error tag)
static bool watch_write_build_status(const char* dotrae_dir,
                                     bool ok,
                                     const char* message) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/build.status", dotrae_dir);
  char body[1024];
  snprintf(body, sizeof(body), "%s\n%s\n",
           ok ? "ok" : "error",
           message ? message : "");
  return watch_write_file_atomic(path, body);
}

// Poll waitpid until the child exits or timeout_ms elapses.
static bool watch_wait_for_exit(pid_t pid, int timeout_ms, int* out_status) {
  int slept = 0;
  const int step = 50;
  while (slept < timeout_ms) {
    int status = 0;
    pid_t r = waitpid(pid, &status, WNOHANG);
    if (r == pid) {
      if (out_status) *out_status = status;
      return true;
    }
    if (r < 0) return false;
    sys_sleep_ms(step);
    slept += step;
  }
  return false;
}

// PER-APP HOT-RELOAD CHANNEL. `.rae/reload.signal` + `.rae/build.status`
// used to be one fixed path per working tree, which was fine while only one
// app could run at a time. With several apps running (devtools can now watch
// more than one), every app polled the SAME signal file, so any supervisor's
// rebuild made every other running app save-state-and-exit. Each supervisor
// now owns `.rae/apps/<id>/` and tells its own children where to look; apps
// launched without a supervisor keep the plain `.rae` default and therefore
// see a file nobody writes.
// Channel id from the project root (or the entry's own directory), reduced to
// path-safe characters so it can name a directory.
static void watch_channel_id(const char* project_root,
                             const char* entry,
                             char* out,
                             size_t out_size) {
  const char* source = (project_root && project_root[0]) ? project_root : entry;
  char trimmed[PATH_MAX];
  snprintf(trimmed, sizeof(trimmed), "%s", source ? source : "app");
  // Drop a trailing slash so basename() of "a/b/" is "b", not "".
  size_t len = strlen(trimmed);
  while (len > 1 && trimmed[len - 1] == '/') { trimmed[--len] = '\0'; }
  const char* base = strrchr(trimmed, '/');
  base = base ? base + 1 : trimmed;
  // An entry path reduces to a file name; strip the extension.
  char name[PATH_MAX];
  snprintf(name, sizeof(name), "%s", base);
  char* dot = strrchr(name, '.');
  if (dot && dot != name) *dot = '\0';

  size_t o = 0;
  for (size_t i = 0; name[i] && o + 1 < out_size; i++) {
    unsigned char c = (unsigned char)name[i];
    bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
    out[o++] = safe ? (char)c : '_';
  }
  out[o] = '\0';
  if (o == 0) snprintf(out, out_size, "app");
}

// The same sentinel `rae run` prints when it execs the app (main.c "Build
// timing"): a driver holding our stderr in a pipe (the devtools) takes its
// build-progress bar down on it. The watch loop rebuilds in a child `rae
// build` whose progress lines end at emission, so without this line the bar
// would sit at "emitting C" for as long as the app runs.
static void watch_announce_app_start(const char* entry) {
  fprintf(stderr, "@@RAE_APP_START@@ entry=%s\n", entry);
  fflush(stderr);
}

static pid_t watch_spawn_child(const char* bin_path,
                               const char* run_cwd,
                               const char* channel_dir,
                               int app_argc,
                               char** app_argv) {
#ifdef _WIN32
  if (channel_dir && channel_dir[0]) setenv(RAE_HOT_RELOAD_DIR_ENV, channel_dir, 1);
  const char* child_stdlib = compiler_stdlib_dir();
  if (child_stdlib && child_stdlib[0]) setenv("RAE_STDLIB", child_stdlib, 0);
  package_assets_export();
  const char** app_arguments = app_argument_list(bin_path, app_argc, app_argv);
  pid_t pid = app_arguments ? rae_win_spawn(app_arguments, run_cwd && run_cwd[0] ? run_cwd : NULL) : -1;
  free(app_arguments);
  if (pid < 0) fprintf(stderr, "rae watch: could not start %s (%s)\n", bin_path, strerror(errno));
  return pid;
#else
  pid_t pid = fork();
  if (pid < 0) {
    fprintf(stderr, "rae watch: fork failed (%s)\n", strerror(errno));
    return -1;
  }
  if (pid == 0) {
    // The channel dir is absolute precisely because of the chdir below.
    if (channel_dir && channel_dir[0]) setenv(RAE_HOT_RELOAD_DIR_ENV, channel_dir, 1);
    /* #935: same toolchain-stdlib hand-off as run_compiled_file. */
    {
      const char* stdlib = compiler_stdlib_dir();
      if (stdlib && stdlib[0]) setenv("RAE_STDLIB", stdlib, 0);
    package_assets_export();
    }
    // Run with cwd = lib-root so root-relative asset paths resolve (same as
    // `rae run` and the devtools). bin_path is absolute, so this is safe.
    if (run_cwd && run_cwd[0]) { if (chdir(run_cwd) != 0) { /* best effort */ } }
    /* #995: the program arguments after `--` ride along on every restart. */
    char** child_argv = calloc((size_t)app_argc + 2, sizeof(char*));
    if (!child_argv) _exit(127);
    child_argv[0] = (char*)bin_path;
    for (int i = 0; i < app_argc; i++) child_argv[i + 1] = app_argv[i];
    child_argv[app_argc + 1] = NULL;
    execv(bin_path, child_argv);
    fprintf(stderr, "rae watch: execv(%s) failed (%s)\n", bin_path, strerror(errno));
    _exit(127);
  }
  return pid;
#endif
}

// Monotonic wall clock in milliseconds. Used for the health window
// (whether a freshly-spawned child has survived long enough to
// promote its build to last-known-good).
static long long watch_now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (long long)tv.tv_sec * 1000 + (long long)tv.tv_usec / 1000;
}

// Wrapper around `kill child + waitpid` with a grace period. SIGTERM
// first, escalate to SIGKILL if the child doesn't go within `grace_ms`.
static void watch_kill_child(pid_t pid, int grace_ms) {
  if (pid <= 0) return;
  kill(pid, SIGTERM);
  if (!watch_wait_for_exit(pid, grace_ms, NULL)) {
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
  }
}

// Build the entry into a fresh per-build directory `.rae/build/build-N/`.
// On success the binary lives at `<dir>/app`. The C output sits next to it
// so failures are inspectable. Returns true on full success (emit + link).
static bool watch_build_into_dir(const char* entry,
                                 const char* project_root,
                                 const char* build_dir,
                                 char out_bin_path[PATH_MAX],
                                 int profile) {
  if (!ensure_directory_p(build_dir)) return false;
  char c_path[PATH_MAX];
  snprintf(c_path, sizeof(c_path), "%s/app.c", build_dir);
  snprintf(out_bin_path, PATH_MAX, "%s/app", build_dir);

  if (!watch_subprocess_emit_c(entry, project_root, c_path)) return false;
  // SDL3 / wgpu-native are NOT bundled, so we only link them when
  // the program actually imports them — read from the `.deps` sidecar the emit
  // subprocess wrote (build_c_backend_output's import detection). This is what
  // lets `rae watch` build SDL3 / WebGPU examples (e.g. example 53).
  bool uses_sdl3 = false;
  bool uses_webgpu = false;
  {
    char deps_path[PATH_MAX];
    snprintf(deps_path, sizeof(deps_path), "%s.deps", c_path);
    FILE* df = fopen(deps_path, "r");
    if (df) {
      char line[256];
      if (fgets(line, sizeof(line), df)) {
        if (strstr(line, "sdl3")) uses_sdl3 = true;
        if (strstr(line, "webgpu")) uses_webgpu = true;
      }
      fclose(df);
    }
  }
  if (!gcc_link_c_to_binary(entry, c_path, out_bin_path, uses_sdl3, uses_webgpu, profile)) return false;
  return true;
}

static int run_watch_supervisor(const RunOptions* run_opts, const char* project_root) {
  const char* entry = run_opts->input_path;
  // Child apps run with cwd = lib-root so root-relative asset paths resolve
  // (zero-config folder mode only). The supervisor itself stays in the cwd, so
  // .rae/build stays in the folder.
  char lib_root[PATH_MAX] = {0};
  if (run_opts->zero_config) find_lib_root(project_root, lib_root, sizeof(lib_root));

  // Absolute path to cwd: the channel and build dirs hang off it, and the
  // child chdir()s away before it reads them.
  char cwd_abs[PATH_MAX];
  if (!getcwd(cwd_abs, sizeof(cwd_abs))) {
    snprintf(cwd_abs, sizeof(cwd_abs), ".");
  }

  // This supervisor's private hot-reload channel (see watch_channel_id).
  char channel_id[128];
  watch_channel_id(project_root, entry, channel_id, sizeof(channel_id));
  char dotrae[PATH_MAX];
  snprintf(dotrae, sizeof(dotrae), "%s/.rae/apps/%s", cwd_abs, channel_id);
  char channel_build_root[PATH_MAX];
  snprintf(channel_build_root, sizeof(channel_build_root), "%s/build", dotrae);
  if (!ensure_directory_p(channel_build_root)) {
    fprintf(stderr, "rae watch: could not create %s directory\n", channel_build_root);
    return 1;
  }

  // Watch-root: the project root if we found one, otherwise the entry's
  // directory. Source discovery globs recursively under here.
  char watch_root[PATH_MAX];
  if (project_root && project_root[0]) {
    snprintf(watch_root, sizeof(watch_root), "%s", project_root);
  } else {
    snprintf(watch_root, sizeof(watch_root), "%s", entry);
    char* slash = strrchr(watch_root, '/');
    if (slash) *slash = '\0'; else snprintf(watch_root, sizeof(watch_root), ".");
  }

  // ---- Initial build ----
  long long build_seq = 0;
  char current_bin[PATH_MAX] = {0};
  char previous_bin[PATH_MAX] = {0};   // last-known-good (compiled-mode only)
  char build_id[64] = "b0";

  printf("rae watch: target=%s entry=%s\n",
         "compiled", entry);
  fflush(stdout);

  {
    build_seq = 1;
    snprintf(build_id, sizeof(build_id), "b%lld", build_seq);
    char build_dir[PATH_MAX];
    snprintf(build_dir, sizeof(build_dir), "%s/build-%lld", channel_build_root, build_seq);
    printf("rae watch: building %s (%s) ...\n", entry, build_id);
    fflush(stdout);
    if (!watch_build_into_dir(entry, project_root, build_dir, current_bin, run_opts->profile)) {
      fprintf(stderr, "rae watch: initial build failed\n");
      watch_write_build_status(dotrae, false, "initial build failed");
      return 1;
    }
    watch_write_build_status(dotrae, true, build_id);
  }

  // ---- Source-set watcher ----
  WatchSources sources;
  watch_sources_init(&sources);
  watch_collect_rae_sources(watch_root, &sources, 0);
  watch_collect_companion_libs(watch_root, &sources);
  char last_build_dir[PATH_MAX];
  snprintf(last_build_dir, sizeof(last_build_dir), "%s/build-%lld", channel_build_root, build_seq);
  watch_collect_shader_parts(last_build_dir, &sources);
  WatchState ws;
  watch_state_init(&ws, entry);
  watch_state_apply_sources(&ws, &sources);

  // ---- Signal handlers ----
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = watch_sigint_handler;
  // Intentionally NOT SA_RESTART: we want the sleep / waitpid in
  // the supervisor loop to return EINTR on signal so g_watch_stop
  // is checked promptly. With SA_RESTART, a SIGTERM arriving
  // during the 150 ms sleep gets swallowed until the sleep
  // naturally completes — which made the devtools Stop button
  // appear to do nothing for up to a frame at a time, and could
  // hang indefinitely if the loop happened to be in a longer
  // wait (waitpid grace window).
  sa.sa_flags = 0;
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
  // SIGHUP is sent when a controlling terminal closes — or when the
  // devtools server process that owns our pseudo-tty / pipe dies.
  // Treat it the same as SIGTERM so a devtools restart cleanly takes
  // us with it instead of orphaning us under launchd.
  sigaction(SIGHUP, &sa, NULL);

  // ---- Spawn first child + arm health window ----
  /* Name the program for the child, as run_compiled_file does: the crash
   * handler's report and the app icon (lib/Gpu2dWindowIcon programIconPath,
   * appIcon.png beside the entry) read RAE_PROGRAM. Absolute, because the
   * child chdir()s to lib_root first; every restart inherits it. */
  {
    char entry_abs[PATH_MAX];
    if (realpath(entry, entry_abs)) setenv("RAE_PROGRAM", entry_abs, 1);
    else setenv("RAE_PROGRAM", entry, 1);
    setenv("RAE_VERSION", RAE_VERSION_BASE, 1);
  }
  pid_t child = watch_spawn_child(current_bin, lib_root, dotrae, run_opts->app_argc, run_opts->app_argv);
  if (child < 0) {
    watch_state_free(&ws);
    return 1;
  }
  watch_announce_app_start(entry);
  long long spawn_t = watch_now_ms();
  // Health window: if the child dies non-zero within this many ms of
  // spawn, treat the build as bad and (compiled only) fall back to
  // the previous-good binary.
  const long long HEALTH_MS = 2000;
  long long health_until = spawn_t + HEALTH_MS;
  bool current_promoted = false;  // becomes true once child survives window
  // Crash-resilience: rather than shutting the supervisor down when the app
  // crashes, wait RETRY_MS then rebuild + rerun, forever, until the user stops
  // the watch (Ctrl-C). retry_at != 0 means "an app crashed; rebuild + respawn
  // at this time". A source change during the wait retries immediately.
  const long long RETRY_MS = 60000;
  long long retry_at = 0;

  printf("rae watch: pid=%d running %s\n",
         (int)child, current_bin);
  fflush(stdout);

  while (!g_watch_stop) {
    sys_sleep_ms(150);

    // ---- Reap child if it exited on its own ----
    if (child > 0) {
      int status = 0;
      pid_t r = waitpid(child, &status, WNOHANG);
      if (r == child) {
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        long long now = watch_now_ms();
        bool in_window = (now < health_until);
        bool bad = (code != 0);

        if (WIFEXITED(status)) {
          printf("rae watch: child exited (code %d)\n", code);
        } else if (WIFSIGNALED(status)) {
          printf("rae watch: child killed (signal %d)\n", WTERMSIG(status));
        }
        fflush(stdout);
        child = -1;

        // Phase 4: bad exit inside the health window → fall back.
        // The supervisor stays alive only in this one case (try the
        // previous-good binary instead of shutting down).
        if (in_window && bad && previous_bin[0]) {
          fprintf(stderr,
                  "rae watch: new build unhealthy; falling back to previous-good\n");
          fflush(stderr);
          watch_write_build_status(dotrae, false, "binary unhealthy; reverted");
          // Restore previous as current.
          strncpy(current_bin, previous_bin, sizeof(current_bin) - 1);
          current_bin[sizeof(current_bin) - 1] = '\0';
          previous_bin[0] = '\0';
          child = watch_spawn_child(current_bin, lib_root, dotrae, run_opts->app_argc, run_opts->app_argv);
          if (child < 0) break;
          watch_announce_app_start(entry);
          spawn_t = watch_now_ms();
          health_until = spawn_t + HEALTH_MS;
          current_promoted = true;   // previous was already good
          printf("rae watch: pid=%d running fallback %s\n", (int)child, current_bin);
          fflush(stdout);
          continue;
        }

        // A crash the fallback above could not handle (post-window, or no
        // previous-good to revert to): do NOT shut the supervisor down.
        // Schedule a rebuild-and-retry after RETRY_MS so a running dev loop
        // survives a crash — edit a source to retry sooner, or press Ctrl-C
        // to stop the watch. (Only reached on unsolicited death; source-change
        // rebuilds reap their own child elsewhere.)
        if (bad) {
          retry_at = watch_now_ms() + RETRY_MS;
          printf("rae watch: app crashed — will rebuild and retry in %llds "
                 "(edit a source to retry sooner, Ctrl-C to stop)\n",
                 (long long)(RETRY_MS / 1000));
          fflush(stdout);
          watch_write_build_status(dotrae, false, "app crashed; will retry");
          continue;
        }

        // Clean exit (code 0). Past the health window it means the user closed
        // the app window — we're done. Inside the window it is a short-lived
        // CLI (e.g. 01_hello prints and returns 0): keep monitoring sources and
        // re-run on edit rather than shutting down.
        if (!in_window) {
          printf("rae watch: child exited cleanly, shutting down supervisor\n");
          fflush(stdout);
          g_watch_stop = 1;
          continue;
        }

        // Clean (or unfallable-back) exit INSIDE the health window:
        // short-running CLI pattern — `01_hello` prints something
        // and returns 0 in well under 2 s. The user asked for
        // `rae watch` to keep monitoring sources and re-run on
        // edit, so don't shut down here; idle until a source change
        // triggers the next build.
      } else if (!current_promoted && watch_now_ms() >= health_until) {
        // Child survived the window → promote.
        current_promoted = true;
      }
    }

    // A scheduled crash-retry fires like a source change: rebuild + respawn.
    bool force_retry = (child < 0 && retry_at != 0 && watch_now_ms() >= retry_at);
    const char* changed = watch_state_poll_change(&ws);
    if (!changed && !force_retry) continue;

    if (changed) {
      printf("rae watch: change in %s, rebuilding ...\n", changed);
    } else {
      printf("rae watch: retrying after crash — rebuilding ...\n");
    }
    fflush(stdout);

    // Refresh the watched-source set every cycle: a new file might
    // have appeared even on a failed build.
    WatchSources new_sources;
    watch_sources_init(&new_sources);
    watch_collect_rae_sources(watch_root, &new_sources, 0);
    watch_collect_companion_libs(watch_root, &new_sources);
    watch_collect_shader_parts(last_build_dir, &new_sources);
    watch_state_apply_sources(&ws, &new_sources);

    char new_bin[PATH_MAX] = {0};
    {
      build_seq += 1;
      snprintf(build_id, sizeof(build_id), "b%lld", build_seq);
      char build_dir[PATH_MAX];
      snprintf(build_dir, sizeof(build_dir),
               "%s/build-%lld", channel_build_root, build_seq);

      bool rebuilt = watch_build_into_dir(entry, project_root, build_dir, new_bin, run_opts->profile);
      watch_state_absorb_formatted(&ws, build_dir);
      if (rebuilt) {
        /* A rebuilt program may compose new shader parts: watch them now. */
        snprintf(last_build_dir, sizeof(last_build_dir), "%s", build_dir);
        WatchSources with_parts;
        watch_sources_init(&with_parts);
        watch_collect_rae_sources(watch_root, &with_parts, 0);
        watch_collect_companion_libs(watch_root, &with_parts);
        watch_collect_shader_parts(last_build_dir, &with_parts);
        watch_state_apply_sources(&ws, &with_parts);
      }
      if (!rebuilt) {
        char msg[128];
        snprintf(msg, sizeof(msg), "build %s failed", build_id);
        if (child < 0) {
          // No app running (it crashed): the build that would have relaunched
          // it failed too, so wait another RETRY_MS and try again.
          retry_at = watch_now_ms() + RETRY_MS;
          fprintf(stderr, "rae watch: build failed — retrying in %llds "
                  "(edit a source to retry sooner, Ctrl-C to stop)\n",
                  (long long)(RETRY_MS / 1000));
        } else {
          fprintf(stderr, "rae watch: build failed; keeping running app\n");
        }
        fflush(stderr);
        watch_write_build_status(dotrae, false, msg);
        continue;
      }
      watch_write_build_status(dotrae, true, build_id);
    }

    // Tell the running child to save state and exit.
    if (child > 0) {
      watch_write_reload_signal(dotrae, "reload", build_id);
      int wait_status = 0;
      if (!watch_wait_for_exit(child, 2000, &wait_status)) {
        fprintf(stderr, "rae watch: child didn't exit in 2s, forcing\n");
        fflush(stderr);
        watch_kill_child(child, 300);
      }
      child = -1;
    }

    // Promote the previously-running binary to last-known-good (if it
    // survived its own health window). The new bin becomes current.
    {
      if (current_promoted && current_bin[0]) {
        strncpy(previous_bin, current_bin, sizeof(previous_bin) - 1);
        previous_bin[sizeof(previous_bin) - 1] = '\0';
      }
      strncpy(current_bin, new_bin, sizeof(current_bin) - 1);
      current_bin[sizeof(current_bin) - 1] = '\0';
    }

    // Spawn the new child.
    child = watch_spawn_child(current_bin, lib_root, dotrae, run_opts->app_argc, run_opts->app_argv);
    if (child < 0) break;
    watch_announce_app_start(entry);
    spawn_t = watch_now_ms();
    health_until = spawn_t + HEALTH_MS;
    current_promoted = false;
    retry_at = 0;   // running again — clear any pending crash-retry
    printf("rae watch: pid=%d running new build (%s)\n", (int)child, build_id);
    fflush(stdout);
  }

  printf("rae watch: shutting down\n");
  fflush(stdout);
  watch_kill_child(child, 1000);

  watch_state_free(&ws);
  // _exit (not return / not exit) so no atexit handler can keep
  // the supervisor alive past this point. The OS reclaims any
  // remaining state. Without this, a hung atexit handler in the
  // shared rae_runtime would leave the supervisor visible to ps
  // but unkillable via the devtools Stop button.
  fflush(stdout);
  fflush(stderr);
  _exit(0);
}

/* ---- Toolchain requirement check (#931, docs/versioning-and-toolchain.md §2) ---- */

static RaeSemver compiler_semver(void) {
  RaeSemver v = {0, 0, 0};
  rae_semver_parse(RAE_VERSION_BASE, &v);
  return v;
}

/* Scan `dir` (non-recursively) for a single `*.raepack`; on success copy its
 * full path into `out` (size PATH_MAX) and return true. */
static bool dir_has_raepack(const char* dir, char* out) {
  if (!dir) return false;
  DIR* handle = opendir(dir);
  if (!handle) return false;
  bool found = false;
  struct dirent* entry;
  while ((entry = readdir(handle)) != NULL) {
    const char* name = entry->d_name;
    size_t len = strlen(name);
    if (len > 8 && strcmp(name + len - 8, ".raepack") == 0) {
      snprintf(out, PATH_MAX, "%s/%s", dir, name);
      found = true;
      break;
    }
  }
  closedir(handle);
  return found;
}

/* The project's pack lives next to its entry (examples) or in the project
 * root (a `rae init` project, whose entry is under src/). Look in both. */
static bool find_project_pack(const char* entry_path, const char* project_root,
                              char* out) {
  if (entry_path) {
    char entry_dir[PATH_MAX];
    strncpy(entry_dir, entry_path, sizeof(entry_dir) - 1);
    entry_dir[sizeof(entry_dir) - 1] = '\0';
    char* slash = strrchr(entry_dir, '/');
    if (slash) *slash = '\0';
    else strcpy(entry_dir, ".");
    if (dir_has_raepack(entry_dir, out)) return true;
    if (project_root && strcmp(project_root, entry_dir) != 0 &&
        dir_has_raepack(project_root, out)) {
      return true;
    }
    return false;
  }
  return project_root && dir_has_raepack(project_root, out);
}


/* The pack target this build takes (pack_target_select): its entry when the command gave none,
 * and the pack's folder as the project root when the target's sources narrow the build and no
 * --project was given */
static bool apply_pack_target(const char** entry, const char** root, const char* project_flag) {
  char pack_path[PATH_MAX];
  const char* search_root = (*root && (*root)[0]) ? *root : ".";
  bool found = find_project_pack(*entry, search_root, pack_path);
  if (!found && !*entry) found = dir_has_raepack(".", pack_path);
  if (!pack_target_select(found ? pack_path : NULL, g_pack_target_name)) return false;
  if (!*entry) {
    if (!g_pack_target.has_entry) {
      fprintf(stderr, "error: target '%s' has no entry, and the command names no file\n",
              g_pack_target_name ? g_pack_target_name : g_pack_target.id);
      return false;
    }
    *entry = g_pack_target.entry;
  }
  if (g_pack_target.narrow && !project_flag) {
    *root = g_pack_target.pack_dir;
    s_explicit_project_root = true;
  }
  return true;
}

/* The project pack's meta into g_pack_name / g_pack_version (both "" when
 * there is no pack or it has no meta): the same pack the toolchain check
 * reads, parsed quietly */
static void load_pack_meta(const char* entry_path, const char* project_root) {
  g_pack_name[0] = '\0';
  g_pack_version[0] = '\0';
  g_web_shared_memory = false;
  char pack_path[PATH_MAX];
  if (!find_project_pack(entry_path, project_root, pack_path)) return;
  RaePack pack;
  diag_set_quiet(true);
  bool parsed = raepack_parse_file(pack_path, &pack, false);
  diag_set_quiet(false);
  if (!parsed) return;
  snprintf(g_pack_name, sizeof g_pack_name, "%.*s", (int)pack.meta_name.len,
           pack.meta_name.data ? pack.meta_name.data : "");
  snprintf(g_pack_version, sizeof g_pack_version, "%.*s", (int)pack.meta_version.len,
           pack.meta_version.data ? pack.meta_version.data : "");
  g_web_shared_memory = pack.web_shared_memory;
  raepack_free(&pack);
}

static bool git_capture(const char* root, const char* args, char* out, size_t out_len);
static bool rae_checkout_root(char* out, size_t out_len);

/* Is this compiler the one the pin names: the version, and the commit when it gives
 * one, else the version's own tagged commit. `strict` also refuses a dirty build. */
static bool toolchain_pin_matches(const char* version, const char* commit, bool strict) {
  RaeSemver pinned;
  if (!rae_version_exact(version, &pinned)) return false;
  if (rae_semver_compare(pinned, compiler_semver()) != 0) return false;
  if (strict && RAE_GIT_DIRTY) return false;
  if (!commit || !commit[0]) return RAE_IS_RELEASE;
  size_t shorter = strlen(commit) < strlen(RAE_GIT_COMMIT) ? strlen(commit) : strlen(RAE_GIT_COMMIT);
  return shorter >= 7 && strncmp(commit, RAE_GIT_COMMIT, shorter) == 0;
}

/* The pack's `rae: { version, commit? }` against this compiler (docs/toolchain-and-
 * packages-decision.md section 5). True to go on with the build. */
static bool toolchain_check_pin(const char* version, const char* commit, const char* pack_path,
                                bool strict) {
  RaeSemver pinned;
  if (!rae_version_exact(version, &pinned)) {
    fprintf(stderr,
            "error: %s says rae version \"%s\", but a pin is one exact version, like \"%s\".\n"
            "       Write it, or run: rae fetch (which writes this compiler's own)\n",
            pack_path, version, RAE_VERSION_BASE);
    return false;
  }
  /* A commit that holds another version: the pin itself is wrong, whichever compiler runs */
  if (commit[0]) {
    char root[PATH_MAX];
    if (rae_checkout_root(root, sizeof(root))) {
      char args[160];
      char at_commit[64];
      snprintf(args, sizeof(args), "show \"%s:compiler/VERSION\"", commit);
      bool have_version = git_capture(root, args, at_commit, sizeof(at_commit));
      /* This compiler's own commit with its tree changed: its version may be a bump not
       * committed yet, so what counts is the version it was built with */
      size_t own_len = strlen(RAE_GIT_COMMIT) < strlen(commit) ? strlen(RAE_GIT_COMMIT) : strlen(commit);
      if (RAE_GIT_DIRTY && own_len >= 7 && strncmp(commit, RAE_GIT_COMMIT, own_len) == 0) {
        snprintf(at_commit, sizeof(at_commit), "%s", RAE_VERSION_BASE);
        have_version = true;
      }
      if (have_version && strcmp(at_commit, version) != 0) {
        fprintf(stderr,
                "error: %s pins Rae %s at commit %s, but the compiler/VERSION of that commit is %s\n",
                pack_path, version, commit, at_commit);
        return false;
      }
    }
  }
  char own[160];
  build_compiler_version_string(own, sizeof(own));
  const char* override_root = getenv("RAE_ROOT");
  if (!strict && override_root && override_root[0]) {
    fprintf(stderr, "note: RAE_ROOT is set, so this build uses Rae %s (%s); %s pins Rae %s%s%s\n",
            own, RAE_GIT_COMMIT, pack_path, version, commit[0] ? " at " : "", commit);
    return true;
  }
  if (toolchain_pin_matches(version, commit, strict)) return true;
  fprintf(stderr,
          "error: %s pins Rae %s%s%s; this compiler is %s (%s).\n"
          "       Build with ./rae, which runs the pinned one, or set RAE_ROOT=<a Rae checkout> for one\n"
          "       command to use that one\n"
          "       (RAE_TOOLCHAIN_CHECK=off skips this check).\n",
          pack_path, version, commit[0] ? " at " : "", commit, own, RAE_GIT_COMMIT);
  return false;
}

/* The compiler the project's dependencies are checked against: its exact pin, else this one */
static void deps_set_project_compiler(const RaePack* pack) {
  char pinned[64] = {0};
  RaeSemver parsed;
  if (pack->rae_version.len > 0 && pack->rae_version.len < sizeof(pinned)) {
    memcpy(pinned, pack->rae_version.data, pack->rae_version.len);
  }
  rae_deps_set_compiler_version(rae_version_exact(pinned, &parsed) ? pinned : RAE_VERSION_BASE);
}

/* The checks before the format preflight: the pack's pin against this compiler, and its
 * dependencies. Returns true to let the build proceed, false to abort it. `entry_path`
 * may be NULL (zero-config with no discoverable entry): then only `project_root` is
 * searched. A build only reads the pack, and never writes it. */
static bool toolchain_check(const char* entry_path, const char* project_root,
                            int argc, char** argv) {
  bool strict = false;
  for (int i = 0; i < argc; ++i) {
    if (strcmp(argv[i], "--") == 0) break;  /* #995: program args follow */
    if (strcmp(argv[i], "--check-toolchain") == 0) strict = true;
  }
  /* The env override skips the (non-strict) check entirely; --check-toolchain
   * is the CI form that cannot be silenced this way. */
  const char* env = getenv("RAE_TOOLCHAIN_CHECK");
  bool disabled_by_env = env && (strcmp(env, "off") == 0 || strcmp(env, "0") == 0);
  bool skip_version_check = disabled_by_env && !strict;

  char pack_path[PATH_MAX];
  if (!find_project_pack(entry_path, project_root, pack_path)) {
    return true;  /* zero-config project: no pack, no check (packages doc #6) */
  }

  RaePack pack;
  /* Parse non-strict and quiet: a partial project pack does not fail the build
   * (only the strict form does), and `rae pack` is where its errors are listed.
   * But the build goes on with no toolchain check and no dependencies, which it
   * has to say. */
  diag_set_quiet(true);
  bool parsed = raepack_parse_file(pack_path, &pack, false);
  diag_set_quiet(false);
  if (!parsed) {
    fprintf(stderr,
            "%s: %s does not parse, so this build has no toolchain check and no "
            "dependencies from it. Run: rae pack %s\n",
            strict ? "error" : "warning", pack_path, pack_path);
    return !strict;
  }
  char pack_dir[PATH_MAX];
  snprintf(pack_dir, sizeof(pack_dir), "%s", pack_path);
  char* dir_slash = strrchr(pack_dir, '/');
  if (dir_slash) *dir_slash = '\0'; else strcpy(pack_dir, ".");

  char lock_path[PATH_MAX + 16];
  snprintf(lock_path, sizeof(lock_path), "%s/rae.lock", pack_dir);
  if (file_exists(lock_path)) {
    fprintf(stderr, "note: %s is no longer read: the pack holds the pins now. "
                    "Run 'rae fetch' to move them there; it deletes the lock\n", lock_path);
  }
  if (!skip_version_check && pack.rae_version.len > 0) {
    char* version = str_to_cstr(pack.rae_version);
    char* commit = str_to_cstr(pack.rae_commit);
    bool pin_ok = toolchain_check_pin(version, commit ? commit : "", pack_path, strict) &&
                  rae_toolchain_repo_agrees(pack_path, version, commit ? commit : "");
    free(version);
    free(commit);
    if (!pin_ok) {
      raepack_free(&pack);
      return false;
    }
  }
  /* Dependencies resolve regardless of the version check: a build with
   * RAE_TOOLCHAIN_CHECK=off still needs its imports. */
  if (pack.deps != NULL) {
    deps_set_project_compiler(&pack);
    if (!rae_deps_resolve(&pack, pack_dir)) {
      raepack_free(&pack);
      return false;
    }
    rae_deps_note_unpinned(stderr);
  }
  raepack_free(&pack);
  return true;
}

static int run_command(const char* cmd, int argc, char** argv) {
  size_t file_size = 0;
  char* source = NULL;
  Arena* arena = NULL;
  const char* file_path = NULL;
  bool is_format = (strcmp(cmd, "format") == 0);
  bool is_run = (strcmp(cmd, "run") == 0);
  bool is_build = (strcmp(cmd, "build") == 0);
  bool is_pack = (strcmp(cmd, "pack") == 0);
  bool is_watch = (strcmp(cmd, "watch") == 0);

  const char* project_root = NULL;
  char project_path[PATH_MAX];

  if (is_run || is_build || is_watch) {
      const char* input_path = NULL;
      if (is_run || is_watch) {
          RunOptions run_opts;
          if (parse_run_args(argc, argv, &run_opts)) input_path = run_opts.input_path;
      } else {
          BuildOptions build_opts;
          if (parse_build_args(argc, argv, &build_opts)) input_path = build_opts.entry_path;
      }

      if (input_path) {
          char abs_input[PATH_MAX];
          if (realpath(input_path, abs_input)) {
              strncpy(project_path, abs_input, sizeof(project_path) - 1);
              project_path[sizeof(project_path) - 1] = '\0';
              char* slash = strrchr(project_path, '/');
              if (slash) *slash = '\0';
              else strcpy(project_path, ".");

              // The project is the entry file's folder (or --project): never
              // the folder above that happens to hold lib/. Climbing there
              // made a project's own modules repo-relative, so a package-path
              // open of one of them (`open alpha/Values`) missed; lib/ is
              // found through the toolchain like any project's.
              project_root = project_path;
          }
      }
  }

  if (is_format) {
    return rae_format_cli(argc, argv);
  } else if (strcmp(cmd, "lex") == 0 || strcmp(cmd, "parse") == 0) {
    if (argc < 1) {
      fprintf(stderr, "error: %s command requires a file argument\n", cmd);
      print_usage(cmd);
      return 1;
    }
    file_path = argv[0];
                    } else if (is_run) {
                      RunOptions run_opts;
                      if (!parse_run_args(argc, argv, &run_opts)) {
                        print_usage(cmd);
                        return 1;
                      }
                      
                      s_explicit_project_root = (run_opts.project_path != NULL);
                      const char* final_root = run_opts.project_path ? run_opts.project_path : project_root;
                      if (!final_root) final_root = ".";
                      if (!apply_pack_target(&run_opts.input_path, &final_root, run_opts.project_path)) {
                        return 1;
                      }

                      load_pack_meta(run_opts.input_path, final_root);
                      if (!toolchain_check(run_opts.input_path, final_root, argc, argv)) {
                        return 1;
                      }

                      RunOptions adjusted_opts = run_opts;
                      return run_compiled_file(&adjusted_opts, final_root);
              } else if (is_watch) {
                      RunOptions run_opts;
                      if (!parse_run_args(argc, argv, &run_opts)) {
                        print_usage(cmd);
                        return 1;
                      }
                      s_explicit_project_root = (run_opts.project_path != NULL);
                      const char* final_root = run_opts.project_path ? run_opts.project_path : project_root;
                      if (!final_root) final_root = ".";
                      if (!apply_pack_target(&run_opts.input_path, &final_root, run_opts.project_path)) {
                        return 1;
                      }
                      load_pack_meta(run_opts.input_path, final_root);
                      if (!toolchain_check(run_opts.input_path, final_root, argc, argv)) {
                        return 1;
                      }
                      return run_watch_supervisor(&run_opts, final_root);
              } else if (is_pack) {    PackOptions pack_opts;
    if (!parse_pack_args(argc, argv, &pack_opts)) {
      print_usage(cmd);
      return 1;
    }
    return run_raepack_file(&pack_opts);
  } else if (is_build) {
    BuildOptions build_opts;
    if (!parse_build_args(argc, argv, &build_opts)) {
      print_usage(cmd);
      return 1;
    }
    s_explicit_project_root = (build_opts.project_path != NULL);
    const char* final_root = build_opts.project_path ? build_opts.project_path : project_root;
    if (!apply_pack_target(&build_opts.entry_path, &final_root, build_opts.project_path)) {
      return 1;
    }
    if (!file_exists(build_opts.entry_path)) {
      fprintf(stderr, "error: entry file '%s' not found\n", build_opts.entry_path);
      return 1;
    }

    if (final_root && !directory_exists(final_root)) {
      fprintf(stderr, "error: project path '%s' not found or not a directory\n", final_root);
      return 1;
    }

    load_pack_meta(build_opts.entry_path, final_root);
    if (!toolchain_check(build_opts.entry_path, final_root, argc, argv)) {
      return 1;
    }

    /* --check-targets: one check-only build per real target, each its own
     * load + `when` resolution + sema, then one line per target */
    if (g_check_targets) {
      /* The compiler keeps state between builds in one process, so each
       * target is its own `rae build --target-os … --target-arch …` child */
      size_t count = sizeof k_check_targets / sizeof *k_check_targets;
      size_t failed = 0;
      const char* self = g_rae_executable_path[0] ? g_rae_executable_path : "rae";
      for (size_t t = 0; t < count; t++) {
        fflush(stdout);
        fflush(stderr);
        const char* child_argv[12];
        int n = 0;
        child_argv[n++] = self;
        child_argv[n++] = "build";
        child_argv[n++] = "--quiet-check";
        child_argv[n++] = "--target-os";
        child_argv[n++] = k_check_targets[t].os;
        child_argv[n++] = "--target-arch";
        child_argv[n++] = k_check_targets[t].arch;
        if (build_opts.project_path) {
          child_argv[n++] = "--project";
          child_argv[n++] = build_opts.project_path;
        }
        child_argv[n++] = build_opts.entry_path;
        child_argv[n] = NULL;
#ifdef _WIN32
        pid_t pid = rae_win_spawn(child_argv, NULL);
#else
        pid_t pid = fork();
        if (pid == 0) {
          execvp(self, (char* const*)child_argv);
          _exit(127);
        }
#endif
        int status = 0;
        bool ok_target = pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        printf("%s/%s: %s\n", k_check_targets[t].os, k_check_targets[t].arch, ok_target ? "ok" : "FAILED");
        fflush(stdout);
        if (!ok_target) failed++;
      }
      if (failed) printf("checked %zu targets: %zu FAILED (their errors are above)\n", count, failed);
      else printf("checked %zu targets: all ok\n", count);
      return failed ? 1 : 0;
    }
    /* The build's target (lib/Target.rae). A wasm build is web/wasm32; a
     * native one is the host. --target-os/--target-arch that name another
     * target make a check-only build: it type-checks against that target
     * and emits nothing, since this toolchain cannot produce its binary.
     * The exception is a compiled build that writes `--emit-c` for a target
     * whose C this host's tools build (an Apple OS on macOS, through Xcode;
     * Android anywhere, through the NDK):
     * it emits that target's C, so Target says what the app runs on. */
    {
      bool module_build = build_opts.target == BUILD_TARGET_WASM || build_opts.target == BUILD_TARGET_HOSTED;
      const char* native_os = module_build ? "web" : host_target_os();
      const char* native_arch = module_build ? "wasm32" : host_target_arch();
      if ((g_target_os && strcmp(g_target_os, native_os) != 0) || (g_target_arch && strcmp(g_target_arch, native_arch) != 0))
        g_target_check_only = true;
      if (g_target_check_only && g_emit_c_written && !g_print_target && !g_quiet_check &&
          build_opts.target == BUILD_TARGET_COMPILED && g_target_os && host_builds_target_c(g_target_os))
        g_target_check_only = false;
      /* --check-targets' children are check-only, the host's included */
      if (g_quiet_check) g_target_check_only = true;
      if (!g_target_os) g_target_os = native_os;
      if (!g_target_arch) g_target_arch = native_arch;
    }
    switch (build_opts.target) {
      case BUILD_TARGET_COMPILED: {
        if (!build_opts.emit_c) {
          /* Without --emit-c: the program itself at --out, its C compiled and linked exactly as
           * `rae run` does (gcc_link_c_to_binary: the include paths, defines and libraries of what
           * it imports), and not run. `rae toolchain update` builds a project this way to see that
           * a new Rae still builds it. */
          char temp_c[PATH_MAX];
          snprintf(temp_c, sizeof(temp_c), "%s/rae_build_%d.c", temporary_folder(), (int)getpid());
          bool p_sdl3 = false, p_webgpu = false;
          bool emitted = build_c_backend_output(build_opts.entry_path, final_root, temp_c, build_opts.no_implicit,
                                                &p_sdl3, &p_webgpu, NULL, PROGRESS_CC);
          if (!emitted || g_target_check_only || g_print_target || g_report_waits) {
            progress_end(emitted);
            unlink(temp_c);
            return emitted ? 0 : 1;
          }
          bool linked = gcc_link_c_to_binary(build_opts.entry_path, temp_c, build_opts.out_path, p_sdl3, p_webgpu,
                                             build_opts.profile);
          progress_end(linked);
          unlink(temp_c);
          return linked ? 0 : 1;
        }
        bool b_sdl3 = false, b_webgpu = false;
        bool okc = build_c_backend_output(build_opts.entry_path,
                                          final_root,
                                          build_opts.out_path,
                                          build_opts.no_implicit,
                                          &b_sdl3,
                                          &b_webgpu,
                                          NULL,
                                          PROGRESS_EMIT);
        progress_end(okc);
        // RAE_BUILD_TIME=1: the timing line of a full build, for an emit-only
        // one (cc_ms 0). The compiler-speed measurement reads it
        // (tools/compiler-speed.sh).
        const char* build_time_env = getenv("RAE_BUILD_TIME");
        if (okc && build_time_env && strcmp(build_time_env, "1") == 0) {
          build_timing_print(build_opts.entry_path, 0);
        }
        // Record which non-toolchain-bundled libs the program imports next to
        // the emitted C, so `rae watch` (which emits via this subprocess) can
        // link SDL3 / wgpu-native rather than assuming a plain program.
        if (okc && !g_report_waits && !g_target_check_only && !g_print_target) {
          char deps_path[PATH_MAX];
          snprintf(deps_path, sizeof(deps_path), "%s.deps", build_opts.out_path);
          FILE* df = fopen(deps_path, "w");
          if (df) {
            fprintf(df, "%s %s\n",
                    b_sdl3 ? "sdl3" : "-",
                    b_webgpu ? "webgpu" : "-");
            /* The shader parts the program was composed from, one per line,
             * so `rae watch` treats a `.wgsl` edit as a source change. */
            for (size_t si = 0; si < g_last_shader_part_count; si++)
              fprintf(df, "shader %s\n", g_last_shader_parts[si]);
            fclose(df);
          }
          /* #919: the files the format preflight rewrote, one per line, so
           * `rae watch` can ignore the mtime events of its own writes. */
          char formatted_path[PATH_MAX];
          snprintf(formatted_path, sizeof(formatted_path), "%s.formatted", build_opts.out_path);
          FILE* ff = fopen(formatted_path, "w");
          if (ff) {
            for (int fi = 0; fi < rae_preflight_rewritten_count(); fi++) {
              fprintf(ff, "%s\n", rae_preflight_rewritten_path(fi));
            }
            fclose(ff);
          }
        }
        return okc ? 0 : 1;
      }
      case BUILD_TARGET_HOSTED: {
        /* A hosted guest (docs/hosted-target.md): the program's C and the Rae runtime as a WASM
         * reactor whose exports are the guest ABI (runtime_hosted.c); main runs in guestCreate
         * up to its mainLoop, whose body is guestFrame */
        char temp_c[PATH_MAX];
        snprintf(temp_c, sizeof(temp_c), "%s/rae_hosted_%d.c", temporary_folder(), (int)getpid());
        /* --emit-c: the guest's C at --out, not compiled */
        if (build_opts.emit_c) snprintf(temp_c, sizeof(temp_c), "%s", build_opts.out_path);
        char hosted_requests[1024];
        char hosted_hosts[2048];
        hosted_requests_of(build_opts.entry_path, final_root, hosted_requests, sizeof(hosted_requests),
                           hosted_hosts, sizeof(hosted_hosts));
        g_wasm_module_requests = hosted_requests;
        g_wasm_module_imports = "";
        bool h_sdl3 = false, h_webgpu = false;
        bool emitted = build_c_backend_output(build_opts.entry_path, final_root, temp_c, build_opts.no_implicit,
                                              &h_sdl3, &h_webgpu, NULL, PROGRESS_EMIT);
        progress_end(emitted);
        if (g_target_check_only || g_print_target || g_report_waits || build_opts.emit_c) return emitted ? 0 : 1;
        if (!emitted) return 1;
        char refused[PATH_MAX + 512];
        hosted_refusals(temp_c, refused, sizeof(refused));
        if (!refused[0]) hosted_raw_webgpu(final_root, refused, sizeof(refused));
        if (!refused[0] && !hosted_append_section(temp_c, hosted_hosts, build_opts.hosted_native)) {
          snprintf(refused, sizeof(refused), "cannot write the guest's section into %s", temp_c);
        }
        if (refused[0]) {
          fprintf(stderr, "error: %s\n", refused);
          unlink(temp_c);
          return 1;
        }
        /* a guest that draws: Gpu2d's canvas with WebGPU's types and no device
         * (runtime_hosted_webgpu.c), its window and input from the host (runtime_hosted_gpu2d.c) */
        char hosted_flags[PATH_MAX + 256];
        snprintf(hosted_flags, sizeof hosted_flags, "-DRAE_HOSTED_GUEST -Dmain=rae_hosted_program_main");
        if (c_output_includes(temp_c, "webgpu/wgpu.h")) {
          const char* wg = getenv("WGPU_NATIVE");
          char wg_default[PATH_MAX];
          if (!wg || !*wg) {
            const char* home = getenv("HOME"); if (!home) home = ".";
            snprintf(wg_default, sizeof wg_default, "%s/.local/wgpu-native", home);
            wg = wg_default;
          }
          snprintf(hosted_flags, sizeof hosted_flags,
                   "-DRAE_HOSTED_GUEST -Dmain=rae_hosted_program_main -DRAE_HAS_WEBGPU -I\"%s/include\"", wg);
        }
        if (build_opts.hosted_native) {
          bool linked = hosted_link_native_library(temp_c, build_opts.out_path, build_opts.profile, hosted_flags,
                                                   build_opts.hosted_native_ios);
          unlink(temp_c);
          return linked ? 0 : 1;
        }
        bool built = wasi_link_module_with(temp_c, build_opts.out_path, build_opts.profile, hosted_flags);
        unlink(temp_c);
        if (built && !wasm_module_check_imports(build_opts.out_path)) {
          unlink(build_opts.out_path);
          return 1;
        }
        if (built && build_opts.aot_cpu) built = wamrc_compile_module(build_opts.out_path, build_opts.aot_cpu);
        return built ? 0 : 1;
      }
      case BUILD_TARGET_WASM: {
        char temp_c[PATH_MAX];
        snprintf(temp_c, sizeof(temp_c), "%s/rae_wasm_%d.c", temporary_folder(), (int)getpid());
        /* A wasm target with `exports` in the project's pack builds a WASM
         * module (a WASI reactor with named exports, docs/wasm-modules.md)
         * instead of a browser program */
        char module_exports[1024] = {0};
        char module_requests[1024] = {0};
        char module_imports[1024] = {0};
        wasm_module_exports_of(build_opts.entry_path, final_root, module_exports, sizeof(module_exports),
                               module_requests, sizeof(module_requests), module_imports, sizeof(module_imports));
        if (module_exports[0]) {
          g_wasm_module_exports = module_exports;
          g_wasm_module_requests = module_requests;
          g_wasm_module_imports = module_imports;
          bool m_sdl3 = false, m_webgpu = false;
          bool emitted = build_c_backend_output(build_opts.entry_path, final_root, temp_c, build_opts.no_implicit,
                                                &m_sdl3, &m_webgpu, NULL, PROGRESS_EMIT);
          progress_end(emitted);
          if (g_target_check_only || g_print_target || g_report_waits) return emitted ? 0 : 1;
          bool built = emitted && wasi_link_module(temp_c, build_opts.out_path, build_opts.profile);
          unlink(temp_c);
          /* deny by default: every import must be one a request (or
           * `runtime`) covers, or the module is not written */
          if (built && !wasm_module_check_imports(build_opts.out_path)) {
            unlink(build_opts.out_path);
            return 1;
          }
          if (built && build_opts.aot_cpu) built = wamrc_compile_module(build_opts.out_path, build_opts.aot_cpu);
          return built ? 0 : 1;
        }
        if (build_opts.aot_cpu) {
          fprintf(stderr, "error: --aot compiles a WASM module, and this wasm target has no `exports` (docs/wasm-modules.md)\n");
          return 1;
        }
        bool b_sdl3 = false, b_webgpu = false;
        bool okc = build_c_backend_output(build_opts.entry_path,
                                          final_root,
                                          temp_c,
                                          build_opts.no_implicit,
                                          &b_sdl3,
                                          &b_webgpu,
                                          NULL,
                                          PROGRESS_EMIT);
        progress_end(okc);
        if (g_target_check_only || g_print_target || g_report_waits) return okc ? 0 : 1;
        bool linked = okc && emcc_link_c_to_web(build_opts.entry_path,
                                                temp_c,
                                                build_opts.out_path,
                                                b_sdl3,
                                                b_webgpu,
                                                build_opts.profile);
        unlink(temp_c);
        return linked ? 0 : 1;
      }
      default:
        fprintf(stderr, "error: unsupported build target\n");
        return 1;
    }
  } else {
    fprintf(stderr, "error: unknown command '%s'\n", cmd);
    print_usage(cmd);
    return 1;
  }

  source = read_file(file_path, &file_size);
  if (!source) {
    fprintf(stderr, "error: could not read file '%s'\n", file_path);
    return 1;
  }
  arena = arena_create(64 * 1024 * 1024);
  if (!arena) {
    free(source);
    diag_fatal("could not allocate arena");
  }
  TokenList tokens = lexer_tokenize(arena, file_path, source, file_size, !is_format);
  if (tokens.had_error && !is_format) {
      exit(1);
  }

  if (strcmp(cmd, "lex") == 0) {
    dump_tokens(&tokens);
  } else if (strcmp(cmd, "parse") == 0) {
    AstModule* module = parse_module(arena, file_path, tokens);
    ast_dump_module(module, stdout);
  }

  arena_destroy(arena);
  free(source);
  return diag_error_count() > 0 ? 1 : 0;
}

// Absolute path to the rae executable, captured at process start.
// The watch supervisor shells out to a fresh `rae build` subprocess for
// each rebuild so the compiler runs in a clean address space (parts of
// c_backend / mangler keep arena-backed pointers in module-level state
// that don't survive arena_destroy between in-process builds; the
// subprocess approach side-steps that bug while we work on the fix).
char g_rae_executable_path[PATH_MAX] = {0};

// ----- rae init: scaffold a Rae project in $PWD --------------------
//
// Idempotent. Every step checks whether the target already exists
// and prints "already exists, leaving alone" rather than overwriting.
// The Roboto download uses curl; if curl is missing or the host is
// offline, we report the failure and continue with the rest of the
// scaffolding so the user can drop the font in manually.

static const char* RAE_INIT_TEMPLATE_MAIN_RAE =
  "# Hello-world generated by `rae init`. Edit me, then `make run`.\n"
  "\n"
  "func main() {\n"
  "  log(\"Hello, Rae!\")\n"
  "}\n";

// Tabs in the recipe lines below are real \t — required by make. The generated
// starter is dependency-light; apps add SDL3/WebGPU flags when they import
// those platform modules.
/* #919: every new project carries the formatting section of AGENTS.md so an
 * agent working in it knows the compiler owns layout. */
static const char* RAE_INIT_TEMPLATE_AGENTS_MD =
  "# AGENTS.md — working in this Rae project\n"
  "\n"
  "## Source formatting: `rae format` owns layout\n"
  "\n"
  "Rae has ONE canonical layout and the compiler is its authority — there is no\n"
  "style configuration.\n"
  "\n"
  "- 2-space indent, 100 columns, LF, one final newline, no trailing whitespace,\n"
  "  braces on the declaration line; files are capped at 1,000 lines.\n"
  "- Function parameters and call arguments: 1-3 items may share the line if the\n"
  "  whole header/call fits in 100 columns; from FOUR items, or whenever it does\n"
  "  not fit, every item goes on its own line (two spaces deeper, no commas, `)`\n"
  "  back at the declaration's indentation). Object and collection literals and\n"
  "  enum members: the same from FIVE items. A `type` declaration is always one\n"
  "  field per line. Never hand-align, never keep personal wrapping.\n"
  "- The compiler formats FIRST: `rae run` / `rae build` / `rae watch` rewrite\n"
  "  the project's changed `.rae` files canonically (atomic, in place) before\n"
  "  compiling. `--check-format` or `RAE_FORMAT=check` refuse to write and fail\n"
  "  with the file list instead (use that in CI). A file whose canonical form\n"
  "  would exceed 1,000 lines is an error to split, never a rewrite.\n"
  "- `rae format <files|dirs>` formats in place; `--check` lists unformatted\n"
  "  files, `--stdout` prints, `--stdin --stdout` filters, `--rules --json`\n"
  "  prints the rules. `# raefmt: off` / `# raefmt: on` fence a verbatim region\n"
  "  (rare: foreign snippets, aligned tables).\n"
  "\n"
  "## Modules and names\n"
  "\n"
  "- A module is a PascalCase FILE (`Player.rae`) or a PascalCase FOLDER: every\n"
  "  `.rae` file in it and in its camelCase subfolders is ONE module, used with one\n"
  "  import and one qualifier, whatever the files are named. Any other folder is\n"
  "  camelCase and only part of a path. \"Package\" means a `.raepack` package.\n"
  "- A module that reaches the 1,000-line cap becomes a folder of the same name,\n"
  "  split by topic; its users change nothing. Never split it into a second module.\n"
  "- A file and a folder of one name in one place is an error. This program's own\n"
  "  PascalCase folders are modules too, seen with no import like every program file;\n"
  "  a camelCase folder only breaks a tie between two same-named functions.\n"
  "- Imports and qualifiers are spelled exactly as on disk, with the same upper and\n"
  "  lower case, on every system (`import Vec3`, never `import vec3`).\n"
  "- Types and modules are PascalCase; everything else (functions, values, fields,\n"
  "  enum cases, consts) is camelCase. No snake_case or SHOUTING_CASE.\n";

static const char* RAE_INIT_TEMPLATE_MAKEFILE =
  "# Generated by `rae init`. ./rae runs the Rae this project pins.\n"
  ".DEFAULT_GOAL := run\n"
  "\n"
  ".PHONY: help run watch clean\n"
  "\n"
  "help:\n"
  "\t@echo \"Targets: make / make run / make watch / make clean\"\n"
  "\n"
  "run:\n"
  "\t./rae run --target compiled --project . src/Main.rae\n"
  "\n"
  "watch:\n"
  "\t./rae watch --target compiled --project . src/Main.rae\n"
  "\n"
  "clean:\n"
  "\trm -rf build .rae\n";

// The googlefonts/roboto repo on GitHub keeps the hinted static
// Roboto-Regular cut at a stable path. google/fonts (the
// distribution mirror) moved Roboto to a variable-font layout in
// 2022 and the old static/ folder no longer resolves; this
// upstream repo still ships the classic TTF.
static const char* RAE_INIT_ROBOTO_URL =
  "https://github.com/googlefonts/roboto/raw/main/"
  "src/hinted/Roboto-Regular.ttf";

static int rae_init_ensure_dir(const char* name) {
  if (mkdir(name, 0755) == 0) {
    printf("  created %s/\n", name);
    return 0;
  }
  if (errno == EEXIST) {
    printf("  %s/ already exists, leaving alone\n", name);
    return 0;
  }
  fprintf(stderr, "  mkdir %s: %s\n", name, strerror(errno));
  return 1;
}

static int rae_init_write_if_missing(const char* path, const char* contents) {
  if (file_exists(path)) {
    printf("  %s already exists, leaving alone\n", path);
    return 0;
  }
  FILE* f = fopen(path, "w");
  if (!f) {
    fprintf(stderr, "  open %s for write: %s\n", path, strerror(errno));
    return 1;
  }
  size_t len = strlen(contents);
  size_t wrote = fwrite(contents, 1, len, f);
  fclose(f);
  if (wrote != len) {
    fprintf(stderr, "  partial write to %s\n", path);
    return 1;
  }
  printf("  created %s\n", path);
  return 0;
}

static int rae_init_download_roboto(void) {
  const char* path = "assets/Roboto-Regular.ttf";
  if (file_exists(path)) {
    printf("  %s already exists, leaving alone\n", path);
    return 0;
  }
  printf("  downloading %s from %s\n", path, RAE_INIT_ROBOTO_URL);
  // -f fail on HTTP error; -s silent progress; -S still show errors;
  // -L follow redirects (raw.githubusercontent currently doesn't redirect
  // but the flag is cheap insurance). --create-dirs covers the assets/
  // already-created case in one go.
  char cmd[1024];
  int n = snprintf(cmd, sizeof(cmd),
                   "curl -fsSL --create-dirs -o '%s' '%s'",
                   path, RAE_INIT_ROBOTO_URL);
  if (n < 0 || (size_t)n >= sizeof(cmd)) {
    fprintf(stderr, "  command line too long\n");
    return 1;
  }
  int rc = system(cmd);
  if (rc != 0) {
    fprintf(stderr,
            "  curl failed (exit %d). Skipping font; drop a TTF at\n"
            "  %s manually if you need one.\n",
            rc, path);
    // Non-fatal: the other scaffolding still proceeds. Surface the
    // failure to the caller's exit code so CI can spot it though.
    return 1;
  }
  printf("  created %s\n", path);
  return 0;
}

static RaeToolchainSelf toolchain_self(const char* root) {
  RaeToolchainSelf self = {
    .version = RAE_VERSION_BASE,
    .commit = RAE_GIT_COMMIT,
    .is_release = RAE_IS_RELEASE,
    .dirty = RAE_GIT_DIRTY,
    .root = root,
  };
  return self;
}

static int cmd_init(int argc, char** argv) {
  (void)argc; (void)argv;
  char cwd[PATH_MAX];
  if (!getcwd(cwd, sizeof(cwd))) {
    fprintf(stderr, "rae init: getcwd failed: %s\n", strerror(errno));
    return 1;
  }
  printf("rae init: scaffolding under %s\n", cwd);

  int rc = 0;
  rc |= rae_init_ensure_dir("src");
  rc |= rae_init_ensure_dir("assets");
  rc |= rae_init_write_if_missing("src/Main.rae", RAE_INIT_TEMPLATE_MAIN_RAE);
  // Font fetch is best-effort: keep going past a download failure so
  // the Makefile + src layout still get written.
  int font_rc = rae_init_download_roboto();
  rc |= rae_init_write_if_missing("Makefile", RAE_INIT_TEMPLATE_MAKEFILE);
  rc |= rae_init_write_if_missing("AGENTS.md", RAE_INIT_TEMPLATE_AGENTS_MD);
  if (!file_exists("rae")) {
    char init_root[PATH_MAX];
    bool have_init_root = rae_checkout_root(init_root, sizeof(init_root));
    RaeToolchainSelf init_self = toolchain_self(have_init_root ? init_root : NULL);
    if (rae_toolchain_write_wrapper(&init_self, ".")) printf("  created rae\n");
    else rc = 1;
  }

  // The exact Rae this project builds with: this compiler, by its version's tag when it
  // is a tagged one, else with its commit (docs/toolchain-and-packages-decision.md).
  char init_pin[128];
  if (RAE_IS_RELEASE) {
    snprintf(init_pin, sizeof(init_pin), "    version: \"%s\"\n", RAE_VERSION_BASE);
  } else {
    snprintf(init_pin, sizeof(init_pin), "    version: \"%s\"\n    commit: \"%s\"\n", RAE_VERSION_BASE,
             RAE_GIT_COMMIT);
  }
  char pack_contents[1024];
  snprintf(pack_contents, sizeof(pack_contents),
           "pack App {\n"
           "  format: \"raepack\"\n"
           "  version: 1\n"
           "  defaultTarget: compiled\n"
           "  rae: {\n"
           "%s"
           "  }\n"
           "  targets: {\n"
           "    target compiled: {\n"
           "      label: \"Compiled\"\n"
           "      entry: \"src/Main.rae\"\n"
           "      sources: {\n"
           "        source: { path: \"src\", emit: compiled }\n"
           "      }\n"
           "    }\n"
           "  }\n"
           "}\n",
           init_pin);
  rc |= rae_init_write_if_missing("App.raepack", pack_contents);

  if (rc != 0 || font_rc != 0) {
    fprintf(stderr,
            "rae init: finished with warnings — review the messages above\n");
    return 1;
  }
  printf("rae init: done\n");
  return 0;
}

/* ---- `rae toolchain` (#932, docs/versioning-and-toolchain.md §3) ---- */

/* The git checkout this compiler was built from: $RAE_ROOT when set, else the
 * parent of the stdlib dir (the binary lives at <root>/compiler/bin/rae and
 * the stdlib at <root>/lib). Returns false when it cannot be determined. */
static bool rae_checkout_root(char* out, size_t out_len) {
  const char* env = getenv("RAE_ROOT");
  if (env && env[0]) {
    char probe[PATH_MAX];
    snprintf(probe, sizeof(probe), "%s/compiler", env);
    if (directory_exists(probe)) {
      snprintf(out, out_len, "%s", env);
      return true;
    }
  }
  const char* lib = compiler_stdlib_dir();
  if (!lib) return false;
  char root[PATH_MAX];
  snprintf(root, sizeof(root), "%s", lib);
  char* slash = strrchr(root, '/');
  if (!slash || slash == root) return false;
  *slash = '\0';  /* strip trailing "/lib" -> checkout root */
  snprintf(out, out_len, "%s", root);
  return true;
}

/* Run `git -C <root> <args>` capturing stdout into `out` (newline-trimmed).
 * Returns the command's success (exit 0). */
static bool git_capture(const char* root, const char* args, char* out, size_t out_len) {
  char cmd[PATH_MAX + 256];
  snprintf(cmd, sizeof(cmd), "git -C \"%s\" %s 2>/dev/null", root, args);
  FILE* pipe = popen(cmd, "r");
  if (!pipe) return false;
  size_t n = fread(out, 1, out_len - 1, pipe);
  out[n] = '\0';
  while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
  int rc = pclose(pipe);
  return rc == 0;
}

static void toolchain_list_tags(const char* root) {
  char tags[8192];
  if (!git_capture(root,
                   "tag --list 'v[0-9]*.[0-9]*.[0-9]*' --sort=-v:refname",
                   tags, sizeof(tags)) ||
      tags[0] == '\0') {
    printf("no release tags in %s\n", root);
    return;
  }
  const char* current = RAE_IS_RELEASE ? RAE_GIT_TAG : "";
  char* saveptr = NULL;
  for (char* line = strtok_r(tags, "\n", &saveptr); line;
       line = strtok_r(NULL, "\n", &saveptr)) {
    bool is_current = current[0] && strcmp(line, current) == 0;
    printf("%s %s%s\n", is_current ? "*" : " ", line,
           is_current ? "  (current)" : "");
  }
}

static int toolchain_status(const char* root) {
  char version[160];
  build_compiler_version_string(version, sizeof(version));
  printf("rae %s (%s %s)\n", version, RAE_GIT_COMMIT, RAE_GIT_DATE);
  printf("checkout: %s\n", root ? root : "(unknown)");
  /* The shader validator `shader(files: [...])` runs at build time
   * (shader_compose.h): a build-time toolchain dependency like the C compiler. */
  const char* naga = shader_naga_path();
  printf("naga: %s\n", naga ? naga : "not found — shaders are not validated (cargo install naga-cli)");

  char cwd[PATH_MAX];
  if (!getcwd(cwd, sizeof(cwd))) return 0;
  char pack_path[PATH_MAX];
  if (!find_project_pack(NULL, cwd, pack_path) && !rae_toolchain_repo_pack(cwd, pack_path, sizeof(pack_path))) {
    printf("project: no .raepack here (zero-config; no toolchain requirement)\n");
    return 0;
  }
  RaePack pack;
  diag_set_quiet(true);
  bool parsed = raepack_parse_file(pack_path, &pack, false);
  diag_set_quiet(false);
  if (!parsed || pack.rae_version.len == 0) {
    if (parsed) raepack_free(&pack);
    printf("project: %s (no rae requirement)\n", pack_path);
    return 0;
  }
  char* req = str_to_cstr(pack.rae_version);
  char* commit = str_to_cstr(pack.rae_commit);
  RaeSemver exact;
  bool is_exact = rae_version_exact(req, &exact);
  bool ok = is_exact && toolchain_pin_matches(req, commit ? commit : "", false);
  printf("project: %s pins Rae %s%s%s\n", pack_path, req, commit && commit[0] ? " at " : "",
         commit ? commit : "");
  if (!is_exact) {
    printf("verdict: not an exact version\n");
  } else {
    /* ./rae runs `toolchain` in its tool compiler and a build in the pinned one */
    if (!ok && rae_toolchain_wrapper_runs_pin(pack_path, req, commit ? commit : "")) {
      ok = true;
    } else {
      printf("verdict: %s\n", ok ? "this compiler is that one" : "UNSATISFIED: this compiler is another one");
    }
  }
  free(req);
  free(commit);
  raepack_free(&pack);
  rae_toolchain_print_status(pack_path);
  return ok ? 0 : 1;
}

static void toolchain_usage(void) {
  fprintf(stderr,
          "usage: rae toolchain <status|pin|update|path|deps|gc|list>\n"
          "  status            this compiler, and the Rae this project pins\n"
          "  pin <version|commit|main>\n"
          "                    pin this repo's packs to it, once it builds, and write ./rae\n"
          "  update            pin the newest version, only if the project still builds:\n"
          "                    the pack's rae { check } command, else every compiled target\n"
          "  path              the folder of the toolchain this project pins\n"
          "  deps [box3d sqlite wamr wamrc ios android]\n"
          "                    build these for the pinned Rae, shared per version; alone, what is built\n"
          "  gc [--dry-run]    remove the toolchains and shared builds no project uses\n"
          "                    (toolchains come back on demand)\n"
          "  list              the release tags\n");
}

static int cmd_toolchain(int argc, char** argv) {
  char root[PATH_MAX];
  bool have_root = rae_checkout_root(root, sizeof(root));

  const char* sub = argc >= 1 ? argv[0] : "status";
  if (strcmp(sub, "status") == 0) {
    return toolchain_status(have_root ? root : NULL);
  }
  if (strcmp(sub, "list") == 0) {
    if (!have_root) {
      fprintf(stderr, "error: cannot locate the Rae checkout (set $RAE_ROOT)\n");
      return 1;
    }
    toolchain_list_tags(root);
    return 0;
  }
  if (strcmp(sub, "gc") == 0) {
    return rae_toolchain_gc(argc >= 2 && strcmp(argv[1], "--dry-run") == 0);
  }
  if (strcmp(sub, "pin") == 0 || strcmp(sub, "update") == 0 || strcmp(sub, "deps") == 0 ||
      strcmp(sub, "path") == 0) {
    char cwd[PATH_MAX];
    char pack_path[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd)) ||
        (!find_project_pack(NULL, cwd, pack_path) && !rae_toolchain_repo_pack(cwd, pack_path, sizeof(pack_path)))) {
      fprintf(stderr, "error: no .raepack here to pin\n");
      return 1;
    }
    RaeToolchainSelf self = toolchain_self(have_root ? root : NULL);
    if (strcmp(sub, "path") == 0) return rae_toolchain_path(&self, pack_path);
    if (strcmp(sub, "deps") == 0) return rae_toolchain_deps(&self, pack_path, argc - 1, argv + 1);
    if (strcmp(sub, "update") == 0) return rae_toolchain_update(&self, pack_path);
    if (argc < 2) {
      fprintf(stderr, "error: 'rae toolchain pin' needs a version, a commit or main\n");
      return 1;
    }
    return rae_toolchain_pin(&self, pack_path, argv[1]);
  }
  if (strcmp(sub, "-h") == 0 || strcmp(sub, "--help") == 0) {
    toolchain_usage();
    return 0;
  }
  fprintf(stderr, "error: unknown toolchain subcommand '%s'\n", sub);
  toolchain_usage();
  return 1;
}


/* ---- `rae add` / `fetch` / `update` / `tree` (#934, docs/versioning-and-toolchain.md §4) ---- */

/* Locate the project pack (in cwd) into `pack_path`; false with a message when
 * there is none. Also fills `pack_dir` with the directory the pack lives in. */
static bool packages_find_pack(char* pack_path, char* pack_dir) {
  char cwd[PATH_MAX];
  if (!getcwd(cwd, sizeof(cwd))) {
    fprintf(stderr, "error: getcwd failed: %s\n", strerror(errno));
    return false;
  }
  if (!find_project_pack(NULL, cwd, pack_path)) {
    fprintf(stderr, "error: no .raepack in %s — dependencies live in a pack\n", cwd);
    return false;
  }
  strncpy(pack_dir, pack_path, PATH_MAX - 1);
  pack_dir[PATH_MAX - 1] = '\0';
  char* slash = strrchr(pack_dir, '/');
  if (slash) *slash = '\0'; else strcpy(pack_dir, ".");
  return true;
}

/* Index of the `}` matching the `{` at s[open]. Returns -1 if unbalanced. */
static long matching_brace(const char* s, long open) {
  int depth = 0;
  for (long i = open; s[i]; ++i) {
    if (s[i] == '{') depth += 1;
    else if (s[i] == '}') { depth -= 1; if (depth == 0) return i; }
  }
  return -1;
}

/* Edit the pack text to add one dependency; returns a malloc'd new buffer, or
 * NULL on a structural problem (message printed). */
static char* packages_insert_dep(const char* text, const char* entry) {
  const char* deps = strstr(text, "dependencies");
  size_t entry_len = strlen(entry);
  if (deps) {
    const char* brace = strchr(deps, '{');
    if (!brace) { fprintf(stderr, "error: malformed dependencies block\n"); return NULL; }
    long open = brace - text;
    long close = matching_brace(text, open);
    if (close < 0) { fprintf(stderr, "error: unbalanced dependencies block\n"); return NULL; }
    /* Splice the entry in at the START of the closing brace's line, so that
     * brace keeps its own indentation and the new dep lines up with siblings. */
    long at = close;
    while (at > open && (text[at - 1] == ' ' || text[at - 1] == '\t')) at -= 1;
    char* out = malloc(strlen(text) + entry_len + 2);
    if (!out) return NULL;
    memcpy(out, text, at);
    out[at] = '\0';
    strcat(out, entry);
    strcat(out, text + at);
    return out;
  }
  /* No dependencies block yet: add one just before `targets` (required field). */
  const char* targets = strstr(text, "targets");
  const char* insert_at = targets ? targets : NULL;
  /* Back up to the start of the targets line so indentation is preserved. */
  if (insert_at) {
    while (insert_at > text && insert_at[-1] != '\n') insert_at -= 1;
  } else {
    fprintf(stderr, "error: pack has no targets block to anchor dependencies before\n");
    return NULL;
  }
  long at = insert_at - text;
  const char* head = "  dependencies: {\n";
  const char* tail = "  }\n";
  size_t block_len = strlen(head) + entry_len + strlen(tail);
  char* out = malloc(strlen(text) + block_len + 2);
  if (!out) return NULL;
  memcpy(out, text, at);
  out[at] = '\0';
  strcat(out, head);
  strcat(out, entry);
  strcat(out, tail);
  strcat(out, text + at);
  return out;
}

/* Write a pack's new text, only if it changed and it still parses. */
static bool pack_write_text(const char* pack_path, const char* text) {
  size_t size = 0;
  char* current = read_file(pack_path, &size);
  bool same = current && strcmp(current, text) == 0;
  free(current);
  if (same) return true;
  char temporary[PATH_MAX + 16];
  snprintf(temporary, sizeof(temporary), "%s.tmp", pack_path);
  FILE* out = fopen(temporary, "w");
  if (!out) {
    fprintf(stderr, "error: could not write %s\n", temporary);
    return false;
  }
  fputs(text, out);
  fclose(out);
  if (rename(temporary, pack_path) != 0) {
    remove(temporary);
    fprintf(stderr, "error: could not update %s\n", pack_path);
    return false;
  }
  return true;
}

/* The value of `key: "..."` in one line of the old rae.lock; "" when it has none. */
static void lock_field(const char* line, const char* key, char* out, size_t out_len) {
  char pattern[64];
  snprintf(pattern, sizeof(pattern), "%s: \"", key);
  out[0] = '\0';
  const char* at = strstr(line, pattern);
  if (!at) return;
  at += strlen(pattern);
  const char* end = strchr(at, '"');
  if (!end || (size_t)(end - at) >= out_len) return;
  memcpy(out, at, (size_t)(end - at));
  out[end - at] = '\0';
}

/* The dependency block's lines: the pack's own deps, with what resolving them found
 * when `resolved` (the version in force, its commit, the hash of its files) and with
 * the old lock's commit and hash when `lock_text` has a line for one. */
static void dep_block_lines(const RaePack* pack, bool resolved, const char* lock_text,
                            char* out, size_t out_len) {
  size_t at = (size_t)snprintf(out, out_len, "  dependencies: {\n");
  for (const RaePackDep* dep = pack->deps; dep && at < out_len; dep = dep->next) {
    char* name = str_to_cstr(dep->name);
    char* path = str_to_cstr(dep->path);
    char* git = str_to_cstr(dep->git);
    char* subdir = str_to_cstr(dep->subdir);
    char version[64] = {0};
    char commit[64] = {0};
    char hash[128] = {0};
    char rev[128] = {0};
    snprintf(version, sizeof(version), "%.*s", (int)dep->version.len, dep->version.data ? dep->version.data : "");
    snprintf(commit, sizeof(commit), "%.*s", (int)dep->commit.len, dep->commit.data ? dep->commit.data : "");
    snprintf(hash, sizeof(hash), "%.*s", (int)dep->hash.len, dep->hash.data ? dep->hash.data : "");
    snprintf(rev, sizeof(rev), "%.*s", (int)dep->rev.len, dep->rev.data ? dep->rev.data : "");
    if (lock_text && git && git[0]) {
      char prefix[160];
      snprintf(prefix, sizeof(prefix), "dep %s {", name);
      const char* line = strstr(lock_text, prefix);
      if (line) {
        char line_copy[2048];
        const char* line_end = strchr(line, '\n');
        size_t line_len = line_end ? (size_t)(line_end - line) : strlen(line);
        if (line_len >= sizeof(line_copy)) line_len = sizeof(line_copy) - 1;
        memcpy(line_copy, line, line_len);
        line_copy[line_len] = '\0';
        char found[128];
        lock_field(line_copy, "commit", found, sizeof(found));
        if (found[0] && !commit[0]) snprintf(commit, sizeof(commit), "%s", found);
        lock_field(line_copy, "hash", found, sizeof(found));
        if (found[0] && !hash[0]) snprintf(hash, sizeof(hash), "%s", found);
      }
    }
    /* An old `rev` that is a version's tag says the version */
    RaeSemver exact;
    const char* rev_version = rev[0] == 'v' ? rev + 1 : rev;
    if (!version[0] && rae_version_exact(rev_version, &exact)) {
      snprintf(version, sizeof(version), "%s", rev_version);
      rev[0] = '\0';
    }
    if (version[0]) rev[0] = '\0';
    RaeDepResolved found_dep;
    if (resolved && git && git[0] && rae_deps_resolved(name, &found_dep)) {
      snprintf(version, sizeof(version), "%s", found_dep.version);
      snprintf(commit, sizeof(commit), "%s", found_dep.commit);
      snprintf(hash, sizeof(hash), "%s", found_dep.hash);
    }
    at += (size_t)snprintf(out + at, out_len - at, "    dep %s: {\n", name);
    if (path && path[0]) at += (size_t)snprintf(out + at, out_len - at, "      path: \"%s\"\n", path);
    if (git && git[0]) at += (size_t)snprintf(out + at, out_len - at, "      git: \"%s\"\n", git);
    if (subdir && subdir[0]) at += (size_t)snprintf(out + at, out_len - at, "      subdir: \"%s\"\n", subdir);
    if (rev[0]) at += (size_t)snprintf(out + at, out_len - at, "      rev: \"%s\"\n", rev);
    if (version[0]) at += (size_t)snprintf(out + at, out_len - at, "      version: \"%s\"\n", version);
    if (commit[0]) at += (size_t)snprintf(out + at, out_len - at, "      commit: \"%s\"\n", commit);
    if (hash[0]) at += (size_t)snprintf(out + at, out_len - at, "      hash: \"%s\"\n", hash);
    at += (size_t)snprintf(out + at, out_len - at, "    }\n");
    free(name);
    free(path);
    free(git);
    free(subdir);
  }
  snprintf(out + at, out_len - at, "  }\n");
}

/* Set the pack's `rae` block to this exact pin. Returns the pack's new text (malloc'd),
 * replacing `text`, which it frees. */
static char* pack_text_with_pin(char* text, const char* version, const char* commit) {
  char block[256];
  if (commit && commit[0]) {
    snprintf(block, sizeof(block), "  rae: {\n    version: \"%s\"\n    commit: \"%s\"\n  }\n", version, commit);
  } else {
    snprintf(block, sizeof(block), "  rae: {\n    version: \"%s\"\n  }\n", version);
  }
  const char* const before[] = {"meta", "dependencies", "targets", NULL};
  char* edited = rae_pack_set_block(text, "rae", block, before);
  free(text);
  return edited;
}

/* Read an old rae.lock once into the pack, and delete it; and repair a `rae` version
 * that is not exact with this compiler's own. The pack is the one file: `rae add`,
 * `fetch` and `update` start here. A pack that does not parse is left alone. */
static bool packages_move_lock_into_pack(const char* pack_path, const char* pack_dir) {
  char lock_path[PATH_MAX + 16];
  snprintf(lock_path, sizeof(lock_path), "%s/rae.lock", pack_dir);
  size_t lock_size = 0;
  char* lock_text = file_exists(lock_path) ? read_file(lock_path, &lock_size) : NULL;

  RaePack pack;
  diag_set_quiet(true);
  bool parsed = raepack_parse_library_file(pack_path, &pack);
  diag_set_quiet(false);
  if (!parsed) {
    free(lock_text);
    return true;
  }
  size_t size = 0;
  char* text = read_file(pack_path, &size);
  if (!text) {
    fprintf(stderr, "error: could not read %s\n", pack_path);
    free(lock_text);
    raepack_free(&pack);
    return false;
  }
  char version[64] = {0};
  char commit[64] = {0};
  if (lock_text) {
    const char* line = strstr(lock_text, "toolchain {");
    if (line) {
      char line_copy[512];
      const char* line_end = strchr(line, '\n');
      size_t line_len = line_end ? (size_t)(line_end - line) : strlen(line);
      if (line_len >= sizeof(line_copy)) line_len = sizeof(line_copy) - 1;
      memcpy(line_copy, line, line_len);
      line_copy[line_len] = '\0';
      lock_field(line_copy, "version", version, sizeof(version));
      lock_field(line_copy, "commit", commit, sizeof(commit));
      /* 0.2.321-dev.602+dirty was built from version 0.2.321 */
      version[strcspn(version, "-+")] = '\0';
    }
  }
  RaeSemver exact;
  if (rae_version_exact(version, &exact) && commit[0] && strcmp(commit, "unknown") != 0) {
    text = pack_text_with_pin(text, version, commit);
  } else if (pack.rae_version.len > 0) {
    char* current = str_to_cstr(pack.rae_version);
    if (!rae_version_exact(current, &exact)) {
      text = pack_text_with_pin(text, RAE_VERSION_BASE, RAE_IS_RELEASE ? "" : RAE_GIT_COMMIT);
    }
    free(current);
  }
  if (text && lock_text && pack.deps) {
    char block[32768];
    dep_block_lines(&pack, false, lock_text, block, sizeof(block));
    const char* const before[] = {"targets", NULL};
    char* edited = rae_pack_set_block(text, "dependencies", block, before);
    free(text);
    text = edited;
  }
  raepack_free(&pack);
  bool ok = text && pack_write_text(pack_path, text);
  free(text);
  if (ok && lock_text) {
    remove(lock_path);
    printf("moved %s into %s\n", lock_path, pack_path);
  }
  free(lock_text);
  return ok;
}

static int cmd_add(int argc, char** argv) {
  const char* name = NULL;
  const char* path = NULL;
  const char* git = NULL;
  const char* version = NULL;
  const char* commit = NULL;
  const char* subdir = NULL;
  for (int i = 0; i < argc; ++i) {
    if (strcmp(argv[i], "--path") == 0 && i + 1 < argc) { path = argv[++i]; }
    else if (strcmp(argv[i], "--git") == 0 && i + 1 < argc) { git = argv[++i]; }
    else if (strcmp(argv[i], "--version") == 0 && i + 1 < argc) { version = argv[++i]; }
    else if (strcmp(argv[i], "--commit") == 0 && i + 1 < argc) { commit = argv[++i]; }
    else if (strcmp(argv[i], "--subdir") == 0 && i + 1 < argc) { subdir = argv[++i]; }
    else if (argv[i][0] == '-') { fprintf(stderr, "error: unknown add option '%s'\n", argv[i]); return 1; }
    else if (!name) { name = argv[i]; }
    else { fprintf(stderr, "error: unexpected argument '%s'\n", argv[i]); return 1; }
  }
  if (!name) { fprintf(stderr, "error: 'rae add' needs a dependency name\n"); return 1; }
  if ((path != NULL) == (git != NULL)) {
    fprintf(stderr, "error: give exactly one of --path or --git\n");
    return 1;
  }
  if ((commit || subdir) && !git) { fprintf(stderr, "error: --commit and --subdir are only valid with --git\n"); return 1; }
  if (git && !version) { fprintf(stderr, "error: a git dependency needs its exact version: --version 1.2.0\n"); return 1; }
  RaeSemver exact_version;
  if (version && !rae_version_exact(version, &exact_version)) {
    fprintf(stderr, "error: --version must be one exact version, like 1.2.0, not '%s'\n", version);
    return 1;
  }

  char pack_path[PATH_MAX], pack_dir[PATH_MAX];
  if (!packages_find_pack(pack_path, pack_dir)) return 1;
  if (!packages_move_lock_into_pack(pack_path, pack_dir)) return 1;

  /* Refuse a duplicate name up front (clearer than a post-edit parse error). */
  RaePack existing;
  diag_set_quiet(true);
  bool parsed_existing = raepack_parse_library_file(pack_path, &existing);
  diag_set_quiet(false);
  if (parsed_existing) {
    for (const RaePackDep* dep = existing.deps; dep; dep = dep->next) {
      if (str_eq_cstr(dep->name, name)) {
        fprintf(stderr, "error: dependency '%s' is already declared\n", name);
        raepack_free(&existing);
        return 1;
      }
    }
    raepack_free(&existing);
  }

  char entry[3 * PATH_MAX];
  size_t entry_at = 0;
  entry_at += (size_t)snprintf(entry + entry_at, sizeof(entry) - entry_at, "    dep %s: {\n", name);
  if (path) entry_at += (size_t)snprintf(entry + entry_at, sizeof(entry) - entry_at, "      path: \"%s\"\n", path);
  if (git) entry_at += (size_t)snprintf(entry + entry_at, sizeof(entry) - entry_at, "      git: \"%s\"\n", git);
  if (subdir) entry_at += (size_t)snprintf(entry + entry_at, sizeof(entry) - entry_at, "      subdir: \"%s\"\n", subdir);
  if (version) entry_at += (size_t)snprintf(entry + entry_at, sizeof(entry) - entry_at, "      version: \"%s\"\n", version);
  if (commit) entry_at += (size_t)snprintf(entry + entry_at, sizeof(entry) - entry_at, "      commit: \"%s\"\n", commit);
  snprintf(entry + entry_at, sizeof(entry) - entry_at, "    }\n");

  size_t size = 0;
  char* text = read_file(pack_path, &size);
  if (!text) { fprintf(stderr, "error: could not read %s\n", pack_path); return 1; }
  char* edited = packages_insert_dep(text, entry);
  free(text);
  if (!edited) return 1;

  /* Guard the mechanical splice with a brace-balance check (a full parse would
   * couple this metadata edit to entry files existing, which need not be true
   * when scaffolding). Write atomically via temp + rename. */
  int depth = 0;
  bool balanced = true;
  for (const char* p = edited; *p; ++p) {
    if (*p == '{') depth += 1;
    else if (*p == '}') { depth -= 1; if (depth < 0) { balanced = false; break; } }
  }
  if (!balanced || depth != 0) {
    fprintf(stderr, "error: the edit unbalanced the pack braces; left %s unchanged\n", pack_path);
    free(edited);
    return 1;
  }
  char tmp_path[PATH_MAX];
  snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", pack_path);
  FILE* tmp = fopen(tmp_path, "w");
  if (!tmp) { fprintf(stderr, "error: could not write %s\n", tmp_path); free(edited); return 1; }
  fputs(edited, tmp);
  fclose(tmp);
  free(edited);
  if (rename(tmp_path, pack_path) != 0) {
    remove(tmp_path);
    fprintf(stderr, "error: could not update %s\n", pack_path);
    return 1;
  }
  printf("added dependency '%s' to %s\n", name, pack_path);
  printf("run 'rae fetch' to resolve it and write its hash into the pack\n");
  return 0;
}

/* Shared resolve step for fetch/update/tree: parse the pack, resolve deps into
 * .rae/deps. The pack is read as a package's may be (no defaultTarget, no targets): a
 * package's pin of its own dependencies moves as a project's does. `update_name` (NULL) / update_all drive re-resolution. Returns the
 * parsed pack in *out (caller frees) or false on failure. */
static bool packages_resolve(const char* pack_path, const char* pack_dir, RaePack* out) {
  if (!raepack_parse_library_file(pack_path, out)) {
    fprintf(stderr, "error: could not parse %s\n", pack_path);
    return false;
  }
  deps_set_project_compiler(out);
  if (!rae_deps_resolve(out, pack_dir)) {
    raepack_free(out);
    return false;
  }
  return true;
}

/* What resolving found, back into the pack's dependencies block */
static bool pack_write_resolved_deps(const char* pack_path, const RaePack* pack) {
  if (!pack->deps) return true;
  size_t size = 0;
  char* text = read_file(pack_path, &size);
  if (!text) {
    fprintf(stderr, "error: could not read %s\n", pack_path);
    return false;
  }
  char block[32768];
  dep_block_lines(pack, true, NULL, block, sizeof(block));
  const char* const before[] = {"targets", NULL};
  char* edited = rae_pack_set_block(text, "dependencies", block, before);
  free(text);
  bool ok = edited && pack_write_text(pack_path, edited);
  free(edited);
  return ok;
}

static int cmd_fetch(void) {
  char pack_path[PATH_MAX], pack_dir[PATH_MAX];
  if (!packages_find_pack(pack_path, pack_dir)) return 1;
  if (!packages_move_lock_into_pack(pack_path, pack_dir)) return 1;
  RaePack pack;
  if (!packages_resolve(pack_path, pack_dir, &pack)) return 1;
  /* fetch holds to the pack's versions and only fills in what is missing: the hash of a
   * dependency that has none. */
  bool ok = pack_write_resolved_deps(pack_path, &pack) && rae_package_native_prepare_all();
  printf("fetched %d dependenc%s into %s/.rae/deps\n",
         rae_deps_count(), rae_deps_count() == 1 ? "y" : "ies", pack_dir);
  raepack_free(&pack);
  return ok ? 0 : 1;
}

static int cmd_update(int argc, char** argv) {
  const char* only = NULL;
  for (int i = 0; i < argc; ++i) {
    if (argv[i][0] == '-') { fprintf(stderr, "error: unknown update option '%s'\n", argv[i]); return 1; }
    if (!only) only = argv[i];
    else { fprintf(stderr, "error: unexpected argument '%s'\n", argv[i]); return 1; }
  }
  char pack_path[PATH_MAX], pack_dir[PATH_MAX];
  if (!packages_find_pack(pack_path, pack_dir)) return 1;
  if (!packages_move_lock_into_pack(pack_path, pack_dir)) return 1;
  rae_deps_set_update(only);  /* the newest version of each, and its hash */
  RaePack pack;
  if (!packages_resolve(pack_path, pack_dir, &pack)) return 1;
  bool ok = pack_write_resolved_deps(pack_path, &pack);
  if (only) printf("updated '%s' in %s\n", only, pack_path);
  else printf("updated %d dependenc%s in %s\n",
              rae_deps_count(), rae_deps_count() == 1 ? "y" : "ies", pack_path);
  raepack_free(&pack);
  return ok ? 0 : 1;
}

static int cmd_tree(const char* mode) {
  char pack_path[PATH_MAX], pack_dir[PATH_MAX];
  if (!packages_find_pack(pack_path, pack_dir)) return 1;
  RaePack pack;
  if (!packages_resolve(pack_path, pack_dir, &pack)) return 1;
  if (mode && (strcmp(mode, "--native") == 0 || strcmp(mode, "--native-android") == 0)) {
    bool printed = rae_package_native_print(strcmp(mode, "--native-android") == 0);
    raepack_free(&pack);
    return printed ? 0 : 1;
  }
  /* For the device scripts: the folders the project's own app reads at run time, one a line */
  if (mode && strcmp(mode, "--project-assets") == 0) {
    char words[1024];
    snprintf(words, sizeof(words), "%s", rae_deps_project_assets());
    char* saved = NULL;
    for (char* word = strtok_r(words, " ", &saved); word; word = strtok_r(NULL, " ", &saved)) printf("%s\n", word);
    raepack_free(&pack);
    return 0;
  }
  /* For the device scripts: name, folder and declared folders of each package with assets */
  if (mode && strcmp(mode, "--assets") == 0) {
    for (int i = 0; i < rae_deps_count(); ++i) {
      if (rae_deps_assets(i)[0]) printf("%s\t%s\t%s\n", rae_deps_name(i), rae_deps_dir(i), rae_deps_assets(i));
    }
    raepack_free(&pack);
    return 0;
  }
  char label[256];
  if (pack.name.len > 0) snprintf(label, sizeof(label), "%.*s", (int)pack.name.len, pack.name.data);
  else snprintf(label, sizeof(label), "(project)");
  rae_deps_print_tree(stdout, label, compiler_stdlib_dir());
  raepack_free(&pack);
  return 0;
}

int main(int argc, char** argv) {
#ifdef _WIN32
  rae_win_forward_slashes(argc, argv);
#endif
  g_main_argc = argc;
  g_main_argv = argv;
  /* The program under `rae run` reports its own memory stats; the driver's
   * would be an all-zero block printed after it. */
  rae_mem_stats_silence_exit_report();
  if (argc < 2) {
    print_usage(argv[0]);
    return 1;
  }

  if (argv[0]) {
    char resolved[PATH_MAX];
    if (realpath(argv[0], resolved)) {
      strncpy(g_rae_executable_path, resolved, sizeof(g_rae_executable_path) - 1);
    } else {
      strncpy(g_rae_executable_path, argv[0], sizeof(g_rae_executable_path) - 1);
    }
  }

  const char* cmd = argv[1];
  if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0) {
    bool json = (argc >= 3 && strcmp(argv[2], "--json") == 0);
    print_version(json);
    return 0;
  }
  if ((strcmp(cmd, "lex") == 0 || strcmp(cmd, "parse") == 0 || strcmp(cmd, "format") == 0 ||
       strcmp(cmd, "run") == 0 || strcmp(cmd, "pack") == 0 || strcmp(cmd, "build") == 0 ||
       strcmp(cmd, "watch") == 0)) {
    return run_command(argv[1], argc - 2, argv + 2);
  }
  if (strcmp(cmd, "init") == 0) {
    return cmd_init(argc - 2, argv + 2);
  }
  if (strcmp(cmd, "toolchain") == 0) {
    return cmd_toolchain(argc - 2, argv + 2);
  }
  if (strcmp(cmd, "add") == 0) {
    return cmd_add(argc - 2, argv + 2);
  }
  if (strcmp(cmd, "fetch") == 0) {
    return cmd_fetch();
  }
  if (strcmp(cmd, "update") == 0) {
    return cmd_update(argc - 2, argv + 2);
  }
  if (strcmp(cmd, "tree") == 0) {
    return cmd_tree(argc >= 3 ? argv[2] : NULL);
  }
  if (strcmp(cmd, "bindgen") == 0) {
    return bindgen_run(argc - 2, argv + 2);
  }

  fprintf(stderr, "error: unknown command '%s'\n", cmd);
  print_usage(argv[0]);
  return 1;
}
static time_t file_last_modified(const char* path) {
  struct stat info;
  if (stat(path, &info) != 0) {
    return (time_t)-1;
  }
  return info.st_mtime;
}

static void watch_state_init(WatchState* state, const char* fallback_path) {
  watch_sources_init(&state->sources);
  state->file_mtimes = NULL;
  state->dir_mtimes = NULL;
  state->fallback_path = fallback_path;
  time_t fallback_time = file_last_modified(fallback_path);
  if (fallback_time == (time_t)-1) {
    fallback_time = 0;
  }
  state->fallback_mtime = fallback_time;
}

static void watch_state_free(WatchState* state) {
  watch_sources_clear(&state->sources);
  free(state->file_mtimes);
  free(state->dir_mtimes);
  state->file_mtimes = NULL;
  state->dir_mtimes = NULL;
}

static bool allocate_time_array(time_t** array, size_t count) {
  if (count == 0) {
    free(*array);
    *array = NULL;
    return true;
  }
  time_t* resized = realloc(*array, count * sizeof(time_t));
  if (!resized) {
    return false;
  }
  *array = resized;
  return true;
}

static bool watch_state_apply_sources(WatchState* state, WatchSources* new_sources) {
  if (!allocate_time_array(&state->file_mtimes, new_sources->file_count)) {
    return false;
  }
  if (!allocate_time_array(&state->dir_mtimes, new_sources->dir_count)) {
    return false;
  }
  for (size_t i = 0; i < new_sources->file_count; ++i) {
    time_t modified = file_last_modified(new_sources->files[i]);
    state->file_mtimes[i] = (modified == (time_t)-1) ? 0 : modified;
  }
  for (size_t i = 0; i < new_sources->dir_count; ++i) {
    time_t modified = file_last_modified(new_sources->dirs[i]);
    state->dir_mtimes[i] = (modified == (time_t)-1) ? 0 : modified;
  }
  watch_sources_move(&state->sources, new_sources);
  time_t fallback_time = file_last_modified(state->fallback_path);
  if (fallback_time == (time_t)-1) {
    fallback_time = 0;
  }
  state->fallback_mtime = fallback_time;
  return true;
}

static time_t wait_for_stable_timestamp(const char* path, time_t initial) {
  if (initial == (time_t)-1) {
    return initial;
  }
  time_t current = initial;
  int stable_checks = 0;
  while (stable_checks < 3) {
    usleep(200000);
    time_t verify = file_last_modified(path);
    if (verify != current) {
      current = verify;
      stable_checks = 0;
      continue;
    }
    stable_checks += 1;
  }
  return current;
}

/* #919: the build's format preflight rewrote these files (listed in the
 * emit subprocess's `<c>.formatted` sidecar); re-stamp their mtimes and their
 * directories' so the watcher does not treat its own writes as an edit. */
static void watch_state_absorb_formatted(WatchState* state, const char* build_dir) {
  char list_path[PATH_MAX];
  snprintf(list_path, sizeof(list_path), "%s/app.c.formatted", build_dir);
  FILE* f = fopen(list_path, "r");
  if (!f) return;
  char line[PATH_MAX];
  while (fgets(line, sizeof(line), f)) {
    size_t n = strlen(line);
    while (n > 0 && (line[n-1] == '\n' || line[n-1] == '\r')) line[--n] = '\0';
    if (n == 0) continue;
    char resolved[PATH_MAX];
    const char* written = realpath(line, resolved) ? resolved : line;
    for (size_t i = 0; i < state->sources.file_count; ++i) {
      char candidate[PATH_MAX];
      const char* watched = realpath(state->sources.files[i], candidate) ? candidate : state->sources.files[i];
      if (strcmp(watched, written) == 0) {
        time_t modified = file_last_modified(state->sources.files[i]);
        state->file_mtimes[i] = (modified == (time_t)-1) ? 0 : modified;
      }
    }
    /* the atomic rename touched the containing directory too */
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", written);
    char* slash = strrchr(dir, '/');
    if (slash) *slash = '\0';
    for (size_t i = 0; i < state->sources.dir_count; ++i) {
      char candidate[PATH_MAX];
      const char* watched = realpath(state->sources.dirs[i], candidate) ? candidate : state->sources.dirs[i];
      if (strcmp(watched, dir) == 0) {
        time_t modified = file_last_modified(state->sources.dirs[i]);
        state->dir_mtimes[i] = (modified == (time_t)-1) ? 0 : modified;
      }
    }
    if (state->fallback_path) {
      char candidate[PATH_MAX];
      const char* watched = realpath(state->fallback_path, candidate) ? candidate : state->fallback_path;
      if (strcmp(watched, written) == 0) {
        time_t modified = file_last_modified(state->fallback_path);
        state->fallback_mtime = (modified == (time_t)-1) ? 0 : modified;
      }
    }
  }
  fclose(f);
}

static const char* watch_state_poll_change(WatchState* state) {
  for (size_t i = 0; i < state->sources.file_count; ++i) {
    const char* path = state->sources.files[i];
    time_t current = file_last_modified(path);
    if (current == state->file_mtimes[i]) {
      continue;
    }
    time_t confirmed = wait_for_stable_timestamp(path, current);
    state->file_mtimes[i] = confirmed;
    return path;
  }
  for (size_t i = 0; i < state->sources.dir_count; ++i) {
    const char* path = state->sources.dirs[i];
    time_t current = file_last_modified(path);
    if (current == state->dir_mtimes[i]) {
      continue;
    }
    time_t confirmed = wait_for_stable_timestamp(path, current);
    state->dir_mtimes[i] = confirmed;
    return path;
  }
  if (state->fallback_path) {
    time_t current = file_last_modified(state->fallback_path);
    if (current != state->fallback_mtime) {
      time_t confirmed = wait_for_stable_timestamp(state->fallback_path, current);
      state->fallback_mtime = confirmed;
      return state->fallback_path;
    }
  }
  return NULL;
}
