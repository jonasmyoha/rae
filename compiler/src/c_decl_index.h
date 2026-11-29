/* c_decl_index.h — name indexes over declarations (c_decl_index.c), so the
 * lookups the compiler runs per expression are O(1) instead of a scan of the
 * program or of a module's import graph. Every lookup keeps the answer of the
 * scan it replaced: the first declaration in list order wins. */
#ifndef RAE_C_DECL_INDEX_H
#define RAE_C_DECL_INDEX_H

#include <stdbool.h>

#include "ast.h"

/* CompilerContext.all_decls, program-wide */
bool decl_index_contains(const CompilerContext* ctx, const AstDecl* decl);
void decl_index_note_module(const CompilerContext* ctx, const AstModule* module);
bool decl_index_module_collected(const CompilerContext* ctx, const AstModule* module);
const AstDecl* decl_index_find_type(const CompilerContext* ctx, Str name, bool templateOnly);
/* The first type named exactly `name` that is not a specialization clone (no String spellings) */
const AstDecl* decl_index_find_template_exact(const CompilerContext* ctx, Str name);
const AstDecl* decl_index_find_enum(const CompilerContext* ctx, Str name);
/* The first module-level `let`/`var` named `name` */
const AstDecl* decl_index_find_global(const CompilerContext* ctx, Str name);
/* The all_decls indexes of the functions named `name`, in list order (valid
 * until the next decl is registered) */
const size_t* decl_index_functions(const CompilerContext* ctx, Str name, size_t* count);
/* The user `drop` (isDrop) or `copy` taking a type */
const AstFuncDecl* decl_index_find_unary(const CompilerContext* ctx, bool isDrop, Str base);

/* CompilerContext.generic_types: is any registered type `matches` with
 * `type`? Only the refs that could be type_refs_equal to it are offered. */
typedef bool (*GenericTypeMatch)(const AstTypeRef* other, const AstTypeRef* type, void* data);
/* The entry of generic_types that matches, as its index + 1; 0 when none does */
size_t generic_index_find(const CompilerContext* ctx, const AstTypeRef* type,
                          GenericTypeMatch matches, void* data);
bool generic_index_any(const CompilerContext* ctx, const AstTypeRef* type,
                       GenericTypeMatch matches, void* data);

/* A visited mark per import-graph walk: begin a walk, then ask per module at
 * its import depth. A module is walked again only when reached shallower than
 * before, so a depth-limited walk reaches exactly what it did without marks. */
void decl_visit_begin(void);
bool decl_visit_first(const AstModule* module, int depth);

/* One module's own decls by name */
const AstDecl* module_index_find_type(const AstModule* module, Str name);
const AstDecl* module_index_find_enum(const AstModule* module, Str name);
const AstTypeRef* module_index_find_alias(const AstModule* module, Str name);
/* One module's functions named `name`, in list order: snapshot the count,
 * then read entry k < count (clones prepended meanwhile are not visited) */
size_t module_index_function_count(const AstModule* module, Str name);
const AstDecl* module_index_function_at(const AstModule* module, Str name, size_t count, size_t k);

/* A per-module set of names: `names` is called for each decl of the module (own) and of each of
 * its imports' modules, and calls `add` per name. Decls put in front of a list since are added;
 * any other change to the lists builds the set again. */
typedef void (*ModuleNameAdd)(const char* name, size_t len);
typedef void (*ModuleDeclNames)(const AstDecl* decl, bool own, ModuleNameAdd add);
bool module_names_contain(const AstModule* module, Str name, ModuleDeclNames names);

/* A name -> pointer map; a NULL value is the same as no entry */
typedef struct NameMap NameMap;
NameMap* name_map_create(void);
void* name_map_get(const NameMap* map, Str name);
void name_map_set(NameMap* map, Str name, void* value);

/* A set of pointers */
typedef struct PointerSet PointerSet;
PointerSet* pointer_set_create(void);
void pointer_set_free(PointerSet* set);
bool pointer_set_contains(const PointerSet* set, const void* pointer);
void pointer_set_add(PointerSet* set, const void* pointer);

#endif
