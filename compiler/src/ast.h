/* ast.h - Rae abstract syntax tree definitions */

#ifndef AST_H
#define AST_H

#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>

#include "arena.h"
#include "str.h"
#include "lexer.h"
#include "type.h"

typedef struct AstDecl AstDecl;
typedef struct AstBlock AstBlock;
typedef struct AstStmt AstStmt;
typedef struct AstExpr AstExpr;
typedef struct AstTypeRef AstTypeRef;
typedef struct AstImport AstImport;
typedef struct AstModule AstModule;
typedef struct AstMatchArm AstMatchArm;

typedef struct AstIdentifierPart {
  Str text;
  struct AstIdentifierPart* next;
} AstIdentifierPart;

typedef struct AstTypeRef {
  AstIdentifierPart* parts;
  TypeInfo* resolved_type;
  bool is_opt;
  bool is_view;
  bool is_mod;
  bool is_val;
  bool is_own; // Ownership-transfer parameter mode — see docs/ownership-model.md
  /* `view T` / `mod T` of a type parameter bound to an optional, written out (an
   * instance's clone): a reference to the optional itself, a pointer to its box,
   * read as the optional. Not an optional reference (`opt view X`, a pointer that
   * may be null), which has the same is_opt and is_view. Set by substitute_type_ref
   * and the cloner. */
  bool is_optional_box;
  bool is_copy; // Independent owned copy. Stage A is annotation-only — codegen treats it identically to bare T. Stages B/C/D will make this the canonical "callee gets a fresh owned value" parameter mode.
  size_t line;
  size_t column;
  struct AstTypeRef* generic_args; // Head of a linked list of AstTypeRef for generic arguments
  struct AstTypeRef* next; // For linking AstTypeRef nodes in a list (e.g., generic_args list)
  /* `Module.Type`: the module the type is reached through (an `import`ed or
   * `open`ed module's last name, or its `as` alias); {0} for a bare type.
   * Resolved and cleared before sema (type_names.c). */
  Str qualifier;
  /* #37133245: the file whose package decides which types this ref may name,
   * when it is not the file being analyzed. A fields() loop copies a field's
   * type out of the caller's struct into a generic's body (another package);
   * the copy still names what the struct's own file could name. NULL: the
   * file being analyzed. */
  const char* resolve_origin;

  /* A compile-time VALUE generic argument — the `cap: 16` in
   * `Array(Float, cap: 16)`. Rae's rule is that type arguments are positional
   * and value arguments are named, so a value argument always carries its
   * keyword. When this is set, `parts` is empty and `value_expr` holds a
   * const-expression that sema folds to an Int.
   * See docs/value-aggregates-and-ownership.md §1.2. */
  bool is_value_arg;
  Str value_name;
  AstExpr* value_expr;
  /* The const-folded value, stamped by sema once the expression is
   * evaluated. Held on the node so it survives clone/substitute — those
   * copy the struct wholesale — and so the mangler never has to re-fold
   * (which it could not do for a `const` identifier anyway). */
  int64_t value_folded;
  bool value_is_folded;
} AstTypeRef;


typedef struct AstProperty {
  Str name;
  struct AstProperty* next;
} AstProperty;

typedef struct AstParam {
  Str name;
  AstTypeRef* type;
  /* `name: view Bool = false`: what a call that leaves the parameter out passes
   * (docs/default-parameters.md); sema writes it into such a call */
  AstExpr* default_value;
  struct AstParam* next;
} AstParam;

typedef struct AstReturnItem {
  bool has_name;
  Str name;
  AstTypeRef* type;
  struct AstReturnItem* next;
} AstReturnItem;

typedef struct AstTypeField {
  Str name;
  AstTypeRef* type;
  AstExpr* default_value;
  struct AstTypeField* next;
  size_t line;    /* where the field's name is written (0 for a synthesised field) */
  size_t column;
} AstTypeField;

typedef struct AstCallArg {
  Str name;
  AstExpr* value;
  struct AstCallArg* next;
  /* Set by sema when this argument MOVES a caller local into an `own T`
   * parameter of a heap-owning type (docs/ownership-model.md): the lifecycle
   * pass then reports any later use of that local as use after move. */
  bool moves_local;
} AstCallArg;

typedef struct AstObjectField {
  Str name;
  AstExpr* value;
  struct AstObjectField* next;
} AstObjectField;

/* One binding of `let quotient: Int = quotient, var rest: Int = remainder = divide(...)`:
 * a local with its written type, and the label of the callee's result it takes */
typedef struct AstDestructureBinding {
  Str local_name;
  AstTypeRef* type;
  bool is_var;
  Str return_label;
  size_t line;
  size_t column;
  struct AstDestructureBinding* next;
} AstDestructureBinding;

typedef enum {
  AST_BIN_ADD,
  AST_BIN_SUB,
  AST_BIN_MUL,
  AST_BIN_DIV,
  AST_BIN_MOD,
  AST_BIN_LT,
  AST_BIN_GT,
  AST_BIN_LE,
  AST_BIN_GE,
  AST_BIN_IS,
  AST_BIN_NEQ, // `is not` (and reserved for `!=` if added later)
  AST_BIN_AND,
  AST_BIN_OR,
  // Bitwise ops on Int (Erlang-style words bitand/bitor/bitxor/shl/shr). Kept AFTER
  // AST_BIN_OR so the `AST_BIN_LT..AST_BIN_OR` "produces Bool" range stays
  // valid — these produce Int. See project bitwise-operators design.
  AST_BIN_BITAND,
  AST_BIN_BITOR,
  AST_BIN_BITXOR,
  AST_BIN_SHL,
  AST_BIN_SHR
} AstBinaryOp;

typedef enum {
  AST_UNARY_NEG,
  AST_UNARY_NOT,
  AST_UNARY_SPAWN,
  AST_UNARY_PRE_INC,
  AST_UNARY_PRE_DEC,
  AST_UNARY_POST_INC,
  AST_UNARY_POST_DEC,
  AST_UNARY_VIEW,
  AST_UNARY_MOD,
  AST_UNARY_BITNOT   // bitwise NOT on Int (`bitnot x`)
} AstUnaryOp;

typedef enum {
  AST_EXPR_IDENT,
  AST_EXPR_INTEGER,
  AST_EXPR_FLOAT,
  AST_EXPR_STRING,
  AST_EXPR_CHAR,
  AST_EXPR_BOOL,
  AST_EXPR_NONE,
  AST_EXPR_BINARY,
  AST_EXPR_UNARY,
  AST_EXPR_CAST,  // `value as Type` — explicit numeric conversion
  AST_EXPR_CALL,
  AST_EXPR_MEMBER,
  AST_EXPR_OBJECT, // This now maps to AstObjectLiteral
  AST_EXPR_MATCH,
  AST_EXPR_LIST,
  AST_EXPR_INDEX,
  AST_EXPR_METHOD_CALL,
  AST_EXPR_COLLECTION_LITERAL,
  AST_EXPR_INTERP,
  AST_EXPR_BOX,
  AST_EXPR_UNBOX,
  AST_EXPR_OWN
} AstExprKind;

typedef struct AstInterpPart {
  AstExpr* value; // STRING or any other expression
  struct AstInterpPart* next;
} AstInterpPart;

typedef struct AstExprList {
  AstExpr* value;
  struct AstExprList* next;
} AstExprList;

typedef struct AstCollectionElement {
  Str* key; // Null if it's a list element
  AstExpr* value;
  struct AstCollectionElement* next;
} AstCollectionElement;

typedef struct AstCollectionLiteral {
  AstTypeRef* type; // Optional type hint (e.g. List[Int])
  AstCollectionElement* elements;
  bool is_bracketed; // spelled `[a, b]` rather than `{ a, b }` (same meaning; the formatter keeps the spelling)
} AstCollectionLiteral;

// New struct definition (moved outside AstExpr)
typedef struct AstObjectLiteral {
  AstTypeRef* type; // Optional: The type of the object literal (e.g., "Point")
  AstObjectField* fields;
} AstObjectLiteral;

struct AstExpr {
  AstExprKind kind;
  TypeInfo* resolved_type; // The semantically analyzed type of this expression
  struct AstDecl* decl_link; // For identifiers/calls, points to the resolved declaration
  // A call of a generic function: the instance sema decided for it, from its
  // arguments (docs/generic-instances-design.md, step 4). The backend still
  // finds its own through decl_link and c_discovery.c until step 5.
  struct AstDecl* instance;
  bool is_builtin_sizeof;
  bool is_parenthesized; // wrapped in `( )` in source — suppresses the mixed-bitwise-operator parens requirement
  size_t line;
  size_t column;
  bool is_raw;
  // A float literal whose value is used as a `Float` (f32): sema marks it
  // (sema_mark_f32_literal) and the C backend writes it with an `f` suffix,
  // so `0.5 * x` is f32 arithmetic like `0.5f * x` in C. Unmarked literals
  // stay C doubles (Float64 contexts, and contexts sema cannot decide).
  bool is_f32_literal;
  // In an instance of a generic function: a type parameter written out as the
  // type it is there (`T.default()`, `enumName(T, ...)`), an identifier or a call
  // (`List(Int)`) that names a type (ast_clone.c)
  bool is_written_out;
  // `copy x`, which the parser writes as the call `Core.copyOf(value: x)` (one deep copy, the same
  // for every type); the formatter prints it back as `copy x`
  bool is_copy_expression;
  union {
    Str ident;
    Str integer;
    Str floating;
    Str string_lit;
    /* A char literal keeps BOTH its source spelling (for the formatter) and its
     * decoded code point (for the backends); they must not alias each other. */
    struct {
      Str char_lit;
      uint32_t char_value;
    };
    bool boolean;
    struct {
      AstExpr* lhs;
      AstExpr* rhs;
      AstBinaryOp op;
    } binary;
    struct {
      AstExpr* operand;
      AstUnaryOp op;
      /* A `spawn` inside a taskScope that lends a `view` of non-scalar
       * data to its task (docs/lightweight-spawn-design.md §14.2): sema
       * froze the lent places until the scope ends, and the scope waits for
       * the task */
      bool spawn_lends;
      // `spawn thread f(...)` (docs/realtime-language-design.md §6.6.1): this
      // spawn always starts its own OS thread, never a pool task
      bool spawn_thread;
      // A `spawn` written as a statement: nobody keeps its task, so the
      // taskScope it is in does, and joins it at its end (sema)
      bool spawn_kept;
      // `own x` of a local that owns heap (sema): x is gone after it
      bool moves_local;
    } unary;
    /* `value as Type`. Rae has NO implicit numeric conversions, so every
     * change of numeric representation is one of these nodes. */
    struct {
      AstExpr* operand;
      AstTypeRef* target;
    } cast;
    struct {
      AstExpr* callee;
      AstCallArg* args;
      AstTypeRef* generic_args;
    } call;
    struct {
      AstExpr* object;
      Str member;
    } member;
    AstObjectLiteral object_literal; // Updated to use the new struct
    struct {
      AstExpr* subject;
      AstMatchArm* arms;
    } match_expr;
    AstExprList* list;
    struct {
      AstExpr* target;
      AstExpr* index;
    } index;
    struct {
      AstExpr* object;
      Str method_name;
      AstCallArg* args;
      AstTypeRef* generic_args;
    } method_call;
    AstCollectionLiteral collection;
    struct {
      AstInterpPart* parts;
    } interp;
  } as;
};

typedef struct AstReturnArg {
  bool has_label;
  Str label;
  AstExpr* value;
  struct AstReturnArg* next;
} AstReturnArg;

typedef enum {
  AST_STMT_LET,
  AST_STMT_DESTRUCT,
  AST_STMT_EXPR,
  AST_STMT_RET,
  AST_STMT_IF,
  AST_STMT_LOOP,
  AST_STMT_MATCH,
  AST_STMT_ASSIGN,
  AST_STMT_DEFER,
  AST_STMT_UNSAFE,
  AST_STMT_BREAK,
  AST_STMT_CONTINUE,
  AST_STMT_WHEN   // compile-time `when` (docs/platform-conditional-code.md); resolved before sema
} AstStmtKind;

// One extra pattern in an or-pattern arm (`case A, B, C { }`). The first
// pattern lives in AstMatchCase.pattern; the 2nd..Nth chain here.
typedef struct AstCasePattern {
  AstExpr* expr;
  struct AstCasePattern* next;
} AstCasePattern;

typedef struct AstMatchCase {
  AstExpr* pattern;             // first pattern; NULL marks a `default` arm
  AstCasePattern* or_patterns;  // additional patterns for `case A, B, C`; NULL if single
  AstBlock* block;
  struct AstMatchCase* next;
} AstMatchCase;

typedef struct AstMatchArm {
  AstExpr* pattern;
  AstExpr* value;
  struct AstMatchArm* next;
} AstMatchArm;

// One visible binding of an ECS query loop (`loop let entity: EntityId,
// pos: mod Pos in query2(...)`, #807). The parser desugars the loop into a
// hoisted `let` + accessor bindings; this list keeps the SOURCE spelling so
// the formatter can print the sugar back (#916).
typedef struct AstQueryLoopBinding {
  Str name;
  AstTypeRef* type;
  struct AstQueryLoopBinding* next;
} AstQueryLoopBinding;

/* One branch of a compile-time `when` (docs/platform-conditional-code.md):
 * `when <condition> { … } else when … { … } else { … }`. A statement-level
 * `when` holds blocks, a declaration-level one holds declarations. Every
 * branch is parsed and formatted; the resolver (when_resolve.c) keeps the
 * selected one before sema, so sema and the backend never see the others. */
typedef struct AstWhenBranch {
  AstExpr* condition;            // NULL for the final `else`
  AstBlock* block;               // statement level
  struct AstDecl* decls;         // declaration level
  size_t line;
  size_t column;
  size_t end_line;               // the closing `}` (comments before it stay inside)
  struct AstWhenBranch* next;
} AstWhenBranch;

/* The removed `=>` binder (docs/binding-modes-design.md §1, 2026-10-20) */
#define ALIAS_ARROW_MESSAGE \
  "alias bindings use `=`: `let x: view T = place` (`rae format` rewrites `=>` to `=`)"

struct AstStmt {
  AstStmtKind kind;
  size_t line;
  size_t column;
  bool is_synthetic;  // parser-generated (query-loop desugaring); not source, the formatter skips it
  struct AstStmt* next;
  union {
    struct {
      Str name;
      AstTypeRef* type;
      bool is_bind;
      bool is_var;    // declared with `var` (mutable). let/const are immutable.
      bool is_const;  // declared with `const` (compile-time constant).
      // `var zero: T` with no value, cloned from a template: all zeros for every T
      // (List.copyAtDefault), as the template has it, not a struct's declared defaults
      bool zero_init;
      /* its type was written as a bare type parameter (`let x: T`), cloned from a
       * template: a raw slot read keeps the template's meaning (the slot's bits,
       * no pool take, its String still owned for a move out: List.pop) */
      bool type_was_parameter;
      AstExpr* value;
      // Where an alias binding was written with the removed `=>` (0: it was
      // not). Sema reports it; the parser accepts it so `rae format` can
      // still read an old file and rewrite it to `=`.
      size_t arrow_line;
      size_t arrow_column;
    } let_stmt;
    struct {
      AstDestructureBinding* bindings;
      AstExpr* call;
    } destruct_stmt;
    AstExpr* expr_stmt;
    struct {
      AstReturnArg* values;
    } ret_stmt;
    struct {
      AstExpr* condition;
      AstBlock* then_block;
      AstBlock* else_block;
      // `if let` (spec 4.2): the binding introduced before the condition is
      // evaluated. NULL for a plain `if`. The backend wraps the whole
      // statement in a C block so the name does not outlive the construct.
      AstStmt* binding;
      bool is_task_scope;  // spelled `taskScope { }` in source (desugared to `if true`)
      bool lends_views;    // a taskScope whose spawns borrow from outside it (spawn_lends)
      bool keeps_tasks;    // a taskScope with spawns written as statements (spawn_kept)
    } if_stmt;
    struct {
      AstStmt* init;
      AstExpr* condition;
      AstExpr* increment;
      AstBlock* body;
      bool is_range;
      bool is_parallel; // `parallelLoop` — data-parallel intent. Currently
                        // compiled as a sequential loop on both backends;
                        // real parallel execution lands with the C thread
                        // runtime. Disjointness/capture checks are future.
      bool is_main_loop;    // `mainLoop state { }` (docs/web-frame-loop.md): the
                            // program's frame loop, body runs once per frame
      Str main_loop_state;  // ... over this owned local of `main`
      // A counted loop whose step is `i += n` / `i -= n`: the variable it changes. `increment`
      // then holds the new value `i + n` / `i - n` (so passes that read the step see an
      // expression) and codegen emits `i = <increment>`; NULL for `++i` / `--i`.
      AstExpr* step_target;
      AstQueryLoopBinding* query_bindings;  // non-NULL: this loop was a query-loop sugar form
      AstExpr* query_iterable;              // ... iterating this query call (the hoisted value)
    } loop_stmt;
    struct {
      AstExpr* subject;
      AstMatchCase* cases;
      // `match let` (#11773361): the opt-unwrapping binding written before the
      // arms, exactly the `if let` grammar. NULL for a plain `match`, whose
      // subject is `subject` instead. Sema validates the arms (a `case none`
      // is REQUIRED here and forbidden on a plain match) and then rewrites the
      // statement into `if let <binding> { match <name> { value arms } } else
      // { <none arm> }`, so ownership, drop and exhaustiveness are the
      // existing ones. The formatter renders the SOURCE shape, so the rewrite
      // must stay in sema — it never runs for `rae format`.
      AstStmt* binding;
    } match_stmt;
    struct {
      AstExpr* target;
      AstExpr* value;
      bool is_bind;
      // `x += e` / `x -= e`: '+' or '-' (0 for `=`). The parser stores it as `x = x + e`
      // (value is that sum, its left side a copy of the target), so every pass sees a plain
      // assignment; the formatter prints the compound form back.
      char compound;
    } assign_stmt;
    struct {
      AstBlock* block;
    } defer_stmt;
    struct {
      AstBlock* block;
    } unsafe_stmt;
    struct {
      AstWhenBranch* branches;
    } when_stmt;
  } as;
};

struct AstBlock {
  AstStmt* first;
  size_t end_line;  // line of the closing `}` (0 when synthesised); the formatter keeps trailing comments inside
};

typedef enum {
  AST_DECL_TYPE,
  AST_DECL_FUNC,
  AST_DECL_ENUM,
  AST_DECL_GLOBAL_LET,
  AST_DECL_ALIAS,  // `alias Name = Type` — a transparent type alias (#647).
  AST_DECL_WHEN,   // compile-time `when` around declarations; resolved before sema
  AST_DECL_CHEADER // `cheader "x.h"` inside a `when` branch: the selected one joins the program's headers
} AstDeclKind;

typedef struct AstEnumMember {
  Str name;
  size_t line; /* source line of the member name (the formatter places comments by it) */
  struct AstEnumMember* next;
} AstEnumMember;

typedef struct {
  Str name;
  AstEnumMember* members;
  size_t end_line; /* source line of the closing brace */
} AstEnumDecl;

typedef struct {
  Str name;
  AstProperty* properties;
  AstIdentifierPart* generic_params; // Linked list of type parameter names (e.g. T, K, V)
  AstTypeRef* specialization_args; // Concrete types used
  struct AstDecl* generic_template; // Link back
  AstTypeField* fields;
} AstTypeDecl;

typedef struct {
  Str name;
  AstParam* params;
  AstIdentifierPart* generic_params; // Linked list of type parameter names (e.g. T, K, V)
  AstTypeRef* specialization_args; // Concrete types used
  struct AstDecl* generic_template; // Link back
  AstProperty* properties;
  AstReturnItem* returns;
  bool labels_in_c_name; // another of the module differs only in its parameter names
  bool is_extern;
  bool is_unsafe;
  bool extern_before_func;
  bool invalid_unsafe_extern_order;
  bool is_blocking;  // `blocking unsafe extern`: a C call that may wait long (lightweight-spawn-design §4.4)
  // `realtime`: it and everything it reaches neither allocate, free, lock nor
  // wait; `noAlloc`: neither allocate nor free (docs/realtime-language-design.md
  // §3). Checked by realtime_check.c; on an extern, a promise about the C.
  bool is_realtime;
  bool is_no_alloc;
  // `mainThread`: call it only on the thread that runs `main` (window, input,
  // UIKit; docs/realtime-language-design.md §4.3). On an extern a promise about
  // the C; on a Rae function a checked one. realtime_check.c refuses a spawned
  // function, a parallelLoop body, a realtime function or a cExport function
  // not marked mainThread that reaches one.
  bool is_main_thread;
  // An instance of a generic function analyzed where it was made (sema.c
  // sema_analyze_instance): the loop over the module's declarations skips it
  bool is_analyzed_instance;
  // `cExport("cName")`: C may call this Rae function by that name, from any
  // thread (docs/realtime-language-design.md §6.1). The backend writes a
  // non-static C function of that name that calls it; its parameters and
  // result are C values (numbers, Bool, Ptr, Buffer), checked by the parser.
  const char* c_export_symbol;
  size_t c_export_line;
  bool header_left_out;      // its module's `cheader` was in a `when` branch this build left out: nothing declares extern_symbol, so the C backend does
  const char* extern_symbol; // Explicit C ABI symbol from `extern("name")` (general FFI, #497). When set, the mangler binds this extern to exactly this C symbol — no rae_ext_ prefix, no shim. NULL = default mangling.
  const char* module_name; // Logical module (mirrors AstDecl.module_name); used by the mangler for namespace-qualified extern C symbols. NULL for entry/project.
  const char* origin_file; // Source file (mirrors AstDecl.origin_file); lets the mangler restrict namespace-qualified externs to stdlib (lib/) and not project FFI.
  AstBlock* body;
} AstFuncDecl;

struct AstDecl {
  AstDeclKind kind;
  TypeInfo* resolved_type; // The type this declaration represents (e.g. for functions, the func type)
  size_t line;
  size_t column;
  const char* origin_file; // Source file the decl was parsed from (preserved through module merge + specialization). NULL until set.
  const char* module_name; // Logical module this decl came from (e.g. "math", "filesystem"); set at merge. Used for namespace-qualified access (docs/module-namespacing.md). NULL for the entry/project module.
  bool unsafe_checks_enabled; // Temporary #868 migration: source file adopted the unsafe boundary.
  AstDecl* next;
  union {
    AstTypeDecl type_decl;
    AstFuncDecl func_decl;
    AstEnumDecl enum_decl;
    struct {
      Str name;
      AstTypeRef* type;
      bool is_bind;
      bool is_var;    // module-level `var` (mutable)
      bool is_const;  // module-level `const` (compile-time constant)
      AstExpr* value;
    } let_decl;
    struct {
      Str name;            // the alias name, e.g. `Size`
      AstTypeRef* target;  // the aliased type, e.g. `Vec2`
    } alias_decl;
    struct {
      AstWhenBranch* branches;
    } when_decl;
    struct {
      Str path;
    } cheader_decl;
  } as;
};

struct AstImport {
  bool is_export;
  bool is_open;     // `open module` — also opens the namespace into bare scope (docs/module-namespacing.md)
  Str path;
  Str alias;        // `import/open module as alias` — explicit namespace rename; {0} if none
  struct AstModule* module;
  size_t line;
  size_t column;
  AstImport* next;
};

// A C header a binding module needs (`cheader "webgpu/webgpu.h"`), so its
// c_struct types and extern("symbol") functions resolve against real C
// declarations. General FFI (#497): library-agnostic, emitted as an #include
// in the C output. Not a WebGPU special-case.
typedef struct AstCHeader {
  Str path;
  struct AstCHeader* next;
} AstCHeader;

struct AstModule {
  const char* file_path;
  AstImport* imports;
  AstCHeader* c_headers;
  AstDecl* decls;
  Token* comments;
  size_t comment_count;
  bool had_error;
  // #787: a bare `export` directive at file top means "this file's decls belong to
  // the folder-package's same-named MAIN module" — their module_name is retargeted
  // to `pkg/MainModule` at merge, so importing/opening the main module exposes them.
  bool export_to_main;
};

struct StringInterner;
struct DiagState;
struct SymbolTable;
struct InstantiationStack;

typedef struct {
  Str name;
  Str* param_types; // All parameter types for dispatch
  struct CodeSegment* segment;
  uint32_t offset;
  uint32_t param_count;
  uint32_t* patches;
  size_t patch_count;
  size_t patch_capacity;
  bool is_extern;
  bool returns_ref;
  Str return_type;
} FunctionEntry;

typedef struct {
  FunctionEntry* entries;
  size_t count;
  size_t capacity;
} FunctionTable;

typedef struct {
  Str name;
  Str* field_names;
  const struct AstTypeRef** field_types;
  const struct AstExpr** field_defaults;
  size_t field_count;
} TypeEntry;

typedef struct {
  TypeEntry* entries;
  size_t count;
  size_t capacity;
} TypeTable;

typedef struct {
  Str type_name; // e.g., "List", "Array"
  Str method_name; // e.g., "add", "len"
  Str actual_function_name; // e.g., "rae_list_add", "rae_list_len"
} MethodEntry;

typedef struct {
  MethodEntry* entries;
  size_t count;
  size_t capacity;
} MethodTable;

typedef struct {
  Str name;
  Str* members;
  size_t member_count;
} EnumEntry;

typedef struct {
  EnumEntry* entries;
  size_t count;
  size_t capacity;
} EnumTable;

typedef struct FunctionSpecialization {
    const AstFuncDecl* decl;
    const AstTypeRef* concrete_args;
} FunctionSpecialization;

typedef struct CompilerContext {
    Arena* ast_arena;
    Arena* backend_arena;
    struct StringInterner* interner;
    struct DiagState* diags;
    struct SymbolTable* symbols;
    struct TypeRegistry* type_registry;
    struct InstantiationStack* instantiation_stack;

    // Unified tables (formerly in BytecodeCompiler)
    FunctionTable functions;
    TypeTable types;
    MethodTable methods;
    EnumTable enums;
    
    // Project-wide AST state (formerly static globals in c_backend.c)
    const AstDecl** all_decls;
    size_t all_decl_count;
    size_t all_decl_cap;
    
    const AstTypeRef** generic_types;
    size_t generic_type_count;
    size_t generic_type_cap;

    // #960: `opt E` types demanded by enumFromName(E, name:) calls, collected
    // by discovery so the opt struct is emitted even when no signature or
    // field spells `opt E` (register_generic_type skips scalar-based refs).
    const AstTypeRef** demanded_opt_types;
    size_t demanded_opt_type_count;
    size_t demanded_opt_type_cap;
    // The struct types a toBinary / fromBinary call uses, collected by
    // discovery; c_binary.c emits their encoders (docs/wasm-interfaces.md §2).
    const AstTypeRef** binary_types;
    unsigned char* binary_type_uses;  // 1 = toBinary, 2 = fromBinary
    size_t binary_type_count;
    size_t binary_type_cap;
    const AstTypeRef** emitted_generic_types;
    size_t emitted_generic_type_count;
    size_t emitted_generic_type_cap;

    FunctionSpecialization* specialized_funcs;
    size_t specialized_func_count;
    size_t specialized_func_cap;
    /* `#line N "file.rae"` in the C (c_lines.c): dev and --sanitize builds, --line-directives */
    bool line_directives;
    /* The instances a spawn targets (sema_spawn_generic_call): each gets a spawn thunk */
    const struct AstDecl** spawned_instances;
    size_t spawned_instance_count;
    size_t spawned_instance_cap;

    const char** emitted_method_names;
    size_t emitted_method_count;
    size_t emitted_method_cap;

    struct AstModule* current_module;

    // Sema: expected type for return-type generic inference
    const AstTypeRef* sema_expected_type;

    // `shader(files: [...])` (shader_compose.h): where parts resolve from,
    // and every part file the program's shaders were composed of — `rae
    // watch` treats them as build inputs.
    const char* project_root;
    const char* stdlib_dir;
    const char** shader_parts;
    size_t shader_part_count;
    size_t shader_part_cap;
    bool shader_validation_warned;

    // parallelLoop bodies (c_stmt.c emit_parallel_loop): each is outlined
    // into its own C function, written here while the enclosing function's
    // body is emitted and flushed right after that function's closing brace.
    FILE* parallel_thunks;
    char* parallel_thunks_buf;
    size_t parallel_thunks_len;
    int parallel_thunk_counter;

    // The may-wait graph (may_wait.h) the C backend asks which spawns run as
    // lightweight tasks on the scheduler; built after discovery, NULL before.
    struct WaitGraph* wait_graph;
    // The resumable twins (c_twin.c): which may-wait functions get a frame
    // and a step function; built with the wait graph.
    struct TwinPlan* twin_plan;
} CompilerContext;

void compiler_init(CompilerContext* ctx, Arena* ast_arena);
void compiler_free(CompilerContext* ctx);

void ast_dump_module(const AstModule* module, FILE* out);

#endif /* AST_H */
