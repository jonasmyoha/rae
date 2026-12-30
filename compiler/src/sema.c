#include <sys/stat.h>
#include "sema.h"
#include "c_binary.h"
#include "rae_deps.h"
#include "array_methods.h"
#include "shader_compose.h"
#include "type.h"
#include "ast.h"
#include "ast_clone.h"
#include "diag.h"
#include "mangler.h"
#include "ownership.h"
#include "c_backend.h"
#include "c_decl_index.h"
#include "progress.h"
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>

// Origin-file of the function currently being analyzed. Set/restored
// in sema_analyze_decl's AST_DECL_FUNC arm; read by the call-site
// check that forbids raw rae_ext_rae_buf_set with cascade-drop element
// types outside stdlib. NULL = unknown / top-level scope.
static const char* s_current_decl_origin = NULL;
// #960: the parameter list of the function whose body is being analyzed, so
// `typeName(param)` can read the param's WRITTEN type (an enum resolves to
// Void in TypeInfo, so the type ref is the only place its name survives).
static const AstParam* s_current_params = NULL;
static const AstIdentifierPart* s_current_generic_params = NULL;
/* the function whose body is being analyzed (an instance's copy: its template and type arguments) */
static const AstFuncDecl* s_current_func = NULL;

// #815: the file a diagnostic should name. After merge_module_graph the merged
// AstModule's file_path is only the LAST-loaded file, so in a multi-file project
// an error in any earlier file would be reported against the wrong path (with
// the wrong file's source line under the caret). Decls carry their own
// origin_file (stamped at merge, preserved through specialization) and
// sema_analyze_decl keeps the decl being analyzed in s_current_decl_origin —
// prefer that; fall back to the module path only when no decl is current.
static const char* sema_diag_file(const AstModule* module) {
    if (s_current_decl_origin) return s_current_decl_origin;
    return module ? module->file_path : NULL;
}
/* Module under analysis, so deep helpers (ensure_type_match) can flag a
 * hard error and actually fail the build rather than just printing. */
static AstModule* s_current_module = NULL;
static CompilerContext* s_lifecycle_ctx = NULL;  /* #881: the context for lifecycle lookups in literal checks */
static struct SymbolTable* s_lifecycle_symbols = NULL;  /* #880: the module's symbols, for `create` resolution from literal fields */

/* True while analyzing an `if let` binding statement. There, an `opt T`
 * initializer bound to a non-optional name is the NARROWING itself (the
 * value is unwrapped inside the success branch), so ensure_type_match must
 * keep the old unbox behavior instead of erroring "optional not unwrapped".
 * Set/restored around the binding analysis in the AST_STMT_IF arm. */
static bool s_in_if_let_binding = false;

/* The one expression that may be a call returning nothing: the root of an
 * expression statement, or the call a `spawn` runs (sema_check_void_value). */
static const AstExpr* s_void_ok_expr = NULL;

/* Loop nesting depth during statement analysis, so `break`/`continue`
 * can be rejected outside any loop. Balanced increment/decrement around
 * each loop body; there are no nested function bodies, so it returns to
 * 0 between top-level function analyses. */
static int s_loop_depth = 0;
/* Several labeled results (sema_results.inc): those of the function being analyzed,
 * NULL for one result or none; and the call a destructuring statement takes apart,
 * the one place such a call may stand */
static const AstReturnItem* s_current_results = NULL;
static const AstExpr* s_destructured_call = NULL;
static const AstExpr* s_spawned_call = NULL;  /* the call a `spawn` starts */
/* Inside an instance of a generic function being analyzed (sema_analyze_instance).
 * What it finds is not registered for the C: the backend finds what it emits
 * (docs/generic-instances-design.md, steps 4 and 5). */
static int s_instance_depth = 0;
static void sema_register_generic_type(CompilerContext* ctx, const AstTypeRef* type) {
    if (s_instance_depth == 0) register_generic_type(ctx, type);
}
static void sema_register_function_specialization(CompilerContext* ctx, const AstFuncDecl* decl, const AstTypeRef* args) {
    if (s_instance_depth == 0) register_function_specialization(ctx, decl, args);
}
static int s_defer_depth = 0;  // inside a `defer { }`: no way out of it but its end

/* #868/#877 unsafe boundary, unconditional for every source file (the staged
 * source-file adoption bypass was removed by #877). Unsafe function bodies
 * intentionally start at depth zero: their raw operations still need local
 * unsafe blocks. */
static bool s_unsafe_checks_enabled = true;
static int s_unsafe_depth = 0;

static bool sema_is_raw_ptr_type(const TypeInfo* type) {
    while (type && type->kind == TYPE_REF) type = type->as.ref.base;
    return type && type->kind == TYPE_BUFFER && type->as.buffer.base
        && type->as.buffer.base->kind == TYPE_VOID;
}

static bool sema_is_ptr_value_type(const TypeInfo* type) {
    while (type && type->kind == TYPE_REF) type = type->as.ref.base;
    if (type && type->kind == TYPE_OPT) type = type->as.opt.base;
    return sema_is_raw_ptr_type(type);
}

static bool sema_type_contains_ptr(const TypeInfo* type, int depth) {
    if (!type || depth > 32) return false;
    while (type->kind == TYPE_REF) type = type->as.ref.base;
    if (sema_is_raw_ptr_type(type)) return true;
    if (type->kind == TYPE_OPT) return sema_type_contains_ptr(type->as.opt.base, depth + 1);
    if (type->kind == TYPE_ARRAY) return sema_type_contains_ptr(type->as.array.base, depth + 1);
    if ((type->kind == TYPE_STRUCT || type->kind == TYPE_GENERIC_INST)
        && type->as.structure.decl) {
        for (const AstTypeField* field = type->as.structure.decl->as.type_decl.fields;
             field; field = field->next) {
            TypeInfo* field_type = field->type ? field->type->resolved_type : NULL;
            if (sema_type_contains_ptr(field_type, depth + 1)) return true;
        }
        for (size_t i = 0; i < type->as.structure.generic_count; i++)
            if (sema_type_contains_ptr(type->as.structure.generic_args[i], depth + 1)) return true;
    }
    return false;
}

// #928: locate the dotted FIELD PATH to the first raw Ptr found inside
// `type`, so the unsafe-boundary diagnostics below can say which field to
// wrap instead of making the reader grep lib/ for `: Ptr`. Walks the same
// shape as sema_type_contains_ptr (ref/opt/array transparently, then struct
// fields) but tracks the chain of field names and the innermost field's own
// declared site. Returns false — leaving `out_path` untouched — when no
// NAMED field reaches the Ptr: `Array(Ptr, cap: N)` and `List(Ptr)` hold
// their Ptr as a container ELEMENT type (sema_type_contains_ptr's separate
// generic_args fallback), not a struct field, so there is nothing to name;
// the original, shorter message is still accurate for those.
static bool sema_find_ptr_field_path(const TypeInfo* type, int depth,
                                     char* out_path, size_t out_cap,
                                     const char** out_file, size_t* out_line) {
    if (!type || depth > 32 || out_cap == 0) return false;
    while (type->kind == TYPE_REF) type = type->as.ref.base;
    if (sema_is_raw_ptr_type(type)) { out_path[0] = '\0'; return true; }
    if (type->kind == TYPE_OPT)
        return sema_find_ptr_field_path(type->as.opt.base, depth + 1, out_path, out_cap, out_file, out_line);
    if (type->kind == TYPE_ARRAY)
        return sema_find_ptr_field_path(type->as.array.base, depth + 1, out_path, out_cap, out_file, out_line);
    if ((type->kind == TYPE_STRUCT || type->kind == TYPE_GENERIC_INST) && type->as.structure.decl) {
        for (const AstTypeField* field = type->as.structure.decl->as.type_decl.fields;
             field; field = field->next) {
            TypeInfo* field_type = field->type ? field->type->resolved_type : NULL;
            if (!field_type || !sema_type_contains_ptr(field_type, depth + 1)) continue;
            char sub[256];
            if (!sema_find_ptr_field_path(field_type, depth + 1, sub, sizeof sub, out_file, out_line)) continue;
            if (sub[0])
                snprintf(out_path, out_cap, "%.*s.%s", (int)field->name.len, field->name.data, sub);
            else {
                // This field's OWN type (after ref/opt/array unwrap) is the
                // raw Ptr — the innermost hit, so its declared site is the
                // one to report (a deeper struct hit already set it below).
                snprintf(out_path, out_cap, "%.*s", (int)field->name.len, field->name.data);
                if (out_file) *out_file = type->as.structure.decl->origin_file;
                if (out_line) *out_line = field->type->line;
            }
            return true;
        }
    }
    return false;
}

// Appends "; field <path> is Ptr (declared <file>:<line>)" to `base_message`
// when `sema_find_ptr_field_path` names one; otherwise `msg_out` is exactly
// `base_message` (an unnamed container element still gets the plain message).
static void sema_unsafe_ptr_message(const TypeInfo* type, const char* base_message,
                                    char* msg_out, size_t msg_cap) {
    char path[256]; const char* file = NULL; size_t line = 0;
    if (type && sema_find_ptr_field_path(type, 0, path, sizeof path, &file, &line) && path[0]) {
        snprintf(msg_out, msg_cap, "%s; field %s is Ptr (declared %s:%zu)",
                 base_message, path, file ? diag_simplify_path(file) : "?", line);
    } else {
        snprintf(msg_out, msg_cap, "%s", base_message);
    }
}

static bool sema_default_constructs_ptr(const TypeInfo* type, int depth) {
    if (!type || depth > 32) return false;
    while (type->kind == TYPE_REF) type = type->as.ref.base;
    if (sema_is_raw_ptr_type(type)) return true;
    if (type->kind == TYPE_OPT) return false; /* default is none: no payload */
    if (type->kind == TYPE_ARRAY) return sema_default_constructs_ptr(type->as.array.base, depth + 1);
    if ((type->kind == TYPE_STRUCT || type->kind == TYPE_GENERIC_INST)
        && type->as.structure.decl) {
        Str name = type->as.structure.decl->as.type_decl.name;
        if (str_eq_cstr(name, "List")) return false; /* empty: no element */
        for (const AstTypeField* field = type->as.structure.decl->as.type_decl.fields;
             field; field = field->next) {
            TypeInfo* field_type = field->type ? field->type->resolved_type : NULL;
            if (sema_default_constructs_ptr(field_type, depth + 1)) return true;
        }
    }
    return false;
}

static void sema_unsafe_error(AstModule* module, size_t line, size_t column,
                              const char* message) {
    if (!s_unsafe_checks_enabled || s_unsafe_depth > 0) return;
    diag_error(sema_diag_file(module), (int)line, (int)column, message);
    if (module) module->had_error = true;
}

// Per-file import/open directives (docs/module-namespacing.md). Registered from
// the module graph before sema; consulted via s_current_decl_origin so a call
// resolves names against ITS file's imports (aliases, open-vs-import). Auto-
// loaded modules are auto-opened, so they need no per-file directive.
typedef struct SemaFileScope {
    const char* file;
    AstImport* imports;
    struct SemaFileScope* next;
} SemaFileScope;
static SemaFileScope* s_file_scopes = NULL;
static AstImport* sema_imports_for_file(const char* file);  // fwd: used by eligibility helpers below

// Prelude packages (the intentional auto-load set) — opened for every file.
typedef struct SemaGlobalOpen { const char* module; struct SemaGlobalOpen* next; } SemaGlobalOpen;
static SemaGlobalOpen* s_global_opens = NULL;

// Modules every file imports without opening them (`Target`): qualified only.
static SemaGlobalOpen* s_global_imports = NULL;

static const char* s_last_scope_file;
static struct SemaFileScope* s_last_scope;
void sema_reset_file_scopes(void) {
    s_file_scopes = NULL; s_global_opens = NULL; s_global_imports = NULL;
    s_last_scope_file = NULL; s_last_scope = NULL;
}

void sema_register_global_import(Arena* arena, const char* module) {
    if (!module) return;
    SemaGlobalOpen* g = arena_alloc(arena, sizeof(SemaGlobalOpen));
    g->module = module; g->next = s_global_imports; s_global_imports = g;
}

static bool sema_module_globally_imported(const char* module) {
    for (SemaGlobalOpen* g = s_global_imports; g; g = g->next)
        if (g->module && module && strcmp(g->module, module) == 0) return true;
    return false;
}

void sema_register_global_open(Arena* arena, const char* module) {
    if (!module) return;
    SemaGlobalOpen* g = arena_alloc(arena, sizeof(SemaGlobalOpen));
    g->module = module; g->next = s_global_opens; s_global_opens = g;
}

static bool sema_module_in_prelude(const char* module) {
    for (SemaGlobalOpen* g = s_global_opens; g; g = g->next)
        if (g->module && module && strcmp(g->module, module) == 0) return true;
    return false;
}

// Package identity (docs/module-namespacing.md). A file's package:
//   * stdlib root (path contains "/lib/" or starts "lib/"): the first path
//     component after lib/, with the .rae extension stripped — so lib/ui.rae,
//     lib/ui/ecs.rae, lib/ui/render.rae all map to "ui"; lib/string.rae -> "string".
//   * otherwise (under the project root): the single project package "" .
static void sema_package_token(const char* path, char* out, size_t cap) {
    out[0] = '\0';
    if (!path) return;
    const char* after = NULL;
    const char* lib = strstr(path, "/lib/");
    if (lib) after = lib + 5;
    else if (strncmp(path, "lib/", 4) == 0) after = path + 4;
    if (!after) return;                      // project file -> package "" (the project)
    size_t i = 0;
    while (after[i] && after[i] != '/' && after[i] != '\\' && i + 1 < cap) { out[i] = after[i]; i++; }
    out[i] = '\0';
    size_t n = strlen(out);
    if (n > 4 && strcmp(out + n - 4, ".rae") == 0) out[n - 4] = '\0';  // lib/string.rae -> "string"
}

static bool sema_same_package(const char* a, const char* b) {
    char pa[256], pb[256];
    sema_package_token(a, pa, sizeof(pa));
    sema_package_token(b, pb, sizeof(pb));
    return strcmp(pa, pb) == 0;
}

// A project decl's FOLDER NAMESPACE: the name of the directory that directly
// contains its source file — `.../game/enemies/tick.rae` -> "enemies",
// `.../game/ui/hud.rae` -> "ui". Derived from the file path (not the root-
// relative module name), so it is correct no matter where the lib-marker
// project root sits. This is a DISAMBIGUATION name only; it is NOT a visibility
// boundary — every project file stays mutually visible (auto-open, see
// sema_decl_opened). Lib decls have no project namespace (they use
// import/open), so this returns "" for them. (docs/module-namespacing.md)
static void sema_project_namespace(const AstDecl* d, char* out, size_t cap) {
    if (cap) out[0] = '\0';
    if (!d || !d->origin_file || !cap) return;
    char pkg[256]; sema_package_token(d->origin_file, pkg, sizeof pkg);
    if (pkg[0] != '\0') return;  // a lib decl — not a project folder namespace
    const char* path = d->origin_file;
    const char* last = strrchr(path, '/');       // slash before the filename
    if (!last || last == path) return;           // no containing directory
    const char* start = last - 1;                // scan back to the parent dir name
    while (start > path && *(start - 1) != '/') start--;
    size_t n = (size_t)(last - start);
    if (n == 0) return;
    if (n >= cap) n = cap - 1;
    memcpy(out, start, n);
    out[n] = '\0';
}

// Normalize a directive path for matching: `\\` -> `/`, drop a trailing `.rae`.
static size_t sema_norm_import_path(Str path, char* out, size_t cap) {
    size_t n = 0;
    for (size_t i = 0; i < path.len && n + 1 < cap; i++) out[n++] = path.data[i] == '\\' ? '/' : path.data[i];
    out[n] = '\0';
    if (n > 4 && strcmp(out + n - 4, ".rae") == 0) { n -= 4; out[n] = '\0'; }
    return n;
}

// Does `file` declare `import`/`open` that COVERS decl `d`? Directives are
// MODULE-granular: `open ecs/Tag` covers exactly module `ecs/Tag`; naming a
// folder (`open ecs`) covers the whole package `ecs/*`. Opening one module
// never opens its siblings — a bare name's origin is always on the page.
// `open` only counts when require_open is true (bare lookup); `import` or
// `open` both count otherwise (qualified / UFCS). (docs/module-namespacing.md)
static bool sema_file_declares_package(const char* file, const AstDecl* d, bool require_open) {
    if (!d->module_name) return false;
    const char* mod = d->module_name;
    size_t mlen = strlen(mod);
    char pkg[256] = {0};
    if (d->origin_file) sema_package_token(d->origin_file, pkg, sizeof pkg);
    bool project_decl = d->origin_file && pkg[0] == '\0';
    for (AstImport* im = sema_imports_for_file(file); im; im = im->next) {
        if (require_open && !im->is_open) continue;
        if (!im->path.data) continue;
        char ip[512]; size_t n = sema_norm_import_path(im->path, ip, sizeof ip);
        if (n == 0) continue;
        if (n == mlen && memcmp(ip, mod, n) == 0) return true;                       // exactly this module
        /* the whole package: a camelCase folder covers the modules under it; a module (a
         * PascalCase file or folder) covers only itself (docs/module-model-options.md) */
        const char* ip_last = strrchr(ip, '/');
        ip_last = ip_last ? ip_last + 1 : ip;
        bool ip_is_module = *ip_last >= 'A' && *ip_last <= 'Z';
        if (!ip_is_module && n < mlen && memcmp(ip, mod, n) == 0 && mod[n] == '/') return true;
        // A PROJECT module's name is root-relative (`tests/x/alpha/Values`) and
        // depends on where the root was inferred, so its package path
        // (`open alpha/Values`) matches the end of it, as the file-component
        // rule does for qualifiers (#816). Lib modules keep the exact rule.
        if (project_decl && n < mlen && mod[mlen - n - 1] == '/' && memcmp(mod + mlen - n, ip, n) == 0)
            return true;
    }
    return false;
}

// #64888955 package boundaries (docs/raepack-v2-and-packages.md §12): with
// dependencies, a file sees only its own package's files, the stdlib and the
// packages its package depends on. A dependency never reaches the project
// that depends on it, nor a sibling dependency it does not declare itself.
// The stdlib on either side is not a package boundary.
static bool sema_package_reaches(const char* file, const AstDecl* d) {
    if (rae_deps_count() == 0 || !file || !d || !d->origin_file) return true;
    char from_lib[256], to_lib[256];
    sema_package_token(file, from_lib, sizeof from_lib);
    sema_package_token(d->origin_file, to_lib, sizeof to_lib);
    if (from_lib[0] != '\0' || to_lib[0] != '\0') return true;
    return rae_deps_package_reaches(rae_deps_owner_of(file), rae_deps_owner_of(d->origin_file));
}

// The package boundary a call from `file` to `d` would cross, in words, for
// the diagnostic: "the project that depends on package 'sdk'", ...
static void sema_package_boundary_words(const char* file, const AstDecl* d, char* out, size_t cap) {
    int from = rae_deps_owner_of(file);
    int to = rae_deps_owner_of(d->origin_file);
    if (to < 0) {
        snprintf(out, cap, "it is declared in the project that depends on package '%s'; a package never "
                 "reaches the project that uses it", rae_deps_name(from) ? rae_deps_name(from) : "?");
    } else if (from < 0) {
        snprintf(out, cap, "it is declared in package '%s', which this project's pack does not depend on",
                 rae_deps_name(to));
    } else {
        snprintf(out, cap, "it is declared in package '%s', which package '%s' does not depend on (add it "
                 "to the dependencies in its own pack)", rae_deps_name(to), rae_deps_name(from));
    }
}

// Is callee `d` reachable by a BARE call from `file`? (same file | same package |
// prelude | a package `open`ed here). The open-set. (docs/module-namespacing.md)
static bool sema_instance_argument_module(const AstDecl* decl);
static bool sema_decl_opened(const char* file, const AstDecl* d) {
    if (!d->origin_file) return true;
    if (!sema_package_reaches(file, d)) return false;
    if (file && strcmp(file, d->origin_file) == 0) return true;       // same file
    // in an instance of a generic function, the file that declares its T
    // (`walkerGameStart(game: mod BoxGame, ...)` of lib/app3d's runWalkerGame)
    if (sema_instance_argument_module(d)) return true;
    // same package — and the same dependency: a dependency's folder inside the
    // project tree (`vendor/sdk`) is still its own package, reached only by
    // `import`/`open` (#64888955)
    if (sema_same_package(file, d->origin_file)
        && rae_deps_owner_of(file) == rae_deps_owner_of(d->origin_file)) return true;
    if (d->module_name && sema_module_in_prelude(d->module_name)) return true;  // prelude
    return sema_file_declares_package(file, d, /*require_open=*/true);
}

// Is callee `d` reachable by QUALIFICATION or general UFCS from `file`? The
// open-set plus `import`ed (not opened) packages (import grants qualified+UFCS).
static bool sema_decl_visible(const char* file, const AstDecl* d) {
    if (!sema_package_reaches(file, d)) return false;
    if (sema_decl_opened(file, d)) return true;
    if (d->module_name && sema_module_globally_imported(d->module_name)) return true;
    return sema_file_declares_package(file, d, /*require_open=*/false);
}

bool sema_decl_bare_visible(const char* file, const AstDecl* d) { return sema_decl_opened(file, d); }
bool sema_decl_opened_explicitly(const char* file, const AstDecl* d) {
    return sema_file_declares_package(file, d, /*require_open=*/true);
}
bool sema_decl_reachable(const char* file, const AstDecl* d) { return sema_decl_visible(file, d); }
bool sema_decl_in_lib(const AstDecl* d) {
    if (!d || !d->origin_file) return false;
    char pkg[256]; sema_package_token(d->origin_file, pkg, sizeof pkg);
    return pkg[0] != '\0';
}
bool sema_decl_in_prelude(const AstDecl* d) {
    return d && d->module_name && sema_module_in_prelude(d->module_name);
}
bool sema_qualifier_reaches(const char* file, Str qualifier, const AstDecl* d) {
    if (!d || !d->module_name) return false;
    const char* mod = d->module_name;
    size_t mlen = strlen(mod);
    char pkg[256] = {0};
    if (d->origin_file) sema_package_token(d->origin_file, pkg, sizeof pkg);
    bool project_decl = d->origin_file && pkg[0] == '\0';
    for (AstImport* im = sema_imports_for_file(file); im; im = im->next) {
        if (!im->path.data) continue;
        char ip[512]; size_t n = sema_norm_import_path(im->path, ip, sizeof ip);
        if (n == 0) continue;
        const char* last = strrchr(ip, '/');
        last = last ? last + 1 : ip;
        bool named = im->alias.len ? str_eq(im->alias, qualifier) : str_eq_cstr(qualifier, last);
        if (!named) continue;
        if (n == mlen && memcmp(ip, mod, n) == 0) return true;
        if (project_decl && n < mlen && mod[mlen - n - 1] == '/' && memcmp(mod + mlen - n, ip, n) == 0)
            return true;
    }
    return false;
}

bool sema_file_names_module(const char* file, Str qualifier) {
    for (AstImport* im = sema_imports_for_file(file); im; im = im->next) {
        if (im->alias.len && str_eq(im->alias, qualifier)) return true;
        if (!im->path.data) continue;
        size_t start = 0;
        for (size_t i = 0; i < im->path.len; i++) if (im->path.data[i] == '/') start = i + 1;
        Str last = { im->path.data + start, im->path.len - start };
        if (str_eq(last, qualifier)) return true;
    }
    return false;
}

void sema_register_file_imports(Arena* arena, const char* file, AstImport* imports) {
    if (!file) return;
    SemaFileScope* s = arena_alloc(arena, sizeof(SemaFileScope));
    s->file = file;
    s->imports = imports;
    s->next = s_file_scopes;
    s_file_scopes = s;
    s_last_scope_file = NULL; s_last_scope = NULL;
}

/* (the last file found: nearly every call asks for the same file as the one before, and the list
 * holds every file of the program) */
static const char* s_last_scope_file = NULL;
static SemaFileScope* s_last_scope = NULL;

static AstImport* sema_imports_for_file(const char* file) {
    if (!file) return NULL;
    if (s_last_scope && file == s_last_scope_file) return s_last_scope->imports;
    for (SemaFileScope* s = s_file_scopes; s; s = s->next) {
        if (s->file && strcmp(s->file, file) == 0) {
            s_last_scope_file = file;
            s_last_scope = s;
            return s->imports;
        }
    }
    return NULL;
}

// If `qualifier` is an `import/open X as qualifier` alias in `file`, return X's
// module name (the import path); else {0}. The alias only renames explicit
// qualification — UFCS still uses the real function name.
static Str sema_resolve_alias(const char* file, Str qualifier) {
    for (AstImport* im = sema_imports_for_file(file); im; im = im->next) {
        if (im->alias.data && im->alias.len && str_eq(im->alias, qualifier)) {
            return im->path;
        }
    }
    return (Str){0};
}

// A module inside a package (`procgen/Texture`) is qualified by its last path
// component, `Texture.matGrass`, as its calls already are (`Texture.f()`), but
// only when `file` imports or opens that module itself: `Entity` never means
// `ecs/Entity` by accident. Returns the module's path ("procgen/Texture"); {0}
// when no import of the file ends in `qualifier`, and {0} with `*ambiguous`
// set (naming the first two in `first`/`second`) when several do.
static Str sema_resolve_package_component(Arena* arena, const char* file, Str qualifier,
                                          bool* ambiguous, Str* first, Str* second) {
    *ambiguous = false;
    Str found = {0};
    for (AstImport* im = sema_imports_for_file(file); im; im = im->next) {
        if (!im->path.data) continue;
        char ip[512]; size_t n = sema_norm_import_path(im->path, ip, sizeof ip);
        const char* slash = strrchr(ip, '/');
        if (n == 0 || !slash) continue;
        const char* comp = slash + 1;
        if (strlen(comp) != qualifier.len || memcmp(comp, qualifier.data, qualifier.len) != 0) continue;
        char* copy = arena_alloc(arena, n + 1);
        memcpy(copy, ip, n + 1);
        Str path = { .data = copy, .len = n };
        if (found.data && !str_eq(found, path)) {
            *ambiguous = true;
            *first = found;
            *second = path;
            return (Str){0};
        }
        found = path;
    }
    return found;
}

typedef struct Symbol Symbol;
// Why a binding is immutable — drives a precise reassignment diagnostic.
typedef enum {
    BIND_MUTABLE = 0,   // var / regular
    BIND_LET,           // immutable `let` binding
    BIND_CONST,         // compile-time `const`
    BIND_READONLY_REF   // read-only borrow (view param)
} BindKind;
struct Symbol {
    Str name;
    AstDecl* decl;
    TypeInfo* type;
    int scope_depth;
    /* Lent to a task by a spawn at this line, inside a taskScope still open:
     * frozen until the scope ends (docs/lightweight-spawn-design.md §14.2) */
    int lent_line;
    bool is_immutable;
    BindKind bind_kind;
    /* The own-argument rule (docs/value-aggregates-and-ownership.md §2.2):
     * this binding does NOT own its heap storage, so passing it to an
     * `own T` parameter would hand the callee something it must not free.
     * Set for view/mod params, for globals, and — one hop only, §2.4 — for
     * a local initialized directly from one of those. It is one bit fixed
     * at declaration, never dataflow. */
    bool is_non_owning;
    /* An `own` or `copy` parameter: the callee's own value (moved in, or
     * deep-copied at the call), so it may change it, although (like every
     * non-`mod` struct parameter) it is registered as a read-only binding */
    bool is_owned_param;
    /* This binding's storage lives in the current function's frame, so a
     * reference to it dies at `ret`. True for `let`/`var` inside a body;
     * false for parameters (the caller owns that storage) and for globals
     * (they outlive every frame). Drives the "reference escapes local
     * storage" check. */
    bool is_local_storage;
    /* A `let x: view T = call()` / `mod T` alias whose value is a call that returns a reference: it
     * holds the reference the call handed back, so `ret view x` forwards it, as `ret view call()`
     * does (sema_check_returned_ref) */
    bool is_ref_from_call;
    // Folded value for `const` symbols (so later consts can reference them).
    bool const_is_number;
    bool const_is_float;
    bool const_is_unsigned;  // #817: const_i holds a uint64 bit pattern > INT64_MAX
    double const_d;
    long long const_i;
    /* The folded initializer of a `const` (a Bool literal, an enum case, a
     * number), so a later const can read a Bool or enum value through it */
    AstExpr* const_value;
    /* Where a `let`/`var` was declared (0 when unknown), for diagnostics
     * that point back at the binding (docs/let-is-frozen.md) */
    int decl_line;
    int decl_column;
    Symbol* next;
    /* The next symbol OF THE SAME NAME in `next` order (SymbolTable.byName) */
    Symbol* sameNext;
};

typedef struct SymbolTable {
    Symbol* head;
    int current_depth;
    /* name -> its first symbol in `head` order. Every global of every module
     * is in this one list, so a lookup that walked it made sema quadratic in
     * program size. The per-name chains change exactly as the list does: a
     * define prepends, a scope pop removes from the front. */
    NameMap* byName;
    /* The scope an instance of a generic function is analyzed in: the
     * symbols of the scopes below it (the locals of the function whose call
     * made it) are not seen, those of the module (depth 0) are */
    int hidden_below;
} SymbolTable;

/* The symbols named `name`, in list order: for (s = first; s; s = s->sameNext) */
static Symbol* symbol_table_first(SymbolTable* table, Str name) {
    Symbol* first = name_map_get(table->byName, name);
    while (first && first->scope_depth > 0 && first->scope_depth < table->hidden_below) first = first->sameNext;
    return first;
}

static void symbol_table_push_scope(SymbolTable* table) {
    table->current_depth++;
}

static void symbol_table_pop_scope(SymbolTable* table) {
    while (table->head && table->head->scope_depth == table->current_depth) {
        Symbol* popped = table->head;
        if (name_map_get(table->byName, popped->name) == popped)
            name_map_set(table->byName, popped->name, popped->sameNext);
        table->head = popped->next;
    }
    table->current_depth--;
}

static Symbol* symbol_table_define(SymbolTable* table, Arena* arena, Str name, AstDecl* decl, TypeInfo* type, bool is_immutable) {
    Symbol* sym = arena_alloc(arena, sizeof(Symbol));
    sym->name = name;
    sym->decl = decl;
    sym->type = type;
    sym->scope_depth = table->current_depth;
    sym->lent_line = 0;
    sym->is_immutable = is_immutable;
    // Default: an immutable symbol is a read-only borrow (view param) unless a
    // caller refines it to BIND_LET / BIND_CONST.
    sym->bind_kind = is_immutable ? BIND_READONLY_REF : BIND_MUTABLE;
    sym->is_non_owning = false;
    sym->is_local_storage = false;
    sym->is_ref_from_call = false;
    sym->const_is_number = false;
    sym->const_is_float = false;
    sym->const_is_unsigned = false;
    sym->const_d = 0.0;
    sym->const_i = 0;
    sym->const_value = NULL;
    sym->next = table->head;
    table->head = sym;
    if (!table->byName) table->byName = name_map_create();
    sym->sameNext = name_map_get(table->byName, name);
    name_map_set(table->byName, name, sym);
    return sym;
}

static Symbol* symbol_table_lookup(SymbolTable* table, Str name) {
    return symbol_table_first(table, name);
}

// #79509597: a bare module const/global read from `file`. There is one symbol
// table for every loaded module, so the first symbol by that name could be a
// global of a module that is only `import`ed here (lib/Math's `pi` read from a
// module that opens physics/math/Scalar). The global is chosen by visibility:
// one declared in this file wins; otherwise the one module that is visible
// bare here (opened, the project, the prelude). Two such modules declaring
// the name are an error naming both — the same rule bare function calls
// follow (resolve_function_overload); the project counts as one module.
// Returns NULL when no visible global by that name exists (the caller keeps
// its old behavior). With a NULL module the ambiguity is not reported (const
// folding; the read itself reports it).
static bool sema_same_bare_module(const AstDecl* a, const AstDecl* b);
static bool sema_build_target_os_is(const AstModule* module, const char* os);
static Symbol* sema_resolve_bare_global(SymbolTable* symbols, Str name, const char* file,
                                        AstModule* module, size_t line, size_t column) {
    /* The project's modules are all visible to each other; an explicit
     * `open alpha/Values` picks one of them (case 1016). Only then is the
     * project's pick weighed against the lib modules visible here. */
    Symbol* project[16]; size_t project_count = 0;
    Symbol* visible[16]; size_t visible_count = 0;
    for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
        if (!curr->decl || curr->decl->kind != AST_DECL_GLOBAL_LET) continue;
        if (file && curr->decl->origin_file && strcmp(file, curr->decl->origin_file) == 0) return curr;
        if (!sema_decl_opened(file, curr->decl)) continue;
        char pkg[256] = {0};
        if (curr->decl->origin_file) sema_package_token(curr->decl->origin_file, pkg, sizeof pkg);
        bool is_project = curr->decl->origin_file && pkg[0] == '\0';
        Symbol** into = is_project ? project : visible;
        size_t* count = is_project ? &project_count : &visible_count;
        bool seen = false;
        for (size_t i = 0; i < *count; i++)
            if (into[i]->decl == curr->decl
                || (!is_project && curr->decl->origin_file && into[i]->decl->origin_file
                    && sema_same_bare_module(into[i]->decl, curr->decl))) seen = true;
        if (!seen && *count < 16) into[(*count)++] = curr;
    }
    if (project_count >= 2) {
        Symbol* opened = NULL; size_t opened_count = 0;
        for (size_t i = 0; i < project_count; i++)
            if (sema_file_declares_package(file, project[i]->decl, /*require_open=*/true)) {
                opened = project[i]; opened_count++;
            }
        if (opened_count == 1) { project[0] = opened; project_count = 1; }
    }
    for (size_t i = 0; i < project_count && visible_count < 16; i++) visible[visible_count++] = project[i];
    if (visible_count == 0) return NULL;
    if (visible_count == 1) return visible[0];
    Symbol** clash = visible;
    const char* names[2];
    for (size_t i = 0; i < 2; i++) {
        const AstDecl* d = clash[i]->decl;
        char pkg[256] = {0};
        if (d->origin_file) sema_package_token(d->origin_file, pkg, sizeof pkg);
        names[i] = (d->origin_file && pkg[0] == '\0') ? "this project"
            : (d->module_name ? d->module_name : d->origin_file);
    }
    const char* first = names[0];
    const char* second = names[1];
    // A qualified const is spelled with a top-level module's name
    // (`WorldBiome.matGrass`); a module inside a package (`procgen/Texture`)
    // has no qualified spelling for its consts, so then only "open one" helps.
    const char* qualifier = NULL;
    if (first && !strchr(first, '/') && strcmp(first, "this project") != 0) qualifier = first;
    else if (second && !strchr(second, '/') && strcmp(second, "this project") != 0) qualifier = second;
    char buf[512];
    if (qualifier)
        snprintf(buf, sizeof buf,
                 "'%.*s' is ambiguous: it is declared in both '%s' and '%s', which are both open here; "
                 "open only one of them, or qualify it (`%s.%.*s`)",
                 (int)name.len, name.data, first ? first : "?", second ? second : "?",
                 qualifier, (int)name.len, name.data);
    else
        snprintf(buf, sizeof buf,
                 "'%.*s' is ambiguous: it is declared in both '%s' and '%s', which are both open here; "
                 "open only one of them",
                 (int)name.len, name.data, first ? first : "?", second ? second : "?");
    if (module) {
        diag_error(sema_diag_file(module), (int)line, (int)column, buf);
        module->had_error = true;
    }
    return clash[0];
}

// ===== #881: destructors by name and shape (docs/constructors-and-destructors.md)
//
// `func drop(this: mod T)` in T's module is T's DESTRUCTOR; the backends run it
// wherever they release a T. `func copy(this: view T) ret T` is T's COPY
// (#882). Both are ordinary functions: the name plus the exact shape is the
// whole opt-in, so a wrong shape under a reserved name is a declaration error
// rather than a silently ignored function.

bool has_property(const AstProperty* props, const char* name);  /* c_backend_internal.h */
void register_decl(CompilerContext* ctx, const AstDecl* decl);       /* c_backend_internal.h */
void c_rename_hidden_names(CompilerContext* ctx, AstFuncDecl* func);  /* c_hidden_names.c */
Str rae_shown_name(Str name);                                         /* c_hidden_names.c */

static const char* sema_decl_file(const AstDecl* decl, const AstModule* module) {
    if (decl && decl->origin_file) return decl->origin_file;
    return (module && module->file_path) ? module->file_path : "<unknown>";
}

/* A user (non-generic, non-c_struct) struct type named `base`, or NULL. */
static const AstDecl* sema_user_struct_decl(SymbolTable* symbols, Str base) {
    Symbol* sym = symbol_table_lookup(symbols, base);
    if (!sym || !sym->decl || sym->decl->kind != AST_DECL_TYPE) return NULL;
    return sym->decl;
}

static bool sema_typeinfo_uncopyable(CompilerContext* ctx, TypeInfo* t) {
    if (!t) return false;
    if (t->kind == TYPE_REF) return false;              /* a borrow copies nothing */
    if (t->kind != TYPE_STRUCT) return false;
    if (!find_user_drop_for(ctx, t->name)) return false;
    return find_user_copy_for(ctx, t->name) == NULL;
}

/* Does evaluating `e` COPY an existing value (a place), as opposed to
 * producing a fresh one (call, literal) or transferring it (`own`)? */
static bool sema_expr_copies_place(const AstExpr* e) {
    if (!e) return false;
    switch (e->kind) {
        case AST_EXPR_IDENT: return true;
        case AST_EXPR_MEMBER: return sema_expr_copies_place(e->as.member.object) || e->as.member.object->kind == AST_EXPR_IDENT;
        case AST_EXPR_INDEX: return true;
        case AST_EXPR_UNBOX: return sema_expr_copies_place(e->as.unary.operand);
        default: return false;
    }
}

static void sema_report_uncopyable(AstModule* module, const char* file, size_t line, size_t col,
                                   Str type_name, const char* how) {
    char buf[360];
    snprintf(buf, sizeof buf,
             "cannot copy '%.*s' %s: it has a destructor (`func drop(this: mod %.*s)`) and no "
             "`func copy(this: view %.*s) ret %.*s`; write 'own <expr>' to transfer it, or bind a "
             "'view'/'mod' reference",
             (int)type_name.len, type_name.data, how,
             (int)type_name.len, type_name.data,
             (int)type_name.len, type_name.data, (int)type_name.len, type_name.data);
    diag_error(file, (int)line, (int)col, buf);
    if (module) module->had_error = true;
}

/* A Task(T) is a unique handle: dropping it joins the task and frees it, so
 * two copies would join and free it twice (docs/concurrency-model.md §3).
 * Does a value of this type hold one: a Task, an opt Task, a List(Task(T)) or
 * other generic of one, or a struct with such a field? */
static bool sema_typeref_holds_task(SymbolTable* symbols, const AstTypeRef* type, int depth) {
    if (!type || depth > 6 || type->is_view || type->is_mod) return false;
    Str base = get_base_type_name(type);
    if (str_eq_cstr(base, "Task")) return true;
    /* (a Buffer is a pointer: a copy of it copies no element) */
    if (str_eq_cstr(base, "Buffer")) return false;
    for (const AstTypeRef* arg = type->generic_args; arg; arg = arg->next)
        if (sema_typeref_holds_task(symbols, arg, depth + 1)) return true;
    const AstDecl* td = symbols ? sema_user_struct_decl(symbols, base) : NULL;
    if (!td || td->kind != AST_DECL_TYPE) return false;
    for (const AstTypeField* field = td->as.type_decl.fields; field; field = field->next)
        if (sema_typeref_holds_task(symbols, field->type, depth + 1)) return true;
    return false;
}

static bool sema_typeinfo_holds_task(SymbolTable* symbols, const TypeInfo* t, int depth) {
    if (!t || depth > 6) return false;
    if (t->kind == TYPE_TASK) return true;
    if (t->kind == TYPE_OPT) return sema_typeinfo_holds_task(symbols, t->as.opt.base, depth + 1);
    if (t->kind != TYPE_STRUCT) return false;
    for (size_t i = 0; i < t->as.structure.generic_count; i++)
        if (sema_typeinfo_holds_task(symbols, t->as.structure.generic_args[i], depth + 1)) return true;
    const AstDecl* td = t->as.structure.decl;
    if (!td || td->kind != AST_DECL_TYPE) return false;
    for (const AstTypeField* field = td->as.type_decl.fields; field; field = field->next)
        if (sema_typeref_holds_task(symbols, field->type, depth + 1)) return true;
    return false;
}

/* A type as it is written: `List(Task(Int))`, `opt Task(Bool)` */
static void sema_type_text(const AstTypeRef* type, char* out, size_t cap, size_t* pos) {
    if (!type || *pos >= cap) return;
    int wrote = snprintf(out + *pos, cap - *pos, "%s", type->is_opt ? "opt " : "");
    if (wrote > 0) *pos += (size_t)wrote;
    for (const AstIdentifierPart* part = type->parts; part && *pos < cap; part = part->next) {
        wrote = snprintf(out + *pos, cap - *pos, "%s%.*s", part == type->parts ? "" : "/", (int)part->text.len,
                         part->text.data);
        if (wrote > 0) *pos += (size_t)wrote;
    }
    if (!type->generic_args || *pos >= cap) return;
    wrote = snprintf(out + *pos, cap - *pos, "(");
    if (wrote > 0) *pos += (size_t)wrote;
    for (const AstTypeRef* arg = type->generic_args; arg && *pos < cap; arg = arg->next) {
        if (arg != type->generic_args) {
            wrote = snprintf(out + *pos, cap - *pos, ", ");
            if (wrote > 0) *pos += (size_t)wrote;
        }
        sema_type_text(arg, out, cap, pos);
    }
    if (*pos < cap) {
        wrote = snprintf(out + *pos, cap - *pos, ")");
        if (wrote > 0) *pos += (size_t)wrote;
    }
}

/* A `match` compares its subject with each case; an optional has no case for `none` */
static void sema_check_match_subject(AstModule* module, const AstExpr* subject) {
    const TypeInfo* type = subject ? subject->resolved_type : NULL;
    if (type && type->kind == TYPE_REF && type->as.ref.base && type->as.ref.base->kind == TYPE_OPT) type = type->as.ref.base;
    if (!type || type->kind != TYPE_OPT || !type->as.opt.base || type->as.opt.base->kind == TYPE_ANY) return;
    diag_error(s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module),
               (int)subject->line, (int)subject->column,
               "this is optional, and a match needs a value: take what is there with `if let`, or with "
               "`match let name: T = call() { ... case none { ... } }`");
    if (module) module->had_error = true;
}

static void sema_report_task_copy(AstModule* module, const char* file, size_t line, size_t col,
                                  const AstTypeRef* type, const char* how) {
    char type_text[160] = "this value";
    if (type) {
        size_t pos = 0;
        type_text[0] = '\0';
        sema_type_text(type, type_text, sizeof type_text, &pos);
    }
    char buf[600];
    snprintf(buf, sizeof buf,
             "cannot copy %s%s%s %s: it holds a Task, which is joined and freed when it is dropped, so two "
             "copies would join and free it twice; write 'own <expr>' to move it, or bind a 'view'/'mod' "
             "reference",
             type ? "'" : "", type_text, type ? "'" : "", how);
    diag_error(file, (int)line, (int)col, buf);
    if (module) module->had_error = true;
}

/* The reserved shapes. Called for every non-extern function declaration. */
static void sema_check_lifecycle_decl(CompilerContext* ctx, AstModule* module,
                                      SymbolTable* symbols, const AstDecl* decl) {
    (void)ctx;
    const AstFuncDecl* fd = &decl->as.func_decl;
    bool is_drop = str_eq_cstr(fd->name, "drop");
    bool is_copy = str_eq_cstr(fd->name, "copy");
    if (!is_drop && !is_copy) return;
    if (fd->generic_params || fd->specialization_args) return;   /* container overloads keep their shape */
    const AstParam* first = fd->params;
    if (!first || !first->type) return;
    Str base = get_base_type_name(first->type);
    const AstDecl* td = sema_user_struct_decl(symbols, base);
    if (!td) return;                                             /* not a user type: an ordinary function */
    if (has_property(td->as.type_decl.properties, "c_struct")) return;
    const char* file = sema_decl_file(decl, module);
    char buf[360];
    bool shape_ok;
    if (is_drop) {
        shape_ok = first->type->is_mod && !first->next && !fd->returns
            && str_eq_cstr(first->name, "this") && !first->type->is_opt;
        if (!shape_ok) {
            snprintf(buf, sizeof buf,
                     "'drop' is reserved for the destructor of '%.*s': it must be exactly "
                     "`func drop(this: mod %.*s)` with no return value",
                     (int)base.len, base.data, (int)base.len, base.data);
            diag_error(file, (int)decl->line, (int)decl->column, buf);
            module->had_error = true;
            return;
        }
    } else {
        Str ret_base = (fd->returns && fd->returns->type) ? get_base_type_name(fd->returns->type) : (Str){0};
        shape_ok = first->type->is_view && !first->next && !first->type->is_opt
            && str_eq_cstr(first->name, "this")
            && fd->returns && !fd->returns->next && fd->returns->type
            && !fd->returns->type->is_opt && !fd->returns->type->is_view && !fd->returns->type->is_mod
            && str_eq(ret_base, base);
        if (!shape_ok) {
            snprintf(buf, sizeof buf,
                     "'copy' is reserved for the copy of '%.*s': it must be exactly "
                     "`func copy(this: view %.*s) ret %.*s`",
                     (int)base.len, base.data, (int)base.len, base.data, (int)base.len, base.data);
            diag_error(file, (int)decl->line, (int)decl->column, buf);
            module->had_error = true;
            return;
        }
    }
    /* Same module as the type: the type's author owns its lifecycle. */
    const char* fm = decl->module_name ? decl->module_name : "";
    const char* tm = td->module_name ? td->module_name : "";
    if (strcmp(fm, tm) != 0) {
        snprintf(buf, sizeof buf,
                 "'%s' for '%.*s' must be declared in the module that declares '%.*s'",
                 is_drop ? "drop" : "copy", (int)base.len, base.data, (int)base.len, base.data);
        diag_error(file, (int)decl->line, (int)decl->column, buf);
        module->had_error = true;
    }
}

/* Use after an explicit `name.drop()`: a lexical scan of the statements that
 * follow in the same list (nested blocks included). An assignment to the bare
 * name or a shadowing `let` reinitializes it and ends the scan. */
static bool sema_expr_mentions_ident(const AstExpr* e, Str name) {
    if (!e) return false;
    switch (e->kind) {
        case AST_EXPR_IDENT: return str_eq(e->as.ident, name);
        case AST_EXPR_BINARY: return sema_expr_mentions_ident(e->as.binary.lhs, name) || sema_expr_mentions_ident(e->as.binary.rhs, name);
        case AST_EXPR_UNARY: case AST_EXPR_OWN: case AST_EXPR_BOX: case AST_EXPR_UNBOX:
            return sema_expr_mentions_ident(e->as.unary.operand, name);
        case AST_EXPR_CAST: return sema_expr_mentions_ident(e->as.cast.operand, name);
        case AST_EXPR_CALL:
            if (sema_expr_mentions_ident(e->as.call.callee, name)) return true;
            for (const AstCallArg* a = e->as.call.args; a; a = a->next) if (sema_expr_mentions_ident(a->value, name)) return true;
            return false;
        case AST_EXPR_METHOD_CALL:
            if (sema_expr_mentions_ident(e->as.method_call.object, name)) return true;
            for (const AstCallArg* a = e->as.method_call.args; a; a = a->next) if (sema_expr_mentions_ident(a->value, name)) return true;
            return false;
        case AST_EXPR_MEMBER: return sema_expr_mentions_ident(e->as.member.object, name);
        case AST_EXPR_INDEX: return sema_expr_mentions_ident(e->as.index.target, name) || sema_expr_mentions_ident(e->as.index.index, name);
        case AST_EXPR_OBJECT:
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) if (sema_expr_mentions_ident(f->value, name)) return true;
            return false;
        case AST_EXPR_COLLECTION_LITERAL:
            for (const AstCollectionElement* c = e->as.collection.elements; c; c = c->next) if (sema_expr_mentions_ident(c->value, name)) return true;
            return false;
        case AST_EXPR_LIST:
            for (const AstExprList* l = e->as.list; l; l = l->next) if (sema_expr_mentions_ident(l->value, name)) return true;
            return false;
        case AST_EXPR_INTERP:
            for (const AstInterpPart* p = e->as.interp.parts; p; p = p->next) if (sema_expr_mentions_ident(p->value, name)) return true;
            return false;
        case AST_EXPR_MATCH:
            if (sema_expr_mentions_ident(e->as.match_expr.subject, name)) return true;
            for (const AstMatchArm* arm = e->as.match_expr.arms; arm; arm = arm->next) if (sema_expr_mentions_ident(arm->value, name)) return true;
            return false;
        default: return false;
    }
}

static bool sema_stmt_mentions_ident(const AstStmt* s, Str name);
static bool sema_block_mentions_ident(const AstBlock* b, Str name) {
    for (const AstStmt* s = b ? b->first : NULL; s; s = s->next) if (sema_stmt_mentions_ident(s, name)) return true;
    return false;
}
static bool sema_stmt_mentions_ident(const AstStmt* s, Str name) {
    if (!s) return false;
    switch (s->kind) {
        case AST_STMT_LET: return sema_expr_mentions_ident(s->as.let_stmt.value, name);
        case AST_STMT_DESTRUCT: return sema_expr_mentions_ident(s->as.destruct_stmt.call, name);
        case AST_STMT_EXPR: return sema_expr_mentions_ident(s->as.expr_stmt, name);
        case AST_STMT_RET:
            for (const AstReturnArg* r = s->as.ret_stmt.values; r; r = r->next) if (sema_expr_mentions_ident(r->value, name)) return true;
            return false;
        case AST_STMT_IF:
            return sema_stmt_mentions_ident(s->as.if_stmt.binding, name)
                || sema_expr_mentions_ident(s->as.if_stmt.condition, name)
                || sema_block_mentions_ident(s->as.if_stmt.then_block, name)
                || sema_block_mentions_ident(s->as.if_stmt.else_block, name);
        case AST_STMT_LOOP:
            return sema_stmt_mentions_ident(s->as.loop_stmt.init, name)
                || sema_expr_mentions_ident(s->as.loop_stmt.condition, name)
                || sema_expr_mentions_ident(s->as.loop_stmt.increment, name)
                || sema_block_mentions_ident(s->as.loop_stmt.body, name);
        case AST_STMT_MATCH:
            if (sema_expr_mentions_ident(s->as.match_stmt.subject, name)) return true;
            for (const AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next) if (sema_block_mentions_ident(c->block, name)) return true;
            return false;
        case AST_STMT_ASSIGN:
            return sema_expr_mentions_ident(s->as.assign_stmt.target, name)
                || sema_expr_mentions_ident(s->as.assign_stmt.value, name);
        case AST_STMT_DEFER: return sema_block_mentions_ident(s->as.defer_stmt.block, name);
        case AST_STMT_UNSAFE: return sema_block_mentions_ident(s->as.unsafe_stmt.block, name);
        default: return false;
    }
}

static bool sema_is_pending_create(const AstExpr* e);
static bool sema_resolve_create(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                AstExpr* expr, TypeInfo* expected);
static void sema_literal_takes_type_in(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, TypeInfo* expected, AstExpr* value);
static void sema_literal_takes_type(TypeInfo* expected, AstExpr* value);
static bool sema_create_was_attempted(const AstExpr* e);

// ===== #885: the lifecycle post-pass over a function body ===================
//
// Runs after the body is analyzed. Two jobs, both needing the whole body:
//
//  1. A `create(...)` that no position bound (it is not in a typed binding,
//     an argument, a literal field or a `ret`) is reported wherever it sits —
//     an operand of `+`, a receiver of `.id`, an interpolation part, ...
//  2. Use after `x.drop()` is a DATAFLOW check, not a scan of one statement
//     list: a name dropped on ANY path into a point is "maybe dropped" there
//     unless every such path reassigned it; using it is an error. Branches
//     merge by union, a loop body is walked twice so a drop late in one
//     iteration meets a use early in the next, a `let`/assignment of the
//     name makes it live again. The C backend pairs this with a runtime drop
//     flag per explicitly dropped local, so scope exit releases exactly once
//     on every path.

/* Names that are "gone" on some path into a point: released by
 * `x.drop()`, MOVED into an `own T` parameter, or moved by `own x` anywhere
 * else (a binding, a field, an element). `how[i]` says which, so
 * the diagnostic can say what happened to the value. */
/* `unreachable`: the path ended (a `ret`, `break` or `continue`), so what it
 * dropped or moved reaches nothing after it: an `if` branch that returns does
 * not poison the code after the `if`, nor the next pass of a loop. What a
 * `break` or `continue` had gone meets the code after the loop, or its next
 * pass (FlowLoop). */
/* GONE_RESULT: the name is a task, still there, whose result `get` moved out: it
 * is an entry of its own beside the others, and only another `get` meets it. */
typedef enum { GONE_DROPPED = 0, GONE_INTO_PARAMETER, GONE_BY_OWN, GONE_RESULT } GoneKind;
typedef struct DroppedSet { Str names[64]; GoneKind how[64]; int count; bool unreachable; } DroppedSet;

static bool gone_has(const DroppedSet* set, Str name, bool result) {
    for (int i = 0; i < set->count; i++)
        if ((set->how[i] == GONE_RESULT) == result && str_eq(set->names[i], name)) return true;
    return false;
}
static bool dropped_has(const DroppedSet* set, Str name) {
    return gone_has(set, name, false);
}
static void gone_add(DroppedSet* set, Str name, GoneKind how) {
    if (gone_has(set, name, how == GONE_RESULT) || set->count >= 64) return;
    set->how[set->count] = how;
    set->names[set->count++] = name;
}
static void dropped_add(DroppedSet* set, Str name) {
    gone_add(set, name, GONE_DROPPED);
}
static void gone_remove(DroppedSet* set, Str name, bool result) {
    for (int i = set->count - 1; i >= 0; i--) {
        if ((set->how[i] == GONE_RESULT) != result || !str_eq(set->names[i], name)) continue;
        --set->count;
        set->names[i] = set->names[set->count];
        set->how[i] = set->how[set->count];
    }
}
static void dropped_remove(DroppedSet* set, Str name) {
    gone_remove(set, name, false);
    gone_remove(set, name, true);
}
static void dropped_union(DroppedSet* into, const DroppedSet* from) {
    if (from->unreachable) return;
    if (into->unreachable) { *into = *from; return; }
    for (int i = 0; i < from->count; i++) {
        gone_add(into, from->names[i], from->how[i]);
    }
}

/* The scopes the walk is in, innermost first: a block (whose `let` names end
 * with it), or one binding of an `if let`; `loop` marks a loop's body. */
typedef struct FlowLoop { DroppedSet breaks; DroppedSet continues; } FlowLoop;
typedef struct FlowScope {
    struct FlowScope* parent;
    const DroppedSet* outer;     /* what was gone when the scope began */
    const AstBlock* block;
    Str name;
    FlowLoop* loop;
    struct FlowDefer* defers;    /* the last one first */
    bool is_defer;               /* a defer's code: no way out of it */
} FlowScope;
typedef struct FlowDefer {
    struct FlowDefer* earlier;
    const AstBlock* block;
} FlowDefer;

typedef struct LifecycleFlow {
    CompilerContext* ctx;
    AstModule* module;
    const char* file;
    // names declared with a type that has a destructor (params + lets), and
    // whether the name owns the value or borrows it (`mod`)
    Str hook_names[128]; bool hook_owned[128]; int hook_count;
    // the destructor call of the statement at hand that consumes its local
    const AstExpr* consuming_drop;
    FlowScope* scope;
    // what was gone before the statement whose moves are being collected
    const DroppedSet* statement_start;
    // collect only what `get` takes, no moves
    bool results_only;
    // (line, column) already reported, so a second loop pass stays quiet
    size_t reported_lines[64]; size_t reported_cols[64]; int reported_count;
} LifecycleFlow;

static bool flow_is_hook_name(const LifecycleFlow* flow, Str name) {
    for (int i = 0; i < flow->hook_count; i++)
        if (str_eq(flow->hook_names[i], name)) return flow->hook_owned[i];
    return false;
}
static void flow_undeclare(LifecycleFlow* flow, Str name) {
    for (int i = flow->hook_count - 1; i >= 0; i--)
        if (str_eq(flow->hook_names[i], name)) {
            --flow->hook_count;
            flow->hook_names[i] = flow->hook_names[flow->hook_count];
            flow->hook_owned[i] = flow->hook_owned[flow->hook_count];
        }
}
/* A new binding of `name`: it owns a value with a destructor, or (a `mod`
 * alias, another type) it hides an outer one that does. The type of a local
 * in a specialization is still written `T`; its resolved type is concrete. */
static void flow_declare(LifecycleFlow* flow, Str name, const AstTypeRef* type) {
    flow_undeclare(flow, name);
    if (!type || type->is_opt) return;
    bool owned = !type->is_view && !type->is_mod;
    Str base;
    if (type->generic_args) return;
    const TypeInfo* resolved = type->resolved_type;
    base = resolved && resolved->kind == TYPE_STRUCT ? resolved->name : get_base_type_name(type);
    if (!find_user_drop_for(flow->ctx, base) || flow->hook_count >= 128) return;
    flow->hook_names[flow->hook_count] = name;
    flow->hook_owned[flow->hook_count++] = owned;
}
/* The value a call of a destructor (`func drop(this: mod T)`) drops, or NULL
 * when `e` is another expression: `x.drop()`, `drop(this: x)`, and the call
 * qualified with the module of the type. */
static const AstExpr* flow_destructor_target(const LifecycleFlow* flow, const AstExpr* e) {
    if (!e) return NULL;
    const AstExpr* target = NULL;
    const AstCallArg* args = NULL;
    if (e->kind == AST_EXPR_METHOD_CALL) {
        if (!str_eq_cstr(e->as.method_call.method_name, "drop")) return NULL;
        args = e->as.method_call.args;
        if (!args) target = e->as.method_call.object;
    } else if (e->kind == AST_EXPR_CALL) {
        const AstExpr* callee = e->as.call.callee;
        bool named = callee
            && ((callee->kind == AST_EXPR_IDENT && str_eq_cstr(callee->as.ident, "drop"))
                || (callee->kind == AST_EXPR_MEMBER && str_eq_cstr(callee->as.member.member, "drop")));
        if (!named) return NULL;
        args = e->as.call.args;
        if (!args && callee->kind == AST_EXPR_MEMBER) target = callee->as.member.object;
    } else {
        return NULL;
    }
    if (args && !args->next) target = args->value;
    while (target && ((target->kind == AST_EXPR_UNARY && target->as.unary.op == AST_UNARY_MOD)
                      || target->kind == AST_EXPR_UNBOX))
        target = target->as.unary.operand;
    if (!target) return NULL;
    if (target->kind == AST_EXPR_OWN) return NULL;   /* an error of its own: sema_own_argument_error */
    const TypeInfo* type = target->resolved_type;
    while (type && (type->kind == TYPE_REF || type->kind == TYPE_OPT))
        type = type->kind == TYPE_REF ? type->as.ref.base : type->as.opt.base;
    if (!type || type->kind != TYPE_STRUCT || type->as.structure.generic_count > 0) return NULL;
    return find_user_drop_for(flow->ctx, type->name) ? target : NULL;
}
static void flow_report(LifecycleFlow* flow, size_t line, size_t col, const char* text) {
    for (int i = 0; i < flow->reported_count; i++)
        if (flow->reported_lines[i] == line && flow->reported_cols[i] == col) return;
    if (flow->reported_count < 64) {
        flow->reported_lines[flow->reported_count] = line;
        flow->reported_cols[flow->reported_count] = col;
        flow->reported_count++;
    }
    diag_error(flow->file, (int)line, (int)col, text);
    flow->module->had_error = true;
}
static void flow_report_gone(LifecycleFlow* flow, Str name, GoneKind how, size_t line, size_t col) {
        name = rae_shown_name(name);
        char buf[300];
        if (how == GONE_BY_OWN) {
            snprintf(buf, sizeof buf,
                     "use of moved value '%.*s': 'own %.*s' moved it on a path reaching here; assign '%.*s' a "
                     "new value before using it again, or leave out that 'own' to copy it",
                     (int)name.len, name.data, (int)name.len, name.data, (int)name.len, name.data);
        } else if (how == GONE_INTO_PARAMETER) {
            snprintf(buf, sizeof buf,
                     "use of moved value '%.*s': it was passed to a parameter declared 'own' on a path "
                     "reaching here, so the callee owns it now; assign '%.*s' a new value before using it "
                     "again, or pass a copy (`copy %.*s`) if the caller needs it",
                     (int)name.len, name.data, (int)name.len, name.data, (int)name.len, name.data);
        } else {
            snprintf(buf, sizeof buf,
                     "use of '%.*s' after '%.*s.drop()': the value was released and consumed on a path "
                     "reaching here; assign it a new value before using it again",
                     (int)name.len, name.data, (int)name.len, name.data);
        }
        flow_report(flow, line, col, buf);
}
static void flow_check_expr(LifecycleFlow* flow, const AstExpr* e, const DroppedSet* set, size_t line, size_t col) {
    if (!e) return;
    for (int i = 0; i < set->count; i++) {
        if (set->how[i] == GONE_RESULT || !sema_expr_mentions_ident(e, set->names[i])) continue;
        flow_report_gone(flow, set->names[i], set->how[i], e->line ? e->line : line, e->line ? e->column : col);
    }
}
/* A destructor call that does not consume an owned local: the owner of the
 * value drops it too, so the destructor would run twice. */
static void flow_check_destructor_call(LifecycleFlow* flow, const AstExpr* e) {
    const AstExpr* target = e == flow->consuming_drop ? NULL : flow_destructor_target(flow, e);
    if (!target) return;
    char buf[420];
    if (target->kind == AST_EXPR_IDENT) {
        Str name = rae_shown_name(target->as.ident);
        snprintf(buf, sizeof buf,
                 "cannot drop '%.*s' by hand: it does not own the value, and the owner drops it, so the "
                 "destructor would run twice; assign it a new value to release the old one now",
                 (int)name.len, name.data);
    } else if (target->kind == AST_EXPR_MEMBER) {
        Str name = target->as.member.member;
        snprintf(buf, sizeof buf,
                 "cannot drop the field '%.*s' by hand: its owner drops it, so the destructor would run "
                 "twice; assign the field a new value to release the old one now",
                 (int)name.len, name.data);
    } else {
        snprintf(buf, sizeof buf,
                 "cannot drop this value by hand: its owner drops it, so the destructor would run twice; "
                 "only a local or an 'own' parameter can be dropped early");
    }
    flow_report(flow, e->line, e->column, buf);
}
static void flow_sweep_create(LifecycleFlow* flow, const AstExpr* e);
static void flow_sweep_create_args(LifecycleFlow* flow, const AstCallArg* a) {
    for (; a; a = a->next) flow_sweep_create(flow, a->value);
}
static void flow_sweep_create(LifecycleFlow* flow, const AstExpr* e) {
    if (!e) return;
    if (sema_is_pending_create(e)) {
        if (!sema_create_was_attempted(e))
            flow_report(flow, e->line, e->column,
                        "'create(...)' has no expected type here; bind it ('let x: T = create(...)') or write 'T.create(...)'");
        flow_sweep_create_args(flow, e->as.call.args);
        return;
    }
    /* `spawn drop(this: x)` has its own error: a task cannot take a `mod` */
    if (e->kind == AST_EXPR_UNARY && e->as.unary.op == AST_UNARY_SPAWN) flow->consuming_drop = e->as.unary.operand;
    flow_check_destructor_call(flow, e);
    switch (e->kind) {
        case AST_EXPR_BINARY: flow_sweep_create(flow, e->as.binary.lhs); flow_sweep_create(flow, e->as.binary.rhs); break;
        case AST_EXPR_UNARY: case AST_EXPR_OWN: case AST_EXPR_BOX: case AST_EXPR_UNBOX:
            flow_sweep_create(flow, e->as.unary.operand); break;
        case AST_EXPR_CAST: flow_sweep_create(flow, e->as.cast.operand); break;
        case AST_EXPR_CALL: flow_sweep_create(flow, e->as.call.callee); flow_sweep_create_args(flow, e->as.call.args); break;
        case AST_EXPR_METHOD_CALL: flow_sweep_create(flow, e->as.method_call.object); flow_sweep_create_args(flow, e->as.method_call.args); break;
        case AST_EXPR_MEMBER: flow_sweep_create(flow, e->as.member.object); break;
        case AST_EXPR_INDEX: flow_sweep_create(flow, e->as.index.target); flow_sweep_create(flow, e->as.index.index); break;
        case AST_EXPR_OBJECT:
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) flow_sweep_create(flow, f->value);
            break;
        case AST_EXPR_COLLECTION_LITERAL:
            for (const AstCollectionElement* c = e->as.collection.elements; c; c = c->next) flow_sweep_create(flow, c->value);
            break;
        case AST_EXPR_LIST:
            for (const AstExprList* l = e->as.list; l; l = l->next) flow_sweep_create(flow, l->value);
            break;
        case AST_EXPR_INTERP:
            for (const AstInterpPart* p = e->as.interp.parts; p; p = p->next) flow_sweep_create(flow, p->value);
            break;
        case AST_EXPR_MATCH:
            flow_sweep_create(flow, e->as.match_expr.subject);
            for (const AstMatchArm* arm = e->as.match_expr.arms; arm; arm = arm->next) flow_sweep_create(flow, arm->value);
            break;
        default: break;
    }
}

/* After a statement's own uses are checked: every argument sema marked as
 * moving a local (sema_check_own_args), and every `own x` of a local that
 * owns heap, takes that name out of play for the statements that follow.
 * Walks into nested calls too. A name moved twice in one statement is an
 * error here: the check before it saw the name still live. */
static void flow_move_name(LifecycleFlow* flow, DroppedSet* set, const AstExpr* moved, GoneKind how) {
    if (!moved || moved->kind != AST_EXPR_IDENT || flow->results_only) return;
    Str name = moved->as.ident;
    if (dropped_has(set, name) && !dropped_has(flow->statement_start, name))
        flow_report_gone(flow, name, how, moved->line, moved->column);
    gone_add(set, name, how);
}
/* `task.get()` of a result that owns memory moves it out: of one task, once. */
static void flow_take_result(LifecycleFlow* flow, DroppedSet* set, const AstExpr* e) {
    if (!str_eq_cstr(e->as.method_call.method_name, "get") || e->as.method_call.args) return;
    const AstExpr* task = e->as.method_call.object;
    if (!task || task->kind != AST_EXPR_IDENT) return;
    const TypeInfo* type = task->resolved_type;
    while (type && type->kind == TYPE_REF) type = type->as.ref.base;
    if (!type || type->kind != TYPE_TASK || !type->as.task.base) return;
    if (!type_needs_cascade_drop(flow->ctx, flow->module, sema_type_ref_of(flow->ctx, type->as.task.base), 0)) return;
    Str name = task->as.ident;
    if (gone_has(set, name, true)) {
        char buf[300];
        snprintf(buf, sizeof buf,
                 "the result of '%.*s' was taken on a path reaching here: `get` moves it out of the task; keep it in a "
                 "variable and use that",
                 (int)rae_shown_name(name).len, name.data);
        flow_report(flow, e->line, e->column, buf);
    }
    gone_add(set, name, GONE_RESULT);
}
static void flow_sweep_moves(LifecycleFlow* flow, DroppedSet* set, const AstExpr* e);
static void flow_sweep_moves_args(LifecycleFlow* flow, DroppedSet* set, const AstCallArg* a) {
    for (; a; a = a->next) {
        const AstExpr* value = a->value;
        if (value && a->moves_local) {
            const AstExpr* moved = value->kind == AST_EXPR_OWN ? value->as.unary.operand : value;
            flow_move_name(flow, set, moved, GONE_INTO_PARAMETER);
        } else {
            flow_sweep_moves(flow, set, value);
            /* a task given to a `mod` may be another one after the call */
            const AstExpr* given = value;
            while (given && (given->kind == AST_EXPR_BOX || (given->kind == AST_EXPR_UNARY && given->as.unary.op == AST_UNARY_MOD)))
                given = given->as.unary.operand;
            if (given && given->kind == AST_EXPR_IDENT) gone_remove(set, given->as.ident, true);
        }
    }
}
static void flow_sweep_moves(LifecycleFlow* flow, DroppedSet* set, const AstExpr* e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EXPR_CALL: flow_sweep_moves(flow, set, e->as.call.callee); flow_sweep_moves_args(flow, set, e->as.call.args); break;
        case AST_EXPR_METHOD_CALL:
            flow_sweep_moves(flow, set, e->as.method_call.object);
            flow_sweep_moves_args(flow, set, e->as.method_call.args);
            flow_take_result(flow, set, e);
            break;
        case AST_EXPR_BINARY: flow_sweep_moves(flow, set, e->as.binary.lhs); flow_sweep_moves(flow, set, e->as.binary.rhs); break;
        case AST_EXPR_OWN:
            if (e->as.unary.moves_local)
                flow_move_name(flow, set, e->as.unary.operand, GONE_BY_OWN);
            else flow_sweep_moves(flow, set, e->as.unary.operand);
            break;
        case AST_EXPR_UNARY: case AST_EXPR_BOX: case AST_EXPR_UNBOX: flow_sweep_moves(flow, set, e->as.unary.operand); break;
        case AST_EXPR_CAST: flow_sweep_moves(flow, set, e->as.cast.operand); break;
        case AST_EXPR_MEMBER: flow_sweep_moves(flow, set, e->as.member.object); break;
        case AST_EXPR_INDEX: flow_sweep_moves(flow, set, e->as.index.target); flow_sweep_moves(flow, set, e->as.index.index); break;
        case AST_EXPR_OBJECT:
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) flow_sweep_moves(flow, set, f->value);
            break;
        case AST_EXPR_COLLECTION_LITERAL:
            for (const AstCollectionElement* c = e->as.collection.elements; c; c = c->next) flow_sweep_moves(flow, set, c->value);
            break;
        case AST_EXPR_LIST:
            for (const AstExprList* l = e->as.list; l; l = l->next) flow_sweep_moves(flow, set, l->value);
            break;
        case AST_EXPR_INTERP:
            for (const AstInterpPart* p = e->as.interp.parts; p; p = p->next) flow_sweep_moves(flow, set, p->value);
            break;
        case AST_EXPR_MATCH: {
            flow_sweep_moves(flow, set, e->as.match_expr.subject);
            DroppedSet merged = *set;
            for (const AstMatchArm* arm = e->as.match_expr.arms; arm; arm = arm->next) {
                DroppedSet arm_set = *set;
                flow_sweep_moves(flow, &arm_set, arm->value);
                dropped_union(&merged, &arm_set);
            }
            *set = merged;
            break;
        }
        default: break;
    }
}
/* What one statement's expression `e` moves */
static void flow_move(LifecycleFlow* flow, DroppedSet* set, const AstExpr* e) {
    DroppedSet start = *set;
    flow->statement_start = &start;
    flow_sweep_moves(flow, set, e);
    flow->statement_start = NULL;
}
/* A name bound inside a construct ends with it: what happened to it says
 * nothing about an outer one of the same name. */
static void flow_end_name(DroppedSet* set, const DroppedSet* outer, Str name) {
    if (name.len == 0) return;
    dropped_remove(set, name);
    for (int i = 0; i < outer->count; i++)
        if (str_eq(outer->names[i], name)) gone_add(set, name, outer->how[i]);
}

static void flow_end_scope(DroppedSet* set, const FlowScope* scope) {
    flow_end_name(set, scope->outer, scope->name);
    for (const AstStmt* s = scope->block ? scope->block->first : NULL; s; s = s->next)
        if (s->kind == AST_STMT_LET) flow_end_name(set, scope->outer, s->as.let_stmt.name);
}
static void flow_block(LifecycleFlow* flow, const AstBlock* block, DroppedSet* set);
/* The way out of a scope runs its `defer`s: they see what is gone there. */
static void flow_run_defers(LifecycleFlow* flow, const FlowScope* scope, DroppedSet* set) {
    FlowScope* saved = flow->scope;
    DroppedSet outer = *set;
    FlowScope inside = { .parent = saved, .outer = &outer, .is_defer = true };
    flow->scope = &inside;
    for (const FlowDefer* d = scope->defers; d && !set->unreachable; d = d->earlier) flow_block(flow, d->block, set);
    flow->scope = saved;
}
/* `ret x` while a `defer` that will still run uses x hands over a copy, so x
 * must be of a type that can be copied. */
static void flow_check_handed_over(LifecycleFlow* flow, const FlowScope* scope, const AstExpr* value) {
    while (value && value->kind == AST_EXPR_BOX) value = value->as.unary.operand;
    if (!value || value->kind != AST_EXPR_IDENT) return;
    TypeInfo* type = value->resolved_type;
    if (type && type->kind == TYPE_OPT) type = type->as.opt.base;
    if (!type || type->kind == TYPE_REF) return;
    if (!sema_typeinfo_uncopyable(flow->ctx, type) && !sema_typeinfo_holds_task(s_lifecycle_symbols, type, 0)) return;
    for (; scope; scope = scope->parent)
        for (const FlowDefer* d = scope->defers; d; d = d->earlier) {
            if (!sema_block_mentions_ident(d->block, value->as.ident)) continue;
            char buf[300];
            snprintf(buf, sizeof buf,
                     "cannot hand over '%.*s': a defer that runs after this 'ret' uses it, so the caller would get a "
                     "copy, and its type cannot be copied; do the defer's work before the 'ret'",
                     (int)rae_shown_name(value->as.ident).len, value->as.ident.data);
            flow_report(flow, value->line, value->column, buf);
            return;
        }
}
/* `break` / `continue`: the path goes on after the loop, or at its next pass,
 * without the names of the scopes it leaves. */
static void flow_jump(LifecycleFlow* flow, DroppedSet* set, bool is_break) {
    DroppedSet left = *set;
    const FlowScope* scope = flow->scope;
    for (; scope && !scope->loop && !scope->is_defer; scope = scope->parent) {
        flow_run_defers(flow, scope, &left);
        flow_end_scope(&left, scope);
    }
    if (scope && scope->loop) {
        flow_run_defers(flow, scope, &left);
        flow_end_scope(&left, scope);
        dropped_union(is_break ? &scope->loop->breaks : &scope->loop->continues, &left);
    }
    set->unreachable = true;
}

static void flow_body(LifecycleFlow* flow, const AstBlock* block, DroppedSet* set, FlowLoop* loop);
static void flow_stmt_inner(LifecycleFlow* flow, const AstStmt* s, DroppedSet* set);
/* The names a statement's own blocks bind end with it, so that one hiding an
 * outer name leaves it as it was. */
static void flow_stmt(LifecycleFlow* flow, const AstStmt* s, DroppedSet* set) {
    if (!s) return;
    if (s->kind != AST_STMT_IF && s->kind != AST_STMT_LOOP && s->kind != AST_STMT_MATCH
        && s->kind != AST_STMT_UNSAFE) {
        flow_stmt_inner(flow, s, set);
        return;
    }
    Str saved_names[128];
    bool saved_owned[128];
    int saved_count = flow->hook_count;
    memcpy(saved_names, flow->hook_names, sizeof saved_names);
    memcpy(saved_owned, flow->hook_owned, sizeof saved_owned);
    /* `mainLoop state`: in the body `state` is an alias of the local */
    if (s->kind == AST_STMT_LOOP && s->as.loop_stmt.is_main_loop) {
        for (int i = 0; i < flow->hook_count; i++)
            if (str_eq(flow->hook_names[i], s->as.loop_stmt.main_loop_state)) flow->hook_owned[i] = false;
    }
    DroppedSet outer = *set;
    const AstStmt* binding = s->kind == AST_STMT_IF ? s->as.if_stmt.binding
        : s->kind == AST_STMT_LOOP ? s->as.loop_stmt.init : NULL;
    FlowScope scope = { .parent = flow->scope, .outer = &outer };
    if (binding && binding->kind == AST_STMT_LET) scope.name = binding->as.let_stmt.name;
    flow->scope = &scope;
    flow_stmt_inner(flow, s, set);
    flow->scope = scope.parent;
    flow_end_scope(set, &scope);
    memcpy(flow->hook_names, saved_names, sizeof saved_names);
    memcpy(flow->hook_owned, saved_owned, sizeof saved_owned);
    flow->hook_count = saved_count;
}
static void flow_stmt_inner(LifecycleFlow* flow, const AstStmt* s, DroppedSet* set) {
    switch (s->kind) {
        case AST_STMT_LET:
            flow_sweep_create(flow, s->as.let_stmt.value);
            flow_check_expr(flow, s->as.let_stmt.value, set, s->line, s->column);
            flow_move(flow, set, s->as.let_stmt.value);
            dropped_remove(set, s->as.let_stmt.name);   /* a new binding is live */
            flow_declare(flow, s->as.let_stmt.name, s->as.let_stmt.type);
            break;
        case AST_STMT_DESTRUCT:
            flow_sweep_create(flow, s->as.destruct_stmt.call);
            flow_check_expr(flow, s->as.destruct_stmt.call, set, s->line, s->column);
            flow_move(flow, set, s->as.destruct_stmt.call);
            for (const AstDestructureBinding* b = s->as.destruct_stmt.bindings; b; b = b->next) {
                dropped_remove(set, b->local_name);
                flow_declare(flow, b->local_name, b->type);
            }
            break;
        case AST_STMT_ASSIGN: {
            flow_sweep_create(flow, s->as.assign_stmt.value);
            flow_check_expr(flow, s->as.assign_stmt.value, set, s->line, s->column);
            flow_move(flow, set, s->as.assign_stmt.value);
            const AstExpr* t = s->as.assign_stmt.target;
            if (t && t->kind == AST_EXPR_IDENT) dropped_remove(set, t->as.ident);   /* reinitialized */
            else flow_check_expr(flow, t, set, s->line, s->column);
            break;
        }
        case AST_STMT_EXPR: {
            const AstExpr* e = s->as.expr_stmt;
            const AstExpr* target = flow_destructor_target(flow, e);
            if (target && !(target->kind == AST_EXPR_IDENT && flow_is_hook_name(flow, target->as.ident)))
                target = NULL;
            flow->consuming_drop = target ? e : NULL;
            flow_sweep_create(flow, e);
            flow->consuming_drop = NULL;
            flow_check_expr(flow, e, set, s->line, s->column);   /* dropping twice is a use */
            if (target) dropped_add(set, target->as.ident);
            flow_move(flow, set, e);
            break;
        }
        case AST_STMT_RET:
            for (const AstReturnArg* r = s->as.ret_stmt.values; r; r = r->next) {
                flow_sweep_create(flow, r->value);
                flow_check_expr(flow, r->value, set, s->line, s->column);
            }
            flow->results_only = true;
            for (const AstReturnArg* r = s->as.ret_stmt.values; r; r = r->next) flow_move(flow, set, r->value);
            flow->results_only = false;
            for (const FlowScope* scope = flow->scope; scope && !scope->is_defer; scope = scope->parent) {
                if (!scope->defers) continue;
                flow_check_handed_over(flow, scope, s->as.ret_stmt.values ? s->as.ret_stmt.values->value : NULL);
                /* what the value moves is gone for them */
                DroppedSet left = *set;
                for (const AstReturnArg* r = s->as.ret_stmt.values; r; r = r->next) flow_move(flow, &left, r->value);
                for (; scope; scope = scope->parent) flow_run_defers(flow, scope, &left);
                break;
            }
            set->unreachable = true;
            break;
        case AST_STMT_IF: {
            if (s->as.if_stmt.binding) flow_stmt(flow, s->as.if_stmt.binding, set);
            flow_sweep_create(flow, s->as.if_stmt.condition);
            flow_check_expr(flow, s->as.if_stmt.condition, set, s->line, s->column);
            flow_move(flow, set, s->as.if_stmt.condition);
            DroppedSet then_set = *set; DroppedSet else_set = *set;
            flow_block(flow, s->as.if_stmt.then_block, &then_set);
            flow_block(flow, s->as.if_stmt.else_block, &else_set);
            *set = then_set; dropped_union(set, &else_set);
            break;
        }
        case AST_STMT_LOOP: {
            if (s->as.loop_stmt.init) flow_stmt(flow, s->as.loop_stmt.init, set);
            flow_sweep_create(flow, s->as.loop_stmt.condition);
            flow_sweep_create(flow, s->as.loop_stmt.increment);
            flow_check_expr(flow, s->as.loop_stmt.condition, set, s->line, s->column);
            if (!s->as.loop_stmt.is_range) flow_move(flow, set, s->as.loop_stmt.condition);
            DroppedSet body_set = *set;
            FlowLoop loop = {0};
            loop.breaks.unreachable = loop.continues.unreachable = true;   /* none yet */
            flow_body(flow, s->as.loop_stmt.body, &body_set, &loop);
            dropped_union(&body_set, &loop.continues);
            if (!body_set.unreachable)
                flow_check_expr(flow, s->as.loop_stmt.increment, &body_set, s->line, s->column);
            dropped_union(set, &body_set);
            /* second iteration: what the first one dropped meets the top of the
             * body, and the condition (a collection is evaluated once) */
            if (!s->as.loop_stmt.is_range)
                flow_check_expr(flow, s->as.loop_stmt.condition, set, s->line, s->column);
            DroppedSet again = *set;
            /* ...except a collection loop's binding (`loop let x: T in xs`),
             * which is a fresh value on every pass: moving it on one pass
             * leaves nothing behind for the next */
            if (s->as.loop_stmt.is_range && s->as.loop_stmt.init
                && s->as.loop_stmt.init->kind == AST_STMT_LET)
                dropped_remove(&again, s->as.loop_stmt.init->as.let_stmt.name);
            flow_body(flow, s->as.loop_stmt.body, &again, &loop);
            dropped_union(set, &again);
            dropped_union(set, &loop.continues);
            dropped_union(set, &loop.breaks);
            if (s->as.loop_stmt.is_range) flow_move(flow, set, s->as.loop_stmt.condition);
            break;
        }
        case AST_STMT_MATCH: {
            flow_sweep_create(flow, s->as.match_stmt.subject);
            flow_check_expr(flow, s->as.match_stmt.subject, set, s->line, s->column);
            flow_move(flow, set, s->as.match_stmt.subject);
            DroppedSet merged = *set;
            merged.unreachable = false;
            for (const AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next) {
                DroppedSet case_set = *set;
                flow_block(flow, c->block, &case_set);
                dropped_union(&merged, &case_set);
            }
            *set = merged;
            break;
        }
        case AST_STMT_BREAK: flow_jump(flow, set, true); break;
        case AST_STMT_CONTINUE: flow_jump(flow, set, false); break;
        case AST_STMT_DEFER: {
            /* It runs where its block is left: flow_run_defers */
            FlowScope* scope = flow->scope;
            while (scope && !scope->block) scope = scope->parent;
            if (!scope) break;
            FlowDefer* later = arena_alloc(flow->ctx->ast_arena, sizeof *later);
            *later = (FlowDefer){ .earlier = scope->defers, .block = s->as.defer_stmt.block };
            scope->defers = later;
            break;
        }
        case AST_STMT_UNSAFE:
            flow_block(flow, s->as.unsafe_stmt.block, set);
            break;
        default: break;
    }
}
static void flow_block(LifecycleFlow* flow, const AstBlock* block, DroppedSet* set) {
    flow_body(flow, block, set, NULL);
}
static void flow_body(LifecycleFlow* flow, const AstBlock* block, DroppedSet* set, FlowLoop* loop) {
    DroppedSet outer = *set;
    FlowScope scope = { .parent = flow->scope, .outer = &outer, .block = block, .loop = loop };
    flow->scope = &scope;
    for (const AstStmt* s = block ? block->first : NULL; s && !set->unreachable; s = s->next)
        flow_stmt(flow, s, set);
    if (!set->unreachable) flow_run_defers(flow, &scope, set);
    flow->scope = scope.parent;
    flow_end_scope(set, &scope);
}

static void flow_function(LifecycleFlow* flow, const AstFuncDecl* fd, const AstBlock* body) {
    for (const AstParam* p = fd->params; p; p = p->next) {
        int before = flow->hook_count;
        flow_declare(flow, p->name, p->type);
        /* a parameter without a mode is a borrow */
        if (flow->hook_count > before && !p->type->is_own && !p->type->is_copy) flow->hook_owned[before] = false;
    }
    DroppedSet set = {0};
    flow_block(flow, body, &set);
}

static void sema_lifecycle_post_pass(CompilerContext* ctx, AstModule* module, const char* file,
                                     const AstFuncDecl* fd) {
    if (!fd || !fd->body) return;
    /* The walk goes by name, so a local that hides another has one of its own */
    c_rename_hidden_names(ctx, (AstFuncDecl*)fd);
    LifecycleFlow flow = {0};
    flow.ctx = ctx; flow.module = module; flow.file = file;
    flow_function(&flow, fd, fd->body);
}


// Defined further down (near the statement analyzer); used earlier by the
// module-level global/const decl analysis.
static void sema_const_fill_defaults(Arena* arena, SymbolTable* symbols, AstExpr* literal,
                                     const AstTypeRef* type, int depth);
static void sema_fold_const(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                            AstExpr* init, Symbol* sym, size_t line, size_t col);

typedef struct InstantiationEntry {
    const char* file_path;
    size_t line;
    size_t column;
    struct InstantiationEntry* next;
} InstantiationEntry;

typedef struct InstantiationStack {
    InstantiationEntry* head;
} InstantiationStack;

// Forward declarations
static bool sema_is_list_value_accessor(const AstExpr* expr);
static void sema_analyze_decl(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl);
static void sema_analyze_expr(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr, bool is_value_pos);
/* A second `let`/`var`/`const` of a name already bound in the same scope
 * (the same block; a parameter's name at a function body's top level; a
 * loop's own variable at the top of its body) is an error naming the first.
 * It once passed here and stopped only in clang ("redefinition of 'x'"). A
 * nested block may still shadow an outer binding. */
static void sema_check_rebinding(AstModule* module, SymbolTable* symbols, const AstStmt* stmt) {
    Str name = stmt->as.let_stmt.name;
    Symbol* earlier = symbol_table_first(symbols, name);
    if (!earlier || earlier->scope_depth != symbols->current_depth) return;
    bool is_param = false;
    for (const AstParam* p = s_current_params; p; p = p->next) {
        if (str_eq(p->name, name)) { is_param = true; break; }
    }
    char buf[512];
    if (earlier->decl_line > 0) {
        snprintf(buf, sizeof(buf),
                 "'%.*s' is already bound on line %d in the same scope; a second binding of the same "
                 "name there is not allowed (a nested block may shadow it) — rename one of them",
                 (int)name.len, name.data, earlier->decl_line);
    } else if (is_param) {
        snprintf(buf, sizeof(buf),
                 "'%.*s' is a parameter of this function; a binding at the top of its body cannot reuse "
                 "the name — rename the binding",
                 (int)name.len, name.data);
    } else {
        snprintf(buf, sizeof(buf),
                 "'%.*s' is already bound in the same scope; a second binding of the same name there "
                 "is not allowed — rename one of them",
                 (int)name.len, name.data);
    }
    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column, buf);
    module->had_error = true;
}

static void sema_analyze_stmt(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstStmt* stmt, TypeInfo* current_return_type);
/* "unknown type 'X'": no type by that name is loaded; when the stdlib has a module named X (a file
 * lib/X.rae or a module folder lib/X/), that module is the one to open */
static void sema_report_unknown_type(CompilerContext* ctx, AstModule* module, Str name, size_t line, size_t column) {
    /* the built-in no-value type (a Task of no result), and a type parameter of the generic
     * declaration being resolved, are names sema knows without a symbol */
    if (str_eq_cstr(name, "void") || str_eq_cstr(name, "Void")) return;
    for (const AstIdentifierPart* gp = s_current_generic_params; gp; gp = gp->next)
        if (str_eq(gp->text, name)) return;
    char hint[320] = "";
    if (ctx && ctx->stdlib_dir && name.len > 0 && name.len < 128) {
        char path[1024];
        struct stat info;
        snprintf(path, sizeof path, "%s/%.*s.rae", ctx->stdlib_dir, (int)name.len, name.data);
        bool found = stat(path, &info) == 0;
        if (!found) {
            snprintf(path, sizeof path, "%s/%.*s", ctx->stdlib_dir, (int)name.len, name.data);
            found = stat(path, &info) == 0 && S_ISDIR(info.st_mode);
        }
        if (found) {
            snprintf(hint, sizeof hint, "; it is in the stdlib module '%.*s': add `import %.*s`",
                     (int)name.len, name.data, (int)name.len, name.data);
        }
    }
    char buf[640];
    snprintf(buf, sizeof buf, "unknown type '%.*s': no type by that name is loaded here%s",
             (int)name.len, name.data, hint[0] ? hint : " — did you forget to `import`/`open` its module?");
    /* the file the declaration being checked was written in (a module folder has several) */
    const char* file = s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module);
    diag_error(file, (int)line, (int)column, buf);
    if (module) module->had_error = true;
}

static TypeInfo* sema_resolve_type_internal(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstTypeRef* type_ref);

/* A type written in declaration `decl` (a parameter's or its return's),
 * resolved where `decl` was written: its own package's reach, and any error
 * names its own file and line. A method call weighs functions of other
 * modules by their `this`; checking their types from the CALLER's file
 * reported a type of a package the caller does not depend on, at the
 * caller's file with the callee's line. */
static TypeInfo* sema_resolve_decl_type(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                        const AstDecl* decl, AstTypeRef* type_ref) {
    const char* saved_origin = s_current_decl_origin;
    const AstIdentifierPart* saved_gparams = s_current_generic_params;
    if (decl && decl->origin_file) s_current_decl_origin = decl->origin_file;
    /* a generic declaration's own type parameters are its names here (an unknown-type report
     * skips them) */
    if (decl && decl->kind == AST_DECL_FUNC && decl->as.func_decl.generic_params)
        s_current_generic_params = decl->as.func_decl.generic_params;
    if (decl && decl->kind == AST_DECL_TYPE && decl->as.type_decl.generic_params)
        s_current_generic_params = decl->as.type_decl.generic_params;
    TypeInfo* resolved = sema_resolve_type_internal(ctx, module, symbols, type_ref);
    s_current_decl_origin = saved_origin;
    s_current_generic_params = saved_gparams;
    return resolved;
}
static bool sema_rewrite_match_let(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstStmt* stmt);
static void sema_rewrite_template_match_lets(CompilerContext* ctx, AstModule* module, AstBlock* block);
static void sema_check_own_args(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, const AstFuncDecl* fd, AstCallArg* args, bool skip_receiver);
static bool sema_own_moves_local(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, const AstExpr* operand);
static void sema_analyze_match_expr(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr);
static void sema_reject_view_to_mod_unbound(AstModule* module, SymbolTable* symbols, const AstExpr* call);
static void sema_reject_view_to_mod(AstModule* module, SymbolTable* symbols, const AstParam* p, const AstExpr* value);
static bool expr_roots_in_let(SymbolTable* symbols, const AstExpr* e, Str* base);
static void sema_report_let_write(AstModule* module, int line, int column, Str root, const char* action);
static int s_let_root_lent_line = 0;  /* the spawn that lent the root expr_roots_in_let found, 0: not lent */

/* The open taskScopes (docs/lightweight-spawn-design.md §14.2): the symbol
 * depth just outside each, and the places its spawns lent (frozen until it
 * ends) */
#define SEMA_MAX_TASK_SCOPES 16
typedef struct {
    int outer_depth;
    AstStmt* stmt;
    Symbol* lent[64];
    int lent_count;
} SemaTaskScope;
static SemaTaskScope s_task_scopes[SEMA_MAX_TASK_SCOPES];
static int s_task_scope_count = 0;
/* The first one of the C function being analyzed: a parallelLoop's body is a
 * function of its own, and so is a generic one analyzed at its use */
static int s_task_scope_base = 0;
static void sema_statement_spawn(AstModule* module, AstExpr* spawn);
static bool sema_spawn_lends(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* spawn, AstExpr* call);
static void sema_report_unknown_member(AstModule* module, AstExpr* expr);
static void sema_report_unknown_member_in(AstModule* module, AstExpr* expr, TypeInfo* t);
static TypeInfo* sema_generic_call_result(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                          const AstExpr* call);
static bool sema_type_is_concrete(const TypeInfo* t, int depth);
static TypeInfo* sema_value_type(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, const AstExpr* value,
                                 int depth);
static void sema_spawn_generic_call(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                    AstExpr* spawn, AstExpr* call);
static void sema_spawn_method_call(AstModule* module, SymbolTable* symbols, AstExpr* call);
static bool sema_type_has_field(TypeInfo* t, Str name);
static void sema_render_access(const AstExpr* e, char* out, size_t cap);
static void sema_warn_let_receiver(AstModule* module, SymbolTable* symbols, const AstExpr* call);
static bool expr_is_owning(SymbolTable* symbols, const AstExpr* e);
static TypeInfo* sema_array_type_from_call(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr);
static void ensure_type_match(CompilerContext* ctx, TypeInfo* expected, AstExpr** expr_ptr);
static bool sema_is_pending_create(const AstExpr* e);
static bool sema_is_numeric_kind(TypeKind k);
static bool sema_is_scalar_kind(TypeKind k);
static const char* sema_scalar_name(TypeKind k);
static AstDecl* specialize_decl(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* generic_decl, TypeInfo** args, size_t arg_count, size_t line, size_t column);
static bool sema_shader_from_call(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr);
static bool sema_embed_text_from_call(CompilerContext* ctx, AstModule* module, AstExpr* expr);
AstTypeRef* sema_type_ref_of(CompilerContext* ctx, TypeInfo* t);

AstIdentifierPart* clone_parts(CompilerContext* ctx, const AstIdentifierPart* p) {
    if (!p) return NULL;
    AstIdentifierPart* res = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
    *res = *p;
    res->next = clone_parts(ctx, p->next);
    return res;
}

AstTypeRef* substitute_type_ref(CompilerContext* ctx, const AstIdentifierPart* generic_params, const AstTypeRef* concrete_args, const AstTypeRef* type) {
    if (!type) return NULL;
    if (generic_params && concrete_args && type->parts && !type->parts->next) {
        Str base = type->parts->text;
        const AstIdentifierPart* gp = generic_params;
        const AstTypeRef* arg = concrete_args;
        while (gp && arg) {
            if (str_eq(gp->text, base)) {
                const AstTypeRef* match = arg;
                if (match->generic_args) match = substitute_type_ref(ctx, NULL, NULL, match);
                AstTypeRef* result = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
                *result = *match;
                result->next = NULL;
                result->parts = clone_parts(ctx, match->parts);
                /* resolved_type is normally cleared so the substituted ref
                 * re-resolves in its new context. Array(T, cap: N) must keep
                 * it: its count lives in the TypeInfo, not in the name, so a
                 * bare "Array" ref cannot be re-resolved and would report a
                 * malformed-Array error against synthesized, line-0 nodes. */
                result->resolved_type = (match->resolved_type && match->resolved_type->kind == TYPE_ARRAY)
                    ? match->resolved_type : NULL;
                if (type->is_view) result->is_view = true;
                if (type->is_mod) result->is_mod = true;
                if (type->is_own) result->is_own = true;
                if (type->is_copy) result->is_copy = true;
                /* a view of an optional T refers to the optional, unlike a written `opt view X` */
                result->is_optional_box = (type->is_view || type->is_mod) && !type->is_opt && match->is_opt;
                if (type->is_opt) result->is_opt = true;
                return result;
            }
            gp = gp->next; arg = arg->next;
        }
    }
    if (type->generic_args) {
        AstTypeRef* new_type = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        *new_type = *type;
        new_type->next = NULL;
        new_type->parts = clone_parts(ctx, type->parts);
        AstTypeRef* sub_args = NULL;
        AstTypeRef* last_sub = NULL;
        for (const AstTypeRef* a = type->generic_args; a; a = a->next) {
            AstTypeRef* sub = substitute_type_ref(ctx, generic_params, concrete_args, a);
            if (!sub_args) sub_args = sub; else last_sub->next = sub;
            last_sub = sub;
        }
        new_type->generic_args = sub_args;
        new_type->resolved_type = NULL;
        if (type->is_view) new_type->is_view = true;
        if (type->is_mod) new_type->is_mod = true;
        if (type->is_opt) new_type->is_opt = true;
        return new_type;
    }
    AstTypeRef* result = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
    *result = *type;
    result->resolved_type = NULL;
    result->next = NULL;
    result->parts = clone_parts(ctx, type->parts);
    return result;
}

/* Type arguments as a program writes them (`UInt8`, where the TypeInfo's name is C's) */
static AstTypeRef* sema_written_args(CompilerContext* ctx, TypeInfo** args, size_t count) {
    AstTypeRef* head = NULL;
    AstTypeRef** tail = &head;
    for (size_t i = 0; i < count; i++) {
        *tail = sema_type_ref_of(ctx, args[i]);
        tail = &(*tail)->next;
    }
    return head;
}

/* ---- an instance of a generic function, analyzed as a function is
 * (docs/generic-instances-design.md section 2 points 3 to 5). Its own scope sees the
 * module, not the locals of the call that made it; a `typeName` branch and a field
 * loop of another type are left out before; an error names the instance. The C is
 * still emitted from the template. */

/* Instances the C backend found: analyzed for their errors only, neither emitted
 * from nor put among the module's declarations */
static bool s_checking_backend_instances;
static void sema_decide_instance(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* call);
static void sema_literal_instances(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, TypeInfo* type);
static void sema_drain_instances(CompilerContext* ctx, AstModule* module, SymbolTable* symbols);
static void sema_queue_instance(AstDecl* generic_decl, AstDecl* spec, const AstTypeRef* args,
                                const AstTypeRef* written, size_t line, size_t column);
static bool s_defer_instances;
static void sema_note_rejected_template(const AstDecl* template_decl);

/* The files that declare the type arguments of the instances being analyzed: a
 * generic function calls what is declared for its T where T is (`wasmHostCall`
 * of a program's Host, from lib/wasm) */
static const char* s_instance_type_files[64];
static int s_instance_type_file_count;

static bool sema_instance_argument_module(const AstDecl* decl) {
    if (!decl) return false;
    for (int i = 0; i < s_instance_type_file_count; i++)
        if (decl->origin_file && s_instance_type_files[i] && strcmp(decl->origin_file, s_instance_type_files[i]) == 0)
            return true;
    return false;
}

static void sema_instance_name(char* into, size_t size, const AstDecl* generic_decl, const AstTypeRef* written,
                               const char* made_in, size_t line) {
    const AstFuncDecl* fd = &generic_decl->as.func_decl;
    size_t pos = (size_t)snprintf(into, size, "%.*s(", (int)fd->name.len, fd->name.data);
    const AstTypeRef* arg = written;
    for (const AstIdentifierPart* p = fd->generic_params; p && arg && pos < size; p = p->next, arg = arg->next) {
        Str spelled = get_base_type_name(arg);
        pos += (size_t)snprintf(into + pos, size - pos, "%s%.*s: %s%.*s%s", p == fd->generic_params ? "" : ", ",
                                (int)p->text.len, p->text.data, arg->is_opt ? "opt " : "",
                                (int)spelled.len, spelled.data, arg->generic_args ? "(...)" : "");
    }
    if (pos < size) pos += (size_t)snprintf(into + pos, size - pos, ")");
    if (made_in && line && pos < size)
        snprintf(into + pos, size - pos, ", made at %s:%zu", diag_simplify_path(made_in), line);
}

static void sema_analyze_instance(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                  AstDecl* generic_decl, AstDecl* spec, const AstTypeRef* args_tr,
                                  const AstTypeRef* written, size_t line, size_t column) {
    (void)column;
    /* (a generic function that calls itself with a type made of T has no end) */
    if (s_instance_depth >= 48) return;
    AstFuncDecl* fd = &spec->as.func_decl;
    AstBlock* folded = reflect_instantiate_body(ctx, module, fd->body, fd->params,
                                                generic_decl->as.func_decl.generic_params, args_tr);
    if (folded) fd->body = folded;
    char* name = arena_alloc(ctx->ast_arena, 320);
    sema_instance_name(name, 320, generic_decl, written, s_current_decl_origin, line);

    const char* saved_origin = s_current_decl_origin;
    int saved_unsafe_depth = s_unsafe_depth;
    int saved_loop_depth = s_loop_depth;
    int saved_scope_base = s_task_scope_base;
    int saved_defer_depth = s_defer_depth;
    int saved_hidden = symbols->hidden_below;
    const AstParam* saved_params = s_current_params;
    const AstIdentifierPart* saved_gparams = s_current_generic_params;
    s_loop_depth = 0;
    s_task_scope_base = s_task_scope_count;
    s_defer_depth = 0;
    s_instance_depth++;
    symbol_table_push_scope(symbols);
    symbols->hidden_below = symbols->current_depth;
    if (generic_decl->origin_file) s_current_decl_origin = generic_decl->origin_file;
    /* The concrete names too (an enum this file can name keeps its declaration:
     * without it `Kind.large` is a field of nothing) */
    const AstTypeRef* ga = args_tr;
    for (const AstIdentifierPart* gp = generic_decl->as.func_decl.generic_params; gp && ga; gp = gp->next, ga = ga->next) {
        TypeInfo* ti = ga->resolved_type;
        bool own_enum = ti && ti->kind == TYPE_INT && ti->as.integer.enum_decl
            && sema_package_reaches(s_current_decl_origin, ti->as.integer.enum_decl);
        if (ti && ti->name.len > 0 && !str_eq(ti->name, gp->text) && !own_enum)
            symbol_table_define(symbols, ctx->ast_arena, ti->name, NULL, ti, false);
    }
    int saved_type_files = s_instance_type_file_count;
    for (const AstTypeRef* a = args_tr; a && s_instance_type_file_count < 64; a = a->next) {
        const TypeInfo* ti = a->resolved_type;
        const AstDecl* declared = !ti ? NULL
            : (ti->kind == TYPE_STRUCT || ti->kind == TYPE_GENERIC_INST) ? ti->as.structure.decl
            : ti->kind == TYPE_INT ? ti->as.integer.enum_decl : NULL;
        if (declared) s_instance_type_files[s_instance_type_file_count++] = declared->origin_file;
    }
    diag_push_context(name);
    sema_analyze_decl(ctx, module, symbols, spec);
    diag_pop_context();
    s_instance_type_file_count = saved_type_files;
    fd->is_analyzed_instance = true;
    symbol_table_pop_scope(symbols);
    symbols->hidden_below = saved_hidden;
    s_instance_depth--;
    s_current_decl_origin = saved_origin;
    s_unsafe_depth = saved_unsafe_depth;
    s_loop_depth = saved_loop_depth;
    s_task_scope_base = saved_scope_base;
    s_defer_depth = saved_defer_depth;
    s_current_params = saved_params;
    s_current_generic_params = saved_gparams;
}

static AstDecl* specialize_decl(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* generic_decl, TypeInfo** args, size_t arg_count, size_t line, size_t column) {
    (void)line;
    (void)column;
    AstDecl* existing = type_registry_find_specialization(ctx->type_registry, generic_decl, args, arg_count);
    if (existing) return existing;
    AstDecl* spec = arena_alloc(ctx->ast_arena, sizeof(AstDecl));
    *spec = *generic_decl; spec->next = NULL;
    if (spec->kind == AST_DECL_FUNC) {
        spec->as.func_decl.generic_template = generic_decl;
        // Specializations are NOT templates — clear generic_params.
        // Use generic_template->generic_params when param names are needed.
        spec->as.func_decl.generic_params = NULL;
    }
    else if (spec->kind == AST_DECL_TYPE) spec->as.type_decl.generic_template = generic_decl;
    AstTypeRef* args_tr = NULL; AstTypeRef* last_tr = NULL;
    for (size_t i = 0; i < arg_count; i++) {
        AstTypeRef* tr = NULL;
        if (args[i] && ((args[i]->kind == TYPE_STRUCT && args[i]->as.structure.decl
                         && args[i]->as.structure.generic_count > 0)
                        || args[i]->kind == TYPE_TASK || args[i]->kind == TYPE_ARRAY || args[i]->kind == TYPE_OPT
                        || args[i]->kind == TYPE_BUFFER
                        /* a fixed-width integer's TypeInfo is named as in C (`uint8_t`) */
                        || (args[i]->kind == TYPE_INT && !args[i]->as.integer.enum_decl))) {
            // A generic instantiation argument (`decodeField` over a
            // `List(String)` field): spell the template name with its args,
            // not the mangled TypeInfo name `List_String`, so the
            // specialization's params/returns substitute to a real type (#1007).
            // A Task(T) has no TypeInfo name at all: its spelling came out
            // empty, and `List(Task(Int))` became the C type `rae_List_rae_`.
            tr = sema_type_ref_of(ctx, args[i]);
        } else {
            tr = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
            memset(tr, 0, sizeof(*tr));
            tr->resolved_type = args[i];
            tr->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
            memset(tr->parts, 0, sizeof(*tr->parts));
            tr->parts->text = args[i]->name;
        }
        tr->next = NULL;
        if (!args_tr) args_tr = tr; else last_tr->next = tr;
        last_tr = tr;
    }
    if (generic_decl->kind == AST_DECL_FUNC) {
        spec->as.func_decl.specialization_args = args_tr;
        AstParam* head = NULL; AstParam* tail = NULL; AstParam* p = generic_decl->as.func_decl.params;
        while (p) {
            AstParam* np = arena_alloc(ctx->ast_arena, sizeof(AstParam));
            *np = *p; np->type = substitute_type_ref(ctx, generic_decl->as.func_decl.generic_params, args_tr, p->type); np->next = NULL;
            /* at the template's place, so an error of the instance's parameter has one */
            if (np->type && p->type && np->type != p->type && !np->type->line) {
                np->type->line = p->type->line;
                np->type->column = p->type->column;
            }
            if (!head) head = np; else tail->next = np;
            tail = np; p = p->next;
        }
        spec->as.func_decl.params = head;
        if (generic_decl->as.func_decl.returns) {
            AstReturnItem* head_ret = NULL; AstReturnItem* tail_ret = NULL; AstReturnItem* r = generic_decl->as.func_decl.returns;
            while (r) {
                AstReturnItem* nr = arena_alloc(ctx->ast_arena, sizeof(AstReturnItem));
                *nr = *r; nr->type = substitute_type_ref(ctx, generic_decl->as.func_decl.generic_params, args_tr, r->type); nr->next = NULL;
                if (!head_ret) head_ret = nr; else tail_ret->next = nr;
                tail_ret = nr; r = r->next;
            }
            spec->as.func_decl.returns = head_ret;
        }
        AstCloner cloner = {
            .ctx = ctx,
            .params = generic_decl->as.func_decl.generic_params,
            .args = sema_written_args(ctx, args, arg_count),
        };
        spec->as.func_decl.body = ast_clone_block(&cloner, generic_decl->as.func_decl.body);
        ast_clone_check(&cloner, generic_decl->as.func_decl.body, spec->as.func_decl.body, generic_decl->as.func_decl.name);

        /* Known before it is analyzed: a call of itself in its body finds it */
        type_registry_add_specialization(ctx->type_registry, generic_decl, args, arg_count, spec);
        /* one sema decided for a call (sema_instances.inc): analyzed after the
         * function that made it; not emitted from until step 5 */
        bool deferred = s_defer_instances;
        if (!s_checking_backend_instances && !deferred) {
            if (module) { spec->next = module->decls; module->decls = spec; }
            sema_register_function_specialization(ctx, &generic_decl->as.func_decl, args_tr);
        }
        if (spec->as.func_decl.body && symbols && deferred)
            sema_queue_instance(generic_decl, spec, args_tr, cloner.args, line, column);
        else if (spec->as.func_decl.body && symbols)
            sema_analyze_instance(ctx, module, symbols, generic_decl, spec, args_tr, cloner.args, line, column);
        return spec;
    } else if (generic_decl->kind == AST_DECL_TYPE) {
        spec->as.type_decl.specialization_args = args_tr;
        AstCloner cloner = {
            .ctx = ctx,
            .params = generic_decl->as.type_decl.generic_params,
            .args = sema_written_args(ctx, args, arg_count),
        };
        AstTypeField* head = NULL; AstTypeField* tail = NULL; AstTypeField* f = generic_decl->as.type_decl.fields;
        while (f) {
            AstTypeField* nf = arena_alloc(ctx->ast_arena, sizeof(AstTypeField));
            *nf = *f; nf->type = substitute_type_ref(ctx, generic_decl->as.type_decl.generic_params, args_tr, f->type);
            nf->default_value = ast_clone_expr(&cloner, f->default_value); nf->next = NULL;
            if (!head) head = nf; else tail->next = nf;
            tail = nf; f = f->next;
        }
        spec->as.type_decl.fields = head;
        
        TypeInfo* spec_ti = type_get_struct(ctx->type_registry, generic_decl, args, arg_count);
        spec_ti->as.structure.generic_count = arg_count;
        spec_ti->as.structure.generic_args = arena_alloc(ctx->ast_arena, sizeof(TypeInfo*) * arg_count);
        memcpy(spec_ti->as.structure.generic_args, args, sizeof(TypeInfo*) * arg_count);
        
        // Generate a consistent specialized name (e.g. List_int64_t)
        char name_buf[1024]; size_t name_pos = 0;
        name_pos += snprintf(name_buf + name_pos, sizeof(name_buf) - name_pos, "%.*s", (int)generic_decl->as.type_decl.name.len, generic_decl->as.type_decl.name.data);
        if (arg_count > 0) {
            name_pos += snprintf(name_buf + name_pos, sizeof(name_buf) - name_pos, "_");
            for (size_t i = 0; i < arg_count; i++) {
                Str arg_mangled = type_mangle_name(ctx->ast_arena, args[i]);
                // Strip 'rae_' prefix from arg name for the internal TypeInfo name
                const char* arg_data = arg_mangled.data; size_t arg_len = arg_mangled.len;
                if (arg_len > 4 && memcmp(arg_data, "rae_", 4) == 0) { arg_data += 4; arg_len -= 4; }
                
                name_pos += snprintf(name_buf + name_pos, sizeof(name_buf) - name_pos, "%.*s", (int)arg_len, arg_data);
                if (i < arg_count - 1) name_pos += snprintf(name_buf + name_pos, sizeof(name_buf) - name_pos, "_");
            }
        }
        char* spec_name = arena_alloc(ctx->ast_arena, name_pos + 1);
        memcpy(spec_name, name_buf, name_pos + 1);
        spec_ti->name = (Str){ .data = spec_name, .len = name_pos };

        spec->resolved_type = spec_ti;

        AstTypeRef* tr = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        tr->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
        tr->parts->text = generic_decl->as.type_decl.name;
        tr->generic_args = args_tr;
        tr->resolved_type = spec->resolved_type;
        sema_register_generic_type(ctx, tr);
    }
    type_registry_add_specialization(ctx->type_registry, generic_decl, args, arg_count, spec);
    if (module) { spec->next = module->decls; module->decls = spec; }
    if (generic_decl->kind == AST_DECL_FUNC) {
        sema_register_function_specialization(ctx, &generic_decl->as.func_decl, args_tr);
    }
    return spec;
}

Str get_base_type_name(const AstTypeRef* type) {
    if (!type) return (Str){0};
    if (type->parts) return type->parts->text;
    if (type->resolved_type) {
        TypeInfo* t = type->resolved_type;
        while (t && (t->kind == TYPE_REF || t->kind == TYPE_OPT)) {
            if (t->kind == TYPE_REF) t = t->as.ref.base;
            else if (t->kind == TYPE_OPT) t = t->as.opt.base;
            else break;
        }
        if (t) {
            if (t->kind == TYPE_STRUCT && t->as.structure.decl && t->as.structure.decl->kind == AST_DECL_TYPE) {
                const AstTypeDecl* td = &t->as.structure.decl->as.type_decl;
                if (td->generic_template && td->generic_template->kind == AST_DECL_TYPE) {
                    return td->generic_template->as.type_decl.name;
                }
            }
            return t->name;
        }
    }
    return (Str){0};
}

Str get_decl_name(const AstDecl* d) {
    if (!d) return (Str){0};
    switch (d->kind) {
        case AST_DECL_TYPE: return d->as.type_decl.name;
        case AST_DECL_FUNC: return d->as.func_decl.name;
        case AST_DECL_ENUM: return d->as.enum_decl.name;
        case AST_DECL_GLOBAL_LET: return d->as.let_decl.name;
        default: return (Str){0};
    }
}

/* An Array receiver only matches a `this: Array(T, cap: N)` pattern with the
 * SAME cap: infer_generic_args binds T positionally and never looks at the
 * value argument, so without this every cap's `copyAt` would match every
 * Array. The cap is read from the pattern's folded value argument, or from
 * its integer literal when the pattern was never resolved. */
static int64_t sema_array_pattern_cap(const AstTypeRef* pattern) {
    if (!pattern) return -1;
    const TypeInfo* pt = pattern->resolved_type;
    if (pt && pt->kind == TYPE_REF) pt = pt->as.ref.base;
    if (pt && pt->kind == TYPE_ARRAY) return pt->as.array.count;
    for (const AstTypeRef* a = pattern->generic_args; a; a = a->next) {
        if (!a->is_value_arg) continue;
        if (a->value_is_folded) return a->value_folded;
        if (a->value_expr && a->value_expr->kind == AST_EXPR_INTEGER) {
            char buf[32]; size_t n = a->value_expr->as.integer.len < 31 ? a->value_expr->as.integer.len : 31;
            memcpy(buf, a->value_expr->as.integer.data, n); buf[n] = '\0';
            return (int64_t)strtoll(buf, NULL, 10);
        }
        return -1;
    }
    return -1;
}
static bool sema_array_receiver_matches(const AstTypeRef* pattern, const TypeInfo* receiver) {
    if (!receiver || receiver->kind != TYPE_ARRAY) return true;
    if (!pattern || !str_eq_cstr(get_base_type_name(pattern), "Array")) return false;
    return sema_array_pattern_cap(pattern) == receiver->as.array.count;
}

/* Makes a type argument the payload of the optional it is, in its resolved type too */
static void infer_strip_opt(AstTypeRef* type) {
    type->is_opt = false;
    TypeInfo* resolved = type->resolved_type;
    while (resolved && (resolved->kind == TYPE_OPT || resolved->kind == TYPE_REF))
        resolved = resolved->kind == TYPE_OPT ? resolved->as.opt.base : resolved->as.ref.base;
    type->resolved_type = resolved;
}

/* The type argument a pattern's `T` / `opt T` (`List(T)`, `List(opt T)`) binds
 * to: an `opt T` binds T to the payload */
static const AstTypeRef* infer_bound_argument(CompilerContext* ctx, const AstTypeRef* pattern, const AstTypeRef* concrete) {
    if (!pattern->is_opt || !concrete->is_opt) return concrete;
    AstTypeRef* payload = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
    *payload = *concrete;
    payload->next = NULL;
    infer_strip_opt(payload);
    return payload;
}

AstTypeRef* infer_generic_args(CompilerContext* ctx, const AstFuncDecl* func, const AstTypeRef* pattern, const AstTypeRef* concrete_type) {
    if (!func || !func->generic_params || !pattern || !concrete_type) return NULL;
    Str pattern_base = get_base_type_name(pattern);
    Str receiver_base = get_base_type_name(concrete_type);
    // Bases need only align when the type params are NESTED (ComponentTable(A) vs
    // ComponentTable(Pos)); a BARE generic-param pattern (`world: W`) binds W to
    // the whole concrete type and deliberately does NOT require the bases equal.
    bool bases_align = str_eq(pattern_base, receiver_base);
    AstTypeRef* inferred_list = NULL; AstTypeRef* last_inferred = NULL;
    for (const AstIdentifierPart* gp = func->generic_params; gp; gp = gp->next) {
        AstTypeRef* match = NULL;
        if (str_eq(pattern_base, gp->text)) {
            // Bare generic-param pattern: bind the param to the whole concrete
            // type. view/mod/own on the pattern are PARAMETER modes, not part of
            // the type argument, so strip them.
            AstTypeRef* bare = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
            *bare = *concrete_type; bare->next = NULL;
            bare->is_view = false; bare->is_mod = false; bare->is_own = false;
            bare->is_copy = false; bare->is_val = false;
            // `opt` IS part of the type argument: an `opt Int` passed to
            // `value: view T` binds T = opt Int (a pattern `value: opt T`
            // binds T to the payload instead).
            if (pattern->is_opt) infer_strip_opt(bare);
            match = bare;
        } else if (bases_align) {
        const AstTypeRef* p_arg = pattern->generic_args; const AstTypeRef* r_arg = concrete_type->generic_args;
        while (p_arg && r_arg) {
            Str p_name = get_base_type_name(p_arg);
            if (str_eq(p_name, gp->text)) { match = (AstTypeRef*)infer_bound_argument(ctx, p_arg, r_arg); break; }
            p_arg = p_arg->next; r_arg = r_arg->next;
        }
        }
        if (match) {
            AstTypeRef* copy = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
            *copy = *match; copy->next = NULL;
            if (!inferred_list) inferred_list = copy; else last_inferred->next = copy;
            last_inferred = copy;
        } else return NULL;
    }
    return inferred_list;
}

// Multi-type-param inference: bind EVERY generic param of `func` by matching all
// its param patterns against the corresponding call-argument types, accumulating
// across params. `patterns[k]`/`concretes[k]` are the k-th param's declared type
// and its call argument's inferred type (parallel arrays of length `pair_count`).
// Unlike infer_generic_args — which requires a SINGLE pattern to bind every param
// and so only ever works for one type param — this binds each param from
// whichever argument mentions it, so query2(A, B, a: T(A), b: T(B)) binds A from
// `a` and B from `b`. Returns the full ordered concrete-args list iff every
// generic param got bound, else NULL. For a one-type-param function it yields the
// same result as the single-pattern path.
AstTypeRef* infer_generic_args_multi(CompilerContext* ctx, const AstFuncDecl* func,
                                     const AstTypeRef** patterns, const AstTypeRef** concretes,
                                     size_t pair_count) {
    if (!func || !func->generic_params) return NULL;
    size_t gcount = 0;
    for (const AstIdentifierPart* gp = func->generic_params; gp; gp = gp->next) gcount++;
    if (gcount == 0 || gcount > 32) return NULL;
    const AstTypeRef* binding[32];
    for (size_t i = 0; i < gcount; i++) binding[i] = NULL;
    size_t gi = 0;
    for (const AstIdentifierPart* gp = func->generic_params; gp; gp = gp->next, gi++) {
        for (size_t k = 0; k < pair_count && !binding[gi]; k++) {
            const AstTypeRef* pat = patterns[k];
            const AstTypeRef* conc = concretes[k];
            if (!pat || !conc) continue;
            // Bare generic-param pattern (`world: W`): the whole parameter type
            // IS the type param, so bind it to the concrete argument type. Modes
            // (view/mod) are parameter modes, not part of the type argument.
            if (str_eq(get_base_type_name(pat), gp->text)) {
                AstTypeRef* bare = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
                *bare = *conc; bare->next = NULL;
                bare->is_view = false; bare->is_mod = false; bare->is_own = false;
                bare->is_copy = false; bare->is_val = false;
                // `opt` IS part of the type argument (an `opt Int` binds
                // T = opt Int); only a pattern that spells `opt T` itself
                // binds T to the payload.
                if (pat->is_opt) infer_strip_opt(bare);
                binding[gi] = bare; break;
            }
            // Base names must align so the generic_args match positionally
            // (e.g. pattern ComponentTable(A) vs concrete ComponentTable(Pos)).
            if (!str_eq(get_base_type_name(pat), get_base_type_name(conc))) continue;
            const AstTypeRef* p_arg = pat->generic_args;
            const AstTypeRef* r_arg = conc->generic_args;
            while (p_arg && r_arg) {
                if (str_eq(get_base_type_name(p_arg), gp->text)) {
                    binding[gi] = infer_bound_argument(ctx, p_arg, r_arg);
                    break;
                }
                p_arg = p_arg->next; r_arg = r_arg->next;
            }
        }
        if (!binding[gi]) return NULL;  // an unbound param -> inference fails
    }
    AstTypeRef* head = NULL; AstTypeRef* tail = NULL;
    for (size_t i = 0; i < gcount; i++) {
        AstTypeRef* copy = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        *copy = *binding[i]; copy->next = NULL;
        if (!head) head = copy; else tail->next = copy;
        tail = copy;
    }
    return head;
}

/* The first argument of enumName, enumFromName, enumMembers and enumCount: a name.
 * In an instance of a generic function, also what its type parameter is there. */
static bool sema_names_enum_type(const AstExpr* value) {
    return value->kind == AST_EXPR_IDENT || value->is_written_out;
}
static AstTypeRef* sema_type_ref_of_expr(CompilerContext* ctx, const AstExpr* expr);

// Is this call argument a bare TYPE name (a primitive like `Float`, or a
// user/enum type), i.e. a positional type argument filling a `T: type`
// generic parameter rather than a value? Used to tell `createList(Float)`
// (type arg only, value param `cap` missing) from `createList(Float, cap: 0)`.
static bool sema_arg_is_type_name(SymbolTable* symbols, const AstExpr* v) {
    if (!v) return false;
    // A generic-type instantiation written as a call — `List(Int)`,
    // `Map(String, Int)` — is a positional TYPE argument, exactly like a bare
    // `Int`. The callee names a (generic) type and every argument is itself a
    // type, positionally. This lets `List.create(List(Int), cap: n)` construct
    // a list whose element type is itself a list, the same as `create(Int, …)`.
    if (v->kind == AST_EXPR_CALL) {
        const AstExpr* callee = v->as.call.callee;
        if (!callee || callee->kind != AST_EXPR_IDENT) return false;
        Symbol* cs = symbol_table_lookup(symbols, callee->as.ident);
        /* `Task(Int)` names a type with no declaration (a type written out in an instance) */
        bool callee_is_type = (cs && cs->decl
            && (cs->decl->kind == AST_DECL_TYPE || cs->decl->kind == AST_DECL_ENUM))
            || (!cs && str_eq_cstr(callee->as.ident, "Task"));
        if (!callee_is_type) return false;
        for (const AstCallArg* a = v->as.call.args; a; a = a->next)
            if (a->name.len != 0 || !sema_arg_is_type_name(symbols, a->value)) return false;
        return true;
    }
    if (v->kind != AST_EXPR_IDENT) return false;
    Str n = v->as.ident;
    static const char* const prims[] = {
        "Int","Int64","Int32","Int16","Int8","UInt64","UInt32","UInt16","UInt8",
        "Float","Float32","Float64","Bool","String","Char","Char32","Any","Void","Ptr"};
    for (size_t i = 0; i < sizeof(prims)/sizeof(prims[0]); i++)
        if (str_eq_cstr(n, prims[i])) return true;
    Symbol* s = symbol_table_lookup(symbols, n);
    /* in an instance of a generic function, its concrete type names are defined
     * with their type and no declaration (`Host` for `H`) */
    if (s && !s->decl && s->type && s->type->name.len && str_eq(s->type->name, n)) return true;
    return s && s->decl && (s->decl->kind == AST_DECL_TYPE || s->decl->kind == AST_DECL_ENUM);
}

// ===== #926: call ARGUMENTS against the callee's PARAMETERS =================
//
// Rae's call arguments are named, and the name is CHECKED information, not
// decoration: `takesTwo(alpha: 1, gamma: 2)` binds positionally in the backend
// and used to compile and run, and a missing or extra argument only died in
// the emitted C (the mangled name embeds the arity, so the symbol did not
// exist). Both are sema errors now, at the call site, naming the callee's
// signature. Type parameters (`T: type`) are not value parameters and never
// appear in the rendered signature; a bare TYPE argument in the value list is
// the positional generic form and is not counted against them.

// Renders `name(alpha: view Int, beta: mod Point)` into `out`.
static void sema_render_signature(const AstFuncDecl* fd, char* out, size_t cap) {
    size_t pos = 0;
    int w = snprintf(out, cap, "%.*s(", (int)fd->name.len, fd->name.data);
    if (w > 0) pos = (size_t)w;
    for (const AstParam* p = fd->params; p && pos < cap; p = p->next) {
        const char* mode = "";
        if (p->type) {
            if (p->type->is_mod) mode = "mod ";
            else if (p->type->is_own) mode = "own ";
            else if (p->type->is_copy) mode = "copy ";
            else if (p->type->is_view) mode = "view ";
        }
        char tname[128]; size_t tp = 0; tname[0] = '\0';
        if (p->type && p->type->is_opt) { snprintf(tname, sizeof tname, "opt "); tp = 4; }
        for (const AstIdentifierPart* part = p->type ? p->type->parts : NULL; part && tp < sizeof tname; part = part->next) {
            int tw = snprintf(tname + tp, sizeof tname - tp, "%s%.*s", part == p->type->parts ? "" : "/", (int)part->text.len, part->text.data);
            if (tw > 0) tp += (size_t)tw;
        }
        if (p->type && p->type->generic_args && tp < sizeof tname) {
            int tw = snprintf(tname + tp, sizeof tname - tp, "(");
            if (tw > 0) tp += (size_t)tw;
            for (const AstTypeRef* g = p->type->generic_args; g && tp < sizeof tname; g = g->next) {
                const char* gname = g->parts ? "" : "?";
                (void)gname;
                int gw = snprintf(tname + tp, sizeof tname - tp, "%s%.*s", g == p->type->generic_args ? "" : ", ",
                                  g->parts ? (int)g->parts->text.len : 1, g->parts ? g->parts->text.data : "?");
                if (gw > 0) tp += (size_t)gw;
            }
            if (tp < sizeof tname) { tw = snprintf(tname + tp, sizeof tname - tp, ")"); if (tw > 0) tp += (size_t)tw; }
        }
        w = snprintf(out + pos, cap - pos, "%s%.*s: %s%s", p == fd->params ? "" : ", ",
                     (int)p->name.len, p->name.data, mode, tname);
        if (w > 0) pos += (size_t)w;
    }
    if (pos < cap) snprintf(out + pos, cap - pos, ")");
}

/* Does every named argument name the parameter at its position? (A type argument
 * of a generic function has no parameter.) */
static bool sema_call_names_fit(SymbolTable* symbols, const AstFuncDecl* fd, AstCallArg* args) {
    const AstParam* p = fd->params;
    for (AstCallArg* a = args; a; a = a->next) {
        if (fd->generic_params && !a->name.len && sema_arg_is_type_name(symbols, a->value)) continue;
        if (!p) return true;
        if (a->name.len && !str_eq(a->name, p->name)) return false;
        p = p->next;
    }
    return true;
}

/* A function of the project, called from the project */
static bool sema_decl_is_own(const AstDecl* d) {
    if (!d || !d->origin_file || !s_current_decl_origin || sema_decl_in_lib(d)) return false;
    AstDecl caller = {0};
    caller.kind = AST_DECL_FUNC;
    caller.origin_file = s_current_decl_origin;
    return !sema_decl_in_lib(&caller);
}

// The call is bound to `fd`: every NAMED argument must name the parameter at
// its position (arguments are positional; the name is checked, not used to
// reorder), and no name may appear twice. A bare type argument filling a
// generic slot is skipped. Reports at the argument.
static void sema_check_call_arg_names(AstModule* module, SymbolTable* symbols, const AstFuncDecl* fd, AstCallArg* args) {
    char sig[512];
    bool rendered = false;
    const AstParam* p = fd->params;
    for (AstCallArg* a = args; a; a = a->next) {
        if (fd->generic_params && !a->name.len && sema_arg_is_type_name(symbols, a->value)) continue;
        for (AstCallArg* b = args; b != a; b = b->next) {
            if (a->name.len && b->name.len && str_eq(a->name, b->name)) {
                if (!rendered) { sema_render_signature(fd, sig, sizeof sig); rendered = true; }
                char buf[700];
                snprintf(buf, sizeof buf, "duplicate argument '%.*s' in call to %s",
                         (int)a->name.len, a->name.data, sig);
                diag_error(sema_diag_file(module), (int)a->value->line, (int)a->value->column, buf);
                if (module) module->had_error = true;
                return;
            }
        }
        if (!p) return;
        if (a->name.len && !str_eq(a->name, p->name)) {
            if (!rendered) { sema_render_signature(fd, sig, sizeof sig); rendered = true; }
            char buf[700];
            snprintf(buf, sizeof buf,
                "argument '%.*s' does not match parameter '%.*s' of %s — arguments are positional and their names must match the parameters",
                (int)a->name.len, a->name.data, (int)p->name.len, p->name.data, sig);
            diag_error(sema_diag_file(module), (int)a->value->line, (int)a->value->column, buf);
            if (module) module->had_error = true;
            return;
        }
        p = p->next;
    }
}

// No candidate of `name` took `arg_count` arguments: report the count against
// the candidates' signatures (missing / extra argument), like #751's
// unknown-function message names what IS loaded.
static void sema_report_arity_mismatch(AstModule* module, Str name, size_t arg_count,
                                       const AstDecl* const* cands, size_t cand_count,
                                       size_t line, size_t column) {
    char buf[1400]; size_t pos = 0;
    const AstFuncDecl* fd0 = &cands[0]->as.func_decl;
    size_t pc0 = 0; for (const AstParam* p = fd0->params; p; p = p->next) pc0++;
    int w;
    if (cand_count == 1)
        w = snprintf(buf, sizeof buf, "call to '%.*s' has %zu argument%s but it takes %zu: ",
                     (int)name.len, name.data, arg_count, arg_count == 1 ? "" : "s", pc0);
    else
        w = snprintf(buf, sizeof buf, "call to '%.*s' has %zu argument%s, which matches none of its signatures: ",
                     (int)name.len, name.data, arg_count, arg_count == 1 ? "" : "s");
    if (w > 0) pos = (size_t)w;
    for (size_t i = 0; i < cand_count && pos < sizeof buf; i++) {
        char sig[512]; sema_render_signature(&cands[i]->as.func_decl, sig, sizeof sig);
        w = snprintf(buf + pos, sizeof buf - pos, "%s%s", i ? "; " : "", sig);
        if (w > 0) pos += (size_t)w;
    }
    diag_error(sema_diag_file(module), (int)line, (int)column, buf);
    if (module) module->had_error = true;
}

// Does the method call's argument list fit `fd` (receiver first): the same
// number of value arguments as parameters after `this`, and each named
// argument naming the parameter at its place? Type parameters (`T: type`) and
// bare type arguments of a generic function are not counted.
static bool sema_method_args_fit(SymbolTable* symbols, const AstFuncDecl* fd, AstCallArg* args) {
    const AstParam* p = fd->params;
    while (p && str_eq_cstr(get_base_type_name(p->type), "type")) p = p->next;
    if (!p) return false;
    p = p->next;
    for (AstCallArg* a = args; a; a = a->next) {
        if (fd->generic_params && !a->name.len && sema_arg_is_type_name(symbols, a->value)) continue;
        while (p && str_eq_cstr(get_base_type_name(p->type), "type")) p = p->next;
        if (!p) return false;
        if (a->name.len && !str_eq(a->name, p->name)) return false;
        p = p->next;
    }
    while (p && str_eq_cstr(get_base_type_name(p->type), "type")) p = p->next;
    return p == NULL;
}

// A method call `value.f(args)` bound to `bound`: a missing or extra
// argument, or a named argument that is not the parameter at its place, is
// refused here, at the call, instead of reaching the C compiler (which saw
// "too few arguments" while an argument filled the wrong parameter). The
// binding picks a function by its receiver, so before reporting, every
// function of that name for the same receiver type is tried: any that fits
// is the one the backend binds, and the call stands.
static void sema_check_method_call_args(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                        const AstDecl* bound, AstExpr* expr) {
    const AstFuncDecl* bfd = &bound->as.func_decl;
    if (bfd->generic_template) bfd = &bfd->generic_template->as.func_decl;
    AstCallArg* args = expr->as.method_call.args;
    if (sema_method_args_fit(symbols, bfd, args)) return;
    const AstParam* brecv = bfd->params;
    while (brecv && str_eq_cstr(get_base_type_name(brecv->type), "type")) brecv = brecv->next;
    if (!brecv) return;
    Str recv_base = get_base_type_name(brecv->type);
    Str name = expr->as.method_call.method_name;
    const AstDecl* cands[8]; size_t cand_count = 0;
    for (size_t di = 0; di < ctx->all_decl_count; di++) {
        const AstDecl* d = ctx->all_decls[di];
        if (d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
        if (!str_eq(d->as.func_decl.name, name)) continue;
        const AstParam* recv = d->as.func_decl.params;
        while (recv && str_eq_cstr(get_base_type_name(recv->type), "type")) recv = recv->next;
        if (!recv || !str_eq(get_base_type_name(recv->type), recv_base)) continue;
        if (sema_method_args_fit(symbols, &d->as.func_decl, args)) {
            // an overload of the same receiver fits: bind the call to it (a
            // non-generic one; a generic one is specialized by the backend)
            if (!d->as.func_decl.generic_params && !bfd->generic_params && d != bound) {
                expr->decl_link = (AstDecl*)d;
                expr->resolved_type = d->as.func_decl.returns
                    ? sema_resolve_decl_type(ctx, module, symbols, d, d->as.func_decl.returns->type) : NULL;
                const AstParam* p = d->as.func_decl.params; if (p) p = p->next;
                for (AstCallArg* a = args; p && a; a = a->next, p = p->next)
                    ensure_type_match(ctx, sema_resolve_type_internal(ctx, module, symbols, p->type), &a->value);
            }
            return;
        }
        if (cand_count < 8) cands[cand_count++] = d;
    }
    if (cand_count == 0) { cands[0] = bound; cand_count = 1; }
    size_t arg_count = 0;
    for (AstCallArg* a = args; a; a = a->next) arg_count++;
    // the one candidate with this many arguments, if there is exactly one
    const AstDecl* same_count = NULL; size_t same_count_n = 0;
    for (size_t i = 0; i < cand_count; i++) {
        size_t pc = 0;
        for (const AstParam* p = cands[i]->as.func_decl.params; p; p = p->next)
            if (!str_eq_cstr(get_base_type_name(p->type), "type")) pc++;
        if (pc == arg_count + 1) { same_count = cands[i]; same_count_n++; }
    }
    if (cand_count == 1 || same_count_n == 1) {
        const AstFuncDecl* fd = same_count_n == 1 ? &same_count->as.func_decl : &cands[0]->as.func_decl;
        const AstParam* p = fd->params;
        while (p && str_eq_cstr(get_base_type_name(p->type), "type")) p = p->next;
        if (p) p = p->next;
        for (AstCallArg* a = args; a && p; a = a->next) {
            if (fd->generic_params && !a->name.len && sema_arg_is_type_name(symbols, a->value)) continue;
            while (p && str_eq_cstr(get_base_type_name(p->type), "type")) p = p->next;
            if (!p) break;
            if (a->name.len && !str_eq(a->name, p->name)) {
                char sig[512]; sema_render_signature(fd, sig, sizeof sig);
                bool named_later = false;
                for (const AstParam* q = p->next; q; q = q->next)
                    if (str_eq(q->name, a->name)) named_later = true;
                bool given_later = false;
                for (AstCallArg* b = a->next; b; b = b->next)
                    if (str_eq(b->name, p->name)) given_later = true;
                char buf[900];
                if (named_later && given_later)
                    snprintf(buf, sizeof buf,
                        "argument '%.*s' is given where parameter '%.*s' comes: the arguments of the call to %s are not in the parameters' order (arguments are positional and their names must match the parameters)",
                        (int)a->name.len, a->name.data, (int)p->name.len, p->name.data, sig);
                else if (named_later)
                    snprintf(buf, sizeof buf,
                        "argument '%.*s' is given where parameter '%.*s' comes: the call to %s is missing '%.*s' (arguments are positional and their names must match the parameters)",
                        (int)a->name.len, a->name.data, (int)p->name.len, p->name.data, sig,
                        (int)p->name.len, p->name.data);
                else
                    snprintf(buf, sizeof buf,
                        "argument '%.*s' does not match parameter '%.*s' of %s — arguments are positional and their names must match the parameters",
                        (int)a->name.len, a->name.data, (int)p->name.len, p->name.data, sig);
                diag_error(sema_diag_file(module), (int)a->value->line, (int)a->value->column, buf);
                if (module) module->had_error = true;
                return;
            }
            p = p->next;
        }
    }
    // the receiver is the first parameter: count it, as the signature shows it
    sema_report_arity_mismatch(module, name, arg_count + 1, cands, cand_count, expr->line, expr->column);
}

// Are `a` and `b` in the same module for the bare-name ambiguity rule? Every
// project file counts as one module (the folder rule covers project folders).
static bool sema_same_bare_module(const AstDecl* a, const AstDecl* b) {
    char pa[256], pb[256];
    sema_package_token(a->origin_file, pa, sizeof pa);
    sema_package_token(b->origin_file, pb, sizeof pb);
    if (pa[0] == '\0' || pb[0] == '\0') return pa[0] == '\0' && pb[0] == '\0';
    if (a->module_name && b->module_name) return strcmp(a->module_name, b->module_name) == 0;
    return strcmp(a->origin_file, b->origin_file) == 0;
}

// Do functions `a` and `b` take the same parameter types, so that no call
// can choose between them? A generic one is compared by its written
// signature; the others by their resolved types, the mode ignored (a call
// cannot pick by `view` / `mod`). A parameter type its own module already
// resolved is taken as resolved there, so two modules' own `World` types
// stay two types.
/* Are two types written the same? (A type parameter is its name.) */
static bool sema_same_written_type(const AstTypeRef* a, const AstTypeRef* b) {
    if (!a || !b) return a == b;
    if (a->is_value_arg != b->is_value_arg) return false;
    if (a->is_value_arg) {
        int64_t va = a->value_is_folded ? a->value_folded : -1;
        int64_t vb = b->value_is_folded ? b->value_folded : -1;
        return va == vb && va >= 0;
    }
    if (a->is_opt != b->is_opt || a->is_view != b->is_view || a->is_mod != b->is_mod) return false;
    if (!str_eq(get_base_type_name(a), get_base_type_name(b))) return false;
    const AstTypeRef* ga = a->generic_args;
    const AstTypeRef* gb = b->generic_args;
    for (; ga && gb; ga = ga->next, gb = gb->next)
        if (!sema_same_written_type(ga, gb)) return false;
    return !ga && !gb;
}

static bool sema_same_param_types(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                  const AstDecl* a, const AstDecl* b) {
    const AstFuncDecl* fa = &a->as.func_decl;
    const AstFuncDecl* fb = &b->as.func_decl;
    if (fa->generic_params || fb->generic_params) {
        if (!fa->generic_params || !fb->generic_params) return false;
        const AstParam* ga = fa->params;
        const AstParam* gb = fb->params;
        for (; ga && gb; ga = ga->next, gb = gb->next)
            if (!sema_same_written_type(ga->type, gb->type)) return false;
        return !ga && !gb;
    }
    const AstParam* pa = fa->params;
    const AstParam* pb = fb->params;
    for (; pa && pb; pa = pa->next, pb = pb->next) {
        TypeInfo* ta = pa->type && pa->type->resolved_type ? pa->type->resolved_type
                     : sema_resolve_type_internal(ctx, module, symbols, pa->type);
        TypeInfo* tb = pb->type && pb->type->resolved_type ? pb->type->resolved_type
                     : sema_resolve_type_internal(ctx, module, symbols, pb->type);
        if (!ta || !tb) return false;
        while (ta->kind == TYPE_REF) ta = ta->as.ref.base;
        while (tb->kind == TYPE_REF) tb = tb->as.ref.base;
        if (!type_is_same(ta, tb)) return false;
    }
    return !pa && !pb;
}

/* RAE_SEMA_INSTANCES=0 leaves a call whose type arguments only the backend
 * infers to it, as before step 4 */
static bool sema_infer_all_calls(void) {
    static int wanted = -1;
    if (wanted < 0) {
        const char* value = getenv("RAE_SEMA_INSTANCES");
        wanted = !value || strcmp(value, "0") != 0;
    }
    return wanted;
}

static TypeInfo* sema_value_type(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, const AstExpr* value,
                                 int depth);

static AstDecl* resolve_function_overload(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, Str name, AstCallArg* args, AstTypeRef* explicit_generic_args, size_t line, size_t column) {
    size_t arg_count = 0;
    for (AstCallArg* a = args; a; a = a->next) arg_count++;

    // Project folder-namespace ambiguity. Every project file is auto-open (one
    // visible tree), so a bare name that is defined in TWO different project
    // folders would otherwise resolve silently to whichever the symbol table
    // lists first. Reject it and tell the programmer to qualify the call with
    // the folder name (e.g. `enemies.tick()`). A name unique across the project
    // resolves normally, even from a subfolder. (docs/module-namespacing.md)
    {
        char spaces[8][256]; size_t space_count = 0;
        for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
            if (!curr->decl || curr->decl->kind != AST_DECL_FUNC) continue;
            if (curr->decl->as.func_decl.specialization_args) continue;
            if (!sema_decl_opened(s_current_decl_origin, curr->decl)) continue;
            size_t pc = 0;
            for (AstParam* p = curr->decl->as.func_decl.params; p; p = p->next) pc++;
            if (pc != arg_count) continue;
            if (!curr->decl->origin_file) continue;  // synthesized/prelude — not a project folder
            char pkg[256]; sema_package_token(curr->decl->origin_file, pkg, sizeof pkg);
            if (pkg[0] != '\0') continue;            // a lib decl — governed by import/open, not this rule
            char ns[256]; sema_project_namespace(curr->decl, ns, sizeof ns);
            bool seen = false;
            for (size_t i = 0; i < space_count; i++) if (strcmp(spaces[i], ns) == 0) { seen = true; break; }
            if (!seen && space_count < 8) { snprintf(spaces[space_count], 256, "%s", ns); space_count++; }
        }
        if (space_count >= 2) {
            char list[400]; size_t pos = 0;
            for (size_t i = 0; i < space_count; i++) {
                const char* label = spaces[i][0] ? spaces[i] : "the project root";
                int written = snprintf(list + pos, pos < sizeof list ? sizeof list - pos : 0,
                                       "%s%s", i ? ", " : "", label);
                if (written > 0) pos += (size_t)written;
            }
            const char* qual = NULL;
            for (size_t i = 0; i < space_count; i++) if (spaces[i][0]) { qual = spaces[i]; break; }
            char buf[600];
            if (qual)
                snprintf(buf, sizeof buf,
                    "'%.*s' is defined in multiple project folders (%s); qualify the call with the folder name — e.g. `%s.%.*s(...)`",
                    (int)name.len, name.data, list, qual, (int)name.len, name.data);
            else
                snprintf(buf, sizeof buf,
                    "'%.*s' is defined in multiple project folders (%s); qualify the call with the folder name",
                    (int)name.len, name.data, list);
            diag_error(sema_diag_file(module),
                       (int)line, (int)column, buf);
            if (module) module->had_error = true;
            return NULL;
        }
    }

    // Module ambiguity, the rule consts already follow (sema_resolve_bare_global):
    // a bare name resolves in this file's own module and the modules visible
    // bare here (opened, the project, the prelude). When two of them declare
    // the same function (the same name, labels and parameter types), the call
    // is ambiguous: report it instead of picking one silently. One declared
    // in this very file wins. Overloads stay legal: other labels, or other
    // parameter types (`drop(this: mod Event)` beside `drop(this: mod Queue)`).
    // The project counts as one module here (two project folders are the
    // check above), and `extern`s with one name are one C function.
    {
        const AstDecl* cands[32]; size_t cand_count = 0;
        bool own_file = false;
        for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
            const AstDecl* d = curr->decl;
            if (!d || d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
            if (d->as.func_decl.is_extern) continue;
            if (!d->origin_file || !sema_decl_opened(s_current_decl_origin, d)) continue;
            size_t pc = 0;
            for (AstParam* p = d->as.func_decl.params; p; p = p->next) pc++;
            if (pc != arg_count) continue;
            bool labels_match = true;
            AstParam* p = d->as.func_decl.params;
            for (AstCallArg* a = args; a && p; a = a->next, p = p->next)
                if (a->name.len && !str_eq(a->name, p->name)) { labels_match = false; break; }
            if (!labels_match) continue;
            if (s_current_decl_origin && strcmp(s_current_decl_origin, d->origin_file) == 0) own_file = true;
            bool seen = false;
            for (size_t i = 0; i < cand_count; i++) if (cands[i] == d) seen = true;
            if (!seen && cand_count < 32) cands[cand_count++] = d;
        }
        const AstDecl* clash[2] = { NULL, NULL };
        for (size_t i = 0; i < cand_count && !own_file && !clash[0]; i++) {
            for (size_t j = i + 1; j < cand_count; j++) {
                if (sema_same_bare_module(cands[i], cands[j])) continue;
                if (!sema_same_param_types(ctx, module, symbols, cands[i], cands[j])) continue;
                clash[0] = cands[i]; clash[1] = cands[j];
                break;
            }
        }
        if (clash[0]) {
            const char* names[2]; const char* qualifier = NULL;
            for (size_t i = 0; i < 2; i++) {
                char pkg[256]; sema_package_token(clash[i]->origin_file, pkg, sizeof pkg);
                names[i] = pkg[0] == '\0' ? "this project"
                    : (clash[i]->module_name ? clash[i]->module_name : clash[i]->origin_file);
                if (pkg[0] != '\0' && !qualifier) {
                    const char* slash = strrchr(names[i], '/');
                    qualifier = slash ? slash + 1 : names[i];
                }
            }
            char buf[600];
            snprintf(buf, sizeof buf,
                     "'%.*s' is ambiguous: it is declared in both '%s' and '%s', which are both open here; "
                     "open only one of them, or qualify the call (`%s.%.*s(...)`)",
                     (int)name.len, name.data, names[0], names[1], qualifier ? qualifier : "Module",
                     (int)name.len, name.data);
            diag_error(sema_diag_file(module), (int)line, (int)column, buf);
            if (module) module->had_error = true;
            return NULL;
        }
    }

    Symbol* best_sym = NULL;
    AstTypeRef* best_inferred = NULL;
    const AstDecl* ineligible = NULL;  // name matched but its package isn't open here
    const AstDecl* across_boundary = NULL;  // #64888955: name matched in a package this one does not depend on
    bool open_arity_match = false;     // #819: an OPEN same-name candidate matches arity — the real target, even if this resolver's generic inference is incomplete; suppresses the not-open diagnostic below
    // A single name+arity candidate whose ONLY problem is a numeric-type
    // mismatch (e.g. Float passed where Float64 is wanted) is still the callee
    // the programmer meant — remember it so we can bind to it and let the
    // caller's ensure_type_match report the precise conversion error, rather
    // than returning NULL and letting the C backend re-resolve by name with the
    // wrong numeric type (#410).
    AstDecl* numeric_mismatch_only = NULL;
    // #993: the SOLE open non-generic name+arity candidate, whatever kind of
    // argument mismatch it had (a different struct, a String for an Int).
    // Previously only the numeric case above was bound; every other mismatch
    // returned NULL here, no branch below diagnosed it (an open arity
    // candidate exists), and the C backend re-resolved by name and emitted the
    // call anyway — gcc merely WARNS on an incompatible struct pointer, so a
    // `mod Basket` parameter fed an Apple compiled, linked, ran and wrote
    // through the wrong layout. Binding it lets sema_check_call_arg_names and
    // ensure_type_match report the name and the type at the argument.
    AstDecl* mismatch_only = NULL;
    int nongeneric_arity_matches = 0;
    // #993: the open non-generic candidates that matched arity but not the
    // argument types, for the "no overload matches" diagnostic.
    const AstDecl* type_cands[8]; size_t type_cand_count = 0;
    // A generic call that fills a value-parameter slot with a positional TYPE
    // argument and so leaves value parameters unprovided (e.g. `createList(Float)`
    // — `Float` is the type arg, `cap` is missing). Remember it so we can report
    // a clean "missing argument" error instead of letting the backend emit a
    // bare, undeclared `rae_<name>()` that only fails in gcc (#415).
    bool generic_value_arity_issue = false;
    size_t generic_expected_values = 0, generic_got_values = 0;
    // #926: the OPEN non-generic candidates that did NOT match the argument
    // count, for the arity diagnostic; any open GENERIC candidate disables it
    // (a positional type argument makes the count legitimately differ, and
    // such a call is bound by name in the backend).
    const AstDecl* arity_cands[8]; size_t arity_cand_count = 0;
    bool open_generic_candidate = false;
    // The first non-generic candidate whose argument KINDS match. Integer
    // widths share one kind, so `trailingZeros(x: UInt64)` and `(x: Int32)`
    // both "match" a UInt64 argument; a candidate whose integer parameters are
    // the arguments' exact types is preferred, and this one is the fallback
    // (the previous rule: first kind match wins).
    AstDecl* first_kind_match = NULL;

    /* The argument names say which of several functions is meant (`add(list:, value:)`
     * is not the prelude's `add(this:, value:)`): when they are those of one that
     * takes this many, the others are no candidates */
    bool named_candidate = false;
    for (Symbol* curr = symbol_table_first(symbols, name); curr && !named_candidate; curr = curr->sameNext) {
        if (!curr->decl || curr->decl->kind != AST_DECL_FUNC || curr->decl->as.func_decl.specialization_args) continue;
        if (!sema_decl_opened(s_current_decl_origin, curr->decl)) continue;
        size_t params = 0, values = 0;
        for (AstParam* p = curr->decl->as.func_decl.params; p; p = p->next) params++;
        for (AstCallArg* a = args; a; a = a->next)
            if (!(curr->decl->as.func_decl.generic_params && !a->name.len && sema_arg_is_type_name(symbols, a->value))) values++;
        named_candidate = params == values && sema_call_names_fit(symbols, &curr->decl->as.func_decl, args);
    }

    for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
        if (!curr->decl || curr->decl->kind != AST_DECL_FUNC) continue;
        if (named_candidate && !sema_call_names_fit(symbols, &curr->decl->as.func_decl, args)) continue;
        if (!sema_package_reaches(s_current_decl_origin, curr->decl)) {
            if (!across_boundary) across_boundary = curr->decl;
            continue;
        }
        if (!sema_decl_opened(s_current_decl_origin, curr->decl)) { if (!ineligible) ineligible = curr->decl; continue; }

        AstFuncDecl* fd = &curr->decl->as.func_decl;
        size_t param_count = 0;
        for (AstParam* p = fd->params; p; p = p->next) param_count++;

        if (fd->generic_params) open_generic_candidate = true;
        // A generic callee given its type arguments positionally
        // (`createList(Int, cap: 4)`, what `List.create(Int, cap: 4)` desugars
        // to) has its value parameters after them: the call matches it when
        // the leading type arguments plus the value parameters are the
        // arguments. Such a call is bound by name in the backend, but it IS
        // this open candidate, so a same-name function of a module that is
        // not open here (a program's own `createList`) must not be reported
        // as the one meant.
        if (fd->generic_params && param_count != arg_count) {
            size_t type_params = 0;
            for (const AstIdentifierPart* gp = fd->generic_params; gp; gp = gp->next) type_params++;
            size_t leading_types = 0;
            for (AstCallArg* ta = args; ta && leading_types < type_params; ta = ta->next) {
                if (!ta->value || !sema_arg_is_type_name(symbols, ta->value)) break;
                leading_types++;
            }
            if (leading_types > 0 && param_count + leading_types == arg_count) open_arity_match = true;
        }
        if (param_count != arg_count) {
            if (!fd->generic_params && !fd->specialization_args) {
                bool dup = false;
                for (size_t i = 0; i < arity_cand_count; i++) if (arity_cands[i] == curr->decl) dup = true;
                if (!dup && arity_cand_count < 8) arity_cands[arity_cand_count++] = curr->decl;
            }
            continue;
        }
        open_arity_match = true;  // #819: an opened candidate matches by name+arity

        if (fd->generic_params) {
            // This generic function has value parameters; make sure the call
            // actually provides value arguments for them and didn't spend a
            // slot on a positional type argument (#415).
            size_t value_args = 0;
            for (AstCallArg* va = args; va; va = va->next)
                if (!sema_arg_is_type_name(symbols, va->value)) value_args++;
            if (param_count > 0 && value_args < param_count) {
                if (!generic_value_arity_issue) {
                    generic_value_arity_issue = true;
                    generic_expected_values = param_count;
                    generic_got_values = value_args;
                }
                continue;
            }
            AstTypeRef* inferred = explicit_generic_args;
            if (!inferred) {
                // Try to infer generic args from param/arg pairs
                AstParam* p = fd->params;
                AstCallArg* a = args;
                while (p && a && !inferred) {
                    if (a->value && a->value->resolved_type) {
                        TypeInfo* arg_t = a->value->resolved_type;
                        if (arg_t->kind == TYPE_REF) arg_t = arg_t->as.ref.base;
                        bool bare_param = false;
                        for (const AstIdentifierPart* gp = fd->generic_params; gp && p->type; gp = gp->next)
                            if (str_eq(get_base_type_name(p->type), gp->text)) { bare_param = true; break; }
                        if (bare_param && arg_t->kind == TYPE_STRUCT && arg_t->as.structure.decl
                            && arg_t->as.structure.generic_count > 0) {
                            // A generic INSTANTIATION (`List(String)`) bound to
                            // a bare-`T` parameter (`fallback: copy T`): its
                            // TypeInfo name is the mangled `List_String`, which
                            // bound verbatim fails to resolve (a Void
                            // specialization, #1007). Spell it as the template
                            // name plus its args. Container-shaped patterns
                            // (`this: view ComponentTable(T)`) keep the path
                            // below, which the backend re-infers per call.
                            inferred = infer_generic_args(ctx, fd, p->type, sema_type_ref_of(ctx, arg_t));
                        } else if (arg_t->kind == TYPE_STRUCT || arg_t->kind == TYPE_BUFFER) {
                            AstTypeRef rec_tr = { .parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart)) };
                            rec_tr.parts->text = (arg_t->kind == TYPE_BUFFER) ? str_from_cstr("Buffer") : arg_t->name;
                            
                            size_t g_count = (arg_t->kind == TYPE_BUFFER) ? 1 : arg_t->as.structure.generic_count;
                            TypeInfo** g_args = (arg_t->kind == TYPE_BUFFER) ? &arg_t->as.buffer.base : arg_t->as.structure.generic_args;

                            if (g_count > 0) {
                                AstTypeRef* head = NULL; AstTypeRef* tail = NULL;
                                for (size_t i = 0; i < g_count; i++) {
                                    // spelled in parts (`List(String)`), not by the
                                    // TypeInfo name `List_String`
                                    AstTypeRef* ga = sema_type_ref_of(ctx, g_args[i]);
                                    if (!head) head = ga; else tail->next = ga; tail = ga;
                                }
                                rec_tr.generic_args = head;
                            }
                            inferred = infer_generic_args(ctx, fd, p->type, &rec_tr);
                        }
                    }
                    p = p->next; a = a->next;
                }
            }

            if (inferred || !fd->generic_params) { // inferred or no generics
                /* the project's own, in the project's code */
                if (!best_sym || (sema_decl_is_own(curr->decl) && !sema_decl_is_own(best_sym->decl))) {
                    best_sym = curr;
                    best_inferred = inferred;
                }
            }
        } else {
            // Non-generic: check parameter types if possible
            bool mismatch = false;
            bool numeric_mismatch = false; // the mismatch is only a numeric-kind difference
            bool int_inexact = false;      // kinds match, but an integer width/sign differs
            AstParam* p = fd->params;
            AstCallArg* a = args;
            while (p && a) {
                TypeInfo* pt = sema_resolve_type_internal(ctx, module, symbols, p->type);
                TypeInfo* at = a->value->resolved_type;
                if (pt && at) {
                    // Unwrap references for comparison
                    TypeInfo* pt_base = pt; while (pt_base->kind == TYPE_REF) pt_base = pt_base->as.ref.base;
                    TypeInfo* at_base = at; while (at_base->kind == TYPE_REF) at_base = at_base->as.ref.base;

                    // Very basic type check: allow Any to match anything, and matching kinds
                    if (pt_base->kind != TYPE_ANY && at_base->kind != TYPE_ANY) {
                        if (pt_base->kind != at_base->kind) {
                            mismatch = true;
                            numeric_mismatch = sema_is_numeric_kind(pt_base->kind)
                                            && sema_is_numeric_kind(at_base->kind);
                            break;
                        }
                        if (pt_base->kind == TYPE_STRUCT && !str_eq(pt_base->name, at_base->name)) { mismatch = true; break; }
                        // Sized integers are interned, so the same width and
                        // signedness is the same TypeInfo.
                        if (pt_base->kind == TYPE_INT && pt_base != at_base) int_inexact = true;
                    }
                }
                p = p->next; a = a->next;
            }
            if (!mismatch && !int_inexact) return curr->decl;
            if (!mismatch) {
                if (!first_kind_match) first_kind_match = curr->decl;
                continue;
            }
            nongeneric_arity_matches++;
            if (numeric_mismatch && !numeric_mismatch_only) numeric_mismatch_only = curr->decl;
            if (!mismatch_only) mismatch_only = curr->decl;
            if (type_cand_count < 8) type_cands[type_cand_count++] = curr->decl;
        }
    }
    // No candidate matched every integer exactly: the first that matched by
    // kind, as before (ensure_type_match then checks the argument).
    if (first_kind_match) return first_kind_match;

    // Only a numeric type stands between the call and its sole candidate: bind
    // to it so the argument-conversion check (ensure_type_match) fires with the
    // precise "cannot implicitly convert" diagnostic. Guarded to a SINGLE
    // arity candidate so genuine overload sets still fail to resolve. (#410)
    if (!best_sym && nongeneric_arity_matches == 1 && numeric_mismatch_only)
        return numeric_mismatch_only;
    // #993: same for any other single-candidate mismatch — bind it and let the
    // argument checks name the parameter and the types. NOT when an open
    // GENERIC same-name candidate exists: a generic call the resolver could not
    // infer (`contains(this: xs, value: 3)` on a List(Int), whose only
    // non-generic namesake is String.contains) is bound by name in the backend,
    // and binding it to the wrong non-generic twin here would mis-diagnose it.
    if (!best_sym && nongeneric_arity_matches == 1 && mismatch_only && !open_generic_candidate)
        return mismatch_only;
    // #993: several open overloads take this many arguments and NONE accepts
    // these argument types. Say so with the signatures tried, at the call —
    // the backend must not pick one by name and let gcc decide.
    if (!best_sym && nongeneric_arity_matches > 1 && !open_generic_candidate) {
        char buf[1400]; size_t pos = 0;
        int w = snprintf(buf, sizeof buf,
                         "no overload of '%.*s' accepts these argument types; the candidates taking %zu argument%s are: ",
                         (int)name.len, name.data, arg_count, arg_count == 1 ? "" : "s");
        if (w > 0) pos = (size_t)w;
        for (size_t i = 0; i < type_cand_count && pos < sizeof buf; i++) {
            char sig[512]; sema_render_signature(&type_cands[i]->as.func_decl, sig, sizeof sig);
            w = snprintf(buf + pos, sizeof buf - pos, "%s%s", i ? "; " : "", sig);
            if (w > 0) pos += (size_t)w;
        }
        diag_error(sema_diag_file(module), (int)line, (int)column, buf);
        if (module) module->had_error = true;
        return NULL;
    }

    if (best_sym) {
        if (best_inferred) {
            TypeInfo* type_args[16]; size_t ac = 0;
            for (AstTypeRef* tr = best_inferred; tr && ac < 16; tr = tr->next) type_args[ac++] = sema_resolve_type_internal(ctx, module, symbols, tr);
            AstDecl* spec = type_registry_find_specialization(ctx->type_registry, best_sym->decl, type_args, ac);
            if (!spec) spec = specialize_decl(ctx, module, symbols, best_sym->decl, type_args, ac, line, column);
            return spec;
        }
        return best_sym->decl;
    }

    // The name only matched a function in a package that isn't open here. Diagnose
    // so it fails (rather than the C backend silently re-resolving by name).
    // #819: but ONLY when there is no OPEN same-name/arity candidate. A bare
    // `drop(list)` has an open core/List.drop AND (once a collections map is
    // loaded elsewhere in the unit) a not-open collections drop; the open one
    // is the real target and is resolved by the downstream fallback, so the
    // not-open collections candidate must not hijack the call with an error.
    if (across_boundary && !open_arity_match && arity_cand_count == 0 && !ineligible) {
        // #64888955: the only function by that name is in a package this one
        // does not depend on (the project above a dependency, a sibling it does
        // not declare)
        char why[320];
        sema_package_boundary_words(s_current_decl_origin, across_boundary, why, sizeof why);
        char buf[480];
        snprintf(buf, sizeof(buf), "unknown function '%.*s' here: %s", (int)name.len, name.data, why);
        diag_error(sema_diag_file(module), (int)line, (int)column, buf);
        if (module) module->had_error = true;
    } else if (arity_cand_count > 0 && !open_arity_match && !open_generic_candidate) {
        // #926: the name is open here but no signature takes this many
        // arguments — a missing or extra argument, reported at the call rather
        // than as an undeclared C symbol.
        sema_report_arity_mismatch(module, name, arg_count, arity_cands, arity_cand_count, line, column);
    } else if (ineligible && ineligible->module_name && !open_arity_match) {
        char buf[320];
        snprintf(buf, sizeof(buf),
            "'%.*s' is in module '%s', which is not open here; use `open %s` for a bare call, or %s.%.*s(...)",
            (int)name.len, name.data, ineligible->module_name,
            ineligible->module_name, ineligible->module_name, (int)name.len, name.data);
        const char* err_file = sema_diag_file(module);
        diag_error(err_file, (int)line, (int)column, buf);
        if (module) module->had_error = true;
    } else if (generic_value_arity_issue) {
        // The only same-name candidate is a generic function whose value
        // parameters weren't all supplied — a positional type argument filled a
        // value slot (#415: `createList(Float)` gives the type but omits `cap`).
        char buf[256];
        snprintf(buf, sizeof(buf),
            "call to '%.*s' is missing value arguments: it needs %zu after its type argument%s, but %zu %s given",
            (int)name.len, name.data, generic_expected_values,
            generic_expected_values == 1 ? "" : "s",
            generic_got_values, generic_got_values == 1 ? "was" : "were");
        const char* err_file = sema_diag_file(module);
        diag_error(err_file, (int)line, (int)column, buf);
        if (module) module->had_error = true;
    } else if (symbol_table_lookup(symbols, name) == NULL
               && !(name.len >= 2 && name.data[0] == '_' && name.data[1] == '_')) {
        // #821: the bare name matches NOTHING loaded — not an open function, not
        // a not-open one, not a type, not a local. Previously this returned NULL
        // silently and the C backend emitted `rae_<name>(...)` by name, so the
        // only error was a cryptic "use of undeclared identifier" from the C
        // compiler. A `__`-prefixed name is a backend intrinsic (`__buf_alloc`,
        // `__raeVmDropCount`) with no decl, so it is exempt. When the module IS
        // loaded but simply not open, the `ineligible` branch above fires with
        // the precise `open M` hint instead; reaching here means the owning
        // module was never imported/opened at all.
        char buf[256];
        snprintf(buf, sizeof(buf),
            "unknown function '%.*s': no function by that name is loaded here — "
            "did you forget to `import`/`open` its module?",
            (int)name.len, name.data);
        const char* err_file = sema_diag_file(module);
        diag_error(err_file, (int)line, (int)column, buf);
        if (module) module->had_error = true;
    }
    return NULL;
}

// Resolve a namespace-qualified call `qualifier.name(args)` to a function decl
// in module `qualifier`. Searches module->decls directly (not the symbol table),
// so it keeps working once non-core stdlib stops being flat-registered. Matches
// by module_name + name + arity, preferring an exact (non-Any) type match and
// falling back to the first arity match. Non-generic only — namespaced stdlib
// functions are non-generic; generic stays in flat-visible `core`.
// (docs/module-namespacing.md)
static AstDecl* resolve_qualified_function(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                           Str qualifier, Str name, AstCallArg* args, size_t line, size_t column) {
    size_t arg_count = 0;
    for (AstCallArg* a = args; a; a = a->next) arg_count++;
    AstDecl* arity_match = NULL;
    const AstDecl* arity_cands[8]; size_t arity_cand_count = 0;  // #926
    bool generic_candidate = false;
    const AstDecl* across_boundary = NULL;  // #64888955: the name in a package not reachable from here
    for (AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_FUNC) continue;
        /* (the name first: it rules out nearly every declaration, before the qualifier's
         * namespace is worked out for it) */
        if (!str_eq(d->as.func_decl.name, name)) continue;
        // Match either the full module path (`ui/ecs` — the lib/qualified form)
        // or a project folder namespace (`enemies` for `enemies/tick`). The
        // latter lets project code qualify a colliding name by its folder
        // without any `import`/`open`. (docs/module-namespacing.md)
        bool qual_match = d->module_name && str_eq_cstr(qualifier, d->module_name);
        if (!qual_match) {
            char ns[256]; sema_project_namespace(d, ns, sizeof ns);
            qual_match = ns[0] != '\0' && str_eq_cstr(qualifier, ns);
        }
        /* A package module by its file component: `Poller.createPoller()`
         * for `net/Poller`, `Sha1.sha1Text()` for `crypto/Sha1`. Only for a
         * module visible here (the check below), so it is the module the
         * file imported or opened. Matching it in sema, rather than leaving
         * it to the backend, is what keeps a same-named TYPE (`type Poller`)
         * from claiming the qualifier as a receiver. */
        if (!qual_match && d->module_name) {
            const char* slash = strrchr(d->module_name, '/');
            qual_match = slash && str_eq_cstr(qualifier, slash + 1);
        }
        if (!qual_match) continue;
        if (d->as.func_decl.specialization_args) continue;
        if (!sema_package_reaches(s_current_decl_origin, d)) {
            if (!across_boundary) across_boundary = d;
            continue;
        }
        if (!sema_decl_visible(s_current_decl_origin, d)) continue;  // module must be imported/opened/same-pkg here
        AstFuncDecl* fd = &d->as.func_decl;
        size_t param_count = 0;
        for (AstParam* p = fd->params; p; p = p->next) param_count++;
        if (fd->generic_params) generic_candidate = true;
        /* A generic function given its type arguments first (`Shapes.countPlus(Int, items: x)`):
         * the type arguments and then its value parameters are the arguments, as for the bare
         * call. The call is linked to it, and its instance is made from them (sema_decide_instance). */
        if (fd->generic_params && param_count < arg_count) {
            size_t type_params = 0;
            for (const AstIdentifierPart* gp = fd->generic_params; gp; gp = gp->next) type_params++;
            size_t leading_types = 0;
            for (AstCallArg* ta = args; ta && leading_types < type_params; ta = ta->next) {
                if (ta->name.len || !ta->value || !sema_arg_is_type_name(symbols, ta->value)) break;
                leading_types++;
            }
            if (leading_types > 0 && param_count + leading_types == arg_count) return d;
        }
        if (param_count != arg_count) {
            if (!fd->generic_params && arity_cand_count < 8) arity_cands[arity_cand_count++] = d;
            continue;
        }
        if (!arity_match) arity_match = d;
        bool mismatch = false;
        AstParam* p = fd->params;
        AstCallArg* a = args;
        while (p && a) {
            TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, d, p->type);
            TypeInfo* at = a->value ? a->value->resolved_type : NULL;
            if (pt && at) {
                TypeInfo* pb = pt; while (pb->kind == TYPE_REF) pb = pb->as.ref.base;
                TypeInfo* ab = at; while (ab->kind == TYPE_REF) ab = ab->as.ref.base;
                if (pb->kind != TYPE_ANY && ab->kind != TYPE_ANY) {
                    if (pb->kind != ab->kind) { mismatch = true; break; }
                    if (pb->kind == TYPE_STRUCT && !str_eq(pb->name, ab->name)) { mismatch = true; break; }
                }
            }
            p = p->next; a = a->next;
        }
        if (!mismatch) return d;
    }
    if (!arity_match && arity_cand_count > 0 && !generic_candidate)
        sema_report_arity_mismatch(module, name, arg_count, arity_cands, arity_cand_count, line, column);
    if (!arity_match && across_boundary && arity_cand_count == 0) {
        char why[320];
        sema_package_boundary_words(s_current_decl_origin, across_boundary, why, sizeof why);
        char buf[480];
        snprintf(buf, sizeof(buf), "unknown function '%.*s.%.*s' here: %s", (int)qualifier.len, qualifier.data,
                 (int)name.len, name.data, why);
        diag_error(sema_diag_file(module), (int)line, (int)column, buf);
        if (module) module->had_error = true;
    }
    return arity_match;
}

static void sema_analyze_decl_inner(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl);
static void sema_check_default_types(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl);

/* Only a function is called (#52838683): `x(1.0)` with a `let x: Float`, or
 * `(a + b)(c)`, is refused here, naming the value's type, instead of reaching
 * the C lowering (or, for an expression callee, compiling to garbage). A
 * value of a function type stays callable. A name is a value binding when it
 * is a local or parameter (no declaration, inside a scope), it is spelled as a
 * value (camelCase; a type parameter is PascalCase), and no function of that
 * name is visible. */
static bool sema_type_is_callable(const TypeInfo* type) {
    while (type && type->kind == TYPE_REF) type = type->as.ref.base;
    return !type || type->kind == TYPE_FUNC || type->kind == TYPE_ANY || type->kind == TYPE_UNKNOWN
        || type->kind == TYPE_GENERIC_PARAM;
}

static bool sema_report_value_called(AstModule* module, const AstExpr* call, Symbol* callee_symbol) {
    const AstExpr* callee = call->as.call.callee;
    if (!callee) return false;
    const TypeInfo* type = NULL;
    char what[160];
    if (callee->kind == AST_EXPR_IDENT) {
        Str name = callee->as.ident;
        if (!callee_symbol || callee_symbol->decl || callee_symbol->scope_depth <= 0) return false;
        if (name.len == 0 || !(name.data[0] >= 'a' && name.data[0] <= 'z')) return false;
        for (Symbol* sym = callee_symbol; sym; sym = sym->sameNext)
            if (sym->decl && sym->decl->kind == AST_DECL_FUNC) return false;
        type = callee_symbol->type;
        snprintf(what, sizeof what, "'%.*s'", (int)name.len, name.data);
    } else {
        type = callee->resolved_type;
        snprintf(what, sizeof what, "this expression");
    }
    if (sema_type_is_callable(type)) return false;
    while (type->kind == TYPE_REF) type = type->as.ref.base;
    char buf[480];
    snprintf(buf, sizeof buf,
             "%s is a %.*s, not a function: only a function can be called (a `(` that starts a line "
             "begins a new item or statement; it never calls the line above)",
             what, (int)type->name.len, type->name.data);
    diag_error(sema_diag_file(module), (int)call->line, (int)call->column, buf);
    if (module) module->had_error = true;
    return true;
}


// ===== #877: unsafe-obligation scan of GENERIC TEMPLATE bodies ===============
//
// Generic templates are never analyzed as such — their specializations are,
// when sema resolves the call — and a call with a positional `T: type`
// argument is bound by NAME in the backend with no sema specialization at all.
// A raw operation written inside such a template would therefore escape the
// boundary. This is a purely syntactic, by-name scan of the template body
// (the same rule as the #897 fallback: a call is unsafe when EVERY visible
// function of that name is unsafe or extern), with `unsafe { }` depth tracked
// through the statement tree. Type-dependent raw-Ptr checks cannot run on a
// template and are enforced in specializations.
static bool sema_scan_name_is_unsafe(AstModule* module, Str cname, bool qualified) {
    AstModule* scan[64]; size_t sn = 0; scan[sn++] = module;
    for (const AstImport* imp = module->imports; imp && sn < 64; imp = imp->next)
        if (imp->module) scan[sn++] = imp->module;
    int matches = 0, unsafe_matches = 0;
    for (size_t si = 0; si < sn; si++)
        for (AstDecl* d = scan[si]->decls; d; d = d->next) {
            if (d->kind != AST_DECL_FUNC) continue;
            const AstFuncDecl* fd = &d->as.func_decl;
            if (fd->specialization_args) continue;
            if (!str_eq(fd->name, cname)) continue;
            if (!qualified && !sema_decl_opened(s_current_decl_origin, d)) continue;
            matches++;
            if (fd->is_unsafe || fd->is_extern) unsafe_matches++;
        }
    return matches > 0 && matches == unsafe_matches;
}
static void sema_scan_unsafe_block(AstModule* m, const AstBlock* b, int depth);
static void sema_scan_unsafe_expr(AstModule* m, const AstExpr* e, int depth) {
    if (!e) return;
    switch (e->kind) {
        case AST_EXPR_CALL:
            if (depth == 0 && e->as.call.callee && e->as.call.callee->kind == AST_EXPR_IDENT
                && sema_scan_name_is_unsafe(m, e->as.call.callee->as.ident, false))
                sema_unsafe_error(m, e->line, e->column,
                    "calling an unsafe function or extern requires an enclosing 'unsafe { ... }' block");
            sema_scan_unsafe_expr(m, e->as.call.callee, depth);
            for (const AstCallArg* a = e->as.call.args; a; a = a->next) sema_scan_unsafe_expr(m, a->value, depth);
            break;
        case AST_EXPR_METHOD_CALL:
            if (depth == 0 && sema_scan_name_is_unsafe(m, e->as.method_call.method_name, true))
                sema_unsafe_error(m, e->line, e->column,
                    "calling an unsafe function or extern requires an enclosing 'unsafe { ... }' block");
            sema_scan_unsafe_expr(m, e->as.method_call.object, depth);
            for (const AstCallArg* a = e->as.method_call.args; a; a = a->next) sema_scan_unsafe_expr(m, a->value, depth);
            break;
        case AST_EXPR_BINARY:
            sema_scan_unsafe_expr(m, e->as.binary.lhs, depth); sema_scan_unsafe_expr(m, e->as.binary.rhs, depth); break;
        case AST_EXPR_UNARY: case AST_EXPR_BOX: case AST_EXPR_UNBOX: case AST_EXPR_OWN:
            sema_scan_unsafe_expr(m, e->as.unary.operand, depth); break;
        case AST_EXPR_CAST: sema_scan_unsafe_expr(m, e->as.cast.operand, depth); break;
        case AST_EXPR_MEMBER: sema_scan_unsafe_expr(m, e->as.member.object, depth); break;
        case AST_EXPR_OBJECT:
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) sema_scan_unsafe_expr(m, f->value, depth);
            break;
        case AST_EXPR_LIST:
            for (const AstExprList* l = e->as.list; l; l = l->next) sema_scan_unsafe_expr(m, l->value, depth);
            break;
        case AST_EXPR_INDEX:
            sema_scan_unsafe_expr(m, e->as.index.target, depth); sema_scan_unsafe_expr(m, e->as.index.index, depth); break;
        case AST_EXPR_COLLECTION_LITERAL:
            for (const AstCollectionElement* el = e->as.collection.elements; el; el = el->next) sema_scan_unsafe_expr(m, el->value, depth);
            break;
        case AST_EXPR_INTERP:
            for (const AstInterpPart* pp = e->as.interp.parts; pp; pp = pp->next) sema_scan_unsafe_expr(m, pp->value, depth);
            break;
        case AST_EXPR_MATCH:
            sema_scan_unsafe_expr(m, e->as.match_expr.subject, depth);
            for (const AstMatchArm* a = e->as.match_expr.arms; a; a = a->next) {
                sema_scan_unsafe_expr(m, a->pattern, depth); sema_scan_unsafe_expr(m, a->value, depth);
            }
            break;
        default: break;
    }
}
static void sema_scan_unsafe_stmt(AstModule* m, const AstStmt* s, int depth) {
    if (!s) return;
    switch (s->kind) {
        case AST_STMT_LET: sema_scan_unsafe_expr(m, s->as.let_stmt.value, depth); break;
        case AST_STMT_DESTRUCT: sema_scan_unsafe_expr(m, s->as.destruct_stmt.call, depth); break;
        case AST_STMT_EXPR: sema_scan_unsafe_expr(m, s->as.expr_stmt, depth); break;
        case AST_STMT_RET:
            for (const AstReturnArg* r = s->as.ret_stmt.values; r; r = r->next) sema_scan_unsafe_expr(m, r->value, depth);
            break;
        case AST_STMT_IF:
            sema_scan_unsafe_stmt(m, s->as.if_stmt.binding, depth);
            sema_scan_unsafe_expr(m, s->as.if_stmt.condition, depth);
            sema_scan_unsafe_block(m, s->as.if_stmt.then_block, depth);
            sema_scan_unsafe_block(m, s->as.if_stmt.else_block, depth);
            break;
        case AST_STMT_LOOP:
            sema_scan_unsafe_stmt(m, s->as.loop_stmt.init, depth);
            sema_scan_unsafe_expr(m, s->as.loop_stmt.condition, depth);
            sema_scan_unsafe_expr(m, s->as.loop_stmt.increment, depth);
            sema_scan_unsafe_block(m, s->as.loop_stmt.body, depth);
            break;
        case AST_STMT_MATCH:
            sema_scan_unsafe_expr(m, s->as.match_stmt.subject, depth);
            for (const AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next) {
                sema_scan_unsafe_expr(m, c->pattern, depth);
                for (const AstCasePattern* op = c->or_patterns; op; op = op->next) sema_scan_unsafe_expr(m, op->expr, depth);
                sema_scan_unsafe_block(m, c->block, depth);
            }
            break;
        case AST_STMT_ASSIGN:
            sema_scan_unsafe_expr(m, s->as.assign_stmt.target, depth); sema_scan_unsafe_expr(m, s->as.assign_stmt.value, depth); break;
        case AST_STMT_DEFER: sema_scan_unsafe_block(m, s->as.defer_stmt.block, depth); break;
        case AST_STMT_UNSAFE: sema_scan_unsafe_block(m, s->as.unsafe_stmt.block, depth + 1); break;
        default: break;
    }
}
static void sema_scan_unsafe_block(AstModule* m, const AstBlock* b, int depth) {
    if (!b) return;
    for (const AstStmt* s = b->first; s; s = s->next) sema_scan_unsafe_stmt(m, s, depth);
}
/* #12142833: the package boundary for the names a generic's TEMPLATE writes.
 * A template body is not analyzed by sema (the C backend lowers each
 * instantiation), so `let title: TodoTitle` in a dependency's generic was
 * never checked against the dependency's package. Every type the template
 * names, as a type or as a value (`TodoTitle.default()`), except its own type
 * parameters, must be one its package reaches. The type arguments a caller
 * passes are not names the template writes, so they pass (case 1303). */
typedef struct {
    AstModule* module;
    SymbolTable* symbols;
    const char* origin;
    const AstIdentifierPart* generic_params;
} TemplateNames;

static bool template_names_is_param(const TemplateNames* tn, Str name) {
    for (const AstIdentifierPart* gp = tn->generic_params; gp; gp = gp->next)
        if (str_eq(gp->text, name)) return true;
    return false;
}

static void template_names_check_name(const TemplateNames* tn, Str name, size_t line, size_t column) {
    if (name.len == 0 || template_names_is_param(tn, name)) return;
    Symbol* sym = symbol_table_lookup(tn->symbols, name);
    if (!sym || !sym->decl || (sym->decl->kind != AST_DECL_TYPE && sym->decl->kind != AST_DECL_ENUM)) return;
    if (sema_package_reaches(tn->origin, sym->decl)) return;
    char why[320];
    sema_package_boundary_words(tn->origin, sym->decl, why, sizeof why);
    char message[480];
    snprintf(message, sizeof message, "unknown type '%.*s' here: %s", (int)name.len, name.data, why);
    diag_error(tn->origin, (int)line, (int)column, message);
    tn->module->had_error = true;
}

static void template_names_type(const TemplateNames* tn, const AstTypeRef* type) {
    for (const AstTypeRef* t = type; t; t = t->next) {
        if (t->resolve_origin) continue;  /* not written here (a struct's field type) */
        if (t->parts && t->qualifier.len == 0) template_names_check_name(tn, t->parts->text, t->line, t->column);
        template_names_type(tn, t->generic_args);
        if (t == type) break;
    }
}

static void template_names_block(const TemplateNames* tn, const AstBlock* b);

static void template_names_expr(const TemplateNames* tn, const AstExpr* e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EXPR_IDENT: template_names_check_name(tn, e->as.ident, e->line, e->column); break;
        case AST_EXPR_CALL:
            template_names_expr(tn, e->as.call.callee);
            for (const AstTypeRef* g = e->as.call.generic_args; g; g = g->next) template_names_type(tn, g);
            for (const AstCallArg* a = e->as.call.args; a; a = a->next) template_names_expr(tn, a->value);
            break;
        case AST_EXPR_METHOD_CALL:
            template_names_expr(tn, e->as.method_call.object);
            for (const AstCallArg* a = e->as.method_call.args; a; a = a->next) template_names_expr(tn, a->value);
            break;
        case AST_EXPR_BINARY: template_names_expr(tn, e->as.binary.lhs); template_names_expr(tn, e->as.binary.rhs); break;
        case AST_EXPR_UNARY: case AST_EXPR_BOX: case AST_EXPR_UNBOX: case AST_EXPR_OWN:
            template_names_expr(tn, e->as.unary.operand); break;
        case AST_EXPR_CAST: template_names_expr(tn, e->as.cast.operand); template_names_type(tn, e->as.cast.target); break;
        case AST_EXPR_MEMBER: template_names_expr(tn, e->as.member.object); break;
        case AST_EXPR_OBJECT:
            template_names_type(tn, e->as.object_literal.type);
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) template_names_expr(tn, f->value);
            break;
        case AST_EXPR_LIST:
            for (const AstExprList* l = e->as.list; l; l = l->next) template_names_expr(tn, l->value);
            break;
        case AST_EXPR_INDEX: template_names_expr(tn, e->as.index.target); template_names_expr(tn, e->as.index.index); break;
        case AST_EXPR_COLLECTION_LITERAL:
            template_names_type(tn, e->as.collection.type);
            for (const AstCollectionElement* el = e->as.collection.elements; el; el = el->next) template_names_expr(tn, el->value);
            break;
        case AST_EXPR_INTERP:
            for (const AstInterpPart* pp = e->as.interp.parts; pp; pp = pp->next) template_names_expr(tn, pp->value);
            break;
        case AST_EXPR_MATCH:
            template_names_expr(tn, e->as.match_expr.subject);
            for (const AstMatchArm* a = e->as.match_expr.arms; a; a = a->next) {
                template_names_expr(tn, a->pattern); template_names_expr(tn, a->value);
            }
            break;
        default: break;
    }
}

static void template_names_stmt(const TemplateNames* tn, const AstStmt* st) {
    if (!st) return;
    switch (st->kind) {
        case AST_STMT_LET: template_names_type(tn, st->as.let_stmt.type); template_names_expr(tn, st->as.let_stmt.value); break;
        case AST_STMT_DESTRUCT: template_names_expr(tn, st->as.destruct_stmt.call); break;
        case AST_STMT_EXPR: template_names_expr(tn, st->as.expr_stmt); break;
        case AST_STMT_RET:
            for (const AstReturnArg* r = st->as.ret_stmt.values; r; r = r->next) template_names_expr(tn, r->value);
            break;
        case AST_STMT_IF:
            template_names_stmt(tn, st->as.if_stmt.binding);
            template_names_expr(tn, st->as.if_stmt.condition);
            template_names_block(tn, st->as.if_stmt.then_block);
            template_names_block(tn, st->as.if_stmt.else_block);
            break;
        case AST_STMT_LOOP:
            template_names_stmt(tn, st->as.loop_stmt.init);
            template_names_expr(tn, st->as.loop_stmt.condition);
            template_names_expr(tn, st->as.loop_stmt.increment);
            template_names_block(tn, st->as.loop_stmt.body);
            break;
        case AST_STMT_MATCH:
            template_names_expr(tn, st->as.match_stmt.subject);
            for (const AstMatchCase* c = st->as.match_stmt.cases; c; c = c->next) {
                template_names_expr(tn, c->pattern);
                for (const AstCasePattern* op = c->or_patterns; op; op = op->next) template_names_expr(tn, op->expr);
                template_names_block(tn, c->block);
            }
            break;
        case AST_STMT_ASSIGN: template_names_expr(tn, st->as.assign_stmt.target); template_names_expr(tn, st->as.assign_stmt.value); break;
        case AST_STMT_DEFER: template_names_block(tn, st->as.defer_stmt.block); break;
        case AST_STMT_UNSAFE: template_names_block(tn, st->as.unsafe_stmt.block); break;
        default: break;
    }
}

static void template_names_block(const TemplateNames* tn, const AstBlock* b) {
    for (const AstStmt* st = b ? b->first : NULL; st; st = st->next) template_names_stmt(tn, st);
}

static void sema_check_template_names(AstModule* module, SymbolTable* symbols, const AstDecl* decl) {
    if (rae_deps_count() == 0 || !decl || decl->kind != AST_DECL_FUNC || !decl->origin_file) return;
    TemplateNames tn = { module, symbols, decl->origin_file, decl->as.func_decl.generic_params };
    for (const AstParam* p = decl->as.func_decl.params; p; p = p->next) template_names_type(&tn, p->type);
    for (const AstReturnItem* r = decl->as.func_decl.returns; r; r = r->next) template_names_type(&tn, r->type);
    template_names_block(&tn, decl->as.func_decl.body);
}

static void sema_scan_unsafe_template(AstModule* module, AstDecl* decl) {
    if (!decl || decl->kind != AST_DECL_FUNC || !decl->as.func_decl.body) return;
    const char* saved_origin = s_current_decl_origin;
    int saved_depth = s_unsafe_depth;
    if (decl->origin_file) s_current_decl_origin = decl->origin_file;
    s_unsafe_depth = 0;
    sema_scan_unsafe_block(module, decl->as.func_decl.body, 0);
    s_current_decl_origin = saved_origin;
    s_unsafe_depth = saved_depth;
}

/* Does `func_decl` return a reference (`view T` / `mod T`, not an optional
 * one)? */
static bool sema_func_returns_reference(const AstFuncDecl* fd) {
    return fd->returns && fd->returns->type
        && (fd->returns->type->is_view || fd->returns->type->is_mod)
        && !fd->returns->type->is_opt;
}

/* Does the call `call` return a reference? A resolved call answers from its
 * declaration. A generic call (`componentView(this: table, ...)`, T inferred)
 * is still unresolved here — the backend specializes it — so it answers from
 * the program's functions of that name and arity: a reference when every one
 * of them returns one. */
/* The module's functions that are not instances, by name: sema_call_returns_reference
 * asked every declaration for each `let` (a profile of 121). Instances are only ever
 * prepended to module->decls, so the index catches up from the new head to the one it
 * saw. */
typedef struct SemaNamedFunctions {
    Str name;
    const AstDecl** decls;
    size_t count, cap;
    struct SemaNamedFunctions* next;
} SemaNamedFunctions;
#define SEMA_NAMED_BUCKETS 4096
static const AstModule* s_named_module = NULL;
static const AstDecl* s_named_head = NULL;
static SemaNamedFunctions* s_named_functions[SEMA_NAMED_BUCKETS];

static size_t sema_named_bucket(Str name) {
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < name.len; i++) hash = (hash ^ (unsigned char)name.data[i]) * 1099511628211ull;
    return (size_t)(hash % SEMA_NAMED_BUCKETS);
}

static void sema_named_add(const AstDecl* decl) {
    Str key = decl->as.func_decl.name;
    size_t b = sema_named_bucket(key);
    SemaNamedFunctions* entry = s_named_functions[b];
    while (entry && !str_eq(entry->name, key)) entry = entry->next;
    if (!entry) {
        entry = calloc(1, sizeof *entry);
        if (!entry) return;
        entry->name = key;
        entry->next = s_named_functions[b];
        s_named_functions[b] = entry;
    }
    if (entry->count == entry->cap) {
        entry->cap = entry->cap ? entry->cap * 2 : 4;
        entry->decls = realloc(entry->decls, entry->cap * sizeof *entry->decls);
    }
    entry->decls[entry->count++] = decl;
}

static const SemaNamedFunctions* sema_named_functions(const AstModule* module, Str name) {
    if (s_named_module != module) {
        for (size_t b = 0; b < SEMA_NAMED_BUCKETS; b++) {
            for (SemaNamedFunctions* entry = s_named_functions[b]; entry;) {
                SemaNamedFunctions* next = entry->next;
                free(entry->decls);
                free(entry);
                entry = next;
            }
            s_named_functions[b] = NULL;
        }
        s_named_module = module;
        s_named_head = NULL;
    }
    if (module->decls != s_named_head) {
        /* the decls prepended since (or all of them, the first time) */
        for (const AstDecl* d = module->decls; d && d != s_named_head; d = d->next)
            if (d->kind == AST_DECL_FUNC && !d->as.func_decl.specialization_args) sema_named_add(d);
        s_named_head = module->decls;
    }
    for (const SemaNamedFunctions* entry = s_named_functions[sema_named_bucket(name)]; entry; entry = entry->next)
        if (str_eq(entry->name, name)) return entry;
    return NULL;
}

static bool sema_call_returns_reference(const AstModule* module, const AstExpr* call) {
    if (call->decl_link) {
        return call->decl_link->kind == AST_DECL_FUNC
            && sema_func_returns_reference(&call->decl_link->as.func_decl);
    }
    /* A method-style call `list.viewAtDefault(index: 1)` names a function whose first parameter
     * is the receiver; `Core.copyOf(value: x)` (a module before the dot) passes no receiver. */
    Str name = {0};
    size_t argCount = 0;
    if (call->kind == AST_EXPR_METHOD_CALL) {
        if (!module) return false;
        name = call->as.method_call.method_name;
        for (const AstCallArg* a = call->as.method_call.args; a; a = a->next) argCount++;
        const AstExpr* object = call->as.method_call.object;
        bool module_qualified = object && object->kind == AST_EXPR_IDENT && object->as.ident.len > 0
                                && object->as.ident.data[0] >= 'A' && object->as.ident.data[0] <= 'Z';
        if (!module_qualified) argCount++;
    } else {
        const AstExpr* callee = call->as.call.callee;
        if (!callee || callee->kind != AST_EXPR_IDENT || !module) return false;
        name = callee->as.ident;
        for (const AstCallArg* a = call->as.call.args; a; a = a->next) argCount++;
    }
    size_t candidates = 0;
    const SemaNamedFunctions* named = sema_named_functions(module, name);
    for (size_t k = 0; named && k < named->count; k++) {
        const AstDecl* d = named->decls[k];
        size_t paramCount = 0;
        bool hasTypeParam = false;
        for (const AstParam* p = d->as.func_decl.params; p; p = p->next) paramCount++;
        // A generic function's type parameters (`T: type`) are not passed when
        // they are inferred from the arguments.
        for (const AstIdentifierPart* gp = d->as.func_decl.generic_params; gp; gp = gp->next) hasTypeParam = true;
        if (paramCount != argCount && !hasTypeParam) continue;
        if (!sema_func_returns_reference(&d->as.func_decl)) return false;
        candidates++;
    }
    return candidates > 0;
}

// #815: every diagnostic raised while analyzing a decl — a function body, a
// global let initializer, a type — names THAT decl's file (see sema_diag_file).
#include "sema_results.inc"

static void sema_analyze_decl(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl) {
    const char* saved_origin = s_current_decl_origin;
    bool saved_unsafe_checks = s_unsafe_checks_enabled;
    int saved_unsafe_depth = s_unsafe_depth;
    if (decl && decl->origin_file) s_current_decl_origin = decl->origin_file;
    s_unsafe_checks_enabled = true;
    s_unsafe_depth = 0;
    sema_analyze_decl_inner(ctx, module, symbols, decl);
    s_current_decl_origin = saved_origin;
    s_unsafe_checks_enabled = saved_unsafe_checks;
    s_unsafe_depth = saved_unsafe_depth;
}

static void sema_analyze_decl_inner(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl) {
    if (!decl) return;
    switch (decl->kind) {
        case AST_DECL_TYPE: {
            symbol_table_push_scope(symbols);
            if (decl->as.type_decl.specialization_args && decl->as.type_decl.generic_template) {
                AstDecl* gt = decl->as.type_decl.generic_template;
                AstIdentifierPart* gp = gt->as.type_decl.generic_params;
                AstTypeRef* arg = decl->as.type_decl.specialization_args;
                while (gp && arg) {
                    TypeInfo* concrete_t = sema_resolve_type_internal(ctx, module, symbols, arg);
                    symbol_table_define(symbols, ctx->ast_arena, gp->text, NULL, concrete_t, true);
                    gp = gp->next; arg = arg->next;
                }
            }
            AstTypeField* field = decl->as.type_decl.fields;
            while (field) {
                TypeInfo* field_type = field->type ? sema_resolve_type_internal(ctx, module, symbols, field->type) : NULL;
                if (field->default_value) sema_analyze_expr(ctx, module, symbols, field->default_value, true);
                /* a qualified `IntMap.create(V, cap: n)` (or a bare `create`) in a default is chosen by
                 * the field's type, as a binding's or a struct literal's field is: left pending it was
                 * taken for another module's `create` and its C named an instance nobody made */
                if (field->default_value && field_type && sema_is_pending_create(field->default_value)
                    && !decl->as.type_decl.generic_params && !decl->as.type_decl.generic_template)
                    sema_resolve_create(ctx, module, symbols, field->default_value, field_type);
                /* a default literal without a type of its own is of the field's type (not in a generic
                 * struct or one of its instances, whose defaults may share one node) */
                if (field->default_value && field_type && !decl->as.type_decl.generic_params
                    && !decl->as.type_decl.specialization_args && !decl->as.type_decl.generic_template)
                    sema_literal_takes_type(field_type, field->default_value);
                /* `flows: List(PerfFlow) = {}`: built where the struct is */
                if (field->default_value && field->type && field->default_value->kind == AST_EXPR_COLLECTION_LITERAL
                    && !field->default_value->as.collection.type && !decl->as.type_decl.generic_params)
                    sema_literal_instances(ctx, module, symbols, field_type);
                field = field->next;
            }
            symbol_table_pop_scope(symbols);
            break;
        }
        case AST_DECL_FUNC: {
            symbol_table_push_scope(symbols);
            if (decl->as.func_decl.specialization_args && decl->as.func_decl.generic_template) {
                AstDecl* gt = decl->as.func_decl.generic_template;
                AstIdentifierPart* gp = gt->as.func_decl.generic_params;
                AstTypeRef* arg = decl->as.func_decl.specialization_args;
                while (gp && arg) {
                    TypeInfo* concrete_t = sema_resolve_type_internal(ctx, module, symbols, arg);
                    symbol_table_define(symbols, ctx->ast_arena, gp->text, NULL, concrete_t, true);
                    gp = gp->next; arg = arg->next;
                }
            }
            TypeInfo* current_return_type = type_get_void(ctx->type_registry);
            if (decl->as.func_decl.returns) current_return_type = sema_resolve_type_internal(ctx, module, symbols, decl->as.func_decl.returns->type);
            // Stage 6 (Memory-safety overhaul): bare parameter types
            // are a hard compile error for every non-extern function.
            // Every parameter must use an explicit ownership mode:
            //   view T  — read-only borrow (callee may not mutate)
            //   mod T   — mutating borrow (callee may mutate in place)
            //   copy T  — independent deep copy (callee owns its copy)
            //   own T   — takes ownership (caller's binding is moved)
            //
            // The legacy `val T` syntax is also rejected here with a
            // suggestion to use `copy T`.
            //
            // Externs are skipped: their parameter lists describe the
            // FFI/ABI shape, not Rae's ownership model.
            //
            // `Any` parameters are also allowed bare: Any is a tagged
            // union value type (not an owning heap thing on its own)
            // and is conventionally passed by value at the source
            // level. The four modes carry no extra information for
            // Any, so requiring one would just be noise.
            //
            // For primitives (Int/Float/Bool/Char/...) the backend is
            // free to lower view/copy/mod/own to identical pass-by-
            // value machine code — but the source-level annotation
            // still expresses intent (read-only vs fresh-copy vs
            // mutable borrow vs consume), which matters when a
            // function later changes to a non-primitive type.
            if (!decl->as.func_decl.is_extern) {
                sema_check_lifecycle_decl(ctx, module, symbols, decl);
                /* a default is of its parameter's type, where it is written (sema_defaults.inc) */
                if (!decl->as.func_decl.specialization_args) sema_check_default_types(ctx, module, symbols, decl);
                // After merge + generic specialization, module->file_path
                // is whichever file was merged last — not the file the
                // decl actually came from. Prefer decl->origin_file when
                // available so the diagnostic points at the right source.
                const char* err_file = decl->origin_file
                    ? decl->origin_file
                    : (module && module->file_path ? module->file_path : "<unknown>");
                for (AstParam* p2 = decl->as.func_decl.params; p2; p2 = p2->next) {
                    if (!p2->type) continue;
                    AstTypeRef* pt = p2->type;
                    if (pt->is_val) {
                        Str base = (pt->parts) ? pt->parts->text : (Str){0};
                        char buffer[256];
                        snprintf(buffer, sizeof(buffer),
                            "parameter '%.*s' uses deprecated 'val %.*s'; use 'copy %.*s' instead",
                            (int)p2->name.len, p2->name.data,
                            (int)base.len, base.data,
                            (int)base.len, base.data);
                        diag_error(err_file, (int)pt->line, (int)pt->column, buffer);
                        module->had_error = true;
                        continue;
                    }
                    bool has_mode = pt->is_view || pt->is_mod || pt->is_own || pt->is_copy;
                    /* an instance's parameter has its type from a call, and the
                     * call reports the copy (the argument against the parameter) */
                    bool instance = decl->as.func_decl.specialization_args != NULL;
                    if (pt->is_copy && !instance && sema_typeref_holds_task(symbols, pt, 0)) {
                        sema_report_task_copy(module, err_file, pt->line, pt->column, pt,
                                              "through a 'copy' parameter");
                    }
                    if (pt->is_copy && !instance && !pt->is_opt && !pt->generic_args) {
                        Str cbase = get_base_type_name(pt);
                        if (find_user_drop_for(ctx, cbase) && !find_user_copy_for(ctx, cbase)) {
                            sema_report_uncopyable(module, err_file, pt->line, pt->column, cbase,
                                                   "through a 'copy' parameter");
                        }
                    }
                    if (has_mode) continue;
                    // Any and enum types are bare-allowed: they're
                    // value-types (tagged union / int tag) with no
                    // heap ownership of their own, so the four modes
                    // don't carry useful extra information. This
                    // matches Stage 5's behavior and keeps enum-only
                    // signatures (e.g. `alignMain: AlignKind`) clean.
                    Str base = (pt->parts) ? pt->parts->text : (Str){0};
                    if (str_eq_cstr(base, "Any")) continue;
                    TypeInfo* resolved = sema_resolve_type_internal(ctx, module, symbols, pt);
                    if (resolved && resolved->kind == TYPE_ANY) continue;
                    {
                        Symbol* type_sym = symbol_table_lookup(symbols, base);
                        if (type_sym && type_sym->decl && type_sym->decl->kind == AST_DECL_ENUM) {
                            continue;
                        }
                    }
                    char buffer[256];
                    snprintf(buffer, sizeof(buffer),
                        "parameter '%.*s' must specify view/copy/mod/own; bare parameter types are not allowed",
                        (int)p2->name.len, p2->name.data);
                    diag_error(err_file, (int)pt->line, (int)pt->column, buffer);
                    module->had_error = true;
                }
            }
            AstParam* param = decl->as.func_decl.params;
            while (param) {
                TypeInfo* t = sema_resolve_type_internal(ctx, module, symbols, param->type);
                // Only a `view` parameter is read-only. A `copy` or `own`
                // parameter is the callee's own value, like a `var`: its
                // fields and the whole value may be written, and no write
                // reaches the caller. (A struct parameter with no mode at all
                // is the error reported above; it is still read-only here so
                // that one error does not bring a second.)
                bool is_view_param = false;
                if (param->type && param->type->is_view) {
                    is_view_param = true;
                } else if (param->type && !param->type->is_mod && !param->type->is_own
                           && !param->type->is_copy) {
                    if (t && t->kind == TYPE_STRUCT) is_view_param = true;
                }
                Symbol* psym = symbol_table_define(symbols, ctx->ast_arena, param->name, NULL, t, is_view_param);
                if (psym && param->type && (param->type->is_own || param->type->is_copy)) psym->is_owned_param = true;
                /* A borrow is someone else's value: the callee may read or
                 * mutate it but never free it, so it can't satisfy `own`. */
                if (psym && param->type && (param->type->is_view || param->type->is_mod)) {
                    psym->is_non_owning = true;
                }
                param = param->next;
            }
            sema_check_results(ctx, module, symbols, decl);
            if (decl->as.func_decl.body) {
                const char* saved_origin = s_current_decl_origin;
                const AstParam* saved_params = s_current_params;
                const AstIdentifierPart* saved_gparams = s_current_generic_params;
                const AstFuncDecl* saved_func = s_current_func;
                s_current_decl_origin = decl->origin_file;
                s_current_params = decl->as.func_decl.params;
                s_current_generic_params = decl->as.func_decl.generic_params;
                s_current_func = &decl->as.func_decl;
                const AstReturnItem* saved_results = s_current_results;
                s_current_results = decl->as.func_decl.returns && decl->as.func_decl.returns->next
                    ? decl->as.func_decl.returns : NULL;
                AstStmt* stmt = decl->as.func_decl.body->first;
                while (stmt) { sema_analyze_stmt(ctx, module, symbols, stmt, current_return_type); stmt = stmt->next; }
                s_current_results = saved_results;
                sema_lifecycle_post_pass(ctx, module, sema_diag_file(module), &decl->as.func_decl);
                sema_check_main_loops(module, sema_diag_file(module), &decl->as.func_decl);
                s_current_decl_origin = saved_origin;
                s_current_params = saved_params;
                s_current_generic_params = saved_gparams;
                s_current_func = saved_func;
            }
            symbol_table_pop_scope(symbols);
            break;
        }
        case AST_DECL_GLOBAL_LET: {
            if (decl->as.let_decl.value) sema_analyze_expr(ctx, module, symbols, decl->as.let_decl.value, true);
            // Mark the already-registered global symbol's mutability, and fold a
            // `const` initializer to a literal (decls are analyzed in source
            // order, so a const may reference earlier consts).
            Symbol* gs = symbol_table_lookup(symbols, decl->as.let_decl.name);
            // This declaration's own symbol: another module may declare a
            // global of the same name, and that one is found first.
            for (Symbol* own = gs; own; own = own->next) {
                if (own->decl == decl) { gs = own; break; }
            }
            if (gs) {
                bool immut = !decl->as.let_decl.is_var;
                gs->is_immutable = immut;
                /* A global outlives every callee — handing one to `own`
                 * frees storage the rest of the program still refers to.
                 * This is the #222 shape.
                 *
                 * EXCEPT a global bound to a string literal, which is the
                 * overwhelmingly common `let actionId: String = "x"`
                 * constant. A literal's buffer is static: rae_string_drop
                 * is guarded on `is_owned`, so a callee "freeing" it is a
                 * no-op and there is nothing to dangle. Marking those
                 * non-owning produced six false positives in
                 * 106_mobile_ui alone — a rule that fires on the
                 * idiomatic spelling of a constant would just be
                 * turned off. */
                gs->is_non_owning = !(decl->as.let_decl.value
                                      && decl->as.let_decl.value->kind == AST_EXPR_STRING);
                if (decl->as.let_decl.is_const) {
                    gs->bind_kind = BIND_CONST;
                    sema_const_fill_defaults(ctx->ast_arena, symbols, decl->as.let_decl.value,
                                             decl->as.let_decl.type, 0);
                    sema_fold_const(ctx, module, symbols, decl->as.let_decl.value, gs, decl->line, decl->column);
                } else {
                    gs->bind_kind = immut ? BIND_LET : BIND_MUTABLE;
                }
                gs->decl_line = (int)decl->line;
                gs->decl_column = (int)decl->column;
            }
            /* #763 no-globals rule (docs/globals-and-app-ownership.md): a
             * module-level `var` is mutable global state, and a module-level
             * value is a `const` (2026-10-22): a `let` there is an error, and a
             * `const` may not own heap (a List/Map, or a struct carrying one).
             * A String const is a literal with a static buffer, so it is fine. */
            {
                const char* why = NULL;
                const AstTypeRef* gt = decl->as.let_decl.type;
                bool owns_heap = gt && type_owns_heap_storage(ctx, module, gt, 0);
                if (decl->as.let_decl.is_var) {
                    why = "module-level `var` is mutable global state";
                } else if (!decl->as.let_decl.is_const) {
                    why = "a module-level value is a `const`, not a `let`";
                } else if (owns_heap) {
                    why = "a module-level `const` cannot own heap";
                }
                if (why) {
                    char nog[320];
                    snprintf(nog, sizeof(nog),
                        "%s: '%.*s' — no globals: write `const` for a compile-time value, or make "
                        "it a component or a resource on the App/World. See "
                        "docs/globals-and-app-ownership.md",
                        why, (int)decl->as.let_decl.name.len, decl->as.let_decl.name.data);
                    const char* org = decl->origin_file ? decl->origin_file : module->file_path;
                    diag_error(org, (int)decl->line, (int)decl->column, nog);
                    module->had_error = true;
                }
            }
            break;
        }
        case AST_DECL_ALIAS:
            // Resolve the aliased target once so a bad target (`alias X = Nope`)
            // is diagnosed at the alias site and the TypeInfo is cached.
            if (decl->as.alias_decl.target)
                sema_resolve_type_internal(ctx, module, symbols, decl->as.alias_decl.target);
            break;
        default: break;
    }
}

// ---- Compile-time constant evaluation (for `const`) ----
typedef struct {
    bool ok;          // is this a valid compile-time constant expression?
    bool numeric;     // ok AND a number we can fold (Int/Float). Non-numeric
                      // consts (enum case, string, bool) are valid but left as-is.
    bool is_float;
    bool is_unsigned; // #817: `i` is the bit pattern of a uint64 above INT64_MAX
                      // (a literal like 18446744073709551615, or a product that
                      // overflows int64 but fits uint64). Arithmetic on such a
                      // value is done in uint64 and the result is printed %llu.
    double d;
    long long i;
    /* A Bool or an enum case whose value is known (`true`, `Os.macos`): what
     * `is`, `and`, `or` and `not` fold over (docs/platform-conditional-code.md) */
    bool is_bool;
    bool b;
    bool is_enum;
    Str enum_type;
    Str enum_member;
} ConstResult;

static double cr_num(ConstResult r) { return r.is_float ? r.d : (double)r.i; }

static ConstResult const_eval(SymbolTable* symbols, AstExpr* e);

/* A module-level const's value, by its decl (a qualified `Target.os`, a const of another module or
 * file, or one declared later in this file): its initializer evaluated. The consts being evaluated
 * are kept in order, so one that needs itself (`a = b + 1`, `b = a`) is a cycle: its consts are
 * written to s_const_cycle for the error, and the evaluation fails. */
static int s_const_eval_depth = 0;
static AstDecl* s_const_eval_stack[64];
static char s_const_cycle[512];
/* Why the last const_eval failed, when it knows more than "not a compile-time value" (a comparison
 * of a number with a Bool or a String); "" otherwise. sema_fold_const reports it. */
static char s_const_reason[160];

static ConstResult const_eval_decl(SymbolTable* symbols, AstDecl* decl) {
    ConstResult fail = {0};
    if (!decl || decl->kind != AST_DECL_GLOBAL_LET || !decl->as.let_decl.is_const) return fail;
    for (int i = 0; i < s_const_eval_depth && i < 64; i++) {
        if (s_const_eval_stack[i] != decl) continue;
        if (!s_const_cycle[0]) {
            size_t used = 0;
            for (int j = i; j < s_const_eval_depth && j < 64; j++) {
                Str name = s_const_eval_stack[j]->as.let_decl.name;
                used += (size_t)snprintf(s_const_cycle + used, sizeof s_const_cycle - used, "%.*s -> ",
                                         (int)name.len, name.data);
                if (used >= sizeof s_const_cycle) break;
            }
            if (used < sizeof s_const_cycle) {
                snprintf(s_const_cycle + used, sizeof s_const_cycle - used, "%.*s",
                         (int)decl->as.let_decl.name.len, decl->as.let_decl.name.data);
            }
        }
        return fail;
    }
    if (s_const_eval_depth >= 64) return fail;
    s_const_eval_stack[s_const_eval_depth++] = decl;
    ConstResult r = const_eval(symbols, decl->as.let_decl.value);
    s_const_eval_depth--;
    return r;
}

static AstDecl* sema_find_module_global(AstModule* module, Str modname, Str name);

static ConstResult const_eval(SymbolTable* symbols, AstExpr* e) {
    ConstResult fail = {0};
    ConstResult ok_nonnum = { .ok = true };
    if (!e) return fail;
    switch (e->kind) {
        case AST_EXPR_INTEGER: {
            char buf[64]; size_t n = e->as.integer.len < 63 ? e->as.integer.len : 63;
            memcpy(buf, e->as.integer.data, n); buf[n] = '\0';
            // #817: parse unsigned so 2^63..2^64-1 survive (strtoll saturated
            // 18446744073709551615 to INT64_MAX, which is how WGPU_WHOLE_SIZE
            // reached the C as 9223372036854775807).
            errno = 0;
            unsigned long long u = strtoull(buf, NULL, 0);
            if (errno == ERANGE) return fail;  // beyond uint64: not representable
            return (ConstResult){ .ok = true, .numeric = true, .is_float = false,
                                  .is_unsigned = u > (unsigned long long)LLONG_MAX, .i = (long long)u };
        }
        case AST_EXPR_FLOAT: {
            char buf[64]; size_t n = e->as.floating.len < 63 ? e->as.floating.len : 63;
            memcpy(buf, e->as.floating.data, n); buf[n] = '\0';
            return (ConstResult){ .ok = true, .numeric = true, .is_float = true, .d = strtod(buf, NULL) };
        }
        case AST_EXPR_BOOL:
            return (ConstResult){ .ok = true, .is_bool = true, .b = e->as.boolean };
        case AST_EXPR_STRING:
            return ok_nonnum;  // valid const, not foldable arithmetic
        case AST_EXPR_OBJECT:
            /* A struct literal whose every field is itself a compile-time
             * value (`const origin: Point = { x: 0, y: -1 }`); the type is
             * checked for heap fields where the const is declared */
            for (AstObjectField* f = e->as.object_literal.fields; f; f = f->next) {
                if (!const_eval(symbols, f->value).ok) return fail;
            }
            return ok_nonnum;
        case AST_EXPR_MEMBER: {
            // Enum case (e.g. RenderMode.pathTraced) — a compile-time value the
            // backends already lower to a constant. Its case is known, so `is`
            // can compare it. A module-qualified const (`Target.os`) is that
            // const's value.
            AstExpr* object = e->as.member.object;
            if (object && object->kind == AST_EXPR_IDENT) {
                Symbol* type_sym = symbol_table_lookup(symbols, object->as.ident);
                if (type_sym && type_sym->decl && type_sym->decl->kind == AST_DECL_ENUM) {
                    for (AstEnumMember* m = type_sym->decl->as.enum_decl.members; m; m = m->next) {
                        if (str_eq(m->name, e->as.member.member)) {
                            return (ConstResult){ .ok = true, .is_enum = true, .enum_type = type_sym->decl->as.enum_decl.name,
                                                  .enum_member = m->name };
                        }
                    }
                }
                if (s_current_module) {
                    AstDecl* global = sema_find_module_global(s_current_module, object->as.ident, e->as.member.member);
                    if (global) return const_eval_decl(symbols, global);
                }
            }
            return ok_nonnum;
        }
        case AST_EXPR_IDENT: {
            Symbol* s = symbol_table_lookup(symbols, e->as.ident);
            if (s && s->decl && s->decl->kind == AST_DECL_GLOBAL_LET) {
                Symbol* global = sema_resolve_bare_global(symbols, e->as.ident, s_current_decl_origin, NULL, 0, 0);
                if (global) s = global;
            }
            /* A const declared later, or in a file analyzed after this one, is not marked
             * BIND_CONST until its declaration is reached: its decl says what it is */
            bool pending_const = s && s->bind_kind != BIND_CONST && s->decl
                                 && s->decl->kind == AST_DECL_GLOBAL_LET && s->decl->as.let_decl.is_const;
            if (!s || (s->bind_kind != BIND_CONST && !pending_const)) return fail;
            if (s->const_value && s->const_value != e) {
                if (s_const_eval_depth >= 64) return fail;
                s_const_eval_stack[s_const_eval_depth++] = NULL;  /* folded already: no cycle through it */
                ConstResult known = const_eval(symbols, s->const_value);
                s_const_eval_depth--;
                if (known.is_bool || known.is_enum) return known;
            } else if (s->decl && s->decl->kind == AST_DECL_GLOBAL_LET) {
                /* Not folded yet (declared later, or in another module):
                 * evaluate its initializer */
                ConstResult known = const_eval_decl(symbols, s->decl);
                if (known.ok) return known;
                return fail;
            }
            if (s->const_is_number) {
                return (ConstResult){ .ok = true, .numeric = true, .is_float = s->const_is_float, .is_unsigned = s->const_is_unsigned, .d = s->const_d, .i = s->const_i };
            }
            return ok_nonnum;
        }
        case AST_EXPR_UNARY: {
            if (e->as.unary.op == AST_UNARY_NOT) {
                ConstResult operand = const_eval(symbols, e->as.unary.operand);
                if (!operand.ok || !operand.is_bool) return fail;
                return (ConstResult){ .ok = true, .is_bool = true, .b = !operand.b };
            }
            if (e->as.unary.op != AST_UNARY_NEG) return fail;
            ConstResult r = const_eval(symbols, e->as.unary.operand);
            if (!r.ok || !r.numeric) return fail;
            if (r.is_float) return (ConstResult){ .ok=true, .numeric=true, .is_float=true, .d = -r.d };
            return (ConstResult){ .ok=true, .numeric=true, .is_float=false, .i = -r.i };
        }
        case AST_EXPR_BINARY: {
            ConstResult l = const_eval(symbols, e->as.binary.lhs);
            ConstResult r = const_eval(symbols, e->as.binary.rhs);
            if (!l.ok || !r.ok) return fail;
            /* Bools and enum cases: `is`, `is not`, `and`, `or` */
            AstBinaryOp bool_op = e->as.binary.op;
            if ((l.is_bool && r.is_bool) || (l.is_enum && r.is_enum)) {
                bool equal = l.is_bool ? (l.b == r.b)
                                       : (str_eq(l.enum_type, r.enum_type) && str_eq(l.enum_member, r.enum_member));
                if (bool_op == AST_BIN_IS) return (ConstResult){ .ok = true, .is_bool = true, .b = equal };
                if (bool_op == AST_BIN_NEQ) return (ConstResult){ .ok = true, .is_bool = true, .b = !equal };
                if (l.is_bool && bool_op == AST_BIN_AND) return (ConstResult){ .ok = true, .is_bool = true, .b = l.b && r.b };
                if (l.is_bool && bool_op == AST_BIN_OR) return (ConstResult){ .ok = true, .is_bool = true, .b = l.b || r.b };
                return fail;
            }
            if (l.numeric && r.numeric && (bool_op == AST_BIN_IS || bool_op == AST_BIN_NEQ)) {
                bool equal = (l.is_float || r.is_float) ? cr_num(l) == cr_num(r) : l.i == r.i;
                return (ConstResult){ .ok = true, .is_bool = true, .b = bool_op == AST_BIN_IS ? equal : !equal };
            }
            /* `<`, `<=`, `>`, `>=` of two numbers: a Bool. A Float on either side compares as
             * Floats (as arithmetic mixes them); two whole numbers compare exactly, a UInt64 above
             * INT64_MAX (#817) being more than every negative number. */
            if (bool_op == AST_BIN_LT || bool_op == AST_BIN_LE || bool_op == AST_BIN_GT || bool_op == AST_BIN_GE) {
                if (!l.numeric || !r.numeric) {
                    snprintf(s_const_reason, sizeof s_const_reason,
                             "`%s` compares two numbers, and one side here is not a number",
                             bool_op == AST_BIN_LT ? "<" : bool_op == AST_BIN_LE ? "<=" : bool_op == AST_BIN_GT ? ">" : ">=");
                    return fail;
                }
                int order;  /* -1 less, 0 equal, 1 more */
                if (l.is_float || r.is_float) {
                    double a = cr_num(l), b = cr_num(r);
                    order = a < b ? -1 : (a > b ? 1 : 0);
                } else if (l.is_unsigned != r.is_unsigned) {
                    /* one is above INT64_MAX and the other a signed value: the unsigned one is more */
                    order = l.is_unsigned ? 1 : -1;
                } else if (l.is_unsigned) {
                    unsigned long long a = (unsigned long long)l.i, b = (unsigned long long)r.i;
                    order = a < b ? -1 : (a > b ? 1 : 0);
                } else {
                    order = l.i < r.i ? -1 : (l.i > r.i ? 1 : 0);
                }
                bool holds = bool_op == AST_BIN_LT ? order < 0 : bool_op == AST_BIN_LE ? order <= 0
                           : bool_op == AST_BIN_GT ? order > 0 : order >= 0;
                return (ConstResult){ .ok = true, .is_bool = true, .b = holds };
            }
            if (!l.numeric || !r.numeric) return fail;
            bool isf = l.is_float || r.is_float;
            // #817: integer folding runs in uint64 (no signed-overflow UB) and
            // the result is unsigned when either operand was, or when two
            // non-negative operands produced a value above INT64_MAX (e.g.
            // 4294967295 * 4294967295 for a UInt64 const).
            bool isu = l.is_unsigned || r.is_unsigned;
            bool nonneg = isu || (l.i >= 0 && r.i >= 0);
            unsigned long long lu = (unsigned long long)l.i, ru = (unsigned long long)r.i;
#define RAE_FOLD_U(res) (ConstResult){.ok=1,.numeric=1,.is_unsigned=(isu || (nonneg && (res) > (unsigned long long)LLONG_MAX)),.i=(long long)(res)}
            switch (e->as.binary.op) {
                case AST_BIN_ADD: return isf ? (ConstResult){.ok=1,.numeric=1,.is_float=1,.d=cr_num(l)+cr_num(r)} : RAE_FOLD_U(lu + ru);
                case AST_BIN_SUB: return isf ? (ConstResult){.ok=1,.numeric=1,.is_float=1,.d=cr_num(l)-cr_num(r)} : (isu ? RAE_FOLD_U(lu - ru) : (ConstResult){.ok=1,.numeric=1,.i=(long long)(lu - ru)});
                case AST_BIN_MUL: return isf ? (ConstResult){.ok=1,.numeric=1,.is_float=1,.d=cr_num(l)*cr_num(r)} : (nonneg ? RAE_FOLD_U(lu * ru) : (ConstResult){.ok=1,.numeric=1,.i=(long long)(lu * ru)});
                case AST_BIN_DIV:
                    if (isf) { if (cr_num(r) == 0.0) return fail; return (ConstResult){.ok=1,.numeric=1,.is_float=1,.d=cr_num(l)/cr_num(r)}; }
                    if (r.i == 0) return fail;
                    if (isu) return (ConstResult){.ok=1,.numeric=1,.is_unsigned=1,.i=(long long)(lu / ru)};
                    return (ConstResult){.ok=1,.numeric=1,.i=l.i/r.i};
                case AST_BIN_MOD:
                    if (isf || r.i == 0) return fail;
                    if (isu) return (ConstResult){.ok=1,.numeric=1,.is_unsigned=1,.i=(long long)(lu % ru)};
                    return (ConstResult){.ok=1,.numeric=1,.i=l.i % r.i};
                // Bitwise ops fold on integer operands only (Int-only by design).
                case AST_BIN_BITAND: if (isf) return fail; return (ConstResult){.ok=1,.numeric=1,.i=l.i & r.i};
                case AST_BIN_BITOR:  if (isf) return fail; return (ConstResult){.ok=1,.numeric=1,.i=l.i | r.i};
                case AST_BIN_BITXOR: if (isf) return fail; return (ConstResult){.ok=1,.numeric=1,.i=l.i ^ r.i};
                case AST_BIN_SHL:  if (isf) return fail; return (ConstResult){.ok=1,.numeric=1,.i=l.i << r.i};
                case AST_BIN_SHR:  if (isf) return fail; return isu ? (ConstResult){.ok=1,.numeric=1,.is_unsigned=1,.i=(long long)(lu >> ru)} : (ConstResult){.ok=1,.numeric=1,.i=l.i >> r.i};
                default: return fail;
            }
#undef RAE_FOLD_U
        }
        default:
            return fail;
    }
}

/* A copy of a const initializer, its struct literals copied field by field,
 * so folding it never rewrites the type declaration's default it came from */
static AstExpr* sema_copy_const_expr(Arena* arena, const AstExpr* e) {
    AstExpr* copy = arena_alloc(arena, sizeof(AstExpr));
    *copy = *e;
    if (e->kind != AST_EXPR_OBJECT) return copy;
    AstObjectField* head = NULL;
    AstObjectField** tail = &head;
    for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) {
        AstObjectField* field = arena_alloc(arena, sizeof(AstObjectField));
        *field = *f;
        field->value = f->value ? sema_copy_const_expr(arena, f->value) : NULL;
        field->next = NULL;
        *tail = field;
        tail = &field->next;
    }
    copy->as.object_literal.fields = head;
    return copy;
}

/* A struct const's literal with every field it leaves out written in: the
 * field's declared default, or a nested struct's literal filled the same way.
 * A module-level C initializer gets no defaults of its own, and this way each
 * default is checked to be a compile-time value like the given fields. */
static void sema_const_fill_defaults(Arena* arena, SymbolTable* symbols, AstExpr* literal,
                                     const AstTypeRef* type, int depth) {
    if (!literal || !type || depth > 8) return;
    if (literal->kind == AST_EXPR_COLLECTION_LITERAL && !literal->as.collection.type
        && !literal->as.collection.elements) {
        /* `{ }` where a struct is expected: that struct with no fields given */
        literal->kind = AST_EXPR_OBJECT;
        literal->as.object_literal.type = NULL;
        literal->as.object_literal.fields = NULL;
    }
    if (literal->kind != AST_EXPR_OBJECT || type->is_opt || type->is_view || type->is_mod) return;
    const AstDecl* decl = sema_user_struct_decl(symbols, get_base_type_name(type));
    if (!decl || decl->as.type_decl.generic_params) return;
    AstObjectField** tail = &literal->as.object_literal.fields;
    while (*tail) tail = &(*tail)->next;
    for (const AstTypeField* td = decl->as.type_decl.fields; td; td = td->next) {
        AstObjectField* given = NULL;
        for (AstObjectField* f = literal->as.object_literal.fields; f; f = f->next) {
            if (str_eq(f->name, td->name)) { given = f; break; }
        }
        if (given) {
            sema_const_fill_defaults(arena, symbols, given->value, td->type, depth + 1);
            continue;
        }
        AstExpr* value = NULL;
        if (td->default_value) {
            value = sema_copy_const_expr(arena, td->default_value);
        } else if (td->type && !td->type->is_opt && !td->type->is_view && !td->type->is_mod
                   && sema_user_struct_decl(symbols, get_base_type_name(td->type))) {
            value = arena_alloc(arena, sizeof(AstExpr));
            memset(value, 0, sizeof(AstExpr));
            value->kind = AST_EXPR_OBJECT;
            value->line = literal->line;
            value->column = literal->column;
        }
        if (!value) continue;
        sema_const_fill_defaults(arena, symbols, value, td->type, depth + 1);
        AstObjectField* field = arena_alloc(arena, sizeof(AstObjectField));
        memset(field, 0, sizeof(AstObjectField));
        field->name = td->name;
        field->value = value;
        *tail = field;
        tail = &field->next;
    }
}

/* Rewrite a folded const initializer into literal nodes, so the backends emit
 * a plain literal (a C `static` initializer must be a constant expression). A
 * struct literal's fields are folded one by one. */
static void sema_fold_const_literal(CompilerContext* ctx, SymbolTable* symbols, AstExpr* init,
                                    ConstResult r) {
    if (init->kind == AST_EXPR_OBJECT) {
        for (AstObjectField* f = init->as.object_literal.fields; f; f = f->next) {
            sema_fold_const_literal(ctx, symbols, f->value, const_eval(symbols, f->value));
        }
        return;
    }
    /* A field naming another struct or String const takes that const's
     * literal: a C static initializer cannot read another global */
    if (init->kind == AST_EXPR_IDENT) {
        Symbol* named = symbol_table_lookup(symbols, init->as.ident);
        if (named && named->bind_kind == BIND_CONST && named->const_value
            && (named->const_value->kind == AST_EXPR_OBJECT
                || named->const_value->kind == AST_EXPR_STRING)) {
            *init = *named->const_value;
            return;
        }
    }
    /* A Bool folds to its literal, so the backends emit `true`/`false` and a
     * later `when` reads a plain value */
    if (r.is_bool) {
        init->kind = AST_EXPR_BOOL;
        init->as.boolean = r.b;
    }
    if (r.numeric) {
        char buf[64];
        if (r.is_float) {
            snprintf(buf, sizeof buf, "%.17g", r.d);
            // ensure it reads as a float literal
            if (!strpbrk(buf, ".eEnN")) { size_t l = strlen(buf); snprintf(buf + l, sizeof(buf) - l, ".0"); }
            init->kind = AST_EXPR_FLOAT;
            init->as.floating = str_dup_arena(ctx->ast_arena, str_from_cstr(buf));
        } else {
            if (r.is_unsigned) snprintf(buf, sizeof buf, "%llu", (unsigned long long)r.i);  // #817
            else snprintf(buf, sizeof buf, "%lld", r.i);
            init->kind = AST_EXPR_INTEGER;
            init->as.integer = str_dup_arena(ctx->ast_arena, str_from_cstr(buf));
        }
    }
}

// Evaluate a `const` initializer; on success record the folded value on `sym`
// and rewrite a numeric initializer into a literal node (so the backends emit a
// plain literal — required because C `static const` initializers must be
// constant expressions). On failure emit a clear diagnostic.
static void sema_fold_const(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                            AstExpr* init, Symbol* sym, size_t line, size_t col) {
    if (!init) return;
    s_const_cycle[0] = '\0';
    s_const_reason[0] = '\0';
    /* through its own decl when it is a module-level const, so a cycle back to it is seen */
    ConstResult r = (sym && sym->decl && sym->decl->kind == AST_DECL_GLOBAL_LET
                     && sym->decl->as.let_decl.value == init)
                        ? const_eval_decl(symbols, sym->decl)
                        : const_eval(symbols, init);
    /* A struct literal: name the field (given, or a default written in) that
     * is not a compile-time value */
    for (AstExpr* literal = init; !r.ok && literal && literal->kind == AST_EXPR_OBJECT;) {
        AstObjectField* bad = NULL;
        for (AstObjectField* f = literal->as.object_literal.fields; f && !bad; f = f->next) {
            if (!const_eval(symbols, f->value).ok) bad = f;
        }
        if (!bad) break;
        if (bad->value && bad->value->kind == AST_EXPR_OBJECT) { literal = bad->value; continue; }
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "'const' initializer must be evaluable at compile time: field '%.*s' (written here or its "
                 "default in the type) is not a literal, a constant, an enum case, or arithmetic or a comparison of them",
                 (int)bad->name.len, bad->name.data);
        diag_error(sema_diag_file(module), (int)line, (int)col, msg);
        module->had_error = true;
        return;
    }
    if (!r.ok && s_const_cycle[0]) {
        char msg[700];
        snprintf(msg, sizeof msg, "'const' initializer is circular: %s", s_const_cycle);
        s_const_cycle[0] = '\0';
        diag_error(sema_diag_file(module), (int)line, (int)col, msg);
        module->had_error = true;
        return;
    }
    if (!r.ok && s_const_reason[0]) {
        char msg[256];
        snprintf(msg, sizeof msg, "'const' initializer: %s", s_const_reason);
        s_const_reason[0] = '\0';
        diag_error(sema_diag_file(module), (int)line, (int)col, msg);
        module->had_error = true;
        return;
    }
    if (!r.ok) {
        diag_error(sema_diag_file(module), (int)line, (int)col,
                   "'const' initializer must be evaluable at compile time (only literals, constants, enum cases, arithmetic and comparisons of them, and struct literals of them are allowed)");
        module->had_error = true;
        return;
    }
    if (sym) {
        sym->const_is_number = r.numeric;
        sym->const_is_float = r.is_float;
        sym->const_is_unsigned = r.is_unsigned;
        sym->const_d = r.d;
        sym->const_i = r.i;
        sym->const_value = init;
    }
    sema_fold_const_literal(ctx, symbols, init, r);
}

/* Is this struct type an instantiation of the named generic?
 *
 * A specialized `List(String)` does NOT carry the name "List", so comparing
 * `t->name` silently never matches — which is why the List branch in the
 * index handler below was dead code for as long as it existed. Ask the
 * generic template for its name instead. */
static bool sema_struct_template_is(const TypeInfo* t, const char* name) {
    if (!t || t->kind != TYPE_STRUCT) return false;
    Str tn = t->name;
    if (t->as.structure.decl && t->as.structure.decl->kind == AST_DECL_TYPE) {
        AstDecl* tmpl = t->as.structure.decl->as.type_decl.generic_template;
        tn = (tmpl && tmpl->kind == AST_DECL_TYPE)
             ? tmpl->as.type_decl.name
             : t->as.structure.decl->as.type_decl.name;
    }
    return str_eq_cstr(tn, name);
}

/* Does this expression produce a fresh temporary — a value with no storage
 * of its own that outlives the enclosing statement? */
static bool sema_expr_is_temporary(const AstExpr* e) {
    if (!e) return false;
    switch (e->kind) {
        case AST_EXPR_OBJECT:
        case AST_EXPR_COLLECTION_LITERAL:
            return true;
        default:
            return false;
    }
}

/* `ret view x` / `ret mod x`: the caller receives a reference, so whatever it
 * points at must outlive this frame. Parameters and globals do; a `let`/`var`
 * in this body does not, and neither does a temporary produced right here.
 *
 * This is a semantic rule, not a codegen concern, so it lives in sema and
 * therefore fires for every target. It used to exist only in the VM compiler,
 * which meant the Compiled path silently emitted a dangling pointer (or, for
 * a returned value, C that would not even build). */
/* A `view` parameter of a number, Bool or Char is passed to C by value (the
 * callee holds its own copy), so it names no storage of the caller's and a
 * reference to it dies at `ret` like a local's. (`mod` ones, Strings, enums
 * and structs are passed by pointer.) */
static bool sema_type_is_by_value_view(const TypeInfo* type) {
    if (!type || type->kind != TYPE_REF || type->as.ref.is_mod) return false;
    const TypeInfo* base = type->as.ref.base;
    if (!base) return false;
    return base->kind == TYPE_BOOL || base->kind == TYPE_INT || base->kind == TYPE_FLOAT
           || base->kind == TYPE_FLOAT64 || base->kind == TYPE_CHAR;
}

static void sema_check_returned_ref(CompilerContext* ctx, AstModule* module,
                                    SymbolTable* symbols, AstExpr* value, bool returns_ref) {
    (void)ctx;
    if (!value) return;
    /* `ret view x` / `ret mod x`, or a bare `ret x` / `ret x.field` from a
     * function that returns a reference: the bare form hands back the same
     * reference (spec §4.3.1), so it obeys the same rule. */
    const AstExpr* base = NULL;
    if (value->kind == AST_EXPR_UNARY
        && (value->as.unary.op == AST_UNARY_VIEW || value->as.unary.op == AST_UNARY_MOD)) {
        base = value->as.unary.operand;
    } else if (returns_ref
               && (value->kind == AST_EXPR_IDENT || value->kind == AST_EXPR_MEMBER
                   || value->kind == AST_EXPR_INDEX)) {
        base = value;
    } else {
        return;
    }
    bool names_itself = base->kind == AST_EXPR_IDENT;
    while (base && (base->kind == AST_EXPR_MEMBER || base->kind == AST_EXPR_INDEX)) {
        base = (base->kind == AST_EXPR_MEMBER) ? base->as.member.object
                                               : base->as.index.target;
    }
    if (!base) return;

    const char* file = sema_diag_file(module);
    if (base->kind == AST_EXPR_IDENT) {
        Symbol* sym = symbol_table_lookup(symbols, base->as.ident);
        if (sym && sym->is_local_storage) {
            diag_report(file, (int)value->line, (int)value->column,
                        "reference escapes local storage");
            if (module) module->had_error = true;
        } else if (sym && names_itself && !sym->is_local_storage && !sym->is_ref_from_call
                   && sema_type_is_by_value_view(sym->type)) {
            Str type_name = sym->type->as.ref.base->name;
            char message[512];
            snprintf(message, sizeof(message),
                     "cannot return a reference to '%.*s': a 'view %.*s' parameter is passed by "
                     "value, so the reference would outlive the copy; declare the function "
                     "'ret %.*s' and return the value, or take the parameter as 'mod'",
                     (int)base->as.ident.len, base->as.ident.data,
                     (int)type_name.len, type_name.data, (int)type_name.len, type_name.data);
            diag_report(file, (int)value->line, (int)value->column, message);
            if (module) module->had_error = true;
        }
        return;
    }
    if (sema_expr_is_temporary(base)) {
        diag_report(file, (int)value->line, (int)value->column,
                    "cannot take reference to a temporary literal");
        if (module) module->had_error = true;
        return;
    }
    /* A reference to a CALL's result is decided in the C backend, not
     * here: the distinguishing fact is whether the callee lowers to an
     * lvalue, and sema does not resolve UFCS method calls or intrinsics
     * yet. See the is_ref_return arm of emit_return in c_stmt.c. */
}

static bool sema_same_place_expr(const AstExpr* left, const AstExpr* right) {
    if (!left || !right || left->kind != right->kind) return false;
    if (left->kind == AST_EXPR_IDENT) return str_eq(left->as.ident, right->as.ident);
    if (left->kind == AST_EXPR_MEMBER) {
        return str_eq(left->as.member.member, right->as.member.member)
            && sema_same_place_expr(left->as.member.object, right->as.member.object);
    }
    return false;
}

/* Is `inner` the place `outer` names, or a field reached through it
 * (`shelf.numbers` inside `shelf`)? Handing `outer` as a whole to a `mod`
 * parameter, or assigning it, can change everything inside it: you cannot
 * `mod` a parent while you hold one of its members. */
static bool sema_place_contains(const AstExpr* outer, const AstExpr* inner) {
    for (const AstExpr* e = inner; e; e = (e->kind == AST_EXPR_MEMBER) ? e->as.member.object : NULL) {
        if (sema_same_place_expr(outer, e)) return true;
    }
    return false;
}

/* The module whose functions a borrow check looks callees up in (set by the
 * two checks around their scan; NULL leaves only the spelled `mod` form). */
static const AstModule* s_mutation_module = NULL;

/* Does the `index`-th parameter of every function this call could reach
 * take `mod`? The call is matched by name and argument count, as
 * sema_call_returns_reference does, since the scan runs before the borrowed
 * branch is analyzed and its calls are linked. */
static bool sema_call_param_is_mod(const AstExpr* call, size_t index) {
    const AstExpr* callee = call->as.call.callee;
    size_t argCount = 0;
    for (const AstCallArg* a = call->as.call.args; a; a = a->next) argCount++;
    const AstDecl* linked = call->decl_link;
    if (linked && linked->kind == AST_DECL_FUNC) {
        const AstParam* p = linked->as.func_decl.params;
        for (size_t i = 0; p && i < index; i++) p = p->next;
        return p && p->type && p->type->is_mod;
    }
    if (!callee || callee->kind != AST_EXPR_IDENT || !s_mutation_module) return false;
    bool found = false;
    for (const AstDecl* d = s_mutation_module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_FUNC || !str_eq(d->as.func_decl.name, callee->as.ident)) continue;
        if (d->as.func_decl.specialization_args || d->as.func_decl.generic_params) continue;
        size_t paramCount = 0;
        for (const AstParam* p = d->as.func_decl.params; p; p = p->next) paramCount++;
        if (paramCount != argCount) continue;
        const AstParam* p = d->as.func_decl.params;
        for (size_t i = 0; p && i < index; i++) p = p->next;
        if (!(p && p->type && p->type->is_mod)) return false;
        found = true;
    }
    return found;
}

/* A call argument that hands `collection` — or a place containing it, such
 * as the struct whose field it is — to the callee as `mod`: spelled
 * `mod list` / `mod shelf`, or bare for a `mod` parameter. The callee may
 * grow it, so it is a change like `list.add(...)`. */
static bool sema_arg_lends_collection_mod(const AstExpr* call, size_t index,
                                          const AstExpr* value, const AstExpr* collection) {
    if (!value) return false;
    if (value->kind == AST_EXPR_UNARY && value->as.unary.op == AST_UNARY_MOD) {
        return sema_place_contains(value->as.unary.operand, collection);
    }
    return call->kind == AST_EXPR_CALL && sema_place_contains(value, collection)
        && sema_call_param_is_mod(call, index);
}

static bool sema_expr_mutates_collection(const AstExpr* expr,
                                         const AstExpr* collection) {
    if (!expr) return false;
    if (expr->kind == AST_EXPR_METHOD_CALL) {
        Str method = expr->as.method_call.method_name;
        bool mutates = str_eq_cstr(method, "add") || str_eq_cstr(method, "set")
            || str_eq_cstr(method, "insert") || str_eq_cstr(method, "remove")
            || str_eq_cstr(method, "swapRemove") || str_eq_cstr(method, "clear")
            || str_eq_cstr(method, "drop") || str_eq_cstr(method, "grow")
            || str_eq_cstr(method, "pop");
        if (mutates && sema_same_place_expr(expr->as.method_call.object, collection)) {
            return true;
        }
        if (sema_expr_mutates_collection(expr->as.method_call.object, collection)) return true;
        size_t index = 0;
        for (const AstCallArg* arg = expr->as.method_call.args; arg; arg = arg->next, index++) {
            if (sema_arg_lends_collection_mod(expr, index, arg->value, collection)) return true;
            if (sema_expr_mutates_collection(arg->value, collection)) return true;
        }
        return false;
    }
    switch (expr->kind) {
        case AST_EXPR_BINARY:
            return sema_expr_mutates_collection(expr->as.binary.lhs, collection)
                || sema_expr_mutates_collection(expr->as.binary.rhs, collection);
        case AST_EXPR_UNARY:
        case AST_EXPR_BOX:
        case AST_EXPR_UNBOX:
            return sema_expr_mutates_collection(expr->as.unary.operand, collection);
        case AST_EXPR_CAST:
            return sema_expr_mutates_collection(expr->as.cast.operand, collection);
        case AST_EXPR_MEMBER:
            return sema_expr_mutates_collection(expr->as.member.object, collection);
        case AST_EXPR_INDEX:
            return sema_expr_mutates_collection(expr->as.index.target, collection)
                || sema_expr_mutates_collection(expr->as.index.index, collection);
        case AST_EXPR_CALL: {
            if (sema_expr_mutates_collection(expr->as.call.callee, collection)) return true;
            size_t index = 0;
            for (const AstCallArg* arg = expr->as.call.args; arg; arg = arg->next, index++) {
                if (sema_arg_lends_collection_mod(expr, index, arg->value, collection)) return true;
                if (sema_expr_mutates_collection(arg->value, collection)) return true;
            }
            return false;
        }
        default:
            return false;
    }
}

static bool sema_stmt_mutates_collection(const AstStmt* stmt,
                                         const AstExpr* collection) {
    if (!stmt) return false;
    switch (stmt->kind) {
        case AST_STMT_EXPR:
            return sema_expr_mutates_collection(stmt->as.expr_stmt, collection);
        case AST_STMT_LET:
            return sema_expr_mutates_collection(stmt->as.let_stmt.value, collection);
        case AST_STMT_ASSIGN:
            return sema_place_contains(stmt->as.assign_stmt.target, collection)
                || sema_expr_mutates_collection(stmt->as.assign_stmt.value, collection);
        case AST_STMT_IF:
            if (stmt->as.if_stmt.binding
                && sema_stmt_mutates_collection(stmt->as.if_stmt.binding, collection)) return true;
            if (sema_expr_mutates_collection(stmt->as.if_stmt.condition, collection)) return true;
            for (const AstStmt* branch = stmt->as.if_stmt.then_block
                     ? stmt->as.if_stmt.then_block->first : NULL;
                 branch; branch = branch->next) {
                if (sema_stmt_mutates_collection(branch, collection)) return true;
            }
            for (const AstStmt* branch = stmt->as.if_stmt.else_block
                     ? stmt->as.if_stmt.else_block->first : NULL;
                 branch; branch = branch->next) {
                if (sema_stmt_mutates_collection(branch, collection)) return true;
            }
            return false;
        case AST_STMT_LOOP:
            if (sema_expr_mutates_collection(stmt->as.loop_stmt.condition, collection)) return true;
            for (const AstStmt* body = stmt->as.loop_stmt.body
                     ? stmt->as.loop_stmt.body->first : NULL;
                 body; body = body->next) {
                if (sema_stmt_mutates_collection(body, collection)) return true;
            }
            return false;
        case AST_STMT_UNSAFE:
            // #877: an unsafe block is a transparent scope — a structural
            // mutation inside it invalidates a live element reference too.
            for (const AstStmt* body = stmt->as.unsafe_stmt.block
                     ? stmt->as.unsafe_stmt.block->first : NULL;
                 body; body = body->next) {
                if (sema_stmt_mutates_collection(body, collection)) return true;
            }
            return false;
        default:
            return false;
    }
}

// ===== #814: the ECS element-reference borrow rule ==========================
//
// componentMod / componentView (by entity), queryModAt / queryViewAt (by dense
// index) and the queryView / queryNViewX accessors return a pointer into a
// ComponentTable's dense storage — the same kind of pointer List.viewAt/modAt
// returns — so the same hazard applies: a STRUCTURAL mutation of that table
// while the reference is live is a silent use-after-free. componentSet of a new
// entity appends (past capacity -> realloc -> the reference dangles);
// componentRemove swap-removes (the row under the reference becomes another
// entity's); clearEntityComponents(world:) removes from every table of the
// world. Same shape as #658: conservative, lexical, zero runtime cost. A
// DIFFERENT table stays legal, and so does passing the table on as an argument
// (parity with the List rule).

static bool sema_is_table_element_accessor(Str name) {
    if (str_eq_cstr(name, "componentMod") || str_eq_cstr(name, "componentView")
        || str_eq_cstr(name, "queryModAt") || str_eq_cstr(name, "queryViewAt")
        || str_eq_cstr(name, "queryView")) return true;
    // query2ViewA .. query5ViewE
    return name.len == 11 && strncmp(name.data, "query", 5) == 0
        && name.data[5] >= '2' && name.data[5] <= '5'
        && strncmp(name.data + 6, "View", 4) == 0
        && name.data[10] >= 'A' && name.data[10] <= 'E';
}

// The table argument of an accessor/mutator call: the first NAMED argument
// (`this:` / `table:` / `tableA:`). A leading UNNAMED argument is a positional
// type argument (`componentMod(Rect, this: tab, ...)`) and is skipped, so two
// tables of the same element type are never confused for one another.
static const AstExpr* sema_call_table_arg(const AstCallArg* args) {
    for (const AstCallArg* a = args; a; a = a->next)
        if (a->name.len > 0) return a->value;
    return args ? args->value : NULL;
}

// The table an element-reference binding aliases, bare or module-qualified
// (`Query.queryModAt(table: ...)`). NULL when the source is not such a call.
static const AstExpr* sema_table_ref_source(const AstExpr* src) {
    if (!src) return NULL;
    if (src->kind == AST_EXPR_CALL && src->as.call.callee
        && src->as.call.callee->kind == AST_EXPR_IDENT
        && sema_is_table_element_accessor(src->as.call.callee->as.ident))
        return sema_call_table_arg(src->as.call.args);
    if (src->kind == AST_EXPR_METHOD_CALL
        && sema_is_table_element_accessor(src->as.method_call.method_name))
        return sema_call_table_arg(src->as.method_call.args);
    return NULL;
}

// Is `inner` the same place as `outer`, or a field path rooted at it
// (`world.positions` is within `world`)? A mutation through the outer place
// (clearEntityComponents(world:)) reaches every table inside it.
static bool sema_place_within(const AstExpr* inner, const AstExpr* outer) {
    for (const AstExpr* p = inner; p; ) {
        if (sema_same_place_expr(p, outer)) return true;
        if (p->kind == AST_EXPR_MEMBER) p = p->as.member.object; else break;
    }
    return false;
}

static bool sema_is_table_structural_mutator(Str name) {
    return str_eq_cstr(name, "componentSet") || str_eq_cstr(name, "componentRemove")
        || str_eq_cstr(name, "clearEntityComponents");
}

static bool sema_expr_mutates_table(const AstExpr* expr, const AstExpr* table) {
    if (!expr) return false;
    if (expr->kind == AST_EXPR_CALL) {
        if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
            && sema_is_table_structural_mutator(expr->as.call.callee->as.ident)
            && sema_place_within(table, sema_call_table_arg(expr->as.call.args))) return true;
        if (sema_expr_mutates_table(expr->as.call.callee, table)) return true;
        for (const AstCallArg* a = expr->as.call.args; a; a = a->next)
            if (sema_expr_mutates_table(a->value, table)) return true;
        return false;
    }
    if (expr->kind == AST_EXPR_METHOD_CALL) {
        if (sema_is_table_structural_mutator(expr->as.method_call.method_name)) {
            // UFCS `place.componentSet(...)` or qualified `Mod.componentSet(this: place, ...)`.
            if (sema_place_within(table, expr->as.method_call.object)) return true;
            if (sema_place_within(table, sema_call_table_arg(expr->as.method_call.args))) return true;
        }
        if (sema_expr_mutates_table(expr->as.method_call.object, table)) return true;
        for (const AstCallArg* a = expr->as.method_call.args; a; a = a->next)
            if (sema_expr_mutates_table(a->value, table)) return true;
        return false;
    }
    switch (expr->kind) {
        case AST_EXPR_BINARY:
            return sema_expr_mutates_table(expr->as.binary.lhs, table)
                || sema_expr_mutates_table(expr->as.binary.rhs, table);
        case AST_EXPR_UNARY: case AST_EXPR_BOX: case AST_EXPR_UNBOX:
            return sema_expr_mutates_table(expr->as.unary.operand, table);
        case AST_EXPR_CAST: return sema_expr_mutates_table(expr->as.cast.operand, table);
        case AST_EXPR_MEMBER: return sema_expr_mutates_table(expr->as.member.object, table);
        case AST_EXPR_INDEX:
            return sema_expr_mutates_table(expr->as.index.target, table)
                || sema_expr_mutates_table(expr->as.index.index, table);
        default: return false;
    }
}

static bool sema_stmt_mutates_table(const AstStmt* stmt, const AstExpr* table) {
    if (!stmt) return false;
    switch (stmt->kind) {
        case AST_STMT_EXPR: return sema_expr_mutates_table(stmt->as.expr_stmt, table);
        case AST_STMT_LET: return sema_expr_mutates_table(stmt->as.let_stmt.value, table);
        case AST_STMT_ASSIGN:
            return sema_same_place_expr(stmt->as.assign_stmt.target, table)
                || sema_expr_mutates_table(stmt->as.assign_stmt.value, table);
        case AST_STMT_RET:
            for (const AstReturnArg* a = stmt->as.ret_stmt.values; a; a = a->next)
                if (sema_expr_mutates_table(a->value, table)) return true;
            return false;
        case AST_STMT_IF:
            if (sema_stmt_mutates_table(stmt->as.if_stmt.binding, table)) return true;
            if (sema_expr_mutates_table(stmt->as.if_stmt.condition, table)) return true;
            for (const AstStmt* b = stmt->as.if_stmt.then_block ? stmt->as.if_stmt.then_block->first : NULL; b; b = b->next)
                if (sema_stmt_mutates_table(b, table)) return true;
            for (const AstStmt* b = stmt->as.if_stmt.else_block ? stmt->as.if_stmt.else_block->first : NULL; b; b = b->next)
                if (sema_stmt_mutates_table(b, table)) return true;
            return false;
        case AST_STMT_LOOP:
            if (sema_stmt_mutates_table(stmt->as.loop_stmt.init, table)) return true;
            if (sema_expr_mutates_table(stmt->as.loop_stmt.condition, table)) return true;
            if (sema_expr_mutates_table(stmt->as.loop_stmt.increment, table)) return true;
            for (const AstStmt* b = stmt->as.loop_stmt.body ? stmt->as.loop_stmt.body->first : NULL; b; b = b->next)
                if (sema_stmt_mutates_table(b, table)) return true;
            return false;
        case AST_STMT_MATCH:
            if (sema_expr_mutates_table(stmt->as.match_stmt.subject, table)) return true;
            for (const AstMatchCase* c = stmt->as.match_stmt.cases; c; c = c->next)
                for (const AstStmt* b = c->block ? c->block->first : NULL; b; b = b->next)
                    if (sema_stmt_mutates_table(b, table)) return true;
            return false;
        case AST_STMT_DEFER:
            for (const AstStmt* b = stmt->as.defer_stmt.block ? stmt->as.defer_stmt.block->first : NULL; b; b = b->next)
                if (sema_stmt_mutates_table(b, table)) return true;
            return false;
        case AST_STMT_UNSAFE:
            for (const AstStmt* b = stmt->as.unsafe_stmt.block ? stmt->as.unsafe_stmt.block->first : NULL; b; b = b->next)
                if (sema_stmt_mutates_table(b, table)) return true;
            return false;
        default: return false;
    }
}

// Report the first structural mutation of `table` among `first..` (a statement
// chain: the rest of a block, or a branch body) while `binding_name` is live.
static void sema_check_table_ref_borrow(AstModule* module, const AstStmt* first,
                                        const AstExpr* table, Str binding_name) {
    for (const AstStmt* s = first; s; s = s->next) {
        if (!sema_stmt_mutates_table(s, table)) continue;
        const AstExpr* err_expr = s->kind == AST_STMT_EXPR ? s->as.expr_stmt : NULL;
        int err_line = (int)(err_expr ? err_expr->line : s->line);
        int err_col = (int)(err_expr ? err_expr->column : s->column);
        char buf[320];
        snprintf(buf, sizeof buf,
                 "cannot mutate a ComponentTable while a componentMod/queryModAt reference ('%.*s') "
                 "aliases one of its rows — finish with the reference first, or mutate before taking it",
                 (int)binding_name.len, binding_name.data);
        diag_error(sema_diag_file(module), err_line, err_col, buf);
        module->had_error = true;
        return;
    }
}

// Does a match-case pattern expr name the enum member `enum_name.member`?
// Used for exhaustiveness, checking each pattern in an or-pattern arm.
static bool sema_pattern_names_member(const AstExpr* pat, Str enum_name, Str member) {
    return pat && pat->kind == AST_EXPR_MEMBER
        && pat->as.member.object->kind == AST_EXPR_IDENT
        && str_eq(pat->as.member.object->as.ident, enum_name)
        && str_eq(pat->as.member.member, member);
}

/* ===== Compile-time field reflection (#772) =================================
 *
 * `loop let x: <mode> T in fields(value) { body }` iterates the FIELDS of a
 * struct value at compile time. It is not a runtime loop: sema unrolls it into
 * one scoped copy of `body` per matching field, with `x` bound as an alias to
 * `value.<field>`, and folds `fieldName(x)` to that field's name as a String
 * literal. The unrolled form is ordinary AST, so BOTH backends emit it with no
 * special case (docs/compile-time-reflection.md).
 *
 * The binding's explicit type is the FILTER: `ComponentTable(any)` matches every
 * ComponentTable field regardless of element type; a concrete `ComponentTable(T)`
 * matches only that one; `any` alone matches every field. `any` is the wildcard.
 */

// Last identifier part's text — the base type name ("ComponentTable", "any").
static Str reflect_base_name(const AstTypeRef* tr) {
    Str empty = { .data = NULL, .len = 0 };
    if (!tr || !tr->parts) return empty;
    const AstIdentifierPart* p = tr->parts;
    while (p->next) p = p->next;
    return p->text;
}

// The wildcard is exactly `any` with no generic arguments.
static bool reflect_is_wildcard(const AstTypeRef* tr) {
    return tr && !tr->generic_args && str_eq_cstr(reflect_base_name(tr), "any");
}

// Structural match of a binding-type PATTERN against a concrete FIELD type,
// ignoring reference modes (view/mod/opt) on both. `any` in the pattern (at any
// depth) is a wildcard. Names must otherwise be equal and generic arguments
// must match pairwise.
static bool reflect_type_matches(const AstTypeRef* pattern, const AstTypeRef* field) {
    if (!pattern || !field) return false;
    // #959: optionality is part of the match. An `opt T` field is bound only
    // by an `opt T` pattern (the alias then carries the opt); a plain `T` or
    // `any` pattern skips it, so the binding never silently aliases an
    // un-unwrapped optional.
    if (pattern->is_opt != field->is_opt) return false;
    if (reflect_is_wildcard(pattern)) return true;
    if (!str_eq(reflect_base_name(pattern), reflect_base_name(field))) return false;
    const AstTypeRef* pa = pattern->generic_args;
    const AstTypeRef* fa = field->generic_args;
    while (pa && fa) {
        if (pa->is_value_arg || fa->is_value_arg) {
            // Value generic args (`cap: N`) don't occur in ComponentTable
            // patterns; be conservative and require both to be value args of
            // the same name. Numeric equality is out of scope for v1.
            if (!(pa->is_value_arg && fa->is_value_arg && str_eq(pa->value_name, fa->value_name)))
                return false;
        } else if (!reflect_type_matches(pa, fa)) {
            return false;
        }
        pa = pa->next; fa = fa->next;
    }
    return pa == NULL && fa == NULL;
}

// Which slot-metadata reflection call is `e` on `binding`, if any?
//   1 = `fieldName(binding)` / `binding.fieldName()` — the slot (field) name
//   2 = `typeName(binding)`  / `binding.typeName()`  — the element/component
//       type name (#809): the `Position` in `ComponentTable(Position)`
//   0 = neither
// Both are compile-time plain functions folded to a String literal; there are
// no phantom members (docs/compile-time-reflection.md).
static int reflect_metadata_call_kind(const AstExpr* e, Str binding) {
    if (!e) return 0;
    Str fn = { .data = NULL, .len = 0 };
    if (e->kind == AST_EXPR_CALL && e->as.call.callee
        && e->as.call.callee->kind == AST_EXPR_IDENT
        && e->as.call.args && !e->as.call.args->next
        && e->as.call.args->name.len == 0
        && e->as.call.args->value
        && e->as.call.args->value->kind == AST_EXPR_IDENT
        && str_eq(e->as.call.args->value->as.ident, binding)) {
        fn = e->as.call.callee->as.ident;
    } else if (e->kind == AST_EXPR_METHOD_CALL
        && !e->as.method_call.args
        && e->as.method_call.object
        && e->as.method_call.object->kind == AST_EXPR_IDENT
        && str_eq(e->as.method_call.object->as.ident, binding)) {
        fn = e->as.method_call.method_name;
    }
    if (!fn.data) return 0;
    if (str_eq_cstr(fn, "fieldName")) return 1;
    if (str_eq_cstr(fn, "typeName")) return 2;
    return 0;
}

// The COMPONENT type name a field folds to for `typeName(binding)` (#809): the
// base name of the field type's first generic argument — `Position` for a
// `ComponentTable(Position)` — or, for a non-generic field, the field type's
// own name (`Int` for `count: Int`). This is the canonical component vocabulary
// the serialize registry and the human-authored scene loader share, as opposed
// to the slot name (`positions`) that fieldName yields.
// The FULL written spelling of a type for `typeName` (#1006): `List(Int)`,
// `Map(String, Int)`, or a bare `Int` for a non-generic type. Value generic
// arguments (`Array(Float, cap: 16)`) are dropped — only type arguments are
// spelled — so the name matches how a decoder would branch. Allocated in the
// AST arena; recurses so a nested `List(List(Int))` renders in full.
static Str reflect_full_type_name(Arena* arena, const AstTypeRef* tr) {
    Str base = type_written_name(reflect_base_name(tr));  /* `Point`, not `Point__in_<module>` */
    // Any type argument present (not a value arg like `cap: 16`)?
    const AstTypeRef* first_type_arg = NULL;
    for (const AstTypeRef* a = tr ? tr->generic_args : NULL; a; a = a->next) {
        if (!a->is_value_arg) { first_type_arg = a; break; }
    }
    if (!first_type_arg) return base;
    // Render "base(arg1, arg2, ...)" over the type arguments in order.
    size_t cap = base.len + 3;
    for (const AstTypeRef* a = first_type_arg; a; a = a->next) {
        if (a->is_value_arg) continue;
        cap += reflect_full_type_name(arena, a).len + 2;
    }
    char* buf = arena_alloc(arena, cap + 1);
    size_t pos = 0;
    memcpy(buf + pos, base.data, base.len); pos += base.len;
    buf[pos++] = '(';
    bool first = true;
    for (const AstTypeRef* a = first_type_arg; a; a = a->next) {
        if (a->is_value_arg) continue;
        if (!first) { buf[pos++] = ','; buf[pos++] = ' '; }
        first = false;
        Str inner = reflect_full_type_name(arena, a);
        memcpy(buf + pos, inner.data, inner.len); pos += inner.len;
    }
    buf[pos++] = ')';
    buf[pos] = '\0';
    Str out = { .data = buf, .len = pos };
    return out;
}

// The name `typeName(binding)` folds to for a field-loop binding (#809/#1006).
// A `ComponentTable(T)` still yields its ELEMENT `T` (the ECS/scene component
// vocabulary the serialize registry and scene loader share); every other type
// yields its full spelling, so a `List(Int)` field is "List(Int)" — a generic
// decoder can tell a list from a scalar, and never takes the "Int" arm.
static Str reflect_element_type_name(Arena* arena, const AstTypeRef* field_type) {
    if (field_type && field_type->generic_args && !field_type->generic_args->is_value_arg
        && str_eq_cstr(reflect_base_name(field_type), "ComponentTable"))
        return type_written_name(reflect_base_name(field_type->generic_args));
    return reflect_full_type_name(arena, field_type);
}

// One unrolled field's fold context: the binding name the body spells, the
// String literals its metadata calls fold to, and (for `fieldSet`, #959) the
// `value.<field>` place expression an assignment through the binding targets.
typedef struct {
    CompilerContext* ctx;
    Str binding;
    Str field_name;
    Str type_name;
    const AstExpr* target;   // `value.<field>` member expression (cloned per use)
    // #960 param mode: fold `typeName(<param>)` for a generic-typed PARAMETER
    // of the function being instantiated (binding/field_name/type_name/target
    // are unused). The param's type is substituted through gparams -> cargs.
    const AstParam* params;
    const AstIdentifierPart* gparams;
    const AstTypeRef* cargs;
} ReflectFold;

// Is `e` a wholesale field WRITE through `binding` (#959)?
//   `fieldSet(binding, v)`   — the compile-time plain function form
//   `binding.set(v)`         — its UFCS spelling (the `v` may be named `value:`)
// Returns the value expression, or NULL when `e` is neither. Folded at the
// statement level into the ordinary assignment `value.<field> = v`, so the
// per-field type check and ownership rules are the assignment's own.
static AstExpr* reflect_field_set_value(const AstExpr* e, Str binding) {
    if (!e) return NULL;
    if (e->kind == AST_EXPR_CALL && e->as.call.callee
        && e->as.call.callee->kind == AST_EXPR_IDENT
        && str_eq_cstr(e->as.call.callee->as.ident, "fieldSet")
        && e->as.call.args && e->as.call.args->next && !e->as.call.args->next->next
        && e->as.call.args->name.len == 0
        && e->as.call.args->value && e->as.call.args->value->kind == AST_EXPR_IDENT
        && str_eq(e->as.call.args->value->as.ident, binding)) {
        return e->as.call.args->next->value;
    }
    if (e->kind == AST_EXPR_METHOD_CALL
        && str_eq_cstr(e->as.method_call.method_name, "set")
        && e->as.method_call.args && !e->as.method_call.args->next
        && e->as.method_call.object && e->as.method_call.object->kind == AST_EXPR_IDENT
        && str_eq(e->as.method_call.object->as.ident, binding)) {
        return e->as.method_call.args->value;
    }
    return NULL;
}

static void reflect_fold_field_name_block(AstBlock* block, const ReflectFold* rf);

// Rewrite every `fieldName(binding)` / `typeName(binding)` inside `e` (in
// place) to the String literal `field_name` / `type_name`, recursing through
// the whole expression tree.
static void reflect_fold_field_name_expr(AstExpr* e, const ReflectFold* rf) {
    if (!e) return;
    if (rf->params) {
        // #960: `typeName(param)` / `param.typeName()` on a generic-typed
        // parameter folds to the CONCRETE type's name in this instantiation
        // (the element rule of reflect_element_type_name: `Position` for a
        // `ComponentTable(Position)`, else the type's own name).
        for (const AstParam* p = rf->params; p; p = p->next) {
            if (reflect_metadata_call_kind(e, p->name) != 2) continue;
            const AstTypeRef* sub = substitute_type_ref(rf->ctx, rf->gparams, rf->cargs, p->type);
            if (!sub) sub = p->type;
            // The parameter's own type, spelled in full (#1006): `List(String)`
            // for a `List(String)` argument (a `ComponentTable(T)` still folds
            // to its element `T`, #809), so a generic decoder branching on
            // `typeName` tells a list from a scalar and never takes the
            // element's `"String"` arm.
            e->kind = AST_EXPR_STRING;
            e->as.string_lit = reflect_element_type_name(rf->ctx->ast_arena, sub);
            e->resolved_type = NULL;
            e->decl_link = NULL;
            return;
        }
    } else {
        int kind = reflect_metadata_call_kind(e, rf->binding);
        if (kind != 0) {
            e->kind = AST_EXPR_STRING;
            e->as.string_lit = kind == 1 ? rf->field_name : rf->type_name;
            e->resolved_type = NULL;
            e->decl_link = NULL;
            return;
        }
    }
    switch (e->kind) {
        case AST_EXPR_BINARY:
            reflect_fold_field_name_expr(e->as.binary.lhs, rf);
            reflect_fold_field_name_expr(e->as.binary.rhs, rf);
            break;
        case AST_EXPR_UNARY:
            reflect_fold_field_name_expr(e->as.unary.operand, rf);
            break;
        case AST_EXPR_CAST:
            reflect_fold_field_name_expr(e->as.cast.operand, rf);
            break;
        case AST_EXPR_CALL:
            reflect_fold_field_name_expr(e->as.call.callee, rf);
            for (AstCallArg* a = e->as.call.args; a; a = a->next)
                reflect_fold_field_name_expr(a->value, rf);
            break;
        case AST_EXPR_METHOD_CALL:
            reflect_fold_field_name_expr(e->as.method_call.object, rf);
            for (AstCallArg* a = e->as.method_call.args; a; a = a->next)
                reflect_fold_field_name_expr(a->value, rf);
            break;
        case AST_EXPR_MEMBER:
            reflect_fold_field_name_expr(e->as.member.object, rf);
            break;
        case AST_EXPR_INDEX:
            reflect_fold_field_name_expr(e->as.index.target, rf);
            reflect_fold_field_name_expr(e->as.index.index, rf);
            break;
        case AST_EXPR_OBJECT:
            for (AstObjectField* f = e->as.object_literal.fields; f; f = f->next)
                reflect_fold_field_name_expr(f->value, rf);
            break;
        case AST_EXPR_INTERP:
            for (AstInterpPart* p = e->as.interp.parts; p; p = p->next)
                reflect_fold_field_name_expr(p->value, rf);
            break;
        case AST_EXPR_LIST:
            for (AstExprList* l = e->as.list; l; l = l->next)
                reflect_fold_field_name_expr(l->value, rf);
            break;
        case AST_EXPR_MATCH:
            reflect_fold_field_name_expr(e->as.match_expr.subject, rf);
            for (AstMatchArm* arm = e->as.match_expr.arms; arm; arm = arm->next) {
                reflect_fold_field_name_expr(arm->pattern, rf);
                reflect_fold_field_name_expr(arm->value, rf);
            }
            break;
        default: break;
    }
}

// `"a" is "b"` / `"a" is not "b"` with both sides String literals: 1 = true,
// 0 = false, -1 = not a constant condition.
static int reflect_constant_condition(const AstExpr* c) {
    if (!c || c->kind != AST_EXPR_BINARY) return -1;
    // #961: `and` / `or` over constant tests fold too, so an exclude list can
    // be one condition (`typeName(t) is not "A" and typeName(t) is not "B"`).
    if (c->as.binary.op == AST_BIN_AND || c->as.binary.op == AST_BIN_OR) {
        int l = reflect_constant_condition(c->as.binary.lhs);
        int r = reflect_constant_condition(c->as.binary.rhs);
        if (l < 0 || r < 0) return -1;
        return c->as.binary.op == AST_BIN_AND ? (l && r) : (l || r);
    }
    if (c->as.binary.op != AST_BIN_IS && c->as.binary.op != AST_BIN_NEQ) return -1;
    const AstExpr* l = c->as.binary.lhs;
    const AstExpr* r = c->as.binary.rhs;
    if (!l || !r || l->kind != AST_EXPR_STRING || r->kind != AST_EXPR_STRING) return -1;
    bool eq = str_eq(l->as.string_lit, r->as.string_lit);
    return (c->as.binary.op == AST_BIN_IS) ? (eq ? 1 : 0) : (eq ? 0 : 1);
}

static AstExpr* reflect_make_true(CompilerContext* ctx, size_t line, size_t column);

static void reflect_fold_field_name_stmt(AstStmt* s, const ReflectFold* rf) {
    if (!s) return;
    switch (s->kind) {
        case AST_STMT_EXPR: {
            // #959: `fieldSet(x, v)` / `x.set(v)` as a statement becomes the
            // assignment `value.<field> = v` — the one place a field is
            // written wholesale through a reflection binding.
            AstExpr* set_value = rf->params ? NULL : reflect_field_set_value(s->as.expr_stmt, rf->binding);
            if (set_value && rf->target) {
                reflect_fold_field_name_expr(set_value, rf);
                s->kind = AST_STMT_ASSIGN;
                s->as.assign_stmt.target = ast_clone_expr(&(AstCloner){ .ctx = rf->ctx }, rf->target);
                s->as.assign_stmt.value = set_value;
                s->as.assign_stmt.is_bind = false;
                break;
            }
            reflect_fold_field_name_expr(s->as.expr_stmt, rf);
            break;
        }
        case AST_STMT_LET: reflect_fold_field_name_expr(s->as.let_stmt.value, rf); break;
        case AST_STMT_DESTRUCT: reflect_fold_field_name_expr(s->as.destruct_stmt.call, rf); break;
        case AST_STMT_RET:
            for (AstReturnArg* a = s->as.ret_stmt.values; a; a = a->next)
                reflect_fold_field_name_expr(a->value, rf);
            break;
        case AST_STMT_IF: {
            reflect_fold_field_name_stmt(s->as.if_stmt.binding, rf);
            reflect_fold_field_name_expr(s->as.if_stmt.condition, rf);
            // #960: a condition that folded to `<literal> is <literal>` (or
            // `is not`) is decided NOW — the untaken branch is dropped before
            // any type check sees it. This is what lets one body carry
            // per-type code behind `typeName(x) is "Int"`: only the arm that
            // matches this field / instantiation exists afterwards.
            int decided = reflect_constant_condition(s->as.if_stmt.condition);
            if (decided >= 0 && !s->as.if_stmt.binding) {
                AstBlock* keep = decided ? s->as.if_stmt.then_block : s->as.if_stmt.else_block;
                if (!keep) {
                    keep = arena_alloc(rf->ctx->ast_arena, sizeof(AstBlock));
                    keep->first = NULL;
                }
                s->as.if_stmt.condition = reflect_make_true(rf->ctx, s->line, s->column);
                s->as.if_stmt.then_block = keep;
                s->as.if_stmt.else_block = NULL;
                reflect_fold_field_name_block(keep, rf);
                break;
            }
            reflect_fold_field_name_block(s->as.if_stmt.then_block, rf);
            reflect_fold_field_name_block(s->as.if_stmt.else_block, rf);
            break;
        }
        case AST_STMT_LOOP:
            reflect_fold_field_name_stmt(s->as.loop_stmt.init, rf);
            reflect_fold_field_name_expr(s->as.loop_stmt.condition, rf);
            reflect_fold_field_name_expr(s->as.loop_stmt.increment, rf);
            reflect_fold_field_name_block(s->as.loop_stmt.body, rf);
            break;
        case AST_STMT_MATCH:
            reflect_fold_field_name_expr(s->as.match_stmt.subject, rf);
            for (AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next) {
                reflect_fold_field_name_expr(c->pattern, rf);
                for (AstCasePattern* op = c->or_patterns; op; op = op->next)
                    reflect_fold_field_name_expr(op->expr, rf);
                reflect_fold_field_name_block(c->block, rf);
            }
            break;
        case AST_STMT_ASSIGN:
            reflect_fold_field_name_expr(s->as.assign_stmt.target, rf);
            reflect_fold_field_name_expr(s->as.assign_stmt.value, rf);
            break;
        case AST_STMT_DEFER:
            reflect_fold_field_name_block(s->as.defer_stmt.block, rf);
            break;
        case AST_STMT_UNSAFE:
            reflect_fold_field_name_block(s->as.unsafe_stmt.block, rf);
            break;
        default: break;
    }
}

static void reflect_fold_field_name_block(AstBlock* block, const ReflectFold* rf) {
    if (!block) return;
    for (AstStmt* s = block->first; s; s = s->next)
        reflect_fold_field_name_stmt(s, rf);
}

// Does this range-loop iterate `fields(...)` — i.e. is it a field loop at all?
static bool reflect_loop_is_fields(const AstStmt* stmt) {
    const AstExpr* it = stmt->as.loop_stmt.condition;
    return it && it->kind == AST_EXPR_CALL && it->as.call.callee
        && it->as.call.callee->kind == AST_EXPR_IDENT
        && str_eq_cstr(it->as.call.callee->as.ident, "fields");
}

/* Loop control is lexical, independent of generic type substitution. Some
 * field-reflection specializations are discovered only by the C backend, so
 * validate templates before specialization can bypass ordinary statement sema.
 * fields() expands to straight-line blocks: it preserves, but never adds, an
 * enclosing runtime loop. A nested function call cannot inherit that loop. */
static void sema_check_template_loop_context(AstModule* module,
        const AstBlock* block, int depth) {
    for (const AstStmt* stmt = block ? block->first : NULL; stmt; stmt = stmt->next) {
        switch (stmt->kind) {
            case AST_STMT_BREAK:
            case AST_STMT_CONTINUE:
                if (depth == 0) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                        stmt->kind == AST_STMT_BREAK
                            ? "'break' is only valid inside a loop"
                            : "'continue' is only valid inside a loop");
                    module->had_error = true;
                }
                break;
            case AST_STMT_LOOP:
                sema_check_template_loop_context(module, stmt->as.loop_stmt.body,
                    depth + !(stmt->as.loop_stmt.is_range && reflect_loop_is_fields(stmt)));
                break;
            case AST_STMT_IF:
                sema_check_template_loop_context(module, stmt->as.if_stmt.then_block, depth);
                sema_check_template_loop_context(module, stmt->as.if_stmt.else_block, depth);
                break;
            case AST_STMT_MATCH:
                for (const AstMatchCase* arm = stmt->as.match_stmt.cases; arm; arm = arm->next)
                    sema_check_template_loop_context(module, arm->block, depth);
                break;
            case AST_STMT_DEFER:
                s_defer_depth++;
                sema_check_template_loop_context(module, stmt->as.defer_stmt.block, 0);
                s_defer_depth--;
                break;
            case AST_STMT_RET:
                if (s_defer_depth == 0) break;
                diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                           "'ret' cannot leave a defer block: it runs when the block around it is left already");
                module->had_error = true;
                break;
            case AST_STMT_UNSAFE:
                sema_check_template_loop_context(module, stmt->as.unsafe_stmt.block, depth);
                break;
            default: break;
        }
    }
}

// Fill `out` with one scoped `if true { let x => value.field; body }` per struct
// field matching `pattern`. This is the shared unrolling core used by BOTH the
// non-generic sema path (#772) and the generic-instantiation C-backend path
// (#773), so every field loop lowers to identical ordinary AST regardless of how
// its concrete struct became known.
static AstExpr* reflect_make_true(CompilerContext* ctx, size_t line, size_t column);
/* #37133245: a struct's field types name what the struct's own file can name
 * (AstTypeRef.resolve_origin), wherever they are read: a dependency's generic
 * instantiated with its dependent's struct reads `system.titles`, and a
 * fields() loop copies the field's type into its body, in the dependency's
 * package. Marked down through the generic arguments; a copy keeps the mark. */
static void reflect_mark_origin(AstTypeRef* type, const char* origin) {
    if (!type || !origin) return;
    if (!type->resolve_origin) type->resolve_origin = origin;
    for (AstTypeRef* arg = type->generic_args; arg; arg = arg->next) reflect_mark_origin(arg, origin);
}

static void reflect_fill_unrolled(CompilerContext* ctx, AstBlock* out,
                                  AstTypeField* fields, const AstTypeRef* pattern,
                                  bool want_view, bool want_mod, Str bind_name,
                                  const AstExpr* value, const AstBlock* body,
                                  size_t line, size_t column) {
    AstStmt* out_tail = NULL;
    for (AstTypeField* f = fields; f; f = f->next) {
        if (!f->type || !reflect_type_matches(pattern, f->type)) continue;
        AstTypeRef* ftype = ast_clone_type_ref(&(AstCloner){ .ctx = ctx }, f->type);
        ftype->is_view = want_view; ftype->is_mod = want_mod;
        ftype->is_val = false; ftype->is_own = false; ftype->is_copy = false;
        ftype->is_opt = f->type->is_opt;   // #959: an `opt T` pattern keeps the opt on the alias
        AstExpr* member = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
        memset(member, 0, sizeof *member);
        member->kind = AST_EXPR_MEMBER;
        member->line = value->line; member->column = value->column;
        member->as.member.object = ast_clone_expr(&(AstCloner){ .ctx = ctx }, value);
        member->as.member.member = f->name;
        AstStmt* alias = arena_alloc(ctx->ast_arena, sizeof(AstStmt));
        memset(alias, 0, sizeof *alias);
        alias->kind = AST_STMT_LET;
        alias->line = line; alias->column = column;
        alias->as.let_stmt.name = bind_name;
        alias->as.let_stmt.type = ftype;
        alias->as.let_stmt.is_bind = true;
        alias->as.let_stmt.value = member;
        AstBlock* iter_block = arena_alloc(ctx->ast_arena, sizeof(AstBlock));
        iter_block->first = alias;
        AstCloner cloner = { .ctx = ctx };
        AstBlock* iter_body = ast_clone_block(&cloner, body);
        ast_clone_check(&cloner, body, iter_body, bind_name);
        ReflectFold rf = {0};
        rf.ctx = ctx; rf.binding = bind_name; rf.field_name = f->name;
        rf.type_name = reflect_element_type_name(ctx->ast_arena, f->type); rf.target = member;
        reflect_fold_field_name_block(iter_body, &rf);
        alias->next = iter_body ? iter_body->first : NULL;
        AstStmt* wrapper = arena_alloc(ctx->ast_arena, sizeof(AstStmt));
        memset(wrapper, 0, sizeof *wrapper);
        wrapper->kind = AST_STMT_IF;
        wrapper->line = line; wrapper->column = column;
        wrapper->as.if_stmt.condition = reflect_make_true(ctx, line, column);
        wrapper->as.if_stmt.then_block = iter_block;
        if (!out_tail) out->first = wrapper; else out_tail->next = wrapper;
        out_tail = wrapper;
    }
}

static AstExpr* reflect_make_true(CompilerContext* ctx, size_t line, size_t column) {
    AstExpr* e = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    e->kind = AST_EXPR_BOOL;
    e->as.boolean = true;
    e->line = line; e->column = column;
    return e;
}

// Rewrite a `fields(value)` range loop IN PLACE into `if true { <unrolled> }`,
// where each matching field contributes one scoped `if true { let x => value.f;
// body }`. On any error it becomes an empty `if true {}` and sets had_error, so
// downstream passes see well-formed AST. Returns nothing — the caller then
// analyses the rewritten (now AST_STMT_IF) statement normally.
static void reflect_expand_field_loop(CompilerContext* ctx, AstModule* module,
                                      SymbolTable* symbols, AstStmt* stmt) {
    AstExpr* collection = stmt->as.loop_stmt.condition;
    AstStmt* binding = stmt->as.loop_stmt.init;
    AstBlock* body = stmt->as.loop_stmt.body;
    size_t line = stmt->line, column = stmt->column;

    // Rewrite to an empty `if true {}` up front; fill its block on success.
    AstBlock* out = arena_alloc(ctx->ast_arena, sizeof(AstBlock));
    out->first = NULL;
    stmt->kind = AST_STMT_IF;
    /* the loop's fields share this memory: none may read as the if's (a taskScope) */
    memset(&stmt->as.if_stmt, 0, sizeof stmt->as.if_stmt);
    stmt->as.if_stmt.condition = reflect_make_true(ctx, line, column);
    stmt->as.if_stmt.then_block = out;

    #define REFLECT_FAIL(ln, col, msg) do { \
        diag_error(sema_diag_file(module), (int)(ln), (int)(col), (msg)); \
        module->had_error = true; return; } while (0)

    // `fields(value)` must have exactly one positional argument.
    AstCallArg* args = collection->as.call.args;
    if (!args || args->next || args->name.len != 0 || !args->value)
        REFLECT_FAIL(line, column, "fields(...) takes exactly one struct value argument");
    // v2 (#774) will accept a type here; v1 is values only.
    if (sema_arg_is_type_name(symbols, args->value)) {
        REFLECT_FAIL(line, column,
            "fields(Type) over a type is not supported yet (#774); pass a struct VALUE");
    }
    AstExpr* value = args->value;
    sema_analyze_expr(ctx, module, symbols, value, true);
    TypeInfo* vt = value->resolved_type;
    bool value_is_mod = true; // a bare place/param with no ref wrapper is mutable
    if (vt && vt->kind == TYPE_REF) { value_is_mod = vt->as.ref.is_mod; vt = vt->as.ref.base; }
    if (!vt || (vt->kind != TYPE_STRUCT && vt->kind != TYPE_GENERIC_INST))
        REFLECT_FAIL(value->line, value->column,
            "fields(...) requires a concrete struct value (a generic 'W' type is #773)");
    AstDecl* decl = vt->as.structure.decl;
    /* (in an instance of a generic function, a struct without fields has no pass) */
    if (decl && decl->kind == AST_DECL_TYPE && !decl->as.type_decl.fields && s_instance_depth > 0) return;
    if (!decl || decl->kind != AST_DECL_TYPE || !decl->as.type_decl.fields)
        REFLECT_FAIL(value->line, value->column, "fields(...) value has no struct fields");

    // The binding: `let x: <mode> Pattern`. `var` is a copy of a heap struct and
    // is rejected by the same rule the runtime collection loop uses.
    if (!binding || binding->kind != AST_STMT_LET)
        REFLECT_FAIL(line, column, "field loop requires a 'let' binding");
    if (binding->as.let_stmt.is_var)
        REFLECT_FAIL(binding->line, binding->column,
            "aliases are bind-once; declare with 'let', not 'var'");
    AstTypeRef* pattern = binding->as.let_stmt.type;
    if (!pattern)
        REFLECT_FAIL(binding->line, binding->column,
            "collection loop bindings require an explicit type");
    bool want_mod = pattern->is_mod;
    bool want_view = pattern->is_view;
    if (!want_mod && !want_view)
        REFLECT_FAIL(binding->line, binding->column,
            "a field loop binding must be 'view' or 'mod' (it aliases the field)");
    if (want_mod && !value_is_mod)
        REFLECT_FAIL(binding->line, binding->column,
            "a 'mod' field loop requires a 'mod' struct value");
    Str bind_name = binding->as.let_stmt.name;

    // Unroll via the shared core.
    reflect_fill_unrolled(ctx, out, decl->as.type_decl.fields, pattern,
                          want_view, want_mod, bind_name, value, body, line, column);
    #undef REFLECT_FAIL
}

/* ---- #773: field reflection through a GENERIC world parameter --------------
 *
 * A generic `func f(W: type, world: mod W, ...) { loop ... in fields(world) }`
 * cannot be expanded on the template — the field set depends on the concrete W.
 * The C backend emits a generic body once per concrete instantiation, walking
 * the template with a (generic_params -> concrete_args) substitution context, so
 * THAT is where the per-instantiation expansion must hook in. These helpers take
 * a cloned template body plus the substitution and rewrite each fields() loop
 * using the same core as #772, so the emitted, concrete body is identical to a
 * hand-written per-world clear/serialize. */

// A top-level struct type decl by name in the merged module.
static AstDecl* reflect_find_struct_decl(const AstModule* module, Str name) {
    for (AstDecl* d = module ? module->decls : NULL; d; d = d->next)
        if (d->kind == AST_DECL_TYPE && str_eq(d->as.type_decl.name, name)) return d;
    return NULL;
}

// The concrete type ref of a fields() value expression, resolved from the
// enclosing function's params and the active generic substitution. v1 supports
// the value being a bare parameter identifier (`fields(world)`) — the whole
// point of the generic helper.
// #961: the typed locals declared so far in the template body (`var comp: T =
// T.default()` before `fields(comp)`), so a field loop over a LOCAL expands
// too, not just one over a parameter. A flat, in-order list; the walker
// appends as it passes each typed `let`/`var`.
typedef struct {
    Str name;
    const AstTypeRef* type;
} ReflectLocal;
#define REFLECT_LOCAL_MAX 128
typedef struct {
    ReflectLocal items[REFLECT_LOCAL_MAX];
    size_t count;
} ReflectLocals;

static const AstTypeRef* reflect_value_concrete_type(CompilerContext* ctx,
        const AstExpr* value, const AstParam* params,
        const AstIdentifierPart* gparams, const AstTypeRef* cargs,
        const ReflectLocals* locals) {
    if (!value || value->kind != AST_EXPR_IDENT) return NULL;
    for (const AstParam* p = params; p; p = p->next)
        if (str_eq(p->name, value->as.ident))
            return substitute_type_ref(ctx, gparams, cargs, p->type);
    if (locals) {
        for (size_t i = locals->count; i > 0; i--) {   // innermost declaration wins
            const ReflectLocal* l = &locals->items[i - 1];
            if (str_eq(l->name, value->as.ident))
                return substitute_type_ref(ctx, gparams, cargs, l->type);
        }
    }
    return NULL;
}

// #960: does the expression tree mention `typeName(<ident>)` / `<ident>.typeName()`?
// (Any ident — the instantiation fold then checks it names a parameter.)
static bool reflect_expr_has_type_name(const AstExpr* e) {
    if (!e) return false;
    if (e->kind == AST_EXPR_CALL && e->as.call.callee && e->as.call.callee->kind == AST_EXPR_IDENT
        && str_eq_cstr(e->as.call.callee->as.ident, "typeName")) return true;
    if (e->kind == AST_EXPR_METHOD_CALL && str_eq_cstr(e->as.method_call.method_name, "typeName")
        && !e->as.method_call.args) return true;
    switch (e->kind) {
        case AST_EXPR_BINARY: return reflect_expr_has_type_name(e->as.binary.lhs) || reflect_expr_has_type_name(e->as.binary.rhs);
        case AST_EXPR_UNARY: return reflect_expr_has_type_name(e->as.unary.operand);
        case AST_EXPR_CAST: return reflect_expr_has_type_name(e->as.cast.operand);
        case AST_EXPR_CALL:
            for (const AstCallArg* a = e->as.call.args; a; a = a->next)
                if (reflect_expr_has_type_name(a->value)) return true;
            return false;
        case AST_EXPR_METHOD_CALL:
            if (reflect_expr_has_type_name(e->as.method_call.object)) return true;
            for (const AstCallArg* a = e->as.method_call.args; a; a = a->next)
                if (reflect_expr_has_type_name(a->value)) return true;
            return false;
        case AST_EXPR_INTERP:
            for (const AstInterpPart* p = e->as.interp.parts; p; p = p->next)
                if (reflect_expr_has_type_name(p->value)) return true;
            return false;
        case AST_EXPR_MATCH:
            if (reflect_expr_has_type_name(e->as.match_expr.subject)) return true;
            for (const AstMatchArm* a = e->as.match_expr.arms; a; a = a->next)
                if (reflect_expr_has_type_name(a->value)) return true;
            return false;
        default: return false;
    }
}
static bool reflect_block_has_type_name(const AstBlock* block);
static bool reflect_stmt_has_type_name(const AstStmt* s) {
    if (!s) return false;
    switch (s->kind) {
        case AST_STMT_EXPR: return reflect_expr_has_type_name(s->as.expr_stmt);
        case AST_STMT_LET: return reflect_expr_has_type_name(s->as.let_stmt.value);
        case AST_STMT_ASSIGN: return reflect_expr_has_type_name(s->as.assign_stmt.value);
        case AST_STMT_RET:
            for (const AstReturnArg* a = s->as.ret_stmt.values; a; a = a->next)
                if (reflect_expr_has_type_name(a->value)) return true;
            return false;
        case AST_STMT_IF:
            return reflect_expr_has_type_name(s->as.if_stmt.condition)
                || reflect_stmt_has_type_name(s->as.if_stmt.binding)
                || reflect_block_has_type_name(s->as.if_stmt.then_block)
                || reflect_block_has_type_name(s->as.if_stmt.else_block);
        case AST_STMT_LOOP:
            return reflect_expr_has_type_name(s->as.loop_stmt.condition)
                || reflect_block_has_type_name(s->as.loop_stmt.body);
        case AST_STMT_MATCH:
            for (const AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next)
                if (reflect_block_has_type_name(c->block)) return true;
            return false;
        case AST_STMT_DEFER: return reflect_block_has_type_name(s->as.defer_stmt.block);
        case AST_STMT_UNSAFE: return reflect_block_has_type_name(s->as.unsafe_stmt.block);
        default: return false;
    }
}
static bool reflect_block_has_type_name(const AstBlock* block) {
    for (const AstStmt* s = block ? block->first : NULL; s; s = s->next)
        if (reflect_stmt_has_type_name(s)) return true;
    return false;
}

static bool reflect_block_has_fields_loop(const AstBlock* block);
static bool reflect_stmt_has_fields_loop(const AstStmt* s) {
    if (!s) return false;
    if (s->kind == AST_STMT_LOOP && s->as.loop_stmt.is_range && reflect_loop_is_fields(s)) return true;
    switch (s->kind) {
        case AST_STMT_IF:
            return reflect_block_has_fields_loop(s->as.if_stmt.then_block)
                || reflect_block_has_fields_loop(s->as.if_stmt.else_block);
        case AST_STMT_LOOP: return reflect_block_has_fields_loop(s->as.loop_stmt.body);
        case AST_STMT_MATCH:
            for (AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next)
                if (reflect_block_has_fields_loop(c->block)) return true;
            return false;
        case AST_STMT_DEFER: return reflect_block_has_fields_loop(s->as.defer_stmt.block);
        case AST_STMT_UNSAFE: return reflect_block_has_fields_loop(s->as.unsafe_stmt.block);
        default: return false;
    }
}
static bool reflect_block_has_fields_loop(const AstBlock* block) {
    for (AstStmt* s = block ? block->first : NULL; s; s = s->next)
        if (reflect_stmt_has_fields_loop(s)) return true;
    return false;
}

static void reflect_expand_block_concrete(CompilerContext* ctx, const AstModule* module,
        AstBlock* block, const AstParam* params,
        const AstIdentifierPart* gparams, const AstTypeRef* cargs, ReflectLocals* locals);
static void reflect_expand_stmt_concrete(CompilerContext* ctx, const AstModule* module,
        AstStmt* stmt, const AstParam* params,
        const AstIdentifierPart* gparams, const AstTypeRef* cargs, ReflectLocals* locals) {
    if (!stmt) return;
    if (stmt->kind == AST_STMT_LET && stmt->as.let_stmt.type && locals
        && locals->count < REFLECT_LOCAL_MAX) {
        locals->items[locals->count].name = stmt->as.let_stmt.name;
        locals->items[locals->count].type = stmt->as.let_stmt.type;
        locals->count++;
    }
    if (stmt->kind == AST_STMT_LOOP && stmt->as.loop_stmt.is_range && reflect_loop_is_fields(stmt)) {
        AstExpr* collection = stmt->as.loop_stmt.condition;
        AstCallArg* call_args = collection->as.call.args;
        AstStmt* binding = stmt->as.loop_stmt.init;
        if (call_args && !call_args->next && call_args->value && binding
            && binding->kind == AST_STMT_LET && binding->as.let_stmt.type) {
            const AstTypeRef* wt = reflect_value_concrete_type(ctx, call_args->value, params, gparams, cargs, locals);
            AstDecl* decl = wt ? reflect_find_struct_decl(module, reflect_base_name(wt)) : NULL;
            AstTypeRef* pattern = binding->as.let_stmt.type;
            bool want_mod = pattern->is_mod, want_view = pattern->is_view;
            // The binding type is the FILTER, so it must be spelled in the
            // INSTANTIATION's terms: a `loop let t: view ComponentTable(T)`
            // inside a generic body filters on the concrete T, not on the
            // literal name "T" (which matches no field and silently unrolled
            // to nothing). Modes are the binding's own, not the argument's.
            if (gparams && cargs) {
                AstTypeRef* concrete_pattern = substitute_type_ref(ctx, gparams, cargs, pattern);
                if (concrete_pattern) {
                    concrete_pattern->is_view = want_view;
                    concrete_pattern->is_mod = want_mod;
                    pattern = concrete_pattern;
                }
            }
            if (decl && decl->kind == AST_DECL_TYPE && decl->as.type_decl.fields
                && (want_mod || want_view)) {
                size_t line = stmt->line, column = stmt->column;
                AstStmt* saved_next = stmt->next;
                AstBlock* out = arena_alloc(ctx->ast_arena, sizeof(AstBlock)); out->first = NULL;
                reflect_fill_unrolled(ctx, out, decl->as.type_decl.fields, pattern,
                                      want_view, want_mod, binding->as.let_stmt.name,
                                      call_args->value, stmt->as.loop_stmt.body, line, column);
                memset(&stmt->as, 0, sizeof stmt->as);
                stmt->kind = AST_STMT_IF;
                stmt->as.if_stmt.condition = reflect_make_true(ctx, line, column);
                stmt->as.if_stmt.then_block = out;
                stmt->next = saved_next;
                // Nested field loops inside the freshly emitted bodies, too.
                reflect_expand_block_concrete(ctx, module, out, params, gparams, cargs, locals);
                return;
            }
        }
        return; // leave unexpanded — the backend emits its usual fallback
    }
    switch (stmt->kind) {
        case AST_STMT_IF:
            reflect_expand_block_concrete(ctx, module, stmt->as.if_stmt.then_block, params, gparams, cargs, locals);
            reflect_expand_block_concrete(ctx, module, stmt->as.if_stmt.else_block, params, gparams, cargs, locals);
            break;
        case AST_STMT_LOOP:
            reflect_expand_block_concrete(ctx, module, stmt->as.loop_stmt.body, params, gparams, cargs, locals);
            break;
        case AST_STMT_MATCH:
            for (AstMatchCase* c = stmt->as.match_stmt.cases; c; c = c->next)
                reflect_expand_block_concrete(ctx, module, c->block, params, gparams, cargs, locals);
            break;
        case AST_STMT_DEFER:
            reflect_expand_block_concrete(ctx, module, stmt->as.defer_stmt.block, params, gparams, cargs, locals);
            break;
        case AST_STMT_UNSAFE:
            reflect_expand_block_concrete(ctx, module, stmt->as.unsafe_stmt.block, params, gparams, cargs, locals);
            break;
        default: break;
    }
}
static void reflect_expand_block_concrete(CompilerContext* ctx, const AstModule* module,
        AstBlock* block, const AstParam* params,
        const AstIdentifierPart* gparams, const AstTypeRef* cargs, ReflectLocals* locals) {
    size_t mark = locals ? locals->count : 0;
    for (AstStmt* s = block ? block->first : NULL; s; s = s->next)
        reflect_expand_stmt_concrete(ctx, module, s, params, gparams, cargs, locals);
    if (locals) locals->count = mark;   // block scope ends
}

// Public (#773): if `template_body` contains a fields() loop, return a CLONE with
// every loop expanded for the concrete generic args; else NULL (emit as-is).
AstBlock* reflect_instantiate_body(CompilerContext* ctx, const AstModule* module,
        const AstBlock* template_body, const AstParam* params,
        const AstIdentifierPart* gparams, const AstTypeRef* cargs) {
    if (!template_body) return NULL;
    bool has_loop = reflect_block_has_fields_loop(template_body);
    bool has_type_name = reflect_block_has_type_name(template_body);
    if (!has_loop && !has_type_name) return NULL;
    AstCloner cloner = { .ctx = ctx };
    AstBlock* cloned = ast_clone_block(&cloner, template_body);
    ast_clone_check(&cloner, template_body, cloned, str_from_cstr("a generic function"));
    if (has_type_name) {
        // #960: fold `typeName(param)` to this instantiation's concrete name and
        // decide the `typeName(x) is "..."` arms, so a generic body can carry
        // one branch per concrete type (see docs/compile-time-reflection.md,
        // "Generic bodies that branch on the type").
        ReflectFold rf = {0};
        rf.ctx = ctx; rf.params = params; rf.gparams = gparams; rf.cargs = cargs;
        reflect_fold_field_name_block(cloned, &rf);
    }
    if (has_loop) {
        ReflectLocals locals; locals.count = 0;
        reflect_expand_block_concrete(ctx, module, cloned, params, gparams, cargs, &locals);
    }
    return cloned;
}

// ===== parallelLoop: the shape it lowers from, and what an iteration may write
//
// docs/concurrency-model.md §2b: a parallelLoop's iterations run at the same
// time on the worker pool (runtime_threads.c rae_parallel_for), so each may
// READ anything in scope but WRITE only what no other iteration touches: its
// own locals, and the element of its own index in a shared List
// (`xs.set(index: i, value: v)`, `if let x: mod T => xs.modAt(index: i)`).
// Anything else — assigning a shared variable or field, growing a shared List,
// passing a shared value to a `mod` or `own` parameter, aliasing a shared
// field as `mod` — would be a data race, so it is a compile-time error. The
// body is outlined into its own C function, so `ret`, and a `break` /
// `continue` that would leave the parallel loop, are errors too.

typedef struct {
    CompilerContext* ctx;
    Str index;            // the loop variable
    Str locals[512];      // every name the body declares
    size_t local_count;
    AstModule* module;
    bool reported;        // one diagnostic per loop is enough
    int unsafe_depth;     // inside `unsafe { }`: the programmer vouches the writes are disjoint
} SemaParallelScope;

static void sema_pl_collect_block(SemaParallelScope* scope, const AstBlock* block);

static void sema_pl_add_local(SemaParallelScope* scope, Str name) {
    if (name.len && scope->local_count < 512) scope->locals[scope->local_count++] = name;
}

static void sema_pl_collect_stmt(SemaParallelScope* scope, const AstStmt* s) {
    for (; s; s = s->next) {
        switch (s->kind) {
            case AST_STMT_LET: sema_pl_add_local(scope, s->as.let_stmt.name); break;
            case AST_STMT_DESTRUCT:
                for (const AstDestructureBinding* b = s->as.destruct_stmt.bindings; b; b = b->next)
                    sema_pl_add_local(scope, b->local_name);
                break;
            case AST_STMT_IF:
                if (s->as.if_stmt.binding) sema_pl_collect_stmt(scope, s->as.if_stmt.binding);
                sema_pl_collect_block(scope, s->as.if_stmt.then_block);
                sema_pl_collect_block(scope, s->as.if_stmt.else_block);
                break;
            case AST_STMT_LOOP:
                if (s->as.loop_stmt.init) sema_pl_collect_stmt(scope, s->as.loop_stmt.init);
                for (const AstQueryLoopBinding* q = s->as.loop_stmt.query_bindings; q; q = q->next)
                    sema_pl_add_local(scope, q->name);
                sema_pl_collect_block(scope, s->as.loop_stmt.body);
                break;
            case AST_STMT_MATCH:
                if (s->as.match_stmt.binding) sema_pl_collect_stmt(scope, s->as.match_stmt.binding);
                for (const AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next)
                    sema_pl_collect_block(scope, c->block);
                break;
            case AST_STMT_DEFER: sema_pl_collect_block(scope, s->as.defer_stmt.block); break;
            case AST_STMT_UNSAFE: sema_pl_collect_block(scope, s->as.unsafe_stmt.block); break;
            default: break;
        }
        // Only the statement itself: the caller walks the list.
        break;
    }
}

static void sema_pl_collect_block(SemaParallelScope* scope, const AstBlock* block) {
    if (!block) return;
    for (const AstStmt* s = block->first; s; s = s->next) sema_pl_collect_stmt(scope, s);
}

static bool sema_pl_is_local(const SemaParallelScope* scope, Str name) {
    for (size_t i = 0; i < scope->local_count; i++) if (str_eq(scope->locals[i], name)) return true;
    return false;
}

// The variable a place expression starts from: `a`, `a.b`, `a[i].c`, `a.f(x)`.
static Str sema_pl_root(const AstExpr* e) {
    while (e) {
        switch (e->kind) {
            case AST_EXPR_IDENT: return e->as.ident;
            case AST_EXPR_MEMBER: e = e->as.member.object; break;
            case AST_EXPR_INDEX: e = e->as.index.target; break;
            case AST_EXPR_METHOD_CALL: e = e->as.method_call.object; break;
            case AST_EXPR_UNARY:
                if (e->as.unary.op == AST_UNARY_VIEW || e->as.unary.op == AST_UNARY_MOD) { e = e->as.unary.operand; break; }
                return (Str){0};
            default: return (Str){0};
        }
    }
    return (Str){0};
}

// Shared = declared outside the body (the loop variable counts as shared for
// writes: every iteration's index is its own and must not change).
static bool sema_pl_root_is_shared(const SemaParallelScope* scope, const AstExpr* e) {
    Str root = sema_pl_root(e);
    if (!root.len) return false;
    if (str_eq(root, scope->index)) return true;
    return !sema_pl_is_local(scope, root);
}

static bool sema_pl_is_index(const SemaParallelScope* scope, const AstExpr* e) {
    return e && e->kind == AST_EXPR_IDENT && str_eq(e->as.ident, scope->index);
}

static void sema_pl_report(SemaParallelScope* scope, const AstExpr* at, size_t line, size_t column, const char* what, Str name) {
    // `unsafe { }` in a parallel body lifts the write rule: the programmer
    // vouches that no two iterations write the same element — a graph
    // coloring's disjoint body writes (docs/parallel-stages-design.md §3).
    // RAE_PARALLEL_CHECK=1 checks it at run time.
    if (scope->unsafe_depth > 0) return;
    if (scope->reported) return;
    scope->reported = true;
    char buf[640];
    snprintf(buf, sizeof buf,
        "parallelLoop: %s '%.*s', which every iteration shares — an iteration may only write its own "
        "locals and the element of its own index ('xs.set(index: %.*s, ...)', 'xs.modAt(index: %.*s)')",
        what, (int)name.len, name.data, (int)scope->index.len, scope->index.data,
        (int)scope->index.len, scope->index.data);
    diag_error(sema_diag_file(scope->module), (int)(at ? at->line : line), (int)(at ? at->column : column), buf);
    scope->module->had_error = true;
}

// `xs.set(index: i, ...)` / `xs.modAt(index: i)` with i the loop variable: the
// one shared write an iteration may make. The index argument is matched by
// name, whatever position it has.
static bool sema_pl_is_own_element_access(const SemaParallelScope* scope, Str method, const AstCallArg* args) {
    if (!str_eq_cstr(method, "set") && !str_eq_cstr(method, "modAt")) return false;
    for (const AstCallArg* a = args; a; a = a->next) {
        if (str_eq_cstr(a->name, "index")) return sema_pl_is_index(scope, a->value);
    }
    return false;
}

static void sema_pl_check_expr(SemaParallelScope* scope, const AstExpr* e);

static bool sema_pl_is_type_param(const AstParam* p) {
    return p && p->type && str_eq_cstr(get_base_type_name(p->type), "type");
}

// The name a receiver's type is declared under: `List` for a List(Int).
static Str sema_pl_type_name(TypeInfo* t) {
    while (t && t->kind == TYPE_REF) t = t->as.ref.base;
    if (!t) return (Str){0};
    if ((t->kind == TYPE_STRUCT || t->kind == TYPE_GENERIC_INST) && t->as.structure.decl) {
        const AstDecl* d = t->as.structure.decl;
        if (d->as.type_decl.generic_template) d = d->as.type_decl.generic_template;
        return d->as.type_decl.name;
    }
    return t->name;
}

// A method call sema left unresolved (the generic List methods are bound by
// the C backend): the same-named function whose `this` (after any `T: type`
// parameters) is the receiver's type, or NULL. Its parameter MODES are what
// the checks need; the specialization stays the backend's.
static const AstDecl* sema_unresolved_method_decl(CompilerContext* ctx, const AstExpr* receiver, Str method) {
    Str type_name = sema_pl_type_name(receiver ? receiver->resolved_type : NULL);
    if (!type_name.len || !ctx) return NULL;
    for (size_t i = 0; i < ctx->all_decl_count; i++) {
        const AstDecl* d = ctx->all_decls[i];
        if (!d || d->kind != AST_DECL_FUNC || !str_eq(d->as.func_decl.name, method)) continue;
        if (d->as.func_decl.specialization_args) continue;
        const AstParam* p = d->as.func_decl.params;
        while (sema_pl_is_type_param(p)) p = p->next;
        if (!p || !str_eq_cstr(p->name, "this") || !p->type) continue;
        if (!str_eq(get_base_type_name(p->type), type_name)) continue;
        return d;
    }
    return NULL;
}

// Does that method take its receiver as `mod`?
static bool sema_pl_unresolved_method_mutates(SemaParallelScope* scope, const AstExpr* receiver, Str method) {
    const AstDecl* d = sema_unresolved_method_decl(scope->ctx, receiver, method);
    if (!d) return false;
    const AstParam* p = d->as.func_decl.params;
    while (sema_pl_is_type_param(p)) p = p->next;
    return p && p->type && p->type->is_mod;
}

static void sema_pl_check_call(SemaParallelScope* scope, const AstExpr* e, const AstExpr* receiver,
                               Str method, const AstCallArg* args) {
    const AstFuncDecl* fd = (e->decl_link && e->decl_link->kind == AST_DECL_FUNC)
        ? &e->decl_link->as.func_decl : NULL;
    const AstParam* p = fd ? fd->params : NULL;
    while (sema_pl_is_type_param(p)) p = p->next;   // `T: type` comes before `this`
    // A method call's receiver is the `this` parameter, outside the args list.
    if (receiver) {
        bool mutates = p ? (p->type && p->type->is_mod)
                         : sema_pl_unresolved_method_mutates(scope, receiver, method);
        if (mutates && sema_pl_root_is_shared(scope, receiver)
            && !sema_pl_is_own_element_access(scope, method, args)) {
            sema_pl_report(scope, receiver, 0, 0, "the call mutates", sema_pl_root(receiver));
        }
        if (p) p = p->next;
    }
    bool first = true;
    for (const AstCallArg* a = args; a; a = a->next, first = false) {
        const AstTypeRef* pt = p ? p->type : NULL;
        bool is_this = !receiver && first && p && str_eq_cstr(p->name, "this");
        if (pt && (pt->is_mod || pt->is_own) && sema_pl_root_is_shared(scope, a->value)
            && !(is_this && pt->is_mod && sema_pl_is_own_element_access(scope, method, a->next))) {
            sema_pl_report(scope, a->value, 0, 0,
                           pt->is_own ? "the call takes ownership of" : "the call mutates",
                           sema_pl_root(a->value));
        }
        sema_pl_check_expr(scope, a->value);
        if (p) p = p->next;
    }
}

static void sema_pl_check_expr(SemaParallelScope* scope, const AstExpr* e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EXPR_METHOD_CALL:
            sema_pl_check_expr(scope, e->as.method_call.object);
            sema_pl_check_call(scope, e, e->as.method_call.object, e->as.method_call.method_name,
                               e->as.method_call.args);
            break;
        case AST_EXPR_CALL: {
            Str name = e->as.call.callee && e->as.call.callee->kind == AST_EXPR_IDENT
                ? e->as.call.callee->as.ident : (Str){0};
            sema_pl_check_call(scope, e, NULL, name, e->as.call.args);
            break;
        }
        case AST_EXPR_UNARY:
            if ((e->as.unary.op == AST_UNARY_PRE_INC || e->as.unary.op == AST_UNARY_PRE_DEC
                 || e->as.unary.op == AST_UNARY_POST_INC || e->as.unary.op == AST_UNARY_POST_DEC)
                && sema_pl_root_is_shared(scope, e->as.unary.operand)) {
                sema_pl_report(scope, e, 0, 0, "the iteration changes", sema_pl_root(e->as.unary.operand));
            }
            if (e->as.unary.op == AST_UNARY_SPAWN) break;  // a spawn's arguments are copied or moved per spawn rules
            sema_pl_check_expr(scope, e->as.unary.operand);
            break;
        case AST_EXPR_BINARY:
            sema_pl_check_expr(scope, e->as.binary.lhs);
            sema_pl_check_expr(scope, e->as.binary.rhs);
            break;
        case AST_EXPR_MEMBER: sema_pl_check_expr(scope, e->as.member.object); break;
        case AST_EXPR_INDEX:
            sema_pl_check_expr(scope, e->as.index.target);
            sema_pl_check_expr(scope, e->as.index.index);
            break;
        case AST_EXPR_CAST: sema_pl_check_expr(scope, e->as.cast.operand); break;
        default: break;
    }
}

static void sema_pl_check_block(SemaParallelScope* scope, const AstBlock* block, int loop_depth);

static void sema_pl_check_stmt(SemaParallelScope* scope, const AstStmt* s, int loop_depth) {
    switch (s->kind) {
        case AST_STMT_RET:
            if (!scope->reported) {
                scope->reported = true;
                diag_error(sema_diag_file(scope->module), (int)s->line, (int)s->column,
                           "parallelLoop: 'ret' cannot leave a parallelLoop body — its iterations run on other threads; compute into the element of the index instead");
                scope->module->had_error = true;
            }
            break;
        case AST_STMT_BREAK:
        case AST_STMT_CONTINUE:
            if (loop_depth == 0 && !scope->reported) {
                scope->reported = true;
                diag_error(sema_diag_file(scope->module), (int)s->line, (int)s->column,
                           s->kind == AST_STMT_BREAK
                           ? "parallelLoop: 'break' cannot stop a parallelLoop — its iterations run at the same time"
                           : "parallelLoop: 'continue' is not available in a parallelLoop body — wrap the rest of the iteration in an 'if'");
                scope->module->had_error = true;
            }
            break;
        case AST_STMT_LET:
            // A `mod` alias of a shared place is a write channel to it.
            if (s->as.let_stmt.is_bind && s->as.let_stmt.type && s->as.let_stmt.type->is_mod
                && s->as.let_stmt.value && sema_pl_root_is_shared(scope, s->as.let_stmt.value)) {
                const AstExpr* v = s->as.let_stmt.value;
                bool own_element = v->kind == AST_EXPR_METHOD_CALL
                    && sema_pl_is_own_element_access(scope, v->as.method_call.method_name, v->as.method_call.args);
                if (!own_element)
                    sema_pl_report(scope, v, 0, 0, "the 'mod' binding aliases", sema_pl_root(v));
            }
            sema_pl_check_expr(scope, s->as.let_stmt.value);
            break;
        case AST_STMT_ASSIGN: {
            const AstExpr* t = s->as.assign_stmt.target;
            if (sema_pl_root_is_shared(scope, t)) {
                // `xs[i] = v` / `xs[i].f = v`: the element of its own index.
                const AstExpr* e = t;
                bool own_element = false;
                while (e && (e->kind == AST_EXPR_MEMBER || e->kind == AST_EXPR_INDEX)) {
                    if (e->kind == AST_EXPR_INDEX) { own_element = sema_pl_is_index(scope, e->as.index.index); break; }
                    e = e->as.member.object;
                }
                if (!own_element) sema_pl_report(scope, t, 0, 0, "the assignment writes", sema_pl_root(t));
            }
            sema_pl_check_expr(scope, t);
            sema_pl_check_expr(scope, s->as.assign_stmt.value);
            break;
        }
        case AST_STMT_EXPR: sema_pl_check_expr(scope, s->as.expr_stmt); break;
        case AST_STMT_DESTRUCT: sema_pl_check_expr(scope, s->as.destruct_stmt.call); break;
        case AST_STMT_IF:
            if (s->as.if_stmt.binding) sema_pl_check_stmt(scope, s->as.if_stmt.binding, loop_depth);
            sema_pl_check_expr(scope, s->as.if_stmt.condition);
            sema_pl_check_block(scope, s->as.if_stmt.then_block, loop_depth);
            sema_pl_check_block(scope, s->as.if_stmt.else_block, loop_depth);
            break;
        case AST_STMT_LOOP:
            if (s->as.loop_stmt.query_bindings && sema_pl_root_is_shared(scope, s->as.loop_stmt.query_iterable)) {
                for (const AstQueryLoopBinding* q = s->as.loop_stmt.query_bindings; q; q = q->next) {
                    if (q->type && q->type->is_mod) {
                        sema_pl_report(scope, s->as.loop_stmt.query_iterable, 0, 0,
                                       "the 'mod' query loop writes", sema_pl_root(s->as.loop_stmt.query_iterable));
                        break;
                    }
                }
            }
            if (s->as.loop_stmt.init) sema_pl_check_stmt(scope, s->as.loop_stmt.init, loop_depth);
            sema_pl_check_expr(scope, s->as.loop_stmt.condition);
            sema_pl_check_expr(scope, s->as.loop_stmt.increment);
            sema_pl_check_block(scope, s->as.loop_stmt.body, loop_depth + 1);
            break;
        case AST_STMT_MATCH:
            if (s->as.match_stmt.binding) sema_pl_check_stmt(scope, s->as.match_stmt.binding, loop_depth);
            sema_pl_check_expr(scope, s->as.match_stmt.subject);
            for (const AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next)
                sema_pl_check_block(scope, c->block, loop_depth);
            break;
        case AST_STMT_DEFER: sema_pl_check_block(scope, s->as.defer_stmt.block, loop_depth); break;
        case AST_STMT_UNSAFE:
            scope->unsafe_depth++;
            sema_pl_check_block(scope, s->as.unsafe_stmt.block, loop_depth);
            scope->unsafe_depth--;
            break;
        default: break;
    }
}

static void sema_pl_check_block(SemaParallelScope* scope, const AstBlock* block, int loop_depth) {
    if (!block) return;
    for (const AstStmt* s = block->first; s; s = s->next) sema_pl_check_stmt(scope, s, loop_depth);
}

// The counted form the runtime splits into chunks:
//   parallelLoop var i: Int = start, i < end, ++i { ... }
// (`i++` too). Returns the loop variable,
// or an empty Str after reporting why the loop has another shape.
Str sema_parallel_loop_index(const AstStmt* loop) {
    const AstStmt* init = loop->as.loop_stmt.init;
    const AstExpr* cond = loop->as.loop_stmt.condition;
    const AstExpr* inc = loop->as.loop_stmt.increment;
    if (loop->as.loop_stmt.is_range || loop->as.loop_stmt.query_bindings) return (Str){0};
    if (!init || init->kind != AST_STMT_LET || !init->as.let_stmt.is_var || !init->as.let_stmt.type
        || !str_eq_cstr(get_base_type_name(init->as.let_stmt.type), "Int")) return (Str){0};
    Str index = init->as.let_stmt.name;
    if (!cond || cond->kind != AST_EXPR_BINARY || cond->as.binary.op != AST_BIN_LT
        || !cond->as.binary.lhs || cond->as.binary.lhs->kind != AST_EXPR_IDENT
        || !str_eq(cond->as.binary.lhs->as.ident, index)) return (Str){0};
    if (!inc) return (Str){0};
    bool step = false;
    if (inc->kind == AST_EXPR_UNARY && (inc->as.unary.op == AST_UNARY_PRE_INC || inc->as.unary.op == AST_UNARY_POST_INC)
        && inc->as.unary.operand && inc->as.unary.operand->kind == AST_EXPR_IDENT
        && str_eq(inc->as.unary.operand->as.ident, index)) step = true;
    if (!step) return (Str){0};
    return index;
}

static void sema_check_parallel_loop(CompilerContext* ctx, AstModule* module, const AstStmt* loop) {
    Str index = sema_parallel_loop_index(loop);
    if (!index.len) {
        diag_error(sema_diag_file(module), (int)loop->line, (int)loop->column,
                   "parallelLoop runs its iterations on the worker pool, so it needs the counted form "
                   "'parallelLoop var i: Int = start, i < end, ++i { ... }'");
        module->had_error = true;
        return;
    }
    static SemaParallelScope scope;  // 8 KB; sema is single-threaded
    memset(&scope, 0, sizeof scope);
    scope.ctx = ctx;
    scope.index = index;
    scope.module = module;
    sema_pl_collect_block(&scope, loop->as.loop_stmt.body);
    sema_pl_check_block(&scope, loop->as.loop_stmt.body, 0);
}

static void sema_analyze_stmt(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstStmt* stmt, TypeInfo* current_return_type) {
    // #772: a `loop ... in fields(value)` is compile-time field reflection, not
    // a runtime loop. Unroll it into `if true { ... }` here — BEFORE the switch
    // — so the switch (and both backends) see ordinary statements.
    if (stmt && stmt->kind == AST_STMT_LOOP && stmt->as.loop_stmt.is_range
        && reflect_loop_is_fields(stmt)) {
        reflect_expand_field_loop(ctx, module, symbols, stmt);
    }
    if (!stmt) return;
    switch (stmt->kind) {
        case AST_STMT_EXPR: {
            if (stmt->as.expr_stmt) {
                const AstExpr* saved_void_ok = s_void_ok_expr;
                s_void_ok_expr = stmt->as.expr_stmt;
                sema_analyze_expr(ctx, module, symbols, stmt->as.expr_stmt, true);
                s_void_ok_expr = saved_void_ok;
                sema_statement_spawn(module, stmt->as.expr_stmt);
            }
            // #880/#881/#885: stray `create(...)` and use after `x.drop()` are
            // reported by sema_lifecycle_post_pass over the whole body.
            break;
        }
        case AST_STMT_LET: {
            if (stmt->as.let_stmt.arrow_line > 0) {
                diag_error(sema_diag_file(module), (int)stmt->as.let_stmt.arrow_line,
                           (int)stmt->as.let_stmt.arrow_column, ALIAS_ARROW_MESSAGE);
                module->had_error = true;
            }
            TypeInfo* t = NULL;
            if (stmt->as.let_stmt.type) t = sema_resolve_type_internal(ctx, module, symbols, stmt->as.let_stmt.type);
            if (stmt->as.let_stmt.value) {
                sema_analyze_expr(ctx, module, symbols, stmt->as.let_stmt.value, true);
                if (!t && stmt->as.let_stmt.value->resolved_type) t = stmt->as.let_stmt.value->resolved_type;
                if (t) ensure_type_match(ctx, t, &stmt->as.let_stmt.value);
                // #881/#882: a List value accessor copies the element.
                if (!stmt->as.let_stmt.is_bind && t && sema_is_list_value_accessor(stmt->as.let_stmt.value)) {
                    TypeInfo* payload = (t->kind == TYPE_OPT) ? t->as.opt.base : t;
                    if (sema_typeinfo_uncopyable(ctx, payload)) {
                        sema_report_uncopyable(module, sema_diag_file(module), stmt->line, stmt->column,
                                               payload->name, "out of a List with 'copyAt' (use 'viewAt'/'modAt')");
                    }
                    if (sema_typeinfo_holds_task(symbols, payload, 0)) {
                        sema_report_task_copy(module, sema_diag_file(module), stmt->line, stmt->column,
                                              stmt->as.let_stmt.type, "out of a List with 'copyAt' (use 'viewAt'/'modAt')");
                    }
                }
                // #881: an owning binding from a place copies the value.
                if (!stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                    && !stmt->as.let_stmt.type->is_view && !stmt->as.let_stmt.type->is_mod
                    && sema_typeinfo_uncopyable(ctx, t)
                    && sema_expr_copies_place(stmt->as.let_stmt.value)) {
                    sema_report_uncopyable(module, sema_diag_file(module), stmt->line, stmt->column,
                                           t->name, "into a new binding");
                }
                // A Task is a unique handle: a binding from a place would be a
                // second owner that joins and frees it again
                if (!stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                    && !stmt->as.let_stmt.type->is_view && !stmt->as.let_stmt.type->is_mod
                    && sema_expr_copies_place(stmt->as.let_stmt.value)
                    && sema_typeref_holds_task(symbols, stmt->as.let_stmt.type, 0)) {
                    sema_report_task_copy(module, sema_diag_file(module), stmt->line, stmt->column,
                                          stmt->as.let_stmt.type, "into a new binding");
                }
                // #898: an owning COPY of a raw-Ptr aggregate that has no
                // lifecycle (no `drop`, no `copy`) duplicates its pointer
                // storage — the pointer-visibility gap the destructor-copy
                // check above does not reach (`let ys: List(Ptr) = xs`, a plain
                // `struct { p: Ptr }` copied from a place). `own` transfers,
                // `view`/`mod` borrow, and a fresh factory result (a call, not a
                // place) stay safe; a bare `Ptr`/`opt Ptr` place-read and a
                // type with a user `copy` are handled elsewhere / legal.
                if (!stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                    && !stmt->as.let_stmt.type->is_view && !stmt->as.let_stmt.type->is_mod
                    && sema_expr_copies_place(stmt->as.let_stmt.value)
                    && sema_type_contains_ptr(t, 0) && !sema_is_ptr_value_type(t)
                    && !sema_typeinfo_uncopyable(ctx, t)
                    && (t->name.len == 0 || find_user_copy_for(ctx, t->name) == NULL)) {
                    char ptr_msg[512];
                    sema_unsafe_ptr_message(t,
                        "copying a value with raw Ptr storage requires an enclosing 'unsafe { ... }' block or a safe factory",
                        ptr_msg, sizeof ptr_msg);
                    sema_unsafe_error(module, stmt->line, stmt->column, ptr_msg);
                }
            }
            if (!stmt->as.let_stmt.value && t && sema_default_constructs_ptr(t, 0)) {
                sema_unsafe_error(module, stmt->line, stmt->column,
                    "default construction initializes raw Ptr storage; put it in an 'unsafe { ... }' block or use a safe factory");
            }
            // A `mod` binding mints mutable access, so its source must be
            // mutable: an owned place, a mod param, a mod binding, or a call
            // returning `mod T`. A view of any shape cannot be promoted —
            // before this check, `let y: mod T => x` with `x: view T`
            // compiled and the writes silently vanished (#460).
            if (stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                && stmt->as.let_stmt.type->is_mod && stmt->as.let_stmt.value) {
                const AstExpr* src = stmt->as.let_stmt.value;
                while (src && (src->kind == AST_EXPR_MEMBER || src->kind == AST_EXPR_INDEX)) {
                    src = (src->kind == AST_EXPR_MEMBER) ? src->as.member.object
                                                         : src->as.index.target;
                }
                bool src_is_view = false;
                if (src && src->kind == AST_EXPR_IDENT) {
                    Symbol* ssym = symbol_table_lookup(symbols, src->as.ident);
                    if (ssym && ((ssym->type && ssym->type->kind == TYPE_REF
                                  && !ssym->type->as.ref.is_mod)
                                 || (ssym->is_immutable
                                     && ssym->bind_kind == BIND_READONLY_REF))) {
                        src_is_view = true;
                    }
                } else if (src && src->kind == AST_EXPR_CALL && src->decl_link
                           && src->decl_link->kind == AST_DECL_FUNC) {
                    const AstFuncDecl* sfd = &src->decl_link->as.func_decl;
                    if (sfd->returns && sfd->returns->type
                        && sfd->returns->type->is_view && !sfd->returns->type->is_mod) {
                        src_is_view = true;
                    }
                }
                if (src_is_view) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                               "cannot bind 'mod' to a read-only view: a view cannot be promoted to mutable access");
                    module->had_error = true;
                }
                // A `let` is frozen (docs/let-is-frozen.md): a `mod` alias of
                // it, or of a part of it, would write into it
                // (an `if let` source is wrapped in the optional's unbox)
                const AstExpr* place = stmt->as.let_stmt.value;
                while (place && (place->kind == AST_EXPR_BOX || place->kind == AST_EXPR_UNBOX)) {
                    place = place->as.unary.operand;
                }
                Str let_root = {0};
                if (!src_is_view && expr_roots_in_let(symbols, place, &let_root)) {
                    char path[200]; sema_render_access(place, path, sizeof path);
                    char action[320];
                    snprintf(action, sizeof action, "cannot bind 'mod' alias '%.*s' to '%s'",
                             (int)stmt->as.let_stmt.name.len, stmt->as.let_stmt.name.data, path);
                    sema_report_let_write(module, (int)stmt->line, (int)stmt->column, let_root, action);
                }
            }
            // Spec 2.3.1: an owned binding cannot take a reference-returning
            // call — "copy what the view refers to" would hide a potentially
            // deep copy behind a call whose viewness is only visible at its
            // declaration. The two-step form keeps the copy next to a locally
            // declared view; copying from a NAMED view binding stays legal.
            if (!stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                && !stmt->as.let_stmt.type->is_view && !stmt->as.let_stmt.type->is_mod
                && stmt->as.let_stmt.value
                && (stmt->as.let_stmt.value->kind == AST_EXPR_CALL
                    || stmt->as.let_stmt.value->kind == AST_EXPR_METHOD_CALL)) {
                if (sema_call_returns_reference(module, stmt->as.let_stmt.value)) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                               "this call returns a reference; copying what it refers to must be spelled out: "
                               "write 'copy' before the call, or bind it first ('let source: view T = ...') "
                               "and copy from the named binding");
                    module->had_error = true;
                }
            }
            // Spec 2.3.1: a reference binding cannot take an owned result. A
            // fresh value needs an owner, and a view/mod binding refuses
            // ownership by definition — accepting this would mean inventing a
            // hidden owner (#454/#455, reversing #443's materialization).
            // Optional-reference bindings (is_opt) are excluded: their legal
            // sources are reference-returning calls, checked elsewhere, and
            // the if-let narrowing forms are handled by that construct.
            if (stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                && (stmt->as.let_stmt.type->is_view || stmt->as.let_stmt.type->is_mod)
                && !stmt->as.let_stmt.type->is_opt && stmt->as.let_stmt.value) {
                const AstExpr* bv = stmt->as.let_stmt.value;
                if (bv->kind == AST_EXPR_OBJECT || bv->kind == AST_EXPR_COLLECTION_LITERAL) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                               "cannot bind a reference to a literal: a literal is a fresh value with no storage to view; "
                               "write 'let name: T = ...' to own it");
                    module->had_error = true;
                } else if (bv->kind == AST_EXPR_CALL && bv->decl_link
                           && bv->decl_link->kind == AST_DECL_FUNC) {
                    const AstFuncDecl* bfd = &bv->decl_link->as.func_decl;
                    bool returns_ref = bfd->returns && bfd->returns->type
                        && (bfd->returns->type->is_view || bfd->returns->type->is_mod);
                    if (bfd->returns && !returns_ref) {
                        diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                                   "cannot bind a reference to a call that returns ownership; "
                                   "write 'let name: T = ...' to take the value, or use a reference-returning "
                                   "accessor (viewAt, modAt, viewGet, modGet)");
                        module->had_error = true;
                    }
                } else if (bv->kind == AST_EXPR_MEMBER) {
                    // #45158908: the same through a field chain. `f().inner.label`
                    // is a place inside the call's result, which the backend holds
                    // in a temporary dropped at the end of the statement — a
                    // reference to it would dangle for the rest of the scope.
                    const AstExpr* root = bv;
                    while (root->kind == AST_EXPR_MEMBER) root = root->as.member.object;
                    if (root->kind == AST_EXPR_CALL && root->decl_link
                        && root->decl_link->kind == AST_DECL_FUNC) {
                        const AstFuncDecl* rfd = &root->decl_link->as.func_decl;
                        bool root_returns_ref = rfd->returns && rfd->returns->type
                            && (rfd->returns->type->is_view || rfd->returns->type->is_mod);
                        if (rfd->returns && !root_returns_ref) {
                            diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                                       "cannot bind a reference to a field of a call that returns ownership: "
                                       "the result is dropped at the end of this statement; "
                                       "write 'let name: T = ...' to copy the field out, or make the call "
                                       "return a reference (view/mod) to storage that outlives it");
                            module->had_error = true;
                        }
                    }
                }
            }
            // #814: an element-reference binding through a ComponentTable
            // accessor aliases a row of that table for the rest of this block
            // (nested blocks included); a structural mutation of the SAME
            // table while it is live is a silent use-after-free. Lexical scan,
            // like the #658 List rule.
            if (stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                && (stmt->as.let_stmt.type->is_view || stmt->as.let_stmt.type->is_mod)) {
                const AstExpr* aliased_table = sema_table_ref_source(stmt->as.let_stmt.value);
                if (aliased_table) sema_check_table_ref_borrow(module, stmt->next, aliased_table, stmt->as.let_stmt.name);
            }
            // #661: an anonymous `{ }`/`{ ... }` list literal on an
            // Array/Buffer-typed binding was lowered as a List (createList),
            // misgenerating C (a `rae_List_<T>` initializing a
            // `rae_Array_<T>_<N>`, or an undeclared list-of-struct helper).
            // These containers carry their capacity in their type, so they are
            // constructed with `Array(T, cap: N)` / `Buffer(T, cap: N)` — which
            // zero-initializes — not with a list literal. Reject with a message
            // that names the right form.
            if (!stmt->as.let_stmt.is_bind && stmt->as.let_stmt.type
                && stmt->as.let_stmt.value
                && stmt->as.let_stmt.value->kind == AST_EXPR_COLLECTION_LITERAL) {
                Str dbase = get_base_type_name(stmt->as.let_stmt.type);
                if (str_eq_cstr(dbase, "Array") || str_eq_cstr(dbase, "Buffer")) {
                    char buf[256];
                    snprintf(buf, sizeof(buf),
                        "a '{ }' list literal cannot initialize an %.*s: its capacity is part of its type — "
                        "construct it with '%.*s(T, cap: N)' (which zero-initializes), then write elements with 'set(index: i, value: v)'",
                        (int)dbase.len, dbase.data, (int)dbase.len, dbase.data);
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column, buf);
                    module->had_error = true;
                }
            }
            // `let` and `const` are immutable bindings; only `var` may be
            // reassigned. A `let` is also FROZEN: nothing inside it may be
            // modified either (expr_roots_in_let, docs/let-is-frozen.md).
            bool immut = !stmt->as.let_stmt.is_var;
            sema_check_rebinding(module, symbols, stmt);
            Symbol* sym = symbol_table_define(symbols, ctx->ast_arena, stmt->as.let_stmt.name, NULL, t, immut);
            /* A `let`/`var` in a body owns frame storage — unless it is
             * itself a reference binding, which merely names storage that
             * lives somewhere else and can be forwarded on. */
            if (sym && !(stmt->as.let_stmt.type
                         && (stmt->as.let_stmt.type->is_view || stmt->as.let_stmt.type->is_mod))) {
                sym->is_local_storage = true;
            } else if (sym && stmt->as.let_stmt.value
                       && (stmt->as.let_stmt.value->kind == AST_EXPR_CALL
                           || stmt->as.let_stmt.value->kind == AST_EXPR_METHOD_CALL)) {
                sym->is_ref_from_call = true;
            }
            /* No alias marking on `let` bindings.
             *
             * §2.4 proposed one-hop tracking on the assumption that
             * `let x = <borrow>` aliases. Measuring codegen showed it does
             * not: ident, field and element initializers all deep-copy —
             * `=` copies, which is the language rule. A binding therefore
             * always owns what it holds, and marking it non-owning was a
             * false positive that rejected working code.
             *
             * The hazards that remain are at CALL SITES, where an `own`
             * parameter does not copy: passing a borrow, or a field read
             * through one, straight into `own`. Those are caught by
             * expr_is_owning. */
            if (stmt->as.let_stmt.is_const) {
                sym->bind_kind = BIND_CONST;
                sema_fold_const(ctx, module, symbols, stmt->as.let_stmt.value, sym, stmt->line, stmt->column);
            } else {
                sym->bind_kind = immut ? BIND_LET : BIND_MUTABLE;
            }
            if (sym) { sym->decl_line = (int)stmt->line; sym->decl_column = (int)stmt->column; }
            break;
        }
        case AST_STMT_DESTRUCT:
            sema_analyze_destructure(ctx, module, symbols, stmt);
            break;
        case AST_STMT_RET: {
            if (s_defer_depth > 0) {
                diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                           "'ret' cannot leave a defer block: it runs when the block around it is left already");
                module->had_error = true;
            }
            if (s_current_results) {
                sema_analyze_ret_results(ctx, module, symbols, stmt);
                break;
            }
            AstReturnArg* arg = stmt->as.ret_stmt.values;
            // Spec 2.3.1 for `ret`: a function returning a VALUE cannot return
            // a reference-returning call, for the same reason an owned `let`
            // cannot take one - "copy what the view refers to" would hide a
            // potentially deep copy behind a call whose viewness is only
            // visible at its declaration. It also crashed the C backend, which
            // returned the reference as the value (#19451472).
            const TypeInfo* ret_base = current_return_type;
            if (ret_base && ret_base->kind == TYPE_OPT) ret_base = ret_base->as.opt.base;
            bool returns_value = ret_base && ret_base->kind != TYPE_REF
                && ret_base->kind != TYPE_VOID;
            while (arg) {
                if (arg->value) {
                    sema_analyze_expr(ctx, module, symbols, arg->value, true);
                    if (returns_value
                        && (arg->value->kind == AST_EXPR_CALL || arg->value->kind == AST_EXPR_METHOD_CALL)
                        && sema_call_returns_reference(module, arg->value)) {
                        diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                                   "this call returns a reference, and this function returns a value; "
                                   "copying what it refers to must be spelled out: write 'copy' before the call, or "
                                   "bind it first ('let source: view T = ...') and 'ret source'");
                        module->had_error = true;
                    }
                    sema_check_returned_ref(ctx, module, symbols, arg->value,
                                            ret_base && ret_base->kind == TYPE_REF);
                    if (current_return_type) ensure_type_match(ctx, current_return_type, &arg->value);
                }
                arg = arg->next;
            }
            break;
        }
        case AST_STMT_IF: {
            /* An `if let`'s binding lives only as long as the statement (the
             * backend wraps it in its own C block): its own scope, so the name
             * is gone after it and a later `if let` may use it again
             * (sema_check_rebinding) */
            bool if_let_scope = stmt->as.if_stmt.binding != NULL;
            /* the reference binding's optional type: in the presence test it is still the optional */
            TypeInfo* if_let_optional_type = NULL;
            if (if_let_scope) symbol_table_push_scope(symbols);
            if (stmt->as.if_stmt.binding) {
                // The binding is introduced before the condition, and its name
                // is visible in the then-branch. Scope handling below.
                bool saved_if_let = s_in_if_let_binding;
                s_in_if_let_binding = true;
                sema_analyze_stmt(ctx, module, symbols, stmt->as.if_stmt.binding, current_return_type);
                s_in_if_let_binding = saved_if_let;
                // Spec 4.2: `if let` is the 2.3.1 matrix with a presence test
                // in front — which binding form is legal follows from what
                // the optional holds and where it lives.
                AstStmt* b = stmt->as.if_stmt.binding;
                const AstTypeRef* btr = b->as.let_stmt.type;
                if (btr && btr->is_opt && (btr->is_view || btr->is_mod)) {
                    /* The declaration carries `opt` so its initializer can be
                     * checked, but inside the successful branch the name is
                     * the narrowed reference, not an optional. Keeping the
                     * optional TypeInfo here previously relied on implicit
                     * unboxing in every expression that used the binding. */
                    /* In the arena, not on the stack: resolving a generic
                     * type registers the AstTypeRef pointer for emission, so a
                     * stack copy dangled and crashed the backend
                     * (`if let inner: view List(T) => lists.viewAt(...)`). */
                    AstTypeRef* narrowed = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
                    *narrowed = *btr;
                    narrowed->is_opt = false;
                    narrowed->resolved_type = NULL;
                    Symbol* narrowed_symbol = symbol_table_lookup(
                        symbols, b->as.let_stmt.name);
                    if (narrowed_symbol) {
                        if_let_optional_type = narrowed_symbol->type;
                        narrowed_symbol->type = sema_resolve_type_internal(
                            ctx, module, symbols, narrowed);
                    }
                }
                const AstExpr* bsrc = b->as.let_stmt.value;
                if (bsrc && bsrc->kind == AST_EXPR_UNBOX) bsrc = bsrc->as.unary.operand;
                bool is_call_src = bsrc && (bsrc->kind == AST_EXPR_CALL
                                            || bsrc->kind == AST_EXPR_METHOD_CALL);
                /* `if let x: mod T = holder.value and ready`: the right side
                 * is the whole `and` (a Bool), never the optional, and the C
                 * backend tried to narrow the Bool. `if let` narrows ONE
                 * optional; an extra condition is a nested `if`. */
                bool bool_src = bsrc && bsrc->kind == AST_EXPR_BINARY
                    && bsrc->as.binary.op >= AST_BIN_LT && bsrc->as.binary.op <= AST_BIN_OR;
                if (bool_src) {
                    bool joined = bsrc->as.binary.op == AST_BIN_AND || bsrc->as.binary.op == AST_BIN_OR;
                    diag_error(sema_diag_file(module), (int)b->line, (int)b->column,
                               joined
                                   ? "'if let' narrows one optional, but its right side here is an "
                                     "`and`/`or` condition (a Bool): the whole condition is what it would "
                                     "narrow. Nest the extra condition: `if let x: view T = place { if "
                                     "cond { ... } }`"
                                   : "'if let' narrows an optional, but its right side here is a "
                                     "comparison (a Bool); use a plain `if`");
                    module->had_error = true;
                }
                /* `if let x: view/mod T => list.copyAt(...)` (#644): `copyAt`
                 * returns a COPY (opt T by value); a reference binding cannot
                 * alias it. This is the cross-form the old peephole silently
                 * aliased. `viewAt`/`modAt` return `opt view/mod T` and are
                 * unaffected (they are not List value accessors). */
                /* Plain-call form `copyAt(list, index:)` may not have its
                 * decl_link resolved here, so also match the callee name — after
                 * #643 `copyAt` is defined only on `List`, so it is unambiguous. */
                bool bsrc_is_copy_accessor = sema_is_list_value_accessor(bsrc)
                    || (bsrc && bsrc->kind == AST_EXPR_CALL && bsrc->as.call.callee
                        && bsrc->as.call.callee->kind == AST_EXPR_IDENT
                        && str_eq_cstr(bsrc->as.call.callee->as.ident, "copyAt"));
                if (btr && (btr->is_view || btr->is_mod) && bsrc_is_copy_accessor) {
                    diag_error(sema_diag_file(module), (int)b->line, (int)b->column,
                               "`copyAt` returns a copy; use `viewAt` or `modAt` to alias storage");
                    module->had_error = true;
                }
                if (btr && !(btr->is_view || btr->is_mod) && !bool_src) {
                    // Owned narrowing takes ownership, so its source must be
                    // a PRODUCED optional. From a place it would be a hidden
                    // deep copy of a payload that stays behind — view the
                    // place and copy inside the branch, where the copy is
                    // visible.
                    if (!is_call_src) {
                        diag_error(sema_diag_file(module), (int)b->line, (int)b->column,
                                   "'if let <name>: T = ...' takes ownership, so it needs a call producing "
                                   "'opt T'; narrowing a stored optional copies — bind it as 'view T' and copy "
                                   "inside the branch if a copy is wanted (spec 4.2)");
                        module->had_error = true;
                    } else if (bsrc->kind == AST_EXPR_CALL && bsrc->decl_link
                               && bsrc->decl_link->kind == AST_DECL_FUNC) {
                        const AstFuncDecl* cfd = &bsrc->decl_link->as.func_decl;
                        const AstTypeRef* rt = cfd->returns ? cfd->returns->type : NULL;
                        if (rt && rt->is_opt && (rt->is_view || rt->is_mod)) {
                            diag_error(sema_diag_file(module), (int)b->line, (int)b->column,
                                       "this call returns an optional REFERENCE; narrow it with "
                                       "'if let <name>: view T = ...' (or mod) instead of taking ownership");
                            module->had_error = true;
                        } else if (rt && !rt->is_opt) {
                            diag_error(sema_diag_file(module), (int)b->line, (int)b->column,
                                       "'if let' narrows an optional, but this call does not return 'opt'");
                            module->had_error = true;
                        }
                    }
                } else if (btr && is_call_src && bsrc->kind == AST_EXPR_CALL
                           && bsrc->decl_link && bsrc->decl_link->kind == AST_DECL_FUNC) {
                    // Reference narrowing of a PRODUCED optional is legal only
                    // when the optional holds a reference. A produced owned
                    // optional has no owner a view could lean on — `if` adds a
                    // presence test, not an owner. Take it with `=`.
                    const AstFuncDecl* cfd = &bsrc->decl_link->as.func_decl;
                    const AstTypeRef* rt = cfd->returns ? cfd->returns->type : NULL;
                    if (rt && rt->is_opt && !(rt->is_view || rt->is_mod)) {
                        diag_error(sema_diag_file(module), (int)b->line, (int)b->column,
                                   "this call returns an owned optional; a view/mod binding refuses ownership "
                                   "and nothing else would own the value — take it with "
                                   "'if let <name>: T = ...' (spec 4.2)");
                        module->had_error = true;
                    }
                }
                // #658: aliasing borrow check for `viewAt`/`modAt` bindings.
                // Both return `opt view/mod T` — a raw pointer into the List's
                // backing storage, captured ONCE when the binding is
                // established. A structural mutation of the SAME List inside the
                // live then-branch can reallocate that storage (`add` past
                // capacity -> grow -> realloc), leaving the reference dangling:
                // a silent use-after-free. Reuse the collection-loop borrow
                // check to reject the structural mutators on the aliased List in
                // the then-branch. `copyAt` returns a detached value (no alias)
                // and is exempt; a DIFFERENT List is unaffected.
                const AstExpr* aliased = NULL;
                if (bsrc && bsrc->kind == AST_EXPR_METHOD_CALL
                    && (str_eq_cstr(bsrc->as.method_call.method_name, "viewAt")
                        || str_eq_cstr(bsrc->as.method_call.method_name, "modAt"))) {
                    aliased = bsrc->as.method_call.object;
                } else if (bsrc && bsrc->kind == AST_EXPR_CALL && bsrc->as.call.callee
                           && bsrc->as.call.callee->kind == AST_EXPR_IDENT
                           && (str_eq_cstr(bsrc->as.call.callee->as.ident, "viewAt")
                               || str_eq_cstr(bsrc->as.call.callee->as.ident, "modAt"))
                           && bsrc->as.call.args) {
                    // Plain-call form `viewAt(list, index:)`: the List is the
                    // first positional argument.
                    aliased = bsrc->as.call.args->value;
                }
                // #814: the same rule for a ComponentTable element accessor
                // source, scanning the live then-branch.
                {
                    const AstExpr* aliased_table = sema_table_ref_source(bsrc);
                    if (aliased_table)
                        sema_check_table_ref_borrow(module,
                            stmt->as.if_stmt.then_block ? stmt->as.if_stmt.then_block->first : NULL,
                            aliased_table, b->as.let_stmt.name);
                }
                if (aliased) {
                    for (const AstStmt* s = stmt->as.if_stmt.then_block
                             ? stmt->as.if_stmt.then_block->first : NULL;
                         s; s = s->next) {
                        s_mutation_module = module;
                        bool mutates = sema_stmt_mutates_collection(s, aliased);
                        s_mutation_module = NULL;
                        if (mutates) {
                            const AstExpr* err_expr = s->kind == AST_STMT_EXPR
                                ? s->as.expr_stmt : NULL;
                            int err_line = (int)(err_expr ? err_expr->line : s->line);
                            int err_col = (int)(err_expr ? err_expr->column : s->column);
                            diag_error(sema_diag_file(module), err_line, err_col,
                                       "cannot mutate a List while a `viewAt`/`modAt` binding aliases one of its elements");
                            module->had_error = true;
                        }
                    }
                }
            }
            if (stmt->as.if_stmt.condition) sema_analyze_expr(ctx, module, symbols, stmt->as.if_stmt.condition, true);
            /* `name is not none`, made by the parser: its name is the optional reference, not yet
             * narrowed */
            if (if_let_optional_type && stmt->as.if_stmt.condition
                && stmt->as.if_stmt.condition->kind == AST_EXPR_BINARY
                && stmt->as.if_stmt.condition->as.binary.lhs
                && stmt->as.if_stmt.condition->as.binary.lhs->kind == AST_EXPR_IDENT
                && str_eq(stmt->as.if_stmt.condition->as.binary.lhs->as.ident, stmt->as.if_stmt.binding->as.let_stmt.name))
                stmt->as.if_stmt.condition->as.binary.lhs->resolved_type = if_let_optional_type;
            // #960: a condition that folded to `<literal> is <literal>` (a
            // `typeName(x) is "Int"` guard in a specialization) is decided
            // here, BEFORE the arms are analyzed: only the taken arm is
            // checked and emitted, so per-type code behind such a guard need
            // not type-check for the other types.
            if (!stmt->as.if_stmt.binding) {
                int decided = reflect_constant_condition(stmt->as.if_stmt.condition);
                if (decided >= 0) {
                    AstBlock* keep = decided ? stmt->as.if_stmt.then_block : stmt->as.if_stmt.else_block;
                    if (!keep) { keep = arena_alloc(ctx->ast_arena, sizeof(AstBlock)); keep->first = NULL; }
                    stmt->as.if_stmt.condition = reflect_make_true(ctx, stmt->line, stmt->column);
                    stmt->as.if_stmt.then_block = keep;
                    stmt->as.if_stmt.else_block = NULL;
                }
            }
            if (stmt->as.if_stmt.then_block) {
                /* A taskScope: its spawns may lend views of what lives
                 * outside it, frozen until here (sema_task_scope_*) */
                bool task_scope = stmt->as.if_stmt.is_task_scope && s_task_scope_count < SEMA_MAX_TASK_SCOPES;
                if (stmt->as.if_stmt.is_task_scope && !task_scope) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                               "more than 16 taskScopes inside each other; move the inner ones to a function");
                    module->had_error = true;
                }
                if (task_scope) {
                    SemaTaskScope* scope = &s_task_scopes[s_task_scope_count++];
                    scope->outer_depth = symbols->current_depth;
                    scope->stmt = stmt;
                    scope->lent_count = 0;
                }
                symbol_table_push_scope(symbols);
                AstStmt* s = stmt->as.if_stmt.then_block->first;
                while (s) { sema_analyze_stmt(ctx, module, symbols, s, current_return_type); s = s->next; }
                symbol_table_pop_scope(symbols);
                if (task_scope) {
                    SemaTaskScope* scope = &s_task_scopes[--s_task_scope_count];
                    for (int i = 0; i < scope->lent_count; i++) scope->lent[i]->lent_line = 0;
                }
            }
            /* an `if let` binding is in its success branch only: in the else branch the name is
             * what it was outside (`if let text: view String = text { } else { text is none }`) */
            if (if_let_scope) symbol_table_pop_scope(symbols);
            if (stmt->as.if_stmt.else_block) {
                symbol_table_push_scope(symbols);
                AstStmt* s = stmt->as.if_stmt.else_block->first;
                while (s) { sema_analyze_stmt(ctx, module, symbols, s, current_return_type); s = s->next; }
                symbol_table_pop_scope(symbols);
            }
            break;
        }
        case AST_STMT_LOOP: {
             symbol_table_push_scope(symbols);
             if (stmt->as.loop_stmt.is_range) {
                 AstExpr* collection = stmt->as.loop_stmt.condition;
                 if (collection) sema_analyze_expr(ctx, module, symbols, collection, true);
                 TypeInfo* collection_type = collection ? sema_value_type(ctx, module, symbols, collection, 0) : NULL;
                 if (collection_type) collection->resolved_type = collection_type;
                 if (collection_type && collection_type->kind == TYPE_REF) {
                     collection_type = collection_type->as.ref.base;
                 }
                 bool is_list = sema_struct_template_is(collection_type, "List")
                     && collection_type->as.structure.generic_count == 1;
                 bool is_array = collection_type && collection_type->kind == TYPE_ARRAY;
                 if (!is_list && !is_array) {
                     diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                                "collection loops require a List(T) or Array(T, cap: N) expression");
                     module->had_error = true;
                 } else if (stmt->as.loop_stmt.init
                            && stmt->as.loop_stmt.init->kind == AST_STMT_LET) {
                     AstStmt* binding = stmt->as.loop_stmt.init;
                     TypeInfo* element_type = is_array ? collection_type->as.array.base
                                                       : collection_type->as.structure.generic_args[0];
                     if (!binding->as.let_stmt.type) {
                         diag_error(sema_diag_file(module), (int)binding->line,
                                    (int)binding->column,
                                    "collection loop bindings require an explicit type");
                         module->had_error = true;
                     } else {
                         TypeInfo* binding_type = sema_resolve_type_internal(
                             ctx, module, symbols, binding->as.let_stmt.type);
                         TypeInfo* binding_value_type = binding_type;
                         if (binding_value_type && binding_value_type->kind == TYPE_REF) {
                             binding_value_type = binding_value_type->as.ref.base;
                         }
                         /* `loop let x: opt view T in` a List(opt T): a view of each element, the
                          * optional it is */
                         if (binding_value_type && binding_value_type->kind == TYPE_OPT && binding_value_type->as.opt.base
                             && binding_value_type->as.opt.base->kind == TYPE_REF)
                             binding_value_type = type_get_opt(ctx->type_registry, binding_value_type->as.opt.base->as.ref.base);
                         /* an enum's values may be read as Ints */
                         bool int_of_enum = binding_value_type && element_type
                             && binding_value_type->kind == TYPE_INT && element_type->kind == TYPE_INT
                             && (binding_value_type->as.integer.enum_decl || element_type->as.integer.enum_decl)
                             && binding_value_type->as.integer.bits == element_type->as.integer.bits;
                         if (!int_of_enum && !type_is_same(binding_value_type, element_type)) {
                             diag_error(sema_diag_file(module), (int)binding->line,
                                        (int)binding->column,
                                        "collection loop binding type must match the collection's element type");
                             module->had_error = true;
                         }
                         if (!binding->as.let_stmt.type->is_view && !binding->as.let_stmt.type->is_mod
                             && sema_typeinfo_holds_task(symbols, element_type, 0)) {
                             sema_report_task_copy(module, sema_diag_file(module), binding->line, binding->column,
                                                   binding->as.let_stmt.type, "in a loop (loop over views of them)");
                         }
                         if (binding->as.let_stmt.type->is_mod
                             && collection && collection->resolved_type
                             && collection->resolved_type->kind == TYPE_REF
                             && !collection->resolved_type->as.ref.is_mod) {
                             diag_error(sema_diag_file(module), (int)binding->line,
                                        (int)binding->column,
                                        "a 'mod' collection loop requires mutable collection storage");
                             module->had_error = true;
                         } else if (binding->as.let_stmt.type->is_mod && collection) {
                             // A `let` is frozen (docs/let-is-frozen.md): a
                             // `mod` loop over it would write its elements
                             Str let_root = {0};
                             if (expr_roots_in_let(symbols, collection, &let_root)) {
                                 char path[200]; sema_render_access(collection, path, sizeof path);
                                 char action[320];
                                 snprintf(action, sizeof action, "cannot loop 'mod' over '%s'", path);
                                 sema_report_let_write(module, (int)binding->line, (int)binding->column,
                                                       let_root, action);
                             }
                         }
                         sema_analyze_stmt(ctx, module, symbols, binding,
                                           current_return_type);
                     }
                 }
             } else {
                 if (stmt->as.loop_stmt.init) sema_analyze_stmt(ctx, module, symbols, stmt->as.loop_stmt.init, current_return_type);
                 if (stmt->as.loop_stmt.condition) sema_analyze_expr(ctx, module, symbols, stmt->as.loop_stmt.condition, true);
             }
             if (stmt->as.loop_stmt.increment) sema_analyze_expr(ctx, module, symbols, stmt->as.loop_stmt.increment, true);
             if (stmt->as.loop_stmt.step_target) {
                 /* `i += n` / `i -= n` (docs/loop-step-options.md): it changes the loop's own
                  * variable, a number, so the step is one C assignment in the loop's header */
                 const AstExpr* target = stmt->as.loop_stmt.step_target;
                 const AstStmt* init = stmt->as.loop_stmt.init;
                 bool own = target->kind == AST_EXPR_IDENT && init && init->kind == AST_STMT_LET
                     && str_eq(target->as.ident, init->as.let_stmt.name);
                 bool number = false;
                 if (own && init->as.let_stmt.type && init->as.let_stmt.type->parts
                     && !init->as.let_stmt.type->parts->next) {
                     Str type_name = init->as.let_stmt.type->parts->text;
                     const char* numbers[] = {"Int", "Int8", "Int16", "Int32", "Int64", "UInt8",
                                              "UInt16", "UInt32", "UInt64", "Float", "Float32",
                                              "Float64"};
                     for (size_t n = 0; n < sizeof(numbers) / sizeof(numbers[0]); n++) {
                         if (str_eq_cstr(type_name, numbers[n])) number = true;
                     }
                 }
                 if (!own) {
                     diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                                "a loop's step changes the loop's own variable (i += n)");
                     module->had_error = true;
                 } else if (!number) {
                     diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                                "a loop's step 'i += n' steps a number (Int, Float...); for anything else use 'loop cond { ... }'");
                     module->had_error = true;
                 } else {
                     sema_analyze_expr(ctx, module, symbols, stmt->as.loop_stmt.step_target, true);
                 }
             }
             s_loop_depth++;
             int saved_scope_base = s_task_scope_base;
             if (stmt->as.loop_stmt.is_parallel) s_task_scope_base = s_task_scope_count;
             if (stmt->as.loop_stmt.body) {
                 AstStmt* s = stmt->as.loop_stmt.body->first;
                 while (s) {
                     s_mutation_module = module;
                     bool loop_mutates = stmt->as.loop_stmt.is_range
                         && sema_stmt_mutates_collection(s, stmt->as.loop_stmt.condition);
                     s_mutation_module = NULL;
                     if (loop_mutates) {
                         const AstExpr* error_expr = s->kind == AST_STMT_EXPR
                             ? s->as.expr_stmt : NULL;
                         int error_line = (int)(error_expr ? error_expr->line : s->line);
                         int error_column = (int)(error_expr ? error_expr->column : s->column);
                         diag_error(sema_diag_file(module), error_line, error_column,
                                    "cannot mutate a List while a collection loop borrows its elements");
                         module->had_error = true;
                     }
                     sema_analyze_stmt(ctx, module, symbols, s, current_return_type);
                     s = s->next;
                 }
             }
             s_loop_depth--;
             s_task_scope_base = saved_scope_base;
             if (stmt->as.loop_stmt.is_parallel) sema_check_parallel_loop(ctx, module, stmt);
             symbol_table_pop_scope(symbols);
             break;
        }
        case AST_STMT_BREAK:
        case AST_STMT_CONTINUE:
             if (s_loop_depth == 0) {
                 diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                            s_defer_depth > 0
                                ? (stmt->kind == AST_STMT_BREAK
                                   ? "'break' cannot leave a defer block: it runs when the block around it is left already"
                                   : "'continue' cannot leave a defer block: it runs when the block around it is left already")
                            : stmt->kind == AST_STMT_BREAK
                                ? "'break' is only valid inside a loop"
                                : "'continue' is only valid inside a loop");
                 module->had_error = true;
             }
             break;
        case AST_STMT_MATCH: {
            // `match let name: T = lookup(...)` — the opt-shaped twin of
            // `if let`. The arms match the PAYLOAD and `case none` is the
            // absent arm; validated here, then REWRITTEN into
            //     if let name: T = lookup(...) { match name { <value arms> } }
            //     else { <none arm> }
            // so ownership/drop (#623) and the exhaustiveness rules are the
            // existing ones, and the bound name is naturally in scope in the
            // value arms but not in the `none` arm.
            if (stmt->as.match_stmt.binding) {
                if (!sema_rewrite_match_let(ctx, module, symbols, stmt)) break;
                sema_analyze_stmt(ctx, module, symbols, stmt, current_return_type);
                break;
            }
            if (stmt->as.match_stmt.subject) sema_analyze_expr(ctx, module, symbols, stmt->as.match_stmt.subject, true);
            sema_check_match_subject(module, stmt->as.match_stmt.subject);
            // A plain match's subject cannot be absent, so it never has a
            // `none` arm — the subject's TYPE decides the arm list.
            for (AstMatchCase* mc = stmt->as.match_stmt.cases; mc; mc = mc->next) {
                if (mc->pattern && mc->pattern->kind == AST_EXPR_NONE) {
                    diag_error(sema_diag_file(module), (int)mc->pattern->line, (int)mc->pattern->column,
                        "a plain 'match' has no 'case none': its subject cannot be absent "
                        "(use 'match let name: T = <opt>' to unwrap and match in one statement)");
                    module->had_error = true;
                }
            }
            bool has_default = false;
            const AstDecl* enum_decl = NULL;
            Str enum_name = {0};
            for (AstMatchCase* mc = stmt->as.match_stmt.cases; mc; mc = mc->next) {
                if (!mc->pattern) { has_default = true; }
                else {
                    sema_analyze_expr(ctx, module, symbols, mc->pattern, true);
                    // Analyze every or-pattern too (`case A, B, C`).
                    for (AstCasePattern* op = mc->or_patterns; op; op = op->next)
                        sema_analyze_expr(ctx, module, symbols, op->expr, true);
                    if (!enum_decl && mc->pattern->kind == AST_EXPR_MEMBER &&
                        mc->pattern->as.member.object->kind == AST_EXPR_IDENT) {
                        Str obj_name = mc->pattern->as.member.object->as.ident;
                        Symbol* sym = symbol_table_lookup(symbols, obj_name);
                        if (sym && sym->decl && sym->decl->kind == AST_DECL_ENUM) {
                            enum_decl = sym->decl;
                            enum_name = obj_name;
                        }
                    }
                }
                if (mc->block) {
                    symbol_table_push_scope(symbols);
                    AstStmt* s = mc->block->first;
                    while (s) { sema_analyze_stmt(ctx, module, symbols, s, current_return_type); s = s->next; }
                    symbol_table_pop_scope(symbols);
                }
            }
            // The `default` rule is chosen by the subject's value space
            // (docs/match-and-sum-types.md §"default: the subject's type
            // decides"). A CLOSED set (enum / Bool) forbids `default` and must
            // name every case; an OPEN set (Int / String) requires one, since
            // no finite list of cases is exhaustive.
            if (enum_decl) {
                if (has_default) {
                    // Flipping the old escape hatch: a `default` on an enum
                    // would silently swallow a newly added variant, which is
                    // exactly the review-forcing property we want to keep.
                    char buffer[256];
                    snprintf(buffer, sizeof(buffer),
                        "match on enum '%.*s' must not use a 'default' arm; "
                        "name every variant (remove 'default' and add the missing case%s)",
                        (int)enum_name.len, enum_name.data,
                        "s, or group them with an or-pattern");
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column, buffer);
                    module->had_error = true;
                } else {
                    for (AstEnumMember* em = enum_decl->as.enum_decl.members; em; em = em->next) {
                        bool covered = false;
                        for (AstMatchCase* mc = stmt->as.match_stmt.cases; mc && !covered; mc = mc->next) {
                            if (sema_pattern_names_member(mc->pattern, enum_name, em->name)) { covered = true; break; }
                            for (AstCasePattern* op = mc->or_patterns; op; op = op->next)
                                if (sema_pattern_names_member(op->expr, enum_name, em->name)) { covered = true; break; }
                        }
                        if (!covered) {
                            char buffer[256];
                            snprintf(buffer, sizeof(buffer),
                                "non-exhaustive match on enum '%.*s': missing case '%.*s.%.*s' (add it)",
                                (int)enum_name.len, enum_name.data,
                                (int)enum_name.len, enum_name.data,
                                (int)em->name.len, em->name.data);
                            diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column, buffer);
                            module->had_error = true;
                            break;
                        }
                    }
                }
            } else {
                // Non-enum subject: an open value space (Int/String) requires a
                // `default`; Bool is a closed 2-state set and forbids one.
                TypeInfo* subj = stmt->as.match_stmt.subject
                    ? stmt->as.match_stmt.subject->resolved_type : NULL;
                if (subj && subj->kind == TYPE_REF) subj = subj->as.ref.base;
                bool is_open = subj && (subj->kind == TYPE_INT || subj->kind == TYPE_STRING);
                bool is_bool = subj && subj->kind == TYPE_BOOL;
                if (is_open && !has_default) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                        subj->kind == TYPE_STRING
                            ? "match on String requires a 'default' arm (its value space is open-ended)"
                            : "match on Int requires a 'default' arm (its value space is open-ended)");
                    module->had_error = true;
                } else if (is_bool && has_default) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                        "match on Bool must not use a 'default' arm; handle 'case true' and 'case false'");
                    module->had_error = true;
                }
            }
            break;
        }
        case AST_STMT_ASSIGN: {
            sema_analyze_expr(ctx, module, symbols, stmt->as.assign_stmt.target, true);
            sema_analyze_expr(ctx, module, symbols, stmt->as.assign_stmt.value, true);
            // The `let x: T = f()` rule for an assignment too: a value place
            // cannot take a reference-returning call (`pose = componentView(...)`
            // used to reach the C compiler as a pointer assigned to a struct).
            // A `mod` parameter or alias on the left is a place as well (`=`
            // copies into what it points at), so it is held to the same rule
            // (`out = componentView(...)` reached C as `*out = <pointer>`).
            {
                const TypeInfo* target_type = stmt->as.assign_stmt.target->resolved_type;
                const AstExpr* value = stmt->as.assign_stmt.value;
                if (target_type && value
                    && (value->kind == AST_EXPR_CALL || value->kind == AST_EXPR_METHOD_CALL)
                    && sema_call_returns_reference(module, value)) {
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
                               "this call returns a reference; copying what it refers to must be spelled out: "
                               "write 'copy' before the call, or bind it first ('let source: view T = ...') "
                               "and copy from the named binding");
                    module->had_error = true;
                }
            }
            if (stmt->as.assign_stmt.target->resolved_type) ensure_type_match(ctx, stmt->as.assign_stmt.target->resolved_type, &stmt->as.assign_stmt.value);
            if (sema_expr_copies_place(stmt->as.assign_stmt.value)
                && sema_typeinfo_holds_task(symbols, stmt->as.assign_stmt.target->resolved_type, 0)) {
                sema_report_task_copy(module, sema_diag_file(module), stmt->line, stmt->column, NULL,
                                      "into another place");
            }
            // View restriction checks
            if (stmt->as.assign_stmt.target->kind == AST_EXPR_IDENT) {
                // Rebinding the local itself: legal only for `var`.
                Symbol* sym = symbol_table_lookup(symbols, stmt->as.assign_stmt.target->as.ident);
                // ASSIGNING THROUGH A `mod` ALIAS IS NOT REBINDING IT.
                //
                // Spec 2.2: "Copying through a mod alias using `=` is legal and
                // modifies the underlying target", and its example binds with
                // `let`. What `let` forbids is REBINDING the name, which
                // bind-once already forbids for every alias regardless. So a
                // `let`-bound `mod` alias may be written through; the write
                // lands in the aliased storage, not in the binding.
                bool is_mod_alias = sym && sym->type
                    && ((sym->type->kind == TYPE_REF && sym->type->as.ref.is_mod)
                        || (sym->type->kind == TYPE_OPT && sym->type->as.opt.base
                            && sym->type->as.opt.base->kind == TYPE_REF
                            && sym->type->as.opt.base->as.ref.is_mod));
                if (sym && sym->lent_line > 0) {
                    s_let_root_lent_line = sym->lent_line;
                    char action[200];
                    snprintf(action, sizeof action, "cannot reassign '%.*s'",
                             (int)stmt->as.assign_stmt.target->as.ident.len, stmt->as.assign_stmt.target->as.ident.data);
                    sema_report_let_write(module, (int)stmt->line, (int)stmt->column,
                                          stmt->as.assign_stmt.target->as.ident, action);
                } else if (sym && sym->is_immutable && !is_mod_alias) {
                    char buffer[200];
                    int nl = (int)stmt->as.assign_stmt.target->as.ident.len;
                    const char* nm = stmt->as.assign_stmt.target->as.ident.data;
                    bool is_view_alias = sym->type && sym->type->kind == TYPE_REF
                                         && !sym->type->as.ref.is_mod;
                    if (sym->bind_kind == BIND_CONST) {
                        snprintf(buffer, sizeof(buffer), "cannot assign to constant '%.*s'", nl, nm);
                    } else if (is_view_alias && sym->bind_kind == BIND_READONLY_REF) {
                        snprintf(buffer, sizeof(buffer), "cannot assign to read-only view parameter '%.*s'; declare it 'mod' to allow writes", nl, nm);
                    } else if (is_view_alias) {
                        // Suggesting `var` here would be a second error:
                        // aliases are bind-once. The problem is the VIEW.
                        snprintf(buffer, sizeof(buffer), "cannot assign through read-only view '%.*s'; bind with 'mod' to write through an alias", nl, nm);
                    } else if (sym->bind_kind == BIND_LET) {
                        snprintf(buffer, sizeof(buffer), "cannot reassign immutable 'let' binding '%.*s'; declare it with 'var' to allow reassignment", nl, nm);
                    } else {
                        snprintf(buffer, sizeof(buffer), "cannot assign to read-only view identifier '%.*s'", nl, nm);
                    }
                    // Report the ENCLOSING function's file, not module->file_path:
                    // sibling files merge into one AstModule that remembers only
                    // one path, so a statement in a non-recorded file would be
                    // blamed on the wrong file (#221). s_current_decl_origin
                    // tracks the file the current function was parsed from.
                    diag_error(sema_diag_file(module),
                               (int)stmt->line, (int)stmt->column, buffer);
                    module->had_error = true;
                }
            } else if (stmt->as.assign_stmt.target->kind == AST_EXPR_MEMBER
                       || stmt->as.assign_stmt.target->kind == AST_EXPR_INDEX) {
                // Mutating a FIELD or element. Two read-only shapes forbid it:
                //   - a view PARAM (bind_kind BIND_READONLY_REF), and
                //   - a view BINDING (`let v: view T => x`), whose bind_kind is
                //     BIND_LET but whose TYPE is a non-mod reference. The old
                //     check only knew the first, so writes through a view
                //     binding compiled and mutated the original (#459).
                // Walk nested access (a.b.c, a[i].b) to the base name; the
                // read-only property belongs to the base.
                const AstExpr* base = stmt->as.assign_stmt.target;
                while (base && (base->kind == AST_EXPR_MEMBER || base->kind == AST_EXPR_INDEX)) {
                    base = (base->kind == AST_EXPR_MEMBER) ? base->as.member.object
                                                           : base->as.index.target;
                }
                Symbol* sym = (base && base->kind == AST_EXPR_IDENT)
                              ? symbol_table_lookup(symbols, base->as.ident) : NULL;
                bool is_view_binding = sym && sym->type
                    && ((sym->type->kind == TYPE_REF && !sym->type->as.ref.is_mod)
                        || (sym->type->kind == TYPE_OPT && sym->type->as.opt.base
                            && sym->type->as.opt.base->kind == TYPE_REF
                            && !sym->type->as.opt.base->as.ref.is_mod));
                if (sym && ((sym->is_immutable && sym->bind_kind == BIND_READONLY_REF)
                            || is_view_binding)) {
                    char buffer[160];
                    snprintf(buffer, sizeof(buffer), "cannot mutate through read-only view '%.*s'",
                        (int)base->as.ident.len, base->as.ident.data);
                    diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column, buffer);
                    module->had_error = true;
                }
                Str let_root = {0};
                if (expr_roots_in_let(symbols, stmt->as.assign_stmt.target, &let_root))
                {
                    char path[200]; sema_render_access(stmt->as.assign_stmt.target, path, sizeof path);
                    char action[260]; snprintf(action, sizeof action, "cannot modify '%s'", path);
                    sema_report_let_write(module, (int)stmt->line, (int)stmt->column, let_root, action);
                }
            }
            break;
        }
        case AST_STMT_UNSAFE: {
            symbol_table_push_scope(symbols);
            s_unsafe_depth++;
            for (AstStmt* inner = stmt->as.unsafe_stmt.block
                     ? stmt->as.unsafe_stmt.block->first : NULL;
                 inner; inner = inner->next) {
                sema_analyze_stmt(ctx, module, symbols, inner, current_return_type);
            }
            s_unsafe_depth--;
            symbol_table_pop_scope(symbols);
            break;
        }
        case AST_STMT_DEFER: {
            /* It runs at the end of the block it is in: it sees what is bound
             * before it, and has no loop or taskScope around it. */
            int saved_loop = s_loop_depth, saved_base = s_task_scope_base;
            s_loop_depth = 0;
            s_task_scope_base = s_task_scope_count;
            s_defer_depth++;
            symbol_table_push_scope(symbols);
            for (AstStmt* inner = stmt->as.defer_stmt.block ? stmt->as.defer_stmt.block->first : NULL; inner;
                 inner = inner->next)
                sema_analyze_stmt(ctx, module, symbols, inner, current_return_type);
            symbol_table_pop_scope(symbols);
            s_defer_depth--;
            s_task_scope_base = saved_base;
            s_loop_depth = saved_loop;
            break;
        }
        default: break;
    }

}

/* Distinct numeric types never convert implicitly — see
 * docs/primitive-types.md. `Float` and `Float32` are the SAME type so they
 * are not a conversion; `Float`(f32) and `Float64` are different types and
 * require an explicit `as`. */
// The fully-resolved scalar kinds a value can be checked against by kind alone
// (#959): the numerics plus Bool, String and Char.
static bool sema_is_scalar_kind(TypeKind k) {
    return k == TYPE_INT || k == TYPE_FLOAT || k == TYPE_FLOAT64
        || k == TYPE_BOOL || k == TYPE_STRING || k == TYPE_CHAR;
}

static const char* sema_scalar_name(TypeKind k) {
    switch (k) {
        case TYPE_INT: return "Int";
        case TYPE_FLOAT: return "Float";
        case TYPE_FLOAT64: return "Float64";
        case TYPE_BOOL: return "Bool";
        case TYPE_STRING: return "String";
        case TYPE_CHAR: return "Char";
        default: return "value";
    }
}

static bool sema_is_numeric_kind(TypeKind k) {
    return k == TYPE_INT || k == TYPE_FLOAT || k == TYPE_FLOAT64;
}

// True if the type ref names an enum declaration. Enums have no dedicated
// TypeKind (they resolve to Void in sema), so they are recognized by the written
// type name resolving to an AST_DECL_ENUM symbol.
// Does the program declare a plain function of this name? A user definition
// WINS over an intrinsic of the same spelling (nothing declares `equals`
// today; this keeps the name from being permanently reserved).
static bool sema_module_declares_func(const AstModule* module, const char* name) {
    for (const AstDecl* d = module ? module->decls : NULL; d; d = d->next)
        if (d->kind == AST_DECL_FUNC && str_eq_cstr(d->as.func_decl.name, name)) return true;
    return false;
}

// `match let` -> `if let { match } else { }` (#11773361). Validates the two
// rules that are the construct's own — the subject must be an `opt`, and the
// `none` arm is REQUIRED — then rewrites `stmt` IN PLACE. Everything else (a
// missing enum member, a stray `default` on an enum, a required `default` on
// an Int/String) is the inner match's existing check, and `default` therefore
// cannot cover `none`: the none arm is lifted out before that check runs.
// Returns false when it reported an error and the statement is unusable.
static bool sema_rewrite_match_let(CompilerContext* ctx, AstModule* module,
                                   SymbolTable* symbols, AstStmt* stmt) {
    AstStmt* bind = stmt->as.match_stmt.binding;
    AstExpr* subject = bind->as.let_stmt.value;
    /* (a generic function's template: rewritten before it is analyzed, as
     * written, so its instances and its C have the `if let`) */
    if (symbols) sema_analyze_expr(ctx, module, symbols, subject, true);

    // The `let` IS the unwrap, so the subject must be an opt.
    TypeInfo* st = symbols ? subject->resolved_type : NULL;
    if (st && st->kind == TYPE_REF) st = st->as.ref.base;
    if (st && st->kind != TYPE_OPT && st->kind != TYPE_GENERIC_PARAM) {
        diag_error(sema_diag_file(module), (int)subject->line, (int)subject->column,
            "the subject is not an opt; use 'match'");
        module->had_error = true;
        return false;
    }

    // Split the arms: the `none` arm is the else block, the rest stay.
    AstMatchCase* value_head = NULL; AstMatchCase* value_tail = NULL;
    AstBlock* none_block = NULL;
    size_t none_line = 0, none_column = 0;
    for (AstMatchCase* mc = stmt->as.match_stmt.cases; mc; ) {
        AstMatchCase* next = mc->next;
        bool is_none = mc->pattern && mc->pattern->kind == AST_EXPR_NONE && !mc->or_patterns;
        if (is_none) {
            if (none_block) {
                diag_error(sema_diag_file(module), (int)mc->pattern->line, (int)mc->pattern->column,
                    "'match let' already has a 'case none' arm");
                module->had_error = true;
            }
            none_block = mc->block;
            none_line = mc->pattern->line; none_column = mc->pattern->column;
        } else {
            mc->next = NULL;
            if (!value_tail) value_head = mc; else value_tail->next = mc;
            value_tail = mc;
        }
        mc = next;
    }
    (void)none_line; (void)none_column;
    if (!none_block) {
        diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
            "'match let' requires a 'case none' arm: the subject is an opt, so its absence "
            "is a case a reader must see (add 'case none { }')");
        module->had_error = true;
        return false;
    }
    if (!value_head) {
        diag_error(sema_diag_file(module), (int)stmt->line, (int)stmt->column,
            "'match let' needs at least one value arm besides 'case none'");
        module->had_error = true;
        return false;
    }

    // The inner `match <name> { <value arms> }`.
    AstStmt* inner = arena_alloc(ctx->ast_arena, sizeof(AstStmt));
    memset(inner, 0, sizeof *inner);
    inner->kind = AST_STMT_MATCH;
    inner->line = stmt->line; inner->column = stmt->column;
    AstExpr* name_ref = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    memset(name_ref, 0, sizeof *name_ref);
    name_ref->kind = AST_EXPR_IDENT;
    name_ref->as.ident = bind->as.let_stmt.name;
    name_ref->line = stmt->line; name_ref->column = stmt->column;
    inner->as.match_stmt.subject = name_ref;
    inner->as.match_stmt.cases = value_head;
    inner->as.match_stmt.binding = NULL;

    AstBlock* then_block = arena_alloc(ctx->ast_arena, sizeof(AstBlock));
    memset(then_block, 0, sizeof *then_block);
    then_block->first = inner;

    // Become the `if let`. A reference binding keeps the `name is not none`
    // test the parser builds for `if let`; an owned binding leaves the
    // condition NULL and the backend tests the optional it materializes.
    AstStmt* saved_next = stmt->next;
    size_t line = stmt->line, column = stmt->column;
    memset(&stmt->as, 0, sizeof stmt->as);
    stmt->kind = AST_STMT_IF;
    stmt->line = line; stmt->column = column;
    stmt->next = saved_next;
    stmt->as.if_stmt.binding = bind;
    stmt->as.if_stmt.then_block = then_block;
    stmt->as.if_stmt.else_block = none_block;
    stmt->as.if_stmt.condition = NULL;
    if (bind->as.let_stmt.is_bind) {
        AstExpr* lhs = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
        memset(lhs, 0, sizeof *lhs);
        lhs->kind = AST_EXPR_IDENT; lhs->as.ident = bind->as.let_stmt.name;
        lhs->line = line; lhs->column = column;
        AstExpr* rhs = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
        memset(rhs, 0, sizeof *rhs);
        rhs->kind = AST_EXPR_NONE; rhs->line = line; rhs->column = column;
        AstExpr* cond = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
        memset(cond, 0, sizeof *cond);
        cond->kind = AST_EXPR_BINARY; cond->as.binary.op = AST_BIN_NEQ;
        cond->as.binary.lhs = lhs; cond->as.binary.rhs = rhs;
        cond->line = line; cond->column = column;
        stmt->as.if_stmt.condition = cond;
    }
    return true;
}

/* Every well-formed `match let` of a generic function's body becomes its `if let`
 * (sema_rewrite_match_let); one with a wrong arm is left for its instances to report */
static void sema_rewrite_template_match_lets(CompilerContext* ctx, AstModule* module, AstBlock* block) {
    for (AstStmt* s = block ? block->first : NULL; s; s = s->next) {
        switch (s->kind) {
            case AST_STMT_MATCH: {
                for (AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next)
                    sema_rewrite_template_match_lets(ctx, module, c->block);
                if (!s->as.match_stmt.binding) break;
                int nones = 0, values = 0;
                for (AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next) {
                    if (c->pattern && c->pattern->kind == AST_EXPR_NONE && !c->or_patterns) nones++;
                    else values++;
                }
                if (nones == 1 && values > 0) sema_rewrite_match_let(ctx, module, NULL, s);
                break;
            }
            case AST_STMT_IF:
                sema_rewrite_template_match_lets(ctx, module, s->as.if_stmt.then_block);
                sema_rewrite_template_match_lets(ctx, module, s->as.if_stmt.else_block);
                break;
            case AST_STMT_LOOP: sema_rewrite_template_match_lets(ctx, module, s->as.loop_stmt.body); break;
            case AST_STMT_DEFER: sema_rewrite_template_match_lets(ctx, module, s->as.defer_stmt.block); break;
            case AST_STMT_UNSAFE: sema_rewrite_template_match_lets(ctx, module, s->as.unsafe_stmt.block); break;
            default: break;
        }
    }
}

static bool sema_typeref_is_enum(SymbolTable* symbols, const AstTypeRef* tr) {
    if (!tr || !tr->parts || tr->parts->text.len == 0) return false;
    Symbol* sym = symbol_table_lookup(symbols, tr->parts->text);
    return sym && sym->decl && sym->decl->kind == AST_DECL_ENUM;
}

/* An unsuffixed literal is not a typed runtime value being converted — the
 * compiler materializes it directly in the destination type, so
 * `let x: Float64 = 1.5` needs no cast. Only already-typed values do. */
static bool sema_is_numeric_literal(const AstExpr* e) {
    if (!e) return false;
    if (e->kind == AST_EXPR_FLOAT || e->kind == AST_EXPR_INTEGER) return true;
    /* -1.5 and +1.5 are still literals. */
    if (e->kind == AST_EXPR_UNARY && e->as.unary.op == AST_UNARY_NEG) {
        return sema_is_numeric_literal(e->as.unary.operand);
    }
    /* Constant-folded literal arithmetic stays literal (1.0 / 3.0). */
    if (e->kind == AST_EXPR_BINARY) {
        return sema_is_numeric_literal(e->as.binary.lhs) &&
               sema_is_numeric_literal(e->as.binary.rhs);
    }
    return false;
}

/* An integer literal takes the type its context gives it (a binding, a
 * parameter, the typed side of an operator) — but only when its value FITS.
 * `let big: UInt8 = 300` used to compile and wrap to 44, `let n: UInt64 = -1`
 * to 18446744073709551615. A direct literal or a negated one is checked here
 * against the width and signedness of `want`; a literal that does not fit is
 * an error naming the value, the type and its range. Reports and returns
 * false on a misfit. */
static bool sema_int_literal_value(const AstExpr* e, bool* negative, unsigned long long* magnitude,
                                   bool* past_uint64, Str* text_out) {
    *negative = false;
    *past_uint64 = false;
    while (e && e->kind == AST_EXPR_UNARY && e->as.unary.op == AST_UNARY_NEG) {
        *negative = !*negative;
        e = e->as.unary.operand;
    }
    if (!e || e->kind != AST_EXPR_INTEGER) return false;
    Str text = e->as.integer;
    *text_out = text;
    char digits[80]; size_t n = 0;
    for (size_t i = 0; i < text.len && n + 1 < sizeof digits; i++)
        if (text.data[i] != '_') digits[n++] = text.data[i];
    digits[n] = '\0';
    int base = 10;
    const char* start = digits;
    if (n > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X')) { base = 16; start += 2; }
    else if (n > 2 && digits[0] == '0' && (digits[1] == 'b' || digits[1] == 'B')) { base = 2; start += 2; }
    errno = 0;
    char* end = NULL;
    unsigned long long value = strtoull(start, &end, base);
    if (errno == ERANGE) *past_uint64 = true;  /* past UInt64: certainly does not fit */
    if (end == start) return false;
    *magnitude = value;
    return true;
}

static bool sema_check_int_literal_fits(const AstExpr* e, const TypeInfo* want) {
    if (!want || want->kind != TYPE_INT) return true;
    bool negative = false;
    unsigned long long magnitude = 0;
    bool past_uint64 = false;
    Str text = {0};
    if (!sema_int_literal_value(e, &negative, &magnitude, &past_uint64, &text)) return true;
    int bits = want->as.integer.bits;
    bool is_unsigned = want->as.integer.is_unsigned;
    if (bits <= 0 || bits > 64) return true;
    unsigned long long unsigned_max = bits == 64 ? ~0ULL : ((1ULL << bits) - 1ULL);
    unsigned long long signed_max = (1ULL << (bits - 1)) - 1ULL;
    bool fits;
    if (past_uint64) fits = false;
    else if (is_unsigned) fits = !negative || magnitude == 0 ? magnitude <= unsigned_max : false;
    else fits = negative ? magnitude <= signed_max + 1ULL : magnitude <= signed_max;
    if (fits) return true;
    char type_name[16];
    snprintf(type_name, sizeof type_name, "%s%s%d", is_unsigned ? "UInt" : "Int", "", bits);
    if (!is_unsigned && bits == 64) snprintf(type_name, sizeof type_name, "Int");
    char range[64];
    if (is_unsigned) snprintf(range, sizeof range, "0 to %llu", unsigned_max);
    else snprintf(range, sizeof range, "-%llu to %llu", signed_max + 1ULL, signed_max);
    char message[200];
    snprintf(message, sizeof message, "%s%.*s does not fit %s (%s)",
             negative ? "-" : "", (int)text.len, text.data, type_name, range);
    const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
    diag_error(err_file, (int)e->line, (int)e->column, message);
    if (s_current_module) s_current_module->had_error = true;
    return false;
}

/* A numeric literal already takes the type its context gives it (a binding, a
 * parameter, a field, a list element, the typed operand of arithmetic), so
 * `0 as UInt64` there is noise: one spelling, like `-1` over `0 - 1`. A cast
 * to exactly the context's type is an error (decision 2026-10-13:
 * an error, not a warning — warnings pile up). A cast that converts, or a
 * literal cast where no context gives the literal a type, stays legal. An
 * integer literal can take any numeric type; a float literal only a float
 * type, so `1.5 as Int` is a real conversion. */
static bool sema_check_redundant_literal_cast(const AstExpr* e, const TypeInfo* context) {
    if (!e || e->kind != AST_EXPR_CAST || !context || !e->resolved_type) return true;
    if (!sema_is_numeric_kind(context->kind)) return true;
    const AstExpr* literal = e->as.cast.operand;
    while (literal && literal->kind == AST_EXPR_UNARY && literal->as.unary.op == AST_UNARY_NEG)
        literal = literal->as.unary.operand;
    if (!literal || (literal->kind != AST_EXPR_INTEGER && literal->kind != AST_EXPR_FLOAT)) return true;
    if (e->resolved_type != context) return true;
    if (literal->kind == AST_EXPR_FLOAT && context->kind != TYPE_FLOAT && context->kind != TYPE_FLOAT64)
        return true;
    Str written = (e->as.cast.target && e->as.cast.target->parts) ? e->as.cast.target->parts->text
                                                                  : context->name;
    const char* article = (written.len > 0 && written.data[0] == 'I') ? "an" : "a";
    char message[200];
    snprintf(message, sizeof message, "the literal already is %s %.*s here; drop `as %.*s`",
             article, (int)written.len, written.data, (int)written.len, written.data);
    const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
    diag_error(err_file, (int)e->line, (int)e->column, message);
    if (s_current_module) s_current_module->had_error = true;
    return false;
}

static void sema_check_literal_part(TypeInfo* want, AstExpr* value, const char* errFile);
static TypeInfo* sema_strip_ref(TypeInfo* t);
/* Every element of a `{ ... }` / `List(T) { ... }` literal is a value of the
 * list's element type. */
static void sema_check_collection_literal(const AstExpr* e, const TypeInfo* list_type) {
    if (!e || e->kind != AST_EXPR_COLLECTION_LITERAL || !list_type) return;
    if (list_type->kind != TYPE_STRUCT && list_type->kind != TYPE_GENERIC_INST) return;
    if (list_type->as.structure.generic_count != 1 || !list_type->as.structure.generic_args) return;
    if (list_type->name.len < 4 || memcmp(list_type->name.data, "List", 4) != 0) return;
    for (const AstCollectionElement* el = e->as.collection.elements; el; el = el->next) {
        /* a place in a list literal is copied, and a Task has no copy */
        if (el->value && sema_expr_copies_place(el->value) && s_lifecycle_symbols && s_current_module
            && sema_typeinfo_holds_task(s_lifecycle_symbols, el->value->resolved_type, 0)) {
            sema_report_task_copy(s_current_module,
                                  s_current_decl_origin ? s_current_decl_origin : s_current_module->file_path,
                                  el->value->line, el->value->column, NULL,
                                  "into a list literal (write 'own <expr>')");
            continue;
        }
        if (el->value)
            sema_check_literal_part(list_type->as.structure.generic_args[0], el->value,
                                    s_current_decl_origin ? s_current_decl_origin
                                    : (s_current_module ? s_current_module->file_path : NULL));
    }
}

/* An untyped `{ ... }` with no field names takes its type from where it goes: a
 * List's elements, or, when it is empty, a struct (a map, a generic struct) with
 * its default fields. Anywhere else the code generator dropped what was in it
 * (`let n: Int = { 3 }` was 0), or built a List the C compiler refused. */
static void sema_check_untyped_collection(const AstExpr* e, TypeInfo* expected) {
    if (!e || e->kind != AST_EXPR_COLLECTION_LITERAL || e->as.collection.type) return;
    TypeInfo* want = sema_strip_ref(expected);
    if (!want) return;
    bool has_elements = e->as.collection.elements != NULL;
    char message[320];
    if (want->kind == TYPE_OPT) {
        snprintf(message, sizeof message,
                 "'{ }' for an optional does not say which value it is: write the type, as in `List(Int) { ... }`, or `none`");
    } else if (want->kind == TYPE_STRUCT || want->kind == TYPE_GENERIC_INST) {
        AstDecl* decl = want->as.structure.decl;
        if (!decl || decl->kind != AST_DECL_TYPE) return;
        Str name = decl->as.type_decl.name;
        if (str_eq_cstr(name, "List")) {
            sema_check_collection_literal(e, want);
            return;
        }
        if (!has_elements || str_eq_cstr(name, "Array") || str_eq_cstr(name, "Buffer")) return;
        if (str_eq_cstr(name, "StringMap") || str_eq_cstr(name, "IntMap")) {
            snprintf(message, sizeof message,
                     "a '{ }' literal with elements is a List, but the type here is %.*s: start with `{ }` and `set` each key",
                     (int)name.len, name.data);
        } else {
            snprintf(message, sizeof message,
                     "a '{ }' literal with elements is a List, but the type here is %.*s: name its fields, as in `{ field: value }`",
                     (int)name.len, name.data);
        }
    } else if (sema_is_scalar_kind(want->kind) || want->kind == TYPE_TASK) {
        snprintf(message, sizeof message, "a '{ }' literal is a List or a struct, and neither is wanted here");
    } else {
        return;
    }
    diag_error(s_current_decl_origin ? s_current_decl_origin : (s_current_module ? s_current_module->file_path : NULL),
               (int)e->line, (int)e->column, message);
    if (s_current_module) s_current_module->had_error = true;
}

/* See through `view T` / `mod T` for the numeric-conversion check.
 *
 * A reference-mode parameter's TypeInfo is TYPE_REF wrapping the numeric
 * type, so a check that looked only at the outer kind silently skipped every
 * value arriving as `view Float64` / `mod Float64` — which is exactly how
 * four epoch timestamps ended up narrowed into `Float` fields in the mobile
 * UI (#407). Reading through a reference does not change the value's type,
 * so neither should the rule. */
static TypeInfo* sema_strip_ref(TypeInfo* t) {
    while (t && t->kind == TYPE_REF && t->as.ref.base) t = t->as.ref.base;
    return t;
}

static const char* sema_numeric_name(TypeKind k) {
    switch (k) {
        case TYPE_INT: return "Int";
        case TYPE_FLOAT: return "Float";
        case TYPE_FLOAT64: return "Float64";
        default: return "?";
    }
}

// A List value-accessor call — `list.at(index:)` / `list.get(index:)` — that
// yields `opt T`. Unlike the reference accessors (viewAt/modAt), these copy the
// element out, so a non-optional binding would silently unwrap. Detected
// STRUCTURALLY (method name + List receiver), because generic List method calls
// are not resolved to `opt T` in sema — the C backend resolves them — so the
// call node's own resolved_type is often null and never reaches the TYPE_OPT
// branch in ensure_type_match.
static bool sema_is_list_value_accessor(const AstExpr* expr) {
    if (!expr) return false;
    if (expr->kind == AST_EXPR_METHOD_CALL) {
        Str method = expr->as.method_call.method_name;
        if (!str_eq_cstr(method, "copyAt")) return false;
        if (!expr->as.method_call.object) return false;
        TypeInfo* receiver = expr->as.method_call.object->resolved_type;
        while (receiver && (receiver->kind == TYPE_REF || receiver->kind == TYPE_OPT)) {
            receiver = receiver->kind == TYPE_REF ? receiver->as.ref.base
                                                  : receiver->as.opt.base;
        }
        return sema_struct_template_is(receiver, "List");
    }
    if (expr->kind == AST_EXPR_CALL && expr->decl_link
        && expr->decl_link->kind == AST_DECL_FUNC) {
        const AstFuncDecl* function = &expr->decl_link->as.func_decl;
        if (!str_eq_cstr(function->name, "copyAt"))
            return false;
        // The receiver is the first non-type param; core.rae accessors lead
        // with `T: type`, so skip that to reach `this: view List(T)`.
        const AstParam* receiver = function->params;
        if (receiver && receiver->type
            && str_eq_cstr(get_base_type_name(receiver->type), "type")) {
            receiver = receiver->next;
        }
        return receiver && receiver->type
            && str_eq_cstr(get_base_type_name(receiver->type), "List");
    }
    return false;
}


// ===== #880: constructors by name — `create(...)` resolved by the expected type
//
// A constructor of T is any function named `create` returning T or opt T. A
// bare `create(...)` is resolved by the type of the position it sits in, in
// exactly the positions an untyped struct literal is legal (binding, argument,
// literal field, ret); `T.create(...)` names the type explicitly. The call is
// left PENDING by the ordinary call analysis (decl_link NULL) and bound here
// once the expected type is known (docs/constructors-and-destructors.md §3).

static bool sema_is_pending_create(const AstExpr* e) {
    return e && e->kind == AST_EXPR_CALL && !e->decl_link && e->as.call.callee
        && e->as.call.callee->kind == AST_EXPR_IDENT
        && str_eq_cstr(e->as.call.callee->as.ident, "create");
}

/* An AstTypeRef naming `t` (a struct or generic instance), generic args included. */
AstTypeRef* sema_type_ref_of(CompilerContext* ctx, TypeInfo* t) {
    /* an optional is written as its payload's type with `opt`: it has no name,
     * and a List(opt Int) given to a `view T` became a List of nothing */
    /* an optional reference (`opt view T`): T with both marks */
    if (t->kind == TYPE_OPT && t->as.opt.base && t->as.opt.base->kind == TYPE_REF && t->as.opt.base->as.ref.base) {
        AstTypeRef* payload = sema_type_ref_of(ctx, t->as.opt.base->as.ref.base);
        payload->is_opt = true;
        payload->is_mod = t->as.opt.base->as.ref.is_mod;
        payload->is_view = !t->as.opt.base->as.ref.is_mod;
        payload->resolved_type = t;
        return payload;
    }
    if (t->kind == TYPE_OPT && t->as.opt.base) {
        AstTypeRef* payload = sema_type_ref_of(ctx, t->as.opt.base);
        payload->is_opt = true;
        payload->resolved_type = t;
        return payload;
    }
    AstTypeRef* tr = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
    memset(tr, 0, sizeof(*tr));
    tr->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(tr->parts, 0, sizeof(*tr->parts));
    tr->parts->text = t->name;
    /* A fixed-width integer's TypeInfo is named as in C (`uint8_t`), which is no
     * Rae type: a List(UInt8) given to a `view T` became a List of nothing */
    if (t->kind == TYPE_INT && (t->as.integer.bits != 64 || t->as.integer.is_unsigned)) {
        const char* rae_name = NULL;
        switch (t->as.integer.bits) {
            case 8: rae_name = t->as.integer.is_unsigned ? "UInt8" : "Int8"; break;
            case 16: rae_name = t->as.integer.is_unsigned ? "UInt16" : "Int16"; break;
            case 32: rae_name = t->as.integer.is_unsigned ? "UInt32" : "Int32"; break;
            case 64: rae_name = "UInt64"; break;
            default: break;
        }
        if (rae_name) tr->parts->text = str_from_cstr(rae_name);
    }
    tr->resolved_type = t;
    /* A Task(T) TypeInfo has no name: spell it `Task` with its T, or a
     * `List(Task(Int))` came out as an unnamed element (`rae_List_rae_`) */
    if (t->kind == TYPE_TASK) {
        tr->parts->text = str_from_cstr("Task");
        if (t->as.task.base) tr->generic_args = sema_type_ref_of(ctx, t->as.task.base);
        return tr;
    }
    /* A Buffer has no name either: `Buffer(T)`, or `Ptr` for one of nothing */
    if (t->kind == TYPE_BUFFER) {
        bool raw = !t->as.buffer.base || t->as.buffer.base->kind == TYPE_VOID;
        tr->parts->text = str_from_cstr(raw ? "Ptr" : "Buffer");
        if (!raw) tr->generic_args = sema_type_ref_of(ctx, t->as.buffer.base);
        return tr;
    }
    /* `Array(T, cap: N)`: its element and its count, or the ref could not be
     * resolved again where it is an argument of another type */
    if (t->kind == TYPE_ARRAY && t->as.array.base) {
        AstTypeRef* cap = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        memset(cap, 0, sizeof(*cap));
        cap->is_value_arg = true;
        cap->value_name = str_from_cstr("cap");
        cap->value_folded = t->as.array.count;
        cap->value_is_folded = true;
        tr->parts->text = str_from_cstr("Array");
        tr->generic_args = sema_type_ref_of(ctx, t->as.array.base);
        tr->generic_args->next = cap;
        return tr;
    }
    if ((t->kind == TYPE_STRUCT || t->kind == TYPE_GENERIC_INST) && t->as.structure.decl) {
        const AstDecl* d = t->as.structure.decl;
        if (d->as.type_decl.generic_template) d = d->as.type_decl.generic_template;
        tr->parts->text = d->as.type_decl.name;
        AstTypeRef* tail = NULL;
        for (size_t i = 0; i < t->as.structure.generic_count; i++) {
            AstTypeRef* ga = sema_type_ref_of(ctx, t->as.structure.generic_args[i]);
            if (!tr->generic_args) tr->generic_args = ga; else tail->next = ga;
            tail = ga;
        }
    }
    return tr;
}

/* Bind a resolved (possibly specialized) decl to a call the way the ordinary
 * resolver does: decl_link, result type, argument checks, own-argument rule. */
static void sema_bind_call_decl(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                AstExpr* expr, AstDecl* decl) {
    expr->decl_link = decl;
    if (expr->as.call.callee) expr->as.call.callee->decl_link = decl;
    if (decl->as.func_decl.returns)
        expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, decl, decl->as.func_decl.returns->type);
    AstParam* p = decl->as.func_decl.params;
    AstCallArg* a = expr->as.call.args;
    while (p && a) {
        TypeInfo* pt = sema_resolve_type_internal(ctx, module, symbols, p->type);
        ensure_type_match(ctx, pt, &a->value);
        p = p->next; a = a->next;
    }
    sema_check_own_args(ctx, module, symbols, &decl->as.func_decl, expr->as.call.args, false);
}

/* Every `create` the resolver looked at, bound or reported. The post-pass
 * sweep reports only the ones NO position ever looked at (#885). */
static const AstExpr* s_create_attempted[512];
static int s_create_attempted_count;
static bool sema_create_was_attempted(const AstExpr* e) {
    for (int i = 0; i < s_create_attempted_count; i++) if (s_create_attempted[i] == e) return true;
    return false;
}
/* A `create` rewritten from a QUALIFIED generic-template call whose leading
 * positional argument restates the element type (`List.create(List(Int),
 * cap: n)`). Only these may keep a leading type argument; a bare
 * `create(String, cap: 4)` still must not (#880). */
static const AstExpr* s_create_qualified_element[128];
static int s_create_qualified_element_count;
static bool sema_create_is_qualified_element(const AstExpr* e) {
    for (int i = 0; i < s_create_qualified_element_count; i++) if (s_create_qualified_element[i] == e) return true;
    return false;
}

static bool sema_resolve_create(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                AstExpr* expr, TypeInfo* expected);

/* #885: arguments of a GENERIC callee. The parameter types are the template's
 * (`own T`, `view T`); substitute the call's type arguments so a pending
 * `create(...)` argument is chosen by the real type (`list.add(value:
 * create(id: 4))` on a `List(Slot)`, `pick(Slot, value: create(...))`).
 * `fd` is the template (generic_params set) or a specialization (params
 * already substituted, `ga` NULL). Only pending constructors are touched. */
static void sema_bind_create_args(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                  const AstFuncDecl* fd, const AstTypeRef* ga,
                                  AstCallArg* args, bool skip_receiver) {
    if (!fd) return;
    const AstParam* p = fd->params;
    AstCallArg* a = args;
    if (skip_receiver && p) p = p->next;
    while (p && a) {
        if (a->value && sema_is_pending_create(a->value) && p->type) {
            AstTypeRef* pt_ref = p->type;
            if (fd->generic_params && ga) pt_ref = substitute_type_ref(ctx, fd->generic_params, ga, p->type);
            TypeInfo* pt = sema_resolve_type_internal(ctx, module, symbols, pt_ref);
            if (pt) sema_resolve_create(ctx, module, symbols, a->value, pt);
        }
        p = p->next; a = a->next;
    }
}

static bool sema_resolve_create(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                AstExpr* expr, TypeInfo* expected) {
    const char* file = sema_diag_file(module);
    if (!sema_create_was_attempted(expr) && s_create_attempted_count < 512)
        s_create_attempted[s_create_attempted_count++] = expr;
    // A leading positional TYPE argument (`List.create(List(Int), cap: n)`) is
    // normally rejected — a bare `create(Int, …)` should rely on the binding's
    // type. But when the constructed type IS known (the binding gave it) and it
    // is a generic instance, the explicit element type is a redundant, correct
    // restatement, not an ambiguity: let it resolve with the type arg counted as
    // the constructor's `T` parameter, the same as `create(Int, cap:)`.
    {
        TypeInfo* et = expected;
        if (et && et->kind == TYPE_REF) et = et->as.ref.base;
        if (et && et->kind == TYPE_OPT) et = et->as.opt.base;
        bool expected_is_generic_inst = et
            && (et->kind == TYPE_GENERIC_INST
                || ((et->kind == TYPE_STRUCT || et->kind == TYPE_GENERIC_INST)
                    && et->as.structure.generic_count > 0));
        /* a type written first, still among the arguments, or already moved into the call's
         * type arguments (sema_analyze_expr; a pending create has none of its own) */
        bool moved_type = expr->as.call.generic_args != NULL;
        if (moved_type || (expr->as.call.args && sema_arg_is_type_name(symbols, expr->as.call.args->value))) {
            if (!expected_is_generic_inst || !sema_create_is_qualified_element(expr)) {
                diag_error(file, (int)expr->line, (int)expr->column,
                           "'create' takes no positional type argument; write 'List(String).create(...)' "
                           "or give the binding its type so the constructor is chosen by it");
                module->had_error = true;
                return false;
            }
            // The element type is redundant with the binding type that already
            // fixes T, and it is not a VALUE argument — drop it so the arity
            // matches the constructor's value parameters (just `cap`), and T is
            // inferred from the constructed type below.
            if (moved_type) expr->as.call.generic_args = NULL;
            else expr->as.call.args = expr->as.call.args->next;
        }
    }
    TypeInfo* target = expected;
    /* A produced value may be passed to a `view`/`mod` parameter; the constructor
     * builds the referent. */
    if (target && target->kind == TYPE_REF) target = target->as.ref.base;
    if (target && target->kind == TYPE_OPT) target = target->as.opt.base;
    if (!target
        || (target->kind != TYPE_STRUCT && target->kind != TYPE_GENERIC_INST)
        || !target->as.structure.decl) {
        char buf[320];
        snprintf(buf, sizeof buf,
                 "'create(...)' needs a struct type to construct, and the type expected here is '%.*s'; "
                 "write 'Type.create(...)' or give the binding its type",
                 target ? (int)target->name.len : 9, target ? target->name.data : "<unknown>");
        diag_error(file, (int)expr->line, (int)expr->column, buf);
        module->had_error = true;
        return false;
    }
    const AstDecl* td = target->as.structure.decl;
    if (td->as.type_decl.generic_template) td = td->as.type_decl.generic_template;
    Str tname = td->as.type_decl.name;
    size_t arg_count = 0;
    for (AstCallArg* a = expr->as.call.args; a; a = a->next) arg_count++;
    AstDecl* found = NULL;
    int matches = 0;
    for (Symbol* curr = symbol_table_first(symbols, str_from_cstr("create")); curr; curr = curr->sameNext) {
        if (!curr->decl || curr->decl->kind != AST_DECL_FUNC) continue;
        const AstFuncDecl* fd = &curr->decl->as.func_decl;
        if (fd->specialization_args) continue;
        if (!fd->returns || !fd->returns->type) continue;
        if (!sema_decl_opened(s_current_decl_origin, curr->decl)) continue;
        if (!str_eq(get_base_type_name(fd->returns->type), tname)) continue;
        size_t pc = 0;
        for (const AstParam* p = fd->params; p; p = p->next) pc++;
        if (pc != arg_count) continue;
        if (!found) found = curr->decl;
        matches++;
    }
    char buf[360];
    if (matches == 0) {
        snprintf(buf, sizeof buf,
                 "no 'create' constructs '%.*s' with %zu argument%s here: declare `func create(...) ret %.*s` "
                 "(or `ret opt %.*s`) in its module, or check the argument count",
                 (int)tname.len, tname.data, arg_count, arg_count == 1 ? "" : "s",
                 (int)tname.len, tname.data, (int)tname.len, tname.data);
        diag_error(file, (int)expr->line, (int)expr->column, buf);
        module->had_error = true;
        return false;
    }
    if (matches > 1) {
        snprintf(buf, sizeof buf,
                 "ambiguous 'create' for '%.*s': %d visible constructors take %zu argument%s; a type has one `create` per argument count",
                 (int)tname.len, tname.data, matches, arg_count, arg_count == 1 ? "" : "s");
        diag_error(file, (int)expr->line, (int)expr->column, buf);
        module->had_error = true;
        return false;
    }
    AstDecl* decl = found;
    if (found->as.func_decl.generic_params) {
        AstTypeRef* expected_tr = sema_type_ref_of(ctx, target);
        AstTypeRef* inferred = infer_generic_args(ctx, &found->as.func_decl,
                                                  found->as.func_decl.returns->type, expected_tr);
        if (!inferred) {
            snprintf(buf, sizeof buf,
                     "cannot bind the type parameters of 'create' from '%.*s'",
                     (int)target->name.len, target->name.data);
            diag_error(file, (int)expr->line, (int)expr->column, buf);
            module->had_error = true;
            return false;
        }
        TypeInfo* type_args[16]; size_t ac = 0;
        for (AstTypeRef* tr = inferred; tr && ac < 16; tr = tr->next)
            type_args[ac++] = tr->resolved_type ? tr->resolved_type
                                                : sema_resolve_type_internal(ctx, module, symbols, tr);
        AstDecl* spec = type_registry_find_specialization(ctx->type_registry, found, type_args, ac);
        if (!spec) spec = specialize_decl(ctx, module, symbols, found, type_args, ac, expr->line, expr->column);
        if (!spec) return false;
        decl = spec;
    }
    sema_bind_call_decl(ctx, module, symbols, expr, decl);
    return true;
}

/* `Type.create(...)`: the type named by the qualifier, or NULL when the object
 * is not a type name. Accepts a bare type (`WaterBody`) and a generic
 * instance spelled as a type application (`List(String)`). */
static TypeInfo* sema_type_qualifier_type(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                          const AstExpr* object) {
    if (!object) return NULL;
    AstTypeRef tr; memset(&tr, 0, sizeof tr);
    AstIdentifierPart part; memset(&part, 0, sizeof part);
    Str name = {0};
    const AstCallArg* type_args = NULL;
    if (object->kind == AST_EXPR_IDENT) {
        name = object->as.ident;
    } else if (object->kind == AST_EXPR_CALL && object->as.call.callee
               && object->as.call.callee->kind == AST_EXPR_IDENT) {
        name = object->as.call.callee->as.ident;
        type_args = object->as.call.args;
    } else return NULL;
    Symbol* sym = symbol_table_lookup(symbols, name);
    if (!sym || !sym->decl || sym->decl->kind != AST_DECL_TYPE) return NULL;
    part.text = name;
    tr.parts = &part;
    AstTypeRef* tail = NULL;
    for (const AstCallArg* a = type_args; a; a = a->next) {
        if (!a->value || a->value->kind != AST_EXPR_IDENT) return NULL;
        AstTypeRef* ga = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        memset(ga, 0, sizeof(*ga));
        ga->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
        memset(ga->parts, 0, sizeof(*ga->parts));
        ga->parts->text = a->value->as.ident;
        if (!tr.generic_args) tr.generic_args = ga; else tail->next = ga;
        tail = ga;
    }
    return sema_resolve_type_internal(ctx, module, symbols, &tr);
}

/* #778 struct-literal field-name validation: every key in a struct literal must
 * name a real field on the struct. Without this a renamed/typo'd key (`w`/`h` on
 * a {position,size} Rect) slips through sema and emits mismatched C that only gcc
 * rejects. A field with a default may be OMITTED, so only UNKNOWN names are
 * flagged, not missing ones. Called for BOTH the RHS-typed form (`Rect { ... }`,
 * from AST_EXPR_OBJECT) and the bare-brace form (`let r: Rect = { ... }`, from
 * ensure_type_match where the type comes from context). */
static bool sema_report_type_mismatch(TypeInfo* expected, AstExpr* expr);
static void sema_check_object_literal_fields(TypeInfo* structType, AstObjectField* fields,
                                             size_t litLine, size_t litCol, const char* errFile);
/* The value of one field of a struct literal, or one element of a list
 * literal, against the type it has there: an integer literal must fit, and a
 * value that can never be of that type is refused. A value for an `opt T` is
 * of type T. A bare literal inside gets the type too, so that a `create` in
 * `{ value: { value: create(...) } }` resolves. */
static void sema_check_literal_part(TypeInfo* want, AstExpr* value, const char* errFile) {
    if (!want || !value) return;
    /* a literal field or element without a type of its own is of the type it has there */
    sema_literal_takes_type(want, value);
    TypeInfo* got = value->resolved_type;
    TypeInfo* type = sema_strip_ref(want);
    if (type && type->kind == TYPE_OPT && (!got || got->kind != TYPE_OPT)) {
        type = type->as.opt.base;
        /* nothing to check, and `5 as UInt8` says the payload's type: an
         * optional gives a literal none */
        if (got && got == type) return;
    }
    if (!type) return;
    if (value->kind == AST_EXPR_COLLECTION_LITERAL && !value->as.collection.type && s_lifecycle_ctx)
        sema_literal_instances(s_lifecycle_ctx, s_current_module, s_lifecycle_symbols, type);
    if (value->kind == AST_EXPR_OBJECT && !value->as.object_literal.type) {
        sema_check_object_literal_fields(type, value->as.object_literal.fields, value->line, value->column, errFile);
    } else if (value->kind == AST_EXPR_COLLECTION_LITERAL && !value->as.collection.type) {
        sema_check_untyped_collection(value, want);
    } else if (got && got->kind == TYPE_OPT && type->kind != TYPE_OPT && type->kind != TYPE_ANY
               && type->kind != TYPE_GENERIC_PARAM && value->kind != AST_EXPR_NONE) {
        diag_error(errFile, (int)value->line, (int)value->column, "optional not unwrapped — use `if let`");
        if (s_current_module) s_current_module->had_error = true;
    } else if (got) {
        sema_report_type_mismatch(type, value);
    } else if (sema_check_int_literal_fits(value, type)) {
        sema_check_redundant_literal_cast(value, type);
    }
}

static void sema_check_object_literal_fields(TypeInfo* structType, AstObjectField* fields,
                                             size_t litLine, size_t litCol, const char* errFile) {
    if (structType && structType->kind == TYPE_REF) structType = structType->as.ref.base;
    /* #885: a generic INSTANCE (`Box(Slot)`) is checked through its specialized
     * decl, whose fields already carry the substituted types, so a `create(...)`
     * in `{ value: create(id: 1) }` resolves against `Slot`, not `T`. */
    if (!structType || (structType->kind != TYPE_STRUCT && structType->kind != TYPE_GENERIC_INST)
        || !structType->as.structure.decl) return;
    AstTypeDecl* td = &structType->as.structure.decl->as.type_decl;
    /* A generic instance's TypeInfo points at the TEMPLATE decl (fields typed
     * `T`); substitute the instance's arguments to get each field's real type. */
    const AstTypeRef* inst_args = NULL;
    if (td->generic_params && s_lifecycle_ctx && structType->as.structure.generic_count > 0) {
        inst_args = sema_type_ref_of(s_lifecycle_ctx, structType)->generic_args;
    }
    for (AstObjectField* f = fields; f; f = f->next) {
        /* A field given twice in one literal: the C initializer would name it
         * twice and keep the last value silently */
        for (AstObjectField* earlier = fields; earlier != f; earlier = earlier->next) {
            if (!str_eq(earlier->name, f->name)) continue;
            char twice[320];
            snprintf(twice, sizeof twice,
                "field '%.*s' is given twice in this literal of type '%.*s': here and at line %d:%d; remove one of them",
                (int)f->name.len, f->name.data, (int)structType->name.len, structType->name.data,
                earlier->value ? (int)earlier->value->line : (int)litLine,
                earlier->value ? (int)earlier->value->column : (int)litCol);
            diag_error(errFile, f->value ? (int)f->value->line : (int)litLine,
                       f->value ? (int)f->value->column : (int)litCol, twice);
            if (s_current_module) s_current_module->had_error = true;
            break;
        }
        bool known = false;
        for (AstTypeField* tf = td->fields; tf; tf = tf->next)
            if (str_eq(tf->name, f->name)) { known = true; break; }
        if (known) {
            const AstTypeField* tf = td->fields;
            while (tf && !str_eq(tf->name, f->name)) tf = tf->next;
            AstTypeRef* field_type = tf ? tf->type : NULL;
            if (field_type && inst_args)
                field_type = substitute_type_ref(s_lifecycle_ctx, td->generic_params, inst_args, field_type);
            /* The value must be one of the field's type */
            if (field_type && f->value && s_lifecycle_ctx && s_lifecycle_symbols && s_current_module) {
                TypeInfo* ft = sema_resolve_type_internal(s_lifecycle_ctx, s_current_module, s_lifecycle_symbols, field_type);
                sema_check_literal_part(ft, f->value, errFile);
            }
            if (field_type && sema_is_pending_create(f->value) && s_lifecycle_ctx && s_lifecycle_symbols && s_current_module) {
                TypeInfo* ft = sema_resolve_type_internal(s_lifecycle_ctx, s_current_module, s_lifecycle_symbols, field_type);
                if (ft) sema_resolve_create(s_lifecycle_ctx, s_current_module, s_lifecycle_symbols, f->value, ft);
            }
            if (tf && tf->type && s_lifecycle_symbols && sema_expr_copies_place(f->value)
                && sema_typeref_holds_task(s_lifecycle_symbols, tf->type, 0)) {
                sema_report_task_copy(s_current_module, errFile, f->value ? f->value->line : litLine,
                                      f->value ? f->value->column : litCol, tf->type,
                                      "into a struct literal field (write 'field: own <expr>')");
            }
            if (tf && tf->type && !tf->type->is_opt && !tf->type->generic_args
                && s_lifecycle_ctx && sema_expr_copies_place(f->value)) {
                Str fbase = get_base_type_name(tf->type);
                if (find_user_drop_for(s_lifecycle_ctx, fbase) && !find_user_copy_for(s_lifecycle_ctx, fbase)) {
                    sema_report_uncopyable(s_current_module, errFile,
                                           f->value ? f->value->line : litLine,
                                           f->value ? f->value->column : litCol,
                                           fbase, "into a struct literal field (write 'field: own <expr>')");
                }
            }
            continue;
        }
        char buf[320];
        snprintf(buf, sizeof buf,
            "unknown field '%.*s' in literal of type '%.*s' — no such field on the struct",
            (int)f->name.len, f->name.data, (int)structType->name.len, structType->name.data);
        size_t ln = f->value ? f->value->line : litLine;
        size_t col = f->value ? f->value->column : litCol;
        diag_error(errFile, (int)ln, (int)col, buf);
        if (s_current_module) s_current_module->had_error = true;
    }
}

// ===== Float literals in f32 arithmetic
//
// `Float` is f32, but a literal used to reach C as a double: `0.5 * x` with
// `x: Float` computed in double and rounded at the end, so it differed from
// `half * x` (`half: Float = 0.5`) and from Box3D's `0.5f * x`, and the
// physics port could not be bit-exact (docs/physics-rae-port-design.md §4).
// A literal is now marked f32 when its value is positively used as a Float —
// the other operand of an arithmetic or comparison is an f32 value, or it is
// assigned / passed / returned to a Float — and the backend writes it with an
// `f` suffix. Anything else (a Float64 context, or one sema cannot decide)
// stays a double literal, exactly as before.
static void sema_mark_f32_literal(AstExpr* e) {
    if (!e) return;
    if (e->kind == AST_EXPR_FLOAT) { e->is_f32_literal = true; return; }
    if (e->kind == AST_EXPR_UNARY && e->as.unary.op == AST_UNARY_NEG) { sema_mark_f32_literal(e->as.unary.operand); return; }
    if (e->kind == AST_EXPR_BINARY) {
        sema_mark_f32_literal(e->as.binary.lhs);
        sema_mark_f32_literal(e->as.binary.rhs);
    }
}

// Is this expression an f32 VALUE (not a literal)? A binary expression's
// resolved type is its lhs's, so `0.5 * x64` reads as f32 by type; decide
// structurally instead: no Float64 operand, and at least one non-literal f32.
static bool sema_expr_is_f32_value(const AstExpr* e) {
    if (!e || sema_is_numeric_literal(e)) return false;
    if (e->kind == AST_EXPR_UNARY && e->as.unary.op == AST_UNARY_NEG) return sema_expr_is_f32_value(e->as.unary.operand);
    if (e->kind == AST_EXPR_BINARY && e->as.binary.op >= AST_BIN_ADD && e->as.binary.op <= AST_BIN_MOD) {
        const AstExpr* lhs = e->as.binary.lhs;
        const AstExpr* rhs = e->as.binary.rhs;
        bool lhs_ok = sema_is_numeric_literal(lhs) || sema_expr_is_f32_value(lhs);
        bool rhs_ok = sema_is_numeric_literal(rhs) || sema_expr_is_f32_value(rhs);
        return lhs_ok && rhs_ok;   /* not both literals: the guard above */
    }
    TypeInfo* t = sema_strip_ref(e->resolved_type);
    return t && t->kind == TYPE_FLOAT;
}

/* Is `expr`, whose type is known, of a type that can never land in a place of
 * type `expected`? Reported, as the C compiler would otherwise do it with a .c
 * line: a binding, an argument, a return (ensure_type_match) and the field of
 * a struct literal. True when it reported. */
static bool sema_report_type_mismatch(TypeInfo* expected, AstExpr* expr) {
    if (!expected || !expr || !expr->resolved_type) return false;
    /* HARD ERROR on implicit numeric conversion (both widening and
     * narrowing). Silently narrowing a Float64 epoch to f32 destroyed
     * animation timing and FPS in the gpu3d examples; a warning would not
     * have stopped it. Literals are exempt: they are materialized directly
     * in the destination type, not converted. */
    TypeInfo* want_num = sema_strip_ref(expected);
    TypeInfo* got_num = sema_strip_ref(expr->resolved_type);
    if (!sema_check_int_literal_fits(expr, want_num)) return true;
    if (!sema_check_redundant_literal_cast(expr, want_num)) return true;
    if (want_num && got_num &&
        sema_is_numeric_kind(want_num->kind) &&
        sema_is_numeric_kind(got_num->kind) &&
        want_num->kind != got_num->kind &&
        expr->kind != AST_EXPR_CAST &&
        !sema_is_numeric_literal(expr)) {
        char buf[240];
        snprintf(buf, sizeof(buf),
            "cannot implicitly convert %s to %s; Rae has no implicit numeric conversions - write `value as %s`",
            sema_numeric_name(got_num->kind),
            sema_numeric_name(want_num->kind),
            sema_numeric_name(want_num->kind));
        const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
        diag_error(err_file, (int)expr->line, (int)expr->column, buf);
        if (s_current_module) s_current_module->had_error = true;
        return true;
    }
    /* #959: a SCALAR-KIND mismatch (String into Int, Bool into String, ...) is
     * as certain a C error as the numeric one above, and until now only gcc
     * reported it, with a .c line. Both sides must be fully resolved scalars
     * of different kinds; numeric pairs were judged above (they may be
     * literals), and anything unresolved / generic / Any / opt stays with the
     * existing rules. This is what makes `fieldSet` "checked per unrolled
     * field": the write unrolls to an ordinary assignment and lands here. */
    if (want_num && got_num && want_num->kind != got_num->kind
        && sema_is_scalar_kind(want_num->kind) && sema_is_scalar_kind(got_num->kind)
        && !(sema_is_numeric_kind(want_num->kind) && sema_is_numeric_kind(got_num->kind))
        && expr->kind != AST_EXPR_CAST) {
        char buf[240];
        snprintf(buf, sizeof(buf), "type mismatch: expected %s, got %s",
                 sema_scalar_name(want_num->kind), sema_scalar_name(got_num->kind));
        const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
        diag_error(err_file, (int)expr->line, (int)expr->column, buf);
        if (s_current_module) s_current_module->had_error = true;
        return true;
    }
    /* Distinct user structs (including different generic specializations, which
     * intern to different TypeInfo) are not assignable/convertible. Catch it
     * here so the diagnostic names the .rae site instead of letting the C
     * compiler flag the generated code with a .c line (#414). Types are
     * interned, so pointer inequality after stripping refs IS a real struct
     * mismatch. Names are required non-empty to skip unresolved placeholders. */
    TypeInfo* want_s = sema_strip_ref(expected);
    TypeInfo* got_s = sema_strip_ref(expr->resolved_type);
    if (want_s && got_s && want_s != got_s
        && want_s->kind == TYPE_STRUCT && got_s->kind == TYPE_STRUCT
        && want_s->name.len > 0 && got_s->name.len > 0) {
        char buf[240];
        snprintf(buf, sizeof(buf),
            "cannot convert %.*s to %.*s; they are different types",
            (int)got_s->name.len, got_s->name.data,
            (int)want_s->name.len, want_s->name.data);
        const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
        diag_error(err_file, (int)expr->line, (int)expr->column, buf);
        if (s_current_module) s_current_module->had_error = true;
        return true;
    }
    /* #1006: a named STRUCT (e.g. a `List(Int)` specialization) against a
     * resolved SCALAR is as certain a C error as struct-vs-struct above, and
     * until now only gcc caught it (a `List(Int)` field passed to a scalar
     * `view Int` decoder arm). Fire on either direction; Any / opt / pending
     * create were handled earlier, numeric and scalar-scalar just above. */
    if (want_s && got_s && want_s != got_s
        && ((want_s->kind == TYPE_STRUCT && want_s->name.len > 0 && sema_is_scalar_kind(got_s->kind))
            || (got_s->kind == TYPE_STRUCT && got_s->name.len > 0 && sema_is_scalar_kind(want_s->kind)))) {
        char wbuf[128]; char gbuf[128];
        if (want_s->kind == TYPE_STRUCT)
            snprintf(wbuf, sizeof(wbuf), "%.*s", (int)want_s->name.len, want_s->name.data);
        else
            snprintf(wbuf, sizeof(wbuf), "%s", sema_scalar_name(want_s->kind));
        if (got_s->kind == TYPE_STRUCT)
            snprintf(gbuf, sizeof(gbuf), "%.*s", (int)got_s->name.len, got_s->name.data);
        else
            snprintf(gbuf, sizeof(gbuf), "%s", sema_scalar_name(got_s->kind));
        char buf[300];
        snprintf(buf, sizeof(buf), "cannot convert %s to %s; they are different types", gbuf, wbuf);
        const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
        diag_error(err_file, (int)expr->line, (int)expr->column, buf);
        if (s_current_module) s_current_module->had_error = true;
        return true;
    }
    return false;
}

/* Every arm of a match is of one type: the match as a whole is put in an `Any`
 * (or formatted, `log(match ...)`); arms of several types are each. */
static bool sema_match_arms_agree(const AstExpr* match) {
    const TypeInfo* first = NULL;
    for (const AstMatchArm* arm = match->as.match_expr.arms; arm; arm = arm->next) {
        const TypeInfo* type = arm->value ? sema_strip_ref(arm->value->resolved_type) : NULL;
        if (!type) return true;
        if (!first) first = type;
        else if (first != type && (first->kind != type->kind || !str_eq(first->name, type->name))) return false;
    }
    return true;
}

/* Does `type` name one of `params` (a generic function's `T` in its result)? */
static bool sema_type_ref_names_params(const AstTypeRef* type, const AstIdentifierPart* params) {
    if (!type) return false;
    if (type->parts && !type->parts->next)
        for (const AstIdentifierPart* p = params; p; p = p->next) if (str_eq(p->text, type->parts->text)) return true;
    for (const AstTypeRef* a = type->generic_args; a; a = a->next) if (sema_type_ref_names_params(a, params)) return true;
    return false;
}

/* A literal with no type of its own (`{ ... }`, `[ ... ]`, `none`) is of the type it lands in; a
 * struct or list literal where an optional is wanted is its payload */
static void sema_literal_takes_type(TypeInfo* expected, AstExpr* value) {
    sema_literal_takes_type_in(s_lifecycle_ctx, s_current_module, s_lifecycle_symbols, expected, value);
}

static void sema_literal_takes_type_in(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                       TypeInfo* expected, AstExpr* value) {
    if (!expected || !value) return;
    if (value->kind != AST_EXPR_OBJECT && value->kind != AST_EXPR_COLLECTION_LITERAL && value->kind != AST_EXPR_NONE) return;
    TypeInfo* landing = value->resolved_type;
    if (!landing) {
        landing = sema_strip_ref(expected);
        /* (a `{ ... }` where an optional is wanted does not say which value it is: sema reports it) */
        if (landing && landing->kind == TYPE_OPT && value->kind == AST_EXPR_COLLECTION_LITERAL) return;
        if (landing && landing->kind == TYPE_OPT && value->kind != AST_EXPR_NONE) landing = sema_strip_ref(landing->as.opt.base);
        if (!landing || landing->kind == TYPE_VOID || landing->kind == TYPE_GENERIC_PARAM || !sema_type_is_concrete(landing, 0)
            || (value->kind == AST_EXPR_NONE && landing->kind != TYPE_OPT))
            return;
        value->resolved_type = landing;
    }
    /* and the literals in its fields (`data: { items: items, bindings: {} }`, the defaults a const's
     * folding fills in), of a struct that is no generic one (its fields' types are its own) */
    if (value->kind == AST_EXPR_OBJECT && landing->kind == TYPE_STRUCT && landing->as.structure.generic_count == 0
        && landing->as.structure.decl && landing->as.structure.decl->kind == AST_DECL_TYPE
        && ctx && module && symbols) {
        for (AstObjectField* of = value->as.object_literal.fields; of; of = of->next) {
            if (!of->value) continue;
            for (AstTypeField* f = landing->as.structure.decl->as.type_decl.fields; f; f = f->next) {
                if (!str_eq(f->name, of->name) || !f->type) continue;
                sema_literal_takes_type_in(ctx, module, symbols,
                                           sema_resolve_type_internal(ctx, module, symbols, f->type), of->value);
                break;
            }
        }
    }
}

/* An optional reference (`opt view T`, OPT over REF) where a reference `view T` is wanted: the plain
 * reference binding takes it as it is (`let x: view T = list.viewAt(...)`, #662) */
static bool sema_optional_reference_to_reference(const TypeInfo* expected, const TypeInfo* got) {
    return expected && got && expected->kind == TYPE_REF && got->kind == TYPE_OPT && got->as.opt.base
        && got->as.opt.base->kind == TYPE_REF && got->as.opt.base->as.ref.base == expected->as.ref.base;
}

static void ensure_type_match(CompilerContext* ctx, TypeInfo* expected, AstExpr** expr_ptr) {
    if (!expected || !expr_ptr || !*expr_ptr) return;
    sema_literal_takes_type(expected, *expr_ptr);
    if (sema_optional_reference_to_reference(expected, (*expr_ptr)->resolved_type)) return;
    {
        TypeInfo* target = sema_strip_ref(expected);
        if (target && target->kind == TYPE_FLOAT && sema_is_numeric_literal(*expr_ptr))
            sema_mark_f32_literal(*expr_ptr);
    }
    /* #778: a bare-brace struct literal (`{ ... }`) carries no type of its own —
     * its type is `expected` here. Validate its field names against it. Typed
     * literals (`Type { ... }`) are checked at AST_EXPR_OBJECT instead, so skip
     * them to avoid a duplicate diagnostic. */
    if ((*expr_ptr)->kind == AST_EXPR_OBJECT && !(*expr_ptr)->as.object_literal.type) {
        sema_check_object_literal_fields(expected, (*expr_ptr)->as.object_literal.fields,
            (*expr_ptr)->line, (*expr_ptr)->column,
            s_current_decl_origin ? s_current_decl_origin : (s_current_module ? s_current_module->file_path : NULL));
    }
    AstExpr* expr = *expr_ptr;
    /* A match expression: its arms are what lands in the destination. An arm
     * that is `none` or an optional makes the whole one optional. */
    if (expr->kind == AST_EXPR_MATCH && (expected->kind != TYPE_ANY || !sema_match_arms_agree(expr))) {
        TypeInfo* arm_type = sema_strip_ref(expected);
        bool optional = false;
        for (const AstMatchArm* arm = expr->as.match_expr.arms; arm; arm = arm->next)
            if (arm->value && (arm->value->kind == AST_EXPR_NONE
                               || (arm->value->resolved_type && arm->value->resolved_type->kind == TYPE_OPT)))
                optional = true;
        if (!optional && arm_type->kind == TYPE_OPT && arm_type->as.opt.base) arm_type = arm_type->as.opt.base;
        for (AstMatchArm* arm = expr->as.match_expr.arms; arm; arm = arm->next)
            ensure_type_match(ctx, arm_type, &arm->value);
        expr->resolved_type = arm_type;
    }
    /* An untyped `{ ... }` list literal has no type of its own (so the checks
     * below return early); its integer elements must fit the destination's
     * element type. A typed one is checked at its own analysis. */
    if (expr->kind == AST_EXPR_COLLECTION_LITERAL && !expr->as.collection.type) {
        sema_check_untyped_collection(expr, expected);
        sema_literal_instances(ctx, s_current_module, s_lifecycle_symbols, expected);
    }
    /* #880: a pending `create(...)` takes its constructor from the expected type. */
    if (sema_is_pending_create(expr) && s_lifecycle_symbols && s_current_module) {
        if (!sema_resolve_create(ctx, s_current_module, s_lifecycle_symbols, expr, expected)) return;
    }
    /* A List value-accessor result (`opt T`) cannot land in a non-optional
     * binding, argument, or return. These generic calls are not resolved to
     * `opt T` in sema — their call node's resolved_type is often null — so
     * they slip past both the early return below and the TYPE_OPT branch and
     * would silently unwrap; catch them by shape here, BEFORE the
     * resolved-type checks. Consume with `if let`. */
    if (!s_in_if_let_binding && expected->kind != TYPE_OPT
        && sema_is_list_value_accessor(expr)) {
        const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
        if (expected->kind == TYPE_REF) {
            /* `let x: view/mod T => list.copyAt(...)` (#644): `copyAt` returns a
             * COPY of the element (opt T by value), so a reference binding can't
             * alias it — the accessor's name and return type must agree. */
            diag_error(err_file, (int)expr->line, (int)expr->column,
                       "`copyAt` returns a copy; use `viewAt` or `modAt` to alias storage");
        } else {
            diag_error(err_file, (int)expr->line, (int)expr->column,
                       "optional not unwrapped — use `if let`");
        }
        if (s_current_module) s_current_module->had_error = true;
        return;
    }
    /* A call of a generic function: the analysis leaves it to the backend, but a
     * List, a map, a struct or an Array it answers is of a known type */
    if (!sema_type_is_concrete(expr->resolved_type, 0) && s_current_module && s_lifecycle_symbols
        && (expr->kind == AST_EXPR_CALL || expr->kind == AST_EXPR_METHOD_CALL)) {
        TypeInfo* made = sema_value_type(ctx, s_current_module, s_lifecycle_symbols, expr, 0);
        /* (and one that is wanted as an Any is boxed by what it is) */
        bool wanted_as_any = expected && sema_strip_ref(expected)->kind == TYPE_ANY;
        if (made && (made->kind == TYPE_STRUCT || made->kind == TYPE_ARRAY
                     || (wanted_as_any && made->kind != TYPE_VOID && sema_type_is_concrete(made, 0))))
            expr->resolved_type = made;
    }
    if (!expr->resolved_type) return;
    if (sema_report_type_mismatch(expected, expr)) return;
    /* (`value = 5` of a `mod Any`) */
    if (expected->kind == TYPE_REF && expected->as.ref.base && expected->as.ref.base->kind == TYPE_ANY
        && sema_strip_ref(expr->resolved_type)->kind != TYPE_ANY)
        expected = expected->as.ref.base;
    /* (`if let x: Any = maybe()` narrows an `opt Any`) */
    bool narrows_any = s_in_if_let_binding && expr->resolved_type->kind == TYPE_OPT
        && expr->resolved_type->as.opt.base && expr->resolved_type->as.opt.base->kind == TYPE_ANY;
    if (expected->kind == TYPE_ANY && expr->resolved_type->kind != TYPE_ANY && !narrows_any) {
        // #898: implicit boxing into Any at a ret / assignment / Any argument
        // erases the value's type, hiding raw Ptr storage exactly as an
        // explicit `box` does. The explicit-box guard runs in sema_analyze_expr,
        // but this implicit box is minted here and never re-analyzed, so guard
        // it at the point of insertion (a no-op inside an `unsafe { ... }`).
        if (sema_type_contains_ptr(expr->resolved_type, 0)) {
            char ptr_msg[512];
            sema_unsafe_ptr_message(expr->resolved_type,
                "erasing a value containing raw Ptr storage into Any requires an enclosing 'unsafe { ... }' block",
                ptr_msg, sizeof ptr_msg);
            sema_unsafe_error(s_current_module, expr->line, expr->column, ptr_msg);
        }
        AstExpr* box = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
        *box = (AstExpr){.kind = AST_EXPR_BOX, .resolved_type = expected, .line = expr->line, .column = expr->column};
        box->as.unary.operand = expr; *expr_ptr = box;
    } else if (sema_strip_ref(expected)->kind != TYPE_ANY && expr->resolved_type->kind == TYPE_ANY
               && !(expected->kind == TYPE_OPT && expected->as.opt.base && expected->as.opt.base->kind == TYPE_ANY)) {
        AstExpr* unbox = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
        *unbox = (AstExpr){.kind = AST_EXPR_UNBOX, .resolved_type = expected, .line = expr->line, .column = expr->column};
        unbox->as.unary.operand = expr; *expr_ptr = unbox;
    } else if ((expected->kind != TYPE_OPT
                || (s_in_if_let_binding && expected->as.opt.base && expected->as.opt.base->kind == TYPE_REF
                    && expr->resolved_type->kind == TYPE_OPT && expr->resolved_type->as.opt.base
                    && expr->resolved_type->as.opt.base->kind != TYPE_REF))
               && expr->resolved_type->kind == TYPE_OPT
               && (s_in_if_let_binding
                   || !(expected->kind == TYPE_REF && expected->as.ref.base
                        && expected->as.ref.base->kind == TYPE_OPT))) {
        /* (outside an `if let`, an `opt view T` / `opt mod T` target is
         * REF(OPT(T)) and takes the optional as it is: the backend passes the
         * payload's address, or null — only a non-optional target narrows) */
        if (s_in_if_let_binding) {
            /* An `if let <name>: T = <opt T>` binding: the optional is
             * narrowed here — the name is the unwrapped value inside the
             * success branch. Keep the historical unbox so narrowing works. */
            AstExpr* unbox = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
            *unbox = (AstExpr){.kind = AST_EXPR_UNBOX, .resolved_type = expected,
                               .line = expr->line, .column = expr->column};
            unbox->as.unary.operand = expr;
            *expr_ptr = unbox;
        } else {
            /* An optional value cannot be assigned to a non-optional binding.
             * Consume it with `if let` (and write your own else value) — the
             * compiler never invents a sentinel by silently unwrapping. Uniform
             * hard error for every T: scalar accessors, struct accessors, and
             * user functions that return `opt`. */
            const char* err_file = s_current_decl_origin ? s_current_decl_origin : NULL;
            diag_error(err_file, (int)expr->line, (int)expr->column,
                       "optional not unwrapped — use `if let`");
            if (s_current_module) s_current_module->had_error = true;
        }
    }
}

// True if `name` is the logical name of an imported module (e.g. "math",
// "filesystem", "gpu") — i.e. a namespace qualifier rather than a value. Used to
// tell `module.func(args)` (qualified call) apart from `value.method(args)`
// (UFCS). See docs/module-namespacing.md.
// #816: does `name` name the module of decl `d` by its FILE component? A
// project sibling's module_name is a root-relative PATH (`tests/x/Pal`) that
// depends on where the project root was inferred, so `Pal.shade` must match
// the last component — the same robustness rule the shadow diagnostic uses.
// Only for PROJECT decls (no lib package), so lib qualifier semantics are
// untouched: `Entity` never silently means `ecs/Entity`.
static bool sema_module_file_component_is(const AstDecl* d, Str name) {
    if (!d || !d->module_name || !d->origin_file) return false;
    char pkg[256]; sema_package_token(d->origin_file, pkg, sizeof pkg);
    if (pkg[0] != '\0') return false;  // a lib decl
    const char* slash = strrchr(d->module_name, '/');
    const char* comp = slash ? slash + 1 : d->module_name;
    return strlen(comp) == name.len && memcmp(comp, name.data, name.len) == 0;
}

/* The names one decl makes a module name: of the module's own decls (`own`) and of its imports'
 * modules' decls (only their module names) */
static void sema_collect_module_names(const AstDecl* d, bool own, ModuleNameAdd add) {
    if (d->module_name) add(d->module_name, strlen(d->module_name));
    if (!own) return;
    // #816: a project module's file component
    if (d->module_name && d->origin_file) {
        char pkg[256]; sema_package_token(d->origin_file, pkg, sizeof pkg);
        if (pkg[0] == '\0') {
            const char* slash = strrchr(d->module_name, '/');
            const char* comp = slash ? slash + 1 : d->module_name;
            add(comp, strlen(comp));
        }
    }
    // A project folder name (`enemies`) also qualifies, so `enemies.tick()`
    // resolves with no import/open. (docs/module-namespacing.md)
    char ns[256]; sema_project_namespace(d, ns, sizeof ns);
    if (ns[0] != '\0') add(ns, strlen(ns));
}

// The names are collected once per module (c_decl_index.c): this is asked for
// nearly every member expression.
static bool sema_is_module_name(AstModule* module, Str name) {
    return module_names_contain(module, name, sema_collect_module_names);
}

// #970: is `name` the last path component of ANY reachable module (lib,
// subfolder, imported, or a project folder namespace)? The narrow
// sema_is_module_name above only recognizes simply-named imported modules —
// it misses the prelude (core/Core), subfolder externs (.../Oracle) and
// project folders (particles/), all of which are valid namespace qualifiers
// whose calls sema leaves for the backend to resolve. This broader scan keeps
// sema_report_bad_receiver from flagging those as unknown receivers.
/* docs/module-model-options.md rule 8: a qualifier is spelled as its module or folder is, with
 * the same upper and lower case. `name` exactly a module's last component or a project folder
 * namespace: true. A name that matches one only when case is ignored is not one: false, with the
 * real spelling copied into `near` (when given) for the diagnostic. */
static void sema_note_case_near(const char* comp, Str name, char* near, size_t cap) {
    if (!near || near[0] || strlen(comp) != name.len) return;
    for (size_t i = 0; i < name.len; i++) {
        char a = comp[i], b = name.data[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return;
    }
    snprintf(near, cap, "%s", comp);
}
static bool sema_component_is(const char* comp, Str name, char* near, size_t cap) {
    if (strlen(comp) == name.len && memcmp(comp, name.data, name.len) == 0) return true;
    sema_note_case_near(comp, name, near, cap);
    return false;
}
static bool sema_name_is_module_component(AstModule* module, Str name, char* near, size_t cap) {
    if (near && cap) near[0] = '\0';
    if (sema_is_module_name(module, name)) return true;
    for (AstDecl* d = module->decls; d; d = d->next) {
        if (d->module_name) {
            const char* slash = strrchr(d->module_name, '/');
            const char* comp = slash ? slash + 1 : d->module_name;
            if (sema_component_is(comp, name, near, cap)) return true;
        }
        char ns[256]; sema_project_namespace(d, ns, sizeof ns);
        if (ns[0] != '\0' && sema_component_is(ns, name, near, cap)) return true;
    }
    for (const AstImport* imp = module->imports; imp; imp = imp->next) {
        if (!imp->module) continue;
        for (AstDecl* d = imp->module->decls; d; d = d->next) {
            if (!d->module_name) continue;
            const char* slash = strrchr(d->module_name, '/');
            const char* comp = slash ? slash + 1 : d->module_name;
            if (sema_component_is(comp, name, near, cap)) return true;
        }
    }
    return false;
}

// #970: report a UFCS/method-call or `.member` receiver that is a bare
// identifier naming NO value in scope. By the time this runs, the module-
// qualified and `Type.create` rewrites have already broken out, so a
// remaining bare-ident receiver is meant to be a VALUE. It is valid when it
// names a value binding (a decl-less symbol is a generic parameter bound to a
// concrete type — also fine), a module qualifier, a type/enum namespace, a
// primitive type (the `List.create` sugar), or a `__`-prefixed backend
// intrinsic. Anything else — an undeclared name (the #950 removed-parameter
// case) or a bare function name (Rae has no first-class functions) — is an
// error reported at the receiver's own position, instead of a NULL-typed
// pass-through that only surfaces as a cryptic gcc "undeclared function".
static void sema_report_bad_receiver(CompilerContext* ctx, AstModule* module,
                                     SymbolTable* symbols, const AstExpr* recv) {
    (void)ctx;
    if (!recv || recv->kind != AST_EXPR_IDENT) return;
    Str name = recv->as.ident;
    if (name.len >= 2 && name.data[0] == '_' && name.data[1] == '_') return;
    Symbol* sym = symbol_table_lookup(symbols, name);
    bool is_func = sym && sym->decl && sym->decl->kind == AST_DECL_FUNC;
    if (sym && !is_func) return;              // value binding, type/enum, or generic param
    if (sema_arg_is_type_name(symbols, recv)) return;  // primitive type namespace
    char near[256];
    if (sema_name_is_module_component(module, name, near, sizeof near)) return;
    Str aliased = sema_resolve_alias(s_current_decl_origin, name);
    if (aliased.data && sema_name_is_module_component(module, aliased, NULL, 0)) return;
    char buf[512];
    if (!is_func && near[0]) {
        snprintf(buf, sizeof(buf),
            "no module '%.*s'; the module is '%s': write `%s.` (a qualifier is spelled as its module, "
            "with the same upper and lower case)",
            (int)name.len, name.data, near, near);
    } else if (is_func) {
        snprintf(buf, sizeof(buf),
            "'%.*s' names a function, not a value: a bare function name is not a value in Rae; call it as %.*s(...), or this name may refer to a binding that no longer exists",
            (int)name.len, name.data, (int)name.len, name.data);
    } else {
        snprintf(buf, sizeof(buf),
            "unknown value '%.*s': no local, parameter, const, or global by that name is in scope here",
            (int)name.len, name.data);
    }
    diag_error(sema_diag_file(module), (int)recv->line, (int)recv->column, buf);
    if (module) module->had_error = true;
}

// Find a module-level `const`/`let` decl named `name` in module `modname`
// (checking both this module's own decls and its imports). Backs
// module-qualified value access `modname.name` (e.g. `keys.keyW`) — the const
// counterpart of resolve_qualified_function. Returns NULL if there is no such
// global, so the caller falls back to ordinary struct-field handling.
static AstDecl* sema_find_module_global(AstModule* module, Str modname, Str name) {
    for (AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind == AST_DECL_GLOBAL_LET && d->module_name
            && (str_eq_cstr(modname, d->module_name) || sema_module_file_component_is(d, modname))  // #816
            && str_eq(d->as.let_decl.name, name)) return d;
    }
    for (const AstImport* imp = module->imports; imp; imp = imp->next) {
        if (!imp->module) continue;
        for (AstDecl* d = imp->module->decls; d; d = d->next) {
            if (d->kind == AST_DECL_GLOBAL_LET && d->module_name
                && str_eq_cstr(modname, d->module_name)
                && str_eq(d->as.let_decl.name, name)) return d;
        }
    }
    return NULL;
}

static char sema_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

// A near-miss name for the "did you mean" suggestion: `typed` is a case-
// insensitive PREFIX or SUFFIX of `candidate`. This matches the camelCase
// accessor rename (`at` -> `copyAt`/`viewAt`/`modAt`, all suffix `at`) and
// prefix typos (`ad` -> `add`) without flagging unrelated names that merely
// contain the letters (`at` inside `truncate`).
static bool sema_name_near(Str candidate, Str typed) {
    if (typed.len == 0 || typed.len > candidate.len) return false;
    bool is_prefix = true, is_suffix = true;
    for (size_t i = 0; i < typed.len; i++) {
        if (sema_lower(candidate.data[i]) != sema_lower(typed.data[i])) is_prefix = false;
        if (sema_lower(candidate.data[candidate.len - typed.len + i]) != sema_lower(typed.data[i])) is_suffix = false;
    }
    return is_prefix || is_suffix;
}

// #927: closest-name suggestion for an unknown MODULE-QUALIFIED call. A small
// Levenshtein distance so `noSuchFunction` finds nothing but a real typo
// (`maxx` -> `max`) is suggested. Capped so an unrelated name is never offered.
static size_t sema_edit_distance(Str a, Str b) {
    size_t n = a.len, m = b.len;
    if (n == 0) return m;
    if (m == 0) return n;
    size_t prev[128], curr[128];
    if (m + 1 > 128) return (n > m ? n : m);  // too long to bother; treat as far
    for (size_t j = 0; j <= m; j++) prev[j] = j;
    for (size_t i = 1; i <= n; i++) {
        curr[0] = i;
        for (size_t j = 1; j <= m; j++) {
            size_t cost = (sema_lower(a.data[i - 1]) == sema_lower(b.data[j - 1])) ? 0 : 1;
            size_t del = prev[j] + 1, ins = curr[j - 1] + 1, sub = prev[j - 1] + cost;
            size_t best = del < ins ? del : ins;
            curr[j] = best < sub ? best : sub;
        }
        for (size_t j = 0; j <= m; j++) prev[j] = curr[j];
    }
    return prev[m];
}

// Track the closest candidate name to `typed` across a scan, keeping the one
// with the smallest edit distance that is still a plausible typo (within a
// third of the longer length, and at least a prefix/suffix near-miss when the
// names are short); a prefix/suffix near-miss outranks any other. `*best_dist`
// starts at SIZE_MAX.
static void sema_consider_suggestion(Str candidate, Str typed, Str* best, size_t* best_dist) {
    if (candidate.len == 0) return;
    size_t d = sema_edit_distance(candidate, typed);
    if (d == 0) return;  // exact match is not a "did you mean"
    size_t longer = candidate.len > typed.len ? candidate.len : typed.len;
    size_t threshold = longer / 3 + 1;
    bool near = sema_name_near(candidate, typed);
    if (d > threshold && !near) return;
    /* A name that holds the typed one whole (`log` -> `naturalLog`) outranks
     * a mere spelling neighbor (`log` -> `cos`) */
    size_t rank = near ? d : d + 1000;
    if (rank < *best_dist) { *best_dist = rank; *best = candidate; }
}

// #927: does ANY visible function named `name` exist (this module or an
// import)? Mirrors #751's "no function by that name is loaded here" test: the
// unknown-qualified-call diagnostic fires only when the name matches nothing,
// so a backend-resolved call (a generic container method, a value-shadow UFCS)
// whose name DOES exist is never wrongly rejected.
static bool sema_any_function_named(AstModule* module, Str name) {
    AstModule* scan[64]; size_t sn = 0; scan[sn++] = module;
    for (const AstImport* imp = module->imports; imp && sn < 64; imp = imp->next)
        if (imp->module) scan[sn++] = imp->module;
    /* (the module's function index, c_decl_index.c: the decls are the whole program's, and a walk
     * of them per call was 2 % of a dev build of 106) */
    for (size_t si = 0; si < sn; si++)
        if (module_index_function_count(scan[si], name) > 0) return true;
    return false;
}


// Does module `qualifier` itself declare a function `name` (any arity)? The
// same qualifier forms resolve_qualified_function accepts: the module path,
// a project folder namespace, or a package module's file component. A
// `Module.name(...)` call resolves ONLY there — a global or builtin of that
// name (`log`) is never what `Math.log(...)` means (#61963793).
static bool sema_module_has_function(AstModule* module, Str qualifier, Str name) {
    for (AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_FUNC || !str_eq(d->as.func_decl.name, name)) continue;
        if (d->module_name && str_eq_cstr(qualifier, d->module_name)) return true;
        char ns[256]; sema_project_namespace(d, ns, sizeof ns);
        if (ns[0] != '\0' && str_eq_cstr(qualifier, ns)) return true;
        const char* slash = d->module_name ? strrchr(d->module_name, '/') : NULL;
        if (slash && str_eq_cstr(qualifier, slash + 1)) return true;
    }
    return false;
}

// The template base name of a type: "List" for a specialized `List_int64_t`,
// the plain name otherwise. Method receivers are declared against the template
// (`this: mod List(T)`), so receiver matching must compare template to template.
static Str sema_struct_template_name(const TypeInfo* type) {
    if (!type) return (Str){0};
    if (type->kind == TYPE_STRUCT && type->as.structure.decl
        && type->as.structure.decl->kind == AST_DECL_TYPE) {
        AstDecl* tmpl = type->as.structure.decl->as.type_decl.generic_template;
        return (tmpl && tmpl->kind == AST_DECL_TYPE)
                   ? tmpl->as.type_decl.name
                   : type->as.structure.decl->as.type_decl.name;
    }
    return type->name;
}

// Render a receiver type for a diagnostic, e.g. "List(Int)". Uses the template
// base name (not the mangled `List_int64_t`) and appends resolved generic
// arguments when the base does not already carry them.
static void sema_receiver_display(const TypeInfo* type, char* buf, size_t cap) {
    if (!type || type->name.len == 0) { snprintf(buf, cap, "the receiver"); return; }
    Str base = sema_struct_template_name(type);
    bool already_generic = memchr(base.data, '(', base.len) != NULL;
    if (!already_generic && type->kind == TYPE_STRUCT
        && type->as.structure.generic_count > 0) {
        size_t pos = 0;
        int n = snprintf(buf, cap, "%.*s(", (int)base.len, base.data);
        pos += n > 0 ? (size_t)n : 0;
        for (size_t i = 0; i < type->as.structure.generic_count && pos < cap; i++) {
            const TypeInfo* arg = type->as.structure.generic_args[i];
            const char* an = (arg && arg->name.len) ? arg->name.data : "?";
            int al = (arg && arg->name.len) ? (int)arg->name.len : 1;
            int m = snprintf(buf + pos, cap - pos, "%s%.*s", i ? ", " : "", al, an);
            pos += m > 0 ? (size_t)m : 0;
        }
        if (pos < cap) snprintf(buf + pos, cap - pos, ")");
    } else {
        snprintf(buf, cap, "%.*s", (int)type->name.len, type->name.data);
    }
}

/* An `opt T` value read as if it were a T: a field (`track.title`) or a
 * method (`track.seconds()`, `text.length()`) on an optional the code has
 * not narrowed. It used to reach the C compiler ("no member named 'title' in
 * 'struct rae_opt_rae_Track'"), or worse, build and read the empty payload of
 * a `none` (0, ""), or read through a null `opt view`. The error names the
 * binding and the narrowing to write. A method is fine when the receiver
 * really is optional for it: `toString` (it formats `none`), or a function of
 * that name whose first parameter is itself `opt`. */
static bool sema_method_takes_opt_receiver(const AstModule* module, Str method) {
    if (str_eq_cstr(method, "toString")) return true;
    size_t count = module_index_function_count(module, method);
    for (size_t k = 0; k < count; k++) {
        const AstDecl* d = module_index_function_at(module, method, count, k);
        const AstParam* first = d ? d->as.func_decl.params : NULL;
        if (first && first->type && first->type->is_opt) return true;
    }
    return false;
}

static void sema_check_unnarrowed_opt(AstModule* module, const AstExpr* expr) {
    const AstExpr* receiver = NULL;
    bool is_method = false;
    if (expr->kind == AST_EXPR_MEMBER) {
        receiver = expr->as.member.object;
    } else if (expr->kind == AST_EXPR_METHOD_CALL) {
        receiver = expr->as.method_call.object;
        is_method = true;
    } else {
        return;
    }
    if (!receiver || !receiver->resolved_type) return;
    /* `opt T` is OPT(T); `opt view T` / `opt mod T` resolve as REF(OPT(T)) */
    const TypeInfo* type = receiver->resolved_type;
    bool reference = false;
    bool is_mod = false;
    if (type->kind == TYPE_REF && type->as.ref.base && type->as.ref.base->kind == TYPE_OPT) {
        reference = true;
        is_mod = type->as.ref.is_mod;
        type = type->as.ref.base;
    }
    if (type->kind != TYPE_OPT) return;
    if (is_method && sema_method_takes_opt_receiver(module, expr->as.method_call.method_name)) return;
    const TypeInfo* target = type->as.opt.base;
    if (target && target->kind == TYPE_REF) {
        reference = true;
        is_mod = target->as.ref.is_mod;
        target = target->as.ref.base;
    }
    Str type_name = target ? target->name : str_from_cstr("T");
    Str used = is_method ? expr->as.method_call.method_name : expr->as.member.member;
    const char* opt_mode = reference ? (is_mod ? "mod " : "view ") : "";
    char message[768];
    if (receiver->kind == AST_EXPR_IDENT) {
        /* A stored optional is narrowed by reference (spec 4.2): a `mod`
         * optional keeps `mod`, everything else is a `view` */
        Str name = receiver->as.ident;
        snprintf(message, sizeof message,
                 "'%.*s' is optional (opt %s%.*s) and may be none: check it before using the %s '%.*s' — "
                 "`if let present: %s%.*s = %.*s { ... }`",
                 (int)name.len, name.data, opt_mode, (int)type_name.len, type_name.data,
                 is_method ? "method" : "field", (int)used.len, used.data,
                 is_mod ? "mod " : "view ", (int)type_name.len, type_name.data,
                 (int)name.len, name.data);
    } else {
        /* A produced optional (a call's result) is narrowed by taking it */
        snprintf(message, sizeof message,
                 "this value is optional (opt %s%.*s) and may be none: check it before using the %s '%.*s' — "
                 "`if let present: %s%.*s = <the call> { ... }`",
                 opt_mode, (int)type_name.len, type_name.data,
                 is_method ? "method" : "field", (int)used.len, used.data,
                 opt_mode, (int)type_name.len, type_name.data);
    }
    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, message);
    module->had_error = true;
}

static void sema_analyze_expr_inner(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr, bool is_value_pos);

/* A call returning nothing, anywhere but s_void_ok_expr, is used as a value —
 * in arithmetic, a binding, an argument — and has none to give (#61963793:
 * `2.0 * Math.log(x: 3.0)` reached clang as `double * void`). */

/* Does every function named like the call `call`, with its arity (a method-style call counts its
 * receiver), return nothing? A call through a module (`Math.log(...)`) is not asked: the lookup is by
 * name across every module, so it would answer for another module's function of that name. */
static bool sema_call_returns_nothing_by_name(const AstModule* module, const AstExpr* call) {
    if (!module) return false;
    Str name = {0};
    size_t argCount = 0;
    if (call->kind == AST_EXPR_METHOD_CALL) {
        name = call->as.method_call.method_name;
        for (const AstCallArg* a = call->as.method_call.args; a; a = a->next) argCount++;
        const AstExpr* object = call->as.method_call.object;
        bool module_qualified = object && object->kind == AST_EXPR_IDENT && object->as.ident.len > 0
                                && object->as.ident.data[0] >= 'A' && object->as.ident.data[0] <= 'Z';
        if (module_qualified) return false;
        argCount++;
    } else {
        const AstExpr* callee = call->as.call.callee;
        if (!callee || callee->kind != AST_EXPR_IDENT) return false;
        name = callee->as.ident;
        for (const AstCallArg* a = call->as.call.args; a; a = a->next) argCount++;
    }
    const SemaNamedFunctions* named = sema_named_functions(module, name);
    size_t candidates = 0;
    for (size_t k = 0; named && k < named->count; k++) {
        const AstFuncDecl* fd = &named->decls[k]->as.func_decl;
        size_t paramCount = 0;
        for (const AstParam* p = fd->params; p; p = p->next) paramCount++;
        bool hasTypeParam = fd->generic_params != NULL;
        if (paramCount != argCount && !hasTypeParam) continue;
        if (fd->returns) return false;
        candidates++;
    }
    return candidates > 0;
}

static void sema_check_void_value(AstModule* module, const AstExpr* expr) {
    if (expr == s_void_ok_expr) return;
    if (expr->kind != AST_EXPR_CALL && expr->kind != AST_EXPR_METHOD_CALL) return;
    /* A call bound to a function with no `ret` type; such a call is left
     * without a resolved type (or typed void) */
    bool returns_nothing = expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC
        && !expr->decl_link->as.func_decl.returns
        && (!expr->resolved_type || expr->resolved_type->kind == TYPE_VOID);
    /* A generic call (`list.removeLast()`) is not resolved here, the backend specializes it: it
     * returns nothing when every function of its name and arity does */
    if (!returns_nothing && !expr->decl_link
        && (!expr->resolved_type || expr->resolved_type->kind == TYPE_VOID))
        returns_nothing = sema_call_returns_nothing_by_name(module, expr);
    if (!returns_nothing) return;
    Str name = {0};
    if (expr->kind == AST_EXPR_METHOD_CALL) name = expr->as.method_call.method_name;
    else if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT) name = expr->as.call.callee->as.ident;
    char message[320];
    snprintf(message, sizeof message,
             "'%.*s' returns nothing, so its call has no value to use here; "
             "call it as a statement of its own",
             (int)name.len, name.data ? name.data : "");
    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, message);
    module->had_error = true;
}

/* What the elements of a List and the values of a map cannot do: a Task has no
 * copy, and optionals have no order. */
static void sema_check_list_call(AstModule* module, SymbolTable* symbols, const AstExpr* expr) {
    Str name = {0};
    const AstExpr* receiver = NULL;
    if (expr->kind == AST_EXPR_METHOD_CALL) {
        name = expr->as.method_call.method_name;
        receiver = expr->as.method_call.object;
    } else if (expr->kind == AST_EXPR_CALL && expr->as.call.callee
               && expr->as.call.callee->kind == AST_EXPR_IDENT && expr->as.call.args) {
        name = expr->as.call.callee->as.ident;
        receiver = expr->as.call.args->value;
    }
    if (!receiver) return;
    bool copies = str_eq_cstr(name, "copyAtDefault") || str_eq_cstr(name, "copyAtFallback");
    /* (kept, a copyAt is refused where it is bound) */
    bool copies_statement = str_eq_cstr(name, "copyAt") && expr == s_void_ok_expr;
    bool orders = str_eq_cstr(name, "sort") || str_eq_cstr(name, "sortDesc");
    bool copies_value = str_eq_cstr(name, "get") || str_eq_cstr(name, "values");
    if (!copies && !copies_statement && !orders && !copies_value) return;
    TypeInfo* list = receiver->resolved_type;
    while (list && list->kind == TYPE_REF) list = list->as.ref.base;
    if (copies_value && expr->kind == AST_EXPR_METHOD_CALL && expr->as.method_call.args
        && receiver->kind == AST_EXPR_IDENT && expr->as.method_call.args->value) {
        /* `StringMap.get(map, k: key)`: the map is the first argument (the
         * receiver is the module, or the type of the same name) */
        TypeInfo* first = expr->as.method_call.args->value->resolved_type;
        while (first && first->kind == TYPE_REF) first = first->as.ref.base;
        if (sema_struct_template_is(first, "StringMap") || sema_struct_template_is(first, "IntMap")) list = first;
    }
    if (copies_value) {
        if ((sema_struct_template_is(list, "StringMap") || sema_struct_template_is(list, "IntMap"))
            && list->as.structure.generic_count == 1
            && sema_typeinfo_holds_task(symbols, list->as.structure.generic_args[0], 0)) {
            sema_report_task_copy(module, s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module),
                                  expr->line, expr->column, NULL,
                                  "out of a map (use 'viewGet'/'modGet')");
        }
        return;
    }
    if (!sema_struct_template_is(list, "List") || list->as.structure.generic_count != 1) return;
    const TypeInfo* element = list->as.structure.generic_args[0];
    const char* file = s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module);
    if ((copies || copies_statement) && sema_typeinfo_holds_task(symbols, element, 0)) {
        sema_report_task_copy(module, file, expr->line, expr->column, NULL,
                              "out of a List (use 'viewAt'/'modAt')");
    }
    const TypeInfo* ordered = element;
    while (ordered && ordered->kind == TYPE_REF) ordered = ordered->as.ref.base;
    if (orders && ordered && (ordered->kind == TYPE_STRUCT || ordered->kind == TYPE_GENERIC_INST)) {
        char message[300];
        snprintf(message, sizeof message,
                 "'%.*s' orders the elements with `<`, which a struct does not have: sort by a field "
                 "with collections/MergeSort (sortOrder, sortOrderByText, applyOrder)",
                 (int)name.len, name.data);
        diag_error(file, (int)expr->line, (int)expr->column, message);
        if (module) module->had_error = true;
    }
    if (orders && element && element->kind == TYPE_OPT) {
        char message[240];
        snprintf(message, sizeof message,
                 "'%.*s' orders the elements, and a `none` is neither before nor after a value: "
                 "sort a list of what is there",
                 (int)name.len, name.data);
        diag_error(file, (int)expr->line, (int)expr->column, message);
        if (module) module->had_error = true;
    }
}

/* `copy T` of a generic function where T holds a Task: a declared `copy Task(Int)`
 * is refused at the declaration, a T is known at the call. */
static void sema_check_task_copy_arguments(AstModule* module, SymbolTable* symbols, const AstExpr* expr) {
    const AstCallArg* arg = NULL;
    bool method = expr->kind == AST_EXPR_METHOD_CALL;
    if (method) arg = expr->as.method_call.args;
    else if (expr->kind == AST_EXPR_CALL) arg = expr->as.call.args;
    else return;
    const AstDecl* decl = expr->decl_link;
    if (!decl) {
        /* a generic call the backend resolves: the one generic function of that
         * name and number of parameters */
        Str name = {0};
        if (method) name = expr->as.method_call.method_name;
        else if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT) name = expr->as.call.callee->as.ident;
        size_t count = method ? 1 : 0;
        for (const AstCallArg* a = arg; a; a = a->next) count++;
        for (Symbol* curr = name.len > 0 ? symbol_table_first(symbols, name) : NULL; curr; curr = curr->sameNext) {
            const AstDecl* d = curr->decl;
            if (!d || d->kind != AST_DECL_FUNC || !d->as.func_decl.generic_params) continue;
            size_t params = 0;
            for (const AstParam* p = d->as.func_decl.params; p; p = p->next) params++;
            if (params != count) continue;
            if (decl) return;
            decl = d;
        }
    }
    if (!decl || decl->kind != AST_DECL_FUNC) return;
    const AstFuncDecl* fd = &decl->as.func_decl;
    if (fd->specialization_args && fd->generic_template && fd->generic_template->kind == AST_DECL_FUNC)
        fd = &fd->generic_template->as.func_decl;
    if (!fd->generic_params) return;
    const AstParam* param = fd->params;
    if (method && param) param = param->next;
    for (; param && arg; param = param->next, arg = arg->next) {
        /* (a `none` holds nothing to copy) */
        if (!param->type || !param->type->is_copy || !arg->value || arg->value->kind == AST_EXPR_NONE) continue;
        TypeInfo* type = arg->value->resolved_type;
        while (type && type->kind == TYPE_REF) type = type->as.ref.base;
        if (!sema_typeinfo_holds_task(symbols, type, 0)) continue;
        sema_report_task_copy(module, s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module),
                              arg->value->line, arg->value->column, NULL, "through a 'copy' parameter");
    }
}

/* A method call on a module (`Profile.maybeAutoStart(profiler:)`, `Query.query(table:)`) that analysis left
 * without a type: when the module's functions of that name and argument count all answer one type, the
 * same in every instance, the call is of it */
static void sema_type_module_method_call(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr) {
    (void)symbols;
    if (!expr->resolved_type && expr->as.method_call.object && expr->as.method_call.object->kind == AST_EXPR_IDENT
        && !expr->as.method_call.object->resolved_type && sema_is_module_name(module, expr->as.method_call.object->as.ident)) {
        size_t call_args = 0;
        for (AstCallArg* ca = expr->as.method_call.args; ca; ca = ca->next) call_args++;
        Str method = expr->as.method_call.method_name;
        size_t named_count = module_index_function_count(module, method);
        TypeInfo* by_name = NULL; bool one_type = true; bool any = false;
        for (size_t k = 0; k < named_count && one_type; k++) {
            const AstDecl* d = module_index_function_at(module, method, named_count, k);
            if (d->as.func_decl.specialization_args) continue;
            size_t params = 0;
            for (const AstParam* p = d->as.func_decl.params; p; p = p->next)
                if (!(p->type && str_eq_cstr(get_base_type_name(p->type), "type"))) params++;  /* (`T: type` is none) */
            if (params != call_args) continue;
            if (d->as.func_decl.returns && d->as.func_decl.returns->next) { one_type = false; break; }
            /* (resolved where it was declared) */
            TypeInfo* answer = !d->as.func_decl.returns ? type_get_void(ctx->type_registry)
                : d->as.func_decl.generic_params && sema_type_ref_names_params(d->as.func_decl.returns->type, d->as.func_decl.generic_params) ? NULL
                : d->as.func_decl.returns->type ? d->as.func_decl.returns->type->resolved_type : NULL;
            if (!answer || (any && answer != by_name)) { one_type = false; break; }
            by_name = answer; any = true;
        }
        if (any && one_type && by_name && (by_name->kind == TYPE_VOID || sema_type_is_concrete(by_name, 0)))
            expr->resolved_type = by_name;
    }
}

/* A call the backend reads with its type still first among the arguments: the enum
 * intrinsics, sizeof and Array; and a type written as a call, which is no call */
static bool sema_call_is_intrinsic(SymbolTable* symbols, const AstExpr* call) {
    if (!call->as.call.callee || call->as.call.callee->kind != AST_EXPR_IDENT) return false;
    /* a type written as a call (`IntMapEntry(V)` in `sizeof(...)`, a copy's `List(Int)`): no call */
    if (call->is_written_out || sema_arg_is_type_name(symbols, call->as.call.callee)) return true;
    Str name = call->as.call.callee->as.ident;
    return str_eq_cstr(name, "enumFromName") || str_eq_cstr(name, "enumName") || str_eq_cstr(name, "enumMembers")
        || str_eq_cstr(name, "enumCount") || str_eq_cstr(name, "sizeof") || str_eq_cstr(name, "Array");
}

/* In an instance's copy, a type parameter the copy left as its name (one bound to an optional):
 * its type argument, from the copy's specialization_args; NULL for anything else (as the
 * backend's c_clone_type_parameter) */
static const AstTypeRef* sema_clone_type_parameter(const AstExpr* value) {
    if (!value || value->kind != AST_EXPR_IDENT || !s_current_func) return NULL;
    const AstDecl* template_decl = s_current_func->generic_template;
    if (!template_decl || template_decl->kind != AST_DECL_FUNC) return NULL;
    const AstTypeRef* arg = s_current_func->specialization_args;
    for (const AstIdentifierPart* param = template_decl->as.func_decl.generic_params; param && arg;
         param = param->next, arg = arg->next)
        if (str_eq(param->text, value->as.ident)) return arg;
    return NULL;
}

static void sema_analyze_expr(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr, bool is_value_pos) {
    if (!expr) return;
    sema_analyze_expr_inner(ctx, module, symbols, expr, is_value_pos);
    if (expr->kind == AST_EXPR_CALL || expr->kind == AST_EXPR_METHOD_CALL)
        sema_decide_instance(ctx, module, symbols, expr);
    else if (expr->kind == AST_EXPR_COLLECTION_LITERAL || expr->kind == AST_EXPR_LIST)
        sema_literal_instances(ctx, module, symbols, expr->resolved_type);
    if (expr->kind == AST_EXPR_METHOD_CALL && !expr->resolved_type) sema_type_module_method_call(ctx, module, symbols, expr);
    if (expr->kind == AST_EXPR_CALL || expr->kind == AST_EXPR_METHOD_CALL) {
        const AstDecl* callee = expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC ? expr->decl_link
            : expr->decl_link ? NULL : sema_generic_results_callee(ctx, module, symbols, expr);
        if (callee && sema_several_results_as_value(module, expr, callee)) {
            expr->resolved_type = NULL;
            return;
        }
    }
    sema_check_task_copy_arguments(module, symbols, expr);
    sema_check_list_call(module, symbols, expr);
    sema_check_unnarrowed_opt(module, expr);
    sema_check_void_value(module, expr);
    /* A type written as the first argument of a call (`createList(Int, cap: 4)`) is its type
     * argument: moved into the call's generic_args once the call is analyzed, so the backend
     * reads it there (until 0.4.166 the backend hoisted it itself). An intrinsic
     * (`enumFromName(E, name:)`, `sizeof(T)`, `Array(T, cap:)`) keeps its type where it reads it. */
    if (expr->kind == AST_EXPR_CALL && !expr->as.call.generic_args && expr->as.call.args
        && expr->as.call.args->value) {
        /* in an instance's copy, a type parameter it left as its name (one bound to an optional,
         * which has no spelling as an expression) is the instance's type argument (such a call
         * has no instance of its own: the backend binds it by name) */
        const AstTypeRef* clone_arg = sema_clone_type_parameter(expr->as.call.args->value);
        AstTypeRef* written = NULL;
        if (sema_call_is_intrinsic(symbols, expr)) {
            /* read with its type first */
        } else if (clone_arg) {
            written = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
            *written = *clone_arg;
            written->next = NULL;
        } else if (expr->as.call.args->value->is_written_out
                   || sema_arg_is_type_name(symbols, expr->as.call.args->value)) {
            /* (a type an instance's copy wrote out is one, whatever this file can name) */
            written = sema_type_ref_of_expr(ctx, expr->as.call.args->value);
        }
        if (written) {
            expr->as.call.generic_args = written;
            expr->as.call.args = expr->as.call.args->next;
        }
    }
}

/* ---- the derived binary encoding (c_binary.c, docs/wasm-interfaces.md) ---- */

static void sema_binary_error(AstModule* module, const AstExpr* expr, const char* message) {
    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, message);
    if (module) module->had_error = true;
}

/* A struct type that can cross, or false with the error reported. A generic
 * parameter passes: its instantiation is checked by the C backend. */
static bool sema_binary_struct_ok(CompilerContext* ctx, AstModule* module, const AstExpr* expr,
                                  TypeInfo* type, const char* call) {
    while (type && type->kind == TYPE_REF) type = type->as.ref.base;
    if (!type || type->kind == TYPE_GENERIC_PARAM || type->kind == TYPE_UNKNOWN) return true;
    char message[1024];
    bool is_struct = (type->kind == TYPE_STRUCT || type->kind == TYPE_GENERIC_INST)
        && type->as.structure.decl && type->as.structure.decl->kind == AST_DECL_TYPE
        && !sema_struct_template_is(type, "List");
    if (!is_struct) {
        AstTypeRef* written = sema_type_ref_of(ctx, type);
        const char* spelled = written ? binary_schema_text(ctx, written) : NULL;
        if (!spelled || !*spelled || strchr(spelled, '?')) spelled = NULL;
        snprintf(message, sizeof message,
                 "%s is derived for struct types; %.*s is not one (wrap the value in a type)",
                 call, spelled ? (int)strlen(spelled) : (int)type->name.len, spelled ? spelled : type->name.data);
        sema_binary_error(module, expr, message);
        return false;
    }
    AstTypeRef* ref = sema_type_ref_of(ctx, type);
    if (ref && !binary_type_crossable(ctx, ref, message, sizeof message)) {
        sema_binary_error(module, expr, message);
        return false;
    }
    return true;
}

/* `value.toBinary()` -> List(UInt8) and `T.fromBinary(bytes:)` -> opt T. */
static bool sema_binary_method(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr) {
    Str method = expr->as.method_call.method_name;
    AstExpr* object = expr->as.method_call.object;
    if (str_eq_cstr(method, "toBinary") && !expr->as.method_call.args) {
        if (!object->resolved_type) return false;
        sema_binary_struct_ok(ctx, module, expr, object->resolved_type, "toBinary");
        expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, (AstTypeRef*)binary_bytes_type(ctx));
        return true;
    }
    if (str_eq_cstr(method, "fromBinary") && object->kind == AST_EXPR_IDENT) {
        TypeInfo* built = sema_type_qualifier_type(ctx, module, symbols, object);
        if (!built) return false;
        AstCallArg* arg = expr->as.method_call.args;
        if (!arg || arg->next || !str_eq_cstr(arg->name, "bytes")) {
            sema_binary_error(module, expr, "fromBinary takes one argument, the encoded bytes: T.fromBinary(bytes: bytes)");
            expr->resolved_type = type_get_opt(ctx->type_registry, built);
            return true;
        }
        sema_binary_struct_ok(ctx, module, expr, built, "fromBinary");
        TypeInfo* bytes_type = sema_resolve_type_internal(ctx, module, symbols, (AstTypeRef*)binary_bytes_type(ctx));
        ensure_type_match(ctx, bytes_type, &arg->value);
        expr->resolved_type = type_get_opt(ctx->type_registry, built);
        return true;
    }
    return false;
}

/* binarySchemaHash(T) / binarySchemaText(T) become the literal; false (with
 * the error reported) when the argument is not one concrete crossable type. */
static bool sema_fold_binary_schema(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr) {
    bool is_hash = str_eq_cstr(expr->as.call.callee->as.ident, "binarySchemaHash");
    expr->resolved_type = is_hash ? type_get_int(ctx->type_registry) : type_get_string(ctx->type_registry);
    AstCallArg* ta = expr->as.call.args;
    if (!ta || ta->next || ta->name.len != 0 || !ta->value || ta->value->kind != AST_EXPR_IDENT) {
        sema_binary_error(module, expr, is_hash ? "binarySchemaHash takes one type: binarySchemaHash(Frame)"
                                                : "binarySchemaText takes one type: binarySchemaText(Frame)");
        return false;
    }
    AstTypeRef* named = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef)); memset(named, 0, sizeof *named);
    named->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart)); memset(named->parts, 0, sizeof *named->parts);
    named->parts->text = ta->value->as.ident;
    named->line = ta->value->line; named->column = ta->value->column;
    TypeInfo* type = sema_resolve_type_internal(ctx, module, symbols, named);
    named->resolved_type = type;
    if (type && type->kind == TYPE_GENERIC_PARAM) {
        sema_binary_error(module, expr, "binarySchemaHash / binarySchemaText need a concrete type, not a type parameter");
        return false;
    }
    char message[1024];
    if (!binary_type_crossable(ctx, named, message, sizeof message)) {
        sema_binary_error(module, expr, message);
        return false;
    }
    const char* text = binary_schema_text(ctx, named);
    char* literal = arena_alloc(ctx->ast_arena, 32);
    expr->decl_link = NULL;
    if (!is_hash) {
        expr->kind = AST_EXPR_STRING;
        expr->as.string_lit = str_from_cstr(text);
        return true;
    }
    int64_t hash = binary_schema_hash(text);
    if (hash >= 0) {
        snprintf(literal, 32, "%lld", (long long)hash);
        expr->kind = AST_EXPR_INTEGER;
        expr->as.integer = str_from_cstr(literal);
        return true;
    }
    /* A negative hash is unary minus on its magnitude, the way `-5` parses. */
    snprintf(literal, 32, "%llu", (unsigned long long)(-(uint64_t)hash));
    AstExpr* magnitude = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    memset(magnitude, 0, sizeof *magnitude);
    magnitude->kind = AST_EXPR_INTEGER;
    magnitude->as.integer = str_from_cstr(literal);
    magnitude->line = expr->line; magnitude->column = expr->column;
    expr->kind = AST_EXPR_UNARY;
    memset(&expr->as.unary, 0, sizeof expr->as.unary);
    expr->as.unary.op = AST_UNARY_NEG;
    expr->as.unary.operand = magnitude;
    return true;
}

/* `numbers.add(value: 3)` is List's `add(this:, value:)`, not a function of the
 * program that only happens to take a List first (`add(list:, value:)`): a
 * function without `this` gives way to one with it, for this receiver and these
 * argument names. */
static bool sema_yields_to_method(SymbolTable* symbols, const AstDecl* decl, const AstExpr* call) {
    const AstParam* first = decl->as.func_decl.params;
    if (first && str_eq_cstr(first->name, "this")) return false;
    const TypeInfo* receiver = call->as.method_call.object->resolved_type;
    while (receiver && receiver->kind == TYPE_REF) receiver = receiver->as.ref.base;
    if (!receiver) return false;
    Str receiver_base = sema_struct_template_name((TypeInfo*)receiver);
    if (receiver_base.len == 0) receiver_base = receiver->kind == TYPE_STRING ? str_from_cstr("String") : receiver->name;
    for (Symbol* curr = symbol_table_first(symbols, decl->as.func_decl.name); curr; curr = curr->sameNext) {
        const AstDecl* d = curr->decl;
        if (!d || d == decl || d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
        if (!sema_decl_visible(s_current_decl_origin, d)) continue;
        const AstParam* p = d->as.func_decl.params;
        if (!p || !str_eq_cstr(p->name, "this") || !str_eq(get_base_type_name(p->type), receiver_base)) continue;
        const AstCallArg* a = call->as.method_call.args;
        bool fits = true;
        for (p = p->next; p && a && fits; p = p->next, a = a->next)
            fits = a->name.len == 0 || str_eq(a->name, p->name);
        if (fits && !p && !a) return true;
    }
    return false;
}

/* Set once a function of the program has a default parameter (sema_defaults.inc) */
static bool s_any_param_defaults = false;
static bool sema_receiver_fits(const AstDecl* d, TypeInfo* receiver);
static AstTypeRef* sema_generic_types(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl,
                                      TypeInfo* receiver, const AstCallArg* args, AstTypeRef* written, int depth);
#include "sema_defaults.inc"

static void sema_analyze_expr_inner(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr, bool is_value_pos) {
    if (!expr) return;
    switch (expr->kind) {
        case AST_EXPR_IDENT: {
            Symbol* sym = symbol_table_lookup(symbols, expr->as.ident);
            /* A function is never a value: a name read as one that finds a function first
             * (another module's, one this file never opens) means the module-level const
             * of that name visible here, when there is one (lib/ui/fileBrowser's
             * `peekBytes` const in a program declaring `func peekBytes`). */
            if (is_value_pos && sym && sym->decl && sym->decl->kind == AST_DECL_FUNC) {
                Symbol* global = sema_resolve_bare_global(symbols, expr->as.ident, s_current_decl_origin,
                                                          module, expr->line, expr->column);
                if (global) sym = global;
            }
            if (sym && sym->decl && sym->decl->kind == AST_DECL_GLOBAL_LET) {
                // A module global (not a local shadowing it): pick it by
                // visibility, not by symbol-table order, and bind it so the
                // backend emits that module's symbol.
                Symbol* global = sema_resolve_bare_global(symbols, expr->as.ident, s_current_decl_origin,
                                                          module, expr->line, expr->column);
                if (global) {
                    sym = global;
                    expr->decl_link = global->decl;
                } else if (sym->decl->module_name && sema_module_globally_imported(sym->decl->module_name) &&
                           !sema_file_declares_package(s_current_decl_origin, sym->decl, /*require_open=*/true)) {
                    /* `Target` is imported everywhere but opened nowhere: its
                     * names are written qualified */
                    char buf[256];
                    snprintf(buf, sizeof(buf), "'%.*s' is in module %s, which is not opened here: write `%s.%.*s`",
                             (int)expr->as.ident.len, expr->as.ident.data, sym->decl->module_name,
                             sym->decl->module_name, (int)expr->as.ident.len, expr->as.ident.data);
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                    module->had_error = true;
                    return;
                }
            }
            if (sym) {
                // #970: a function name is not a VALUE (Rae has no first-class
                // functions), so a bare `now` / `now.method()` / `now as T`
                // where `now` names a function — often a since-removed
                // parameter whose name now collides with a function, the #950
                // case — is an error, not a NULL-typed pass-through that only
                // gcc catches. Not in callee position (is_value_pos is false
                // there). Type/enum symbols ARE valid here (a namespace before
                // `.member`, the `List.create` sugar), so only FUNC is barred.
                if (is_value_pos && sym->decl && sym->decl->kind == AST_DECL_FUNC) {
                    char buf[256];
                    snprintf(buf, sizeof(buf),
                        "'%.*s' names a function, not a value: a bare function name is not a value in Rae; call it as %.*s(...), or this name may refer to a binding that no longer exists",
                        (int)expr->as.ident.len, expr->as.ident.data,
                        (int)expr->as.ident.len, expr->as.ident.data);
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                    if (module) module->had_error = true;
                }
                /* a module-level const or let is registered before the types are, so its type
                 * is resolved where it is first read */
                if (!sym->type && sym->decl && sym->decl->kind == AST_DECL_GLOBAL_LET && sym->decl->as.let_decl.type)
                    sym->type = sema_resolve_type_internal(ctx, module, symbols, sym->decl->as.let_decl.type);
                expr->resolved_type = sym->type; break;
            }
            // #914: an identifier read as a VALUE (not a call callee, and not the
            // qualifier before a `.member`/`.method(...)` — those name a module or
            // a type/namespace, never a value binding, and are diagnosed by the
            // call/qualifier resolvers above with a more precise message) that
            // matches no local, parameter, const, or global here would previously
            // fall through silently: resolved_type stayed NULL and the C backend
            // emitted `rae_<name>` by bare name, so the only error was gcc's
            // cryptic "use of undeclared identifier" at the very end of the
            // pipeline. A `__`-prefixed name is a backend intrinsic with no decl
            // (mirrors the #821 callee exemption) and is exempt, and so is a bare
            // PRIMITIVE type name (`List.create(Int, cap: n)`, the type-argument-
            // as-value sugar `sema_arg_is_type_name` already recognizes) — a
            // user-declared type/enum is already a Symbol with a decl, from the
            // module-level pre-population pass, so only primitives need this.
            if (is_value_pos
                && !(expr->as.ident.len >= 2 && expr->as.ident.data[0] == '_' && expr->as.ident.data[1] == '_')
                && !sema_arg_is_type_name(symbols, expr)) {
                char buf[256];
                snprintf(buf, sizeof(buf),
                    "unknown value '%.*s': no local, parameter, const, or global by that name is in scope here",
                    (int)expr->as.ident.len, expr->as.ident.data);
                diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                if (module) module->had_error = true;
            }
            break;
        }
        case AST_EXPR_INTEGER: expr->resolved_type = type_get_int(ctx->type_registry); break;
        case AST_EXPR_FLOAT: expr->resolved_type = type_get_float(ctx->type_registry); break;
        case AST_EXPR_BOOL: expr->resolved_type = type_get_bool(ctx->type_registry); break;
        case AST_EXPR_STRING: expr->resolved_type = type_get_string(ctx->type_registry); break;
        case AST_EXPR_CHAR: expr->resolved_type = type_get_char(ctx->type_registry); break;
        case AST_EXPR_BINARY:
            sema_analyze_expr(ctx, module, symbols, expr->as.binary.lhs, true); sema_analyze_expr(ctx, module, symbols, expr->as.binary.rhs, true);
            /* A literal next to an f32 value is f32 too (sema_mark_f32_literal). */
            if ((expr->as.binary.op >= AST_BIN_ADD && expr->as.binary.op <= AST_BIN_MOD)
                || (expr->as.binary.op >= AST_BIN_LT && expr->as.binary.op < AST_BIN_AND)) {
                if (sema_is_numeric_literal(expr->as.binary.lhs) && sema_expr_is_f32_value(expr->as.binary.rhs))
                    sema_mark_f32_literal(expr->as.binary.lhs);
                if (sema_is_numeric_literal(expr->as.binary.rhs) && sema_expr_is_f32_value(expr->as.binary.lhs))
                    sema_mark_f32_literal(expr->as.binary.rhs);
            }
            /* An integer literal beside a typed integer operand takes that
             * operand's type (`small + 400` is UInt8 arithmetic), so it must
             * fit it. */
            if (expr->as.binary.op >= AST_BIN_ADD && expr->as.binary.op <= AST_BIN_MOD) {
                const TypeInfo* lhs_type = sema_strip_ref(expr->as.binary.lhs->resolved_type);
                const TypeInfo* rhs_type = sema_strip_ref(expr->as.binary.rhs->resolved_type);
                bool lhs_literal = sema_is_numeric_literal(expr->as.binary.lhs);
                bool rhs_literal = sema_is_numeric_literal(expr->as.binary.rhs);
                if (rhs_literal && !lhs_literal) sema_check_int_literal_fits(expr->as.binary.rhs, lhs_type);
                else if (lhs_literal && !rhs_literal) sema_check_int_literal_fits(expr->as.binary.lhs, rhs_type);
                /* `small + (1 as UInt8)`: the left side already types a literal
                 * on the right. Not the other way round: the expression takes
                 * its LEFT operand's type, so in `(0.0 as Float64) - x` the
                 * cast is what makes the whole expression Float64. */
                bool lhs_typed = !lhs_literal && expr->as.binary.lhs->kind != AST_EXPR_CAST;
                if (lhs_typed) sema_check_redundant_literal_cast(expr->as.binary.rhs, lhs_type);
            }
            /* A divisor that is a compile-time integer zero is an error here,
             * not a trap later: `x / 0`, `x % 0`, `x / (1 - 1)`, `x / zeroConst`
             * (docs/integer-semantics.md). A float zero is left to the
             * runtime — `x / 0.0` is an IEEE infinity, not a foot gun. */
            if (expr->as.binary.op == AST_BIN_DIV || expr->as.binary.op == AST_BIN_MOD) {
                ConstResult divisor = const_eval(symbols, expr->as.binary.rhs);
                if (divisor.ok && divisor.numeric && !divisor.is_float && divisor.i == 0) {
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                               expr->as.binary.op == AST_BIN_DIV
                                   ? "division by zero: the divisor is the constant 0"
                                   : "division by zero: the modulus is the constant 0");
                    module->had_error = true;
                }
            }
            /* `<`, `<=`, `>`, `>=` order numbers, Chars and Strings (byte order, as
             * String.compare); a struct has no order, and C cannot compare two of them. In a
             * generic instance it is a follow-on when the program already has an error (a
             * struct List's sort() is refused at its call, not in List.rae's sortBefore). */
            if (!(s_instance_depth > 0 && module && module->had_error) && (expr->as.binary.op == AST_BIN_LT || expr->as.binary.op == AST_BIN_LE
                || expr->as.binary.op == AST_BIN_GT || expr->as.binary.op == AST_BIN_GE)) {
                const TypeInfo* sides[2] = { sema_strip_ref(expr->as.binary.lhs->resolved_type),
                                             sema_strip_ref(expr->as.binary.rhs->resolved_type) };
                for (int side = 0; side < 2; side++) {
                    const TypeInfo* operand = sides[side];
                    if (!operand || (operand->kind != TYPE_STRUCT && operand->kind != TYPE_GENERIC_INST)) continue;
                    const char* op = expr->as.binary.op == AST_BIN_LT ? "<" : expr->as.binary.op == AST_BIN_LE ? "<="
                                   : expr->as.binary.op == AST_BIN_GT ? ">" : ">=";
                    char message[240];
                    snprintf(message, sizeof message,
                             "`%s` orders numbers, Chars and Strings, and a struct has no order: compare "
                             "one of its fields", op);
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, message);
                    if (module) module->had_error = true;
                    break;
                }
            }
            if (expr->as.binary.op >= AST_BIN_LT && expr->as.binary.op <= AST_BIN_OR) expr->resolved_type = type_get_bool(ctx->type_registry);
            /* Arithmetic on references yields a VALUE, not a reference. Taking
             * the lhs type verbatim made `a - b` inherit `view Float64` when a
             * was a `view` parameter, which then read as a non-numeric type:
             * `(a - b) as Float` was rejected as an unsupported conversion,
             * while the identical expression over locals compiled. */
            else if (expr->as.binary.lhs && expr->as.binary.lhs->resolved_type) expr->resolved_type = sema_strip_ref(expr->as.binary.lhs->resolved_type);
            break;
        case AST_EXPR_CAST: {
            sema_analyze_expr(ctx, module, symbols, expr->as.cast.operand, true);
            TypeInfo* target = sema_resolve_type_internal(ctx, module, symbols, expr->as.cast.target);
            expr->resolved_type = target;
            /* Strip refs: casting a value read through `view`/`mod` is a cast
             * of the value. Without this, `now as Float` on a `view Float64`
             * parameter was rejected outright. */
            TypeInfo* src = expr->as.cast.operand ? sema_strip_ref(expr->as.cast.operand->resolved_type) : NULL;
            if (target && src) {
                /* `as` converts numeric representations. It is not a
                 * type-system escape hatch: anything else is rejected. */
                bool ok = sema_is_numeric_kind(target->kind) && sema_is_numeric_kind(src->kind);
                if (!ok && target->kind == src->kind) ok = true; /* Float as Float32: same type, no-op */
                if (!ok) {
                    /* Enums are int-backed, so `index as ClipKind` is valid — the
                     * C cast is a no-op (both are int64_t); an out-of-range Int
                     * simply matches no `case` and toString()s to "". Enums have
                     * no dedicated TypeInfo (they resolve to Void in sema), so
                     * detect the target enum from its syntactic type ref. */
                    if (sema_typeref_is_enum(symbols, expr->as.cast.target)
                        && sema_is_numeric_kind(src->kind)) ok = true;
                }
                /* In an instance of a generic function, a Bool is stored as the
                 * number it is in C (Atomic(Bool)): its `value as Int` and
                 * `bits as T` were written for every T */
                if (!ok && s_instance_depth > 0
                    && ((target->kind == TYPE_BOOL && sema_is_numeric_kind(src->kind))
                        || (src->kind == TYPE_BOOL && sema_is_numeric_kind(target->kind)))) ok = true;
                if (!ok) {
                    const char* cf = s_current_decl_origin ? s_current_decl_origin : NULL;
                    diag_error(cf, (int)expr->line, (int)expr->column,
                               "unsupported conversion: `as` converts between numeric types");
                    if (s_current_module) s_current_module->had_error = true;
                }
            }
            break;
        }
        case AST_EXPR_UNARY:
            {
                const AstExpr* saved_void_ok = s_void_ok_expr;
                const AstExpr* saved_spawned = s_spawned_call;
                if (expr->as.unary.op == AST_UNARY_SPAWN) s_void_ok_expr = expr->as.unary.operand;
                if (expr->as.unary.op == AST_UNARY_SPAWN) s_spawned_call = expr->as.unary.operand;
                sema_analyze_expr(ctx, module, symbols, expr->as.unary.operand, true);
                s_void_ok_expr = saved_void_ok;
                s_spawned_call = saved_spawned;
            }
            if (expr->as.unary.op == AST_UNARY_NOT) expr->resolved_type = type_get_bool(ctx->type_registry);
            else if (expr->as.unary.op == AST_UNARY_VIEW || expr->as.unary.op == AST_UNARY_MOD) {
                if (expr->as.unary.operand->resolved_type) expr->resolved_type = type_get_ref(ctx->type_registry, expr->as.unary.operand->resolved_type, expr->as.unary.op == AST_UNARY_MOD);
            } else if (expr->as.unary.op == AST_UNARY_SPAWN) {
                // `spawn f()` evaluates to a Task(T) where T is f's return
                // type. Reading the result is the explicit `task.get()`. A
                // void-returning callee still yields a Task (Task(void)) so a
                // bare `spawn f()` statement is recognized and joined on drop.
                sema_spawn_method_call(module, symbols, expr->as.unary.operand);
                sema_spawn_generic_call(ctx, module, symbols, expr, expr->as.unary.operand);
                TypeInfo* inner = expr->as.unary.operand->resolved_type;
                if (!inner) inner = type_get_void(ctx->type_registry);
                expr->resolved_type = type_get_task(ctx->type_registry, inner);
                // `spawn thread` needs threads: the browser build has none
                // (docs/realtime-language-design.md §6.6.1)
                if (expr->as.unary.spawn_thread && sema_build_target_os_is(module, "web")) {
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                               "the browser build has no threads, and `spawn thread` starts one; "
                               "keep this spawn out of the browser build with `when Target.isNative`");
                    if (module) module->had_error = true;
                }
                // Spawn-boundary capture safety. OP_SPAWN shallow-moves each
                // argument onto the new thread, so a borrow (view/mod) of
                // heap data would alias the parent across threads. Borrowed
                // params are only safe for value types with no heap payload:
                // scalars (Int/Float/Bool/Char) and enums (tagged integers),
                // which the VM treats as value types. String/List/Map/struct/
                // Buffer borrows are rejected — pass them as own or copy.
                AstExpr* sp_call = expr->as.unary.operand;
                // A spawn does NOT move an `own` argument: the spawn site
                // deep-copies a caller lvalue for the worker (513), so the
                // caller keeps its value. Undo the move mark sema_check_own_args
                // put on the inner call's arguments.
                if (sp_call && sp_call->kind == AST_EXPR_CALL) {
                    for (AstCallArg* sa = sp_call->as.call.args; sa; sa = sa->next) sa->moves_local = false;
                }
                /* Inside a taskScope, `view` arguments of places that outlive
                 * it are lent instead (docs/lightweight-spawn-design.md
                 * §14.2): checked, and frozen, here */
                bool lends = sp_call && sp_call->kind == AST_EXPR_CALL &&
                    sema_spawn_lends(ctx, module, symbols, expr, sp_call);
                if (!lends && sp_call && sp_call->kind == AST_EXPR_CALL && sp_call->decl_link &&
                    sp_call->decl_link->kind == AST_DECL_FUNC) {
                    for (AstParam* p = sp_call->decl_link->as.func_decl.params; p; p = p->next) {
                        if (!p->type || !(p->type->is_view || p->type->is_mod)) continue;
                        TypeInfo* bt = sema_resolve_type_internal(ctx, module, symbols, p->type);
                        if (bt && bt->kind == TYPE_REF) bt = bt->as.ref.base;
                        bool scalar = bt && (bt->kind == TYPE_INT || bt->kind == TYPE_FLOAT ||
                                             bt->kind == TYPE_BOOL || bt->kind == TYPE_CHAR);
                        // Enums are value types (no heap), so a borrowed enum is
                        // as safe as a borrowed scalar. Detect by the param's
                        // type name resolving to an enum declaration.
                        bool is_enum = false;
                        if (!scalar && p->type->parts && p->type->parts->text.len > 0) {
                            Symbol* tsym = symbol_table_lookup(symbols, p->type->parts->text);
                            if (tsym && tsym->decl && tsym->decl->kind == AST_DECL_ENUM) is_enum = true;
                        }
                        if (!scalar && !is_enum) {
                            char buf[256];
                            snprintf(buf, sizeof(buf),
                                "cannot spawn: parameter '%.*s' is a %s of non-scalar data, "
                                "which would be shared across the task boundary; pass it as own or copy%s",
                                (int)p->name.len, p->name.data, p->type->is_mod ? "mod" : "view",
                                p->type->is_mod ? "" : " (inside a taskScope, a view of a local declared before "
                                "it, or of a parameter, may be lent)");
                            diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                            module->had_error = true;
                        }
                    }
                }
            } else if (expr->as.unary.operand->resolved_type) expr->resolved_type = expr->as.unary.operand->resolved_type;
            break;
        case AST_EXPR_CALL: {
            if (expr->is_written_out) {  /* a type, not a call */
                expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, sema_type_ref_of_expr(ctx, expr));
                break;
            }
            /* `load(prefix: x)` of `load(prefix:, facesOnly: = false)`: the defaults written in */
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && !sema_fill_defaults(ctx, module, symbols, expr->as.call.callee->as.ident, &expr->as.call.args,
                                       SEMA_DEFAULT_PLAIN, sema_default_bare_candidate, NULL, expr->line, expr->column)) {
                expr->resolved_type = type_get_void(ctx->type_registry);
                break;
            }
            // #960: `enumFromName(E, name: s)` — compile-time plain function, one
            // per enum: the member of `E` spelled `s`, as `opt E` (none when no
            // member has that name). `E` may be a generic parameter; the backend
            // then resolves it per instantiation (a non-enum instantiation is
            // always none, so a generic decoder may try the enum path last).
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && str_eq_cstr(expr->as.call.callee->as.ident, "enumFromName")) {
                AstCallArg* ta = expr->as.call.args;
                AstCallArg* na = ta ? ta->next : NULL;
                if (!ta || !na || na->next || ta->name.len != 0 || !ta->value
                    || !sema_names_enum_type(ta->value) || !na->value
                    || !str_eq_cstr(na->name, "name")) {
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                               "enumFromName takes an enum type and `name: String` — enumFromName(Kind, name: text)");
                    module->had_error = true;
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    break;
                }
                sema_analyze_expr(ctx, module, symbols, na->value, true);
                ensure_type_match(ctx, type_get_string(ctx->type_registry), &na->value);
                AstTypeRef* etr = sema_type_ref_of_expr(ctx, ta->value);
                TypeInfo* et = sema_resolve_type_internal(ctx, module, symbols, etr);
                // A generic parameter: unresolved in the template, or bound to a
                // concrete type (decl-less symbol) in a sema specialization.
                Symbol* esym = symbol_table_lookup(symbols, etr->parts->text);
                bool is_generic = ta->value->is_written_out || (et && et->kind == TYPE_GENERIC_PARAM) || (esym && !esym->decl);
                if (!is_generic && !sema_typeref_is_enum(symbols, etr)) {
                    diag_error(sema_diag_file(module), (int)ta->value->line, (int)ta->value->column,
                               "enumFromName requires an enum type (or a generic type parameter)");
                    module->had_error = true;
                }
                expr->resolved_type = type_get_opt(ctx->type_registry, et ? et : type_get_void(ctx->type_registry));
                break;
            }
            // `equals(a: x, b: y)` -> Bool: deep value equality for ANY type,
            // including a generic one — primitives/enums by value, Strings by
            // content, structs field by field, List(T) element-wise, opt T by
            // presence then value, Ptr/Buffer by identity. A `fields()` loop
            // cannot express this in Rae (it walks the fields of ONE value;
            // there is no paired iteration to line a's field up with b's), so
            // it is a compile-time plain function the backend folds per type.
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && str_eq_cstr(expr->as.call.callee->as.ident, "equals")
                && !sema_module_declares_func(module, "equals")) {
                AstCallArg* aa = expr->as.call.args;
                AstCallArg* ba = aa ? aa->next : NULL;
                if (!aa || !ba || ba->next || !str_eq_cstr(aa->name, "a")
                    || !str_eq_cstr(ba->name, "b") || !aa->value || !ba->value) {
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                               "equals takes two values of the same type — equals(a: left, b: right)");
                    module->had_error = true;
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    break;
                }
                sema_analyze_expr(ctx, module, symbols, aa->value, true);
                sema_analyze_expr(ctx, module, symbols, ba->value, true);
                expr->resolved_type = type_get_bool(ctx->type_registry);
                break;
            }
            // `binarySchemaHash(T)` -> Int and `binarySchemaText(T)` -> String
            // (c_binary.c, docs/wasm-interfaces.md §3): folded here, before the
            // C renames, to the literal of the type's canonical description.
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && (str_eq_cstr(expr->as.call.callee->as.ident, "binarySchemaHash")
                    || str_eq_cstr(expr->as.call.callee->as.ident, "binarySchemaText"))
                && !symbol_table_lookup(symbols, expr->as.call.callee->as.ident)) {
                if (sema_fold_binary_schema(ctx, module, symbols, expr)) sema_analyze_expr(ctx, module, symbols, expr, true);
                break;
            }
            // `enumMembers(E)` -> List(String) (every member name, declaration
            // order) and `enumCount(E)` -> Int: compile-time queries on an enum
            // type; a generic E instantiated with a non-enum yields the empty
            // list / 0 (folded per instantiation by the backend).
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && (str_eq_cstr(expr->as.call.callee->as.ident, "enumMembers")
                    || str_eq_cstr(expr->as.call.callee->as.ident, "enumCount"))) {
                bool is_members = str_eq_cstr(expr->as.call.callee->as.ident, "enumMembers");
                AstCallArg* ta = expr->as.call.args;
                if (!ta || ta->next || ta->name.len != 0 || !ta->value || !sema_names_enum_type(ta->value)) {
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                               is_members ? "enumMembers takes one enum type — enumMembers(Kind)"
                                          : "enumCount takes one enum type — enumCount(Kind)");
                    module->had_error = true;
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    break;
                }
                AstTypeRef* etr = sema_type_ref_of_expr(ctx, ta->value);
                TypeInfo* et = sema_resolve_type_internal(ctx, module, symbols, etr);
                Symbol* esym = symbol_table_lookup(symbols, etr->parts->text);
                bool is_generic = ta->value->is_written_out || (et && et->kind == TYPE_GENERIC_PARAM) || (esym && !esym->decl);
                if (!is_generic && !sema_typeref_is_enum(symbols, etr)) {
                    diag_error(sema_diag_file(module), (int)ta->value->line, (int)ta->value->column,
                               is_members ? "enumMembers requires an enum type (or a generic type parameter)"
                                          : "enumCount requires an enum type (or a generic type parameter)");
                    module->had_error = true;
                }
                if (is_members) {
                    AstTypeRef* ltr = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef)); memset(ltr, 0, sizeof *ltr);
                    ltr->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart)); memset(ltr->parts, 0, sizeof *ltr->parts);
                    ltr->parts->text = str_from_cstr("List");
                    AstTypeRef* str_arg = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef)); memset(str_arg, 0, sizeof *str_arg);
                    str_arg->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart)); memset(str_arg->parts, 0, sizeof *str_arg->parts);
                    str_arg->parts->text = str_from_cstr("String");
                    ltr->generic_args = str_arg;
                    ltr->line = expr->line; ltr->column = expr->column;
                    expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, ltr);
                } else {
                    expr->resolved_type = type_get_int(ctx->type_registry);
                }
                break;
            }
            // The mirror of enumFromName: `enumName(E, value: v)` — the member
            // name of `v` as `opt String` (none for a non-enum instantiation of
            // a generic E, so a generic encoder may try the enum path last).
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && str_eq_cstr(expr->as.call.callee->as.ident, "enumName")) {
                AstCallArg* ta = expr->as.call.args;
                AstCallArg* va = ta ? ta->next : NULL;
                if (!ta || !va || va->next || ta->name.len != 0 || !ta->value
                    || !sema_names_enum_type(ta->value) || !va->value
                    || !str_eq_cstr(va->name, "value")) {
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                               "enumName takes an enum type and `value: E` — enumName(Kind, value: kind)");
                    module->had_error = true;
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    break;
                }
                sema_analyze_expr(ctx, module, symbols, va->value, true);
                AstTypeRef* etr = sema_type_ref_of_expr(ctx, ta->value);
                TypeInfo* et = sema_resolve_type_internal(ctx, module, symbols, etr);
                Symbol* esym = symbol_table_lookup(symbols, etr->parts->text);
                bool is_generic = ta->value->is_written_out || (et && et->kind == TYPE_GENERIC_PARAM) || (esym && !esym->decl);
                if (!is_generic && !sema_typeref_is_enum(symbols, etr)) {
                    diag_error(sema_diag_file(module), (int)ta->value->line, (int)ta->value->column,
                               "enumName requires an enum type (or a generic type parameter)");
                    module->had_error = true;
                }
                expr->resolved_type = type_get_opt(ctx->type_registry, type_get_string(ctx->type_registry));
                break;
            }
            // #960: `typeName(x)` on a GENERIC-typed parameter: a String the
            // backend folds to the concrete type's name per instantiation (and
            // decides `typeName(x) is "..."` arms with). Inside a field loop the
            // unroller already folded it before this point.
            if (expr->as.call.callee && expr->as.call.callee->kind == AST_EXPR_IDENT
                && str_eq_cstr(expr->as.call.callee->as.ident, "typeName")
                && expr->as.call.args && !expr->as.call.args->next
                && expr->as.call.args->name.len == 0 && expr->as.call.args->value
                && expr->as.call.args->value->kind == AST_EXPR_IDENT) {
                Str pname = expr->as.call.args->value->as.ident;
                const AstParam* param = NULL;
                for (const AstParam* p = s_current_params; p; p = p->next)
                    if (str_eq(p->name, pname)) { param = p; break; }
                if (param && param->type) {
                    Str base = reflect_base_name(param->type);
                    bool is_generic = false;
                    for (const AstIdentifierPart* gp = s_current_generic_params; gp; gp = gp->next)
                        if (str_eq(gp->text, base)) { is_generic = true; break; }
                    for (const AstTypeRef* ga = param->type->generic_args; !is_generic && ga; ga = ga->next)
                        for (const AstIdentifierPart* gp = s_current_generic_params; gp; gp = gp->next)
                            if (str_eq(gp->text, reflect_base_name(ga))) { is_generic = true; break; }
                    if (is_generic) {
                        // A template: the backend folds it per instantiation.
                        expr->resolved_type = type_get_string(ctx->type_registry);
                    } else {
                        // Concrete (a plain function, or a sema specialization
                        // whose params were substituted): fold now.
                        Str folded = reflect_base_name(param->type);
                        expr->kind = AST_EXPR_STRING;
                        expr->as.string_lit = folded;
                        expr->decl_link = NULL;
                        expr->resolved_type = type_get_string(ctx->type_registry);
                    }
                    break;
                }
                diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                           "typeName(x) is a compile-time query on a field-loop binding or a generic-typed parameter");
                module->had_error = true;
                expr->resolved_type = type_get_string(ctx->type_registry);
                break;
            }
            /* `shader(files: [...])` is evaluated HERE, at compile time: the
             * call node becomes the composed `Shader { ... }` literal
             * (sema_shader_from_call) and is analyzed as that. */
            if (!expr->decl_link && expr->as.call.callee->kind == AST_EXPR_IDENT
                && str_eq_cstr(expr->as.call.callee->as.ident, "shader")
                && !symbol_table_lookup(symbols, expr->as.call.callee->as.ident)) {
                if (sema_shader_from_call(ctx, module, symbols, expr)) sema_analyze_expr(ctx, module, symbols, expr, true);
                break;
            }
            /* `embedText(file: "...")` too: the call node becomes the file's text as a
             * string literal (sema_embed_text_from_call). */
            if (!expr->decl_link && expr->as.call.callee->kind == AST_EXPR_IDENT
                && str_eq_cstr(expr->as.call.callee->as.ident, "embedText")
                && !symbol_table_lookup(symbols, expr->as.call.callee->as.ident)) {
                if (sema_embed_text_from_call(ctx, module, expr)) sema_analyze_expr(ctx, module, symbols, expr, true);
                break;
            }
            /* A call names a function, never a const: a qualified-only
             * prelude const of the same name (Pack.name, Target.os) does not
             * stand in for the program's own `func name(...)` */
            Symbol* callee_symbol = expr->as.call.callee->kind == AST_EXPR_IDENT
                                        ? symbol_table_lookup(symbols, expr->as.call.callee->as.ident)
                                        : NULL;
            bool callee_is_prelude_const = callee_symbol && callee_symbol->decl &&
                                           callee_symbol->decl->kind == AST_DECL_GLOBAL_LET &&
                                           callee_symbol->decl->module_name &&
                                           sema_module_globally_imported(callee_symbol->decl->module_name);
            if (!callee_is_prelude_const) sema_analyze_expr(ctx, module, symbols, expr->as.call.callee, false);
            if (sema_report_value_called(module, expr, callee_symbol)) {
                expr->resolved_type = type_get_void(ctx->type_registry);
                break;
            }
            AstCallArg* arg = expr->as.call.args;
            while (arg) { sema_analyze_expr(ctx, module, symbols, arg->value, true); arg = arg->next; }
            /* Skip name re-resolution if this call is ALREADY resolved (decl_link
             * set). A module-qualified call `pkg.func(...)` is REWRITTEN in place
             * to a plain CALL of `func` bound to its decl; if that expr is then
             * analyzed again — e.g. an object-literal field value re-visited
             * during type matching — resolving the bare `func` name would wrongly
             * demand `open pkg` and error, even though the qualifier already
             * picked the decl. The first pass set resolved_type too, so nothing is
             * lost. (#792) */
            if (!expr->decl_link && expr->as.call.callee->kind == AST_EXPR_IDENT) {
                Str name = expr->as.call.callee->as.ident;
                if (str_eq_cstr(name, "sizeof")) {
                    expr->is_builtin_sizeof = true; expr->resolved_type = type_get_int(ctx->type_registry);
                    /* its argument is a type (`sizeof(StringMapEntry(V))`): the type it names */
                    AstExpr* named = expr->as.call.args ? expr->as.call.args->value : NULL;
                    if (named && !named->resolved_type && named->kind == AST_EXPR_CALL
                        && (named->is_written_out || named->as.call.generic_args || sema_arg_is_type_name(symbols, named))) {
                        AstTypeRef* written = sema_type_ref_of_expr(ctx, named);
                        /* (an instance writes `StringMapEntry(V)` with V put in as type arguments) */
                        if (!written->generic_args && named->as.call.generic_args) written->generic_args = named->as.call.generic_args;
                        TypeInfo* type = sema_resolve_type_internal(ctx, module, symbols, written);
                        if (type && sema_type_is_concrete(type, 0)) named->resolved_type = type;
                    }
                }
                /* `Array(Float, cap: 16)` doubles as a zero-initializing
                 * constructor, so the type application and the value share
                 * one spelling. That is what makes replacing a
                 * `createList(T, cap: N)` line with an Array a one-token
                 * edit instead of a rewrite. */
                else if (str_eq_cstr(name, "Array")) { expr->resolved_type = sema_array_type_from_call(ctx, module, symbols, expr); }
                else if (str_eq_cstr(name, "create") && !expr->as.call.generic_args) {
                    // #880: a constructor call is resolved by the EXPECTED type
                    // (ensure_type_match / literal field / `Type.create`), not
                    // by name — several types have a `create`. Left pending here.
                }
                else {
                    AstDecl* resolved = resolve_function_overload(ctx, module, symbols, name, expr->as.call.args, expr->as.call.generic_args, expr->line, expr->column);
                    /* A type written as the first argument of a generic extern
                     * (`rae_ext_rae_buf_get(V: Int, buf:, index:)`) is the call's type argument, as the
                     * backend reads it (sema_analyze_expr moves it): moved there when the call then
                     * resolves, and the call's type is its return type with it put in. Tried for an
                     * extern only: a resolve with type arguments makes the instance it finds. */
                    bool generic_extern = false;
                    for (Symbol* named = symbol_table_first(symbols, name); named && !generic_extern; named = named->sameNext)
                        generic_extern = named->decl && named->decl->kind == AST_DECL_FUNC
                            && named->decl->as.func_decl.is_extern && named->decl->as.func_decl.generic_params;
                    if (!resolved && generic_extern && !expr->as.call.generic_args && expr->as.call.args
                        && sema_arg_is_type_name(symbols, expr->as.call.args->value)) {
                        AstTypeRef* written = sema_type_ref_of_expr(ctx, expr->as.call.args->value);
                        AstDecl* with_type = resolve_function_overload(ctx, module, symbols, name, expr->as.call.args->next,
                                                                       written, expr->line, expr->column);
                        if (with_type && with_type->as.func_decl.is_extern
                            && (with_type->as.func_decl.generic_params || with_type->as.func_decl.specialization_args)) {
                            expr->as.call.generic_args = written;
                            expr->as.call.args = expr->as.call.args->next;
                            resolved = with_type;
                        }
                    }
                    if (!resolved && expr->as.call.args && sema_arg_is_type_name(symbols, expr->as.call.args->value)
                        && expr->as.call.args->value->kind == AST_EXPR_IDENT) {
                        // #885: `pick(Slot, value: create(id: 6))` — a generic callee
                        // with a positional type argument is bound by the backend by
                        // name; bind its pending `create(...)` arguments here from the
                        // type argument so they are not left without a type.
                        AstTypeRef* cga = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef)); memset(cga, 0, sizeof(*cga));
                        cga->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart)); memset(cga->parts, 0, sizeof(*cga->parts));
                        cga->parts->text = expr->as.call.args->value->as.ident;
                        size_t value_args = 0;
                        for (AstCallArg* va = expr->as.call.args->next; va; va = va->next) value_args++;
                        for (size_t di = 0; di < ctx->all_decl_count; di++) {
                            const AstDecl* cd = ctx->all_decls[di];
                            if (cd->kind != AST_DECL_FUNC || !cd->as.func_decl.generic_params) continue;
                            if (!str_eq(cd->as.func_decl.name, name) || cd->as.func_decl.specialization_args) continue;
                            size_t pc = 0;
                            for (const AstParam* pp = cd->as.func_decl.params; pp; pp = pp->next) pc++;
                            if (pc != value_args) continue;
                            sema_bind_create_args(ctx, module, symbols, &cd->as.func_decl, cga, expr->as.call.args->next, false);
                            break;
                        }
                    }
                    if (resolved) {
                        expr->decl_link = resolved;
                        sema_check_call_arg_names(module, symbols, &resolved->as.func_decl, expr->as.call.args);
                        if (resolved->as.func_decl.returns) expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, resolved, resolved->as.func_decl.returns->type); else expr->resolved_type = type_get_void(ctx->type_registry);
                        if (resolved->as.func_decl.returns && resolved->as.func_decl.is_extern
                            && resolved->as.func_decl.generic_params && expr->as.call.generic_args)
                            expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols,
                                substitute_type_ref(ctx, resolved->as.func_decl.generic_params, expr->as.call.generic_args,
                                                    resolved->as.func_decl.returns->type));
                        AstParam* p = resolved->as.func_decl.params; AstCallArg* a = expr->as.call.args;
                        while (p && a) { TypeInfo* pt = sema_resolve_type_internal(ctx, module, symbols, p->type); ensure_type_match(ctx, pt, &a->value); p = p->next; a = a->next; }
                        // #885: a generic callee's `T` parameters bind a pending `create(...)`
                        // argument through the call's type arguments.
                        if (resolved->as.func_decl.generic_params) {
                            AstTypeRef* cga = expr->as.call.generic_args;
                            if (!cga && expr->as.call.args && sema_arg_is_type_name(symbols, expr->as.call.args->value)) {
                                AstExpr* ta = expr->as.call.args->value;
                                if (ta->kind == AST_EXPR_IDENT) {
                                    cga = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef)); memset(cga, 0, sizeof(*cga));
                                    cga->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart)); memset(cga->parts, 0, sizeof(*cga->parts));
                                    cga->parts->text = ta->as.ident;
                                }
                            }
                            if (cga) sema_bind_create_args(ctx, module, symbols, &resolved->as.func_decl, cga, expr->as.call.args, false);
                        }
                        sema_check_own_args(ctx, module, symbols, &resolved->as.func_decl, expr->as.call.args, false);
                        /* If this call hands back a reference, that reference
                         * may point into any of its `view`/`mod` arguments. A
                         * temporary argument dies at the end of this
                         * statement, so the returned reference would outlive
                         * what it names.
                         *
                         * Note the rule is about the RETURNED reference, not
                         * about temporaries as such: passing `{ x: 1 }` to a
                         * `view Point` parameter of a value-returning function
                         * is fine, because the temporary outlives the call. */
                        if (resolved->as.func_decl.returns
                            && resolved->as.func_decl.returns->type
                            && (resolved->as.func_decl.returns->type->is_view
                                || resolved->as.func_decl.returns->type->is_mod)) {
                            AstParam* rp = resolved->as.func_decl.params;
                            AstCallArg* ra = expr->as.call.args;
                            while (rp && ra) {
                                AstExpr* av = ra->value;
                                if (av && av->kind == AST_EXPR_UNARY
                                    && (av->as.unary.op == AST_UNARY_VIEW
                                        || av->as.unary.op == AST_UNARY_MOD)) {
                                    av = av->as.unary.operand;
                                }
                                if (rp->type && (rp->type->is_view || rp->type->is_mod)
                                    && sema_expr_is_temporary(av)) {
                                    diag_report(sema_diag_file(module),
                                                (int)ra->value->line, (int)ra->value->column,
                                                "cannot take reference to a temporary literal");
                                    if (module) module->had_error = true;
                                }
                                rp = rp->next; ra = ra->next;
                            }
                        }
                        // Forbid raw rae_ext_rae_buf_set with a cascade-drop V
                        // outside of stdlib. Stdlib (lib/core.rae and friends)
                        // pairs each raw set with a rae_ext_rae_buf_drop_at or
                        // knows the slot is freshly initialized; user code
                        // can't be trusted with the slot-drop contract.
                        // The "is in stdlib?" check uses the *enclosing*
                        // function's origin_file, not module->file_path,
                        // because the merged AstModule only remembers one
                        // file but the call may live inside a stdlib body
                        // (including a specialization of a stdlib generic).
                        if (str_eq_cstr(name, "rae_ext_rae_buf_set")) {
                            const char* origin = s_current_decl_origin;
                            // Match both absolute paths ("/.../lib/...") and
                            // relative paths starting with "lib/". The latter
                            // is what shows up when the compiler is launched
                            // from the project root by build tooling rather
                            // than via realpath.
                            bool in_stdlib = origin && (
                                strstr(origin, "/lib/") != NULL
                                || strncmp(origin, "lib/", 4) == 0);
                            if (!in_stdlib) {
                                AstParam* vp = resolved->as.func_decl.params;
                                if (vp) vp = vp->next;
                                if (vp) vp = vp->next;
                                if (vp && vp->type
                                    && type_needs_cascade_drop(ctx, module, vp->type, 0)) {
                                    Str vbase = (vp->type->parts) ? vp->type->parts->text : (Str){"<unknown>", 9};
                                    char buffer[320];
                                    snprintf(buffer, sizeof(buffer),
                                        "raw rae_ext_rae_buf_set with cascade-drop element type '%.*s' is not allowed in user code (it would leak the existing slot's owned fields); use a stdlib helper like List.set / StringMap.set instead",
                                        (int)vbase.len, vbase.data);
                                    const char* err_file = origin ? origin : (module ? module->file_path : NULL);
                                    diag_error(err_file, (int)expr->line, (int)expr->column, buffer);
                                    if (module) module->had_error = true;
                                }
                            }
                        }
                    } else {
                        /* bound by name in the backend: when every function of that name and
                         * argument count is plain and answers one type, the call is of it */
                        size_t call_args = 0;
                        for (AstCallArg* ca = expr->as.call.args; ca; ca = ca->next) call_args++;
                        TypeInfo* by_name = NULL; bool one_type = true; bool any = false;
                        size_t named_count = module_index_function_count(module, name);
                        for (size_t k = 0; k < named_count && one_type; k++) {
                            const AstDecl* d = module_index_function_at(module, name, named_count, k);
                            if (!d || d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
                            size_t params = 0;
                            for (const AstParam* p = d->as.func_decl.params; p; p = p->next)
                                if (!(p->type && str_eq_cstr(get_base_type_name(p->type), "type"))) params++;  /* (`T: type` is none) */
                            if (params != call_args) continue;
                            if (d->as.func_decl.returns && d->as.func_decl.returns->next) { one_type = false; break; }
                            /* (a generic one counts when what it answers does not name its type parameters) */
                            /* (resolved where it was declared: resolving it here would judge it from this
                             * file's packages) */
                            TypeInfo* answer = !d->as.func_decl.returns ? type_get_void(ctx->type_registry)
                                : d->as.func_decl.generic_params && sema_type_ref_names_params(d->as.func_decl.returns->type, d->as.func_decl.generic_params) ? NULL
                                : d->as.func_decl.returns->type ? d->as.func_decl.returns->type->resolved_type : NULL;
                            if (!answer) { one_type = false; break; }
                            if (any && answer != by_name) one_type = false;
                            by_name = answer; any = true;
                        }
                        if (any && one_type && by_name && sema_type_is_concrete(by_name, 0)) expr->resolved_type = by_name;
                        /* A call the backend binds by name (a generic whose
                         * `T` sema could not infer): the view rule by name */
                        sema_reject_view_to_mod_unbound(module, symbols, expr);
                        /* Unresolved call. If an argument is a raw
                         * `Array(T, cap: N)`, that is almost certainly the
                         * known gap (#361) rather than a typo: the same
                         * spelling is both a type and a value, and a
                         * `T: type` parameter slot cannot currently take the
                         * value form. Say so, and name the fix, instead of
                         * letting it fall through to a wall of C compiler
                         * errors from the generated file. */
                        for (AstCallArg* ca = expr->as.call.args; ca; ca = ca->next) {
                            if (ca->value && ca->value->kind == AST_EXPR_CALL && !ca->value->is_written_out
                                && ca->value->as.call.callee
                                && ca->value->as.call.callee->kind == AST_EXPR_IDENT
                                && str_eq_cstr(ca->value->as.call.callee->as.ident, "Array")) {
                                diag_error(module ? module->file_path : NULL,
                                           (int)expr->line, (int)expr->column,
                                           "a bare 'Array(T, cap: N)' cannot be used as a type argument here; "
                                           "wrap it in a named type (e.g. `type Mat4 { m: Array(Float, cap: 16) }`) "
                                           "and pass that instead");
                                if (module) module->had_error = true;
                                break;
                            }
                        }
                    }
                }
            }
            /* a type written as a call (`List(String)` as a type argument, `Pair(Int).fromJson`): the
             * type it spells, with an instance's type arguments put in */
            /* (not one an instance or a fields() loop wrote out: resolved from this file, its type
             * arguments may come from packages this one does not depend on) */
            if (!expr->resolved_type && !expr->is_written_out && expr->as.call.callee
                && expr->as.call.callee->kind == AST_EXPR_IDENT) {
                Symbol* named = symbol_table_lookup(symbols, expr->as.call.callee->as.ident);
                if (named && named->decl && named->decl->kind == AST_DECL_TYPE && named->decl->as.type_decl.generic_params
                    && (expr->as.call.generic_args || sema_arg_is_type_name(symbols, expr))) {
                    AstTypeRef* written = sema_type_ref_of_expr(ctx, expr);
                    if (!written->generic_args && expr->as.call.generic_args) written->generic_args = expr->as.call.generic_args;
                    TypeInfo* type = sema_resolve_type_internal(ctx, module, symbols, written);
                    if (type && sema_type_is_concrete(type, 0)) expr->resolved_type = type;
                }
            }
            break;
        }
        case AST_EXPR_MEMBER:
            // Module-qualified value access: `keys.keyW`, where `keys` is an
            // imported module and `keyW` a module-level const. Mirrors the
            // module.func() path above — rewrite to a plain IDENT bound to the
            // const decl, so codegen emits the flat global and the type is
            // known. A local binding that shadows the module name wins (it's a
            // value), so only take this path when no symbol is in scope.
            // `procgen.Texture.matGrass`: a package is not a qualifier. Its
            // module is qualified by its last name alone (`Texture.matGrass`),
            // so say that instead of "unknown value 'procgen'".
            if (expr->as.member.object->kind == AST_EXPR_MEMBER
                && expr->as.member.object->as.member.object
                && expr->as.member.object->as.member.object->kind == AST_EXPR_IDENT
                && !symbol_table_lookup(symbols, expr->as.member.object->as.member.object->as.ident)) {
                bool package_qualifier = false;
                Str package = expr->as.member.object->as.member.object->as.ident;
                Str component = expr->as.member.object->as.member.member;
                char wanted[512];
                snprintf(wanted, sizeof wanted, "%.*s/%.*s", (int)package.len, package.data,
                         (int)component.len, component.data);
                for (AstImport* im = sema_imports_for_file(s_current_decl_origin); im; im = im->next) {
                    if (!im->path.data) continue;
                    char ip[512]; sema_norm_import_path(im->path, ip, sizeof ip);
                    if (strcmp(ip, wanted) != 0) continue;
                    char buf[640];
                    snprintf(buf, sizeof buf,
                             "a package is not a qualifier: module '%s' is qualified by its last name, '%.*s.%.*s'",
                             wanted, (int)component.len, component.data,
                             (int)expr->as.member.member.len, expr->as.member.member.data);
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                    module->had_error = true;
                    package_qualifier = true;
                    break;
                }
                if (package_qualifier) break;
            }
            if (expr->as.member.object->kind == AST_EXPR_IDENT) {
                Str lhs = expr->as.member.object->as.ident;
                // A genuine VALUE binding named `lhs` (a local/param/global
                // variable or const) shadows the module and wins. A FUNCTION
                // of the same name (e.g. core's `keys()` on a map) does NOT —
                // `keys.keyW` cannot mean a call — so it must not block the
                // module-qualified reading. Symbol carries its origin decl.
                Symbol* lsym = symbol_table_lookup(symbols, lhs);
                bool value_shadow = lsym && !(lsym->decl && lsym->decl->kind == AST_DECL_FUNC);
                Str modname = (Str){0};
                bool package_qualified = false;
                if (!value_shadow && sema_is_module_name(module, lhs)) {
                    modname = lhs;
                } else if (!value_shadow) {
                    Str aliased = sema_resolve_alias(s_current_decl_origin, lhs);
                    if (aliased.data && sema_is_module_name(module, aliased)) modname = aliased;
                }
                if (!modname.data && !value_shadow) {
                    bool ambiguous = false;
                    Str first = {0}, second = {0};
                    Str package_module = sema_resolve_package_component(
                        ctx->ast_arena, s_current_decl_origin, lhs, &ambiguous, &first, &second);
                    if (ambiguous) {
                        char buf[512];
                        snprintf(buf, sizeof buf,
                                 "'%.*s.%.*s' is ambiguous: '%.*s' is the last name of both '%.*s' and '%.*s'; import one of them with `as` and qualify by that name",
                                 (int)lhs.len, lhs.data, (int)expr->as.member.member.len, expr->as.member.member.data,
                                 (int)lhs.len, lhs.data, (int)first.len, first.data, (int)second.len, second.data);
                        diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                        module->had_error = true;
                        break;
                    }
                    if (package_module.data && sema_is_module_name(module, package_module)) {
                        modname = package_module;
                        package_qualified = true;
                    }
                }
                if (modname.data) {
                    AstDecl* gd = sema_find_module_global(module, modname, expr->as.member.member);
                    if (!gd && package_qualified && !sema_any_function_named(module, expr->as.member.member)) {
                        char buf[512];
                        snprintf(buf, sizeof buf,
                                 "module '%.*s' has no module-level const or let named '%.*s'",
                                 (int)modname.len, modname.data,
                                 (int)expr->as.member.member.len, expr->as.member.member.data);
                        diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                        module->had_error = true;
                        break;
                    }
                    if (gd) {
                        // #785 tooling: RAE_DUMP_QUALSITES lists every RESOLVED module
                        // qualifier site (file, line, col of the module name), so a
                        // rename can uppercase exactly those first letters — the only
                        // safe way to distinguish `keys.keyW` (module) from `x.field`.
                        if (getenv("RAE_DUMP_QUALSITES")) fprintf(stderr, "QUALSITE\t%s\t%zu\t%zu\n",
                            s_current_decl_origin ? s_current_decl_origin : "?",
                            expr->as.member.object->line, expr->as.member.object->column);
                        Str cname = expr->as.member.member;  // read before the union write
                        expr->kind = AST_EXPR_IDENT;
                        expr->as.ident = cname;
                        expr->decl_link = gd;
                        expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, gd->as.let_decl.type);
                        break;
                    }
                }
            }
            sema_analyze_expr(ctx, module, symbols, expr->as.member.object, false);
            sema_report_bad_receiver(ctx, module, symbols, expr->as.member.object);
            bool member_found = false;
            /* `Enum.case`: the case must be one of the enum's (a missing one
             * used to reach the C compiler as an undeclared `Enum_case`). A
             * local of that name is a value, not the enum. */
            if (expr->as.member.object->kind == AST_EXPR_IDENT) {
                Symbol* enum_sym = symbol_table_lookup(symbols, expr->as.member.object->as.ident);
                if (enum_sym && enum_sym->decl && enum_sym->decl->kind == AST_DECL_ENUM) {
                    const AstEnumDecl* ed = &enum_sym->decl->as.enum_decl;
                    bool is_case = false;
                    for (const AstEnumMember* m = ed->members; m; m = m->next)
                        if (str_eq(m->name, expr->as.member.member)) is_case = true;
                    if (!is_case) {
                        char cases[300]; size_t pos = 0; cases[0] = '\0';
                        for (const AstEnumMember* m = ed->members; m && pos < sizeof cases; m = m->next) {
                            int w = snprintf(cases + pos, sizeof cases - pos, "%s%.*s", pos ? ", " : "",
                                             (int)m->name.len, m->name.data);
                            if (w > 0) pos += (size_t)w;
                        }
                        Str written = type_written_name(ed->name);
                        char buf[500];
                        snprintf(buf, sizeof buf, "enum '%.*s' has no case '%.*s'; its cases are %s",
                                 (int)written.len, written.data, (int)expr->as.member.member.len,
                                 expr->as.member.member.data, cases);
                        diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                        module->had_error = true;
                        break;
                    }
                    /* a case is a value of its enum */
                    expr->resolved_type = type_get_enum(ctx->type_registry, enum_sym->decl, ed->name);
                }
            }
            if (expr->as.member.object->resolved_type) {
                TypeInfo* t = expr->as.member.object->resolved_type; if (t->kind == TYPE_REF) t = t->as.ref.base;
                if (t->kind == TYPE_STRUCT) {
                    AstDecl* d = t->as.structure.decl; AstTypeDecl* td = &d->as.type_decl;
                    AstIdentifierPart* params = td->generic_params; 
                    if (!params && d->as.type_decl.generic_template) params = d->as.type_decl.generic_template->as.type_decl.generic_params;
                    
                    // Rebuild AstTypeRef from concrete TypeInfo generic args
                    AstTypeRef* concrete_args = NULL; AstTypeRef* last_ca = NULL;
                    for (size_t i = 0; i < t->as.structure.generic_count; i++) {
                        /* in parts (`List(String)`): by its TypeInfo name
                         * `List_String`, a `List(T)` field became a
                         * `List(List_String)`, a type of its own whose text
                         * and copies were emitted for elements that do not exist */
                        AstTypeRef* ca = sema_type_ref_of(ctx, t->as.structure.generic_args[i]);
                        if (!concrete_args) concrete_args = ca; else last_ca->next = ca;
                        last_ca = ca;
                    }

                    AstTypeField* f = td->fields;
                    while (f) {
                        if (str_eq(f->name, expr->as.member.member)) {
                            AstTypeRef* sub = substitute_type_ref(ctx, params, concrete_args, f->type);
                            expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, sub);
                            member_found = true;
                            break;
                        }
                        f = f->next;
                    }
                }
            }
            /* #788 (c3) value-shadows-package message. A local value named like a
             * module WINS silently — that is the finalized rule
             * (docs/module-namespacing.md), NOT an error. But when a FIELD read
             * off that value did not resolve AND the shadowed module DOES have a
             * member of that name, the value-wins rule is hiding what the reader
             * most likely meant; say so, instead of leaving a bare unresolved
             * `.field`. Resolution is unchanged: this only fires on the failure
             * path, so it cannot regress code where the field (or the value) is
             * valid. */
            if (!expr->resolved_type && expr->as.member.object->kind == AST_EXPR_IDENT) {
                Str lhs = expr->as.member.object->as.ident;
                Symbol* lsym = symbol_table_lookup(symbols, lhs);
                bool value_shadow = lsym && !(lsym->decl && lsym->decl->kind == AST_DECL_FUNC);
                // Does a MODULE named `lhs` (matched by its file component, so it
                // is robust to how deep the project root sits) hold a const/let
                // `member`? That is the member the shadow is hiding.
                bool module_has_member = false;
                for (AstDecl* md = module->decls; md && !module_has_member; md = md->next) {
                    if (md->kind != AST_DECL_GLOBAL_LET || !md->module_name) continue;
                    const char* slash = strrchr(md->module_name, '/');
                    const char* comp = slash ? slash + 1 : md->module_name;
                    if (strlen(comp) == lhs.len && memcmp(comp, lhs.data, lhs.len) == 0
                        && str_eq(md->as.let_decl.name, expr->as.member.member))
                        module_has_member = true;
                }
                if (value_shadow && module_has_member) {
                    char buf[360];
                    snprintf(buf, sizeof buf,
                        "'%.*s' is not a field of the local '%.*s'; that local shadows module '%.*s', whose member '%.*s' is hidden here — rename the local, or read the module member where '%.*s' is not shadowed",
                        (int)expr->as.member.member.len, expr->as.member.member.data,
                        (int)lhs.len, lhs.data, (int)lhs.len, lhs.data,
                        (int)expr->as.member.member.len, expr->as.member.member.data,
                        (int)lhs.len, lhs.data);
                    diag_error(sema_diag_file(module),
                               (int)expr->line, (int)expr->column, buf);
                    if (module) module->had_error = true;
                    break;
                }
            }
            if (!member_found && !expr->resolved_type) {
                /* A generic call's result (`componentView(this: colliders, ...)`)
                 * has no concrete type here: infer it from the arguments, so a
                 * field it does not have is reported, not left to the C compiler */
                const AstExpr* object = expr->as.member.object;
                TypeInfo* concrete = object && object->kind == AST_EXPR_CALL
                    && (!object->resolved_type || object->resolved_type->kind == TYPE_GENERIC_PARAM
                        || (object->resolved_type->kind == TYPE_REF && object->resolved_type->as.ref.base
                            && object->resolved_type->as.ref.base->kind == TYPE_GENERIC_PARAM))
                    ? sema_generic_call_result(ctx, module, symbols, object) : NULL;
                if (concrete) {
                    if (!sema_type_has_field(concrete, expr->as.member.member))
                        sema_report_unknown_member_in(module, expr, concrete);
                } else {
                    sema_report_unknown_member(module, expr);
                }
            }
            break;
        case AST_EXPR_METHOD_CALL:
            // #786: 3-level folder import qualifier `pkg.Module.func(args)`. The
            // object is `pkg.Module` (a MEMBER whose object is a bare package ident).
            // If `pkg` is not a value binding and `pkg/Module` names a real, visible
            // module, resolve `func` there. Guards against chained value access
            // (`world.theme.active`, where `world` is a value binding).
            if (expr->as.method_call.object->kind == AST_EXPR_MEMBER
                && expr->as.method_call.object->as.member.object->kind == AST_EXPR_IDENT) {
                AstExpr* mem = expr->as.method_call.object;
                Str pkg = mem->as.member.object->as.ident;
                Str mod = mem->as.member.member;
                // A function named like the package (`func one` in package `one`) is
                // no value: `one.Module` cannot mean a call, so it does not hide the
                // package. The same rule as the two-part `module.name` path.
                Symbol* pkgSym = symbol_table_lookup(symbols, pkg);
                bool pkgIsValue = pkgSym && pkgSym->decl
                    && pkgSym->decl->kind != AST_DECL_TYPE && pkgSym->decl->kind != AST_DECL_ENUM
                    && pkgSym->decl->kind != AST_DECL_FUNC;
                char qbuf[512];
                int qn = snprintf(qbuf, sizeof qbuf, "%.*s/%.*s",
                    (int)pkg.len, pkg.data, (int)mod.len, mod.data);
                if (!pkgIsValue && qn > 0 && qn < (int)sizeof qbuf) {
                    Str fname = expr->as.method_call.method_name;
                    AstCallArg* qargs = expr->as.method_call.args;
                    AstTypeRef* qgen = expr->as.method_call.generic_args;
                    for (AstCallArg* a = qargs; a; a = a->next) sema_analyze_expr(ctx, module, symbols, a->value, true);
                    size_t argN = 0; for (AstCallArg* a = qargs; a; a = a->next) argN++;
                    // Match a function `fname` in a module whose path is (or ends with)
                    // `pkg/mod` — suffix-tolerant so it works regardless of how deep the
                    // project root is (module_name may be a long path).
                    size_t slen = (size_t)qn;  // strlen(qbuf) == "pkg/mod"
                    AstDecl* resolved = NULL;
                    const char* resolved_mn = NULL;
                    bool qual_ambiguous = false;  // #787(c): 2+ distinct home modules match
                    size_t named_count = module_index_function_count(module, fname);
                    for (size_t k = 0; k < named_count; k++) {
                        AstDecl* d = (AstDecl*)module_index_function_at(module, fname, named_count, k);
                        if (d->as.func_decl.specialization_args) continue;
                        const char* mn = d->module_name; if (!mn) continue;
                        size_t mlen = strlen(mn);
                        bool pathMatch = (mlen == slen && memcmp(mn, qbuf, slen) == 0)
                            || (mlen > slen && mn[mlen - slen - 1] == '/' && memcmp(mn + mlen - slen, qbuf, slen) == 0);
                        if (!pathMatch) continue;
                        if (!sema_decl_visible(s_current_decl_origin, d)) continue;
                        size_t pc = 0; for (AstParam* p = d->as.func_decl.params; p; p = p->next) pc++;
                        if (pc != argN) continue;
                        // #787(c): the `pkg/mod` suffix match can hit two files that
                        // live in same-named folders at different depths (or two files
                        // `export`ed into the same main module) — the qualifier `pkg`
                        // is then not unique. Per the spec (1 hit resolves, 2+ error)
                        // this is ambiguous: refuse rather than pick the first.
                        if (!resolved) { resolved = d; resolved_mn = mn; }
                        else if (d != resolved && !(resolved_mn && strcmp(resolved_mn, mn) == 0)) {
                            qual_ambiguous = true;
                        }
                    }
                    if (qual_ambiguous) {
                        char buf[384];
                        snprintf(buf, sizeof buf,
                            "ambiguous qualified call '%.*s.%.*s.%.*s(...)': the package name '%.*s' is not unique — it matches modules in more than one folder; rename one folder or qualify differently",
                            (int)pkg.len, pkg.data, (int)mod.len, mod.data,
                            (int)fname.len, fname.data, (int)pkg.len, pkg.data);
                        diag_error(sema_diag_file(module),
                                   (int)expr->line, (int)expr->column, buf);
                        if (module) module->had_error = true;
                        break;
                    }
                    if (resolved) {
                        if (getenv("RAE_DUMP_QUALSITES")) fprintf(stderr, "QUALSITE\t%s\t%zu\t%zu\n",
                            s_current_decl_origin ? s_current_decl_origin : "?", mem->as.member.object->line, mem->as.member.object->column);
                        AstExpr* callee = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
                        memset(callee, 0, sizeof(*callee));
                        callee->kind = AST_EXPR_IDENT;
                        callee->as.ident = fname;
                        callee->line = expr->line; callee->column = expr->column;
                        callee->decl_link = resolved;
                        expr->kind = AST_EXPR_CALL;
                        expr->as.call.callee = callee;
                        expr->as.call.args = qargs;
                        expr->as.call.generic_args = qgen;
                        expr->decl_link = resolved;
                        /* a function with no result: the call answers nothing */
                        if (resolved && !resolved->as.func_decl.returns) {
                            expr->resolved_type = type_get_void(ctx->type_registry);
                            AstParam* lp = resolved->as.func_decl.params;
                            for (AstCallArg* la = qargs; lp && la; lp = lp->next, la = la->next)
                                sema_literal_takes_type(sema_resolve_type_internal(ctx, module, symbols, lp->type), la->value);
                        }
                        if (resolved->as.func_decl.returns) {
                            expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, resolved, resolved->as.func_decl.returns->type);
                            AstParam* p = resolved->as.func_decl.params;
                            AstCallArg* a = qargs;
                            while (p && a) { TypeInfo* pt = sema_resolve_type_internal(ctx, module, symbols, p->type); ensure_type_match(ctx, pt, &a->value); p = p->next; a = a->next; }
                            sema_check_own_args(ctx, module, symbols, &resolved->as.func_decl, qargs, false);
                        }
                        break;
                    }
                }
            }
            // Namespace-qualified stdlib call: `module.func(args)`. If the LHS is
            // a bare identifier that is NOT a value in scope but IS an imported
            // module name, this is a qualified call, not UFCS — rewrite it to a
            // plain call of `func` (no receiver prepended) and resolve normally.
            // A local binding that shadows a module name wins (it's a value), so
            // we only take this path when the lookup finds no symbol.
            // (docs/module-namespacing.md)
            if (expr->as.method_call.object->kind == AST_EXPR_IDENT) {
                Str lhs = expr->as.method_call.object->as.ident;
                // A local/param/global VALUE binding shadows a module name and wins
                // (it is a value → UFCS / field access). But a same-named TYPE or ENUM
                // is a NAMESPACE here, not a value, so it must NOT block the module
                // qualifier: `GpuTiming.gpuTimingCollect(...)` where a `type GpuTiming`
                // also exists resolves to the module function. (#777 module==type name)
                // A parameter or local carries no decl, and is a value all the
                // same: `src.copyAt()` with a parameter `src` calls the method
                // on it even where a module named `src` exists. A same-named
                // FUNCTION is not a value either (as for member access).
                Symbol* nsShadow = symbol_table_lookup(symbols, lhs);
                bool valueShadows = nsShadow && !(nsShadow->decl
                    && (nsShadow->decl->kind == AST_DECL_TYPE
                        || nsShadow->decl->kind == AST_DECL_ENUM
                        || nsShadow->decl->kind == AST_DECL_FUNC));
                // The LHS is a namespace qualifier if it is a module name, or an
                // `import/open X as lhs` alias resolving to module X. (Aliases are
                // per-file; auto-loaded modules need no directive.)
                Str modname = (Str){0};
                bool via_component = false;
                if (!valueShadows) {
                    if (sema_is_module_name(module, lhs)) {
                        modname = lhs;
                    } else {
                        Str aliased = sema_resolve_alias(s_current_decl_origin, lhs);
                        if (aliased.data && sema_is_module_name(module, aliased)) modname = aliased;
                        /* The file component of a package module (`Poller`
                         * for `net/Poller`): tried too, and committed below
                         * only if a module function resolves */
                        else if (sema_name_is_module_component(module, lhs, NULL, 0)) {
                            modname = lhs;
                            via_component = true;
                        }
                    }
                }
                if (modname.data) {
                Str fname = expr->as.method_call.method_name;
                if (!sema_fill_defaults(ctx, module, symbols, fname, &expr->as.method_call.args, SEMA_DEFAULT_PLAIN,
                                        sema_default_module_candidate, &modname, expr->line, expr->column)) {
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    break;
                }
                AstCallArg* qargs = expr->as.method_call.args;
                AstTypeRef* qgen = expr->as.method_call.generic_args;
                // Analyze args first so the resolver can use their types.
                for (AstCallArg* a = qargs; a; a = a->next) sema_analyze_expr(ctx, module, symbols, a->value, true);
                AstDecl* resolved = resolve_qualified_function(ctx, module, symbols, modname, fname, qargs, expr->line, expr->column);
                /* A generic function reached by a file component
                 * (`Query.query2(A, B, ...)`) stays on the backend's path,
                 * which specializes it from the type arguments */
                if (resolved && via_component && resolved->as.func_decl.generic_params) resolved = NULL;
                /* the value arguments: after the type arguments a generic one was given first */
                AstCallArg* qvalues = qargs;
                if (resolved && resolved->as.func_decl.generic_params)
                    qvalues = (AstCallArg*)sema_default_value_args(symbols, &resolved->as.func_decl, qargs);
                if (resolved) sema_check_call_arg_names(module, symbols, &resolved->as.func_decl, qvalues);
                // #777: only commit to the module-qualified rewrite when a module
                // function actually resolved. If not (e.g. the qualifier is a type
                // with no such member), fall through to the value/UFCS/member path
                // below instead of binding a NULL decl.
                if (resolved) {
                // #785 tooling: dump the resolved module-qualifier site (see the
                // AST_EXPR_MEMBER path above) so a rename can uppercase exactly the
                // module name's first letter at each real qualifier.
                if (getenv("RAE_DUMP_QUALSITES")) fprintf(stderr, "QUALSITE\t%s\t%zu\t%zu\n",
                    s_current_decl_origin ? s_current_decl_origin : "?",
                    expr->as.method_call.object->line, expr->as.method_call.object->column);
                // Rewrite to a plain call (no receiver) bound directly to the
                // resolved in-module decl — codegen emits from decl_link, so this
                // survives non-core stdlib losing its flat symbols (step 3).
                AstExpr* callee = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
                memset(callee, 0, sizeof(*callee));
                callee->kind = AST_EXPR_IDENT;
                callee->as.ident = fname;
                callee->line = expr->line;
                callee->column = expr->column;
                callee->decl_link = resolved;
                expr->kind = AST_EXPR_CALL;
                expr->as.call.callee = callee;
                expr->as.call.args = qargs;
                expr->as.call.generic_args = qgen;
                expr->decl_link = resolved;
                /* a function with no result: the call answers nothing */
                if (resolved && !resolved->as.func_decl.returns) {
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    AstParam* lp = resolved->as.func_decl.params;
                    if (qvalues != qargs) lp = NULL;
                    for (AstCallArg* la = qvalues; lp && la; lp = lp->next, la = la->next)
                        sema_literal_takes_type(sema_resolve_type_internal(ctx, module, symbols, lp->type), la->value);
                }
                if (resolved && resolved->as.func_decl.returns) {
                    /* (a result naming a type parameter is the instance's, sema_decide_instance) */
                    if (!(resolved->as.func_decl.generic_params
                          && sema_type_ref_names_params(resolved->as.func_decl.returns->type,
                                                        resolved->as.func_decl.generic_params)))
                        expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, resolved->as.func_decl.returns->type);
                    AstParam* p = resolved->as.func_decl.params;
                    AstCallArg* a = qvalues;
                    /* (with its type arguments written: the arguments are its instance's, checked
                     * against the instance's parameters, sema_decide_instance) */
                    if (qvalues != qargs) p = NULL;
                    while (p && a) { TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, resolved, p->type); ensure_type_match(ctx, pt, &a->value); p = p->next; a = a->next; }
                    /* A UFCS/qualified method call is REWRITTEN into a plain
                     * CALL here, receiver included as the first argument —
                     * so it reaches neither the ordinary call hook (which
                     * runs under resolve_function_overload) nor the
                     * method-call one. `xs.add(value: text)` arrives here. */
                    if (qvalues == qargs) sema_check_own_args(ctx, module, symbols, &resolved->as.func_decl, qvalues, false);
                }
                break;
                } // if (resolved)
                } // if (modname.data)
            }
            // #880: `Type.create(...)` — the type before the dot picks the
            // constructor by its return type (the type-qualified form for
            // positions with no expected type, e.g. `ret`).
            if (str_eq_cstr(expr->as.method_call.method_name, "create")) {
                TypeInfo* ct = sema_type_qualifier_type(ctx, module, symbols, expr->as.method_call.object);
                // `List.create(List(Int), cap: n)`: a BARE generic-type qualifier
                // (`List`, no args) plus a leading positional TYPE argument names
                // the element type explicitly. The qualifier alone resolves to the
                // template, which cannot construct anything; leave the call pending
                // so the binding's real type (`List(List(Int))`) drives the
                // constructor resolution below. `List(Int).create(...)` (a full
                // instance qualifier) still resolves here directly.
                bool bare_generic_qualifier = ct
                    && (ct->kind == TYPE_STRUCT || ct->kind == TYPE_GENERIC_INST)
                    && ct->as.structure.decl
                    && ct->as.structure.decl->kind == AST_DECL_TYPE
                    && ct->as.structure.decl->as.type_decl.generic_params
                    && ct->as.structure.generic_count == 0;
                bool defer_to_binding_type = bare_generic_qualifier && expr->as.method_call.args
                    && sema_arg_is_type_name(symbols, expr->as.method_call.args->value);
                if (ct) {
                    AstCallArg* cargs = expr->as.method_call.args;
                    for (AstCallArg* a = cargs; a; a = a->next) sema_analyze_expr(ctx, module, symbols, a->value, true);
                    AstExpr* callee = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
                    memset(callee, 0, sizeof(*callee));
                    callee->kind = AST_EXPR_IDENT;
                    callee->as.ident = str_from_cstr("create");
                    callee->line = expr->line; callee->column = expr->column;
                    expr->kind = AST_EXPR_CALL;
                    expr->as.call.callee = callee;
                    expr->as.call.args = cargs;
                    expr->as.call.generic_args = NULL;
                    expr->decl_link = NULL;
                    // A bare generic qualifier with a leading type arg
                    // (`List.create(List(Int), cap: n)`) cannot be resolved from
                    // the template — leave it a PENDING create CALL so the
                    // binding's concrete type drives resolution (the constructor
                    // path sees `AST_EXPR_CALL` with a NULL decl_link).
                    if (!defer_to_binding_type)
                        sema_resolve_create(ctx, module, symbols, expr, ct);
                    else if (s_create_qualified_element_count < 128)
                        s_create_qualified_element[s_create_qualified_element_count++] = expr;
                    break;
                }
            }
            // `Type.f(...)` passes the type as f's type argument (`T.default()`,
            // `List.create(Int, ...)`). When no `f` takes one, the type was
            // meant as a qualifier: Rae qualifies a function by its MODULE, so
            // say which, instead of emitting a call to an f(Type, ...) that
            // does not exist (the C compiler was the first to notice).
            if (expr->as.method_call.object->kind == AST_EXPR_IDENT
                && sema_type_qualifier_type(ctx, module, symbols, expr->as.method_call.object)) {
                Str method_name = expr->as.method_call.method_name;
                const AstDecl* plain = NULL;
                bool takes_type = false;
                /* This module's functions of that name, then each import's */
                const AstImport* imp = module->imports;
                for (const AstModule* m = module; m; m = imp ? imp->module : NULL, imp = imp ? imp->next : NULL) {
                    size_t named = module_index_function_count(m, method_name);
                    for (size_t k = 0; k < named; k++) {
                        const AstDecl* candidate = module_index_function_at(m, method_name, named, k);
                        if (candidate->as.func_decl.generic_params) takes_type = true;
                        else if (!plain) plain = candidate;
                    }
                }
                if (plain && !takes_type) {
                    Str type_name = expr->as.method_call.object->as.ident;
                    const char* owner = plain->module_name;
                    const char* slash = owner ? strrchr(owner, '/') : NULL;
                    char qualified[256];
                    bool same_file = plain->origin_file && s_current_decl_origin
                        && strcmp(plain->origin_file, s_current_decl_origin) == 0;
                    if (owner && !same_file) {
                        snprintf(qualified, sizeof qualified, "; call it through its module: '%s.%.*s(...)'",
                                 slash ? slash + 1 : owner, (int)method_name.len, method_name.data);
                    } else {
                        snprintf(qualified, sizeof qualified, "; call it unqualified: '%.*s(...)'", (int)method_name.len,
                                 method_name.data);
                    }
                    char message[640];
                    snprintf(message, sizeof message,
                             "'%.*s' is a type, so '%.*s.%.*s(...)' would pass it as the type argument of '%.*s', "
                             "which takes none%s",
                             (int)type_name.len, type_name.data, (int)type_name.len, type_name.data,
                             (int)method_name.len, method_name.data, (int)method_name.len, method_name.data, qualified);
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, message);
                    module->had_error = true;
                    break;
                }
            }
            // #970: by here the module-qualified / Type.create rewrites have
            // broken out, so a bare-identifier receiver of a UFCS/method call
            // is a VALUE — resolve it like any other identifier. An undeclared
            // receiver ('now.epochSeconds()' after the 'now' parameter was
            // removed, the #950 case) or a bare function name is a Rae-source
            // error, not a 'rae_epochSeconds()' that only gcc rejects. A module
            // qualifier, a type/enum namespace, or a generic parameter is left
            // for the resolution below / the backend.
            sema_analyze_expr(ctx, module, symbols, expr->as.method_call.object, false);
            sema_report_bad_receiver(ctx, module, symbols, expr->as.method_call.object);
            if (expr->as.method_call.object->resolved_type) {
                TypeInfo* receiver = expr->as.method_call.object->resolved_type;
                if (receiver->kind == TYPE_REF) receiver = receiver->as.ref.base;
                if (!sema_fill_defaults(ctx, module, symbols, expr->as.method_call.method_name, &expr->as.method_call.args,
                                        SEMA_DEFAULT_RECEIVER, sema_default_receiver_candidate, receiver,
                                        expr->line, expr->column)) {
                    expr->resolved_type = type_get_void(ctx->type_registry);
                    break;
                }
            }
            AstCallArg* marg = expr->as.method_call.args;
            while (marg) { sema_analyze_expr(ctx, module, symbols, marg->value, true); marg = marg->next; }
            if (sema_binary_method(ctx, module, symbols, expr)) break;
            if (expr->as.method_call.object->resolved_type) {
                TypeInfo* t = expr->as.method_call.object->resolved_type; if (t->kind == TYPE_REF) t = t->as.ref.base;
                // Built-in Task(T).get() : T. Waits for the task and yields
                // its result. No user decl_link — the compiler emits
                // OP_TASK_GET for a Task receiver with method "get".
                if (t->kind == TYPE_TASK && str_eq_cstr(expr->as.method_call.method_name, "get")) {
                    expr->resolved_type = t->as.task.base;
                    break;
                }
                // Task(T).isDone() : Bool — never blocks. Task(T).tryGet() :
                // opt T — the result once the task has finished (handed out
                // once, then none), none while it runs (docs/concurrency-model.md).
                if (t->kind == TYPE_TASK && str_eq_cstr(expr->as.method_call.method_name, "isDone")) {
                    expr->resolved_type = type_get_bool(ctx->type_registry);
                    break;
                }
                if (t->kind == TYPE_TASK && str_eq_cstr(expr->as.method_call.method_name, "tryGet")) {
                    TypeInfo* result = t->as.task.base;
                    if (!result || result->kind == TYPE_VOID) {
                        diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column,
                                   "tryGet() needs a task that returns a value; for a task with no result, poll isDone() and then get()");
                        module->had_error = true;
                        break;
                    }
                    /* (an optional result is its own `none`: Rae has no optional of one) */
                    expr->resolved_type = result->kind == TYPE_OPT ? result : type_get_opt(ctx->type_registry, result);
                    break;
                }
                bool found = false;
                for (size_t i = 0; i < ctx->methods.count; i++) {
                    MethodEntry* entry = &ctx->methods.entries[i];
                    if (str_eq(entry->type_name, t->name) && str_eq(entry->method_name, expr->as.method_call.method_name)) {
                        Symbol* sym = symbol_table_lookup(symbols, entry->actual_function_name);
                        if (sym && sym->decl && sym->decl->kind == AST_DECL_FUNC) {
                            expr->decl_link = sym->decl; if (sym->decl->as.func_decl.returns) expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, sym->decl, sym->decl->as.func_decl.returns->type); else expr->resolved_type = type_get_void(ctx->type_registry);
                            found = true;
                        }
                        break;
                    }
                }
                if (!found) {
                    // First try simple symbol lookup (works for non-overloaded methods)
                    // But verify receiver type matches to avoid wrong overload
                    Symbol* sym = symbol_table_lookup(symbols, expr->as.method_call.method_name);
                    /* only a function this file's package reaches (its own,
                     * the stdlib, its dependencies): a same-named method of a
                     * package it does not depend on is never the callee */
                    if (sym && sym->decl && sym->decl->kind == AST_DECL_FUNC
                        && sema_package_reaches(s_current_decl_origin, sym->decl)
                        && !sema_yields_to_method(symbols, sym->decl, expr)) {
                        AstFuncDecl* fd = &sym->decl->as.func_decl;
                        if (!fd->generic_params && fd->params) {
                            // Check if this param type matches receiver
                            TypeInfo* param_t = sema_resolve_decl_type(ctx, module, symbols, sym->decl, fd->params->type);
                            TypeInfo* recv_t = expr->as.method_call.object->resolved_type;
                            if (recv_t && recv_t->kind == TYPE_REF) recv_t = recv_t->as.ref.base;
                            if (param_t && param_t->kind == TYPE_REF) param_t = param_t->as.ref.base;
                            if (!recv_t || !param_t || recv_t == param_t) {
                                expr->decl_link = sym->decl;
                                if (fd->returns) expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, sym->decl, fd->returns->type); else expr->resolved_type = type_get_void(ctx->type_registry);
                                found = true;
                            }
                        } else if (!fd->generic_params && !fd->params) {
                            expr->decl_link = sym->decl;
                            if (fd->returns) expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, sym->decl, fd->returns->type); else expr->resolved_type = type_get_void(ctx->type_registry);
                            found = true;
                        }
                    }
                }
                if (!found) {
                    // Search ALL functions with matching name for generic overload resolution.
                    // Methods like set/get/has exist on multiple types (List, StringMap, IntMap).
                    TypeInfo* rec = expr->as.method_call.object->resolved_type;
                    if (rec && rec->kind == TYPE_REF) rec = rec->as.ref.base;
                    AstTypeRef rec_tr = {0};
                    if (rec) {
                        rec_tr.parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
                        rec_tr.parts->text = rec->name;
                        if (rec->kind == TYPE_STRUCT && rec->as.structure.generic_count > 0) {
                            AstTypeRef* head = NULL; AstTypeRef* tail = NULL;
                            for (size_t j = 0; j < rec->as.structure.generic_count; j++) {
                                AstTypeRef* arg_tr = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
                                arg_tr->resolved_type = rec->as.structure.generic_args[j]; arg_tr->next = NULL;
                                if (!head) head = arg_tr; else tail->next = arg_tr; tail = arg_tr;
                            }
                            rec_tr.generic_args = head;
                        } else if (rec->kind == TYPE_ARRAY) {
                            /* `Array(T, cap: N)`: the element binds T positionally
                             * like a struct's generic argument; the cap is matched
                             * separately (sema_array_receiver_matches). */
                            rec_tr.generic_args = sema_type_ref_of(ctx, rec->as.array.base);
                            rec_tr.resolved_type = rec;
                        }
                    }
                    // Iterate all decls to find the best matching overload for this receiver type
                    AstDecl* best_decl = NULL;
                    Str method_name = expr->as.method_call.method_name;
                    size_t named_count = module_index_function_count(module, method_name);
                    for (size_t k = 0; k < named_count; k++) {
                        AstDecl* dd = (AstDecl*)module_index_function_at(module, method_name, named_count, k);
                        if (dd->as.func_decl.specialization_args) continue; // skip existing specializations
                        if (!sema_package_reaches(s_current_decl_origin, dd)) continue;
                        AstFuncDecl* fd = &dd->as.func_decl;
                        if (!fd->params || !str_eq_cstr(fd->params->name, "this")) continue;
                        if (fd->generic_params && rec) {
                            AstTypeRef* ga = infer_generic_args(ctx, fd, fd->params->type, &rec_tr);
                            if (ga && sema_array_receiver_matches(fd->params->type, rec)) { best_decl = dd; break; }
                        } else if (!fd->generic_params && rec) {
                            // Non-generic: check receiver type matches this param
                            TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, dd, fd->params->type);
                            if (pt && pt->kind == TYPE_REF) pt = pt->as.ref.base;
                            if (pt == rec || (pt && rec && pt->kind == rec->kind && pt->kind != TYPE_ARRAY && str_eq(pt->name, rec->name))) {
                                best_decl = dd; break;
                            }
                        }
                    }
                    // Also search imports
                    if (!best_decl) {
                        for (const AstImport* imp = module->imports; imp && !best_decl; imp = imp->next) {
                            if (!imp->module) continue;
                            size_t imported_count = module_index_function_count(imp->module, method_name);
                            for (size_t k = 0; k < imported_count; k++) {
                                AstDecl* dd = (AstDecl*)module_index_function_at(imp->module, method_name, imported_count, k);
                                if (dd->as.func_decl.specialization_args) continue;
                                if (!sema_package_reaches(s_current_decl_origin, dd)) continue;
                                AstFuncDecl* fd = &dd->as.func_decl;
                                if (!fd->params || !str_eq_cstr(fd->params->name, "this")) continue;
                                if (fd->generic_params && rec) {
                                    AstTypeRef* ga = infer_generic_args(ctx, fd, fd->params->type, &rec_tr);
                                    if (ga && sema_array_receiver_matches(fd->params->type, rec)) { best_decl = dd; break; }
                                } else if (!fd->generic_params && rec) {
                                    TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, dd, fd->params->type);
                                    if (pt && pt->kind == TYPE_REF) pt = pt->as.ref.base;
                                    if (pt == rec || (pt && rec && pt->kind == rec->kind && pt->kind != TYPE_ARRAY && str_eq(pt->name, rec->name))) {
                                        best_decl = dd; break;
                                    }
                                }
                            }
                        }
                    }
                    // A generic method of the PRELUDE (core/List) is neither this
                    // module's nor an import's decl, so the search above leaves
                    // `points.copyAtDefault(index: 0)` untyped. The call stays
                    // unbound (the backend resolves it, as before), but its
                    // RESULT TYPE is computed from the specialized signature: an
                    // overloaded call taking it as an argument
                    // (`multiply(matrix: m, vector: <that>)`) otherwise matched
                    // the first overload whose other parameters fit, since a
                    // missing argument type matches anything.
                    if (!best_decl && rec && !expr->resolved_type) {
                        for (Symbol* curr = symbols->head; curr; curr = curr->next) {
                            AstDecl* dd = curr->decl;
                            if (!dd || dd->kind != AST_DECL_FUNC) continue;
                            if (!str_eq(dd->as.func_decl.name, expr->as.method_call.method_name)) continue;
                            if (dd->as.func_decl.specialization_args) continue;
                            if (!sema_decl_opened(s_current_decl_origin, dd)) continue;
                            AstFuncDecl* fd = &dd->as.func_decl;
                            if (!fd->generic_params || !fd->returns) continue;
                            if (!fd->params || !str_eq_cstr(fd->params->name, "this")) continue;
                            // The receiver spelled as its template and arguments
                            // (`List` + `Vec3`), not the mangled `List_Vec3` name
                            // rec_tr carries (#1007).
                            AstTypeRef* receiver_type = sema_type_ref_of(ctx, rec);
                            AstTypeRef* ga = receiver_type
                                ? infer_generic_args(ctx, fd, fd->params->type, receiver_type) : NULL;
                            if (!ga || !sema_array_receiver_matches(fd->params->type, rec)) continue;
                            // Nothing is specialized here (the backend still does
                            // that): a bare `ret T` takes the inferred argument's
                            // own TypeInfo.
                            const AstTypeRef* returns = fd->returns->type;
                            bool bare_param = !returns->is_opt && !returns->is_view && !returns->is_mod
                                && !returns->generic_args && returns->parts && !returns->parts->next;
                            TypeInfo* result = NULL;
                            if (bare_param) {
                                const AstTypeRef* arg = ga;
                                for (const AstIdentifierPart* gp = fd->generic_params; gp && arg; gp = gp->next, arg = arg->next) {
                                    if (str_eq(gp->text, returns->parts->text)) {
                                        result = arg->resolved_type
                                            ? arg->resolved_type
                                            : sema_resolve_type_internal(ctx, module, symbols, (AstTypeRef*)arg);
                                        break;
                                    }
                                }
                            }
                            // Other generic return shapes (`opt T`, `List(T)`)
                            // stay untyped here, as before: re-resolving a
                            // substituted clone can report a spurious unknown type.
                            if (result) expr->resolved_type = result;
                            break;
                        }
                    }
                    if (best_decl) {
                        AstFuncDecl* fd = &best_decl->as.func_decl;
                        if (fd->generic_params && rec) {
                            AstTypeRef* ga = infer_generic_args(ctx, fd, fd->params->type, &rec_tr);
                            if (ga) {
                                TypeInfo* type_args[16]; size_t ac = 0;
                                for (AstTypeRef* tr = ga; tr && ac < 16; tr = tr->next) type_args[ac++] = sema_resolve_type_internal(ctx, module, symbols, tr);
                                AstDecl* spec = type_registry_find_specialization(ctx->type_registry, best_decl, type_args, ac);
                                if (!spec) spec = specialize_decl(ctx, module, symbols, best_decl, type_args, ac, expr->line, expr->column);
                                expr->decl_link = spec;
                            } else {
                                expr->decl_link = best_decl;
                            }
                        } else expr->decl_link = best_decl;
                        if (expr->decl_link->as.func_decl.returns) expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, expr->decl_link, expr->decl_link->as.func_decl.returns->type); else expr->resolved_type = type_get_void(ctx->type_registry);
                        // #885: a pending `create(...)` argument meets the substituted parameter type.
                        if (fd->generic_params && rec) {
                            AstTypeRef* ga2 = infer_generic_args(ctx, fd, fd->params->type, &rec_tr);
                            sema_bind_create_args(ctx, module, symbols, fd, ga2, expr->as.method_call.args, true);
                        } else {
                            sema_bind_create_args(ctx, module, symbols, fd, NULL, expr->as.method_call.args, true);
                        }
                        found = true;
                    }
                }
                if (!found) {
                    // General UFCS: value.func(args) -> func(value, args) for ANY
                    // visible function whose first parameter type accepts the
                    // receiver — not just `this`-named methods. This lets a
                    // namespaced function be called UFCS-style (angle.sin(),
                    // path.exists()). If matches come from more than one module it
                    // is ambiguous -> error; use the qualified form to pick.
                    // (docs/module-namespacing.md)
                    TypeInfo* urec = expr->as.method_call.object->resolved_type;
                    if (urec && urec->kind == TYPE_REF) urec = urec->as.ref.base;
                    size_t want = 1;
                    for (AstCallArg* a = expr->as.method_call.args; a; a = a->next) want++;
                    AstDecl* ufcs_match = NULL;
                    const char* ufcs_mod = NULL;
                    bool ufcs_ambiguous = false;
                    Str ufcs_name = expr->as.method_call.method_name;
                    size_t named_count = module_index_function_count(module, ufcs_name);
                    for (size_t k = 0; k < named_count; k++) {
                        AstDecl* dd = (AstDecl*)module_index_function_at(module, ufcs_name, named_count, k);
                        AstFuncDecl* fd = &dd->as.func_decl;
                        if (fd->generic_params || fd->specialization_args || !fd->params) continue;
                        if (!sema_decl_visible(s_current_decl_origin, dd)) continue;  // module must be visible here
                        if (sema_yields_to_method(symbols, dd, expr)) continue;
                        size_t pc = 0; for (AstParam* p = fd->params; p; p = p->next) pc++;
                        if (pc != want) continue;
                        TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, dd, fd->params->type);
                        if (pt && pt->kind == TYPE_REF) pt = pt->as.ref.base;
                        bool ok = !urec || !pt || pt->kind == TYPE_ANY || urec->kind == TYPE_ANY
                                  || pt == urec
                                  || (pt->kind == urec->kind && (pt->kind != TYPE_STRUCT || str_eq(pt->name, urec->name)));
                        if (!ok) continue;
                        if (!ufcs_match) { ufcs_match = dd; ufcs_mod = dd->module_name; }
                        else if (ufcs_match != dd) {
                            bool same_mod = (ufcs_mod && dd->module_name && strcmp(ufcs_mod, dd->module_name) == 0) || (!ufcs_mod && !dd->module_name);
                            if (!same_mod) ufcs_ambiguous = true;
                        }
                    }
                    if (ufcs_ambiguous) {
                        char buf[256];
                        snprintf(buf, sizeof(buf), "ambiguous UFCS call '.%.*s(...)' matches functions in multiple modules; use the qualified form (module.%.*s(...))",
                                 (int)expr->as.method_call.method_name.len, expr->as.method_call.method_name.data,
                                 (int)expr->as.method_call.method_name.len, expr->as.method_call.method_name.data);
                        diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                    } else if (ufcs_match) {
                        expr->decl_link = ufcs_match;
                        if (ufcs_match->as.func_decl.returns) expr->resolved_type = sema_resolve_decl_type(ctx, module, symbols, ufcs_match, ufcs_match->as.func_decl.returns->type); else expr->resolved_type = type_get_void(ctx->type_registry);
                        found = true;
                    }
                }
                if (!found && !expr->decl_link) {
                    // #657: no method resolved for this receiver. sema's method
                    // matching intentionally leaves many valid calls unresolved
                    // (a SPECIALIZED receiver like `List_int64_t` doesn't match a
                    // method's generic template `this: mod List(T)`), so the C
                    // backend is the real resolver. Only report an error when a
                    // same-named `this`-method exists but NONE targets this
                    // receiver's template — the wrong-receiver misresolution the
                    // backend would otherwise bind to a different type, emitting a
                    // confusing downstream C error (e.g. `list.at(index:)` after
                    // `at` was removed from List binds `String.at`). Compiler
                    // intrinsics with no user decl (toString/toJson/fromJson/
                    // Task.get) have no same-named method and reach the backend.
                    TypeInfo* erec = expr->as.method_call.object->resolved_type;
                    if (erec && erec->kind == TYPE_REF) erec = erec->as.ref.base;
                    Str mname = expr->as.method_call.method_name;
                    Str erec_base = sema_struct_template_name(erec);
                    // Only judge a CONCRETELY typed receiver. When the receiver is
                    // itself a call sema left unresolved (backend-resolved), its
                    // type is Void/Unknown — `text.at(index:i).toInt()` types the
                    // inner `.at` as Void — and we cannot know the method is
                    // absent, so defer to the backend rather than false-positive.
                    bool erec_concrete = erec && erec->kind != TYPE_VOID
                        && erec->kind != TYPE_UNKNOWN && erec->kind != TYPE_ANY;
                    /* A non-generic method of this template for another of its instances
                     * (`join(this: view List(String))` called on a List(Float)): the template
                     * matches, the instance does not, and nothing else takes this one */
                    bool wrong_instance_reported = false;
                    if (erec_concrete && erec_base.len > 0) {
                        AstModule* inst_mods[64]; size_t inst_n = 0;
                        inst_mods[inst_n++] = module;
                        for (const AstImport* imp = module->imports; imp && inst_n < 64; imp = imp->next)
                            if (imp->module) inst_mods[inst_n++] = imp->module;
                        bool takes_this = false;
                        AstDecl* other_instance = NULL;
                        for (size_t si = 0; si < inst_n && !takes_this; si++) {
                            size_t named_count = module_index_function_count(inst_mods[si], mname);
                            for (size_t k = 0; k < named_count; k++) {
                                AstDecl* dd = (AstDecl*)module_index_function_at(inst_mods[si], mname, named_count, k);
                                const AstFuncDecl* fd = &dd->as.func_decl;
                                if (fd->specialization_args || !fd->params) continue;
                                if (!str_eq_cstr(fd->params->name, "this")) continue;
                                if (!str_eq(get_base_type_name(fd->params->type), erec_base)) continue;
                                if (fd->generic_params) { takes_this = true; break; }
                                TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, dd, fd->params->type);
                                if (pt && pt->kind == TYPE_REF) pt = pt->as.ref.base;
                                if (!pt || pt == erec || (pt->kind == erec->kind && str_eq(pt->name, erec->name))) {
                                    takes_this = true; break;
                                }
                                if (!other_instance) other_instance = dd;
                            }
                        }
                        if (!takes_this && other_instance) {
                            TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, other_instance,
                                                                  other_instance->as.func_decl.params->type);
                            if (pt && pt->kind == TYPE_REF) pt = pt->as.ref.base;
                            char takes[128], given[128], buf[384];
                            sema_receiver_display(pt, takes, sizeof takes);
                            sema_receiver_display(erec, given, sizeof given);
                            snprintf(buf, sizeof buf, "`%.*s` takes a `%s`, and this is a `%s`",
                                     (int)mname.len, mname.data, takes, given);
                            diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                            module->had_error = true;
                            wrong_instance_reported = true;
                        }
                    }
                    if (erec_concrete && erec_base.len > 0 && !wrong_instance_reported) {
                        bool same_name_other_receiver = false; // method mname on a DIFFERENT template
                        bool same_name_this_receiver = false;  // method mname on THIS template
                        Str suggestion = {0};                  // near-miss name on THIS template
                        AstModule* scan_mods[64]; size_t scan_n = 0;
                        scan_mods[scan_n++] = module;
                        for (const AstImport* imp = module->imports; imp && scan_n < 64; imp = imp->next)
                            if (imp->module) scan_mods[scan_n++] = imp->module;
                        // The same-named methods decide whether this is an
                        // error; only then is every method walked for a
                        // near-miss suggestion (the walk below recomputes both).
                        for (size_t si = 0; si < scan_n; si++) {
                            size_t named_count = module_index_function_count(scan_mods[si], mname);
                            for (size_t k = 0; k < named_count; k++) {
                                const AstFuncDecl* fd = &module_index_function_at(scan_mods[si], mname, named_count, k)->as.func_decl;
                                if (fd->specialization_args || !fd->params) continue;
                                if (!str_eq_cstr(fd->params->name, "this")) continue;
                                if (str_eq(get_base_type_name(fd->params->type), erec_base)) same_name_this_receiver = true;
                                else same_name_other_receiver = true;
                            }
                        }
                        bool report = same_name_other_receiver && !same_name_this_receiver;
                        for (size_t si = 0; report && si < scan_n; si++) {
                            for (AstDecl* dd = scan_mods[si]->decls; dd; dd = dd->next) {
                                if (dd->kind != AST_DECL_FUNC) continue;
                                AstFuncDecl* fd = &dd->as.func_decl;
                                if (fd->specialization_args || !fd->params) continue;
                                if (!str_eq_cstr(fd->params->name, "this")) continue;
                                Str recv_base = get_base_type_name(fd->params->type);
                                bool this_receiver = str_eq(recv_base, erec_base);
                                if (str_eq(fd->name, mname)) {
                                    if (this_receiver) same_name_this_receiver = true;
                                    else same_name_other_receiver = true;
                                } else if (this_receiver && !suggestion.len) {
                                    // A near-miss name on the SAME receiver
                                    // (case-insensitive prefix/suffix, e.g.
                                    // at -> copyAt).
                                    if (sema_name_near(fd->name, mname))
                                        suggestion = fd->name;
                                }
                            }
                        }
                        if (same_name_other_receiver && !same_name_this_receiver) {
                            char tbuf[128];
                            sema_receiver_display(erec, tbuf, sizeof tbuf);
                            char buf[256];
                            if (suggestion.len)
                                snprintf(buf, sizeof buf,
                                         "no method `%.*s` on `%s`; did you mean `%.*s`?",
                                         (int)mname.len, mname.data, tbuf,
                                         (int)suggestion.len, suggestion.data);
                            else
                                snprintf(buf, sizeof buf, "no method `%.*s` on `%s`",
                                         (int)mname.len, mname.data, tbuf);
                            diag_error(sema_diag_file(module),
                                       (int)expr->line, (int)expr->column, buf);
                            module->had_error = true;
                        }
                    }
                }
                // #885: a generic CONTAINER method (`list.add(value: create(id: 4))`)
                // is matched structurally and bound by the backend, so no decl
                // reached the arguments above. Give a pending `create(...)`
                // argument its type from the receiver's generic arguments.
                {
                    bool any_pending = false;
                    for (AstCallArg* a = expr->as.method_call.args; a; a = a->next)
                        if (sema_is_pending_create(a->value)) { any_pending = true; break; }
                    if (any_pending && (t->kind == TYPE_STRUCT || t->kind == TYPE_GENERIC_INST)
                        && t->as.structure.decl && t->as.structure.generic_count > 0) {
                        AstTypeRef* rec_ref = sema_type_ref_of(ctx, t);
                        Str rec_base = rec_ref->parts ? rec_ref->parts->text : (Str){0};
                        for (size_t di = 0; di < ctx->all_decl_count; di++) {
                            const AstDecl* cd = ctx->all_decls[di];
                            if (cd->kind != AST_DECL_FUNC || !cd->as.func_decl.generic_params) continue;
                            if (cd->as.func_decl.specialization_args) continue;
                            if (!str_eq(cd->as.func_decl.name, expr->as.method_call.method_name)) continue;
                            const AstParam* fp = cd->as.func_decl.params;
                            if (!fp || !fp->type || !str_eq_cstr(fp->name, "this")) continue;
                            if (!str_eq(get_base_type_name(fp->type), rec_base)) continue;
                            AstTypeRef* ga = infer_generic_args(ctx, &cd->as.func_decl, fp->type, rec_ref);
                            if (!ga) continue;
                            sema_bind_create_args(ctx, module, symbols, &cd->as.func_decl, ga, expr->as.method_call.args, true);
                            break;
                        }
                    }
                }
                if (found && expr->decl_link) {
                    AstParam* p = expr->decl_link->as.func_decl.params; if (p) p = p->next;
                    AstCallArg* a = expr->as.method_call.args;
                    while (p && a) { TypeInfo* pt = sema_resolve_decl_type(ctx, module, symbols, expr->decl_link, p->type); ensure_type_match(ctx, pt, &a->value); p = p->next; a = a->next; }
                }
            }
            /* Own-argument rule for method calls — `xs.add(value: text)` is
             * the log_overlay shape. Keyed on decl_link rather than on the
             * `found` flag above, because a method can be bound through
             * several routes (method table, generic overload search, general
             * UFCS) and only some of them set it. The receiver occupies the
             * first parameter, hence skip_receiver. */
            /* A generic method the backend binds (`List.add(value: own T)`)
             * has no decl_link: its declaration is found by name and
             * receiver type, so an argument it consumes is a move here too.
             * Without this `list.add(value: x)` never marked `x` moved, a
             * second use was accepted, and two lists freed one buffer. */
            if (!expr->decl_link) {
                const AstDecl* unresolved = sema_unresolved_method_decl(
                    ctx, expr->as.method_call.object, expr->as.method_call.method_name);
                if (unresolved)
                    sema_check_own_args(ctx, module, symbols, &unresolved->as.func_decl,
                                        expr->as.method_call.args, true);
            }
            if (expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC) {
                sema_check_method_call_args(ctx, module, symbols, expr->decl_link, expr);
                sema_check_own_args(ctx, module, symbols, &expr->decl_link->as.func_decl,
                                    expr->as.method_call.args, true);
                // The receiver is the first parameter: `view.method()` with
                // `this: mod T` writes through the view the same way.
                const AstParam* receiver_param = expr->decl_link->as.func_decl.params;
                while (sema_pl_is_type_param(receiver_param)) receiver_param = receiver_param->next;
                sema_reject_view_to_mod(module, symbols, receiver_param, expr->as.method_call.object);
            }
            sema_warn_let_receiver(module, symbols, expr);
            // #927: an unknown MODULE-QUALIFIED call (`Math.noSuchFunction(...)`)
            // or an unknown method on a TYPE NAME used as a namespace
            // (`Ptr.null()`) reached here without resolving — decl_link unset,
            // no result type — and would otherwise leak to the C backend as
            // `undeclared function 'rae_null'` plus a nonsense `undeclared
            // identifier 'Ptr'`. Give it #751's treatment for the qualified
            // form: name the module/type and the missing function, and suggest
            // the closest loaded name. Gated to a bare-IDENT receiver that is a
            // NAMESPACE (a module, or a type/enum name), never a value binding
            // (whose failed UFCS is diagnosed above), so ordinary method calls
            // are untouched.
            if (!expr->decl_link
                && (!expr->resolved_type
                    || expr->resolved_type->kind == TYPE_UNKNOWN
                    || expr->resolved_type->kind == TYPE_VOID)
                && expr->as.method_call.object->kind == AST_EXPR_IDENT) {
                Str lhs = expr->as.method_call.object->as.ident;
                Symbol* lsym = symbol_table_lookup(symbols, lhs);
                bool is_value = lsym && !(lsym->decl
                    && (lsym->decl->kind == AST_DECL_TYPE
                        || lsym->decl->kind == AST_DECL_ENUM
                        || lsym->decl->kind == AST_DECL_FUNC));
                bool is_type = lsym && lsym->decl
                    && (lsym->decl->kind == AST_DECL_TYPE || lsym->decl->kind == AST_DECL_ENUM);
                // A BUILTIN type name (`Ptr`, `Int`, `String`, ...) has no
                // user decl in the symbol table, so recognize it from the fixed
                // primitive list — `Ptr.null()` is a type namespace too. (Only a
                // closed list, NOT a lenient type resolve: resolving an arbitrary
                // bare name yields a fabricated struct type and would misfire on
                // a value receiver whose local the scope did not surface.)
                if (!is_type && !is_value) {
                    static const char* const prim_types[] = {
                        "Int","Int64","Int32","Int16","Int8","UInt64","UInt32","UInt16","UInt8",
                        "Float","Float32","Float64","Bool","String","Char","Char32","Any","Void","Ptr"};
                    for (size_t pi = 0; pi < sizeof prim_types / sizeof prim_types[0]; pi++)
                        if (str_eq_cstr(lhs, prim_types[pi])) { is_type = true; break; }
                }
                Str modname = (Str){0};
                if (!is_value) {
                    if (sema_is_module_name(module, lhs)) modname = lhs;
                    else {
                        Str aliased = sema_resolve_alias(s_current_decl_origin, lhs);
                        if (aliased.data && sema_is_module_name(module, aliased)) modname = aliased;
                    }
                }
                Str fname = expr->as.method_call.method_name;
                // Compiler INTRINSICS have no user decl and are backend-emitted
                // for a type/module qualifier — never "unknown".
                bool is_intrinsic = str_eq_cstr(fname, "create")
                    || str_eq_cstr(fname, "toJson") || str_eq_cstr(fname, "toString")
                    || str_eq_cstr(fname, "fromJson") || str_eq_cstr(fname, "get")
                    || str_eq_cstr(fname, "default");   // #959 `T.default()`
                /* A module qualifier names that module's functions only; a type
                 * used as a namespace may still reach a method declared
                 * anywhere, so it keeps the any-function test */
                bool unknown = (modname.data && !is_type)
                    ? !sema_module_has_function(module, modname, fname)
                    : !sema_any_function_named(module, fname);
                if (!is_value && (modname.data || is_type) && !is_intrinsic && unknown) {
                    Str suggestion = {0}; size_t best_dist = (size_t)-1;
                    // Candidates: functions of the qualified module (a bare
                    // ident matches its module_name suffix), and `this`-methods
                    // on the type when the qualifier is a type name.
                    for (AstDecl* d = module->decls; d; d = d->next) {
                        if (d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
                        if (!sema_decl_visible(s_current_decl_origin, d)) continue;
                        bool candidate = false;
                        if (modname.data && d->module_name && str_eq_cstr(modname, d->module_name))
                            candidate = true;
                        if (is_type && d->as.func_decl.params
                            && str_eq_cstr(d->as.func_decl.params->name, "this")) {
                            Str recv = get_base_type_name(d->as.func_decl.params->type);
                            if (str_eq(recv, lhs)) candidate = true;
                        }
                        if (candidate)
                            sema_consider_suggestion(d->as.func_decl.name, fname, &suggestion, &best_dist);
                    }
                    char buf[384];
                    if (modname.data && !is_type) {
                        if (suggestion.len)
                            snprintf(buf, sizeof buf,
                                "unknown function '%.*s' in module '%.*s'; did you mean '%.*s'?",
                                (int)fname.len, fname.data, (int)modname.len, modname.data,
                                (int)suggestion.len, suggestion.data);
                        else
                            snprintf(buf, sizeof buf,
                                "unknown function '%.*s' in module '%.*s': no function by that name is defined there",
                                (int)fname.len, fname.data, (int)modname.len, modname.data);
                    } else {
                        // A type name used as a namespace (`Ptr.null()`); it may
                        // also be a module (`GpuTiming`), so mention both roles
                        // only as "type".
                        if (suggestion.len)
                            snprintf(buf, sizeof buf,
                                "unknown function '%.*s' on type '%.*s'; did you mean '%.*s'?",
                                (int)fname.len, fname.data, (int)lhs.len, lhs.data,
                                (int)suggestion.len, suggestion.data);
                        else
                            snprintf(buf, sizeof buf,
                                "unknown function '%.*s' on type '%.*s': no such function or method",
                                (int)fname.len, fname.data, (int)lhs.len, lhs.data);
                    }
                    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
                    if (module) module->had_error = true;
                }
            }
            /* a method call of a function with no result answers nothing */
            if (!expr->resolved_type && expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC
                && !expr->decl_link->as.func_decl.returns)
                expr->resolved_type = type_get_void(ctx->type_registry);

            /* the intrinsics the backend writes (docs/compile-time-reflection.md): `value.toString()`
             * and `value.toJson()` are a String */
            if (!expr->resolved_type && !expr->as.method_call.args
                && (str_eq_cstr(expr->as.method_call.method_name, "toString")
                    || str_eq_cstr(expr->as.method_call.method_name, "toJson")))
                expr->resolved_type = type_get_string(ctx->type_registry);
            /* `T.default()` (#959) and `T.fromJson(json:)`: a value of the type T names */
            bool type_valued = str_eq_cstr(expr->as.method_call.method_name, "default") ? !expr->as.method_call.args
                : str_eq_cstr(expr->as.method_call.method_name, "fromJson");
            if (!expr->resolved_type && type_valued && expr->as.method_call.object
                && expr->as.method_call.object->kind == AST_EXPR_IDENT) {
                AstTypeRef* named = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
                memset(named, 0, sizeof(*named));
                named->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
                memset(named->parts, 0, sizeof(*named->parts));
                named->parts->text = expr->as.method_call.object->as.ident;
                named->line = expr->line;
                named->column = expr->column;
                Symbol* type_symbol = symbol_table_lookup(symbols, named->parts->text);
                bool names_type = sema_arg_is_type_name(symbols, expr->as.method_call.object)
                    || (type_symbol && !type_symbol->decl && type_symbol->type);
                if (names_type) {
                    TypeInfo* type = sema_resolve_type_internal(ctx, module, symbols, named);
                    if (type && type->kind != TYPE_VOID && sema_type_is_concrete(type, 0)) expr->resolved_type = type;
                }
            }
            /* (and on a type written as a call, `Pair(Int).fromJson(...)`, `Task(String).default()`: the
             * type it spells) */
            if (!expr->resolved_type && type_valued && expr->as.method_call.object
                && expr->as.method_call.object->kind == AST_EXPR_CALL) {
                AstExpr* written_type = expr->as.method_call.object;
                if (written_type->is_written_out || written_type->as.call.generic_args
                    || sema_arg_is_type_name(symbols, written_type)) {
                    AstTypeRef* written = sema_type_ref_of_expr(ctx, written_type);
                    if (!written->generic_args && written_type->as.call.generic_args)
                        written->generic_args = written_type->as.call.generic_args;
                    TypeInfo* type = sema_resolve_type_internal(ctx, module, symbols, written);
                    if (type && type->kind != TYPE_VOID && sema_type_is_concrete(type, 0)) expr->resolved_type = type;
                }
            }
            break;
        case AST_EXPR_INDEX:
            sema_analyze_expr(ctx, module, symbols, expr->as.index.target, true); sema_analyze_expr(ctx, module, symbols, expr->as.index.index, true);
            if (expr->as.index.target->resolved_type) {
                TypeInfo* t = expr->as.index.target->resolved_type; if (t->kind == TYPE_REF) t = t->as.ref.base;
                if (t->kind == TYPE_BUFFER) expr->resolved_type = t->as.buffer.base;
                else if (t->kind == TYPE_STRUCT && sema_struct_template_is(t, "List")) {
                    /* Bracket indexing is NOT part of List's API (nor of
                     * Array's, below): a subscript yields T and cannot express
                     * the required handling of absence. List access is
                     * explicitly optional through `copyAt`, `viewAt` or
                     * `modAt`. `[]` survives only on the internal Buffer. */
                    diag_error(s_current_decl_origin ? s_current_decl_origin : (module ? module->file_path : NULL),
                               (int)expr->line, (int)expr->column,
                               "a List is not indexed with '[]'; use '.copyAt(index: i)', '.viewAt(index: i)', "
                               "or '.modAt(index: i)' and handle the optional result");
                    if (module) module->had_error = true;
                    if (t->as.structure.generic_count > 0) expr->resolved_type = t->as.structure.generic_args[0];
                }
                else if (t->kind == TYPE_ARRAY) {
                    expr->resolved_type = t->as.array.base;
                    /* `[]` is not part of Array's API either: an Array has the
                     * same List-shaped, always-optional access (`copyAt`,
                     * `viewAt`, `modAt`, `set`), so a subscript that yields T
                     * — and would have to stop the program out of range — has
                     * no place in user code. The raw slot survives only inside
                     * `unsafe`, for the synthesized core/Array wrappers
                     * (array_methods.h), the way List's wrappers are the only
                     * callers of the buffer intrinsics. */
                    if (s_unsafe_depth == 0) {
                        diag_error(s_current_decl_origin ? s_current_decl_origin : (module ? module->file_path : NULL),
                                   (int)expr->line, (int)expr->column,
                                   "an Array is not indexed with '[]'; use '.copyAt(index: i)', '.viewAt(index: i)', "
                                   "'.modAt(index: i)' and handle the optional result, '.copyAtFallback(index: i, "
                                   "fallback: v)' for a total read, or '.set(index: i, value: v)' to write");
                        if (module) module->had_error = true;
                    }
                }
            }
            break;
        case AST_EXPR_BOX: sema_analyze_expr(ctx, module, symbols, expr->as.unary.operand, true); break;
        case AST_EXPR_UNBOX: sema_analyze_expr(ctx, module, symbols, expr->as.unary.operand, true); break;
        case AST_EXPR_OWN:
            // `own x` ownership-transfer marker. Type is the inner expression's
            // type; sema runs through. Stage 3 of docs/scope-exit-dealloc.md
            // adds the move-tracking + use-after-move check.
            sema_analyze_expr(ctx, module, symbols, expr->as.unary.operand, true);
            if (expr->as.unary.operand) expr->resolved_type = expr->as.unary.operand->resolved_type;
            expr->as.unary.moves_local = sema_own_moves_local(ctx, module, symbols, expr->as.unary.operand);
            break;
        case AST_EXPR_OBJECT: {
            if (expr->as.object_literal.type) expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, expr->as.object_literal.type);
            for (AstObjectField* f = expr->as.object_literal.fields; f; f = f->next) sema_analyze_expr(ctx, module, symbols, f->value, true);
            /* #778: the RHS-typed form (`Rect { ... }`) — validate keys against the
             * named type. The bare-brace form is validated in ensure_type_match. */
            if (expr->as.object_literal.type)
                sema_check_object_literal_fields(expr->resolved_type, expr->as.object_literal.fields,
                    expr->line, expr->column,
                    sema_diag_file(module));
            break;
        }
        case AST_EXPR_MATCH: sema_analyze_match_expr(ctx, module, symbols, expr); break;
        case AST_EXPR_INTERP: {
            AstInterpPart* part = expr->as.interp.parts;
            while (part) {
                if (part->value) sema_analyze_expr(ctx, module, symbols, part->value, true);
                part = part->next;
            }
            expr->resolved_type = type_get_string(ctx->type_registry);
            break;
        }
        case AST_EXPR_COLLECTION_LITERAL:
            /* A typed literal (`ret List(Point) { ... }`) is its written type,
             * checked against its destination like any value. */
            if (expr->as.collection.type)
                expr->resolved_type = sema_resolve_type_internal(ctx, module, symbols, expr->as.collection.type);
            /* The elements are expressions like any other: a call in one must
             * be resolved here, or the backend picks an overload by name alone
             * (`{ add(left: multiply(matrix: m, vector: v), ...) }` lowered the
             * inner call to the component-wise multiply). */
            for (AstCollectionElement* el = expr->as.collection.elements; el; el = el->next)
                if (el->value) sema_analyze_expr(ctx, module, symbols, el->value, true);
            if (expr->as.collection.type) sema_check_collection_literal(expr, expr->resolved_type);
            break;
        case AST_EXPR_LIST:
            for (AstExprList* item = expr->as.list; item; item = item->next)
                if (item->value) sema_analyze_expr(ctx, module, symbols, item->value, true);
            break;
        default: break;
    }

    if (s_unsafe_checks_enabled && s_unsafe_depth == 0) {
        const AstFuncDecl* called = NULL;
        if ((expr->kind == AST_EXPR_CALL || expr->kind == AST_EXPR_METHOD_CALL)
            && expr->decl_link && expr->decl_link->kind == AST_DECL_FUNC) {
            called = &expr->decl_link->as.func_decl;
        }
        // #897: a GENERIC unsafe function (e.g. `copyTo(T, ...)`) leaves the call
        // decl_link null — sema does not resolve generic calls, the backend does
        // by name. Resolve the callee's unsafe-ness here by name so marking a
        // generic function `unsafe` is actually enforced. Only fire when EVERY
        // visible same-name generic function is unsafe, so a mixed overload set
        // (some safe) is never a false positive.
        bool called_unsafe_by_name = false;
        if (!called && (expr->kind == AST_EXPR_CALL || expr->kind == AST_EXPR_METHOD_CALL)) {
            Str cname = {0};
            if (expr->kind == AST_EXPR_CALL && expr->as.call.callee
                && expr->as.call.callee->kind == AST_EXPR_IDENT)
                cname = expr->as.call.callee->as.ident;
            else if (expr->kind == AST_EXPR_METHOD_CALL)
                cname = expr->as.method_call.method_name;
            if (cname.len > 0) {
                AstModule* scan[64]; size_t sn = 0; scan[sn++] = module;
                for (const AstImport* imp = module->imports; imp && sn < 64; imp = imp->next)
                    if (imp->module) scan[sn++] = imp->module;
                int generic_matches = 0, unsafe_matches = 0;
                for (size_t si = 0; si < sn; si++) {
                    size_t named_count = module_index_function_count(scan[si], cname);
                    for (size_t k = 0; k < named_count; k++) {
                        const AstDecl* d = module_index_function_at(scan[si], cname, named_count, k);
                        const AstFuncDecl* fd = &d->as.func_decl;
                        if (!fd->generic_params || fd->specialization_args) continue;
                        if (!sema_decl_opened(s_current_decl_origin, d)) continue;
                        generic_matches++;
                        if (fd->is_unsafe || fd->is_extern) unsafe_matches++;
                    }
                }
                if (generic_matches > 0 && generic_matches == unsafe_matches)
                    called_unsafe_by_name = true;
            }
        }
        if ((called && (called->is_unsafe || called->is_extern)) || called_unsafe_by_name) {
            sema_unsafe_error(module, expr->line, expr->column,
                "calling an unsafe function or extern requires an enclosing 'unsafe { ... }' block");
        } else if (expr->kind == AST_EXPR_METHOD_CALL
                   && (str_eq_cstr(expr->as.method_call.method_name, "toJson")
                       || str_eq_cstr(expr->as.method_call.method_name, "toString"))
                   && expr->as.method_call.object
                   && sema_type_contains_ptr(expr->as.method_call.object->resolved_type, 0)) {
            sema_unsafe_error(module, expr->line, expr->column,
                "reflection and serialization cannot expose a value containing raw Ptr storage in safe code");
        } else if (expr->kind == AST_EXPR_METHOD_CALL
                   && (str_eq_cstr(expr->as.method_call.method_name, "fromJson")
                       || (str_eq_cstr(expr->as.method_call.method_name, "default")
                           && !expr->as.method_call.args))
                   && expr->as.method_call.object) {
            // #896: generated deserialization CONSTRUCTS a value's raw Ptr field
            // (from JSON, as null), the deserialization mirror of the toJson
            // guard. `Own.fromJson(json)` is a type-qualified intrinsic sema
            // leaves backend-resolved, so read the type from the qualifier.
            // #959: `T.default()` constructs the zero value the same way.
            TypeInfo* built = sema_type_qualifier_type(ctx, module, symbols,
                                                       expr->as.method_call.object);
            if (!built) built = expr->as.method_call.object->resolved_type;
            if (sema_type_contains_ptr(built, 0)) {
                sema_unsafe_error(module, expr->line, expr->column,
                    "reflection and deserialization cannot construct a value containing raw Ptr storage in safe code");
            }
        } else if (expr->kind == AST_EXPR_INTERP) {
            // #896: string interpolation runs the generated to-string over the
            // value, the same reflection path `.toString()`/`.toJson()` guard,
            // so a Ptr-containing value cannot be interpolated in safe code.
            for (const AstInterpPart* ip = expr->as.interp.parts; ip; ip = ip->next) {
                // A bare Ptr / opt Ptr value is already caught reading it; only the
                // AGGREGATE case (a struct/container carrying a Ptr) needs the extra
                // reflection guard, so the diagnostic is not duplicated.
                if (ip->value && sema_type_contains_ptr(ip->value->resolved_type, 0)
                    && !sema_is_ptr_value_type(ip->value->resolved_type)) {
                    sema_unsafe_error(module, ip->value->line, ip->value->column,
                        "reflection and serialization cannot expose a value containing raw Ptr storage in safe code");
                    break;
                }
            }
        } else if ((expr->kind == AST_EXPR_IDENT || expr->kind == AST_EXPR_MEMBER
                    || expr->kind == AST_EXPR_INDEX || expr->kind == AST_EXPR_CALL
                    || expr->kind == AST_EXPR_METHOD_CALL)
                   && sema_is_ptr_value_type(expr->resolved_type)) {
            sema_unsafe_error(module, expr->line, expr->column,
                "reading, writing, copying or producing a raw Ptr requires an enclosing 'unsafe { ... }' block");
        } else if (expr->kind == AST_EXPR_OBJECT
                   && sema_type_contains_ptr(expr->resolved_type, 0)) {
            char ptr_msg[512];
            sema_unsafe_ptr_message(expr->resolved_type,
                "constructing a value with raw Ptr storage requires an enclosing 'unsafe { ... }' block or a safe factory",
                ptr_msg, sizeof ptr_msg);
            sema_unsafe_error(module, expr->line, expr->column, ptr_msg);
        } else if (expr->kind == AST_EXPR_CALL && expr->as.call.callee
                   && expr->as.call.callee->kind == AST_EXPR_IDENT
                   && str_eq_cstr(expr->as.call.callee->as.ident, "Array")
                   && sema_type_contains_ptr(expr->resolved_type, 0)) {
            // #898: `Array(Ptr, cap: N)` is a value CONSTRUCTOR (zero-inits its
            // element storage, like a struct literal), not a factory function —
            // it produces raw Ptr storage and needs the same guard as an object
            // literal. User factory functions returning a Ptr aggregate stay
            // safe: only the built-in Array constructor is caught here.
            char ptr_msg[512];
            sema_unsafe_ptr_message(expr->resolved_type,
                "constructing a value with raw Ptr storage requires an enclosing 'unsafe { ... }' block or a safe factory",
                ptr_msg, sizeof ptr_msg);
            sema_unsafe_error(module, expr->line, expr->column, ptr_msg);
        } else if (expr->kind == AST_EXPR_BOX && expr->as.unary.operand
                   && sema_type_contains_ptr(expr->as.unary.operand->resolved_type, 0)) {
            char ptr_msg[512];
            sema_unsafe_ptr_message(expr->as.unary.operand->resolved_type,
                "erasing a value containing raw Ptr storage into Any requires an enclosing 'unsafe { ... }' block",
                ptr_msg, sizeof ptr_msg);
            sema_unsafe_error(module, expr->line, expr->column, ptr_msg);
        }
    }
}

TypeInfo* sema_resolve_type(CompilerContext* ctx, AstTypeRef* type_ref) { return sema_resolve_type_internal(ctx, NULL, NULL, type_ref); }

/* Fold a VALUE generic argument (`cap: 16`) to a compile-time Int.
 *
 * Reuses the same `const_eval` that backs `const` bindings, so the accepted
 * grammar is identical — literals, earlier constants, enum cases and
 * arithmetic on them — rather than a second, subtly different notion of
 * "compile-time" existing only for type arguments.
 *
 * Returns false and reports a diagnostic if the expression is not a
 * compile-time Int. */
static bool sema_check_value_arg(AstModule* module, ConstResult r, Str arg_name,
                                 size_t line, size_t column, int64_t* out) {
    const char* file = sema_diag_file(module);
    AstTypeRef arg_stack = {0}; arg_stack.value_name = arg_name;
    AstTypeRef* arg = &arg_stack;
    arg->line = line; arg->column = column;
    if (!r.ok || !r.numeric) {
        char buf[256];
        snprintf(buf, sizeof buf,
                 "generic value argument '%.*s' must be a compile-time constant "
                 "(a literal, a 'const' binding, or arithmetic on them)",
                 (int)arg->value_name.len, arg->value_name.data);
        diag_error(file, (int)arg->line, (int)arg->column, buf);
        if (module) module->had_error = true;
        return false;
    }
    if (r.is_float) {
        char buf[256];
        snprintf(buf, sizeof buf,
                 "generic value argument '%.*s' must be an Int, not a Float",
                 (int)arg->value_name.len, arg->value_name.data);
        diag_error(file, (int)arg->line, (int)arg->column, buf);
        if (module) module->had_error = true;
        return false;
    }
    if (r.i < 0) {
        char buf[192];
        snprintf(buf, sizeof buf,
                 "generic value argument '%.*s' must not be negative (got %lld)",
                 (int)arg->value_name.len, arg->value_name.data, (long long)r.i);
        diag_error(file, (int)arg->line, (int)arg->column, buf);
        if (module) module->had_error = true;
        return false;
    }
    *out = (int64_t)r.i;
    return true;
}


/* ---------------------------------------------------------------------
 * `shader(files: ["a.wgsl", "b.wgsl"])` — a declared shader composition
 * (docs/shaders-and-the-compiler.md, shader_compose.h). The argument must be
 * a literal list of string literals: a shader is a build-time fact. The
 * parts are resolved, read, composed and validated with naga NOW, and the
 * call node is rewritten in place into
 *   Shader { text: "<composed>", sources: ["<resolved>", ...], generation: 0 }
 * so the backend embeds the text as a C string literal with no new code.
 * Returns false after reporting when the call is malformed. */
static AstExpr* sema_new_string_expr(CompilerContext* ctx, const char* text, size_t len, size_t line, size_t column) {
    AstExpr* e = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    memset(e, 0, sizeof(*e));
    e->kind = AST_EXPR_STRING;
    char* copy = arena_alloc(ctx->ast_arena, len + 1);
    memcpy(copy, text, len); copy[len] = '\0';
    e->as.string_lit = (Str){ copy, len };
    e->line = line; e->column = column;
    return e;
}

static void sema_register_shader_part(CompilerContext* ctx, const char* path) {
    for (size_t i = 0; i < ctx->shader_part_count; i++)
        if (strcmp(ctx->shader_parts[i], path) == 0) return;
    if (ctx->shader_part_count == ctx->shader_part_cap) {
        size_t ncap = ctx->shader_part_cap ? ctx->shader_part_cap * 2 : 16;
        const char** grown = arena_alloc(ctx->ast_arena, sizeof(const char*) * ncap);
        if (ctx->shader_part_count) memcpy(grown, ctx->shader_parts, sizeof(const char*) * ctx->shader_part_count);
        ctx->shader_parts = grown; ctx->shader_part_cap = ncap;
    }
    ctx->shader_parts[ctx->shader_part_count++] = path;
}

/* ---------------------------------------------------------------------
 * `embedText(file: "scenes/Hud.raescene")`: a text file built into the program as a String
 * (shader_compose.h). The argument must be a string literal, since it is a build-time fact. It is
 * read NOW, and the call node is rewritten in place into a string literal, so the backend embeds
 * it with no new code and no file is opened at run time, on any platform. The file is a build
 * input, as a shader part is: `rae watch` rebuilds when it changes. */
static bool sema_embed_text_from_call(CompilerContext* ctx, AstModule* module, AstExpr* expr) {
    const char* file = sema_diag_file(module);
    AstCallArg* file_arg = expr->as.call.args;
    bool shape_ok = file_arg && !file_arg->next && str_eq_cstr(file_arg->name, "file")
        && file_arg->value && file_arg->value->kind == AST_EXPR_STRING;
    if (!shape_ok) {
        diag_error(file, (int)expr->line, (int)expr->column,
                   "embedText(file: \"...\") takes one argument, 'file', a string literal: the file is "
                   "read at build time, so its name cannot be computed");
        module->had_error = true;
        expr->resolved_type = type_get_string(ctx->type_registry);
        return false;
    }
    Str literal = file_arg->value->as.string_lit;
    char* path = arena_alloc(ctx->ast_arena, literal.len + 1);
    memcpy(path, literal.data, literal.len);
    path[literal.len] = '\0';
    char err[2048];
    char* text = NULL;
    size_t text_len = 0;
    const char* resolved = NULL;
    int owner = rae_deps_owner_of(file);
    const char* package_dir = owner >= 0 ? rae_deps_dir(owner) : NULL;
    if (!embed_text_read(ctx->ast_arena, file, package_dir, ctx->project_root, ctx->stdlib_dir, path,
                         &text, &text_len, &resolved, err, sizeof err)) {
        diag_error(file, (int)expr->line, (int)expr->column, err);
        module->had_error = true;
        expr->resolved_type = type_get_string(ctx->type_registry);
        return false;
    }
    sema_register_shader_part(ctx, resolved);
    size_t line = expr->line, column = expr->column;
    memset(&expr->as, 0, sizeof(expr->as));
    expr->kind = AST_EXPR_STRING;
    expr->as.string_lit = (Str){ text, text_len };
    expr->line = line;
    expr->column = column;
    return true;
}

static bool sema_shader_from_call(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr) {
    (void)symbols;
    const char* file = sema_diag_file(module);
    AstCallArg* files_arg = expr->as.call.args;
    bool shape_ok = files_arg && !files_arg->next && files_arg->name.len > 0
        && str_eq_cstr(files_arg->name, "files") && files_arg->value
        && files_arg->value->kind == AST_EXPR_COLLECTION_LITERAL
        && files_arg->value->as.collection.elements;
    size_t count = 0;
    if (shape_ok) {
        for (AstCollectionElement* el = files_arg->value->as.collection.elements; el; el = el->next) {
            if (el->key || !el->value || el->value->kind != AST_EXPR_STRING) { shape_ok = false; break; }
            count++;
        }
    }
    if (!shape_ok) {
        diag_error(file, (int)expr->line, (int)expr->column,
                   "shader(files: [...]) takes one argument, 'files', a literal list of string literals "
                   "naming the WGSL parts in order (e.g. shader(files: [\"lib/noise.wgsl\", \"assets/main.wgsl\"])) — "
                   "a shader is composed and validated at build time, so its parts cannot be computed");
        module->had_error = true;
        expr->resolved_type = type_get_void(ctx->type_registry);
        return false;
    }
    const char** paths = arena_alloc(ctx->ast_arena, sizeof(const char*) * count);
    size_t i = 0;
    for (AstCollectionElement* el = files_arg->value->as.collection.elements; el; el = el->next) {
        Str lit = el->value->as.string_lit;
        char* c = arena_alloc(ctx->ast_arena, lit.len + 1);
        memcpy(c, lit.data, lit.len); c[lit.len] = '\0';
        paths[i++] = c;
    }
    char err[2048];
    ShaderComposition composition;
    int shader_owner = rae_deps_owner_of(file);
    if (!shader_compose(ctx->ast_arena, file, shader_owner >= 0 ? rae_deps_dir(shader_owner) : NULL, ctx->project_root, ctx->stdlib_dir, paths, count, &composition, err, sizeof err)) {
        diag_error(file, (int)expr->line, (int)expr->column, err);
        module->had_error = true;
        expr->resolved_type = type_get_void(ctx->type_registry);
        return false;
    }
    for (i = 0; i < count; i++) sema_register_shader_part(ctx, composition.resolved[i]);

    int bad_part = -1, bad_line = -1;
    ShaderValidation verdict = shader_validate(&composition, paths, err, sizeof err, &bad_part, &bad_line);
    const char* mode = getenv("RAE_SHADER_VALIDATE");
    bool require = mode && strcmp(mode, "require") == 0;
    if (verdict == SHADER_INVALID) {
        char buf[2600];
        if (bad_part >= 0)
            snprintf(buf, sizeof buf, "shader validation failed (naga): %s — at %s:%d (part %d of the composition)",
                     err, paths[bad_part], bad_line, bad_part + 1);
        else
            snprintf(buf, sizeof buf, "shader validation failed (naga): %s", err);
        diag_error(file, (int)expr->line, (int)expr->column, buf);
        module->had_error = true;
        expr->resolved_type = type_get_void(ctx->type_registry);
        return false;
    }
    if (verdict == SHADER_NAGA_MISSING) {
        if (require) {
            diag_error(file, (int)expr->line, (int)expr->column,
                       "shader not validated: naga not found and RAE_SHADER_VALIDATE=require "
                       "(install it with 'cargo install naga-cli', or set RAE_NAGA to the executable)");
            module->had_error = true;
            expr->resolved_type = type_get_void(ctx->type_registry);
            return false;
        }
        if (!ctx->shader_validation_warned) {
            ctx->shader_validation_warned = true;
            diag_warn(file, (int)expr->line, (int)expr->column,
                      "shader not validated: naga not found (cargo install naga-cli); "
                      "set RAE_SHADER_VALIDATE=off to silence");
        }
    }

    /* Rewrite: Shader { text, sources, generation }. */
    AstTypeRef* shader_type = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
    memset(shader_type, 0, sizeof(*shader_type));
    shader_type->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(shader_type->parts, 0, sizeof(AstIdentifierPart));
    shader_type->parts->text = str_from_cstr("Shader");
    shader_type->line = expr->line; shader_type->column = expr->column;

    AstObjectField* text_field = arena_alloc(ctx->ast_arena, sizeof(AstObjectField));
    memset(text_field, 0, sizeof(*text_field));
    text_field->name = str_from_cstr("text");
    text_field->value = sema_new_string_expr(ctx, composition.text, composition.text_len, expr->line, expr->column);

    AstExpr* sources = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    memset(sources, 0, sizeof(*sources));
    sources->kind = AST_EXPR_COLLECTION_LITERAL;
    sources->as.collection.is_bracketed = true;
    sources->line = expr->line; sources->column = expr->column;
    AstCollectionElement* tail = NULL;
    for (i = 0; i < count; i++) {
        AstCollectionElement* el = arena_alloc(ctx->ast_arena, sizeof(AstCollectionElement));
        memset(el, 0, sizeof(*el));
        el->value = sema_new_string_expr(ctx, composition.resolved[i], strlen(composition.resolved[i]), expr->line, expr->column);
        if (tail) tail->next = el; else sources->as.collection.elements = el;
        tail = el;
    }
    AstObjectField* sources_field = arena_alloc(ctx->ast_arena, sizeof(AstObjectField));
    memset(sources_field, 0, sizeof(*sources_field));
    sources_field->name = str_from_cstr("sources");
    sources_field->value = sources;

    AstExpr* zero = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    memset(zero, 0, sizeof(*zero));
    zero->kind = AST_EXPR_INTEGER;
    zero->as.integer = str_from_cstr("0");
    zero->line = expr->line; zero->column = expr->column;
    AstObjectField* generation_field = arena_alloc(ctx->ast_arena, sizeof(AstObjectField));
    memset(generation_field, 0, sizeof(*generation_field));
    generation_field->name = str_from_cstr("generation");
    generation_field->value = zero;

    text_field->next = sources_field;
    sources_field->next = generation_field;

    size_t line = expr->line, column = expr->column;
    memset(&expr->as, 0, sizeof(expr->as));
    expr->kind = AST_EXPR_OBJECT;
    expr->line = line; expr->column = column;
    expr->decl_link = NULL;
    expr->resolved_type = NULL;
    expr->as.object_literal.type = shader_type;
    expr->as.object_literal.fields = text_field;
    return true;
}

/* The List-shaped API of Array(T, cap: N) (array_methods.h): the first time a
 * cap is seen, its method module is synthesized and prepended to the merged
 * program, so `arr.copyAt(index: i)` resolves like any generic method. */
static int64_t s_array_caps[256];
static size_t s_array_cap_count = 0;
static void sema_ensure_array_methods(CompilerContext* ctx, AstModule* module, int64_t cap) {
    if (!module || cap <= 0) return;
    for (size_t i = 0; i < s_array_cap_count; i++) if (s_array_caps[i] == cap) return;
    if (s_array_cap_count < sizeof(s_array_caps) / sizeof(s_array_caps[0])) s_array_caps[s_array_cap_count++] = cap;
    AstDecl* decls = array_methods_synthesize(ctx->ast_arena, cap);
    if (!decls) return;
    AstDecl* last = decls;
    while (last->next) last = last->next;
    last->next = module->decls;
    module->decls = decls;
    for (AstDecl* d = decls; d != last->next; d = d->next) register_decl(ctx, d);
}

static bool sema_resolve_value_arg(AstModule* module, SymbolTable* symbols,
                                   AstTypeRef* arg, int64_t* out) {
    if (arg->value_is_folded) { *out = arg->value_folded; return true; }
    if (!sema_check_value_arg(module, const_eval(symbols, arg->value_expr),
                              arg->value_name, arg->line, arg->column, out)) return false;
    arg->value_folded = *out;
    arg->value_is_folded = true;
    return true;
}

/* Array(T, cap: N) — the built-in fixed-size by-value aggregate.
 *
 * Spelled like a user generic but implemented as a builtin, because no Rae
 * type can express inline N-element storage; that is the feature being added.
 * See docs/value-aggregates-and-ownership.md §1.4. */
static TypeInfo* sema_resolve_array_type(CompilerContext* ctx, AstModule* module,
                                         SymbolTable* symbols, AstTypeRef* type_ref,
                                         TypeInfo* (*resolve)(CompilerContext*, AstModule*, SymbolTable*, AstTypeRef*)) {
    const char* file = sema_diag_file(module);
    AstTypeRef* elem_ref = NULL;
    AstTypeRef* cap_ref = NULL;
    for (AstTypeRef* a = type_ref->generic_args; a; a = a->next) {
        if (a->is_value_arg) {
            if (!str_eq_cstr(a->value_name, "cap")) {
                char buf[256];
                snprintf(buf, sizeof buf, "Array takes a 'cap:' value argument; got '%.*s'",
                         (int)a->value_name.len, a->value_name.data);
                diag_error(file, (int)a->line, (int)a->column, buf);
                if (module) module->had_error = true;
                return NULL;
            }
            if (cap_ref) {
                diag_error(file, (int)a->line, (int)a->column, "Array given 'cap:' more than once");
                if (module) module->had_error = true;
                return NULL;
            }
            cap_ref = a;
        } else {
            if (elem_ref) {
                diag_error(file, (int)a->line, (int)a->column,
                           "Array takes exactly one element type");
                if (module) module->had_error = true;
                return NULL;
            }
            elem_ref = a;
        }
    }
    if (!elem_ref || !cap_ref) {
        diag_error(file, (int)type_ref->line, (int)type_ref->column,
                   "Array type must be written 'Array(T, cap: N)' with an element type and a compile-time cap");
        if (module) module->had_error = true;
        return NULL;
    }

    int64_t count = 0;
    if (!sema_resolve_value_arg(module, symbols, cap_ref, &count)) return NULL;

    TypeInfo* elem = resolve(ctx, module, symbols, elem_ref);
    sema_ensure_array_methods(ctx, module, count);
    return type_get_array(ctx->type_registry, elem, count);
}

/* Resolve `Array(T, cap: N)` written in EXPRESSION position — the
 * zero-initializing constructor form. The parser sees an ordinary call, so
 * the element type arrives as an identifier expression rather than a type
 * ref; rebuild the type ref and resolve it through the normal path so the
 * constructor and the type annotation can never disagree.
 *
 * Returns NULL (with a diagnostic) if the call is not a well-formed Array. */
/* The type a type argument's expression names: `Int`, `List(Int)`, `Pair(List(Int))` */
static AstTypeRef* sema_type_ref_of_expr(CompilerContext* ctx, const AstExpr* expr) {
    const AstExpr* named = expr->kind == AST_EXPR_CALL ? expr->as.call.callee : expr;
    AstTypeRef* type = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
    memset(type, 0, sizeof(*type));
    type->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
    memset(type->parts, 0, sizeof(*type->parts));
    if (named && named->kind == AST_EXPR_IDENT) type->parts->text = named->as.ident;
    type->line = expr->line;
    type->column = expr->column;
    AstTypeRef* last = NULL;
    for (const AstCallArg* a = expr->kind == AST_EXPR_CALL ? expr->as.call.args : NULL; a; a = a->next) {
        AstTypeRef* argument = NULL;
        if (a->name.len) {  /* `Array(Int, cap: 4)` */
            argument = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
            argument->is_value_arg = true;
            argument->value_name = a->name;
            argument->value_expr = a->value;
            argument->line = expr->line;
            argument->column = expr->column;
        } else {
            argument = sema_type_ref_of_expr(ctx, a->value);
        }
        if (!last) type->generic_args = argument; else last->next = argument;
        last = argument;
    }
    return type;
}

static TypeInfo* sema_array_type_from_call(CompilerContext* ctx, AstModule* module,
                                           SymbolTable* symbols, AstExpr* expr) {
    const char* file = sema_diag_file(module);
    AstCallArg* elem_arg = NULL;
    AstCallArg* cap_arg = NULL;
    for (AstCallArg* a = expr->as.call.args; a; a = a->next) {
        if (a->name.len > 0) {
            if (!str_eq_cstr(a->name, "cap")) {
                char buf[256];
                snprintf(buf, sizeof buf, "Array takes a 'cap:' value argument; got '%.*s'",
                         (int)a->name.len, a->name.data);
                diag_error(file, (int)expr->line, (int)expr->column, buf);
                if (module) module->had_error = true;
                return NULL;
            }
            cap_arg = a;
        } else if (!elem_arg) {
            elem_arg = a;
        }
    }
    if (!elem_arg || !cap_arg) {
        diag_error(file, (int)expr->line, (int)expr->column,
                   "Array constructor must be written 'Array(T, cap: N)' with an element type and a compile-time cap");
        if (module) module->had_error = true;
        return NULL;
    }

    int64_t count = 0;
    if (!sema_check_value_arg(module, const_eval(symbols, cap_arg->value),
                              cap_arg->name, expr->line, expr->column, &count)) return NULL;

    TypeInfo* elem = NULL;
    if (elem_arg->value->kind == AST_EXPR_IDENT) {
        AstTypeRef* tr = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        memset(tr, 0, sizeof(*tr));
        AstIdentifierPart* part = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
        memset(part, 0, sizeof(*part));
        part->text = elem_arg->value->as.ident;
        tr->parts = part;
        tr->line = expr->line; tr->column = expr->column;
        elem = sema_resolve_type_internal(ctx, module, symbols, tr);
    } else if (elem_arg->value->kind == AST_EXPR_CALL &&
               elem_arg->value->as.call.callee->kind == AST_EXPR_IDENT &&
               str_eq_cstr(elem_arg->value->as.call.callee->as.ident, "Array")) {
        elem = sema_array_type_from_call(ctx, module, symbols, elem_arg->value);
    } else if (sema_arg_is_type_name(symbols, elem_arg->value)) {
        elem = sema_resolve_type_internal(ctx, module, symbols, sema_type_ref_of_expr(ctx, elem_arg->value));
    }
    if (!elem || elem->kind == TYPE_VOID) {
        diag_error(file, (int)expr->line, (int)expr->column,
                   "Array's first argument must name an element type");
        if (module) module->had_error = true;
        return NULL;
    }
    TypeInfo* arr = type_get_array(ctx->type_registry, elem, count);
    sema_ensure_array_methods(ctx, module, count);
    /* Register for typedef emission. `let a = Array(Float, cap: 4)` has no
     * type annotation anywhere, so without this the struct would be used and
     * never declared. Registration is keyed on an AstTypeRef, so synthesize
     * one carrying the resolved type. */
    AstTypeRef* reg = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
    memset(reg, 0, sizeof(*reg));
    reg->resolved_type = arr;
    reg->line = expr->line; reg->column = expr->column;
    sema_register_generic_type(ctx, reg);
    return arr;
}


/* ---------------------------------------------------------------------
 * The own-argument rule. docs/value-aggregates-and-ownership.md §2.2.
 *
 * Where a parameter is `own T` and T owns heap storage, the argument must
 * be an OWNING expression. Passing a borrow or a global hands the callee
 * something it will free but does not own — the shape behind log_overlay's
 * double-free and queue #222's dangling global.
 *
 * Checkable from types and expression kinds alone: no dataflow, no new IR.
 * Deliberately does NOT catch use-after-move within a function (§2.3).
 * ------------------------------------------------------------------- */

/* Does this expression produce a value the callee may take ownership of? */
static bool expr_is_owning(SymbolTable* symbols, const AstExpr* e) {
    if (!e) return true;  /* nothing to say; don't invent an error */
    switch (e->kind) {
        /* Fresh values: the callee is the only owner. */
        case AST_EXPR_CALL:
        case AST_EXPR_METHOD_CALL:
        case AST_EXPR_INTERP:
        case AST_EXPR_OBJECT:
        case AST_EXPR_COLLECTION_LITERAL:
        case AST_EXPR_LIST:
        case AST_EXPR_STRING:
        case AST_EXPR_MATCH:   /* each arm is copied, moved or fresh */
            return true;
        /* Explicit transfer — the author has said this is intentional. */
        case AST_EXPR_OWN:
            return true;
        /* A local is owning unless it was bound from something that isn't
         * (§2.4, one hop). A view/mod parameter and a global are marked
         * non-owning where their symbols are created. */
        case AST_EXPR_IDENT: {
            Symbol* sym = symbol_table_lookup(symbols, e->as.ident);
            if (sym && sym->is_non_owning) return false;
            return true;
        }
        /* Reading a field out of a borrow yields storage owned by whatever
         * the borrow points at. */
        case AST_EXPR_MEMBER: {
            const AstExpr* obj = e->as.member.object;
            if (obj && obj->kind == AST_EXPR_IDENT) {
                Symbol* sym = symbol_table_lookup(symbols, obj->as.ident);
                if (sym && sym->is_non_owning) return false;
            }
            return true;
        }
        /* Boxing/unboxing is a representation change, not a transfer. */
        case AST_EXPR_BOX:
        case AST_EXPR_UNBOX:
            return expr_is_owning(symbols, e->as.unary.operand);
        default:
            return true;
    }
}

/* Would handing this expression to `own T` free storage someone else owns?
 * Only fires when T actually owns heap storage — the rule stays invisible
 * in numeric code (open question 3, answered as the narrow reading). */
/* The base name of a place (`a.b[i].c` -> `a`), when it is a read-only view:
 * a `view` parameter or local, an optional view, or a call returning `view T`
 * — the same rule the `=>` promotion check applies. Returns the name in *base
 * (empty for a call). */
static bool expr_roots_in_view(SymbolTable* symbols, const AstExpr* e, Str* base) {
    while (e && (e->kind == AST_EXPR_MEMBER || e->kind == AST_EXPR_INDEX))
        e = (e->kind == AST_EXPR_MEMBER) ? e->as.member.object : e->as.index.target;
    if (base) *base = (Str){0};
    if (!e) return false;
    if (e->kind == AST_EXPR_IDENT) {
        Symbol* sym = symbol_table_lookup(symbols, e->as.ident);
        if (!sym) return false;
        bool view_type = sym->type
            && ((sym->type->kind == TYPE_REF && !sym->type->as.ref.is_mod)
                || (sym->type->kind == TYPE_OPT && sym->type->as.opt.base
                    && sym->type->as.opt.base->kind == TYPE_REF
                    && !sym->type->as.opt.base->as.ref.is_mod));
        if (sym->is_owned_param) return false;
        if (view_type || (sym->is_immutable && sym->bind_kind == BIND_READONLY_REF)) {
            if (base) *base = e->as.ident;
            return true;
        }
        return false;
    }
    if (e->kind == AST_EXPR_CALL && e->decl_link && e->decl_link->kind == AST_DECL_FUNC) {
        const AstFuncDecl* fd = &e->decl_link->as.func_decl;
        return fd->returns && fd->returns->type
            && fd->returns->type->is_view && !fd->returns->type->is_mod;
    }
    return false;
}

/* docs/let-is-frozen.md: a `let` is a FROZEN value — nothing in it may be
 * changed, at any depth. Is `e` (a write target, or an argument handed to a
 * `mod` parameter) storage owned by a `let` binding? Walks member/element
 * access to the root name; a step through a pointer (`Ptr`, `Buffer`) or a
 * reference (a `mod`/`view` alias) leaves the let's own storage — the write
 * lands in what it points at, which the let does not freeze. View roots are
 * rejected elsewhere. Returns the root name in *base. */
static int s_let_root_decl_line = 0;  /* the last root found by expr_roots_in_let */
static bool expr_roots_in_let(SymbolTable* symbols, const AstExpr* e, Str* base) {
    while (e && (e->kind == AST_EXPR_MEMBER || e->kind == AST_EXPR_INDEX)) {
        const AstExpr* object = (e->kind == AST_EXPR_MEMBER) ? e->as.member.object : e->as.index.target;
        const TypeInfo* ot = object ? object->resolved_type : NULL;
        if (ot && (ot->kind == TYPE_REF || ot->kind == TYPE_BUFFER)) return false;
        e = object;
    }
    if (!e || e->kind != AST_EXPR_IDENT) return false;
    Symbol* sym = symbol_table_lookup(symbols, e->as.ident);
    /* A place lent to a task is frozen too, whatever its binding, until its
     * taskScope ends: a `var`, or a `mod` parameter whose storage a task
     * reads */
    if (sym && sym->lent_line > 0) {
        if (base) *base = e->as.ident;
        s_let_root_decl_line = sym->decl_line;
        s_let_root_lent_line = sym->lent_line;
        return true;
    }
    s_let_root_lent_line = 0;
    if (!sym || sym->bind_kind != BIND_LET || !sym->is_immutable || !sym->type) return false;
    const TypeInfo* t = sym->type;
    if (t->kind == TYPE_OPT && t->as.opt.base) t = t->as.opt.base;
    if (t->kind == TYPE_REF || t->kind == TYPE_BUFFER) return false;
    if (base) *base = e->as.ident;
    s_let_root_decl_line = sym->decl_line;
    return true;
}

/* `a.b[i].c` as written, for a diagnostic (an index prints as `[...]`) */
static void sema_render_access(const AstExpr* e, char* out, size_t cap) {
    if (!cap) return;
    out[0] = '\0';
    if (!e) return;
    if (e->kind == AST_EXPR_IDENT) {
        snprintf(out, cap, "%.*s", (int)e->as.ident.len, e->as.ident.data);
    } else if (e->kind == AST_EXPR_MEMBER) {
        sema_render_access(e->as.member.object, out, cap);
        size_t used = strlen(out);
        snprintf(out + used, cap - used, ".%.*s", (int)e->as.member.member.len, e->as.member.member.data);
    } else if (e->kind == AST_EXPR_INDEX) {
        sema_render_access(e->as.index.target, out, cap);
        size_t used = strlen(out);
        snprintf(out + used, cap - used, "[...]");
    }
}

/* A write into a frozen `let` is an ERROR (docs/let-is-frozen.md).
 * RAE_FROZEN_LET=warn downgrades it to a warning, to migrate code from
 * before the rule. `action` says what was done to the let ("cannot modify
 * 'a.b'", "cannot pass 'a' to 'mod' parameter 'x'"). */
static void sema_report_let_write(AstModule* module, int line, int column, Str root, const char* action) {
    char buffer[400];
    if (s_let_root_lent_line > 0) {
        snprintf(buffer, sizeof buffer,
                 "%s: '%.*s' is lent to a task by the spawn at line %d, so it is frozen until its taskScope "
                 "ends (docs/lightweight-spawn-design.md §14.2)",
                 action, (int)root.len, root.data, s_let_root_lent_line);
        diag_error(sema_diag_file(module), line, column, buffer);
        module->had_error = true;
        return;
    }
    snprintf(buffer, sizeof buffer,
             "%s: '%.*s' (declared at line %d) is a 'let', which is frozen (docs/let-is-frozen.md); declare it 'var'",
             action, (int)root.len, root.data, s_let_root_decl_line);
    const char* mode = getenv("RAE_FROZEN_LET");
    if (mode && strcmp(mode, "warn") == 0) {
        diag_warn(sema_diag_file(module), line, column, buffer);
        return;
    }
    diag_error(sema_diag_file(module), line, column, buffer);
    module->had_error = true;
}

/* A method call on a let: `numbers.add(value: 3)`. With a bound decl, its
 * `this` decides; a generic container method is bound by the backend, so
 * without one every same-named method on the receiver's type is consulted
 * and the call counts as mutating when all of them take `this: mod`. */
static void sema_warn_let_receiver(AstModule* module, SymbolTable* symbols, const AstExpr* call) {
    const AstExpr* receiver = call->as.method_call.object;
    Str root = {0};
    if (!receiver) return;
    bool on_let = expr_roots_in_let(symbols, receiver, &root);
    /* A view receiver of a method with a bound decl is checked with its
     * arguments (sema_reject_view_to_mod); one the backend binds (a generic
     * container method: `holder.numbers.add(...)` through a `view holder`)
     * is checked here, the way a let receiver is */
    bool on_view = !on_let && !(call->decl_link && call->decl_link->kind == AST_DECL_FUNC)
        && expr_roots_in_view(symbols, receiver, &root);
    if (!on_let && !on_view) return;
    Str method = call->as.method_call.method_name;
    bool mutating = false;
    if (call->decl_link && call->decl_link->kind == AST_DECL_FUNC) {
        const AstParam* self = call->decl_link->as.func_decl.params;
        while (sema_pl_is_type_param(self)) self = self->next;
        mutating = self && str_eq_cstr(self->name, "this") && self->type && self->type->is_mod;
    } else {
        const TypeInfo* rt = receiver->resolved_type;
        if (rt && rt->kind == TYPE_REF) rt = rt->as.ref.base;
        Str receiver_base = sema_struct_template_name(rt);
        if (receiver_base.len == 0) return;
        size_t total = 0, mods = 0;
        for (Symbol* sym = symbol_table_first(symbols, method); sym; sym = sym->sameNext) {
            if (!sym->decl || sym->decl->kind != AST_DECL_FUNC) continue;
            const AstParam* self = sym->decl->as.func_decl.params;
            while (sema_pl_is_type_param(self)) self = self->next;
            if (!self || !str_eq_cstr(self->name, "this") || !self->type) continue;
            if (!str_eq(get_base_type_name(self->type), receiver_base)) continue;
            total++;
            if (self->type->is_mod) mods++;
        }
        mutating = total > 0 && mods == total;
    }
    if (!mutating) return;
    char path[200]; sema_render_access(receiver, path, sizeof path);
    if (on_view) {
        char buffer[400];
        snprintf(buffer, sizeof buffer,
                 "'%.*s' is a read-only view, but '%.*s' changes '%s' (its 'this' is 'mod'). "
                 "Declare '%.*s' as 'mod' where it is bound",
                 (int)root.len, root.data, (int)method.len, method.data, path, (int)root.len, root.data);
        diag_error(sema_diag_file(module), (int)call->line, (int)call->column, buffer);
        module->had_error = true;
        return;
    }
    char action[320];
    snprintf(action, sizeof action, "cannot call mutating method '%.*s' on '%s'",
             (int)method.len, method.data, path);
    sema_report_let_write(module, (int)call->line, (int)call->column, root, action);
}

/* docs/binding-modes-design.md §4.1: a view passed to a `mod` parameter
 * would let the callee write through a read-only promise — the argument
 * form of the `=>` rule (fixture 613). */
static void sema_reject_view_to_mod(AstModule* module, SymbolTable* symbols,
                                    const AstParam* p, const AstExpr* value) {
    if (!p || !p->type || !p->type->is_mod || !value) return;
    Str root = {0};
    if (!str_eq_cstr(p->name, "this") && expr_roots_in_let(symbols, value, &root)) {
        char path[200]; sema_render_access(value, path, sizeof path);
        char action[320];
        snprintf(action, sizeof action, "cannot pass '%s' to 'mod' parameter '%.*s'",
                 path, (int)p->name.len, p->name.data);
        sema_report_let_write(module, (int)value->line, (int)value->column, root, action);
        return;
    }
    if (!expr_roots_in_view(symbols, value, &root)) return;
    char buffer[320];
    if (root.len > 0)
        snprintf(buffer, sizeof buffer,
                 "'%.*s' is a read-only view, but parameter '%.*s' is 'mod': the callee could write "
                 "through it. Declare '%.*s' as 'mod' where it is bound, or take the parameter as 'view'",
                 (int)root.len, root.data, (int)p->name.len, p->name.data, (int)root.len, root.data);
    else
        snprintf(buffer, sizeof buffer,
                 "a call returning a read-only view cannot be passed to parameter '%.*s', which is 'mod'",
                 (int)p->name.len, p->name.data);
    diag_error(sema_diag_file(module), (int)value->line, (int)value->column, buffer);
    module->had_error = true;
}

/* The view rule for a call sema leaves unbound (the backend binds a generic
 * by name when sema cannot infer its `T`): an argument named for a parameter
 * that EVERY function of that name declares `mod` must not be a view */
static void sema_reject_view_to_mod_unbound(AstModule* module, SymbolTable* symbols, const AstExpr* call) {
    if (!call || call->kind != AST_EXPR_CALL || !call->as.call.callee
        || call->as.call.callee->kind != AST_EXPR_IDENT) return;
    Str name = call->as.call.callee->as.ident;
    for (AstCallArg* a = call->as.call.args; a; a = a->next) {
        if (!a->name.len || !a->value) continue;
        const AstParam* mod_param = NULL;
        size_t total = 0, mods = 0;
        for (Symbol* sym = symbol_table_first(symbols, name); sym; sym = sym->sameNext) {
            if (!sym->decl || sym->decl->kind != AST_DECL_FUNC) continue;
            for (const AstParam* p = sym->decl->as.func_decl.params; p; p = p->next) {
                if (!str_eq(p->name, a->name)) continue;
                total++;
                if (p->type && p->type->is_mod) { mods++; mod_param = p; }
                break;
            }
        }
        if (total > 0 && mods == total) sema_reject_view_to_mod(module, symbols, mod_param, a->value);
    }
}

/* `match subject { case a => x  default => y }` as a value: its type is that
 * of its arms (ensure_type_match settles it once the destination is known).
 * The value spaces follow the match statement's rule: an open one (Int,
 * String) needs a `default`, an enum without one names every case. */
static void sema_analyze_match_expr(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* expr) {
    AstExpr* subject = expr->as.match_expr.subject;
    if (subject) sema_analyze_expr(ctx, module, symbols, subject, true);
    sema_check_match_subject(module, subject);
    const AstDecl* enum_decl = NULL;
    Str enum_name = {0};
    bool has_default = false;
    for (AstMatchArm* arm = expr->as.match_expr.arms; arm; arm = arm->next) {
        if (arm->pattern) {
            sema_analyze_expr(ctx, module, symbols, arm->pattern, true);
            if (arm->pattern->kind == AST_EXPR_MEMBER && arm->pattern->as.member.object->kind == AST_EXPR_IDENT) {
                Symbol* sym = symbol_table_lookup(symbols, arm->pattern->as.member.object->as.ident);
                if (sym && sym->decl && sym->decl->kind == AST_DECL_ENUM) {
                    enum_decl = sym->decl;
                    enum_name = arm->pattern->as.member.object->as.ident;
                }
            }
        } else {
            has_default = true;
        }
        if (!arm->value) continue;
        sema_analyze_expr(ctx, module, symbols, arm->value, true);
        TypeInfo* type = arm->value->resolved_type ? sema_strip_ref(arm->value->resolved_type) : NULL;
        if (!expr->resolved_type && type && type->kind != TYPE_VOID && arm->value->kind != AST_EXPR_NONE)
            expr->resolved_type = type;
        if (sema_typeinfo_uncopyable(ctx, type) && sema_expr_copies_place(arm->value))
            sema_report_uncopyable(module, sema_diag_file(module), arm->value->line, arm->value->column, type->name,
                                   "out of a match arm");
    }
    if (has_default) return;
    char message[256];
    message[0] = '\0';
    if (enum_decl) {
        for (const AstEnumMember* member = enum_decl->as.enum_decl.members; member && !message[0]; member = member->next) {
            bool covered = false;
            for (const AstMatchArm* arm = expr->as.match_expr.arms; arm && !covered; arm = arm->next)
                covered = sema_pattern_names_member(arm->pattern, enum_name, member->name);
            if (!covered)
                snprintf(message, sizeof message, "non-exhaustive match on enum '%.*s': missing case '%.*s.%.*s' (add it)",
                         (int)enum_name.len, enum_name.data, (int)enum_name.len, enum_name.data,
                         (int)member->name.len, member->name.data);
        }
    } else {
        TypeInfo* type = subject && subject->resolved_type ? sema_strip_ref(subject->resolved_type) : NULL;
        if (type && (type->kind == TYPE_INT || type->kind == TYPE_STRING))
            snprintf(message, sizeof message, "match on %s requires a 'default' arm (its value space is open-ended)",
                     type->kind == TYPE_INT ? "Int" : "String");
    }
    if (!message[0]) return;
    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, message);
    module->had_error = true;
}

/* `own x` asserts a move; a `copy` parameter takes a copy and a `view` or
 * `mod` one borrows, so nothing moves, x stays, and the word is wrong there.
 * The message into `out`; false when the argument is fine. The C emission
 * asks too, for the calls of generic bodies, which sema does not resolve. */
bool sema_own_argument_error(const AstFuncDecl* fd, const AstParam* param, const AstExpr* value, char* out, size_t size) {
    if (!param || !param->type || !value || value->kind != AST_EXPR_OWN) return false;
    const AstTypeRef* type = param->type;
    const char* mode = type->is_copy ? "copy" : type->is_mod ? "mod" : type->is_view ? "view" : NULL;
    if (!mode) return false;
    if (type->is_mod && fd && str_eq_cstr(fd->name, "drop") && !fd->generic_params && param == fd->params) {
        snprintf(out, size, "a destructor takes the value as 'mod', and an explicit drop of a local consumes it; "
                            "leave out the 'own'");
        return true;
    }
    const char* does = type->is_copy ? "takes a copy" : "borrows it";
    const AstExpr* moved = value->as.unary.operand;
    if (moved && moved->kind == AST_EXPR_IDENT)
        snprintf(out, size,
                 "'own %.*s' moves, but parameter '%.*s' is '%s': the callee %s and '%.*s' "
                 "stays. Remove 'own', or declare the parameter 'own' to take it",
                 (int)moved->as.ident.len, moved->as.ident.data, (int)param->name.len, param->name.data,
                 mode, does, (int)moved->as.ident.len, moved->as.ident.data);
    else
        snprintf(out, size,
                 "'own' moves, but parameter '%.*s' is '%s': the callee %s. Remove 'own', "
                 "or declare the parameter 'own'",
                 (int)param->name.len, param->name.data, mode, does);
    return true;
}

/* Is `sym` a local that owns its value? A reference binding, a borrowed
 * parameter and a global are not: what they name is copied, not moved. */
static bool sema_symbol_owns_value(const Symbol* sym) {
    if (!sym || sym->is_non_owning || sym->scope_depth <= 0) return false;
    if (sym->bind_kind == BIND_READONLY_REF) return false;
    if (!sym->type) return true;
    if (sym->type->kind == TYPE_REF) return false;
    return !(sym->type->kind == TYPE_OPT && sym->type->as.opt.base && sym->type->as.opt.base->kind == TYPE_REF);
}

/* Does a value of `type` free something when it is dropped? The type is
 * spelled with its arguments: a List's element type alone says whether the
 * List is one, and it has no drop without it. */
static bool sema_type_frees_heap(CompilerContext* ctx, AstModule* module, TypeInfo* type) {
    while (type && (type->kind == TYPE_REF || type->kind == TYPE_OPT))
        type = type->kind == TYPE_REF ? type->as.ref.base : type->as.opt.base;
    return type && type_needs_cascade_drop(ctx, module, sema_type_ref_of(ctx, type), 0);
}

/* Does `own operand` move a local: one that owns a value something frees (heap,
 * or a Task)? Anything else is a plain value, or a place the move empties. */
static bool sema_own_moves_local(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                 const AstExpr* operand) {
    if (!operand || operand->kind != AST_EXPR_IDENT || !operand->resolved_type) return false;
    if (!sema_symbol_owns_value(symbol_table_lookup(symbols, operand->as.ident))) return false;
    TypeInfo* type = operand->resolved_type;
    return type->kind == TYPE_TASK || sema_type_frees_heap(ctx, module, type);
}

static void sema_check_own_args(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                const AstFuncDecl* fd, AstCallArg* args, bool skip_receiver) {
    if (!fd || !module) return;
    const AstParam* p = fd->params;
    while (sema_pl_is_type_param(p)) p = p->next;   /* `T: type` takes no argument */
    AstCallArg* a = args;
    if (skip_receiver && p) p = p->next;
    while (p && a) {
        /* The view rule pairs by NAME: a generic's `T: type` parameters, or
         * a call that leaves a defaulted one out, shift the positions (a
         * view passed to `mod list` was checked against `T`) */
        const AstParam* named = p;
        if (a->name.len && !str_eq(a->name, p->name)) {
            named = NULL;
            for (const AstParam* q = fd->params; q; q = q->next)
                if (str_eq(q->name, a->name)) { named = q; break; }
        }
        sema_reject_view_to_mod(module, symbols, named, a->value);
        /* The `let x: T = f()` rule for an argument too: a parameter that
         * takes a VALUE (not `view`/`mod`) cannot take a reference-returning
         * call. `list.add(value: queryViewAt(...))` passed every check and
         * reached the C compiler as a pointer handed to a struct parameter. */
        if (named && named->type && !named->type->is_view && !named->type->is_mod
            && a->value
            && (a->value->kind == AST_EXPR_CALL
                || (a->value->kind == AST_EXPR_METHOD_CALL && a->value->decl_link))
            && sema_call_returns_reference(module, a->value)) {
            char message[320];
            snprintf(message, sizeof message,
                     "this call returns a reference, and '%.*s' takes a value; copying what it "
                     "refers to must be spelled out: write 'copy' before the call, or bind it first "
                     "('let source: view T = ...') and pass the named binding",
                     (int)named->name.len, named->name.data);
            diag_error(sema_diag_file(module), (int)a->value->line, (int)a->value->column, message);
            module->had_error = true;
        }
        /* `type_needs_cascade_drop`, not `type_owns_heap_storage`: the
         * latter does not count a bare String (it only reports types whose
         * FIELDS own heap), and String is the single most common `own`
         * parameter. The question here is "would the callee free
         * something?", which is exactly cascade-drop.
         *
         * The param type is also consulted through the ARGUMENT's resolved
         * type, because a generic container's parameter is the
         * unsubstituted `T` — `List(String).add(value: own T)` is the
         * log_overlay shape and `T` alone says nothing about heap. The
         * argument must typecheck against the parameter, so its type is the
         * same type, just already substituted. */
        bool owns_heap = false;
        if (p->type && p->type->is_own) {
            owns_heap = type_needs_cascade_drop(ctx, module, p->type, 0);
            if (!owns_heap && a->value && a->value->resolved_type) {
                owns_heap = sema_type_frees_heap(ctx, module, a->value->resolved_type);
            }
        }
        /* The move itself (docs/ownership-model.md "Function-call rule"):
         * a bare local, or `own x`, handed to `own T` of a heap-owning type
         * is consumed — codegen skips the caller's scope-exit drop and the
         * callee drops it. Record it on the argument so the lifecycle pass
         * (flow_stmt) rejects a later use of that local. A view/mod
         * parameter or a global is not a move and is reported just below. */
        if (p->type && p->type->is_own && owns_heap && a->value) {
            const AstExpr* moved = a->value->kind == AST_EXPR_OWN ? a->value->as.unary.operand : a->value;
            if (moved && moved->kind == AST_EXPR_IDENT) {
                Symbol* sym = symbol_table_lookup(symbols, moved->as.ident);
                /* An alias handed to `own` is COPIED (the codegen's
                 * own_takes_copy), so it is not consumed. */
                if (sema_symbol_owns_value(sym)) a->moves_local = true;
                if (sym && sym->lent_line > 0) {
                    s_let_root_lent_line = sym->lent_line;
                    char action[200];
                    snprintf(action, sizeof action, "cannot move '%.*s'", (int)moved->as.ident.len, moved->as.ident.data);
                    sema_report_let_write(module, (int)a->value->line, (int)a->value->column, moved->as.ident, action);
                }
            }
        }
        /* A non-owning place handed to `own` (a view parameter, a global,
         * a field of a borrow) is no longer an error: the callee receives a
         * deep COPY (docs/binding-modes-design.md §2, "alias or field" row),
         * so nothing the caller still owns is freed. */
        (void)expr_is_owning;
        char own_error[400];
        if (sema_own_argument_error(fd, named ? named : p, a->value, own_error, sizeof own_error)) {
            a->value->as.unary.moves_local = false;   /* this error is enough */
            diag_error(sema_diag_file(module), (int)a->value->line, (int)a->value->column, own_error);
            module->had_error = true;
        }
        p = p->next; a = a->next;
    }
}

// `alias Name = Type` (#647): find the aliased target AstTypeRef for `name` in
// this module or any it imports. Aliases are transparent — `name` resolves to
// the target's TypeInfo, so it is the same type (identical layout, dot-syntax
// methods, no conversions). Returns NULL when `name` is not an alias.
static const AstTypeRef* find_alias_target(const AstModule* module, Str name, int depth) {
    if (!module || depth > 16) return NULL;
    // Each module once per lookup (most names are not aliases, and walking
    // every path of the import DAG re-scanned shared modules exponentially).
    if (depth == 0) decl_visit_begin();
    if (!decl_visit_first(module, depth)) return NULL;
    const AstTypeRef* own = module_index_find_alias(module, name);
    if (own) return own;
    for (const AstImport* imp = module->imports; imp; imp = imp->next) {
        if (imp->module) {
            const AstTypeRef* t = find_alias_target(imp->module, name, depth + 1);
            if (t) return t;
        }
    }
    return NULL;
}

static TypeInfo* sema_resolve_type_internal(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstTypeRef* type_ref) {
    if (!type_ref) return type_get_void(ctx->type_registry);
    if (type_ref->resolved_type) return type_ref->resolved_type;
    TypeInfo* base = NULL;
    if (type_ref->parts) {
        // Type alias (#647): rewrite a bare alias name to its canonical target
        // IN PLACE, before any name-based resolution — so not only sema but also
        // the mangler and C-type emission (which read `parts->text`, not
        // `resolved_type`) see the canonical type. The use's own
        // is_view/is_mod/is_opt flags on this ref are preserved. The loop
        // resolves a short alias-of-alias chain; the counter guards `alias A = A`.
        for (int alias_hops = 0; alias_hops < 16
                 && !type_ref->parts->next && !type_ref->generic_args; alias_hops++) {
            const AstTypeRef* alias_target = find_alias_target(module, type_ref->parts->text, 0);
            if (!alias_target || !alias_target->parts) break;
            type_ref->parts = clone_parts(ctx, alias_target->parts);
            type_ref->generic_args = alias_target->generic_args
                ? ast_clone_type_ref(&(AstCloner){ .ctx = ctx }, alias_target->generic_args) : NULL;
        }
        Str name = type_ref->parts->text;
        // `any` (#772) is the compile-time type wildcard. It is meaningful ONLY
        // as a field-loop binding pattern (`loop let x: mod ComponentTable(any)
        // in fields(world)`), where sema matches it structurally and never
        // resolves it as a type. Reaching real type resolution means it was
        // written somewhere it has no meaning — a parameter type, a field type,
        // a `createList(any)` — so reject it with a pointed message. Note the
        // capital-`Any` runtime box resolves normally just below.
        if (str_eq_cstr(name, "any")) {
            diag_error(sema_diag_file(module), (int)type_ref->line, (int)type_ref->column,
                       "'any' is the compile-time type wildcard; it is only valid as a "
                       "binding pattern inside a fields() loop (did you mean the runtime box 'Any'?)");
            module->had_error = true;
            return type_get_any(ctx->type_registry);
        }
        if (str_eq_cstr(name, "Int")) base = type_get_int(ctx->type_registry);
        else if (str_eq_cstr(name, "Int64")) base = type_get_int_sized(ctx->type_registry, 64, false);
        else if (str_eq_cstr(name, "Int32")) base = type_get_int_sized(ctx->type_registry, 32, false);
        else if (str_eq_cstr(name, "Int16")) base = type_get_int_sized(ctx->type_registry, 16, false);
        else if (str_eq_cstr(name, "Int8")) base = type_get_int_sized(ctx->type_registry, 8, false);
        else if (str_eq_cstr(name, "UInt64")) base = type_get_int_sized(ctx->type_registry, 64, true);
        else if (str_eq_cstr(name, "UInt32")) base = type_get_int_sized(ctx->type_registry, 32, true);
        else if (str_eq_cstr(name, "UInt16")) base = type_get_int_sized(ctx->type_registry, 16, true);
        else if (str_eq_cstr(name, "UInt8")) base = type_get_int_sized(ctx->type_registry, 8, true);
        /* `Float` and `Float32` deliberately resolve to the SAME TypeInfo:
         * Float is an alias of Float32, not a third float type. Float64 is a
         * distinct type. See docs/primitive-types.md. */
        else if (str_eq_cstr(name, "Float") || str_eq_cstr(name, "Float32")) base = type_get_float(ctx->type_registry);
        else if (str_eq_cstr(name, "Float64")) base = type_get_float64(ctx->type_registry);
        else if (str_eq_cstr(name, "Bool")) base = type_get_bool(ctx->type_registry);
        else if (str_eq_cstr(name, "String")) base = type_get_string(ctx->type_registry);
        /* `Char32` is the same type as `Char`, as `Float32` is `Float` */
        else if (str_eq_cstr(name, "Char") || str_eq_cstr(name, "Char32")) base = type_get_char(ctx->type_registry);
        else if (str_eq_cstr(name, "Any")) base = type_get_any(ctx->type_registry);
        else if (str_eq_cstr(name, "Buffer")) {
            TypeInfo* arg = type_get_void(ctx->type_registry);
            if (type_ref->generic_args) arg = sema_resolve_type_internal(ctx, module, symbols, type_ref->generic_args);
            base = type_get_buffer(ctx->type_registry, arg);
        }
        // `Ptr` is the low-level opaque pointer primitive (general FFI, #497):
        // an untyped void*, modeled as Buffer(void) so it reuses the void*
        // lowering (emits `void*`, zero value NULL) rather than resolving to a
        // phantom `rae_Ptr` struct. It's what generated C-ABI bindings use for
        // handles, callbacks and raw data pointers.
        else if (str_eq_cstr(name, "Ptr")) {
            base = type_get_buffer(ctx->type_registry, type_get_void(ctx->type_registry));
        }
        else if (str_eq_cstr(name, "Array")) {
            base = sema_resolve_array_type(ctx, module, symbols, type_ref, sema_resolve_type_internal);
            if (!base) base = type_get_void(ctx->type_registry);
            else sema_register_generic_type(ctx, type_ref);
        }
        else if (str_eq_cstr(name, "Task")) {
            TypeInfo* arg = type_get_void(ctx->type_registry);
            if (type_ref->generic_args) arg = sema_resolve_type_internal(ctx, module, symbols, type_ref->generic_args);
            base = type_get_task(ctx->type_registry, arg);
        } else if (symbols) {
            Symbol* sym = symbol_table_lookup(symbols, name);
            /* #64888955: a type in a package this one does not depend on (the
             * project above a dependency, a sibling it does not declare) */
            if (sym && sym->decl && (sym->decl->kind == AST_DECL_TYPE || sym->decl->kind == AST_DECL_ENUM)
                && !sema_package_reaches(type_ref->resolve_origin ? type_ref->resolve_origin : s_current_decl_origin,
                                         sym->decl)) {
                char why[320];
                sema_package_boundary_words(s_current_decl_origin, sym->decl, why, sizeof why);
                char tbuf[480];
                snprintf(tbuf, sizeof tbuf, "unknown type '%.*s' here: %s", (int)name.len, name.data, why);
                diag_error(sema_diag_file(module), (int)type_ref->line, (int)type_ref->column, tbuf);
                if (module) module->had_error = true;
                sym = NULL;
            } else if (!sym && !(name.len >= 2 && name.data[0] == '_' && name.data[1] == '_')) {
                /* The name matches nothing loaded: no type, enum or other symbol by it. It used to
                 * resolve to void in silence, and the C backend wrote `rae_<name>`, so the only error
                 * was the C compiler's "unknown type name" (#19969270). A stdlib module of the same
                 * name (lib/<Name>.rae or lib/<Name>/) is named as the one to open. */
                sema_report_unknown_type(ctx, module, name, type_ref->line, type_ref->column);
            }
            if (sym && sym->decl && sym->decl->kind == AST_DECL_ENUM) {
                /* Enums are int-backed value types with no payloads. Resolve the
                 * enum name to an Int that keeps the name (type_get_enum) so both cast directions (`intVal as Enum` and
                 * `enumVal as Int`) type-check through the numeric-cast path,
                 * enum-typed values interoperate with Int params/storage, and
                 * arithmetic on ordinals is legal. This does NOT weaken
                 * `match` exhaustiveness: that keys off the case patterns
                 * (`Enum.member`), not the subject's resolved type.
                 * (docs/match-and-sum-types.md) */
                base = type_get_enum(ctx->type_registry, sym->decl, sym->decl->as.enum_decl.name);
            } else if (sym && sym->type) {
                if (type_ref->generic_args && sym->decl && sym->decl->kind == AST_DECL_TYPE) {
                    /* Value generic arguments are a builtin-only capability for
                     * now (Array is the sole consumer). User generics would need
                     * the value substituted into the specialized body, which is
                     * a larger feature with no caller yet — so reject it clearly
                     * rather than resolving the value as if it were a type. */
                    for (AstTypeRef* a = type_ref->generic_args; a; a = a->next) {
                        if (a->is_value_arg) {
                            char vbuf[256];
                            snprintf(vbuf, sizeof vbuf,
                                     "'%.*s' does not take value generic arguments; only built-in types do",
                                     (int)name.len, name.data);
                            diag_error(module ? module->file_path : NULL, (int)a->line, (int)a->column, vbuf);
                            if (module) module->had_error = true;
                            break;
                        }
                    }
                    TypeInfo* args[16]; size_t ac = 0; AstTypeRef* curr = type_ref->generic_args;
                    while (curr && ac < 16) {
                        if (curr->is_value_arg) { curr = curr->next; continue; }
                        args[ac++] = sema_resolve_type_internal(ctx, module, symbols, curr); curr = curr->next;
                    }
                    base = type_get_struct(ctx->type_registry, sym->decl, args, ac);
                    sema_register_generic_type(ctx, type_ref);
                    if (!type_registry_find_specialization(ctx->type_registry, sym->decl, args, ac)) specialize_decl(ctx, module, symbols, sym->decl, args, ac, type_ref->line, type_ref->column);
                } else base = sym->type;
            }
        }
    }
    if (!base) base = type_get_void(ctx->type_registry);
    /* an optional reference (`opt view T`, a pointer that may be null) is an optional of a
     * reference; a reference to an optional (`view T` with T an `opt Int`, is_optional_box) is the
     * other way round */
    if (type_ref->is_opt && (type_ref->is_view || type_ref->is_mod) && !type_ref->is_optional_box) {
        base = type_get_ref(ctx->type_registry, base, type_ref->is_mod);
        base = type_get_opt(ctx->type_registry, base);
        sema_register_generic_type(ctx, type_ref);
        type_ref->resolved_type = base; return base;
    }
    if (type_ref->is_opt) {
        base = type_get_opt(ctx->type_registry, base);
        /* A struct-rep `opt T` (`let maybe: opt Int = 5`, a List(opt Int)
         * element, ...) must have its `rae_opt_<T>` typedef emitted; the
         * backend collects those from the registered generic types, so a
         * plain local's type ref must register too (it used to be collected
         * only from struct fields, params and returns). */
        sema_register_generic_type(ctx, type_ref);
    }
    if (type_ref->is_view) base = type_get_ref(ctx->type_registry, base, false);
    else if (type_ref->is_mod) base = type_get_ref(ctx->type_registry, base, true);
    type_ref->resolved_type = base; return base;
}

// Does module_name `mn` live under a FOLDER named `folder`? A folder import is
// any '/'-separated component of the path EXCEPT the last (which is the module
// file). `a/b/Color/Green` -> folders {a, b, Color}; `Green` (flat) -> none.
static bool module_name_has_folder(const char* mn, Str folder) {
    if (!mn) return false;
    const char* last = strrchr(mn, '/');
    if (!last) return false;                 // no folder component, just a file
    const char* seg = mn;
    for (const char* c = mn; c <= last; c++) {
        if (*c == '/') {
            size_t len = (size_t)(c - seg);
            if (len == folder.len && folder.len && memcmp(seg, folder.data, len) == 0) return true;
            seg = c + 1;
        }
    }
    return false;
}

// #788 (c2) definition-site enum-case / package-symbol clash. When an `enum
// Color` and a folder `Color/` (holding modules) both exist, `Color.x`
// is ambiguous — enum case `x` vs module/symbol `x` in package `Color`. Per the
// #779 spec this is caught at the DEFINITION site (once, at the enum), not
// deferred to every `Color.x` use. Enum names are PascalCase, so this only bites
// a PascalCase type-grouping folder that collides with an enum type name.
static void sema_check_enum_package_clash(AstModule* module) {
    for (AstDecl* e = module->decls; e; e = e->next) {
        if (e->kind != AST_DECL_ENUM) continue;
        Str ename = e->as.enum_decl.name;
        for (AstDecl* d = module->decls; d; d = d->next) {
            if (!module_name_has_folder(d->module_name, ename)) continue;
            char buf[320];
            snprintf(buf, sizeof buf,
                "'%.*s' names both an enum and a folder of modules — `%.*s.member` would be ambiguous (an enum case vs a module in folder '%.*s'). Rename the enum or the folder so a qualifier resolves to one thing.",
                (int)ename.len, ename.data, (int)ename.len, ename.data, (int)ename.len, ename.data);
            diag_error(e->origin_file ? e->origin_file : module->file_path,
                       (int)e->line, (int)e->column, buf);
            module->had_error = true;
            break;  // one diagnostic per colliding enum
        }
    }
}


// #890: desugar the typed-constructor surface syntax `List.create(EntityId,
// cap: N)` (a generic-collection qualifier + the element/value type as the
// first positional argument) to the internal per-type constructor call
// `createList(EntityId, cap: N)`. Purely syntactic, run over EVERY function
// body BEFORE analysis — templates included, since generic templates are not
// sema-analyzed and are cloned verbatim for each specialization. Routing
// through the proven `createList`/`createStringMap`/`createIntMap`/
// `createComponentTable` machinery keeps the backend's positional-type-arg
// specialization (which works inside generic functions, #889-proof).
static void desugar_typed_create_expr(CompilerContext* ctx, AstExpr* e);
static void desugar_typed_create_block(CompilerContext* ctx, AstBlock* b);
static void desugar_typed_create_stmt(CompilerContext* ctx, AstStmt* s) {
    if (!s) return;
    switch (s->kind) {
        case AST_STMT_LET: desugar_typed_create_expr(ctx, s->as.let_stmt.value); break;
        case AST_STMT_DESTRUCT: desugar_typed_create_expr(ctx, s->as.destruct_stmt.call); break;
        case AST_STMT_EXPR: desugar_typed_create_expr(ctx, s->as.expr_stmt); break;
        case AST_STMT_RET:
            for (AstReturnArg* r = s->as.ret_stmt.values; r; r = r->next) desugar_typed_create_expr(ctx, r->value);
            break;
        case AST_STMT_IF:
            desugar_typed_create_stmt(ctx, s->as.if_stmt.binding);
            desugar_typed_create_expr(ctx, s->as.if_stmt.condition);
            desugar_typed_create_block(ctx, s->as.if_stmt.then_block);
            desugar_typed_create_block(ctx, s->as.if_stmt.else_block);
            break;
        case AST_STMT_LOOP:
            desugar_typed_create_stmt(ctx, s->as.loop_stmt.init);
            desugar_typed_create_expr(ctx, s->as.loop_stmt.condition);
            desugar_typed_create_expr(ctx, s->as.loop_stmt.increment);
            desugar_typed_create_block(ctx, s->as.loop_stmt.body);
            break;
        case AST_STMT_MATCH:
            desugar_typed_create_expr(ctx, s->as.match_stmt.subject);
            for (AstMatchCase* c = s->as.match_stmt.cases; c; c = c->next) desugar_typed_create_block(ctx, c->block);
            break;
        case AST_STMT_ASSIGN:
            desugar_typed_create_expr(ctx, s->as.assign_stmt.target);
            desugar_typed_create_expr(ctx, s->as.assign_stmt.value);
            break;
        case AST_STMT_DEFER: desugar_typed_create_block(ctx, s->as.defer_stmt.block); break;
        case AST_STMT_UNSAFE: desugar_typed_create_block(ctx, s->as.unsafe_stmt.block); break;
        default: break;
    }
}
static void desugar_typed_create_block(CompilerContext* ctx, AstBlock* b) {
    for (AstStmt* s = b ? b->first : NULL; s; s = s->next) desugar_typed_create_stmt(ctx, s);
}
static void desugar_typed_create_expr(CompilerContext* ctx, AstExpr* e) {
    if (!e) return;
    switch (e->kind) {
        case AST_EXPR_CALL:
            desugar_typed_create_expr(ctx, e->as.call.callee);
            for (AstCallArg* a = e->as.call.args; a; a = a->next) desugar_typed_create_expr(ctx, a->value);
            break;
        case AST_EXPR_METHOD_CALL: {
            desugar_typed_create_expr(ctx, e->as.method_call.object);
            for (AstCallArg* a = e->as.method_call.args; a; a = a->next) desugar_typed_create_expr(ctx, a->value);
            if (str_eq_cstr(e->as.method_call.method_name, "create")
                && e->as.method_call.object && e->as.method_call.object->kind == AST_EXPR_IDENT
                && e->as.method_call.args
                && e->as.method_call.args->value
                && e->as.method_call.args->value->kind == AST_EXPR_IDENT) {
                Str q = e->as.method_call.object->as.ident;
                const char* internal = NULL;
                if (str_eq_cstr(q, "List")) internal = "createList";
                else if (str_eq_cstr(q, "StringMap")) internal = "createStringMap";
                else if (str_eq_cstr(q, "IntMap")) internal = "createIntMap";
                else if (str_eq_cstr(q, "ComponentTable")) internal = "createComponentTable";
                if (internal) {
                    AstCallArg* saved_args = e->as.method_call.args;
                    size_t ln = e->line, col = e->column;
                    AstExpr* callee = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
                    memset(callee, 0, sizeof(*callee));
                    callee->kind = AST_EXPR_IDENT; callee->as.ident = str_from_cstr(internal);
                    callee->line = ln; callee->column = col;
                    e->kind = AST_EXPR_CALL;
                    e->as.call.callee = callee;
                    e->as.call.args = saved_args;
                    e->as.call.generic_args = NULL;
                }
            }
            break;
        }
        case AST_EXPR_MEMBER: desugar_typed_create_expr(ctx, e->as.member.object); break;
        case AST_EXPR_INDEX: desugar_typed_create_expr(ctx, e->as.index.target); desugar_typed_create_expr(ctx, e->as.index.index); break;
        case AST_EXPR_UNARY: case AST_EXPR_OWN: case AST_EXPR_BOX: case AST_EXPR_UNBOX:
            desugar_typed_create_expr(ctx, e->as.unary.operand); break;
        case AST_EXPR_CAST: desugar_typed_create_expr(ctx, e->as.cast.operand); break;
        case AST_EXPR_BINARY: desugar_typed_create_expr(ctx, e->as.binary.lhs); desugar_typed_create_expr(ctx, e->as.binary.rhs); break;
        case AST_EXPR_OBJECT:
            for (AstObjectField* f = e->as.object_literal.fields; f; f = f->next) desugar_typed_create_expr(ctx, f->value);
            break;
        case AST_EXPR_COLLECTION_LITERAL:
            for (AstCollectionElement* c = e->as.collection.elements; c; c = c->next) desugar_typed_create_expr(ctx, c->value);
            break;
        case AST_EXPR_LIST:
            for (AstExprList* l = e->as.list; l; l = l->next) desugar_typed_create_expr(ctx, l->value);
            break;
        case AST_EXPR_INTERP:
            for (AstInterpPart* pt = e->as.interp.parts; pt; pt = pt->next) desugar_typed_create_expr(ctx, pt->value);
            break;
        case AST_EXPR_MATCH:
            desugar_typed_create_expr(ctx, e->as.match_expr.subject);
            for (AstMatchArm* arm = e->as.match_expr.arms; arm; arm = arm->next) { desugar_typed_create_expr(ctx, arm->pattern); desugar_typed_create_expr(ctx, arm->value); }
            break;
        default: break;
    }
}
static void desugar_typed_create_module(CompilerContext* ctx, AstModule* module) {
    for (AstDecl* d = module ? module->decls : NULL; d; d = d->next)
        if (d->kind == AST_DECL_FUNC && d->as.func_decl.body)
            desugar_typed_create_block(ctx, d->as.func_decl.body);
}


// #866: a struct field may not STORE a borrow. `view`/`mod` are parameter and
// local binding modes only; a `field: view T` / `field: mod T` reaches invalid
// generated C in the maintained Compiled backend (the field lowers to a
// `rae_View_T*` that ordinary field code then assigns a value to and hands to
// string conversion). Reject it in the shared front end, at every type decl
// including generic templates (which sema does not otherwise analyze). The
// generic-argument escape `field: List(view T)` is already rejected by the
// parser ("references (view/mod) cannot be used as generic type arguments"),
// and a nested escape fails at the INNER type's own declaration, so this direct
// check closes the remaining hole. No new reference semantics; enforcement only.
static void sema_check_struct_field_borrows(CompilerContext* ctx, AstModule* module) {
    (void)ctx;
    for (AstDecl* d = module ? module->decls : NULL; d; d = d->next) {
        if (d->kind != AST_DECL_TYPE) continue;
        for (const AstTypeField* f = d->as.type_decl.fields; f; f = f->next) {
            if (f->type && (f->type->is_view || f->type->is_mod)) {
                const char* file = d->origin_file ? d->origin_file
                    : (module && module->file_path ? module->file_path : NULL);
                diag_error(file, (int)f->type->line, (int)f->type->column,
                    "view/mod not allowed in struct fields: a struct cannot store a borrow; "
                    "make the field own its value, or take the borrow as a parameter instead");
                module->had_error = true;
            }
        }
    }
}

/* A non-generic struct or enum declaration (a generic template or one of
 * its specializations shares the template's name by design). */
static bool sema_is_named_type_decl(const AstDecl* d) {
    if (d->kind == AST_DECL_ENUM) return true;
    if (d->kind != AST_DECL_TYPE) return false;
    return !d->as.type_decl.specialization_args && !d->as.type_decl.generic_template;
}

/* Whether lib/Target's `os` (written per build, main.c apply_build_target)
 * names `os` */
static bool sema_build_target_os_is(const AstModule* module, const char* os) {
    if (!module) return false;
    for (const AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_GLOBAL_LET || !d->module_name || strcmp(d->module_name, "Target") != 0) continue;
        if (!str_eq_cstr(d->as.let_decl.name, "os")) continue;
        const AstExpr* value = d->as.let_decl.value;
        return value && value->kind == AST_EXPR_MEMBER && str_eq_cstr(value->as.member.member, os);
    }
    return false;
}

static void sema_report_duplicate_type(AstModule* module, const AstDecl* first, const AstDecl* second, Str name) {
    const char* firstFile = first->origin_file ? first->origin_file
        : (module && module->file_path ? module->file_path : "<input>");
    const char* secondFile = second->origin_file ? second->origin_file
        : (module && module->file_path ? module->file_path : "<input>");
    char message[1024];
    snprintf(message, sizeof(message),
        "type '%.*s' is declared twice in one module: here and at %s:%zu:%zu; rename one of them",
        (int)name.len, name.data, diag_simplify_path(firstFile), first->line, first->column);
    diag_error(secondFile, (int)second->line, (int)second->column, message);
    module->had_error = true;
}

/* Two functions of one file, or of two files of one module folder, with the same name,
 * parameter labels, modes and types: every call would mean either, and the C backend emits
 * both under one name, so clang failed far from the cause ("redefinition of
 * 'rae_Float8_powerOfTwo_rae_Float8_'"). Reported at the later one, naming
 * the earlier one's line. Functions of different files may share a
 * signature (a project's override of a lib function, two packages); a
 * `when` branch that is not selected is gone before sema. */
static void sema_report_duplicate_functions(CompilerContext* ctx, AstModule* module, SymbolTable* symbols) {
    const char* fallback = module && module->file_path ? module->file_path : "<input>";
    for (const AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
        const char* file = d->origin_file ? d->origin_file : fallback;
        Str name = d->as.func_decl.name;
        for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
            const AstDecl* earlier = curr->decl;
            if (!earlier || earlier == d || earlier->kind != AST_DECL_FUNC) continue;
            if (earlier->as.func_decl.specialization_args) continue;
            const char* earlier_file = earlier->origin_file ? earlier->origin_file : fallback;
            /* one file, or two files of one module folder: they share the module name, which
             * no two other files do (docs/module-model-options.md rule 2) */
            int file_order = strcmp(file, earlier_file);
            bool one_module = file_order == 0
                || (d->module_name && earlier->module_name && strcmp(d->module_name, earlier->module_name) == 0
                    && !d->as.func_decl.is_extern && !earlier->as.func_decl.is_extern);
            if (!one_module) continue;
            /* reported once, at the later one: by file, then by line */
            if (file_order < 0) continue;
            if (file_order == 0
                && (earlier->line > d->line || (earlier->line == d->line && earlier->column >= d->column))) continue;
            const AstParam* a = d->as.func_decl.params;
            const AstParam* b = earlier->as.func_decl.params;
            /* the same labels and the same modes: `view` and `mod` of one
             * type are two overloads (the C names differ) */
            bool same_labels = true;
            bool labels_differ = false;
            for (; a && b; a = a->next, b = b->next) {
                if (!str_eq(a->name, b->name)) labels_differ = true;
                const AstTypeRef* ta = a->type; const AstTypeRef* tb = b->type;
                if (!ta || !tb) { if (ta != tb) same_labels = false; continue; }
                if (ta->is_view != tb->is_view || ta->is_mod != tb->is_mod || ta->is_own != tb->is_own
                    || ta->is_copy != tb->is_copy) same_labels = false;
            }
            if (!same_labels || a || b) continue;
            if (!sema_same_param_types(ctx, module, symbols, d, earlier)) continue;
            if (labels_differ) {
                /* two overloads, told apart by their argument names: in C by them too */
                ((AstDecl*)d)->as.func_decl.labels_in_c_name = true;
                ((AstDecl*)earlier)->as.func_decl.labels_in_c_name = true;
                continue;
            }
            char message[1024];
            snprintf(message, sizeof(message),
                "function '%.*s' is declared twice with the same parameters: here and at %s:%zu:%zu; "
                "rename one of them or delete one",
                (int)name.len, name.data, diag_simplify_path(earlier_file), earlier->line, earlier->column);
            diag_error(file, (int)d->line, (int)d->column, message);
            module->had_error = true;
            break;
        }
    }
}

/* A project function or const with the same name and parameters as one in a
 * lib module the program loads. It is legal (a bare name in a file that
 * only imports the module is the project's, `Module.name` the lib's), but in
 * practice it is usually an old copy of the lib's code that no longer gets
 * the lib's fixes. One warning per project declaration, at its definition,
 * unless the declaring file opens that module (an override in plain view)
 * or no file of its package imports it (loaded for another package's sake),
 * naming the lib module and the qualified spelling of the lib's. A warning
 * only: there is no way to mark a copy as deliberate, and no new syntax. */
/* Does a file of the package that declares `d` (the project, or the one dependency `d` is in)
 * import or open the module of `lib`? Only such a package can call the lib's version instead
 * (`Module.name(...)`); a lib module loaded for another package's sake is not one it copies. */
static bool sema_declaring_package_imports(const AstDecl* d, const AstDecl* lib) {
    int owner = rae_deps_owner_of(d->origin_file);
    for (SemaFileScope* scope = s_file_scopes; scope; scope = scope->next) {
        if (!scope->file) continue;
        char pkg[256]; sema_package_token(scope->file, pkg, sizeof pkg);
        if (pkg[0] != '\0' || rae_deps_owner_of(scope->file) != owner) continue;
        if (sema_file_declares_package(scope->file, lib, /*require_open=*/false)) return true;
    }
    return false;
}

static void sema_warn_project_copies(CompilerContext* ctx, AstModule* module, SymbolTable* symbols) {
    for (const AstDecl* d = module->decls; d; d = d->next) {
        bool is_func = d->kind == AST_DECL_FUNC;
        bool is_const = d->kind == AST_DECL_GLOBAL_LET && d->as.let_decl.is_const;
        if ((!is_func && !is_const) || !d->origin_file) continue;
        if (is_func && (d->as.func_decl.specialization_args || d->as.func_decl.is_extern)) continue;
        char pkg[256]; sema_package_token(d->origin_file, pkg, sizeof pkg);
        if (pkg[0] != '\0') continue;  /* a lib declaration */
        Str name = is_func ? d->as.func_decl.name : d->as.let_decl.name;
        if (is_func && str_eq_cstr(name, "main")) continue;
        for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
            const AstDecl* lib = curr->decl;
            if (!lib || lib == d || lib->kind != d->kind || !lib->origin_file) continue;
            char lib_pkg[256]; sema_package_token(lib->origin_file, lib_pkg, sizeof lib_pkg);
            if (lib_pkg[0] == '\0') continue;  /* another project declaration */
            /* A file that OPENS the module and declares the name again
             * overrides it in plain view (its own name wins there) */
            if (sema_file_declares_package(d->origin_file, lib, /*require_open=*/true)) continue;
            /* a package that never imports the lib module cannot be copying it for a call */
            if (!sema_declaring_package_imports(d, lib)) continue;
            if (is_func) {
                if (lib->as.func_decl.specialization_args || lib->as.func_decl.is_extern) continue;
                const AstParam* a = d->as.func_decl.params;
                const AstParam* b = lib->as.func_decl.params;
                bool same_labels = true;
                for (; a && b; a = a->next, b = b->next) if (!str_eq(a->name, b->name)) same_labels = false;
                if (!same_labels || a || b) continue;
                if (!sema_same_param_types(ctx, module, symbols, d, lib)) continue;
            } else if (!lib->as.let_decl.is_const) {
                continue;
            }
            const char* lib_module = lib->module_name ? lib->module_name : lib->origin_file;
            const char* slash = strrchr(lib_module, '/');
            const char* qualifier = slash ? slash + 1 : lib_module;
            char buf[600];
            if (is_func)
                snprintf(buf, sizeof buf,
                         "'%.*s' has the same name and parameters as a function in lib module '%s', which "
                         "this program loads; if it is an old copy of the lib's, call the lib's "
                         "(`%s.%.*s(...)`) and delete this one",
                         (int)name.len, name.data, lib_module, qualifier, (int)name.len, name.data);
            else if (!slash)
                snprintf(buf, sizeof buf,
                         "'%.*s' has the same name as a const in lib module '%s', which this program loads; "
                         "if it is an old copy of the lib's, read the lib's (`%s.%.*s`) and delete this one",
                         (int)name.len, name.data, lib_module, qualifier, (int)name.len, name.data);
            else
                /* a const of a module inside a package has no qualified
                 * spelling (sema_resolve_bare_global) */
                snprintf(buf, sizeof buf,
                         "'%.*s' has the same name as a const in lib module '%s', which this program loads; "
                         "if it is an old copy of the lib's, open '%s' and delete this one",
                         (int)name.len, name.data, lib_module, lib_module);
            diag_warn(d->origin_file, (int)d->line, (int)d->column, buf);
            break;
        }
    }
}

bool sema_analyze_module(CompilerContext* ctx, AstModule* module) {
    sema_separate_clashing_type_names(ctx, module);
    sema_check_struct_field_borrows(ctx, module);
    desugar_typed_create_module(ctx, module);
    s_current_module = module;
    s_lifecycle_ctx = ctx;
    /* #881: the destructor/copy lookups (ownership.c) read ctx->all_decls, which
     * the C backend fills later; register the merged module's declarations now
     * (register_decl dedupes by pointer, so the backend's pass is unaffected). */
    for (const AstDecl* d = module->decls; d; d = d->next) register_decl(ctx, d);
    for (AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_TYPE || !d->origin_file) continue;
        for (AstTypeField* f = d->as.type_decl.fields; f; f = f->next) reflect_mark_origin(f->type, d->origin_file);
    }
    sema_check_enum_package_clash(module);  // #788 (c2)
    if (!ctx->type_registry) {
        ctx->type_registry = arena_alloc(ctx->ast_arena, sizeof(TypeRegistry));
        type_registry_init(ctx->type_registry, ctx->ast_arena);
    }
    if (!ctx->instantiation_stack) {
        ctx->instantiation_stack = arena_alloc(ctx->ast_arena, sizeof(InstantiationStack));
        ctx->instantiation_stack->head = NULL;
    }
    /* static: the C backend has the instances it found analyzed afterwards
     * (sema_check_backend_instance), with the module's symbols */
    static SymbolTable symbols;
    symbols = (SymbolTable){0};
    s_lifecycle_symbols = &symbols;
 size_t processed_count = 0; PointerSet* processed = pointer_set_create();  /* grows: no cap (one of 8192, left from the array it replaced, made a program past 8192 declarations re-check the rest forever) */
    AstDecl* d = module->decls;
    while (d) {
        Str name = {0}; TypeInfo* t = NULL;
        switch (d->kind) {
            case AST_DECL_TYPE: 
                name = d->as.type_decl.name; 
                if (!d->resolved_type) d->resolved_type = type_get_struct(ctx->type_registry, d, NULL, 0); 
                t = d->resolved_type; break;
            case AST_DECL_FUNC: name = d->as.func_decl.name; break;
            case AST_DECL_ENUM: name = d->as.enum_decl.name; break;
            case AST_DECL_GLOBAL_LET: {
                name = d->as.let_decl.name;
                /* A float constant's type is known here without any other
                 * declaration, and it decides whether a literal beside it is
                 * f32 arithmetic (`2.0 * pi`, sema_mark_f32_literal). Other
                 * globals keep resolving where they did. */
                const AstTypeRef* declared = d->as.let_decl.type;
                Str base = declared ? get_base_type_name(declared) : (Str){0};
                if (declared && !declared->is_opt && !declared->generic_args
                    && (str_eq_cstr(base, "Float") || str_eq_cstr(base, "Float32") || str_eq_cstr(base, "Float64")))
                    t = str_eq_cstr(base, "Float64") ? type_get_float64(ctx->type_registry)
                                                     : type_get_float(ctx->type_registry);
                break;
            }
            default: break;
        }
        if (name.len > 0) {
            Symbol* existing = symbol_table_lookup(&symbols, name);
            if (!existing || (existing->decl && existing->decl->kind == AST_DECL_FUNC && d->kind == AST_DECL_FUNC)) {
                symbol_table_define(&symbols, ctx->ast_arena, name, d, t, false);
            } else if (existing->decl && existing->decl != d
                       && ((existing->decl->kind == AST_DECL_GLOBAL_LET && d->kind == AST_DECL_GLOBAL_LET)
                           || (existing->decl->kind == AST_DECL_FUNC && d->kind == AST_DECL_GLOBAL_LET))) {
                // A second module's global of the same name gets its own
                // symbol, placed after the first so a plain lookup still finds
                // the first; a bare read picks between them by visibility
                // (sema_resolve_bare_global). So does a global named like
                // another module's function (lib/ui/fileBrowser's `peekBytes`
                // const in a program with `func peekBytes`): it was dropped,
                // and its own module's reads found the function.
                Symbol* second = symbol_table_define(&symbols, ctx->ast_arena, name, d, t, false);
                symbols.head = second->next;
                second->next = existing->next;
                existing->next = second;
                name_map_set(symbols.byName, name, existing);
                second->sameNext = existing->sameNext;
                existing->sameNext = second;
            } else if (existing->decl && existing->decl != d && sema_is_named_type_decl(existing->decl)
                       && sema_is_named_type_decl(d)) {
                // #36872332: type names are program-wide, so two modules that
                // both declare `type X` (or `enum X`) cannot be loaded into one
                // program — every `X` would silently mean the first one and
                // the second module's own code would fail far away ("unknown
                // field ... in literal of type 'X'"). Name both definitions.
                sema_report_duplicate_type(module, existing->decl, d, name);
            } else {
                // Already defined and not a function overload
            }
        }
        d = d->next;
    }
    sema_report_duplicate_functions(ctx, module, &symbols);
    sema_check_param_defaults(ctx, module, &symbols);
    /* Check each original generic body once, including bodies reached only
     * through ComponentTable(any) field bindings. Stop before specialization
     * so the same lexical error is not repeated for every concrete type. */
    for (AstDecl* template = module->decls; template; template = template->next) {
        if (template->kind != AST_DECL_FUNC || !template->as.func_decl.generic_params
            || template->as.func_decl.specialization_args) continue;
        const char* saved_origin = s_current_decl_origin;
        if (template->origin_file) s_current_decl_origin = template->origin_file;
        sema_check_template_loop_context(module, template->as.func_decl.body, 0);
        sema_rewrite_template_match_lets(ctx, module, template->as.func_decl.body);
        s_current_decl_origin = saved_origin;
    }
    if (module->had_error) { pointer_set_free(processed); return false; }
    /* Build progress (progress.h): the sema phase is one declaration at a
     * time, so the bar counts them. */
    size_t decl_total = 0;
    for (const AstDecl* c = module->decls; c; c = c->next) decl_total++;
    bool found_new = true;
    while (found_new) {
        found_new = false; d = module->decls;
        while (d) {
            bool already = pointer_set_contains(processed, d);
            if (already) { d = d->next; continue; }
            
            bool is_template = (d->kind == AST_DECL_FUNC && d->as.func_decl.generic_params && !d->as.func_decl.specialization_args) || 
                               (d->kind == AST_DECL_TYPE && d->as.type_decl.generic_params && !d->as.type_decl.specialization_args);
            
            if (!is_template) {
                pointer_set_add(processed, d); processed_count++;
                /* (an instance analyzed where it was made) */
                if (d->kind == AST_DECL_FUNC && d->as.func_decl.is_analyzed_instance) { d = d->next; continue; }
                found_new = true;
                progress_work(0.0, 1.0, processed_count, decl_total);
                
                // If it's a specialization, we might need to define it in symbol table if it's not there
                if (d->kind == AST_DECL_TYPE && d->as.type_decl.specialization_args && !d->resolved_type) {
                    TypeInfo* args[16]; size_t ac = 0;
                    for (AstTypeRef* tr = d->as.type_decl.specialization_args; tr && ac < 16; tr = tr->next) args[ac++] = sema_resolve_type_internal(ctx, module, &symbols, tr);
                    d->resolved_type = type_get_struct(ctx->type_registry, d->as.type_decl.generic_template, args, ac);
                }

                sema_analyze_decl(ctx, module, &symbols, d);
            } else {
                // Templates are marked as processed but not analyzed — except for
                // the #877 by-name unsafe-obligation scan of their bodies.
                sema_scan_unsafe_template(module, d);
                int errors_before = diag_error_count();
                sema_check_template_names(module, &symbols, d);
                if (diag_error_count() != errors_before) sema_note_rejected_template(d);
                pointer_set_add(processed, d); processed_count++;
            }
            d = d->next;
        }
    }
    pointer_set_free(processed);
    sema_drain_instances(ctx, module, &symbols);
    sema_warn_project_copies(ctx, module, &symbols);
    return !module->had_error;
}

/* Whether a borrowed parameter of type `p` is a value at the C level (a
 * scalar or an enum): a spawn copies those whatever their mode */
static bool sema_param_is_value(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstParam* p) {
    TypeInfo* bt = sema_resolve_type_internal(ctx, module, symbols, p->type);
    if (bt && bt->kind == TYPE_REF) bt = bt->as.ref.base;
    if (bt && (bt->kind == TYPE_INT || bt->kind == TYPE_FLOAT || bt->kind == TYPE_BOOL || bt->kind == TYPE_CHAR)) return true;
    if (p->type->parts && p->type->parts->text.len > 0) {
        Symbol* tsym = symbol_table_lookup(symbols, p->type->parts->text);
        if (tsym && tsym->decl && tsym->decl->kind == AST_DECL_ENUM) return true;
    }
    return false;
}

/* A spawn written as a statement: nobody keeps its task, so the taskScope it
 * is in does (docs/concurrency-model.md §3). Without one, its end would be
 * waited for nowhere: an error. */
static void sema_statement_spawn(AstModule* module, AstExpr* spawn) {
    if (spawn->kind != AST_EXPR_UNARY || spawn->as.unary.op != AST_UNARY_SPAWN) return;
    if (s_task_scope_count > s_task_scope_base) {
        spawn->as.unary.spawn_kept = true;
        s_task_scopes[s_task_scope_count - 1].stmt->as.if_stmt.keeps_tasks = true;
        return;
    }
    diag_error(sema_diag_file(module), (int)spawn->line, (int)spawn->column,
               "nobody keeps the task of this spawn; write it inside a taskScope, which waits for it, or bind it "
               "(`let task: Task(T) = spawn ...`)");
    if (module) module->had_error = true;
}

/* A spawn inside a taskScope may LEND a `view` of non-scalar data to its task
 * (docs/lightweight-spawn-design.md §14.2) when every such argument is a path
 * into a local declared before the scope, or a parameter: those outlive it.
 * The scope waits for the task before it ends (the backend's task group),
 * and the lent places are frozen until then: no write, mutating call, `mod`
 * argument or move (expr_roots_in_let). A `mod` of non-scalar data is never
 * lent: two tasks writing one place would race. */
static bool sema_spawn_lends(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstExpr* spawn, AstExpr* call) {
    if (s_task_scope_count <= s_task_scope_base) return false;
    if (!call->decl_link || call->decl_link->kind != AST_DECL_FUNC) return false;
    AstFuncDecl* func = &call->decl_link->as.func_decl;
    if (func->generic_params || func->is_extern) return false;
    SemaTaskScope* scope = &s_task_scopes[s_task_scope_count - 1];
    Symbol* roots[32];
    int root_count = 0;
    int lent_count = 0;
    /* Arguments are written in the parameters' order */
    const AstCallArg* arg = call->as.call.args;
    for (AstParam* p = func->params; p; p = p->next, arg = arg ? arg->next : NULL) {
        if (!p->type || !(p->type->is_view || p->type->is_mod)) continue;
        if (sema_param_is_value(ctx, module, symbols, p)) continue;
        if (p->type->is_mod || !arg || root_count >= 32) return false;
        lent_count++;
        const AstExpr* place = arg->value;
        /* A string literal is static: it outlives every task */
        if (place && place->kind == AST_EXPR_STRING) continue;
        while (place && (place->kind == AST_EXPR_MEMBER || place->kind == AST_EXPR_INDEX)) {
            place = place->kind == AST_EXPR_MEMBER ? place->as.member.object : place->as.index.target;
        }
        if (!place || place->kind != AST_EXPR_IDENT) return false;
        Symbol* sym = symbol_table_lookup(symbols, place->as.ident);
        if (!sym || sym->scope_depth <= 0 || sym->scope_depth > scope->outer_depth) return false;
        roots[root_count++] = sym;
    }
    if (lent_count == 0) return false;
    for (int i = 0; i < root_count; i++) {
        if (roots[i]->lent_line > 0) continue;   /* frozen already, by this scope or an outer one */
        if (scope->lent_count >= 64) return false;
        roots[i]->lent_line = (int)spawn->line;
        scope->lent[scope->lent_count++] = roots[i];
    }
    spawn->as.unary.spawn_lends = true;
    scope->stmt->as.if_stmt.lends_views = true;
    return true;
}


/* The types were resolved in the file of the spawn: names that file could name */
static void sema_ref_resolve_from(AstTypeRef* type, const char* origin) {
    for (; type; type = type->next) {
        if (!type->resolve_origin) type->resolve_origin = origin;
        sema_ref_resolve_from(type->generic_args, origin);
    }
}

/* The generic function that `call` names, NULL when it is not one (or several
 * are open here that take this many values). */
static AstDecl* sema_spawned_generic(SymbolTable* symbols, AstExpr* call, AstTypeRef** bound) {
    AstDecl* decl = call->decl_link;
    if (decl && decl->kind == AST_DECL_FUNC) {
        if (decl->as.func_decl.specialization_args && decl->as.func_decl.generic_template) {
            *bound = decl->as.func_decl.specialization_args;
            return decl->as.func_decl.generic_template;
        }
        return decl->as.func_decl.generic_params ? decl : NULL;
    }
    if (decl || !call->as.call.callee || call->as.call.callee->kind != AST_EXPR_IDENT) return NULL;
    size_t values = 0;
    for (AstCallArg* a = call->as.call.args; a; a = a->next)
        if (a->name.len > 0 || !sema_arg_is_type_name(symbols, a->value)) values++;
    for (Symbol* curr = symbol_table_first(symbols, call->as.call.callee->as.ident); curr; curr = curr->sameNext) {
        AstDecl* d = curr->decl;
        if (!d || d->kind != AST_DECL_FUNC || !d->as.func_decl.generic_params || d->as.func_decl.specialization_args) continue;
        if (!sema_decl_opened(s_current_decl_origin, d)) continue;
        size_t params = 0;
        for (AstParam* p = d->as.func_decl.params; p; p = p->next) params++;
        if (params != values) continue;
        if (decl) return NULL;
        decl = d;
    }
    return decl;
}

/* `spawn pair.work(size: 3)` is `spawn work(pair, size: 3)`: the receiver is an
 * argument as the others are, copied for the task. A method of the language
 * itself (`toString`) is no function that could be spawned. */
static void sema_spawn_method_call(AstModule* module, SymbolTable* symbols, AstExpr* call) {
    if (!call || call->kind != AST_EXPR_METHOD_CALL) return;
    Str name = call->as.method_call.method_name;
    AstExpr* object = call->as.method_call.object;
    AstDecl* decl = call->decl_link;
    if (!decl || decl->kind != AST_DECL_FUNC) {
        decl = NULL;
        TypeInfo* receiver = object ? object->resolved_type : NULL;
        while (receiver && receiver->kind == TYPE_REF) receiver = receiver->as.ref.base;
        Str base = receiver ? sema_struct_template_name(receiver) : (Str){0};
        size_t values = 1;
        for (AstCallArg* a = call->as.method_call.args; a; a = a->next) values++;
        for (Symbol* curr = symbol_table_first(symbols, name); base.len > 0 && curr && !decl; curr = curr->sameNext) {
            AstDecl* d = curr->decl;
            if (!d || d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args || !d->as.func_decl.params) continue;
            if (!sema_decl_visible(s_current_decl_origin, d)) continue;
            size_t params = 0;
            for (AstParam* p = d->as.func_decl.params; p; p = p->next) params++;
            if (params == values && str_eq(get_base_type_name(d->as.func_decl.params->type), base)) decl = d;
        }
    }
    if (!decl) {
        char message[300];
        snprintf(message, sizeof message,
                 "cannot spawn '%.*s': it is not a function of the program or of lib; spawn a function that calls it",
                 (int)name.len, name.data);
        diag_error(s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module),
                   (int)call->line, (int)call->column, message);
        if (module) module->had_error = true;
        return;
    }
    AstCallArg* receiver_arg = arena_alloc(s_lifecycle_ctx->ast_arena, sizeof(AstCallArg));
    *receiver_arg = (AstCallArg){ .value = object, .next = call->as.method_call.args };
    AstTypeRef* generic_args = call->as.method_call.generic_args;
    AstExpr* callee = arena_alloc(s_lifecycle_ctx->ast_arena, sizeof(AstExpr));
    *callee = (AstExpr){ .kind = AST_EXPR_IDENT, .line = call->line, .column = call->column };
    callee->as.ident = name;
    call->kind = AST_EXPR_CALL;
    memset(&call->as.call, 0, sizeof call->as.call);
    call->as.call.callee = callee;
    call->as.call.args = receiver_arg;
    call->as.call.generic_args = generic_args;
    call->decl_link = decl;
}

/* `spawn work(value: 3)` of a generic function: a spawn needs a function whose
 * arguments and result have types of their own (its arguments are packed for
 * another thread, its result is read by `get`). So the call targets the instance
 * of the generic one for its types (`work<Int>`), which has them and a spawn thunk
 * of its own, and from here on it is a spawn like any other. */
static bool sema_type_is_concrete(const TypeInfo* t, int depth);
static void sema_spawn_generic_call(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                    AstExpr* spawn, AstExpr* call) {
    if (!call || call->kind != AST_EXPR_CALL || s_current_generic_params) return;
    AstTypeRef* bound = NULL;
    AstDecl* generic = sema_spawned_generic(symbols, call, &bound);
    if (!generic || generic->as.func_decl.is_extern || !generic->as.func_decl.body) return;
    const AstFuncDecl* fd = &generic->as.func_decl;
    const char* file = s_current_decl_origin ? s_current_decl_origin : sema_diag_file(module);

    /* the types: written (`work(Int, value: 3)`), or those of the arguments */
    AstCallArg* values = call->as.call.args;
    AstTypeRef* written = NULL; AstTypeRef* written_last = NULL;
    while (values && values->name.len == 0 && values->value && values->value->kind == AST_EXPR_IDENT
           && sema_arg_is_type_name(symbols, values->value)) {
        AstTypeRef* ref = arena_alloc(ctx->ast_arena, sizeof(AstTypeRef));
        memset(ref, 0, sizeof(*ref));
        ref->parts = arena_alloc(ctx->ast_arena, sizeof(AstIdentifierPart));
        memset(ref->parts, 0, sizeof(*ref->parts));
        ref->parts->text = values->value->as.ident;
        ref->line = values->value->line; ref->column = values->value->column;
        if (!written) written = ref; else written_last->next = ref;
        written_last = ref;
        values = values->next;
    }
    AstTypeRef* types = call->as.call.generic_args ? call->as.call.generic_args : written;
    if (!types) types = bound;
    if (!types) {
        const AstTypeRef* patterns[32]; const AstTypeRef* concretes[32]; size_t n = 0;
        const AstParam* p = fd->params;
        for (AstCallArg* a = values; a && p && n < 32; a = a->next, p = p->next) {
            TypeInfo* at = a->value ? a->value->resolved_type : NULL;
            while (at && at->kind == TYPE_REF) at = at->as.ref.base;
            if (!at && a->value && a->value->kind == AST_EXPR_MEMBER
                && a->value->as.member.object->kind == AST_EXPR_IDENT) {
                /* `Kind.large` */
                Symbol* named = symbol_table_lookup(symbols, a->value->as.member.object->as.ident);
                if (named && named->decl && named->decl->kind == AST_DECL_ENUM)
                    at = type_get_enum(ctx->type_registry, named->decl, named->decl->as.enum_decl.name);
            }
            if (!at || at->kind == TYPE_VOID || at->kind == TYPE_UNKNOWN) continue;
            patterns[n] = p->type;
            concretes[n] = sema_type_ref_of(ctx, at);
            n++;
        }
        types = n ? infer_generic_args_multi(ctx, fd, patterns, concretes, n) : NULL;
    }
    size_t want = 0, have = 0;
    for (const AstIdentifierPart* gp = fd->generic_params; gp; gp = gp->next) want++;
    for (const AstTypeRef* t = types; t; t = t->next) have++;
    char message[420];
    if (!types || have != want) {
        snprintf(message, sizeof message,
                 "cannot spawn: what '%.*s' of '%.*s' is does not show in the arguments; name it, as in "
                 "`spawn %.*s(Int, ...)`, or give it an argument held by a `let`",
                 (int)fd->generic_params->text.len, fd->generic_params->text.data,
                 (int)fd->name.len, fd->name.data, (int)fd->name.len, fd->name.data);
        diag_error(file, (int)spawn->line, (int)spawn->column, message);
        if (module) module->had_error = true;
        return;
    }
    /* The spawn targets the instance itself: a function of concrete parameters, with a spawn
     * thunk of its own (c_backend.c), as any function a spawn names */
    sema_ref_resolve_from(types, s_current_decl_origin);
    TypeInfo* resolved[16];
    size_t count = 0;
    for (const AstTypeRef* t = types; t; t = t->next) {
        AstTypeRef one = *t;
        one.next = NULL;
        TypeInfo* concrete = count < 16 ? sema_resolve_type_internal(ctx, module, symbols, &one) : NULL;
        if (!concrete || !sema_type_is_concrete(concrete, 0)) {
            snprintf(message, sizeof message, "cannot spawn '%.*s': its type arguments are not known here",
                     (int)fd->name.len, fd->name.data);
            diag_error(file, (int)spawn->line, (int)spawn->column, message);
            if (module) module->had_error = true;
            return;
        }
        resolved[count++] = concrete;
    }
    AstDecl* instance = type_registry_find_specialization(ctx->type_registry, generic, resolved, count);
    if (!instance) {
        bool saved_defer = s_defer_instances;
        s_defer_instances = true;
        instance = specialize_decl(ctx, module, symbols, generic, resolved, count, call->line, call->column);
        s_defer_instances = saved_defer;
    }
    if (!instance || instance->kind != AST_DECL_FUNC) return;
    bool listed = false;
    for (size_t i = 0; i < ctx->spawned_instance_count && !listed; i++) listed = ctx->spawned_instances[i] == instance;
    if (!listed) {
        if (ctx->spawned_instance_count == ctx->spawned_instance_cap) {
            ctx->spawned_instance_cap = ctx->spawned_instance_cap ? ctx->spawned_instance_cap * 2 : 8;
            ctx->spawned_instances = realloc(ctx->spawned_instances,
                                             ctx->spawned_instance_cap * sizeof *ctx->spawned_instances);
        }
        ctx->spawned_instances[ctx->spawned_instance_count++] = instance;
    }
    call->as.call.args = values;
    call->as.call.generic_args = NULL;
    call->as.call.callee->decl_link = NULL;
    call->decl_link = instance;
    call->instance = instance;
    call->resolved_type = instance->as.func_decl.returns
        ? sema_resolve_decl_type(ctx, module, symbols, instance, instance->as.func_decl.returns->type)
        : type_get_void(ctx->type_registry);
    AstParam* p = instance->as.func_decl.params;
    for (AstCallArg* a = values; a && p; a = a->next, p = p->next)
        ensure_type_match(ctx, sema_resolve_type_internal(ctx, module, symbols, p->type), &a->value);
}

/* The concrete result type of a call to a generic function whose type
 * arguments sema did not bind (the backend infers them per call): `T` from
 * the arguments, then the return type with `T` substituted. NULL when it
 * cannot be inferred. */
/* No type parameter in it, and known */
static bool sema_type_is_concrete(const TypeInfo* t, int depth) {
    if (!t || depth > 8) return false;
    switch (t->kind) {
        case TYPE_VOID: case TYPE_UNKNOWN: case TYPE_GENERIC_PARAM: return false;
        case TYPE_REF: return sema_type_is_concrete(t->as.ref.base, depth + 1);
        case TYPE_OPT: return sema_type_is_concrete(t->as.opt.base, depth + 1);
        case TYPE_ARRAY: return sema_type_is_concrete(t->as.array.base, depth + 1);
        case TYPE_TASK: return t->as.task.base && (t->as.task.base->kind == TYPE_VOID
                                                   || sema_type_is_concrete(t->as.task.base, depth + 1));
        case TYPE_STRUCT: case TYPE_GENERIC_INST: {
            const AstDecl* decl = t->as.structure.decl;
            if (decl && decl->kind == AST_DECL_TYPE && decl->as.type_decl.generic_params
                && t->as.structure.generic_count == 0) return false;
            for (size_t i = 0; i < t->as.structure.generic_count; i++)
                if (!sema_type_is_concrete(t->as.structure.generic_args[i], depth + 1)) return false;
            return true;
        }
        default: return true;
    }
}

static TypeInfo* sema_value_type(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, const AstExpr* value,
                                 int depth);

/* What the generic `decl` answers for these values (`receiver`: of a method, its
 * first one), NULL when its type parameters do not show in them. */
static AstTypeRef* sema_generic_types(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl,
                                      TypeInfo* receiver, const AstCallArg* args, AstTypeRef* written, int depth);

static TypeInfo* sema_generic_result(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl,
                                     TypeInfo* receiver, const AstCallArg* args, AstTypeRef* written, int depth) {
    const AstFuncDecl* fd = &decl->as.func_decl;
    if (!fd->generic_params || fd->specialization_args || !fd->returns || !fd->returns->type) return NULL;
    AstTypeRef* types = sema_generic_types(ctx, module, symbols, decl, receiver, args, written, depth);
    if (!types) return NULL;
    AstTypeRef* result = substitute_type_ref(ctx, fd->generic_params, types, fd->returns->type);
    TypeInfo* t = result ? sema_resolve_decl_type(ctx, module, symbols, decl, result) : NULL;
    return sema_type_is_concrete(t, 0) ? t : NULL;
}

/* The type arguments of a call of the generic `decl` (`receiver`: of a method, its
 * first value): those written, else inferred from the values; NULL when they do not
 * give every one */
/* A type argument: unnamed, or named as its type parameter (`T: T`) */
static bool sema_is_type_argument(const AstFuncDecl* fd, SymbolTable* symbols, const AstCallArg* arg) {
    if (!sema_arg_is_type_name(symbols, arg->value)) return false;
    if (arg->name.len == 0) return true;
    for (const AstIdentifierPart* gp = fd->generic_params; gp; gp = gp->next)
        if (str_eq(gp->text, arg->name)) return true;
    return false;
}

static AstTypeRef* sema_generic_types(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl,
                                      TypeInfo* receiver, const AstCallArg* args, AstTypeRef* written, int depth) {
    const AstFuncDecl* fd = &decl->as.func_decl;
    if (!fd->generic_params || fd->specialization_args) return NULL;
    AstTypeRef* types = written;
    const AstCallArg* values = args;
    for (; values && sema_is_type_argument(fd, symbols, values); values = values->next) {
        /* `listOf(Int, ...)`, `create(List(Int), cap: 4)`, `sort(T: T, ...)`: each written type, in order */
        if (written) continue;
        AstTypeRef* one = sema_type_ref_of_expr(ctx, values->value);
        if (!types) types = one;
        else {
            AstTypeRef* last = types;
            while (last->next) last = last->next;
            last->next = one;
        }
    }
    size_t want = 0, have = 0, count = receiver ? 1 : 0, params = 0;
    for (const AstIdentifierPart* gp = fd->generic_params; gp; gp = gp->next) want++;
    for (const AstCallArg* a = values; a; a = a->next) count++;
    for (const AstParam* p = fd->params; p; p = p->next) params++;
    if (params != count) return NULL;
    for (const AstTypeRef* t = types; t; t = t->next) have++;
    if (have != want) {
        const AstTypeRef* patterns[16]; const AstTypeRef* concretes[16]; size_t n = 0;
        const AstParam* p = fd->params;
        if (receiver) {
            if (!sema_array_receiver_matches(p->type, receiver)) return NULL;
            patterns[n] = p->type;
            concretes[n++] = sema_type_ref_of(ctx, receiver);
            p = p->next;
        }
        for (const AstCallArg* a = values; a && p && n < 16; a = a->next, p = p->next) {
            TypeInfo* at = a->value ? sema_value_type(ctx, module, symbols, a->value, depth + 1) : NULL;
            while (at && at->kind == TYPE_REF) at = at->as.ref.base;
            if (!at) continue;
            patterns[n] = p->type;
            concretes[n++] = sema_type_ref_of(ctx, at);
        }
        types = n ? infer_generic_args_multi(ctx, fd, patterns, concretes, n) : NULL;
        have = 0;
        for (const AstTypeRef* t = types; t; t = t->next) have++;
        if (have != want) return NULL;
    }
    sema_ref_resolve_from(types, s_current_decl_origin);
    return types;
}

/* The type of a value, also where the analysis leaves it to the backend: a call of
 * a generic function or method, and what is read of one. NULL when not known. */
static TypeInfo* sema_value_type(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, const AstExpr* value,
                                 int depth) {
    if (!value || depth > 12) return NULL;
    if (sema_type_is_concrete(value->resolved_type, 0)) return value->resolved_type;
    switch (value->kind) {
        case AST_EXPR_OWN: case AST_EXPR_BOX:
            return sema_value_type(ctx, module, symbols, value->as.unary.operand, depth + 1);
        case AST_EXPR_UNARY:
            if (value->as.unary.op != AST_UNARY_VIEW && value->as.unary.op != AST_UNARY_MOD) return NULL;
            return sema_value_type(ctx, module, symbols, value->as.unary.operand, depth + 1);
        case AST_EXPR_CALL:
        case AST_EXPR_METHOD_CALL:
            /* a generic call has its instance's result (sema_instances.inc), read above */
            return NULL;
        case AST_EXPR_MEMBER: {
            if (value->as.member.object->kind == AST_EXPR_IDENT) {
                /* `Kind.large` */
                Symbol* named = symbol_table_lookup(symbols, value->as.member.object->as.ident);
                if (named && named->decl && named->decl->kind == AST_DECL_ENUM)
                    return type_get_enum(ctx->type_registry, named->decl, named->decl->as.enum_decl.name);
            }
            TypeInfo* object = sema_value_type(ctx, module, symbols, value->as.member.object, depth + 1);
            while (object && object->kind == TYPE_REF) object = object->as.ref.base;
            if (!object || object->kind != TYPE_STRUCT || !object->as.structure.decl) return NULL;
            const AstDecl* decl = object->as.structure.decl;
            if (decl->kind != AST_DECL_TYPE) return NULL;
            const AstDecl* from = decl->as.type_decl.generic_template ? decl->as.type_decl.generic_template : decl;
            for (const AstTypeField* f = from->as.type_decl.fields; f; f = f->next) {
                if (!str_eq(f->name, value->as.member.member)) continue;
                AstTypeRef* type = f->type;
                if (from->as.type_decl.generic_params) {
                    AstTypeRef* written = sema_type_ref_of(ctx, object);
                    sema_ref_resolve_from(written->generic_args, s_current_decl_origin);
                    type = substitute_type_ref(ctx, from->as.type_decl.generic_params, written->generic_args, f->type);
                }
                TypeInfo* t = type ? sema_resolve_decl_type(ctx, module, symbols, from, type) : NULL;
                return sema_type_is_concrete(t, 0) ? t : NULL;
            }
            return NULL;
        }
        case AST_EXPR_MATCH:
            for (const AstMatchArm* arm = value->as.match_expr.arms; arm; arm = arm->next) {
                TypeInfo* t = sema_value_type(ctx, module, symbols, arm->value, depth + 1);
                if (t && t->kind != TYPE_OPT) return t;
            }
            return NULL;
        default:
            return NULL;
    }
}

static TypeInfo* sema_generic_call_result(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                          const AstExpr* call) {
    const AstDecl* decl = call->decl_link;
    if (!decl && call->as.call.callee && call->as.call.callee->kind == AST_EXPR_IDENT) {
        size_t arg_count = 0;
        for (AstCallArg* a = call->as.call.args; a; a = a->next) arg_count++;
        for (Symbol* curr = symbol_table_first(symbols, call->as.call.callee->as.ident); curr; curr = curr->sameNext) {
            const AstDecl* d = curr->decl;
            if (!d || d->kind != AST_DECL_FUNC || !d->as.func_decl.generic_params) continue;
            size_t pc = 0;
            for (AstParam* p = d->as.func_decl.params; p; p = p->next) pc++;
            if (pc != arg_count) continue;
            if (decl) return NULL;  /* two candidates: not this function's call to decide */
            decl = d;
        }
    }
    if (!decl || decl->kind != AST_DECL_FUNC) return NULL;
    const AstFuncDecl* fd = &decl->as.func_decl;
    if (!fd->generic_params || !fd->returns || !fd->returns->type) return NULL;
    const AstTypeRef* patterns[16]; const AstTypeRef* concretes[16]; size_t n = 0;
    const AstParam* p = fd->params;
    for (AstCallArg* a = call->as.call.args; a && p && n < 16; a = a->next, p = p->next) {
        TypeInfo* at = a->value ? a->value->resolved_type : NULL;
        while (at && at->kind == TYPE_REF) at = at->as.ref.base;
        if (!at || at->kind == TYPE_VOID || at->kind == TYPE_GENERIC_PARAM) continue;
        patterns[n] = p->type;
        concretes[n] = sema_type_ref_of(ctx, at);
        n++;
    }
    if (!n) return NULL;
    AstTypeRef* inferred = infer_generic_args_multi(ctx, fd, patterns, concretes, n);
    if (!inferred) return NULL;
    AstTypeRef* result = substitute_type_ref(ctx, fd->generic_params, inferred, fd->returns->type);
    if (!result) return NULL;
    TypeInfo* t = sema_resolve_type_internal(ctx, module, symbols, result);
    while (t && t->kind == TYPE_REF) t = t->as.ref.base;
    return (t && t->kind == TYPE_STRUCT) ? t : NULL;
}

/* Does struct type `t` have a field `name`? Anything else counts as yes. */
static bool sema_type_has_field(TypeInfo* t, Str name) {
    if (!t || t->kind != TYPE_STRUCT || !t->as.structure.decl
        || t->as.structure.decl->kind != AST_DECL_TYPE) return true;
    for (const AstTypeField* f = t->as.structure.decl->as.type_decl.fields; f; f = f->next)
        if (str_eq(f->name, name)) return true;
    return false;
}

/* `x.name` where x's type is known and has no field `name`: a struct without
 * that field, or a String / number / Bool / Char, which have no fields at all.
 * Without this the C compiler was the first to notice. A String's length is
 * the method `length()` (lib/String.rae), not a field. */
static void sema_report_unknown_member(AstModule* module, AstExpr* expr) {
    sema_report_unknown_member_in(module, expr, expr->as.member.object->resolved_type);
}

/* The same report for an object whose type is `t` */
static void sema_report_unknown_member_in(AstModule* module, AstExpr* expr, TypeInfo* t) {
    if (t && t->kind == TYPE_REF) t = t->as.ref.base;
    if (!t) return;
    Str member = expr->as.member.member;
    char buf[512];
    if (t->kind == TYPE_STRUCT && t->as.structure.decl && t->as.structure.decl->kind == AST_DECL_TYPE) {
        Str type_name = t->as.structure.decl->as.type_decl.name;
        snprintf(buf, sizeof buf, "type '%.*s' has no field '%.*s'", (int)type_name.len, type_name.data,
                 (int)member.len, member.data);
    } else if (t->kind == TYPE_STRING) {
        bool is_method = str_eq(member, str_from_cstr("length"));
        snprintf(buf, sizeof buf, "a String has no field '%.*s'%s", (int)member.len, member.data,
                 is_method ? "; its byte length is the method `length()` (lib/String.rae)" : "");
    } else if (t->kind == TYPE_INT || t->kind == TYPE_FLOAT || t->kind == TYPE_FLOAT64 || t->kind == TYPE_BOOL ||
               t->kind == TYPE_CHAR) {
        snprintf(buf, sizeof buf, "type '%.*s' has no field '%.*s'", (int)t->name.len, t->name.data, (int)member.len,
                 member.data);
    } else {
        return;
    }
    diag_error(sema_diag_file(module), (int)expr->line, (int)expr->column, buf);
    module->had_error = true;
}

/* The template's types of `args`, resolved in the module; 0 when one is unknown or a parameter */
static size_t sema_backend_instance_types(CompilerContext* ctx, const AstTypeRef* args, TypeInfo** types) {
    size_t count = 0;
    for (const AstTypeRef* a = args; a && count < 16; a = a->next) {
        AstTypeRef one = *a;
        one.next = NULL;
        types[count] = a->resolved_type ? a->resolved_type
                                        : sema_resolve_type_internal(ctx, s_current_module, s_lifecycle_symbols, &one);
        /* an argument the backend read off a `mod T` place carries the reference's type */
        while (types[count] && types[count]->kind == TYPE_REF) types[count] = types[count]->as.ref.base;
        if (!types[count] || types[count]->kind == TYPE_GENERIC_PARAM) return 0;
        count++;
    }
    return count;
}

/* An instance the C backend is about to emit from its template: analyzed as one
 * sema made (sema_analyze_instance), once, for its errors. `generic` is the
 * template; false when it made an error. */
bool sema_check_backend_instance(CompilerContext* ctx, const AstFuncDecl* generic, const AstTypeRef* args) {
    if (!generic || !generic->generic_params || !generic->body || generic->is_extern) return true;
    AstModule* module = s_current_module;
    SymbolTable* symbols = s_lifecycle_symbols;
    if (!module || !symbols) return true;
    /* (an instance is emitted from its analyzed clone: it is analyzed, always) */
    AstDecl* generic_decl = (AstDecl*)((const char*)generic - offsetof(AstDecl, as.func_decl));
    TypeInfo* types[16];
    size_t count = sema_backend_instance_types(ctx, args, types);
    if (args && count == 0) return true;
    if (type_registry_find_specialization(ctx->type_registry, generic_decl, types, count)) return true;
    int errors = diag_error_count();
    bool saved = s_checking_backend_instances;
    bool saved_for_backend = ctx->type_registry->specializations_for_backend;
    s_checking_backend_instances = true;
    ctx->type_registry->specializations_for_backend = true;
    specialize_decl(ctx, module, symbols, generic_decl, types, count, 0, 0);
    sema_drain_instances(ctx, module, symbols);
    ctx->type_registry->specializations_for_backend = saved_for_backend;
    s_checking_backend_instances = saved;
    return diag_error_count() == errors;
}

/* The clone of the instance of `generic` for `args` when one was made, NULL otherwise
 * (nothing is made or analyzed: the may-wait walk asks it) */
const AstFuncDecl* sema_find_instance_decl(CompilerContext* ctx, const AstFuncDecl* generic, const AstTypeRef* args) {
    if (!generic || !generic->generic_params || !generic->body || generic->is_extern) return NULL;
    if (!s_current_module || !s_lifecycle_symbols || !ctx || !ctx->type_registry) return NULL;
    AstDecl* generic_decl = (AstDecl*)((const char*)generic - offsetof(AstDecl, as.func_decl));
    TypeInfo* types[16];
    size_t count = sema_backend_instance_types(ctx, args, types);
    if (args && count == 0) return NULL;
    AstDecl* spec = type_registry_find_specialization(ctx->type_registry, generic_decl, types, count);
    return spec && spec->kind == AST_DECL_FUNC && spec->as.func_decl.body ? &spec->as.func_decl : NULL;
}

/* The analyzed clone of the instance of `generic` (a template) for `args`, made and
 * analyzed now when it is not there yet; NULL when it cannot be (an extern, a type
 * argument that does not resolve) */
const AstFuncDecl* sema_backend_instance_decl(CompilerContext* ctx, const AstFuncDecl* generic, const AstTypeRef* args) {
    if (!generic || !generic->generic_params || !generic->body || generic->is_extern) return NULL;
    if (!s_current_module || !s_lifecycle_symbols) return NULL;
    sema_check_backend_instance(ctx, generic, args);
    AstDecl* generic_decl = (AstDecl*)((const char*)generic - offsetof(AstDecl, as.func_decl));
    TypeInfo* types[16];
    size_t count = sema_backend_instance_types(ctx, args, types);
    if (args && count == 0) return NULL;
    AstDecl* spec = type_registry_find_specialization(ctx->type_registry, generic_decl, types, count);
    return spec && spec->kind == AST_DECL_FUNC ? &spec->as.func_decl : NULL;
}

#include "sema_instances.inc"
