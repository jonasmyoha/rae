/* glibc hides the GNU extensions the runtime uses (pthread_getattr_np,
 * REG_RSP / REG_RIP in the crash handler, memmem) under a strict -std=c11
 * unless they are asked for, before the first header: without this the
 * runtime does not compile on Linux at all */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#include "rae_runtime.h"

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <dirent.h>

/* WASM (wasip1) lacks signals, threads, flock, and fork/exec. Pure-compute
 * Rae programs (the raytracer, etc.) use none of these, but the runtime is one
 * monolithic file, so the host-only features are guarded with `#ifndef __wasm__`
 * (with no-op/failure fallbacks where a symbol must remain) so it still
 * compiles for the WASM target. */
#ifndef __wasm__
#include <signal.h>
/* ucontext_t for the crash handler's stack-pointer read: signal.h already
 * provides it on macOS (sys/ucontext.h); glibc wants the header itself. */
#if defined(__linux__) || defined(__GLIBC__)
#include <ucontext.h>
#endif
#ifdef __ANDROID__
/* dladdr: the crash handler names the library of a faulting address */
#include <dlfcn.h>
#endif
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include "runtime_windows.h"
#else
/* pthread.h includes cleanly under wasi-sdk (provides pthread_t for the task
 * struct); only the pthread_* *calls* are guarded out for __wasm__ below. */
#include <pthread.h>
#endif

/* Shared counters touched from any thread (the RAE_MEM_STATS counters, the
 * always-on allocation total) are C11 atomics; see runtime_core_memory.c. */
#include <stdatomic.h>

/* A mutex that exists only where threads do: a WASM build without threads
 * has a single thread and needs no lock (the Channel runtime does the same). */
/* The real-time check (runtime_realtime.c, docs/realtime-language-design.md
 * §5.3): a thread marked real-time that reaches one of the guarded entry
 * points (allocation, free, lock, log) is counted when RAE_REALTIME_CHECK=1.
 * Unchecked, a guard costs one thread-local load. */
static _Thread_local int g_rae_realtime_thread;
static int g_rae_realtime_check;
static void rae_realtime_violation(const char* entry, const char* detail);
#define RAE_REALTIME_GUARD(entry, detail) \
  ((__builtin_expect(g_rae_realtime_thread && g_rae_realtime_check, 0)) \
     ? rae_realtime_violation((entry), (detail)) : (void)0)

#if !defined(__wasm__) || defined(RAE_WASM_THREADS)
/* A contended RAE_LOCK is a wait span in the event recorder (runtime_perf_hooks.c) */
static inline void rae_perf_lock(pthread_mutex_t* mutex, int64_t code);
#define RAE_LOCK(m)   (RAE_REALTIME_GUARD("RAE_LOCK", "a runtime mutex"), rae_perf_lock((m), 8))
#define RAE_UNLOCK(m) pthread_mutex_unlock(m)
/* The bookkeeping inside an allocation (the RAE_MEM_STATS tables, the buffer
 * records) locks too; the allocation itself is what the check reports. */
#define RAE_LOCK_UNCHECKED(m) pthread_mutex_lock(m)
#else
#define RAE_LOCK_UNCHECKED(m) ((void)(m))
#define RAE_LOCK(m)   ((void)(m))
#define RAE_UNLOCK(m) ((void)(m))
#endif

/* Android's libc has backtrace() only from API 33; below that the crash
 * handler prints no frames (logcat's tombstone has them) */
#if defined(__APPLE__) || defined(__GLIBC__) || \
    (defined(__linux__) && !defined(__ANDROID__)) || \
    (defined(__ANDROID__) && __ANDROID_API__ >= 33)
#include <execinfo.h>
#define RAE_HAVE_BACKTRACE 1
#endif

/* Runtime implementation modules. These are included into one translation
 * unit to preserve existing static helper visibility, linker behavior, and
 * emitted-app build mechanics. See docs/runtime-kernel-abi.md. */
#include "runtime_perf_hooks.c"
#include "runtime_realtime.c"
#include "runtime_threads.c"
#include "runtime_signal.c"
#include "runtime_sched_io.c"
#include "runtime_alloc_sites.c"
#include "runtime_core_memory.c"
#include "runtime_strings_core.c"
#include "runtime_system_log.c"
#include "runtime_args.c"
#include "runtime_strings_algorithms.c"
#include "runtime_filesystem.c"
#include "runtime_files.c"
#include "runtime_file_operations.c"
#include "runtime_file_notify.c"
#include "runtime_net.c"
#ifdef _WIN32
#include "runtime_network_windows.c"
#endif
#include "runtime_web_socket.c"
#include "runtime_crypto_platform.c"
#include "runtime_crypto_monocypher.c"
#include "runtime_buffers_math.c"
/* The cooked sky table. Ahead of every renderer that reads it, and outside
 * the WebGPU guards because the stub builds answer the same push. */
/* The frame a `mainLoop` runs (its outlined body and state), registered by
 * the generated loop while it runs. A window system that blocks the app's
 * loop -- macOS runs a live window resize in its own loop -- calls it to draw
 * frames meanwhile (runtime_gpu2d_platform.c, the live-resize watcher). */
static rae_Bool (*g_rae_live_frame_fn)(void*) = NULL;
static void* g_rae_live_frame_state = NULL;
void rae_set_live_frame(rae_Bool (*frame)(void*), void* state) {
    g_rae_live_frame_fn = frame;
    g_rae_live_frame_state = state;
}
#include "runtime_platform_apple.c"
/* RAE_GPU2D_TIMING on Apple: each Metal command buffer's GPU time */
#include "runtime_gpu_metal_timing.c"
/* Failed Metal command buffers (lib/gpu/GpuFault.rae) */
#include "runtime_gpu_metal_fault.c"
#include "runtime_image_sdl3.c"
#include "runtime_image_decode.c"
#ifdef RAE_HAS_SDL3
/* lib/Device.rae / lib/Display.rae: reads the SDL window above */
#include "runtime_device.c"
#endif
#include "runtime_audio_sdl3.c"
#ifdef RAE_HAS_WEBGPU
#include "runtime_webgpu.c"
#ifdef RAE_HAS_SDL3
#include "runtime_gpu2d_ios_display_link.c"
#include "runtime_gpu2d_platform.c"
#include "runtime_gpu2d_box.c"
#include "runtime_gpu2d_text.c"
#include "runtime_gpu2d_image.c"
#include "runtime_gpu2d_frame.c"
#include "runtime_gpu3d_gbuffer.c"
/* After the G-buffer: the pyramid, lighting and composite all read what it
 * produced, and reuse its targets' generation counter. */
#include "runtime_gpu3d_deferred.c"
#elif defined(RAE_HOSTED_GUEST)
/* a hosted guest (docs/hosted-target.md): WebGPU with no device, Gpu2d from the host's frame */
#include "runtime_hosted_webgpu.c"
#include "runtime_hosted_gpu2d.c"
#else
#include "runtime_gpu2d_stubs.c"
#endif /* RAE_HAS_SDL3 */
#endif /* RAE_HAS_WEBGPU */

/* The deferred G-buffer's CPU path (transform building through Mat4) is
 * meaningful without a GPU, so its stubs cover every build that did not
 * compile the real pass — including builds with no WebGPU at all, which
 * the gpu2d stubs above deliberately do not. */
#if !defined(RAE_HAS_WEBGPU) || !defined(RAE_HAS_SDL3)
#include "runtime_gbuffer_stubs.c"
/* The event-loop waker (#950, lib/ui/EventLoop.rae `wake`) is meaningful to
 * any program with a spawn'd worker, so it exists in every build: the SDL3
 * window (runtime_gpu2d_platform.c) posts a user event; without one there is
 * no wait to interrupt, so it is a no-op. */
void rae_ext_EventLoop_wake(void) {}
#endif
/* A program with no SDL window has no layer for a native one over its frames (lib/Camera's
 * preview: runtime_gpu2d_platform.c has the real one) */
#if !defined(RAE_HAS_WEBGPU) || !defined(RAE_HAS_SDL3)
void* rae_gpu2d_host_layer(void) { return 0; }
#endif
/* A program without a window may still hold a function that asks for these and is never called (a
 * text field's, a font's). Apple's linker drops it; Windows' and Linux' want the names. */
#ifndef RAE_HAS_WEBGPU
rae_String rae_ext_Gpu2d_textInput(void) { return (rae_String){(uint8_t*)"", 0, 0, RAE_STRING_STATIC}; }
int64_t rae_ext_Gpu2d_editMenuChoice(void) { return 0; }
#endif
#if !defined(RAE_HAS_SDL3) && !defined(RAE_HOSTED_GUEST)
int64_t rae_ext_SdfText_loadAtlas(rae_String path, int64_t w, int64_t h) { (void)path; (void)w; (void)h; return 0; }
#endif
#ifdef RAE_HOSTED_GUEST
#include "runtime_hosted.c"
#endif
#ifdef _WIN32
#include "runtime_device_info_windows.c"
#include "runtime_emoji_windows.c"
#endif
#include "runtime_app_lifecycle.c"
#include "runtime_applinks.c"
#include "runtime_process.c"
#include "runtime_spotify_apple.c"
