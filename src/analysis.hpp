// ============================================================================
//  analysis.hpp - flow-sensitive checks on a function's syntax tree
//
//  free tracking: every local pointer is live, freed or maybe freed at each
//  point of the function. `free(p)` (and `realloc(p, n)`) frees p; assigning
//  p again makes it live. where paths join (after an if, a loop, a switch,
//  a match, && / ||, ?:) the states merge: freed on one path and live on the
//  other is "maybe freed". freeing or using a freed or maybe freed pointer is
//  an error, so these don't compile:
//
//      if (c) free(p); free(p)              // double free on one path
//      if (c) { free(p) } print(p[0])       // use after free on one path
//      for (let i in 0..2) free(p)          // freed again on the 2nd turn
//
//  `if (c) { free(p); p = null }` is the way to free on one path only.
//  loops are walked until their state stops changing (silently), then once
//  more reporting. names are tracked only (no aliases: q = p is a new value),
//  lambda and defer bodies are not followed (they run at another time).
//
//  leak tracking, on the same walk: a local that receives `alloc(...)` *holds*
//  that block until it is freed or its value goes anywhere at all: returned,
//  assigned, stored, put in an initializer, captured, its address taken, used
//  in a defer, or passed to a function that might keep it (a pointer
//  parameter the callee only reads - param_keep_code - is a loan, and so are
//  p[i], p->f, *p and comparisons). a block still held where it can no longer
//  be reached is a leak, and doesn't compile:
//
//      let p = alloc(64); if (bad) return -1; ...; free(p)   // the return leaks p
//      for (...) { let t = alloc(n); work(t) }               // each turn leaks t
//      let p = alloc(8); p = alloc(16)                        // the first block is lost
//
//  only what is certain is reported: held on one path and not on another is
//  no longer tracked, `if (!p) return` knows p holds nothing there, and main's
//  own returns are exempt (the process ends: freeing there is wasted work).
//  the check costs nothing at run time: it only reads the tree.
// ============================================================================

#pragma once

// a variable's state: 0 live, else line << 2 | FREED / MAYBE (freed on that
// line) / HELD (holds the block alloc'd on that line, and nothing else has it)
enum { FL_FREED = 1, FL_MAYBE = 2, FL_HELD = 3 };

struct flow_state_t
{
    list_t<int> v;    // per variable id
    list_t<int> b;    // per variable id: its borrow, (1 + source id) << 2 | 1 'S' / 2 'H' (0: none)
    bool        dead; // no path reaches here (after return / break / continue / exit)
};

struct flow_loop_t
{
    flow_state_t brk, cont; // merged states at the loop's break / continue
    bool         is_switch; // continue goes past it, to the enclosing loop
    int          mark;      // names declared from here on are left behind by break / continue
};

struct flow_t
{
    list_t<const char*> names; // the scope stack: visible names ...
    list_t<int>         ids;   // ... and their variable ids
    ptrmap_t            id_of; // declaring node -> first id
    int                 nids;
    flow_state_t        cur;
    list_t<flow_loop_t> loops;
    bool                report;
    sema_t *            sema;
    list_t<char>        track;   // per variable id: a plain local, never captured / deferred / addressed
    list_t<src_pos_t>   held_at; // per variable id: the alloc it holds
    bool                is_main;
    int                 base;    // names.count after the parameters
    list_t<char>        kind;    // per variable id: 'P' a pointer, 'V' a value, 'R' a & parameter, 0 unknown
    list_t<const char*> why;     // per variable id: how its borrow went bad
    list_t<int>         walking; // ids a for-in is walking
};

template<typename T> static T & flow_at(list_t<T> & l, int id) { while (l.count <= id) push(l, T()); return l[id]; }
static int  flow_src(flow_t & f, int id)  { return id < f.cur.b.count ? (f.cur.b[id] >> 2) - 1 : -1; } // -1: none
static char flow_mode(flow_t & f, int id) { int m = id < f.cur.b.count ? f.cur.b[id] & 3 : 0; return m == 1 ? 'S' : m == 2 ? 'H' : 0; }
static void flow_set_src(flow_t & f, int id, int src, char mode)
{
    flow_at(f.cur.b, id) = src < 0 ? 0 : (src + 1) << 2 | (mode == 'S' ? 1 : 2);
}

static void flow_copy(flow_state_t & to, const flow_state_t & from)
{
    to.v.count = 0;
    for (int i = 0; i < from.v.count; i++) push(to.v, from.v.items[i]);
    to.b.count = 0;
    for (int i = 0; i < from.b.count; i++) push(to.b, from.b.items[i]);
    to.dead = from.dead;
}

static int flow_get(flow_state_t & s, int id) { return id < s.v.count ? s.v[id] : 0; }

static void flow_set(flow_state_t & s, int id, int val)
{
    while (s.v.count <= id) push(s.v, 0);
    s.v[id] = val;
}

// into = into joined with from
static void flow_merge(flow_state_t & into, const flow_state_t & from)
{
    if (from.dead) return;
    if (into.dead) { flow_copy(into, from); return; }
    int n = into.v.count > from.v.count ? into.v.count : from.v.count;
    for (int i = 0; i < n; i++)
    {
        int a = i < into.v.count ? into.v[i] : 0, b = i < from.v.count ? from.v.items[i] : 0;
        if (a == b) continue;
        bool ha = (a & 3) == FL_HELD, hb = (b & 3) == FL_HELD;
        if (ha && hb) continue;                                  // held either way
        if (ha || hb)
        {
            int other = ha ? b : a;                              // not held there: freed, or never had it
            flow_set(into, i, other ? (other & ~3) | FL_MAYBE : 0);
        }
        else flow_set(into, i, ((a ? a : b) & ~3) | FL_MAYBE);
    }
    for (int i = 0; i < into.b.count; i++) // a borrow from different places on two paths: not followed
        if (i >= from.b.count || into.b[i] != from.b.items[i]) into.b[i] = 0;
}

static bool flow_same(const flow_state_t & a, const flow_state_t & b)
{
    if (a.dead != b.dead) return false;
    int n = a.v.count > b.v.count ? a.v.count : b.v.count;
    for (int i = 0; i < n; i++)
        if ((i < a.v.count ? a.v.items[i] : 0) != (i < b.v.count ? b.v.items[i] : 0)) return false;
    n = a.b.count > b.b.count ? a.b.count : b.b.count;
    for (int i = 0; i < n; i++)
        if ((i < a.b.count ? a.b.items[i] : 0) != (i < b.b.count ? b.b.items[i] : 0)) return false;
    return true;
}

static void flow_free_state(flow_state_t & s) { free(s.v.items); s.v = {}; free(s.b.items); s.b = {}; }

static int flow_lookup(flow_t & f, const char * name)
{
    for (int i = f.names.count - 1; i >= 0; i--) if (str_eq(f.names[i], name)) return f.ids[i];
    return -1;
}

// declare `name` (the k-th name `node` declares): a fresh, live variable
static void flow_declare(flow_t & f, ast_node_t * node, int k, const char * name)
{
    int * first = ptrmap_find(f.id_of, node);
    if (!first) { ptrmap_put(f.id_of, node, f.nids); f.nids += 8; first = ptrmap_find(f.id_of, node); }
    int id = *first + (k < 8 ? k : 7);
    push(f.names, name);
    push(f.ids, id);
    if (!f.cur.dead) flow_set(f.cur, id, 0);
}

// a use of variable n. `freeing`: by free / realloc. `loan`: only read through
// (p[i], p->f, a compare, an argument the callee doesn't keep); any other use
// hands its value on, and a held block is then someone else's to free
static void flow_ident(flow_t & f, ast_node_t * n, bool freeing, bool loan = false)
{
    int id = flow_lookup(f, n->name);
    if (id < 0 || f.cur.dead) return;
    int s = flow_get(f.cur, id);
    if ((s & 3) == FL_HELD)
    {
        if (freeing) flow_set(f.cur, id, n->pos.line << 2 | FL_FREED);
        else if (!loan) flow_set(f.cur, id, 0);
        return;
    }
    if (s && f.report)
    {
        bool maybe = (s & 3) == FL_MAYBE;
        if (id < f.why.count && f.why[id])
            error_at(n->pos, maybe ? "'%s' may be dangling (on some path): %s" : "'%s' is dangling: %s", n->name, f.why[id]);
        if (freeing)
            error_at(n->pos, maybe ? "double free: '%s' may already be freed (on line %d, on some path; "
                                     "set it to null after that free)"
                                   : "double free: '%s' was already freed on line %d", n->name, s >> 2);
        error_at(n->pos, maybe ? "use of '%s', which may be freed (on line %d, on some path; "
                                 "set it to null after that free)"
                               : "use of '%s' after free (freed on line %d)", n->name, s >> 2);
    }
    if (freeing) flow_set(f.cur, id, n->pos.line << 2 | FL_FREED);
}

static void flow_stmt(flow_t & f, ast_node_t * n);
static void flow_expr(flow_t & f, ast_node_t * n);

static bool is_type_node(ast_node_t * n) { return n->kind >= AST_TYPE_NAME && n->kind <= AST_TYPE_TUPLE; }

// ---- leak tracking ------------------------------------------------------------

static ast_node_t * skip_ptr_casts(ast_node_t * e)
{
    while (e->kind == AST_CAST && e->children[0]->kind == AST_TYPE_PTR) e = e->children[1];
    return e;
}

// an expression that only reads through a pointer variable
static void flow_loan(flow_t & f, ast_node_t * n)
{
    ast_node_t * e = skip_ptr_casts(n);
    if (e->kind == AST_IDENT) flow_ident(f, e, false, true);
    else flow_expr(f, n);
}

// every variable named under n is out of the leak check for good: a defer or
// a lambda uses it at another time, or its address went somewhere
static void flow_untrack(flow_t & f, ast_node_t * n)
{
    if (n->kind == AST_IDENT)
    {
        int id = flow_lookup(f, n->name);
        if (id < 0) return;
        if (id < f.track.count) f.track[id] = 0;
        if ((flow_get(f.cur, id) & 3) == FL_HELD) flow_set(f.cur, id, 0);
        return;
    }
    for (int i = 0; i < n->children.count; i++) flow_untrack(f, n->children[i]);
}

// `alloc(n)` / `(T *)alloc(n)`: a block nothing else knows about yet
static bool flow_is_alloc(flow_t & f, ast_node_t * e)
{
    e = skip_ptr_casts(e);
    return e->kind == AST_CALL && e->children[0]->kind == AST_IDENT && flow_lookup(f, e->children[0]->name) < 0
        && (str_eq(e->children[0]->name, "alloc") || str_eq(e->children[0]->name, "allocate"));
}

static void flow_hold(flow_t & f, int id, src_pos_t pos)
{
    if (f.cur.dead || id >= f.track.count || !f.track[id]) return;
    flow_set(f.cur, id, pos.line << 2 | FL_HELD);
    while (f.held_at.count <= id) push(f.held_at, pos);
    f.held_at[id] = pos;
}

// the variables declared from names[from] on are about to be out of reach:
// one that still holds its block leaks it
static void flow_leaks(flow_t & f, int from, const char * how)
{
    if (!f.report || f.cur.dead) return;
    for (int i = from; i < f.names.count; i++)
        if ((flow_get(f.cur, f.ids[i]) & 3) == FL_HELD)
            error_at(f.held_at[f.ids[i]], "memory leak: '%s' is never freed: %s (free it there, write "
                     "'defer free(%s)' right after the alloc, or use %s so it is freed automatically)",
                     f.names[i], how, f.names[i], "'T[n]'");
}

// is argument k of a call to `name` only on loan? yes when it is a variable
// holding a block and every function of that name takes it as a pointer it
// just reads (anything else, or a name the walk can't find, counts as kept)
static bool flow_arg_loaned(flow_t & f, const char * name, int k, ast_node_t * arg)
{
    ast_node_t * e = skip_ptr_casts(arg);
    if (e->kind != AST_IDENT || flow_lookup(f, name) >= 0) return false;
    int id = flow_lookup(f, e->name);
    if (id < 0 || (flow_get(f.cur, id) & 3) != FL_HELD) return false;
    if (str_eq(name, "len")) return true; // the builtin: reads the string
    sema_t & sema = *f.sema;
    int found = 0;
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (!fn->name || !str_eq(fn->name, name)) continue;
        ast_node_t * params = func_params_node(fn);
        int np = params->children.count, kk = k;
        bool pack = is_variadic(fn) && kk >= np - 1;
        if (pack) kk = np - 1;
        if (kk >= np) continue; // too few parameters: not the overload called
        found++;
        ast_node_t * pt = params->children[kk]->children.count ? params->children[kk]->children[0] : 0;
        while (pt && pt->kind == AST_TYPE_CONST) pt = pt->children[0];
        if (!pack && (!pt || pt->kind != AST_TYPE_PTR)) return false; // a T&, a template T, an int: can't tell
        if (param_keep_code(sema, fn, kk) != 0) return false;
    }
    return found > 0;
}

// the variable an `if` condition proves null in one branch: !p, p == null (then), p, p != null (else)
static int flow_null_test(flow_t & f, ast_node_t * c, bool * in_then)
{
    ast_node_t * v = 0;
    *in_then = false;
    if (c->kind == AST_IDENT) v = c;
    else if (c->kind == AST_UNOP && str_eq(c->op, "!") && c->children[0]->kind == AST_IDENT) { v = c->children[0]; *in_then = true; }
    else if (c->kind == AST_BINOP && (str_eq(c->op, "==") || str_eq(c->op, "!=")))
    {
        ast_node_t * a = c->children[0], * b = c->children[1];
        if (a->kind == AST_NULL_LIT && b->kind == AST_IDENT) v = b;
        if (b->kind == AST_NULL_LIT && a->kind == AST_IDENT) v = a;
        *in_then = str_eq(c->op, "==");
    }
    return v ? flow_lookup(f, v->name) : -1;
}

// ---- borrows: pointers and views into a variable's storage --------------------
//
// a local *borrows* from v when it is set to &v, &v.f, &v[i], or to what a
// call returns that points into its argument v: ds.view(v), v.slice(1, 3),
// d.front(), m.get(k) (found from the callee's body: it returns a pointer or
// a view built from that parameter). the borrow dangles when v's storage goes:
//   - v is passed to a call that may move its storage: one that reallocates
//     or frees a pointer field of it, or reassigns it, or passes it on to one
//     that does (push, insert, reserve, a hashmap's set - not clear, pop, sort)
//   - v is freed (free / realloc) when the borrow is a copy of its pointer
//   - v's block ends while the borrow is still in scope
// and using it after that, on any path, is an error. like the free tracking,
// it is all decided from the tree: nothing runs at run time.

// the name a call calls, and *shift = 1 for x.f(...) (x is argument 0)
static const char * call_name(sema_t & sema, ast_node_t * call, int * shift)
{
    ast_node_t * c = call->children[0];
    *shift = 0;
    if (c->kind == AST_IDENT) return c->name;
    if ((c->kind == AST_MEMBER || c->kind == AST_ARROW) && c->children.count)
    {
        ast_node_t * r = c->children[0];
        if (r->kind == AST_IDENT)
        {
            const char * q = str_format("%s.%s", r->name, c->name); // ds.view(v): a module's function
            if (strmap_find(sema.func_by_name, q)) return q;
        }
        *shift = 1;
        return c->name;
    }
    return 0;
}

static int call_nargs(ast_node_t * call, int shift) { return call->children.count - 1 + shift; }

static ast_node_t * call_arg(ast_node_t * call, int shift, int k)
{
    if (shift && k == 0) return call->children[0]->children[0];
    ast_node_t * a = call->children[k + 1 - shift];
    return a->kind == AST_NAMED_ARG ? 0 : a;
}

static bool same_base_name(const char * a, const char * b)
{
    a = bare_name(a); b = bare_name(b);
    while (*a && *a == *b && *a != '<') { a++; b++; }
    return (*a == 0 || *a == '<') && (*b == 0 || *b == '<');
}

static ast_node_t * strip_ref_const(ast_node_t * t)
{
    while (t && (t->kind == AST_TYPE_CONST || t->kind == AST_TYPE_REF)) t = t->children[0];
    return t;
}

// the struct a type node names (through &, const and one *), or 0
static ast_node_t * struct_of_type(sema_t & sema, ast_node_t * t)
{
    t = strip_ref_const(t);
    if (t && t->kind == AST_TYPE_PTR) t = strip_ref_const(t->children[0]);
    if (!t || t->kind != AST_TYPE_NAME) return 0;
    for (int i = 0; i < sema.struct_srcs.count; i++)
        if (sema.struct_srcs[i]->name && same_base_name(sema.struct_srcs[i]->name, t->name)) return sema.struct_srcs[i];
    return 0;
}

static bool field_is_ptr(ast_node_t * st, const char * name)
{
    for (int i = 0; i < st->children.count; i++)
    {
        ast_node_t * fd = st->children[i];
        if (fd->kind == AST_FIELD && fd->name && str_eq(fd->name, name) && fd->children.count)
            return strip_ref_const(fd->children[0])->kind == AST_TYPE_PTR;
    }
    return false;
}

// a pointer, or a struct that holds pointers and owns nothing (no _on_destroy): data_view
static bool is_view_type(sema_t & sema, ast_node_t * t)
{
    t = strip_ref_const(t);
    if (!t) return false;
    if (t->kind == AST_TYPE_PTR) return true;
    ast_node_t * st = t->kind == AST_TYPE_NAME ? struct_of_type(sema, t) : 0;
    if (!st) return false;
    bool ptr = false;
    for (int i = 0; i < st->children.count; i++)
        if (st->children[i]->kind == AST_FIELD && field_is_ptr(st, st->children[i]->name)) ptr = true;
    if (!ptr) return false;
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (!fn->name || !str_eq(bare_name(fn->name), "_on_destroy")) continue;
        ast_node_t * ps = func_params_node(fn);
        if (ps->children.count && ps->children[0]->children.count
            && struct_of_type(sema, ps->children[0]->children[0]) == st) return false; // owns its storage
    }
    return true;
}

// does some function `name` (with a body and a k-th parameter) pass test(fn, k)?
// memoized per name and test
template<typename F> static bool any_overload(sema_t & sema, strmap_t & memo, const char * name, int k, F test)
{
    const char * key = str_format("%s#%d", name, k);
    if (int * m = strmap_find(memo, key)) return *m;
    strmap_put(memo, key, 0); // recursion: no
    const char * b = bare_name(name);
    bool qualified = b != name, r = false;
    for (int i = 0; i < sema.func_srcs.count && !r; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (fn->kind != AST_FUNC || !fn->name || fn->children.count < 3) continue;
        if (qualified ? !str_eq(fn->name, name) : !str_eq(bare_name(fn->name), b)) continue;
        if (k < func_params_node(fn)->children.count && test(fn, k)) r = true;
    }
    strmap_put(memo, key, r);
    return r;
}

static strmap_t g_moves_memo, g_borrow_memo;
static bool returns_borrow_of(sema_t & sema, const char * name, int k);

// the variable (is_var) whose storage e points into, or whose pointer e copies.
// *how: 'I' its value (p, p + 1), 'A' an address in it (&v[i]; *deref: through
// [] or ->), 'M' a field's value (v.items, only when `members`), 'C' a call's
// result that points into it
template<typename V> static ast_node_t * borrow_of(sema_t & sema, ast_node_t * e, V is_var,
                                                   char * how, bool * deref, bool members)
{
    *deref = false;
    for (;;)
    {
        while (e->kind == AST_CAST && e->children[0]->kind == AST_TYPE_PTR) e = e->children[1];
        switch (e->kind)
        {
            case AST_IDENT: *how = 'I'; return is_var(e->name) ? e : 0;
            case AST_UNOP:
            {
                if (!str_eq(e->op, "&")) return 0;
                ast_node_t * x = e->children[0];
                while (x->kind == AST_MEMBER || x->kind == AST_ARROW || x->kind == AST_INDEX)
                {
                    if (x->kind != AST_MEMBER) *deref = true;
                    x = x->children[0];
                }
                *how = 'A';
                return x->kind == AST_IDENT && is_var(x->name) ? x : 0;
            }
            case AST_MEMBER: case AST_ARROW:
            {
                if (!members) return 0;
                ast_node_t * x = e;
                while (x->kind == AST_MEMBER || x->kind == AST_ARROW) x = x->children[0];
                *how = 'M';
                return x->kind == AST_IDENT && is_var(x->name) ? x : 0;
            }
            case AST_BINOP:
                if (!str_eq(e->op, "+") && !str_eq(e->op, "-")) return 0;
                if (ast_node_t * r = borrow_of(sema, e->children[0], is_var, how, deref, members)) return r;
                e = e->children[1];
                continue;
            case AST_TERNARY:
                if (ast_node_t * r = borrow_of(sema, e->children[1], is_var, how, deref, members)) return r;
                e = e->children[2];
                continue;
            case AST_CAST: // data_view<T>{v.items, n}
                if (e->children[1]->kind != AST_INIT_LIST) return 0;
                e = e->children[1];
                continue;
            case AST_INIT_LIST: case AST_TUPLE_LIT:
                for (int i = 0; i < e->children.count; i++)
                {
                    ast_node_t * c = e->children[i];
                    if (c->kind == AST_INIT_ITEM) c = c->children[0];
                    if (ast_node_t * r = borrow_of(sema, c, is_var, how, deref, members)) return r;
                }
                return 0;
            case AST_CALL:
            {
                int shift;
                const char * name = call_name(sema, e, &shift);
                if (!name) return 0;
                for (int k = 0; k < call_nargs(e, shift); k++)
                {
                    ast_node_t * a = call_arg(e, shift, k);
                    char h; bool d;
                    ast_node_t * r = a ? borrow_of(sema, a, is_var, &h, &d, members) : 0;
                    if (r && returns_borrow_of(sema, name, k)) { *how = 'C'; return r; }
                }
                return 0;
            }
            default: return 0;
        }
    }
}

static void collect_kind(ast_node_t * n, int kind, list_t<ast_node_t*> & out)
{
    if (n->kind == AST_LAMBDA || n->is_lambda) return;
    if (n->kind == kind) push(out, n);
    for (int i = 0; i < n->children.count; i++) collect_kind(n->children[i], kind, out);
}

// does fn return a pointer or view into its k-th parameter (or a copy of it)?
static bool returns_borrow(sema_t & sema, ast_node_t * fn, int k)
{
    if (!is_view_type(sema, fn->children[0])) return false;
    list_t<const char*> vars = {};
    push(vars, func_params_node(fn)->children[k]->name);
    auto is_var = [&](const char * n) { return name_in(vars, n); };
    list_t<ast_node_t*> decls = {}, rets = {};
    collect_kind(func_body_node(fn), AST_VAR, decls);
    collect_kind(func_body_node(fn), AST_RETURN, rets);
    char how; bool deref;
    for (int pass = 0; pass < 3; pass++) // let d = view(v); return d
        for (int i = 0; i < decls.count; i++)
        {
            ast_node_t * init = decls[i]->children.count ? decls[i]->children[decls[i]->children.count - 1] : 0;
            if (init && !is_type_node(init) && !name_in(vars, decls[i]->name)
                && borrow_of(sema, init, is_var, &how, &deref, true)) push(vars, decls[i]->name);
        }
    bool r = false;
    for (int i = 0; i < rets.count && !r; i++)
        for (int j = 0; j < rets[i]->children.count && !r; j++)
            r = borrow_of(sema, rets[i]->children[j], is_var, &how, &deref, true) != 0;
    free(vars.items); free(decls.items); free(rets.items);
    return r;
}

static bool returns_borrow_of(sema_t & sema, const char * name, int k)
{
    return any_overload(sema, g_borrow_memo, name, k, [&](ast_node_t * fn, int kk) { return returns_borrow(sema, fn, kk); });
}

static bool is_free_name(const char * name)
{
    return str_eq(bare_name(name), "free") || str_eq(bare_name(name), "realloc");
}

static bool moves_param(sema_t & sema, ast_node_t * fn, int k);

static bool call_moves(sema_t & sema, const char * name, int k)
{
    if (is_free_name(name)) return k == 0;
    return any_overload(sema, g_moves_memo, name, k, [&](ast_node_t * fn, int kk) { return moves_param(sema, fn, kk); });
}

// the variable argument a is (v, &v, (T *)v; for free also v.items), or 0
static ast_node_t * call_arg_var(ast_node_t * a, bool freeing)
{
    while (a->kind == AST_CAST) a = a->children[1];
    if (a->kind == AST_UNOP && str_eq(a->op, "&")) a = a->children[0];
    if (freeing) while (a->kind == AST_MEMBER || a->kind == AST_ARROW) a = a->children[0];
    return a->kind == AST_IDENT ? a : 0;
}

static bool body_moves(sema_t & sema, ast_node_t * n, const char * p, ast_node_t * st)
{
    if (n->kind == AST_LAMBDA || n->is_lambda) return false;
    if (n->kind == AST_ASSIGN)
    {
        ast_node_t * l = n->children[0];
        if (l->kind == AST_IDENT && str_eq(l->name, p)) return true;              // v = ...
        if ((l->kind == AST_MEMBER || l->kind == AST_ARROW) && l->children[0]->kind == AST_IDENT
            && str_eq(l->children[0]->name, p) && st && field_is_ptr(st, l->name)) return true; // v.items = ...
    }
    if (n->kind == AST_CALL)
    {
        int shift;
        const char * name = call_name(sema, n, &shift);
        for (int k = 0; name && k < call_nargs(n, shift); k++)
        {
            ast_node_t * a = call_arg(n, shift, k);
            ast_node_t * v = a ? call_arg_var(a, is_free_name(name)) : 0;
            if (v && str_eq(v->name, p) && call_moves(sema, name, k)) return true;
        }
    }
    for (int i = 0; i < n->children.count; i++)
        if (body_moves(sema, n->children[i], p, st)) return true;
    return false;
}

// may fn move the storage its k-th parameter (a non-const & or *) refers to?
static bool moves_param(sema_t & sema, ast_node_t * fn, int k)
{
    ast_node_t * param = func_params_node(fn)->children[k];
    ast_node_t * t = param->children.count ? param->children[0] : 0;
    if (!t || (t->kind != AST_TYPE_REF && t->kind != AST_TYPE_PTR)) return false;
    if (t->children[0]->kind == AST_TYPE_CONST) return false;
    return body_moves(sema, func_body_node(fn), param->name, struct_of_type(sema, t));
}

// what a declared variable is, from its type or initializer
static char flow_kind_of(flow_t & f, ast_node_t * type, ast_node_t * init)
{
    while (type && type->kind == AST_TYPE_CONST) type = type->children[0];
    if (type && is_type_node(type))
        return type->kind == AST_TYPE_PTR ? 'P' : type->kind == AST_TYPE_REF ? 'R' : type->kind == AST_TYPE_FUNC ? 0 : 'V';
    if (!init) return 0;
    switch (init->kind)
    {
        case AST_FSTRING: case AST_NEW_ARRAY: return 'V'; // owns a block freed when its scope ends
        case AST_STR_LIT: case AST_NULL_LIT: return 'P';
        case AST_INIT_LIST: case AST_TUPLE_LIT: case AST_INT_LIT: case AST_FLOAT_LIT: case AST_BOOL_LIT: return 'V';
        case AST_CAST: return init->children[0]->kind == AST_TYPE_PTR ? 'P' : 'V';
        case AST_UNOP: return str_eq(init->op, "&") ? 'P' : 0;
        case AST_IDENT: { int id = flow_lookup(f, init->name); return id >= 0 ? flow_at(f.kind, id) : 0; }
        case AST_CALL:
        {
            if (flow_is_alloc(f, init)) return 'P';
            int shift;
            const char * name = call_name(*f.sema, init, &shift);
            if (!name) return 0;
            char k = 0;
            for (int i = 0; i < f.sema->func_srcs.count; i++)
            {
                ast_node_t * fn = f.sema->func_srcs[i];
                if (!fn->name || !str_eq(bare_name(fn->name), bare_name(name))) continue;
                ast_node_t * rt = strip_ref_const(fn->children[0]);
                if (!rt || name_in(fn->template_params, rt->name ? rt->name : "")) return 0; // T: anything
                char c = rt->kind == AST_TYPE_PTR ? 'P' : rt->kind == AST_TYPE_NAME ? 'V' : 0;
                if (k && c != k) return 0;
                k = c;
            }
            return k;
        }
        default: return 0;
    }
}

// what e borrows: *src its source variable, *mode 'S' or 'H', *how (see borrow_of)
static bool flow_borrow(flow_t & f, ast_node_t * e, int * src, char * mode, char * how)
{
    bool deref;
    ast_node_t * x = borrow_of(*f.sema, e, [&](const char * n) { return flow_lookup(f, n) >= 0; }, how, &deref, false);
    if (!x) return false;
    int id = flow_lookup(f, x->name);
    char k = flow_at(f.kind, id);
    int s = flow_src(f, id);
    if (s >= 0 && (*how != 'A' || deref)) { *src = s; *mode = flow_mode(f, id); return true; } // through a borrow
    if (*how == 'I')
    {
        if (k != 'P') return false; // a copy of a value borrows nothing
        *src = id; *mode = 'H';
        return true;
    }
    *src = id;
    *mode = *how == 'A' && !deref ? 'S' : k == 'V' || k == 'R' ? 'S' : 'H';
    return true;
}

// variable id now borrows from what e points into (or nothing)
static void flow_set_borrow(flow_t & f, int id, ast_node_t * e)
{
    int src; char mode, how;
    bool b = e && flow_borrow(f, e, &src, &mode, &how) && src != id;
    flow_set_src(f, id, b ? src : -1, mode);
    flow_at(f.why, id) = 0;
}

// variable id gets a new value: copies of its old pointer are not about it any more
static void flow_new_value(flow_t & f, int id)
{
    for (int b = 0; b < f.cur.b.count; b++)
        if (flow_src(f, b) == id && flow_mode(f, b) == 'H') f.cur.b[b] = 0;
}

// the borrows of variable src with a mode in `modes` dangle from here
static void flow_invalidate(flow_t & f, int src, const char * modes, int line, const char * why)
{
    if (f.cur.dead) return;
    for (int b = 0; b < f.cur.b.count; b++)
        if (flow_src(f, b) == src && strchr(modes, flow_mode(f, b)))
        {
            flow_set(f.cur, b, line << 2 | FL_FREED);
            flow_at(f.why, b) = why;
        }
}

static const char * flow_name_of(flow_t & f, int id)
{
    for (int i = f.ids.count - 1; i >= 0; i--) if (f.ids[i] == id) return f.names[i];
    return "?";
}

// after call n: the variables it may move the storage of (push(v), free(p))
static void flow_call_moves(flow_t & f, ast_node_t * n)
{
    int shift;
    const char * name = call_name(*f.sema, n, &shift);
    if (!name || (n->children[0]->kind == AST_IDENT && flow_lookup(f, name) >= 0)) return;
    bool freeing = is_free_name(name);
    for (int k = 0; k < call_nargs(n, shift); k++)
    {
        ast_node_t * a = call_arg(n, shift, k);
        ast_node_t * v = a ? call_arg_var(a, freeing) : 0;
        int id = v ? flow_lookup(f, v->name) : -1;
        if (id < 0 || !call_moves(*f.sema, name, k)) continue;
        if (f.report && !f.cur.dead)
            for (int w = 0; w < f.walking.count; w++)
                if (f.walking[w] == id)
                    error_at(n->pos, "%s() may move the items of '%s' while a 'for ... in %s' walks them "
                             "(collect the changes and apply them after the loop)", bare_name(name), v->name, v->name);
        flow_invalidate(f, id, freeing ? "H" : "SH", n->pos.line, freeing
            ? str_format("it points into '%s', freed on line %d", v->name, n->pos.line)
            : str_format("it points into '%s', whose items may have moved in %s() on line %d (get it again after that call)",
                         v->name, bare_name(name), n->pos.line));
    }
}

static void flow_expr(flow_t & f, ast_node_t * n)
{
    switch (n->kind)
    {
        case AST_IDENT: flow_ident(f, n, false); return;
        case AST_SIZEOF: return; // not evaluated
        case AST_LAMBDA: flow_untrack(f, n); return; // runs later, with what it captured
        case AST_ASSIGN:
        {
            ast_node_t * lhs = n->children[0];
            flow_expr(f, n->children[1]);
            if (lhs->kind == AST_IDENT && str_eq(n->op, "="))
            {
                int id = flow_lookup(f, lhs->name);
                if (id >= 0 && !f.cur.dead)
                {
                    int s = flow_get(f.cur, id);
                    if ((s & 3) == FL_HELD && f.report)
                        error_at(n->pos, "memory leak: assigning to '%s' loses the block it got from alloc "
                                 "on line %d, which was never freed (free it first)", lhs->name, s >> 2);
                    flow_set(f.cur, id, 0); // a new value: live
                    if (flow_is_alloc(f, n->children[1])) flow_hold(f, id, n->children[1]->pos);
                }
                if (id >= 0)
                {
                    flow_new_value(f, id);
                    flow_set_borrow(f, id, n->children[1]);
                }
                else if (f.report) // a global: it outlives every local
                {
                    int src; char mode, how;
                    if (flow_borrow(f, n->children[1], &src, &mode, &how) && mode == 'S' && flow_at(f.kind, src) != 'R')
                        error_at(n->pos, "storing a pointer into '%s' in '%s' leaves it dangling: '%s' is gone "
                                 "when this function returns", flow_name_of(f, src), lhs->name, flow_name_of(f, src));
                }
            }
            else flow_expr(f, lhs);
            return;
        }
        case AST_UNOP:
            if (str_eq(n->op, "&") && n->children[0]->kind == AST_IDENT) // the variable's address, not its value
            {
                flow_untrack(f, n->children[0]);
                return;
            }
            if (str_eq(n->op, "*") || str_eq(n->op, "!")) { flow_loan(f, n->children[0]); return; }
            break;
        case AST_INDEX:
            flow_loan(f, n->children[0]);
            for (int i = 1; i < n->children.count; i++) flow_expr(f, n->children[i]);
            return;
        case AST_MEMBER:
            if (n->children.count) flow_loan(f, n->children[0]);
            return;
        case AST_BINOP:
            if (str_eq(n->op, "&&") || str_eq(n->op, "||")) // the right side may not run
            {
                flow_loan(f, n->children[0]);
                flow_state_t skip = {};
                flow_copy(skip, f.cur);
                flow_loan(f, n->children[1]);
                flow_merge(f.cur, skip);
                flow_free_state(skip);
                return;
            }
            if ((str_eq(n->op, "==") || str_eq(n->op, "!=")) // p != null reads no freed memory
                && (n->children[0]->kind == AST_NULL_LIT || n->children[1]->kind == AST_NULL_LIT)
                && (n->children[0]->kind == AST_IDENT || n->children[1]->kind == AST_IDENT)) return;
            if (str_eq(n->op, "==") || str_eq(n->op, "!=") || str_eq(n->op, "<") || str_eq(n->op, ">")
                || str_eq(n->op, "<=") || str_eq(n->op, ">="))
            {
                flow_loan(f, n->children[0]);
                flow_loan(f, n->children[1]);
                return;
            }
            break;
        case AST_TERNARY:
        {
            flow_loan(f, n->children[0]);
            flow_state_t other = {};
            flow_copy(other, f.cur);
            flow_expr(f, n->children[1]);
            flow_state_t a = f.cur; f.cur = other;
            flow_expr(f, n->children[2]);
            flow_merge(f.cur, a);
            flow_free_state(a);
            return;
        }
        case AST_CALL:
        {
            ast_node_t * callee = n->children[0];
            bool frees = callee->kind == AST_IDENT && n->children.count >= 2 && flow_lookup(f, callee->name) < 0
                      && (str_eq(callee->name, "free") || str_eq(callee->name, "realloc"));
            if (callee->kind == AST_IDENT) flow_ident(f, callee, false, true);
            else if (callee->kind == AST_MEMBER && callee->children.count) flow_expr(f, callee->children[0]); // x.f(...): x is an argument
            else flow_expr(f, callee);
            for (int i = 1; i < n->children.count; i++)
            {
                ast_node_t * a = n->children[i];
                while (frees && i == 1 && a->kind == AST_CAST) a = a->children[1];
                if (frees && i == 1 && a->kind == AST_IDENT) flow_ident(f, a, true);
                else if (callee->kind == AST_IDENT && flow_arg_loaned(f, callee->name, i - 1, n->children[i]))
                    flow_loan(f, n->children[i]);
                else flow_expr(f, a);
            }
            flow_call_moves(f, n);
            return;
        }
        case AST_MATCH:
        {
            flow_expr(f, n->children[0]);
            flow_state_t start = {}, out = {};
            flow_copy(start, f.cur);
            out.dead = true;
            for (int i = 1; i < n->children.count; i++)
            {
                ast_node_t * arm = n->children[i];
                flow_copy(f.cur, start);
                int mark = f.names.count;
                for (int k = 0; k < arm->template_params.count; k++)
                    flow_declare(f, arm, k, arm->template_params[k]);
                if (arm->children[0]->kind == AST_BLOCK) flow_stmt(f, arm->children[0]);
                else flow_expr(f, arm->children[0]);
                f.names.count = f.ids.count = mark;
                flow_merge(out, f.cur);
            }
            if (n->children.count == 1) flow_copy(out, start);
            flow_copy(f.cur, out);
            flow_free_state(start); flow_free_state(out);
            return;
        }
        default: break;
    }
    for (int i = 0; i < n->children.count; i++)
        if (!is_type_node(n->children[i])) flow_expr(f, n->children[i]);
}

// one turn of a loop from f.cur: the condition, the body, continues, the step.
// `exit` gets the states that leave the loop
static void flow_turn(flow_t & f, ast_node_t * cond, ast_node_t * body, ast_node_t * step,
                      bool forever, flow_state_t & exit)
{
    push(f.loops, flow_loop_t{});
    f.loops[f.loops.count - 1].brk.dead = f.loops[f.loops.count - 1].cont.dead = true;
    f.loops[f.loops.count - 1].mark = f.names.count;
    if (cond && cond->kind != AST_NOP) flow_loan(f, cond);
    flow_copy(exit, f.cur);
    if (forever) exit.dead = true;
    flow_stmt(f, body);
    flow_loop_t lp = pop(f.loops);
    flow_merge(f.cur, lp.cont);
    if (step && step->kind != AST_NOP) flow_expr(f, step);
    flow_merge(exit, lp.brk);
    flow_free_state(lp.brk); flow_free_state(lp.cont);
}

// a loop: walked silently until the state at its top stops changing, then
// once more reporting. `forever`: only a break leaves it
static void flow_loop(flow_t & f, ast_node_t * cond, ast_node_t * body, ast_node_t * step, bool forever)
{
    bool report = f.report;
    flow_state_t entry = {}, top = {}, exit = {};
    flow_copy(entry, f.cur);
    flow_copy(top, f.cur);
    f.report = false;
    for (int pass = 0; pass < 50; pass++)
    {
        flow_copy(f.cur, top);
        flow_turn(f, cond, body, step, forever, exit);
        flow_merge(f.cur, entry); // the next turn starts from here, or it is the first
        bool stable = flow_same(f.cur, top);
        flow_copy(top, f.cur);
        if (stable) break;
    }
    f.report = report;
    flow_copy(f.cur, top);
    flow_turn(f, cond, body, step, forever, exit);
    flow_copy(f.cur, exit);
    flow_free_state(entry); flow_free_state(top); flow_free_state(exit);
}

static bool is_exit_call(ast_node_t * e)
{
    return e->kind == AST_CALL && e->children[0]->kind == AST_IDENT
        && (str_eq(e->children[0]->name, "exit") || str_eq(e->children[0]->name, "process_exit")
            || str_eq(e->children[0]->name, "__panic"));
}

static void flow_stmt(flow_t & f, ast_node_t * n)
{
    int mark = f.names.count;
    switch (n->kind)
    {
        case AST_BLOCK:
            for (int i = 0; i < n->children.count; i++) flow_stmt(f, n->children[i]);
            if (n->op && str_eq(n->op, "no_scope")) return;
            break;
        case AST_EXPR_STMT:
            flow_expr(f, n->children[0]);
            if (is_exit_call(n->children[0])) f.cur.dead = true;
            return;
        case AST_VAR:
        {
            ast_node_t * init = 0;
            for (int i = 0; i < n->children.count; i++)
                if (!is_type_node(n->children[i]) && n->children[i]->kind != AST_NOP) flow_expr(f, init = n->children[i]);
            flow_declare(f, n, 0, n->name);
            int id = flow_lookup(f, n->name);
            flow_at(f.kind, id) = flow_kind_of(f, n->children.count && is_type_node(n->children[0]) ? n->children[0] : 0, init);
            flow_new_value(f, id); // declared again (a loop's next turn)
            flow_set_borrow(f, id, init);
            while (f.track.count <= id) push(f.track, (char)0);
            f.track[id] = 1; // a plain local: its block can be followed
            if (init && flow_is_alloc(f, init)) flow_hold(f, id, init->pos);
            return;
        }
        case AST_LET_TUPLE:
            flow_expr(f, n->children[0]);
            for (int k = 0; k < n->template_params.count; k++) flow_declare(f, n, k, n->template_params[k]);
            return;
        case AST_IF:
        {
            flow_loan(f, n->children[0]);
            flow_state_t other = {};
            flow_copy(other, f.cur);
            bool in_then;
            int nul = flow_null_test(f, n->children[0], &in_then); // null there: it holds nothing
            if (nul >= 0 && !f.cur.dead && (flow_get(f.cur, nul) & 3) == FL_HELD) flow_set(in_then ? f.cur : other, nul, 0);
            flow_stmt(f, n->children[1]);
            if (n->children.count > 2)
            {
                flow_state_t a = f.cur; f.cur = other; other = a;
                flow_stmt(f, n->children[2]);
            }
            flow_merge(f.cur, other);
            flow_free_state(other);
            return;
        }
        case AST_WHILE:
        {
            ast_node_t * c = n->children[0];
            flow_loop(f, c, n->children[1], 0, (c->kind == AST_BOOL_LIT || c->kind == AST_INT_LIT) && c->int_val);
            return;
        }
        case AST_FOR:
            if (n->children[0]->kind != AST_NOP) flow_stmt(f, n->children[0]);
            flow_loop(f, n->children[1], n->children[3], n->children[2], n->children[1]->kind == AST_NOP);
            break;
        case AST_FOR_IN:
        {
            for (int i = 0; i + 1 < n->children.count; i++) flow_expr(f, n->children[i]);
            ast_node_t * over = n->children[0];
            int walk = over->kind == AST_IDENT ? flow_lookup(f, over->name) : -1;
            flow_declare(f, n, 0, n->name);
            flow_set_borrow(f, flow_lookup(f, n->name), 0);
            if (walk >= 0) push(f.walking, walk);
            flow_loop(f, 0, n->children[n->children.count - 1], 0, false);
            if (walk >= 0) f.walking.count--;
            break;
        }
        case AST_SWITCH:
        {
            flow_expr(f, n->children[0]);
            flow_state_t start = {};
            flow_copy(start, f.cur);
            bool has_default = false;
            push(f.loops, flow_loop_t{});
            f.loops[f.loops.count - 1].brk.dead = f.loops[f.loops.count - 1].cont.dead = true;
            f.loops[f.loops.count - 1].is_switch = true;
            f.loops[f.loops.count - 1].mark = f.names.count;
            f.cur.dead = true;
            for (int i = 1; i < n->children.count; i++)
            {
                ast_node_t * c = n->children[i];
                has_default |= c->kind == AST_DEFAULT;
                flow_merge(f.cur, start); // jumped to, or fallen into
                for (int s = c->kind == AST_CASE ? 1 : 0; s < c->children.count; s++) flow_stmt(f, c->children[s]);
            }
            flow_loop_t lp = pop(f.loops);
            flow_merge(f.cur, lp.brk);
            if (!has_default) flow_merge(f.cur, start);
            flow_free_state(lp.brk); flow_free_state(lp.cont); flow_free_state(start);
            break;
        }
        case AST_RETURN:
            for (int i = 0; i < n->children.count; i++)
            {
                int src; char mode, how;
                if (f.report && !f.cur.dead && flow_borrow(f, n->children[i], &src, &mode, &how)
                    && how == 'C' && mode == 'S' && flow_at(f.kind, src) == 'V')
                    error_at(n->children[i]->pos, "returning a view into '%s' leaves it dangling: '%s' is gone when "
                             "this function returns (return a copy, e.g. to_vector / to_str)",
                             flow_name_of(f, src), flow_name_of(f, src));
            }
            for (int i = 0; i < n->children.count; i++) flow_expr(f, n->children[i]);
            if (!f.is_main) flow_leaks(f, 0, str_format("the return on line %d leaves it allocated", n->pos.line));
            f.cur.dead = true;
            return;
        case AST_BREAK: case AST_CONTINUE:
        {
            int k = f.loops.count - 1;
            if (n->kind == AST_CONTINUE) while (k >= 0 && f.loops[k].is_switch) k--;
            if (k >= 0)
            {
                flow_leaks(f, f.loops[k].mark, str_format("the %s on line %d leaves it allocated",
                                                          n->kind == AST_BREAK ? "break" : "continue", n->pos.line));
                flow_merge(n->kind == AST_BREAK ? f.loops[k].brk : f.loops[k].cont, f.cur);
            }
            f.cur.dead = true;
            return;
        }
        case AST_DEFER: flow_untrack(f, n); return; // runs at scope exit (free there is checked in ir.hpp)
        default: return;
    }
    if (!(f.is_main && mark <= f.base)) flow_leaks(f, mark, "it is still allocated when its block ends");
    for (int i = mark; i < f.names.count; i++) // what points into these is dangling from here
        flow_invalidate(f, f.ids[i], "S", n->pos.line, str_format("it points into '%s', whose block (line %d) has "
                        "ended", f.names[i], n->pos.line));
    f.names.count = f.ids.count = mark;
}

// check `fn` (a function or lambda node) before it is generated
static void analyze_function(sema_t & sema, ast_node_t * fn)
{
    flow_t f = {};
    f.report = true;
    f.sema = &sema;
    f.is_main = fn->kind == AST_FUNC && fn->name && str_eq(fn->name, "main");
    ast_node_t * params = func_params_node(fn);
    for (int i = 0; i < params->children.count; i++)
    {
        ast_node_t * pr = params->children[i];
        flow_declare(f, pr, 0, pr->name);
        flow_at(f.kind, flow_lookup(f, pr->name)) = flow_kind_of(f, pr->children.count ? pr->children[0] : 0, 0);
    }
    f.base = f.names.count;
    flow_stmt(f, func_body_node(fn));
    free(f.track.items); free(f.held_at.items);
    free(f.kind.items); free(f.why.items); free(f.walking.items);
    free(f.names.items); free(f.ids.items); free(f.id_of.keys); free(f.id_of.vals);
    flow_free_state(f.cur);
    free(f.loops.items);
}
