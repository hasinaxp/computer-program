#pragma once

// ============================================================================
//  expr.hpp
//
//  Expressions -> ir: calls (overloads, templates, UFCS, named and default
//  arguments, builtins), operators and operator overloading, assignment,
//  lvalues, lambdas (hoisted into anonymous functions), f-strings (lowered to
//  a string builder) and ...packs.
// ============================================================================

#include "sema.hpp"
#include "c_interop.hpp"

// ---- ownership: scoped heap blocks, free and defer checks ------------------
//
// `let s = f"..."` and `let a = int[n]` own a heap block that is freed when
// their block ends (an implicit `defer free(s)`); `defer free(p)` does the
// same for a manual alloc. the compiler refuses what would turn either into a
// dangling pointer or a double free: freeing it again, returning it, storing
// it somewhere that outlives the block, moving it (s = ..., s++), or handing
// it to a function that keeps or frees its argument.

static const char * auto_free_why(local_t * l)
{
    return l->auto_free == 'o' ? "is freed automatically when its block ends"
         : l->auto_free == 'd' ? "is freed by its 'defer free'"
         : l->auto_free == 'c' ? "captures local variables, so it can't outlive them"
         : "points into a block that is freed when its owner's block ends";
}

// how many scopes out from the current one `name` is declared (-1: not a local)
static int local_depth(genfn_t & g, const char * name)
{
    int d = 0;
    for (scope_t * s = g.scope; s; s = s->parent, d++)
        for (int i = 0; i < s->locals.count; i++)
            if (str_eq(s->locals[i].name, name)) return d;
    return -1;
}

// the auto-freed local a pointer expression is rooted in: s, s + 1, (T*)s, c ? s : t
// the enclosing function's locals a lambda uses (captured by reference), in first-use order
static void lambda_captures(genfn_t & g, ast_node_t * lambda, list_t<const char*> & out)
{
    list_t<const char*> bound = {};
    ast_node_t * params = func_params_node(lambda);
    for (int i = 0; i < params->children.count; i++) push(bound, params->children[i]->name);
    collect_locals(func_body_node(lambda), bound);
    list_t<ast_node_t*> todo = {};
    push(todo, func_body_node(lambda));
    while (todo.count)
    {
        ast_node_t * n = pop(todo);
        if (n->kind == AST_IDENT && !name_in(bound, n->name) && !name_in(out, n->name) && find_local(g, n->name))
            push(out, n->name);
        for (int i = 0; i < n->children.count; i++) push(todo, n->children[i]);
    }
    free(bound.items);
    free(todo.items);
}

static local_t g_closure = { "the lambda", 0, 0, 'c', 0, 0 }; // stands for a capturing lambda value

static local_t * auto_freed_root(genfn_t & g, ast_node_t * n)
{
    for (;;)
    {
        if (n->kind == AST_LAMBDA) // a lambda that captures lives in this frame
        {
            list_t<const char*> caps = {};
            lambda_captures(g, n, caps);
            free(caps.items);
            return caps.count ? &g_closure : 0;
        }
        if (n->kind == AST_IDENT)
        {
            local_t * l = find_local(g, n->name);
            return l && l->auto_free ? l : 0;
        }
        if (n->kind == AST_BINOP && (str_eq(n->op, "+") || str_eq(n->op, "-")))
        {
            local_t * l = auto_freed_root(g, n->children[0]);
            if (l) return l;
            n = n->children[1];
        }
        else if (n->kind == AST_CAST) n = n->children[1];
        else if (n->kind == AST_TERNARY)
        {
            local_t * l = auto_freed_root(g, n->children[1]);
            if (l) return l;
            n = n->children[2];
        }
        else if (n->kind == AST_INIT_LIST || n->kind == AST_TUPLE_LIT) // h_t{s}, {s, 1}, (s, 1): holds it
        {
            for (int i = 0; i < n->children.count; i++)
            {
                ast_node_t * c = n->children[i];
                if (local_t * l = auto_freed_root(g, c->kind == AST_INIT_ITEM ? c->children[0] : c)) return l;
            }
            return 0;
        }
        else return 0;
    }
}

// the stack variable whose address `n` is: &x, &x.f, &arr[i], arr (a fixed
// array), through casts and ?: - none for a reference or a pointer deref
static local_t * stack_addr_root(genfn_t & g, ast_node_t * n)
{
    while (n->kind == AST_CAST) n = n->children[1];
    if (n->kind == AST_TERNARY)
    {
        local_t * l = stack_addr_root(g, n->children[1]);
        return l ? l : stack_addr_root(g, n->children[2]);
    }
    bool addr = n->kind == AST_UNOP && str_eq(n->op, "&");
    if (addr) n = n->children[0];
    while (addr)
    {
        if (n->kind == AST_MEMBER) n = n->children[0];
        else if (n->kind == AST_INDEX && infer_type(g, n->children[0])->kind == TYPE_ARRAY) n = n->children[0];
        else break;
    }
    if (n->kind != AST_IDENT) return 0;
    local_t * l = find_local(g, n->name);
    if (!l || (!addr && l->type->kind != TYPE_ARRAY)) return 0;
    if (l->offset < 0) return l->type->kind == TYPE_REF ? 0 : l; // a let& points elsewhere
    for (int i = 0; i < g.inst->param_names.count; i++) // a by-value param is the caller's copy
        if (str_eq(g.inst->param_names[i], l->name)) return g.inst->param_types[i]->kind == TYPE_REF ? 0 : l;
    return 0;
}

// `pt_t[n]` / `T[n]` parse as indexing; return the element type node when the
// base names a type rather than a variable, else null
static ast_node_t * index_as_type(genfn_t & g, ast_node_t * node)
{
    if (node->kind != AST_INDEX || node->children[0]->kind != AST_IDENT) return 0;
    const char * name = node->children[0]->name;
    if (find_local(g, name) || find_global(*g.sema, name)) return 0;
    bool bound = false;
    for (int i = 0; i < g.bindings.count; i++) if (str_eq(g.bindings[i].name, name)) bound = true;
    if (!bound && !find_struct_src(*g.sema, name) && !is_enum_name(*g.sema, name)
        && !find_alias(*g.sema, name)) return 0;
    ast_node_t * t = make_node(AST_TYPE_NAME, node->children[0]->pos);
    t->name = name;
    return t;
}

// is this initializer a fresh scoped heap block?
static bool is_owning_expr(genfn_t & g, ast_node_t * n)
{
    return n && (n->kind == AST_FSTRING || n->kind == AST_NEW_ARRAY || index_as_type(g, n));
}

// int[n] / pt_t[n]: n zeroed elements from alloc, typed T*
static type_t * gen_new_array(genfn_t & g, ast_node_t * type_node, ast_node_t * count, src_pos_t pos)
{
    type_t * et = resolve_type(*g.sema, type_node, g.bindings);
    if (et->kind == TYPE_VOID || et->kind == TYPE_REF)
        error_at(pos, "cannot make an array of '%s'", type_to_string(et));
    if (!strmap_find(g.sema->func_by_name, "alloc"))
        error_at(pos, "'%s[n]' needs std's allocator", type_to_string(et));
    bool lit;
    int64_t n = fold_const(*g.sema, count, &lit);
    if (lit && n < 0) error_at(count->pos, "array size is negative (%lld)", (long long)n);
    type_t * ct = infer_type(g, count);
    if (!is_int_family(ct)) error_at(count->pos, "array size must be an integer, not '%s'", type_to_string(ct));
    ast_node_t * sz = make_node(AST_INT_LIT, pos);
    sz->int_val = type_size(et);
    gen_expr(g, synth_call("alloc", pos, synth_op(AST_BINOP, "*", pos, count, sz)));
    return type_ptr(et);
}

// free(x) / realloc(x, n) written by hand: refuse what can't be a live block from alloc
static void check_free_arg(genfn_t & g, const char * fname, ast_node_t * arg)
{
    while (arg->kind == AST_CAST) arg = arg->children[1]; // free((char *)&x) is still &x
    if (arg->kind == AST_STR_LIT)
        error_at(arg->pos, "%s of a string literal: literals aren't from alloc", fname);
    if (arg->kind == AST_UNOP && str_eq(arg->op, "&"))
        error_at(arg->pos, "%s of an address ('&...'): only blocks from alloc can be freed", fname);
    if (arg->kind == AST_FSTRING)
        error_at(arg->pos, "%s of an f-string: one passed straight to a call cleans up by itself", fname);
    if (arg->kind == AST_IDENT)
    {
        type_t * t = var_type(g, arg->name);
        if (t && t->kind == TYPE_ARRAY)
            error_at(arg->pos, "%s of '%s': it is a fixed array, not a block from alloc", fname, arg->name);
    }
    local_t * own = auto_freed_root(g, arg);
    if (own && str_eq(fname, "realloc") && own->auto_free == 'd' && arg->kind == AST_IDENT)
        own = 0; // p = realloc(p, n) under `defer free(p)`: the defer frees the new block
    if (own)
        error_at(arg->pos, "%s of '%s': it %s (remove this %s)", fname, own->name, auto_free_why(own), fname);
}

// call through a function pointer value; `callee` pushed after the args.
static type_t * gen_call_ptr(genfn_t & g, ast_node_t * callee, type_t * fn_type,
                             list_t<ast_node_t*> & args, src_pos_t pos, addr_t * into)
{
    if (args.count != fn_type->params.count)
        error_at(pos, "function takes %d argument(s), got %d", fn_type->params.count, args.count);
    if (fn_type->c_abi) // a C function: [result address], arguments, its address
    {
        c_sig_t sig = {};
        sig.ret = c_type_of(fn_type->inner, pos, "a C function's result");
        sig.fixed = args.count;
        for (int i = 0; i < args.count; i++) push(sig.args, c_type_of(fn_type->params[i], pos, "a C function's parameter"));
        bool sret = fn_type->inner->kind == TYPE_STRUCT;
        if (sret) emit_sret_arg(g, fn_type->inner, into);
        for (int i = 0; i < args.count; i++) emit_call_arg(g, fn_type->params[i], args[i], false);
        gen_expr(g, callee);
        emit(g, IR_CALL_C, args.count + (sret ? 1 : 0), call_c_operand(c_sig_index(g.sema->ir, sig), -1));
        return fn_type->inner;
    }
    for (int i = 0; i < args.count; i++) emit_call_arg(g, fn_type->params[i], args[i], false);
    int words = args.count;
    if (fn_type->inner->kind == TYPE_STRUCT) { emit_sret_arg(g, fn_type->inner, into); words++; }
    gen_expr(g, callee); // the function address, on top
    emit(g, IR_CALL_PTR, 0, words);
    return fn_type->inner;
}

// push args[from..] as raw words (integers or pointers) for a builtin
static void gen_word_args(genfn_t & g, list_t<ast_node_t*> & args, int from, const char * name)
{
    for (int i = from; i < args.count; i++)
    {
        type_t * t = gen_expr(g, args[i]);
        if (t->kind == TYPE_FLOAT || t->kind == TYPE_STRUCT)
            error_at(args[i]->pos, "%s arguments must be integers or pointers", name);
    }
}

#define WIN_MAX_CALL_ARGS 12 // enough for every win32 call std makes (CreateProcessW: 10)

// "CreateFileW" -> kernel32.dll's CreateFileW, "WS2_32!send" -> ws2_32.dll's send
static int win_import_index(ir_t * ir, const char * spec)
{
    const char * bang = strchr(spec, '!');
    if (!bang) return c_import_index(ir, "kernel32.dll", spec, false);
    char * dll = (char *)str_dup(spec, (int)(bang - spec));
    for (char * c = dll; *c; c++) *c = (char)tolower((unsigned char)*c);
    size_t n = strlen(dll);
    return c_import_index(ir, n > 4 && str_eq(dll + n - 4, ".dll") ? dll : str_format("%s.dll", dll), bang + 1, false);
}

static type_t * gen_variant(genfn_t & g, int vi, list_t<ast_node_t*> & args, ast_node_t * node);
static int find_variant(genfn_t & g, const char * name);

// the general named call path: overloads, templates, ufcs.
// a temporary with _on_destroy (a call's result, T{...}, a + b) handed to a
// `T&` / `const T&` parameter: kept in a slot and destroyed right after the call,
// so a + b * c works on values that own memory (bigint)
struct lent_t { type_t * type; int slot; };
static bool lend_temporary(genfn_t & g, type_t * pt, ast_node_t * arg, list_t<lent_t> & lent)
{
    if (pt->kind != TYPE_REF || !is_temporary(arg)) return false;
    type_t * t = infer_type(g, arg);
    if (t->kind != TYPE_STRUCT || !needs_drop(*g.sema, t)) return false;
    gen_expr(g, arg); // a struct rvalue: its address
    int slot = alloc_temp(g, 8);
    emit_set_local(g, slot);
    emit_get_local(g, slot);
    push(lent, lent_t{ t, slot });
    return true;
}

static type_t * gen_simd_call(genfn_t & g, const char * name, list_t<ast_node_t*> & args, bool ufcs_obj, src_pos_t pos);

static type_t * gen_call_named(genfn_t & g, const char * name,
                               list_t<ast_node_t*> & args, bool ufcs_obj, src_pos_t pos, addr_t * into = 0)
{
    // python style builtins call a type's special function when it has one:
    // len(x) -> __len__(x), hash -> __hash__, to_str (print, f-strings) ->
    // __str__, iter -> __iter__, next -> __next__
    static const char * specials[][2] = { { "len", "__len__" }, { "hash", "__hash__" },
        { "to_str", "__str__" }, { "iter", "__iter__" }, { "next", "__next__" } };
    if (args.count == 1)
        for (size_t i = 0; i < sizeof(specials) / sizeof(specials[0]); i++)
            if (str_eq(name, specials[i][0]) && resolves(g, specials[i][1], args[0])) { name = specials[i][1]; break; }

    // ---- builtins ----
    if (str_eq(name, "syscall"))
    {
        if (args.count < 1 || args.count > 7)
            error_at(pos, "syscall takes 1..7 arguments (number, up to 6 args)");
        gen_word_args(g, args, 0, name);
        emit(g, IR_SYSCALL, args.count);
        return type_prim(TYPE_INT);
    }
    if (str_eq(name, "__tls_size")) // a new thread's thread_local block + thread pointer (0: none)
    {
        if (args.count) error_at(pos, "__tls_size() takes no arguments");
        emit(g, IR_PUSH_INT, g.sema->ir->tls_size ? g.sema->ir->tls_size + 16 : 0);
        return type_prim(TYPE_INT);
    }
    if (str_eq(name, "__clone"))
    {
        if (args.count != 5)
            error_at(pos, "__clone(flags, stack_top, ctid_ptr, fn, arg) takes 5 arguments");
        for (int i = 0; i < args.count; i++)
        {
            if (i == 3 && auto_freed_root(g, args[i])) error_at(args[i]->pos, "a thread can't run a lambda that captures locals");
            if (gen_expr(g, args[i])->kind == TYPE_FUNC) emit(g, IR_LOAD, 8); // a function value: its code
        }
        emit(g, IR_CLONE);
        return type_prim(TYPE_INT);
    }
    if (str_eq(name, "__atomic_xchg")) // atomically swap *p and v, return the old value
    {
        if (args.count != 2) error_at(pos, "__atomic_xchg(ptr, value) takes 2 arguments");
        type_t * pt = gen_expr(g, args[0]);
        if (pt->kind != TYPE_PTR) error_at(args[0]->pos, "__atomic_xchg needs a pointer");
        gen_expr(g, args[1]);
        emit(g, IR_XCHG);
        return type_prim(TYPE_INT);
    }
    // __atomic_load(p), __atomic_add(p, v) (returns the old value),
    // __atomic_cas(p, expected, desired) (returns the old value: == expected
    // when it swapped). 8 bytes at p; lib/atomic.cp wraps them
    int atomic_kind = str_eq(name, "__atomic_load") ? ATOMIC_LOAD : str_eq(name, "__atomic_add") ? ATOMIC_ADD
                    : str_eq(name, "__atomic_cas") ? ATOMIC_CAS : -1;
    if (atomic_kind >= 0)
    {
        int want = atomic_kind == ATOMIC_LOAD ? 1 : atomic_kind == ATOMIC_ADD ? 2 : 3;
        if (args.count != want)
            error_at(pos, "%s takes %d argument%s", name, want, want == 1 ? "" : "s");
        type_t * pt = gen_expr(g, args[0]);
        if (pt->kind != TYPE_PTR) error_at(args[0]->pos, "%s needs a pointer", name);
        for (int i = 1; i < want; i++) gen_expr(g, args[i]);
        emit(g, IR_ATOMIC, atomic_kind);
        return type_prim(TYPE_INT);
    }
    bool sqrt0 = str_eq(name, "__sqrt0"); // 0 for x <= 0, branch free (math.sqrt)
    if (sqrt0 || str_eq(name, "__sqrt")) // sqrtsd: correctly rounded square root
    {
        if (args.count != 1) error_at(pos, "%s takes 1 argument", name);
        type_t * t = gen_expr(g, args[0]);
        if (!is_number(t)) error_at(args[0]->pos, "%s needs a number", name);
        emit_conversion(g, t, type_prim(TYPE_FLOAT));
        emit(g, IR_FSQRT, sqrt0 ? 1 : 0);
        return type_prim(TYPE_FLOAT);
    }
    if (str_eq(name, "__memcpy") || str_eq(name, "__memset")) // rep movsb / rep stosb
    {
        if (args.count != 3) error_at(pos, "%s takes 3 arguments (dst, %s, n)", name,
                                      str_eq(name, "__memcpy") ? "src" : "byte");
        gen_word_args(g, args, 0, name);
        emit(g, str_eq(name, "__memcpy") ? IR_MEMCOPY : IR_MEMFILL);
        return type_prim(TYPE_VOID);
    }
    // runtime anchors used by std's crash tracer and windows threads (0 when
    // the target lacks them)
    if (str_eq(name, "__func_table") || str_eq(name, "__crash_entry") || str_eq(name, "__sigreturn_entry")
        || str_eq(name, "__thread_entry"))
    {
        if (args.count != 0) error_at(pos, "%s takes no arguments", name);
        int which = str_eq(name, "__func_table") ? 0 : str_eq(name, "__crash_entry") ? 1
                  : str_eq(name, "__sigreturn_entry") ? 2 : 5;
        emit(g, IR_PUSH_RT, which);
        return which == 0 ? type_ptr(type_prim(TYPE_CHAR)) : type_prim(TYPE_INT);
    }
    // __wincall("Name", args...): call a win32 function (integer and pointer
    // arguments, an integer result). "dll!Name" imports from that dll, a bare
    // name from kernel32. std guards these with __windows(); on other targets
    // the call is still type checked but compiles to 0.
    if (str_eq(name, "__wincall"))
    {
        if (args.count < 1 || args[0]->kind != AST_STR_LIT)
            error_at(pos, "__wincall needs the function's name as a string literal: __wincall(\"Name\", args...)");
        if (args.count > WIN_MAX_CALL_ARGS + 1)
            error_at(pos, "__wincall takes at most %d arguments", WIN_MAX_CALL_ARGS);
        gen_word_args(g, args, 1, name);
        if (!g_target_windows)
        {
            for (int i = 1; i < args.count; i++) emit(g, IR_POP);
            emit(g, IR_PUSH_INT, 0);
            return type_prim(TYPE_INT);
        }
        c_sig_t sig = {};
        c_type_t word = { C_INT, 8, true, 0, false };
        sig.ret = word;
        for (int i = 1; i < args.count; i++) push(sig.args, word);
        sig.fixed = sig.args.count;
        int s = c_sig_index(g.sema->ir, sig);
        emit(g, IR_CALL_C, args.count - 1, call_c_operand(s, win_import_index(g.sema->ir, args[0]->str_val)));
        return type_prim(TYPE_INT);
    }
    // __libc("exit"), __libc("pthread_create", "pthread"): the address of a C
    // runtime function when the program links the C runtime anyway (it uses an
    // extern library), else null - for std, which never needs C itself, to
    // cooperate with it when it is there
    if (str_eq(name, "__libc"))
    {
        if (args.count < 1 || args.count > 2 || args[0]->kind != AST_STR_LIT || (args.count == 2 && args[1]->kind != AST_STR_LIT))
            error_at(pos, "__libc needs a function name (and a library) as string literals: __libc(\"exit\")");
        const char * lib = g_target_windows ? "ucrtbase.dll" : "libc.so.6";
        if (args.count == 2) lib = c_find_lib(g.sema->ir, args[1]->str_val, ".", pos)->needed;
        int imp = c_import_index(g.sema->ir, lib, args[0]->str_val, true);
        emit(g, IR_PUSH_RT, 4, imp);
        return type_ptr(type_prim(TYPE_VOID));
    }
    if (str_eq(name, "__windows")) // the target, as a constant: std picks its os code with it
    {
        if (args.count != 0) error_at(pos, "__windows takes no arguments");
        emit(g, IR_PUSH_INT, g_target_windows ? 1 : 0);
        return type_prim(TYPE_BOOL);
    }

    // __sb_hole(b, v): append v to a string builder exactly as an f-string
    // hole {v} would (backs print(a, b, c))
    if (str_eq(name, "__sb_hole"))
    {
        if (args.count != 2) error_at(pos, "__sb_hole(builder, value) takes 2 arguments");
        type_t * sbt = infer_type(g, args[0]);
        if (sbt->kind == TYPE_REF) sbt = sbt->inner;
        ast_node_t * v = args[1];
        ast_node_t * call = has_exact_sb_overload(g, "__sb_add", sbt, v, 0)
            ? synth_call("__sb_add", pos, args[0], v)
            : synth_call("__sb_add", pos, args[0], synth_call("to_str", pos, v));
        return gen_expr(g, call);
    }

    if (type_t * r = gen_simd_call(g, name, args, ufcs_obj, pos)) return r; // min(a, b), sum(v), ... on vectors

    // min(a, b, ...) / max(a, b, ...) on numbers: built in, any count, mixed
    // int / uint / float / char (the result has their common type). structs
    // and other types use whatever min / max overloads are declared.
    if ((str_eq(name, "min") || str_eq(name, "max")) && args.count >= 1)
    {
        bool prim = true;
        type_t * common = 0;
        for (int i = 0; i < args.count && prim; i++)
        {
            if (args[i]->kind == AST_NAMED_ARG) { prim = false; break; }
            type_t * t = infer_type(g, args[i]);
            if (t->kind == TYPE_REF) t = t->inner;
            t = unconst(t);
            if (!is_number(t)) prim = false;
            else common = !common ? t : (type_equal(common, t) ? common : common_type(common, t));
        }
        if (prim)
        {
            bool is_max = str_eq(name, "max"), fl = is_float_type(common);
            int m = alloc_temp(g, 8, fl);
            int t = alloc_temp(g, 8, fl);
            ir_op_t better = fl ? (is_max ? IR_FGT : IR_FLT)
                           : common->kind == TYPE_UINT ? (is_max ? IR_UGT : IR_ULT)
                           : (is_max ? IR_GT : IR_LT);
            for (int i = 0; i < args.count; i++)
            {
                emit_conversion(g, gen_expr(g, args[i]), common);
                emit_set_local(g, i == 0 ? m : t);
                if (i == 0) continue;
                int skip = new_label(g);
                emit_get_local(g, t, fl);
                emit_get_local(g, m, fl);
                emit(g, better);
                emit(g, IR_JZ, skip);
                emit_get_local(g, t, fl);
                emit_set_local(g, m);
                emit(g, IR_LABEL, skip);
            }
            emit_get_local(g, m, fl);
            return common;
        }
    }

    // ---- named arguments: f(a, b, name = v) - after all positional ones ----
    list_t<ast_node_t*> vals  = {}; // the argument expressions
    list_t<const char*> names = {}; // each one's name, 0 when positional
    bool any_named = false;
    for (int i = 0; i < args.count; i++)
    {
        bool named = args[i]->kind == AST_NAMED_ARG;
        if (!named && any_named)
            error_at(args[i]->pos, "a positional argument cannot follow a named one");
        any_named |= named;
        push(vals, named ? args[i]->children[0] : args[i]);
        push(names, named ? args[i]->name : (const char*)0);
    }

    // ---- infer argument types (throwaway generation) ----
    list_t<type_t*> arg_types = {};
    list_t<bool>    arg_lvalue = {};
    for (int i = 0; i < vals.count; i++)
    {
        push(arg_types, infer_type(g, vals[i]));
        push(arg_lvalue, is_lvalue_node(g, vals[i]));
    }

    candidate_t cand;
    resolve_overload(*g.sema, name, arg_types, arg_lvalue, ufcs_obj, pos, true, &cand,
                     any_named ? &names : 0);
    func_inst_t * inst = get_instance(*g.sema, cand.node, cand.bindings, pos);

    ast_node_t * params = func_params_node(inst->node);
    int np = inst->param_types.count;
    int * slot = (int*)malloc(sizeof(int) * (size_t)(np + 1));
    if (inst->pack_name) for (int k = 0; k < np; k++) slot[k] = k; // every argument in place
    else map_args(params, any_named ? &names : 0, vals.count, slot);
    bool in_order = true; // every argument sits in its own position
    for (int k = 0; k < np; k++) if (slot[k] >= 0 && slot[k] != k) in_order = false;

    // an f-string argument for a parameter that only reads it stays on the
    // stack (see param_escapes) and its builder is dropped after the call
    bool can_view = find_struct_src(*g.sema, "__sb_t") && strmap_find(g.sema->func_by_name, "__sb_view");
    for (int k = 0; k < np && can_view; k++)
    {
        type_t * pt = inst->param_types[k];
        if (slot[k] >= 0 && vals[slot[k]]->kind == AST_FSTRING
            && pt->kind == TYPE_PTR && pt->inner->kind == TYPE_CHAR
            && !param_escapes(*g.sema, inst->node, k))
            vals[slot[k]]->fs_view = true;
    }
    list_t<const char*> drops = {};
    list_t<lent_t>      lent  = {};

    // an auto-freed block handed to a parameter that keeps or frees it would
    // dangle (or be freed twice) once its block ends
    if (!str_eq(name, "free") && !str_eq(name, "realloc"))
        for (int k = 0; k < np; k++)
        {
            type_t * pt = inst->param_types[k];
            if (slot[k] < 0 || (pt->kind != TYPE_PTR && pt->kind != TYPE_FUNC)) continue;
            local_t * own = auto_freed_root(g, vals[slot[k]]);
            if (own && param_keeps(*g.sema, inst->node, k))
                error_at(vals[slot[k]]->pos, "'%s' %s, but '%s' keeps or frees its '%s' parameter%s",
                         own->name, auto_free_why(own), name, inst->param_names[k],
                         own->auto_free == 'c' ? "" : str_format(": pass a copy (to_str(%s) for a string)", own->name));
        }

    // arguments run left to right as written, then the defaults left to right.
    // named ones out of parameter order are evaluated into temporaries first.
    int * held = 0;
    if (in_order)
        for (int a = 0; a < vals.count; a++)
        {
            if (!lend_temporary(g, inst->param_types[a], vals[a], lent))
                emit_call_arg(g, inst->param_types[a], vals[a], ufcs_obj && a == 0);
            if (vals[a]->fs_view) { push(drops, g.fs_view_builder); vals[a]->fs_view = false; }
        }
    else
    {
        held = (int*)malloc(sizeof(int) * (size_t)np);
        for (int a = 0; a < vals.count; a++)
        {
            int k = 0;
            while (slot[k] != a) k++;
            type_t * pt = inst->param_types[k];
            if (!lend_temporary(g, pt, vals[a], lent)) emit_call_arg(g, pt, vals[a], ufcs_obj && a == 0);
            if (vals[a]->fs_view) { push(drops, g.fs_view_builder); vals[a]->fs_view = false; }
            held[k] = alloc_temp(g, 8, is_float_type(pt) ? 1 : 0);
            emit_set_local(g, held[k]);
        }
    }

    for (int k = 0; k < np; k++)
    {
        if (slot[k] >= 0)
        {
            if (held) emit_get_local(g, held[k]);
            continue;
        }
        // a default value the caller left out, evaluated here at the call
        type_t * pt = inst->param_types[k];
        ast_node_t * dv = params->children[k]->children[1];
        if (dv->kind == AST_INIT_LIST) // pt_t p = {1, 2}
        {
            if (pt->kind != TYPE_STRUCT)
                error_at(dv->pos, "a {...} default needs a struct parameter");
            int tmp = alloc_temp_of(g, pt);
            addr_t target = { IR_LOCAL_ADDR, tmp, false, 0 };
            gen_init_target(g, pt, dv, dv->pos, target);
            emit(g, IR_LOCAL_ADDR, tmp);
            continue;
        }
        type_t * at = gen_expr(g, dv);
        if (pt->kind == TYPE_STRUCT)
        {
            int tmp = alloc_temp_of(g, pt);
            emit(g, IR_LOCAL_ADDR, tmp);
            emit(g, IR_COPY, type_size(pt));
        }
        else emit_conversion(g, at, pt);
    }

    type_t * ret = finish_call(g, inst, np, into);
    for (int i = lent.count - 1; i >= 0; i--) // the lent temporaries: done with
        emit_destroy(g, lent[i].type, addr_t{ IR_LOCAL_ADDR, lent[i].slot, true, 0 });
    free(lent.items);
    for (int i = 0; i < drops.count; i++) // release the stack f-strings' spill, if any
    {
        gen_expr(g, synth_call("__sb_drop", pos, synth_ident(drops[i], pos)));
        emit(g, IR_POP);
    }

    free(drops.items);
    free(held);
    free(slot);
    free(vals.items);
    free(names.items);
    free(arg_types.items);
    free(arg_lvalue.items);
    return ret;
}

static type_t * gen_call(genfn_t & g, ast_node_t * node)
{
    addr_t * into = node == g.sret_node ? g.sret_into : 0; // build the result in place
    ast_node_t * callee = node->children[0];
    list_t<ast_node_t*> args = {};
    for (int i = 1; i < node->children.count; i++) push(args, node->children[i]);

    // f(...) where f is a variable holding a function
    if (callee->kind == AST_IDENT)
    {
        type_t * vt = var_type(g, callee->name);
        if (vt && vt->kind == TYPE_REF) vt = vt->inner;
        if (vt && vt->kind == TYPE_FUNC)
            return gen_call_ptr(g, callee, vt, args, node->pos, into);
        if (vt && unconst(vt)->kind == TYPE_STRUCT) // f(x) on a struct -> operator()(f, x)
        {
            list_t<ast_node_t*> full = {};
            push(full, callee);
            for (int i = 0; i < args.count; i++) push(full, args[i]);
            type_t * r = gen_call_named(g, "operator()", full, false, node->pos, into);
            free(full.items);
            free(args.items);
            return r;
        }
        if (vt)
            error_at(node->pos, "'%s' is not a function", callee->name);
        int vi = has_func(*g.sema, callee->name) ? -1 : find_variant(g, callee->name);
        if (vi >= 0) { type_t * r = gen_variant(g, vi, args, node); free(args.items); return r; } // circle(2.0)
        bool is_free = str_eq(callee->name, "free"), is_realloc = str_eq(callee->name, "realloc");
        if ((is_free || is_realloc) && args.count >= 1 && !(node->op && str_eq(node->op, "auto")))
            check_free_arg(g, callee->name, args[0]);
        if (str_eq(callee->name, "alloc") && args.count == 1)
        {
            bool lit;
            int64_t n = fold_const(*g.sema, args[0], &lit);
            if (lit && n < 0) error_at(args[0]->pos, "alloc of a negative size (%lld)", (long long)n);
        }
        return gen_call_named(g, callee->name, args, false, node->pos, into);
    }

    // obj.f(...) / ptr->f(...): field call or ufcs
    if (callee->kind == AST_MEMBER || callee->kind == AST_ARROW)
    {
        ast_node_t * obj = callee->children[0];
        type_t * ot = infer_type(g, obj);
        struct_info_t * info = 0;
        if (ot->kind == TYPE_STRUCT) info = ot->strct;
        else if (ot->kind == TYPE_PTR && ot->inner->kind == TYPE_STRUCT) info = ot->inner->strct;

        if (info)
        {
            field_info_t * field = find_field(info, callee->name);
            if (field && field->type->kind == TYPE_FUNC)
                return gen_call_ptr(g, callee, field->type, args, node->pos, into);
        }

        // ufcs: v.f(a) -> f(&v, a)      p->f(a) -> f(p, a)
        list_t<ast_node_t*> full = {};
        // (a temporary with _on_destroy goes as itself: lent to a T& for the call)
        bool lend = ot->kind == TYPE_STRUCT && is_temporary(obj) && needs_drop(*g.sema, ot);
        push(full, callee->kind == AST_MEMBER && ot->kind != TYPE_PTR && !lend ? synth_op(AST_UNOP, "&", callee->pos, obj) : obj);
        for (int i = 0; i < args.count; i++) push(full, args[i]);
        type_t * result = gen_call_named(g, callee->name, full, true, node->pos, into);
        free(full.items);
        free(args.items);
        return result;
    }

    // anything else: an expression producing a function value
    type_t * ft = infer_type(g, callee);
    if (ft->kind != TYPE_FUNC)
        error_at(node->pos, "called value is not a function (type '%s')", type_to_string(ft));
    return gen_call_ptr(g, callee, ft, args, node->pos, into);
}

// ---- binary operations ------------------------------------------------------

struct binop_kinds_t { const char * op; ir_op_t i, u, f; bool cmp; };

static binop_kinds_t g_binop_kinds[] = {
    { "+",  IR_ADD, IR_ADD,  IR_FADD, false },
    { "-",  IR_SUB, IR_SUB,  IR_FSUB, false },
    { "*",  IR_MUL, IR_MUL,  IR_FMUL, false },
    { "/",  IR_DIV, IR_UDIV, IR_FDIV, false },
    { "%",  IR_MOD, IR_UMOD, IR_NOP,  false },
    { "&",  IR_AND, IR_AND,  IR_NOP,  false },
    { "|",  IR_OR,  IR_OR,   IR_NOP,  false },
    { "^",  IR_XOR, IR_XOR,  IR_NOP,  false },
    { "<<", IR_SHL, IR_SHL,  IR_NOP,  false },
    { ">>", IR_SAR, IR_SHR,  IR_NOP,  false },
    { "==", IR_EQ,  IR_EQ,   IR_FEQ,  true },
    { "!=", IR_NE,  IR_NE,   IR_FNE,  true },
    { "<",  IR_LT,  IR_ULT,  IR_FLT,  true },
    { "<=", IR_LE,  IR_ULE,  IR_FLE,  true },
    { ">",  IR_GT,  IR_UGT,  IR_FGT,  true },
    { ">=", IR_GE,  IR_UGE,  IR_FGE,  true },
};

static binop_kinds_t * find_binop(const char * op)
{
    for (size_t i = 0; i < sizeof(g_binop_kinds) / sizeof(g_binop_kinds[0]); i++)
        if (str_eq(g_binop_kinds[i].op, op)) return &g_binop_kinds[i];
    return 0;
}

// both operands (converted to `common`) are on the stack; emit the operation.
static type_t * emit_binop(genfn_t & g, const char * op, type_t * common, src_pos_t pos)
{
    binop_kinds_t * k = find_binop(op);
    if (!k) error_at(pos, "unsupported operator '%s'", op);
    if (is_float_type(common))
    {
        if (k->f == IR_NOP) error_at(pos, "operator '%s' does not apply to floats", op);
        emit(g, k->f);
        if (k->cmp) return type_prim(TYPE_BOOL);
        if (common->kind == TYPE_FLOAT32) emit(g, IR_F32); // computed exactly in double, then rounded:
        return common;                                       //   the correctly rounded float32 result
    }
    bool uns = common->kind == TYPE_UINT || common->kind == TYPE_PTR;
    emit(g, uns ? k->u : k->i);
    return k->cmp ? type_prim(TYPE_BOOL) : common;
}

// pick the arithmetic common type of two operand types
static type_t * common_type(type_t * a, type_t * b)
{
    if (a->kind == TYPE_FLOAT || b->kind == TYPE_FLOAT) return type_prim(TYPE_FLOAT);
    if (a->kind == TYPE_FLOAT32 || b->kind == TYPE_FLOAT32) return type_prim(TYPE_FLOAT32); // as in C
    if (a->kind == TYPE_PTR) return a;
    if (b->kind == TYPE_PTR) return b;
    if (a->kind == TYPE_FUNC) return a;
    if (b->kind == TYPE_FUNC) return b;
    if (a->kind == TYPE_UINT || b->kind == TYPE_UINT) return type_prim(TYPE_UINT);
    return type_prim(TYPE_INT);
}

#include "simd.hpp"

// ---- operator overloading ---------------------------------------------------
//
// overloads are ordinary free functions named operator<op>. a struct operand
// turns `a op b` into operator<op>(a, b), `op a` into operator<op>(a),
// v[i] into *operator[](v, i) and v(x) into operator()(v, x).

// does operator<op>(a[, b]) resolve? (types only: generates nothing)
static bool has_operator(genfn_t & g, const char * op, ast_node_t * a, ast_node_t * b)
{
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, infer_type(g, a)); push(lv, is_lvalue_node(g, a));
    if (b) { push(ts, infer_type(g, b)); push(lv, is_lvalue_node(g, b)); }
    candidate_t cand;
    bool ok = resolve_overload(*g.sema, str_format("operator%s", op), ts, lv, false,
                               a->pos, false, &cand);
    free(ts.items);
    free(lv.items);
    return ok;
}

static type_t * gen_operator_call(genfn_t & g, const char * op, ast_node_t * a, ast_node_t * b, src_pos_t pos,
                                  addr_t * into = 0)
{
    list_t<ast_node_t*> args = {};
    push(args, a);
    if (b) push(args, b);
    type_t * r = gen_call_named(g, str_format("operator%s", op), args, false, pos, into);
    free(args.items);
    return r;
}

// the type of an assignment target, without reading it (a freed variable may
// be assigned again). null for an unknown name.
static type_t * target_type(genfn_t & g, ast_node_t * lhs)
{
    if (lhs->kind != AST_IDENT) return infer_type(g, lhs);
    type_t * t = var_type(g, lhs->name);
    return t && t->kind == TYPE_REF ? t->inner : t;
}

// `lhs` is about to be written: refuse a const target

static void check_mutable(genfn_t & g, ast_node_t * lhs, src_pos_t pos)
{
    type_t * t = target_type(g, lhs);
    if (!t)
    {
        if (find_constant(*g.sema, lhs->name))
            error_at(pos, "cannot modify '%s': it is a constant", lhs->name);
        return; // unknown: reported when it is generated
    }
    if (!t->is_const) return;
    ast_node_t * root = lhs;
    while (root->kind == AST_MEMBER || root->kind == AST_INDEX) root = root->children[0];
    if (root->kind == AST_IDENT && root == lhs)
        error_at(pos, "cannot modify '%s': it is const", root->name);
    if (root->kind == AST_IDENT)
        error_at(pos, "cannot modify this: it is part of '%s', which is const (or read only "
                 "through a const pointer / reference)", root->name);
    error_at(pos, "cannot modify this: it is read only (written through a const pointer or "
             "reference)");
}

// generate lhs/rhs with promotion, then the op. handles pointer arithmetic
// and struct operator overloading.
// a[5] on an int[3]: a literal index outside a fixed size array is an error
static void check_const_index(ast_node_t * idx, int n)
{
    long long v;
    if (idx->kind == AST_INT_LIT) v = idx->int_val;
    else if (idx->kind == AST_UNOP && str_eq(idx->op, "-") && idx->children[0]->kind == AST_INT_LIT) v = -idx->children[0]->int_val;
    else return;
    if (n > 0 && (v < 0 || v >= n)) error_at(idx->pos, "index %lld is out of bounds for an array of %d", v, n);
}

// `x / 0`, `x % 0` on integers (a literal zero): a compile error, not a crash
static void check_int_div_zero(genfn_t & g, const char * op, ast_node_t * lhs, ast_node_t * rhs)
{
    if (op[0] != '/' && op[0] != '%') return;
    if (rhs->kind != AST_INT_LIT || rhs->int_val != 0) return;
    type_t * lt = infer_type(g, lhs);
    if (is_float_type(lt) || lt->kind == TYPE_STRUCT) return; // 1.0 / 0 is inf; operators are user code
    error_at(rhs->pos, "integer division by zero");
}

// a RESULT<T> / OPTION<T> operand of arithmetic or a comparison is its value
// (`parse_int(s) + 1`, `open(p, "r") < 0`): wrapped in an "unwrap" node
static void unwrap_operand(genfn_t & g, ast_node_t * node, int i)
{
    ast_node_t * c = node->children[i];
    if ((c->kind == AST_POSTOP && str_eq(c->op, "unwrap")) || !wrapped_value(infer_type(g, c))) return;
    ast_node_t * u = make_node(AST_POSTOP, c->pos);
    u->op = "unwrap";
    add_child(u, c);
    node->children[i] = u;
}

static type_t * gen_binop(genfn_t & g, ast_node_t * node)
{
    if (!str_eq(node->op, "&&") && !str_eq(node->op, "||") && !str_eq(node->op, "in"))
        for (int i = 0; i < 2; i++) unwrap_operand(g, node, i);
    const char * op = node->op;
    ast_node_t * lhs = node->children[0];
    ast_node_t * rhs = node->children[1];
    check_int_div_zero(g, op, lhs, rhs);

    // short circuit && / || as a value (on structs: an overload, both sides evaluated)
    if (str_eq(op, "in")) // x in c -> __contains__(c, x)
    {
        if (!resolves(g, "__contains__", rhs, lhs))
            error_at(node->pos, "'in' needs bool __contains__(%s, %s)", type_to_string(infer_type(g, rhs)),
                     type_to_string(infer_type(g, lhs)));
        return gen_call(g, synth_call("__contains__", node->pos, rhs, lhs));
    }
    if ((str_eq(op, "&&") || str_eq(op, "||")) && logical_plain(g, op, lhs, rhs))
    {
        int l_false = new_label(g), l_end = new_label(g);
        gen_branch(g, node, l_false, false);
        emit(g, IR_PUSH_INT, 1);
        emit(g, IR_JMP, l_end);
        emit(g, IR_LABEL, l_false);
        emit(g, IR_PUSH_INT, 0);
        emit(g, IR_LABEL, l_end);
        return type_prim(TYPE_BOOL);
    }

    type_t * lt = infer_type(g, lhs);
    type_t * rt = infer_type(g, rhs);
    if (vec_type(lt) || vec_type(rt)) return gen_simd_bin(g, simd_op_of(op), lhs, rhs, node->pos, op);

    // struct operands -> operator overload:  a + b  ->  operator+(a, b)
    // bytes<N> == bytes<N>: bytewise (unless an overload says otherwise)
    if (is_bytes(lt) && type_equal(lt, rt) && (str_eq(op, "==") || str_eq(op, "!="))
        && !has_operator(g, op, lhs, rhs))
    {
        int n = lt->strct->bytes_n;
        gen_expr(g, lhs);
        gen_expr(g, rhs);
        emit(g, IR_PUSH_INT, n);
        type_t * cp = type_ptr(type_const(type_prim(TYPE_CHAR)));
        type_t * ts[] = { cp, cp, type_prim(TYPE_INT) };
        emit_helper_call(g, "__mem_eq", ts, 3, node->pos, true);
        if (str_eq(op, "!=")) emit(g, IR_LNOT);
        return type_prim(TYPE_BOOL);
    }

    if (lt->kind == TYPE_STRUCT || rt->kind == TYPE_STRUCT)
    {
        // comparisons nobody wrote come from the ones that exist:
        //   a != b  ->  !(a == b)     a > b   ->  b < a
        //   a <= b  ->  !(b < a)      a >= b  ->  !(a < b)
        if (!has_operator(g, op, lhs, rhs))
        {
            const char * via = 0;
            bool swap = false, negate = false;
            if (str_eq(op, "!="))      { via = "==";                }
            else if (str_eq(op, ">"))  { via = "<"; swap = true;    }
            else if (str_eq(op, "<=")) { via = "<"; swap = true;  negate = true; }
            else if (str_eq(op, ">=")) { via = "<";               negate = true; }
            if (str_eq(op, "!=")) negate = true;
            if (via && has_operator(g, via, swap ? rhs : lhs, swap ? lhs : rhs))
            {
                type_t * r = gen_operator_call(g, via, swap ? rhs : lhs, swap ? lhs : rhs, node->pos);
                if (negate)
                {
                    gen_truthy(g, r);
                    emit(g, IR_LNOT);
                    return type_prim(TYPE_BOOL);
                }
                return r;
            }
        }
        return gen_operator_call(g, op, lhs, rhs, node->pos, node == g.sret_node ? g.sret_into : 0);
    }

    // pointer arithmetic
    bool l_ptr = lt->kind == TYPE_PTR || lt->kind == TYPE_ARRAY;
    bool r_ptr = rt->kind == TYPE_PTR || rt->kind == TYPE_ARRAY;
    if ((l_ptr || r_ptr) && (str_eq(op, "+") || str_eq(op, "-")))
    {
        if (l_ptr && r_ptr) // ptr - ptr => element count
        {
            if (!str_eq(op, "-")) error_at(node->pos, "cannot add two pointers");
            gen_expr(g, lhs);
            gen_expr(g, rhs);
            emit(g, IR_SUB);
            int es = type_size(lt->inner);
            if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_DIV); }
            return type_prim(TYPE_INT);
        }
        ast_node_t * pnode = l_ptr ? lhs : rhs;
        ast_node_t * inode = l_ptr ? rhs : lhs;
        type_t * pt = l_ptr ? lt : rt;
        int es = type_size(pt->inner);
        gen_expr(g, pnode);
        type_t * it = gen_expr(g, inode);
        if (!is_int_family(it)) error_at(inode->pos, "pointer offset must be an integer");
        if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); }
        emit(g, str_eq(op, "+") ? IR_ADD : IR_SUB);
        return pt->kind == TYPE_ARRAY ? type_ptr(pt->inner) : pt;
    }

    if (str_eq(op, "@"))
        error_at(node->pos, "'@' has no built-in meaning: it needs a struct operand and an "
                 "operator@ overload");
    type_t * common = common_type(lt, rt);
    type_t * a = gen_expr(g, lhs);
    if (is_float_type(common)) emit_conversion(g, a, common);
    type_t * b = gen_expr(g, rhs);
    if (is_float_type(common)) emit_conversion(g, b, common);
    return emit_binop(g, op, common, node->pos);
}

// ---- assignment / inc-dec ---------------------------------------------------

// an lvalue whose address can be re-emitted freely: computing it has no side
// effects and nothing else in the expression can change where it points
// (a variable, a reference parameter, or a field of one held by value).
static type_t * pure_lvalue(genfn_t & g, ast_node_t * node, addr_t * out)
{
    if (node->kind == AST_IDENT)
    {
        local_t * local = find_local(g, node->name);
        if (local)
        {
            bool ref = local->type->kind == TYPE_REF;
            *out = { IR_LOCAL_ADDR, local->offset, ref, 0 };
            return ref ? local->type->inner : local->type;
        }
        global_var_t * global = find_global(*g.sema, node->name);
        if (global && !global->tls)
        {
            *out = { IR_GLOBAL_ADDR, global->offset, false, 0 };
            return global->type;
        }
        return 0;
    }
    if (node->kind == AST_MEMBER)
    {
        addr_t base;
        type_t * bt = pure_lvalue(g, node->children[0], &base);
        if (!bt || bt->kind != TYPE_STRUCT) return 0;
        field_info_t * field = find_field(bt->strct, node->name);
        if (!field) return 0;
        base.offset += field->offset;
        *out = base;
        return bt->is_const ? type_const(field->type) : field->type;
    }
    return 0;
}

// a's address for a compound update: re-emitted when pure, otherwise computed
// once and kept in a temporary. returns a's type, address on the stack.
static type_t * gen_update_addr(genfn_t & g, ast_node_t * lhs, addr_t * again)
{
    type_t * t = pure_lvalue(g, lhs, again);
    if (t)
    {
        emit_addr(g, *again);
        return t;
    }
    int tmp = alloc_temp(g, 8);
    t = gen_addr(g, lhs);
    emit(g, IR_LOCAL_ADDR, tmp);
    emit(g, IR_STORE, 8);                       // save the address, keep it pushed
    *again = { IR_LOCAL_ADDR, tmp, true, 0 };
    return t;
}

// can `lhs` only live as long as the current block? (a local, or a field of a
// local struct) - storing an auto-freed block there can't dangle past it
static bool is_local_storage(genfn_t & g, ast_node_t * lhs)
{
    while (lhs->kind == AST_MEMBER) lhs = lhs->children[0];
    if (lhs->kind != AST_IDENT) return false;
    local_t * l = find_local(g, lhs->name);
    return l && l->type->kind != TYPE_REF && l->offset < 0;
}

// names, literals and operators only: generating it again has no side effects at compile time
static bool plain_expr(ast_node_t * n)
{
    switch (n->kind)
    {
        case AST_IDENT: case AST_INT_LIT: case AST_FLOAT_LIT: case AST_CHAR_LIT: case AST_BOOL_LIT:
        case AST_BINOP: case AST_UNOP: case AST_INDEX: case AST_MEMBER: case AST_ARROW: case AST_CAST: case AST_TERNARY:
        case AST_TYPE_NAME: case AST_TYPE_PTR: break;
        default: return false;
    }
    for (int i = 0; i < n->children.count; i++) if (!plain_expr(n->children[i])) return false;
    return true;
}

static type_t * gen_assign(genfn_t & g, ast_node_t * node)
{
    if (!str_eq(node->op, "=")) unwrap_operand(g, node, 1); // x += parse_int(s)
    ast_node_t * lhs = node->children[0];
    ast_node_t * rhs = node->children[1];

    // struct targets: operator=(a, b) / operator+=(a, b) when declared
    // (they take the target as T&). a missing operator+= falls back to
    // a = a + b, through operator+.
    if (!str_eq(node->op, "=")) check_int_div_zero(g, node->op, lhs, rhs);
    type_t * tt = rhs->kind != AST_INIT_LIST ? target_type(g, lhs) : 0;
    if (tt && tt->kind == TYPE_STRUCT)
    {
        if (has_operator(g, node->op, lhs, rhs))
        {
            check_mutable(g, lhs, node->pos);
            return gen_operator_call(g, node->op, lhs, rhs, node->pos);
        }
        if (!str_eq(node->op, "="))
        {
            check_mutable(g, lhs, node->pos);
            char op[4] = {};
            memcpy(op, node->op, strlen(node->op) - 1);
            ast_node_t * target = lhs;
            addr_t pure;
            if (!pure_lvalue(g, lhs, &pure)) // evaluate the target once: p = &lhs
            {
                const char * tmp = str_format("__opt%d", g.frame_size);
                type_t * pt = gen_expr(g, synth_op(AST_UNOP, "&", lhs->pos, lhs));
                emit_set_local(g, add_local(g, tmp, pt, node->pos, true)->offset);
                target = synth_op(AST_UNOP, "*", lhs->pos, synth_ident(tmp, lhs->pos));
            }
            ast_node_t * bin = synth_op(AST_BINOP, str_format("%s", op), node->pos, target, rhs);
            return gen_assign(g, synth_op(AST_ASSIGN, "=", node->pos, target, bin));
        }
    }
    check_mutable(g, lhs, node->pos);

    if (lhs->kind == AST_IDENT)
        if (local_t * l = find_local(g, lhs->name))
        {
            if (l->auto_free == 'o')
                error_at(node->pos, "'%s' owns a heap block freed when its block ends; it can't be "
                         "reassigned (declare a new variable)", l->name);
            if (l->auto_free == 'd' && !str_eq(node->op, "="))
                error_at(node->pos, "'%s %s' moves '%s', and its 'defer free' would free the wrong "
                         "address", l->name, node->op, l->name);
            if (str_eq(node->op, "=") && l->auto_free == 'a')
                l->auto_free = 0; // re-marked below if it still aliases
        }
    if (local_t * own = auto_freed_root(g, rhs))
    {
        ast_node_t * base = lhs;
        while (base->kind == AST_MEMBER) base = base->children[0];
        if (!is_local_storage(g, lhs))
            error_at(rhs->pos, "storing '%s' here leaves a dangling pointer: it %s "
                     "(store a copy, e.g. to_str(%s), or use alloc)", own->name, auto_free_why(own), own->name);
        if (local_depth(g, base->name) > local_depth(g, own->name))
            error_at(rhs->pos, "'%s' outlives '%s', which %s", base->name, own->name, auto_free_why(own));
        if (local_t * l = find_local(g, base->name)) // p = s / h.name = s: p, h now hold it
            if (!l->auto_free) l->auto_free = own->auto_free == 'c' ? 'c' : 'a';
    }

    if (str_eq(node->op, "="))
    {
        type_t * lt = infer_type(g, lhs);
        local_t * whole = lhs->kind == AST_IDENT ? find_local(g, lhs->name) : 0; // assigned as a whole
        if (rhs->kind == AST_INIT_LIST || needs_drop(*g.sema, lt))
        {
            // the old value goes first (a value with _on_destroy is destroyed; a
            // local that gave its value away has nothing to destroy)
            type_t * rt = rhs->kind == AST_INIT_LIST ? 0 : gen_expr(g, rhs);
            if (rt) { convert_or_error(g, rt, lt, node->pos); note_move(g, rhs, lt); }
            if (whole) whole->moved_line = 0;
            addr_t target; // the address, evaluated once up front
            gen_update_addr(g, lhs, &target);
            emit(g, IR_POP);
            int skip = new_label(g);
            if (whole && whole->alive) { emit_get_local(g, whole->alive); emit(g, IR_JZ, skip); }
            emit_destroy(g, lt, target);
            emit(g, IR_LABEL, skip);
            if (whole && whole->alive) { emit(g, IR_PUSH_INT, 1); emit_set_local(g, whole->alive); }
            if (!rt)
            {
                gen_init_target(g, lt, rhs, node->pos, target);
                emit(g, IR_PUSH_INT, 0); // an init-list assignment has no useful value
                return type_prim(TYPE_INT);
            }
            emit_addr(g, target);
            emit_store(g, lt);
            return lt;
        }
        expect(g, rhs, lt);
        // v = a op b on a vector local: the op writes v itself (operands are read first)
        if (vec_type(lt) && whole && whole->offset < 0 && lt->kind != TYPE_REF && rhs->kind == AST_BINOP
            && simd_op_of(rhs->op) >= 0 && plain_expr(rhs)
            && (vec_type(infer_type(g, rhs->children[0])) || vec_type(infer_type(g, rhs->children[1]))))
            g.simd_dst = whole->offset;
        type_t * rt;
        if (vec_type(lt) && !vec_type(infer_type(g, rhs))) { gen_simd_operand(g, rhs, vec_type(lt)); rt = lt; } // v = 0.0: every lane
        else rt = g.simd_dst ? gen_expr_now(g, rhs) : gen_expr(g, rhs); // fresh: the inferred copy has its own temp
        g.simd_dst = 0;
        convert_or_error(g, rt, lt, node->pos);
        gen_addr(g, lhs);
        emit_store(g, lt);
        return lt;
    }

    // compound: a op= b   =>   a = a op b   (a's address evaluated once)
    char op[4] = {};
    memcpy(op, node->op, strlen(node->op) - 1); // "+=" -> "+", "<<=" -> "<<"

    type_t * rt = infer_type(g, rhs);
    addr_t again;
    type_t * lt = gen_update_addr(g, lhs, &again);
    load_value(g, lt); // current value

    if (lt->kind == TYPE_PTR) // ptr += n
    {
        type_t * it = gen_expr(g, rhs);
        if (!is_int_family(it)) error_at(rhs->pos, "pointer offset must be an integer");
        int es = type_size(lt->inner);
        if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); }
        if (str_eq(op, "+")) emit(g, IR_ADD);
        else if (str_eq(op, "-")) emit(g, IR_SUB);
        else error_at(node->pos, "operator '%s=' does not apply to pointers", op);
    }
    else
    {
        type_t * common = common_type(lt, rt);
        emit_conversion(g, lt, common);
        type_t * rt2 = gen_expr(g, rhs);
        emit_conversion(g, rt2, common);
        emit_conversion(g, emit_binop(g, op, common, node->pos), lt); // back to lt: rounds / wraps
    }

    emit_addr(g, again);
    emit_store(g, lt);
    return lt;
}

static type_t * gen_incdec(genfn_t & g, ast_node_t * node, bool postfix)
{
    bool inc = str_eq(node->op, "++");
    if (infer_type(g, node->children[0])->kind == TYPE_STRUCT) // operator++(T& x)
    {
        check_mutable(g, node->children[0], node->pos);
        return gen_operator_call(g, node->op, node->children[0], 0, node->pos);
    }
    check_mutable(g, node->children[0], node->pos);
    if (node->children[0]->kind == AST_IDENT)
        if (local_t * l = find_local(g, node->children[0]->name))
            if (l->auto_free == 'o' || l->auto_free == 'd')
                error_at(node->pos, "'%s%s' moves '%s', which %s: the free would get the wrong "
                         "address (walk a copy: let p = %s)", l->name, node->op, l->name,
                         auto_free_why(l), l->name);

    addr_t again;
    type_t * t = gen_update_addr(g, node->children[0], &again); // stack: [addr]
    if (!is_int_family(t) && t->kind != TYPE_PTR)
        error_at(node->pos, "'%s' needs an integer or pointer operand", node->op);
    int delta = t->kind == TYPE_PTR ? type_size(t->inner) : 1;

    load_value(g, t); // stack: [old]
    if (postfix) emit(g, IR_DUP);
    emit(g, IR_PUSH_INT, delta);
    emit(g, inc ? IR_ADD : IR_SUB); // [old?, new]
    if (t->kind != TYPE_PTR) emit_conversion(g, type_prim(TYPE_INT), t); // int8 127 + 1 wraps to -128
    emit_addr(g, again);
    emit_store(g, t); // stores new, pushes new
    if (postfix) emit(g, IR_POP); // drop new, keep old
    return t;
}


// ---- --safe checks ------------------------------------------------------------

// call std's __panic("<what> at file:line") - the caller emits the test/jump.
static void emit_panic_call(genfn_t & g, const char * what, src_pos_t pos)
{
    const char * msg = str_format("%s at %s:%d", what, pos.file ? pos.file->path : "?", pos.line);
    type_t * str = type_ptr(type_prim(TYPE_CHAR));
    emit(g, IR_PUSH_STR, intern_string(*g.sema, msg, (int)strlen(msg)));
    emit_helper_call(g, "__panic", &str, 1, pos, false); // without std: nothing to call
    emit(g, IR_POP);                                     // (drops the result, or the message)
}

// stack top is a pointer that must not be null (left untouched)
static void emit_null_check(genfn_t & g, src_pos_t pos)
{
    if (!g_safe_mode) return;
    int l_ok = new_label(g);
    emit(g, IR_DUP);
    emit(g, IR_JNZ, l_ok);
    emit_panic_call(g, "null pointer dereference", pos);
    emit(g, IR_LABEL, l_ok);
}

// stack top is an index that must satisfy (uint)idx < size (left untouched)
static void emit_bounds_check(genfn_t & g, int size, src_pos_t pos)
{
    if (!g_safe_mode) return;
    int l_ok = new_label(g);
    emit(g, IR_DUP);
    emit(g, IR_PUSH_INT, size);
    emit(g, IR_ULT);
    emit(g, IR_JNZ, l_ok);
    emit_panic_call(g, "index out of range", pos);
    emit(g, IR_LABEL, l_ok);
}

// ---- ...packs -----------------------------------------------------------------
//
// inside `f(int a, ...args)`: args.len is a constant, args.values[k] (k a
// constant) is the k-th extra argument with its own type, and
// for (let v in args) is unrolled once per argument. args.values used as an
// array (a run-time index, or passed on) needs all arguments of one type.

static bool is_pack_ident(genfn_t & g, ast_node_t * n)
{
    return n->kind == AST_IDENT && g.inst && g.inst->pack_name
        && str_eq(n->name, g.inst->pack_name) && !find_local(g, n->name);
}

// args or args.values
static bool is_pack_values(genfn_t & g, ast_node_t * n)
{
    if (is_pack_ident(g, n)) return true;
    return n->kind == AST_MEMBER && str_eq(n->name, "values") && is_pack_ident(g, n->children[0]);
}

static ast_node_t * pack_elem(genfn_t & g, int k, src_pos_t pos)
{
    return synth_ident(str_format("%s#%d", g.inst->pack_name, k), pos);
}

// args.values[k] with a constant k: the element's name, else null
static ast_node_t * pack_index(genfn_t & g, ast_node_t * node)
{
    if (node->kind != AST_INDEX || !is_pack_values(g, node->children[0])) return 0;
    bool ok;
    int64_t k = fold_const(*g.sema, node->children[1], &ok);
    if (!ok) return 0;
    if (k < 0 || k >= g.inst->pack_count)
        error_at(node->pos, "%s.values[%lld]: there %s %d argument(s)", g.inst->pack_name, (long long)k,
                 g.inst->pack_count == 1 ? "is" : "are", g.inst->pack_count);
    return pack_elem(g, (int)k, node->pos);
}

// args.values as a real array (a stack copy): only when every argument has one type
static type_t * gen_pack_array(genfn_t & g, src_pos_t pos)
{
    func_inst_t * in = g.inst;
    int n = in->pack_count;
    if (!n) // no arguments: an empty int array (a loop over it never runs)
    {
        emit(g, IR_LOCAL_ADDR, alloc_temp(g, 8));
        return type_array(type_prim(TYPE_INT), 0);
    }
    type_t * et = in->param_types[in->pack_first];
    for (int k = 1; k < n; k++)
        if (!type_equal(in->param_types[in->pack_first + k], et))
            error_at(pos, "'%s.values' as an array needs arguments of one type (got '%s' and '%s'): "
                     "index it with a constant, or use for (let v in %s)", in->pack_name, type_to_string(et),
                     type_to_string(in->param_types[in->pack_first + k]), in->pack_name);
    if (et->kind == TYPE_REF)
        error_at(pos, "'%s.values' as an array would copy '%s' (it has _on_destroy): use for (let& v in %s)",
                 in->pack_name, type_to_string(et->inner), in->pack_name);
    type_t * at = type_array(et, n);
    int tmp = alloc_temp_of(g, at);
    int es = type_size(et);
    for (int k = 0; k < n; k++)
    {
        gen_expr(g, pack_elem(g, k, pos));
        emit(g, IR_LOCAL_ADDR, tmp + k * es);
        emit_store(g, et);
        emit(g, IR_POP);
    }
    emit(g, IR_LOCAL_ADDR, tmp);
    return at;
}


// ---- lvalues ----------------------------------------------------------------

static type_t * gen_addr(genfn_t & g, ast_node_t * node)
{
    switch (node->kind)
    {
        case AST_IDENT:
        {
            local_t * local = find_local(g, node->name);
            if (local)
            {
                if (local->moved_line)
                    error_at(node->pos, "'%s' gave its value away on line %d (assign it again to reuse it)",
                             node->name, local->moved_line);
                emit(g, IR_LOCAL_ADDR, local->offset);
                if (local->type->kind == TYPE_REF) // references auto-deref
                {
                    emit(g, IR_LOAD, 8);
                    return local->type->inner;
                }
                return local->type;
            }
            global_var_t * global = find_global(*g.sema, node->name);
            if (global && global->tls) // this thread's copy: its block + the offset
            {
                emit(g, IR_PUSH_RT, 7);
                if (global->offset) { emit(g, IR_PUSH_INT, global->offset); emit(g, IR_ADD); }
                return global->type;
            }
            if (global)
            {
                emit(g, IR_GLOBAL_ADDR, global->offset);
                return global->type;
            }
            error_at(node->pos, "unknown variable '%s'", node->name);
        }
        case AST_MEMBER:
        case AST_ARROW:
        {
            ast_node_t * obj = node->children[0];
            if (node->kind == AST_MEMBER && is_pack_ident(g, obj))
            {
                if (str_eq(node->name, "values")) return gen_pack_array(g, node->pos);
                error_at(node->pos, "'%s.%s': a ...pack has .len and .values", obj->name, node->name);
            }
            type_t * ot = infer_type(g, obj);
            struct_info_t * info = 0;
            if (node->kind == AST_MEMBER && ot->kind == TYPE_STRUCT)
            {
                info = ot->strct;
                gen_addr(g, obj);
            }
            else if (ot->kind == TYPE_PTR && ot->inner->kind == TYPE_STRUCT)
            {
                info = ot->inner->strct;
                gen_expr(g, obj);
                emit_null_check(g, node->pos);
            }
            else
                error_at(node->pos, "'%s' is not a struct%s", type_to_string(ot),
                         node->kind == AST_ARROW ? " pointer" : "");
            field_info_t * field = find_field(info, node->name);
            if (!field) error_at(node->pos, "'%s' has no field '%s'", info->name, node->name);
            if (field->offset) { emit(g, IR_PUSH_INT, field->offset); emit(g, IR_ADD); }
            // a field of a const struct (or of one behind a const T*) is const
            bool ro = ot->kind == TYPE_PTR ? ot->inner->is_const : ot->is_const;
            return ro ? type_const(field->type) : field->type;
        }
        case AST_INDEX:
        {
            if (ast_node_t * e = pack_index(g, node)) return gen_addr(g, e);
            ast_node_t * base = node->children[0];
            if (is_pack_ident(g, base)) // args[i] == args.values[i]
            {
                base = synth_op(AST_MEMBER, 0, base->pos, base);
                base->name = "values";
            }
            type_t * bt = infer_type(g, base);
            type_t * elem;
            if (vec_type(bt)) // v[i]: lane i
            {
                type_t * vt = vec_type(bt), * lt = simd_lane_type(vt);
                gen_addr(g, base);
                type_t * it = gen_expr(g, node->children[1]);
                if (!is_int_family(it)) error_at(node->children[1]->pos, "index must be an integer");
                check_const_index(node->children[1], vt->strct->simd_n);
                emit_bounds_check(g, vt->strct->simd_n, node->pos);
                if (type_size(lt) > 1) { emit(g, IR_PUSH_INT, type_size(lt)); emit(g, IR_MUL); }
                emit(g, IR_ADD);
                return bt->is_const ? type_const(lt) : lt;
            }
            if (is_bytes(bt)) // b[i]: the i-th byte
            {
                gen_addr(g, base);
                type_t * it = gen_expr(g, node->children[1]);
                if (!is_int_family(it)) error_at(node->children[1]->pos, "index must be an integer");
                check_const_index(node->children[1], bt->strct->bytes_n);
                emit_bounds_check(g, bt->strct->bytes_n, node->pos);
                emit(g, IR_ADD);
                return bt->is_const ? type_const(type_prim(TYPE_BYTE)) : type_prim(TYPE_BYTE);
            }
            if (bt->kind == TYPE_STRUCT) // v[i] -> *operator[](v, i)
            {
                type_t * r = gen_operator_call(g, "[]", node->children[0], node->children[1], node->pos);
                if (r->kind == TYPE_PTR) { emit_null_check(g, node->pos); return r->inner; }
                if (r->kind == TYPE_STRUCT) return r;
                error_at(node->pos, "operator[] returns '%s': return a pointer to assign "
                         "through v[i]", type_to_string(r));
            }
            if (bt->kind == TYPE_ARRAY) { gen_addr(g, base); elem = bt->is_const ? type_const(bt->inner) : bt->inner; }
            else if (bt->kind == TYPE_PTR) { gen_expr(g, base); elem = bt->inner; }
            else
            {
                error_at(node->pos, "cannot index '%s'", type_to_string(bt));
                return 0;
            }
            type_t * it = gen_expr(g, node->children[1]);
            if (!is_int_family(it)) error_at(node->children[1]->pos, "index must be an integer");
            if (bt->kind == TYPE_ARRAY) check_const_index(node->children[1], bt->array_size);
            if (bt->kind == TYPE_ARRAY) emit_bounds_check(g, bt->array_size, node->pos);
            int es = type_size(elem);
            if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); }
            emit(g, IR_ADD);
            return elem;
        }
        case AST_UNOP:
        {
            if (str_eq(node->op, "*"))
            {
                if (infer_type(g, node->children[0])->kind == TYPE_STRUCT) // *p -> *operator*(p)
                {
                    type_t * r = gen_operator_call(g, "*", node->children[0], 0, node->pos);
                    if (r->kind == TYPE_PTR) { emit_null_check(g, node->pos); return r->inner; }
                    if (r->kind == TYPE_STRUCT) return r;
                    error_at(node->pos, "unary operator* returns '%s': return a pointer to assign "
                             "through *p", type_to_string(r));
                }
                type_t * t = gen_expr(g, node->children[0]);
                if (t->kind != TYPE_PTR) error_at(node->pos, "cannot dereference '%s'", type_to_string(t));
                emit_null_check(g, node->pos);
                return t->inner;
            }
            break;
        }
        default: break;
    }
    // fall back: struct rvalues (call results, ternaries) already live at an
    // address, so taking "the address" is just evaluating them. a call
    // returning T& gives the address it returned.
    type_t * t;
    if (node->kind == AST_CALL)
    {
        g.ref_addr = 1;
        t = gen_expr_now(g, node);
        bool ref = g.ref_addr == 2;
        g.ref_addr = 0;
        if (ref) return t;
    }
    else t = gen_expr(g, node);
    if (needs_drop(*g.sema, t))
        error_at(node->pos, "this temporary has _on_destroy, so it can't be used in place: store it in a variable first");
    if (t->kind == TYPE_STRUCT) return t;
    error_at(node->pos, "expression is not addressable");
    return 0;
}

// ---- lambdas ----------------------------------------------------------------

static type_t * gen_lambda(genfn_t & g, ast_node_t * node)
{
    func_inst_t * inst = get_instance(*g.sema, node, g.bindings, node->pos);
    if (!inst->generated) // eager: we need its return type
    {
        lambda_captures(g, node, inst->cap_names);
        for (int k = 0; k < inst->cap_names.count; k++)
        {
            type_t * t = find_local(g, inst->cap_names[k])->type;
            push(inst->cap_types, t->kind == TYPE_REF ? t : type_ref(t));
        }
        gen_function(*g.sema, inst);
    }
    if (type_t * cfn = c_fn_expected(g, node)) return gen_c_entry(g, inst, cfn, node->pos); // a callback
    emit(g, IR_PUSH_FUNC, inst->index);
    int n = inst->cap_names.count;
    if (!n) return func_type_of(inst);
    // a closure: the record [code, &captured...] in this frame is the value
    int rec = alloc_temp(g, 8 * (1 + n));
    emit(g, IR_LOAD, 8);
    emit_set_local(g, rec);
    for (int k = 0; k < n; k++)
    {
        gen_addr(g, synth_ident(inst->cap_names[k], node->pos));
        emit_set_local(g, rec + 8 * (1 + k));
    }
    emit(g, IR_LOCAL_ADDR, rec);
    return func_type_of(inst);
}

// ---- f-strings --------------------------------------------------------------

static ast_node_t * synth_call(const char * name, src_pos_t pos, ast_node_t * a,
                               ast_node_t * b, ast_node_t * c)
{
    ast_node_t * call = make_node(AST_CALL, pos);
    add_child(call, synth_ident(name, pos));
    add_child(call, a);
    if (b) add_child(call, b);
    if (c) add_child(call, c);
    return call;
}

// does `name(__sb_t &, <arg types>)` exist with an exact match (no conversion)?
static bool has_exact_sb_overload(genfn_t & g, const char * name, type_t * sb,
                                  ast_node_t * v, type_t * extra)
{
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, sb); push(lv, true);
    type_t * vt = infer_type(g, v);
    if (vt->kind == TYPE_REF) vt = vt->inner;
    push(ts, vt); push(lv, is_lvalue_node(g, v));
    if (extra) { push(ts, extra); push(lv, false); }
    candidate_t cand;
    // exact, or text that only gains a const (char*, char[n], bytes<N> -> const char*)
    bool text = ((vt->kind == TYPE_PTR || vt->kind == TYPE_ARRAY) && unconst(vt->inner)->kind == TYPE_CHAR)
             || is_bytes(vt);
    bool ok = resolve_overload(*g.sema, name, ts, lv, false, v->pos, false, &cand)
           && (cand.cost == 0 || (text && cand.cost == 1));
    free(ts.items);
    free(lv.items);
    return ok;
}

static type_t * gen_fstring(genfn_t & g, ast_node_t * node)
{
    // with std: one builder, every piece appended in order, one allocation
    //   f"x = {x}!"  =>  __sb_t b; __sb_put(b, "x = ", 4); __sb_add(b, x);
    //                    __sb_put(b, "!", 1); __sb_finish(b)
    // built-in types format straight into the builder (and {x:spec} through
    // __sb_fmt); anything else goes through its to_str / format.
    ast_node_t * sb_src = find_struct_src(*g.sema, "__sb_t");
    if (sb_src)
    {
        list_t<type_t*> none = {};
        type_t * sbt = type_struct(instantiate_struct(*g.sema, sb_src, none, node->pos));
        const char * name = str_format("__fs%d", g.sema->fstring_count++);
        local_t * b = add_local(g, name, sbt, node->pos, true);
        emit(g, IR_LOCAL_ADDR, b->offset);
        emit(g, IR_ZERO, type_size(sbt));
        emit(g, IR_POP);
        src_pos_t pos = node->pos;
        type_t * str = type_ptr(type_prim(TYPE_CHAR));
        for (int i = 0; i < node->children.count; i++)
        {
            ast_node_t * part = node->children[i];
            ast_node_t * call;
            if (part->kind == AST_STR_LIT)
            {
                if (!part->str_len) continue;
                ast_node_t * n = make_node(AST_INT_LIT, pos);
                n->int_val = part->str_len;
                call = synth_call("__sb_put", pos, synth_ident(name, pos), part, n);
            }
            else if (part->kind == AST_CALL && part->op && str_eq(part->op, "fspec"))
            {
                ast_node_t * v = part->children[1], * spec = part->children[2];
                if (has_exact_sb_overload(g, "__sb_fmt", sbt, v, str))
                    call = synth_call("__sb_fmt", pos, synth_ident(name, pos), v, spec);
                else
                    call = synth_call("__sb_add", pos, synth_ident(name, pos), part);
            }
            else if (has_exact_sb_overload(g, "__sb_add", sbt, part, 0))
                call = synth_call("__sb_add", pos, synth_ident(name, pos), part);
            else
                call = synth_call("__sb_add", pos, synth_ident(name, pos), synth_call("to_str", pos, part));
            gen_expr(g, call);
            emit(g, IR_POP);
        }
        if (node->fs_view) // the caller drops the builder after its call
        {
            g.fs_view_builder = name;
            return gen_expr(g, synth_call("__sb_view", pos, synth_ident(name, pos)));
        }
        return gen_expr(g, synth_call("__sb_finish", pos, synth_ident(name, pos)));
    }

    // without std: f"x = {x}!"  =>  concat(concat("x = ", to_str(x)), "!")
    ast_node_t * acc = 0;
    for (int i = 0; i < node->children.count; i++)
    {
        ast_node_t * part = node->children[i];
        if (part->kind != AST_STR_LIT) part = synth_call("to_str", part->pos, part);
        acc = acc ? synth_call("concat", part->pos, acc, part) : part;
    }
    gen_expr(g, acc);
    return type_ptr(type_prim(TYPE_CHAR));
}

// ---- tagged unions -----------------------------------------------------------

// circle(2.0) / ok(5) / none: variant vi of its union, built in a temporary.
// a template union's arguments come from the values, or from the type the
// expression is going to (`result<int> r = err("x")`, a function's result)
static type_t * gen_variant(genfn_t & g, int vi, list_t<ast_node_t*> & args, ast_node_t * node)
{
    ast_node_t * src = g.sema->variant_src[vi];
    int k = g.sema->variant_k[vi];
    ast_node_t * params = src->children[k]->children[0];
    if (args.count != params->children.count)
        error_at(node->pos, "'%s' takes %d value(s), got %d", src->children[k]->name, params->children.count, args.count);
    list_t<type_t*> targs = {};
    type_t * want = node == g.expect_node ? g.expect_type : 0; // (before the values: they set their own)
    if (src->template_params.count)
    {
        list_t<binding_t> b = {};
        for (int i = 0; i < args.count; i++)
        {
            type_t * at = infer_type(g, args[i]);
            if (at->kind == TYPE_REF) at = at->inner;
            unify_type(*g.sema, params->children[i]->children[0], unconst(at), src->template_params, b);
        }
        if (b.count < src->template_params.count && want && want->kind == TYPE_STRUCT
            && want->strct->templ_name && str_eq(want->strct->templ_name, src->name))
            targs = want->strct->templ_args;
        else
            for (int t = 0; t < src->template_params.count; t++)
            {
                int j = 0;
                while (j < b.count && !str_eq(b[j].name, src->template_params[t])) j++;
                if (j == b.count)
                    error_at(node->pos, "can't tell which %s<...> '%s' makes: give it a declared type "
                             "(e.g. `%s<int> x = %s(...)`)", src->name, src->children[k]->name, src->name, src->children[k]->name);
                push(targs, b[j].type);
            }
    }
    struct_info_t * info = instantiate_struct(*g.sema, src, targs, node->pos);
    type_t * t = type_struct(info);
    int tmp = alloc_temp_of(g, t);
    emit(g, IR_LOCAL_ADDR, tmp);
    emit(g, IR_ZERO, info->size);
    emit(g, IR_POP);
    emit(g, IR_PUSH_INT, k); // the tag
    emit_set_local(g, tmp);
    variant_info_t & v = info->variants[k];
    for (int i = 0; i < args.count; i++)
        gen_init_target(g, v.fields[i].type, args[i], args[i]->pos, addr_t{ IR_LOCAL_ADDR, tmp + v.fields[i].offset, false, 0 });
    emit(g, IR_LOCAL_ADDR, tmp);
    return t;
}

static int find_variant(genfn_t & g, const char * name)
{
    int * i = in_scope(name, [&](const char * n) { return strmap_find(g.sema->variant_by_name, n); });
    return i ? *i : -1;
}

// the subject of a match / `?`: its address, kept in a new temporary
static int union_subject(genfn_t & g, ast_node_t * e, const char * what, type_t ** ut)
{
    *ut = infer_type(g, e);
    if ((*ut)->kind == TYPE_REF) *ut = (*ut)->inner;
    if (!is_union(*ut))
        error_at(e->pos, "%s needs a tagged union (an enum with values), not '%s'", what, type_to_string(*ut));
    int tmp = alloc_temp(g, 8);
    if (is_lvalue_node(g, e)) gen_addr(g, e); else gen_expr(g, e);
    emit_set_local(g, tmp);
    return tmp;
}

// a match arm's names: references to the variant's fields in the subject
static void bind_variant(genfn_t & g, ast_node_t * pat, variant_info_t & v, type_t * ut, int subj, bool emit_code)
{
    for (int i = 0; i < pat->template_params.count; i++)
    {
        if (str_eq(pat->template_params[i], "_")) continue;
        type_t * ft = ut->is_const ? type_const(v.fields[i].type) : v.fields[i].type;
        local_t * l = add_local(g, pat->template_params[i], type_ref(ft), pat->pos);
        if (!emit_code) continue;
        emit_get_local(g, subj);
        emit(g, IR_PUSH_INT, v.fields[i].offset);
        emit(g, IR_ADD);
        emit_set_local(g, l->offset);
    }
}

// match (s) { circle(r) => ..., rect(w, h) => ..., else => ... }: a value when
// every arm is an expression (their common type), a statement otherwise
static type_t * gen_match(genfn_t & g, ast_node_t * node)
{
    type_t * ut;
    int subj = union_subject(g, node->children[0], "match", &ut);
    struct_info_t * info = ut->strct;
    int nv = info->variants.count, narms = node->children.count - 1, other = -1;
    list_t<int> arm_of = {}, label = {};
    list_t<ast_node_t*> pat_of = {};
    for (int k = 0; k < nv; k++) { push(arm_of, -1); push(pat_of, (ast_node_t*)0); }
    bool value = true;
    for (int a = 0; a < narms; a++)
    {
        ast_node_t * arm = node->children[1 + a];
        push(label, new_label(g));
        value &= arm->children[0]->kind != AST_BLOCK;
        for (int p = 1; p < arm->children.count; p++)
        {
            ast_node_t * pat = arm->children[p];
            if (str_eq(pat->name, "_")) { if (other >= 0) error_at(pat->pos, "a second 'else' arm"); other = a; continue; }
            int k = 0;
            while (k < nv && !str_eq(info->variants[k].name, pat->name) && !str_eq(bare_name(info->variants[k].name), pat->name)) k++;
            if (k == nv) error_at(pat->pos, "'%s' is not a variant of '%s'", pat->name, info->name);
            if (arm_of[k] >= 0) error_at(pat->pos, "'%s' is matched twice", pat->name);
            if (pat->op && pat->template_params.count != info->variants[k].fields.count)
                error_at(pat->pos, "'%s' has %d value(s): bind each (or `_`)", pat->name, info->variants[k].fields.count);
            if (pat->template_params.count && arm->children.count > 2)
                error_at(pat->pos, "an arm for several variants can't bind their values");
            arm_of[k] = a;
            pat_of[k] = pat;
        }
    }
    sb_t missing = {};
    for (int k = 0; k < nv; k++) if (arm_of[k] < 0 && other < 0) sb_printf(missing, "%s'%s'", missing.len ? ", " : "", info->variants[k].name);
    if (missing.len) error_at(node->pos, "match doesn't cover %s (add an arm, or `else =>`)", sb_finish(missing));

    type_t * rt = 0; // the common type of the arms' values
    for (int a = 0; a < narms && value; a++)
    {
        ast_node_t * arm = node->children[1 + a];
        push_scope(g);
        ast_node_t * pat = arm->children[1];
        for (int k = 0; k < nv; k++) if (pat_of[k] == pat) bind_variant(g, pat, info->variants[k], ut, subj, false);
        type_t * t = infer_type(g, arm->children[0]);
        pop_scope(g);
        if (t->kind == TYPE_REF) t = t->inner;
        if (!rt || type_equal(rt, t)) { if (!rt) rt = t; continue; }
        if (is_number(rt) && is_number(t)) rt = common_type(rt, t);
        else if (rt->kind == TYPE_PTR && t->kind == TYPE_PTR) rt = unconst(rt->inner)->kind == TYPE_VOID ? t : rt;
        else error_at(arm->children[0]->pos, "match arms have different types ('%s' vs '%s')", type_to_string(rt), type_to_string(t));
    }

    // on the tag: a jump table from 4 variants, compares below that
    int l_end = new_label(g);
    if (nv >= 4)
    {
        emit_get_local(g, subj);
        emit(g, IR_LOAD, 8);
        emit(g, IR_JTABLE, nv);
        for (int k = 0; k < nv; k++) emit(g, IR_CASE, label[arm_of[k] >= 0 ? arm_of[k] : other]);
    }
    else
    {
        for (int k = 0; k + 1 < nv; k++)
        {
            emit_get_local(g, subj);
            emit(g, IR_LOAD, 8);
            emit(g, IR_PUSH_INT, k);
            emit(g, IR_EQ);
            emit(g, IR_JNZ, label[arm_of[k] >= 0 ? arm_of[k] : other]);
        }
        emit(g, IR_JMP, label[arm_of[nv - 1] >= 0 ? arm_of[nv - 1] : other]);
    }
    for (int a = 0; a < narms; a++)
    {
        ast_node_t * arm = node->children[1 + a], * body = arm->children[0];
        emit(g, IR_LABEL, label[a]);
        push_scope(g);
        for (int k = 0; k < nv; k++) if (pat_of[k] == arm->children[1]) bind_variant(g, arm->children[1], info->variants[k], ut, subj, true);
        if (value) emit_conversion(g, gen_expr(g, body), rt);
        else if (body->kind == AST_BLOCK) gen_stmt(g, body);
        else gen_discarded(g, body);
        pop_scope(g);
        emit(g, IR_JMP, l_end);
    }
    emit(g, IR_LABEL, l_end);
    free(arm_of.items); free(label.items); free(pat_of.items);
    if (value) return rt;
    emit(g, IR_PUSH_INT, 0);
    return type_prim(TYPE_VOID);
}

// x? : x's first variant is success - its value; any other returns from this
// function as the variant of the same name (and values) of its result type
static type_t * gen_try(genfn_t & g, ast_node_t * node)
{
    type_t * ut;
    int subj = union_subject(g, node->children[0], "'?'", &ut);
    note_move(g, node->children[0], ut); // x? uses x up: its value moves out, or its error is returned
    struct_info_t * u = ut->strct;
    type_t * rt = g.ret;
    if ((!rt || !is_union(rt)) && is_wrapper(ut)) // in main, say: an ERR / NONE stops the program
    {
        emit_get_local(g, subj);
        return emit_unwrap(g, ut, node->pos);
    }
    if (!rt || !is_union(rt))
        error_at(node->pos, "'?' returns the failure from this function, so it must return a tagged union%s",
                 rt ? str_format(" (it returns '%s')", type_to_string(rt)) : "");
    int l_ok = new_label(g);
    emit_get_local(g, subj);
    emit(g, IR_LOAD, 8);
    emit(g, IR_JZ, l_ok);
    for (int k = 1; k < u->variants.count; k++)
    {
        variant_info_t & v = u->variants[k];
        int rk = 0, nr = rt->strct->variants.count;
        for (; rk < nr; rk++) // the same name and values in the result type
        {
            variant_info_t & w = rt->strct->variants[rk];
            bool same = str_eq(bare_name(w.name), bare_name(v.name)) && w.fields.count == v.fields.count;
            for (int i = 0; i < v.fields.count && same; i++) same = type_equal(w.fields[i].type, v.fields[i].type);
            if (same) break;
        }
        if (rk == nr)
            error_at(node->pos, "'?' can't return '%s' from a function returning '%s': it has no '%s' with the same values",
                     v.name, type_to_string(rt), v.name);
        int l_next = new_label(g);
        if (k + 1 < u->variants.count)
        {
            emit_get_local(g, subj);
            emit(g, IR_LOAD, 8);
            emit(g, IR_PUSH_INT, k);
            emit(g, IR_NE);
            emit(g, IR_JNZ, l_next);
        }
        int out = alloc_temp_of(g, rt);
        emit(g, IR_LOCAL_ADDR, out);
        emit(g, IR_ZERO, type_size(rt));
        emit(g, IR_POP);
        emit(g, IR_PUSH_INT, rk);
        emit_set_local(g, out);
        int n = v.fields.count ? v.fields[v.fields.count - 1].offset + type_size(v.fields[v.fields.count - 1].type) - 8 : 0;
        if (n)
        {
            emit_get_local(g, subj);
            emit(g, IR_PUSH_INT, 8);
            emit(g, IR_ADD);
            emit(g, IR_LOCAL_ADDR, out + 8);
            emit(g, IR_COPY, n);
            emit(g, IR_POP);
        }
        emit(g, IR_LOCAL_ADDR, out); // returned like any struct: through the hidden pointer
        emit_addr(g, addr_t{ IR_LOCAL_ADDR, 16, true, 0 });
        emit(g, IR_COPY, type_size(rt));
        gen_defers(g, 0);
        emit(g, IR_RET);
        emit(g, IR_LABEL, l_next);
    }
    emit(g, IR_LABEL, l_ok);
    variant_info_t & ok = u->variants[0];
    if (!ok.fields.count) { emit(g, IR_PUSH_INT, 0); return type_prim(TYPE_VOID); }
    if (ok.fields.count > 1) error_at(node->pos, "'?' gives the value of '%s', which has several: match it instead", ok.name);
    emit_get_local(g, subj);
    emit(g, IR_PUSH_INT, ok.fields[0].offset);
    emit(g, IR_ADD);
    return load_value(g, ok.fields[0].type);
}

// ---- expressions ------------------------------------------------------------

// generate `node` (a struct value) with its result built straight at `into`
// when it is a call that returns through a hidden pointer: no temporary, no
// copy. *done says whether that happened (else node's address is pushed as
// usual); either way the result's address ends up on the stack. only for a
// destination nothing else can see yet: a fresh local, the caller's result.
static type_t * gen_into(genfn_t & g, ast_node_t * node, addr_t into, bool * done)
{
    g.sret_node = node;
    g.sret_into = &into;
    g.sret_done = false;
    type_t * t = gen_expr_now(g, node); // not a fragment made while inferring
    if (infer_entry_t * e = infer_slot(g, node, false)) e->pending = false;
    g.sret_node = 0;
    *done = g.sret_done;
    return t;
}

// fill the tuple at local `tmp` from `values`, one per field (converted)
static void gen_tuple_fields(genfn_t & g, struct_info_t * info, list_t<ast_node_t*> & values, int tmp)
{
    for (int i = 0; i < info->fields.count; i++)
    {
        field_info_t & f = info->fields[i];
        ast_node_t * v = values[i];
        expect(g, v, f.type);
        type_t * t = gen_expr(g, v);
        if (f.type->kind == TYPE_STRUCT || f.type->kind == TYPE_ARRAY)
        {
            if (!type_equal(t, f.type))
                error_at(v->pos, "cannot use '%s' as '%s'", type_to_string(t), type_to_string(f.type));
        }
        else convert_or_error(g, t, f.type, v->pos);
        emit(g, IR_LOCAL_ADDR, tmp + f.offset);
        emit_store(g, f.type);
        emit(g, IR_POP);
        note_move(g, v, f.type);
    }
}

static type_t * gen_expr_now(genfn_t & g, ast_node_t * node)
{
    if (node->kind == AST_INDEX) // pt_t[n] / T[n]: a heap array, not indexing
        if (ast_node_t * et = index_as_type(g, node))
            return gen_new_array(g, et, node->children[1], node->pos);
    switch (node->kind)
    {
        case AST_INT_LIT:
            emit(g, IR_PUSH_INT, node->int_val);
            return type_prim(node->op && str_eq(node->op, "u") ? TYPE_UINT : TYPE_INT);

        case AST_FLOAT_LIT:
        {
            int64_t bits;
            memcpy(&bits, &node->float_val, 8);
            emit(g, IR_PUSH_INT, bits);
            return type_prim(TYPE_FLOAT);
        }

        case AST_BOOL_LIT:
            emit(g, IR_PUSH_INT, node->int_val);
            return type_prim(TYPE_BOOL);

        case AST_NULL_LIT:
            emit(g, IR_PUSH_INT, 0);
            return type_ptr(type_prim(TYPE_VOID));

        case AST_STR_LIT:
            emit(g, IR_PUSH_STR, intern_string(*g.sema, node->str_val, node->str_len));
            return type_ptr(type_prim(TYPE_CHAR));

        case AST_FSTRING:
            return gen_fstring(g, node);

        case AST_NEW_ARRAY:
            return gen_new_array(g, node->children[0], node->children[1], node->pos);

        case AST_NAMED_ARG:
            error_at(node->pos, "named argument '%s = ...' needs a call to a declared function "
                     "(not a builtin or a function value)", node->name);

        case AST_IDENT:
        {
            local_t * local = find_local(g, node->name);
            global_var_t * global = local ? 0 : find_global(*g.sema, node->name);
            if (local || global)
            {
                type_t * t = gen_addr(g, node);
                return load_value(g, t);
            }
            if (is_pack_ident(g, node))
                error_at(node->pos, "'%s' is the function's ...pack: use %s.len, %s.values[i] "
                         "or for (let v in %s)", node->name, node->name, node->name, node->name);
            constant_t * c = find_constant(*g.sema, node->name); // enum member
            if (c)
            {
                emit(g, IR_PUSH_INT, c->value);
                return type_prim(TYPE_INT);
            }
            int vi = find_variant(g, node->name); // a variant without values: `none`
            if (vi >= 0) { list_t<ast_node_t*> none = {}; return gen_variant(g, vi, none, node); }
            // maybe a function used as a value (the first declaration with the name)
            int first[4];
            int nh = func_heads(*g.sema, node->name, first);
            type_t * cfn = nh ? c_fn_expected(g, node) : 0;
            if (cfn) // a callback: the overload C's arguments pick
            {
                list_t<bool> lv = {};
                for (int k = 0; k < cfn->params.count; k++) push(lv, false);
                candidate_t cand;
                if (!resolve_overload(*g.sema, node->name, cfn->params, lv, false, node->pos, false, &cand))
                    error_at(node->pos, "no '%s' takes what C passes: %s", node->name, type_to_string(cfn));
                free(lv.items);
                return gen_c_entry(g, get_instance(*g.sema, cand.node, cand.bindings, node->pos), cfn, node->pos);
            }
            for (int i = nh ? first[0] : -1; i >= 0; i = -1)
            {
                ast_node_t * fn = g.sema->func_srcs[i];
                if (fn->template_params.count || is_variadic(fn))
                    error_at(node->pos, "cannot take the address of %s '%s' "
                             "(call it, or wrap it in a lambda)",
                             is_variadic(fn) ? "variadic function" : "template", node->name);
                list_t<binding_t> none = {};
                func_inst_t * inst = get_instance(*g.sema, fn, none, node->pos);
                emit(g, IR_PUSH_FUNC, inst->index);
                return func_type_of(inst);
            }
            error_at(node->pos, "unknown identifier '%s'%s", node->name, module_hint(*g.sema, node->name));
        }

        case AST_MEMBER: case AST_ARROW: case AST_INDEX:
        {
            if (node->kind == AST_MEMBER && is_pack_ident(g, node->children[0]) && str_eq(node->name, "len"))
            {
                emit(g, IR_PUSH_INT, g.inst->pack_count);
                return type_prim(TYPE_INT);
            }
            if (ast_node_t * e = pack_index(g, node)) return gen_expr(g, e);
            if (node->kind == AST_INDEX && infer_type(g, node->children[0])->kind == TYPE_STRUCT
                && !is_bytes(infer_type(g, node->children[0])) && !is_simd(unconst(infer_type(g, node->children[0]))))
            {
                type_t * r = gen_operator_call(g, "[]", node->children[0], node->children[1], node->pos);
                if (r->kind != TYPE_PTR) return r; // operator[] returning a value
                emit_null_check(g, node->pos);
                return load_value(g, r->inner);
            }
            type_t * t = gen_addr(g, node);
            return load_value(g, t);
        }

        case AST_CALL:
        {
            bool addr = g.ref_addr == 1;
            g.ref_addr = 0;
            type_t * t = gen_call(g, node);
            if (t->kind != TYPE_REF) return t;  // T&: the call returned an address
            node->ref_call = true;
            if (addr) { g.ref_addr = 2; return t->inner; }
            return load_value(g, t->inner);
        }
        case AST_BINOP:   return gen_binop(g, node);
        case AST_ASSIGN:  return gen_assign(g, node);
        case AST_LAMBDA:  return gen_lambda(g, node);
        case AST_POSTOP:
            if (str_eq(node->op, "?")) return gen_try(g, node);
            if (str_eq(node->op, "unwrap"))
            {
                type_t * t = gen_expr(g, node->children[0]);
                return wrapped_value(t) ? emit_unwrap(g, t, node->pos) : t;
            }
            return gen_incdec(g, node, true);
        case AST_MATCH:   return gen_match(g, node);

        case AST_UNOP:
        {
            const char * op = node->op;
            if (str_eq(op, "-") || str_eq(op, "~")) unwrap_operand(g, node, 0);
            if (str_eq(op, "&"))
            {
                type_t * t = gen_addr(g, node->children[0]);
                return type_ptr(t);
            }
            if (str_eq(op, "*"))
            {
                if (infer_type(g, node->children[0])->kind == TYPE_STRUCT)
                {
                    type_t * r = gen_operator_call(g, "*", node->children[0], 0, node->pos);
                    if (r->kind != TYPE_PTR) return r;
                    emit_null_check(g, node->pos);
                    return load_value(g, r->inner);
                }
                type_t * t = gen_addr(g, node); // gen_addr handles the deref
                return load_value(g, t);
            }
            if (str_eq(op, "++") || str_eq(op, "--"))
                return gen_incdec(g, node, false);
            if (str_eq(op, "!") && is_struct_node(g, node->children[0]) && logical_plain(g, "!", node->children[0], 0))
            {
                gen_expr(g, truth_of(g, node->children[0])); // !v: not __bool__(v) / __len__(v) == 0
                emit(g, IR_LNOT);
                return type_prim(TYPE_BOOL);
            }
            if ((str_eq(op, "-") || str_eq(op, "~")) && vec_type(infer_type(g, node->children[0])))
                return gen_simd_unary(g, op[0] == '-' ? SV_NEG : SV_NOT, node->children[0], node->pos, op);
            if (infer_type(g, node->children[0])->kind == TYPE_STRUCT) // -v -> operator-(v)
                return gen_operator_call(g, op, node->children[0], 0, node->pos);

            type_t * t = gen_expr(g, node->children[0]);
            if (str_eq(op, "-"))
            {
                if (is_float_type(t)) { emit(g, IR_FNEG); return t; }
                if (!is_int_family(t)) error_at(node->pos, "cannot negate '%s'", type_to_string(t));
                emit(g, IR_NEG);
                return t->kind == TYPE_UINT ? t : type_prim(TYPE_INT);
            }
            if (str_eq(op, "!"))
            {
                gen_truthy(g, t);
                emit(g, IR_LNOT);
                return type_prim(TYPE_BOOL);
            }
            if (str_eq(op, "~"))
            {
                if (!is_int_family(t)) error_at(node->pos, "'~' needs an integer");
                emit(g, IR_BNOT);
                return t->kind == TYPE_UINT ? t : type_prim(TYPE_INT); // ~ on a small type promotes, as in C
            }
            error_at(node->pos, "unsupported unary operator '%s'", op);
        }

        case AST_TERNARY:
        {
            int l_else = new_label(g);
            int l_end  = new_label(g);
            gen_branch(g, node->children[0], l_else, false);

            type_t * at = infer_type(g, node->children[1]);
            type_t * bt = infer_type(g, node->children[2]);
            type_t * common = at;
            if (!type_equal(at, bt))
            {
                if (is_number(at) && is_number(bt))
                    common = common_type(at, bt);
                else if (at->kind == TYPE_PTR && bt->kind == TYPE_PTR)
                    common = at->inner->kind == TYPE_VOID ? bt : at;
                else
                    error_at(node->pos, "ternary branches have different types ('%s' vs '%s')",
                             type_to_string(at), type_to_string(bt));
            }
            type_t * t1 = gen_expr(g, node->children[1]);
            emit_conversion(g, t1, common);
            emit(g, IR_JMP, l_end);
            emit(g, IR_LABEL, l_else);
            type_t * t2 = gen_expr(g, node->children[2]);
            emit_conversion(g, t2, common);
            emit(g, IR_LABEL, l_end);
            return common;
        }

        case AST_CAST:
        {
            type_t * to = resolve_type(*g.sema, node->children[0], g.bindings);
            if (node->children[1]->kind == AST_INIT_LIST) // pt_t{1, 2}: built in a temporary
            {
                int tmp = alloc_temp_of(g, to);
                gen_init_target(g, to, node->children[1], node->pos, addr_t{ IR_LOCAL_ADDR, tmp, false, 0 });
                emit(g, IR_LOCAL_ADDR, tmp);
                return load_value(g, to);
            }
            if (is_simd(unconst(to))) return gen_simd_cast(g, unconst(to), node->children[1], node->pos);
            if (to->kind == TYPE_FUNC && to->c_abi) expect(g, node->children[1], to); // (extern fn(...))callback
            type_t * from = gen_expr(g, node->children[1]);
            if (type_equal(from, to)) return to;
            if (from->kind == TYPE_FUNC && to->kind == TYPE_FUNC && from->c_abi != to->c_abi)
                error_at(node->pos, "a .cp function value can't be cast to a C function pointer (or back): "
                                    "name the function itself where C expects it");
            if (is_number(from) && is_number(to)) { emit_conversion(g, from, to); return to; }
            if (is_float_type(to) || is_float_type(from))
                error_at(node->pos, "cannot cast '%s' to '%s'", type_to_string(from), type_to_string(to));
            if (to->kind == TYPE_STRUCT || from->kind == TYPE_STRUCT)
                error_at(node->pos, "cannot cast between struct types");
            if (is_int_family(to)) emit_conversion(g, type_prim(TYPE_INT), to); // a pointer's bits, narrowed
            return to; // int <-> uint <-> ptr conversions are free
        }

        case AST_SIZEOF:
        {
            type_t * t = resolve_type(*g.sema, node->children[0], g.bindings);
            emit(g, IR_PUSH_INT, type_size(t));
            return type_prim(TYPE_INT);
        }

        case AST_TUPLE_LIT: // (a, b) -> a value of the anonymous struct "(A, B)"
        {
            list_t<type_t*> types = {};
            for (int i = 0; i < node->children.count; i++)
            {
                type_t * t = infer_type(g, node->children[i]);
                if (t->kind == TYPE_REF) t = t->inner;
                if (t->kind == TYPE_VOID)
                    error_at(node->children[i]->pos, "tuple elements cannot be void");
                push(types, t);
            }
            type_t * tt = tuple_type(*g.sema, types);
            free(types.items);

            int tmp = alloc_temp_of(g, tt);
            gen_tuple_fields(g, tt->strct, node->children, tmp);
            emit(g, IR_LOCAL_ADDR, tmp);
            return tt;
        }

        case AST_INIT_LIST:
            error_at(node->pos, "initializer lists are only valid as initializers "
                     "(let has no target type to build)");

        default:
            error_at(node->pos, "invalid expression");
    }
    return 0;
}

