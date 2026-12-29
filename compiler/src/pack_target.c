#include "pack_target.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "diag.h"
#include "raepack.h"

PackTargetSelection g_pack_target;

bool pack_target_is_backend_name(const char* name) {
  return name && (strcmp(name, "compiled") == 0 || strcmp(name, "wasm") == 0 || strcmp(name, "hosted") == 0);
}

static bool str_is(Str text, const char* literal) {
  size_t n = strlen(literal);
  return text.len == n && text.data && memcmp(text.data, literal, n) == 0;
}

/* `rel` against `base` (an absolute `rel` as it is), resolved to a real path; NULL when it is not
 * there */
static char* pack_target_resolve(const char* base, Str rel) {
  char joined[PATH_MAX * 2];
  if (rel.len > 0 && (rel.data[0] == '/' || (rel.len > 1 && rel.data[1] == ':'))) {
    snprintf(joined, sizeof joined, "%.*s", (int)rel.len, rel.data);
  } else {
    snprintf(joined, sizeof joined, "%s/%.*s", base, (int)rel.len, rel.data);
  }
  return realpath(joined, NULL);
}

static void pack_target_list(const RaePack* pack, char* out, size_t cap) {
  out[0] = '\0';
  size_t used = 0;
  for (const RaePackTarget* t = pack->targets; t; t = t->next) {
    int n = snprintf(out + used, cap - used, "%s%.*s", used ? ", " : "", (int)t->id.len, t->id.data);
    if (n < 0 || (size_t)n >= cap - used) break;
    used += (size_t)n;
  }
}

bool pack_target_select(const char* pack_path, const char* name) {
  memset(&g_pack_target, 0, sizeof g_pack_target);
  bool named = name && name[0] != '\0';
  bool backend_name = named && pack_target_is_backend_name(name);
  if (!pack_path) {
    if (named && !backend_name) {
      fprintf(stderr, "error: --target %s names a pack target, and there is no .raepack here\n", name);
      return false;
    }
    return true;
  }
  RaePack pack;
  diag_set_quiet(!named || backend_name);
  bool parsed = raepack_parse_file(pack_path, &pack, false);
  diag_set_quiet(false);
  if (!parsed) {
    if (named && !backend_name) {
      fprintf(stderr, "error: %s does not parse, so its target '%s' cannot be built\n", pack_path, name);
      return false;
    }
    return true;
  }
  const RaePackTarget* target = NULL;
  if (named) {
    target = raepack_find_target(&pack, str_from_cstr(name));
    if (!target && !backend_name) {
      char targets[512];
      pack_target_list(&pack, targets, sizeof targets);
      fprintf(stderr, "error: %s has no target '%s' (its targets: %s)\n", pack_path, name, targets);
      raepack_free(&pack);
      return false;
    }
  } else if (pack.default_target.len > 0) {
    target = raepack_find_target(&pack, pack.default_target);
  }
  if (!target) {
    raepack_free(&pack);
    return true;
  }
  g_pack_target.selected = true;
  snprintf(g_pack_target.id, sizeof g_pack_target.id, "%.*s", (int)target->id.len, target->id.data);
  char dir[PATH_MAX];
  snprintf(dir, sizeof dir, "%s", pack_path);
  char* slash = strrchr(dir, '/');
  if (slash) *slash = '\0'; else snprintf(dir, sizeof dir, ".");
  char* real_dir = realpath(dir, NULL);
  snprintf(g_pack_target.pack_dir, sizeof g_pack_target.pack_dir, "%s", real_dir ? real_dir : dir);
  free(real_dir);
  if (str_is(target->id, "wasm")) g_pack_target.backend = PACK_TARGET_BACKEND_WASM;
  else if (str_is(target->id, "hosted")) g_pack_target.backend = PACK_TARGET_BACKEND_HOSTED;
  else g_pack_target.backend = PACK_TARGET_BACKEND_COMPILED;
  if (target->entry.len > 0) {
    char* entry = pack_target_resolve(g_pack_target.pack_dir, target->entry);
    if (entry) {
      snprintf(g_pack_target.entry, sizeof g_pack_target.entry, "%s", entry);
      g_pack_target.has_entry = true;
      free(entry);
    }
  }
  /* one source `.`: the build compiles what it always did */
  bool only_here = target->source_count == 1 && target->sources
                   && (str_is(target->sources->path, ".") || str_is(target->sources->path, "./"));
  if (!only_here && target->source_count > 0) {
    g_pack_target.narrow = true;
    for (const RaePackSource* source = target->sources; source; source = source->next) {
      if (g_pack_target.source_count >= PACK_TARGET_MAX_SOURCES) {
        fprintf(stderr, "error: target '%s' lists more than %d sources\n", g_pack_target.id, PACK_TARGET_MAX_SOURCES);
        raepack_free(&pack);
        return false;
      }
      char* resolved = pack_target_resolve(g_pack_target.pack_dir, source->path);
      struct stat st;
      if (!resolved || stat(resolved, &st) != 0) {
        fprintf(stderr, "error: source '%.*s' of target '%s' (%s) does not exist\n",
                (int)source->path.len, source->path.data, g_pack_target.id, pack_path);
        free(resolved);
        raepack_free(&pack);
        return false;
      }
      g_pack_target.source_is_dir[g_pack_target.source_count] = S_ISDIR(st.st_mode);
      g_pack_target.sources[g_pack_target.source_count++] = resolved;
    }
  }
  raepack_free(&pack);
  return true;
}

const char* pack_target_source_root_of(const char* path) {
  if (!g_pack_target.narrow || !path) return NULL;
  const char* best = NULL;
  size_t best_len = 0;
  static char file_folder[PATH_MAX];
  for (size_t i = 0; i < g_pack_target.source_count; i++) {
    if (!g_pack_target.source_is_dir[i]) {
      /* a listed file: its module path is its own name */
      if (strcmp(path, g_pack_target.sources[i]) == 0) {
        snprintf(file_folder, sizeof file_folder, "%s", path);
        char* slash = strrchr(file_folder, '/');
        if (slash) *slash = '\0';
        return file_folder;
      }
      continue;
    }
    const char* root = g_pack_target.sources[i];
    size_t n = strlen(root);
    if (strncmp(path, root, n) == 0 && path[n] == '/' && n > best_len) {
      best = root;
      best_len = n;
    }
  }
  return best;
}
