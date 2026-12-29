/* Child processes on Windows, for lib/Process: included by runtime_process.c, which says what each
 * function answers. Platform reason: CreateProcessW, pipes, job objects and WaitForSingleObject.
 * What differs from the POSIX side:
 *   - a pipe is a HANDLE, not a file descriptor, so a lib/net Poller cannot watch it;
 *   - Windows has no signals: all three end the program and what it started at once, and the exit
 *     is the one the signal would give (130, 143, 137);
 *   - a .bat or .cmd file is refused: cmd.exe reads its arguments by other rules, so an argument
 *     could run a command of its own. */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define RAE_PROCESS_WOULD_BLOCK (-1000)

/* A started program not yet seen to exit: its id, its handle, and the job that holds it and what
 * it starts */
typedef struct RaeWinProcess {
  DWORD pid;
  HANDLE process, job;
  struct RaeWinProcess* next;
} RaeWinProcess;
static RaeWinProcess* g_win_processes = NULL;
static SRWLOCK g_win_processes_lock = SRWLOCK_INIT;

static int64_t rae_win_process_error(DWORD code) {
  if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND || code == ERROR_DIRECTORY) return -ENOENT;
  if (code == ERROR_ACCESS_DENIED) return -EACCES;
  return -(int64_t)code;
}

/* UTF-8 as UTF-16, allocated (NULL when it is not UTF-8 or there is no memory) */
static wchar_t* rae_win_wide(const char* text) {
  int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
  wchar_t* wide = length > 0 ? malloc((size_t)length * sizeof(wchar_t)) : NULL;
  if (wide) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, length);
  return wide;
}

static int rae_win_is_file(const wchar_t* path) {
  DWORD kind = GetFileAttributesW(path);
  return kind != INVALID_FILE_ATTRIBUTES && !(kind & FILE_ATTRIBUTE_DIRECTORY);
}

/* The program's file, `.exe` added when it is left out: a path as it is, a name on PATH only
 * (CreateProcessW alone would look in the current folder first) */
static int rae_win_find_program(const wchar_t* program, wchar_t* found, DWORD cap) {
  if (!wcspbrk(program, L"/\\:")) {
    DWORD size = GetEnvironmentVariableW(L"PATH", NULL, 0);
    wchar_t* path = size ? malloc(size * sizeof(wchar_t)) : NULL;
    if (!path) return 0;
    GetEnvironmentVariableW(L"PATH", path, size);
    DWORD length = SearchPathW(path, program, L".exe", cap, found, NULL);
    free(path);
    return length > 0 && length < cap;
  }
  DWORD length = GetFullPathNameW(program, cap, found, NULL);
  if (length == 0 || length + 5 > cap) return 0;
  if (rae_win_is_file(found)) return 1;
  wcscat(found, L".exe");
  return rae_win_is_file(found);
}

/* One argument as the C runtime of the started program reads it back: quoted, with the
 * backslashes before a quote doubled. Gives the end of what it wrote. */
static wchar_t* rae_win_quote(wchar_t* at, const wchar_t* argument) {
  *at++ = L'"';
  for (;;) {
    size_t slashes = 0;
    while (*argument == L'\\') { argument++; slashes++; }
    if (!*argument || *argument == L'"') slashes *= 2;
    while (slashes--) *at++ = L'\\';
    if (!*argument) break;
    if (*argument == L'"') *at++ = L'\\';
    *at++ = *argument++;
  }
  *at++ = L'"';
  return at;
}

static wchar_t* rae_win_command_line(wchar_t** parts, int64_t argCount) {
  size_t room = 1;
  for (int64_t i = -1; i < argCount; i++) room += 2 * wcslen(i < 0 ? parts[0] : parts[2 + i]) + 3;
  wchar_t* line = malloc(room * sizeof(wchar_t));
  if (!line) return NULL;
  wchar_t* at = rae_win_quote(line, parts[0]);
  for (int64_t i = 0; i < argCount; i++) {
    *at++ = L' ';
    at = rae_win_quote(at, parts[2 + i]);
  }
  *at = 0;
  return line;
}

/* Whether two NAME=value entries set the same name (Windows' names ignore case) */
static int rae_win_same_name(const wchar_t* one, const wchar_t* other) {
  const wchar_t* oneEnd = wcschr(one + (*one == L'='), L'=');
  const wchar_t* otherEnd = wcschr(other + (*other == L'='), L'=');
  return oneEnd && otherEnd && oneEnd - one == otherEnd - other && _wcsnicmp(one, other, (size_t)(oneEnd - one)) == 0;
}

/* The caller's environment (with `inherit`), the given entries over it, as one block */
static wchar_t* rae_win_environment(wchar_t** given, int64_t count, int64_t inherit) {
  wchar_t* own = inherit ? GetEnvironmentStringsW() : NULL;
  size_t room = 2;
  for (wchar_t* entry = own; entry && *entry; entry += wcslen(entry) + 1) room += wcslen(entry) + 1;
  for (int64_t i = 0; i < count; i++) room += wcslen(given[i]) + 1;
  wchar_t* block = calloc(room, sizeof(wchar_t));
  wchar_t* at = block;
  for (wchar_t* entry = own; block && entry && *entry; entry += wcslen(entry) + 1) {
    int overridden = 0;
    for (int64_t i = 0; i < count && !overridden; i++) overridden = rae_win_same_name(entry, given[i]);
    if (!overridden) at = wcscpy(at, entry) + wcslen(entry) + 1;
  }
  for (int64_t i = 0; block && i < count; i++) at = wcscpy(at, given[i]) + wcslen(given[i]) + 1;
  if (own) FreeEnvironmentStringsW(own);
  return block;
}

/* CreateProcessW with `child` as stdin, stdout and stderr, and no other handle passed on; no
 * console window; suspended until it is in its job */
static DWORD rae_win_create(const wchar_t* file, wchar_t* line, wchar_t* environment, const wchar_t* folder,
                            HANDLE child[3], PROCESS_INFORMATION* started) {
  STARTUPINFOEXW startup = {0};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = child[0];
  startup.StartupInfo.hStdOutput = child[1];
  startup.StartupInfo.hStdError = child[2];
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(NULL, 1, 0, &size);
  startup.lpAttributeList = malloc(size);
  if (!startup.lpAttributeList) return ERROR_NOT_ENOUGH_MEMORY;
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) {
    DWORD code = GetLastError();
    free(startup.lpAttributeList);
    return code;
  }
  DWORD code = 0;
  if (!UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, child,
                                 3 * sizeof(HANDLE), NULL, NULL) ||
      !CreateProcessW(file, line, NULL, NULL, TRUE,
                      CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                      environment, folder[0] ? folder : NULL, &startup.StartupInfo, started)) {
    code = GetLastError();
  }
  DeleteProcThreadAttributeList(startup.lpAttributeList);
  free(startup.lpAttributeList);
  return code;
}

/* Start it once its strings are read: `parts` is the program, the folder, the arguments, then the
 * environment's entries */
static int64_t rae_win_start(wchar_t** parts, int64_t argCount, int64_t envCount, int64_t inherit, int64_t* out) {
  wchar_t file[4096];
  if (!rae_win_find_program(parts[0], file, 4096)) return -ENOENT;
  const wchar_t* ending = wcsrchr(file, L'.');
  if (ending && (_wcsicmp(ending, L".bat") == 0 || _wcsicmp(ending, L".cmd") == 0)) return -EACCES;
  RaeWinProcess* kept = calloc(1, sizeof *kept);
  wchar_t* line = rae_win_command_line(parts, argCount);
  wchar_t* environment = rae_win_environment(parts + 2 + argCount, envCount, inherit);
  HANDLE child[3] = {0}, own[3] = {0};
  DWORD code = kept && line && environment ? 0 : ERROR_NOT_ENOUGH_MEMORY;
  for (int i = 0; i < 3 && code == 0; i++) {
    int input = i == 0;
    if (!CreatePipe(input ? &child[i] : &own[i], input ? &own[i] : &child[i], NULL, 65536) ||
        !SetHandleInformation(child[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
      code = GetLastError();
    }
  }
  DWORD noWait = PIPE_NOWAIT;
  if (code == 0 && !SetNamedPipeHandleState(own[0], &noWait, NULL, NULL)) code = GetLastError();
  PROCESS_INFORMATION started = {0};
  if (code == 0) code = rae_win_create(file, line, environment, parts[1], child, &started);
  for (int i = 0; i < 3; i++) if (child[i]) CloseHandle(child[i]);
  free(line);
  free(environment);
  if (code != 0) {
    for (int i = 0; i < 3; i++) if (own[i]) CloseHandle(own[i]);
    free(kept);
    return rae_win_process_error(code);
  }
  kept->pid = started.dwProcessId;
  kept->process = started.hProcess;
  kept->job = CreateJobObjectW(NULL, NULL);
  if (kept->job && !AssignProcessToJobObject(kept->job, started.hProcess)) {
    CloseHandle(kept->job);
    kept->job = NULL;
  }
  ResumeThread(started.hThread);
  CloseHandle(started.hThread);
  AcquireSRWLockExclusive(&g_win_processes_lock);
  kept->next = g_win_processes;
  g_win_processes = kept;
  ReleaseSRWLockExclusive(&g_win_processes_lock);
  out[0] = (int64_t)started.dwProcessId;
  for (int i = 0; i < 3; i++) out[i + 1] = (int64_t)(intptr_t)own[i];
  return 0;
}

int64_t rae_ext_Process_spawn(uint8_t* blob, int64_t blobLength, int64_t argCount, int64_t envCount,
                              int64_t inherit, int64_t* out) {
  if (!blob || blobLength <= 0 || argCount < 0 || envCount < 0 || !out) return -EINVAL;
  int64_t strings = 2 + argCount + envCount, found = 0, at = 0;
  wchar_t** parts = calloc((size_t)strings, sizeof(wchar_t*));
  if (!parts) return -ENOMEM;
  while (found < strings && at < blobLength) {
    const uint8_t* end = memchr(blob + at, 0, (size_t)(blobLength - at));
    if (!end || !(parts[found] = rae_win_wide((const char*)blob + at))) break;
    found++;
    at = end - blob + 1;
  }
  int64_t result = found == strings ? rae_win_start(parts, argCount, envCount, inherit, out) : -EINVAL;
  for (int64_t i = 0; i < found; i++) free(parts[i]);
  free(parts);
  return result;
}

int64_t rae_ext_Process_read(int64_t fd, uint8_t* buffer, int64_t capacity) {
  if (fd < 0 || !buffer || capacity <= 0) return -EINVAL;
  HANDLE pipe = (HANDLE)(intptr_t)fd;
  DWORD ready = 0, got = 0;
  if (PeekNamedPipe(pipe, NULL, 0, NULL, &ready, NULL)) {
    if (ready == 0) return RAE_PROCESS_WOULD_BLOCK;
    if (ReadFile(pipe, buffer, capacity < (int64_t)ready ? (DWORD)capacity : ready, &got, NULL)) return got;
  }
  DWORD code = GetLastError();
  return code == ERROR_BROKEN_PIPE ? 0 : rae_win_process_error(code);
}

/* A pipe that does not wait takes nothing when all of a write does not fit, so a smaller part is
 * tried until one does */
int64_t rae_ext_Process_write(int64_t fd, uint8_t* buffer, int64_t offset, int64_t count) {
  if (fd < 0 || !buffer || count <= 0) return -EINVAL;
  for (DWORD part = count < 65536 ? (DWORD)count : 65536; part > 0; part /= 2) {
    DWORD put = 0;
    if (!WriteFile((HANDLE)(intptr_t)fd, buffer + offset, part, &put, NULL)) return -EPIPE;
    if (put > 0) return put;
  }
  return RAE_PROCESS_WOULD_BLOCK;
}

int64_t rae_ext_Process_close(int64_t fd) {
  if (fd < 0) return 0;
  return CloseHandle((HANDLE)(intptr_t)fd) ? 0 : -EBADF;
}

int64_t rae_ext_Process_signal(int64_t pid, int64_t which) {
  if (pid <= 0) return -EINVAL;
  UINT code = which == 2 ? 137 : (which == 1 ? 143 : 130);
  int64_t result = -ESRCH;
  AcquireSRWLockShared(&g_win_processes_lock);
  for (RaeWinProcess* one = g_win_processes; one; one = one->next) {
    if (one->pid != (DWORD)pid) continue;
    BOOL ended = one->job ? TerminateJobObject(one->job, code) : TerminateProcess(one->process, code);
    result = ended ? 0 : rae_win_process_error(GetLastError());
    break;
  }
  ReleaseSRWLockShared(&g_win_processes_lock);
  return result;
}

int64_t rae_ext_Process_exit(int64_t pid, int64_t block) {
  if (pid <= 0) return -2;
  AcquireSRWLockExclusive(&g_win_processes_lock);
  RaeWinProcess** place = &g_win_processes;
  while (*place && (*place)->pid != (DWORD)pid) place = &(*place)->next;
  RaeWinProcess* one = *place;
  int64_t result = -2;
  if (one) {
    if (WaitForSingleObject(one->process, 0) == WAIT_OBJECT_0) {
      DWORD code = 0;
      GetExitCodeProcess(one->process, &code);
      result = (int64_t)code;
      *place = one->next;
      CloseHandle(one->process);
      if (one->job) CloseHandle(one->job);
      free(one);
    } else {
      result = -1;
    }
  }
  ReleaseSRWLockExclusive(&g_win_processes_lock);
  if (result != -1 || !block) return result;
  HANDLE waited = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
  if (waited) {
    WaitForSingleObject(waited, INFINITE);
    CloseHandle(waited);
  }
  return rae_ext_Process_exit(pid, 0);
}
