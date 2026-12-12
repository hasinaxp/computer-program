#pragma once

// ============================================================================
//  optimize.hpp
//
//  IR passes of the optimized build (after inlining, before code generation):
//
//    cleanup   removes unreachable code, jumps to the very next instruction
//              and labels nothing jumps to. inlining leaves plenty of
//              `jmp L_end; L_end:` behind; straight line code is what the
//              backend and the passes below work best on.
//
//    copies    a struct temporary that is a straight copy of another slot for
//              its whole life reads that slot instead (see propagate_copies)
//
//    forward   a frame slot stored exactly once, with a constant or a frame
//              address, and otherwise only loaded: every load becomes that
//              value and the slot disappears. this is what turns an inlined
//              by-value struct argument (a pointer to the caller's copy, in
//              a parameter slot) back into direct [rbp+k] field accesses.
//              sound because a slot's single store is its initialization,
//              which comes before every use (a declaration, or the argument
//              stores at the top of an inlined body), and the value it
//              stores is the same every time it runs.
//
//    scalar    a slot that is a copy of another local (an inlined call's
//    copies    scalar argument) reads that local instead (forward_copies)
//
//    fold      constant folding: an operation on constants becomes its
//              result, `x + 0`, `x * 1` and friends disappear, and a
//              branch on a constant becomes a jump (or nothing). it runs
//              in a loop with forward, so constants flow through chains of
//              variables and through the parameters of inlined calls, and
//              the branches they decide take their dead code with them.
//
//    propagate flow-sensitive constants: a local holding one constant on
//              every path to a read becomes that constant
//
//    evaluate  a call with constant arguments runs now, in an interpreter
//              of the ir, and becomes its result (pure code only)
//
//    reuse     a repeated memory load / division is read back from a
//              temporary; a loop invariant one is computed before the loop
//
//    dead      a slot only ever written (never read, never addressed
//    stores    otherwise) loses its writes; then slots nothing refers to are
//              dropped and the recorded frame shrinks to match.
// ============================================================================

#include "ir_util.hpp"

static bool is_marker(ir_op_t op) { return op == IR_NOP || op == IR_INLINE_BEGIN || op == IR_INLINE_END; }

static bool cleanup_pass(ir_t * ir, ir_func_t * fn)
{
    int n = fn->code.count;
    (void)ir;
    int * refs = (int *)calloc((size_t)fn->label_count + 1, sizeof(int));
    for (int i = 0; i < n; i++)
    {
        ir_op_t op = fn->code[i].op;
        if (op != IR_LABEL && is_label_ref(op)) refs[fn->code[i].a]++;
    }

    // does a jump at i land on the next instruction that could run? (only
    // markers, labels and - after an unconditional jump - dead code between)
    #define LANDS_NEXT(i, label, skip_dead) ([&]() -> bool {                      \
        int k_ = (i) + 1;                                                         \
        if (skip_dead)                                                            \
            while (k_ < n && !(fn->code[k_].op == IR_LABEL && refs[fn->code[k_].a])) k_++; \
        for (; k_ < n; k_++)                                                      \
        {                                                                         \
            ir_ins_t & c_ = fn->code[k_];                                         \
            if (c_.op == IR_LABEL) { if (c_.a == (label)) return true; continue; } \
            if (!is_marker(c_.op)) return false;                                  \
        }                                                                         \
        return false; }())

    list_t<ir_ins_t> out = {};
    bool dead = false, changed = false;
    for (int i = 0; i < n; i++)
    {
        ir_ins_t ins = fn->code[i];
        if (ins.op == IR_LABEL)
        {
            if (!refs[ins.a] && i > 0) { changed = true; continue; } // nothing jumps here
            dead = false;
            push(out, ins);
            continue;
        }
        if (ins.op == IR_NOP && i > 0) { changed = true; continue; } // code[0]: the frame placeholder
        if (ins.op == IR_JTABLE) // the table and its entries stay or go together
        {
            for (int k = 0; k <= ins.a; k++)
                if (!dead) push(out, fn->code[i + k]);
            changed |= dead;
            i += (int)ins.a;
            dead = true;
            continue;
        }
        if (dead)
        {
            if (is_marker(ins.op)) push(out, ins);
            else changed = true;
            continue;
        }
        if (ins.op == IR_JMP && LANDS_NEXT(i, ins.a, true)) // what follows up to the label stays dead
        {
            changed = true;
            dead = true;
            continue;
        }
        if ((ins.op == IR_JZ || ins.op == IR_JNZ) && LANDS_NEXT(i, ins.a, false))
        {
            ins.op = IR_POP; // both ways go to the same place: just drop the condition
            ins.a = 0;
            changed = true;
        }
        if (ins.op == IR_POP && out.count) // a value computed only to be dropped: drop its operands
        {
            ir_ins_t & pv = out[out.count - 1];
            bool div = pv.op == IR_DIV || pv.op == IR_MOD || pv.op == IR_UDIV || pv.op == IR_UMOD;
            bool safe = (pv.op >= IR_ADD && pv.op <= IR_U2F && !div) // can't trap, no effects
                     || (pv.op == IR_LOAD && out.count > 1 && (out[out.count - 2].op == IR_LOCAL_ADDR
                                                             || out[out.count - 2].op == IR_GLOBAL_ADDR));
            if (safe)
            {
                int pops, pushes;
                stack_effect(pv, &pops, &pushes);
                out.count--;
                for (int k = 0; k < pops; k++) push(out, ins);
                changed = true;
                continue;
            }
        }
        if (ins.op == IR_POP && out.count) // a value pushed only to be dropped
        {
            ir_op_t prev = out[out.count - 1].op;
            if (prev == IR_PUSH_INT || prev == IR_LOCAL_ADDR || prev == IR_GLOBAL_ADDR
                || prev == IR_PUSH_STR || prev == IR_PUSH_FUNC)
            {
                out.count--;
                changed = true;
                continue;
            }
        }
        push(out, ins);
        if (ins.op == IR_JMP || ins.op == IR_RET || ins.op == IR_RET_VOID || ins.op == IR_JTABLE) dead = true;
    }
    #undef LANDS_NEXT
    free(refs);
    free(fn->code.items);
    fn->code = out;
    return changed;
}

static void cleanup_function(ir_t * ir, ir_func_t * fn)
{
    for (int k = 0; k < 8 && cleanup_pass(ir, fn); k++) {}
}

// ---- constant folding (eval_binary / eval_unary: ir_util.hpp) -----------------

// `push k; op` that leaves the value below unchanged: x+0, x-0, x|0, x^0,
// shifts by 0, x*1, x/1
static bool is_identity(ir_op_t op, int64_t k)
{
    switch (op)
    {
        case IR_ADD: case IR_SUB: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_SHR: case IR_SAR: return k == 0;
        case IR_MUL: case IR_DIV: case IR_UDIV: return k == 1;
        default: return false;
    }
}

static bool fold_constants(ir_func_t * fn)
{
    list_t<ir_ins_t> out = {};
    bool changed = false;
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_ins_t ins = fn->code[i];
        if (is_marker(ins.op)) { push(out, ins); continue; }
        // the last two values pushed, looking past inline markers (a
        // constant cannot crash, so where it sits between them is free)
        int p1 = out.count - 1;
        while (p1 >= 0 && is_marker(out[p1].op)) p1--;
        int p2 = p1 - 1;
        while (p2 >= 0 && is_marker(out[p2].op)) p2--;
        bool k1 = p1 >= 0 && out[p1].op == IR_PUSH_INT;
        bool k2 = k1 && p2 >= 0 && out[p2].op == IR_PUSH_INT;
        #define DROP_P1() do { for (int m_ = p1; m_ + 1 < out.count; m_++) out[m_] = out[m_ + 1]; out.count--; } while (0)
        int64_t r;
        if (k2 && eval_binary(ins.op, out[p2].a, out[p1].a, &r))
        {
            out[p2].a = r;
            DROP_P1();
            changed = true;
            continue;
        }
        if (k1 && eval_unary(ins.op, out[p1].a, &r, ins.a))
        {
            out[p1].a = r;
            changed = true;
            continue;
        }
        if (k1 && is_identity(ins.op, out[p1].a))
        {
            DROP_P1();
            changed = true;
            continue;
        }
        if (k1 && ins.op == IR_DUP)
        {
            ir_ins_t k = out[p1];
            push(out, k);
            changed = true;
            continue;
        }
        if (k1 && (ins.op == IR_JZ || ins.op == IR_JNZ))
        {
            bool taken = (ins.op == IR_JZ) == (out[p1].a == 0);
            DROP_P1();
            if (taken) { ins.op = IR_JMP; push(out, ins); }
            changed = true;
            continue;
        }
        if (k1 && ins.op == IR_JTABLE && out[p1].a >= 0 && out[p1].a < ins.a)
        {
            ins.op = IR_JMP; // a constant index: straight to its case
            ins.a  = fn->code[i + 1 + out[p1].a].a;
            DROP_P1();
            push(out, ins);
            i += (int)fn->code[i].a; // the entries go with the table
            changed = true;
            continue;
        }
        #undef DROP_P1
        push(out, ins);
    }
    free(fn->code.items);
    fn->code = out;
    return changed;
}

// ---- forwarding ---------------------------------------------------------------

enum sym_kind_t { S_UNK, S_ADDR, S_CONST };
struct sym_t { sym_kind_t kind; int64_t v; };

static bool forward_function(ir_t * ir, ir_func_t * fn)
{
    int n = fn->code.count;
    int ns = fn->slots.count;
    if (!ns) return false;

    // eligible: a 1 or 8 byte slot only ever loaded / stored directly, as
    // 1 or 8 bytes (a bool parameter is stored as 8 bytes, read as 1)
    bool * ok      = (bool *)malloc((size_t)ns + 1);
    int *  stores  = (int *)calloc((size_t)ns + 1, sizeof(int));
    sym_t * value  = (sym_t *)calloc((size_t)ns + 1, sizeof(sym_t));
    int *  store_at = (int *)calloc((size_t)ns + 1, sizeof(int));
    int *  store_size = (int *)calloc((size_t)ns + 1, sizeof(int));
    for (int s = 0; s < ns; s++) ok[s] = fn->slots[s].size == 8 || fn->slots[s].size == 1;
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR || ins.a >= 0) continue;
        int s = slot_index(fn, ins.a);
        if (s < 0) continue;
        bool direct = ins.a == fn->slots[s].offset && i + 1 < n
                   && (fn->code[i + 1].op == IR_LOAD || fn->code[i + 1].op == IR_STORE)
                   && !(fn->code[i + 1].b & LD_F32);
        if (!direct) ok[s] = false;
    }

    // simulate the stack symbolically to learn what each store writes
    int * depth_at = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    for (int i = 0; i < fn->label_count; i++) depth_at[i] = -1;
    ir_label_depths(ir, fn, depth_at);

    list_t<sym_t> st = {};
    bool live = true;
    sym_t unk = { S_UNK, 0 };
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op == IR_LABEL)
        {
            int d = depth_at[ins.a];
            live = d >= 0;
            st.count = 0;
            for (int k = 0; k < d; k++) push(st, unk); // merges: forget everything
            continue;
        }
        if (!live) continue;
        switch (ins.op)
        {
            case IR_PUSH_INT:   { sym_t v = { S_CONST, ins.a }; push(st, v); break; }
            case IR_LOCAL_ADDR: { sym_t v = { S_ADDR, ins.a };  push(st, v); break; }
            case IR_DUP:        { sym_t v = st[st.count - 1]; push(st, v); break; }
            case IR_ADD: case IR_SUB:
            {
                sym_t b = pop(st), a = pop(st), r = unk;
                bool sub = ins.op == IR_SUB;
                if (a.kind == S_CONST && b.kind == S_CONST) { r.kind = S_CONST; r.v = sub ? a.v - b.v : a.v + b.v; }
                else if (a.kind == S_ADDR && b.kind == S_CONST) { r.kind = S_ADDR; r.v = sub ? a.v - b.v : a.v + b.v; }
                else if (!sub && a.kind == S_CONST && b.kind == S_ADDR) { r.kind = S_ADDR; r.v = a.v + b.v; }
                push(st, r);
                break;
            }
            case IR_COPY: { sym_t dst = pop(st); pop(st); push(st, dst); break; }
            case IR_ZERO: break; // pops the address, pushes it back
            case IR_STORE:
            {
                sym_t addr = pop(st), val = pop(st);
                if (addr.kind == S_ADDR && addr.v < 0)
                {
                    int s = slot_index(fn, addr.v);
                    if (s >= 0 && fn->slots[s].offset == addr.v)
                    {
                        stores[s]++;
                        value[s] = val;
                        store_at[s] = i;
                        store_size[s] = (int)ins.a;
                    }
                }
                push(st, val);
                break;
            }
            default:
            {
                int pops, pushes;
                stack_effect(ins, &pops, &pushes);
                st.count -= pops;
                if (pushes < 0) { live = false; st.count = 0; break; }
                for (int k = 0; k < pushes; k++) push(st, unk);
                if (ins.op == IR_JMP) live = false;
                break;
            }
        }
    }

    // rewrite: drop the store, loads become the value
    bool any = false;
    for (int s = 0; s < ns; s++)
    {
        if (!ok[s] || stores[s] != 1 || value[s].kind == S_UNK) { ok[s] = false; continue; }
        if (store_size[s] < 8 && value[s].kind == S_ADDR) ok[s] = false;
    }
    // a load may not read more than the store wrote; an address only whole
    for (int i = 0; i + 1 < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR || ins.a >= 0 || fn->code[i + 1].op != IR_LOAD) continue;
        int s = slot_index(fn, ins.a);
        if (s < 0 || !ok[s]) continue;
        int size = (int)fn->code[i + 1].a;
        if (size > store_size[s] || (size != 8 && value[s].kind == S_ADDR)) ok[s] = false;
    }
    for (int s = 0; s < ns; s++) any = any || ok[s];
    if (any)
    {
        list_t<ir_ins_t> out = {};
        for (int i = 0; i < n; i++)
        {
            ir_ins_t ins = fn->code[i];
            if (ins.op == IR_LOCAL_ADDR && ins.a < 0)
            {
                int s = slot_index(fn, ins.a);
                if (s >= 0 && ok[s])
                {
                    if (fn->code[i + 1].op == IR_STORE) { i++; continue; } // store leaves its value: same effect
                    int64_t vv = value[s].v;
                    if (value[s].kind == S_CONST) vv = load_bits(vv, (int)fn->code[i + 1].a, (int)fn->code[i + 1].b);
                    ir_ins_t v = { value[s].kind == S_ADDR ? IR_LOCAL_ADDR : IR_PUSH_INT, vv, 0 };
                    push(out, v);
                    i++; // the load
                    continue;
                }
            }
            push(out, ins);
        }
        free(fn->code.items);
        fn->code = out;
    }
    free(ok); free(stores); free(value); free(store_at); free(store_size); free(depth_at); free(st.items);
    return any;
}

// ---- scalar copies -----------------------------------------------------------
//
// a slot t stored exactly once, with the value just loaded from another local
// x (`local_addr x; load 8; local_addr t; store 8`), reads x instead and
// loses its store. this is what an inlined call's scalar arguments are:
// rotr(e, 6) pasted into a loop first copied e into a parameter slot.
// both must only ever be loaded and stored directly, as 8 bytes. sound when
//   - x is itself written once (or is a parameter never written): t's one
//     store is its initialization, made while x is in scope, and x's value
//     is what it was then for as long as that x lives; or
//   - every read of t is in the straight-line code after the store, before
//     the next label and the next store to x.
static bool forward_copies(ir_func_t * fn)
{
    int n = fn->code.count, ns = fn->slots.count, np = fn->arg_words;
    if (!ns) return false;
    int nc = ns + np; // cells: the slots, then the parameter words
    bool * ok      = (bool *)malloc((size_t)nc + 1);
    int *  stores  = (int *)calloc((size_t)nc + 1, sizeof(int));
    int *  loads   = (int *)calloc((size_t)nc + 1, sizeof(int));
    int *  store_at = (int *)calloc((size_t)nc + 1, sizeof(int));
    int64_t * flags = (int64_t *)calloc((size_t)nc + 1, sizeof(int64_t)); // of its loads; -1: they differ
    for (int c = 0; c < nc; c++) ok[c] = true;

    #define CELL_OF(off, exact) ([&]() -> int {                                       \
        if ((off) < 0)                                                                \
        {                                                                             \
            int s_ = slot_index(fn, (off));                                           \
            if (s_ < 0) return -1;                                                    \
            exact = fn->slots[s_].offset == (off) && fn->slots[s_].size == 8;         \
            return s_;                                                                \
        }                                                                             \
        int w_ = (int)((off) - 16) / 8;                                               \
        if ((off) < 16 || w_ >= np) return -1;                                        \
        exact = (off) == 16 + 8 * w_;                                                 \
        return ns + w_; }())

    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR) continue;
        bool exact = false;
        int c = CELL_OF(ins.a, exact);
        if (c < 0) continue;
        ir_ins_t next = i + 1 < n ? fn->code[i + 1] : ir_ins_t{ IR_NOP, 0, 0 };
        if (!exact || (next.op != IR_LOAD && next.op != IR_STORE) || next.a != 8 || (next.b & LD_F32)) { ok[c] = false; continue; }
        if (next.op == IR_STORE) { stores[c]++; store_at[c] = i + 1; }
        else
        {
            if (loads[c] && flags[c] != next.b) flags[c] = -1;
            if (!loads[c]) flags[c] = next.b;
            loads[c]++;
        }
    }

    bool any = false;
    for (int t = 0; t < ns; t++)
    {
        int i = store_at[t];
        if (!ok[t] || stores[t] != 1 || !loads[t] || i < 3) continue;
        ir_ins_t & src = fn->code[i - 3];
        ir_ins_t & ld  = fn->code[i - 2];
        if (src.op != IR_LOCAL_ADDR || ld.op != IR_LOAD || ld.a != 8 || ld.b != flags[t]) continue;
        bool exact = false;
        int64_t xoff = src.a, toff = fn->slots[t].offset;
        int x = CELL_OF(xoff, exact);
        if (x < 0 || x == t || !exact || !ok[x]) continue;
        bool whole = x < ns ? stores[x] == 1 : stores[x] == 0;
        if (!whole)
        {
            int seen = 0; // reads of t before x changes or paths merge
            for (int k = i + 1; k + 1 < n && fn->code[k].op != IR_LABEL; k++)
            {
                if (fn->code[k].op != IR_LOCAL_ADDR) continue;
                if (fn->code[k].a == xoff && fn->code[k + 1].op == IR_STORE) break;
                if (fn->code[k].a == toff && fn->code[k + 1].op == IR_LOAD) seen++;
            }
            if (seen != loads[t]) continue;
        }
        for (int k = 0; k + 1 < n; k++)
            if (fn->code[k].op == IR_LOCAL_ADDR && fn->code[k].a == toff && fn->code[k + 1].op == IR_LOAD)
            {
                fn->code[k].a = xoff;
                loads[x]++;
            }
        fn->code[i - 1].op = IR_NOP; // the store left its value on the stack: so does nothing
        fn->code[i].op = IR_NOP;
        fn->code[i - 1].a = fn->code[i].a = fn->code[i].b = 0;
        stores[t] = 0;
        ok[t] = false;
        any = true;
    }
    #undef CELL_OF
    free(ok); free(stores); free(loads); free(store_at); free(flags);
    return any;
}

// `local_addr x; push_int k; add` -> `local_addr x+k`, when it stays inside
// x's slot (field accesses through a forwarded pointer look like this)
static void fold_addresses(ir_func_t * fn)
{
    list_t<ir_ins_t> out = {};
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_ins_t ins = fn->code[i];
        if (ins.op == IR_ADD && out.count >= 2)
        {
            ir_ins_t & k = out[out.count - 1];
            ir_ins_t & a = out[out.count - 2];
            if (k.op == IR_PUSH_INT && a.op == IR_LOCAL_ADDR && a.a < 0)
            {
                int s = slot_index(fn, a.a);
                if (s >= 0 && slot_index(fn, a.a + k.a) == s)
                {
                    a.a += k.a;
                    out.count--;
                    continue;
                }
            }
        }
        push(out, ins);
    }
    free(fn->code.items);
    fn->code = out;
}

// ---- constant propagation -------------------------------------------------------
//
// flow sensitive: what each local holds, over every path to each label (a
// merge of different values, or a loop that changes it: unknown). a branch on
// a known value only follows the side that runs. a read of a local holding
// one constant on every path becomes that constant; fold then decides the
// branches it feeds. covers what forward can't: locals assigned more than
// once (`n = 4; n = n * 2`, `x = 1; if (c) x = 1`), or set before a loop
// that leaves them alone. only for slots whose address is never taken.

enum { CP_NONE, CP_CONST, CP_ANY, CP_SLOT }; // CP_SLOT: the address of slot v
struct cp_val_t { int kind; int64_t v; };

static bool cp_merge(cp_val_t & into, cp_val_t v)
{
    if (v.kind == CP_NONE || into.kind == CP_ANY || (into.kind == v.kind && into.v == v.v)) return false;
    if (into.kind == CP_NONE) into = v;
    else into.kind = CP_ANY;
    return true;
}

// one block (from `at`, the entry or a label, to the next label) with the
// locals `st`: what flows on to every successor (merged into in[], todo[]
// for those that changed), and - with rewrite - constant reads replaced
static bool cp_block(ir_func_t * fn, int at, cp_val_t * st, bool * ok, int * depth_at,
                     cp_val_t * in, bool * todo, bool rewrite)
{
    int ns = fn->slots.count;
    list_t<cp_val_t> stack = {};
    cp_val_t any = { CP_ANY, 0 };
    bool changed = false;
    #define CP_FLOW(label) do { int l_ = (int)(label);                                         \
        for (int s_ = 0; s_ < ns; s_++) if (cp_merge(in[l_ * ns + s_], st[s_])) todo[l_] = true; } while (0)
    if (fn->code[at].op == IR_LABEL) for (int k = 0; k < depth_at[fn->code[at].a]; k++) push(stack, any);
    for (int i = fn->code[at].op == IR_LABEL ? at + 1 : at; i < fn->code.count; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op == IR_LABEL) { CP_FLOW(ins.a); break; } // falls into the next block
        cp_val_t a, b, r = any;
        switch (ins.op)
        {
            case IR_PUSH_INT: r.kind = CP_CONST; r.v = ins.a; push(stack, r); continue;
            case IR_LOCAL_ADDR:
            {
                int s = ins.a < 0 ? slot_index(fn, ins.a) : -1;
                if (s >= 0 && ok[s]) { r.kind = CP_SLOT; r.v = s; }
                push(stack, r);
                continue;
            }
            case IR_LOAD:
                a = pop(stack);
                if (a.kind == CP_SLOT)
                {
                    r = st[a.v];
                    if (r.kind == CP_CONST) r.v = load_bits(r.v, (int)ins.a, (int)ins.b);
                    if (r.kind == CP_CONST && rewrite)
                    {
                        fn->code[i - 1] = ir_ins_t{ IR_PUSH_INT, r.v, 0 };
                        fn->code[i] = ir_ins_t{ IR_NOP, 0, 0 };
                        changed = true;
                    }
                }
                push(stack, r);
                continue;
            case IR_STORE:
                a = pop(stack); b = pop(stack);
                if (a.kind == CP_SLOT)
                {
                    cp_val_t & cur = st[a.v];
                    if (ins.a == 8) cur = b.kind == CP_CONST ? b : any;
                    else if (b.kind == CP_CONST && cur.kind == CP_CONST)
                    {
                        uint64_t mask = (1ull << (8 * ins.a)) - 1; // the low bytes change
                        cur.v = (int64_t)(((uint64_t)cur.v & ~mask) | ((uint64_t)b.v & mask));
                    }
                    else cur = any;
                }
                push(stack, b);
                continue;
            case IR_ZERO:
                if (stack[stack.count - 1].kind == CP_SLOT) { r.kind = CP_CONST; r.v = 0; st[stack[stack.count - 1].v] = r; }
                continue;
            case IR_DUP: push(stack, stack[stack.count - 1]); continue;
            case IR_JMP: CP_FLOW(ins.a); break;
            case IR_JZ: case IR_JNZ:
                a = pop(stack);
                if (a.kind != CP_CONST || (ins.op == IR_JZ) == (a.v == 0)) CP_FLOW(ins.a);
                if (a.kind == CP_CONST && (ins.op == IR_JZ) == (a.v == 0)) break; // always taken
                continue;
            case IR_JTABLE:
                a = pop(stack);
                for (int k = 0; k < ins.a; k++)
                    if (a.kind != CP_CONST || a.v == k) CP_FLOW(fn->code[i + 1 + k].a);
                break;
            case IR_RET: case IR_RET_VOID: break;
            default:
            {
                int pops, pushes;
                stack_effect(ins, &pops, &pushes);
                int64_t v;
                cp_val_t x = pops >= 1 ? stack[stack.count - 1] : any, y = pops >= 2 ? stack[stack.count - 2] : any;
                if (pops == 2 && x.kind == CP_CONST && y.kind == CP_CONST && eval_binary(ins.op, y.v, x.v, &v)) { r.kind = CP_CONST; r.v = v; }
                if (pops == 1 && x.kind == CP_CONST && eval_unary(ins.op, x.v, &v, ins.a)) { r.kind = CP_CONST; r.v = v; }
                stack.count -= pops;
                for (int k = 0; k < pushes; k++) push(stack, r);
                continue;
            }
        }
        break; // the path ends here
    }
    #undef CP_FLOW
    free(stack.items);
    return changed;
}

static bool propagate_constants(ir_t * ir, ir_func_t * fn)
{
    int n = fn->code.count, ns = fn->slots.count, nl = fn->label_count;
    if (!ns) return false;
    bool * ok = (bool *)malloc((size_t)ns); // 8 byte slots, every access direct
    for (int s = 0; s < ns; s++) ok[s] = fn->slots[s].size == 8;
    for (int i = 0; i + 1 < n; i++)
    {
        ir_ins_t & ins = fn->code[i], & nx = fn->code[i + 1];
        int s = ins.op == IR_LOCAL_ADDR && ins.a < 0 ? slot_index(fn, ins.a) : -1;
        if (s < 0) continue;
        bool direct = ins.a == fn->slots[s].offset
                   && (((nx.op == IR_LOAD || nx.op == IR_STORE) && !(nx.b & LD_F32)) || (nx.op == IR_ZERO && nx.a == 8));
        if (!direct) ok[s] = false;
    }
    int * depth_at = (int *)malloc(((size_t)nl + 1) * sizeof(int));
    int * pos = (int *)malloc(((size_t)nl + 1) * sizeof(int));
    ir_label_depths(ir, fn, depth_at);
    for (int i = 0; i < n; i++) if (fn->code[i].op == IR_LABEL) pos[fn->code[i].a] = i;
    // block nl is the entry (every local unknown), block l starts at label l
    cp_val_t * in = (cp_val_t *)calloc(((size_t)nl + 1) * ns, sizeof(cp_val_t));
    bool * todo = (bool *)calloc((size_t)nl + 1, sizeof(bool));
    cp_val_t * st = (cp_val_t *)malloc(sizeof(cp_val_t) * (size_t)ns);
    for (int s = 0; s < ns; s++) in[nl * ns + s].kind = CP_ANY;
    todo[nl] = true;
    for (bool again = true; again; )
    {
        again = false;
        for (int b = 0; b <= nl; b++)
        {
            if (!todo[b]) continue;
            todo[b] = false;
            again = true;
            memcpy(st, &in[b * ns], sizeof(cp_val_t) * (size_t)ns);
            cp_block(fn, b == nl ? 0 : pos[b], st, ok, depth_at, in, todo, false);
        }
    }
    bool changed = false; // rewrite with the final states (blocks never reached: left alone)
    for (int b = 0; b <= nl; b++)
    {
        bool reached = b == nl;
        for (int s = 0; s < ns && !reached; s++) reached = in[b * ns + s].kind != CP_NONE;
        if (!reached) continue;
        memcpy(st, &in[b * ns], sizeof(cp_val_t) * (size_t)ns);
        changed |= cp_block(fn, b == nl ? 0 : pos[b], st, ok, depth_at, in, todo, true);
    }
    free(ok); free(depth_at); free(pos); free(in); free(todo); free(st);
    return changed;
}

// ---- compile-time evaluation ------------------------------------------------------
//
// a call whose arguments are all constants runs now, in a small interpreter
// of the ir, and becomes its result: fib(20), pow(2, 10), a loop over a local
// table. its memory is the interpreted frames only (an address carries its
// frame); anything that could reach outside them - globals, strings,
// syscalls, calls through pointers - gives up, and so does a run past its
// step budget. -O0 evaluates nothing: the same result, at run time.

struct ev_word_t { int64_t v; int frame; }; // frame >= 0: an address in that frame
struct ev_frame_t { uint8_t * mem; int * tag; int bias, size; }; // tag: per 8 bytes, the frame stored there
struct ev_memo_t { int f, n; int64_t args[8]; bool ok; int64_t result; };
struct ev_t { ir_t * ir; list_t<ev_frame_t> frames; int64_t steps; int ** labels; };

static int64_t g_ev_budget = 50000000; // interpreted steps for the whole program
static list_t<ev_memo_t> g_ev_memo;

static uint8_t * ev_mem(ev_t & E, ev_word_t a, int64_t n)
{
    if (a.frame < 0 || a.frame >= E.frames.count) return 0;
    ev_frame_t & f = E.frames[a.frame];
    int64_t o = a.v + f.bias;
    return o >= 0 && o + n <= f.size ? f.mem + o : 0;
}

// the tag cells an access of n bytes at a touches: [*c0, *c1]; true when aligned to one cell
static bool ev_cells(ev_t & E, ev_word_t a, int64_t n, int64_t * c0, int64_t * c1)
{
    int64_t o = a.v + E.frames[a.frame].bias;
    *c0 = o / 8;
    *c1 = (o + (n ? n : 1) - 1) / 8;
    return o % 8 == 0 && n == 8;
}

static bool ev_tagged(ev_t & E, ev_word_t a, int64_t n)
{
    int64_t c0, c1;
    ev_cells(E, a, n, &c0, &c1);
    for (int64_t c = c0; c <= c1; c++) if (E.frames[a.frame].tag[c] >= 0) return true;
    return false;
}

static void ev_untag(ev_t & E, ev_word_t a, int64_t n)
{
    int64_t c0, c1;
    ev_cells(E, a, n, &c0, &c1);
    for (int64_t c = c0; c <= c1; c++) E.frames[a.frame].tag[c] = -1;
}

static bool ev_call(ev_t & E, int fi, ev_word_t * args, int nargs, ev_word_t * out)
{
    ir_func_t * fn = E.ir->funcs[fi];
    if (!fn->is_defined || fn->arg_words != nargs || E.frames.count >= 200) return false;
    if (!E.labels[fi])
    {
        E.labels[fi] = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
        for (int i = 0; i < fn->code.count; i++) if (fn->code[i].op == IR_LABEL) E.labels[fi][fn->code[i].a] = i;
    }
    int * lab = E.labels[fi];
    ev_frame_t fr = { 0, 0, fn->frame_size, fn->frame_size + 16 + 8 * nargs };
    fr.mem = (uint8_t *)calloc((size_t)fr.size, 1);
    fr.tag = (int *)malloc(sizeof(int) * (size_t)(fr.size / 8 + 1));
    for (int c = 0; c <= fr.size / 8; c++) fr.tag[c] = -1;
    int me = E.frames.count;
    push(E.frames, fr);
    for (int w = 0; w < nargs; w++) // the last argument at [rbp+16]
    {
        ev_word_t at = { 16 + 8 * w, me };
        memcpy(ev_mem(E, at, 8), &args[nargs - 1 - w].v, 8);
        fr.tag[(16 + 8 * w + fr.bias) / 8] = args[nargs - 1 - w].frame;
    }
    list_t<ev_word_t> st = {};
    bool ok = false;
    for (int pc = 0; pc < fn->code.count && --E.steps >= 0; pc++)
    {
        ir_ins_t & ins = fn->code[pc];
        ev_word_t a, b, r = { 0, -1 };
        uint8_t * p, * q;
        int64_t v, c0, c1, d0, d1;
        switch (ins.op)
        {
            case IR_NOP: case IR_LABEL: case IR_INLINE_BEGIN: case IR_INLINE_END: continue;
            case IR_PUSH_INT: r.v = ins.a; push(st, r); continue;
            case IR_LOCAL_ADDR: r.v = ins.a; r.frame = me; push(st, r); continue;
            case IR_POP: st.count--; continue;
            case IR_DUP: push(st, st[st.count - 1]); continue;
            case IR_LOAD:
                a = pop(st);
                if (!(p = ev_mem(E, a, ins.a))) goto done;
                if (ev_cells(E, a, ins.a, &c0, &c1)) r.frame = E.frames[a.frame].tag[c0];
                else if (ev_tagged(E, a, ins.a)) goto done; // part of an address
                if (ins.b & LD_F32) { float f; memcpy(&f, p, 4); r.v = f_bits((double)f); }
                else { uint64_t u = 0; memcpy(&u, p, (size_t)ins.a); r.v = load_bits((int64_t)u, (int)ins.a, (int)ins.b); }
                push(st, r);
                continue;
            case IR_STORE:
                a = pop(st); b = pop(st);
                if (!(p = ev_mem(E, a, ins.a)) || b.frame > a.frame) goto done; // (an address into a deeper frame would dangle)
                if (ev_cells(E, a, ins.a, &c0, &c1)) E.frames[a.frame].tag[c0] = b.frame;
                else if (b.frame >= 0) goto done;
                else ev_untag(E, a, ins.a);
                if (ins.b & LD_F32) { float f = (float)bits_f(b.v); memcpy(p, &f, 4); }
                else memcpy(p, &b.v, (size_t)ins.a); // little endian: the low bytes
                push(st, b);
                continue;
            case IR_ZERO:
                a = st[st.count - 1];
                if (!(p = ev_mem(E, a, ins.a))) goto done;
                memset(p, 0, (size_t)ins.a);
                ev_untag(E, a, ins.a);
                continue;
            case IR_COPY:
                a = pop(st); b = pop(st);
                if (!(p = ev_mem(E, a, ins.a)) || !(q = ev_mem(E, b, ins.a))) goto done;
                ev_cells(E, a, ins.a, &c0, &c1);
                ev_cells(E, b, ins.a, &d0, &d1);
                if (((a.v ^ b.v) & 7) && ev_tagged(E, b, ins.a)) goto done;
                memmove(p, q, (size_t)ins.a);
                for (int64_t c = 0; c <= c1 - c0; c++) E.frames[a.frame].tag[c0 + c] = E.frames[b.frame].tag[d0 + c];
                push(st, a);
                continue;
            case IR_JMP: pc = lab[ins.a]; continue;
            case IR_JZ: case IR_JNZ:
                a = pop(st);
                if ((ins.op == IR_JZ) == (a.frame < 0 && a.v == 0)) pc = lab[ins.a];
                continue;
            case IR_JTABLE:
                a = pop(st);
                if (a.frame >= 0 || a.v < 0 || a.v >= ins.a) goto done;
                pc = lab[fn->code[pc + 1 + a.v].a];
                continue;
            case IR_CALL:
            {
                ev_word_t cargs[16];
                if (ins.b > 16) goto done;
                st.count -= (int)ins.b;
                memcpy(cargs, &st.items[st.count], sizeof(ev_word_t) * (size_t)ins.b);
                if (!ev_call(E, (int)ins.a, cargs, (int)ins.b, &r)) goto done;
                push(st, r);
                continue;
            }
            case IR_RET: *out = pop(st); ok = out->frame < me; goto done; // not into the frame that ends
            case IR_RET_VOID: *out = r; ok = true; goto done;
            default:
            {
                int pops, pushes;
                stack_effect(ins, &pops, &pushes);
                bool arith = (ins.op >= IR_ADD && ins.op <= IR_U2F) || ins.op == IR_FSQRT;
                if (!arith) goto done; // globals, strings, calls through pointers, syscalls ...
                b = pop(st);
                if (pops == 1)
                {
                    if (b.frame >= 0 || !eval_unary(ins.op, b.v, &r.v, ins.a)) goto done;
                    push(st, r);
                    continue;
                }
                a = pop(st);
                if (a.frame >= 0 && b.frame >= 0 && a.frame != b.frame) goto done;
                if (!eval_binary(ins.op, a.v, b.v, &v)) goto done;
                r.v = v;
                if (a.frame >= 0 && b.frame >= 0) { if (ins.op == IR_ADD) goto done; } // offsets compare / subtract like addresses
                else if (a.frame >= 0 || b.frame >= 0) // address +- int stays an address
                {
                    if (ins.op != IR_ADD && !(ins.op == IR_SUB && a.frame >= 0)) goto done;
                    r.frame = a.frame >= 0 ? a.frame : b.frame;
                }
                push(st, r);
                continue;
            }
        }
    }
done:
    free(fr.mem);
    free(fr.tag);
    E.frames.count--;
    free(st.items);
    return ok;
}

// replace `push c1 .. push cn; call f` by f's result when it can run now
static bool evaluate_calls(ir_t * ir, ir_func_t * fn)
{
    bool changed = false;
    for (int i = 0; i < fn->code.count && g_ev_budget > 0; i++)
    {
        ir_ins_t & call = fn->code[i];
        if (call.op != IR_CALL || call.b > 8) continue;
        int n = (int)call.b, at[8], got = 0;
        for (int k = i - 1; k >= 0 && got < n; k--)
            if (fn->code[k].op == IR_PUSH_INT) at[n - 1 - got++] = k;
            else if (!is_marker(fn->code[k].op)) break;
        if (got < n) continue;
        ev_memo_t * m = 0;
        for (int j = 0; j < g_ev_memo.count && !m; j++)
        {
            ev_memo_t & e = g_ev_memo[j];
            bool same = e.f == call.a && e.n == n;
            for (int k = 0; k < n && same; k++) same = e.args[k] == fn->code[at[k]].a;
            if (same) m = &e;
        }
        if (!m)
        {
            ev_memo_t e = { (int)call.a, n, {}, false, 0 };
            ev_word_t args[8], out;
            for (int k = 0; k < n; k++) { e.args[k] = fn->code[at[k]].a; args[k].v = e.args[k]; args[k].frame = -1; }
            ev_t E = { ir, {}, g_ev_budget < 2000000 ? g_ev_budget : 2000000, 0 };
            E.labels = (int **)calloc((size_t)ir->funcs.count, sizeof(int *));
            int64_t start = E.steps;
            e.ok = ev_call(E, (int)call.a, args, n, &out) && out.frame < 0;
            e.result = out.v;
            g_ev_budget -= start - E.steps;
            for (int f = 0; f < ir->funcs.count; f++) free(E.labels[f]);
            free(E.labels);
            free(E.frames.items);
            push(g_ev_memo, e);
            m = &g_ev_memo[g_ev_memo.count - 1];
        }
        if (!m->ok) continue;
        for (int k = 0; k < n; k++) fn->code[at[k]] = ir_ins_t{ IR_NOP, 0, 0 };
        call = ir_ins_t{ IR_PUSH_INT, m->result, 0 };
        changed = true;
    }
    return changed;
}

// ---- copy propagation ---------------------------------------------------------
//
//   local_addr S; local_addr T; copy n      (T written by nothing else)
//   ... only reads of T ...                 (straight line, S unchanged)
//
// T is a copy of S for its whole life: read S instead and drop the copy.
// Both slots must be non-escaping (no hidden reads or writes through
// pointers or calls). this removes the temporaries of by-value struct
// arguments and struct returns once those calls are inlined.

static int prev_real(ir_func_t * fn, int i) // previous non-marker instruction
{
    for (i--; i >= 0 && is_marker(fn->code[i].op); i--) {}
    return i;
}

static int next_real(ir_func_t * fn, int i)
{
    for (i++; i < fn->code.count && is_marker(fn->code[i].op); i++) {}
    return i;
}

// is the local_addr at i only read through? (a load, or a copy's source)
static bool is_read_access(ir_func_t * fn, int i)
{
    int j = next_real(fn, i);
    if (j >= fn->code.count) return false;
    ir_op_t op = fn->code[j].op;
    if (op == IR_LOAD) return true;
    if (op == IR_LOCAL_ADDR || op == IR_GLOBAL_ADDR || op == IR_PUSH_STR)
    {
        int k = next_real(fn, j);
        return k < fn->code.count && fn->code[k].op == IR_COPY;
    }
    return false;
}

// follow the address a copy at c leaves on the stack to whatever consumes it:
// true if that is a drop, a load, or another copy's source (straight line).
// *used_at: where it is consumed (T is read through it there)
static bool copy_result_read_only(ir_func_t * fn, int c, int * used_at)
{
    int above = 0; // values pushed on top of ours
    for (int i = c + 1; i < fn->code.count; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op == IR_LABEL) return false;
        int pops, pushes;
        stack_effect(ins, &pops, &pushes);
        if (pops > above) // this instruction takes ours: at depth `above` from the top
        {
            int pos = above;
            *used_at = i;
            switch (ins.op)
            {
                case IR_POP:  return true;
                case IR_LOAD: return true;
                case IR_COPY: return pos == 1; // the source (the destination is on top)
                default:      return false;    // written through, stored, or escapes
            }
        }
        if (pushes < 0) return false;
        above += pushes - pops;
    }
    return false;
}

static bool propagate_one_copy(ir_t * ir, ir_func_t * fn, bool * clean)
{
    int n = fn->code.count;
    for (int c = 0; c < n; c++)
    {
        if (fn->code[c].op != IR_COPY) continue;
        int d = prev_real(fn, c), si = d >= 0 ? prev_real(fn, d) : -1;
        if (si < 0 || fn->code[d].op != IR_LOCAL_ADDR || fn->code[si].op != IR_LOCAL_ADDR) continue;
        int64_t toff = fn->code[d].a, soff = fn->code[si].a;
        if (toff >= 0 || soff >= 0) continue;
        int T = slot_index(fn, toff), S = slot_index(fn, soff);
        if (T < 0 || S < 0 || T == S || !clean[T] || !clean[S]) continue;
        if (fn->slots[T].offset != toff || fn->slots[S].offset != soff) continue;
        int size = fn->slots[T].size;
        if (fn->code[c].a != size || fn->slots[S].size != size) continue;

        // the copy leaves T's address: it may only be dropped or read from
        int used_at = c;
        if (!copy_result_read_only(fn, c, &used_at)) continue;

        // every other access of T: a read, after the copy. T is live up to
        // its last read, direct or through the copy's result
        int last = used_at;
        bool ok = true;
        for (int i = 0; i < n && ok; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (i == d || ins.op != IR_LOCAL_ADDR || ins.a >= 0 || slot_index(fn, ins.a) != T) continue;
            if (i < c || !is_read_access(fn, i)) ok = false;
            if (i > last) last = i;
        }
        if (!ok) continue;
        // straight line from the copy to T's last read, S untouched meanwhile
        for (int i = c + 1; i <= last && ok; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (ins.op == IR_LABEL) ok = false;
            else if (ins.op == IR_LOCAL_ADDR && ins.a < 0 && slot_index(fn, ins.a) == S && !is_read_access(fn, i)) ok = false;
        }
        if (!ok) continue;

        // rewrite: reads of T read S; the copy leaves S's address instead
        for (int i = 0; i < n; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (i != d && ins.op == IR_LOCAL_ADDR && ins.a < 0 && slot_index(fn, ins.a) == T)
                ins.a = soff + (ins.a - toff);
        }
        fn->code[d].op = IR_NOP; fn->code[d].a = 0; fn->code[d].b = 0;
        fn->code[c].op = IR_NOP; fn->code[c].a = 0; fn->code[c].b = 0;
        (void)ir;
        return true;
    }
    return false;
}

static void propagate_copies(ir_t * ir, ir_func_t * fn)
{
    if (!fn->slots.count) return;
    int * depth_at = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    bool * clean = (bool *)malloc((size_t)fn->slots.count + 1);
    for (int k = 0; k < 64; k++)
    {
        ir_label_depths(ir, fn, depth_at);
        ir_splittable(fn, depth_at, clean, 8, 64);
        if (!propagate_one_copy(ir, fn, clean)) break;
    }
    free(depth_at);
    free(clean);
}

// `local_addr x; zero n; pop` followed - before anything reads x, in
// straight line code - by stores to every 8 byte word of x: the zeroing is
// dead. (`T x = {a, b, c}` zeroes first, then fills every field.)
static void drop_dead_zeroing(ir_t * ir, ir_func_t * fn)
{
    int n = fn->code.count;
    if (!fn->slots.count) return;
    int * depth_at = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    bool * clean = (bool *)malloc((size_t)fn->slots.count + 1);
    ir_label_depths(ir, fn, depth_at);
    ir_splittable(fn, depth_at, clean, 8, 64);
    for (int i = 0; i + 2 < n; i++)
    {
        ir_ins_t & a = fn->code[i];
        if (a.op != IR_LOCAL_ADDR || a.a >= 0 || fn->code[i + 1].op != IR_ZERO || fn->code[i + 2].op != IR_POP) continue;
        int X = slot_index(fn, a.a);
        if (X < 0 || !clean[X] || fn->slots[X].offset != a.a || fn->code[i + 1].a != fn->slots[X].size) continue;
        int words = fn->slots[X].size / 8;
        uint64_t covered = 0, all = words >= 64 ? ~0ull : (1ull << words) - 1;
        for (int k = i + 3; k < n && covered != all; k++)
        {
            ir_ins_t & ins = fn->code[k];
            if (ins.op == IR_LABEL) break;
            if (ins.op != IR_LOCAL_ADDR || ins.a >= 0 || slot_index(fn, ins.a) != X) continue;
            int off = (int)(ins.a - fn->slots[X].offset);
            if (k + 1 < n && fn->code[k + 1].op == IR_STORE && fn->code[k + 1].a == 8 && off % 8 == 0)
                covered |= 1ull << (off / 8);
            else break; // read (or partial write) before every word is written
        }
        if (covered != all) continue;
        for (int k = 0; k < 3; k++) { fn->code[i + k].op = IR_NOP; fn->code[i + k].a = 0; fn->code[i + k].b = 0; }
    }
    free(depth_at);
    free(clean);
}

// a slot that is only ever written - stored to, zeroed, copied into - and
// never read or addressed otherwise is dead weight: its writes go (the values
// written are still computed, for their side effects). inlining leaves these
// behind for parameters the body never reads.
static bool drop_dead_stores(ir_func_t * fn)
{
    int n = fn->code.count, ns = fn->slots.count;
    if (!ns) return false;
    bool * written_only = (bool *)malloc((size_t)ns + 1);
    for (int s = 0; s < ns; s++) written_only[s] = true;
    #define OP_AT(k) ((k) < n ? fn->code[k].op : IR_NOP)
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR || ins.a >= 0) continue;
        int sl = slot_index(fn, ins.a);
        if (sl < 0) continue;
        bool write = OP_AT(i + 1) == IR_STORE
                  || ((OP_AT(i + 1) == IR_ZERO || OP_AT(i + 1) == IR_COPY) && OP_AT(i + 2) == IR_POP);
        if (!write) written_only[sl] = false;
    }
    bool any = false;
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR || ins.a >= 0) continue;
        int sl = slot_index(fn, ins.a);
        if (sl < 0 || !written_only[sl]) continue;
        // store: the value stays pushed. zero: nothing was pushed. copy: the
        // source address is what the pop now drops.
        int len = fn->code[i + 1].op == IR_ZERO ? 3 : 2;
        for (int k = 0; k < len; k++) fn->code[i + k] = ir_ins_t{ IR_NOP, 0, 0 };
        any = true;
    }
    #undef OP_AT
    free(written_only);
    return any;
}

// slots nothing refers to any more are dropped, and the frame recorded in
// the ir shrinks to the lowest slot still in use (the backend lays out the
// frame again anyway; this keeps --emit-ir honest)
static void compact_frame(ir_func_t * fn)
{
    if (!fn->code.count || fn->code[0].op != IR_NOP) return;
    int ns = fn->slots.count;
    bool * used = (bool *)calloc((size_t)ns + 1, sizeof(bool));
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR || ins.a >= 0) continue;
        int sl = slot_index(fn, ins.a);
        if (sl >= 0) used[sl] = true;
    }
    int kept = 0, low = 0;
    for (int s = 0; s < ns; s++)
    {
        if (!used[s]) continue;
        fn->slots[kept++] = fn->slots[s];
        if (-fn->slots[s].offset > low) low = (int)-fn->slots[s].offset;
    }
    fn->slots.count = kept;
    fn->frame_size = (low + 15) & ~15;
    fn->code[0].a = fn->frame_size;
    free(used);
}

// ---- reusing values: common subexpressions, loop invariants --------------------
//
// a pure expression - a run of constants, addresses, loads and arithmetic
// pushing one value - computed again with nothing in between that could
// change it is read back from a temporary; one that can't change inside a
// loop is computed once, before it. only worth it for loads from memory
// (through a pointer, of a global) and divisions: locals already live in
// registers and address arithmetic folds into operands. what a loop hoists
// must not crash where the loop wouldn't have run: an expression that could
// (a load through a pointer, a division) only comes from the start of the
// loop's condition, which runs on every entry anyway.

struct reuse_t { ir_func_t * fn; bool * escapes; }; // per local: address used other than by a direct access

static int local_id(ir_func_t * fn, int64_t off) // slots, then parameter words
{
    if (off < 0) return slot_index(fn, off);
    int w = (int)(off - 16) / 8;
    return off >= 16 && w < fn->arg_words ? fn->slots.count + w : -1;
}

// what instruction k writes: -1 nothing, a (non escaping) local's id, -2 memory
static int writes_at(reuse_t & r, int k)
{
    ir_ins_t * c = r.fn->code.items;
    switch (c[k].op)
    {
        case IR_STORE: case IR_ZERO: case IR_COPY:
        {
            int id = k > 0 && c[k - 1].op == IR_LOCAL_ADDR ? local_id(r.fn, c[k - 1].a) : -1;
            return id >= 0 && !r.escapes[id] ? id : -2;
        }
        case IR_CALL: case IR_CALL_PTR: case IR_SYSCALL: case IR_CLONE: case IR_XCHG: case IR_ATOMIC:
        case IR_CALL_C: case IR_MEMCOPY: case IR_MEMFILL: case IR_SIMD: return -2;
        default: return -1;
    }
}

static bool is_pure(ir_op_t op)
{
    return op == IR_PUSH_INT || op == IR_PUSH_STR || op == IR_PUSH_FUNC || op == IR_LOCAL_ADDR
        || op == IR_GLOBAL_ADDR || op == IR_LOAD || (op >= IR_ADD && op <= IR_U2F) || op == IR_FSQRT;
}

// the start of the pure expression whose value instruction e pushes, or -1
static int expr_start(ir_func_t * fn, int e)
{
    for (int k = e, need = 1; k >= 0 && is_pure(fn->code[k].op); k--)
    {
        int pops, pushes;
        stack_effect(fn->code[k], &pops, &pushes);
        need += pops - pushes;
        if (need == 0) return k;
    }
    return -1;
}

// could instruction k crash if it ran early? a division by a variable, a load through a pointer
static bool op_faults(ir_func_t * fn, int k)
{
    ir_op_t op = fn->code[k].op;
    ir_ins_t & prev = fn->code[k > 0 ? k - 1 : 0];
    if (op == IR_DIV || op == IR_MOD || op == IR_UDIV || op == IR_UMOD)
        return !(prev.op == IR_PUSH_INT && prev.a != 0 && prev.a != -1);
    return op == IR_LOAD && prev.op != IR_GLOBAL_ADDR && prev.op != IR_LOCAL_ADDR;
}

// does [s, e] read memory? could it crash? is keeping it worth a temporary?
// with w a write (writes_at): does that write change it?
static bool expr_facts(reuse_t & r, int s, int e, bool * mem, bool * faults, int w = -1)
{
    ir_ins_t * c = r.fn->code.items;
    bool worth = *mem = *faults = false, changed = false;
    for (int k = s; k <= e; k++)
    {
        ir_op_t op = c[k].op; // (a load or division is never first: its operand comes before it)
        *faults |= op_faults(r.fn, k);
        if (op == IR_DIV || op == IR_MOD || op == IR_UDIV || op == IR_UMOD || op == IR_FDIV || op == IR_FSQRT) worth = true;
        if (op != IR_LOAD) continue;
        int id = c[k - 1].op == IR_LOCAL_ADDR ? local_id(r.fn, c[k - 1].a) : -1;
        if (id >= 0 && !r.escapes[id]) { changed |= id == w; continue; } // in effect a register
        *mem = worth = true;
    }
    if (w != -1) return changed || (w == -2 && *mem);
    return worth;
}

static bool same_code(ir_func_t * fn, int a, int b, int len)
{
    for (int k = 0; k < len; k++)
    {
        ir_ins_t & x = fn->code[a + k], & y = fn->code[b + k];
        if (x.op != y.op || x.a != y.a || x.b != y.b) return false;
    }
    return true;
}

// [s, e] goes to a new temporary: kept in place (hoist < 0: the first
// occurrence stores it as it passes) or computed before instruction `hoist`;
// every occurrence starting at starts[] (ascending) loads it instead
static void reuse_rewrite(ir_func_t * fn, int s, int e, list_t<int> & starts, int hoist)
{
    ir_op_t last = fn->code[e].op;
    bool fl = (last >= IR_FADD && last <= IR_FNEG) || last == IR_I2F || last == IR_U2F || last == IR_FSQRT
           || last == IR_F32 || (last == IR_LOAD && (fn->code[e].b & LD_FLOAT));
    fn->frame_size += 8;
    ir_slot_t slot = { -fn->frame_size, 8, fl ? 1ull : 0 };
    push(fn->slots, slot);
    ir_ins_t addr = { IR_LOCAL_ADDR, slot.offset, 0 }, store = { IR_STORE, 8, 0 };
    ir_ins_t load = { IR_LOAD, 8, fl ? LD_FLOAT : 0 }, drop = { IR_POP, 0, 0 };
    list_t<ir_ins_t> out = {};
    for (int i = 0, next = 0; i < fn->code.count; i++)
    {
        if (i == hoist)
        {
            for (int k = s; k <= e; k++) push(out, fn->code[k]);
            push(out, addr); push(out, store); push(out, drop);
        }
        if (next < starts.count && i == starts[next])
        {
            push(out, addr); push(out, load);
            i += e - s;
            next++;
            continue;
        }
        push(out, fn->code[i]);
        if (hoist < 0 && i == e) { push(out, addr); push(out, store); }
    }
    free(fn->code.items);
    fn->code = out;
}

// one common subexpression: a later copy in the same block, nothing changed in between
static bool cse_one(reuse_t & r)
{
    ir_func_t * fn = r.fn;
    int n = fn->code.count;
    list_t<int> starts = {};
    for (int e = 0; e < n; e++)
    {
        int s = expr_start(fn, e);
        bool mem, faults;
        if (s < 0 || s == e || !expr_facts(r, s, e, &mem, &faults)) continue;
        int len = e - s + 1;
        starts.count = 0;
        for (int k = e + 1; k + len <= n; k++)
        {
            ir_op_t op = fn->code[k].op;
            if (op == IR_LABEL || op == IR_JMP || op == IR_RET || op == IR_RET_VOID || op == IR_JTABLE) break;
            if (expr_facts(r, s, e, &mem, &faults, writes_at(r, k))) break;
            if (same_code(fn, s, k, len)) { push(starts, k); k += len - 1; }
        }
        if (!starts.count) continue;
        reuse_rewrite(fn, s, e, starts, -1);
        free(starts.items);
        return true;
    }
    free(starts.items);
    return false;
}

// the base a load at k reads through: [*bs, *be], the load at base + a small field offset
static bool load_base(ir_func_t * fn, int k, int * bs, int * be)
{
    int e = k - 1;
    if (e >= 2 && fn->code[e].op == IR_ADD && fn->code[e - 1].op == IR_PUSH_INT
        && fn->code[e - 1].a >= 0 && fn->code[e - 1].a < 4096) e -= 2;
    *be = e;
    *bs = e >= 0 ? expr_start(fn, e) : -1;
    return *bs >= 0;
}

// may the load at k (a loop's, entered at `entry`) run before the loop? yes
// when its base was loaded through on the way in - in the straight code just
// before the loop, or at the start of the condition - so it isn't null
static bool load_proven(reuse_t & r, int k, int lo, int entry, int always_end)
{
    ir_func_t * fn = r.fn;
    int bs, be, s2, e2;
    if (!load_base(fn, k, &bs, &be)) return false;
    bool mem, f;
    for (int j = lo - 2; j >= 0; j--)
    {
        ir_op_t op = fn->code[j].op;
        if (is_label_ref(op) || op == IR_RET || op == IR_RET_VOID || op == IR_JTABLE) break;
        if (expr_facts(r, bs, be, &mem, &f, writes_at(r, j))) break; // the base changed: older loads prove nothing
        if (op == IR_LOAD && load_base(fn, j, &s2, &e2) && e2 - s2 == be - bs && same_code(fn, bs, s2, be - bs + 1))
            return true;
    }
    for (int j = entry + 1; j < always_end; j++)
        if (fn->code[j].op == IR_LOAD && load_base(fn, j, &s2, &e2) && e2 - s2 == be - bs
            && same_code(fn, bs, s2, be - bs + 1)) return true;
    return false;
}

// one loop invariant. loops are rotated (`jmp cond; body: ...; cond: ...;
// jnz body`): the jump into the condition is the only way in, and the code
// right before it runs once per entry to the loop.
static bool hoist_one(reuse_t & r)
{
    ir_func_t * fn = r.fn;
    int n = fn->code.count;
    int * pos = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    for (int i = 0; i < n; i++) if (fn->code[i].op == IR_LABEL) pos[fn->code[i].a] = i;
    bool * written = (bool *)malloc((size_t)fn->slots.count + fn->arg_words + 1);
    list_t<int> starts = {};
    bool done = false;
    for (int hi = 0; hi < n && !done; hi++)
    {
        ir_ins_t & back = fn->code[hi];
        if (back.op != IR_JMP && back.op != IR_JZ && back.op != IR_JNZ) continue;
        int lo = pos[back.a];
        if (lo >= hi || lo < 1 || fn->code[lo - 1].op != IR_JMP) continue;
        int entry = pos[fn->code[lo - 1].a];
        if (entry <= lo || entry > hi) continue;
        bool single = true; // nothing else jumps into the loop
        for (int k = 0; k < n && single; k++)
            if ((k < lo - 1 || k > hi) && fn->code[k].op != IR_LABEL && is_label_ref(fn->code[k].op)
                && pos[fn->code[k].a] >= lo && pos[fn->code[k].a] <= hi) single = false;
        if (!single) continue;
        bool memw = false;
        memset(written, 0, (size_t)fn->slots.count + fn->arg_words + 1);
        for (int k = lo; k <= hi; k++)
        {
            int w = writes_at(r, k);
            if (w == -2) memw = true;
            else if (w >= 0) written[w] = true;
        }
        int always_end = entry + 1; // the condition's start: runs on every entry
        while (always_end < hi && is_pure(fn->code[always_end].op)) always_end++;
        // `v = c0; jmp cond; body ... cond: v < c1; jnz body` with c0 < c1: the body runs
        // at least once, and so does its straight start (up to a label, jump or effect)
        ir_ins_t * c = fn->code.items;
        bool once = lo >= 5 && c[lo - 5].op == IR_PUSH_INT && c[lo - 4].op == IR_LOCAL_ADDR && c[lo - 3].op == IR_STORE
                 && c[lo - 2].op == IR_POP && entry + 5 == hi && c[hi].op == IR_JNZ && c[entry + 1].op == IR_LOCAL_ADDR
                 && c[entry + 1].a == c[lo - 4].a && c[entry + 2].op == IR_LOAD && c[entry + 3].op == IR_PUSH_INT
                 && c[entry + 4].op == IR_LT && c[lo - 5].a < c[entry + 3].a;
        int body_start_end = lo + 1;
        while (once && body_start_end < entry && !is_label_ref(c[body_start_end].op) && c[body_start_end].op != IR_LABEL
               && writes_at(r, body_start_end) != -2 && c[body_start_end].op != IR_RET && c[body_start_end].op != IR_RET_VOID)
            body_start_end++;
        for (int e = hi; e >= lo && !done; e--) // the largest expressions first
        {
            int s = expr_start(fn, e);
            bool mem, faults;
            if (s < lo || s == e || !expr_facts(r, s, e, &mem, &faults)) continue;
            if (mem && memw) continue;
            bool invariant = true;
            bool early = s > entry && e < always_end; // runs on every entry anyway
            for (int k = s; k <= e && faults && !early && invariant; k++)
                if (op_faults(fn, k)) invariant = fn->code[k].op == IR_LOAD && ((once && e < body_start_end)
                                                                                 || load_proven(r, k, lo, entry, always_end));
            for (int k = s + 1; k <= e && invariant; k++)
                if (fn->code[k].op == IR_LOAD && fn->code[k - 1].op == IR_LOCAL_ADDR)
                {
                    int id = local_id(fn, fn->code[k - 1].a);
                    if (id >= 0 && written[id]) invariant = false;
                }
            if (!invariant) continue;
            int len = e - s + 1;
            starts.count = 0;
            for (int k = lo; k + len <= hi + 1; k++)
                if (same_code(fn, s, k, len)) { push(starts, k); k += len - 1; }
            reuse_rewrite(fn, s, e, starts, lo - 1);
            done = true;
        }
    }
    free(pos); free(written); free(starts.items);
    return done;
}

static void reuse_values(ir_func_t * fn)
{
    for (int round = 0; round < 64; round++)
    {
        reuse_t r = { fn, (bool *)calloc((size_t)fn->slots.count + fn->arg_words + 1, sizeof(bool)) };
        for (int i = 0; i + 1 < fn->code.count; i++)
        {
            ir_op_t next = fn->code[i + 1].op;
            int id = fn->code[i].op == IR_LOCAL_ADDR ? local_id(fn, fn->code[i].a) : -1;
            if (id >= 0 && next != IR_LOAD && next != IR_STORE && next != IR_ZERO) r.escapes[id] = true;
        }
        bool did = cse_one(r) || hoist_one(r);
        free(r.escapes);
        if (!did) break;
    }
}

// ---- single use temporaries ---------------------------------------------------
//
// `let t = <pure expr>` read exactly once, later in the same straight-line
// code, with nothing in between that changes what the expression reads: the
// expression moves to the read and t disappears. a temporary in a register
// costs one, one spilled to the frame costs a store and a load; computed at
// its use it costs neither (s0 / maj in sha256's round: 12 values, 9 registers).
// slot s, stored once at st (`<expr> local_addr s; store 8; pop`) inside a
// loop, read only after that in the same loop: is <expr> address arithmetic
// on locals the loop never writes? then every read recomputes it (folding into
// the operand), and what is loaded through it becomes visibly loop invariant
// for hoist_one: an inlined `f(a[i])` inside a loop over j passes &a[i] in a
// parameter slot written on every iteration
static bool remat_ok(reuse_t & r, int s, int st, int * label_pos)
{
    ir_func_t * fn = r.fn;
    ir_ins_t * c = fn->code.items;
    int n = fn->code.count, lo = -1, hi = n;
    for (int k = st; k < n; k++) // the innermost loop around st: the nearest backward jump over it
    {
        ir_op_t op = c[k].op;
        if ((op == IR_JMP || op == IR_JZ || op == IR_JNZ) && label_pos[c[k].a] < st
            && (lo < 0 || label_pos[c[k].a] > lo)) { lo = label_pos[c[k].a]; hi = k; break; }
    }
    if (lo < 0) return false;
    int es = st - 1, len = 0;
    for (int need = 1; es >= 0; es--)
    {
        ir_op_t op = c[es].op;
        bool addr = op == IR_PUSH_INT || op == IR_LOCAL_ADDR || op == IR_GLOBAL_ADDR || op == IR_ADD || op == IR_SUB
                 || op == IR_MUL || op == IR_SHL || (op == IR_LOAD && c[es].a == 8 && es > 0 && c[es - 1].op == IR_LOCAL_ADDR);
        if (!addr || ++len > 12) return false;
        if (op == IR_LOCAL_ADDR) // a local that is read: not written in the loop, not escaping
        {
            if (es + 1 >= st || c[es + 1].op != IR_LOAD) return false;
            int id = local_id(fn, c[es].a);
            if (id < 0 || r.escapes[id] || id == s) return false;
            for (int k = lo; k <= hi; k++) if (writes_at(r, k) == id) return false;
        }
        int pops, pushes;
        stack_effect(c[es], &pops, &pushes);
        need += pops - pushes;
        if (need == 0) break;
    }
    if (es < lo) return false;
    for (int k = st + 3; k < n; k++) // every read inside the loop, after the store
        if (c[k].op == IR_LOCAL_ADDR && c[k].a == fn->slots[s].offset && k > hi) return false;
    return true;
}

static bool sink_one(reuse_t & r)
{
    ir_func_t * fn = r.fn;
    ir_ins_t * c = fn->code.items;
    int n = fn->code.count, ns = fn->slots.count;
    int * loads = (int *)calloc((size_t)ns + 1, sizeof(int)), * stores = (int *)calloc((size_t)ns + 1, sizeof(int));
    int * load_at = (int *)calloc((size_t)ns + 1, sizeof(int)), * store_at = (int *)calloc((size_t)ns + 1, sizeof(int));
    for (int i = 0; i + 1 < n; i++)
    {
        if (c[i].op != IR_LOCAL_ADDR || c[i].a >= 0) continue;
        int s = slot_index(fn, c[i].a);
        if (s < 0) continue;
        bool whole = c[i].a == fn->slots[s].offset && fn->slots[s].size == 8 && c[i + 1].a == 8 && !(c[i + 1].b & LD_F32);
        if (whole && c[i + 1].op == IR_LOAD) { loads[s]++; load_at[s] = i; }
        else if (whole && c[i + 1].op == IR_STORE && i + 2 < n && c[i + 2].op == IR_POP) { stores[s]++; store_at[s] = i; }
        else loads[s] = stores[s] = 99; // any other access
    }
    // loops (backward jumps): the innermost one around each store
    int * label_pos = (int *)calloc((size_t)fn->label_count + 1, sizeof(int));
    for (int i = 0; i < n; i++) if (c[i].op == IR_LABEL) label_pos[c[i].a] = i;
    bool did = false;
    for (int s = 0; s < ns && !did; s++)
    {
        int st = store_at[s], ld = load_at[s];
        if (stores[s] != 1 || loads[s] < 1 || loads[s] > 8 || ld < st || r.escapes[s]) continue;
        if (loads[s] > 1 && !remat_ok(r, s, st, label_pos)) continue;
        if (loads[s] > 1)
        {
            int es = st - 1; // remat_ok checked the shape
            for (int need = 1; ; es--) { int po, pu; stack_effect(c[es], &po, &pu); need += po - pu; if (!need) break; }
            list_t<ir_ins_t> out = {};
            for (int k = 0; k < n; k++)
            {
                if (k == es) { k = st + 2; continue; } // the expression, its store and pop
                if (k + 1 < n && c[k].op == IR_LOCAL_ADDR && c[k].a == fn->slots[s].offset && c[k + 1].op == IR_LOAD)
                {
                    for (int j = es; j < st; j++) push(out, c[j]);
                    k++;
                    continue;
                }
                push(out, c[k]);
            }
            free(fn->code.items);
            fn->code = out;
            did = true;
            break;
        }
        // the expression [es, st): pure, inlined bodies (markers) whole
        int es = -1, open = 0;
        for (int k = st - 1, need = 1; k >= 0; k--)
        {
            ir_op_t op = c[k].op;
            if (op == IR_INLINE_END) { open++; continue; }
            if (op == IR_INLINE_BEGIN) { if (--open < 0) break; continue; }
            if (!is_pure(op)) break;
            int pops, pushes;
            stack_effect(c[k], &pops, &pushes);
            need += pops - pushes;
            if (need == 0) { es = k; break; }
        }
        while (es > 0 && open > 0 && c[es - 1].op == IR_INLINE_BEGIN) { es--; open--; } // the first inlined body's start
        if (es < 0 || open != 0) continue;
        bool mem, faults, ok = true;
        expr_facts(r, es, st - 1, &mem, &faults);
        for (int k = st + 3; k < ld && ok; k++)
        {
            ir_op_t op = c[k].op;
            if (op == IR_LABEL || op == IR_JMP || op == IR_JZ || op == IR_JNZ || op == IR_JTABLE
                || op == IR_RET || op == IR_RET_VOID) ok = false;
            int w = writes_at(r, k);
            if (w == -1) continue;
            if ((w == -2 && faults) || expr_facts(r, es, st - 1, &mem, &faults, w)) ok = false;
        }
        if (!ok) continue;
        list_t<ir_ins_t> out = {};
        for (int k = 0; k < es; k++) push(out, c[k]);
        for (int k = st + 3; k < ld; k++) push(out, c[k]);
        for (int k = es; k < st; k++) push(out, c[k]);
        for (int k = ld + 2; k < n; k++) push(out, c[k]);
        free(fn->code.items);
        fn->code = out;
        did = true;
    }
    free(loads); free(stores); free(load_at); free(store_at); free(label_pos);
    return did;
}

// ---- rotates ------------------------------------------------------------------
//
// (x >> n) | (x << (64 - n))                  -> ror64 x, n
// ((x >> n) | (x << (32 - n))) & 0xffffffff   -> ror32 x, n   when x < 2^32
// (either order of the shifts, x a local). x < 2^32 is known of a local whose
// every store writes a value below 2^32: a constant, an unsigned load of at
// most 4 bytes, `& k`, `>> 32+`, a ror32, or another such local (a fixpoint).
static bool small_value(ir_func_t * fn, int v, bool * u32) // does the value ending at v fit in 32 bits?
{
    ir_ins_t * c = fn->code.items;
    if (v < 0) return false;
    ir_ins_t & e = c[v];
    bool k_before = v > 0 && c[v - 1].op == IR_PUSH_INT;
    uint64_t k = k_before ? (uint64_t)c[v - 1].a : 0;
    switch (e.op)
    {
        case IR_PUSH_INT: return (uint64_t)e.a <= 0xffffffffull;
        case IR_ROR32:    return true;
        case IR_AND:      return k_before && k <= 0xffffffffull;
        case IR_SHR:      return k_before && k >= 32 && k < 64;
        case IR_LOAD:
            if (e.a <= 4) return !(e.b & (LD_SIGNED | LD_F32));
            if (e.a == 8 && v > 0 && c[v - 1].op == IR_LOCAL_ADDR && c[v - 1].a < 0)
            {
                int s = slot_index(fn, c[v - 1].a);
                return s >= 0 && c[v - 1].a == fn->slots[s].offset && u32[s];
            }
            return false;
        default: return false;
    }
}

static void fuse_rotates(ir_func_t * fn)
{
    int n = fn->code.count, ns = fn->slots.count;
    if (!ns || n < 9) return;
    ir_ins_t * c = fn->code.items;
    bool * u32 = (bool *)malloc((size_t)ns + 1);
    for (int s = 0; s < ns; s++) u32[s] = fn->slots[s].size == 8;
    for (bool changed = true; changed; )
    {
        changed = false;
        for (int i = 0; i + 1 < n; i++)
        {
            if (c[i].op != IR_LOCAL_ADDR || c[i].a >= 0) continue;
            int s = slot_index(fn, c[i].a);
            if (s < 0 || !u32[s]) continue;
            ir_ins_t & nx = c[i + 1];
            bool whole = c[i].a == fn->slots[s].offset && nx.a == 8 && !(nx.b & LD_F32);
            bool ok = whole && (nx.op == IR_LOAD || (nx.op == IR_ZERO && i + 2 < n && c[i + 2].op == IR_POP)
                               || (nx.op == IR_STORE && small_value(fn, i - 1, u32)));
            if (!ok) { u32[s] = false; changed = true; }
        }
    }
    list_t<ir_ins_t> out = {};
    for (int i = 0; i < n; i++)
    {
        //  local_addr x; load 8; push p; shr|shl; local_addr x; load 8; push q; shl|shr; or
        ir_ins_t * w = c + i;
        bool shape = i + 8 < n && w[0].op == IR_LOCAL_ADDR && w[1].op == IR_LOAD && w[1].a == 8
                  && w[4].op == IR_LOCAL_ADDR && w[4].a == w[0].a && w[5].op == IR_LOAD && w[5].a == 8
                  && w[2].op == IR_PUSH_INT && w[6].op == IR_PUSH_INT && w[8].op == IR_OR
                  && ((w[3].op == IR_SHR && w[7].op == IR_SHL) || (w[3].op == IR_SHL && w[7].op == IR_SHR))
                  && !((w[1].b | w[5].b) & LD_F32);
        if (shape)
        {
            int64_t r = w[3].op == IR_SHR ? w[2].a : w[6].a, l = w[3].op == IR_SHR ? w[6].a : w[2].a;
            int s = w[0].a < 0 ? slot_index(fn, w[0].a) : -1;
            bool x32 = s >= 0 && w[0].a == fn->slots[s].offset && u32[s];
            bool masked = i + 10 < n && w[9].op == IR_PUSH_INT && w[9].a == 0xffffffffll && w[10].op == IR_AND;
            ir_op_t op = r > 0 && r < 64 && r + l == 64 ? IR_ROR64
                       : r > 0 && r < 32 && r + l == 32 && x32 && masked ? IR_ROR32 : IR_NOP;
            if (op != IR_NOP)
            {
                push(out, w[0]); push(out, w[1]);
                ir_ins_t k = { IR_PUSH_INT, r, 0 }, ro = { op, 0, 0 };
                push(out, k); push(out, ro);
                i += op == IR_ROR32 ? 10 : 8; // ror32 leaves the high half zero: the mask goes too
                continue;
            }
        }
        push(out, c[i]);
    }
    free(fn->code.items);
    fn->code = out;
    free(u32);
}

// an inlined call stores its arguments last to first:
//   <a> <b> local_addr y; store 8; pop; local_addr x; store 8; pop
// becomes <a> local_addr x; store 8; pop; <b> local_addr y; store 8; pop
// (b pure, not reading x): each store right after its value, as sink_one wants
static void order_arg_stores(ir_func_t * fn)
{
    for (bool changed = true; changed; )
    {
        changed = false;
        ir_ins_t * c = fn->code.items;
        int n = fn->code.count;
        for (int j = 1; j + 5 < n && !changed; j++)
        {
            ir_ins_t * w = c + j;
            if (w[0].op != IR_LOCAL_ADDR || w[1].op != IR_STORE || w[1].a != 8 || w[2].op != IR_POP
                || w[3].op != IR_LOCAL_ADDR || w[4].op != IR_STORE || w[4].a != 8 || w[5].op != IR_POP
                || w[0].a >= 0 || w[3].a >= 0 || w[0].a == w[3].a) continue;
            int bs = expr_start(fn, j - 1);
            if (bs < 1) continue;
            bool reads_x = false;
            for (int k = bs; k < j; k++) reads_x |= c[k].op == IR_LOCAL_ADDR && slot_index(fn, c[k].a) == slot_index(fn, w[3].a);
            if (reads_x) continue;
            list_t<ir_ins_t> out = {};
            for (int k = 0; k < bs; k++) push(out, c[k]);
            for (int k = j + 3; k < j + 6; k++) push(out, c[k]);
            for (int k = bs; k < j + 3; k++) push(out, c[k]);
            for (int k = j + 6; k < n; k++) push(out, c[k]);
            free(fn->code.items);
            fn->code = out;
            changed = true;
        }
    }
}

static void sink_temps(ir_func_t * fn)
{
    order_arg_stores(fn);
    for (int round = 0; round < 256; round++)
    {
        reuse_t r = { fn, (bool *)calloc((size_t)fn->slots.count + fn->arg_words + 1, sizeof(bool)) };
        for (int i = 0; i + 1 < fn->code.count; i++)
        {
            ir_op_t next = fn->code[i + 1].op;
            int id = fn->code[i].op == IR_LOCAL_ADDR ? local_id(fn, fn->code[i].a) : -1;
            if (id >= 0 && next != IR_LOAD && next != IR_STORE && next != IR_ZERO) r.escapes[id] = true;
        }
        bool did = sink_one(r);
        free(r.escapes);
        if (!did) break;
    }
}

// every pass over one function. `evaluate`: also run calls with constant
// arguments at compile time (needs every function it may reach to have its
// final, dense label ids: not yet the case while inlining)
static void optimize_function(ir_t * ir, ir_func_t * fn, bool evaluate)
{
    cleanup_function(ir, fn);
    // fold and forward feed each other: a folded initializer forwards
    // into its uses, which fold in turn (chains: p -> q -> &x too)
    for (int k = 0; k < 16; k++)
    {
        bool folded = fold_constants(fn);
        bool forwarded = forward_function(ir, fn);
        if (forward_copies(fn)) { forwarded = true; cleanup_function(ir, fn); }
        bool known = propagate_constants(ir, fn);
        if (evaluate && evaluate_calls(ir, fn)) known = true; // both passes must run
        if (folded || known) cleanup_function(ir, fn);
        if (!folded && !forwarded && !known) break;
    }
    fold_addresses(fn);
    cleanup_function(ir, fn);
    for (int k = 0; k < 4; k++) // each round can expose the next copy
    {
        int before = fn->code.count;
        propagate_copies(ir, fn);
        cleanup_function(ir, fn);
        if (fn->code.count == before) break;
    }
    drop_dead_zeroing(ir, fn);
    fuse_rotates(fn);
    sink_temps(fn);
    reuse_values(fn);
    if (drop_dead_stores(fn)) cleanup_function(ir, fn);
    compact_frame(fn);
}

static void optimize_program(ir_t * ir)
{
    for (int i = 0; i < ir->funcs.count; i++) optimize_function(ir, ir->funcs[i], true);
}
