/* The emit cache: a build whose inputs are all as in a build before takes that build's C instead of
 * checking and emitting the program again (docs/split-c-compile-experiment.md, "A rebuild after one
 * edit"). On 106_mobile_ui that is the 1.4 s of sema and emit; the module graph is still loaded,
 * since it is what says which files are inputs.
 *
 * The key hashes (FNV-1a, two 64-bit hashes):
 *   - the compiler binary (its path, size and modification time),
 *   - the command line and the working folder,
 *   - every RAE_* environment variable (many decide the emitted C; one that does not only costs a
 *     miss),
 *   - every module file of the program, by path and content.
 * An entry also lists the other files the build read or looked for (embedText's and
 * shader(files:)'s), each with the hash of its content (zeros for one that was not there); a lookup
 * reads them again, and any difference is a miss.
 *
 * What is kept: a C file of at least RAE_EMIT_CACHE_MIN_BYTES (default 2 MB; a smaller program
 * emits in a fraction of a second), from a build that printed no warning (the entry would not print
 * it again). $XDG_CACHE_HOME/rae/emit/<key>.c and <key>.meta (default ~/.cache/rae/emit), the
 * RAE_EMIT_CACHE_KEEP (default 8) most recently used. The C names its own path in its `#line` directives (c_lines.c); a hit writes the new path
 * there. RAE_EMIT_CACHE=off turns it off, and so does a check or report that runs during the emit
 * (RAE_CHECK_TYPES=1, RAE_CHECK_INSTANCES=1 or error, which the test suite sets, and the trace and
 * dump variables): a hit would skip it. */
#include "emit_cache.h"

#include <dirent.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef _WIN32  /* (stdlib.h declares it there) */
extern char** environ;
#endif

#define EMIT_CACHE_KEEP 8

typedef struct {
  char* path;
  char hash[33];
} EmitInput;

static struct {
  bool active;
  char key[33];
  EmitInput* inputs;
  size_t input_count, input_cap;
} g_cache;

typedef struct {
  uint64_t first, second;
} Hash2;

static void hash_bytes(Hash2* hash, const void* data, size_t length) {
  const unsigned char* bytes = data;
  for (size_t i = 0; i < length; i++) {
    hash->first ^= bytes[i];
    hash->first *= 1099511628211ULL;
    hash->second ^= bytes[i] ^ 0x5a;
    hash->second *= 1099511628211ULL;
  }
}

static void hash_text(Hash2* hash, const char* text) { hash_bytes(hash, text, strlen(text) + 1); }

static Hash2 hash_start(void) { return (Hash2){ 0xcbf29ce484222325ULL, 0x84222325cbf29ce4ULL }; }

static char* read_all(const char* path, size_t* length) {
  FILE* file = fopen(path, "rb");
  if (!file) return NULL;
  fseek(file, 0, SEEK_END);
  long size = ftell(file);
  fseek(file, 0, SEEK_SET);
  if (size < 0) { fclose(file); return NULL; }
  char* data = malloc((size_t)size + 1);
  size_t got = fread(data, 1, (size_t)size, file);
  fclose(file);
  data[got] = '\0';
  *length = got;
  return data;
}

/* The hash of a file's content as 32 hex digits; false when it cannot be read */
static bool file_hash(const char* path, char out[33]) {
  size_t length = 0;
  char* data = read_all(path, &length);
  if (!data) return false;
  Hash2 hash = hash_start();
  hash_bytes(&hash, data, length);
  free(data);
  snprintf(out, 33, "%016llx%016llx", (unsigned long long)hash.first, (unsigned long long)hash.second);
  return true;
}

static void cache_dir(char* out, size_t cap) {
  const char* xdg = getenv("XDG_CACHE_HOME");
  if (xdg && xdg[0]) snprintf(out, cap, "%s/rae/emit", xdg);
  else {
    const char* home = getenv("HOME");
    snprintf(out, cap, "%s/.cache/rae/emit", home ? home : ".");
  }
}

static void make_folders(const char* path) {
  char partial[PATH_MAX];
  snprintf(partial, sizeof partial, "%s", path);
  for (char* p = partial + 1; *p; p++) {
    if (*p != '/') continue;
    *p = '\0';
    mkdir(partial, 0755);
    *p = '/';
  }
  mkdir(partial, 0755);
}

static void free_inputs(void) {
  for (size_t i = 0; i < g_cache.input_count; i++) free(g_cache.inputs[i].path);
  free(g_cache.inputs);
  g_cache.inputs = NULL;
  g_cache.input_count = g_cache.input_cap = 0;
}

void emit_cache_begin(const char* const* files, size_t count, int argc, char** argv) {
  free_inputs();
  g_cache.active = false;
  const char* setting = getenv("RAE_EMIT_CACHE");
  if (setting && strcmp(setting, "off") == 0) return;
  /* (a check or a report that runs during the emit: a hit would skip it) */
  const char* check_types = getenv("RAE_CHECK_TYPES");
  const char* check_instances = getenv("RAE_CHECK_INSTANCES");
  if (check_types && strcmp(check_types, "1") == 0) return;
  if (check_instances && (strcmp(check_instances, "1") == 0 || strcmp(check_instances, "error") == 0)) return;
  static const char* const reports[] = { "RAE_LOOP_VERSIONING_TRACE", "RAE_TWIN_DEBUG", "RAE_DUMP_QUALSITES" };
  for (size_t i = 0; i < sizeof reports / sizeof reports[0]; i++) if (getenv(reports[i])) return;
  Hash2 hash = hash_start();
  char exe[PATH_MAX] = "";
#if defined(__APPLE__)
  uint32_t size = sizeof exe;
  if (_NSGetExecutablePath(exe, &size) != 0) return;
#else
  ssize_t got = readlink("/proc/self/exe", exe, sizeof exe - 1);
  if (got <= 0) return;
  exe[got] = '\0';
#endif
  struct stat st;
  if (stat(exe, &st) != 0) return;
  long long stamp[2] = { (long long)st.st_size, (long long)st.st_mtime };
  hash_text(&hash, exe);
  hash_bytes(&hash, stamp, sizeof stamp);
  for (int i = 0; i < argc; i++) hash_text(&hash, argv[i]);
  char cwd[PATH_MAX];
  if (getcwd(cwd, sizeof cwd)) hash_text(&hash, cwd);
  for (char** variable = environ; variable && *variable; variable++) {
    if (strncmp(*variable, "RAE_", 4) == 0) hash_text(&hash, *variable);
  }
  for (size_t i = 0; i < count; i++) {
    if (!files[i]) continue;
    hash_text(&hash, files[i]);
    size_t length = 0;
    char* data = read_all(files[i], &length);
    if (!data) return;
    hash_bytes(&hash, data, length);
    free(data);
  }
  snprintf(g_cache.key, sizeof g_cache.key, "%016llx%016llx", (unsigned long long)hash.first,
           (unsigned long long)hash.second);
  g_cache.active = true;
}

void emit_cache_note_input(const char* path) {
  if (!g_cache.active || !path) return;
  for (size_t i = 0; i < g_cache.input_count; i++) if (strcmp(g_cache.inputs[i].path, path) == 0) return;
  char hash[33];
  if (!file_hash(path, hash)) snprintf(hash, sizeof hash, "%032d", 0);  /* (no such file: all zeros) */
  if (g_cache.input_count == g_cache.input_cap) {
    g_cache.input_cap = g_cache.input_cap ? g_cache.input_cap * 2 : 16;
    g_cache.inputs = realloc(g_cache.inputs, g_cache.input_cap * sizeof(EmitInput));
  }
  g_cache.inputs[g_cache.input_count].path = strdup(path);
  memcpy(g_cache.inputs[g_cache.input_count].hash, hash, 33);
  g_cache.input_count++;
}

/* `text` with every `"<from>"` written `"<to>"`, into `out` */
static bool write_replaced(FILE* out, const char* text, size_t length, const char* from, const char* to) {
  char quoted_from[PATH_MAX + 4];
  snprintf(quoted_from, sizeof quoted_from, "\"%s\"", from);
  size_t from_length = strlen(quoted_from);
  const char* at = text;
  const char* end = text + length;
  bool ok = true;
  while (at < end) {
    const char* found = (from[0] && strcmp(from, to) != 0) ? strstr(at, quoted_from) : NULL;
    if (!found || found >= end) {
      ok = fwrite(at, 1, (size_t)(end - at), out) == (size_t)(end - at) && ok;
      break;
    }
    ok = fwrite(at, 1, (size_t)(found - at), out) == (size_t)(found - at) && ok;
    ok = fprintf(out, "\"%s\"", to) > 0 && ok;
    at = found + from_length;
  }
  return ok;
}

bool emit_cache_fetch(const char* out_path, EmitCacheShaderParts* shader_parts) {
  shader_parts->paths = NULL;
  shader_parts->count = 0;
  if (!g_cache.active) return false;
  char dir[PATH_MAX];
  cache_dir(dir, sizeof dir);
  char meta_path[PATH_MAX + 64], c_path[PATH_MAX + 64];
  snprintf(meta_path, sizeof meta_path, "%s/%s.meta", dir, g_cache.key);
  snprintf(c_path, sizeof c_path, "%s/%s.c", dir, g_cache.key);
  FILE* meta = fopen(meta_path, "r");
  if (!meta) return false;
  char line[PATH_MAX + 64];
  char old_out[PATH_MAX] = "";
  bool ok = true;
  while (ok && fgets(line, sizeof line, meta)) {
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    if (strncmp(line, "out ", 4) == 0) {
      snprintf(old_out, sizeof old_out, "%s", line + 4);
    } else if (strncmp(line, "input ", 6) == 0 && n > 6 + 33) {
      /* input <hash> <path> */
      char hash[33];
      memcpy(hash, line + 6, 32);
      hash[32] = '\0';
      char now[33];
      if (!file_hash(line + 6 + 33, now)) snprintf(now, sizeof now, "%032d", 0);
      if (strcmp(now, hash) != 0) ok = false;
    } else if (strncmp(line, "shader ", 7) == 0) {
      shader_parts->paths = realloc(shader_parts->paths, (shader_parts->count + 1) * sizeof(char*));
      shader_parts->paths[shader_parts->count++] = strdup(line + 7);
    }
  }
  fclose(meta);
  size_t length = 0;
  char* text = ok ? read_all(c_path, &length) : NULL;
  if (!text) ok = false;
  if (ok) {
    char temporary[PATH_MAX + 32];
    snprintf(temporary, sizeof temporary, "%s.%d.tmp", out_path, (int)getpid());
    FILE* out = fopen(temporary, "wb");
    ok = out && write_replaced(out, text, length, old_out, out_path);
    if (out) ok = fclose(out) == 0 && ok;
    if (ok) ok = rename(temporary, out_path) == 0;
    if (!ok) unlink(temporary);
  }
  free(text);
  if (ok) {
    utimes(meta_path, NULL);
  } else {
    emit_cache_free_shader_parts(shader_parts);
  }
  return ok;
}

void emit_cache_free_shader_parts(EmitCacheShaderParts* shader_parts) {
  for (size_t i = 0; i < shader_parts->count; i++) free(shader_parts->paths[i]);
  free(shader_parts->paths);
  shader_parts->paths = NULL;
  shader_parts->count = 0;
}

/* The EMIT_CACHE_KEEP most recently used entries stay */
static void prune(const char* dir) {
  DIR* folder = opendir(dir);
  if (!folder) return;
  typedef struct { char key[40]; time_t used; } Entry;
  Entry* entries = NULL;
  size_t count = 0, cap = 0;
  struct dirent* entry;
  while ((entry = readdir(folder)) != NULL) {
    if (count == cap) { cap = cap ? cap * 2 : 64; entries = realloc(entries, cap * sizeof(Entry)); }
    size_t n = strlen(entry->d_name);
    if (n != 32 + 5 || strcmp(entry->d_name + 32, ".meta") != 0) continue;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, entry->d_name);
    struct stat st;
    if (stat(path, &st) != 0) continue;
    memcpy(entries[count].key, entry->d_name, 32);
    entries[count].key[32] = '\0';
    entries[count].used = st.st_mtime;
    count++;
  }
  closedir(folder);
  size_t keep = EMIT_CACHE_KEEP;
  const char* keep_env = getenv("RAE_EMIT_CACHE_KEEP");
  if (keep_env && *keep_env) keep = (size_t)atol(keep_env);
  if (count <= keep) { free(entries); return; }
  for (size_t i = 1; i < count; i++) {
    for (size_t j = i; j > 0 && entries[j - 1].used < entries[j].used; j--) {
      Entry swap = entries[j]; entries[j] = entries[j - 1]; entries[j - 1] = swap;
    }
  }
  for (size_t i = keep; i < count; i++) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s.meta", dir, entries[i].key);
    unlink(path);
    snprintf(path, sizeof path, "%s/%s.c", dir, entries[i].key);
    unlink(path);
  }
  free(entries);
}

void emit_cache_store(const char* out_path, const char* const* shader_parts, size_t shader_count, bool warned) {
  if (!g_cache.active || warned) return;
  long min_bytes = 2000000;
  const char* min_env = getenv("RAE_EMIT_CACHE_MIN_BYTES");
  if (min_env && *min_env) min_bytes = atol(min_env);
  struct stat st;
  if (stat(out_path, &st) != 0 || st.st_size < min_bytes) return;
  char dir[PATH_MAX];
  cache_dir(dir, sizeof dir);
  make_folders(dir);
  char c_path[PATH_MAX + 64], meta_path[PATH_MAX + 64], temporary[PATH_MAX + 96];
  snprintf(c_path, sizeof c_path, "%s/%s.c", dir, g_cache.key);
  snprintf(meta_path, sizeof meta_path, "%s/%s.meta", dir, g_cache.key);
  size_t length = 0;
  char* text = read_all(out_path, &length);
  if (!text) return;
  snprintf(temporary, sizeof temporary, "%s.%d.tmp", c_path, (int)getpid());
  FILE* out = fopen(temporary, "wb");
  bool ok = out && fwrite(text, 1, length, out) == length;
  if (out) ok = fclose(out) == 0 && ok;
  free(text);
  if (ok) ok = rename(temporary, c_path) == 0;
  if (!ok) { unlink(temporary); return; }
  snprintf(temporary, sizeof temporary, "%s.%d.tmp", meta_path, (int)getpid());
  FILE* meta = fopen(temporary, "w");
  if (!meta) return;
  fprintf(meta, "out %s\n", out_path);
  for (size_t i = 0; i < g_cache.input_count; i++) fprintf(meta, "input %s %s\n", g_cache.inputs[i].hash, g_cache.inputs[i].path);
  for (size_t i = 0; i < shader_count; i++) fprintf(meta, "shader %s\n", shader_parts[i]);
  if (fclose(meta) == 0 && rename(temporary, meta_path) == 0) prune(dir);
  else unlink(temporary);
}
