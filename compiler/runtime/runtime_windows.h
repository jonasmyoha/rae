/* runtime_windows.h - the POSIX calls the runtime makes, on Windows (MinGW-w64, UCRT).
 *
 * Included by rae_runtime.c after its system headers. Each function is the Windows form of one
 * POSIX call that MinGW does not have, or that behaves differently there. */
#ifndef RAE_RUNTIME_WINDOWS_H
#define RAE_RUNTIME_WINDOWS_H

#include <direct.h>
#include <io.h>
#include <pthread.h>
#include <winioctl.h>
#include "runtime_windows_utf8.h"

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

static void rae_win_forward_slashes(char* path) {
  for (; *path; path++) if (*path == '\\') *path = '/';
}

/* HOME and TMPDIR are POSIX names for folders: Windows calls them USERPROFILE and TEMP, and writes
 * them with backslashes, where Rae's paths have "/" everywhere */
static char* rae_win_getenv(const char* name) {
  char* value = getenv(name);
  static _Thread_local char folders[2][4096];
  int which = strcmp(name, "HOME") == 0 ? 0 : strcmp(name, "TMPDIR") == 0 ? 1 : -1;
  if (which < 0) return value;
  if (!value) value = getenv(which == 0 ? "USERPROFILE" : "TEMP");
  if (!value || strlen(value) >= sizeof folders[which]) return value;
  strcpy(folders[which], value);
  rae_win_forward_slashes(folders[which]);
  return folders[which];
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
__attribute__((unused)) static struct tm* rae_win_localtime_r(const time_t* when, struct tm* out) {
  return localtime_s(out, when) == 0 ? out : NULL;
}
#define localtime_r(when, out) rae_win_localtime_r((when), (out))

#define mkdir(path, mode) _mkdir(path)
#define fsync(fd) _commit(fd)

/* What GetLastError says, as the errno the POSIX call would leave: -1 always */
static int rae_win_failed(void) {
  switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH: case ERROR_BAD_NET_NAME: errno = ENOENT; break;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: errno = EEXIST; break;
    case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
    case ERROR_NOT_SAME_DEVICE: errno = EXDEV; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: errno = ENOSPC; break;
    case ERROR_WRITE_PROTECT: errno = EROFS; break;
    case ERROR_INVALID_NAME: case ERROR_INVALID_PARAMETER: case ERROR_NOT_A_REPARSE_POINT: errno = EINVAL; break;
    case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
    case ERROR_NOT_SUPPORTED: case ERROR_INVALID_FUNCTION: errno = ENOTSUP; break;
    case ERROR_PRIVILEGE_NOT_HELD: errno = EPERM; break;
    default: errno = EACCES;
  }
  return -1;
}

/* rename(2) replaces the target; Windows' rename refuses */
static int rae_win_rename(const char* from, const char* to) {
  return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) ? 0 : rae_win_failed();
}
#define rename(from, to) rae_win_rename((from), (to))

/* rmdir(2), a link to a folder refused as there */
static int rae_win_rmdir(const char* path) {
  DWORD kind = GetFileAttributesA(path);
  if (kind != INVALID_FILE_ATTRIBUTES && (kind & FILE_ATTRIBUTE_REPARSE_POINT)) { errno = ENOTDIR; return -1; }
  /* the read-only flag of a folder says nothing about what is in it, but keeps it from going */
  bool flagged = kind != INVALID_FILE_ATTRIBUTES && (kind & FILE_ATTRIBUTE_READONLY);
  if (flagged) SetFileAttributesA(path, kind & ~(DWORD)FILE_ATTRIBUTE_READONLY);
  if (RemoveDirectoryA(path)) return 0;
  if (GetLastError() == ERROR_DIRECTORY) errno = ENOTDIR;
  else rae_win_failed();
  if (flagged) SetFileAttributesA(path, kind);
  return -1;
}

/* unlink(2): a link itself, also to a folder, and a read-only file (it is the folder that says so there) */
static int rae_win_unlink(const char* path) {
  DWORD kind = GetFileAttributesA(path);
  if (kind == INVALID_FILE_ATTRIBUTES) return rae_win_failed();
  if (kind & FILE_ATTRIBUTE_DIRECTORY) {
    if (!(kind & FILE_ATTRIBUTE_REPARSE_POINT)) { errno = EPERM; return -1; }
    return RemoveDirectoryA(path) ? 0 : rae_win_failed();
  }
  if (kind & FILE_ATTRIBUTE_READONLY) SetFileAttributesA(path, kind & ~(DWORD)FILE_ATTRIBUTE_READONLY);
  if (DeleteFileA(path)) return 0;
  rae_win_failed();
  if (kind & FILE_ATTRIBUTE_READONLY) SetFileAttributesA(path, kind);
  return -1;
}

/* remove(3) takes a folder too; Windows' only a file */
static int rae_win_remove(const char* path) {
  DWORD kind = GetFileAttributesA(path);
  bool folder = kind != INVALID_FILE_ATTRIBUTES && (kind & FILE_ATTRIBUTE_DIRECTORY) &&
                !(kind & FILE_ATTRIBUTE_REPARSE_POINT);
  return folder ? rae_win_rmdir(path) : rae_win_unlink(path);
}
#define remove(path) rae_win_remove(path)

/* The thing at `path`, or the link itself, open for `access` */
static HANDLE rae_win_open_path(const char* path, DWORD access, bool follow) {
  return CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                     FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), NULL);
}

/* open(2) and fopen(3): on other systems a file can be renamed or deleted while a program has it
 * open. Windows' own forms refuse that for as long as the file is open; these allow it. */
static int rae_win_open(const char* path, int flags, ...) {
  DWORD access = (flags & O_RDWR) ? GENERIC_READ | GENERIC_WRITE : (flags & O_WRONLY) ? GENERIC_WRITE : GENERIC_READ;
  DWORD how = (flags & O_CREAT) ? ((flags & O_EXCL) ? CREATE_NEW : (flags & O_TRUNC) ? CREATE_ALWAYS : OPEN_ALWAYS)
                                : ((flags & O_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING);
  SECURITY_ATTRIBUTES inherited = {sizeof inherited, NULL, !(flags & _O_NOINHERIT)};
  if (!path) { errno = EINVAL; return -1; }
  HANDLE file = CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherited, how,
                            FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return rae_win_failed();
  int fd = _open_osfhandle((intptr_t)file, flags & (_O_APPEND | _O_NOINHERIT | _O_BINARY));
  if (fd < 0) CloseHandle(file);
  return fd;
}
#define open(...) rae_win_open(__VA_ARGS__)

static FILE* rae_win_fopen(const char* path, const char* mode) {
  int flags = strchr(mode, '+') ? O_RDWR : mode[0] == 'r' ? O_RDONLY : O_WRONLY;
  if (mode[0] != 'r') flags |= O_CREAT | (mode[0] == 'a' ? O_APPEND : O_TRUNC);
  int fd = rae_win_open(path, flags | O_BINARY);
  if (fd < 0) return NULL;
  FILE* file = _fdopen(fd, mode);
  if (!file) _close(fd);
  return file;
}
#define fopen(path, mode) rae_win_fopen((path), (mode))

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
