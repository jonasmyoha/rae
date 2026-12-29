/* runtime_windows.h - the POSIX calls the runtime makes, on Windows (MinGW-w64, UCRT).
 *
 * Included by rae_runtime.c after its system headers. Each function is the Windows form of one
 * POSIX call that MinGW does not have, or that behaves differently there. */
#ifndef RAE_RUNTIME_WINDOWS_H
#define RAE_RUNTIME_WINDOWS_H

#include <direct.h>
#include <io.h>
#include <pthread.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC _O_NOINHERIT
#endif

#define _SC_NPROCESSORS_ONLN 84
static long rae_win_sysconf(int name) {
  (void)name;
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  return (long)info.dwNumberOfProcessors;
}
#define sysconf(name) rae_win_sysconf(name)

static int rae_win_setenv(const char* name, const char* value, int overwrite) {
  if (!overwrite && getenv(name)) return 0;
  return _putenv_s(name, value) == 0 ? 0 : -1;
}
#define setenv(name, value, overwrite) rae_win_setenv((name), (value), (overwrite))

/* HOME is a POSIX name: Windows calls the user's folder USERPROFILE */
static char* rae_win_getenv(const char* name) {
  char* value = getenv(name);
  if (!value && strcmp(name, "HOME") == 0) value = getenv("USERPROFILE");
  return value;
}
#define getenv(name) rae_win_getenv(name)

static ssize_t rae_win_getline(char** line, size_t* capacity, FILE* stream) {
  size_t length = 0;
  int character;
  while ((character = fgetc(stream)) != EOF) {
    if (length + 2 > *capacity) {
      size_t grown = *capacity ? *capacity * 2 : 128;
      char* moved = realloc(*line, grown);
      if (!moved) return -1;
      *line = moved;
      *capacity = grown;
    }
    (*line)[length++] = (char)character;
    if (character == '\n') break;
  }
  if (length == 0) return -1;
  (*line)[length] = '\0';
  return (ssize_t)length;
}
#define getline(line, capacity, stream) rae_win_getline((line), (capacity), (stream))

/* The C library's own forms take the arguments the other way round */
static struct tm* rae_win_localtime_r(const time_t* when, struct tm* out) {
  return localtime_s(out, when) == 0 ? out : NULL;
}
#define localtime_r(when, out) rae_win_localtime_r((when), (out))

#define mkdir(path, mode) _mkdir(path)
#define fsync(fd) _commit(fd)

/* rename(2) replaces the target; Windows' rename refuses */
static int rae_win_rename(const char* from, const char* to) {
  if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return 0;
  errno = GetLastError() == ERROR_FILE_NOT_FOUND ? ENOENT : EACCES;
  return -1;
}
#define rename(from, to) rae_win_rename((from), (to))

#define LOCK_EX 2
#define LOCK_UN 8
static int rae_win_flock(int fd, int operation) {
  HANDLE file = (HANDLE)_get_osfhandle(fd);
  OVERLAPPED whole;
  memset(&whole, 0, sizeof whole);
  BOOL ok = operation == LOCK_UN ? UnlockFileEx(file, 0, MAXDWORD, MAXDWORD, &whole)
                                 : LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &whole);
  if (!ok) errno = EACCES;
  return ok ? 0 : -1;
}
#define flock(fd, operation) rae_win_flock((fd), (operation))

/* RtlGenRandom, under the name advapi32 exports */
BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG length);
static int rae_win_getentropy(void* buffer, size_t length) {
  return SystemFunction036(buffer, (ULONG)length) ? 0 : -1;
}
#define getentropy(buffer, length) rae_win_getentropy((buffer), (length))

/* Text keeps its `\n`: files and the standard streams are bytes, as on other systems */
__attribute__((constructor)) static void rae_win_binary_streams(void) {
  _set_fmode(_O_BINARY);
  _setmode(0, _O_BINARY);
  _setmode(1, _O_BINARY);
  _setmode(2, _O_BINARY);
}

#endif /* RAE_RUNTIME_WINDOWS_H */
