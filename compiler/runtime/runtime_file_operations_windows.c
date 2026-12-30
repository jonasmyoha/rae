/* runtime_file_operations_windows.c - the calls under lib/Files' operations, on Windows: what each
 * answers is in runtime_file_operations.c, which includes this file.
 *
 * Making a link needs Windows' Developer Mode (or an administrator); without it makeLink answers
 * -EPERM. There is no trash call here yet, so lib/Files has no trash on Windows. */

static int64_t rae_files_answer(BOOL done) {
  if (done) return 0;
  rae_win_failed();
  return -(int64_t)errno;
}

#define RAE_FILES_CALL(expression) ((expression) == 0 ? 0 : -(int64_t)errno)
#define RAE_FILES_PATH(path) RAE_GUEST_PATH((path).data)

int64_t rae_ext_Files_openRead(rae_String path) {
  int fd = open(RAE_FILES_PATH(path), O_RDONLY | O_BINARY | O_NOINHERIT);
  return fd >= 0 ? (int64_t)fd : -(int64_t)errno;
}

int64_t rae_ext_Files_createNew(rae_String path) {
  int fd = open(RAE_FILES_PATH(path), O_WRONLY | O_CREAT | O_EXCL | O_BINARY | O_NOINHERIT, _S_IREAD | _S_IWRITE);
  return fd >= 0 ? (int64_t)fd : -(int64_t)errno;
}

int64_t rae_ext_Files_readChunk(int64_t fd, void* bytes, int64_t count) {
  int got = _read((int)fd, bytes, (unsigned)count);
  return got >= 0 ? (int64_t)got : -(int64_t)errno;
}

int64_t rae_ext_Files_writeChunk(int64_t fd, const void* bytes, int64_t from, int64_t count) {
  int put = _write((int)fd, (const uint8_t*)bytes + from, (unsigned)count);
  return put >= 0 ? (int64_t)put : -(int64_t)errno;
}

int64_t rae_ext_Files_syncFile(int64_t fd) { return RAE_FILES_CALL(fsync((int)fd)); }

int64_t rae_ext_Files_closeFile(int64_t fd) { return RAE_FILES_CALL(close((int)fd)); }

int64_t rae_ext_Files_clone(rae_String path, rae_String copy) {
  (void)path; (void)copy;
  return -ENOTSUP;
}

int64_t rae_ext_Files_copyMetadata(rae_String path, rae_String copy) {
  (void)path; (void)copy;
  return -ENOTSUP;
}

int64_t rae_ext_Files_setTimes(rae_String path, int64_t seconds, int64_t nanoseconds) {
  HANDLE file = rae_win_open_path(RAE_FILES_PATH(path), FILE_WRITE_ATTRIBUTES, false);
  if (file == INVALID_HANDLE_VALUE) return rae_files_answer(FALSE);
  /* 100 ns steps since 1601 */
  uint64_t ticks = (uint64_t)(seconds * 10000000 + nanoseconds / 100 + 116444736000000000LL);
  FILETIME when = {(DWORD)ticks, (DWORD)(ticks >> 32)};
  int64_t answer = rae_files_answer(SetFileTime(file, NULL, &when, &when));
  CloseHandle(file);
  return answer;
}

/* The head of what FSCTL_GET_REPARSE_POINT gives; the DDK's header has it, not the SDK's */
typedef struct {
  ULONG tag;
  USHORT length, reserved, substituteOffset, substituteLength, printOffset, printLength;
} RaeWinLink;

rae_String rae_ext_Files_readLink(rae_String path) {
  rae_String none = {NULL, 0, 0, 0};
  HANDLE file = rae_win_open_path(RAE_FILES_PATH(path), 0, false);
  if (file == INVALID_HANDLE_VALUE) { rae_win_failed(); rae_file_errno_set(errno); return none; }
  union { RaeWinLink link; uint8_t bytes[MAXIMUM_REPARSE_DATA_BUFFER_SIZE]; } data;
  DWORD size = 0;
  BOOL read = DeviceIoControl(file, FSCTL_GET_REPARSE_POINT, NULL, 0, &data, sizeof data, &size, NULL);
  if (!read) rae_win_failed();
  CloseHandle(file);
  bool symbolic = read && data.link.tag == IO_REPARSE_TAG_SYMLINK;
  if (!symbolic && !(read && data.link.tag == IO_REPARSE_TAG_MOUNT_POINT)) {
    rae_file_errno_set(read ? EINVAL : errno);
    return none;
  }
  /* a symlink has a word of flags before its names */
  const uint8_t* names = data.bytes + sizeof(RaeWinLink) + (symbolic ? 4 : 0);
  char target[4096 * 3];
  int length = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)(names + data.link.printOffset),
                                   data.link.printLength / 2, target, sizeof target - 1, NULL, NULL);
  if (length <= 0) { rae_file_errno_set(ENAMETOOLONG); return none; }
  target[length] = 0;
  rae_win_forward_slashes(target);
  rae_file_errno_set(0);
  return rae_ext_rae_str_from_cstr(target);
}

/* Windows makes a link for a file or for a folder: which, is what the target is now, read from the
 * link's folder when it is relative */
int64_t rae_ext_Files_makeLink(rae_String target, rae_String path) {
  const char* to = RAE_FILES_PATH(target);
  const char* at = RAE_FILES_PATH(path);
  if (!to || !at) return -EINVAL;
  char full[4096], native[4096];
  const char* name = strrchr(at, '/');
  bool absolute = to[0] == '/' || to[0] == '\\' || (to[0] && to[1] == ':');
  int length = snprintf(full, sizeof full, "%.*s%s", absolute || !name ? 0 : (int)(name - at + 1), at, to);
  if (length >= (int)sizeof full || strlen(to) >= sizeof native) return -ENAMETOOLONG;
  DWORD kind = GetFileAttributesA(full);
  strcpy(native, to);
  for (char* slash = native; *slash; slash++) if (*slash == '/') *slash = '\\';
  DWORD flags = 2 /* SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE */;
  if (kind != INVALID_FILE_ATTRIBUTES && (kind & FILE_ATTRIBUTE_DIRECTORY)) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
  return rae_files_answer(CreateSymbolicLinkA(at, native, flags));
}

int64_t rae_ext_Files_makeFolder(rae_String path, int64_t mode) {
  (void)mode;
  return rae_files_answer(CreateDirectoryA(RAE_FILES_PATH(path), NULL));
}

int64_t rae_ext_Files_removeFile(rae_String path) { return RAE_FILES_CALL(rae_win_unlink(RAE_FILES_PATH(path))); }

int64_t rae_ext_Files_removeFolder(rae_String path) { return RAE_FILES_CALL(rae_win_rmdir(RAE_FILES_PATH(path))); }

int64_t rae_ext_Files_renameExclusive(rae_String path, rae_String to) {
  return rae_files_answer(MoveFileExA(RAE_FILES_PATH(path), RAE_FILES_PATH(to), 0));
}

int64_t rae_ext_Files_renameAsIs(rae_String path, rae_String to) {
  return rae_files_answer(MoveFileExA(RAE_FILES_PATH(path), RAE_FILES_PATH(to), MOVEFILE_REPLACE_EXISTING));
}

rae_String rae_ext_Files_realPath(rae_String path) {
  rae_String none = {NULL, 0, 0, 0};
  HANDLE file = path.data ? rae_win_open_path(RAE_FILES_PATH(path), 0, true) : INVALID_HANDLE_VALUE;
  if (file == INVALID_HANDLE_VALUE) return none;
  char found[4096];
  DWORD length = GetFinalPathNameByHandleA(file, found, sizeof found, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  CloseHandle(file);
  if (length == 0 || length >= sizeof found) return none;
  rae_win_forward_slashes(found);
  /* //?/C:/folder and //?/UNC/server/share */
  char* plain = found;
  if (strncmp(found, "//?/UNC/", 8) == 0) { plain = found + 6; plain[0] = '/'; }
  else if (strncmp(found, "//?/", 4) == 0) plain = found + 4;
  return rae_ext_rae_str_from_cstr(plain);
}

int64_t rae_ext_Files_processId(void) { return (int64_t)GetCurrentProcessId(); }

int64_t rae_ext_Files_userId(void) { return 0; }
