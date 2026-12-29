/* rae_posix.c - see rae_posix.h (which the Makefile includes ahead of this file) */
#ifdef _WIN32

/* the real functions, here */
#undef realpath
#undef getcwd
#undef mkdir
#undef rename
#undef stat
#undef access
#undef getenv
#undef fclose
#undef fflush
#undef system
#undef kill

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <sys/utime.h>

static void slashes_forward(char* path) {
  for (; path && *path; path++) if (*path == '\\') *path = '/';
}

/* ---- files and paths ---- */

void rae_win_forward_slashes(int argc, char** argv) {
  for (int i = 1; i < argc && strcmp(argv[i], "--") != 0; i++) slashes_forward(argv[i]);
}

char* rae_win_realpath(const char* path, char* resolved) {
  if (!path || !path[0]) { errno = ENOENT; return NULL; }
  HANDLE file = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS, NULL);
  if (file == INVALID_HANDLE_VALUE) { errno = ENOENT; return NULL; }
  char found[PATH_MAX];
  DWORD length = GetFinalPathNameByHandleA(file, found, sizeof found, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  CloseHandle(file);
  if (length == 0 || length >= sizeof found) { errno = ENAMETOOLONG; return NULL; }
  /* \\?\C:\folder and \\?\UNC\server\share */
  char plain[PATH_MAX];
  if (strncmp(found, "\\\\?\\UNC\\", 8) == 0) snprintf(plain, sizeof plain, "//%s", found + 8);
  else snprintf(plain, sizeof plain, "%s", strncmp(found, "\\\\?\\", 4) == 0 ? found + 4 : found);
  slashes_forward(plain);
  if (!resolved) return _strdup(plain);
  strcpy(resolved, plain);
  return resolved;
}

char* rae_win_getcwd(char* buffer, size_t size) {
  char* found = _getcwd(buffer, (int)size);
  slashes_forward(found);
  return found;
}

/* `C:` alone is the drive's current folder: ask for its root. A trailing slash is not a name. */
int rae_win_stat(const char* path, struct stat* out) {
  char name[PATH_MAX];
  size_t length = strlen(path);
  if (length + 2 > sizeof name) { errno = ENAMETOOLONG; return -1; }
  memcpy(name, path, length + 1);
  while (length > 3 && (name[length - 1] == '/' || name[length - 1] == '\\')) name[--length] = '\0';
  if (length == 2 && name[1] == ':') strcpy(name + 2, "/");
  return stat(name, out);
}

int rae_win_mkdir(const char* path) {
  if (_mkdir(path) == 0) return 0;
  int failure = errno;
  struct stat found;
  errno = rae_win_stat(path, &found) == 0 && S_ISDIR(found.st_mode) ? EEXIST : failure;
  return -1;
}

int rae_win_rename(const char* from, const char* to) {
  /* a scanner or a reader can hold the target for a moment */
  for (int attempt = 0; attempt < 20; attempt++) {
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return 0;
    DWORD failure = GetLastError();
    if (failure != ERROR_ACCESS_DENIED && failure != ERROR_SHARING_VIOLATION) {
      errno = ENOENT;
      return -1;
    }
    Sleep(10);
  }
  errno = EACCES;
  return -1;
}

int rae_win_access(const char* path, int mode) {
  return _access(path, mode & 6);  /* the C library refuses X_OK */
}

int rae_win_utimes(const char* path) { return _utime(path, NULL); }

char* rae_win_mkdtemp(char* pattern) {
  size_t length = strlen(pattern);
  if (length < 6) { errno = EINVAL; return NULL; }
  static volatile LONG counter = 0;
  for (int attempt = 0; attempt < 1000; attempt++) {
    unsigned value = (unsigned)GetCurrentProcessId() * 7919u + (unsigned)InterlockedIncrement(&counter) * 104729u +
                     (unsigned)GetTickCount();
    snprintf(pattern + length - 6, 7, "%06x", value & 0xffffffu);
    if (_mkdir(pattern) == 0) return pattern;
    if (errno != EEXIST) return NULL;
  }
  return NULL;
}

ssize_t rae_win_readlink(const char* path, char* buffer, size_t size) {
  if (strcmp(path, "/proc/self/exe") != 0) { errno = EINVAL; return -1; }
  DWORD length = GetModuleFileNameA(NULL, buffer, (DWORD)size);
  if (length == 0 || length >= size) return -1;
  slashes_forward(buffer);
  return (ssize_t)length;
}

/* ---- environment ---- */

char* rae_win_getenv(const char* name) {
  static const char* const folders[] = { "HOME", "TMPDIR", "XDG_CACHE_HOME", "WGPU_NATIVE" };
  char* value = getenv(name);
  if (!value || !value[0]) {
    if (strcmp(name, "HOME") == 0) value = getenv("USERPROFILE");
    else if (strcmp(name, "TMPDIR") == 0) value = getenv("TEMP");
  }
  bool folder = strncmp(name, "RAE_", 4) == 0;
  for (size_t i = 0; i < sizeof folders / sizeof folders[0]; i++) if (strcmp(name, folders[i]) == 0) folder = true;
  if (folder && value && value[0] && value[1] == ':') slashes_forward(value);
  return value;
}

int rae_win_setenv(const char* name, const char* value, int overwrite) {
  if (!overwrite && getenv(name)) return 0;
  return _putenv_s(name, value) == 0 ? 0 : -1;
}

long rae_win_sysconf(int name) {
  (void)name;
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  return (long)info.dwNumberOfProcessors;
}

/* ---- open_memstream ---- */

typedef struct {
  FILE* file;
  char** text;     /* NULL: free for the next stream */
  size_t* length;
} MemoryStream;

static MemoryStream g_streams[256];
static size_t g_stream_count;
static SRWLOCK g_stream_lock = SRWLOCK_INIT;

static MemoryStream* stream_of(FILE* file) {
  for (size_t i = 0; i < g_stream_count; i++) {
    if (g_streams[i].file == file && g_streams[i].text) return &g_streams[i];
  }
  return NULL;
}

/* The bytes written so far, into the caller's text; the position stays at their end */
static int stream_publish(MemoryStream* stream) {
  if (fflush(stream->file) != 0) return EOF;
  long long length = _ftelli64(stream->file);
  if (length < 0) return EOF;
  char* text = realloc(*stream->text, (size_t)length + 1);
  if (!text) return EOF;
  *stream->text = text;
  _fseeki64(stream->file, 0, SEEK_SET);
  size_t got = fread(text, 1, (size_t)length, stream->file);
  text[got] = '\0';
  *stream->length = got;
  _fseeki64(stream->file, length, SEEK_SET);
  return got == (size_t)length ? 0 : EOF;
}

FILE* rae_win_open_memstream(char** text, size_t* length) {
  AcquireSRWLockExclusive(&g_stream_lock);
  MemoryStream* stream = NULL;
  for (size_t i = 0; i < g_stream_count && !stream; i++) if (!g_streams[i].text) stream = &g_streams[i];
  if (!stream && g_stream_count < sizeof g_streams / sizeof g_streams[0]) {
    char name[PATH_MAX];
    const char* folder = rae_win_getenv("TMPDIR");
    snprintf(name, sizeof name, "%s/rae_stream_%lu_%zu", folder ? folder : ".", GetCurrentProcessId(), g_stream_count);
    /* T and D: kept in memory where it fits, deleted when closed */
    FILE* file = fopen(name, "w+bTD");
    if (file) {
      setvbuf(file, NULL, _IOFBF, 1 << 16);
      stream = &g_streams[g_stream_count++];
      stream->file = file;
    }
  }
  if (stream) {
    *text = NULL;
    *length = 0;
    stream->text = text;
    stream->length = length;
    _fseeki64(stream->file, 0, SEEK_SET);
  }
  ReleaseSRWLockExclusive(&g_stream_lock);
  return stream ? stream->file : NULL;
}

int rae_win_fclose(FILE* file) {
  AcquireSRWLockExclusive(&g_stream_lock);
  MemoryStream* stream = stream_of(file);
  int result = 0;
  if (stream) {
    result = stream_publish(stream);
    stream->text = NULL;
  }
  ReleaseSRWLockExclusive(&g_stream_lock);
  return stream ? result : fclose(file);
}

int rae_win_fflush(FILE* file) {
  AcquireSRWLockExclusive(&g_stream_lock);
  MemoryStream* stream = file ? stream_of(file) : NULL;
  int result = stream ? stream_publish(stream) : 0;
  ReleaseSRWLockExclusive(&g_stream_lock);
  return stream ? result : fflush(file);
}

/* ---- processes ---- */

typedef struct { pid_t pid; HANDLE process; FILE* pipe; } Child;
static Child g_children[256];

static Child* child_of(pid_t pid) {
  for (size_t i = 0; i < sizeof g_children / sizeof g_children[0]; i++) {
    if (g_children[i].process && g_children[i].pid == pid) return &g_children[i];
  }
  return NULL;
}

/* One argument as the C library's argv parser reads it back */
static bool append_argument(char* line, size_t cap, size_t* used, const char* argument) {
  size_t at = *used;
  bool quoted = argument[0] == '\0' || strpbrk(argument, " \t\n\"") != NULL;
#define PUT(character) do { if (at + 1 >= cap) return false; line[at++] = (character); } while (0)
  if (at > 0) PUT(' ');
  if (quoted) PUT('"');
  for (const char* c = argument;; c++) {
    size_t slashes = 0;
    while (*c == '\\') { slashes++; c++; }
    if (*c == '\0') {
      for (size_t i = 0; i < slashes * (quoted ? 2 : 1); i++) PUT('\\');
      break;
    }
    for (size_t i = 0; i < slashes * (*c == '"' ? 2 : 1) + (*c == '"' ? 1 : 0); i++) PUT('\\');
    PUT(*c);
  }
  if (quoted) PUT('"');
#undef PUT
  line[at] = '\0';
  *used = at;
  return true;
}

/* Every program this one starts is in one job, which Windows ends when this process does: an app
 * never outlives its `rae run` or `rae watch`, also when that was stopped at once (a terminal's
 * stop, a script's kill) and could not pass anything on */
static void end_with_this_process(HANDLE process) {
  static HANDLE job = NULL;
  if (!job) {
    job = CreateJobObjectA(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof limits);
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
  }
  if (job) AssignProcessToJobObject(job, process);
}

static pid_t start(const char* program, char* line, const char* directory, HANDLE output) {
  Child* child = NULL;
  for (size_t i = 0; i < sizeof g_children / sizeof g_children[0] && !child; i++) {
    if (!g_children[i].process) child = &g_children[i];
  }
  if (!child) { errno = EAGAIN; return -1; }
  fflush(stdout);
  fflush(stderr);
  STARTUPINFOA startup;
  memset(&startup, 0, sizeof startup);
  startup.cb = sizeof startup;
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = output ? output : GetStdHandle(STD_OUTPUT_HANDLE);
  startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION started;
  if (!CreateProcessA(program, line, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, directory, &startup, &started)) {
    errno = ENOENT;
    return -1;
  }
  end_with_this_process(started.hProcess);
  ResumeThread(started.hThread);
  CloseHandle(started.hThread);
  child->pid = (pid_t)started.dwProcessId;
  child->process = started.hProcess;
  child->pipe = NULL;
  return child->pid;
}

pid_t rae_win_spawn(const char* const* argv, const char* directory) {
  char program[PATH_MAX];
  if (strpbrk(argv[0], "/\\")) {
    snprintf(program, sizeof program, "%s", argv[0]);
    /* an entry without its extension: app is app.exe */
    if (_access(program, 0) != 0) snprintf(program, sizeof program, "%s.exe", argv[0]);
  } else if (!SearchPathA(NULL, argv[0], ".exe", sizeof program, program, NULL)) {
    errno = ENOENT;
    return -1;
  }
  static char line[32768];
  size_t used = 0;
  for (size_t i = 0; argv[i]; i++) {
    if (!append_argument(line, sizeof line, &used, argv[i])) { errno = E2BIG; return -1; }
  }
  return start(program, line, directory, NULL);
}

/* The command goes to the shell in its environment: no second set of quoting rules */
#define SHELL_COMMAND_ENV "WINDOWS_SH_COMMAND"

static pid_t start_shell(const char* command, HANDLE output) {
  char shell[PATH_MAX];
  if (!SearchPathA(NULL, "sh", ".exe", sizeof shell, shell, NULL)) {
    fprintf(stderr, "error: no POSIX shell (sh.exe) on PATH; install MSYS2 (https://www.msys2.org), or set RAE_MSYS2 to "
                    "its folder\n");
    errno = ENOENT;
    return -1;
  }
  if (strlen(command) > 32000) { errno = E2BIG; return -1; }
  _putenv_s(SHELL_COMMAND_ENV, command);
  char line[] = "sh -c \"eval \\\"$" SHELL_COMMAND_ENV "\\\"\"";
  pid_t pid = start(shell, line, NULL, output);
  _putenv_s(SHELL_COMMAND_ENV, "");
  return pid;
}

pid_t rae_win_spawn_shell(const char* command) { return start_shell(command, NULL); }

/* A process's exit code as a POSIX wait status: an exception is the signal it stands for */
static int wait_status(DWORD code) {
  if (code == 0xC0000005u || code == 0xC00000FDu) return SIGSEGV;
  if (code == 0xC000013Au) return SIGINT;
  if (code == 0xC000001Du) return SIGILL;
  if (code >= 0xC0000000u) return SIGABRT;
  return (int)(code & 0xff) << 8;
}

pid_t rae_win_waitpid(pid_t pid, int* status, int options) {
  Child* child = child_of(pid);
  if (!child) { errno = ECHILD; return -1; }
  DWORD waited = WaitForSingleObject(child->process, (options & WNOHANG) ? 0 : INFINITE);
  if (waited == WAIT_TIMEOUT) return 0;
  DWORD code = 1;
  GetExitCodeProcess(child->process, &code);
  CloseHandle(child->process);
  child->process = NULL;
  if (status) *status = wait_status(code);
  return pid;
}

int rae_win_kill(pid_t pid, int signal_number) {
  Child* child = child_of(pid);
  if (!child) { errno = ESRCH; return -1; }
  if (signal_number == 0) return 0;
  return TerminateProcess(child->process, (UINT)(128 + signal_number)) ? 0 : -1;
}

int rae_win_system(const char* command) {
  pid_t pid = start_shell(command, NULL);
  if (pid < 0) return -1;
  int status = -1;
  rae_win_waitpid(pid, &status, 0);
  return status;
}

FILE* rae_win_popen(const char* command, const char* mode) {
  if (mode[0] != 'r') { errno = EINVAL; return NULL; }
  SECURITY_ATTRIBUTES inherit = { sizeof inherit, NULL, TRUE };
  HANDLE read_end, write_end;
  if (!CreatePipe(&read_end, &write_end, &inherit, 0)) return NULL;
  SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);
  pid_t pid = start_shell(command, write_end);
  CloseHandle(write_end);
  if (pid < 0) { CloseHandle(read_end); return NULL; }
  FILE* pipe = _fdopen(_open_osfhandle((intptr_t)read_end, _O_RDONLY | _O_BINARY), "rb");
  child_of(pid)->pipe = pipe;
  return pipe;
}

int rae_win_pclose(FILE* stream) {
  pid_t pid = -1;
  for (size_t i = 0; i < sizeof g_children / sizeof g_children[0]; i++) {
    if (g_children[i].process && g_children[i].pipe == stream) pid = g_children[i].pid;
  }
  fclose(stream);
  int status = -1;
  if (pid >= 0) rae_win_waitpid(pid, &status, 0);
  return status;
}

int rae_win_sigaction(int signal_number, const struct sigaction* action, struct sigaction* previous) {
  if (signal_number != SIGINT && signal_number != SIGTERM) return 0;
  void (*old)(int) = signal(signal_number, action && action->sa_handler ? action->sa_handler : SIG_DFL);
  if (previous) {
    memset(previous, 0, sizeof *previous);
    previous->sa_handler = old == SIG_ERR ? SIG_DFL : old;
  }
  return 0;
}

/* ---- start of the program ---- */

/* `sh`, `clang` and `shasum` from an MSYS2 that is installed but not on PATH (a plain Windows terminal):
 * $RAE_MSYS2, default C:/msys64. They go first: Windows has a `bash` of its own, which starts
 * WSL, and a package's build script asks for `bash` */
static void find_tools(void) {
  char found[PATH_MAX];
  bool has_clang = SearchPathA(NULL, "clang", ".exe", sizeof found, found, NULL) != 0;
  bool has_shell = SearchPathA(NULL, "sh", ".exe", sizeof found, found, NULL) != 0;
  bool has_shasum = SearchPathA(NULL, "shasum", NULL, sizeof found, found, NULL) != 0;
  if (has_clang && has_shell && has_shasum) return;
  const char* root = getenv("RAE_MSYS2");
  if (!root || !root[0]) root = "C:/msys64";
  char probe[PATH_MAX];
  snprintf(probe, sizeof probe, "%s/usr/bin/sh.exe", root);
  if (_access(probe, 0) != 0) return;
  static char path[32768];
  const char* old = getenv("PATH");
  int length = snprintf(path, sizeof path, "%s%s%s%s%s%s%s", has_clang ? "" : root,
                        has_clang ? "" : "/clang64/bin;", has_shell ? "" : root, has_shell ? "" : "/usr/bin;",
                        old ? old : "", has_shasum ? "" : ";", has_shasum ? "" : root);
  if (!has_shasum && length > 0 && (size_t)length < sizeof path) {
    length += snprintf(path + length, sizeof path - (size_t)length, "/usr/bin/core_perl");
  }
  if (length <= 0 || (size_t)length >= sizeof path) return;
  for (char* c = path; *c; c++) if (*c == '/') *c = '\\';
  _putenv_s("PATH", path);
}

/* An MSYS2 shell without HOME makes one up (/home/<user>), so the git it starts would miss the
 * user's own .gitconfig, and with it their sign-in: it gets the Windows home folder instead */
static void find_home(void) {
  const char* home = rae_win_getenv("HOME"); /* USERPROFILE when unset */
  if (home && home[0]) _putenv_s("HOME", home);
}

__attribute__((constructor)) static void rae_posix_start(void) {
  _set_fmode(_O_BINARY);
  _setmode(0, _O_BINARY);
  _setmode(1, _O_BINARY);
  _setmode(2, _O_BINARY);
  find_tools();
  find_home();
}

#else
typedef int rae_posix_unused;
#endif
