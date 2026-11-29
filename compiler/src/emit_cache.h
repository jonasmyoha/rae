/* The emit cache: a build whose inputs are as in a build before reuses its C (emit_cache.c) */
#ifndef RAE_EMIT_CACHE_H
#define RAE_EMIT_CACHE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  char** paths;
  size_t count;
} EmitCacheShaderParts;

/* The key of this build: the compiler, the command line, the RAE_* variables and the module files */
void emit_cache_begin(const char* const* files, size_t count, int argc, char** argv);
/* A file the build read besides the modules (embedText, a shader part) */
void emit_cache_note_input(const char* path);
/* The C of a build with the same key and the same other files into `out_path`; true on a hit, with
 * the shader parts that build composed (free them with emit_cache_free_shader_parts) */
bool emit_cache_fetch(const char* out_path, EmitCacheShaderParts* shader_parts);
void emit_cache_free_shader_parts(EmitCacheShaderParts* shader_parts);
/* Keeps the C at `out_path` for the next build with this key (not after a warning: it would not be
 * printed again) */
void emit_cache_store(const char* out_path, const char* const* shader_parts, size_t shader_count, bool warned);

#endif
