#ifndef C_BACKEND_INTERNAL_H
#define C_BACKEND_INTERNAL_H

// Internal header shared across the c_backend_*.c modules. Anything declared
// here is accessible from any of those files; anything kept static within a
// .c file stays private to it. Public surface (callable from outside the
// c_backend) lives in `c_backend.h`.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The C is written by one thread, so a character goes out without stdio's lock (the lock and unlock
 * of each fputc were 7 % of a dev build of 106) */
#define fputc(c, f) putc_unlocked((c), (f))

#include "ast.h"


// -- Precedence levels for C expressions (mirrors C operator precedence) --
enum {
  PREC_LOWEST = 0,
  PREC_COMMA,
  PREC_ASSIGN,
  PREC_TERNARY,
  PREC_LOGICAL_OR,
  PREC_LOGICAL_AND,
  PREC_BITWISE_OR,
  PREC_BITWISE_XOR,
  PREC_BITWISE_AND,
  PREC_EQUALITY,    // == !=
  PREC_RELATIONAL,  // < > <= >=
  PREC_SHIFT,
  PREC_ADD,         // + -
  PREC_MUL,         // * / %
  PREC_UNARY,       // ! - + * &
  PREC_CALL,        // () [] . ->
  PREC_ATOMIC
};

typedef struct {
    const char** items;
    size_t count;
    size_t capacity;
} EmittedTypeList;

typedef struct {
  CompilerContext* compiler_ctx;
  const AstModule* module;
  const AstFuncDecl* func_decl;
  const AstParam* params;
  const char* return_type_name;
  Str locals[256];
  Str local_types[256];
  const AstTypeRef* local_type_refs[256];
  // The block of a `defer` statement: it takes a place among the locals, so
  // that every way out of its block runs it in order with their drops
  // (c_local_is_defer)
  const AstBlock* local_defer[256];
  bool local_is_ptr[256];
  bool local_is_mod[256];
  // Stage 3 move tracking (docs/ownership-model.md). Set true when a
  // local's value flows into an ownership-consuming context: `own x`
  // expression, argument bound to an `own T` parameter, or returned
  // from the function. Read by emit_implicit_drops_for_body to skip
  // the auto-drop emission.
  bool local_moved[256];
  // Layer 5 (docs/scope-exit-dealloc.md) ownership gate: true when
  // a user-struct let was constructed in place (struct literal or
  // auto-init) and so genuinely owns its heap. False for call-result
  // bindings — even if the callee returns plain `T`, our runtime
  // doesn't deep-copy structs, so the binding's heap pointers alias
  // someone else's storage and auto-drop would double-free.
  //
  // Per the language design (docs/ownership-model.md) plain `T`
  // returns SHOULD own — this gate is a transitional measure until
  // stdlib APIs that currently return shallow aliases (sceneNodeAt,
  // componentCopy on heap-owning T, JsonDoc helpers, ...) get
  // migrated to `view T` returns. Once they're migrated, this gate
  // becomes unnecessary and Layer 5 can fire on all owning struct
  // lets unconditionally.
  bool local_struct_owns_heap[256];
  // The local bound by a raw slot read (c_local_is_slot_alias): its name in
  // the source, so that a reused index is not taken for it.
  const char* local_slot_alias[256];
  /* `let x: T = <raw slot read>` of an instance's clone (let_stmt.type_was_parameter):
   * the slot's bits, never dropped here, as the template's abstract `T` was not */
  bool local_slot_of_parameter[256];
  // #885: a local with a destructor that the body drops explicitly somewhere
  // gets a runtime flag `int __rae_live_<name>`: 1 while it owns a value, 0
  // after `<name>.drop()`, 1 again after reassignment. Scope exit and
  // reassignment release it only while the flag is set, so a drop inside one
  // branch is exactly-once on every path (sema forbids using it meanwhile).
  bool local_drop_flag[256];
  // The values that moved a local (an argument of an `own` parameter, `own x`
  // anywhere) while a specialization was emitted (sema_check_specialization_flow).
  const AstExpr** moved_values;
  size_t moved_value_count;
  size_t moved_value_cap;
  size_t local_count;
  // Stage 7 early-return cleanup: the index in `locals[]` after which
  // entries are this function's `let` bindings (i.e. NOT parameters).
  // emit_function records this right after the parameter list; the
  // ret-stmt epilogue uses it to know which range of locals to drop
  // before each return. Set to (size_t)-1 when not inside a function
  // body emit.
  size_t func_first_let_idx;
  // parallelLoop body emission (c_stmt.c emit_parallel_loop): the loop
  // variable of the innermost parallel body, how deep we are in parallel
  // bodies, and how deep in `unsafe` blocks inside one — where every List
  // set/modAt first reports its element to rae_parallel_check_write.
  Str parallel_index;
  int parallel_depth;
  int parallel_unsafe_depth;
  const void* parallel_check_emitting;  // the call being wrapped (no re-wrap)
  // #798: the object literal currently being emitted AS the function's return
  // value (`ret Struct { … }`), or NULL. A bare owning-local field of THIS exact
  // literal is at its last use, so it MOVES into the field instead of being
  // deep-copied (the deep-copy path shallow-copies un-deep-copyable nested fields
  // like a ComponentTable, then double-frees against the local's scope-exit drop).
  const AstExpr* return_value_expr;
  bool returns_value;
  size_t temp_counter;
  AstTypeRef expected_type;
  bool has_expected_type;
  bool match_any;          // the match emitted next is an Any: so is each of its arms (c_any.c)
  bool discard_result;     // the call emitted next is a statement: its result is dropped (c_discard.c)
  bool suppress_opt_unbox; // when true, skip emit_opt_unbox_suffix (e.g. inside `... is none`)
  bool is_main;
  // break/continue support: for each open loop, the `locals[]` count at the
  // start of its body. A `break`/`continue` drops every owned local from the
  // current count down to this mark (reverse-construction order) before the
  // C break/continue, so a non-local loop exit runs the same scope-exit drops
  // as fallthrough. Index [loop_depth-1] is the innermost loop.
  size_t loop_body_local_start[32];
  int loop_depth;
  // #884: heap-owning temporaries produced inside the statement being
  // emitted (a call result borrowed by a `view` parameter). Each is
  // hoisted to a named C local declared before the statement and dropped
  // after it, so `inspect(slot: create(id: 1))` releases its slot. NULL
  // outside emit_stmt.
  struct CStmtTemps* stmt_temps;
  // String-pool mark/flush pairs are emitted only where a pool temporary can
  // appear (c_stmt.c expr_may_pool). The function's own pair is kept when any
  // statement of the body may create one; the statement's decision is handed
  // to the expression-statement wrapper through stmt_may_pool.
  bool func_may_pool;
  bool stmt_may_pool;
  // #886: per open loop, that loop statement's own temporaries (its condition's),
  // dropped at the end of every iteration and on break/continue.
  struct CStmtTemps* loop_temps[32];
  // Loop versioning (c_loop_versioning.c): while the check-free copy of a
  // counted loop is emitted, the plan whose accesses were proven in range for
  // every iteration; they lower to a plain load or store. NULL otherwise.
  const struct LoopVersionPlan* loop_version_fast;
  // Resumable twins (c_twin.c, docs/lightweight-spawn-design.md §13): while a
  // twin's step function is emitted, `twin` is set. A wait that cannot
  // suspend where it stands and could reach a sleep sets `twin_failed`;
  // `twin_no_suspend` counts the open constructs no wait may suspend in;
  // the overrides print a hoisted wait's result in place of its expression;
  // `twin_args_from_frame` reads locals from their frame slots (a child
  // frame's arguments).
  bool twin;
  bool twin_failed;
  /* the Rae line a `#line` was last written for in this function (c_lines.c) */
  size_t line_written;
  int twin_no_suspend;
  int twin_state;
  struct TwinSlots* twin_slots;
  const void* twin_override_expr[16];
  char twin_override_text[16][256];
  int twin_override_count;
  bool twin_args_from_frame;
  Str twin_hoist_temps[16];
  int twin_hoist_count;
  // The open taskScopes whose spawns lend views (c_lend.c): their task
  // groups (`__rae_group<id>`) and the loop depth each opened at; and those
  // that keep the tasks of statement spawns (`__rae_tasks<id>`)
  int lend_group_ids[16];
  int lend_group_loop_depth[16];
  bool lend_group_lends[16];
  bool lend_group_keeps[16];
  int lend_group_count;
  int defer_emitting;  // how deep in the code of deferred blocks
  /* the types of bindings the backend makes itself, which keep their own type over sema's (the
   * state of a mainLoop body is a `mod` alias in its body function, docs/generic-instances-design.md
   * step 9) */
  const AstTypeRef* backend_binding_types[8];
  int backend_binding_type_count;
  /* `__rae_nonetmpN`, the result of an owning optional tested against none: numbered per function
   * (a counter for the whole program made a function's C depend on the bodies emitted before it) */
  int none_temp_count;
} CFuncContext;

// The source file of the code being lowered, for a diagnostic or a runtime
// error's location: the function's own file (origin_file survives the module
// merge and specialization). ctx->module is the module being WRITTEN, whose
// path is the merged project's last-loaded file, or the entry's while a lib
// function is emitted: naming it put errors in an unrelated file (#815 fixed
// the same for sema).
static inline const char* c_source_file(const CFuncContext* ctx) {
    if (ctx && ctx->func_decl && ctx->func_decl->origin_file) return ctx->func_decl->origin_file;
    if (ctx && ctx->module && ctx->module->file_path) return ctx->module->file_path;
    return "<unknown>";
}

typedef struct CStmtTemps {
  FILE* decls; char* decls_buf; size_t decls_len;   // "  T __rae_stmt_tmpN; int __rae_stmt_tmpN_set = 0;" lines
  FILE* drops; char* drops_buf; size_t drops_len;   // "  if (__rae_stmt_tmpN_set) { ... drop ... }" lines
  int count;
  bool flushed;   // drops already written (a `ret` writes them before returning)
  struct CStmtTemps* parent;   // the enclosing statement's temporaries (#886)
} CStmtTemps;

// #886: write the drops of every statement from the current one up to and
// including `stop_at` (the enclosing loop's own temporaries) — the path a
// `break`/`continue` takes out of nested conditions. Each temporary's drop is
// guarded by its `_set` flag and clears it, so writing a drop twice is safe.
void emit_stmt_temp_drops_chain(CFuncContext* ctx, FILE* out, const struct CStmtTemps* stop_at);
// Write the current statement's temporary drops without marking them
// flushed (the end of each loop iteration; the wrapper still drops after).
void emit_stmt_temp_drops_keep(CFuncContext* ctx, FILE* out);

// Register a statement temporary of `type`; returns its id (spell it
// `__rae_stmt_tmp<id>`), or -1 when not inside a statement.
// `owns_heap` follows the rule for locals: a struct literal uniquely owns
// its heap (full drop); a call result may shallow-alias the callee's storage
// (alias drop: destructors and containers still run, String fields skipped).
int register_stmt_temp(CFuncContext* ctx, const AstTypeRef* type, bool owns_heap);
bool c_stmt_temp_value_owns(CFuncContext* ctx, const AstExpr* value);
bool c_local_is_slot_alias(CFuncContext* ctx, int local);
bool expr_is_alias_call(CFuncContext* ctx, const AstExpr* e);
bool emit_alias_call_copy(CFuncContext* ctx, const AstExpr* value, const AstTypeRef* type, FILE* out);
bool c_primitive_ref_has_wrapper(Str base);
bool c_expr_is_pointer_list_ident(CFuncContext* ctx, const AstExpr* expr);
void emit_deep_copy_source(CFuncContext* ctx, const AstExpr* expr, FILE* out);
void emit_deep_copy_value(CFuncContext* ctx, const char* type_name, const AstExpr* source, int id, FILE* out);
/* The expression an `own` moves: it has the type (`own` has none of its own) */
static inline const AstExpr* c_without_own(const AstExpr* expr) {
  return expr && expr->kind == AST_EXPR_OWN ? expr->as.unary.operand : expr;
}
/* A slot of a Buffer (`buffer[i]`): raw memory, written without dropping what was there */
static inline bool c_is_buffer_slot(const AstExpr* expr) {
  if (!expr || expr->kind != AST_EXPR_INDEX || !expr->as.index.target) return false;
  const TypeInfo* type = expr->as.index.target->resolved_type;
  while (type && type->kind == TYPE_REF) type = type->as.ref.base;
  return type && type->kind == TYPE_BUFFER;
}
/* The place a `view x` / `mod x` names: in C the place itself, not a pointer to it */
static inline const AstExpr* c_without_reference_mark(const AstExpr* expr) {
  return expr && expr->kind == AST_EXPR_UNARY
      && (expr->as.unary.op == AST_UNARY_VIEW || expr->as.unary.op == AST_UNARY_MOD) ? expr->as.unary.operand : expr;
}
/* Which functions of one name a call can mean: the best score of the argument
 * names (0: no candidate fits, all stay), and whether the project's own win */
enum { C_CALL_CHOICE_ARGS = 16 };
typedef struct {
  int score;
  bool own;
  Str arg_bases[C_CALL_CHOICE_ARGS];
  size_t arg_count;
} CCallChoice;
CCallChoice c_call_choice(CFuncContext* ctx, const AstExpr* call, Str name);
bool c_call_choice_allows(CFuncContext* ctx, const CCallChoice* choice, const AstExpr* call, const AstDecl* d);
bool c_call_names_fit(const AstExpr* call, const AstFuncDecl* fd);
void c_narrow_binding(CFuncContext* ctx, const AstStmt* binding);
bool c_type_parameter_is_optional(const AstTypeRef* type);
/* Does `plain` (an argument or element without its `own`) have to be wrapped to be a value of
 * `opt_type`? Not `none`, and not what already is an optional. */
bool c_plain_value_for_optional(CFuncContext* ctx, const AstTypeRef* opt_type, const AstExpr* plain);
void emit_collection_element(CFuncContext* ctx, const AstExpr* value, const AstTypeRef* elem_type,
                             bool elem_is_string, bool elem_is_any, FILE* out);
// Write the pending temporary drops now (before a `return`).
void emit_stmt_temp_drops_now(CFuncContext* ctx, FILE* out);
// Emit the drop of one owned value of `type` held in the C lvalue `cname`.
void emit_drop_for_value(CFuncContext* ctx, FILE* out, const AstTypeRef* type,
                         const char* cname, bool owns_heap);

// -- Helpers (small, used widely) --
bool emitted_list_contains(EmittedTypeList* list, const char* name);
void emitted_list_add(EmittedTypeList* list, const char* name);
bool types_match(Str a, Str b);
bool is_primitive_ref(const AstTypeRef* tr);
bool is_pointer_type(CFuncContext* ctx, Str name);
/* #816: the C symbol of a module-level `let`/`const` (AST_DECL_GLOBAL_LET):
 * `rae_g_<module>_<name>`, module = module_name with '/' -> '_' (else the
 * origin file's basename). Globals used to be emitted under their bare Rae
 * name, so a same-named local self-initialized (`int64_t shade = shade;`)
 * and two modules' same-named consts collided in the C namespace. */
const char* global_c_name(CompilerContext* cctx, const AstDecl* decl);
/* The C spelling of an identifier expression: the prefixed global symbol when
 * the ident refers to a module global (decl_link, else a non-local name that
 * matches a global), otherwise the ident itself. */
Str ident_c_name(CFuncContext* ctx, const AstExpr* expr);
bool is_generic_param(const AstIdentifierPart* params, Str name);
/* c_stmt.c: whether `fd` returns an alias into a container (not a fresh value) */
bool rae_func_returns_alias(CompilerContext* cctx, const AstFuncDecl* fd);
/* c_stmt.c: whether `block` assigns the plain local `name` anywhere */
bool c_block_assigns_name(const AstBlock* block, Str name);
bool has_property(const AstProperty* props, const char* name);
int binary_op_precedence(AstBinaryOp op);
Str get_local_type_name(CFuncContext* ctx, Str name);
const AstTypeRef* get_local_type_ref(CFuncContext* ctx, Str name);
bool func_has_return_value(const AstFuncDecl* func);

// -- Generic-call type-arg hoisting (shared by discovery + emission) --
// `createList(String, initialCap: 4)` / `createList(type: String, …)` /
// `String.createList(…)` all park `String` in the regular arg list;
// these helpers move it into `expr->as.call.generic_args`.
AstTypeRef* try_as_type_arg(CFuncContext* ctx, const AstExpr* val);
const AstTypeRef* c_clone_type_parameter(CFuncContext* ctx, Str name);
const AstFuncDecl* c_list_literal_function(CompilerContext* ctx, const char* name);

// -- Decl lookup --
const AstDecl* find_type_decl(CFuncContext* ctx, const AstModule* module, Str name);
const AstDecl* find_enum_decl(CFuncContext* ctx, const AstModule* module, Str name);
const AstFuncDecl* find_function_overload(const AstModule* module, CFuncContext* ctx, Str name, const Str* param_types, uint16_t param_count, bool is_method, const AstExpr* call_expr);

// -- Type inference (peeking at expression types without emitting) --
const AstExpr* c_call_enum_from_name_type(const AstExpr* expr);
const AstTypeRef* c_call_enum_from_name_opt_type(CFuncContext* ctx, const AstExpr* expr);
void rae_value_to_str_expr(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type, const char* cexpr, bool nested, FILE* out);
// The text of `operand` as interpolation spells it (c_expr.c); `log` uses it too.
void emit_to_string_expr(CFuncContext* ctx, const AstExpr* operand, FILE* out);
bool rae_type_ref_has_enum_arg(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type);
void rae_value_equals_expr(CompilerContext* ctx, const AstModule* module, const AstTypeRef* type,
                           const char* aexpr, const char* bexpr, FILE* out);
const AstExpr* c_call_equals_args(const AstExpr* expr);
const AstExpr* c_call_enum_name_type(const AstExpr* expr);
const AstTypeRef* c_call_enum_name_enum_type(CFuncContext* ctx, const AstExpr* expr);
const AstTypeRef* c_call_enum_name_opt_string_type(CFuncContext* ctx);
const AstExpr* c_call_enum_members_type(const AstExpr* expr);
const AstExpr* c_call_enum_count_type(const AstExpr* expr);
Str c_call_enum_query_name(CFuncContext* ctx, const AstExpr* te);
const AstTypeRef* c_call_list_string_type(CFuncContext* ctx);
const AstTypeRef* infer_expr_type_ref(CFuncContext* ctx, const AstExpr* expr);
Str infer_expr_type(CFuncContext* ctx, const AstExpr* expr);

// -- Value-optional representation (opt T over an aggregate payload) --
bool rae_typeinfo_opt_is_struct_rep(const TypeInfo* base);
// #703: struct value-equality (`is`) support.
bool rae_struct_value_comparable(const AstModule* module, const AstTypeDecl* td);
bool rae_named_type_value_comparable(const AstModule* module, Str base);
bool rae_opt_is_struct_rep(const AstTypeRef* type);
const char* rae_opt_type_name(CFuncContext* ctx, const AstTypeRef* opt_type);

// -- Type emission --
bool emit_type_ref_as_c_type(CFuncContext* ctx, const AstTypeRef* type, FILE* out, bool skip_ptr);
void emit_type_info_as_c_type(CFuncContext* ctx, TypeInfo* t, FILE* out);
const char* c_effect_attribute(const AstFuncDecl* func);
bool emit_param_list(CFuncContext* ctx, const AstParam* params, FILE* out, bool is_extern);
void emit_param_c_type(CFuncContext* ctx, const AstParam* p, FILE* out, bool is_extern);

/* True iff a spawned call to `f` can run on a real OS thread in the
 * compiled backend: f is a non-generic, non-extern user function whose
 * every parameter is captured BY VALUE in the C ABI (scalar any-mode-but-
 * mod; enum plain/own/copy). Heap args, `mod`, and `view`-of-enum are
 * pointers/coercion-sensitive and fall back to the sequential path. */
bool c_spawn_threadable(CFuncContext* ctx, const AstFuncDecl* f);
/* True when a spawn of this function runs as a task on the scheduler's
 * worker pool (lib/core/Scheduler.rae) instead of a thread (c_backend.c) */
bool c_spawn_on_pool(CFuncContext* ctx, const AstDecl* callee_decl);
/* Calls to `blocking` externs from a task (c_blocking.c) */
void c_blocking_emit_helpers(CompilerContext* ctx, const AstModule* module, FILE* out);
bool c_blocking_find_call(const char* text, const char* symbol, size_t* start, size_t* end);
/* Spawns that lend views (c_lend.c) */
void c_lend_emit_helpers(CompilerContext* ctx, const AstModule* module, FILE* out);
bool c_lend_emit_spawn(CFuncContext* ctx, const AstExpr* spawn, FILE* out);
bool c_kept_spawn_open(CFuncContext* ctx, const AstExpr* spawn, FILE* out);
void c_lend_open_group(CFuncContext* ctx, bool lends, bool keeps, FILE* out);
void c_lend_close_group(CFuncContext* ctx, FILE* out);
void c_lend_wait_groups(CFuncContext* ctx, FILE* out, bool loop_exit);
/* Resumable twins (c_twin.c) */
void c_twins_plan(CompilerContext* ctx, const AstModule* module);
void c_twins_emit(CompilerContext* ctx, const AstModule* module, FILE* out);
void c_twins_free(CompilerContext* ctx);
bool c_twin_is(CompilerContext* ctx, const AstDecl* decl);
void c_twin_before_stmt(CFuncContext* ctx, const AstStmt* stmt, FILE* out);
void c_twin_after_stmt(CFuncContext* ctx);
bool c_twin_override_expr(CFuncContext* ctx, const AstExpr* expr, FILE* out);
/* The C spelling of local `name` read from its frame slot (twin_args_from_frame) */
bool c_twin_slot_ref(CFuncContext* ctx, Str name, Str* out);
/* The mangled C name of a lib/core function, NULL without the prelude */
const char* core_function_mangled(CompilerContext* ctx, const char* name);
/* True when a non-view/mod param type is a heap aggregate (List/Map instance
 * or non-generic non-c_struct heap user struct) with a guaranteed
 * rae_deep_copy_<T> helper, so the spawn site can deep-copy it for a worker. */
bool c_spawn_arg_deepcopy_aggregate(CFuncContext* ctx, const AstTypeRef* type);
const char* c_return_type(CFuncContext* ctx, const AstFuncDecl* func);
bool emit_string_literal(FILE* out, Str literal);
bool emit_auto_init(CFuncContext* ctx, const AstTypeRef* type, FILE* out);
void emit_field_default(CFuncContext* ctx, const AstTypeField* field, const AstTypeRef* field_tr, FILE* out);
bool struct_has_field_defaults(CFuncContext* ctx, const AstDecl* decl, int depth);
bool emit_struct_auto_init(CFuncContext* ctx, const AstDecl* decl, const AstTypeRef* tr, FILE* out);
bool emit_type_recursive(CompilerContext* ctx, const AstModule* m, const AstTypeRef* type, FILE* out, EmittedTypeList* emitted, EmittedTypeList* visiting);

// -- Decl/spec registry --
void register_decl(CompilerContext* ctx, const AstDecl* decl);
#include "c_decl_index.h"
void collect_decls_from_module(CompilerContext* ctx, const AstModule* module);
bool type_refs_equal(const AstTypeRef* a, const AstTypeRef* b);
bool is_concrete_type(const CompilerContext* ctx, const AstTypeRef* type);

// -- Expression / statement / call emission entry points --
bool emit_expr(CFuncContext* ctx, const AstExpr* expr, FILE* out, int parent_prec, bool is_lvalue, bool suppress_deref);
bool emit_stmt(CFuncContext* ctx, const AstStmt* stmt, FILE* out);
bool emit_call_expr(CFuncContext* ctx, const AstExpr* expr, FILE* out);
void emit_opt_unbox_suffix(CFuncContext* ctx, const AstFuncDecl* fd, const AstTypeRef* call_concrete, FILE* out);

// -- Defer --
bool c_local_is_defer(const CFuncContext* ctx, size_t local);
bool c_defer_mentions(const CFuncContext* ctx, Str name);

// -- Scope-exit dealloc (Stage 2; see docs/scope-exit-dealloc.md) --
// Emit `drop()` calls for heap-owning lets in [first_let_index, local_count).
// Anything before first_let_index is a parameter (owned by the caller) and
// must be skipped.
bool emit_implicit_drops_for_body(CFuncContext* ctx, FILE* out,
                                  size_t first_let_index);
// Stage C: emit cascade drops for `own T` parameters in [0, first_let_index).
// Move-tracking skips drops for params that were returned or transferred.
bool emit_implicit_drops_for_own_params(CFuncContext* ctx, FILE* out,
                                        size_t first_let_index);
// Box a value into an `opt T` (a RaeAny). Shared by the return path and the
// struct-literal field path -- an optional FIELD needs the same boxing an
// optional return does.
void emit_optional_boxed_expr(CFuncContext* ctx, const AstTypeRef* opt_type,
                              const AstExpr* value, FILE* out);

// Ownership classifiers (is_drop_target_type, type_owns_heap_storage,
// type_needs_cascade_drop, type_needs_deep_copy) moved to
// ownership.h so both backends can share them. c_backend.h already
// pulls in ownership.h transitively.
// Find the `drop` overload whose receiver-base matches `container_base`.
const AstFuncDecl* find_drop_overload_for(CFuncContext* ctx, Str container_base);
// Move tracking helpers (Stage 3 of docs/ownership-model.md).
void mark_local_moved_by_name(CFuncContext* ctx, Str name);
void c_forget_rejected_moves(CFuncContext* ctx);
bool rest_moves_name_conditionally(const AstStmt* rest, Str name);
void declare_param_live_flags(CFuncContext* ctx, const AstBlock* body, FILE* out);
int local_index_by_name(const CFuncContext* ctx, Str name);
bool expr_may_pool(CFuncContext* ctx, const AstExpr* e);

// c_names.c: Rae identifiers spelled like a C keyword / macro / libc function.
// c_struct_shapes.c: the user structs that get generated helpers — every
// non-generic one and every concrete generic instantiation, fields substituted.
typedef struct {
  const char* mangled;   // the C type name, e.g. rae_Pair_rae_String
  AstTypeDecl decl;      // name + concrete fields (only these two are set)
} StructShape;
size_t collect_struct_shapes(CompilerContext* ctx, StructShape** out_shapes);
const AstDecl* generic_struct_template(CompilerContext* ctx, const AstTypeRef* type);
/* c_array_helpers.c */
typedef struct { const TypeInfo** infos; size_t count; size_t cap; } CArrayHelpers;
bool c_has_deep_copy_helper(CFuncContext* ctx, const AstTypeRef* type);
bool c_is_array_type(const AstTypeRef* type);
void c_unwrap_array_payload(AstTypeRef* payload);
void c_collect_array_helpers(CompilerContext* ctx, const AstModule* module, CArrayHelpers* arrays, bool owning);
void c_emit_array_value_declarations(CompilerContext* ctx, const CArrayHelpers* arrays, FILE* out);
void c_emit_array_values(CompilerContext* ctx, const AstModule* module, const CArrayHelpers* arrays, FILE* out);
void c_emit_array_drop_declarations(CompilerContext* ctx, const CArrayHelpers* arrays, FILE* out);
void c_emit_array_drops(CompilerContext* ctx, const AstModule* module, const CArrayHelpers* arrays, FILE* out);
void c_emit_array_copy_declarations(CompilerContext* ctx, const CArrayHelpers* arrays, FILE* out);
void c_emit_array_copies(CompilerContext* ctx, const AstModule* module, const CArrayHelpers* arrays, FILE* out);
/* c_any.c */
bool expr_is_raw_slot_read(const AstExpr* e);
const AstTypeRef* c_raw_slot_type(CFuncContext* ctx, const AstExpr* read);
bool c_is_any(const AstTypeRef* type);
typedef enum { ANY_BORROWED, ANY_OWNED, ANY_TAKEN } AnyMode;
void c_emit_any(CFuncContext* ctx, const AstExpr* value, AnyMode mode, FILE* out);
void c_emit_any_reference(CFuncContext* ctx, const AstExpr* value, FILE* out);
/* c_results.c */
bool c_has_several_results(const AstFuncDecl* func);
const char* c_results_type_name(CFuncContext* ctx, const AstFuncDecl* func);
void c_results_reset(void);
void c_emit_results_type(CFuncContext* ctx, const AstFuncDecl* func, FILE* out);
void c_emit_results_types(CompilerContext* ctx, const AstModule* module, FILE* out);
bool c_emit_ret_results(CFuncContext* ctx, const AstStmt* stmt, FILE* out);
void c_register_destructured_locals(CFuncContext* ctx, const AstStmt* stmt, FILE* out);
int c_stmt_ident_refs(const AstStmt* stmt, Str name);
void c_declare_live_flag(CFuncContext* ctx, Str name, const AstStmt* rest, FILE* out);
void c_emit_destructure(CFuncContext* ctx, const AstStmt* stmt, FILE* out);
bool c_emit_any_equality(CFuncContext* ctx, const AstExpr* expr, FILE* out);
/* c_discard.c */
bool c_method_makes_its_result(CFuncContext* ctx, const AstExpr* call);
int c_discard_temp(CFuncContext* ctx, const AstFuncDecl* fd, const AstTypeRef* concrete);
int c_discard_builtin_temp(CFuncContext* ctx, const AstExpr* expr);
/* c_task_result.c */
bool c_task_result_owns(CFuncContext* ctx, const AstTypeRef* type);
void c_emit_task_new(CFuncContext* ctx, const TypeInfo* result, const AstFuncDecl* callee, FILE* out);
void c_emit_task_drops(CompilerContext* ctx, const AstModule* module, FILE* out);
/* c_map_helpers.c */
bool c_is_map_type(CompilerContext* ctx, const AstTypeRef* type);
bool c_has_generic_value_helpers(CompilerContext* ctx, const AstTypeRef* type);
void emit_map_helper_declarations(CompilerContext* ctx, FILE* out);
void emit_map_helper_definitions(CompilerContext* ctx, const AstModule* module, FILE* out);
bool earlier_same_named_type(CompilerContext* ctx, size_t idx, Str name);

bool c_reserved_name(Str name);
Str rae_source_name(Str name);  // the Rae spelling of a renamed identifier
void c_rename_reserved_names(CompilerContext* ctx);

// c_hidden_names.c: a local that hides an outer one has a C name of its own.
void c_rename_hidden_names(CompilerContext* ctx, AstFuncDecl* func);
Str rae_shown_name(Str name);  // the name as it was written
void c_restore_names_in_literals(const char* src, size_t len, FILE* out);
void mark_expr_moved_if_local(CFuncContext* ctx, const AstExpr* expr);

// -- Discovery pass --
void collect_type_refs_module(CompilerContext* ctx);
/* Build progress: the window of the emit phase the next discovery run reports
 * into (progress.h). */
void discovery_progress_window(double lo, double hi);
void discover_specializations_expr(CFuncContext* ctx, const AstExpr* expr);
void discover_specializations_stmt(CFuncContext* ctx, const AstStmt* stmt);
void discover_specializations_module(CompilerContext* ctx, const AstModule* module);

// -- Function emission (called from the orchestrator) --
bool emit_function(CompilerContext* compiler_ctx, const AstModule* module, const AstFuncDecl* func, FILE* out);
bool emit_specialized_function(CompilerContext* ctx, const AstModule* m, const AstFuncDecl* f, const AstTypeRef* args, FILE* out);

/* c_expr.c: the element type of a List whose element owns no heap, or NULL */
const AstTypeRef* c_list_plain_element(CFuncContext* ctx, const AstTypeRef* list_type);
/* c_loop_versioning.c (bounds-check elimination in counted loops) */
bool c_loop_version_emit(CFuncContext* ctx, const AstStmt* stmt, FILE* out,
                         void (*emit_for)(CFuncContext*, const AstStmt*, FILE*));
const char* c_loop_version_fast_data(CFuncContext* ctx, const AstExpr* access);

/* RAE_CHECK_INSTANCES=1: sema's instances against the backend's (c_instance_check.c) */
bool c_instances_wanted(void);
size_t c_register_sema_instances(CompilerContext* ctx);
size_t c_check_instances(CompilerContext* ctx, const char* c_path);
bool c_instances_strict(void);

/* Rae line numbers in the C (c_lines.c) */
void c_line_function(CompilerContext* ctx, const AstFuncDecl* f, FILE* out);
bool c_line_stmt_wanted(CFuncContext* ctx, const AstStmt* stmt);
void c_line_stmt(CFuncContext* ctx, const AstStmt* stmt, FILE* out);
/* The emitted C (`text`, taken over) into `out_path`, with the C file's own #line directives in a
 * dev build; kept for c_output_text. False when the file cannot be written. */
bool c_output_finish(CompilerContext* ctx, const char* out_path, char* text, size_t length);

#endif /* C_BACKEND_INTERNAL_H */
