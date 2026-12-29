/* rae_posix.h - the POSIX calls the compiler makes, on Windows (MinGW-w64 clang, UCRT).
 *
 * The Makefile includes this file ahead of every compiler source on Windows, so the sources keep
 * their POSIX calls. What differs from POSIX:
 *   - paths come back with `/` and a drive (C:/Users/...), and rename replaces an existing file;
 *   - system() and popen() run their command in a POSIX shell (MSYS2's sh), as on other systems;
 *   - there is no fork: a caller starts a program with rae_win_spawn or rae_win_spawn_shell, and waitpid,
 *     kill and the W* macros work on the pid they return;
 *   - every file is opened in binary mode, so text keeps its `\n`. */
#ifndef RAE_POSIX_WINDOWS_H
#define RAE_POSIX_WINDOWS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#include <signal.h>
#include <dirent.h>
#include <unistd.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/time.h>

/* MinGW's PATH_MAX is 260; the compiler sizes whole command lines by it */
#undef PATH_MAX
#define PATH_MAX 4096
#ifndef NAME_MAX
#define NAME_MAX 255
#endif

/* ---- files and paths ---- */
/* rae's own arguments, up to `--`, with `/` for a backslash: the compiler splits every path at `/` */
void rae_win_forward_slashes(int argc, char** argv);
char* rae_win_realpath(const char* path, char* resolved);
char* rae_win_getcwd(char* buffer, size_t size);
int rae_win_mkdir(const char* path);
int rae_win_rename(const char* from, const char* to);
int rae_win_stat(const char* path, struct stat* out);
int rae_win_access(const char* path, int mode);
int rae_win_utimes(const char* path);
char* rae_win_mkdtemp(char* pattern);
/* only "/proc/self/exe", the one link the compiler reads: this program's path */
ssize_t rae_win_readlink(const char* path, char* buffer, size_t size);

#define realpath(path, resolved) rae_win_realpath((path), (resolved))
#define getcwd(buffer, size) rae_win_getcwd((buffer), (size_t)(size))
#define mkdir(path, mode) rae_win_mkdir(path)
#define rename(from, to) rae_win_rename((from), (to))
#define stat(path, out) rae_win_stat((path), (out))
#define lstat(path, out) rae_win_stat((path), (out))
#define access(path, mode) rae_win_access((path), (mode))
#define utimes(path, times) rae_win_utimes(path)
#define mkdtemp(pattern) rae_win_mkdtemp(pattern)
#define readlink(path, buffer, size) rae_win_readlink((path), (buffer), (size))

#ifndef S_ISLNK
#define S_ISLNK(mode) 0
#endif
/* dirent has no d_type here: readers ask stat */
#ifndef DT_UNKNOWN
#define DT_UNKNOWN 0
#define DT_DIR 4
#define DT_REG 8
#endif

/* ---- environment ---- */
/* HOME is USERPROFILE and TMPDIR is TEMP when unset; the folders among them come with `/` */
char* rae_win_getenv(const char* name);
int rae_win_setenv(const char* name, const char* value, int overwrite);
#define getenv(name) rae_win_getenv(name)
#define setenv(name, value, overwrite) rae_win_setenv((name), (value), (overwrite))
#define unsetenv(name) _putenv_s((name), "")

#ifndef _SC_NPROCESSORS_ONLN
#define _SC_NPROCESSORS_ONLN 84
#endif
long rae_win_sysconf(int name);
#define sysconf(name) rae_win_sysconf(name)

/* ---- streams ---- */
/* open_memstream over pooled temporary files: the text is read back at fflush and fclose */
FILE* rae_win_open_memstream(char** text, size_t* length);
int rae_win_fclose(FILE* stream);
int rae_win_fflush(FILE* stream);
#define open_memstream(text, length) rae_win_open_memstream((text), (length))
#define fclose(stream) rae_win_fclose(stream)
#define fflush(stream) rae_win_fflush(stream)
#define putc_unlocked(character, stream) _putc_nolock((character), (stream))

/* ---- processes ---- */
/* Start a program (found on PATH), in `directory` when it is not NULL; its pid, or -1. */
pid_t rae_win_spawn(const char* const* argv, const char* directory);
/* Start `command` in the POSIX shell; its pid, or -1. */
pid_t rae_win_spawn_shell(const char* command);
pid_t rae_win_waitpid(pid_t pid, int* status, int options);
int rae_win_kill(pid_t pid, int signal_number);
int rae_win_system(const char* command);
FILE* rae_win_popen(const char* command, const char* mode);
int rae_win_pclose(FILE* stream);

#undef popen
#undef pclose
#define waitpid(pid, status, options) rae_win_waitpid((pid), (status), (options))
#define kill(pid, signal_number) rae_win_kill((pid), (signal_number))
#define system(command) rae_win_system(command)
#define popen(command, mode) rae_win_popen((command), (mode))
#define pclose(stream) rae_win_pclose(stream)

#define WNOHANG 1
#define WIFEXITED(status) (((status) & 0x7f) == 0)
#define WEXITSTATUS(status) (((status) >> 8) & 0xff)
#define WIFSIGNALED(status) (((status) & 0x7f) != 0)
#define WTERMSIG(status) ((status) & 0x7f)

/* ---- signals: Ctrl-C and SIGTERM reach a handler; the others never arrive ---- */
#define SIGHUP 1
#define SIGKILL 9
#define SIGALRM 14
struct sigaction {
  void (*sa_handler)(int);
  int sa_mask;
  int sa_flags;
};
int rae_win_sigaction(int signal_number, const struct sigaction* action, struct sigaction* previous);
#define sigaction(signal_number, action, previous) rae_win_sigaction((signal_number), (action), (previous))
#define sigemptyset(set) (*(set) = 0)

#endif /* RAE_POSIX_WINDOWS_H */
