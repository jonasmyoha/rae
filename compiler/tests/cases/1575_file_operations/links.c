#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

/* What the tree needs and Rae has no call for */
#ifdef _WIN32
/* no pipes in a folder there, and a link needs Developer Mode: neither is made, on any PC
 * (expected.windows.txt) */
#include <windows.h>
int64_t rae_ext_makeLinkAt(const char* target, const char* path) { (void)target; (void)path; return -1; }
int64_t rae_ext_makeHardLink(const char* path, const char* other) { return CreateHardLinkA(other, path, NULL) ? 0 : -1; }
int64_t rae_ext_makePipeAt(const char* path) { (void)path; return -1; }
#else
int64_t rae_ext_makeLinkAt(const char* target, const char* path) { return symlink(target, path); }
int64_t rae_ext_makeHardLink(const char* path, const char* other) { return link(path, other); }
int64_t rae_ext_makePipeAt(const char* path) { return mkfifo(path, 0600); }
#endif
