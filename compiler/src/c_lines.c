/* Rae line numbers in the generated C (docs/rae-lines-in-c.md): in a dev or --sanitize build
 * (or with --line-directives) each Rae function starts with `#line N "file.rae"` and each statement
 * whose line differs from the last one written gets its own, so a debugger, a crash trace and the
 * sanitizers name Rae lines. A directive starts its own line (a newline is written before it), so
 * it is never in the middle of a C line. What the compiler makes up outside Rae functions (thunks,
 * drops of types, helpers) keeps the C file's own numbering: c_output_finish, once the C is
 * emitted (into memory), puts `#line <its own line> "<the .c file>"` before every file-scope line
 * that follows a Rae directive (a line at column 0 that is not a closing brace and not a
 * directive), and writes the file once. It keeps the text for the split (c_output_text), which
 * read the file back before. */
#include "c_backend_internal.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* `path` as a C string literal's contents */
static void write_path(FILE* out, const char* path) {
  for (const char* c = path; *c; c++) {
    if (*c == '\\' || *c == '"') fputc('\\', out);
    fputc(*c, out);
  }
}

static const char* function_file(const AstFuncDecl* f) {
  return f && f->origin_file ? f->origin_file : NULL;
}

void c_line_function(CompilerContext* ctx, const AstFuncDecl* f, FILE* out) {
  if (!ctx || !ctx->line_directives) return;
  const char* file = function_file(f);
  if (!file) return;
  const AstDecl* decl = (const AstDecl*)((const char*)f - offsetof(AstDecl, as.func_decl));
  if (decl->line == 0) return;
  fprintf(out, "\n#line %zu \"", decl->line);
  write_path(out, file);
  fprintf(out, "\"\n");
}

/* Whether the statement gets a `#line`: asked before its parts are emitted, so a statement and
 * the statements inside it decide in the order they are written */
bool c_line_stmt_wanted(CFuncContext* ctx, const AstStmt* stmt) {
  if (!ctx || !ctx->compiler_ctx || !ctx->compiler_ctx->line_directives || !stmt || stmt->line == 0) return false;
  if (!function_file(ctx->func_decl) || ctx->line_written == stmt->line) return false;
  ctx->line_written = stmt->line;
  return true;
}

void c_line_stmt(CFuncContext* ctx, const AstStmt* stmt, FILE* out) {
  fprintf(out, "\n#line %zu \"", stmt->line);
  write_path(out, function_file(ctx->func_decl));
  fprintf(out, "\"\n");
}

/* The C file's own numbering back after the Rae functions (see the top): `text` as written into
 * `out`, the resume directives naming `out_path` */
static bool c_lines_apply(const char* text, size_t length, const char* out_path, FILE* out) {
  size_t written_lines = 0;
  bool mapped = false, after_directive = false, blank_pending = false;
  size_t at = 0;
  while (at < length) {
    const char* line = text + at;
    const char* newline = memchr(line, '\n', length - at);
    size_t line_length = newline ? (size_t)(newline - line) + 1 : length - at;
    at += line_length;
    bool directive = line_length >= 6 && strncmp(line, "#line ", 6) == 0;
    /* (a blank line just before a directive is the newline written to start it: dropped) */
    if (line_length == 1 && line[0] == '\n') {
      if (blank_pending) {
        fputc('\n', out);
        written_lines++;
      }
      blank_pending = true;
      continue;
    }
    if (blank_pending && !directive) {
      fputc('\n', out);
      written_lines++;
    }
    blank_pending = false;
    char first = line[0];
    bool file_scope = !directive && first != ' ' && first != '\t' && first != '}' && first != '\n' && first != '#';
    if (mapped && file_scope && !after_directive) {
      /* (the next line is the one after this directive) */
      fprintf(out, "#line %zu \"", written_lines + 2);
      write_path(out, out_path);
      fprintf(out, "\"\n");
      written_lines++;
      mapped = false;
    }
    if (directive) mapped = true;
    after_directive = directive;
    fwrite(line, 1, line_length, out);
    if (line[line_length - 1] == '\n') written_lines++;
  }
  if (blank_pending) fputc('\n', out);
  return true;
}

/* The program's C as it was written last (c_output_text), for the split to take from memory */
static char* g_output_path = NULL;
static char* g_output_text = NULL;
static size_t g_output_length = 0;

const char* c_output_text(const char* path, size_t* length) {
  if (!g_output_path || !path || strcmp(g_output_path, path) != 0) return NULL;
  *length = g_output_length;
  return g_output_text;
}

void c_output_release(void) {
  free(g_output_path);
  free(g_output_text);
  g_output_path = NULL;
  g_output_text = NULL;
  g_output_length = 0;
}

bool c_output_finish(CompilerContext* ctx, const char* out_path, char* text, size_t length) {
  c_output_release();
  if (!out_path || strcmp(out_path, "/dev/null") == 0) {
    free(text);
    return true;
  }
  if (ctx && ctx->line_directives) {
    char* mapped = NULL;
    size_t mapped_length = 0;
    FILE* buffer = open_memstream(&mapped, &mapped_length);
    if (!buffer) { free(text); return false; }
    c_lines_apply(text, length, out_path, buffer);
    fclose(buffer);
    free(text);
    text = mapped;
    length = mapped_length;
  }
  FILE* out = fopen(out_path, "wb");
  bool ok = out && fwrite(text, 1, length, out) == length;
  if (out) ok = fclose(out) == 0 && ok;
  if (!ok) fprintf(stderr, "error: cannot write '%s'\n", out_path);
  g_output_path = strdup(out_path);
  g_output_text = text;
  g_output_length = length;
  return ok;
}
