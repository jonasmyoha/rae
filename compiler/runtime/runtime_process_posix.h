/* Child processes, for lib/Process: start a program (posix_spawnp) in a process group of its own,
 * its stdin, stdout and stderr as pipes whose parent ends are non-blocking (a lib/net Poller can
 * watch them: a pipe is a file descriptor as a socket is), signals to its group, and its exit.
 *
 * Platform reason: posix_spawn, pipe, fcntl, kill and waitpid. Each rae_ext_Process_* function is
 * one of those calls; what the answers mean (a line, a would-block, an exit) is Rae's.
 *
 * The strings come as one blob, each ended by a 0 byte: the program, the folder ("" for the
 * caller's), the arguments, then the environment's NAME=value entries; with `inherit` the
 * caller's environment is kept, the given entries over it. SIGPIPE is ignored once a process is
 * started, so a write to a child that has gone fails (EPIPE) instead of ending the program.
 *
 * This header declares them for a program whose Rae imports lib/Process (`cheader`); they are
 * defined in runtime_process.c, part of rae_runtime.c. None on iOS (an app may not start processes
 * there) or in WASM. Windows' differ where runtime_process_windows.h says so. */
#ifndef RAE_RUNTIME_PROCESS_POSIX_H
#define RAE_RUNTIME_PROCESS_POSIX_H

#include <stdint.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if !defined(__wasm__) && !defined(__EMSCRIPTEN__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
int64_t rae_ext_Process_spawn(uint8_t* blob, int64_t blobLength, int64_t argCount, int64_t envCount,
                              int64_t inherit, int64_t* out);
int64_t rae_ext_Process_read(int64_t fd, uint8_t* buffer, int64_t capacity);
int64_t rae_ext_Process_write(int64_t fd, uint8_t* buffer, int64_t offset, int64_t count);
int64_t rae_ext_Process_close(int64_t fd);
int64_t rae_ext_Process_signal(int64_t pid, int64_t which);
int64_t rae_ext_Process_exit(int64_t pid, int64_t block);
#endif

#endif
