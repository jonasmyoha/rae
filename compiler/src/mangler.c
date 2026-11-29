#include "mangler.h"
#include "ast.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>



const char* map_rae_type_to_c(Str type_name) {
  /* (the first letters of the names below: any other name maps to nothing; asked for nearly every
   * type the backend writes) */
  if (type_name.len < 2 || type_name.len > 9 || !type_name.data || !strchr("VvIUKFBCSAL", type_name.data[0]))
    return NULL;
  if (str_eq_cstr(type_name, "Void") || str_eq_cstr(type_name, "void")) return "void";
  if (str_eq_cstr(type_name, "Int64") || str_eq_cstr(type_name, "Int")) return "int64_t";
  if (str_eq_cstr(type_name, "Int32")) return "int32_t";
  if (str_eq_cstr(type_name, "Int16")) return "int16_t";
  if (str_eq_cstr(type_name, "Int8")) return "int8_t";
  if (str_eq_cstr(type_name, "UInt64")) return "uint64_t";
  if (str_eq_cstr(type_name, "UInt32")) return "uint32_t";
  if (str_eq_cstr(type_name, "UInt16")) return "uint16_t";
  if (str_eq_cstr(type_name, "UInt8")) return "uint8_t";
  if (str_eq_cstr(type_name, "Id")) return "int64_t";
  if (str_eq_cstr(type_name, "Key")) return "rae_String";
  /* Float IS Float32 (f32); Float64 is the distinct high-precision type.
   * Emitted as plain C `float`/`double` — no Rae-specific numeric typedefs. */
  if (str_eq_cstr(type_name, "Float") || str_eq_cstr(type_name, "Float32")) return "float";
  if (str_eq_cstr(type_name, "Float64")) return "double";
  if (str_eq_cstr(type_name, "Bool")) return "rae_Bool";
  if (str_eq_cstr(type_name, "Char") || str_eq_cstr(type_name, "Char32")) return "rae_Char";  /* not uint32_t: that is UInt32 */
  if (str_eq_cstr(type_name, "String")) return "rae_String";
  if (str_eq_cstr(type_name, "Buffer")) return "void_p";
  if (str_eq_cstr(type_name, "Any")) return "RaeAny";
  if (str_eq_cstr(type_name, "List")) return "rae_List";
  if (str_eq_cstr(type_name, "StringMap")) return "rae_StringMap";
  if (str_eq_cstr(type_name, "IntMap")) return "rae_IntMap";
  if (str_eq_cstr(type_name, "Box")) return "rae_Box";
  return NULL;
}

/* A resolved integer TypeInfo carries its C spelling as its name
 * (rae_int_c_name: "uint8_t", "int32_t", ...). When such a name reaches the
 * type mangler as the base, it is ALREADY a C primitive spelling and must pass
 * through verbatim — prefixing "rae_" would fabricate an undeclared type like
 * `rae_uint8_t` (the two mangler entry points otherwise disagree with the
 * `UInt8` -> `uint8_t` map path, so List(UInt8) got two clashing
 * monomorphizations). Only "int64_t" was handled before; List(Int) worked by
 * luck, the narrower widths did not. */
static bool mangle_is_c_scalar_spelling(Str base) {
    if (base.len < 5 || base.len > 10 || !base.data || !strchr("iudfr", base.data[0])) return false;
    return str_eq_cstr(base, "int8_t") || str_eq_cstr(base, "int16_t") ||
           str_eq_cstr(base, "int32_t") || str_eq_cstr(base, "int64_t") ||
           str_eq_cstr(base, "uint8_t") || str_eq_cstr(base, "uint16_t") ||
           str_eq_cstr(base, "uint32_t") || str_eq_cstr(base, "uint64_t") ||
           str_eq_cstr(base, "double") || str_eq_cstr(base, "float") ||
           str_eq_cstr(base, "rae_Char") || str_eq_cstr(base, "rae_String");
}

bool is_primitive_type(Str type_name) {
    /* (the first letters of the names below: any other name is not one) */
    if (type_name.len < 2 || !type_name.data || !strchr("VvIUKFBCSAiudfrcR", type_name.data[0])) return false;
    return str_eq_cstr(type_name, "Void") || 
           str_eq_cstr(type_name, "void") || 
           str_eq_cstr(type_name, "Int64") || 
           str_eq_cstr(type_name, "Int") || 
           str_eq_cstr(type_name, "Int32") ||
           str_eq_cstr(type_name, "Int16") ||
           str_eq_cstr(type_name, "Int8") ||
           str_eq_cstr(type_name, "UInt64") ||
           str_eq_cstr(type_name, "UInt32") ||
           str_eq_cstr(type_name, "UInt16") ||
           str_eq_cstr(type_name, "UInt8") ||
           str_eq_cstr(type_name, "Id") ||
           str_eq_cstr(type_name, "Key") || 
           str_eq_cstr(type_name, "Float64") || 
           str_eq_cstr(type_name, "Float") || 
           str_eq_cstr(type_name, "Float32") || 
           str_eq_cstr(type_name, "Bool") || 
           str_eq_cstr(type_name, "Char32") ||
           str_eq_cstr(type_name, "Char") ||
           str_eq_cstr(type_name, "String") ||
           str_eq_cstr(type_name, "Buffer") ||
           str_eq_cstr(type_name, "Any") ||
           str_eq_cstr(type_name, "int64_t") ||
           str_eq_cstr(type_name, "int32_t") ||
           str_eq_cstr(type_name, "uint64_t") ||
           str_eq_cstr(type_name, "uint32_t") ||
           str_eq_cstr(type_name, "double") ||
           str_eq_cstr(type_name, "float") ||
           str_eq_cstr(type_name, "float") ||
           str_eq_cstr(type_name, "int8_t") ||
           str_eq_cstr(type_name, "rae_Bool") ||
           str_eq_cstr(type_name, "rae_Char") ||
           str_eq_cstr(type_name, "const_char_p") ||
           str_eq_cstr(type_name, "rae_String") ||
           str_eq_cstr(type_name, "const char*") ||
           str_eq_cstr(type_name, "RaeAny");
}

bool is_scalar_primitive_type(Str type_name) {
    /* (every name below is 2 to 7 letters and starts with I, U, F, B or C: most type names are not,
     * and this is asked for nearly every expression) */
    if (type_name.len < 2 || type_name.len > 7 || !type_name.data) return false;
    char first = type_name.data[0];
    if (first != 'I' && first != 'U' && first != 'F' && first != 'B' && first != 'C') return false;
    return str_eq_cstr(type_name, "Int") ||
           str_eq_cstr(type_name, "Int64") ||
           str_eq_cstr(type_name, "Int32") ||
           str_eq_cstr(type_name, "Int16") ||
           str_eq_cstr(type_name, "Int8") ||
           str_eq_cstr(type_name, "UInt64") ||
           str_eq_cstr(type_name, "UInt32") ||
           str_eq_cstr(type_name, "UInt16") ||
           str_eq_cstr(type_name, "UInt8") ||
           str_eq_cstr(type_name, "Id") ||
           str_eq_cstr(type_name, "Float") ||
           str_eq_cstr(type_name, "Float32") ||
           str_eq_cstr(type_name, "Float64") ||
           str_eq_cstr(type_name, "Bool") ||
           str_eq_cstr(type_name, "Char") ||
           str_eq_cstr(type_name, "Char32");
}


static void sanitize_mangled_name(char* name) {
    if (!name) return;
    for (char* p = name; *p; p++) {
        if (!isalnum(*p) && *p != '_') {
            *p = '_';
        }
    }
}

static Str get_base_type_name(const AstTypeRef* type) {
    if (!type) return (Str){0};
    if (type->parts) return type->parts->text;
    if (type->resolved_type) return type->resolved_type->name;
    return (Str){0};
}

static bool mangle_primitive_ref(const AstTypeRef* type, Str base, char* buf, size_t* pos, size_t cap) {
    bool is_prim = str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int64") ||
                   str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32") ||
                   str_eq_cstr(base, "Float64") ||
                   str_eq_cstr(base, "Bool") || str_eq_cstr(base, "String") ||
                   str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32");

    if (is_prim && (type->is_view || type->is_mod)) {
        *pos += snprintf(buf + *pos, cap - *pos, "rae_%s_", type->is_mod ? "Mod" : "View");
        if (str_eq_cstr(base, "Int") || str_eq_cstr(base, "Int64")) *pos += snprintf(buf + *pos, cap - *pos, "Int64");
        /* Float and Float32 are the same type, so they MUST mangle
         * identically; Float64 must not collide with them (it used to,
         * which would have given List(Float) and List(Float64) one
         * monomorphization with different element sizes). */
        else if (str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32")) *pos += snprintf(buf + *pos, cap - *pos, "Float");
        else if (str_eq_cstr(base, "Float64")) *pos += snprintf(buf + *pos, cap - *pos, "Float64");
        else if (str_eq_cstr(base, "Bool")) *pos += snprintf(buf + *pos, cap - *pos, "Bool");
        else if (str_eq_cstr(base, "String")) *pos += snprintf(buf + *pos, cap - *pos, "String");
        else if (str_eq_cstr(base, "Char") || str_eq_cstr(base, "Char32")) *pos += snprintf(buf + *pos, cap - *pos, "Char");
        return true;
    }
    return false;
}

static void mangle_type_recursive_specialized(CompilerContext* ctx, const struct AstIdentifierPart* generic_params, const AstTypeRef* concrete_args, const AstTypeRef* type, char* buf, size_t* pos, size_t cap);

/* Decide struct-rep for a CONCRETE (non-opt) payload ref: prefer the resolved
 * TypeInfo kind, else name (never true for a bare primitive/String/Any). */
static bool mangler_payload_is_struct_rep(const AstTypeRef* payload) {
    if (!payload) return false;
    const TypeInfo* ti = payload->resolved_type;
    // #960: a concrete arg INFERRED from a `mod`/`view` alias carries the
    // reference in its TypeInfo; the payload is its base (the mangled name
    // already strips the mode, so the rep judgment must agree).
    if (ti && ti->kind == TYPE_REF && ti->as.ref.base) ti = ti->as.ref.base;
    if (ti && ti->kind != TYPE_GENERIC_PARAM) {
        // #901: TYPE_BUFFER (Ptr and any Buffer(T)) is struct-rep too —
        // must agree with rae_typeinfo_opt_is_struct_rep (c_backend.c) and
        // type_mangle_recursive's TYPE_OPT case (type.c).
        return ti->kind == TYPE_STRUCT || ti->kind == TYPE_GENERIC_INST
            || ti->kind == TYPE_TASK || ti->kind == TYPE_ARRAY
            || ti->kind == TYPE_INT || ti->kind == TYPE_FLOAT
            || ti->kind == TYPE_FLOAT64 || ti->kind == TYPE_BOOL
            || ti->kind == TYPE_CHAR || ti->kind == TYPE_STRING
            || ti->kind == TYPE_BUFFER;
    }
    Str b = get_base_type_name(payload);
    if (b.len == 0) return false;
    /* #651: every non-`Any` payload is struct-rep. */
    if (str_eq_cstr(b, "Any") || str_eq_cstr(b, "RaeAny")
        || str_eq_cstr(b, "Buffer") || str_eq_cstr(b, "Void")
        || str_eq_cstr(b, "void")) return false;
    return true;
}

/* True iff `opt T` (value optional, not view/mod) uses the monomorphized
 * `struct rae_opt_<T> { rae_Bool has; T value; }` representation. Prefers the
 * resolved TypeInfo kind (set by sema) so this decision matches the TypeInfo
 * mangler in type.c and the backend byte-for-byte (#238). A generic-param
 * payload (`opt T` inside a template) resolves through the concrete args;
 * absent concrete args (template-level) it is treated as non-struct-rep since
 * such names are never emitted as real typedefs. */
static bool mangler_opt_is_struct_rep(const struct AstIdentifierPart* generic_params,
                                      const AstTypeRef* concrete_args,
                                      const AstTypeRef* type) {
    if (!type || !type->is_opt || type->is_view || type->is_mod) return false;
    const TypeInfo* base = type->resolved_type;
    if (base && base->kind == TYPE_OPT) base = base->as.opt.base;
    Str pname = {0};
    if (base && base->kind == TYPE_GENERIC_PARAM) pname = base->as.generic_param.param_name;
    else if (!base && type->parts && !type->parts->next) pname = type->parts->text;
    if (pname.len && generic_params) {
        const struct AstIdentifierPart* gp = generic_params;
        const AstTypeRef* ca = concrete_args;
        while (gp) {
            if (str_eq(gp->text, pname))
                return ca ? mangler_payload_is_struct_rep(ca) : false;
            gp = gp->next; if (ca) ca = ca->next;
        }
    }
    if (base && base->kind != TYPE_OPT && base->kind != TYPE_GENERIC_PARAM) {
        // #901: TYPE_BUFFER (Ptr and any Buffer(T)) is struct-rep too — see
        // the matching comment in mangler_payload_is_struct_rep above.
        return base->kind == TYPE_STRUCT || base->kind == TYPE_GENERIC_INST
            || base->kind == TYPE_TASK || base->kind == TYPE_ARRAY
            || base->kind == TYPE_INT || base->kind == TYPE_FLOAT
            || base->kind == TYPE_FLOAT64 || base->kind == TYPE_BOOL
            || base->kind == TYPE_CHAR || base->kind == TYPE_STRING
            || base->kind == TYPE_BUFFER;
    }
    Str b = get_base_type_name(type);
    if (b.len == 0) return false;
    /* #651: every non-`Any` payload is struct-rep. */
    if (str_eq_cstr(b, "Any") || str_eq_cstr(b, "RaeAny")
        || str_eq_cstr(b, "Buffer") || str_eq_cstr(b, "Void")
        || str_eq_cstr(b, "void")) return false;
    return true;
}

/* Fill `out` with the opt payload AstTypeRef (is_opt cleared). */
static AstTypeRef mangler_opt_payload(const AstTypeRef* type) {
    AstTypeRef payload = *type;
    payload.is_opt = false;
    payload.next = NULL;
    payload.resolved_type = (type->resolved_type && type->resolved_type->kind == TYPE_OPT)
        ? type->resolved_type->as.opt.base
        : (payload.parts ? NULL : type->resolved_type);
    return payload;
}

/* The cap of an `Array(T, cap: N)` value argument: the count sema folded onto
 * the node, or the literal itself when this copy of the ref was never
 * resolved (a template's own signature); -1 when unknown. */
static long long mangle_array_cap(const AstTypeRef* capa) {
    if (!capa) return -1;
    if (capa->value_is_folded) return (long long)capa->value_folded;
    if (capa->value_expr && capa->value_expr->kind == AST_EXPR_INTEGER) {
        char buf[32]; size_t n = capa->value_expr->as.integer.len < 31 ? capa->value_expr->as.integer.len : 31;
        memcpy(buf, capa->value_expr->as.integer.data, n); buf[n] = '\0';
        return strtoll(buf, NULL, 10);
    }
    return -1;
}


/* The cap of an Array type ref (resolved or merely written); -1 if it is not
 * an Array or the cap is unknown. Receiver-typed method dispatch uses it so
 * `Array(Float, cap: 16).copyAt` cannot bind to the cap-12 wrappers. */
long long rae_array_ref_cap(const AstTypeRef* type) {
    if (!type) return -1;
    const TypeInfo* at = type->resolved_type;
    if (at && at->kind == TYPE_REF) at = at->as.ref.base;
    if (at && at->kind == TYPE_ARRAY) return (long long)at->as.array.count;
    if (!str_eq_cstr(get_base_type_name(type), "Array")) return -1;
    for (const AstTypeRef* a = type->generic_args; a; a = a->next)
        if (a->is_value_arg) return mangle_array_cap(a);
    return -1;
}

static void mangle_type_recursive(CompilerContext* ctx, const struct AstIdentifierPart* generic_params, const AstTypeRef* type, char* buf, size_t* pos, size_t cap, bool force_erase) {
    (void)force_erase;
    if (!type) { *pos += snprintf(buf + *pos, cap - *pos, "int64_t"); return; }

    Str base = get_base_type_name(type);
    if (mangle_primitive_ref(type, base, buf, pos, cap)) return;
    // #901: the `opt` check MUST run before the Ptr shortcut below — `is_opt`
    // is a flag on this SAME typeref, not a separate wrapper node, so
    // `get_base_type_name` on `opt Ptr` still returns "Ptr" and the shortcut
    // used to fire first, naming `opt Ptr` "Buffer_void" — the IDENTICAL name
    // bare `Ptr` gets, so no `rae_opt_Buffer_void` struct type ever existed
    // and codegen's `.has`/`.value` struct-rep access on that name (a bare
    // `void*` typedef) was invalid C. Checking `is_opt` first recurses into
    // the payload (`mangler_opt_payload` clears `is_opt`), and THAT call
    // correctly hits the Ptr shortcut for the payload alone.
    if (type->is_opt && !type->is_view && !type->is_mod) {
        // Value optional: struct-rep -> rae_opt_<T>; else the inline RaeAny
        // box. Emit RaeAny (matching the C type) rather than the bare payload
        // so mangled names agree with type.c and the emitted representation.
        if (mangler_opt_is_struct_rep(generic_params, NULL, type)) {
            *pos += snprintf(buf + *pos, cap - *pos, "rae_opt_");
            AstTypeRef payload = mangler_opt_payload(type);
            mangle_type_recursive(ctx, generic_params, &payload, buf, pos, cap, force_erase);
        } else {
            *pos += snprintf(buf + *pos, cap - *pos, "RaeAny");
        }
        return;
    }
    /* Ptr resolves to Buffer(void). Use the same identifier-safe spelling as
     * TypeInfo mangling so List(Ptr)'s parsed and resolved forms name one C
     * specialization. Ordinary declarations still emit void* in c_backend. */
    if (str_eq_cstr(base, "Ptr")) {
        *pos += snprintf(buf + *pos, cap - *pos, "Buffer_void");
        return;
    }

    /* Array(T, cap: N) carries its count in the type, so delegate to the
     * TypeInfo mangler rather than walking generic_args here — the `cap:`
     * argument is a value, not a type, and would otherwise mangle as
     * "int64_t" and collide across every cap. */
    {
        const TypeInfo* at = type->resolved_type;
        /* `view`/`mod Array(...)` resolves to a TYPE_REF around the array. */
        if (at && at->kind == TYPE_REF) at = at->as.ref.base;
        /* A template's own `Array(T, cap: N)` resolved with T still a type
         * parameter (or nothing); mangle it from the written arguments below
         * so the specialization substitutes T. */
        bool elem_is_param = at && at->kind == TYPE_ARRAY
            && (at->as.array.base->kind == TYPE_GENERIC_PARAM || at->as.array.base->kind == TYPE_VOID);
        if (at && at->kind == TYPE_ARRAY && !elem_is_param) {
            Str m = type_mangle_name(ctx->ast_arena, (TypeInfo*)at);
            *pos += snprintf(buf + *pos, cap - *pos, "%.*s", (int)m.len, m.data);
            return;
        }
        /* Unresolved copy of an Array ref (internal clones do not always
         * carry resolved_type). Mangle from the written arguments, using the
         * count sema folded onto the value-argument node. Without this the
         * `cap:` argument mangles as "int64_t" and every cap collides. */
        if (str_eq_cstr(base, "Array")) {
            const AstTypeRef* elem = NULL; const AstTypeRef* capa = NULL;
            for (const AstTypeRef* a = type->generic_args; a; a = a->next) {
                if (a->is_value_arg) { if (!capa) capa = a; }
                else if (!elem) elem = a;
            }
            long long count = mangle_array_cap(capa);
            if (elem && count >= 0) {
                *pos += snprintf(buf + *pos, cap - *pos, "rae_Array_");
                mangle_type_recursive(ctx, generic_params, elem, buf, pos, cap, false);
                *pos += snprintf(buf + *pos, cap - *pos, "_%lld", count);
                return;
            }
        }
    }

    if (!type->parts) {
        if (type->resolved_type) {
            Str m = type_mangle_name(ctx->ast_arena, type->resolved_type);
            *pos += snprintf(buf + *pos, cap - *pos, "%.*s", (int)m.len, m.data);
            return;
        }
        *pos += snprintf(buf + *pos, cap - *pos, "int64_t");
        return;
    }

    const char* mapped = map_rae_type_to_c(base);
    if (mapped) {
        if (str_eq_cstr(base, "String")) *pos += snprintf(buf + *pos, cap - *pos, "rae_String");
        else if (str_eq_cstr(base, "Buffer")) {
            Str arg_base = {0};
            if (type->generic_args) arg_base = get_base_type_name(type->generic_args);
            if (arg_base.len == 0 || str_eq_cstr(arg_base, "Any") || str_eq_cstr(arg_base, "RaeAny")) {
                *pos += snprintf(buf + *pos, cap - *pos, "void_p");
                return;
            }
            *pos += snprintf(buf + *pos, cap - *pos, "rae_Buffer");
        } else {
            *pos += snprintf(buf + *pos, cap - *pos, "%s", mapped);
        }
    } else if (mangle_is_c_scalar_spelling(base) || str_starts_with_cstr(base, "rae_")) {
        *pos += snprintf(buf + *pos, cap - *pos, "%.*s", (int)base.len, base.data);
    } else {
        *pos += snprintf(buf + *pos, cap - *pos, "rae_%.*s", (int)base.len, base.data);
    }
    
    if (type->generic_args) {
        *pos += snprintf(buf + *pos, cap - *pos, "_");
        for (const AstTypeRef* a = type->generic_args; a; a = a->next) {
            mangle_type_recursive(ctx, generic_params, a, buf, pos, cap, false);
            if (a->next) *pos += snprintf(buf + *pos, cap - *pos, "_");
        }
    }
}

static void mangle_type_recursive_specialized(CompilerContext* ctx, const struct AstIdentifierPart* generic_params, const AstTypeRef* concrete_args, const AstTypeRef* type, char* buf, size_t* pos, size_t cap) {
    if (!type) { *pos += snprintf(buf + *pos, cap - *pos, "int64_t"); return; }

    Str base = get_base_type_name(type);
    if (mangle_primitive_ref(type, base, buf, pos, cap)) return;
    // #901: check `is_opt` before the Ptr shortcut below — see the identical
    // comment in mangle_type_recursive. Inside a generic specialization
    // (T=Ptr), `opt T`'s base name is ALSO "Ptr", so without this ordering
    // `opt Ptr` mangled to the same "Buffer_void" name as bare `Ptr`, and
    // codegen's struct-rep `.has`/`.value` access on that bare-pointer
    // typedef was invalid C (List(Ptr).copyAt/get/first/last...).
    if (type->is_opt && !type->is_view && !type->is_mod) {
        if (mangler_opt_is_struct_rep(generic_params, concrete_args, type)) {
            *pos += snprintf(buf + *pos, cap - *pos, "rae_opt_");
            AstTypeRef payload = mangler_opt_payload(type);
            mangle_type_recursive_specialized(ctx, generic_params, concrete_args, &payload, buf, pos, cap);
        } else {
            *pos += snprintf(buf + *pos, cap - *pos, "RaeAny");
        }
        return;
    }
    /* Keep the parsed Ptr spelling identical to its resolved Buffer(void)
     * TypeInfo spelling inside generic specializations. */
    if (str_eq_cstr(base, "Ptr")) {
        *pos += snprintf(buf + *pos, cap - *pos, "Buffer_void");
        return;
    }

    /* Array(T, cap: N) carries its count in the type, so delegate to the
     * TypeInfo mangler rather than walking generic_args here — the `cap:`
     * argument is a value, not a type, and would otherwise mangle as
     * "int64_t" and collide across every cap. */
    {
        const TypeInfo* at = type->resolved_type;
        /* `view`/`mod Array(...)` resolves to a TYPE_REF around the array. */
        if (at && at->kind == TYPE_REF) at = at->as.ref.base;
        /* A template's own `Array(T, cap: N)` resolved with T still a type
         * parameter (or nothing); mangle it from the written arguments below
         * so the specialization substitutes T. */
        bool elem_is_param = at && at->kind == TYPE_ARRAY
            && (at->as.array.base->kind == TYPE_GENERIC_PARAM || at->as.array.base->kind == TYPE_VOID);
        if (at && at->kind == TYPE_ARRAY && !elem_is_param) {
            Str m = type_mangle_name(ctx->ast_arena, (TypeInfo*)at);
            *pos += snprintf(buf + *pos, cap - *pos, "%.*s", (int)m.len, m.data);
            return;
        }
        /* Unresolved copy of an Array ref (internal clones do not always
         * carry resolved_type). Mangle from the written arguments, using the
         * count sema folded onto the value-argument node. Without this the
         * `cap:` argument mangles as "int64_t" and every cap collides. */
        if (str_eq_cstr(base, "Array")) {
            const AstTypeRef* elem = NULL; const AstTypeRef* capa = NULL;
            for (const AstTypeRef* a = type->generic_args; a; a = a->next) {
                if (a->is_value_arg) { if (!capa) capa = a; }
                else if (!elem) elem = a;
            }
            long long count = mangle_array_cap(capa);
            if (elem && count >= 0) {
                *pos += snprintf(buf + *pos, cap - *pos, "rae_Array_");
                mangle_type_recursive_specialized(ctx, generic_params, concrete_args, elem, buf, pos, cap);
                *pos += snprintf(buf + *pos, cap - *pos, "_%lld", count);
                return;
            }
        }
    }

    if (!type->parts) {
        if (type->resolved_type) {
            if (type->resolved_type->kind == TYPE_GENERIC_PARAM && generic_params) {
                const struct AstIdentifierPart* gp = generic_params;
                const AstTypeRef* arg = concrete_args;
                while (gp) {
                    if (str_eq(gp->text, type->resolved_type->as.generic_param.param_name)) {
                        if (arg) { mangle_type_recursive_specialized(ctx, NULL, NULL, arg, buf, pos, cap); return; }
                        break;
                    }
                    gp = gp->next; if (arg) arg = arg->next;
                }
            }
            Str m = type_mangle_name(ctx->ast_arena, type->resolved_type);
            *pos += snprintf(buf + *pos, cap - *pos, "%.*s", (int)m.len, m.data);
            return;
        }
        *pos += snprintf(buf + *pos, cap - *pos, "int64_t");
        return;
    }

    if (generic_params) {
        const struct AstIdentifierPart* gp = generic_params;
        const AstTypeRef* arg = concrete_args;
        while (gp) {
            if (str_eq(gp->text, base)) {
                if (arg) { mangle_type_recursive_specialized(ctx, NULL, NULL, arg, buf, pos, cap); return; }
                else { *pos += snprintf(buf + *pos, cap - *pos, "rae_%.*s", (int)base.len, base.data); return; }
            }
            gp = gp->next; if (arg) arg = arg->next;
        }
    }

    const char* mapped = map_rae_type_to_c(base);
    if (mapped) {
        if (str_eq_cstr(base, "String")) *pos += snprintf(buf + *pos, cap - *pos, "rae_String");
        else if (str_eq_cstr(base, "Buffer")) {
            Str arg_base = {0};
            if (type->generic_args) arg_base = get_base_type_name(type->generic_args);
            if (arg_base.len == 0 || str_eq_cstr(arg_base, "Any") || str_eq_cstr(arg_base, "RaeAny")) {
                *pos += snprintf(buf + *pos, cap - *pos, "void_p");
                return;
            }
            *pos += snprintf(buf + *pos, cap - *pos, "rae_Buffer");
        } else {
            *pos += snprintf(buf + *pos, cap - *pos, "%s", mapped);
        }
    } else if (mangle_is_c_scalar_spelling(base) || str_starts_with_cstr(base, "rae_")) {
        *pos += snprintf(buf + *pos, cap - *pos, "%.*s", (int)base.len, base.data);
    } else {
        *pos += snprintf(buf + *pos, cap - *pos, "rae_%.*s", (int)base.len, base.data);
    }

    if (type->generic_args) {
        *pos += snprintf(buf + *pos, cap - *pos, "_");
        for (const AstTypeRef* a = type->generic_args; a; a = a->next) {
            mangle_type_recursive_specialized(ctx, generic_params, concrete_args, a, buf, pos, cap);
            if (a->next) *pos += snprintf(buf + *pos, cap - *pos, "_");
        }
    }
}

const char* rae_mangle_type_specialized(CompilerContext* ctx, const AstIdentifierPart* generic_params, const AstTypeRef* concrete_args, const AstTypeRef* type) {
    char buf[1024]; size_t pos = 0;
    mangle_type_recursive_specialized(ctx, generic_params, concrete_args, type, buf, &pos, sizeof(buf));
    char* result = arena_alloc(ctx->ast_arena, pos + 1); memcpy(result, buf, pos + 1);
    sanitize_mangled_name(result); return result;
}

const char* rae_mangle_type_ext(CompilerContext* ctx, const struct AstIdentifierPart* generic_params, const AstTypeRef* type, bool force_erase) {
    char buf[1024]; size_t pos = 0;
    mangle_type_recursive(ctx, generic_params, type, buf, &pos, sizeof(buf), force_erase);
    char* result = arena_alloc(ctx->ast_arena, pos + 1); memcpy(result, buf, pos + 1);
    sanitize_mangled_name(result); return result;
}

const char* rae_mangle_type(CompilerContext* ctx, const struct AstIdentifierPart* generic_params, const AstTypeRef* type) {
    return rae_mangle_type_ext(ctx, generic_params, type, false);
}

// A public-API extern from a stdlib module (lives in lib/, not core/raylib, not
// internal rae_/__ plumbing) binds to the namespace-qualified C symbol
// `rae_ext_<module-path>_<name>` (docs/module-namespacing.md, Option B). The
// FULL module path is encoded — a subfolder package (`compress/oracle`) is
// namespaced exactly like a top-level one (`image`), so the namespace never
// disappears for nested packages. Used to (a) keep find_raylib_mapping from
// hijacking de-prefixed names that collide with raylib's API (initWindow,
// isKeyDown, …) and (b) emit the qualified symbol below.
static bool is_namespaced_stdlib_extern(const AstFuncDecl* func) {
    if (!func->is_extern || !func->module_name || !func->origin_file) return false;
    if (strncmp(func->module_name, "core/", 5) == 0 || strcmp(func->module_name, "Raylib") == 0) return false;  // #818: core is a package
    if (str_starts_with_cstr(func->name, "rae_") || str_starts_with_cstr(func->name, "__")) return false;
    return strstr(func->origin_file, "/lib/") != NULL || strncmp(func->origin_file, "lib/", 4) == 0;
}

// Encode a module path into a C-symbol-safe prefix: path separators become '_'.
// Only separators are translated (underscores within a segment are left as-is),
// so a top-level module keeps its name verbatim (`sdf_text` -> `sdf_text`) and a
// subfolder package is flattened (`compress/oracle` -> `compress_oracle`). The
// mapping is non-injective only if two distinct paths align a '/' with a '_';
// rae_check_module_symbol_collisions() (main.c) rejects that at build time, so
// distinct legal paths can never silently produce the same C symbol.
void rae_mangle_module_path(const char* module_path, char* out, size_t out_cap) {
    size_t j = 0;
    for (size_t i = 0; module_path[i] && j + 1 < out_cap; i++) {
        char c = module_path[i];
        out[j++] = (c == '/' || c == '\\') ? '_' : c;
    }
    out[j] = '\0';
}

/* Prefix a defined (non-extern) function's C symbol with its module.
 *
 * Without this, two functions in DIFFERENT modules with the same name and
 * the same parameter types mangle to one symbol — `vec4.create(x,y,z,w)`
 * and `quat.create(x,y,z,w)` both became
 * `rae_create_rae_View_Float_x4` and the C compiler reported "conflicting
 * types". The mangler encoded parameters but not provenance, which silently
 * required every module in a program to have globally-unique signatures.
 * That constraint gets worse the more parallel value types lib/ grows, and
 * it is the wrong shape for a language with modules.
 *
 * Externs are deliberately untouched: their symbols name real C runtime
 * entry points and are not ours to rename. The entry/project module has no
 * module_name, so `main` and single-file programs mangle exactly as before.
 * Queue #362. */
static size_t mangle_func_name(const AstFuncDecl* func, char* buf, size_t cap) {
    if (str_starts_with_cstr(func->name, "rae_")) {
        return snprintf(buf, cap, "%.*s_", (int)func->name.len, func->name.data);
    }
    if (func->module_name && func->module_name[0]) {
        char mp[256];
        rae_mangle_module_path(func->module_name, mp, sizeof(mp));
        return snprintf(buf, cap, "rae_%s_%.*s_", mp, (int)func->name.len, func->name.data);
    }
    return snprintf(buf, cap, "rae_%.*s_", (int)func->name.len, func->name.data);
}

/* The module and the name; and the parameter names, of overloads that differ
 * only in them */
static size_t mangle_func_prefix(CompilerContext* ctx, const AstFuncDecl* func,
                                 char* buf, size_t cap) {
    (void)ctx;
    size_t pos = mangle_func_name(func, buf, cap);
    bool labels = func->labels_in_c_name
        || (func->generic_template && func->generic_template->kind == AST_DECL_FUNC
            && func->generic_template->as.func_decl.labels_in_c_name);
    for (const AstParam* p = labels ? func->params : NULL; p && pos < cap; p = p->next)
        pos += snprintf(buf + pos, cap - pos, "%.*s_", (int)p->name.len, p->name.data);
    return pos < cap ? pos : cap - 1;
}

const char* rae_mangle_function(CompilerContext* ctx, const AstFuncDecl* func) {
    if (!func) return "unknown";
    if (func->specialization_args) return rae_mangle_specialized_function(ctx, func, func->specialization_args);
    // Explicit C ABI symbol via `extern("name")` (general FFI, #497) wins over
    // every default scheme below: the binding names a real C entry point
    // directly (wgpuDeviceCreateBuffer, SDL_CreateWindow, …) with no rae_ext_
    // prefix and no shim. Only set on externs by the parser.
    if (func->is_extern && func->extern_symbol) {
        size_t n = strlen(func->extern_symbol);
        char* res = arena_alloc(ctx->ast_arena, n + 1);
        memcpy(res, func->extern_symbol, n + 1);
        return res;
    }
    if (func->is_extern) {
        Str name = func->name; const char* mapped = NULL;
        if (str_eq_cstr(name, "sleep") || str_eq_cstr(name, "sleepMs")) mapped = "rae_ext_rae_sleep";
        else if (str_eq_cstr(name, "rae_str") || str_eq_cstr(name, "str")) mapped = "rae_ext_rae_str";
        else if (str_eq_cstr(name, "rae_str_len") || str_eq_cstr(name, "str_len")) mapped = "rae_ext_rae_str_len";
        else if (str_eq_cstr(name, "rae_str_concat") || str_eq_cstr(name, "str_concat")) mapped = "rae_ext_rae_str_concat";
        else if (str_eq_cstr(name, "rae_str_sub") || str_eq_cstr(name, "str_sub")) mapped = "rae_ext_rae_str_sub";
        else if (str_eq_cstr(name, "rae_str_to_f64") || str_eq_cstr(name, "str_to_float")) mapped = "rae_ext_rae_str_to_f64";
        else if (str_eq_cstr(name, "getEnv")) mapped = "rae_ext_rae_sys_get_env";
        else if (str_eq_cstr(name, "exit")) mapped = "rae_ext_rae_sys_exit";
        else if (str_eq_cstr(name, "readFile")) mapped = "rae_ext_rae_sys_read_file";
        else if (str_eq_cstr(name, "writeFile")) mapped = "rae_ext_rae_sys_write_file";
        else if (str_eq_cstr(name, "nextTick")) mapped = "rae_ext_nextTick";
        else if (str_eq_cstr(name, "nowMs")) mapped = "rae_ext_nowMs";
        else if (str_eq_cstr(name, "rae_int_to_float")) mapped = "rae_ext_rae_int_to_float";
        else if (str_eq_cstr(name, "readChar")) mapped = "rae_ext_rae_io_read_char";
        // math.* now uses the namespace rule below (rae_ext_Math_<name>).
        else if (str_eq_cstr(name, "__buf_alloc")) mapped = "rae_ext___buf_alloc";
        else if (str_eq_cstr(name, "__buf_free")) mapped = "rae_ext___buf_free";
        else if (str_eq_cstr(name, "__buf_set")) mapped = "rae_ext___buf_set";
        else if (str_eq_cstr(name, "__buf_get")) mapped = "rae_ext___buf_get";
        else if (str_eq_cstr(name, "__buf_copy")) mapped = "rae_ext___buf_copy";
        else if (str_eq_cstr(name, "__buf_resize")) mapped = "rae_ext___buf_resize";

        if (mapped) { char* res = arena_alloc(ctx->ast_arena, strlen(mapped) + 1); strcpy(res, mapped); return res; }
        // Namespace-qualified stdlib extern -> rae_ext_<module-path>_<name> (the
        // full module path is the namespace all the way down to the C ABI; no
        // mapping table). Subfolder packages flatten via rae_mangle_module_path.
        if (is_namespaced_stdlib_extern(func)) {
            size_t mlen = strlen(func->module_name);
            char* mp = arena_alloc(ctx->ast_arena, mlen + 1);
            rae_mangle_module_path(func->module_name, mp, mlen + 1);
            size_t cap = strlen(mp) + func->name.len + 12;
            char* res = arena_alloc(ctx->ast_arena, cap);
            snprintf(res, cap, "rae_ext_%s_%.*s", mp, (int)func->name.len, func->name.data);
            return res;
        }
        if (str_starts_with_cstr(func->name, "rae_ext_")) { char* res = arena_alloc(ctx->ast_arena, func->name.len + 1); sprintf(res, "%.*s", (int)func->name.len, func->name.data); return res; }
        char* res = arena_alloc(ctx->ast_arena, func->name.len + 9); sprintf(res, "rae_ext_%.*s", (int)func->name.len, func->name.data); return res;
    }

    char buf[2048]; size_t pos = mangle_func_prefix(ctx, func, buf, sizeof(buf));
    for (const AstParam* p = func->params; p; p = p->next) { const char* mangled_param = rae_mangle_type(ctx, func->generic_params, p->type); pos += snprintf(buf + pos, sizeof(buf) - pos, "%s_", mangled_param); }
    char* result = arena_alloc(ctx->ast_arena, pos + 1); memcpy(result, buf, pos + 1);
    sanitize_mangled_name(result); return result;
}

/* While the C is written (mangle_memo_begin / _end, around c_backend_emit_module) an instance's name
 * is kept by its (function, arguments) pointers: the prototypes, the bodies, the calls and the sema
 * instance check each mangled the same pair again (6 % of a dev build of 106). Sema may still
 * resolve the refs before that, so the memo is off outside the emit. */
typedef struct { const AstFuncDecl* func; const AstTypeRef* args; const char* name; } MangleMemo;
static MangleMemo* s_mangle_memo = NULL;
static size_t s_mangle_memo_cap = 0, s_mangle_memo_count = 0;
static bool s_mangle_memo_on = false;

void mangle_memo_begin(void) { s_mangle_memo_on = true; }

void mangle_memo_end(void) {
    s_mangle_memo_on = false;
    free(s_mangle_memo);
    s_mangle_memo = NULL;
    s_mangle_memo_cap = s_mangle_memo_count = 0;
}

static MangleMemo* mangle_memo_slot(MangleMemo* slots, size_t cap, const AstFuncDecl* func, const AstTypeRef* args) {
    uintptr_t key = (uintptr_t)func * 31u ^ (uintptr_t)args;
    key ^= key >> 17; key *= 0xed5ad4bbu; key ^= key >> 11;
    for (size_t i = (size_t)key & (cap - 1);; i = (i + 1) & (cap - 1)) {
        if (!slots[i].func || (slots[i].func == func && slots[i].args == args)) return &slots[i];
    }
}

static const char* rae_mangle_specialized_function_uncached(CompilerContext* ctx, const AstFuncDecl* func,
                                                            const AstTypeRef* concrete_args);

const char* rae_mangle_specialized_function(CompilerContext* ctx, const AstFuncDecl* func, const AstTypeRef* concrete_args) {
    if (!s_mangle_memo_on || !func || !concrete_args) return rae_mangle_specialized_function_uncached(ctx, func, concrete_args);
    if ((s_mangle_memo_count + 1) * 2 > s_mangle_memo_cap) {
        size_t cap = s_mangle_memo_cap ? s_mangle_memo_cap * 2 : 4096;
        MangleMemo* slots = calloc(cap, sizeof(MangleMemo));
        for (size_t i = 0; i < s_mangle_memo_cap; i++)
            if (s_mangle_memo[i].func) *mangle_memo_slot(slots, cap, s_mangle_memo[i].func, s_mangle_memo[i].args) = s_mangle_memo[i];
        free(s_mangle_memo);
        s_mangle_memo = slots;
        s_mangle_memo_cap = cap;
    }
    MangleMemo* slot = mangle_memo_slot(s_mangle_memo, s_mangle_memo_cap, func, concrete_args);
    if (slot->func) return slot->name;
    const char* name = rae_mangle_specialized_function_uncached(ctx, func, concrete_args);
    slot = mangle_memo_slot(s_mangle_memo, s_mangle_memo_cap, func, concrete_args);
    if (!slot->func) s_mangle_memo_count++;
    *slot = (MangleMemo){ func, concrete_args, name };
    return name;
}

static const char* rae_mangle_specialized_function_uncached(CompilerContext* ctx, const AstFuncDecl* func,
                                                            const AstTypeRef* concrete_args) {
    if (!func) return "unknown";
    if (!concrete_args) return rae_mangle_function(ctx, func);
    /* An instance is named from its template, whose parameters still say `T`:
     * its own say `view Int`, which names another C type than `view T` of Int */
    if (func->generic_template && func->generic_template->kind == AST_DECL_FUNC)
        func = &func->generic_template->as.func_decl;

    char buf[2048]; size_t pos = mangle_func_prefix(ctx, func, buf, sizeof(buf));

    const AstIdentifierPart* gp = func->generic_params;
    if (!gp && func->generic_template && func->generic_template->kind == AST_DECL_FUNC) gp = func->generic_template->as.func_decl.generic_params;

    for (const AstTypeRef* a = concrete_args; a; a = a->next) { const char* mangled_arg = rae_mangle_type_specialized(ctx, NULL, NULL, a); pos += snprintf(buf + pos, sizeof(buf) - pos, "%s_", mangled_arg); }
    for (const AstParam* p = func->params; p; p = p->next) { const char* mangled_param = rae_mangle_type_specialized(ctx, gp, concrete_args, p->type); pos += snprintf(buf + pos, sizeof(buf) - pos, "%s_", mangled_param); }

    char* result = arena_alloc(ctx->ast_arena, pos + 1); memcpy(result, buf, pos + 1);
    sanitize_mangled_name(result); return result;
}
