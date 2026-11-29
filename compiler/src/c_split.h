/* The generated C of a dev build in several files, compiled in parallel (c_split.c) */
#ifndef RAE_C_SPLIT_H
#define RAE_C_SPLIT_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#define C_SPLIT_MAX_PARTS 16

/* How many parts the C at `c_path` is compiled in: 1 (one file) unless it is a dev build's C, or a
 * release build's that can use ThinLTO (`thin_lto`), at least RAE_C_SPLIT_MIN_BYTES (default
 * 2 000 000) long; then RAE_C_PARTS, default the cores, at most 8 */
int c_split_parts_for(const char* c_path, bool dev, bool thin_lto);

/* Writes <c_path>.h and the parts <c_path>.<k>.c (k < parts) beside the C file, the part paths into
 * `paths`; the number of parts, 0 when it could not. `for_lto`: the parts are made for ThinLTO,
 * which needs more of the one file's shape to inline as it does (c_split.c) */
int c_split_write(const char* c_path, const char* runtime_dir, int parts, bool for_lto,
                  char paths[][PATH_MAX]);

/* Runs the shell commands at once (one process each); true when every one succeeded */
bool c_split_run_all(const char* const* commands, int count);

/* Compiles the parts with `commands` (one each), taking an object from the cache when the flags,
 * the runtime folder, the header and the part are the same as a build before (c_split.c); the
 * number taken from the cache, -1 when a compile failed. `flags` is the commands' part that is not
 * a path of this build. `objects` gets the object to link for each part: its file in the cache when
 * there is one (it stays, so a debugger reads the debug information from it). `pch`: use and make a
 * precompiled header of the parts' header (clang, a dev build). */
int c_split_compile(const char* const* commands, const char* flags, const char* c_path, const char* runtime_dir,
                    int parts, bool pch, char paths[][PATH_MAX], char objects[][PATH_MAX]);

/* The .dSYM beside a binary linked from objects (on Apple; elsewhere the binary holds it) */
void c_split_debug_info(const char* binary);

/* Removes the header, the parts and their objects */
void c_split_remove(const char* c_path, int parts);

#endif
