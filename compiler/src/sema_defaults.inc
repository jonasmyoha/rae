/* sema_defaults.inc - default parameter values (docs/default-parameters.md), part of sema.c.
 *
 * `func load(prefix: view String, facesOnly: view Bool = false)`: a call may leave out a
 * parameter that has a default, and the arguments it gives stay in the parameters' order.
 * Sema writes each left-out default into the call's argument list before the call is resolved,
 * so the resolvers, the generic instances and the C backend only ever see full calls.
 *
 * A default is a compile-time value: a literal, `none`, an enum case, a constant, arithmetic on
 * them, or a struct or list literal of them. Before any body is checked, every default is
 * rewritten into a form without names (a constant becomes its value), so it means the same at
 * every call, whatever that call's scope holds. */

/* Does the default name one of `generics` (`T.default()`, also inside a struct or list literal)? */
static bool sema_default_names_type(const AstExpr* e, const AstIdentifierPart* generics) {
    if (!e || !generics) return false;
    switch (e->kind) {
        case AST_EXPR_METHOD_CALL: {
            const AstExpr* object = e->as.method_call.object;
            if (!object || object->kind != AST_EXPR_IDENT || e->as.method_call.args
                || !str_eq_cstr(e->as.method_call.method_name, "default"))
                return false;
            for (const AstIdentifierPart* gp = generics; gp; gp = gp->next)
                if (str_eq(gp->text, object->as.ident)) return true;
            return false;
        }
        case AST_EXPR_OBJECT:
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next)
                if (sema_default_names_type(f->value, generics)) return true;
            return false;
        case AST_EXPR_COLLECTION_LITERAL:
            for (const AstCollectionElement* c = e->as.collection.elements; c; c = c->next)
                if (sema_default_names_type(c->value, generics)) return true;
            return false;
        default:
            return false;
    }
}

/* The default, folded: the constants it names replaced by their values. NULL (with an error
 * already reported) when it is not a compile-time value. */
static AstExpr* sema_default_fold(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                  const AstIdentifierPart* generics, const AstExpr* e, int depth) {
    if (!e || depth > 32) return NULL;
    AstExpr* copy = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
    *copy = *e;
    switch (e->kind) {
        case AST_EXPR_INTEGER: case AST_EXPR_FLOAT: case AST_EXPR_STRING: case AST_EXPR_CHAR:
        case AST_EXPR_BOOL: case AST_EXPR_NONE:
            return copy;
        case AST_EXPR_IDENT: {
            Symbol* s = sema_resolve_bare_global(symbols, e->as.ident, s_current_decl_origin, NULL, 0, 0);
            if (!s) s = symbol_table_lookup(symbols, e->as.ident);
            if (!s || !s->decl || s->decl->kind != AST_DECL_GLOBAL_LET || !s->decl->as.let_decl.is_const)
                return NULL;
            return sema_default_fold(ctx, module, symbols, generics, s->decl->as.let_decl.value, depth + 1);
        }
        case AST_EXPR_MEMBER: {
            const AstExpr* object = e->as.member.object;
            if (!object || object->kind != AST_EXPR_IDENT) return NULL;
            Symbol* type_sym = symbol_table_lookup(symbols, object->as.ident);
            if (type_sym && type_sym->decl && type_sym->decl->kind == AST_DECL_ENUM) {
                for (AstEnumMember* m = type_sym->decl->as.enum_decl.members; m; m = m->next)
                    if (str_eq(m->name, e->as.member.member)) return copy;
                return NULL;
            }
            AstDecl* global = sema_find_module_global(module, object->as.ident, e->as.member.member);
            if (!global || global->kind != AST_DECL_GLOBAL_LET || !global->as.let_decl.is_const) return NULL;
            return sema_default_fold(ctx, module, symbols, generics, global->as.let_decl.value, depth + 1);
        }
        case AST_EXPR_UNARY:
        case AST_EXPR_BINARY: {
            if (e->kind == AST_EXPR_UNARY) {
                if (e->as.unary.op != AST_UNARY_NEG && e->as.unary.op != AST_UNARY_NOT) return NULL;
                copy->as.unary.operand = sema_default_fold(ctx, module, symbols, generics, e->as.unary.operand, depth + 1);
                if (!copy->as.unary.operand) return NULL;
            } else {
                copy->as.binary.lhs = sema_default_fold(ctx, module, symbols, generics, e->as.binary.lhs, depth + 1);
                copy->as.binary.rhs = sema_default_fold(ctx, module, symbols, generics, e->as.binary.rhs, depth + 1);
                if (!copy->as.binary.lhs || !copy->as.binary.rhs) return NULL;
            }
            ConstResult r = const_eval(symbols, copy);
            if (!r.ok) return NULL;
            /* `-1` stays the literal it was written as */
            if (e->kind == AST_EXPR_UNARY && e->as.unary.op == AST_UNARY_NEG && r.numeric
                && (copy->as.unary.operand->kind == AST_EXPR_INTEGER || copy->as.unary.operand->kind == AST_EXPR_FLOAT))
                return copy;
            if (!r.numeric && !r.is_bool) return copy;
            sema_fold_const_literal(ctx, symbols, copy, r);
            return copy;
        }
        case AST_EXPR_OBJECT: {
            AstObjectField* head = NULL;
            AstObjectField** tail = &head;
            for (const AstObjectField* f = e->as.object_literal.fields; f; f = f->next) {
                AstObjectField* field = arena_alloc(ctx->ast_arena, sizeof(AstObjectField));
                *field = *f;
                field->value = sema_default_fold(ctx, module, symbols, generics, f->value, depth + 1);
                if (!field->value) return NULL;
                field->next = NULL;
                *tail = field;
                tail = &field->next;
            }
            copy->as.object_literal.fields = head;
            return copy;
        }
        case AST_EXPR_COLLECTION_LITERAL: {
            AstCollectionElement* head = NULL;
            AstCollectionElement** tail = &head;
            for (const AstCollectionElement* c = e->as.collection.elements; c; c = c->next) {
                AstCollectionElement* element = arena_alloc(ctx->ast_arena, sizeof(AstCollectionElement));
                *element = *c;
                element->value = sema_default_fold(ctx, module, symbols, generics, c->value, depth + 1);
                if (!element->value) return NULL;
                element->next = NULL;
                *tail = element;
                tail = &element->next;
            }
            copy->as.collection.elements = head;
            return copy;
        }
        case AST_EXPR_METHOD_CALL:
            /* `T.default()` of the function's type parameter: written out per call (sema_fill_defaults) */
            if (sema_default_names_type(e, generics)) return copy;
            return NULL;
        default:
            return NULL;
    }
}

/* Two folded defaults that are the same value (the same spelling of it) */
static bool sema_default_equal(const AstExpr* a, const AstExpr* b) {
    if (!a || !b) return a == b;
    if (a == b) return true;
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case AST_EXPR_INTEGER: return str_eq(a->as.integer, b->as.integer);
        case AST_EXPR_FLOAT: return str_eq(a->as.floating, b->as.floating);
        case AST_EXPR_STRING: return str_eq(a->as.string_lit, b->as.string_lit);
        case AST_EXPR_CHAR: return a->as.char_value == b->as.char_value;
        case AST_EXPR_BOOL: return a->as.boolean == b->as.boolean;
        case AST_EXPR_NONE: return true;
        case AST_EXPR_IDENT: return str_eq(a->as.ident, b->as.ident);
        case AST_EXPR_MEMBER:
            return str_eq(a->as.member.member, b->as.member.member)
                && sema_default_equal(a->as.member.object, b->as.member.object);
        case AST_EXPR_UNARY:
            return a->as.unary.op == b->as.unary.op && sema_default_equal(a->as.unary.operand, b->as.unary.operand);
        case AST_EXPR_METHOD_CALL:
            return str_eq(a->as.method_call.method_name, b->as.method_call.method_name)
                && sema_default_equal(a->as.method_call.object, b->as.method_call.object);
        case AST_EXPR_BINARY:
            return a->as.binary.op == b->as.binary.op && sema_default_equal(a->as.binary.lhs, b->as.binary.lhs)
                && sema_default_equal(a->as.binary.rhs, b->as.binary.rhs);
        case AST_EXPR_OBJECT: {
            if (!a->as.object_literal.type != !b->as.object_literal.type) return false;
            if (a->as.object_literal.type
                && !str_eq(get_base_type_name(a->as.object_literal.type), get_base_type_name(b->as.object_literal.type)))
                return false;
            const AstObjectField* fa = a->as.object_literal.fields;
            const AstObjectField* fb = b->as.object_literal.fields;
            for (; fa && fb; fa = fa->next, fb = fb->next)
                if (!str_eq(fa->name, fb->name) || !sema_default_equal(fa->value, fb->value)) return false;
            return !fa && !fb;
        }
        case AST_EXPR_COLLECTION_LITERAL: {
            if (a->as.collection.type || b->as.collection.type) return false;
            const AstCollectionElement* ca = a->as.collection.elements;
            const AstCollectionElement* cb = b->as.collection.elements;
            for (; ca && cb; ca = ca->next, cb = cb->next)
                if (ca->key || cb->key || !sema_default_equal(ca->value, cb->value)) return false;
            return !ca && !cb;
        }
        default: return false;
    }
}

/* A copy of a folded default for one call, at the call's place */
static void sema_default_place(AstExpr* e, size_t line, size_t column) {
    if (!e) return;
    e->line = line;
    e->column = column;
    switch (e->kind) {
        case AST_EXPR_MEMBER: sema_default_place(e->as.member.object, line, column); break;
        case AST_EXPR_METHOD_CALL: sema_default_place(e->as.method_call.object, line, column); break;
        case AST_EXPR_UNARY: sema_default_place(e->as.unary.operand, line, column); break;
        case AST_EXPR_BINARY:
            sema_default_place(e->as.binary.lhs, line, column);
            sema_default_place(e->as.binary.rhs, line, column);
            break;
        case AST_EXPR_OBJECT:
            if (e->as.object_literal.type) {
                e->as.object_literal.type->line = line;
                e->as.object_literal.type->column = column;
            }
            for (AstObjectField* f = e->as.object_literal.fields; f; f = f->next) sema_default_place(f->value, line, column);
            break;
        case AST_EXPR_COLLECTION_LITERAL:
            for (AstCollectionElement* c = e->as.collection.elements; c; c = c->next) sema_default_place(c->value, line, column);
            break;
        default: break;
    }
}

/* Whether `params` (a function's value parameters) take `args` when the parameters with a
 * default may be left out: each argument names the next parameter it fills (the first one may
 * be unnamed, when `first_unnamed`), and every parameter it passes over has a default. The
 * parameters left out are written to `skipped` with the argument they go before (`before`, an
 * index into `args`; the argument count for the end). */
#define SEMA_DEFAULTS_MAX 32
typedef struct {
    size_t count;
    const AstParam* params[SEMA_DEFAULTS_MAX];
    size_t before[SEMA_DEFAULTS_MAX];
} SemaDefaultFill;

static bool sema_default_match(const AstParam* params, const AstCallArg* args, bool first_unnamed,
                               SemaDefaultFill* fill) {
    fill->count = 0;
    const AstParam* p = params;
    const AstCallArg* a = args;
    size_t index = 0;
    while (p) {
        bool takes = false;
        if (a) {
            if (a->name.len) takes = str_eq(a->name, p->name);
            else takes = index == 0 && first_unnamed && fill->count == 0;
        }
        if (takes) {
            a = a->next;
            index++;
        } else if (p->default_value) {
            if (fill->count >= SEMA_DEFAULTS_MAX) return false;
            fill->params[fill->count] = p;
            fill->before[fill->count] = index;
            fill->count++;
        } else {
            return false;
        }
        p = p->next;
    }
    return a == NULL;
}

/* The arguments of a call to a generic function that are its leading type arguments
 * (`create(Int, cap: 4)`), skipped before the value arguments */
static const AstCallArg* sema_default_value_args(SymbolTable* symbols, const AstFuncDecl* fd, const AstCallArg* args) {
    if (!fd->generic_params) return args;
    size_t type_params = 0;
    for (const AstIdentifierPart* gp = fd->generic_params; gp; gp = gp->next) type_params++;
    size_t skipped = 0;
    while (args && skipped < type_params && !args->name.len && sema_arg_is_type_name(symbols, args->value)) {
        args = args->next;
        skipped++;
    }
    return args;
}

typedef enum {
    SEMA_DEFAULT_PLAIN,     /* `f(a, b: x)` and `Module.f(a, b: x)` */
    SEMA_DEFAULT_RECEIVER   /* `value.f(b: x)`: the receiver is the first parameter */
} SemaDefaultShape;

/* Whether a function of this name may be meant by the call (the caller's filter) */
typedef bool (*SemaDefaultCandidate)(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                     const AstDecl* decl, const void* data);

/* Writes the left-out defaults into the call's `*args`, when no function of this name takes the
 * arguments as they are and every one that takes them with defaults agrees on what to add. Two
 * that disagree are an error. Returns false after an error. */
static bool sema_fill_defaults(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, Str name,
                               AstCallArg** args, SemaDefaultShape shape, SemaDefaultCandidate candidate,
                               const void* data, size_t line, size_t column) {
    if (!s_any_param_defaults) return true;
    const AstDecl* chosen = NULL;
    SemaDefaultFill fill = {0};
    const AstCallArg* chosen_values = NULL;
    for (Symbol* curr = symbol_table_first(symbols, name); curr; curr = curr->sameNext) {
        const AstDecl* d = curr->decl;
        if (!d || d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
        if (!candidate(ctx, module, symbols, d, data)) continue;
        const AstFuncDecl* fd = &d->as.func_decl;
        const AstParam* params = fd->params;
        if (shape == SEMA_DEFAULT_RECEIVER) {
            if (!params) continue;
            params = params->next;
        }
        const AstCallArg* values = shape == SEMA_DEFAULT_PLAIN ? sema_default_value_args(symbols, fd, *args) : *args;
        SemaDefaultFill here;
        if (!sema_default_match(params, values, shape == SEMA_DEFAULT_PLAIN, &here)) continue;
        if (here.count == 0) return true;  /* a function takes the call as written */
        if (chosen == d) continue;
        if (!chosen) {
            chosen = d;
            fill = here;
            chosen_values = values;
            continue;
        }
        bool same = here.count == fill.count;
        for (size_t i = 0; same && i < here.count; i++) {
            same = here.before[i] == fill.before[i] && str_eq(here.params[i]->name, fill.params[i]->name)
                && sema_default_equal(here.params[i]->default_value, fill.params[i]->default_value);
        }
        if (!same) {
            char message[512];
            snprintf(message, sizeof message,
                     "this call to '%.*s' leaves out parameters that two of its overloads fill in differently "
                     "(declared at %zu and %zu); give the arguments",
                     (int)name.len, name.data, chosen->line, d->line);
            diag_error(sema_diag_file(module), (int)line, (int)column, message);
            module->had_error = true;
            return false;
        }
    }
    if (!chosen) return true;
    /* The new list: the type arguments, then the given arguments with the defaults between them */
    AstCallArg* head = NULL;
    AstCallArg** tail = &head;
    for (AstCallArg* a = *args; a && a != chosen_values; a = a->next) {
        *tail = a;
        tail = &a->next;
    }
    AstCloner cloner = { ctx, NULL, NULL };
    AstCallArg* given = (AstCallArg*)chosen_values;
    size_t next_fill = 0;
    for (size_t index = 0;; index++) {
        while (next_fill < fill.count && fill.before[next_fill] == index) {
            AstCallArg* filled = arena_alloc(ctx->ast_arena, sizeof(AstCallArg));
            memset(filled, 0, sizeof(*filled));
            filled->name = fill.params[next_fill]->name;
            filled->value = ast_clone_expr(&cloner, fill.params[next_fill]->default_value);
            sema_default_place(filled->value, line, column);
            *tail = filled;
            tail = &filled->next;
            next_fill++;
        }
        if (!given) break;
        AstCallArg* next = given->next;
        *tail = given;
        tail = &given->next;
        given = next;
    }
    *tail = NULL;
    *args = head;
    /* `T.default()`: T written out as this call's type, from its type arguments or its values */
    const AstFuncDecl* fd = &chosen->as.func_decl;
    bool names_type = false;
    for (size_t i = 0; i < fill.count; i++)
        if (sema_default_names_type(fill.params[i]->default_value, fd->generic_params)) names_type = true;
    if (!names_type) return true;
    TypeInfo* receiver = shape == SEMA_DEFAULT_RECEIVER ? (TypeInfo*)data : NULL;
    /* (the arguments are not analyzed yet: a variable's type is its binding's, on a copy) */
    AstCallArg* typed = NULL;
    AstCallArg** typed_tail = &typed;
    for (const AstCallArg* a = *args; a; a = a->next) {
        AstCallArg* copy = arena_alloc(ctx->ast_arena, sizeof(AstCallArg));
        *copy = *a;
        copy->next = NULL;
        if (a->value && a->value->kind == AST_EXPR_IDENT && !a->value->resolved_type) {
            Symbol* bound = symbol_table_lookup(symbols, a->value->as.ident);
            if (bound && bound->type && !bound->decl) {
                AstExpr* value = arena_alloc(ctx->ast_arena, sizeof(AstExpr));
                *value = *a->value;
                value->resolved_type = bound->type;
                copy->value = value;
            }
        }
        *typed_tail = copy;
        typed_tail = &copy->next;
    }
    AstTypeRef* types = sema_generic_types(ctx, module, symbols, (AstDecl*)chosen, receiver, typed, NULL, 0);
    if (!types) {
        char message[400];
        snprintf(message, sizeof message,
                 "the default of '%.*s' names a type parameter of '%.*s', which this call does not tell; give "
                 "its type argument or the argument",
                 (int)fill.params[0]->name.len, fill.params[0]->name.data, (int)name.len, name.data);
        diag_error(sema_diag_file(module), (int)line, (int)column, message);
        module->had_error = true;
        return false;
    }
    AstCloner written = { ctx, fd->generic_params, types };
    for (AstCallArg* a = *args; a; a = a->next) {
        for (size_t i = 0; i < fill.count; i++) {
            if (!str_eq(a->name, fill.params[i]->name) || !sema_default_names_type(fill.params[i]->default_value, fd->generic_params))
                continue;
            a->value = ast_clone_expr(&written, fill.params[i]->default_value);
            sema_default_place(a->value, line, column);
        }
    }
    return true;
}

/* A bare call: the functions of that name this file sees */
static bool sema_default_bare_candidate(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                        const AstDecl* decl, const void* data) {
    (void)ctx; (void)module; (void)symbols; (void)data;
    return sema_package_reaches(s_current_decl_origin, decl) && sema_decl_opened(s_current_decl_origin, decl);
}

/* `Module.f(...)`: the functions of that module (its last path component, or the whole path) */
static bool sema_default_module_candidate(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                          const AstDecl* decl, const void* data) {
    (void)ctx; (void)module; (void)symbols;
    const Str* modname = data;
    if (!decl->module_name || !sema_package_reaches(s_current_decl_origin, decl)) return false;
    const char* slash = strrchr(decl->module_name, '/');
    const char* last = slash ? slash + 1 : decl->module_name;
    return str_eq_cstr(*modname, last) || str_eq_cstr(*modname, decl->module_name);
}

/* `value.f(...)`: the functions whose first parameter is of the receiver's type (a generic one's
 * template, `List(T)` for any List) */
static bool sema_default_receiver_candidate(CompilerContext* ctx, AstModule* module, SymbolTable* symbols,
                                            const AstDecl* decl, const void* data) {
    TypeInfo* receiver = (TypeInfo*)data;
    const AstFuncDecl* fd = &decl->as.func_decl;
    if (!fd->params || !fd->params->type) return false;
    if (!sema_package_reaches(s_current_decl_origin, decl)) return false;
    /* a generic one by its template's first parameter (`this: view List(T)` for a List(Int)) */
    if (fd->generic_params) return sema_receiver_fits(decl, receiver);
    TypeInfo* first = sema_resolve_decl_type(ctx, module, symbols, decl, fd->params->type);
    if (first && first->kind == TYPE_REF) first = first->as.ref.base;
    return first && first == receiver;
}

/* The declarations: a default only on a value parameter, only a compile-time value, folded; and
 * no overload of the same module that a call could also mean by leaving defaults out */
static void sema_check_param_defaults(CompilerContext* ctx, AstModule* module, SymbolTable* symbols) {
    const char* saved_origin = s_current_decl_origin;
    for (AstDecl* d = module->decls; d; d = d->next) {
        if (d->kind != AST_DECL_FUNC || d->as.func_decl.specialization_args) continue;
        bool any = false;
        for (AstParam* p = d->as.func_decl.params; p; p = p->next) if (p->default_value) any = true;
        if (!any) continue;
        s_any_param_defaults = true;
        if (d->origin_file) s_current_decl_origin = d->origin_file;
        const char* file = d->origin_file ? d->origin_file : sema_diag_file(module);
        for (AstParam* p = d->as.func_decl.params; p; p = p->next) {
            if (!p->default_value) continue;
            AstExpr* written = p->default_value;
            char message[512];
            if (d->as.func_decl.is_extern) {
                snprintf(message, sizeof message,
                         "parameter '%.*s' of an extern cannot have a default: the C function takes every argument",
                         (int)p->name.len, p->name.data);
                diag_error(file, (int)written->line, (int)written->column, message);
                module->had_error = true;
                p->default_value = NULL;
                continue;
            }
            if (p->type && p->type->is_mod) {
                snprintf(message, sizeof message,
                         "parameter '%.*s' is 'mod', so it cannot have a default: a 'mod' argument is a place the "
                         "caller gives; only a 'view', 'copy' or 'own' parameter can have one",
                         (int)p->name.len, p->name.data);
                diag_error(file, (int)written->line, (int)written->column, message);
                module->had_error = true;
                p->default_value = NULL;
                continue;
            }
            AstExpr* folded = sema_default_fold(ctx, module, symbols, d->as.func_decl.generic_params, written, 0);
            if (!folded) {
                snprintf(message, sizeof message,
                         "the default of parameter '%.*s' must be a compile-time value: a literal, 'none', an enum "
                         "case, a constant, arithmetic on them, or a struct or list literal of them",
                         (int)p->name.len, p->name.data);
                diag_error(file, (int)written->line, (int)written->column, message);
                module->had_error = true;
                p->default_value = NULL;
                continue;
            }
            p->default_value = folded;
        }
        /* An overload of this module whose parameters are this function's, some defaulted ones
         * left out: `load(prefix:)` beside `load(prefix:, facesOnly: = false)` */
        for (Symbol* curr = symbol_table_first(symbols, d->as.func_decl.name); curr; curr = curr->sameNext) {
            const AstDecl* other = curr->decl;
            if (!other || other == d || other->kind != AST_DECL_FUNC || other->as.func_decl.specialization_args) continue;
            bool same_module = (!other->module_name && !d->module_name)
                || (other->module_name && d->module_name && strcmp(other->module_name, d->module_name) == 0);
            if (!same_module) continue;
            if (!other->as.func_decl.generic_params != !d->as.func_decl.generic_params) continue;
            /* the other's parameters, as the arguments of a call */
            AstCallArg labels[SEMA_DEFAULTS_MAX];
            size_t count = 0;
            bool fits = true;
            for (const AstParam* op = other->as.func_decl.params; op; op = op->next) {
                if (count >= SEMA_DEFAULTS_MAX) { fits = false; break; }
                memset(&labels[count], 0, sizeof(AstCallArg));
                labels[count].name = op->name;
                if (count > 0) labels[count - 1].next = &labels[count];
                count++;
            }
            if (!fits) continue;
            SemaDefaultFill fill;
            if (!sema_default_match(d->as.func_decl.params, count ? &labels[0] : NULL, false, &fill)) continue;
            if (fill.count == 0) continue;  /* the same parameters: the duplicate check's case */
            char message[600];
            snprintf(message, sizeof message,
                     "'%.*s' at line %zu takes the same named arguments as this '%.*s' with its default for '%.*s' left "
                     "out, so a call could mean either; remove that overload (the default covers it) or the default",
                     (int)d->as.func_decl.name.len, d->as.func_decl.name.data, other->line,
                     (int)d->as.func_decl.name.len, d->as.func_decl.name.data,
                     (int)fill.params[0]->name.len, fill.params[0]->name.data);
            diag_error(file, (int)d->line, (int)d->column, message);
            module->had_error = true;
        }
    }
    s_current_decl_origin = saved_origin;
}

/* Each default checked against its parameter's type at the declaration, on a copy (the calls get
 * their own copies) */
static void sema_check_default_types(CompilerContext* ctx, AstModule* module, SymbolTable* symbols, AstDecl* decl) {
    AstCloner cloner = { ctx, NULL, NULL };
    for (AstParam* p = decl->as.func_decl.params; p; p = p->next) {
        if (!p->default_value || !p->type) continue;
        AstExpr* probe = ast_clone_expr(&cloner, p->default_value);
        sema_analyze_expr(ctx, module, symbols, probe, true);
        ensure_type_match(ctx, sema_resolve_type_internal(ctx, module, symbols, p->type), &probe);
    }
}
