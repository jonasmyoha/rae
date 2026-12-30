/* runtime_files.c — what a folder's entries are, under lib/Files.
 *
 * Platform reason (docs/runtime-c-audit.md): readdir's and stat's per-OS
 * struct layouts and constants. Each function makes one call and holds no
 * policy; lib/Files says what a kind, a hidden file or a volume is.
 *
 * This module is included by rae_runtime.c after runtime_filesystem.c, whose
 * rae_file_errno_set it uses.
 */
#if defined(__APPLE__)
#include <sys/mount.h>
#elif !defined(__wasm__) && !defined(_WIN32)
#include <sys/statvfs.h>
#endif

#ifndef _WIN32
/* An entry's kind as lib/Files numbers it: 0 other, 1 file, 2 folder,
 * 3 symlink, -1 not known from readdir */
static int64_t rae_files_kind_of_mode(mode_t mode) {
  if (S_ISREG(mode)) return 1;
  if (S_ISDIR(mode)) return 2;
#ifdef S_ISLNK
  if (S_ISLNK(mode)) return 3;
#endif
  return 0;
}
#endif

/* The next entry of an open folder (rae_sys_dir_open), or NULL after the last
 * or on an error (the errno kept, 0 after the last). Valid until the next
 * call on the same folder. */
void* rae_ext_Files_nextEntry(void* folder) {
  if (!folder) return NULL;
  errno = 0;
  struct dirent* entry = readdir((DIR*)folder);
  rae_file_errno_set(entry ? 0 : errno);
  return entry;
}

rae_String rae_ext_Files_entryName(void* entry) {
  if (!entry) return (rae_String){NULL, 0, 0, 0};
  return rae_ext_rae_str_from_cstr((void*)((struct dirent*)entry)->d_name);
}

int64_t rae_ext_Files_entryKind(void* entry) {
  if (!entry) return -1;
#if defined(_WIN32)
  return -1;
#else
  switch (((struct dirent*)entry)->d_type) {
    case DT_REG: return 1;
    case DT_DIR: return 2;
    case DT_LNK: return 3;
    case DT_UNKNOWN: return -1;
    default: return 0;
  }
#endif
}

/* stat (`follow`) or lstat of `path` into eight words: the kind, the size, the
 * modified time in whole seconds and nanoseconds, 1 when the OS's hidden flag
 * is set, the device, the inode, the permission bits. 0, or -errno. */
int64_t rae_ext_Files_status(rae_String path, rae_Bool follow, void* words) {
  if (!path.data || !words) return -EINVAL;
#if defined(_WIN32)
  HANDLE file = rae_win_open_path(RAE_GUEST_PATH(path.data), FILE_READ_ATTRIBUTES, follow);
  if (file == INVALID_HANDLE_VALUE) { rae_win_failed(); return -(int64_t)errno; }
  BY_HANDLE_FILE_INFORMATION info;
  FILE_ATTRIBUTE_TAG_INFO tag = {0};
  BOOL read = GetFileInformationByHandle(file, &info) &&
              GetFileInformationByHandleEx(file, FileAttributeTagInfo, &tag, sizeof tag);
  if (!read) rae_win_failed();
  CloseHandle(file);
  if (!read) return -(int64_t)errno;
  bool link = (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
              (tag.ReparseTag == IO_REPARSE_TAG_SYMLINK || tag.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT);
  bool folder = info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
  /* 100 ns steps since 1601 */
  int64_t ticks = (int64_t)(((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime) -
                  116444736000000000LL;
  int64_t rest = ((ticks % 10000000) + 10000000) % 10000000;
  int64_t* out = (int64_t*)words;
  out[0] = link ? 3 : folder ? 2 : 1;
  out[1] = (int64_t)(((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow);
  out[2] = (ticks - rest) / 10000000;
  out[3] = rest * 100;
  out[4] = (info.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) ? 1 : 0;
  out[5] = (int64_t)info.dwVolumeSerialNumber;
  out[6] = (int64_t)(((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow);
  /* the one permission there is here: a file may be read-only */
  out[7] = folder ? 0755 : (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444 : 0644;
  return 0;
#else
  struct stat st;
  int failed = follow ? stat(RAE_GUEST_PATH(path.data), &st) : lstat(RAE_GUEST_PATH(path.data), &st);
  if (failed) return -(int64_t)errno;
  int64_t* out = (int64_t*)words;
  out[0] = rae_files_kind_of_mode(st.st_mode);
  out[1] = (int64_t)st.st_size;
  out[4] = 0;
#if defined(__APPLE__)
  out[2] = (int64_t)st.st_mtimespec.tv_sec;
  out[3] = (int64_t)st.st_mtimespec.tv_nsec;
  out[4] = (st.st_flags & UF_HIDDEN) ? 1 : 0;
#else
  out[2] = (int64_t)st.st_mtim.tv_sec;
  out[3] = (int64_t)st.st_mtim.tv_nsec;
#endif
  out[5] = (int64_t)st.st_dev;
  out[6] = (int64_t)st.st_ino;
  out[7] = (int64_t)(st.st_mode & 07777);
  return 0;
#endif
}

/* The flags of the volume `path` is on: 1 read-only, 2 removable, 4 not to be
 * shown to people (the last two where the OS says so), or -errno */
int64_t rae_ext_Files_volumeFlags(rae_String path) {
  if (!path.data) return -EINVAL;
#if defined(__APPLE__)
  struct statfs st;
  if (statfs(RAE_GUEST_PATH(path.data), &st) != 0) return -(int64_t)errno;
  return ((st.f_flags & MNT_RDONLY) ? 1 : 0) | ((st.f_flags & MNT_REMOVABLE) ? 2 : 0) |
         ((st.f_flags & MNT_DONTBROWSE) ? 4 : 0);
#elif defined(_WIN32)
  DWORD flags = 0;
  UINT kind = GetDriveTypeA(RAE_GUEST_PATH(path.data));
  if (!GetVolumeInformationA(RAE_GUEST_PATH(path.data), NULL, 0, NULL, NULL, &flags, NULL, 0)) {
    rae_win_failed();
    return -(int64_t)errno;
  }
  return ((flags & FILE_READ_ONLY_VOLUME) ? 1 : 0) | (kind == DRIVE_REMOVABLE || kind == DRIVE_CDROM ? 2 : 0);
#elif defined(__wasm__)
  return -ENOSYS;
#else
  struct statvfs st;
  if (statvfs(RAE_GUEST_PATH(path.data), &st) != 0) return -(int64_t)errno;
  return (st.f_flag & ST_RDONLY) ? 1 : 0;
#endif
}

#if defined(_WIN32)
/* The drives there are, a bit per letter from A */
int64_t rae_ext_Files_driveLetters(void) { return (int64_t)GetLogicalDrives(); }

/* The name a person gave the disk at `path` ("C:/"); empty for none */
rae_String rae_ext_Files_volumeLabel(rae_String path) {
  char label[(MAX_PATH + 1) * 3] = "";
  if (path.data) GetVolumeInformationA(RAE_GUEST_PATH(path.data), label, sizeof label, NULL, NULL, NULL, NULL, 0);
  return rae_ext_rae_str_from_cstr(label);
}
#endif
