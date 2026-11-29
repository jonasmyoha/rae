/* Rae line numbers in the generated C (docs/rae-lines-in-c.md): in a dev or --sanitize build
 * (or with --line-directives) each Rae function starts with `#line N "file.rae"` and each statement
 * whose line differs from the last one written gets its own, so a debugger, a crash trace and the
 * sanitizers name Rae lines. A directive starts its own line (a newline is written before it), so
 * it is never in the middle of a C line. What the compiler makes up outside Rae functions (thunks,
 * drops of types, helpers) keeps the C file's own numbering: c_lines_finish, once the file is
 * written, puts `#line <its own line> "<the .c file>"` before every file-scope line that follows a
 * Rae directive (a line at column 0 that is not a closing brace and not a directive). */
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

/* The C file's own numbering back after the Rae functions (see the top) */
bool c_lines_finish(CompilerContext* ctx, const char* out_path) {
  if (!ctx || !ctx->line_directives || !out_path || strcmp(out_path, "/dev/null") == 0) return true;
  FILE* in = fopen(out_path, "rb");
  if (!in) return false;
  char* text = NULL;
  size_t size = 0;
  FILE* buffer = open_memstream(&text, &size);
  if (!buffer) {
    fclose(in);
    return false;
  }
  char* line = NULL;
  size_t capacity = 0;
  ssize_t length;
  size_t written_lines = 0;
  bool mapped = false, after_directive = false, blank_pending = false;
  while ((length = getline(&line, &capacity, in)) > 0) {
    bool directive = strncmp(line, "#line ", 6) == 0;
    /* (a blank line just before a directive is the newline written to start it: dropped) */
    if (strcmp(line, "\n") == 0) {
      if (blank_pending) {
        fputc('\n', buffer);
        written_lines++;
      }
      blank_pending = true;
      continue;
    }
    if (blank_pending && !directive) {
      fputc('\n', buffer);
      written_lines++;
    }
    blank_pending = false;
    char first = line[0];
    bool file_scope = !directive && first != ' ' && first != '\t' && first != '}' && first != '\n' && first != '#';
    if (mapped && file_scope && !after_directive) {
      /* (the next line is the one after this directive) */
      fprintf(buffer, "#line %zu \"", written_lines + 2);
      write_path(buffer, out_path);
      fprintf(buffer, "\"\n");
      written_lines++;
      mapped = false;
    }
    if (directive) mapped = true;
    after_directive = directive;
    fwrite(line, 1, (size_t)length, buffer);
    if (line[length - 1] == '\n') written_lines++;
  }
  if (blank_pending) fputc('\n', buffer);
  free(line);
  fclose(in);
  fclose(buffer);
  FILE* out = fopen(out_path, "wb");
  bool ok = out && fwrite(text, 1, size, out) == size;
  if (out) fclose(out);
  free(text);
  return ok;
}
