/* diag.h - Diagnostic and error reporting */

#ifndef DIAG_H
#define DIAG_H

#include <stdbool.h>

typedef struct DiagState {
  int error_count;
  bool had_fatal;
} DiagState;

void diag_init(DiagState* state);
void diag_ctx_error(DiagState* state, const char* file, int line, int col, const char* message);
void diag_ctx_report(DiagState* state, const char* file, int line, int col, const char* message);
void diag_ctx_warn(DiagState* state, const char* file, int line, int col, const char* message);
void diag_ctx_fatal(DiagState* state, const char* message);
int diag_ctx_error_count(DiagState* state);
void diag_ctx_reset(DiagState* state);

// Global fallback for legacy code (will be removed later)
void diag_error(const char* file, int line, int col, const char* message);
void diag_report(const char* file, int line, int col, const char* message);
void diag_warn(const char* file, int line, int col, const char* message);
void diag_fatal(const char* message);
int diag_error_count(void);
/* How many warnings were printed (a build that printed one is not kept by the emit cache) */
int diag_warning_count(void);
/* A warning printed without diag (counted as one) */
void diag_note_warning_printed(void);
void diag_reset(void);
/* #919: silence the printing (errors are still counted) — the format preflight
 * parses a file before the build does and must not report twice. */
void diag_set_quiet(bool quiet);
/* While an instance of a generic function is analyzed: each diagnostic ends with
 * "(in <text>)", and one at a place that had the same message is not repeated. */
void diag_push_context(const char* text);
void diag_pop_context(void);

// The same CWD-relative shortening diag_error/diag_report apply to a
// location's file before printing it, exposed so a diagnostic MESSAGE that
// embeds a second file:line (e.g. "declared <file>:<line>") can match (#928).
const char* diag_simplify_path(const char* path);

#endif /* DIAG_H */
