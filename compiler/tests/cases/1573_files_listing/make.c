#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/types.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

/* What a test tree needs and Rae has no call for: a symlink, a pipe, the
 * OS's hidden flag (false where there is none) */
#ifdef _WIN32
/* no pipes in a folder there, and a link needs Developer Mode: neither is made, on any PC
 * (expected.windows.txt) */
int64_t rae_ext_makeLink(const char* target, const char* path) { (void)target; (void)path; return -1; }
int64_t rae_ext_makePipe(const char* path) { (void)path; return -1; }
#else
int64_t rae_ext_makeLink(const char* target, const char* path) { return symlink(target, path); }
int64_t rae_ext_makePipe(const char* path) { return mkfifo(path, 0600); }
#endif
int64_t rae_ext_hide(const char* path) {
#if defined(__APPLE__)
  return chflags(path, UF_HIDDEN);
#elif defined(_WIN32)
  return SetFileAttributesA(path, FILE_ATTRIBUTE_HIDDEN) ? 0 : -1;
#else
  (void)path;
  return -1;
#endif
}
