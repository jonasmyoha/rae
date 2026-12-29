/* Child processes, for lib/Process (runtime_process_posix.h declares these): the implementation,
 * compiled into rae_runtime.c, which sets _GNU_SOURCE on Linux (the program's own C is strict C11,
 * where the POSIX calls below are not declared). Windows' is runtime_process_windows.h. Empty on iOS
 * and WASM. */
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if !defined(_WIN32) && !defined(__wasm__) && !defined(__EMSCRIPTEN__) && !(defined(__APPLE__) && TARGET_OS_IPHONE)
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

/* What a read or a write answers when nothing can move now (EAGAIN's number differs by system) */
#define RAE_PROCESS_WOULD_BLOCK (-1000)

/* What a start answers when it cannot give the child a working folder: Android's libc has
 * posix_spawn_file_actions_addchdir_np only from API 34 (lib/Process says so) */
#define RAE_PROCESS_NO_FOLDER (-1001)

/* The child's working folder. macOS 26 renamed posix_spawn_file_actions_addchdir_np to the POSIX
 * name and deprecated the old one; a program built with that SDK may still run on an older macOS,
 * which has only the old name. Linux and older SDKs have only the old name; Android below API 34
 * has none (0 when set, RAE_PROCESS_NO_FOLDER when it cannot be). */
static int rae_process_addchdir(posix_spawn_file_actions_t* actions, const char* folder) {
#if defined(__ANDROID__) && __ANDROID_API__ < 34
  (void)actions;
  (void)folder;
  return RAE_PROCESS_NO_FOLDER;
#elif defined(__APPLE__) && defined(__MAC_26_0)
  if (__builtin_available(macOS 26.0, *)) return posix_spawn_file_actions_addchdir(actions, folder);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  return posix_spawn_file_actions_addchdir_np(actions, folder);
#pragma clang diagnostic pop
#else
  return posix_spawn_file_actions_addchdir_np(actions, folder);
#endif
}

static int rae_process_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void rae_process_close_on_exec(int fd) {
  int flags = fcntl(fd, F_GETFD, 0);
  if (flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

/* Whether environment entry `entry` sets the name `name` (up to its '=') */
static int rae_process_same_name(const char* entry, const char* name) {
  size_t i = 0;
  while (name[i] && name[i] != '=' && entry[i] == name[i]) i++;
  return name[i] == '=' && entry[i] == '=';
}

/* Start the program. out: [0] pid, [1] its stdin (write), [2] its stdout (read), [3] its stderr
 * (read). 0 when started, else -errno. */
int64_t rae_ext_Process_spawn(uint8_t* blob, int64_t blobLength, int64_t argCount, int64_t envCount,
                              int64_t inherit, int64_t* out) {
  if (!blob || blobLength <= 0 || argCount < 0 || envCount < 0 || !out) return -EINVAL;
  int64_t strings = 2 + argCount + envCount;
  const char** parts = calloc((size_t)strings, sizeof(char*));
  if (!parts) return -ENOMEM;
  int64_t found = 0, at = 0;
  while (found < strings && at < blobLength) {
    parts[found++] = (const char*)(blob + at);
    while (at < blobLength && blob[at] != 0) at++;
    if (at >= blobLength) { free(parts); return -EINVAL; }
    at++;
  }
  if (found < strings) { free(parts); return -EINVAL; }
  const char* program = parts[0];
  const char* folder = parts[1];
  /* argv: the program, then the arguments */
  char** argv = calloc((size_t)argCount + 2, sizeof(char*));
  /* envp: the caller's (not overridden) and the given */
  size_t inherited = 0;
  if (inherit) while (environ && environ[inherited]) inherited++;
  char** envp = calloc(inherited + (size_t)envCount + 1, sizeof(char*));
  if (!argv || !envp) { free(parts); free(argv); free(envp); return -ENOMEM; }
  argv[0] = (char*)program;
  for (int64_t i = 0; i < argCount; i++) argv[i + 1] = (char*)parts[2 + i];
  size_t e = 0;
  for (size_t i = 0; i < inherited; i++) {
    int overridden = 0;
    for (int64_t k = 0; k < envCount && !overridden; k++) overridden = rae_process_same_name(environ[i], parts[2 + argCount + k]);
    if (!overridden) envp[e++] = environ[i];
  }
  for (int64_t k = 0; k < envCount; k++) envp[e++] = (char*)parts[2 + argCount + k];
  int in[2] = {-1, -1}, outPipe[2] = {-1, -1}, errPipe[2] = {-1, -1};
  int result = 0;
  if (pipe(in) != 0 || pipe(outPipe) != 0 || pipe(errPipe) != 0) result = -errno;
  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attributes;
  pid_t pid = 0;
  if (result == 0) {
    /* the parent's ends are not the child's */
    rae_process_close_on_exec(in[1]);
    rae_process_close_on_exec(outPipe[0]);
    rae_process_close_on_exec(errPipe[0]);
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], 0);
    posix_spawn_file_actions_adddup2(&actions, outPipe[1], 1);
    posix_spawn_file_actions_adddup2(&actions, errPipe[1], 2);
    posix_spawn_file_actions_addclose(&actions, in[0]);
    posix_spawn_file_actions_addclose(&actions, outPipe[1]);
    posix_spawn_file_actions_addclose(&actions, errPipe[1]);
    if (folder[0] && rae_process_addchdir(&actions, folder) == RAE_PROCESS_NO_FOLDER) {
      result = RAE_PROCESS_NO_FOLDER;
    }
    posix_spawnattr_init(&attributes);
    /* its own group (signals reach it and its children), the default signal handling */
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setpgroup(&attributes, 0);
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setsigdefault(&attributes, &all);
    signal(SIGPIPE, SIG_IGN);
    if (result == 0) {
      int spawned = posix_spawnp(&pid, program, &actions, &attributes, argv, envp);
      if (spawned != 0) result = -spawned;
    }
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
  }
  /* the child's ends belong to the child now */
  if (in[0] >= 0) close(in[0]);
  if (outPipe[1] >= 0) close(outPipe[1]);
  if (errPipe[1] >= 0) close(errPipe[1]);
  if (result != 0) {
    if (in[1] >= 0) close(in[1]);
    if (outPipe[0] >= 0) close(outPipe[0]);
    if (errPipe[0] >= 0) close(errPipe[0]);
  } else {
    rae_process_nonblocking(in[1]);
    rae_process_nonblocking(outPipe[0]);
    rae_process_nonblocking(errPipe[0]);
    out[0] = (int64_t)pid;
    out[1] = in[1];
    out[2] = outPipe[0];
    out[3] = errPipe[0];
  }
  free(parts);
  free(argv);
  free(envp);
  return result;
}

/* Read what the pipe has: the count (0: it ended), RAE_PROCESS_WOULD_BLOCK, or -errno */
int64_t rae_ext_Process_read(int64_t fd, uint8_t* buffer, int64_t capacity) {
  if (fd < 0 || !buffer || capacity <= 0) return -EINVAL;
  for (;;) {
    ssize_t got = read((int)fd, buffer, (size_t)capacity);
    if (got >= 0) return (int64_t)got;
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return RAE_PROCESS_WOULD_BLOCK;
    return -errno;
  }
}

/* Write what the pipe takes: the count, RAE_PROCESS_WOULD_BLOCK, or -errno (-EPIPE: it has gone) */
int64_t rae_ext_Process_write(int64_t fd, uint8_t* buffer, int64_t offset, int64_t count) {
  if (fd < 0 || !buffer || count <= 0) return -EINVAL;
  for (;;) {
    ssize_t put = write((int)fd, buffer + offset, (size_t)count);
    if (put >= 0) return (int64_t)put;
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return RAE_PROCESS_WOULD_BLOCK;
    return -errno;
  }
}

int64_t rae_ext_Process_close(int64_t fd) {
  if (fd < 0) return 0;
  return close((int)fd) == 0 ? 0 : -errno;
}

/* A signal to the process's group: 0 interrupt (SIGINT), 1 terminate (SIGTERM), 2 kill (SIGKILL) */
int64_t rae_ext_Process_signal(int64_t pid, int64_t which) {
  if (pid <= 0) return -EINVAL;
  int sig = which == 2 ? SIGKILL : (which == 1 ? SIGTERM : SIGINT);
  return kill(-(pid_t)pid, sig) == 0 ? 0 : -errno;
}

/* Its exit: -1 still running, its code when it exited, 128 + the signal when a signal ended it,
 * -2 when it is not ours (already reaped). `block` waits for it. */
int64_t rae_ext_Process_exit(int64_t pid, int64_t block) {
  if (pid <= 0) return -2;
  int status = 0;
  for (;;) {
    pid_t got = waitpid((pid_t)pid, &status, block ? 0 : WNOHANG);
    if (got == 0) return -1;
    if (got < 0) {
      if (errno == EINTR) continue;
      return -2;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
  }
}
#elif defined(_WIN32)
#include "runtime_process_windows.h"
#endif
