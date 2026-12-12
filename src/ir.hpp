#pragma once

// ============================================================================
//  ir.hpp
//
//  Statements, whole functions and the program -> ir: initializers, defer,
//  loops, switch (on char* lowered to str_eq chains), returns, then hoisting,
//  globals, main and the --emit-ir dump.
// ============================================================================

#include "expr.hpp"
#include "analysis.hpp"

// ---- initializer lists ------------------------------------------------------

// fill the object at `target` from `init`. the target address is re-emitted
// at each store, so it must be side effect free (see addr_t).
static void gen_init_target(genfn_t & g, type_t * type, ast_node_t * init, src_pos_t pos, addr_t target)
{
    if (is_bytes(type) && init->kind == AST_STR_LIT) // bytes<16> name = "bob": zero padded
    {
        if (init->str_len > type_size(type))
            error_at(pos, "the string is %d bytes: it doesn't fit %s", init->str_len, type_to_string(type));
        emit_addr(g, target);
        emit(g, IR_ZERO, type_size(type));
        emit(g, IR_POP);
        if (init->str_len)
        {
            emit(g, IR_PUSH_STR, intern_string(*g.sema, init->str_val, init->str_len));
            emit_addr(g, target);
            emit(g, IR_COPY, init->str_len);
            emit(g, IR_POP);
        }
        return;
    }
    if (init->kind != AST_INIT_LIST) // plain expression initializer
    {
        expect(g, init, type);
        type_t * vt;
        if (vec_type(type) && !vec_type(infer_type(g, init))) { gen_simd_operand(g, init, vec_type(type)); vt = type; } // f32x4 v = 1.0
        else vt = gen_expr(g, init);
        if (type->kind == TYPE_STRUCT && !is_wrapper(type) && wrapped_value(vt) && type_equal(wrapped_value(vt), type))
            vt = emit_unwrap(g, vt, pos); // metadata_t m = files.path.metadata(p): the struct (an ERR stops the program)
        if (type->kind != TYPE_STRUCT && type->kind != TYPE_ARRAY) convert_or_error(g, vt, type, pos);
        else if (!type_equal(vt, type))
            error_at(pos, "cannot initialize '%s' from '%s'", type_to_string(type), type_to_string(vt));
        emit_addr(g, target);
        emit_store(g, type);
        emit(g, IR_POP);
        note_move(g, init, type);
        return;
    }

    // zero everything first: {} and {0} mean "all zero", and partial
    // initializers leave the rest zeroed - like modern c++.
    emit_addr(g, target);
    emit(g, IR_ZERO, type_size(type));
    emit(g, IR_POP);

    if (is_bytes(type)) // {1, 2, 0xff}: one byte each
    {
        if (init->children.count > type->strct->bytes_n)
            error_at(init->pos, "too many initializers (%d) for %s", init->children.count, type_to_string(type));
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            if (item->name && item->name[0])
                error_at(item->pos, "designated initializers only apply to structs");
            addr_t at = target;
            at.offset += i;
            gen_init_target(g, type_prim(TYPE_BYTE), item->children[0], item->pos, at);
        }
    }
    else if (vec_type(type)) // {1, 2, 3, 4}: lane by lane (missing lanes stay 0)
    {
        type_t * lt = simd_lane_type(vec_type(type));
        int n = vec_type(type)->strct->simd_n;
        if (init->children.count > n)
            error_at(init->pos, "too many initializers (%d) for a %s", init->children.count, type_to_string(type));
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            if (item->name && item->name[0]) error_at(item->pos, "designated initializers only apply to structs");
            addr_t at = target;
            at.offset += i * type_size(lt);
            gen_init_target(g, lt, item->children[0], item->pos, at);
        }
    }
    else if (type->kind == TYPE_STRUCT)
    {
        struct_info_t * info = type->strct;
        int next_field = 0;
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            field_info_t * field;
            if (item->name && item->name[0]) // {.name = value}
            {
                field = find_field(info, item->name);
                if (!field) error_at(item->pos, "'%s' has no field '%s'", info->name, item->name);
                for (int fi = 0; fi < info->fields.count; fi++)
                    if (&info->fields[fi] == field) next_field = fi + 1;
            }
            else
            {
                if (next_field >= info->fields.count)
                    error_at(item->pos, "too many initializers for '%s'", info->name);
                field = &info->fields[next_field++];
            }
            // `0` in a brace initializer means "leave it zeroed", whatever the
            // field type (this is what makes the classic `= {0}` work).
            ast_node_t * value = item->children[0];
            if (value->kind == AST_INT_LIT && value->int_val == 0) continue;
            addr_t at = target;
            at.offset += field->offset;
            gen_init_target(g, field->type, value, item->pos, at);
        }
    }
    else if (type->kind == TYPE_ARRAY)
    {
        int es = type_size(type->inner);
        if (init->children.count > type->array_size)
            error_at(init->pos, "too many initializers (%d) for array of %d",
                     init->children.count, type->array_size);
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            if (item->name && item->name[0])
                error_at(item->pos, "designated initializers only apply to structs");
            addr_t at = target;
            at.offset += (int64_t)i * es;
            gen_init_target(g, type->inner, item->children[0], item->pos, at);
        }
    }
    else // scalar with braces: int x = {5}
    {
        if (init->children.count > 1)
            error_at(init->pos, "too many initializers for a scalar");
        if (init->children.count == 1)
            gen_init_target(g, type, init->children[0]->children[0], pos, target);
    }
}

// ---- defer ------------------------------------------------------------------

// emit the pending defers above `base`, newest first, without popping them
// (an early `return` must not steal them from the fallthrough path).
static void gen_defers(genfn_t & g, int base)
{
    if (g.defers.count <= base) return;
    bool saved_in = g.in_defer;
    g.in_defer = true;

    // a defer body cannot break/continue out of enclosing loops
    list_t<int> sb = g.break_labels, sc = g.continue_labels;
    list_t<int> sbd = g.break_defer_base, scd = g.continue_defer_base;
    g.break_labels = {}; g.continue_labels = {};
    g.break_defer_base = {}; g.continue_defer_base = {};

    // a defer's names resolve where it was written, not where it runs: a
    // `return` inside an inner block that declares its own `x` must not
    // change which `x` an outer defer means. (a fresh scope on top keeps
    // anything the defer body declares to this one emission.)
    for (int i = g.defers.count - 1; i >= base; i--)
    {
        scope_t * here = g.scope;
        scope_t * s = allocate<scope_t>(g_arena);
        s->parent = g.defer_scopes[i];
        g.scope = s;
        gen_stmt(g, g.defers[i]);
        g.scope = here;
    }

    free(g.break_labels.items); free(g.continue_labels.items);
    free(g.break_defer_base.items); free(g.continue_defer_base.items);
    g.break_labels = sb; g.continue_labels = sc;
    g.break_defer_base = sbd; g.continue_defer_base = scd;
    g.in_defer = saved_in;
}
// leave a block: run its defers (those above `base`) and drop them
static void end_defers(genfn_t & g, int base)
{
    gen_defers(g, base);
    g.defers.count = g.defer_scopes.count = base;
}

// where break (and continue, unless -1: a switch) jump from here on
static void enter_loop(genfn_t & g, int l_break, int l_continue)
{
    push(g.break_labels, l_break);
    push(g.break_defer_base, g.defers.count);
    if (l_continue < 0) return;
    push(g.continue_labels, l_continue);
    push(g.continue_defer_base, g.defers.count);
}

static void leave_loop(genfn_t & g, bool has_continue)
{
    pop(g.break_labels);
    pop(g.break_defer_base);
    if (!has_continue) return;
    pop(g.continue_labels);
    pop(g.continue_defer_base);
}

// the for-in variable, declared like C++'s range for (`in` for `:`). a reference
// (let& x, const let& x, T& x, const T& x) is the element itself: the returned
// local is it, set to the element's address each iteration. a value (let x,
// const let x, T x) is a fresh copy per iteration: the returned hidden local gets
// the element's address (by_addr) or the value itself (a range's counter), and the
// body becomes { T x = #el; body }, so copies, conversions, moves and destruction
// follow the usual declaration rules.
static local_t * for_in_var(genfn_t & g, ast_node_t * node, type_t * elem, ast_node_t ** body, bool by_addr = true)
{
    ast_node_t * vt = node->var_type;
    bool let = vt->kind == AST_NOP;
    type_t * rt = let ? 0 : resolve_type(*g.sema, vt, g.bindings);
    if (let ? strchr(vt->op, '&') != 0 : rt->kind == TYPE_REF)
    {
        if (!by_addr)
            error_at(node->pos, "a range gives values, not references: use 'let %s' or 'int %s'", node->name, node->name);
        type_t * want = !let ? rt->inner : str_eq(vt->op, "const let&") ? type_const(unconst(elem)) : elem;
        if (!type_equal(unconst(want), unconst(elem)))
            error_at(node->pos, "'%s' cannot refer to a '%s' element (use let& or a value type)",
                     type_to_string(type_ref(want)), type_to_string(elem));
        if (elem->is_const && !want->is_const)
            error_at(node->pos, "the elements are const: use 'const let& %s'", node->name);
        return add_local(g, node->name, type_ref(want), node->pos);
    }
    if (by_addr && needs_drop(*g.sema, elem))
        error_at(node->pos, "'%s' would copy a '%s' (it has _on_destroy): use 'let& %s' or 'const let& %s'",
                 node->name, type_to_string(elem), node->name, node->name);
    local_t * hid = add_local(g, str_format("#el%d", new_label(g)), by_addr ? type_ref(elem) : elem, node->pos, true);
    ast_node_t * var = make_node(AST_VAR, node->pos);
    var->name = node->name;
    if (let && str_eq(vt->op, "const let")) var->op = "const";
    add_child(var, let ? make_node(AST_NOP, node->pos) : vt);
    add_child(var, synth_ident(hid->name, node->pos));
    ast_node_t * block = make_node(AST_BLOCK, node->pos);
    add_child(block, var);
    add_child(block, *body);
    *body = block;
    return hid;
}

// for (let v in args): the body once per argument, v a reference to it
static void gen_pack_for(genfn_t & g, ast_node_t * node)
{
    ast_node_t * body = node->children[1];
    int l_end = new_label(g);
    for (int k = 0; k < g.inst->pack_count; k++)
    {
        push_scope(g);
        int dbase = g.defers.count;
        int l_next = new_label(g);
        enter_loop(g, l_end, l_next);
        ast_node_t * b = body;
        type_t * t = g.inst->param_types[g.inst->pack_first + k];
        local_t * var = for_in_var(g, node, t->kind == TYPE_REF ? t->inner : t, &b);
        gen_addr(g, pack_elem(g, k, node->pos));
        emit_set_local(g, var->offset);
        gen_stmt(g, b);
        leave_loop(g, true);
        emit(g, IR_LABEL, l_next);
        end_defers(g, dbase);
        pop_scope(g);
    }
    emit(g, IR_LABEL, l_end);
}
// ---- statements -------------------------------------------------------------

// an expression evaluated only for its effects. `x++` whose old value nobody
// reads is the same as `++x`, which needs no copy of the old value.
static void gen_discarded(genfn_t & g, ast_node_t * expr)
{
    type_t * t = expr->kind == AST_POSTOP && !str_eq(expr->op, "?") ? gen_incdec(g, expr, false) : gen_expr(g, expr);
    if (is_wrapper(t) && str_eq((t->kind == TYPE_REF ? t->inner : t)->strct->templ_name, "RESULT")) // an ignored RESULT: an ERR stops the program
    {
        type_t * ts[2] = { type_ptr(type_prim(TYPE_CHAR)), type_ptr(type_prim(TYPE_CHAR)) };
        const char * where = str_format("%s:%d", expr->pos.file ? expr->pos.file->path : "?", expr->pos.line);
        emit(g, IR_PUSH_STR, intern_string(*g.sema, where, (int)strlen(where)));
        emit_helper_call(g, "__unwrap_result", ts, 2, expr->pos, true);
    }
    if (needs_drop(*g.sema, t) && is_temporary(expr)) // a temporary nobody keeps: destroyed now
    {
        int tmp = alloc_temp(g, 8);
        emit_set_local(g, tmp);
        emit_destroy(g, t, addr_t{ IR_LOCAL_ADDR, tmp, true, 0 });
        return;
    }
    emit(g, IR_POP);
}

static void gen_var_stmt(genfn_t & g, ast_node_t * node)
{
    ast_node_t * type_node = node->children[0];
    ast_node_t * init = node->children.count > 1 ? node->children[1] : 0;

    type_t * type;
    if (type_node->kind == AST_NOP) // let: infer
    {
        if (!init || init->kind == AST_INIT_LIST)
            error_at(node->pos, "'let %s' cannot infer a type from an initializer list "
                     "(name the type instead)", node->name);
        type = infer_type(g, init);
        if (type_t * v = wrapped_value(type)) type = v; // let n = parse_int(s): the int (an ERR stops the program)
        if (type->kind == TYPE_VOID) error_at(node->pos, "cannot infer 'void' for '%s'", node->name);
        if (type->kind == TYPE_REF)  type = type->inner;
        type = unconst(type); // let copies the value: the copy is writable
        if (node->op && str_eq(node->op, "const")) type = type_const(type);
    }
    else
    {
        type = resolve_type(*g.sema, type_node, g.bindings);
        if (type->kind == TYPE_ARRAY && type->array_size == 0)
        {
            if (!init || init->kind != AST_INIT_LIST)
                error_at(node->pos, "array '%s[]' needs an initializer list to size it", node->name);
            type = type_array(type->inner, init->children.count);
        }
        if (type->kind == TYPE_VOID || type->kind == TYPE_REF)
            error_at(node->pos, "variables cannot be of type '%s'", type_to_string(type));
        if (type->is_const && !init)
            error_at(node->pos, "const '%s' needs an initializer", node->name);
    }

    bool owns = is_owning_expr(g, init);
    local_t * root = !owns && init ? auto_freed_root(g, init) : 0;
    local_t * local = add_local(g, node->name, type, node->pos);
    if (owns) local->auto_free = 'o';
    if (root) local->auto_free = root->auto_free == 'c' ? 'c' : 'a'; // let p = s: same rules, but it may move

    addr_t target = { IR_LOCAL_ADDR, local->offset, false, 0 };
    bool done = false;
    if (init && type->kind == TYPE_STRUCT && !is_bytes(type) && (init->kind == AST_CALL || init->kind == AST_BINOP)
        && !(is_wrapper(infer_type(g, init)) && !is_wrapper(type))) // a RESULT<T> into a T: unwrapped below
    {
        expect(g, init, type);
        type_t * vt = gen_into(g, init, target, &done); // T x = f(): f builds it in x
        if (!type_equal(vt, type))
            error_at(node->pos, "cannot initialize '%s' from '%s'", type_to_string(type), type_to_string(vt));
        if (!done) { emit_addr(g, target); emit_store(g, type); }
        emit(g, IR_POP);
    }
    else if (init) gen_init_target(g, type, init, node->pos, target);
    else // everything is zero initialized: no uninitialized memory, ever.
    {
        emit(g, IR_LOCAL_ADDR, local->offset);
        emit(g, IR_ZERO, type_size(type) < 8 ? 8 : type_size(type));
        emit(g, IR_POP);
    }

    own_value(g, node->name, node->pos);
    if (owns) // freed when the block ends, on every way out: an implicit defer
    {
        ast_node_t * call = synth_call("free", node->pos, synth_ident(node->name, node->pos));
        call->op = "auto";
        ast_node_t * stmt = make_node(AST_EXPR_STMT, node->pos);
        add_child(stmt, call);
        push(g.defers, stmt);
        push(g.defer_scopes, g.scope);
    }
}

static void gen_switch(genfn_t & g, ast_node_t * node)
{
    type_t * vt = infer_type(g, node->children[0]);
    bool is_string = vt->kind == TYPE_PTR && vt->inner->kind == TYPE_CHAR;
    if (!is_int_family(vt) && !is_string && vt->kind != TYPE_PTR)
        error_at(node->pos, "cannot switch on '%s'", type_to_string(vt));

    int tmp = alloc_temp(g, 8);
    gen_expr(g, node->children[0]);
    emit_set_local(g, tmp);

    int l_end = new_label(g);
    int l_default = -1;
    list_t<int> body_labels = {};
    for (int i = 1; i < node->children.count; i++)
    {
        push(body_labels, new_label(g));
        if (node->children[i]->kind == AST_DEFAULT) l_default = body_labels[i - 1];
    }
    int l_miss = l_default >= 0 ? l_default : l_end;

    // dense constant cases: one bounds check and a jump table, not a test per case
    bool table = !is_string && is_int_family(vt);
    bool uns = vt->kind == TYPE_UINT;
    int64_t lo = 0, hi = 0;
    int ncases = 0;
    for (int i = 1; i < node->children.count && table; i++)
    {
        ast_node_t * c = node->children[i];
        if (c->kind == AST_DEFAULT) continue;
        int64_t v = fold_const(*g.sema, c->children[0], &table);
        if (!ncases++) lo = hi = v;
        if (uns ? (uint64_t)v < (uint64_t)lo : v < lo) lo = v;
        if (uns ? (uint64_t)v > (uint64_t)hi : v > hi) hi = v;
    }
    uint64_t span = (uint64_t)hi - (uint64_t)lo; // entries - 1
    if (table && ncases >= 4 && span < 4096 && span + 1 <= 3 * (uint64_t)ncases)
    {
        int n = (int)span + 1;
        int * entry = (int *)malloc(sizeof(int) * (size_t)n);
        for (int k = 0; k < n; k++) entry[k] = l_miss;
        for (int i = node->children.count - 1; i >= 1; i--) // the first of equal cases wins
        {
            ast_node_t * c = node->children[i];
            bool ok;
            if (c->kind != AST_DEFAULT)
                entry[(uint64_t)fold_const(*g.sema, c->children[0], &ok) - (uint64_t)lo] = body_labels[i - 1];
        }
        for (int pass = 0; pass < 2; pass++) // (value - lo) < n, unsigned, then dispatch
        {
            emit_get_local(g, tmp);
            emit(g, IR_PUSH_INT, lo);
            emit(g, IR_SUB);
            if (pass == 1) break;
            emit(g, IR_PUSH_INT, n);
            emit(g, IR_ULT);
            emit(g, IR_JZ, l_miss);
        }
        emit(g, IR_JTABLE, n);
        for (int k = 0; k < n; k++) emit(g, IR_CASE, entry[k]);
        free(entry);
    }
    else
    {
        for (int i = 1; i < node->children.count; i++) // tests, in order
        {
            ast_node_t * c = node->children[i];
            if (c->kind == AST_DEFAULT) continue;
            emit_get_local(g, tmp);
            type_t * ct = gen_expr(g, c->children[0]);
            if (is_string)
            {
                if (ct->kind != TYPE_PTR || ct->inner->kind != TYPE_CHAR)
                    error_at(c->pos, "case label must be a string here");
                type_t * ts[] = { vt, vt };
                emit_helper_call(g, "str_eq", ts, 2, c->pos, true);
            }
            else
            {
                emit_conversion(g, ct, common_type(vt, ct));
                emit(g, IR_EQ);
            }
            emit(g, IR_JNZ, body_labels[i - 1]);
        }
        emit(g, IR_JMP, l_miss);
    }

    // bodies, in order (fallthrough works like c). a defer in a case body
    // belongs to that body: it runs when control leaves it - break, return,
    // or falling through into the next case - and only if it was reached.
    // (variables still share the switch's scope.)
    enter_loop(g, l_end, -1);
    for (int i = 1; i < node->children.count; i++)
    {
        ast_node_t * c = node->children[i];
        emit(g, IR_LABEL, body_labels[i - 1]);
        int dbase = g.defers.count;
        int first_stmt = c->kind == AST_CASE ? 1 : 0;
        for (int s = first_stmt; s < c->children.count; s++)
            gen_stmt(g, c->children[s]);
        end_defers(g, dbase);
    }
    leave_loop(g, false);
    emit(g, IR_LABEL, l_end);
    free(body_labels.items);
}

// for (let x in c) on anything but a range or a fixed array, python style:
//   __iter__(c) gives an iterator (or c is one: it has __next__); each
//   __next__(it) returns a pointer to the next element, null at the end, and
//   x is a reference to it. no __iter__: __len__(c) and c[i] (operator[]
//   returning a pointer), i from 0 to the length taken once.
static void gen_for_iter(genfn_t & g, ast_node_t * node)
{
    ast_node_t * src = node->children[0], * body = node->children[1];
    src_pos_t pos = node->pos;
    push_scope(g);
    int dbase = g.defers.count;
    int l_next = new_label(g), l_end = new_label(g);
    if (!is_lvalue_node(g, src)) // a temporary (for (let p in split(s, " "))) lives through the loop
    {
        ast_node_t * keep = make_node(AST_VAR, pos);
        keep->name = str_format("#src%d", l_next);
        add_child(keep, make_node(AST_NOP, pos));
        add_child(keep, src);
        gen_stmt(g, keep);
        src = synth_ident(keep->name, pos);
    }
    bool has_iter = resolves(g, "__iter__", src);
    if (has_iter || resolves(g, "__next__", src))
    {
        ast_node_t * it = src;
        if (has_iter) // let #itN = __iter__(c); an iterator itself is advanced in place
        {
            ast_node_t * var = make_node(AST_VAR, pos);
            var->name = str_format("#it%d", l_next);
            add_child(var, make_node(AST_NOP, pos));
            add_child(var, synth_call("__iter__", pos, src));
            gen_stmt(g, var);
            it = synth_ident(var->name, pos);
        }
        if (!resolves(g, "__next__", it))
            error_at(pos, "for-in: '%s' has no __next__ for the iterator __iter__ returned",
                     type_to_string(infer_type(g, it)));
        ast_node_t * next = synth_call("__next__", pos, it);
        type_t * pt = infer_type(g, next);
        if (pt->kind != TYPE_PTR)
            error_at(pos, "for-in: __next__ must return a pointer to the next element (null ends the loop), "
                     "not '%s'", type_to_string(pt));
        local_t * var = for_in_var(g, node, pt->inner, &body);
        emit(g, IR_LABEL, l_next);
        gen_expr(g, next);
        emit_set_local(g, var->offset);
        emit_get_local(g, var->offset);
        emit(g, IR_JZ, l_end);
        enter_loop(g, l_end, l_next);
        gen_stmt(g, body);
        leave_loop(g, true);
        emit(g, IR_JMP, l_next);
    }
    else
    {
        ast_node_t * zero = make_node(AST_INT_LIT, pos);
        if (!resolves(g, "__len__", src) || !resolves(g, "operator[]", src, zero))
            error_at(pos, "can't iterate '%s': for-in takes a..b, a fixed size array, or a type "
                     "with __iter__ / __next__ (or __len__ and operator[])", type_to_string(infer_type(g, src)));
        local_t * idx = add_local(g, str_format("#i%d", l_next), type_prim(TYPE_INT), pos, true);
        int end_tmp = alloc_temp(g, 8);
        type_t * nt = gen_expr(g, synth_call("__len__", pos, src));
        if (!is_int_family(nt)) error_at(pos, "for-in: __len__ must return an integer");
        emit_set_local(g, end_tmp);
        emit(g, IR_PUSH_INT, 0);
        emit_set_local(g, idx->offset);
        int l_cond = new_label(g);
        ast_node_t * elem = synth_op(AST_INDEX, 0, pos, src, synth_ident(idx->name, pos));
        type_t * et = infer_type(g, elem);
        local_t * var = for_in_var(g, node, et, &body);
        emit(g, IR_JMP, l_cond);
        int l_body = new_label(g);
        emit(g, IR_LABEL, l_body);
        gen_addr(g, elem);
        emit_set_local(g, var->offset);
        enter_loop(g, l_end, l_next);
        gen_stmt(g, body);
        leave_loop(g, true);
        emit(g, IR_LABEL, l_next);
        emit_get_local(g, idx->offset);
        emit(g, IR_PUSH_INT, 1);
        emit(g, IR_ADD);
        emit_set_local(g, idx->offset);
        emit(g, IR_LABEL, l_cond);
        emit_get_local(g, idx->offset);
        emit_get_local(g, end_tmp);
        emit(g, IR_LT);
        emit(g, IR_JNZ, l_body);
    }
    emit(g, IR_LABEL, l_end);
    end_defers(g, dbase);
    pop_scope(g);
}

// `__windows()` (also negated): the target is known now, so only its side of an
// `if` is generated - the other's code, and the C functions it calls, are not
// part of this program. 1 / 0, or -1 for any other condition.
static int target_test(ast_node_t * c)
{
    bool neg = false;
    while (c->kind == AST_UNOP && str_eq(c->op, "!")) { neg = !neg; c = c->children[0]; }
    if (c->kind != AST_CALL || c->children.count != 1 || c->children[0]->kind != AST_IDENT
        || !str_eq(c->children[0]->name, "__windows")) return -1;
    return (g_target_windows ? 1 : 0) ^ (neg ? 1 : 0);
}

// does statement s end in a return on every path?
static bool always_returns(ast_node_t * s)
{
    if (!s) return false;
    if (s->kind == AST_RETURN) return true;
    if (s->kind == AST_BLOCK) return s->children.count && always_returns(s->children[s->children.count - 1]);
    if (s->kind == AST_IF) return s->children.count > 2 && always_returns(s->children[1]) && always_returns(s->children[2]);
    return false;
}

static void gen_stmt(genfn_t & g, ast_node_t * node)
{
    if (node->kind == AST_RETURN && !g.in_return) // `if (x) return r` moves r on that path only
    {
        list_t<int> was = {}; // per scope: its local count, then their moved_line
        for (scope_t * s = g.scope; s; s = s->parent)
        {
            push(was, s->locals.count);
            for (int k = 0; k < s->locals.count; k++) push(was, s->locals[k].moved_line);
        }
        g.in_return = true;
        gen_stmt(g, node);
        g.in_return = false;
        int i = 0;
        for (scope_t * s = g.scope; s; s = s->parent) // the return may have added hidden locals
        {
            int n = was[i++];
            for (int k = 0; k < n; k++) s->locals[k].moved_line = was[i++];
        }
        free(was.items);
        return;
    }
    switch (node->kind)
    {
        case AST_NOP: return;

        case AST_BLOCK:
        {
            bool scoped = !(node->op && str_eq(node->op, "no_scope"));
            int dbase = g.defers.count;
            if (scoped) push_scope(g);
            for (int i = 0; i < node->children.count; i++)
            {
                ast_node_t * st = node->children[i];
                gen_stmt(g, st);
                // `if (__windows()) return ...`: the rest is the other target's code
                int t = st->kind == AST_IF ? target_test(st->children[0]) : -1;
                if (t >= 0 && always_returns(t ? st->children[1] : st->children.count > 2 ? st->children[2] : 0)) break;
            }
            if (scoped)
            {
                end_defers(g, dbase); // scope exit: run this block's defers
                pop_scope(g);
            }
            return;
        }

        case AST_DEFER:
            if (g.in_defer) error_at(node->pos, "defer inside defer is not allowed");
            {
                ast_node_t * st = node->children[0];
                ast_node_t * e = st->kind == AST_EXPR_STMT ? st->children[0] : st;
                if (e->kind == AST_CALL && e->children[0]->kind == AST_IDENT
                    && str_eq(e->children[0]->name, "free") && e->children.count == 2)
                {
                    check_free_arg(g, "free", e->children[1]); // also catches a second defer free
                    if (e->children[1]->kind == AST_IDENT)
                        if (local_t * l = find_local(g, e->children[1]->name)) l->auto_free = 'd';
                    e->op = "auto"; // checked here; runs at scope exit
                }
            }
            push(g.defers, node->children[0]);
            push(g.defer_scopes, g.scope);
            return;

        case AST_VAR: gen_var_stmt(g, node); return;

        case AST_DESTROY: // a value with _on_destroy leaves its scope: destroyed, unless moved away
        {
            local_t * l = find_local(g, node->name);
            int skip = new_label(g);
            bool ref = l->type->kind == TYPE_REF;
            emit_get_local(g, l->alive);
            emit(g, IR_JZ, skip);
            emit_destroy(g, ref ? l->type->inner : l->type, addr_t{ IR_LOCAL_ADDR, l->offset, ref, 0 });
            emit(g, IR_LABEL, skip);
            return;
        }

        case AST_LET_TUPLE: // let x, y = get_pos()
        {
            type_t * t = gen_expr(g, node->children[0]); // tuple address
            if (!is_tuple(t))
                error_at(node->pos, "'let a, b = ...' needs a call returning "
                         "multiple values (got '%s')", type_to_string(t));
            struct_info_t * info = t->strct;
            if (info->fields.count != node->template_params.count)
                error_at(node->pos, "call returns %d values, but %d names given",
                         info->fields.count, node->template_params.count);

            int tmp = alloc_temp(g, 8);
            emit_set_local(g, tmp); // the tuple's address
            for (int i = 0; i < info->fields.count; i++)
            {
                field_info_t & f = info->fields[i];
                local_t * local = add_local(g, node->template_params[i], f.type, node->pos);
                emit_get_local(g, tmp);
                if (f.offset) { emit(g, IR_PUSH_INT, f.offset); emit(g, IR_ADD); }
                load_value(g, f.type);
                emit(g, IR_LOCAL_ADDR, local->offset);
                emit_store(g, f.type);
                emit(g, IR_POP);
                own_value(g, node->template_params[i], node->pos);
            }
            return;
        }

        case AST_EXPR_STMT:
            gen_discarded(g, node->children[0]);
            return;

        case AST_IF:
        {
            int t = target_test(node->children[0]); // only this target's side exists
            if (t >= 0)
            {
                if (t) gen_stmt(g, node->children[1]);
                else if (node->children.count > 2) gen_stmt(g, node->children[2]);
                return;
            }
            int l_else = new_label(g);
            int l_end  = new_label(g);
            gen_branch(g, node->children[0], l_else, false);
            gen_stmt(g, node->children[1]);
            emit(g, IR_JMP, l_end);
            emit(g, IR_LABEL, l_else);
            if (node->children.count > 2) gen_stmt(g, node->children[2]);
            emit(g, IR_LABEL, l_end);
            return;
        }

        // loops are rotated: one jump to the condition at the bottom, which
        // then branches back to the body - one conditional jump per iteration.
        case AST_WHILE:
        {
            int l_body = new_label(g);
            int l_cond = new_label(g);
            int l_end  = new_label(g);
            emit(g, IR_JMP, l_cond);
            emit(g, IR_LABEL, l_body);
            enter_loop(g, l_end, l_cond);
            gen_stmt(g, node->children[1]);
            leave_loop(g, true);
            emit(g, IR_LABEL, l_cond);
            gen_branch(g, node->children[0], l_body, true);
            emit(g, IR_LABEL, l_end);
            return;
        }

        case AST_FOR_IN:
        {
            if (!str_eq(node->op, "range") && is_pack_values(g, node->children[0]))
            {
                gen_pack_for(g, node);
                return;
            }
            if (!str_eq(node->op, "range"))
            {
                type_t * at = infer_type(g, node->children[0]);
                if (at->kind == TYPE_REF) at = at->inner;
                if (unconst(at)->kind != TYPE_ARRAY && !is_bytes(at)) { gen_for_iter(g, node); return; }
            }
            push_scope(g);
            int dbase = g.defers.count;
            int l_body = new_label(g);
            int l_cond = new_label(g);
            int l_inc  = new_label(g);
            int l_end  = new_label(g);
            bool range = str_eq(node->op, "range");
            ast_node_t * body = node->children[range ? 2 : 1];

            local_t * var = 0;
            int end_tmp = alloc_temp(g, 8);   // range end / array base
            int idx_tmp = alloc_temp(g, 8);   // array index

            int elem_size = 0, count = 0;
            int step = 1; // a..b counts up when a <= b, down when a > b: +1 / -1, or 0: decided at run time
            if (range) // for (let i in a..b)
            {
                var = for_in_var(g, node, type_prim(TYPE_INT), &body, false);
                bool ka, kb;
                int64_t ca = fold_const(*g.sema, node->children[0], &ka), cb = fold_const(*g.sema, node->children[1], &kb);
                if (ka && kb) step = ca <= cb ? 1 : -1;
                else step = 0;
                for (int k = 0; k < 2; k++)
                {
                    type_t * t = gen_expr(g, node->children[k]); // each evaluated once, start first
                    while (t->kind == TYPE_REF) t = t->inner;
                    if (!is_int_family(unconst(t)))
                        error_at(node->children[k]->pos, "range bounds must be integers (got '%s')", type_to_string(t));
                    emit_set_local(g, k ? end_tmp : var->offset);
                }
                if (!step) // idx_tmp = a <= b ? 1 : -1
                {
                    emit_get_local(g, var->offset);
                    emit_get_local(g, end_tmp);
                    emit(g, IR_LE);
                    emit(g, IR_PUSH_INT, 2);
                    emit(g, IR_MUL);
                    emit(g, IR_PUSH_INT, 1);
                    emit(g, IR_SUB);
                    emit_set_local(g, idx_tmp);
                }
            }
            else // for (let x in arr): x is a reference to each element
            {
                type_t * at = infer_type(g, node->children[0]);
                if (is_bytes(at)) // for (let b in raw): each byte, as a char&
                {
                    type_t * arr = type_array(type_prim(TYPE_BYTE), at->strct->bytes_n);
                    at = at->is_const ? type_const(arr) : arr;
                }
                if (at->kind != TYPE_ARRAY)
                    error_at(node->pos, "for-in iterates fixed size arrays or a..b "
                             "ranges (got '%s')", type_to_string(at));
                elem_size = type_size(at->inner);
                count = at->array_size;
                var = for_in_var(g, node, at->is_const ? type_const(at->inner) : at->inner, &body);
                gen_addr(g, node->children[0]);
                emit_set_local(g, end_tmp); // array base
                emit(g, IR_PUSH_INT, 0);
                emit_set_local(g, idx_tmp);
            }

            emit(g, IR_JMP, l_cond);
            emit(g, IR_LABEL, l_body);
            if (!range) // x = &base[idx]
            {
                emit_get_local(g, end_tmp);
                emit_get_local(g, idx_tmp);
                if (elem_size > 1) { emit(g, IR_PUSH_INT, elem_size); emit(g, IR_MUL); }
                emit(g, IR_ADD);
                emit_set_local(g, var->offset);
            }

            enter_loop(g, l_end, l_inc);
            gen_stmt(g, body);
            leave_loop(g, true);

            int counter = range ? var->offset : idx_tmp;
            emit(g, IR_LABEL, l_inc);
            emit_get_local(g, counter);
            if (step) emit(g, IR_PUSH_INT, step); else emit_get_local(g, idx_tmp);
            emit(g, IR_ADD);
            emit_set_local(g, counter);
            emit(g, IR_LABEL, l_cond);
            emit_get_local(g, counter);
            if (range) emit_get_local(g, end_tmp);
            else emit(g, IR_PUSH_INT, count);
            emit(g, !range || step == 1 ? IR_LT : step == -1 ? IR_GT : IR_NE);
            emit(g, IR_JNZ, l_body);
            emit(g, IR_LABEL, l_end);
            end_defers(g, dbase);
            pop_scope(g);
            return;
        }

        case AST_FOR:
        {
            push_scope(g);
            int dbase = g.defers.count;
            gen_stmt(g, node->children[0]); // init
            int l_body = new_label(g);
            int l_cond = new_label(g);
            int l_inc  = new_label(g);
            int l_end  = new_label(g);
            emit(g, IR_JMP, l_cond);
            emit(g, IR_LABEL, l_body);
            enter_loop(g, l_end, l_inc);
            gen_stmt(g, node->children[3]); // body
            leave_loop(g, true);
            emit(g, IR_LABEL, l_inc);
            if (node->children[2]->kind != AST_NOP)
                gen_discarded(g, node->children[2]);
            emit(g, IR_LABEL, l_cond);
            if (node->children[1]->kind != AST_NOP)
                gen_branch(g, node->children[1], l_body, true);
            else emit(g, IR_JMP, l_body);
            emit(g, IR_LABEL, l_end);
            end_defers(g, dbase);
            pop_scope(g);
            return;
        }

        case AST_RETURN:
        {
            if (g.in_defer) error_at(node->pos, "'return' is not allowed inside defer");
            for (int i = 0; i < node->children.count; i++)
                if (local_t * own = auto_freed_root(g, node->children[i]))
                    error_at(node->children[i]->pos, "returning '%s' leaves a dangling pointer: it %s%s",
                             own->name, auto_free_why(own), own->auto_free == 'c' ? ""
                             : " (return the f-string or T[n] itself to hand it to the caller)");
            for (int i = 0; i < node->children.count; i++)
                if (local_t * l = stack_addr_root(g, node->children[i]))
                    error_at(node->children[i]->pos, "returning the address of '%s' leaves a dangling "
                             "pointer: it lives on this function's stack (return it by value, or use alloc)", l->name);

            // return x, y  ->  build the anonymous tuple, then return it
            if (node->children.count > 1)
            {
                if (!g.ret || !is_tuple(g.ret))
                    error_at(node->pos, "this function does not return multiple values");
                struct_info_t * info = g.ret->strct;
                if (info->fields.count != node->children.count)
                    error_at(node->pos, "function returns %d values, got %d",
                             info->fields.count, node->children.count);

                int tmp = alloc_temp_of(g, g.ret);
                gen_tuple_fields(g, info, node->children, tmp);
                gen_defers(g, 0);             // run every pending defer
                emit(g, IR_LOCAL_ADDR, tmp);  // [src]
                emit(g, IR_LOCAL_ADDR, 16);   // hidden sret pointer slot
                emit(g, IR_LOAD, 8);
                emit(g, IR_COPY, info->size);
                emit(g, IR_RET);
                return;
            }

            ast_node_t * expr = node->children.count ? node->children[0] : 0;

            if (!g.ret && (g.is_lambda || g.infer_ret)) // the first return decides the result type
            {
                if (expr && expr->kind == AST_INIT_LIST)
                    error_at(expr->pos, "a result type can't be inferred from {...}: write it, or use T{...}");
                g.ret = expr ? infer_type(g, expr) : type_prim(TYPE_VOID);
                if (g.ret->kind == TYPE_REF) g.ret = g.ret->inner;
            }

            if (!g.ret || g.ret->kind == TYPE_VOID)
            {
                if (expr)
                {
                    gen_expr(g, expr);
                    emit(g, IR_POP);
                }
                gen_defers(g, 0);
                emit(g, IR_RET_VOID);
                return;
            }

            if (!expr) error_at(node->pos, "non-void function must return a value");

            if (g.ret->kind == TYPE_REF) // return the address of an lvalue that outlives the call
            {
                if (local_t * l = stack_addr_root(g, synth_op(AST_UNOP, "&", expr->pos, expr)))
                    error_at(expr->pos, "returning a reference to '%s' leaves it dangling: it lives on "
                             "this function's stack (take it by reference, or return it by value)", l->name);
                type_t * t = gen_addr(g, expr);
                if (t->is_const && !g.ret->inner->is_const)
                    error_at(expr->pos, "this is read only: return it as 'const %s&'", type_to_string(g.ret->inner));
                if (!type_equal(unconst(t), unconst(g.ret->inner)))
                    error_at(node->pos, "returning '%s' from a function returning '%s'",
                             type_to_string(t), type_to_string(g.ret));
                gen_defers(g, 0);
                emit(g, IR_RET);
                return;
            }

            if (g.ret->kind == TYPE_STRUCT)
            {
                if (g.is_lambda) error_at(node->pos, "lambdas cannot return structs");
                addr_t sret = { IR_LOCAL_ADDR, 16, true, 0 }; // the hidden pointer: last pushed arg
                bool done = expr->kind == AST_INIT_LIST;     // `return {a, b}`: built right there
                type_t * t = g.ret;
                if (done) { gen_init_target(g, g.ret, expr, node->pos, sret); emit_addr(g, sret); }
                else { expect(g, expr, g.ret); t = gen_into(g, expr, sret, &done); } // `return f()`: built there
                if (!type_equal(t, g.ret))
                    error_at(node->pos, "returning '%s' from a function returning '%s'",
                             type_to_string(t), type_to_string(g.ret));
                if (!done) { emit_addr(g, sret); emit(g, IR_COPY, type_size(g.ret)); note_move(g, expr, g.ret); }
                gen_defers(g, 0);
                emit(g, IR_RET); // returns the sret pointer in rax
                return;
            }

            type_t * t = gen_expr(g, expr);
            convert_or_error(g, t, g.ret, node->pos);
            gen_defers(g, 0);
            emit(g, IR_RET);
            return;
        }

        case AST_BREAK:
            if (g.in_defer) error_at(node->pos, "'break' is not allowed inside defer");
            if (!g.break_labels.count) error_at(node->pos, "'break' outside a loop or switch");
            gen_defers(g, g.break_defer_base[g.break_defer_base.count - 1]);
            emit(g, IR_JMP, g.break_labels[g.break_labels.count - 1]);
            return;

        case AST_CONTINUE:
            if (g.in_defer) error_at(node->pos, "'continue' is not allowed inside defer");
            if (!g.continue_labels.count) error_at(node->pos, "'continue' outside a loop");
            gen_defers(g, g.continue_defer_base[g.continue_defer_base.count - 1]);
            emit(g, IR_JMP, g.continue_labels[g.continue_labels.count - 1]);
            return;

        case AST_SWITCH: gen_switch(g, node); return;

        default:
            error_at(node->pos, "invalid statement");
    }
}

// ---- whole functions --------------------------------------------------------

// patch the frame size into the placeholder at code[0] and release g
static void finish_function(genfn_t & g)
{
    pop_scope(g);
    g.out->frame_size = (g.frame_size + 15) & ~15;
    g.out->code[0].op = IR_NOP;
    g.out->code[0].a  = g.out->frame_size; // read by the ENTER emitted in codegen
    g.out->is_defined = true;
    free(g.break_labels.items);
    free(g.continue_labels.items);
    free(g.defers.items);
    free(g.defer_scopes.items);
    free_infer_cache(g);
}

// set up g for inst's body (params as locals) and generate it into out
static void gen_body(genfn_t & g, sema_t & sema, func_inst_t * inst, ir_func_t * out)
{
    g.sema      = &sema;
    g.out       = out;
    g.inst      = inst;
    g.bindings  = inst->bindings;
    g.ret       = inst->ret;
    g.is_lambda = inst->node->kind == AST_LAMBDA || inst->node->is_lambda;

    emit(g, IR_NOP); // placeholder, becomes the frame setup (patched below)

    push_scope(g);

    // parameters: pushed left to right, so the last one sits at [rbp+16].
    int total_slots = inst->param_types.count + (inst->has_sret ? 1 : 0);
    for (int w = 0; w < total_slots; w++) push(g.out->param_float, false);
    for (int i = 0; i < inst->param_types.count; i++)
    {
        g.out->param_float[total_slots - 1 - i] = is_float_type(inst->param_types[i]);
        type_t * t = inst->param_types[i];
        // by-value struct params arrive as the address of a caller-made copy;
        // internally that is exactly a reference.
        if (t->kind == TYPE_STRUCT) t = type_ref(t);
        local_t local = { inst->param_names[i], t, 16 + 8 * (total_slots - 1 - i) };
        push(g.scope->locals, local);
    }
    if (inst->node->c_lib) { gen_c_bridge(g, inst); return; } // an extern C function

    if (inst->cap_names.count) // a closure: its record arrives in r11; each capture is a reference
    {
        local_t * env = add_local(g, "#env", type_ptr(type_prim(TYPE_VOID)), inst->node->pos, true);
        emit(g, IR_PUSH_RT, 3);
        emit_set_local(g, env->offset);
        for (int k = 0; k < inst->cap_names.count; k++)
        {
            int at = add_local(g, inst->cap_names[k], inst->cap_types[k], inst->node->pos)->offset;
            emit_get_local(g, env->offset);
            emit(g, IR_PUSH_INT, 8 * (1 + k));
            emit(g, IR_ADD);
            emit(g, IR_LOAD, 8);
            emit_set_local(g, at);
        }
    }
    // a float32 argument arrives as a word holding a double; the parameter
    // itself is a float32 in memory (so &x is a real float32*): a local copy
    for (int i = 0; i < inst->param_types.count; i++)
        if (inst->param_types[i]->kind == TYPE_FLOAT32)
        {
            local_t & l = g.scope->locals[i];
            int word = l.offset;
            l.offset = alloc_temp(g, 8);
            emit_get_local(g, word, true);
            emit(g, IR_LOCAL_ADDR, l.offset);
            emit_store(g, l.type);
            emit(g, IR_POP);
        }
    for (int i = 0; i < inst->param_types.count; i++) // a by-value parameter is the callee's to destroy
        if (inst->param_types[i]->kind == TYPE_STRUCT) own_value(g, inst->param_names[i], inst->node->pos);
    gen_stmt(g, func_body_node(inst->node));
}

// `square(int x) => x * x`: the body generated once into a scratch function
// and thrown away, to learn the result type (the first return's; none: void)
static type_t * infer_return(sema_t & sema, func_inst_t * inst)
{
    ir_func_t scratch = {};
    genfn_t g = {};
    g.infer_ret = true;
    gen_body(g, sema, inst, &scratch);
    type_t * t = g.ret ? g.ret : type_prim(TYPE_VOID);
    finish_function(g);
    free(scratch.code.items); free(scratch.slots.items); free(scratch.param_float.items);
    return t;
}

// can execution reach code[at]? labels are program wide, so they are
// offset by the function's smallest one. calls to exit / process_exit / __panic end the path.
static bool ir_reaches(ir_t * ir, ir_func_t * fn, int at)
{
    auto is_label_ref = [](ir_op_t op) { return op == IR_LABEL || op == IR_JMP || op == IR_JZ || op == IR_JNZ || op == IR_CASE; };
    int lo = INT32_MAX, hi = -1;
    for (int i = 0; i < fn->code.count; i++)
        if (is_label_ref(fn->code[i].op)) { int l = (int)fn->code[i].a; if (l < lo) lo = l; if (l > hi) hi = l; }
    bool * reach = (bool *)calloc((size_t)(hi >= lo ? hi - lo + 1 : 1), 1);
    bool live = true;
    for (bool changed = true; changed; )
    {
        changed = false;
        live = true;
        bool table = false; // inside the entries after a reached jump table
        for (int i = 0; i < at; i++)
        {
            ir_ins_t & ins = fn->code[i];
            bool * r = is_label_ref(ins.op) ? &reach[ins.a - lo] : 0;
            if (ins.op == IR_CASE) { if (table && !*r) *r = changed = true; continue; }
            table = false;
            if (ins.op == IR_LABEL) { live = live || *r; continue; }
            if (!live) continue;
            if (ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ) { if (!*r) *r = changed = true; }
            if (ins.op == IR_JMP || ins.op == IR_RET || ins.op == IR_RET_VOID) live = false;
            if (ins.op == IR_JTABLE) { table = true; live = false; }
            if (ins.op == IR_CALL)
            {
                const char * name = ir->funcs[ins.a]->name;
                if (name && (str_eq(name, "exit") || str_eq(name, "process_exit") || str_eq(name, "__panic"))) live = false;
            }
        }
    }
    free(reach);
    return live;
}

static void gen_function(sema_t & sema, func_inst_t * inst)
{
    if (inst->generated) return;
    inst->generated = true;
    ctx_scope_t ctx(inst->node->pos.file);
    genfn_t g = {};
    if (inst->node->c_lib) // a bridge to C: no body of its own
    {
        gen_body(g, sema, inst, sema.ir->funcs[inst->index]);
        finish_function(g);
        return;
    }
    analyze_function(sema, inst->node); // use after free, double free, leaks (on every path)
    gen_body(g, sema, inst, sema.ir->funcs[inst->index]);

    if (g.is_lambda && !g.ret) g.ret = type_prim(TYPE_VOID);
    if (g.is_lambda) inst->ret = g.ret;

    // falling off the end (the parameters' destruction first)
    gen_defers(g, 0);
    if (!g.ret || g.ret->kind == TYPE_VOID) emit(g, IR_RET_VOID);
    else
    {
        // a value result: reaching the end is an error (main returns 0, as in C)
        if (!str_eq(inst->node->name, "main") && ir_reaches(sema.ir, g.out, g.out->code.count))
            error_at(inst->node->pos, "'%s' can reach its end without returning a value (add a return)",
                     g.is_lambda ? "lambda" : inst->node->name);
        emit(g, IR_PUSH_INT, 0); emit(g, IR_RET);
    }
    finish_function(g);
}

// ============================================================================
// program level: hoisting, globals, main
// ============================================================================

// a global's storage in bss: at least a word, aligned to at least 8
static void alloc_global(sema_t & sema, const char * name, type_t * t, bool tls = false)
{
    global_var_t gv = { name, t, 0, tls };
    if (tls) // the thread_local block: 16 byte alignment at most (the block's own)
    {
        int al = type_align(t) < 8 ? 8 : type_align(t) > 16 ? 16 : type_align(t);
        sema.ir->tls_size = (sema.ir->tls_size + al - 1) & ~(al - 1);
        gv.offset = sema.ir->tls_size;
        sema.ir->tls_size += type_size(t) < 8 ? 8 : type_size(t);
        add_global(sema, gv);
        return;
    }
    int align = type_align(t) < 8 ? 8 : type_align(t);
    sema.ir->globals_size = (sema.ir->globals_size + align - 1) & ~(align - 1);
    gv.offset = sema.ir->globals_size;
    sema.ir->globals_size += type_size(t) < 8 ? 8 : type_size(t);
    add_global(sema, gv);
}

static ir_t * generate_ir(ast_node_t * program)
{
    list_t<binding_t> no_bindings = {};
    sema_t sema = {};
    sema.ir = allocate<ir_t>(g_arena);
    sema.ir->main_index  = -1;
    sema.ir->init_index  = -1;
    sema.ir->argc_offset = -1;
    sema.ir->argv_offset = -1;
    sema.ir->tls_area    = -1;
    sema.ir->runtime_init_index = -1;
    sema.ir->runtime_fini_index = -1;
    sema.ir->crash_index = -1;
    sema.ir->args_init_index = -1;
    sema.ir->win_exception_index = -1;

    // ---- pass 1: hoist every declaration ----
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * decl = program->children[i];
        if (decl->kind == AST_STRUCT)
        {
            if (find_struct_src(sema, decl->name) || find_alias(sema, decl->name))
                error_at(decl->pos, "duplicate struct '%s'", decl->name);
            strmap_put(sema.struct_src_by_name, decl->name, sema.struct_srcs.count);
            push(sema.struct_srcs, decl);
            for (int v = 0; decl->op && str_eq(decl->op, "union") && v < decl->children.count; v++)
            {
                ast_node_t * var = decl->children[v];
                if (strmap_find(sema.variant_by_name, var->name))
                    error_at(var->pos, "'%s' is already a variant (variant names are global)", var->name);
                strmap_put(sema.variant_by_name, var->name, sema.variant_src.count);
                push(sema.variant_src, decl);
                push(sema.variant_k, v);
            }
        }
        else if (decl->kind == AST_FUNC)
        {
            push(sema.func_srcs, decl);
        }
        else if (decl->kind == AST_TYPEDEF)
        {
            if (find_alias(sema, decl->name) || find_struct_src(sema, decl->name)
                || is_enum_name(sema, decl->name))
                error_at(decl->pos, "'%s' is already a type", decl->name);
            strmap_put(sema.alias_by_name, decl->name, sema.aliases.count);
            push(sema.aliases, decl);
        }
        else if (decl->kind == AST_ENUM)
        {
            if (is_enum_name(sema, decl->name) || find_alias(sema, decl->name))
                error_at(decl->pos, "duplicate enum '%s'", decl->name);
            strmap_put(sema.enum_by_name, decl->name, sema.enum_names.count);
            push(sema.enum_names, decl->name);
            for (int m = 0; m < decl->children.count; m++)
            {
                ast_node_t * member = decl->children[m];
                if (find_constant(sema, member->name))
                    error_at(member->pos, "duplicate enum member '%s'", member->name);
                constant_t c = { member->name, member->int_val };
                strmap_put(sema.constant_by_name, member->name, sema.constants.count);
                push(sema.constants, c);
            }
        }
    }

    // alloc / free / realloc are the language's memory core: only std defines them
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (!(str_eq(fn->name, "alloc") || str_eq(fn->name, "free") || str_eq(fn->name, "realloc"))) continue;
        const char * path = fn->pos.file ? fn->pos.file->path : "";
        int n = (int)strlen(path);
        if (n < 6 || strcmp(path + n - 6, "std.cp") != 0)
            error_at(fn->pos, "'%s' is part of the language's memory core and can't be redefined", fn->name);
    }

    // overload sets: chain the functions sharing a name, in declaration order
    for (int i = 0; i < sema.func_srcs.count; i++) push(sema.func_next, -1);
    for (int i = sema.func_srcs.count - 1; i >= 0; i--)
    {
        int * head = strmap_find(sema.func_by_name, sema.func_srcs[i]->name);
        sema.func_next[i] = head ? *head : -1;
        strmap_put(sema.func_by_name, sema.func_srcs[i]->name, i);
    }
    for (int i = 0; i < sema.variant_src.count; i++) // a variant is built by its bare name
    {
        ast_node_t * var = sema.variant_src[i]->children[sema.variant_k[i]];
        if (strmap_find(sema.func_by_name, var->name) || find_constant(sema, var->name))
            error_at(var->pos, "variant '%s' has the name of a function or enum member", var->name);
    }

    // ---- pass 2: globals (typed ones now, `let` ones as their init runs) ----

    // `const N = 64` / `const int N = 64` with an integer value known now:
    // a compile-time constant (no storage; usable as an array size)
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * decl = program->children[i];
        if (decl->kind != AST_VAR || decl->children.count < 2) continue;
        ast_node_t * tn = decl->children[0];
        bool is_const = (tn->kind == AST_NOP && decl->op && str_eq(decl->op, "const"))
                     || (tn->kind == AST_TYPE_CONST && is_int_family(resolve_type(sema, tn, no_bindings)));
        if (!is_const) continue;
        bool ok;
        ctx_scope_t ctx(decl->pos.file);
        int64_t v = fold_const(sema, decl->children[1], &ok);
        if (!ok) continue;
        if (find_constant(sema, decl->name) || find_global(sema, decl->name))
            error_at(decl->pos, "duplicate global '%s'", decl->name);
        constant_t c = { decl->name, v };
        strmap_put(sema.constant_by_name, decl->name, sema.constants.count);
        push(sema.constants, c);
        decl->kind = AST_NOP; // nothing left to store or initialize
    }
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * decl = program->children[i];
        if (decl->kind != AST_VAR) continue;
        if (find_global(sema, decl->name)) error_at(decl->pos, "duplicate global '%s'", decl->name);
        if (decl->children[0]->kind == AST_NOP) continue; // let: handled below

        type_t * t = resolve_type(sema, decl->children[0], no_bindings);
        if (t->kind == TYPE_ARRAY && t->array_size == 0)
        {
            ast_node_t * init = decl->children.count > 1 ? decl->children[1] : 0;
            if (!init || init->kind != AST_INIT_LIST)
                error_at(decl->pos, "array '%s[]' needs an initializer list to size it", decl->name);
            t = type_array(t->inner, init->children.count);
        }
        bool tls = decl->op && str_eq(decl->op, "thread_local");
        if (tls && decl->children.count > 1)
            error_at(decl->pos, "a thread_local starts zeroed in every thread: '%s' can't have an "
                     "initializer (set it in the thread)", decl->name);
        alloc_global(sema, decl->name, t, tls);
    }
    if (sema.ir->tls_size) // the block's room in bss: see ir_t::tls_area
    {
        sema.ir->tls_size = (sema.ir->tls_size + 15) & ~15;
        sema.ir->globals_size = (sema.ir->globals_size + 15) & ~15;
        sema.ir->tls_area = sema.ir->globals_size;
        sema.ir->globals_size += sema.ir->tls_size + 16;
    }

    // ---- pass 3: build __global_init (also registers `let` globals) ----
    ir_func_t * initf = allocate<ir_func_t>(g_arena);
    initf->name = "__global_init";
    sema.ir->init_index = sema.ir->funcs.count;
    push(sema.ir->funcs, initf);

    {
        genfn_t g = {};
        g.sema = &sema;
        g.out  = initf;
        g.ret  = type_prim(TYPE_VOID);
        emit(g, IR_NOP);
        push_scope(g);

        for (int i = 0; i < program->children.count; i++)
        {
            ast_node_t * decl = program->children[i];
            if (decl->kind != AST_VAR) continue;

            if (decl->children[0]->kind == AST_NOP) // let global: infer + register
            {
                ast_node_t * init = decl->children[1];
                type_t * t = infer_type(g, init);
                if (t->kind == TYPE_REF) t = t->inner;
                if (t->kind == TYPE_VOID) error_at(decl->pos, "cannot infer 'void' for '%s'", decl->name);
                t = unconst(t);
                if (decl->op && str_eq(decl->op, "const")) t = type_const(t);
                alloc_global(sema, decl->name, t);
            }

            global_var_t * gv = find_global(sema, decl->name);
            if (decl->children.count > 1)
            {
                addr_t target = { IR_GLOBAL_ADDR, gv->offset, false, 0 };
                gen_init_target(g, gv->type, decl->children[1], decl->pos, target);
            }
        }

        emit(g, IR_RET_VOID);
        finish_function(g);
    }

    // ---- pass 4: instantiate main and everything it drags in ----
    ast_node_t * main_src = 0;
    for (int i = 0; i < sema.func_srcs.count; i++)
        if (str_eq(sema.func_srcs[i]->name, "main") && !sema.func_srcs[i]->template_params.count)
            main_src = sema.func_srcs[i];
    if (!main_src && !g_check_only) fatal("no 'main' function found");
    if (main_src) sema.ir->main_index = get_instance(sema, main_src, no_bindings, main_src->pos)->index;

    // std's runtime hooks: __runtime_init installs the crash handler at startup,
    // __on_crash prints the stack trace (both optional, both plain .cp code)
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (fn->template_params.count) continue;
        if (str_eq(fn->name, "__runtime_init"))
            sema.ir->runtime_init_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
        if (str_eq(fn->name, "__runtime_fini"))
            sema.ir->runtime_fini_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
        if (str_eq(fn->name, "__on_crash") && !g_target_windows) // windows: __on_win_exception
            sema.ir->crash_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
        if (str_eq(fn->name, "__args_init") && g_target_windows) // linux: _start reads them off the stack
            sema.ir->args_init_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
        if (str_eq(fn->name, "__on_win_exception") && g_target_windows)
            sema.ir->win_exception_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
    }

    // every function of the program itself is compiled (and so checked) even
    // if nothing calls it; library functions only when used
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (fn->template_params.count || fn->is_lambda || fn->kind != AST_FUNC) continue;
        if (is_variadic(fn)) continue; // like a template: compiled per call shape
        const char * path = fn->pos.file ? fn->pos.file->path : "";
        bool checked = g_check_only && str_eq(path, g_main_path); // --check of a lib file
        if (!checked && fn->pos.file && fn->pos.file->is_lib) continue;
        if (fn->children.count < 3) continue; // a declaration without a body
        get_instance(sema, fn, no_bindings, fn->pos);
    }

    while (sema.queue.count)
        gen_function(sema, pop(sema.queue));

    // ---- argc / argv globals (declared by std.cp, filled by _start) ----
    global_var_t * argc = find_global(sema, "__argc");
    global_var_t * argv = find_global(sema, "__argv");
    if (argc) sema.ir->argc_offset = argc->offset;
    if (argv) sema.ir->argv_offset = argv->offset;

    return sema.ir;
}

// ============================================================================
// debug dump (--emit-ir)
// ============================================================================

static void dump_ir(ir_t * ir)
{
    static const char * names[] = {
        "nop", "push_int", "push_str", "push_func", "local_addr", "global_addr",
        "load", "store", "copy", "zero", "pop", "dup",
        "add", "sub", "mul", "div", "mod", "udiv", "umod",
        "and", "or", "xor", "shl", "shr", "sar", "ror32", "ror64", "neg", "bnot", "lnot",
        "eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge",
        "fadd", "fsub", "fmul", "fdiv", "fneg",
        "feq", "fne", "flt", "fle", "fgt", "fge",
        "i2f", "f2i", "sext", "f32", "u2f",
        "label", "jmp", "jz", "jnz",
        "call", "call_ptr", "ret", "ret_void",
        "syscall", "clone", "xchg", "atomic", "call_c", "push_rt",
        "inline_begin", "inline_end",
        "fsqrt", "memcopy", "memfill", "jtable", "case", "simd",
    };
    for (int f = 0; f < ir->funcs.count; f++)
    {
        ir_func_t * fn = ir->funcs[f];
        printf("fn %s  (frame %d, arg words %d)\n", fn->name, fn->frame_size, fn->arg_words);
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (ins.op == IR_LABEL) { printf("  L%lld:\n", (long long)ins.a); continue; }
            printf("    %-12s", names[ins.op]);
            if (ins.op == IR_CALL) printf(" %s, %lld", ir->funcs[(int)ins.a]->name, (long long)ins.b);
            else if (ins.op == IR_PUSH_FUNC || ins.op == IR_INLINE_BEGIN || ins.op == IR_INLINE_END)
                printf(" %s", ir->funcs[(int)ins.a]->name);
            else if (ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ || ins.op == IR_CASE)
                printf(" L%lld", (long long)ins.a);
            else if (ins.a || ins.b || ins.op == IR_PUSH_INT)
                printf(" %lld%s%s", (long long)ins.a, ins.b ? ", " : "",
                                            ins.b ? str_format("%lld", (long long)ins.b) : "");
            printf("\n");
        }
        printf("\n");
    }
    printf("globals: %d bytes, data: %d bytes, %d functions\n",
           ir->globals_size, ir->data.len, ir->funcs.count);
}

