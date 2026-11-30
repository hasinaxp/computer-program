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
// ============================================================================

#pragma once

// a variable's state: 0 live, else line << 2 | FREED / MAYBE
enum { FL_FREED = 1, FL_MAYBE = 2 };

struct flow_state_t
{
    list_t<int> v;    // per variable id
    bool        dead; // no path reaches here (after return / break / continue / exit)
};

struct flow_loop_t
{
    flow_state_t brk, cont; // merged states at the loop's break / continue
    bool         is_switch; // continue goes past it, to the enclosing loop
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
};

static void flow_copy(flow_state_t & to, const flow_state_t & from)
{
    to.v.count = 0;
    for (int i = 0; i < from.v.count; i++) push(to.v, from.v.items[i]);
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
        if (a != b) flow_set(into, i, ((a ? a : b) & ~3) | FL_MAYBE);
    }
}

static bool flow_same(const flow_state_t & a, const flow_state_t & b)
{
    if (a.dead != b.dead) return false;
    int n = a.v.count > b.v.count ? a.v.count : b.v.count;
    for (int i = 0; i < n; i++)
        if ((i < a.v.count ? a.v.items[i] : 0) != (i < b.v.count ? b.v.items[i] : 0)) return false;
    return true;
}

static void flow_free_state(flow_state_t & s) { free(s.v.items); s.v = {}; }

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

static void flow_ident(flow_t & f, ast_node_t * n, bool freeing)
{
    int id = flow_lookup(f, n->name);
    if (id < 0 || f.cur.dead) return;
    int s = flow_get(f.cur, id);
    if (s && f.report)
    {
        bool maybe = (s & 3) == FL_MAYBE;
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

static bool is_type_node(ast_node_t * n) { return n->kind >= AST_TYPE_NAME && n->kind <= AST_TYPE_TUPLE; }

static void flow_expr(flow_t & f, ast_node_t * n)
{
    switch (n->kind)
    {
        case AST_IDENT: flow_ident(f, n, false); return;
        case AST_LAMBDA: case AST_SIZEOF: return; // runs later / not evaluated
        case AST_ASSIGN:
        {
            ast_node_t * lhs = n->children[0];
            flow_expr(f, n->children[1]);
            if (lhs->kind == AST_IDENT && str_eq(n->op, "="))
            {
                int id = flow_lookup(f, lhs->name);
                if (id >= 0 && !f.cur.dead) flow_set(f.cur, id, 0); // a new value: live
            }
            else flow_expr(f, lhs);
            return;
        }
        case AST_UNOP: // &p is the variable's address, not its value
            if (str_eq(n->op, "&") && n->children[0]->kind == AST_IDENT) return;
            break;
        case AST_BINOP:
            if (str_eq(n->op, "&&") || str_eq(n->op, "||")) // the right side may not run
            {
                flow_expr(f, n->children[0]);
                flow_state_t skip = {};
                flow_copy(skip, f.cur);
                flow_expr(f, n->children[1]);
                flow_merge(f.cur, skip);
                flow_free_state(skip);
                return;
            }
            if ((str_eq(n->op, "==") || str_eq(n->op, "!=")) // p != null reads no freed memory
                && (n->children[0]->kind == AST_NULL_LIT || n->children[1]->kind == AST_NULL_LIT)
                && (n->children[0]->kind == AST_IDENT || n->children[1]->kind == AST_IDENT)) return;
            break;
        case AST_TERNARY:
        {
            flow_expr(f, n->children[0]);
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
            if (callee->kind != AST_IDENT) flow_expr(f, callee);
            else flow_ident(f, callee, false);
            for (int i = 1; i < n->children.count; i++)
            {
                ast_node_t * a = n->children[i];
                while (frees && i == 1 && a->kind == AST_CAST) a = a->children[1];
                if (frees && i == 1 && a->kind == AST_IDENT) flow_ident(f, a, true);
                else flow_expr(f, a);
            }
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
    if (cond && cond->kind != AST_NOP) flow_expr(f, cond);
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
            for (int i = 0; i < n->children.count; i++)
                if (!is_type_node(n->children[i]) && n->children[i]->kind != AST_NOP) flow_expr(f, n->children[i]);
            flow_declare(f, n, 0, n->name);
            return;
        case AST_LET_TUPLE:
            flow_expr(f, n->children[0]);
            for (int k = 0; k < n->template_params.count; k++) flow_declare(f, n, k, n->template_params[k]);
            return;
        case AST_IF:
        {
            flow_expr(f, n->children[0]);
            flow_state_t other = {};
            flow_copy(other, f.cur);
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
            for (int i = 0; i + 1 < n->children.count; i++) flow_expr(f, n->children[i]);
            flow_declare(f, n, 0, n->name);
            flow_loop(f, 0, n->children[n->children.count - 1], 0, false);
            break;
        case AST_SWITCH:
        {
            flow_expr(f, n->children[0]);
            flow_state_t start = {};
            flow_copy(start, f.cur);
            bool has_default = false;
            push(f.loops, flow_loop_t{});
            f.loops[f.loops.count - 1].brk.dead = f.loops[f.loops.count - 1].cont.dead = true;
            f.loops[f.loops.count - 1].is_switch = true;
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
            for (int i = 0; i < n->children.count; i++) flow_expr(f, n->children[i]);
            f.cur.dead = true;
            return;
        case AST_BREAK: case AST_CONTINUE:
        {
            int k = f.loops.count - 1;
            if (n->kind == AST_CONTINUE) while (k >= 0 && f.loops[k].is_switch) k--;
            if (k >= 0) flow_merge(n->kind == AST_BREAK ? f.loops[k].brk : f.loops[k].cont, f.cur);
            f.cur.dead = true;
            return;
        }
        case AST_DEFER: return; // runs at scope exit (free there is checked in ir.hpp)
        default: return;
    }
    f.names.count = f.ids.count = mark;
}

// check `fn` (a function or lambda node) before it is generated
static void analyze_function(ast_node_t * fn)
{
    flow_t f = {};
    f.report = true;
    ast_node_t * params = func_params_node(fn);
    for (int i = 0; i < params->children.count; i++)
        flow_declare(f, params->children[i], 0, params->children[i]->name);
    flow_stmt(f, func_body_node(fn));
    free(f.names.items); free(f.ids.items); free(f.id_of.keys); free(f.id_of.vals);
    flow_free_state(f.cur);
    free(f.loops.items);
}
