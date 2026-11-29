#ifndef C_BACKEND_H
#define C_BACKEND_H

#include <stdbool.h>

#include "ast.h"
#include "ownership.h"

bool c_backend_emit_module(CompilerContext* ctx, const AstModule* module, const char* out_path);
void register_generic_type(CompilerContext* ctx, const AstTypeRef* type);
void register_function_specialization(CompilerContext* ctx, const AstFuncDecl* decl, const AstTypeRef* concrete_args);
/* The generic `drop` overload whose receiver is the container `base` (List, StringMap, IntMap) */
const AstFuncDecl* find_container_drop(CompilerContext* ctx, Str base);

/* The C the last emit wrote to `path`, as it is in the file; NULL when that was another file. Valid
 * until the next emit or c_output_release. */
const char* c_output_text(const char* path, size_t* length);
void c_output_release(void);

#endif /* C_BACKEND_H */
