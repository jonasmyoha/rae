#include "c_backend.h"
#include "c_module_exports.h"
#include "c_backend_internal.h"
#include "c_binary.h"
#include "ownership.h"
#include "mangler.h"
#include "sema.h"
#include "may_wait.h"
#include "realtime_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>

#include "lexer.h"
#include "diag.h"
#include "progress.h"

// Grow a heap dynamic array so it can hold at least one more element, doubling
// its capacity. Replaces the old fixed-size collectors that SILENTLY DROPPED the
// overflow past a hard cap (which then failed to link for large modules). `arr`
// is a malloc'd pointer, `count`/`cap` are its element count + capacity; the
// element size is inferred from `sizeof(*arr)`. The compiler is short-lived, so
// growth here is bounded by the program's real specialization count, not a guess.
#define RAE_GROW1(arr, count, cap) do { \
    if ((size_t)(count) >= (size_t)(cap)) { \
      size_t _nc = (cap) ? (size_t)(cap) * 2 : 16; \
      void* _np = realloc((void*)(arr), _nc * sizeof(*(arr))); \
      if (!_np) { fprintf(stderr, "c backend: out of memory growing a collector\n"); abort(); } \
      (arr) = _np; \
      (cap) = _nc; \
    } \
  } while (0)

// Forward declarations for buffer primitives
void* rae_ext_rae_buf_alloc(int64_t size);
void rae_ext_rae_buf_free(void* ptr);

typedef struct {
  int64_t next;
} TickCounter;

bool emitted_list_contains(EmittedTypeList* list, const char* name) {
    for (size_t i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], name) == 0) return true;
    }
    return false;
}

/* Grows: a name past a fixed capacity used to be dropped, so the type was
 * emitted again further on (a C "redefinition of struct"). */
void emitted_list_add(EmittedTypeList* list, const char* name) {
    if (list->count >= list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 64;
        const char** items = realloc((void*)list->items, capacity * sizeof(*items));
        if (!items) { fprintf(stderr, "c backend: out of memory growing the emitted-type list\n"); abort(); }
        list->items = items;
        list->capacity = capacity;
    }
    list->items[list->count++] = name;
}

// (forward declarations live in c_backend_internal.h)

// --- Value-optional representation ---------------------------------------
//
// `opt T` (value optional, NOT `opt view/mod T`) has two C lowerings:
//   * every non-`Any` payload — structs, List/Map instances, Task, Array,
//     scalars (Int/Float/Float64/Bool/Char), String and enums-as-Int -> a
//     monomorphized `struct rae_opt_<T> { rae_Bool has; T value; }`
//     (malloc-free, mirrors List(T) monomorphization).
//   * `Any` alone keeps the inline `RaeAny` union — RaeAny is reserved for
//     type-erased `Any` (#651). `Buffer`/`Void` also stay RaeAny (they are
//     not value-opt payloads in practice).
// The struct-rep decision MUST agree with both name-manglers (type.c and
// mangler.c) or a local var decl won't match the struct typedef (#238).
bool rae_typeinfo_opt_is_struct_rep(const TypeInfo* base) {
    if (!base) return false;
    switch (base->kind) {
        case TYPE_STRUCT:
        case TYPE_GENERIC_INST:
        case TYPE_TASK:
        case TYPE_ARRAY:
        // #651: scalars, String and enums (enums resolve to TYPE_INT) all move
        // off RaeAny onto the monomorphized struct rep.
        case TYPE_INT:
        case TYPE_FLOAT:
        case TYPE_FLOAT64:
        case TYPE_BOOL:
        case TYPE_CHAR:
        case TYPE_STRING:
            return true;
        // #901: Ptr (Buffer(Void)) and any other Buffer(T) — a pointer
        // payload is cheap to box in the fixed `{ has; value: T* }` struct,
        // and the name-mangler's fallback already treated it as struct-rep
        // (it only excludes the literal, un-parameterized name "Buffer");
        // this brings the resolved-TypeInfo path into agreement so the
        // struct-rep DECISION and the emitted TYPE NAME never disagree.
        case TYPE_BUFFER:
            return true;
        default:
            return false;
    }
}

bool rae_opt_is_struct_rep(const AstTypeRef* type) {
    if (!type) return false;
    const TypeInfo* base = type->resolved_type;
    if (base && base->kind == TYPE_OPT) base = base->as.opt.base;
    /* A generic param payload: resolve through the current specialization. */
    if (base && base->kind != TYPE_OPT && base->kind != TYPE_GENERIC_PARAM)
        return rae_typeinfo_opt_is_struct_rep(base);
    /* Fallback (unresolved clone / no TypeInfo): name-based. Every non-`Any`
     * payload is struct-rep (#651) — scalars, String, enums and user structs.
     * Only `Any`/`RaeAny` (and the non-payload `Buffer`/`Void`) keep RaeAny. */
    Str nm = get_base_type_name(type);
    if (nm.len == 0) return false;
    if (str_eq_cstr(nm, "Any") || str_eq_cstr(nm, "RaeAny")
        || str_eq_cstr(nm, "Buffer") || str_eq_cstr(nm, "Void")
        || str_eq_cstr(nm, "void")) return false;
    return true;
}

// Mangled C name of the `rae_opt_<T>` struct for a value-optional type.
const char* rae_opt_type_name(CFuncContext* ctx, const AstTypeRef* opt_type) {
    return rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, opt_type);
}

void emit_type_info_as_c_type(CFuncContext* ctx, TypeInfo* t, FILE* out) {
    if (!t) { fprintf(out, "RaeAny"); return; }
    AstTypeRef tmp = {0};
    tmp.resolved_type = t;
    emit_type_ref_as_c_type(ctx, &tmp, out, false);
}

bool emit_type_recursive(CompilerContext* ctx, const AstModule* m, const AstTypeRef* type, FILE* out, EmittedTypeList* emitted, EmittedTypeList* visiting) {
    if (!type) return true;

    // Value optional over an aggregate payload: emit the payload struct first,
    // then `struct rae_opt_<T> { rae_Bool has; T value; }`. Mirrors List(T).
    if (type->is_opt && !type->is_view && !type->is_mod) {
        CFuncContext octx = {0}; octx.compiler_ctx = ctx; octx.module = m;
        if (rae_opt_is_struct_rep(type)) {
            const char* optm = rae_mangle_type_specialized(ctx, NULL, NULL, type);
            if (emitted_list_contains(emitted, optm) || emitted_list_contains(visiting, optm)) return true;
            emitted_list_add(visiting, optm);
            AstTypeRef payload = *type;
            payload.is_opt = false; payload.next = NULL;
            payload.resolved_type = (type->resolved_type && type->resolved_type->kind == TYPE_OPT)
                ? type->resolved_type->as.opt.base
                : (payload.parts ? NULL : type->resolved_type);
            emit_type_recursive(ctx, m, &payload, out, emitted, visiting);
            fprintf(out, "typedef struct %s %s;\n", optm, optm);
            fprintf(out, "struct %s {\n  rae_Bool has;\n  ", optm);
            emit_type_ref_as_c_type(&octx, &payload, out, false);
            fprintf(out, " value;\n};\n\n");
            emitted_list_add(emitted, optm);
            if (visiting->count > 0) visiting->count--;
            return true;
        }
    }

    if (type->resolved_type) {
        if (type->resolved_type->kind == TYPE_ARRAY) {
            /* Emit the element type first, then the wrapper struct. Handled
             * ahead of the generic-argument scan below, which would bail out
             * on the `cap:` value argument (it has no base type name). */
            TypeInfo* at = type->resolved_type;
            const char* amangled = type_mangle_name(ctx->ast_arena, at).data;
            if (emitted_list_contains(emitted, amangled)) return true;
            if (type->generic_args) emit_type_recursive(ctx, m, type->generic_args, out, emitted, visiting);
            AstTypeRef elem = {0}; elem.resolved_type = at->as.array.base;
            CFuncContext tctx = {0}; tctx.compiler_ctx = ctx; tctx.module = m;
            fprintf(out, "typedef struct { ");
            emit_type_ref_as_c_type(&tctx, &elem, out, false);
            fprintf(out, " v[%lld]; } %s;\n\n", (long long)(at->as.array.count > 0 ? at->as.array.count : 1), amangled);
            emitted_list_add(emitted, amangled);
            return true;
        }
        if (type->resolved_type->kind == TYPE_BUFFER) {
            // Buffer(T) - T might need registration but Buffer is a pointer
            if (type->generic_args) emit_type_recursive(ctx, m, type->generic_args, out, emitted, visiting);
            return true;
        }
        if (type->resolved_type->kind < TYPE_STRUCT) return true;
    }

    Str base = {0};
    if (type->parts) base = type->parts->text;
    else if (type->resolved_type) base = type->resolved_type->name;
    
    if (base.len == 0) return true;
    if (is_primitive_type(base)) return true;
    // Skip spurious void/Any specializations
    for (const AstTypeRef* ga = type->generic_args; ga; ga = ga->next) {
        Str ga_base = get_base_type_name(ga);
        if (str_eq_cstr(ga_base, "void") || ga_base.len == 0) return true;
    }
    // Skip c_struct types (raylib types defined externally)
    { const AstDecl* td = find_type_decl(NULL, m, base);
      if (td && td->kind == AST_DECL_TYPE && has_property(td->as.type_decl.properties, "c_struct")) return true; }

    const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, type);
    if (emitted_list_contains(emitted, mangled)) return true;
    if (emitted_list_contains(visiting, mangled)) return true;
    
    emitted_list_add(visiting, mangled);
    
    // Find the declaration
    if (str_eq_cstr(base, "List") || str_eq_cstr(base, "Buffer")) {
        // Built-in List/Buffer. It holds its elements through a pointer, so a
        // user-struct element needs only a declaration here: declare it, write
        // the List, then define the element. Emitting the element first broke a
        // struct that holds a List of itself (`type Node { children: List(Node) }`):
        // Node's body needs the complete List(Node), whichever is reached first.
        const AstTypeRef* elem = type->generic_args;
        const char* elem_struct = NULL;
        if (elem && !elem->is_opt && !elem->is_view && !elem->is_mod
            && !(elem->resolved_type && elem->resolved_type->kind == TYPE_ARRAY)) {
            Str eb = get_base_type_name(elem);
            const AstDecl* ed = eb.len > 0 && !is_primitive_type(eb) && !str_eq_cstr(eb, "String")
                && !str_eq_cstr(eb, "List") && !str_eq_cstr(eb, "Buffer")
                ? find_type_decl(NULL, m, eb) : NULL;
            if (ed && ed->kind == AST_DECL_TYPE && !has_property(ed->as.type_decl.properties, "c_struct"))
                elem_struct = rae_mangle_type_specialized(ctx, NULL, NULL, elem);
        }
        if (elem_struct) fprintf(out, "typedef struct %s %s;\n", elem_struct, elem_struct);
        else if (elem) emit_type_recursive(ctx, m, elem, out, emitted, visiting);
        fprintf(out, "typedef struct %s %s;\n", mangled, mangled);
        fprintf(out, "struct %s {\n", mangled);
        CFuncContext tctx = {0}; tctx.compiler_ctx = ctx; tctx.module = m;
        fprintf(out, "  ");
        emit_type_ref_as_c_type(&tctx, type->generic_args, out, false);
        fprintf(out, "* data;\n  int64_t length;\n  int64_t cap;\n};\n\n");
        if (elem_struct) {
            emitted_list_add(emitted, mangled);
            visiting->count--;
            emit_type_recursive(ctx, m, elem, out, emitted, visiting);
            return true;
        }
    } else {
        const AstDecl* d = find_type_decl(NULL, m, base);
        // If we found a specialized version, use the generic template instead
        // (so fields have T not substituted types, and we apply our own substitution)
        if (d && d->kind == AST_DECL_TYPE && d->as.type_decl.specialization_args && d->as.type_decl.generic_template)
            d = d->as.type_decl.generic_template;
        if (d && d->kind == AST_DECL_TYPE) {
            const AstTypeDecl* td = &d->as.type_decl;
            const AstIdentifierPart* params = td->generic_params;
            const AstTypeRef* args = type->generic_args;
            if (!params && d->as.type_decl.generic_template) params = d->as.type_decl.generic_template->as.type_decl.generic_params;
            
            // Dependencies — also recurse into Buffer element types
            for (const AstTypeField* f = td->fields; f; f = f->next) {
                if (!f->type || f->type->is_view || f->type->is_mod) continue;
                AstTypeRef* sub = substitute_type_ref(ctx, params, args, f->type);
                emit_type_recursive(ctx, m, sub, out, emitted, visiting);
                // If the field is Buffer(X), also emit X
                Str fbase = get_base_type_name(sub);
                if ((str_eq_cstr(fbase, "Buffer") || str_eq_cstr(fbase, "List")) && sub->generic_args) {
                    emit_type_recursive(ctx, m, sub->generic_args, out, emitted, visiting);
                }
            }
            
            if (!has_property(td->properties, "c_struct")) {
                // Skip structs with void fields (spurious specializations)
                bool has_void = false;
                for (const AstTypeField* fv = td->fields; fv; fv = fv->next) {
                    if (fv->type) {
                        AstTypeRef* fsub = substitute_type_ref(ctx, params, args, fv->type);
                        Str fb = get_base_type_name(fsub);
                        if (str_eq_cstr(fb, "void") || fb.len == 0) { has_void = true; break; }
                    }
                }
                if (has_void) { emitted_list_add(emitted, mangled); visiting->count--; return true; }
                fprintf(out, "typedef struct %s %s;\n", mangled, mangled);
                fprintf(out, "struct %s {\n", mangled);
                CFuncContext tctx = {0}; tctx.compiler_ctx = ctx; tctx.module = m;
                for (const AstTypeField* f = td->fields; f; f = f->next) {
                    fprintf(out, "  ");
                    /* the field's type with the struct's arguments written in */
                    emit_type_ref_as_c_type(&tctx, f->type ? substitute_type_ref(ctx, params, args, f->type) : NULL, out, false);
                    bool p = f->type && (f->type->is_view || f->type->is_mod);
                    fprintf(out, "%s %.*s;\n", p ? "*" : "", (int)f->name.len, f->name.data);
                }
                // #751: a zero-field struct (a tag/marker component, e.g.
                // `type Tag {}`) would emit an EMPTY C struct — invalid in ISO C
                // (and `{0}`-initializing it errors). Lower it to a one-byte
                // struct so it is legal and value-copies/zero-inits cleanly. The
                // synthesized toJson/fromJson/copy/drop iterate the Rae fields
                // (none), so they never touch this placeholder.
                if (!td->fields) {
                    fprintf(out, "  int8_t _rae_empty;\n");
                }
                fprintf(out, "};\n\n");
            }
        }
    }

    emitted_list_add(emitted, mangled);
    visiting->count--;
    return true;
}

/* Forward declarations for these now live in c_backend_internal.h. */
// Which primitives a `view`/`mod` reference wraps in a `{ .ptr }` struct
// (rae_View_Int64, rae_Mod_Float, ...). The fixed-width integers (Int32,
// UInt64, UInt8, ...) have no wrapper: a reference to one is a plain C
// pointer, so it binds as `&element`, not `{ .ptr = &element }`. Mirrors
// emit_type_ref_as_c_type below.
bool c_primitive_ref_has_wrapper(Str base) {
  return str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int64")
      || str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")
      || str_eq_cstr(base, "Float64") || str_eq_cstr(base, "Bool")
      || str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32")
      || str_eq_cstr(base, "String");
}

bool is_primitive_ref(const AstTypeRef* tr) {
    if (!tr || !(tr->is_view || tr->is_mod)) return false;
    Str base = get_base_type_name(tr);
    // #758: resolve a generic param (`view T`) to its concrete type before the
    // primitive/String tests, so a specialized `view T`(=String) is recognized
    // as a wrapper ref (rae_View_String, read `(*x.ptr)`), not misclassified as
    // a raw struct pointer — mirroring the concrete `view String` lowering.
    // Buffer and List are already pointers — no wrapper struct
    if (str_eq_cstr(base, "Buffer") || str_eq_cstr(base, "List") || str_eq_cstr(base, "Any")) return false;
    // Stage 6: for plain numeric/bool/char primitives, `view T` lowers
    // to the same pass-by-value machine code as bare T — the source-
    // level `view` is semantic intent only. Only `mod T` keeps a true
    // reference wrapper, because the callee must write back through
    // the pointer. String stays a ref under view/mod because it is
    // heap-owning at the language level (the ref avoids deep copies).
    bool is_num_prim = is_scalar_primitive_type(base);
    if (is_num_prim) return tr->is_mod && c_primitive_ref_has_wrapper(base);
    if (str_eq_cstr(base, "String")) return true;
    return false;
}


bool has_property(const AstProperty* props, const char* name) {
  while (props) { if (str_eq_cstr(props->name, name)) return true; props = props->next; }
  return false;
}

static const AstModule* g_find_module_stack[64];
static size_t g_find_module_stack_count = 0;

bool types_match(Str a, Str b) {
  if (str_eq(a, b)) return true;
  if (str_eq_cstr(a, "String") && (str_eq_cstr(b, "const char*") || str_eq_cstr(b, "rae_String"))) return true;
  if (str_eq_cstr(b, "String") && (str_eq_cstr(a, "const char*") || str_eq_cstr(a, "rae_String"))) return true;
  if (str_eq_cstr(a, "String") && str_eq_cstr(b, "const_char_p")) return true;
  if (str_eq_cstr(b, "String") && str_eq_cstr(a, "const_char_p")) return true;
  return false;
}

const AstDecl* find_type_decl(CFuncContext* ctx, const AstModule* module, Str name) {
  // Prefer the generic template over specialization clones — both share the
  // same `name`, but a spec clone has already-substituted field types which
  // would mislead substitution at the caller. Pass 1: template/non-generic.
  // Pass 2: anything that matches.
  if (ctx && ctx->compiler_ctx) {
      const AstDecl* found = decl_index_find_type(ctx->compiler_ctx, name, true);
      if (!found) found = decl_index_find_type(ctx->compiler_ctx, name, false);
      if (found) return found;
      if (module && decl_index_module_collected(ctx->compiler_ctx, module)) return NULL;
  }
  if (!module) return NULL;
  // Each module is searched once per lookup: imports form a DAG with shared
  // modules (every module imports core), and walking every path re-scanned
  // them exponentially often.
  if (g_find_module_stack_count == 0) decl_visit_begin();
  if (!decl_visit_first(module, (int)g_find_module_stack_count)) return NULL;
  { const AstDecl* own = module_index_find_type(module, name); if (own) return own; }
  for (size_t i = 0; i < g_find_module_stack_count; i++) if (g_find_module_stack[i] == module) return NULL;
  if (g_find_module_stack_count >= 64) return NULL;
  g_find_module_stack[g_find_module_stack_count++] = module;
  const AstDecl* found = NULL;
  for (const AstImport* imp = module->imports; imp; imp = imp->next) { found = find_type_decl(ctx, imp->module, name); if (found) break; }
  g_find_module_stack_count--; return found;
}

const AstDecl* find_enum_decl(CFuncContext* ctx, const AstModule* module, Str name) {
  if (ctx && ctx->compiler_ctx) {
      const AstDecl* found = decl_index_find_enum(ctx->compiler_ctx, name);
      if (found) return found;
      if (module && decl_index_module_collected(ctx->compiler_ctx, module)) return NULL;
  }
  if (!module) return NULL;
  if (g_find_module_stack_count == 0) decl_visit_begin();
  if (!decl_visit_first(module, (int)g_find_module_stack_count)) return NULL;
  { const AstDecl* own = module_index_find_enum(module, name); if (own) return own; }
  for (size_t i = 0; i < g_find_module_stack_count; i++) if (g_find_module_stack[i] == module) return NULL;
  if (g_find_module_stack_count >= 64) return NULL;
  g_find_module_stack[g_find_module_stack_count++] = module;
  const AstDecl* found = NULL;
  for (const AstImport* imp = module->imports; imp; imp = imp->next) { found = find_enum_decl(ctx, imp->module, name); if (found) break; }
  g_find_module_stack_count--; return found;
}

void register_decl(CompilerContext* ctx, const AstDecl* decl) {
    if (!decl) return;
    if (decl_index_contains(ctx, decl)) return;
    RAE_GROW1(ctx->all_decls, ctx->all_decl_count, ctx->all_decl_cap);
    ctx->all_decls[ctx->all_decl_count++] = decl;
}

void collect_decls_from_module(CompilerContext* ctx, const AstModule* module) {
    if (!module) return;
    if (module->decls && decl_index_contains(ctx, module->decls)) return;
    decl_index_note_module(ctx, module);
    for (const AstDecl* decl = module->decls; decl; decl = decl->next) register_decl(ctx, decl);
    for (const AstImport* imp = module->imports; imp; imp = imp->next) collect_decls_from_module(ctx, imp->module);
}

int g_type_equal_depth = 0;
bool type_refs_equal(const AstTypeRef* a, const AstTypeRef* b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->resolved_type && b->resolved_type && a->resolved_type == b->resolved_type) {
        /* (`opt Int` may carry its payload's type: it is not `Int`) */
        bool opt = a->resolved_type->kind == TYPE_OPT;
        return opt || a->is_opt == b->is_opt;
    }
    if ((uintptr_t)a < 0x1000 || (uintptr_t)b < 0x1000) return false;
    if (g_type_equal_depth > 32) return false;
    g_type_equal_depth++;
    bool res = false;
    if (a->parts && b->parts) {
        if ((uintptr_t)a->parts < 0x1000 || (uintptr_t)b->parts < 0x1000) { res = false; goto done; }
        if (!str_eq(a->parts->text, b->parts->text)) { res = false; goto done; }
    } else if (a->parts != b->parts) { res = false; goto done; }
    if (a->is_opt != b->is_opt || a->is_view != b->is_view || a->is_mod != b->is_mod) { res = false; goto done; }
    const AstTypeRef* arg_a = a->generic_args; const AstTypeRef* arg_b = b->generic_args;
    while (arg_a && arg_b) { if (!type_refs_equal(arg_a, arg_b)) { res = false; goto done; } arg_a = arg_a->next; arg_b = arg_b->next; }
    res = (arg_a == arg_b);
done:
    g_type_equal_depth--; return res;
}

// A type with no generic type parameter left in it. A parameter is spelled
// as one capital letter (`T`, `K`); a one-letter name that a DECLARED type or
// enum has (`type P { ... }`) is that type, not a parameter — `List(P)` was
// taken for unresolved and never declared, and the C did not compile.
bool is_concrete_type(const CompilerContext* ctx, const AstTypeRef* type) {
    if (!type) return true;
    if (type->parts && !type->parts->next) {
        Str base = type->parts->text;
        if (base.len == 1 && base.data[0] >= 'A' && base.data[0] <= 'Z'
            && !decl_index_find_type(ctx, base, false) && !decl_index_find_enum(ctx, base)) return false;
    }
    const AstTypeRef* arg = type->generic_args;
    while (arg) { if (!is_concrete_type(ctx, arg)) return false; arg = arg->next; }
    return true;
}

/* The specialized_funcs of each template, in registration order: a registration
 * compares only with the same template's instances (it scanned every instance of the
 * program, the largest item of a profile of 121). Kept in step with the array:
 * rebuilt when the array is not the one indexed or was cut back. */
typedef struct SpecializationSlot {
    const AstFuncDecl* decl;
    size_t* indexes;
    size_t count;
    size_t cap;
} SpecializationSlot;
static SpecializationSlot* s_spec_slots = NULL;
static size_t s_spec_slot_cap = 0;
static size_t s_spec_indexed = 0;
static const void* s_spec_array = NULL;

static size_t spec_slot_hash(const AstFuncDecl* decl) {
    uintptr_t key = (uintptr_t)decl;
    key ^= key >> 17;
    key *= 0xed5ad4bbu;
    key ^= key >> 11;
    return (size_t)key;
}

static SpecializationSlot* spec_slot(const AstFuncDecl* decl, bool create) {
    if (s_spec_slot_cap == 0) {
        if (!create) return NULL;
        s_spec_slot_cap = 4096;
        s_spec_slots = calloc(s_spec_slot_cap, sizeof *s_spec_slots);
    }
    size_t mask = s_spec_slot_cap - 1;
    for (size_t i = spec_slot_hash(decl) & mask;; i = (i + 1) & mask) {
        if (s_spec_slots[i].decl == decl) return &s_spec_slots[i];
        if (!s_spec_slots[i].decl) {
            if (!create) return NULL;
            s_spec_slots[i].decl = decl;
            return &s_spec_slots[i];
        }
    }
}

static void spec_index_add(size_t index, const AstFuncDecl* decl);

static void spec_index_reset(void) {
    for (size_t i = 0; i < s_spec_slot_cap; i++) free(s_spec_slots[i].indexes);
    free(s_spec_slots);
    s_spec_slots = NULL;
    s_spec_slot_cap = 0;
    s_spec_indexed = 0;
}

static void spec_index_add(size_t index, const AstFuncDecl* decl) {
    /* grow at half full: every slot keeps its chain short */
    if (s_spec_slot_cap && (s_spec_indexed + 1) * 2 > s_spec_slot_cap) {
        SpecializationSlot* old = s_spec_slots;
        size_t old_cap = s_spec_slot_cap;
        s_spec_slot_cap *= 2;
        s_spec_slots = calloc(s_spec_slot_cap, sizeof *s_spec_slots);
        for (size_t i = 0; i < old_cap; i++) {
            if (!old[i].decl) continue;
            SpecializationSlot* moved = spec_slot(old[i].decl, true);
            *moved = old[i];
        }
        free(old);
    }
    SpecializationSlot* slot = spec_slot(decl, true);
    if (slot->count == slot->cap) {
        slot->cap = slot->cap ? slot->cap * 2 : 4;
        slot->indexes = realloc(slot->indexes, slot->cap * sizeof *slot->indexes);
    }
    slot->indexes[slot->count++] = index;
}

static void spec_index_sync(CompilerContext* ctx) {
    if (s_spec_array != (const void*)ctx->specialized_funcs || s_spec_indexed > ctx->specialized_func_count) {
        spec_index_reset();
        s_spec_array = ctx->specialized_funcs;
    }
    while (s_spec_indexed < ctx->specialized_func_count) {
        size_t index = s_spec_indexed++;
        spec_index_add(index, ctx->specialized_funcs[index].decl);
    }
}

void register_function_specialization(CompilerContext* ctx, const AstFuncDecl* decl, const AstTypeRef* concrete_args) {
    if (!decl || !concrete_args) return;
    for (const AstTypeRef* arg = concrete_args; arg; arg = arg->next) {
        if ((uintptr_t)arg->parts < 0x1000 && (uintptr_t)arg->parts != 0) return;
        if (!is_concrete_type(ctx, arg)) return;
    }
    spec_index_sync(ctx);
    const SpecializationSlot* same = spec_slot(decl, false);
    for (size_t k = 0; same && k < same->count; k++) {
        size_t i = same->indexes[k];
        if (ctx->specialized_funcs[i].decl == decl) {
            const AstTypeRef* a = ctx->specialized_funcs[i].concrete_args; const AstTypeRef* b = concrete_args;
            bool match = true;
            while (a && b) {
                /* Two spellings of one primitive (`Float32` and `Float`, `Char32` and `Char`)
                 * are one C type, so one instance: the emission registered the alias's again,
                 * late, as the same C function */
                if (a->parts && b->parts && (uintptr_t)a->parts >= 0x1000 && (uintptr_t)b->parts >= 0x1000
                    && !a->generic_args && !b->generic_args && a->is_opt == b->is_opt && a->is_view == b->is_view
                    && a->is_mod == b->is_mod && !str_eq(a->parts->text, b->parts->text)
                    && is_scalar_primitive_type(a->parts->text) && is_scalar_primitive_type(b->parts->text)) {
                    const char* ac = map_rae_type_to_c(a->parts->text);
                    const char* bc = map_rae_type_to_c(b->parts->text);
                    if (ac && bc && strcmp(ac, bc) == 0) { a = a->next; b = b->next; continue; }
                }
                // #960: an enum's TypeInfo is the Int TypeInfo, so the
                // resolved-type shortcut inside type_refs_equal would dedupe
                // decodeField(LayoutType) against decodeField(Int) (and
                // AlignKind against LayoutType). Specializations are named by
                // their WRITTEN args, so differing written names are distinct.
                if (a->parts && b->parts && (uintptr_t)a->parts >= 0x1000 && (uintptr_t)b->parts >= 0x1000
                    && !str_eq(a->parts->text, b->parts->text)) { match = false; break; }
                // ... and the same for an enum NESTED in the argument
                // (`List(Kind)` vs `List(Int)`): the written top-level names
                // both read "List", and type_refs_equal then calls them equal
                // because the enum element resolves to the shared TYPE_INT — so
                // the enum specialization was deduped away and its body never
                // emitted. Compare the mangled spelling, which keeps the name.
                if (rae_type_ref_has_enum_arg(ctx, ctx->current_module, a)
                    || rae_type_ref_has_enum_arg(ctx, ctx->current_module, b)) {
                    const char* am = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)a);
                    const char* bm = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)b);
                    if (am && bm && strcmp(am, bm) != 0) { match = false; break; }
                }
                if (!type_refs_equal(a, b)) { match = false; break; }
                a = a->next; b = b->next;
            }
            if (match && !a && !b) return;
        }
    }
    RAE_GROW1(ctx->specialized_funcs, ctx->specialized_func_count, ctx->specialized_func_cap);
    ctx->specialized_funcs[ctx->specialized_func_count].decl = decl;
    ctx->specialized_funcs[ctx->specialized_func_count].concrete_args = (AstTypeRef*)concrete_args;
    ctx->specialized_func_count++;
    /* (a grown array moved: the index holds positions, so it only follows the new address) */
    s_spec_array = ctx->specialized_funcs;
    spec_index_sync(ctx);
}

/* Does `type` carry an ENUM generic argument (at any depth)?
 *
 * An enum's TypeInfo is an Int that keeps the enum's name (type_get_enum), so
 * the TypeInfo mangler and the AstTypeRef mangler both spell `List(Kind)` as
 * `rae_List_rae_Kind`. What was written before 0.4.83, when the TypeInfo had
 * lost the name, still asks this predicate and takes the written spelling.
 *
 * The canonical rule is that an enum KEEPS ITS NAME: `List(Kind)` is a
 * distinct C type from `List(Int)`, so its toString can name the members the
 * way an enum prints everywhere else. Every site that would otherwise use the
 * TypeInfo spelling asks this predicate first, so the AstTypeRef spelling is
 * preferred ONLY where the two actually diverge — a type with no enum argument
 * (List(EntityId), List(String), Map(...)) is untouched and keeps taking the
 * existing path. */
bool rae_type_ref_has_enum_arg(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type) {
    (void)module;
    if (!type || !ctx) return false;
    for (const AstTypeRef* arg = type->generic_args; arg; arg = arg->next) {
        if (arg->is_value_arg) continue;
        Str ab = get_base_type_name(arg);
        // Scan the whole program's decls rather than one module: this runs
        // during registration, where `current_module` is often unset, and an
        // enum name is unique program-wide anyway.
        if (ab.len > 0 && decl_index_find_enum(ctx, ab)) return true;
        if (rae_type_ref_has_enum_arg(ctx, module, arg)) return true;
    }
    return false;
}

static bool generic_type_is_equal(const AstTypeRef* other, const AstTypeRef* type, void* data) {
    (void)data;
    return type_refs_equal(other, type);
}

typedef struct {
    CompilerContext* ctx;
    bool hasEnumArg;
    const char* mangled;
} GenericEnumTwin;

static bool generic_type_is_registered_twin(const AstTypeRef* other, const AstTypeRef* type, void* data) {
    const GenericEnumTwin* twin = data;
    if (!type_refs_equal(other, type)) return false;
    if (twin->hasEnumArg) {
        const char* om = rae_mangle_type_specialized(twin->ctx, NULL, NULL, (AstTypeRef*)other);
        if (twin->mangled && om && strcmp(twin->mangled, om) != 0) return false;  // the enum twin
    }
    return true;
}

/* The types register_generic_type is inside right now. A type is marked scanned only once its
 * scan is done, so one being scanned is met again inside itself: a type that holds itself
 * (`type Node { children: List(Node) }`: Node -> List(Node) -> Node) went
 * round until the stack ran out; one that is already being scanned further up
 * stops the walk. */
#define REGISTER_GENERIC_ACTIVE_MAX 256
static _Thread_local const AstTypeRef* g_register_generic_active[REGISTER_GENERIC_ACTIVE_MAX];
static _Thread_local int g_register_generic_active_count = 0;

static void register_generic_type_scan(CompilerContext* ctx, const AstTypeRef* type);
static bool register_generic_type_scan_parts(CompilerContext* ctx, const AstTypeRef* type, Str base);

/* The entries of generic_types whose arguments and fields have been registered, by index. A type
 * met again is not scanned again: every field is a fresh substitute_type_ref copy, so the rescan
 * went down the whole field tree each time (1.08 million calls on 136_walker_character for a few
 * thousand types; 59 000 now). Skipping it changed no emitted C in the examples and every case
 * (0.4.178); an entry whose declaration was not found is left unmarked and scanned again. */
static const CompilerContext* s_scanned_owner = NULL;
static unsigned char* s_scanned = NULL;
static size_t s_scanned_cap = 0;

static bool generic_entry_scanned(const CompilerContext* ctx, size_t index) {
    return s_scanned_owner == ctx && index < s_scanned_cap && s_scanned[index];
}

static void generic_entry_mark_scanned(const CompilerContext* ctx, size_t index) {
    if (s_scanned_owner != ctx) {
        free(s_scanned); s_scanned = NULL; s_scanned_cap = 0; s_scanned_owner = ctx;
    }
    if (index >= s_scanned_cap) {
        size_t cap = s_scanned_cap ? s_scanned_cap : 1024;
        while (cap <= index) cap *= 2;
        s_scanned = realloc(s_scanned, cap);
        memset(s_scanned + s_scanned_cap, 0, cap - s_scanned_cap);
        s_scanned_cap = cap;
    }
    s_scanned[index] = 1;
}

void register_generic_type(CompilerContext* ctx, const AstTypeRef* type) {
    if (!type || !is_concrete_type(ctx, type)) return;
    if ((uintptr_t)type < 0x1000) return;
    if (g_register_generic_active_count >= REGISTER_GENERIC_ACTIVE_MAX) return;
    bool has_enum_arg = rae_type_ref_has_enum_arg(ctx, ctx->current_module, type);
    GenericEnumTwin active = { ctx, has_enum_arg,
                               has_enum_arg ? rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)type) : NULL };
    for (int i = 0; i < g_register_generic_active_count; i++) {
        const AstTypeRef* other = g_register_generic_active[i];
        if (other->is_opt == type->is_opt && generic_type_is_registered_twin(other, type, &active)) return;
    }
    g_register_generic_active[g_register_generic_active_count++] = type;
    register_generic_type_scan(ctx, type);
    g_register_generic_active_count--;
}

static void register_generic_type_scan(CompilerContext* ctx, const AstTypeRef* type) {
    if (!type || !is_concrete_type(ctx, type)) return;
    if ((uintptr_t)type < 0x1000) return;
    /* A `cap: N` value argument is not a type and has nothing to register. */
    if (type->is_value_arg) return;
    // Don't register types with void generic args (spurious specializations)
    for (const AstTypeRef* a = type->generic_args; a; a = a->next) {
        Str ab = get_base_type_name(a);
        if (str_eq_cstr(ab, "void") || (a->resolved_type && a->resolved_type->kind == TYPE_VOID)) return;
    }
    // Value optional over an aggregate payload: also register the bare payload
    // so its own struct/drop/copy helpers are emitted (the opt struct's drop
    // and deep-copy call into them).
    if (type->is_opt && !type->is_view && !type->is_mod) {
        CFuncContext octx = {0}; octx.compiler_ctx = ctx; octx.module = ctx->current_module;
        if (rae_opt_is_struct_rep(type)) {
            AstTypeRef* payload = (AstTypeRef*)malloc(sizeof(AstTypeRef));
            *payload = *type;
            payload->is_opt = false;
            payload->next = NULL;
            payload->resolved_type = (type->resolved_type && type->resolved_type->kind == TYPE_OPT)
                ? type->resolved_type->as.opt.base
                : (payload->parts ? NULL : type->resolved_type);
            register_generic_type(ctx, payload);
            // The opt type ITSELF is an emitted typedef (`struct rae_opt_<T>`),
            // so it is registered too — even over a primitive payload, which
            // the primitive/kind early-outs below would otherwise skip (a lone
            // `let some: opt Int = 7` had no rae_opt_int64_t).
            if (generic_index_any(ctx, type, generic_type_is_equal, NULL)) return;
            RAE_GROW1(ctx->generic_types, ctx->generic_type_count, ctx->generic_type_cap);
            ctx->generic_types[ctx->generic_type_count++] = type;
            return;
        }
    }
    if (type->resolved_type && type->resolved_type->kind < TYPE_STRUCT) {
        if (type->resolved_type->kind == TYPE_BUFFER) { for (const AstTypeRef* arg = type->generic_args; arg; arg = arg->next) register_generic_type(ctx, arg); }
        return;
    }
    Str base = {0};
    if (type->parts) base = type->parts->text; else if (type->resolved_type) base = type->resolved_type->name;
    if (base.len > 0) { if (str_eq_cstr(base, "Void") || str_eq_cstr(base, "void") || is_primitive_type(base)) return; }
    // type_refs_equal calls `List(Kind)` and `List(Int)` EQUAL (an enum's
    // resolved TypeInfo is the shared TYPE_INT), which deduped the enum
    // instantiation away so its typedef/toString/eq were never generated.
    // When an enum argument is involved, distinguish by the mangled name —
    // that name IS the C typedef's identity. Types without an enum argument
    // keep the original identity test untouched.
    bool this_has_enum_arg = rae_type_ref_has_enum_arg(ctx, ctx->current_module, type);
    const char* this_mangled = this_has_enum_arg
        ? rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)type) : NULL;
    GenericEnumTwin twin = { ctx, this_has_enum_arg, this_mangled };
    size_t entry = generic_index_find(ctx, type, generic_type_is_registered_twin, &twin);
    if (entry && generic_entry_scanned(ctx, entry - 1)) return;
    if (!entry) {
        RAE_GROW1(ctx->generic_types, ctx->generic_type_count, ctx->generic_type_cap);
        ctx->generic_types[ctx->generic_type_count++] = type;
        entry = ctx->generic_type_count;
    }
    if (register_generic_type_scan_parts(ctx, type, base)) generic_entry_mark_scanned(ctx, entry - 1);
}

/* Registers the type's arguments and its fields; false when its declaration was not found (so a
 * later meeting, when it may be, scans it again) */
static bool register_generic_type_scan_parts(CompilerContext* ctx, const AstTypeRef* type, Str base) {
    for (const AstTypeRef* arg = type->generic_args; arg; arg = arg->next) register_generic_type(ctx, arg);
    bool is_list = str_eq_cstr(base, "List");
    bool is_buffer = (type->resolved_type && type->resolved_type->kind == TYPE_BUFFER) || str_eq_cstr(base, "Buffer");
    if (is_buffer || is_list || str_eq_cstr(base, "Box")) return true;
    // The declaration whose fields are substituted: the TEMPLATE, never an
    // already specialized copy. A copy's fields are concrete (Pair(Pair(Int))
    // has `first: Pair(Int)`), so substituting into it for Pair(Int) gave
    // Pair(Int) back, and — an already registered type rescans its fields —
    // recursed until the stack ran out (a nested generic next to a
    // List(Pair(Int)) crashed the compiler).
    const AstDecl* d = decl_index_find_type(ctx, base, true);
    if (!d) d = decl_index_find_type(ctx, base, false);
    if (!d && ctx->current_module) d = find_type_decl(NULL, ctx->current_module, base);
    if (d && d->kind == AST_DECL_TYPE) {
        for (const AstTypeField* f = d->as.type_decl.fields; f; f = f->next) {
            if (f->type) {
                const AstIdentifierPart* params = d->as.type_decl.generic_params; const AstTypeRef* args = type->generic_args;
                if (!params && d->as.type_decl.generic_template) params = d->as.type_decl.generic_template->as.type_decl.generic_params;
                AstTypeRef* sub = substitute_type_ref(ctx, params, args, f->type); register_generic_type(ctx, sub);
            }
        }
        return true;
    }
    return false;
}

const AstFuncDecl* find_function_overload(const AstModule* module, CFuncContext* ctx, Str name, const Str* param_types, uint16_t param_count, bool is_method, const AstExpr* call_expr) {
    if (!module) return NULL;
    
    size_t named_count = module_index_function_count(module, name);
    for (size_t k = 0; k < named_count; k++) {
        const AstDecl* d = module_index_function_at(module, name, named_count, k);
        {
            const AstFuncDecl* fd = &d->as.func_decl;
            {
                uint16_t fd_param_count = 0;
                for (const AstParam* p = fd->params; p; p = p->next) fd_param_count++;
                
                if (fd_param_count == param_count) {
                    if (is_method && fd->params) {
                        TypeInfo* fd_rec_t = sema_resolve_type(ctx->compiler_ctx, fd->params->type);
                        Str obj_type = {0};
                        if (param_types && param_types[0].len > 0) obj_type = param_types[0];
                        else if (call_expr && call_expr->kind == AST_EXPR_METHOD_CALL) {
                            const AstTypeRef* tr = infer_expr_type_ref(ctx, call_expr->as.method_call.object);
                            if (tr) {
                                const char* m = rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, tr);
                                obj_type = str_from_cstr(m);
                            }
                        }
                        
                        /* Array(T, cap: N) wrappers exist once per cap; the
                         * base name "Array" alone matches every cap. */
                        if (call_expr && call_expr->kind == AST_EXPR_METHOD_CALL
                            && rae_array_ref_cap(fd->params->type) >= 0) {
                            const AstTypeRef* rtr = infer_expr_type_ref(ctx, call_expr->as.method_call.object);
                            if (rae_array_ref_cap(rtr) != rae_array_ref_cap(fd->params->type)) continue;
                        }
                        if (obj_type.len > 0) {
                            if (types_match(fd_rec_t->name, obj_type)) return fd;
                            const char* mfd = rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, fd->params->type);
                            if (str_eq_cstr(obj_type, mfd)) return fd;
                            // For generic methods, the mangled template (e.g. "rae_List_rae_T") never
                            // matches the receiver's concrete name (e.g. "rae_List_int64_t").
                            // Accept a match when the template base equals the receiver's base.
                            if (fd->generic_params) {
                                Str base = get_base_type_name(fd->params->type);
                                if (base.len > 0) {
                                    char prefix[256];
                                    int n = snprintf(prefix, sizeof(prefix), "rae_%.*s", (int)base.len, base.data);
                                    if ((size_t)n < sizeof(prefix)) {
                                        if (str_eq_cstr(obj_type, prefix)) return fd;
                                        if (obj_type.len > (size_t)n + 1 &&
                                            memcmp(obj_type.data, prefix, n) == 0 &&
                                            obj_type.data[n] == '_') return fd;
                                    }
                                }
                            }
                        }
                    } else if (!is_method) {
                        return fd;
                    }
                }
            }
        }
    }

    // Search in imported modules
    for (const AstImport* imp = module->imports; imp; imp = imp->next) {
        if (!imp->module) continue;
        const AstFuncDecl* found = find_function_overload(imp->module, ctx, name, param_types, param_count, is_method, call_expr);
        if (found) return found;
    }

    return NULL;
}


int binary_op_precedence(AstBinaryOp op) {
  switch (op) {
    case AST_BIN_ADD: return PREC_ADD;
    case AST_BIN_SUB: return PREC_ADD;
    case AST_BIN_MUL: return PREC_MUL;
    case AST_BIN_DIV: return PREC_MUL;
    case AST_BIN_MOD: return PREC_MUL;
    case AST_BIN_LT: return PREC_RELATIONAL;
    case AST_BIN_GT: return PREC_RELATIONAL;
    case AST_BIN_LE: return PREC_RELATIONAL;
    case AST_BIN_GE: return PREC_RELATIONAL;
    case AST_BIN_IS: return PREC_EQUALITY;
    case AST_BIN_NEQ: return PREC_EQUALITY;
    case AST_BIN_AND: return PREC_LOGICAL_AND;
    case AST_BIN_OR: return PREC_LOGICAL_OR;
    // C-accurate precedence so emitted-C parens preserve the Rae AST grouping
    // (in C, `<<`/`&` bind LOOSER than `+`, the opposite of Rae's parse-time
    // precedence — only the AST structure carries the real grouping).
    case AST_BIN_BITOR: return PREC_BITWISE_OR;
    case AST_BIN_BITXOR: return PREC_BITWISE_XOR;
    case AST_BIN_BITAND: return PREC_BITWISE_AND;
    case AST_BIN_SHL: return PREC_SHIFT;
    case AST_BIN_SHR: return PREC_SHIFT;
  }
  return PREC_LOWEST;
}



bool emit_string_literal(FILE* out, Str literal) {
  fprintf(out, "(rae_String){(uint8_t*)\"");
  for (size_t i = 0; i < literal.len; i++) {
    char c = literal.data[i];
    switch (c) {
      case '"': fprintf(out, "\\\""); break; case '\\': fprintf(out, "\\\\"); break; case '\n': fprintf(out, "\\n"); break;
      case '\r': fprintf(out, "\\r"); break; case '\t': fprintf(out, "\\t"); break;
      /* OCTAL, not hex. A C hex escape is GREEDY — it consumes every hex digit
       * that follows — so "\xc5\xa1ek" is read as \xa1e, one escape out of
       * range, and the C compiler rejects it. Any Rae literal with a non-ASCII
       * byte followed by [0-9a-fA-F] hit this: "Hosek" with an s-caron, or any
       * string with an umlaut before an 'e'. An octal escape is capped at three
       * digits, so \303\244 is unambiguous whatever follows. */
      default: { if ((unsigned char)c < 32 || (unsigned char)c > 126) fprintf(out, "\\%03o", (unsigned char)c); else fputc(c, out); break; }
    }
  }
  /* is_owned 2 (RAE_STRING_STATIC): a literal's bytes are static, so storing or copying it shares
   * them (rae_string_copy returns it as it is; docs/string-literals-without-copy.md) */
  fprintf(out, "\", %lld, 0, 2}", (long long)literal.len); return true;
}

// True when `type` (a non-view/mod param type) is a heap aggregate for which
// a `rae_deep_copy_<MangledT>` helper is guaranteed to be emitted, so the
// spawn site can hand a worker a private deep copy. Covers List/StringMap/
// IntMap instances (a helper is emitted per generic container instance) and
// non-generic, non-c_struct user structs that need cascade-drop (collected
// into copy_entries). Generic-instance structs and c_structs have no helper.
bool c_spawn_arg_deepcopy_aggregate(CFuncContext* ctx, const AstTypeRef* type) {
  return ctx && c_has_deep_copy_helper(ctx, type) && type_needs_cascade_drop(ctx->compiler_ctx, ctx->module, (AstTypeRef*)type, 0);
}

// Path-1/2 thread eligibility — see header. Every param must be capturable
// for the worker: passed by value in the C ABI (scalar/enum) or deep-copyable
// at the spawn site (String, heap aggregate). Pointer-into-parent shapes
// (mod, view-aggregate) stay on the sequential fallback.
bool c_spawn_threadable(CFuncContext* ctx, const AstFuncDecl* f) {
  /* (an instance only as a spawn's target: its own thunk, below) */
  if (!f || f->is_extern || f->generic_params) return false;
  for (const AstParam* p = f->params; p; p = p->next) {
    if (!p->type) return false;
    if (p->type->is_mod) return false;            // mod = pointer into parent
    if (p->type->is_opt && p->type->is_view) return false;  // an optional reference points into the parent
    Str base = get_base_type_name(p->type);
    bool is_scalar = str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int64")
                  || str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32") || str_eq_cstr(base, "Float64")
                  || str_eq_cstr(base, "Bool")
                  || str_eq_cstr(base, "Int8") || str_eq_cstr(base, "Int16") || str_eq_cstr(base, "Int32")
                  || str_eq_cstr(base, "UInt8") || str_eq_cstr(base, "UInt16") || str_eq_cstr(base, "UInt32")
                  || str_eq_cstr(base, "UInt64")
                  || str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32");
    if (is_scalar) continue;                      // view-numeric is by value; own/copy/plain too
    bool is_enum = ctx && find_enum_decl(ctx, ctx->module, base) != NULL;
    if (is_enum && !p->type->is_view) continue;   // plain/own/copy enum = value; view-enum = pointer
    // own/copy/plain String: the spawn site hands the worker a private
    // rae_string_copy, so it owns a stable heap independent of the parent.
    // view/mod String is a pointer wrapper into the parent → unsafe.
    if (str_eq_cstr(base, "String") && !p->type->is_view && !p->type->is_mod) continue;
    // own/copy/plain heap aggregate (List/Map/struct): the spawn site deep
    // copies it (lvalue) or moves a fresh rvalue, so the worker owns it.
    if (c_spawn_arg_deepcopy_aggregate(ctx, p->type)) continue;
    // POD struct (no heap fields → no cascade drop): captured BY VALUE in the
    // C ABI, like a scalar, so a worker thread safely owns its copy. Covers
    // plain value structs (Vec3, Camera, ...) and c_structs. view/mod are
    // pointers into the parent and stay on the sequential path.
    if (!p->type->is_view && !p->type->is_mod) {
      const AstDecl* td = ctx ? find_type_decl(ctx, ctx->module, base) : NULL;
      if (td && td->kind == AST_DECL_TYPE
          && !type_needs_cascade_drop(ctx->compiler_ctx, ctx->module, (AstTypeRef*)p->type, 0)) {
        continue;
      }
    }
    return false;                                 // view-aggregate, mod, or unknown → sequential
  }
  return true;
}

bool emit_type_ref_as_c_type(CFuncContext* ctx, const AstTypeRef* type, FILE* out, bool skip_ptr) {
  if (!type) { fprintf(out, "int64_t"); return true; }
  // A VALUE optional (`opt T`, not `opt view/mod T`) has a fixed C lowering
  // independent of the payload's resolved-kind dispatch below: a struct-rep
  // payload spells `rae_opt_<T>`, everything else spells `RaeAny`. Handled up
  // front so a generic-param payload (`opt T` in a template) can't lose its
  // opt-ness when the payload is substituted to a primitive.
  {
    /* (an optional reference's TypeInfo, OPT over REF, is no value optional: a copy of its ref
     * without the marks is the payload's type) */
    bool res_opt = type->resolved_type && type->resolved_type->kind == TYPE_OPT
        && !(type->resolved_type->as.opt.base && type->resolved_type->as.opt.base->kind == TYPE_REF);
    if ((type->is_opt || res_opt) && !type->is_view && !type->is_mod) {
      AstTypeRef ot = *type; ot.is_opt = true;
      if (rae_opt_is_struct_rep(&ot)) fprintf(out, "%s", rae_opt_type_name(ctx, &ot));
      else fprintf(out, "RaeAny");
      return true;
    }
  }
  /* a reference to an optional (an instance's `view T` of an optional T): a pointer to
   * its box, as the template spells `view T` (c_type_parameter_is_optional) */
  if (type->is_optional_box && type->is_opt) {
    AstTypeRef boxed = *type;
    boxed.is_view = false; boxed.is_mod = false; boxed.is_optional_box = false; boxed.resolved_type = NULL;
    if (rae_opt_is_struct_rep(&boxed)) {
      if (type->is_view && !type->is_mod) fprintf(out, "const ");
      fprintf(out, "%s%s", rae_opt_type_name(ctx, &boxed), skip_ptr ? "" : "*");
      return true;
    }
  }
    if (type->resolved_type) {
      TypeInfo* t = type->resolved_type; bool is_ptr = (type->is_view || type->is_mod) && !skip_ptr;
      /* an optional reference (`opt view T`) is a pointer to T that may be null */
      if (t->kind == TYPE_OPT && t->as.opt.base && t->as.opt.base->kind == TYPE_REF && t->as.opt.base->as.ref.base) {
          t = t->as.opt.base->as.ref.base;
          /* (a fixed-width integer's `view` is passed by value, but one that may be missing is a
           * pointer) */
          if (is_ptr && t->kind == TYPE_INT && !t->as.integer.enum_decl
              && (t->as.integer.bits != 64 || t->as.integer.is_unsigned)) {
              if (type->is_view && !type->is_mod) fprintf(out, "const ");
              fprintf(out, "%s*", rae_int_c_name(t->as.integer.bits, t->as.integer.is_unsigned));
              return true;
          }
          /* an enum's and an Any's: a plain pointer, const for a `view` */
          bool enum_payload = t->kind == TYPE_INT && (t->as.integer.enum_decl
              || (ctx && ctx->module && type->parts && !type->parts->next
                  && find_enum_decl(ctx, ctx->module, type->parts->text)));
          if (is_ptr && (enum_payload || t->kind == TYPE_ANY)) {
              if (type->is_view && !type->is_mod) fprintf(out, "const ");
              fprintf(out, "%s*", t->kind == TYPE_ANY ? "RaeAny" : "int64_t");
              return true;
          }
      }
      /* Ptr's TypeInfo is Buffer(void), but a borrowed Ptr is a reference to
       * the pointer value itself. Preserve that extra level: Ptr -> void*,
       * view/mod Ptr -> void**. */
      if (type->parts && str_eq_cstr(type->parts->text, "Ptr")) {
          fprintf(out, "void*");
          if (is_ptr) fprintf(out, "*");
          return true;
      }
      /* Sema types every enum as Int, so a `view <Enum>` ref (spelled by
       * its enum name, resolved to TYPE_INT — e.g. a specialized `view T`
       * with T = Direction) must NOT take the Int fast path below: that
       * prints the rae_View_Int64 wrapper, while callers pass and the body
       * reads an `int64_t*` for a view enum (the un-resolved path, further
       * down). Same C type from both paths. */
      if (t->kind == TYPE_INT && (t->as.integer.enum_decl
                                  || (ctx && ctx->module && type->parts && !type->parts->next
                                      && find_enum_decl(ctx, ctx->module, type->parts->text)))) {
          fprintf(out, "int64_t"); if (is_ptr) fprintf(out, "*");
          return true;
      }
      if (t->kind == TYPE_INT) {
          const char* inm = rae_int_c_name(t->as.integer.bits, t->as.integer.is_unsigned);
          bool is_canonical_int = (t->as.integer.bits == 64 && !t->as.integer.is_unsigned);
          if (is_ptr && is_canonical_int) { fprintf(out, "rae_%s_Int64", type->is_mod ? "Mod" : "View"); }
          else if (is_ptr) {
              // a fixed-width integer has no wrapper: a plain pointer. The caller of a
              // `view` adds its own, or passes the number by value
              if (type->is_view && !type->is_mod) fprintf(out, "const ");
              fprintf(out, type->is_mod ? "%s*" : "%s", inm);
          }
          else fprintf(out, "%s", inm);
          return true;
      }
      if (t->kind == TYPE_FLOAT) { if (is_ptr) fprintf(out, "rae_%s_Float", type->is_mod ? "Mod" : "View"); else fprintf(out, "float"); return true; }
      if (t->kind == TYPE_FLOAT64) { if (is_ptr) fprintf(out, "rae_%s_Float64", type->is_mod ? "Mod" : "View"); else fprintf(out, "double"); return true; }
      if (t->kind == TYPE_BOOL) { if (is_ptr) fprintf(out, "rae_%s_Bool", type->is_mod ? "Mod" : "View"); else fprintf(out, "rae_Bool"); return true; }
      if (t->kind == TYPE_CHAR) { if (is_ptr) fprintf(out, "rae_%s_Char", type->is_mod ? "Mod" : "View"); else fprintf(out, "uint32_t"); return true; }
      if (t->kind == TYPE_STRING) { if (is_ptr) fprintf(out, "rae_%s_String", type->is_mod ? "Mod" : "View"); else fprintf(out, "rae_String"); return true; }
      if (t->kind == TYPE_OPT && rae_typeinfo_opt_is_struct_rep(t->as.opt.base)) {
          fprintf(out, "%s", type_mangle_name(ctx->compiler_ctx->ast_arena, t).data);
          if (is_ptr) fprintf(out, "*");
          return true;
      }
      if (t->kind == TYPE_ANY || t->kind == TYPE_OPT) { fprintf(out, "RaeAny"); if (is_ptr) fprintf(out, "*"); return true; }
      if (t->kind == TYPE_ARRAY) {
          /* Array(T, cap: N) lowers to a STRUCT wrapping T[N], never a bare
           * T[N]: a bare C array decays to a pointer on assignment and
           * parameter passing, so `a = b` would copy a pointer and silently
           * reintroduce aliasing. The struct gives real by-value semantics
           * with identical layout and no ABI cost.
           * See docs/value-aggregates-and-ownership.md §1.5. */
          if (type->is_view) fprintf(out, "const ");
          fprintf(out, "%s", type_mangle_name(ctx->compiler_ctx->ast_arena, t).data);
          if (is_ptr) fprintf(out, "*");
          return true;
      }
      if (t->kind == TYPE_BUFFER) {
          if (type->is_view) fprintf(out, "const ");
          if (t->as.buffer.base->kind == TYPE_ANY || t->as.buffer.base->kind == TYPE_VOID) fprintf(out, "void*");
          else { AstTypeRef tmp = { .resolved_type = t->as.buffer.base }; emit_type_ref_as_c_type(ctx, &tmp, out, false); fprintf(out, "*"); }
          return true;
      }
      if (t->kind == TYPE_TASK) {
          // Type-erased handle: the result type T is recovered at the
          // get() call site. A `view`/`mod` Task is a reference to the handle
          // like any other reference (the caller passes `&task`, the body reads
          // `(*task)`), so it is a RaeTask**.
          fprintf(out, (type->is_view || type->is_mod) ? "RaeTask**" : "RaeTask*");
          return true;
      }
      if (t->kind == TYPE_STRUCT) {
          if (type->is_view) fprintf(out, "const ");
          // c_struct types (raylib's, and any binding's WGPU*/SDL_* etc.) emit
          // their BARE C name — the real library struct from a cheader, never a
          // rae_-prefixed redefinition. General FFI (#497), not raylib-only.
          const AstDecl* sdecl = t->as.structure.decl;
          bool is_c_struct = sdecl && sdecl->kind == AST_DECL_TYPE
              && has_property(sdecl->as.type_decl.properties, "c_struct");
          if (is_c_struct) {
              fprintf(out, "%.*s", (int)t->name.len, t->name.data);
          } else if (type->parts && type->generic_args
                     && rae_type_ref_has_enum_arg(ctx->compiler_ctx, ctx->module, type)) {
              // The enum-argument case: the TypeInfo spelling would erase the
              // enum to int64 and collide with the Int instantiation, whose
              // typedef/toString are a DIFFERENT type. Use the written name.
              fprintf(out, "%s", rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, (AstTypeRef*)type));
          } else {
              const char* name = type_mangle_name(ctx->compiler_ctx->ast_arena, t).data;
              fprintf(out, "%s", name);
          }
          if (is_ptr) fprintf(out, "*");
          return true;
      }
  }
  if (!type->parts) { fprintf(out, "int64_t"); return true; }
  bool is_ptr = (type->is_view || type->is_mod) && !skip_ptr;
  // `opt view T` / `opt mod T` (spec 4.1) lower to the SAME reference wrapper as
  // `view T` / `mod T`, with a null `.ptr` meaning `none`. A reference is
  // already a pointer, and "might not be there" is what a null pointer means --
  // so an optional reference costs 8 bytes and no allocation, where boxing it
  // into RaeAny would cost 48 and, for anything wider than the union, a malloc.
  //
  // Only a NON-reference optional needs the box.
  if (type->is_opt && !(type->is_view || type->is_mod)) {
    if (rae_opt_is_struct_rep(type)) fprintf(out, "%s", rae_opt_type_name(ctx, type));
    else fprintf(out, "RaeAny");
    return true;
  }
  Str base = type->parts->text; bool is_mod = type->is_mod; bool is_view = type->is_view && !is_mod;
  if (str_eq_cstr(base, "Int64") || str_eq_cstr(base, "Int")) { if (is_ptr) fprintf(out, "rae_%s_Int64", is_mod ? "Mod" : "View"); else fprintf(out, "int64_t"); return true; }
  if (str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")) { if (is_ptr) fprintf(out, "rae_%s_Float", is_mod ? "Mod" : "View"); else fprintf(out, "float"); return true; }
  if (str_eq_cstr(base, "Float64")) { if (is_ptr) fprintf(out, "rae_%s_Float64", is_mod ? "Mod" : "View"); else fprintf(out, "double"); return true; }
  if (str_eq_cstr(base, "Bool")) { if (is_ptr) fprintf(out, "rae_%s_Bool", is_mod ? "Mod" : "View"); else fprintf(out, "rae_Bool"); return true; }
  if (str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32")) { if (is_ptr) fprintf(out, "rae_%s_Char%s", is_mod ? "Mod" : "View", str_eq_cstr(base, "Char32") ? "32" : ""); else fprintf(out, "uint32_t"); return true; }
  if (str_eq_cstr(base, "String")) { if (is_ptr) fprintf(out, "rae_%s_String", is_mod ? "Mod" : "View"); else fprintf(out, "rae_String"); return true; }
  if (str_eq_cstr(base, "Any")) { if (is_ptr) fprintf(out, "%sRaeAny*", type->is_view ? "const " : ""); else fprintf(out, "RaeAny"); return true; }
  if (str_eq_cstr(base, "Ptr")) { fprintf(out, "void*"); if (is_ptr) fprintf(out, "*"); return true; }
  if (str_eq_cstr(base, "Buffer") && type->generic_args) {
        if (type->is_view) fprintf(out, "const ");
        Str arg_base = get_base_type_name(type->generic_args); if (str_eq_cstr(arg_base, "Any") || arg_base.len == 0) { fprintf(out, "void*"); return true; }
        emit_type_ref_as_c_type(ctx, type->generic_args, out, false); fprintf(out, "*"); return true;
  }
  if (str_eq_cstr(base, "Task")) { fprintf(out, (type->is_view || type->is_mod) ? "RaeTask**" : "RaeTask*"); return true; }
  // Check if this is an enum type — emit as int64_t
  if (ctx) {
      const AstDecl* ed = find_enum_decl(ctx, ctx->module, base);
      if (ed) { if (is_ptr && is_view) fprintf(out, "const "); fprintf(out, "int64_t"); if (is_ptr) fprintf(out, "*"); return true; }
  }
  if (ctx) {
      const AstDecl* td = find_type_decl(ctx, ctx->module, base);
      if (td && td->kind == AST_DECL_TYPE && has_property(td->as.type_decl.properties, "c_struct")) {
          if (is_ptr && is_view) fprintf(out, "const ");
          fprintf(out, "%.*s", (int)base.len, base.data);
          if (is_ptr) fprintf(out, "*");
          return true;
      }
  }
  // A view is `const T*` in every position (a parameter, a local, a return),
  // as the resolved-struct branch above spells it: one rule, so passing a
  // view on never drops `const` (-Wincompatible-pointer-types-discards-
  // qualifiers, which `-w` used to hide).
  const char* mangled = rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, type);
  if (is_ptr && is_view) fprintf(out, "const ");
  fprintf(out, "%s", mangled);
  if (is_ptr) fprintf(out, "*");
  return true;
}

// The C type a parameter is declared with (without its name). Also used by
// emit_parallel_loop, which re-declares a captured parameter under its own
// type inside the outlined parallelLoop body.
/* Is `type` a `view T` / `mod T` whose type parameter is bound to an optional
 * here (a `List(opt Int)`'s `contains(value: view T)`)? A reference to the
 * optional, not an `opt view` of its payload. */
bool c_type_parameter_is_optional(const AstTypeRef* type) {
    if (type && type->is_optional_box && type->is_opt) {
        AstTypeRef boxed = *type;
        boxed.is_view = false; boxed.is_mod = false; boxed.is_optional_box = false; boxed.resolved_type = NULL;
        return rae_opt_is_struct_rep(&boxed);
    }
    return false;
}

void emit_param_c_type(CFuncContext* ctx, const AstParam* p, FILE* out, bool is_extern) {
        if (!is_extern && p->type->is_optional_box && c_type_parameter_is_optional(p->type)) {
            emit_type_ref_as_c_type(ctx, p->type, out, false);
            return;
        }
        /* `opt view T` (`opt mod T`, `opt own T`) in a specialization is that of
         * the concrete type: as `T` it was a pointer to the optional's box */
        bool is_mod = p->type->is_mod, is_val = p->type->is_val, is_view = p->type->is_view;
        Str base = get_base_type_name(p->type);
        // Stage 6: `view`/`copy`/`own` on a numeric primitive lowers
        // to the same plain pass-by-value type as bare T. Only `mod`
        // on a numeric primitive needs the ref wrapper. String stays
        // a ref under view/mod because String owns heap.
        bool is_num_prim = is_scalar_primitive_type(base);
        bool view_or_mod = is_view || is_mod;
        /* An optional reference stays a reference: its null pointer is `none` */
        if (is_num_prim && view_or_mod && !is_mod && !p->type->is_opt) {
            // view-on-primitive collapses to bare T at the C level.
            is_view = false;
            view_or_mod = false;
        }
        bool is_ptr = is_extern ? (is_mod || is_view) : (is_mod || is_view || (!is_val && !is_primitive_type(base)));
        if (is_view && !is_ptr && !str_eq_cstr(base, "String")) fprintf(out, "const ");
        CFuncContext p_ctx = *ctx; AstTypeRef p_type = *p->type; p_type.is_view = is_view; p_type.is_mod = is_mod;
        emit_type_ref_as_c_type(&p_ctx, &p_type, out, false);
}

/* `realtime` -> RAE_NONBLOCKING, `noAlloc` -> RAE_NONALLOCATING (rae_runtime.h):
 * clang's function effects check the generated C against the same promise
 * the Rae check made (docs/realtime-language-design.md §5.1) */
const char* c_effect_attribute(const AstFuncDecl* func) {
  if (!func) return "";
  if (func->is_realtime) return " RAE_NONBLOCKING";
  if (func->is_no_alloc) return " RAE_NONALLOCATING";
  return "";
}

bool emit_param_list(CFuncContext* ctx, const AstParam* params, FILE* out, bool is_extern) {
  size_t index = 0;
  for (const AstParam* p = params; p; p = p->next) {
    if (index > 0) fprintf(out, ", ");
    if (p->type) {
        emit_param_c_type(ctx, p, out, is_extern);
        fprintf(out, " %.*s", (int)p->name.len, p->name.data);
    }
    index++;
  }
  if (index == 0) fprintf(out, "void");
  return true;
}

const char* c_return_type(CFuncContext* ctx, const AstFuncDecl* func) {
  if (str_eq_cstr(func->name, "rae_ext_rae_buf_alloc") || str_eq_cstr(func->name, "__buf_alloc") || str_eq_cstr(func->name, "rae_ext_rae_buf_resize") || str_eq_cstr(func->name, "__buf_resize") || str_eq_cstr(func->name, "rae_ext_rae_str_to_cstr") || str_eq_cstr(func->name, "toCStr")) return "void*";
  if (str_eq_cstr(func->name, "rae_ext_rae_buf_free") || str_eq_cstr(func->name, "__buf_free") || str_eq_cstr(func->name, "rae_ext_rae_buf_copy") || str_eq_cstr(func->name, "__buf_copy")) return "void";
  if (c_has_several_results(func) && ctx) return c_results_type_name(ctx, func);
  if (func->returns && func->returns->type) {
    // An optional REFERENCE return is a nullable pointer, not a box (spec 4.1);
    // only a non-reference optional needs RaeAny.
    AstTypeRef* tr = func->returns->type;
    if (tr->is_opt && !(tr->is_view || tr->is_mod)) {
      if (rae_opt_is_struct_rep(tr)) return rae_opt_type_name(ctx, tr);
      return "RaeAny";
    }
    bool is_view = tr->is_view, is_mod = tr->is_mod, is_ptr = is_view || is_mod;
    Str base = get_base_type_name(tr);
    // Every Task is the one pointer; its `rae_Task_<T>` name is declared only
    // when the program writes that Task as a type of something
    if (str_eq_cstr(base, "Task") && !is_ptr) return "RaeTask*";
    // Check if return type is an enum — emit as int64_t
    if (ctx && ctx->module) {
        const AstDecl* ed = find_enum_decl(ctx, ctx->module, base);
        if (ed) return is_ptr ? (is_view ? "const int64_t*" : "int64_t*") : "int64_t";
    }
    if (is_primitive_type(base)) {
        if (tr->is_opt && is_ptr) {
          const char* const_prefix = is_view ? "const " : "";
          const char* primitive = "int64_t";
          if (str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")) primitive = "float";
          else if (str_eq_cstr(base, "Float64")) primitive = "double";
          else if (str_eq_cstr(base, "Bool")) primitive = "rae_Bool";
          else if (str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32")) primitive = "uint32_t";
          else if (str_eq_cstr(base, "String")) primitive = "rae_String";
          else if (str_eq_cstr(base, "Any") || str_eq_cstr(base, "RaeAny")) primitive = "RaeAny";
          else if (!str_eq_cstr(base, "Int") && !str_eq_cstr(base, "Int64") && is_scalar_primitive_type(base))
            primitive = map_rae_type_to_c(base);  /* a fixed-width integer */
          char* pointer_type = malloc(strlen(const_prefix) + strlen(primitive) + 2);
          sprintf(pointer_type, "%s%s*", const_prefix, primitive);
          return pointer_type;
        }
        if (str_eq_cstr(base, "Int64") || str_eq_cstr(base, "Int")) return is_ptr ? (is_mod ? "rae_Mod_Int64" : "rae_View_Int64") : "int64_t";
        if (str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")) return is_ptr ? (is_mod ? "rae_Mod_Float" : "rae_View_Float") : "float";
        if (str_eq_cstr(base, "Float64")) return is_ptr ? (is_mod ? "rae_Mod_Float64" : "rae_View_Float64") : "double";
        if (str_eq_cstr(base, "Bool")) return is_ptr ? (is_mod ? "rae_Mod_Bool" : "rae_View_Bool") : "rae_Bool";
        // The same names emit_type_ref_as_c_type gives a binding of the type,
        // so a `view Char` result initializes a `view Char` local
        if (str_eq_cstr(base, "Char")) return is_ptr ? (is_mod ? "rae_Mod_Char" : "rae_View_Char") : "uint32_t";
        if (str_eq_cstr(base, "Char32")) return is_ptr ? (is_mod ? "rae_Mod_Char32" : "rae_View_Char32") : "uint32_t";
        if (str_eq_cstr(base, "String")) return is_ptr ? (is_mod ? "rae_Mod_String" : "rae_View_String") : "rae_String";
    }
    // Buffer(T) is a raw pointer (no wrapper struct), like rae_ext_rae_buf_alloc's
    // return — so a Buffer-returning extern (e.g. image.loadPng) lowers to void*,
    // not the mangled rae_Buffer_<T> (which has no typedef). Mirrors the param
    // path in emit_type_ref_as_c_type.
    if (str_eq_cstr(base, "Buffer")) return "void*";
    // Ptr is the opaque pointer primitive (Buffer(void)); a Ptr-returning Rae
    // function lowers to void*, not the phantom rae_Ptr. Mirrors sema resolving
    // Ptr to Buffer(void) and the param path.
    if (str_eq_cstr(base, "Ptr")) return "void*";
    // Match emit_type_ref_as_c_type: C-boundary structs use the header's
    // bare name in signatures and return temporaries, including after generic
    // substitution. Keep view/mod pointer qualification below unchanged.
    const AstDecl* typeDecl = find_type_decl(ctx, ctx->module, base);
    bool isCStruct = typeDecl && typeDecl->kind == AST_DECL_TYPE
        && has_property(typeDecl->as.type_decl.properties, "c_struct");
    const char* typeName = isCStruct
        ? str_to_cstr(base)
        : rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, tr);
    if (strcmp(typeName, "RaeAny") == 0) return "RaeAny";
    if (strcmp(typeName, "rae_Int64") == 0 || strcmp(typeName, "int64_t") == 0) return "int64_t";
    if (strcmp(typeName, "rae_Bool") == 0) return "rae_Bool";
    if (strcmp(typeName, "rae_String") == 0) return "rae_String";
    if (is_ptr) { char* pointerType = malloc(strlen(typeName) + 16); sprintf(pointerType, "%s%s*", is_view ? "const " : "", typeName); return pointerType; }
    return typeName;
  }
  return func_has_return_value(func) ? "int64_t" : "void";
}

bool func_has_return_value(const AstFuncDecl* func) { return func->returns != NULL; }
Str get_local_type_name(CFuncContext* ctx, Str name) { for (int i = (int)ctx->local_count - 1; i >= 0; i--) if (str_eq(ctx->locals[i], name)) return ctx->local_types[i]; return (Str){0}; }
const AstTypeRef* get_local_type_ref(CFuncContext* ctx, Str name) { for (int i = (int)ctx->local_count - 1; i >= 0; i--) if (str_eq(ctx->locals[i], name)) return ctx->local_type_refs[i]; return NULL; }

bool emit_auto_init(CFuncContext* ctx, const AstTypeRef* type, FILE* out) {
    if (!type) { fprintf(out, "{0}"); return true; }
    if (type->is_opt) {
        if (!(type->is_view || type->is_mod) && rae_opt_is_struct_rep(type))
            fprintf(out, "(%s){0}", rae_opt_type_name(ctx, type));
        else fprintf(out, "rae_any_none()");
        return true;
    }
    Str base = get_base_type_name(type);
    if (str_eq_cstr(base, "Int64") || str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int32") || str_eq_cstr(base, "UInt64") || str_eq_cstr(base, "UInt32") || str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32")) fprintf(out, "0");
    else if (str_eq_cstr(base, "Float64") || str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")) fprintf(out, "0.0");
    else if (str_eq_cstr(base, "Bool")) fprintf(out, "false");
    else if (is_scalar_primitive_type(base)) fprintf(out, "0");
    else if (str_eq_cstr(base, "String")) fprintf(out, "(rae_String){0}");
    /* Buffer and Ptr are emitted as C POINTERS, so their zero value is a null
     * pointer, not a braced aggregate. `{0}` compiles but earns
     * -Wbraced-scalar-init on every one -- fourteen of them in example 114
     * alone, from the List globals whose `data` field is a Buffer. */
    else if (str_eq_cstr(base, "Buffer") || str_eq_cstr(base, "Ptr")) fprintf(out, "NULL");
    else {
        const AstDecl* d = find_type_decl(ctx, ctx->module, base);
        if (d && d->kind == AST_DECL_TYPE) emit_struct_auto_init(ctx, d, type, out);
        else if (find_enum_decl(ctx, ctx->module, base)) fprintf(out, "0");
        else fprintf(out, "{0}");
    }
    return true;
}

// A field's declared default (`count: Int = 5`), written with the field's
// type as the expected type so a bare `{ x: 1.0 }` default lowers.
// A String default built at run time (`text: String = Sys.getEnv(...)`, `=
// someName()`, an interpolation) is a String-pool temporary: taken out of the
// pool, as a given field's call result is (c_expr.c's struct literal), or the
// enclosing function's pool flush frees it while the struct still holds it,
// and the struct's drop frees it a second time.
static bool field_default_is_pooled_string(const AstTypeField* field, const AstTypeRef* field_tr) {
    if (!field || !field->default_value || !field_tr) return false;
    if (field_tr->is_view || field_tr->is_mod || field_tr->is_opt) return false;
    if (!str_eq_cstr(get_base_type_name(field_tr), "String")) return false;
    AstExprKind kind = field->default_value->kind;
    return kind == AST_EXPR_CALL || kind == AST_EXPR_METHOD_CALL
        || kind == AST_EXPR_INTERP || kind == AST_EXPR_BINARY || kind == AST_EXPR_MATCH;
}

void emit_field_default(CFuncContext* ctx, const AstTypeField* field, const AstTypeRef* field_tr, FILE* out) {
    bool saved_has_expected = ctx->has_expected_type;
    AstTypeRef saved_expected = ctx->expected_type;
    ctx->expected_type = *field_tr;
    ctx->has_expected_type = true;
    bool take = field_default_is_pooled_string(field, field_tr);
    if (take) fprintf(out, "rae_string_pool_take(");
    emit_expr(ctx, field->default_value, out, PREC_LOWEST, false, false);
    if (take) fprintf(out, ")");
    ctx->has_expected_type = saved_has_expected;
    ctx->expected_type = saved_expected;
}

// Does building a `type_decl` value without its fields need more than zeros:
// a field with a declared default, here or in a nested struct field?
bool struct_has_field_defaults(CFuncContext* ctx, const AstDecl* decl, int depth) {
    if (!decl || decl->kind != AST_DECL_TYPE || depth > 8) return false;
    for (const AstTypeField* f = decl->as.type_decl.fields; f; f = f->next) {
        if (f->default_value) return true;
        if (!f->type || f->type->is_opt || f->type->is_view || f->type->is_mod) continue;
        Str base = get_base_type_name(f->type);
        const AstDecl* nested = find_type_decl(ctx, ctx->module, base);
        if (nested && nested != decl && struct_has_field_defaults(ctx, nested, depth + 1)) return true;
    }
    return false;
}

// A struct value with no fields given: each field its declared default, else
// its type's zero (a nested struct recursively the same).
bool emit_struct_auto_init(CFuncContext* ctx, const AstDecl* decl, const AstTypeRef* tr, FILE* out) {
    fprintf(out, "{ ");
    for (const AstTypeField* f = decl->as.type_decl.fields; f; f = f->next) {
        fprintf(out, ".%.*s = ", (int)f->name.len, f->name.data);
        AstTypeRef* field_tr = substitute_type_ref(ctx->compiler_ctx, decl->as.type_decl.generic_params, tr->generic_args, f->type);
        if (f->default_value && field_tr && !field_tr->is_view && !field_tr->is_mod)
            emit_field_default(ctx, f, field_tr, out);
        else
            emit_auto_init(ctx, field_tr, out);
        if (f->next) fprintf(out, ", ");
    }
    fprintf(out, " }"); return true;
}

bool is_pointer_type(CFuncContext* ctx, Str name) {
    if (str_eq_cstr(name, "Buffer") || str_eq_cstr(name, "List")) return true;
    for (int i = (int)ctx->local_count - 1; i >= 0; i--) {
        if (str_eq(ctx->locals[i], name)) {
            if (ctx->local_is_ptr[i]) return true;
            const AstTypeRef* tr = ctx->local_type_refs[i];
            if (tr) {
                Str base = get_base_type_name(tr);
                if (str_eq_cstr(base, "Buffer") || str_eq_cstr(base, "List")) return true;
            }
            return false;
        }
    }
    return false;
}

bool is_generic_param(const AstIdentifierPart* params, Str name) { const AstIdentifierPart* p = params; while (p) { if (str_eq(p->text, name)) return true; p = p->next; } return false; }

// Try to interpret an argument expression as a compile-time type
// argument. Returns the corresponding AstTypeRef* if the expression
// names a known type (primitive like `Int` / `String`, a user-
// declared `type ...`, or a parameterised type like `List(Int)`),
// otherwise NULL. Shared between emission (c_call.c) and discovery
// (c_discovery.c) so both passes see the same hoisted form of the
// new generic-call syntax:
//
//   createList(String, initialCap: 4)        // positional type arg
//   createList(type: String, initialCap: 4)  // named type arg
//   String.createList(initialCap: 4)         // dot-call on type
//
// all hoist `String` into `expr->as.call.generic_args`.
/* In an instance's clone (no type parameters in the context), a type parameter the clone
 * left as its name: one bound to an optional, which has no spelling as an expression. Its
 * argument, from the clone's specialization_args; NULL for any other name. */
const AstTypeRef* c_clone_type_parameter(CFuncContext* ctx, Str name) {
    if (!ctx || !ctx->func_decl) return NULL;
    const AstFuncDecl* f = ctx->func_decl;
    if (!f->generic_template || f->generic_template->kind != AST_DECL_FUNC) return NULL;
    const AstTypeRef* arg = f->specialization_args;
    for (const AstIdentifierPart* param = f->generic_template->as.func_decl.generic_params; param && arg;
         param = param->next, arg = arg->next)
        if (str_eq(param->text, name)) return arg;
    return NULL;
}

AstTypeRef* try_as_type_arg(CFuncContext* ctx, const AstExpr* val) {
    if (!val) return NULL;
    Str name = {0};
    AstCallArg* nested_args = NULL;
    /* `Entry(V)` of an optional V in an instance's clone: V is the call's type argument */
    const AstTypeRef* nested_types = NULL;
    if (val->kind == AST_EXPR_IDENT) {
        name = val->as.ident;
    } else if (val->kind == AST_EXPR_CALL && val->as.call.callee
               && val->as.call.callee->kind == AST_EXPR_IDENT) {
        name = val->as.call.callee->as.ident;
        nested_args = val->as.call.args;
        nested_types = val->as.call.generic_args;
    } else {
        return NULL;
    }
    if (name.len == 0) return NULL;
    // A local / global binding with the same name takes priority —
    // `let String = 0; foo(String, ...)` passes a value, not a type.
    if (get_local_type_ref(ctx, name)) return NULL;
    if (!nested_args && !nested_types) {
        const AstTypeRef* left = c_clone_type_parameter(ctx, name);
        if (left) {
            AstTypeRef* copy = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
            *copy = *left;
            copy->next = NULL;
            return copy;
        }
    }
    bool is_type = is_primitive_type(name) || str_eq_cstr(name, "Ptr")
        /* a type argument written out in an instance's clone (`Task(Int)` has no declaration) */
        || val->is_written_out
        || (ctx->module && find_type_decl(ctx, ctx->module, name) != NULL)
        || (ctx->module && find_enum_decl(ctx, ctx->module, name) != NULL);  // an enum is a type argument too
    // Inside a generic function body, the bound generic param is also
    // a valid type expression — e.g. `createIntMap(V)` body calls
    // `createInt64Map(V, initialCap: …)` where V resolves to a type.
    if (!is_type) return NULL;
    AstIdentifierPart* part = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstIdentifierPart));
    *part = (AstIdentifierPart){.text = name};
    AstTypeRef* tr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
    *tr = (AstTypeRef){.parts = part};
    if (nested_args || nested_types) {
        AstTypeRef* head = NULL; AstTypeRef* tail = NULL;
        for (const AstTypeRef* nt = nested_types; nt; nt = nt->next) {
            AstTypeRef* inner = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
            *inner = *nt;
            inner->next = NULL;
            if (!head) head = inner; else tail->next = inner;
            tail = inner;
        }
        for (AstCallArg* na = nested_args; na; na = na->next) {
            AstTypeRef* inner = NULL;
            if (na->name.len && na->value && na->value->kind == AST_EXPR_INTEGER) {
                /* a value argument of the type: `cap: 2` of `Array(Int, cap: 2)` */
                inner = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                *inner = (AstTypeRef){.is_value_arg = true, .value_name = na->name, .value_expr = na->value,
                                      .value_folded = strtoll(na->value->as.integer.data, NULL, 10)};
            } else {
                inner = try_as_type_arg(ctx, na->value);
            }
            if (!inner) return NULL;
            if (!head) head = inner; else tail->next = inner;
            tail = inner;
        }
        tr->generic_args = head;
    }
    return tr;
}


// The type the first argument of enumFromName, enumName, enumMembers and enumCount
// names: a name, or a type written out in an instance (`List(Int)`). Arena-allocated.
static AstTypeRef* c_enum_call_type_ref(CFuncContext* ctx, const AstExpr* te) {
    AstTypeRef* tr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
    memset(tr, 0, sizeof *tr);
    if (te->kind != AST_EXPR_IDENT) {
        AstTypeRef* written = try_as_type_arg(ctx, te);
        if (written) { *tr = *written; tr->next = NULL; return tr; }
    }
    tr->parts = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(tr->parts, 0, sizeof *tr->parts);
    tr->parts->text = te->kind == AST_EXPR_IDENT ? te->as.ident
        : (te->kind == AST_EXPR_CALL && te->as.call.callee && te->as.call.callee->kind == AST_EXPR_IDENT
           ? te->as.call.callee->as.ident : (Str){0});
    return tr;
}

// #960: is `expr` the intrinsic call `enumFromName(E, name: s)`? Returns the
// enum-type identifier expression (E) or NULL.
const AstExpr* c_call_enum_from_name_type(const AstExpr* expr) {
    if (!expr || expr->kind != AST_EXPR_CALL || !expr->as.call.callee
        || expr->as.call.callee->kind != AST_EXPR_IDENT
        || !str_eq_cstr(expr->as.call.callee->as.ident, "enumFromName")) return NULL;
    const AstCallArg* ta = expr->as.call.args;
    if (!ta || !ta->next || ta->next->next || !ta->value
        || (ta->value->kind != AST_EXPR_IDENT && !ta->value->is_written_out)) return NULL;
    return ta->value;
}

// The `opt E` type ref of an enumFromName call, with E substituted through the
// current generic context. Arena-allocated; NULL when not such a call.
const AstTypeRef* c_call_enum_from_name_opt_type(CFuncContext* ctx, const AstExpr* expr) {
    const AstExpr* te = c_call_enum_from_name_type(expr);
    if (!te) return NULL;
    AstTypeRef* tr = c_enum_call_type_ref(ctx, te);
    AstTypeRef* sub = substitute_type_ref(ctx->compiler_ctx, NULL, NULL, tr);
    if (sub && sub != tr) {
        AstTypeRef* copy = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
        *copy = *sub; copy->next = NULL; tr = copy;
    }
    tr->is_opt = true; tr->is_view = false; tr->is_mod = false;
    return tr;
}

// The mirror of enumFromName: is `expr` the intrinsic call
// `enumName(E, value: v)`? Returns the enum-type identifier expression (E).
const AstExpr* c_call_enum_name_type(const AstExpr* expr) {
    if (!expr || expr->kind != AST_EXPR_CALL || !expr->as.call.callee
        || expr->as.call.callee->kind != AST_EXPR_IDENT
        || !str_eq_cstr(expr->as.call.callee->as.ident, "enumName")) return NULL;
    const AstCallArg* ta = expr->as.call.args;
    if (!ta || !ta->next || ta->next->next || !ta->value
        || (ta->value->kind != AST_EXPR_IDENT && !ta->value->is_written_out)) return NULL;
    return ta->value;
}

// E of an enumName call, substituted through the generic context (not opt).
const AstTypeRef* c_call_enum_name_enum_type(CFuncContext* ctx, const AstExpr* expr) {
    const AstExpr* te = c_call_enum_name_type(expr);
    if (!te) return NULL;
    AstTypeRef* tr = c_enum_call_type_ref(ctx, te);
    AstTypeRef* sub = substitute_type_ref(ctx->compiler_ctx, NULL, NULL, tr);
    if (sub && sub != tr) {
        AstTypeRef* copy = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
        *copy = *sub; copy->next = NULL; tr = copy;
    }
    tr->is_opt = false; tr->is_view = false; tr->is_mod = false;
    return tr;
}

// The `opt String` every enumName call yields.
const AstTypeRef* c_call_enum_name_opt_string_type(CFuncContext* ctx) {
    AstTypeRef* tr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
    memset(tr, 0, sizeof *tr);
    tr->parts = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(tr->parts, 0, sizeof *tr->parts);
    tr->parts->text.data = "String"; tr->parts->text.len = 6;
    tr->is_opt = true;
    return tr;
}

// enumMembers(E) / enumCount(E): is `expr` one of those intrinsic calls (one
// positional type-identifier argument)? Returns the E identifier expression.
static const AstExpr* c_call_enum_unary_type(const AstExpr* expr, const char* name) {
    if (!expr || expr->kind != AST_EXPR_CALL || !expr->as.call.callee
        || expr->as.call.callee->kind != AST_EXPR_IDENT
        || !str_eq_cstr(expr->as.call.callee->as.ident, name)) return NULL;
    const AstCallArg* ta = expr->as.call.args;
    if (!ta || ta->next || ta->name.len != 0 || !ta->value
        || (ta->value->kind != AST_EXPR_IDENT && !ta->value->is_written_out)) return NULL;
    return ta->value;
}
// Is `expr` the intrinsic call `equals(a: x, b: y)`? Returns the `a` argument
// node (its `->next` is `b`), or NULL.
const AstExpr* c_call_equals_args(const AstExpr* expr) {
    if (!expr || expr->kind != AST_EXPR_CALL || !expr->as.call.callee
        || expr->as.call.callee->kind != AST_EXPR_IDENT
        || !str_eq_cstr(expr->as.call.callee->as.ident, "equals")) return NULL;
    const AstCallArg* aa = expr->as.call.args;
    if (!aa || !aa->next || aa->next->next) return NULL;
    if (!str_eq_cstr(aa->name, "a") || !str_eq_cstr(aa->next->name, "b")) return NULL;
    if (!aa->value || !aa->next->value) return NULL;
    return aa->value;
}

const AstExpr* c_call_enum_members_type(const AstExpr* expr) { return c_call_enum_unary_type(expr, "enumMembers"); }
const AstExpr* c_call_enum_count_type(const AstExpr* expr) { return c_call_enum_unary_type(expr, "enumCount"); }

// The enum name an enumMembers / enumCount call asks about, E substituted
// through the generic context (empty when the instantiation is not an enum).
Str c_call_enum_query_name(CFuncContext* ctx, const AstExpr* te) {
    Str empty = {0};
    if (!te) return empty;
    AstTypeRef* tr = c_enum_call_type_ref(ctx, te);
    AstTypeRef* sub = substitute_type_ref(ctx->compiler_ctx, NULL, NULL, tr);
    if (sub) tr = sub;
    Str name = get_base_type_name(tr);
    if (tr->is_opt || tr->generic_args || !find_enum_decl(ctx, ctx->module, name)) return empty;
    return name;
}

// The `List(String)` every enumMembers call yields.
const AstTypeRef* c_call_list_string_type(CFuncContext* ctx) {
    AstTypeRef* tr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
    memset(tr, 0, sizeof *tr);
    tr->parts = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(tr->parts, 0, sizeof *tr->parts);
    tr->parts->text.data = "List"; tr->parts->text.len = 4;
    AstTypeRef* arg = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
    memset(arg, 0, sizeof *arg);
    arg->parts = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(arg->parts, 0, sizeof *arg->parts);
    arg->parts->text.data = "String"; arg->parts->text.len = 6;
    tr->generic_args = arg;
    return tr;
}

// The C expression that formats the value `cexpr` of type `type` as a
// rae_String — the ONE rule for toString / interpolation of any value:
//   primitives, String, Char, Bool -> rae_ext_rae_str(X)      (the _Generic)
//   enum                           -> rae_enum_toString_<E>((int64_t)X)
//   user struct                    -> rae_to_str_<T>_(&X)     (generated)
//   List(T), Array(T, cap: N), StringMap(V), IntMap(V)
//                                  -> rae_to_str_<type>_(&X) (generated, recursive)
//   opt T (struct rep)             -> X.has ? <payload rule> : "none"
//   c_struct / Ptr / Buffer / other -> a "<Type>" placeholder, never a C error
// `nested` is true inside a literal (a struct field, a list element): there a
// String is quoted, so the whole prints as the source would spell it.
void rae_value_to_str_expr(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type, const char* cexpr, bool nested, FILE* out) {
    CFuncContext lctx = {0}; lctx.compiler_ctx = ctx; lctx.module = (AstModule*)module;
    Str base = get_base_type_name(type);
    if (nested && !type->is_opt && !type->generic_args && str_eq_cstr(base, "String")) {
        // A String inside a literal is spelled quoted, as the source spells it
        // (no escaping — the same rule the generated toJson uses).
        fprintf(out, "rae_ext_rae_str_concat(rae_ext_rae_str_concat((rae_String){(uint8_t*)\"\\\"\", 1}, (%s)), (rae_String){(uint8_t*)\"\\\"\", 1})", cexpr);
        return;
    }
    if (type && type->is_opt && !type->is_view && !type->is_mod && rae_opt_is_struct_rep(type)) {
        AstTypeRef payload = *type; payload.is_opt = false; payload.next = NULL;
        c_unwrap_array_payload(&payload);
        char inner[512]; snprintf(inner, sizeof inner, "(%s).value", cexpr);
        fprintf(out, "((%s).has ? ", cexpr);
        rae_value_to_str_expr(ctx, module, &payload, inner, nested, out);
        fprintf(out, " : (rae_String){(uint8_t*)\"none\", 4})");
        return;
    }
    if (type && type->is_opt) { fprintf(out, "rae_ext_rae_str((%s))", cexpr); return; }
    if (base.len > 0 && find_enum_decl(&lctx, module, base)) {
        fprintf(out, "rae_enum_toString_%.*s((int64_t)(%s))", (int)base.len, base.data, cexpr);
        return;
    }
    if (c_has_generic_value_helpers(ctx, type)) {
        const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)type);
        if (mangled) { fprintf(out, "rae_to_str_%s_(&(%s))", mangled, cexpr); return; }
    }
    const AstDecl* d = (base.len > 0) ? find_type_decl(&lctx, module, base) : NULL;
    bool is_user_struct = d && d->kind == AST_DECL_TYPE
        && !has_property(d->as.type_decl.properties, "c_struct")
        && !d->as.type_decl.generic_params && !type->generic_args;
    if (is_user_struct) {
        const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = base}});
        fprintf(out, "rae_to_str_%s_(&(%s))", mangled, cexpr);
        return;
    }
    bool is_c_struct = d && d->kind == AST_DECL_TYPE && has_property(d->as.type_decl.properties, "c_struct");
    if (type->resolved_type && type->resolved_type->kind == TYPE_BUFFER && !type->is_opt) {
        // (a Ptr's written name may be missing: an Array's element)
        bool pointer = base.len == 0 || str_eq_cstr(base, "Ptr");
        fprintf(out, pointer ? "(rae_String){(uint8_t*)\"<Ptr>\", 5}" : "(rae_String){(uint8_t*)\"<Buffer>\", 8}");
        return;
    }
    if (is_c_struct || type->generic_args || (d && d->kind == AST_DECL_TYPE && d->as.type_decl.generic_params)
        || str_eq_cstr(base, "Ptr") || str_eq_cstr(base, "Buffer") || str_eq_cstr(base, "Array")) {
        fprintf(out, "(rae_String){(uint8_t*)\"<%.*s>\", %d}", (int)base.len, base.data, (int)base.len + 2);
        return;
    }
    // Integers by their Rae type, not their C type: the _Generic sees only
    // C types, and UInt32 is uint32_t like Char (it printed as a code point)
    // while Int8 is int8_t like Bool where bool is not available (it printed
    // as true/false).
    if (!type->is_view && !type->is_mod) {
        if (str_eq_cstr(base, "UInt64")) {
            fprintf(out, "rae_text_uint64((uint64_t)(%s))", cexpr);
            return;
        }
        if (str_eq_cstr(base, "Int8") || str_eq_cstr(base, "Int16") || str_eq_cstr(base, "Int32")
            || str_eq_cstr(base, "UInt8") || str_eq_cstr(base, "UInt16") || str_eq_cstr(base, "UInt32")) {
            fprintf(out, "rae_text_int64((int64_t)(%s))", cexpr);
            return;
        }
    }
    fprintf(out, "rae_ext_rae_str((%s))", cexpr);
}

// The C expression that compares the values `aexpr` and `bexpr` of type `type`
// — the ONE rule for `equals(a:, b:)` of any value, the mirror of
// rae_value_to_str_expr:
//   primitives, Char, Bool, enum   -> (A) == (B)          (an enum by ordinal)
//   String                         -> rae_ext_rae_str_eq(A, B)
//   user struct                    -> rae_eq_<T>_(&A, &B)     (generated)
//   List(T), Array(T, cap: N), StringMap(V), IntMap(V)
//                                  -> rae_eq_<type>_(&A, &B) (generated, recursive)
//   opt T (struct rep)             -> presence, then the payload rule
//   Any                            -> rae_any_eq(A, B)
//   Ptr / Buffer                   -> pointer IDENTITY, not the pointee
//   c_struct / other               -> memcmp of the bytes
void rae_value_equals_expr(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type,
                           const char* aexpr, const char* bexpr, FILE* out) {
    CFuncContext lctx = {0}; lctx.compiler_ctx = ctx; lctx.module = (AstModule*)module;
    Str base = get_base_type_name(type);
    if (type && type->is_opt && !type->is_view && !type->is_mod && rae_opt_is_struct_rep(type)) {
        AstTypeRef payload = *type; payload.is_opt = false; payload.next = NULL;
        c_unwrap_array_payload(&payload);
        char ai[512], bi[512];
        snprintf(ai, sizeof ai, "(%s).value", aexpr);
        snprintf(bi, sizeof bi, "(%s).value", bexpr);
        fprintf(out, "(((%s).has == (%s).has) && (!(%s).has || ", aexpr, bexpr, aexpr);
        rae_value_equals_expr(ctx, module, &payload, ai, bi, out);
        fprintf(out, "))");
        return;
    }
    if (base.len > 0 && str_eq_cstr(base, "String") && !type->generic_args && !type->is_opt) {
        fprintf(out, "rae_ext_rae_str_eq((%s), (%s))", aexpr, bexpr);
        return;
    }
    if (str_eq_cstr(base, "Any")) {
        fprintf(out, "rae_any_eq((%s), (%s))", aexpr, bexpr);
        return;
    }
    if (base.len > 0 && find_enum_decl(&lctx, module, base)) {
        fprintf(out, "((%s) == (%s))", aexpr, bexpr);
        return;
    }
    if (c_has_generic_value_helpers(ctx, type)) {
        const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)type);
        if (mangled) { fprintf(out, "rae_eq_%s_(&(%s), &(%s))", mangled, aexpr, bexpr); return; }
    }
    const AstDecl* d = (base.len > 0) ? find_type_decl(&lctx, module, base) : NULL;
    bool is_user_struct = d && d->kind == AST_DECL_TYPE
        && !has_property(d->as.type_decl.properties, "c_struct")
        && !d->as.type_decl.generic_params && !type->generic_args;
    if (is_user_struct) {
        const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = base}});
        fprintf(out, "rae_eq_%s_(&(%s), &(%s))", mangled, aexpr, bexpr);
        return;
    }
    // A Ptr / Buffer is compared by IDENTITY: the same allocation, not the same
    // contents (the element count is not in the type, so there is nothing to
    // walk). docs/compile-time-reflection.md says so.
    if (str_eq_cstr(base, "Ptr") || str_eq_cstr(base, "Buffer")) {
        fprintf(out, "((%s) == (%s))", aexpr, bexpr);
        return;
    }
    bool is_c_struct = d && d->kind == AST_DECL_TYPE && has_property(d->as.type_decl.properties, "c_struct");
    if (is_c_struct || type->generic_args
        || (d && d->kind == AST_DECL_TYPE && d->as.type_decl.generic_params)) {
        // A foreign struct or a container this compiler has no per-type
        // comparison for: the bytes.
        fprintf(out, "(memcmp(&(%s), &(%s), sizeof(%s)) == 0)", aexpr, bexpr, aexpr);
        return;
    }
    fprintf(out, "((%s) == (%s))", aexpr, bexpr);
}

// True when `tr` (or any of its type arguments) is one of `params`.
static bool type_ref_mentions_params(const AstTypeRef* tr, const AstIdentifierPart* params) {
  if (!tr || !params) return false;
  Str base = get_base_type_name(tr);
  for (const AstIdentifierPart* gp = params; gp; gp = gp->next)
    if (str_eq(gp->text, base)) return true;
  for (const AstTypeRef* arg = tr->generic_args; arg; arg = arg->next)
    if (type_ref_mentions_params(arg, params)) return true;
  return false;
}

static const AstTypeRef* infer_expr_type_ref_once(CFuncContext* ctx, const AstExpr* expr);
static const AstTypeRef* infer_expr_type_ref_checked(CFuncContext* ctx, const AstExpr* expr);

/* The type of a call asks for its arguments' types, more than once each: a
 * chain of calls in calls (`f(value: f(value: ...))`) took twice as long per
 * level. So within one question the type of each call is worked out once. (Not
 * longer: what a name means changes as the body is walked.) */
#define INFER_CALLS_MAX 128
static _Thread_local struct { const AstExpr* expr; const AstTypeRef* type; } s_infer_calls[INFER_CALLS_MAX];
static _Thread_local int s_infer_call_count = 0;
static _Thread_local int s_infer_depth = 0;

/* The type sema gave `expr`, for the kinds the backend works out nothing for itself (a unary
 * expression, `view x` / `mod x` (an argument is written as the place x, c_without_reference_mark),
 * a box, an `own`, a Float64 binary, a name or field read before its local is declared): a
 * reference is its base with its `view` / `mod` mark. NULL for none. An index of a Buffer too: an
 * assignment into its slot asks c_is_buffer_slot and writes raw. */
static const AstTypeRef* c_sema_type_of(CFuncContext* ctx, const AstExpr* expr) {
  switch (expr->kind) {
    case AST_EXPR_UNARY: break;
    case AST_EXPR_INDEX: break;
    case AST_EXPR_BOX:
    case AST_EXPR_OWN:
    case AST_EXPR_BINARY: break;
    /* a name or a field the backend asked about before its local was declared (a scan of a whole
     * body at its start) */
    case AST_EXPR_IDENT:
    case AST_EXPR_MEMBER: break;
    default: return NULL;
  }
  const TypeInfo* type = expr->resolved_type;
  bool view = false, mod = false;
  if (type && type->kind == TYPE_REF) { mod = type->as.ref.is_mod; view = !mod; type = type->as.ref.base; }
  if (!type || type->kind == TYPE_UNKNOWN || type->kind == TYPE_GENERIC_PARAM || type->kind == TYPE_VOID) return NULL;
  AstTypeRef* result = sema_type_ref_of(ctx->compiler_ctx, (TypeInfo*)type);
  if (!result) return NULL;
  result->is_view = result->is_view || view;
  result->is_mod = result->is_mod || mod;
  return result;
}

/* RAE_CHECK_TYPES=1: each answer of infer_expr_type_ref compared with the type sema gave the
 * expression (docs/generic-instances-design.md step 9); one neither side typed is an internal error
 * (c_check_types_finish). RAE_CHECK_TYPES_REPORT=1 prints the counts per expression kind at exit, and
 * RAE_CHECK_TYPES_SAMPLES=<file> appends each disagreement with its place.
 * tools/check-types.sh sums the counts over every case and 106/121/136. */
enum { CHECK_AGREE, CHECK_DIFFER, CHECK_ONLY_BACKEND, CHECK_ONLY_SEMA, CHECK_UNTYPED, CHECK_KINDS = 64 };
static long s_check_counts[CHECK_KINDS][5];
/* the first untyped expressions, for the internal error at the end of the build */
enum { CHECK_UNTYPED_KEPT = 8 };
static struct { int kind; Str name; Str function; size_t line; } s_check_untyped[CHECK_UNTYPED_KEPT];
static int s_check_untyped_count;
static FILE* s_check_samples;
static int s_check_state;  /* 0 not read yet, 1 on, 2 off */

static void check_types_report(void) {
  /* a program the compiler refused: what was still asked about it is not counted as untyped */
  bool refused = diag_error_count() > 0;
  for (int k = 0; k < CHECK_KINDS; k++) {
    if (refused) s_check_counts[k][CHECK_UNTYPED] = 0;
    long* c = s_check_counts[k];
    if (c[0] | c[1] | c[2] | c[3] | c[4])
      fprintf(stderr, "@@RAE_CHECK_TYPES kind=%d agree=%ld differ=%ld onlyBackend=%ld onlySema=%ld untyped=%ld\n", k,
              c[CHECK_AGREE], c[CHECK_DIFFER], c[CHECK_ONLY_BACKEND], c[CHECK_ONLY_SEMA], c[CHECK_UNTYPED]);
  }
  if (s_check_samples) fclose(s_check_samples);
}


/* Under RAE_CHECK_TYPES=1 an expression the backend asked about that neither sema nor the backend
 * typed is an internal error (docs/generic-instances-design.md step 9): false then. A program the
 * compiler already refused is not judged. */
static bool c_check_types_finish(void) {
  if (s_check_state != 1 || s_check_untyped_count == 0 || diag_error_count() > 0) return true;
  for (int i = 0; i < s_check_untyped_count; i++) {
    char message[400];
    snprintf(message, sizeof message, "internal: an expression (kind %d%s%.*s) in '%.*s' has no type from sema or the backend",
             s_check_untyped[i].kind, s_check_untyped[i].name.len ? ", " : "", (int)s_check_untyped[i].name.len,
             s_check_untyped[i].name.data, (int)s_check_untyped[i].function.len, s_check_untyped[i].function.data);
    diag_error("?", (int)s_check_untyped[i].line, 0, message);
  }
  return false;
}

static void check_type_name(CFuncContext* ctx, const AstTypeRef* type, char* out, size_t size) {
  snprintf(out, size, "%s%s%s%s", type->is_opt ? "opt " : "", type->is_view ? "view " : "", type->is_mod ? "mod " : "",
           rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, (AstTypeRef*)type));
}

static void check_type_answer(CFuncContext* ctx, const AstExpr* expr, const AstTypeRef* backend) {
  if (s_check_state == 0) {
    const char* value = getenv("RAE_CHECK_TYPES");
    s_check_state = value && strcmp(value, "1") == 0 ? 1 : 2;
    if (s_check_state == 1) {
      const char* report = getenv("RAE_CHECK_TYPES_REPORT");
      if (report && strcmp(report, "1") == 0) atexit(check_types_report);
      const char* samples = getenv("RAE_CHECK_TYPES_SAMPLES");
      if (samples) s_check_samples = fopen(samples, "a");
    }
  }
  if (s_check_state != 1) return;
  int kind = expr->kind < CHECK_KINDS ? (int)expr->kind : CHECK_KINDS - 1;
  const TypeInfo* type = expr->resolved_type;
  bool view = false, mod = false;
  if (type && type->kind == TYPE_REF) { mod = type->as.ref.is_mod; view = !mod; type = type->as.ref.base; }
  AstTypeRef* sema = type && type->kind != TYPE_UNKNOWN && type->kind != TYPE_GENERIC_PARAM && type->kind != TYPE_VOID
      ? sema_type_ref_of(ctx->compiler_ctx, (TypeInfo*)type) : NULL;
  const char* file = ctx->module && ctx->module->file_path ? ctx->module->file_path : "?";
  char backend_name[300] = "", sema_name[300] = "";
  if (backend) check_type_name(ctx, backend, backend_name, sizeof backend_name);
  if (sema) {
    sema->is_view = sema->is_view || view;
    sema->is_mod = sema->is_mod || mod;
    check_type_name(ctx, sema, sema_name, sizeof sema_name);
  }
  /* a module or a type named as a qualifier or a type argument (`Time.now()`, `create(String, ...)`)
   * is no value: no type to have */
  /* (sema reports an unknown name in a value position, so one it left untyped that is no local and
   * no module-level value is such a name) */
  if (expr->kind == AST_EXPR_IDENT && !expr->resolved_type && !backend && !get_local_type_ref(ctx, expr->as.ident)
      && ctx->compiler_ctx && !decl_index_find_global(ctx->compiler_ctx, expr->as.ident))
    return;
  /* and a type written out in an instance (`List(EntityId)` as a type argument) */
  if (expr->kind == AST_EXPR_CALL && expr->is_written_out && !expr->resolved_type && !backend) return;
  /* (a value of a type is made by a literal, never by a call, so a call whose callee names a type,
   * `sizeof(StringMapEntry(V))`'s, is a type too) */
  if (expr->kind == AST_EXPR_CALL && !expr->resolved_type && !backend && expr->as.call.callee
      && expr->as.call.callee->kind == AST_EXPR_IDENT && find_type_decl(ctx, ctx->module, expr->as.call.callee->as.ident))
    return;
  /* a call of a function with several results, taken apart where it is called, has no one type */
  if ((expr->kind == AST_EXPR_CALL || expr->kind == AST_EXPR_METHOD_CALL) && !expr->resolved_type && !backend
      && ctx->compiler_ctx) {
    Str called = expr->kind == AST_EXPR_METHOD_CALL ? expr->as.method_call.method_name
        : expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT ? expr->as.call.callee->as.ident : (Str){ "", 0 };
    size_t named_count = 0;
    const size_t* named = called.len ? decl_index_functions(ctx->compiler_ctx, called, &named_count) : NULL;
    for (size_t k = 0; k < named_count; k++) {
      const AstFuncDecl* fd = &ctx->compiler_ctx->all_decls[named[k]]->as.func_decl;
      if (fd->returns && fd->returns->next) return;
    }
  }
  /* a call that answers nothing: sema's TYPE_VOID, the backend's none or `Void` */
  bool both_void = type && type->kind == TYPE_VOID && (!backend || strcmp(backend_name, "void") == 0);
  /* no type from either side and none from sema at all: not a call that answers nothing (that is
   * TYPE_VOID), an expression nobody typed */
  int verdict = both_void ? CHECK_AGREE
      : !sema && !backend && !expr->resolved_type ? CHECK_UNTYPED
      : !sema && !backend ? CHECK_AGREE
      : !sema ? CHECK_ONLY_BACKEND
      : !backend ? CHECK_ONLY_SEMA
      : strcmp(backend_name, sema_name) == 0 ? CHECK_AGREE : CHECK_DIFFER;
  /* A reference to an optional (`value: view T` with T an `opt Int`) is read through: its C is
   * `(*value)`, and the backend answers the optional it reads, `opt Int` */
  if (verdict == CHECK_DIFFER && (view || mod) && type && type->kind == TYPE_OPT && backend->is_opt
      && !backend->is_view && !backend->is_mod) {
    AstTypeRef* read = sema_type_ref_of(ctx->compiler_ctx, (TypeInfo*)type);
    char read_name[300];
    check_type_name(ctx, read, read_name, sizeof read_name);
    if (strcmp(backend_name, read_name) == 0) verdict = CHECK_AGREE;
  }
  s_check_counts[kind][verdict]++;
  if (verdict == CHECK_UNTYPED && s_check_untyped_count < CHECK_UNTYPED_KEPT) {
    Str name = expr->kind == AST_EXPR_IDENT ? expr->as.ident
        : expr->kind == AST_EXPR_MEMBER ? expr->as.member.member
        : expr->kind == AST_EXPR_METHOD_CALL ? expr->as.method_call.method_name
        : expr->kind == AST_EXPR_CALL && expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
            ? expr->as.call.callee->as.ident : (Str){ "", 0 };
    s_check_untyped[s_check_untyped_count].kind = kind;
    s_check_untyped[s_check_untyped_count].name = name;
    s_check_untyped[s_check_untyped_count].function = ctx->func_decl ? ctx->func_decl->name : (Str){ "", 0 };
    s_check_untyped[s_check_untyped_count].line = expr->line;
    s_check_untyped_count++;
  }
  if (verdict != CHECK_AGREE && s_check_samples) {
    Str name = expr->kind == AST_EXPR_IDENT ? expr->as.ident
        : expr->kind == AST_EXPR_MEMBER ? expr->as.member.member
        : expr->kind == AST_EXPR_METHOD_CALL ? expr->as.method_call.method_name
        : expr->kind == AST_EXPR_CALL && expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
            ? expr->as.call.callee->as.ident : (Str){ "", 0 };
    fprintf(s_check_samples, "kind=%d verdict=%d backend=%s sema=%s name=%.*s function=%.*s at %s:%zu\n", kind,
            verdict, backend_name, sema_name, (int)name.len, name.data,
            ctx->func_decl ? (int)ctx->func_decl->name.len : 0, ctx->func_decl ? ctx->func_decl->name.data : "",
            file, (size_t)expr->line);
  }
}

/* sema's type of an expression in the backend's form: a reference (`view T` / `mod T`) is T with
 * its mark; a reference to an optional (`value: view T` with T an `opt Int`) is read through, as
 * the optional it holds (`opt Int`, its C `(*value)`); an optional reference (`opt view T`) is T
 * with both marks. NULL for none. */
static const AstTypeRef* c_type_ref_of_sema(CFuncContext* ctx, const TypeInfo* type) {
  bool view = false, mod = false, opt = false;
  if (type && type->kind == TYPE_REF) {
    mod = type->as.ref.is_mod; view = !mod; type = type->as.ref.base;
    if (type && type->kind == TYPE_OPT) { view = mod = false; }
  } else if (type && type->kind == TYPE_OPT && type->as.opt.base && type->as.opt.base->kind == TYPE_REF) {
    mod = type->as.opt.base->as.ref.is_mod; view = !mod; opt = true; type = type->as.opt.base->as.ref.base;
  }
  if (!type || type->kind == TYPE_UNKNOWN || type->kind == TYPE_GENERIC_PARAM || type->kind == TYPE_VOID) return NULL;
  AstTypeRef* result = sema_type_ref_of(ctx->compiler_ctx, (TypeInfo*)type);
  if (!result) return NULL;
  result->is_view = result->is_view || view;
  result->is_mod = result->is_mod || mod;
  result->is_opt = result->is_opt || opt;
  return result;
}

/* The type of `expr` is sema's (docs/generic-instances-design.md step 9), but for a binding the backend
 * made itself. NULL then, and the backend works it out (infer_expr_type_ref_checked). */
static const AstTypeRef* c_type_from_sema(CFuncContext* ctx, const AstExpr* expr) {
  /* a call that answers nothing: a type that says so (its resolved type, void), as the
   * statement and argument paths ask whether a call has a value */
  if (expr->kind == AST_EXPR_CALL && expr->resolved_type && expr->resolved_type->kind == TYPE_VOID) {
    AstTypeRef* nothing = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
    memset(nothing, 0, sizeof(*nothing));
    nothing->resolved_type = (TypeInfo*)expr->resolved_type;
    return nothing;
  }
  /* a binding the backend makes itself keeps the type it gave it */
  if (expr->kind == AST_EXPR_IDENT) {
    const AstTypeRef* local = get_local_type_ref(ctx, expr->as.ident);
    for (int i = 0; local && i < ctx->backend_binding_type_count; i++)
      if (ctx->backend_binding_types[i] == local) return NULL;
  }
  return c_type_ref_of_sema(ctx, expr->resolved_type);
}

const AstTypeRef* infer_expr_type_ref(CFuncContext* ctx, const AstExpr* expr) {
    if (!expr) return NULL;
    const AstTypeRef* type = c_type_from_sema(ctx, expr);
    if (!type) type = infer_expr_type_ref_checked(ctx, expr);
    if (!type) type = c_sema_type_of(ctx, expr);
    check_type_answer(ctx, expr, type);
    return type;
}

static const AstTypeRef* infer_expr_type_ref_checked(CFuncContext* ctx, const AstExpr* expr) {
    if (!expr) return NULL;
    if (expr->kind != AST_EXPR_CALL && expr->kind != AST_EXPR_METHOD_CALL) return infer_expr_type_ref_once(ctx, expr);
    if (s_infer_depth == 0) s_infer_call_count = 0;
    for (int i = 0; i < s_infer_call_count; i++)
        if (s_infer_calls[i].expr == expr) return s_infer_calls[i].type;
    s_infer_depth++;
    const AstTypeRef* type = infer_expr_type_ref_once(ctx, expr);
    s_infer_depth--;
    if (s_infer_call_count < INFER_CALLS_MAX) {
        s_infer_calls[s_infer_call_count].expr = expr;
        s_infer_calls[s_infer_call_count++].type = type;
    }
    return type;
}

static const AstTypeRef* infer_expr_type_ref_once(CFuncContext* ctx, const AstExpr* expr) {
    if (!expr) return NULL;
    // Cache primitive literal type-refs in static storage so callers can hold a
    // pointer past the function return.
    static AstIdentifierPart kInt_part = { .text = { .data = "Int", .len = 3 } };
    static AstTypeRef kInt_tr = { .parts = &kInt_part };
    static AstIdentifierPart kFloat_part = { .text = { .data = "Float", .len = 5 } };
    static AstTypeRef kFloat_tr = { .parts = &kFloat_part };
    static AstIdentifierPart kBool_part = { .text = { .data = "Bool", .len = 4 } };
    static AstTypeRef kBool_tr = { .parts = &kBool_part };
    static AstIdentifierPart kString_part = { .text = { .data = "String", .len = 6 } };
    static AstTypeRef kString_tr = { .parts = &kString_part };
    static AstIdentifierPart kChar_part = { .text = { .data = "Char", .len = 4 } };
    static AstTypeRef kChar_tr = { .parts = &kChar_part };
    switch (expr->kind) {
        /* A cast's type IS its target — this is what stops the backend
         * re-inferring the operand's (pre-conversion) type. */
        case AST_EXPR_CAST: return expr->as.cast.target;
        /* A typed list literal (`List(Point) { ... }`, the spelling a `ret`
         * needs) is its written type. */
        case AST_EXPR_COLLECTION_LITERAL:
            if (expr->as.collection.type) return expr->as.collection.type;
            break;
        /* A typed struct literal (`Point { x: 3, y: 4 }`) is its written
         * type, so `log(Point { ... })` takes the typed path, not `rae_any` */
        case AST_EXPR_OBJECT:
            if (expr->as.object_literal.type) return expr->as.object_literal.type;
            break;
        /* Indexing an Array(T, cap: N) yields T. Sema already recorded it;
         * surfacing it here is what lets the ordinary assignment path see a
         * String target and wrap the RHS in rae_string_pool_take, exactly as
         * it does for a struct field. Without it, an interpolation assigned
         * into an Array element stays pool-owned and is freed twice. */
        case AST_EXPR_INDEX: {
            const TypeInfo* tt = expr->as.index.target ? expr->as.index.target->resolved_type : NULL;
            if (tt && tt->kind == TYPE_REF) tt = tt->as.ref.base;
            if (tt && tt->kind == TYPE_ARRAY && expr->resolved_type
                && expr->resolved_type->kind != TYPE_GENERIC_PARAM) {
                if (expr->resolved_type->kind == TYPE_STRING) return &kString_tr;
                AstTypeRef* tr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                memset(tr, 0, sizeof(*tr));
                tr->resolved_type = expr->resolved_type;
                return tr;
            }
            /* Inside a generic template body (the core/Array wrappers) sema
             * recorded nothing on the template's own nodes: read the element
             * type off the written `Array(T, cap: N)` of the target,
             * substituted through the current specialization. */
            {
                const AstTypeRef* atr = infer_expr_type_ref(ctx, expr->as.index.target);
                if (atr && str_eq_cstr(get_base_type_name(atr), "Array")) {
                    for (const AstTypeRef* a = atr->generic_args; a; a = a->next) {
                        if (a->is_value_arg) continue;
                        AstTypeRef* tr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                        *tr = *a; tr->next = NULL;
                        tr->is_view = false; tr->is_mod = false;
                        return tr;
                    }
                }
            }
            break;
        }
        /* `spawn f()` is a Task of what f returns; without a type it was never
         * wrapped into the `opt Task(T)` it initialized */
        case AST_EXPR_UNARY: {
            if (expr->as.unary.op != AST_UNARY_SPAWN || !ctx->compiler_ctx) break;
            static AstIdentifierPart kTask_part = { .text = { .data = "Task", .len = 4 } };
            const AstTypeRef* result = infer_expr_type_ref(ctx, expr->as.unary.operand);
            if (!result) {
                return expr->resolved_type ? sema_type_ref_of(ctx->compiler_ctx, expr->resolved_type) : NULL;
            }
            AstTypeRef* args = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
            *args = *result; args->next = NULL;
            AstTypeRef* task = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
            memset(task, 0, sizeof(*task));
            task->parts = &kTask_part;
            task->generic_args = args;
            return task;
        }
        case AST_EXPR_INTEGER: return &kInt_tr;
        case AST_EXPR_FLOAT: return &kFloat_tr;
        case AST_EXPR_BOOL: return &kBool_tr;
        case AST_EXPR_STRING: return &kString_tr;
        case AST_EXPR_CHAR: return &kChar_tr;
        /* A binary op's result type is its (sema-)resolved type — String for
         * `+` concat, Int/Float for arithmetic, Bool for comparisons. Surfacing
         * it is what lets an owned-String destination wrap the concat result in
         * rae_string_pool_take, exactly as the `.concat()` method-call path
         * does. Without it a `String + String` passed to an `own String`
         * parameter (e.g. `list.add(a + b)`) stayed pool-registered and was
         * freed by the statement's pool flush AND by the container drop — a
         * double-free / malloc abort. */
        case AST_EXPR_BINARY: {
            const TypeInfo* rt = expr->resolved_type;
            if (rt && rt->kind == TYPE_REF) rt = rt->as.ref.base;
            if (!rt) break;
            if (rt->kind == TYPE_STRING) return &kString_tr;
            /* an integer of another width (`UInt64` flags `a bitor b`) keeps it, as sema has it */
            if (rt->kind == TYPE_INT && !rt->as.integer.enum_decl
                && (rt->as.integer.bits != 64 || rt->as.integer.is_unsigned))
                return sema_type_ref_of(ctx->compiler_ctx, (TypeInfo*)rt);
            if (rt->kind == TYPE_INT) return &kInt_tr;
            if (rt->kind == TYPE_FLOAT) return &kFloat_tr;
            if (rt->kind == TYPE_BOOL) return &kBool_tr;
            break;
        }
        /* Interpolation ALWAYS produces a freshly-allocated String, so its
         * type is never in doubt. Leaving this unhandled (returning NULL)
         * silently disabled every ownership decision that asks "is this
         * argument a String?" — most visibly the pool_take wrap in
         * c_call.c, whose own guard lists AST_EXPR_INTERP but could never
         * fire, so `list.add(value: "{x}")` stored a pooled pointer that
         * the statement flush then freed (#343: garbage element + a
         * double-free abort at drop). */
        case AST_EXPR_INTERP: return &kString_tr;
        /* The value of its arms, owned (emit_match_expr): the first arm with a
         * type gives it, and an arm that is `none` or an optional makes it one */
        case AST_EXPR_MATCH: {
            const AstTypeRef* first = NULL;
            bool optional = false;
            for (const AstMatchArm* arm = expr->as.match_expr.arms; arm; arm = arm->next) {
                if (!arm->value) continue;
                if (arm->value->kind == AST_EXPR_NONE) { optional = true; continue; }
                const AstTypeRef* type = infer_expr_type_ref(ctx, arm->value);
                if (type && type->is_opt) optional = true;
                if (!first) first = type;
            }
            if (!first) return NULL;
            AstTypeRef* owned = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
            *owned = *first;
            owned->is_view = owned->is_mod = owned->is_own = owned->is_copy = false;
            owned->is_opt = optional;
            owned->next = NULL;
            if (owned->parts) owned->resolved_type = NULL;  /* it may say "reference" */
            return owned;
        }
        case AST_EXPR_IDENT: {
            const AstTypeRef* lt = get_local_type_ref(ctx, expr->as.ident);
            /* a reference to an optional reads as the optional (the name emits `(*name)`) */
            if (lt && lt->is_optional_box && c_type_parameter_is_optional(lt)) {
                AstTypeRef* value = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                *value = *lt;
                value->is_view = false; value->is_mod = false; value->is_optional_box = false;
                value->resolved_type = NULL;
                return value;
            }
            if (lt) return lt;
            // Module-level global (`var`/`let` at module scope, AST_DECL_GLOBAL_LET):
            // resolve its declared type so method calls / member access on a
            // global receiver (e.g. `g_list.get(i)`, `g_list.length`) dispatch
            // with the right receiver type instead of a bare, type-less mangling.
            if (ctx->compiler_ctx) {
                /* the one sema linked; a name sema typed without a link is a local not declared
                 * here yet (a scan of the body before it), not a global of the same name */
                if (expr->decl_link && expr->decl_link->kind == AST_DECL_GLOBAL_LET)
                    return expr->decl_link->as.let_decl.type;
                if (expr->resolved_type && !expr->decl_link) return NULL;
                const AstDecl* global = decl_index_find_global(ctx->compiler_ctx, expr->as.ident);
                if (global) return global->as.let_decl.type;
            }
            return NULL;
        }
        case AST_EXPR_MEMBER: {
            // A direct enum member access (`Kind.large`): the object is an
            // enum NAME, not a value, so the struct-field path below cannot
            // type it. Its type is the enum itself — return a type-ref naming
            // it, so a generic call `describe(value: Kind.large)` binds T=Kind
            // exactly as `let k: Kind = Kind.large; describe(value: k)` does.
            // A local is a value, never an enum name, so it skips the
            // whole-program enum scan (most member accesses are `local.field`;
            // scanning for each one cost ~13% of emit time).
            if (expr->as.member.object->kind == AST_EXPR_IDENT
                && !get_local_type_ref(ctx, expr->as.member.object->as.ident)
                && find_enum_decl(ctx, ctx->module, expr->as.member.object->as.ident)) {
                AstTypeRef* etr = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                memset(etr, 0, sizeof *etr);
                etr->parts = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstIdentifierPart));
                memset(etr->parts, 0, sizeof *etr->parts);
                etr->parts->text = expr->as.member.object->as.ident;
                return etr;
            }
            const AstTypeRef* obj_tr = infer_expr_type_ref(ctx, expr->as.member.object);
            // #961: inside a generic instantiation the object may be typed by a
            // type PARAMETER (`var comp: T`); resolve it to the concrete struct
            // so the field's type — and the String-field assignment ownership
            // rules that depend on it — are known.
            Str obj_name = get_base_type_name(obj_tr);
            if (obj_name.len == 0) obj_name = infer_expr_type(ctx, expr->as.member.object);
            const AstDecl* d = find_type_decl(ctx, ctx->module, obj_name);
            if (d && d->kind == AST_DECL_TYPE) {
                for (const AstTypeField* f = d->as.type_decl.fields; f; f = f->next) {
                    if (str_eq(f->name, expr->as.member.member)) return substitute_type_ref(ctx->compiler_ctx, d->as.type_decl.generic_params, (obj_tr && obj_tr->generic_args) ? obj_tr->generic_args : NULL, f->type);
                }
            }
            break;
        }
        case AST_EXPR_CALL: {
            // #960: `enumFromName(E, name: s)` is `opt E`, E substituted through
            // the enclosing generic context (E may be a type parameter).
            if (c_call_enum_from_name_type(expr)) {
                const AstTypeRef* et = c_call_enum_from_name_opt_type(ctx, expr);
                if (et) return et;
            }
            if (c_call_enum_name_type(expr)) return c_call_enum_name_opt_string_type(ctx);
            if (c_call_enum_members_type(expr)) return c_call_list_string_type(ctx);
            if (c_call_enum_count_type(expr)) return &kInt_tr;
            if (expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC) {
                const AstTypeRef* crt = expr->decl_link->as.func_decl.returns
                    ? expr->decl_link->as.func_decl.returns->type : NULL;
                if (crt) return crt;
            }
            // A generic call with its type argument spelled at the call site
            // (`keepGeneric(V: Holder, value: ...)`) has no decl_link and no
            // sema type here. Its result is the callee's return type with that
            // argument substituted — `Box(V)` -> `Box(Holder)` — so a field
            // read straight off the call (`keepGeneric(...).value.items`) gets
            // the concrete field type instead of the abstract `V`.
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT) {
                const AstTypeRef* type_args = expr->as.call.generic_args;
                if (type_args) {
                    Str fname = expr->as.call.callee->as.ident;
                    for (size_t i = 0; i < ctx->compiler_ctx->all_decl_count; i++) {
                        const AstDecl* d = ctx->compiler_ctx->all_decls[i];
                        if (d->kind != AST_DECL_FUNC) continue;
                        const AstFuncDecl* cfd = &d->as.func_decl;
                        if (!str_eq(cfd->name, fname) || !cfd->generic_params
                            || !cfd->returns || !cfd->returns->type) continue;
                        // A return that names no type parameter (`ret Answer`) is
                        // already concrete: a field read off the call
                        // (`make(Box, item: b).inner.kind`) needs it as it is.
                        if (!type_ref_mentions_params(cfd->returns->type, cfd->generic_params))
                            return cfd->returns->type;
                        const AstTypeRef* concrete = substitute_type_ref(ctx->compiler_ctx,
                            cfd->generic_params, type_args, cfd->returns->type);
                        if (concrete) return concrete;
                    }
                }
            }
            // Still nothing (a generic free function called inside another
            // template, e.g. `get(this, k) is not none` in `has`): recover the
            // callee by name + first-argument base type, exactly as the
            // METHOD_CALL fallback does, and hand back its (possibly `opt`)
            // return type so none-checks/`if let` see the optional (#651).
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT) {
                Str fname = expr->as.call.callee->as.ident;
                const AstTypeRef* a0 = expr->as.call.args
                    ? infer_expr_type_ref(ctx, expr->as.call.args->value) : NULL;
                Str a0base = get_base_type_name(a0);
                const AstFuncDecl* best = NULL;
                size_t named_count = 0;
                const size_t* named = decl_index_functions(ctx->compiler_ctx, fname, &named_count);
                const AstFuncDecl* misnamed = NULL;
                for (size_t k = 0; k < named_count; k++) {
                    const AstFuncDecl* cfd = &ctx->compiler_ctx->all_decls[named[k]]->as.func_decl;
                    if (!cfd->returns) continue;
                    // Require the first value parameter's base type to match the
                    // first argument's — a bare name match would pick the wrong
                    // overload (e.g. a String-returning `get` for an Int call),
                    // mis-typing the result and corrupting downstream ownership
                    // decisions (string-pool-take on an Int, #651).
                    if (a0base.len > 0 && cfd->params
                        && str_eq(get_base_type_name(cfd->params->type), a0base)) {
                        // one whose argument names are the call's, when there is
                        if (!c_call_names_fit(expr, cfd)) {
                            if (!misnamed) misnamed = cfd;
                            continue;
                        }
                        best = cfd; break;
                    }
                }
                if (!best) best = misnamed;
                if (best && best->returns) {
                    const AstTypeRef* rt2 = best->returns->type;
                    // If the return is a generic type param (or `opt <param>`),
                    // substitute it from the arguments so the result is the
                    // CONCRETE `opt Int` / `opt String`, not the unresolvable
                    // template `opt T` (which mangles to `rae_opt_rae_T`).
                    Str rname = get_base_type_name(rt2);
                    const AstIdentifierPart* gps = best->generic_params;
                    if (!gps && best->generic_template
                        && best->generic_template->kind == AST_DECL_FUNC)
                        gps = best->generic_template->as.func_decl.generic_params;
                    bool is_tp = false;
                    for (const AstIdentifierPart* gp = gps; gp; gp = gp->next)
                        if (str_eq(gp->text, rname)) { is_tp = true; break; }
                    if (is_tp) {
                        const AstParam* p = best->params;
                        const AstCallArg* a = expr->as.call.args;
                        const AstTypeRef* concrete = NULL;
                        for (; p && a; p = p->next, a = a->next) {
                            if (!p->type) continue;
                            if (str_eq(get_base_type_name(p->type), rname)) {
                                concrete = infer_expr_type_ref(ctx, a->value); break;
                            }
                            size_t slot = 0; bool found = false;
                            for (const AstTypeRef* pa = p->type->generic_args; pa; pa = pa->next, slot++)
                                if (str_eq(get_base_type_name(pa), rname)) { found = true; break; }
                            if (found) {
                                const AstTypeRef* at = infer_expr_type_ref(ctx, a->value);
                                const AstTypeRef* ga = at ? at->generic_args : NULL;
                                for (size_t k = 0; k < slot && ga; k++) ga = ga->next;
                                if (ga) { concrete = ga; break; }
                            }
                        }
                        if (concrete) {
                            if (rt2->is_opt || rt2->is_view || rt2->is_mod) {
                                AstTypeRef* w = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                                *w = *concrete; w->next = NULL;
                                w->is_opt = rt2->is_opt;
                                w->is_view = rt2->is_view;
                                w->is_mod = rt2->is_mod;
                                if (w->is_opt && w->resolved_type && w->resolved_type->kind != TYPE_OPT)
                                    w->resolved_type = type_get_opt(ctx->compiler_ctx->type_registry, w->resolved_type);
                                return w;
                            }
                            return concrete;
                        }
                    }
                    return rt2;
                }
            }
            break;
        }
        case AST_EXPR_METHOD_CALL: {
            /* value.toBinary() is a List(UInt8); T.fromBinary(bytes:) an opt T
             * (c_binary.c). */
            {
                bool is_from = false;
                const AstTypeRef* binary_type = c_binary_call_type(ctx, expr, &is_from);
                if (binary_type) {
                    return is_from ? binary_opt_type(ctx->compiler_ctx, binary_type)
                                   : binary_bytes_type(ctx->compiler_ctx);
                }
            }
            /* Task(T).tryGet() is a builtin whose type sema already gave as
             * `opt T`. Surfacing it here is what lets `ret task.tryGet()`
             * pass the optional through instead of wrapping it in a second
             * one (an `opt rae_opt_T` the C rejected). */
            /* ... and Task(T).get() is T (sema's type), so `log(task.get())`
             * takes the typed log paths instead of boxing an aggregate to Any */
            if (str_eq_cstr(expr->as.method_call.method_name, "get") && expr->resolved_type
                && expr->resolved_type->kind != TYPE_VOID) {
                const TypeInfo* receiver = expr->as.method_call.object ? expr->as.method_call.object->resolved_type : NULL;
                while (receiver && receiver->kind == TYPE_REF) receiver = receiver->as.ref.base;
                if (receiver && receiver->kind == TYPE_TASK) {
                    /* the written form (`List(Int)` with its arguments), as
                     * the typed paths compare the spelling */
                    if ((expr->resolved_type->kind == TYPE_STRUCT || expr->resolved_type->kind == TYPE_GENERIC_INST)
                        && expr->resolved_type->as.structure.decl)
                        return sema_type_ref_of(ctx->compiler_ctx, expr->resolved_type);
                }
            }
            const AstDecl* mdecl = (expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC)
                                 ? expr->decl_link : NULL;
            /* Sema leaves a GENERIC method call unresolved (no decl_link, no
             * type) because its receiver-type matching compares a mangled
             * instantiation name against the written template name. Recover the
             * callee here by name + receiver base type, exactly the way the
             * lowering below picks it. Without this the receiver of a CHAINED
             * call types as nothing and the next method binds a same-named
             * overload for a different type. */
            const AstTypeRef* rtr = NULL;
            if (!mdecl) {
                rtr = infer_expr_type_ref(ctx, expr->as.method_call.object);
                Str rbase = get_base_type_name(rtr);
                if (rbase.len > 0) {
                    for (size_t i = 0; i < ctx->compiler_ctx->all_decl_count; i++) {
                        const AstDecl* d = ctx->compiler_ctx->all_decls[i];
                        if (d->kind != AST_DECL_FUNC) continue;
                        const AstFuncDecl* cfd = &d->as.func_decl;
                        if (!str_eq(cfd->name, expr->as.method_call.method_name)) continue;
                        if (cfd->specialization_args) continue;
                        if (!cfd->params || !str_eq_cstr(cfd->params->name, "this")) continue;
                        if (!str_eq(get_base_type_name(cfd->params->type), rbase)) continue;
                        mdecl = d; break;
                    }
                }
            }
            /* A MODULE-qualified call (`Json.jsonString(this: v, fallback: "")`)
             * inside a generic template also carries no decl_link, and its
             * receiver is a module name with no type at all. Recover the callee
             * the way the lowering in c_expr.c does — by name — narrowed to the
             * candidate whose parameter list matches the written arguments
             * (count and names), so the String-returning result is typed and
             * the caller can pool-take it before moving it into an `own`
             * parameter (#1007). */
            if (!mdecl && !rtr && expr->as.method_call.object->kind == AST_EXPR_IDENT
                && !is_pointer_type(ctx, expr->as.method_call.object->as.ident)) {
                uint16_t arg_count = 0;
                for (const AstCallArg* ca = expr->as.method_call.args; ca; ca = ca->next) arg_count++;
                for (size_t i = 0; i < ctx->compiler_ctx->all_decl_count; i++) {
                    const AstDecl* d = ctx->compiler_ctx->all_decls[i];
                    if (d->kind != AST_DECL_FUNC) continue;
                    const AstFuncDecl* cfd = &d->as.func_decl;
                    if (!str_eq(cfd->name, expr->as.method_call.method_name)) continue;
                    if (cfd->specialization_args || cfd->generic_params) continue;
                    uint16_t param_count = 0; bool names_match = true;
                    const AstCallArg* ca = expr->as.method_call.args;
                    for (const AstParam* pp = cfd->params; pp; pp = pp->next, param_count++) {
                        if (ca && ca->name.len > 0 && !str_eq(ca->name, pp->name)) names_match = false;
                        if (ca) ca = ca->next;
                    }
                    if (param_count != arg_count || !names_match) continue;
                    mdecl = d; break;
                }
            }
            if (!mdecl) break;
            const AstFuncDecl* mfd = &mdecl->as.func_decl;
            if (!mfd->returns) return NULL;
            const AstTypeRef* rt = mfd->returns->type;
            /* A generic method declared `ret T` returns its OWN type parameter.
             * Handing that back verbatim makes a CHAINED call resolve against
             * the name "T": `parts.at(i).toInt()` then binds whatever overload
             * of `toInt` comes first (the Int one), and the mismatch only
             * surfaces as a C type error — sema believed it resolved fine.
             *
             * Substitute from the receiver: find where the type parameter sits
             * in the `this` parameter's written type (`view List(T)` -> slot 0)
             * and take the receiver's generic argument in the same slot
             * (`List(String)` -> String). Same positional matching
             * infer_generic_args does, so a method whose type params appear in
             * a different order than the struct's still maps correctly.
             *
             * Deliberately confined to the BACKEND's type inference: earlier
             * attempts to fix this in sema's overload selection regressed eight
             * generic-container tests, because anything that changes which
             * candidate is chosen perturbs ECS/StringMap resolution. This only
             * answers "what type does this expression have", which was simply
             * wrong before. A specialization whose return is already concrete
             * falls through untouched. */
            const AstIdentifierPart* gps = mfd->generic_params;
            if (!gps && mfd->generic_template && mfd->generic_template->kind == AST_DECL_FUNC) {
                gps = mfd->generic_template->as.func_decl.generic_params;
            }
            if (gps && mfd->params) {
                Str rname = get_base_type_name(rt);
                bool is_type_param = false;
                for (const AstIdentifierPart* gp = gps; gp; gp = gp->next) {
                    if (str_eq(gp->text, rname)) { is_type_param = true; break; }
                }
                if (is_type_param) {
                    /* Locate the slot of `rname` in the receiver parameter's
                     * written generic args. */
                    size_t slot = 0; bool found_slot = false;
                    for (const AstTypeRef* pa = mfd->params->type ? mfd->params->type->generic_args : NULL;
                         pa; pa = pa->next, slot++) {
                        if (str_eq(get_base_type_name(pa), rname)) { found_slot = true; break; }
                    }
                    if (found_slot) {
                        const AstTypeRef* recv = infer_expr_type_ref(ctx, expr->as.method_call.object);
                        if (recv) {
                            const AstTypeRef* ga = recv->generic_args;
                            for (size_t k = 0; k < slot && ga; k++) ga = ga->next;
                            if (ga) {
                                // Re-apply the return's qualifier: `ret opt T`
                                // over T=Int is `opt Int`, not bare Int.
                                if (rt->is_opt || rt->is_view || rt->is_mod) {
                                    AstTypeRef* w = arena_alloc(ctx->compiler_ctx->ast_arena, sizeof(AstTypeRef));
                                    *w = *ga; w->next = NULL;
                                    w->is_opt = rt->is_opt;
                                    w->is_view = rt->is_view;
                                    w->is_mod = rt->is_mod;
                                    if (w->is_opt && w->resolved_type && w->resolved_type->kind != TYPE_OPT)
                                        w->resolved_type = type_get_opt(ctx->compiler_ctx->type_registry, w->resolved_type);
                                    return w;
                                }
                                return ga;
                            }
                        }
                    }
                }
            }
            /* `map.values()` is `ret List(V)`: its V is the receiver's */
            const AstFuncDecl* tmpl = mfd->generic_params ? mfd
                : mfd->generic_template && mfd->generic_template->kind == AST_DECL_FUNC ? &mfd->generic_template->as.func_decl : NULL;
            if (tmpl && tmpl->params && !mfd->specialization_args && type_ref_mentions_params(rt, tmpl->generic_params)) {
                const AstTypeRef* receiver = infer_expr_type_ref(ctx, expr->as.method_call.object);
                const AstTypeRef* bound = receiver ? infer_generic_args(ctx->compiler_ctx, tmpl, tmpl->params->type, receiver) : NULL;
                if (bound) return substitute_type_ref(ctx->compiler_ctx, tmpl->generic_params, bound, tmpl->returns->type);
            }
            return rt;
        }
        default: break;
    }
    return NULL;
}

Str infer_expr_type(CFuncContext* ctx, const AstExpr* expr) {
    if (!expr) return (Str){0};
    const AstTypeRef* tr = infer_expr_type_ref(ctx, expr);
    if (tr) return str_from_cstr(rae_mangle_type_specialized(ctx->compiler_ctx, NULL, NULL, tr));
    return (Str){0};
}

// A module-level global whose initializer is a function/method call can't be a
// C static initializer (static init must be constant). Such globals are emitted
// as bare (zero-init) declarations and assigned at the top of main() instead.
// Literal / object / arithmetic initializers stay as valid static initializers.
const char* global_c_name(CompilerContext* cctx, const AstDecl* decl) {
    const char* tag = decl->module_name;
    char base[256];
    if (!tag || !tag[0]) {
        const char* f = decl->origin_file ? decl->origin_file : "main";
        const char* slash = strrchr(f, '/'); const char* b = slash ? slash + 1 : f;
        size_t n = strlen(b); if (n > 4 && strcmp(b + n - 4, ".rae") == 0) n -= 4;
        if (n >= sizeof base) n = sizeof base - 1;
        memcpy(base, b, n); base[n] = '\0'; tag = base;
    }
    size_t cap = strlen(tag) + decl->as.let_decl.name.len + 8;
    char* out = arena_alloc(cctx->ast_arena, cap);
    size_t j = 0;
    memcpy(out + j, "rae_g_", 6); j += 6;
    for (const char* p = tag; *p; p++) out[j++] = (*p == '/' || *p == '\\' || *p == '.') ? '_' : *p;
    out[j++] = '_';
    memcpy(out + j, decl->as.let_decl.name.data, decl->as.let_decl.name.len); j += decl->as.let_decl.name.len;
    out[j] = '\0';
    return out;
}

Str ident_c_name(CFuncContext* ctx, const AstExpr* expr) {
    Str raw = expr->as.ident;
    if (expr->decl_link && expr->decl_link->kind == AST_DECL_GLOBAL_LET)
        return str_from_cstr(global_c_name(ctx->compiler_ctx, expr->decl_link));
    if (get_local_type_ref(ctx, raw)) {               // a local / parameter wins
        Str slot;
        if (ctx->twin_args_from_frame && c_twin_slot_ref(ctx, raw, &slot)) return slot;
        return raw;
    }
    if (ctx->compiler_ctx) {
        const AstDecl* found = NULL;
        for (size_t i = 0; i < ctx->compiler_ctx->all_decl_count; i++) {
            const AstDecl* d = ctx->compiler_ctx->all_decls[i];
            if (d->kind != AST_DECL_GLOBAL_LET || !str_eq(d->as.let_decl.name, raw)) continue;
            // Prefer the global of the enclosing function's own module.
            if (ctx->func_decl && ctx->func_decl->origin_file && d->origin_file
                && strcmp(ctx->func_decl->origin_file, d->origin_file) == 0) { found = d; break; }
            if (!found) found = d;
        }
        if (found) return str_from_cstr(global_c_name(ctx->compiler_ctx, found));
    }
    return raw;
}

static bool global_init_is_deferred(const AstExpr* v) {
    return v && (v->kind == AST_EXPR_CALL || v->kind == AST_EXPR_METHOD_CALL);
}


// The function-level string-pool pair (Stage 4) is kept only when a
// statement of the body may register a pool temporary (expr_may_pool): the
// body is emitted into a buffer first, then written after the mark line, or
// with its function-level flushes removed. `main` always keeps the pair.
// The parallelLoop bodies outlined while the function just written was
// emitted (c_stmt.c emit_parallel_loop) follow it: the function declared each
// one at block scope where it calls rae_parallel_for.
static void flush_parallel_thunks(CompilerContext* ctx, FILE* out) {
  if (!ctx->parallel_thunks) return;
  fclose(ctx->parallel_thunks);
  if (ctx->parallel_thunks_buf && ctx->parallel_thunks_len) fputs(ctx->parallel_thunks_buf, out);
  free(ctx->parallel_thunks_buf);
  ctx->parallel_thunks = NULL;
  ctx->parallel_thunks_buf = NULL;
  ctx->parallel_thunks_len = 0;
}

/* The end of a function that returns a value. Every path of its body
 * returns (an exhaustive `match` whose arms all `ret`, a `loop true`), but C
 * cannot see that and warns (-Wreturn-type); a zero value here is dead code
 * where the body really returns, and a defined answer, not undefined
 * behavior, if it ever does not. */
static void emit_fallthrough_return(FILE* out, const char* rt) {
  if (!rt || strcmp(rt, "void") == 0) return;
  fprintf(out, "  return (%s){0};\n", rt);
}

static void write_function_body_with_pool(FILE* out, const char* body, bool keep_pool) {
  static const char* flush_text = "rae_string_pool_flush(__rae_spm_func);";
  if (keep_pool) {
    fprintf(out, "  int __rae_spm_func = rae_string_pool_mark();\n");
    fputs(body, out);
    return;
  }
  size_t flush_len = strlen(flush_text);
  for (const char* at = body; *at; ) {
    const char* hit = strstr(at, flush_text);
    if (!hit) { fputs(at, out); break; }
    fwrite(at, 1, (size_t)(hit - at), out);
    at = hit + flush_len;
  }
}

bool emit_function(CompilerContext* ctx, const AstModule* m, const AstFuncDecl* f, FILE* out) {
  if (f->is_extern || str_starts_with_cstr(f->name, "rae_ext_")) return true;
  CFuncContext tctx = {.compiler_ctx = ctx, .module = m, .func_decl = f, .func_first_let_idx = (size_t)-1};
  const char* rt = c_return_type(&tctx, f); const char* mangled = rae_mangle_function(ctx, f);
  
  bool is_main = str_eq_cstr(f->name, "main");
  c_line_function(ctx, f, out);
  if (is_main) {
      fprintf(out, "int main(int argc, char** argv) {\n  rae_runtime_set_args(argc, argv);  /* #995 */\n");
      /* The scheduler's Rae policy (lib/core/Scheduler.rae) becomes the
       * runtime's before anything can spawn or run a parallelLoop */
      if (core_function_mangled(ctx, "schedulerWorkerLoop")) {
          fprintf(out, "  rae_sched_install(rae_sched_hook_worker_loop, rae_sched_hook_task_wait, "
                       "rae_sched_hook_worker_count, rae_sched_hook_chunk_size, rae_sched_hook_wake, "
                       "rae_sched_hook_group_wait);\n");
          if (core_function_mangled(ctx, "schedulerIoLoop") && core_function_mangled(ctx, "schedulerRunReady")) {
              fprintf(out, "  rae_sched_install_io(rae_sched_hook_io_loop, rae_sched_hook_frame);\n");
          }
      }
  } else {
      fprintf(out, "RAE_UNUSED static %s %s(", rt, mangled); emit_param_list(&tctx, f->params, out, false); fprintf(out, ")%s {\n", c_effect_attribute(f));
  }

  for (const AstParam* p = f->params; p; p = p->next) {
      if (tctx.local_count < 256) {
          tctx.locals[tctx.local_count] = p->name;
          tctx.local_type_refs[tctx.local_count] = p->type;
          const char* tn = rae_mangle_type_specialized(ctx, NULL, NULL, p->type);
          tctx.local_types[tctx.local_count] = str_from_cstr(tn);
          // Stage C: `own T` parameter — callee receives ownership and
          // is responsible for end-of-scope cascade drop. Mark the
          // slot as uniquely owning so emit_implicit_drops_for_params
          // picks the full (non-alias) drop variant.
          //
          // Stage 3 (`copy T`): callee gets a fresh deep copy paid for
          // at the call site. It owns the heap and must drop at scope
          // end, same as `own T`.
          if (p->type && (p->type->is_own || p->type->is_copy)) {
              tctx.local_struct_owns_heap[tctx.local_count] = true;
          }
          tctx.local_count++;
      }
  }
  // Param auto-drop: tried three flavors, all reverted.
  // - Full auto-drop (any cascade-heap T param): test 413 crashes
  //   when caller passes struct.field (no local to mark moved).
  // - String-only auto-drop: test 430 case2 expects callerSrc to
  //   stay readable after passing to a function. Move tracking is
  //   compile-time only, so the runtime heap is freed under the
  //   caller's feet.
  // - String-only auto-drop + caller-side rae_string_copy: closes
  //   434 / 435 leak class AND keeps 430 case2's value semantics —
  //   but parseScene→parseJson chain has hidden alias somewhere
  //   that still crashes test 413 during scene drop. Diagnostic
  //   work continues (see project-mobile-ui-leak memory note).
  size_t first_let_idx = tctx.local_count;
  // Stage 7: stash on the context so the ret-stmt epilogue can drop
  // the same range of locals before each return (not just fallthrough).
  tctx.func_first_let_idx = first_let_idx;

  // Stage 4: per-function string-temp-pool guard. Catches any
  // pool registrations from `rae_ext_rae_str_interp` that escape
  // their containing statement (e.g. `let n: Int = "{i}".length()`
  // where the interp result lives long enough to be read but isn't
  // captured by any String binding). The expression-statement and
  // String-let wrappers handle the common cases inline; this is
  // the safety net so the global pool doesn't grow unbounded
  // across long-running call chains.
  FILE* function_out = out;
  char* body_buf = NULL; size_t body_len = 0;
  FILE* body_stream = open_memstream(&body_buf, &body_len);
  if (body_stream) out = body_stream;
  else fprintf(out, "  int __rae_spm_func = rae_string_pool_mark();\n");
  tctx.func_may_pool = is_main;

  // Assign module-level globals whose initializers are function/method calls
  // (not valid as C static initializers) — run once here, before main's body,
  // in declaration order. See global_init_is_deferred + the globals emitter.
  if (is_main) {
      for (size_t gi = 0; gi < ctx->all_decl_count; gi++) {
          const AstDecl* gd = ctx->all_decls[gi];
          if (gd->kind != AST_DECL_GLOBAL_LET || !global_init_is_deferred(gd->as.let_decl.value)) continue;
          bool sh = tctx.has_expected_type; AstTypeRef se = tctx.expected_type;
          if (gd->as.let_decl.type) { tctx.expected_type = *gd->as.let_decl.type; tctx.has_expected_type = true; }
          fprintf(out, "  %s = ", global_c_name(ctx, gd));
          emit_expr(&tctx, gd->as.let_decl.value, out, PREC_LOWEST, false, false);
          fprintf(out, ";\n");
          tctx.has_expected_type = sh; tctx.expected_type = se;
      }
  }

  declare_param_live_flags(&tctx, f->body, out);
  if (f->body) { for (AstStmt* s = f->body->first; s; s = s->next) emit_stmt(&tctx, s, out); }

  // Stage 2 + 3 (docs/scope-exit-dealloc.md, docs/ownership-model.md):
  // drop heap-owning lets at end-of-body fallthrough, then `own T`
  // parameters that haven't been moved onward.
  emit_implicit_drops_for_body(&tctx, out, first_let_idx);
  emit_implicit_drops_for_own_params(&tctx, out, first_let_idx);

  fprintf(out, "  rae_string_pool_flush(__rae_spm_func);\n");
  if (body_stream) {
    fclose(body_stream);
    out = function_out;
    write_function_body_with_pool(out, body_buf ? body_buf : "", tctx.func_may_pool);
    free(body_buf);
  }

  if (is_main) fprintf(out, "  return 0;\n}\n\n");
  else { emit_fallthrough_return(out, rt); fprintf(out, "}\n\n"); }
  flush_parallel_thunks(ctx, out);
  return true;
}

// Track emitted specialized functions to avoid redefinitions
/* Grows (RAE_GROW1): past a fixed 4096 a specialization was not recorded,
 * so it could be emitted twice. */
const char** g_emitted_spec_funcs = NULL;
static size_t g_emitted_spec_func_count = 0;
static size_t g_emitted_spec_func_cap = 0;
/* A hash index of the list (index + 1; 0 empty): it was searched from the start for every instance,
 * 5 % of a dev build of 106. A slot past the list's count is not in it (the order check sets the
 * count back), and every slot is checked by name. */
static size_t* s_emitted_slots = NULL;
static size_t s_emitted_slot_cap = 0;

static uint64_t emitted_hash(const char* name) {
  uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char* c = (const unsigned char*)name; *c; c++) hash = (hash ^ *c) * 1099511628211ULL;
  return hash;
}

static void emitted_index_clear(void) {
  if (s_emitted_slots) memset(s_emitted_slots, 0, s_emitted_slot_cap * sizeof(size_t));
}

static bool emitted_contains(const char* name) {
  if (!s_emitted_slot_cap) return false;
  for (size_t i = (size_t)emitted_hash(name) & (s_emitted_slot_cap - 1);; i = (i + 1) & (s_emitted_slot_cap - 1)) {
    size_t at = s_emitted_slots[i];
    if (!at) return false;
    if (at - 1 < g_emitted_spec_func_count && strcmp(g_emitted_spec_funcs[at - 1], name) == 0) return true;
  }
}

static void emitted_index_put(size_t index) {
  if ((index + 1) * 2 > s_emitted_slot_cap) {
    size_t cap = s_emitted_slot_cap ? s_emitted_slot_cap * 2 : 4096;
    while ((index + 1) * 2 > cap) cap *= 2;
    free(s_emitted_slots);
    s_emitted_slots = calloc(cap, sizeof(size_t));
    s_emitted_slot_cap = cap;
    for (size_t k = 0; k < index; k++) {
      size_t i = (size_t)emitted_hash(g_emitted_spec_funcs[k]) & (cap - 1);
      while (s_emitted_slots[i]) i = (i + 1) & (cap - 1);
      s_emitted_slots[i] = k + 1;
    }
  }
  size_t i = (size_t)emitted_hash(g_emitted_spec_funcs[index]) & (s_emitted_slot_cap - 1);
  while (s_emitted_slots[i] && s_emitted_slots[i] - 1 < g_emitted_spec_func_count
         && s_emitted_slots[i] - 1 != index) i = (i + 1) & (s_emitted_slot_cap - 1);
  s_emitted_slots[i] = index + 1;
}

static bool is_container_base(Str base) {
  return str_eq_cstr(base, "List") || str_eq_cstr(base, "StringMap") || str_eq_cstr(base, "IntMap");
}

// The generic `drop` overload whose receiver is the container `base`.
const AstFuncDecl* find_container_drop(CompilerContext* ctx, Str base) {
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
    const AstDecl* d = ctx->all_decls[i];
    if (d->kind != AST_DECL_FUNC) continue;
    if (!str_eq_cstr(d->as.func_decl.name, "drop")) continue;
    if (!d->as.func_decl.generic_params) continue;
    const AstParam* fp = d->as.func_decl.params;
    if (!fp || !fp->type) continue;
    if (str_eq(get_base_type_name(fp->type), base)) return &d->as.func_decl;
  }
  return NULL;
}

/* The List function a list literal is built with (`createList`, `add`): the generic
 * one of that name over a List (its result for createList, its first parameter for add),
 * the last such in list order. Not just any generic function of the name: a program's
 * own `add(this: mod Stack(T), ...)` beside List's was taken (case 1648). */
const AstFuncDecl* c_list_literal_function(CompilerContext* ctx, const char* name) {
  const AstFuncDecl* found = NULL;
  size_t named_count = 0;
  const size_t* named = decl_index_functions(ctx, str_from_cstr(name), &named_count);
  for (size_t k = 0; k < named_count; k++) {
    const AstFuncDecl* f = &ctx->all_decls[named[k]]->as.func_decl;
    if (!f->generic_params) continue;
    const AstTypeRef* over = strcmp(name, "createList") == 0
        ? (f->returns ? f->returns->type : NULL)
        : (f->params ? f->params->type : NULL);
    if (over && str_eq_cstr(get_base_type_name(over), "List")) found = f;
  }
  return found;
}

/* The analyzed clone of the instance of `f` for `args` (docs/generic-instances-design.md),
 * whose prototype and body are written as a plain function's, with no type parameters;
 * NULL when sema has none (an extern) */
static const AstFuncDecl* c_instance_clone(CompilerContext* ctx, const AstFuncDecl* f, const AstTypeRef* args) {
  if (!f || f->is_extern) return NULL;
  const AstFuncDecl* generic = f->generic_template && f->generic_template->kind == AST_DECL_FUNC
      ? &f->generic_template->as.func_decl : f;
  return sema_backend_instance_decl(ctx, generic, args);
}

/* The prototype of the instance of `f` for `args` (its results type first), from its
 * analyzed clone */
static void emit_specialization_prototype(CompilerContext* ctx, const AstModule* module, const AstFuncDecl* f,
                                          const AstTypeRef* args, FILE* out) {
  const char* mangled = rae_mangle_specialized_function(ctx, f, args);
  /* (with no clone there is no body either: emit_specialized_function reports it) */
  const AstFuncDecl* clone = c_instance_clone(ctx, f, args);
  if (!clone) return;
  f = clone;
  CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = clone};
  c_emit_results_type(&tctx, f, out);
  fprintf(out, "RAE_UNUSED static %s %s(", c_return_type(&tctx, f), mangled);
  emit_param_list(&tctx, f->params, out, false);
  fprintf(out, ")%s;\n", c_effect_attribute(f));
}

static int g_instance_errors;

/* Every instance is sema's and registered before the C is written (docs/generic-instances-design.md
 * step 8): one registered from `registered` on, while the C was written, is a compiler fault, and
 * the build fails. */
static void report_late_instances(CompilerContext* ctx, size_t registered) {
  for (size_t i = registered; i < ctx->specialized_func_count; i++) {
    const AstFuncDecl* f = ctx->specialized_funcs[i].decl;
    const AstTypeRef* args = ctx->specialized_funcs[i].concrete_args;
    if (f->is_extern) continue;
    char message[512];
    snprintf(message, sizeof message, "internal: the instance %s was registered while the C was written",
             rae_mangle_specialized_function(ctx, f, args));
    diag_error(f->generic_template && f->generic_template->origin_file ? f->generic_template->origin_file : "?",
               f->body && f->body->first ? (int)f->body->first->line : 0, 0, message);
    g_instance_errors++;
  }
}


bool emit_specialized_function(CompilerContext* ctx, const AstModule* m, const AstFuncDecl* f, const AstTypeRef* args, FILE* out) {
  // Specialized externs (sizeof(T)(), rae_ext_rae_buf_get(V), ...) have no
  // body and their call sites are inlined elsewhere — emitting an empty
  // function body produces -Wreturn-type warnings.
  if (f->is_extern) return true;
  CFuncContext tctx = {.compiler_ctx = ctx, .module = m, .func_decl = f, .func_first_let_idx = (size_t)-1};
  const char* rt = c_return_type(&tctx, f); const char* mangled = rae_mangle_specialized_function(ctx, f, args);
  // Dedup check: skip if already emitted
  if (emitted_contains(mangled)) return true;
  RAE_GROW1(g_emitted_spec_funcs, g_emitted_spec_func_count, g_emitted_spec_func_cap);
  g_emitted_spec_funcs[g_emitted_spec_func_count++] = mangled;
  emitted_index_put(g_emitted_spec_func_count - 1);
  /* analyzed as a function is, for its errors (docs/generic-instances-design.md) */
  if (!sema_check_backend_instance(ctx, f->generic_template ? &f->generic_template->as.func_decl : f, args))
    g_instance_errors++;
  /* written from the analyzed clone, as a plain function (docs/generic-instances-design.md) */
  const AstFuncDecl* clone = c_instance_clone(ctx, f, args);
  if (!clone) {
    /* sema makes every instance a body is emitted for: none is a compiler fault */
    diag_error(c_source_file(&tctx), (int)f->body->first->line, 0, "internal: an instance with no analyzed clone");
    g_instance_errors++;
    return true;
  }
  f = clone;
  tctx.func_decl = clone;
  rt = c_return_type(&tctx, f);
  // A container drop whose elements are containers calls the ELEMENT
  // container's drop per element (Layer 5 below). That drop may be emitted
  // later or not be forward-declared yet (a `List(List(Point))` made with
  // `List.create` had no earlier mention of `List_drop<Point>`), so declare
  // it here, at file scope; a repeated static declaration is harmless.
  if (f->body && str_eq_cstr(f->name, "drop") && f->params && !f->params->next && args
      && !args->is_opt && is_container_base(get_base_type_name(f->params->type))
      && is_container_base(get_base_type_name(args)) && args->generic_args) {
    const AstFuncDecl* nested_drop = find_container_drop(ctx, get_base_type_name(args));
    if (nested_drop) {
      register_function_specialization(ctx, nested_drop, args->generic_args);
      fprintf(out, "RAE_UNUSED static void %s(%s* this);\n",
              rae_mangle_specialized_function(ctx, nested_drop, args->generic_args),
              rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)args));
    }
  }
  c_line_function(ctx, f, out);
  fprintf(out, "RAE_UNUSED static %s %s(", rt, mangled); emit_param_list(&tctx, f->params, out, false); fprintf(out, ")%s {\n", c_effect_attribute(f));
  for (const AstParam* p = f->params; p; p = p->next) {
      if (tctx.local_count < 256) {
          tctx.locals[tctx.local_count] = p->name;
          tctx.local_type_refs[tctx.local_count] = p->type;
          tctx.local_types[tctx.local_count] = str_from_cstr(rae_mangle_type_specialized(ctx, NULL, NULL, p->type));
          // Stage C: `own T` param — callee owns; mark for end-of-scope drop.
          // Stage 3: `copy T` param — callee owns the deep-copied
          // value the caller paid for; same drop responsibility.
          if (p->type && (p->type->is_own || p->type->is_copy)) {
              tctx.local_struct_owns_heap[tctx.local_count] = true;
          }
          tctx.local_count++;
      }
  }

  // Layer 5 element-drop synthesis: when the function is the stdlib
  // `drop(T)(this: mod List(T))` (or StringMap / IntMap), inject a
  // per-element drop loop BEFORE the template body's `buf_free`.
  // The stdlib body only frees the backing buffer, so without this
  // any heap a per-element T owns (a List, a StringMap, a nested
  // struct that owns those) leaks. See test 425_list_element_drop.
  //
  // Conditions:
  //   - function is named "drop"
  //   - takes exactly one param `this`
  //   - param type base is List / StringMap / IntMap
  //   - the substituted element type transitively owns heap
  if (f->body && str_eq_cstr(f->name, "drop") && f->params && !f->params->next
      && f->params->type) {
    Str pbase = get_base_type_name(f->params->type);
    bool is_list = str_eq_cstr(pbase, "List");
    bool is_smap = str_eq_cstr(pbase, "StringMap");
    bool is_imap = str_eq_cstr(pbase, "IntMap");
    if ((is_list || is_smap || is_imap) && args) {
      // Element type T = args (single concrete type arg).
      //
      // Predicate split: we use the strict predicate (no String) as
      // the GATE — that's the set of elements that have a working
      // drop chain (rae_drop_struct_<T> exists, or T is a List/Map).
      // The one extra case Stage 3 enables is List(String) /
      // Map(String): String element-drop calls rae_ext_rae_str_free
      // directly (no drop_struct needed). Structs whose only heap is
      // a String stay un-iterated for now — same leak status as
      // before Stage 3, no crash.
      AstTypeRef* elem = (AstTypeRef*)args;
      Str ebase = get_base_type_name(elem);
      bool elem_is_opt = elem && elem->is_opt;
      bool elem_is_string = !elem_is_opt && str_eq_cstr(ebase, "String");
      // Phase 3 follow-up: PERMISSIVE element iteration so List<T>
      // with String-only-struct T (Name, NodeId, JsonField, …) drops
      // each element's Strings. Paired with:
      //   - Phase 2 deep-copying String fields at struct literal init
      //   - struct `_alias` drop variant skipping List/Map fields
      //     when element T needs cascade drop
      //   - lib/json.rae parseObject manual `localFields.length = 0`
      //     after bulk-transfer to suppress double-iteration
      bool elem_needs_drop = elem_is_string ||
          type_needs_cascade_drop(ctx, m, elem, 0);
      // StringMap always needs an entry iteration because its keys
      // are Strings and must be freed regardless of whether the value
      // type is heap-owning (e.g. StringMap(Int) — keys like "AlbumRoot"
      // are heap-owned by the map after a JSON parse).
      bool needs_loop = elem_needs_drop || is_smap;
      // List(Task(T)): a dropped Task joins (docs/concurrency-model.md §3),
      // so a list of them joins each element before its buffer goes: its
      // tasks never outlive the list that owns them
      if (is_list && !elem_is_opt && str_eq_cstr(ebase, "Task")) {
        fprintf(out, "  for (int64_t __i = 0; __i < this->length; __i++) {\n");
        fprintf(out, "    rae_task_drop(*(RaeTask**)((char*)this->data + __i * sizeof(RaeTask*)));\n");
        fprintf(out, "  }\n");
        needs_loop = false;
      }
      if (needs_loop) {
        bool elem_opt_struct = elem_is_opt && rae_opt_is_struct_rep(elem);
        const char* elem_mangled = (elem_is_opt && !elem_opt_struct)
            ? "RaeAny"
            : rae_mangle_type_specialized(ctx, NULL, NULL, elem);
        bool elem_is_container = !elem_is_opt && (str_eq_cstr(ebase, "List") || str_eq_cstr(ebase, "StringMap") || str_eq_cstr(ebase, "IntMap"));
        // Find the per-T drop overload for nested containers.
        const AstFuncDecl* nested_drop = elem_is_container ? find_container_drop(ctx, ebase) : NULL;
        if (is_list) {
          fprintf(out, "  for (int64_t __i = 0; __i < this->length; __i++) {\n");
          fprintf(out, "    %s* __elem = (%s*)((char*)this->data + __i * sizeof(%s));\n",
                  elem_mangled, elem_mangled, elem_mangled);
          if (elem_is_opt) {
            if (elem_opt_struct) fprintf(out, "    rae_drop_%s(__elem);\n", elem_mangled);
            else fprintf(out, "    rae_any_drop(__elem);\n");
          } else if (elem_is_string) {
            // List(String) — call the string-free helper. is_owned
            // check inside makes borrowed entries safe.
            fprintf(out, "    rae_ext_rae_str_free(*__elem);\n");
          } else if (elem_is_container && nested_drop) {
            const AstTypeRef* inner = elem->generic_args;
            if (inner) {
              register_function_specialization(ctx, nested_drop, inner);
              const char* nested_fn = rae_mangle_specialized_function(ctx, nested_drop, inner);
              fprintf(out, "    %s(__elem);\n", nested_fn);
            }
          } else if (!elem_is_container) {
            // Heap-owning user struct (e.g. SceneNode { childrenIds: List(String) }).
            fprintf(out, "    rae_drop_struct_%s(__elem);\n", elem_mangled);
          }
          fprintf(out, "  }\n");
        } else if (is_smap || is_imap) {
          // StringMap / IntMap entries are stored in a sparse buffer
          // keyed by `occupied`. Only drop where occupied is true.
          // Entry struct: { k: <Key>, value: V, occupied: Bool }
          // The dense data is `Buffer(StringMapEntry(V))`. Iterate up
          // to capacity, skip unoccupied. For now only drop entry.value
          // (key Strings are skipped for the same reason single-let
          // String locals are skipped — see test 425 follow-up).
          const char* entry_struct = (is_smap) ? "rae_StringMapEntry" : "rae_IntMapEntry";
          fprintf(out, "  {\n");
          fprintf(out, "    char* __buf = (char*)this->data;\n");
          fprintf(out, "    size_t __stride = sizeof(%s_%s);\n", entry_struct, elem_mangled);
          fprintf(out, "    for (int64_t __i = 0; __i < this->cap; __i++) {\n");
          fprintf(out, "      %s_%s* __entry = (%s_%s*)(__buf + __i * __stride);\n",
                  entry_struct, elem_mangled, entry_struct, elem_mangled);
          fprintf(out, "      if (!__entry->occupied) continue;\n");
          if (is_smap) {
            // StringMap key is always a String — free it. The
            // is_owned check in rae_ext_rae_str_free makes literal-
            // backed keys a safe no-op.
            fprintf(out, "      rae_ext_rae_str_free(__entry->k);\n");
          }
          if (elem_needs_drop) {
            if (elem_is_opt) {
              if (elem_opt_struct) fprintf(out, "      rae_drop_%s(&__entry->value);\n", elem_mangled);
              else fprintf(out, "      rae_any_drop(&__entry->value);\n");
            } else if (elem_is_string) {
              fprintf(out, "      rae_ext_rae_str_free(__entry->value);\n");
            } else if (elem_is_container && nested_drop) {
              const AstTypeRef* inner = elem->generic_args;
              if (inner) {
                register_function_specialization(ctx, nested_drop, inner);
                const char* nested_fn = rae_mangle_specialized_function(ctx, nested_drop, inner);
                fprintf(out, "      %s(&__entry->value);\n", nested_fn);
              }
            } else if (str_eq_cstr(ebase, "Task")) {
              fprintf(out, "      rae_task_drop(__entry->value);\n");
            } else if (!elem_is_container) {
              fprintf(out, "      rae_drop_struct_%s(&__entry->value);\n", elem_mangled);
            }
          }
          fprintf(out, "    }\n");
          fprintf(out, "  }\n");
        }
      }
    }
  }

  // Stage 2 + 3: see emit_function above.
  size_t first_let_idx = tctx.local_count;
  tctx.func_first_let_idx = first_let_idx;
  // Stage 4: per-function string-temp-pool guard. See emit_function.
  FILE* function_out = out;
  char* body_buf = NULL; size_t body_len = 0;
  FILE* body_stream = open_memstream(&body_buf, &body_len);
  if (body_stream) out = body_stream;
  else fprintf(out, "  int __rae_spm_func = rae_string_pool_mark();\n");
  tctx.func_may_pool = false;
  /* (field loops of the clone were expanded when sema analyzed it) */
  const AstBlock* body_to_emit = f->body;
  declare_param_live_flags(&tctx, body_to_emit, out);
  if (body_to_emit) { for (AstStmt* s = body_to_emit->first; s; s = s->next) emit_stmt(&tctx, s, out); }
  c_forget_rejected_moves(&tctx);
  free(tctx.moved_values);
  emit_implicit_drops_for_body(&tctx, out, first_let_idx);
  emit_implicit_drops_for_own_params(&tctx, out, first_let_idx);
  fprintf(out, "  rae_string_pool_flush(__rae_spm_func);\n");
  if (body_stream) {
    fclose(body_stream);
    out = function_out;
    write_function_body_with_pool(out, body_buf ? body_buf : "", tctx.func_may_pool);
    free(body_buf);
  }
  emit_fallthrough_return(out, rt);
  fprintf(out, "}\n\n");
  flush_parallel_thunks(ctx, out);
  return true;
}

// True if an earlier decl in all_decls already defines a non-generic type with
// this name. Two same-named type decls (e.g. a prelude type that a user file
// also defines) mangle to one C symbol, so their auto-derived toJson/fromJson/
// to_str would emit twice -> C "redefinition". Emitting the derived methods
// only for the first occurrence keeps the generated C valid instead of a hard
// compile failure with a .c line. (#136)
bool earlier_same_named_type(CompilerContext* ctx, size_t idx, Str name) {
    for (size_t j = 0; j < idx; j++) {
        const AstDecl* e = ctx->all_decls[j];
        if (e->kind == AST_DECL_TYPE && !e->as.type_decl.generic_params
            && str_eq(e->as.type_decl.name, name)) return true;
    }
    return false;
}

/* Value equality for `is` on a user struct (#703). C forbids `struct == struct`,
 * so `a is b` on a value struct is lowered to a synthesized field-wise
 * `rae_eq_<T>`. That is only sound when every field is itself value-comparable:
 * a scalar, an enum (lowered to int), a String (content equality), or a nested
 * value-comparable struct. A struct with a List/Map/opt/reference field is NOT
 * value-comparable — comparing those by value is ambiguous — so `is` stays
 * unsupported there (compare the specific fields instead). This is why
 * `EntityId is EntityId` works with no helper function. */
bool rae_struct_value_comparable(const AstModule* module, const AstTypeDecl* td);
static bool rae_typeref_value_comparable(const AstModule* module, const AstTypeRef* ft) {
    if (!ft || ft->is_opt || ft->is_view || ft->is_mod) return false;
    Str base = get_base_type_name(ft);
    if (str_eq_cstr(base, "Any")) return false;  // a struct in C: compared by rae_value_equals_expr
    if (is_primitive_type(base)) return true;
    if (str_eq_cstr(base, "String")) return true;
    if (str_eq_cstr(base, "Bool") || str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32")) return true;
    if (find_enum_decl(NULL, module, base)) return true;
    const AstDecl* d = find_type_decl(NULL, module, base);
    if (d && d->kind == AST_DECL_TYPE && !d->as.type_decl.generic_params
        && !has_property(d->as.type_decl.properties, "c_struct"))
        return rae_struct_value_comparable(module, &d->as.type_decl);
    return false;
}
bool rae_struct_value_comparable(const AstModule* module, const AstTypeDecl* td) {
    if (!td) return false;
    for (const AstTypeField* f = td->fields; f; f = f->next)
        if (!rae_typeref_value_comparable(module, f->type)) return false;
    return true;
}
// Convenience for the expression emitter: is the named type a synthesizable
// value-comparable struct (so `a is b` can call rae_eq_<name>)?
bool rae_named_type_value_comparable(const AstModule* module, Str base) {
    if (is_primitive_type(base) || str_eq_cstr(base, "String")) return false;
    const AstDecl* d = find_type_decl(NULL, module, base);
    if (!d || d->kind != AST_DECL_TYPE || d->as.type_decl.generic_params
        || has_property(d->as.type_decl.properties, "c_struct")) return false;
    return rae_struct_value_comparable(module, &d->as.type_decl);
}

// #768: the mangled C name of a user struct we generate toJson/fromJson for, or
// NULL when `base` is a primitive, enum, generic, or c_struct — i.e. not a
// nested-struct field the JSON codegen can recurse into. Lets a struct field
// serialize through its child rae_toJson_/rae_fromJson_ instead of the old `...`.
static const char* rae_json_struct_mangled(CompilerContext* ctx, const AstModule* module, Str base) {
  (void)module;
  // The merged decl set, not the module — the JSON generators run over
  // ctx->all_decls, and a nested field type (Vec2, EntityId, ...) usually lives
  // in a different lib module that find_type_decl(NULL, ...) would not reach.
  // The first non-specialized type of that name, from the decl index (a scan of
  // all_decls per field was 3.5 % of an emit of 136_walker_character).
  const AstDecl* d = decl_index_find_template_exact(ctx, base);
  if (!d) return NULL;
  if (d->as.type_decl.generic_params) return NULL;
  if (has_property(d->as.type_decl.properties, "c_struct")) return NULL;
  return rae_mangle_type_specialized(ctx, NULL, NULL,
      &(AstTypeRef){.parts = &(AstIdentifierPart){.text = base}});
}

// The same, for a field / element TYPE: a generic struct instance
// (`pair: Pair(Int)`, a List(Pair(Int)) element) serializes through its own
// generated helpers (c_struct_shapes.c) too.
static const char* rae_json_struct_mangled_type(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type) {
  if (!type) return NULL;
  if (generic_struct_template(ctx, type)) return rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)type);
  return rae_json_struct_mangled(ctx, module, get_base_type_name(type));
}

/* The `rae_text_*` wrappers the runtime header's `rae_ext_rae_str` dispatch
 * selects for an Int, UInt64, Bool or Char32 (docs/runtime-c-audit.md row 4):
 * each runs the lib/core/Text.rae function, which answers the text's bytes as
 * a plain PackedText, and turns them into a String with one allocation. A
 * program built without the prelude falls back to the runtime's C formatter. */
static void emit_text_wrappers(CompilerContext* ctx, FILE* out) {
  static const struct { const char* rae; const char* wrapper; const char* ctype; } items[] = {
    { "packedFromInt", "rae_text_int64", "int64_t" },
    { "packedFromUnsigned", "rae_text_uint64", "uint64_t" },
    { "packedFromBool", "rae_text_bool", "rae_Bool" },
    { "packedFromChar", "rae_text_char", "uint32_t" },
  };
  for (size_t i = 0; i < sizeof items / sizeof items[0]; i++) {
    const char* packer = NULL;
    size_t count = 0;
    const size_t* named = decl_index_functions(ctx, str_from_cstr(items[i].rae), &count);
    for (size_t k = 0; k < count; k++) {
      const AstFuncDecl* fd = &ctx->all_decls[named[k]]->as.func_decl;
      if (fd->generic_params || fd->is_extern || !fd->params || fd->params->next) continue;
      packer = rae_mangle_function(ctx, fd);
      break;
    }
    if (packer) {
      fprintf(out, "RAE_UNUSED static rae_String %s(%s value) { __typeof__(%s(value)) packed = %s(value); "
                   "return rae_ext_rae_str_from_packed(packed.first, packed.second, packed.third, packed.count); }\n",
              items[i].wrapper, items[i].ctype, packer, packer);
    } else {
      /* `import nostdlib`: nothing in the program can print text anyway */
      fprintf(out, "RAE_UNUSED static rae_String %s(%s value) { (void)value; return (rae_String){0}; }\n",
              items[i].wrapper, items[i].ctype);
    }
    fprintf(out, "RAE_UNUSED static rae_String %s_ptr(const %s* value) { return %s(*value); }\n",
            items[i].wrapper, items[i].ctype, items[i].wrapper);
  }
  /* An interpolated Any (the header's rae_ext_rae_str dispatch): its text
   * from lib/core/AnyText.rae, in the statement's pool as every other
   * rae_text_* answers. */
  const char* any_text = NULL;
  {
    size_t count = 0;
    const size_t* named = decl_index_functions(ctx, str_from_cstr("anyText"), &count);
    for (size_t k = 0; k < count; k++) {
      const AstFuncDecl* fd = &ctx->all_decls[named[k]]->as.func_decl;
      if (fd->generic_params || fd->is_extern) continue;
      any_text = rae_mangle_function(ctx, fd);
      break;
    }
  }
  if (any_text) {
    fprintf(out, "RAE_UNUSED static rae_String rae_text_any(RaeAny value) { return %s(value, 0); }\n", any_text);
  } else {
    fprintf(out, "RAE_UNUSED static rae_String rae_text_any(RaeAny value) { (void)value; return (rae_String){0}; }\n");
  }
  fprintf(out, "RAE_UNUSED static rae_String rae_text_any_ptr(const RaeAny* value) { return rae_text_any(*value); }\n");
}

/* The mangled C name of the lib/core function `name` (non-generic, not an
 * extern), or NULL in a program built without the prelude */
const char* core_function_mangled(CompilerContext* ctx, const char* name) {
  size_t count = 0;
  const size_t* named = decl_index_functions(ctx, str_from_cstr(name), &count);
  for (size_t k = 0; k < count; k++) {
    const AstFuncDecl* fd = &ctx->all_decls[named[k]]->as.func_decl;
    if (fd->generic_params || fd->is_extern) continue;
    return rae_mangle_function(ctx, fd);
  }
  return NULL;
}

/* The `rae_jscan_*` readers the generated toJson / fromJson call
 * (docs/runtime-c-audit.md row 5): each runs its lib/core/JsonScan.rae
 * function on a position inside the JSON text. A String result is owned by
 * the caller (taken out of the temporary pool). Without the prelude every
 * reader finds nothing, so fromJson answers zero values. */
static void emit_json_scan_wrappers(CompilerContext* ctx, FILE* out) {
  static const struct { const char* rae; const char* signature; const char* call; const char* fallback; } items[] = {
    { "jsonScanSkipSpace", "int64_t rae_jscan_skip(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return position;" },
    { "jsonScanMember", "int64_t rae_jscan_member(rae_String* json, int64_t object, int64_t from, const char* key, int64_t length)",
      "rae_String name = {(uint8_t*)key, length}; return %s((rae_View_String){json}, object, from, (rae_View_String){&name});",
      "return -1;" },
    { "jsonScanMemberAfter", "int64_t rae_jscan_after(rae_String* json, int64_t value)",
      "return %s((rae_View_String){json}, value);", "return -1;" },
    { "jsonScanIsNull", "rae_Bool rae_jscan_is_null(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return 1;" },
    { "jsonScanInt", "int64_t rae_jscan_int(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return 0;" },
    { "jsonScanFloat", "double rae_jscan_float(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return 0.0;" },
    { "jsonScanBool", "rae_Bool rae_jscan_bool(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return 0;" },
    { "jsonScanString", "rae_String rae_jscan_string(rae_String* json, int64_t position)",
      "return rae_string_pool_take(%s((rae_View_String){json}, position));", "return (rae_String){0};" },
    { "jsonScanArrayFirst", "int64_t rae_jscan_first(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return -1;" },
    { "jsonScanArrayNext", "int64_t rae_jscan_next(rae_String* json, int64_t item)",
      "return %s((rae_View_String){json}, item);", "return -1;" },
    { "jsonScanArrayCount", "int64_t rae_jscan_count(rae_String* json, int64_t position)",
      "return %s((rae_View_String){json}, position);", "return 0;" },
  };
  for (size_t i = 0; i < sizeof items / sizeof items[0]; i++) {
    const char* mangled = core_function_mangled(ctx, items[i].rae);
    fprintf(out, "RAE_UNUSED static %s { ", items[i].signature);
    if (mangled) fprintf(out, items[i].call, mangled); else fprintf(out, "%s", items[i].fallback);
    fprintf(out, " }\n");
  }
  /* A Float (`single`) or Float64 appended to the toJson output as the shortest text that reads
   * back to it: lib/core/JsonScan's jsonNumberWrite, into a stack buffer (row 19) */
  const char* number = core_function_mangled(ctx, "jsonNumberWrite");
  fprintf(out, "RAE_UNUSED static void rae_jout_number(rae_JsonOut* out, double value, int single) {\n");
  if (number) {
    fprintf(out, "  uint8_t text[48]; int64_t length = %s(value, single ? 1 : 0, text);\n"
                 "  rae_jout_put(out, (const char*)text, length);\n", number);
  } else {
    fprintf(out, "  rae_jout_printf(out, \"%%.17g\", value);\n");
  }
  fprintf(out, "}\n");
  /* A String as a quoted JSON string appended to the toJson output: escaped
   * by jsonScanEscaped only when jsonScanNeedsEscape says so. */
  const char* needs = core_function_mangled(ctx, "jsonScanNeedsEscape");
  const char* escaped = core_function_mangled(ctx, "jsonScanEscaped");
  fprintf(out, "RAE_UNUSED static void rae_jscan_put_string(rae_JsonOut* out, rae_String text) {\n");
  if (needs && escaped) {
    fprintf(out, "  if (%s((rae_View_String){&text})) {\n"
                 "    rae_String quoted = rae_string_pool_take(%s((rae_View_String){&text}));\n"
                 "    rae_jout_text(out, \"\\\"\"); rae_jout_put(out, (const char*)quoted.data, quoted.len); rae_jout_text(out, \"\\\"\");\n"
                 "    rae_ext_rae_str_free(quoted);\n"
                 "    return;\n"
                 "  }\n", needs, escaped);
  }
  fprintf(out, "  rae_jout_text(out, \"\\\"\"); rae_jout_put(out, (const char*)text.data, text.len); rae_jout_text(out, \"\\\"\");\n}\n");
}

/* The runtime's scheduler hooks (rae_sched_install, emitted into main): the
 * lib/core/Scheduler.rae functions behind C signatures */
static void emit_scheduler_hooks(CompilerContext* ctx, FILE* out) {
  const char* worker_loop = core_function_mangled(ctx, "schedulerWorkerLoop");
  const char* task_wait = core_function_mangled(ctx, "schedulerTaskWait");
  const char* worker_count = core_function_mangled(ctx, "schedulerWorkerCount");
  const char* chunk_size = core_function_mangled(ctx, "parallelChunkSize");
  const char* wake = core_function_mangled(ctx, "schedulerWake");
  const char* group_wait = core_function_mangled(ctx, "schedulerGroupWait");
  if (!worker_loop || !task_wait || !worker_count || !chunk_size || !wake || !group_wait) return;
  fprintf(out, "RAE_UNUSED static void rae_sched_hook_wake(int64_t task) { %s(task); }\n", wake);
  fprintf(out, "RAE_UNUSED static void rae_sched_hook_group_wait(int64_t group) { %s(group); }\n", group_wait);
  const char* io_loop = core_function_mangled(ctx, "schedulerIoLoop");
  const char* frame = core_function_mangled(ctx, "schedulerRunReady");
  if (io_loop && frame) {
    fprintf(out, "RAE_UNUSED static void rae_sched_hook_io_loop(void) { %s(); }\n", io_loop);
    fprintf(out, "RAE_UNUSED static void rae_sched_hook_frame(void) { %s(); }\n", frame);
  }
  fprintf(out, "RAE_UNUSED static void rae_sched_hook_worker_loop(int64_t index) { %s(index); }\n", worker_loop);
  fprintf(out, "RAE_UNUSED static void rae_sched_hook_task_wait(int64_t task) { %s(task); }\n", task_wait);
  fprintf(out, "RAE_UNUSED static int64_t rae_sched_hook_worker_count(void) { return %s(); }\n", worker_count);
  fprintf(out, "RAE_UNUSED static int64_t rae_sched_hook_chunk_size(int64_t total, int64_t workers) "
               "{ return %s(total, workers); }\n", chunk_size);
}

/* Whether a spawn of `callee` runs as a task on the scheduler instead of a
 * thread of its own: it can run on a thread at all (c_spawn_threadable), the
 * prelude's scheduler is there, and nothing the task can reach waits except
 * on other tasks or calls C that may block (may_wait_spawn_on_pool).
 * RAE_SPAWN_THREADS=1 at build time keeps every spawn a thread (to compare). */
bool c_spawn_on_pool(CFuncContext* ctx, const AstDecl* callee_decl) {
  if (!callee_decl || callee_decl->kind != AST_DECL_FUNC) return false;
  if (!c_spawn_threadable(ctx, &callee_decl->as.func_decl)) return false;
  CompilerContext* compiler = ctx->compiler_ctx;
  if (!compiler->wait_graph || !core_function_mangled(compiler, "schedulerSubmit")) return false;
  const char* forced = getenv("RAE_SPAWN_THREADS");
  if (forced && forced[0] && strcmp(forced, "0") != 0) return false;
  /* A task that may sleep goes on the pool only when it can suspend there:
   * the spawned function has a resumable twin (c_twin.c) */
  if (may_wait_reaches_sleep(compiler->wait_graph, callee_decl)) {
    return c_twin_is(compiler, callee_decl) && may_wait_spawn_on_pool(compiler->wait_graph, callee_decl, true);
  }
  return may_wait_spawn_on_pool(compiler->wait_graph, callee_decl, false);
}

static bool c_backend_emit_module_inner(CompilerContext* ctx, const AstModule* module, const char* out_path);

bool c_backend_emit_module(CompilerContext* ctx, const AstModule* module, const char* out_path) {
  /* (the instance-name memo is on while the C is written, mangler.c) */
  mangle_memo_begin();
  bool ok = c_backend_emit_module_inner(ctx, module, out_path);
  mangle_memo_end();
  return ok;
}

static bool c_backend_emit_module_inner(CompilerContext* ctx, const AstModule* module, const char* out_path) {
  if (!module) return false;
  g_emitted_spec_func_count = 0; // Reset dedup for this compilation
  emitted_index_clear();
  g_instance_errors = 0;
  c_results_reset();
  ctx->all_decl_count = 0; collect_decls_from_module(ctx, module); ctx->current_module = (AstModule*)module;
  // Before anything reads a name: identifiers spelled like C keywords get a
  // C-safe spelling, declaration and uses together (c_names.c).
  c_rename_reserved_names(ctx);
  // Generic functions: the others were renamed before their move check
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
    AstDecl* decl = (AstDecl*)ctx->all_decls[i];
    if (decl->kind == AST_DECL_FUNC) c_rename_hidden_names(ctx, &decl->as.func_decl);
  }

  // Build progress (progress.h): the emit phase reports its own position, by
  // stage. The stage shares are from the UI editor build (17 s of emission):
  // the first discovery ~18%, the cascade-drop re-discovery ~18%, the helper
  // passes between and after them ~11%, then the function bodies — plain
  // ~23%, specialized ~29%.
  #define EMIT_STAGE_DISCOVER_LO 0.00
  #define EMIT_STAGE_DISCOVER_HI 0.18
  #define EMIT_STAGE_REDISCOVER_LO 0.21
  #define EMIT_STAGE_REDISCOVER_HI 0.39
  #define EMIT_STAGE_PLAIN_BODIES_LO 0.47
  #define EMIT_STAGE_PLAIN_BODIES_HI 0.70
  #define EMIT_STAGE_SPEC_BODIES_LO 0.70
  #define EMIT_STAGE_SPEC_BODIES_HI 0.99
  // Discover generic specializations by walking all function bodies
  discovery_progress_window(EMIT_STAGE_DISCOVER_LO, EMIT_STAGE_DISCOVER_HI);
  collect_type_refs_module(ctx);

  /* (the path must be writable: said now, as before the C went into memory) */
  if (strcmp(out_path, "/dev/null") != 0) {
    FILE* probe = fopen(out_path, "w");
    if (!probe) {
      fprintf(stderr, "error: cannot write '%s': %s\n", out_path, strerror(errno));
      return false;
    }
    fclose(probe);
  }
  /* The C goes into memory, then c_output_finish writes the file once (with the #line pass of a dev
   * build) and keeps the text for the split, which read the file back before */
  char* emitted_text = NULL;
  size_t emitted_length = 0;
  FILE* out = open_memstream(&emitted_text, &emitted_length);
  if (!out) return false;
  fprintf(out, "#include \"rae_runtime.h\"\n");
  // The int/Bool/Char text wrappers the header's rae_ext_rae_str dispatch
  // names: declared first, because type toString helpers emitted before the
  // prototypes already use the dispatch; defined by emit_text_wrappers.
  fprintf(out, "RAE_UNUSED static rae_String rae_text_int64(int64_t value);\n"
               "RAE_UNUSED static rae_String rae_text_int64_ptr(const int64_t* value);\n"
               "RAE_UNUSED static rae_String rae_text_uint64(uint64_t value);\n"
               "RAE_UNUSED static rae_String rae_text_uint64_ptr(const uint64_t* value);\n"
               "RAE_UNUSED static rae_String rae_text_bool(rae_Bool value);\n"
               "RAE_UNUSED static rae_String rae_text_bool_ptr(const rae_Bool* value);\n"
               "RAE_UNUSED static rae_String rae_text_char(uint32_t value);\n"
               "RAE_UNUSED static rae_String rae_text_char_ptr(const uint32_t* value);\n"
               "RAE_UNUSED static rae_String rae_text_any(RaeAny value);\n"
               "RAE_UNUSED static rae_String rae_text_any_ptr(const RaeAny* value);\n");
  // The integers formatted by their Rae width (the header's rae_str_<width>
  // dispatch macros select them): through the same Rae text as an Int.
  {
    static const struct { const char* name; const char* ctype; const char* text; const char* wide; } sized[] = {
      { "rae_str_int8", "int8_t", "rae_text_int64", "int64_t" },
      { "rae_str_int16", "int16_t", "rae_text_int64", "int64_t" },
      { "rae_str_int32", "int32_t", "rae_text_int64", "int64_t" },
      { "rae_str_uint8", "uint8_t", "rae_text_int64", "int64_t" },
      { "rae_str_uint16", "uint16_t", "rae_text_int64", "int64_t" },
      { "rae_str_uint32", "uint32_t", "rae_text_int64", "int64_t" },
      { "rae_str_uint64", "uint64_t", "rae_text_uint64", "uint64_t" },
    };
    for (size_t i = 0; i < sizeof sized / sizeof sized[0]; i++) {
      fprintf(out, "RAE_UNUSED static rae_String %s_value(%s v) { return %s((%s)v); }\n",
              sized[i].name, sized[i].ctype, sized[i].text, sized[i].wide);
      fprintf(out, "RAE_UNUSED static rae_String %s_pointer(const %s* v) { return %s((%s)*v); }\n",
              sized[i].name, sized[i].ctype, sized[i].text, sized[i].wide);
    }
  }
  // The JSON readers the generated toJson / fromJson call, also used before
  // the prototypes; defined by emit_json_scan_wrappers.
  fprintf(out, "RAE_UNUSED static int64_t rae_jscan_skip(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static int64_t rae_jscan_member(rae_String* json, int64_t object, int64_t from, const char* key, int64_t length);\n"
               "RAE_UNUSED static int64_t rae_jscan_after(rae_String* json, int64_t value);\n"
               "RAE_UNUSED static rae_Bool rae_jscan_is_null(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static int64_t rae_jscan_int(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static double rae_jscan_float(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static rae_Bool rae_jscan_bool(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static rae_String rae_jscan_string(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static int64_t rae_jscan_first(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static int64_t rae_jscan_next(rae_String* json, int64_t item);\n"
               "RAE_UNUSED static int64_t rae_jscan_count(rae_String* json, int64_t position);\n"
               "RAE_UNUSED static void rae_jscan_put_string(rae_JsonOut* out, rae_String text);\n");
  // lib/Float4's inline lowering (runtime_float4.h) only where it is used: a
  // program that binds an `rae_f4_*` / `rae_m4_*` extern. Including the SIMD
  // headers in every program cost ~4% of the runtime's compile.
  // lib/Float8's (runtime_float8.h, which includes Float4's) likewise.
  bool float4_used = false, float8_used = false;
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      const char* symbol = d->kind == AST_DECL_FUNC ? d->as.func_decl.extern_symbol : NULL;
      if (!symbol) continue;
      if (strncmp(symbol, "rae_f4_", 7) == 0 || strncmp(symbol, "rae_m4_", 7) == 0) float4_used = true;
      if (strncmp(symbol, "rae_f8_", 7) == 0 || strncmp(symbol, "rae_m8_", 7) == 0) float8_used = true;
  }
  if (float8_used) fprintf(out, "#include \"runtime_float8.h\"\n");
  else if (float4_used) fprintf(out, "#include \"runtime_float4.h\"\n");
  // C headers declared by binding modules (`cheader "..."`, general FFI #497),
  // so their c_struct types and extern("symbol") functions resolve against the
  // real library declarations. Walk the module + its imports, deduping both the
  // modules visited and the header paths emitted.
  {
    const AstModule* seen_mods[256]; size_t seen_mod_n = 0;
    Str seen_hdrs[256]; size_t seen_hdr_n = 0;
    const AstModule* stack[256]; size_t sp = 0;
    stack[sp++] = module;
    while (sp > 0) {
      const AstModule* m = stack[--sp];
      if (!m) continue;
      bool visited = false;
      for (size_t i = 0; i < seen_mod_n; i++) if (seen_mods[i] == m) { visited = true; break; }
      if (visited) continue;
      if (seen_mod_n < 256) seen_mods[seen_mod_n++] = m;
      for (const AstCHeader* h = m->c_headers; h; h = h->next) {
        bool dup = false;
        for (size_t i = 0; i < seen_hdr_n; i++)
          if (str_eq(seen_hdrs[i], h->path)) { dup = true; break; }
        if (dup) continue;
        if (seen_hdr_n < 256) seen_hdrs[seen_hdr_n++] = h->path;
        fprintf(out, "#include \"%.*s\"\n", (int)h->path.len, h->path.data);
      }
      for (const AstImport* imp = m->imports; imp; imp = imp->next)
        if (imp->module && sp < 256) stack[sp++] = imp->module;
    }
  }
  fprintf(out, "\n");
  EmittedTypeList emitted = { .items = malloc(sizeof(char*) * 1024), .capacity = 1024, .count = 0 };
  EmittedTypeList visiting = { .items = malloc(sizeof(char*) * 1024), .capacity = 1024, .count = 0 };
  // An enum is an int64_t at the C level, but because an enum KEEPS ITS NAME in
  // the mangled spelling, `rae_<Enum>` appears as a real C type wherever an enum
  // is a generic element (a List(Kind) typedef, its deep-copy's sizeof/casts).
  // Alias it so those spellings resolve; the layout is identical.
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_ENUM) continue;
      fprintf(out, "typedef int64_t rae_%.*s;\n",
          (int)d->as.enum_decl.name.len, d->as.enum_decl.name.data);
  }
  // The same for a Task(T) that is a generic element (List(Task(Int))): it
  // lowers to the opaque RaeTask*, but a specialized signature spells its
  // mangled name (`viewAt`'s `const rae_Task_int64_t*`), so alias it
  {
    const char** task_aliases = NULL;
    size_t task_alias_count = 0, task_alias_cap = 0;
    for (size_t i = 0; i < ctx->generic_type_count; i++) {
      /* each generic type's arguments, recursively (List(List(Task(Int)))) */
      const AstTypeRef* pending[64];
      size_t depth = 0;
      pending[depth++] = ctx->generic_types[i];
      while (depth > 0) {
        const AstTypeRef* type = pending[--depth];
        if (!type) continue;
        for (const AstTypeRef* arg = type->generic_args; arg && depth < 64; arg = arg->next) pending[depth++] = arg;
        if (!str_eq_cstr(get_base_type_name(type), "Task") || type->is_opt || type->is_view || type->is_mod) continue;
        AstTypeRef plain = *type;
        plain.next = NULL;
        const char* name = rae_mangle_type_specialized(ctx, NULL, NULL, &plain);
        bool seen = false;
        for (size_t k = 0; k < task_alias_count && !seen; k++) seen = strcmp(task_aliases[k], name) == 0;
        if (seen) continue;
        if (task_alias_count == task_alias_cap) {
          task_alias_cap = task_alias_cap ? task_alias_cap * 2 : 16;
          task_aliases = realloc(task_aliases, task_alias_cap * sizeof(const char*));
        }
        task_aliases[task_alias_count++] = name;
        fprintf(out, "typedef RaeTask* %s;\n", name);
      }
    }
    free(task_aliases);
  }
  fprintf(out, "\n");
  for (size_t i = 0; i < ctx->generic_type_count; i++) emit_type_recursive(ctx, module, ctx->generic_types[i], out, &emitted, &visiting);

  // Emit enum definitions as #define constants
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind == AST_DECL_ENUM) {
          int64_t idx = 0;
          for (const AstEnumMember* m = d->as.enum_decl.members; m; m = m->next) {
              fprintf(out, "#define %.*s_%.*s ((int64_t)%lldLL)\n",
                  (int)d->as.enum_decl.name.len, d->as.enum_decl.name.data,
                  (int)m->name.len, m->name.data, (long long)idx++);
          }
          // Auto enum -> member-name string, so `value.toString()` and string
          // interpolation yield the member NAME (ClipKind.walk -> "walk") rather
          // than the ordinal. One per enum; RAE_UNUSED silences unused ones.
          fprintf(out, "RAE_UNUSED static rae_String rae_enum_toString_%.*s(int64_t v) {\n",
              (int)d->as.enum_decl.name.len, d->as.enum_decl.name.data);
          fprintf(out, "  switch (v) {\n");
          idx = 0;
          for (const AstEnumMember* m = d->as.enum_decl.members; m; m = m->next) {
              fprintf(out, "  case %lldLL: return (rae_String){(uint8_t*)\"%.*s\", %d};\n",
                  (long long)idx++, (int)m->name.len, m->name.data, (int)m->name.len);
          }
          fprintf(out, "  }\n  return (rae_String){(uint8_t*)\"\", 0};\n}\n");
          // Reverse map (member NAME -> ordinal) so a synthesized fromJson can
          // round-trip an enum field the toJson wrote by name (#767). Unknown
          // names fall back to 0 (the first member).
          fprintf(out, "RAE_UNUSED static int64_t rae_enum_fromString_%.*s(rae_String s) {\n",
              (int)d->as.enum_decl.name.len, d->as.enum_decl.name.data);
          idx = 0;
          for (const AstEnumMember* m = d->as.enum_decl.members; m; m = m->next) {
              fprintf(out, "  if (s.len == %d && memcmp(s.data, \"%.*s\", %d) == 0) return %lldLL;\n",
                  (int)m->name.len, (int)m->name.len, m->name.data, (int)m->name.len, (long long)idx++);
          }
          fprintf(out, "  return 0;\n}\n");
          // #960: member NAME -> ordinal or -1, behind `enumFromName(E, name:)`
          // (the opt-returning form; the fromString above is fromJson's
          // first-member fallback).
          fprintf(out, "RAE_UNUSED static int64_t rae_enum_index_%.*s(rae_String s) {\n",
              (int)d->as.enum_decl.name.len, d->as.enum_decl.name.data);
          idx = 0;
          for (const AstEnumMember* m = d->as.enum_decl.members; m; m = m->next) {
              fprintf(out, "  if (s.len == %d && memcmp(s.data, \"%.*s\", %d) == 0) return %lldLL;\n",
                  (int)m->name.len, (int)m->name.len, m->name.data, (int)m->name.len, (long long)idx++);
          }
          fprintf(out, "  return -1;\n}\n");
          // enumMembers(E): every member name in declaration order, as a fresh
          // List(String) of static literals (the caller owns the list; the
          // elements are borrowed, so its drop frees only the buffer).
          {
              int64_t count = 0;
              for (const AstEnumMember* m = d->as.enum_decl.members; m; m = m->next) count++;
              fprintf(out, "RAE_UNUSED static rae_List_rae_String rae_enum_members_%.*s(void) {\n",
                  (int)d->as.enum_decl.name.len, d->as.enum_decl.name.data);
              fprintf(out, "  rae_List_rae_String __l = {0};\n");
              fprintf(out, "  __l.data = (rae_String*)rae_ext_rae_buf_alloc(%lld, sizeof(rae_String));\n", (long long)(count > 0 ? count : 1));
              fprintf(out, "  __l.length = %lld; __l.cap = %lld;\n", (long long)count, (long long)(count > 0 ? count : 1));
              idx = 0;
              for (const AstEnumMember* m = d->as.enum_decl.members; m; m = m->next) {
                  fprintf(out, "  __l.data[%lld] = (rae_String){(uint8_t*)\"%.*s\", %d};\n",
                      (long long)idx++, (int)m->name.len, m->name.data, (int)m->name.len);
              }
              fprintf(out, "  return __l;\n}\n");
          }
          fprintf(out, "\n");
      }
  }

  // Emit non-generic user-defined struct types
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind == AST_DECL_TYPE && !d->as.type_decl.generic_params) {
          AstTypeRef tr = {0};
          AstIdentifierPart part = {0};
          part.text = d->as.type_decl.name;
          tr.parts = &part;
          emit_type_recursive(ctx, module, &tr, out, &emitted, &visiting);
      }
  }

  // Value-optional helper collection (opt T over an aggregate payload).
  // Each distinct struct-rep opt type gets `rae_drop_<optT>` and
  // `rae_deep_copy_<optT>` when its payload transitively owns heap. Forward
  // declarations go here (all payload structs are now declared); bodies are
  // emitted at the end of the deep-copy section, once the payload drop/copy
  // helpers are also declared.
  typedef struct {
    const AstTypeRef* type;      // the opt AstTypeRef
    AstTypeRef payload;          // payload with is_opt cleared
    const char* optm;            // rae_opt_<payload> mangled name
    bool needs_drop;
    bool needs_copy;
  } OptHelperEntry;
  size_t opt_entry_cap = 512;
  OptHelperEntry* opt_entries = malloc(sizeof(OptHelperEntry) * opt_entry_cap);
  size_t opt_entry_count = 0;
  // Add one struct-rep opt type (the AstTypeRef `_gt`) to opt_entries.
  #define TRY_ADD_OPT(_gt) do { \
    const AstTypeRef* gt = (_gt); \
    if (gt && gt->is_opt && !gt->is_view && !gt->is_mod) { \
      CFuncContext octx = {0}; octx.compiler_ctx = ctx; octx.module = module; \
      if (rae_opt_is_struct_rep(gt)) { \
        const char* optm = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt); \
        bool dup = !optm; \
        for (size_t k = 0; !dup && k < opt_entry_count; k++) \
          if (strcmp(opt_entries[k].optm, optm) == 0) dup = true; \
        if (!dup) { \
          emit_type_recursive(ctx, module, gt, out, &emitted, &visiting); \
          AstTypeRef payload = *gt; \
          payload.is_opt = false; payload.next = NULL; \
          payload.resolved_type = (gt->resolved_type && gt->resolved_type->kind == TYPE_OPT) \
              ? gt->resolved_type->as.opt.base \
              : (payload.parts ? NULL : gt->resolved_type); \
          RAE_GROW1(opt_entries, opt_entry_count, opt_entry_cap); \
          opt_entries[opt_entry_count].type = gt; \
          opt_entries[opt_entry_count].payload = payload; \
          opt_entries[opt_entry_count].optm = optm; \
          opt_entries[opt_entry_count].needs_drop = type_needs_cascade_drop(ctx, module, &payload, 0); \
          opt_entries[opt_entry_count].needs_copy = type_needs_deep_copy(ctx, module, &payload, 0); \
          opt_entry_count++; \
        } \
      } \
    } \
  } while (0)
  for (size_t i = 0; i < ctx->generic_type_count; i++) TRY_ADD_OPT(ctx->generic_types[i]);
  // #960: the `opt E` an enumFromName call yields (including `opt Int` for a
  // non-enum instantiation), demanded by discovery.
  for (size_t i = 0; i < ctx->demanded_opt_type_count; i++) TRY_ADD_OPT(ctx->demanded_opt_types[i]);
  // Struct FIELDS: a struct-rep opt field (e.g. `Player { nowPlaying: opt Track }`)
  // reaches the field-drop/copy sites which call rae_drop_/rae_deep_copy_<optT>,
  // but the field type isn't necessarily a standalone generic_types entry.
  // Scan non-generic struct fields, and generic-instance struct fields (with
  // their concrete args substituted).
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
    const AstDecl* d = ctx->all_decls[i];
    if (d->kind != AST_DECL_TYPE || d->as.type_decl.generic_params) continue;
    if (has_property(d->as.type_decl.properties, "c_struct")) continue;
    for (const AstTypeField* f = d->as.type_decl.fields; f; f = f->next)
      if (f->type && f->type->is_opt) TRY_ADD_OPT(f->type);
  }
  for (size_t i = 0; i < ctx->generic_type_count; i++) {
    const AstTypeRef* gt = ctx->generic_types[i];
    if (!gt || gt->is_opt || gt->is_view || gt->is_mod || !gt->generic_args) continue;
    Str gb = get_base_type_name(gt);
    const AstDecl* td = NULL;
    for (size_t k = 0; k < ctx->all_decl_count; k++) {
      const AstDecl* dd = ctx->all_decls[k];
      if (dd->kind == AST_DECL_TYPE && !dd->as.type_decl.specialization_args
          && str_eq(dd->as.type_decl.name, gb)) { td = dd; break; }
    }
    if (!td || !td->as.type_decl.generic_params) continue;
    for (const AstTypeField* f = td->as.type_decl.fields; f; f = f->next) {
      if (!f->type) continue;
      AstTypeRef* sub = substitute_type_ref(ctx, td->as.type_decl.generic_params,
                                            gt->generic_args, f->type);
      if (sub && sub->is_opt) TRY_ADD_OPT(sub);
    }
  }
  // Non-generic function signatures (concrete opt return/param types).
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
    const AstDecl* d = ctx->all_decls[i];
    if (d->kind != AST_DECL_FUNC || d->as.func_decl.generic_params) continue;
    const AstFuncDecl* fd = &d->as.func_decl;
    if (fd->returns && fd->returns->type && fd->returns->type->is_opt)
      TRY_ADD_OPT(fd->returns->type);
    for (const AstParam* p = fd->params; p; p = p->next)
      if (p->type && p->type->is_opt) TRY_ADD_OPT(p->type);
  }
  // Specialized generic-function signatures (substituted opt return/params) —
  // e.g. `List(Track).get()` -> `opt Track`.
  for (size_t i = 0; i < ctx->specialized_func_count; i++) {
    const AstFuncDecl* fd = ctx->specialized_funcs[i].decl;
    const AstTypeRef* cargs = ctx->specialized_funcs[i].concrete_args;
    if (!fd) continue;
    const AstIdentifierPart* gps = fd->generic_params;
    if (!gps && fd->generic_template && fd->generic_template->kind == AST_DECL_FUNC)
      gps = fd->generic_template->as.func_decl.generic_params;
    if (fd->returns && fd->returns->type && fd->returns->type->is_opt) {
      AstTypeRef* sub = substitute_type_ref(ctx, gps, cargs, fd->returns->type);
      if (sub && sub->is_opt) TRY_ADD_OPT(sub);
    }
    for (const AstParam* p = fd->params; p; p = p->next) {
      if (p->type && p->type->is_opt) {
        AstTypeRef* sub = substitute_type_ref(ctx, gps, cargs, p->type);
        if (sub && sub->is_opt) TRY_ADD_OPT(sub);
      }
    }
  }
  #undef TRY_ADD_OPT
  for (size_t i = 0; i < opt_entry_count; i++) {
    if (opt_entries[i].needs_drop)
      fprintf(out, "RAE_UNUSED static void rae_drop_%s(%s* o);\n",
              opt_entries[i].optm, opt_entries[i].optm);
    if (opt_entries[i].needs_copy)
      fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src);\n",
              opt_entries[i].optm, opt_entries[i].optm, opt_entries[i].optm);
    // An `opt List(T)` (etc.) drop body calls the CONTAINER's own drop
    // (`rae_core_List_drop_...`), which is a generic-function specialization
    // whose forward declaration lives in a LATER block. Emit it here too, so
    // the opt-drop body — which is emitted before that block — has a
    // declaration in scope instead of an implicit one (a C error, and a
    // `static` redeclaration clash with the real forward decl). The extra
    // forward decl is a harmless duplicate. (`if let row: List(Int) =
    // nested.copyAt(index: 0)` over a List(List(Int)) tripped this.)
    if (opt_entries[i].needs_drop) {
      OptHelperEntry* e = &opt_entries[i];
      Str pbase = get_base_type_name(&e->payload);
      if (is_drop_target_type(&e->payload) && e->payload.generic_args) {
        CFuncContext octx = {0}; octx.compiler_ctx = ctx; octx.module = module;
        const AstFuncDecl* drop_fd = find_drop_overload_for(&octx, pbase);
        if (drop_fd) {
          register_function_specialization(ctx, drop_fd, e->payload.generic_args);
          const char* fn = rae_mangle_specialized_function(ctx, drop_fd, e->payload.generic_args);
          const char* pm = rae_mangle_type_specialized(ctx, NULL, NULL, &e->payload);
          fprintf(out, "RAE_UNUSED static void %s(%s* this);\n", fn, pm);
        }
      }
    }
  }
  if (opt_entry_count > 0) fprintf(out, "\n");

  progress_work(EMIT_STAGE_DISCOVER_HI, EMIT_STAGE_REDISCOVER_LO, 1, 3);
  // #703: value-equality (`is`) for value-comparable structs. Forward-declare
  // all of them first (a nested field may reference a struct defined later),
  // then define. `a is b` / `a is not b` lower to rae_eq_<T> in c_expr.c.
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_TYPE || d->as.type_decl.generic_params) continue;
      if (has_property(d->as.type_decl.properties, "c_struct")) continue;
      const AstTypeDecl* td = &d->as.type_decl;
      if (earlier_same_named_type(ctx, i, td->name)) continue;
      if (!rae_struct_value_comparable(module, td)) continue;
      const char* m = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = td->name}});
      fprintf(out, "RAE_UNUSED static rae_Bool rae_eq_%s(%s a, %s b);\n", m, m, m);
  }
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_TYPE || d->as.type_decl.generic_params) continue;
      if (has_property(d->as.type_decl.properties, "c_struct")) continue;
      const AstTypeDecl* td = &d->as.type_decl;
      if (earlier_same_named_type(ctx, i, td->name)) continue;
      if (!rae_struct_value_comparable(module, td)) continue;
      const char* m = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = td->name}});
      fprintf(out, "RAE_UNUSED static rae_Bool rae_eq_%s(%s a, %s b) {\n  return (rae_Bool)(", m, m, m);
      bool efirst = true;
      for (const AstTypeField* f = td->fields; f; f = f->next) {
          Str fbase = get_base_type_name(f->type);
          int nl = (int)f->name.len; const char* nd = f->name.data;
          if (!efirst) fprintf(out, " && ");
          efirst = false;
          if (str_eq_cstr(fbase, "String")) {
              fprintf(out, "rae_ext_rae_str_eq(a.%.*s, b.%.*s)", nl, nd, nl, nd);
          } else if (!is_primitive_type(fbase) && !str_eq_cstr(fbase, "Bool")
                     && !str_eq_cstr(fbase, "Char") && !str_eq_cstr(fbase, "Char32")
                     && !find_enum_decl(NULL, module, fbase)) {
              // nested value-comparable struct
              const char* fm = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = fbase}});
              fprintf(out, "rae_eq_%s(a.%.*s, b.%.*s)", fm, nl, nd, nl, nd);
          } else {
              // scalar / bool / char / enum -> plain ==
              fprintf(out, "a.%.*s == b.%.*s", nl, nd, nl, nd);
          }
      }
      if (efirst) fprintf(out, "1");   // empty struct: always equal
      fprintf(out, ");\n}\n\n");
  }

  // #961: `T.default()` for a non-generic user struct — every field its
  // DECLARED default (`value: Bool = true`, `tint: RgbaColor = RgbaColor {...}`)
  // or, for a nested user struct without one, that struct's own default;
  // everything else zero / empty / first enum case / none. Forward-declared
  // first so nesting order does not matter, like the JSON helpers below.
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_TYPE || d->as.type_decl.generic_params) continue;
      if (has_property(d->as.type_decl.properties, "c_struct")) continue;
      const AstTypeDecl* td = &d->as.type_decl;
      if (earlier_same_named_type(ctx, i, td->name)) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = td->name}});
      fprintf(out, "RAE_UNUSED static %s rae_default_%s_(void);\n", mangled, mangled);
  }
  fprintf(out, "\n");
  // Their definitions come after the module globals (below): a field default
  // may name a module const (`daySeconds: Float = clockDaySeconds`), whose
  // `rae_g_` global must be declared before it is read.

  // Every struct that gets generated helpers: each non-generic user struct and
  // each concrete generic instantiation (Pair(String), ...), fields substituted
  // (c_struct_shapes.c). The toJson / fromJson, toString and equals loops below
  // all walk this one list.
  StructShape* shapes = NULL;
  size_t shape_count = collect_struct_shapes(ctx, &shapes);

  // The number writer the toJson bodies call, defined with the JsonScan wrappers (row 19)
  fprintf(out, "RAE_UNUSED static void rae_jout_number(rae_JsonOut* out, double value, int single);\n");
  // #768: forward-declare every toJson/fromJson first, so a nested-struct or
  // List(struct) field can call a child serializer defined later in the file
  // (e.g. Rect.toJson -> Vec2.toJson, Children.toJson -> EntityId.toJson).
  for (size_t si = 0; si < shape_count; si++) {
      const char* mangled = shapes[si].mangled;
      fprintf(out, "RAE_UNUSED static rae_String rae_toJson_%s_(%s* this);\n", mangled, mangled);
      fprintf(out, "RAE_UNUSED static %s rae_fromJson_%s_(rae_String json);\n", mangled, mangled);
      fprintf(out, "RAE_UNUSED static %s rae_fromJsonAt_%s_(rae_String* json, int64_t object);\n", mangled, mangled);
  }
  fprintf(out, "\n");

  // Generate toJson/fromJson for non-generic user struct types. Emitted into a
  // buffer first: a field renamed for C (c_names.c, `short` -> `short__kw`)
  // is the C member in `this->short__kw` but must stay `"short"` as a JSON
  // key, and c_restore_names_in_literals puts the Rae spelling back inside
  // the string literals only.
  FILE* json_block_out = out;
  char* json_block_buf = NULL; size_t json_block_len = 0;
  out = open_memstream(&json_block_buf, &json_block_len);
  if (!out) out = json_block_out;
  for (size_t si = 0; si < shape_count; si++) {
      const AstTypeDecl* td = &shapes[si].decl;
      const char* mangled = shapes[si].mangled;

      // toJson: rae_String rae_toJson_TYPE_(TYPE* this), written into a
      // rae_JsonOut that starts on the stack and grows on the heap, so a JSON
      // text of any length fits (#768's nested structs and long lists).
      fprintf(out, "RAE_UNUSED static rae_String rae_toJson_%s_(%s* this) {\n", mangled, mangled);
      fprintf(out, "  rae_JsonOut __out; rae_jout_init(&__out);\n");
      fprintf(out, "  rae_jout_text(&__out, \"{\");\n");
      bool first = true;
      for (const AstTypeField* f = td->fields; f; f = f->next) {
          if (!first) fprintf(out, "  rae_jout_text(&__out, \", \");\n");
          first = false;
          Str base = get_base_type_name(f->type);
          if (f->type && f->type->is_opt) {
              // #651: a value-opt field is `struct rae_opt_<T> { has; value; }`
              // (except `opt Any`, still RaeAny). Serialize `value` per concrete
              // type when `has`, else JSON null. `opt Any` / aggregate payloads
              // that have no scalar spelling stay null (as before).
              CFuncContext _jctx = {0}; _jctx.compiler_ctx = ctx; _jctx.module = module;
              bool opt_struct = !f->type->is_view && !f->type->is_mod
                  && rae_opt_is_struct_rep(f->type);
              int nl = (int)f->name.len; const char* nd = f->name.data;
              if (opt_struct && str_eq_cstr(base, "String")) {
                  fprintf(out, "  if (this->%.*s.has) { rae_jout_text(&__out, \"\\\"%.*s\\\": \"); rae_jscan_put_string(&__out, this->%.*s.value); }\n",
                      nl, nd, nl, nd, nl, nd);
                  fprintf(out, "  else rae_jout_text(&__out, \"\\\"%.*s\\\": null\");\n", nl, nd);
              } else if (opt_struct && (str_eq_cstr(base, "Int64") || str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int32"))) {
                  fprintf(out, "  if (this->%.*s.has) rae_jout_printf(&__out, \"\\\"%.*s\\\": %%lld\", (long long)this->%.*s.value);\n", nl, nd, nl, nd, nl, nd);
                  fprintf(out, "  else rae_jout_text(&__out, \"\\\"%.*s\\\": null\");\n", nl, nd);
              } else if (opt_struct && (str_eq_cstr(base, "Float64") || str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32"))) {
                  fprintf(out, "  if (this->%.*s.has) { rae_jout_text(&__out, \"\\\"%.*s\\\": \"); rae_jout_number(&__out, (double)this->%.*s.value, %d); }\n", nl, nd, nl, nd, nl, nd, str_eq_cstr(base, "Float64") ? 0 : 1);
                  fprintf(out, "  else rae_jout_text(&__out, \"\\\"%.*s\\\": null\");\n", nl, nd);
              } else if (opt_struct && str_eq_cstr(base, "Bool")) {
                  fprintf(out, "  if (this->%.*s.has) rae_jout_printf(&__out, \"\\\"%.*s\\\": %%s\", this->%.*s.value ? \"true\" : \"false\");\n", nl, nd, nl, nd, nl, nd);
                  fprintf(out, "  else rae_jout_text(&__out, \"\\\"%.*s\\\": null\");\n", nl, nd);
              } else {
                  // opt Any / opt <aggregate/enum/char> — no scalar JSON form.
                  fprintf(out, "  rae_jout_text(&__out, \"\\\"%.*s\\\": null\");\n", nl, nd);
              }
          } else if (str_eq_cstr(base, "String")) {
              // Escaped by lib/core/JsonScan.rae when it holds a quote, a
              // backslash or a control character, so fromJson reads it back.
              fprintf(out, "  rae_jout_text(&__out, \"\\\"%.*s\\\": \"); rae_jscan_put_string(&__out, this->%.*s);\n",
                  (int)f->name.len, f->name.data, (int)f->name.len, f->name.data);
          } else if (str_eq_cstr(base, "Int64") || str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int32")) {
              fprintf(out, "  rae_jout_printf(&__out, \"\\\"%.*s\\\": %%lld\", (long long)this->%.*s);\n",
                  (int)f->name.len, f->name.data, (int)f->name.len, f->name.data);
          } else if (str_eq_cstr(base, "Float64") || str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")) {
              fprintf(out, "  rae_jout_text(&__out, \"\\\"%.*s\\\": \"); rae_jout_number(&__out, (double)this->%.*s, %d);\n",
                  (int)f->name.len, f->name.data, (int)f->name.len, f->name.data, str_eq_cstr(base, "Float64") ? 0 : 1);
          } else if (str_eq_cstr(base, "Bool")) {
              fprintf(out, "  rae_jout_printf(&__out, \"\\\"%.*s\\\": %%s\", this->%.*s ? \"true\" : \"false\");\n",
                  (int)f->name.len, f->name.data, (int)f->name.len, f->name.data);
          } else if (find_enum_decl(NULL, module, base)) {
              // #767: an enum field serializes as its member NAME string, so
              // fromJson can round-trip it (was the "...": placeholder below).
              fprintf(out, "  { rae_String __e = rae_enum_toString_%.*s((int64_t)this->%.*s); rae_jout_printf(&__out, \"\\\"%.*s\\\": \\\"%%.*s\\\"\", (int)__e.len, (char*)__e.data); }\n",
                  (int)base.len, base.data, (int)f->name.len, f->name.data, (int)f->name.len, f->name.data);
          } else if (rae_json_struct_mangled_type(ctx, module, f->type)) {
              // #768: a NESTED user-struct field recurses through its own
              // generated toJson, embedding the child object. Makes aggregate
              // components (Rect{Vec2}, Shape{Color}, ...) valid, round-trippable
              // JSON instead of the old `...` placeholder.
              const char* fm = rae_json_struct_mangled_type(ctx, module, f->type);
              fprintf(out, "  { rae_String __j = rae_toJson_%s_(&this->%.*s); rae_jout_text(&__out, \"\\\"%.*s\\\": \"); rae_jout_put(&__out, (const char*)__j.data, __j.len); }\n",
                  fm, (int)f->name.len, f->name.data, (int)f->name.len, f->name.data);
          } else if (str_eq_cstr(base, "List") && f->type->generic_args) {
              // #768: a List(T) field serializes as a JSON array. Element T may be
              // a user struct (Children.ids: List(EntityId)) or a scalar; each is
              // written per-element, so the hierarchy and other list components
              // round-trip instead of the old `...`.
              const AstTypeRef* elem = f->type->generic_args;
              Str eb = get_base_type_name(elem);
              int nl = (int)f->name.len; const char* nd = f->name.data;
              const char* esm = rae_json_struct_mangled_type(ctx, module, elem);
              bool eInt = str_eq_cstr(eb, "Int") || str_eq_cstr(eb, "Int64") || str_eq_cstr(eb, "Int32")
                  || find_enum_decl(NULL, module, eb);
              bool eFloat = str_eq_cstr(eb, "Float64") || str_eq_cstr(eb, "Float") || str_eq_cstr(eb, "Float32");
              bool eBool = str_eq_cstr(eb, "Bool");
              bool eString = str_eq_cstr(eb, "String");
              if (!esm && !eInt && !eFloat && !eBool && !eString) {
                  // A List of a c_struct / opaque element (e.g. a WGPU* binding
                  // struct) is runtime state with no JSON form. Emit null rather
                  // than mis-mangle the element type — #764 surfaced this on a
                  // List(WGPUPassTimestampWrites) field getting an auto toJson.
                  fprintf(out, "  rae_jout_text(&__out, \"\\\"%.*s\\\": null\");\n", nl, nd);
              } else {
              const char* em = rae_mangle_type_specialized(ctx, NULL, NULL, elem);
              fprintf(out, "  rae_jout_text(&__out, \"\\\"%.*s\\\": [\");\n", nl, nd);
              fprintf(out, "  for (int64_t __k = 0; __k < this->%.*s.length; __k++) {\n", nl, nd);
              fprintf(out, "    if (__k) rae_jout_text(&__out, \", \");\n");
              if (elem->is_opt) {
                  // an optional element: its value, or null
                  AstTypeRef payload = *elem;
                  payload.is_opt = false; payload.next = NULL; payload.resolved_type = NULL;
                  const char* pm = rae_mangle_type_specialized(ctx, NULL, NULL, &payload);
                  fprintf(out, "    %s __o; rae_ext_rae_buf_get(this->%.*s.data, __k, sizeof(%s), &__o);\n", em, nl, nd, em);
                  fprintf(out, "    if (!__o.has) { rae_jout_text(&__out, \"null\"); continue; }\n");
                  fprintf(out, "    %s __e = __o.value;\n", pm);
              } else {
                  fprintf(out, "    %s __e; rae_ext_rae_buf_get(this->%.*s.data, __k, sizeof(%s), &__e);\n", em, nl, nd, em);
              }
              if (esm) {
                  fprintf(out, "    { rae_String __ej = rae_toJson_%s_(&__e); rae_jout_put(&__out, (const char*)__ej.data, __ej.len); }\n", esm);
              } else if (eString) {
                  fprintf(out, "    rae_jscan_put_string(&__out, __e);\n");
              } else if (eFloat) {
                  fprintf(out, "    rae_jout_number(&__out, (double)__e, %d);\n", str_eq_cstr(eb, "Float64") ? 0 : 1);
              } else if (eBool) {
                  fprintf(out, "    rae_jout_printf(&__out, \"%%s\", __e ? \"true\" : \"false\");\n");
              } else {
                  // Int and enum ordinals both write as a number.
                  fprintf(out, "    rae_jout_printf(&__out, \"%%lld\", (long long)__e);\n");
              }
              fprintf(out, "  }\n");
              fprintf(out, "  rae_jout_text(&__out, \"]\");\n");
              }
          } else {
              fprintf(out, "  rae_jout_text(&__out, \"\\\"%.*s\\\": ...\");\n",
                  (int)f->name.len, f->name.data);
          }
      }
      fprintf(out, "  rae_jout_text(&__out, \"}\");\n");
      fprintf(out, "  return rae_jout_finish(&__out);\n}\n\n");

      // fromJson: TYPE rae_fromJson_TYPE_(rae_String json) reads the object
      // at the start of the text; rae_fromJsonAt_ reads the object at a
      // position, which is how a nested struct or a list element is read in
      // place (docs/runtime-c-audit.md row 5: the readers are
      // lib/core/JsonScan.rae). A key looks only at the object's own members;
      // an absent key leaves the field at its zero value.
      fprintf(out, "RAE_UNUSED static %s rae_fromJson_%s_(rae_String json) {\n", mangled, mangled);
      fprintf(out, "  return rae_fromJsonAt_%s_(&json, rae_jscan_skip(&json, 0));\n}\n\n", mangled);
      fprintf(out, "RAE_UNUSED static %s rae_fromJsonAt_%s_(rae_String* json, int64_t object) {\n", mangled, mangled);
      fprintf(out, "  %s __r = {0}; int64_t __v = -1, __from = -1; (void)__v; (void)__from;\n", mangled);
      for (const AstTypeField* f = td->fields; f; f = f->next) {
          Str base = get_base_type_name(f->type);
          int nl = (int)f->name.len; const char* nd = f->name.data;
          bool is_int = str_eq_cstr(base, "Int64") || str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int32");
          bool is_float = str_eq_cstr(base, "Float64") || str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32");
          // The member's key is a string literal, so a field renamed for C
          // gets its Rae spelling back (c_restore_names_in_literals) — and its
          // length is `sizeof` of that literal, not of the C name. The next
          // search starts after the member just found (jsonScanMember).
          char lookup[512];
          snprintf(lookup, sizeof lookup,
                   "  __v = rae_jscan_member(json, object, __from, \"%.*s\", sizeof(\"%.*s\") - 1);%s\n",
                   nl, nd, nl, nd, f->next ? " if (__v >= 0) __from = rae_jscan_after(json, __v);" : "");
          if (f->type && f->type->is_opt) {
              // #651: parse into `struct rae_opt_<T>{ has, value }`. A present,
              // non-null key -> has=1 + decoded value; absent/null -> stays {0}
              // (none). `opt Any` / aggregate payloads have no scalar decoder so
              // stay none.
              CFuncContext _jctx = {0}; _jctx.compiler_ctx = ctx; _jctx.module = module;
              bool opt_struct = !f->type->is_view && !f->type->is_mod
                  && rae_opt_is_struct_rep(f->type);
              const char* reader = NULL;
              if (opt_struct) {
                  if (str_eq_cstr(base, "String")) reader = "rae_jscan_string";
                  else if (is_int) reader = "rae_jscan_int";
                  else if (is_float) reader = "rae_jscan_float";
                  else if (str_eq_cstr(base, "Bool")) reader = "rae_jscan_bool";
              }
              if (reader) {
                  fputs(lookup, out);
                  fprintf(out, "  __r.%.*s.has = !rae_jscan_is_null(json, __v); if (__r.%.*s.has) __r.%.*s.value = %s(json, __v);\n",
                      nl, nd, nl, nd, nl, nd, reader);
              }
          } else if (str_eq_cstr(base, "String")) {
              fputs(lookup, out);
              fprintf(out, "  if (__v >= 0) __r.%.*s = rae_jscan_string(json, __v);\n", nl, nd);
          } else if (is_int) {
              fputs(lookup, out);
              fprintf(out, "  if (__v >= 0) __r.%.*s = rae_jscan_int(json, __v);\n", nl, nd);
          } else if (is_float) {
              fputs(lookup, out);
              fprintf(out, "  if (__v >= 0) __r.%.*s = rae_jscan_float(json, __v);\n", nl, nd);
          } else if (str_eq_cstr(base, "Bool")) {
              fputs(lookup, out);
              fprintf(out, "  if (__v >= 0) __r.%.*s = rae_jscan_bool(json, __v);\n", nl, nd);
          } else if (find_enum_decl(NULL, module, base)) {
              // #767: parse the member name string toJson wrote back to its
              // ordinal, freeing the decoded name.
              fputs(lookup, out);
              fprintf(out, "  if (__v >= 0) { rae_String __s = rae_jscan_string(json, __v); __r.%.*s = rae_enum_fromString_%.*s(__s); rae_ext_rae_str_free(__s); }\n",
                  nl, nd, (int)base.len, base.data);
          } else if (rae_json_struct_mangled_type(ctx, module, f->type)) {
              // #768: a nested user-struct field is read in place by its own
              // fromJsonAt (which answers zero values for a non-object).
              const char* fm = rae_json_struct_mangled_type(ctx, module, f->type);
              fputs(lookup, out);
              fprintf(out, "  if (__v >= 0) __r.%.*s = rae_fromJsonAt_%s_(json, __v);\n", nl, nd, fm);
          } else if (str_eq_cstr(base, "List") && f->type->generic_args) {
              // #768: rebuild a List(T) field from its JSON array — count the
              // elements, allocate the backing buffer, then read each element
              // in place (struct via its fromJsonAt, else scalar).
              const AstTypeRef* elem = f->type->generic_args;
              Str eb = get_base_type_name(elem);
              const char* esm = rae_json_struct_mangled_type(ctx, module, elem);
              bool eInt = str_eq_cstr(eb, "Int") || str_eq_cstr(eb, "Int64") || str_eq_cstr(eb, "Int32")
                  || find_enum_decl(NULL, module, eb);
              bool eFloat = str_eq_cstr(eb, "Float64") || str_eq_cstr(eb, "Float") || str_eq_cstr(eb, "Float32");
              bool eBool = str_eq_cstr(eb, "Bool");
              bool eString = str_eq_cstr(eb, "String");
              if (!esm && !eInt && !eFloat && !eBool && !eString) {
                  // List of a c_struct / opaque element — no JSON form; skip (the
                  // toJson side wrote null). See the toJson branch note (#764).
              } else {
              const char* em = rae_mangle_type_specialized(ctx, NULL, NULL, elem);
              fputs(lookup, out);
              fprintf(out, "  { int64_t __n = rae_jscan_count(json, __v); int64_t __cap = __n > 0 ? __n : 1;\n");
              fprintf(out, "    __r.%.*s.data = rae_ext_rae_buf_alloc(__cap, sizeof(%s)); __r.%.*s.cap = __cap; __r.%.*s.length = __n;\n", nl, nd, em, nl, nd, nl, nd);
              fprintf(out, "    int64_t __it = rae_jscan_first(json, __v);\n");
              fprintf(out, "    for (int64_t __k = 0; __k < __n; __k++, __it = rae_jscan_next(json, __it)) {\n");
              AstTypeRef payload = *elem;
              payload.is_opt = false; payload.next = NULL; payload.resolved_type = NULL;
              const char* pm = elem->is_opt ? rae_mangle_type_specialized(ctx, NULL, NULL, &payload) : em;
              fprintf(out, "      %s __ev = {0};\n", pm);
              // an optional element is read when it is not null
              if (elem->is_opt) fprintf(out, "      bool __has = !rae_jscan_is_null(json, __it);\n      if (__has) {\n");
              if (esm) {
                  fprintf(out, "      __ev = rae_fromJsonAt_%s_(json, __it);\n", esm);
              } else if (eFloat) {
                  fprintf(out, "      __ev = (%s)rae_jscan_float(json, __it);\n", pm);
              } else if (eBool) {
                  fprintf(out, "      __ev = rae_jscan_bool(json, __it);\n");
              } else if (eString) {
                  fprintf(out, "      __ev = rae_jscan_string(json, __it);\n");
              } else {
                  fprintf(out, "      __ev = (%s)rae_jscan_int(json, __it);\n", pm);
              }
              if (elem->is_opt) {
                  fprintf(out, "      }\n      %s __ov = { .has = __has, .value = __ev };\n", em);
                  fprintf(out, "      rae_ext_rae_buf_set(__r.%.*s.data, __k, sizeof(%s), &__ov);\n", nl, nd, em);
              } else
              fprintf(out, "      rae_ext_rae_buf_set(__r.%.*s.data, __k, sizeof(%s), &__ev);\n", nl, nd, em);
              fprintf(out, "    }\n  }\n");
              }
          }
      }
      fprintf(out, "  return __r;\n}\n\n");
  }
  if (out != json_block_out) {
    fclose(out);
    out = json_block_out;
    c_restore_names_in_literals(json_block_buf, json_block_len, out);
    free(json_block_buf);
  }
  // toBinary / fromBinary for the struct types the program uses them on
  // (c_binary.c, docs/wasm-interfaces.md §2).
  // A WASM module export's struct / List / opt / enum values are encoded too.
  wasm_module_exports_register(ctx);
  binary_emit_helpers(ctx, out);
  // A WASM module's typed host imports: the extern wrappers' prototypes,
  // before any body calls them (their bodies come with the exports).
  if (g_wasm_module_exports && *g_wasm_module_exports) wasm_module_imports_prototypes(ctx, out);

  progress_work(EMIT_STAGE_DISCOVER_HI, EMIT_STAGE_REDISCOVER_LO, 2, 3);
  // Generate rae_to_str_TYPE_ for non-c_struct user types so interpolation
  // (`"{p}"`) and `.toString()` print the value in Rae's own literal
  // spelling: `Point { x: 10, y: 20 }`. The _Generic-based rae_ext_rae_str
  // macro can't be extended for user types, so we emit a per-type function
  // and switch call sites to call it directly when the arg type is a user
  // struct. (rae_value_to_str_expr, defined above the backend entry, is the
  // ONE formatter every generated toString and every interpolation site
  // uses for a value of a given type.)
  // Emit forward declarations first so structs can reference each other
  // regardless of source order.
  for (size_t si = 0; si < shape_count; si++) {
      const char* mangled = shapes[si].mangled;
      fprintf(out, "RAE_UNUSED static rae_String rae_to_str_%s_(const %s* this);\n", mangled, mangled);
  }
  // toString for every List(T) instantiation: `[a, b, c]`, each element
  // through its own formatter (rae_value_to_str_expr), recursively — a
  // List(Pair) prints its structs, a List(opt Int) its `none`s, a
  // List(List(Int)) its inner lists. Forward-declared first (a struct's
  // toString may reference a list's and vice versa).
  for (size_t i = 0; i < ctx->generic_type_count; i++) {
      const AstTypeRef* gt = ctx->generic_types[i];
      if (!gt || !gt->parts || gt->is_opt || gt->is_view || gt->is_mod) continue;
      if (!str_eq_cstr(get_base_type_name(gt), "List") || !gt->generic_args) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
      if (!mangled) continue;
      fprintf(out, "RAE_UNUSED static rae_String rae_to_str_%s_(const %s* this);\n", mangled, mangled);
      fprintf(out, "RAE_UNUSED static rae_String rae_log_text_%s_(const %s* this);\n", mangled, mangled);
  }
  emit_map_helper_declarations(ctx, out);
  CArrayHelpers value_arrays = {0};
  c_collect_array_helpers(ctx, module, &value_arrays, false);
  c_emit_array_value_declarations(ctx, &value_arrays, out);
  fprintf(out, "\n");
  for (size_t si = 0; si < shape_count; si++) {
      const AstTypeDecl* td = &shapes[si].decl;
      const char* mangled = shapes[si].mangled;

      // The literal spelling: `Pair { x: 1, y: 2, kind: large }` — the declared
      // type name, every field `name: value` in declaration order, each value
      // through the ONE formatter (rae_value_to_str_expr, nested: a String
      // is quoted, an enum is its member name, a struct / List / opt recurses).
      fprintf(out, "RAE_UNUSED static rae_String rae_to_str_%s_(const %s* this) {\n", mangled, mangled);
      Str written = type_written_name(td->name);  // `Point`, not its internal `Point__in_<module>`
      fprintf(out, "  rae_String __out = (rae_String){(uint8_t*)\"%.*s {\", %d};\n",
          (int)written.len, written.data, (int)written.len + 2);
      bool first = true;
      for (const AstTypeField* f = td->fields; f; f = f->next) {
          int nl = (int)f->name.len; const char* nd = f->name.data;
          Str shown = rae_source_name(f->name);  // `short`, not its C name `short__kw`
          fprintf(out, "  __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\"%s%.*s: \", %d});\n",
              first ? " " : ", ", (int)shown.len, shown.data, (int)shown.len + (first ? 3 : 4));
          first = false;
          char fexpr[512]; snprintf(fexpr, sizeof fexpr, "this->%.*s", nl, nd);
          fprintf(out, "  __out = rae_ext_rae_str_concat(__out, ");
          rae_value_to_str_expr(ctx, module, f->type, fexpr, true, out);
          fprintf(out, ");\n");
      }
      fprintf(out, "  __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\" }\", 2});\n");
      fprintf(out, "  return __out;\n}\n\n");
  }

  // (List(T) toString definitions follow; their forward declarations sit with
  // the struct ones above, since either may call the other.)
  fprintf(out, "\n");
  {
    const char** done = malloc(sizeof(char*) * (ctx->generic_type_count + 1)); size_t done_count = 0;
    for (size_t i = 0; i < ctx->generic_type_count; i++) {
      const AstTypeRef* gt = ctx->generic_types[i];
      if (!gt || !gt->parts || gt->is_opt || gt->is_view || gt->is_mod) continue;
      if (!str_eq_cstr(get_base_type_name(gt), "List") || !gt->generic_args) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
      if (!mangled) continue;
      bool dup = false;
      for (size_t k = 0; k < done_count; k++) if (strcmp(done[k], mangled) == 0) { dup = true; break; }
      if (dup) continue;
      done[done_count++] = mangled;
      AstTypeRef elem = *gt->generic_args; elem.next = NULL;
      fprintf(out, "RAE_UNUSED static rae_String rae_to_str_%s_(const %s* this) {\n", mangled, mangled);
      fprintf(out, "  rae_String __out = (rae_String){(uint8_t*)\"[\", 1};\n");
      fprintf(out, "  for (int64_t __i = 0; __i < this->length; __i++) {\n");
      fprintf(out, "    if (__i > 0) __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\", \", 2});\n");
      fprintf(out, "    __out = rae_ext_rae_str_concat(__out, ");
      rae_value_to_str_expr(ctx, module, &elem, "this->data[__i]", true, out);
      fprintf(out, ");\n  }\n");
      fprintf(out, "  return rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\"]\", 1});\n}\n\n");
      // What `log(list)` prints: every slot up to the capacity, the unused
      // ones as `none`, then the length and the capacity —
      // `{ #(1, 2, none), 2, 3 }`. Elements through the same formatter.
      fprintf(out, "RAE_UNUSED static rae_String rae_log_text_%s_(const %s* this) {\n", mangled, mangled);
      fprintf(out, "  rae_String __out = (rae_String){(uint8_t*)\"{ #(\", 4};\n");
      fprintf(out, "  for (int64_t __i = 0; __i < this->cap; __i++) {\n");
      fprintf(out, "    if (__i > 0) __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\", \", 2});\n");
      fprintf(out, "    if (__i >= this->length) { __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\"none\", 4}); continue; }\n");
      fprintf(out, "    __out = rae_ext_rae_str_concat(__out, ");
      rae_value_to_str_expr(ctx, module, &elem, "this->data[__i]", true, out);
      fprintf(out, ");\n  }\n");
      fprintf(out, "  __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\"), \", 3});\n");
      fprintf(out, "  __out = rae_ext_rae_str_concat(__out, rae_text_int64(this->length));\n");
      fprintf(out, "  __out = rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\", \", 2});\n");
      fprintf(out, "  __out = rae_ext_rae_str_concat(__out, rae_text_int64(this->cap));\n");
      fprintf(out, "  return rae_ext_rae_str_concat(__out, (rae_String){(uint8_t*)\" }\", 2});\n}\n\n");
    }
    free(done);
  }

  // equals(a:, b:) — the mirror of the toString block above: one
  // rae_eq_<T>_ per non-generic user struct and one per List(T)
  // instantiation, each field / element compared through the ONE rule
  // (rae_value_equals_expr), recursively. Forward declarations first, since
  // a struct's comparison may call a list's and vice versa.
  for (size_t si = 0; si < shape_count; si++) {
      const char* mangled = shapes[si].mangled;
      fprintf(out, "RAE_UNUSED static rae_Bool rae_eq_%s_(const %s* a, const %s* b);\n", mangled, mangled, mangled);
  }
  for (size_t i = 0; i < ctx->generic_type_count; i++) {
      const AstTypeRef* gt = ctx->generic_types[i];
      if (!gt || !gt->parts || gt->is_opt || gt->is_view || gt->is_mod) continue;
      if (!str_eq_cstr(get_base_type_name(gt), "List") || !gt->generic_args) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
      if (!mangled) continue;
      fprintf(out, "RAE_UNUSED static rae_Bool rae_eq_%s_(const %s* a, const %s* b);\n", mangled, mangled, mangled);
  }
  fprintf(out, "\n");
  for (size_t si = 0; si < shape_count; si++) {
      const AstTypeDecl* td = &shapes[si].decl;
      const char* mangled = shapes[si].mangled;
      fprintf(out, "RAE_UNUSED static rae_Bool rae_eq_%s_(const %s* a, const %s* b) {\n", mangled, mangled, mangled);
      for (const AstTypeField* f = td->fields; f; f = f->next) {
          if (!f->type) continue;
          int nl = (int)f->name.len; const char* nd = f->name.data;
          char ae[512], be[512];
          snprintf(ae, sizeof ae, "a->%.*s", nl, nd);
          snprintf(be, sizeof be, "b->%.*s", nl, nd);
          fprintf(out, "  if (!(");
          rae_value_equals_expr(ctx, module, f->type, ae, be, out);
          fprintf(out, ")) return 0;\n");
      }
      fprintf(out, "  return 1;\n}\n\n");
  }
  {
    const char** done = malloc(sizeof(char*) * (ctx->generic_type_count + 1)); size_t done_count = 0;
    for (size_t i = 0; i < ctx->generic_type_count; i++) {
      const AstTypeRef* gt = ctx->generic_types[i];
      if (!gt || !gt->parts || gt->is_opt || gt->is_view || gt->is_mod) continue;
      if (!str_eq_cstr(get_base_type_name(gt), "List") || !gt->generic_args) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
      if (!mangled) continue;
      bool dup = false;
      for (size_t k = 0; k < done_count; k++) if (strcmp(done[k], mangled) == 0) { dup = true; break; }
      if (dup) continue;
      done[done_count++] = mangled;
      AstTypeRef elem = *gt->generic_args; elem.next = NULL;
      fprintf(out, "RAE_UNUSED static rae_Bool rae_eq_%s_(const %s* a, const %s* b) {\n", mangled, mangled, mangled);
      fprintf(out, "  if (a->length != b->length) return 0;\n");
      fprintf(out, "  for (int64_t __i = 0; __i < a->length; __i++) {\n    if (!(");
      rae_value_equals_expr(ctx, module, &elem, "a->data[__i]", "b->data[__i]", out);
      fprintf(out, ")) return 0;\n  }\n  return 1;\n}\n\n");
    }
    free(done);
  }
  emit_map_helper_definitions(ctx, module, out);
  c_emit_array_values(ctx, module, &value_arrays, out);

  // Layer 5 (docs/scope-exit-dealloc.md) — synthesised per-struct
  // drop fns. For every non-generic user struct that transitively
  // owns heap (a field whose type is List / StringMap / IntMap, or
  // another heap-owning struct), emit
  //
  //   static void rae_drop_struct_<MangledType>(<MangledType>* this) {
  //     rae_drop_<field1_drop>(&this->field1);
  //     rae_drop_<field2_drop>(&this->field2);
  //     ...
  //   }
  //
  // c_stmt.c::emit_implicit_drops_for_body emits calls to these for
  // any heap-owning user-struct local at end of function body, so
  // dropping a UiWorld cascades through every ComponentTable, which
  // in turn drops its internal sparse + dense Lists.
  //
  // Scope deliberately limited to non-generic structs for now. The
  // generic-spec pass tripped the mangler on user struct types that
  // hadn't been touched elsewhere (JsonValue, AnimState, …); landing
  // that needs a separate refactor of how synthesised drops register
  // with the spec list. Container fields use the existing per-T
  // `drop(T)` from lib/core.rae, which already discovery-registers.
  typedef struct {
    const AstDecl* decl;
    const AstTypeRef* type_ref;  // non-NULL when this is a generic specialization
    const char* mangled;
  } StructDropEntry;
  size_t drop_entry_cap = 512;
  StructDropEntry* drop_entries = malloc(sizeof(StructDropEntry) * drop_entry_cap);
  size_t drop_entry_count = 0;
  // Pass A — non-generic user structs that transitively need cascade
  // drop. Uses the permissive predicate (includes String fields), so
  // string-only structs (e.g. SceneNode, StringMapEntry, Theme tokens
  // synthesised by parsers) also get a rae_drop_struct_<T> helper.
  // The synthesised body drops every owned heap field — Lists/Maps
  // via their generic drop overloads, Strings via rae_string_drop, and
  // nested user structs via recursion.
  //
  // Call-site gating: emit_implicit_drops_for_body only invokes this
  // for locals whose `local_struct_owns_heap` flag is set (struct
  // literal init or auto-init). Container extraction lets
  // (`let v: T = list.get(i)`) and bare-ident copies are flagged as
  // aliasing and skip the cascade — they keep their pre-Phase-3 leak
  // status. Function-call results are conservatively aliasing too;
  // callees that genuinely transfer ownership need to return into
  // a struct literal at the call site to trigger cascade today.
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
    const AstDecl* d = ctx->all_decls[i];
    if (d->kind != AST_DECL_TYPE) continue;
    if (d->as.type_decl.generic_params) continue;
    if (has_property(d->as.type_decl.properties, "c_struct")) continue;
    AstIdentifierPart* part = malloc(sizeof(AstIdentifierPart));
    *part = (AstIdentifierPart){.text = d->as.type_decl.name};
    AstTypeRef* tr = malloc(sizeof(AstTypeRef));
    *tr = (AstTypeRef){.parts = part};
    if (!type_needs_cascade_drop(ctx, module, tr, 0)) { free(tr); free(part); continue; }
    const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, tr);
    RAE_GROW1(drop_entries, drop_entry_count, drop_entry_cap);
    drop_entries[drop_entry_count++] = (StructDropEntry){.decl = d, .type_ref = tr, .mangled = mangled};
  }
  // Pass A' — concrete generic struct specializations from
  // ctx->generic_types[] (populated by discover_specializations_module).
  // Closes Stage 1's last gap: backend-dependent cleanup for valid
  // Rae code (the Live VM already cascades these via vm_drop.c since
  // commit 0a3023e; the C backend used to skip them, leaking the
  // inner heap on locals of type `Wrapper(String)` / `Pair(String,
  // List(String))` / etc.).
  //
  // Selection mirrors vm_drop's Pass 1b:
  //   * skip leaf containers (List/StringMap/IntMap/Buffer/Opt)
  //     — they have their own per-T drop overload mechanism that
  //     Pass C's field dispatch wires up.
  //   * skip c_struct
  //   * require the template to be a user generic struct
  //   * require the SUBSTITUTED fields to cascade (avoids emitting
  //     a helper for `Wrapper(Int)` whose only field is a primitive).
  //   * dedup by mangled name to handle duplicate AstTypeRef
  //     entries surfacing the same spec.
  //
  // `Box(T)` used to be on the skip list as if it were a stdlib leaf
  // container, but it isn't — there's no built-in Box and no per-T
  // `drop(Box(T))` overload. Treating it as a regular user struct
  // means `Box(String)` correctly gets a synthesised cascade drop.
  for (size_t gi = 0;
       gi < ctx->generic_type_count;
       gi++) {
    const AstTypeRef* gt = ctx->generic_types[gi];
    if (!gt || gt->is_view || gt->is_mod || gt->is_opt) continue;
    if (!gt->generic_args) continue;
    Str gb = get_base_type_name(gt);
    if (str_eq_cstr(gb, "List")
        || str_eq_cstr(gb, "StringMap")
        || str_eq_cstr(gb, "IntMap")
        || str_eq_cstr(gb, "Buffer")
        || str_eq_cstr(gb, "Opt")) continue;
    const AstDecl* tdecl = NULL;
    for (size_t k = 0; k < ctx->all_decl_count; k++) {
      const AstDecl* d = ctx->all_decls[k];
      if (d->kind != AST_DECL_TYPE) continue;
      if (d->as.type_decl.specialization_args) continue;
      if (!str_eq(d->as.type_decl.name, gb)) continue;
      tdecl = d;
      break;
    }
    if (!tdecl
        || !tdecl->as.type_decl.generic_params
        || has_property(tdecl->as.type_decl.properties, "c_struct")) continue;
    if (!type_needs_cascade_drop(ctx, module, (AstTypeRef*)gt, 0)) continue;
    const char* mangled =
        rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
    if (!mangled) continue;
    bool seen = false;
    for (size_t k = 0; k < drop_entry_count; k++) {
      if (drop_entries[k].mangled
          && strcmp(drop_entries[k].mangled, mangled) == 0) {
        seen = true; break;
      }
    }
    if (seen) continue;
    RAE_GROW1(drop_entries, drop_entry_count, drop_entry_cap);
    drop_entries[drop_entry_count++] = (StructDropEntry){
      .decl = tdecl, .type_ref = gt, .mangled = mangled,
    };
  }
  CArrayHelpers arrays = {0};
  c_collect_array_helpers(ctx, module, &arrays, true);
  c_emit_array_drop_declarations(ctx, &arrays, out);
  // Forward declarations — each struct drop AND each container-drop
  // we plan to call from the bodies. The container-drop forward
  // decls also register the specializations so the iterative spec-
  // emission pass later in this function actually emits the body.
  // Phase 3: we emit TWO drop variants per struct:
  //   rae_drop_struct_<T>       — full cascade (drops String fields too).
  //                               Used for struct-literal/auto-init locals
  //                               that uniquely own their heap.
  //   rae_drop_struct_<T>_alias — strict cascade (skips String fields,
  //                               keeps List/Map drops). Used for
  //                               call-result locals whose String fields
  //                               might alias the callee's storage.
  // The strict variant preserves the pre-Phase-3 leak/no-crash invariant
  // for call-result locals; the full variant closes the Phase 2
  // struct-literal-String leak. Nested-struct recursion stays in mode.
  for (size_t i = 0; i < drop_entry_count; i++) {
    fprintf(out, "RAE_UNUSED static void rae_drop_struct_%s(%s* this);\n",
            drop_entries[i].mangled, drop_entries[i].mangled);
    fprintf(out, "RAE_UNUSED static void rae_drop_struct_%s_alias(%s* this);\n",
            drop_entries[i].mangled, drop_entries[i].mangled);
    // #881: a user destructor `func drop(this: mod T)` is an ordinary
    // function whose prototype is emitted later with the others; the
    // synthesised struct drop calls it, so declare it here.
    if (!drop_entries[i].decl->as.type_decl.generic_params) {
      const AstFuncDecl* user_drop = find_user_drop_for(ctx, drop_entries[i].decl->as.type_decl.name);
      if (user_drop) {
        CFuncContext ptctx = {.compiler_ctx = ctx, .module = module};
        fprintf(out, "RAE_UNUSED static %s %s(", c_return_type(&ptctx, user_drop),
                rae_mangle_function(ctx, user_drop));
        emit_param_list(&ptctx, user_drop->params, out, false);
        fprintf(out, ");\n");
        // ... and the fields alone, released after an explicit `x.drop()`
        for (int is_alias = 0; is_alias < 2; is_alias++)
          fprintf(out, "RAE_UNUSED static void rae_drop_fields_%s%s(%s* this);\n",
                  drop_entries[i].mangled, is_alias ? "_alias" : "", drop_entries[i].mangled);
      }
    }
  }
  for (size_t i = 0; i < drop_entry_count; i++) {
    const StructDropEntry* e = &drop_entries[i];
    const AstIdentifierPart* gp = e->decl->as.type_decl.generic_params;
    const AstTypeRef* ga = (e->type_ref && gp) ? e->type_ref->generic_args : NULL;
    for (const AstTypeField* f = e->decl->as.type_decl.fields; f; f = f->next) {
      AstTypeRef* concrete = (gp && ga) ? substitute_type_ref(ctx, gp, ga, f->type) : f->type;
      if (!type_needs_cascade_drop(ctx, module, concrete, 0)) continue;
      if (concrete && concrete->is_opt) continue;
      Str fbase = get_base_type_name(concrete);
      // String fields go through the runtime helper rae_string_drop —
      // no forward decl needed for that path.
      if (str_eq_cstr(fbase, "String")) continue;
      const AstFuncDecl* drop_fd = NULL;
      for (size_t k = 0; k < ctx->all_decl_count; k++) {
        const AstDecl* dd = ctx->all_decls[k];
        if (dd->kind != AST_DECL_FUNC) continue;
        if (!str_eq_cstr(dd->as.func_decl.name, "drop")) continue;
        if (!dd->as.func_decl.generic_params) continue;
        const AstParam* first = dd->as.func_decl.params;
        if (!first || !first->type) continue;
        Str dp_base = get_base_type_name(first->type);
        if (str_eq(dp_base, fbase)) { drop_fd = &dd->as.func_decl; break; }
      }
      if (!drop_fd) continue;
      const AstTypeRef* elem_type = concrete->generic_args;
      if (!elem_type) continue;
      register_function_specialization(ctx, drop_fd, elem_type);
      const char* fn = rae_mangle_specialized_function(ctx, drop_fd, elem_type);
      const char* container_mangled = rae_mangle_type_specialized(ctx, NULL, NULL, concrete);
      fprintf(out, "RAE_UNUSED static void %s(%s* this);\n", fn, container_mangled);
    }
  }
  c_emit_array_drops(ctx, module, &arrays, out);
  if (drop_entry_count > 0) fprintf(out, "\n");
  // Re-run discovery so the drop specializations we just registered
  // (e.g. `drop(T)(this: mod ComponentTable(T))` for each T) get
  // their bodies walked and their own nested specs (e.g.
  // `drop(List(T))` inside ComponentTable's drop body) registered
  // BEFORE the spec-emission pipeline writes call sites. Without
  // this re-discovery, those nested calls go out as undeclared
  // C functions because the prototype comes later in the output.
  discovery_progress_window(EMIT_STAGE_REDISCOVER_LO, EMIT_STAGE_REDISCOVER_HI);
  collect_type_refs_module(ctx);
  /* Every specialization is known now: the may-wait graph decides which
   * spawns run as tasks on the scheduler (c_spawn_on_pool) */
  may_wait_free(ctx->wait_graph);
  ctx->wait_graph = may_wait_build(ctx, module);
  /* The same graph holds each function's realtime effects: check every
   * function marked `realtime` / `noAlloc` (realtime_check.c) */
  realtime_check(ctx, module, ctx->wait_graph);
  /* ... and which may-wait functions get a resumable twin (c_twin.c) */
  c_twins_plan(ctx, module);
  /* In a browser build, a sleep a mainLoop body can reach holds the page */
  may_wait_check_main_loop_sleeps(ctx->wait_graph, module);
  // Bodies — reverse field order so LIFO drop matches construction.
  // Emits both `rae_drop_struct_<T>` (full) and
  // `rae_drop_struct_<T>_alias` (skip String fields) in a single
  // walk. `is_alias` flips the String/recursive branch behavior;
  // List/Map drops are identical in both modes (the container owns
  // its elements regardless of how the enclosing struct was bound).
  for (size_t i = 0; i < drop_entry_count; i++) {
    const StructDropEntry* e = &drop_entries[i];
    const AstIdentifierPart* gp = e->decl->as.type_decl.generic_params;
    const AstTypeRef* ga = (e->type_ref && gp) ? e->type_ref->generic_args : NULL;
    const AstTypeField* fields[256];
    size_t field_count = 0;
    for (const AstTypeField* f = e->decl->as.type_decl.fields; f && field_count < 256; f = f->next) {
      fields[field_count++] = f;
    }
    const AstFuncDecl* user_drop = gp ? NULL
        : find_user_drop_for(ctx, e->decl->as.type_decl.name);
    for (int is_alias = 0; is_alias < 2; is_alias++) {
      // #881: the destructor runs FIRST, with every field still live, then
      // the fields drop in reverse declaration order. Both variants call it:
      // a value of a type with a destructor is never an alias of another
      // (it cannot be copied without a `copy`), so it is released exactly
      // once wherever it ends up. The fields are a function of their own,
      // for an explicit `x.drop()`: the statement has run the destructor.
      const char* suffix = is_alias ? "_alias" : "";
      if (user_drop) {
        fprintf(out, "RAE_UNUSED static void rae_drop_struct_%s%s(%s* this) {\n  %s(this);\n"
                "  rae_drop_fields_%s%s(this);\n}\n\n", e->mangled, suffix, e->mangled,
                rae_mangle_function(ctx, user_drop), e->mangled, suffix);
      }
      fprintf(out, "RAE_UNUSED static void rae_drop_%s_%s%s(%s* this) {\n",
              user_drop ? "fields" : "struct", e->mangled, suffix, e->mangled);
      for (size_t j = field_count; j > 0; j--) {
        const AstTypeField* f = fields[j - 1];
        AstTypeRef* concrete = (gp && ga) ? substitute_type_ref(ctx, gp, ga, f->type) : f->type;
        // a Task field joins and frees its task (docs/concurrency-model.md
        // §3); only the owning drop does, an alias does not own it
        if (concrete && !concrete->is_opt && !concrete->is_view && !concrete->is_mod
            && str_eq_cstr(get_base_type_name(concrete), "Task")) {
          if (!is_alias) fprintf(out, "  rae_task_drop(this->%.*s);\n", (int)f->name.len, f->name.data);
          continue;
        }
        if (!type_needs_cascade_drop(ctx, module, concrete, 0)) continue;
        if (concrete && concrete->is_opt) {
          if (is_alias) continue;
          CFuncContext fctx = {0}; fctx.compiler_ctx = ctx; fctx.module = module;
          if (!concrete->is_view && !concrete->is_mod
              && rae_opt_is_struct_rep(concrete)) {
            fprintf(out, "  rae_drop_%s(&this->%.*s);\n",
                    rae_opt_type_name(&fctx, concrete),
                    (int)f->name.len, f->name.data);
          } else {
            fprintf(out, "  rae_any_drop(&this->%.*s);\n",
                    (int)f->name.len, f->name.data);
          }
          continue;
        }
        Str fbase = get_base_type_name(concrete);
        if (str_eq_cstr(fbase, "String")) {
          // Alias variant: skip — the String might be a view into the
          // callee's storage and double-free would crash.
          if (is_alias) continue;
          fprintf(out, "  rae_string_drop(&this->%.*s);\n",
                  (int)f->name.len, f->name.data);
          continue;
        }
        // First: look for a generic `drop(T)(this: mod <base>(T))` in
        // user code or stdlib. Handles List / StringMap / IntMap (from
        // lib/core.rae) AND user-supplied container drops (e.g. the
        // explicit `drop(T)(this: mod ComponentTable(T))` in lib/ui/
        // ecs.rae). Falls through to the nested-struct path if none.
        const AstFuncDecl* drop_fd = NULL;
        for (size_t k = 0; k < ctx->all_decl_count; k++) {
          const AstDecl* dd = ctx->all_decls[k];
          if (dd->kind != AST_DECL_FUNC) continue;
          if (!str_eq_cstr(dd->as.func_decl.name, "drop")) continue;
          if (!dd->as.func_decl.generic_params) continue;
          const AstParam* first = dd->as.func_decl.params;
          if (!first || !first->type) continue;
          Str dp_base = get_base_type_name(first->type);
          if (str_eq(dp_base, fbase)) { drop_fd = &dd->as.func_decl; break; }
        }
        if (drop_fd) {
          const AstTypeRef* elem_type = concrete->generic_args;
          if (!elem_type) continue;
          // Alias variant: skip List/Map field drop when the element
          // type has String fields. The per-T drop now iterates
          // String elements; calling it in alias mode would double-
          // free Strings shared with the source. Buffers leak in
          // alias mode (same as the pre-Phase-3 status quo for
          // value-typed-struct extraction).
          if (is_alias
              && type_needs_cascade_drop(ctx, module, (AstTypeRef*)elem_type, 0)) {
            continue;
          }
          const char* fn = rae_mangle_specialized_function(ctx, drop_fd, elem_type);
          fprintf(out, "  %s(&this->%.*s);\n", fn,
                  (int)f->name.len, f->name.data);
        } else {
          // Nested non-generic user struct — recurse via the matching
          // mode (full -> full, alias -> alias).
          const char* fmangled = rae_mangle_type_specialized(ctx, NULL, NULL, concrete);
          fprintf(out, "  rae_drop_struct_%s%s(&this->%.*s);\n", fmangled,
                  is_alias ? "_alias" : "",
                  (int)f->name.len, f->name.data);
        }
      }
      fprintf(out, "}\n\n");
    }
  }

  progress_work(EMIT_STAGE_REDISCOVER_HI, EMIT_STAGE_PLAIN_BODIES_LO, 1, 4);
  // Phase 1+2: synthesise deep-copy helpers.
  //
  // Two function families, both named with `rae_deep_copy_<MangledType>`
  // (no `_struct_`/`_list_` distinction in the name — keeps callers
  // type-agnostic):
  //
  //   For non-generic user structs (T):
  //     static void rae_deep_copy_<T>(<T>* dst, const <T>* src)
  //
  //   For container specializations (List(E), StringMap(V), IntMap(V)):
  //     static void rae_deep_copy_<List_E>(<List_E>* dst, const <List_E>* src)
  //
  // The struct variant walks fields, dispatching per-field type:
  //   - String        → rae_string_copy
  //   - user struct U → recursive rae_deep_copy_<U>
  //   - List/Map      → recursive rae_deep_copy_<container_type>
  //   - view/mod      → pointer copy
  //   - primitive     → plain assignment
  //
  // The container variant allocates a fresh buffer, then walks the
  // src elements/entries deep-copying each.
  //
  // Used by c_stmt.c's let-stmt deep-copy path (`let b: T = a` where
  // `a` is a bare identifier and T needs deep copy).

  // Pass A: collect struct entries (permissive — string-only structs included).
  size_t copy_entry_cap = 512;
  StructDropEntry* copy_entries = malloc(sizeof(StructDropEntry) * copy_entry_cap);
  size_t copy_entry_count = 0;
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
    const AstDecl* d = ctx->all_decls[i];
    if (d->kind != AST_DECL_TYPE) continue;
    if (d->as.type_decl.generic_params) continue;
    if (has_property(d->as.type_decl.properties, "c_struct")) continue;
    AstIdentifierPart* part = malloc(sizeof(AstIdentifierPart));
    *part = (AstIdentifierPart){.text = d->as.type_decl.name};
    AstTypeRef* tr = malloc(sizeof(AstTypeRef));
    *tr = (AstTypeRef){.parts = part};
    if (!type_needs_cascade_drop(ctx, module, tr, 0) && !type_has_user_copy(ctx, tr)) { free(tr); free(part); continue; }
    const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, tr);
    RAE_GROW1(copy_entries, copy_entry_count, copy_entry_cap);
    copy_entries[copy_entry_count++] = (StructDropEntry){.decl = d, .type_ref = tr, .mangled = mangled};
  }

  // Pass A': concrete generic struct instances (ComponentTable(Transform3D),
  // a user Box(Int), ...) - the copy counterpart of the drop pass's Pass A'.
  // Copy sites (`var t: G(X) = view`, `a.f = b.f`, a struct holding one) call
  // rae_deep_copy_<instance>; without this pass it was never emitted and gcc
  // failed on the implicit declaration. The leaf containers keep their own
  // pass (Pass B); the body below substitutes the instance's type arguments
  // into the template's fields.
  size_t first_generic_copy_entry = copy_entry_count;
  for (size_t gi = 0; gi < ctx->generic_type_count; gi++) {
    const AstTypeRef* gt = ctx->generic_types[gi];
    if (!gt || gt->is_view || gt->is_mod || gt->is_opt) continue;
    if (!gt->generic_args) continue;
    Str gb = get_base_type_name(gt);
    if (str_eq_cstr(gb, "List") || str_eq_cstr(gb, "StringMap") || str_eq_cstr(gb, "IntMap")
        || str_eq_cstr(gb, "Buffer") || str_eq_cstr(gb, "Opt")) continue;
    const AstDecl* tdecl = NULL;
    for (size_t k = 0; k < ctx->all_decl_count; k++) {
      const AstDecl* d = ctx->all_decls[k];
      if (d->kind != AST_DECL_TYPE || d->as.type_decl.specialization_args) continue;
      if (!str_eq(d->as.type_decl.name, gb)) continue;
      tdecl = d;
      break;
    }
    if (!tdecl || !tdecl->as.type_decl.generic_params
        || has_property(tdecl->as.type_decl.properties, "c_struct")) continue;
    if (!type_needs_deep_copy(ctx, module, (AstTypeRef*)gt, 0)) continue;
    const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
    if (!mangled) continue;
    bool seen = false;
    for (size_t k = 0; k < copy_entry_count; k++) {
      if (copy_entries[k].mangled && strcmp(copy_entries[k].mangled, mangled) == 0) { seen = true; break; }
    }
    if (seen) continue;
    RAE_GROW1(copy_entries, copy_entry_count, copy_entry_cap);
    copy_entries[copy_entry_count++] = (StructDropEntry){.decl = tdecl, .type_ref = gt, .mangled = mangled};
  }

  // Pass B: collect container specializations (List / StringMap / IntMap)
  // from the discovered generic_types list. Only collect ones whose
  // element type transitively needs deep copy OR which are StringMap
  // (because StringMap keys are heap-owned Strings that must always
  // be copied when the map is duplicated).
  typedef struct {
    const AstTypeRef* type_ref;   // List(E) / StringMap(V) / IntMap(V)
    const char* mangled;          // rae_List_<E>, rae_StringMap_<V>, rae_IntMap_<V>
    int kind;                     // 0=list, 1=smap, 2=imap
  } ContainerCopyEntry;
  size_t container_entry_cap = 512;
  ContainerCopyEntry* container_entries = malloc(sizeof(ContainerCopyEntry) * container_entry_cap);
  size_t container_entry_count = 0;
  for (size_t i = 0; i < ctx->generic_type_count; i++) {
    const AstTypeRef* gt = ctx->generic_types[i];
    if (!gt || gt->is_view || gt->is_mod || gt->is_opt) continue;
    Str gb = get_base_type_name(gt);
    bool is_list = str_eq_cstr(gb, "List");
    bool is_smap = str_eq_cstr(gb, "StringMap");
    bool is_imap = str_eq_cstr(gb, "IntMap");
    if (!is_list && !is_smap && !is_imap) continue;
    if (!gt->generic_args) continue;
    // Dedup by mangled name.
    const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)gt);
    bool seen = false;
    for (size_t k = 0; k < container_entry_count; k++) {
      if (strcmp(container_entries[k].mangled, mangled) == 0) { seen = true; break; }
    }
    if (seen) continue;
    RAE_GROW1(container_entries, container_entry_count, container_entry_cap);
    container_entries[container_entry_count].type_ref = gt;
    container_entries[container_entry_count].mangled = mangled;
    container_entries[container_entry_count].kind = is_list ? 0 : (is_smap ? 1 : 2);
    container_entry_count++;
  }

  // The containers a generic instance's substituted fields copy through
  // (ComponentTable(Transform3D)'s List(Transform3D), ...) need their helper
  // too, whether or not anything else registered them.
  for (size_t i = first_generic_copy_entry; i < copy_entry_count; i++) {
    const StructDropEntry* e = &copy_entries[i];
    const AstIdentifierPart* gp = e->decl->as.type_decl.generic_params;
    for (const AstTypeField* f = e->decl->as.type_decl.fields; f; f = f->next) {
      const AstTypeRef* ft = f->type;
      if (gp && e->type_ref->generic_args) ft = substitute_type_ref(ctx, gp, e->type_ref->generic_args, f->type);
      if (!ft || ft->is_view || ft->is_mod || ft->is_opt || !ft->generic_args) continue;
      Str fb = get_base_type_name(ft);
      bool is_list = str_eq_cstr(fb, "List");
      bool is_smap = str_eq_cstr(fb, "StringMap");
      bool is_imap = str_eq_cstr(fb, "IntMap");
      if (!is_list && !is_smap && !is_imap) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)ft);
      bool seen = false;
      for (size_t k = 0; k < container_entry_count; k++) {
        if (strcmp(container_entries[k].mangled, mangled) == 0) { seen = true; break; }
      }
      if (seen) continue;
      RAE_GROW1(container_entries, container_entry_count, container_entry_cap);
      container_entries[container_entry_count].type_ref = ft;
      container_entries[container_entry_count].mangled = mangled;
      container_entries[container_entry_count].kind = is_list ? 0 : (is_smap ? 1 : 2);
      container_entry_count++;
    }
  }

  // Forward decls — structs first, then containers.
  for (size_t i = 0; i < copy_entry_count; i++) {
    fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src);\n",
            copy_entries[i].mangled, copy_entries[i].mangled, copy_entries[i].mangled);
  }
  for (size_t i = 0; i < container_entry_count; i++) {
    fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src);\n",
            container_entries[i].mangled, container_entries[i].mangled, container_entries[i].mangled);
  }
  c_emit_array_copy_declarations(ctx, &arrays, out);
  // Legacy compat alias — older codegen paths and tests may still refer
  // to `rae_deep_copy_struct_<T>`. Keep the alias so we don't break them
  // while migrating callers to the unified name. (Marked RAE_UNUSED.)
  for (size_t i = 0; i < copy_entry_count; i++) {
    fprintf(out, "#define rae_deep_copy_struct_%s rae_deep_copy_%s\n",
            copy_entries[i].mangled, copy_entries[i].mangled);
  }
  if (copy_entry_count > 0 || container_entry_count > 0) fprintf(out, "\n");

  // Helper: emit a single per-field copy statement for a struct deep-copy
  // body, dispatching on the field's concrete type.
  #define EMIT_FIELD_COPY(dst_expr, src_expr, ft, fbase) do { \
      if ((ft) && ((ft)->is_view || (ft)->is_mod)) { \
        fprintf(out, "  %s = %s;\n", (dst_expr), (src_expr)); \
        break; \
      } \
      /* opt T is represented as RaeAny — dispatch on the \
       * REPRESENTATION before the base-type checks below, or an \
       * `opt String` field gets rae_string_copy(RaeAny) (#138). */ \
      if ((ft) && (ft)->is_opt) { \
        CFuncContext _octx = {0}; _octx.compiler_ctx = ctx; _octx.module = module; \
        if (!(ft)->is_view && !(ft)->is_mod && rae_opt_is_struct_rep((ft))) { \
          if (type_needs_deep_copy(ctx, module, (AstTypeRef*)(ft), 0)) \
            fprintf(out, "  rae_deep_copy_%s(&%s, &%s);\n", rae_opt_type_name(&_octx, (ft)), (dst_expr), (src_expr)); \
          else \
            fprintf(out, "  %s = %s;\n", (dst_expr), (src_expr)); \
        } else { \
          fprintf(out, "  %s = rae_any_copy(%s);\n", (dst_expr), (src_expr)); \
        } \
        break; \
      } \
      if (str_eq_cstr((fbase), "String")) { \
        fprintf(out, "  %s = rae_string_copy(%s);\n", (dst_expr), (src_expr)); \
        break; \
      } \
      if (c_is_any(ft)) { \
        fprintf(out, "  %s = rae_any_own(%s);\n", (dst_expr), (src_expr)); \
        break; \
      } \
      bool _f_is_list = str_eq_cstr((fbase), "List"); \
      bool _f_is_smap = str_eq_cstr((fbase), "StringMap"); \
      bool _f_is_imap = str_eq_cstr((fbase), "IntMap"); \
      if ((_f_is_list || _f_is_smap || _f_is_imap) && (ft) && (ft)->generic_args) { \
        const char* _fmangled = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)(ft)); \
        fprintf(out, "  rae_deep_copy_%s(&%s, &%s);\n", _fmangled, (dst_expr), (src_expr)); \
        break; \
      } \
      if ((ft) && !(ft)->is_view && !(ft)->is_mod && !(ft)->is_opt \
          && type_needs_deep_copy(ctx, module, (AstTypeRef*)(ft), 0)) { \
        if (str_eq_cstr((fbase), "Array")) { \
          fprintf(out, "  rae_deep_copy_%s(&%s, &%s);\n", rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)(ft)), \
                  (dst_expr), (src_expr)); \
          break; \
        } \
        const AstDecl* _fd = find_type_decl(NULL, module, (fbase)); \
        bool _is_user_struct = _fd && _fd->kind == AST_DECL_TYPE \
            && !has_property(_fd->as.type_decl.properties, "c_struct") \
            && !_fd->as.type_decl.generic_params; \
        if (_is_user_struct) { \
          const char* _fm = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)(ft)); \
          fprintf(out, "  rae_deep_copy_%s(&%s, &%s);\n", _fm, (dst_expr), (src_expr)); \
          break; \
        } \
        /* A generic struct instance field (a ComponentTable(T) inside a \
         * struct): its Pass A' helper, when one was synthesised. */ \
        if (_fd && _fd->kind == AST_DECL_TYPE && _fd->as.type_decl.generic_params \
            && (ft)->generic_args) { \
          const char* _gm = rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)(ft)); \
          bool _have = false; \
          for (size_t _k = 0; _gm && _k < copy_entry_count && !_have; _k++) \
            _have = copy_entries[_k].mangled && strcmp(copy_entries[_k].mangled, _gm) == 0; \
          if (_have) { \
            fprintf(out, "  rae_deep_copy_%s(&%s, &%s);\n", _gm, (dst_expr), (src_expr)); \
            break; \
          } \
        } \
      } \
      fprintf(out, "  %s = %s;\n", (dst_expr), (src_expr)); \
  } while (0)

  // Struct bodies.
  for (size_t i = 0; i < copy_entry_count; i++) {
    const StructDropEntry* e = &copy_entries[i];
    // #882: a user copy `func copy(this: view T) ret T` IS the deep copy of T.
    // Every copy site (owning let, copy parameter, literal field, container
    // element, copyAt) reaches it through this helper.
    const AstIdentifierPart* entry_gp = e->decl->as.type_decl.generic_params;
    const AstFuncDecl* user_copy = entry_gp ? NULL : find_user_copy_for(ctx, e->decl->as.type_decl.name);
    if (user_copy) {
      CFuncContext ptctx = {.compiler_ctx = ctx, .module = module};
      fprintf(out, "RAE_UNUSED static %s %s(", c_return_type(&ptctx, user_copy), rae_mangle_function(ctx, user_copy));
      emit_param_list(&ptctx, user_copy->params, out, false);
      fprintf(out, ");\n");
      fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src) {\n",
              e->mangled, e->mangled, e->mangled);
      fprintf(out, "  *dst = %s((%s*)src);\n}\n\n", rae_mangle_function(ctx, user_copy), e->mangled);
      continue;
    }
    fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src) {\n",
            e->mangled, e->mangled, e->mangled);
    for (const AstTypeField* f = e->decl->as.type_decl.fields; f; f = f->next) {
      const AstTypeRef* ft = f->type;
      if (entry_gp && e->type_ref && e->type_ref->generic_args)
        ft = substitute_type_ref(ctx, entry_gp, e->type_ref->generic_args, f->type);
      Str fbase = ft ? get_base_type_name(ft) : (Str){0};
      char dst_expr[128];
      char src_expr[128];
      snprintf(dst_expr, sizeof(dst_expr), "dst->%.*s", (int)f->name.len, f->name.data);
      snprintf(src_expr, sizeof(src_expr), "src->%.*s", (int)f->name.len, f->name.data);
      EMIT_FIELD_COPY(dst_expr, src_expr, ft, fbase);
    }
    fprintf(out, "}\n\n");
  }

  // Container bodies. For List(E): allocate a fresh buffer sized to
  // src->capacity, then iterate elements deep-copying each. For
  // StringMap(V) / IntMap(V): allocate a fresh sparse buffer, iterate
  // entries, copy occupied ones with key (Strings deep-copied).
  for (size_t i = 0; i < container_entry_count; i++) {
    const ContainerCopyEntry* e = &container_entries[i];
    const AstTypeRef* elem = e->type_ref->generic_args;
    if (!elem) continue;
    Str ebase = get_base_type_name(elem);
    // opt T elements are RaeAny at the C level — classify by
    // representation first (#138), mirroring the drop synthesis.
    bool elem_is_opt = elem->is_opt;
    CFuncContext ecctx = {0}; ecctx.compiler_ctx = ctx; ecctx.module = module;
    bool elem_opt_struct = elem_is_opt && rae_opt_is_struct_rep((AstTypeRef*)elem);
    const char* elem_mangled = (elem_is_opt && !elem_opt_struct)
        ? "RaeAny"
        : rae_mangle_type_specialized(ctx, NULL, NULL, (AstTypeRef*)elem);
    bool elem_is_string = !elem_is_opt && str_eq_cstr(ebase, "String");
    bool elem_is_list = !elem_is_opt && str_eq_cstr(ebase, "List");
    bool elem_is_smap = !elem_is_opt && str_eq_cstr(ebase, "StringMap");
    bool elem_is_imap = !elem_is_opt && str_eq_cstr(ebase, "IntMap");
    bool elem_is_container = elem_is_list || elem_is_smap || elem_is_imap;
    AstTypeRef elem_opt_payload = *elem;
    elem_opt_payload.is_opt = false; elem_opt_payload.next = NULL;
    elem_opt_payload.resolved_type = (elem->resolved_type && elem->resolved_type->kind == TYPE_OPT)
        ? elem->resolved_type->as.opt.base
        : (elem_opt_payload.parts ? NULL : elem->resolved_type);
    bool elem_opt_needs_copy = elem_opt_struct
        && type_needs_deep_copy(ctx, module, &elem_opt_payload, 0);
    bool elem_needs_deep = elem_is_string || elem_is_container || elem_opt_needs_copy ||
        type_needs_deep_copy(ctx, module, (AstTypeRef*)elem, 0);
    // Element C TYPE spelling (for casts/sizeof/pointer decls). A c_struct
    // element emits its BARE C name (WGPUColor, not rae_WGPUColor) — the same
    // name the List struct's `data` field uses — so List(WGPUColor) etc. work
    // for building descriptor arrays over the WebGPU bindings (#503). c_structs
    // are POD, so the bulk-copy path below is the one that uses it.
    const char* elem_c_type = elem_mangled;
    {
      const AstDecl* c_elem_decl = find_type_decl(NULL, module, ebase);
      if (c_elem_decl && c_elem_decl->kind == AST_DECL_TYPE &&
          has_property(c_elem_decl->as.type_decl.properties, "c_struct"))
        elem_c_type = str_to_cstr(ebase);
      // A `Task(T)` element lowers to the opaque `RaeTask*` (the struct field
      // uses `RaeTask** data`), not a `rae_Task_<T>` struct — mirror that here
      // so List(Task(T))'s deep-copy allocates/copies pointers, not a
      // nonexistent element struct (#238).
      else if (!elem_is_opt && str_eq_cstr(ebase, "Task")) elem_c_type = "RaeTask*";
    }

    fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src) {\n",
            e->mangled, e->mangled, e->mangled);

    if (e->kind == 0) {
      // List(E): allocate buffer, copy elements. The room is the length, not the source's
      // capacity: a small list built in a long-lived work list (cleared, so it keeps its room)
      // copied the whole room each time, 1,500 x 2 MB for 30 MB of indices in one app. An empty
      // list keeps its room: it was made with it on purpose (net/Poller's event buffer).
      fprintf(out, "  dst->length = src->length;\n");
      fprintf(out, "  dst->cap = src->length > 0 ? src->length : src->cap;\n");
      fprintf(out, "  if (dst->cap > 0) {\n");
      fprintf(out, "    dst->data = (%s*)rae_ext_rae_buf_alloc(dst->cap, sizeof(%s));\n",
              elem_c_type, elem_c_type);
      if (!elem_needs_deep) {
        // POD path — bulk copy.
        fprintf(out, "    if (src->length > 0) memcpy(dst->data, src->data, (size_t)src->length * sizeof(%s));\n",
                elem_c_type);
      } else {
        fprintf(out, "    for (int64_t __i = 0; __i < src->length; __i++) {\n");
        if (elem_is_opt) {
          if (elem_opt_struct)
            fprintf(out, "      rae_deep_copy_%s(&dst->data[__i], &src->data[__i]);\n", elem_mangled);
          else
            fprintf(out, "      dst->data[__i] = rae_any_copy(src->data[__i]);\n");
        } else if (elem_is_string) {
          fprintf(out, "      dst->data[__i] = rae_string_copy(src->data[__i]);\n");
        } else if (elem_is_container) {
          fprintf(out, "      rae_deep_copy_%s(&dst->data[__i], &src->data[__i]);\n", elem_mangled);
        } else {
          // User struct element.
          fprintf(out, "      rae_deep_copy_%s(&dst->data[__i], &src->data[__i]);\n", elem_mangled);
        }
        fprintf(out, "    }\n");
      }
      fprintf(out, "  } else {\n");
      fprintf(out, "    dst->data = NULL;\n");
      fprintf(out, "  }\n");
    } else {
      // StringMap / IntMap — sparse buffer of entries.
      // Entry struct: rae_StringMapEntry_<V> { k: rae_String, value: V, occupied: rae_Bool }
      // or rae_IntMapEntry_<V> { k: int64_t, value: V, occupied: rae_Bool }
      const char* entry_struct = (e->kind == 1) ? "rae_StringMapEntry" : "rae_IntMapEntry";
      // Every scalar field first (length, cap, and isGrowing, the guard that keeps `set` from
      // growing the map while it grows). The copy lands in an uninitialized local, so a field
      // copied by name only left isGrowing as stack garbage: `set` then never grew the map, it
      // filled up, and its probe looped forever. The buffer is replaced below.
      fprintf(out, "  *dst = *src;\n");
      fprintf(out, "  dst->length = src->length;\n");
      fprintf(out, "  dst->cap = src->cap;\n");
      fprintf(out, "  if (src->cap > 0) {\n");
      fprintf(out, "    size_t __stride = sizeof(%s_%s);\n", entry_struct, elem_mangled);
      fprintf(out, "    dst->data = rae_ext_rae_buf_alloc(src->cap, (int64_t)__stride);\n");
      fprintf(out, "    memcpy(dst->data, src->data, (size_t)src->cap * __stride);\n");
      // Now deep-copy keys (if smap) and values (if needed) per occupied slot.
      fprintf(out, "    char* __sbuf = (char*)src->data;\n");
      fprintf(out, "    char* __dbuf = (char*)dst->data;\n");
      fprintf(out, "    for (int64_t __i = 0; __i < src->cap; __i++) {\n");
      fprintf(out, "      %s_%s* __se = (%s_%s*)(__sbuf + __i * __stride);\n",
              entry_struct, elem_mangled, entry_struct, elem_mangled);
      fprintf(out, "      %s_%s* __de = (%s_%s*)(__dbuf + __i * __stride);\n",
              entry_struct, elem_mangled, entry_struct, elem_mangled);
      fprintf(out, "      if (!__se->occupied) continue;\n");
      if (e->kind == 1) {
        // StringMap — copy key.
        fprintf(out, "      __de->k = rae_string_copy(__se->k);\n");
      }
      // Copy value per element type.
      if (elem_is_opt) {
        // (an optional that owns nothing is copied with the entries above)
        if (elem_opt_struct && elem_needs_deep)
          fprintf(out, "      rae_deep_copy_%s(&__de->value, &__se->value);\n", elem_mangled);
        else if (!elem_opt_struct)
          fprintf(out, "      __de->value = rae_any_copy(__se->value);\n");
      } else if (elem_is_string) {
        fprintf(out, "      __de->value = rae_string_copy(__se->value);\n");
      } else if (elem_is_container) {
        fprintf(out, "      rae_deep_copy_%s(&__de->value, &__se->value);\n", elem_mangled);
      } else if (elem_needs_deep) {
        fprintf(out, "      rae_deep_copy_%s(&__de->value, &__se->value);\n", elem_mangled);
      }
      // POD value: already copied by the bulk memcpy above.
      fprintf(out, "    }\n");
      fprintf(out, "  } else {\n");
      fprintf(out, "    dst->data = NULL;\n");
      fprintf(out, "  }\n");
    }
    fprintf(out, "}\n\n");
  }
  #undef EMIT_FIELD_COPY
  c_emit_array_copies(ctx, module, &arrays, out);

  progress_work(EMIT_STAGE_REDISCOVER_HI, EMIT_STAGE_PLAIN_BODIES_LO, 2, 4);
  // Value-optional helper BODIES. Payload drop/copy helpers are all declared
  // by now, so `rae_drop_<optT>` / `rae_deep_copy_<optT>` can call into them.
  for (size_t i = 0; i < opt_entry_count; i++) {
    OptHelperEntry* e = &opt_entries[i];
    CFuncContext octx = {0}; octx.compiler_ctx = ctx; octx.module = module;
    Str pbase = get_base_type_name(&e->payload);
    if (e->needs_drop) {
      fprintf(out, "RAE_UNUSED static void rae_drop_%s(%s* o) {\n", e->optm, e->optm);
      fprintf(out, "  if (!o->has) return;\n");
      if (str_eq_cstr(pbase, "Task")) {
        fprintf(out, "  rae_task_drop(o->value);\n");
      } else if (str_eq_cstr(pbase, "String")) {
        // #651: `opt String` is now struct-rep; its String payload drops
        // through the runtime string helper, not a struct cascade.
        fprintf(out, "  rae_string_drop(&o->value);\n");
      } else if (is_drop_target_type(&e->payload)) {
        const AstFuncDecl* drop_fd = find_drop_overload_for(&octx, pbase);
        const AstTypeRef* elem = e->payload.generic_args;
        if (drop_fd && elem) {
          register_function_specialization(ctx, drop_fd, elem);
          const char* fn = rae_mangle_specialized_function(ctx, drop_fd, elem);
          fprintf(out, "  %s(&o->value);\n", fn);
        }
      } else {
        const char* pm = rae_mangle_type_specialized(ctx, NULL, NULL, &e->payload);
        fprintf(out, "  rae_drop_struct_%s(&o->value);\n", pm);
      }
      fprintf(out, "}\n\n");
    }
    if (e->needs_copy) {
      fprintf(out, "RAE_UNUSED static void rae_deep_copy_%s(%s* dst, const %s* src) {\n",
              e->optm, e->optm, e->optm);
      fprintf(out, "  dst->has = src->has;\n");
      fprintf(out, "  if (!src->has) return;\n");
      if (str_eq_cstr(pbase, "String")) {
        // #651: `opt String` deep-copies its String payload via rae_string_copy.
        fprintf(out, "  dst->value = rae_string_copy(src->value);\n");
      } else {
        // Struct and container payloads both use rae_deep_copy_<payload>.
        const char* pm = rae_mangle_type_specialized(ctx, NULL, NULL, &e->payload);
        fprintf(out, "  rae_deep_copy_%s(&dst->value, &src->value);\n", pm);
      }
      fprintf(out, "}\n\n");
    }
  }

  progress_work(EMIT_STAGE_REDISCOVER_HI, EMIT_STAGE_PLAIN_BODIES_LO, 3, 4);
  // Emit top-level `let` globals as static C variables. We bundle every
  // imported module into one translation unit, so plain `static` works
  // (no need for extern/header). Initialized lets get their initializer
  // expression; uninitialized ones get the type's zero value.
  {
      CFuncContext gctx = {.compiler_ctx = ctx, .module = module};
      for (size_t i = 0; i < ctx->all_decl_count; i++) {
          const AstDecl* d = ctx->all_decls[i];
          if (d->kind != AST_DECL_GLOBAL_LET) continue;
          // The generated low-level WebGPU bindings under lib/webgpu/ mirror the
          // wgpu.h enum/flag/sentinel values as Rae consts (WGPUStoreOp_Store,
          // WGPU_WHOLE_SIZE, …). Since #816 a module global is emitted under its
          // own `rae_g_<module>_<name>` symbol, so the mirror no longer COLLIDES
          // with the header's identifier — but on a native build (RAE_HAS_WEBGPU)
          // the header must still be the source of truth, the same "defer to the
          // cheader" rule c_struct binding types follow: initialize the mirror
          // FROM the header constant there, and from the Rae literal otherwise.
          // (Every lib/webgpu const exists in the native header — checked at
          // #816. The Rae fallback is exact too since #817 taught the const
          // folder and the literal emitter uint64, so this is purely the
          // "header is the source of truth" rule, not a correctness crutch.)
          // A browser build (__EMSCRIPTEN__) takes the Rae literal: its
          // webgpu.h is Dawn's, which lacks wgpu-native's 131 extension
          // constants (WGPUSType_*Extras, WGPUNativeFeature_*, ...), and the
          // 493 the two headers share have the same values in both.
          bool webgpu_binding = d->origin_file && strstr(d->origin_file, "/webgpu/") != NULL;
          const char* gname = global_c_name(ctx, d);
          if (webgpu_binding) {
              fprintf(out, "#if defined(RAE_HAS_WEBGPU) && !defined(__EMSCRIPTEN__)\nRAE_UNUSED static ");
              if (d->as.let_decl.type) emit_type_ref_as_c_type(&gctx, d->as.let_decl.type, out, false);
              else fprintf(out, "int64_t");
              fprintf(out, " %s = (", gname);
              if (d->as.let_decl.type) emit_type_ref_as_c_type(&gctx, d->as.let_decl.type, out, false);
              else fprintf(out, "int64_t");
              fprintf(out, ")(%.*s);\n#else\n", (int)d->as.let_decl.name.len, d->as.let_decl.name.data);
          }
          fprintf(out, "RAE_UNUSED static ");
          if (d->as.let_decl.type) emit_type_ref_as_c_type(&gctx, d->as.let_decl.type, out, false);
          else fprintf(out, "int64_t");
          fprintf(out, " %s = ", gname);
          if (d->as.let_decl.value && !global_init_is_deferred(d->as.let_decl.value))
              emit_expr(&gctx, d->as.let_decl.value, out, PREC_LOWEST, false, false);
          else
              // Deferred (function-call) init OR no init: zero-initialize here;
              // deferred ones are assigned at the top of main().
              emit_auto_init(&gctx, d->as.let_decl.type, out);
          fprintf(out, ";\n");
          if (webgpu_binding) fprintf(out, "#endif\n");
      }
      fprintf(out, "\n");
  }

  // Forward declarations for user extern functions (not in runtime header)
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind == AST_DECL_FUNC && d->as.func_decl.is_extern && !d->as.func_decl.generic_params) {
          const char* mangled = rae_mangle_function(ctx, &d->as.func_decl);
          // An explicit extern("symbol") binds a symbol DECLARED ELSEWHERE — by
          // a cheader'd library header (webgpu.h) or a standard header the
          // runtime already includes. Emitting our own prototype would clash
          // with the real one (our ABI-compat void*/int32_t view of the types
          // differs from WGPUInstance/WGPUStatus/const-qualified pointers), so
          // let the header be the single source of truth (general FFI, #497).
          // #877: an explicit symbol in the runtime's OWN `rae_ext_` namespace is a
          // Rae-facing intrinsic (a safe wrapper's renamed native, e.g.
          // `nativeSqrt` -> "rae_ext_Math_sqrt"). Its prototype used to be
          // generated here when it was a bare extern, and platform-guarded
          // headers (gpu2d, filesystem) do not declare it in every build, so
          // keep generating it — same ABI-compat conventions as before.
          // A module whose `cheader` this build leaves out (`when`, e.g. a hosted guest's
          // package with no C) has no header to declare its symbols: declared here, so a
          // body that names one compiles (an unreached one is dropped by the C compiler,
          // a reached one fails to link).
          if (d->as.func_decl.extern_symbol && !d->as.func_decl.header_left_out
              && strncmp(d->as.func_decl.extern_symbol, "rae_ext_", 8) != 0) continue;
          // Skip functions already declared in runtime header (rae_ext_rae_* and known builtins)
          if (!d->as.func_decl.extern_symbol && (str_starts_with_cstr(d->as.func_decl.name, "rae_ext_") ||
              str_starts_with_cstr(d->as.func_decl.name, "rae_") ||
              str_starts_with_cstr(d->as.func_decl.name, "__buf_"))) continue;
          CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = &d->as.func_decl};
          fprintf(out, "%s %s(", c_return_type(&tctx, &d->as.func_decl), mangled);
          emit_param_list(&tctx, d->as.func_decl.params, out, true);
          fprintf(out, ")%s;\n", c_effect_attribute(&d->as.func_decl));
      }
  }

  c_emit_results_types(ctx, module, out);
  // Prototypes for non-generic functions
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind == AST_DECL_FUNC && !d->as.func_decl.generic_params && !d->as.func_decl.specialization_args && !d->as.func_decl.is_extern && !str_eq_cstr(d->as.func_decl.name, "main")) {
          CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = &d->as.func_decl};
          fprintf(out, "RAE_UNUSED static %s %s(", c_return_type(&tctx, &d->as.func_decl), rae_mangle_function(ctx, &d->as.func_decl));
          emit_param_list(&tctx, d->as.func_decl.params, out, false);
          fprintf(out, ")%s;\n", c_effect_attribute(&d->as.func_decl));
      }
  }

  // `cExport("cName")` (docs/realtime-language-design.md §6.1): a C function
  // of that name for each exported Rae function, which C calls, from any
  // thread (a thread C made calls rae_thread_attach() first). The Rae
  // function itself stays static; the wrapper passes the C values through.
  {
    const char* exported[256];
    size_t exported_count = 0;
    for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_FUNC) continue;
      const AstFuncDecl* f = &d->as.func_decl;
      if (!f->c_export_symbol || f->is_extern || f->generic_params || f->specialization_args) continue;
      bool twice = false;
      for (size_t k = 0; k < exported_count; k++) twice = twice || strcmp(exported[k], f->c_export_symbol) == 0;
      if (twice) {
        char message[256];
        snprintf(message, sizeof message, "two functions export the C name `%s`", f->c_export_symbol);
        diag_error(d->origin_file, (int)f->c_export_line, 1, message);
        continue;
      }
      if (exported_count < 256) exported[exported_count++] = f->c_export_symbol;
      CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = f};
      const char* rt = c_return_type(&tctx, f);
      fprintf(out, "RAE_EXPORTED %s %s(", rt, f->c_export_symbol);
      emit_param_list(&tctx, f->params, out, false);
      fprintf(out, ")%s {\n  %s%s(", c_effect_attribute(f), strcmp(rt, "void") == 0 ? "" : "return ",
              rae_mangle_function(ctx, f));
      for (const AstParam* p = f->params; p; p = p->next) {
        fprintf(out, "%.*s%s", (int)p->name.len, p->name.data, p->next ? ", " : "");
      }
      fprintf(out, ");\n}\n");
    }
  }

  // Prototypes for specialized functions (skip externs — their call sites are inlined)
  for (size_t i = 0; i < ctx->specialized_func_count; i++) {
      const AstFuncDecl* f = ctx->specialized_funcs[i].decl; const AstTypeRef* args = ctx->specialized_funcs[i].concrete_args;
      if (f->is_extern) continue;
      emit_specialization_prototype(ctx, module, f, args, out);
  }
  
  // #961: the `T.default()` bodies, declared above; here, after the module
  // globals (a field default may read one) and after every function
  // prototype (a field default may call one: `List.create(Vec3, cap: 8)`).
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_TYPE || d->as.type_decl.generic_params) continue;
      if (has_property(d->as.type_decl.properties, "c_struct")) continue;
      const AstTypeDecl* td = &d->as.type_decl;
      if (earlier_same_named_type(ctx, i, td->name)) continue;
      const char* mangled = rae_mangle_type_specialized(ctx, NULL, NULL, &(AstTypeRef){.parts = &(AstIdentifierPart){.text = td->name}});
      fprintf(out, "RAE_UNUSED static %s rae_default_%s_(void) {\n", mangled, mangled);
      fprintf(out, "  %s __r = {0};\n", mangled);
      for (const AstTypeField* f = td->fields; f; f = f->next) {
          if (!f->type || f->type->is_view || f->type->is_mod) continue;
          if (f->default_value) {
              // The declared default, emitted with the field's type as the
              // expected type so a bare `{ x: 1.0, y: 1.0 }` literal lowers.
              CFuncContext dctx = {0}; dctx.compiler_ctx = ctx; dctx.module = module;
              dctx.expected_type = *f->type; dctx.has_expected_type = true;
              bool take = field_default_is_pooled_string(f, f->type);
              fprintf(out, "  __r.%.*s = %s", (int)f->name.len, f->name.data,
                      take ? "rae_string_pool_take(" : "");
              emit_expr(&dctx, f->default_value, out, PREC_LOWEST, false, false);
              fprintf(out, "%s;\n", take ? ")" : "");
              continue;
          }
          if (f->type->is_opt || f->type->generic_args) continue;   // none / empty
          Str base = get_base_type_name(f->type);
          const char* fm = rae_json_struct_mangled(ctx, module, base);
          if (fm && !find_enum_decl(NULL, module, base))
              fprintf(out, "  __r.%.*s = rae_default_%s_();\n", (int)f->name.len, f->name.data, fm);
      }
      fprintf(out, "  return __r;\n}\n\n");
  }

  emit_text_wrappers(ctx, out);
  emit_json_scan_wrappers(ctx, out);
  emit_scheduler_hooks(ctx, out);

  /* from here on every instance is registered: one registered later is reported at the end */
  size_t registered_instances = ctx->specialized_func_count;
  c_emit_task_drops(ctx, module, out);

  // Path-1 spawn thunks: one per threadable function (all params passed by
  // value, so a worker thread safely owns its copies). pthread needs a
  // void*(*)(void*); the thunk unpacks the args struct, runs the function,
  // stores the result into the task, and frees the struct. Over-emitted for
  // every threadable function (RAE_UNUSED) to avoid a separate discovery pass.
  // A generic function's instance has one when a spawn targets it.
  for (size_t i = 0; i < ctx->all_decl_count + ctx->spawned_instance_count; i++) {
      const AstDecl* d = i < ctx->all_decl_count ? ctx->all_decls[i] : ctx->spawned_instances[i - ctx->all_decl_count];
      if (d->kind != AST_DECL_FUNC || str_eq_cstr(d->as.func_decl.name, "main")) continue;
      if (i < ctx->all_decl_count && d->as.func_decl.specialization_args) continue;
      const AstFuncDecl* f = &d->as.func_decl;
      CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = f};
      if (!c_spawn_threadable(&tctx, f)) continue;
      const char* mangled = rae_mangle_function(ctx, f);
      const char* rt = c_return_type(&tctx, f);
      bool is_void = (strcmp(rt, "void") == 0);
      fprintf(out, "typedef struct { ");
      int pi = 0;
      for (const AstParam* p = f->params; p; p = p->next, pi++) {
          AstTypeRef vt = *p->type; vt.is_view = false; vt.is_mod = false;
          emit_type_ref_as_c_type(&tctx, &vt, out, false);
          fprintf(out, " f%d; ", pi);
      }
      fprintf(out, "RaeTask* __task; void* __frame; } __raespawn_args_%s;\n", mangled);
      fprintf(out, "RAE_UNUSED static void* __raespawn_thunk_%s(void* __vp) {\n", mangled);
      /* The crash handler runs on an alternate signal stack, which is per
       * thread: without one of its own a worker's stack overflow dies
       * silent (the handler has nowhere to run). */
      fprintf(out, "  rae_thread_install_altstack();\n");
      fprintf(out, "  __raespawn_args_%s* __a = (__raespawn_args_%s*)__vp;\n", mangled, mangled);
      if (!is_void) fprintf(out, "  *(%s*)__a->__task->result = %s(", rt, mangled);
      else fprintf(out, "  %s(", mangled);
      for (int k = 0; k < pi; k++) { if (k) fprintf(out, ", "); fprintf(out, "__a->f%d", k); }
      fprintf(out, ");\n  rae_task_complete(__a->__task); free(__a); return ((void*)0);\n}\n");
  }

  // The argument packs and thunks of spawns that lend views (c_lend.c), and
  // of blocking extern calls from tasks (c_blocking.c)
  c_lend_emit_helpers(ctx, module, out);
  c_blocking_emit_helpers(ctx, module, out);

  // Resumable twins (c_twin.c), then a root step per spawned twin: it makes
  // the task's frame from the spawn's arguments on the first step and steps
  // it until it finishes (docs/lightweight-spawn-design.md §13)
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_FUNC || !c_twin_is(ctx, d)) continue;
      CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = &d->as.func_decl};
      if (!c_spawn_threadable(&tctx, &d->as.func_decl)) continue;
      fprintf(out, "RAE_UNUSED static int __raestep_%s(void* __vp);\n", rae_mangle_function(ctx, &d->as.func_decl));
  }
  c_twins_emit(ctx, module, out);
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind != AST_DECL_FUNC || !c_twin_is(ctx, d)) continue;
      const AstFuncDecl* f = &d->as.func_decl;
      CFuncContext tctx = {.compiler_ctx = ctx, .module = module, .func_decl = f};
      if (!c_spawn_threadable(&tctx, f)) continue;
      const char* mangled = rae_mangle_function(ctx, f);
      const char* rt = c_return_type(&tctx, f);
      bool is_void = (strcmp(rt, "void") == 0);
      int pi = 0;
      for (const AstParam* p = f->params; p; p = p->next) pi++;
      fprintf(out, "RAE_UNUSED static int __raestep_%s(void* __vp) {\n", mangled);
      fprintf(out, "  __raespawn_args_%s* __a = (__raespawn_args_%s*)__vp;\n", mangled, mangled);
      fprintf(out, "  if (!__a->__frame) {\n    rae_thread_install_altstack();\n    __a->__frame = %s__frame_new(", mangled);
      for (int k = 0; k < pi; k++) { if (k) fprintf(out, ", "); fprintf(out, "__a->f%d", k); }
      fprintf(out, ");\n  }\n");
      fprintf(out, "  if (!%s__step((%s__frame*)__a->__frame)) return 0;\n", mangled, mangled);
      if (!is_void) fprintf(out, "  *(%s*)__a->__task->result = ((%s__frame*)__a->__frame)->result;\n", rt, mangled);
      fprintf(out, "  %s__frame_free((%s__frame*)__a->__frame);\n", mangled, mangled);
      fprintf(out, "  RaeTask* __t = __a->__task; free(__a); rae_task_complete(__t);\n  return 1;\n}\n");
  }

  /* RAE_EMIT_ORDER_CHECK (docs/split-c-compile-experiment.md, "What one function's emit depends
   * on"): `twice` emits every body once into a buffer that is thrown away before the real one, so a
   * body whose C depends on what an earlier body changed comes out different; `reverse` emits the
   * bodies in the opposite order. tools/emit-order-check.py compares the C function by function. */
  const char* order_check = getenv("RAE_EMIT_ORDER_CHECK");
  bool emit_twice = order_check && strcmp(order_check, "twice") == 0;
  bool emit_reverse = order_check && strcmp(order_check, "reverse") == 0;

  // Bodies for non-generic functions
  for (size_t n = 0; n < ctx->all_decl_count; n++) {
      size_t i = emit_reverse ? ctx->all_decl_count - 1 - n : n;
      const AstDecl* d = ctx->all_decls[i];
      progress_work(EMIT_STAGE_PLAIN_BODIES_LO, EMIT_STAGE_PLAIN_BODIES_HI, n, ctx->all_decl_count);
      if (d->kind == AST_DECL_FUNC && !d->as.func_decl.generic_params && !d->as.func_decl.specialization_args && !d->as.func_decl.is_extern && !str_eq_cstr(d->as.func_decl.name, "main")) {
          if (emit_twice) {
              char* thrown = NULL; size_t thrown_size = 0;
              FILE* scratch = open_memstream(&thrown, &thrown_size);
              if (scratch) { emit_function(ctx, module, &d->as.func_decl, scratch); fclose(scratch); }
              free(thrown);
          }
          emit_function(ctx, module, &d->as.func_decl, out);
      }
  }

  // The prototypes of every instance, then their bodies.
  //
  // `register_function_specialization` dedupes by (decl, concrete_args)
  // tuple, so entries in `specialized_funcs` are unique. If two different
  // decls ever do produce the same mangled name, that's a mangler bug worth
  // surfacing as a C link error rather than papering over here.
  for (size_t i = 0; i < registered_instances; i++) {
      const AstFuncDecl* pf = ctx->specialized_funcs[i].decl;
      const AstTypeRef* pa = ctx->specialized_funcs[i].concrete_args;
      if (pf->is_extern) continue;
      emit_specialization_prototype(ctx, module, pf, pa, out);
  }
  for (size_t n = 0; n < registered_instances; n++) {
      size_t i = emit_reverse ? registered_instances - 1 - n : n;
      progress_work(EMIT_STAGE_SPEC_BODIES_LO, EMIT_STAGE_SPEC_BODIES_HI, n, registered_instances);
      if (emit_twice) {
          char* thrown = NULL; size_t thrown_size = 0;
          FILE* scratch = open_memstream(&thrown, &thrown_size);
          if (scratch) {
              /* (the list of bodies already emitted keeps an instance from being written twice:
               * the thrown-away one must not count) */
              size_t emitted_before = g_emitted_spec_func_count;
              emit_specialized_function(ctx, module, ctx->specialized_funcs[i].decl, ctx->specialized_funcs[i].concrete_args, scratch);
              g_emitted_spec_func_count = emitted_before;
              fclose(scratch);
          }
          free(thrown);
      }
      emit_specialized_function(ctx, module, ctx->specialized_funcs[i].decl, ctx->specialized_funcs[i].concrete_args, out);
  }
  progress_work(EMIT_STAGE_SPEC_BODIES_HI, 1.0, 0, 1);

  // Finally main
  for (size_t i = 0; i < ctx->all_decl_count; i++) {
      const AstDecl* d = ctx->all_decls[i];
      if (d->kind == AST_DECL_FUNC && str_eq_cstr(d->as.func_decl.name, "main"))
          emit_function(ctx, module, &d->as.func_decl, out);
  }
  report_late_instances(ctx, registered_instances);

  // A WASM module's named exports (docs/wasm-modules.md), when it is one
  bool exported = emit_wasm_module_exports(ctx, out);
  fclose(out);
  if (!c_output_finish(ctx, out_path, emitted_text, emitted_length)) exported = false;
  c_twins_free(ctx);
  may_wait_free(ctx->wait_graph);
  ctx->wait_graph = NULL;
  if (g_instance_errors > 0) return false;
  if (!c_check_types_finish()) return false;
  if (c_instances_wanted() && c_check_instances(ctx, out_path) > 0 && c_instances_strict()) return false;
  return exported;
}
