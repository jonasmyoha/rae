#ifndef PACK_TARGET_H
#define PACK_TARGET_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

/* The pack target a `rae run`, `build` or `watch` builds (docs/raepack-targets-proposal.md): the one
 * `--target <name>` names, else the pack's `defaultTarget`. Its `sources` are the compiled set: a
 * folder recursively, a file as it is, a path outside the project root allowed. A target whose only
 * source is `.` compiles what a build compiled before targets were read (`narrow` false). */
#define PACK_TARGET_MAX_SOURCES 64

typedef enum {
  PACK_TARGET_BACKEND_NONE = 0,
  PACK_TARGET_BACKEND_COMPILED,
  PACK_TARGET_BACKEND_WASM,
  PACK_TARGET_BACKEND_HOSTED
} PackTargetBackend;

typedef struct {
  bool selected;
  char id[128];
  char pack_dir[PATH_MAX];
  char entry[PATH_MAX];
  bool has_entry;
  bool narrow;
  char* sources[PACK_TARGET_MAX_SOURCES];
  bool source_is_dir[PACK_TARGET_MAX_SOURCES];
  size_t source_count;
  PackTargetBackend backend;
} PackTargetSelection;

extern PackTargetSelection g_pack_target;

/* Is `name` one of the backend names `--target` has always taken? */
bool pack_target_is_backend_name(const char* name);

/* Choose the target of the pack at `pack_path` (NULL: none found): `name` from `--target` (NULL:
 * the pack's defaultTarget). A named target that the pack lacks, a source that does not exist, or
 * a name with no pack is an error printed here (false). A backend name the pack has no target for
 * is not an error: the build is as before. */
bool pack_target_select(const char* pack_path, const char* name);

/* The source folder of the selected narrow target that holds `path`, for a module path relative
 * to it (a source outside the project root); NULL when none does */
const char* pack_target_source_root_of(const char* path);

#endif /* PACK_TARGET_H */
