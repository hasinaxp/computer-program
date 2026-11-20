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
//    fold      constant folding: an operation on constants becomes its
//              result, `x + 0`, `x * 1` and friends disappear, and a
//              branch on a constant becomes a jump (or nothing). it runs
//              in a loop with forward, so constants flow through chains of
//              variables and through the parameters of inlined calls, and
//              the branches they decide take their dead code with them.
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
        if (k1 && eval_unary(ins.op, out[p1].a, &r))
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
                   && (fn->code[i + 1].a == 8 || fn->code[i + 1].a == 1);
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
        if (store_size[s] == 1 && value[s].kind == S_CONST) value[s].v &= 0xff; // what memory holds
        if (store_size[s] == 1 && value[s].kind == S_ADDR) ok[s] = false;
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
                    if (fn->code[i + 1].a == 1) vv &= 0xff; // a 1 byte load zero extends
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

static void optimize_program(ir_t * ir)
{
    for (int i = 0; i < ir->funcs.count; i++)
    {
        ir_func_t * fn = ir->funcs[i];
        cleanup_function(ir, fn);
        // fold and forward feed each other: a folded initializer forwards
        // into its uses, which fold in turn (chains: p -> q -> &x too)
        for (int k = 0; k < 16; k++)
        {
            bool folded = fold_constants(fn);
            bool forwarded = forward_function(ir, fn);
            if (folded) cleanup_function(ir, fn);
            if (!folded && !forwarded) break;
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
        if (drop_dead_stores(fn)) cleanup_function(ir, fn);
        compact_frame(fn);
    }
}
