#pragma once

// ============================================================================
//  ir_util.hpp
//
//  Small facts about the IR, and constant evaluation, shared by the
//  optimizing passes (optimize.hpp) and the optimizing backend (codegen_opt.hpp).
// ============================================================================

// does the instruction name a label in `a`?
static bool is_label_ref(ir_op_t op)
{
    return op == IR_LABEL || op == IR_JMP || op == IR_JZ || op == IR_JNZ || op == IR_CASE;
}

// stack effect of an instruction: values popped / pushed. -1 pushed = the
// instruction ends the path (ret).
static void stack_effect(ir_ins_t & ins, int * pops, int * pushes)
{
    *pops = 0; *pushes = 0;
    switch (ins.op)
    {
        case IR_NOP: case IR_LABEL: case IR_JMP: case IR_INLINE_BEGIN: case IR_INLINE_END:
        case IR_CASE: break;
        case IR_JTABLE:   *pops = 1; *pushes = -1; break;
        case IR_PUSH_INT: case IR_PUSH_STR: case IR_PUSH_FUNC: case IR_LOCAL_ADDR:
        case IR_GLOBAL_ADDR: case IR_PUSH_RT: *pushes = 1; break;
        case IR_DUP: *pops = 1; *pushes = 2; break;
        case IR_POP: case IR_JZ: case IR_JNZ: *pops = 1; break;
        case IR_LOAD: case IR_ZERO: case IR_NEG: case IR_BNOT: case IR_LNOT: case IR_FNEG:
        case IR_I2F: case IR_F2I: case IR_U2F: case IR_FSQRT: case IR_SEXT: case IR_F32:
            *pops = 1; *pushes = 1; break;
        case IR_MEMCOPY: case IR_MEMFILL: case IR_SIMD: *pops = 3; *pushes = 1; break;
        case IR_CALL:     *pops = (int)ins.b; *pushes = 1; break;
        case IR_CALL_PTR: *pops = (int)ins.b + 1; *pushes = 1; break;
        case IR_SYSCALL:  *pops = (int)ins.a; *pushes = 1; break;
        case IR_CALL_C:   *pops = (int)ins.a + (call_c_import(ins) < 0 ? 1 : 0); *pushes = 1; break;
        case IR_CLONE:    *pops = 5; *pushes = 1; break;
        case IR_ATOMIC:   *pops = ins.a == ATOMIC_LOAD ? 1 : ins.a == ATOMIC_ADD ? 2 : 3; *pushes = 1; break;
        case IR_RET:      *pops = 1; *pushes = -1; break;
        case IR_RET_VOID: *pushes = -1; break;
        default:          *pops = 2; *pushes = 1; break; // binary ops, compares, store, copy, xchg
    }
}

// the stack depth at every label of fn, following jumps (labels reached only
// by a backward jump get their depth from that jump). -1: unreachable.
static void ir_label_depths(ir_t * ir, ir_func_t * fn, int * depth_of)
{
    (void)ir;
    for (int i = 0; i < fn->label_count; i++) depth_of[i] = -1;
    for (bool changed = true; changed; )
    {
        changed = false;
        int d = 0; // depth before the current instruction, -1: not reached
        int table_d = -1; // depth after the last jump table's index is popped
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (ins.op == IR_CASE)
            {
                int & ld = depth_of[ins.a];
                if (table_d >= 0 && ld < 0) { ld = table_d; changed = true; }
                continue;
            }
            table_d = ins.op == IR_JTABLE && d >= 0 ? d - 1 : -1; // entries follow their table directly
            if (ins.op == IR_LABEL)
            {
                int & ld = depth_of[ins.a];
                if (d >= 0 && ld < 0) { ld = d; changed = true; }
                d = ld;
                continue;
            }
            if (d < 0) continue;
            int pops, pushes;
            stack_effect(ins, &pops, &pushes);
            if (pushes < 0) { d = -1; continue; }
            d += pushes - pops;
            if (ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ)
            {
                int & ld = depth_of[ins.a];
                if (ld < 0) { ld = d; changed = true; }
                if (ins.op == IR_JMP) d = -1;
            }
        }
    }
}

// give every function its own dense label ids 0 .. label_count-1. labels are
// numbered program wide while generating (and inlining); after this every
// per function table of the passes and the backend is sized by the function
// instead of by the whole program - which made compile time quadratic.
static void renumber_labels(ir_t * ir)
{
    int * map = (int *)malloc(((size_t)ir->label_count + 1) * sizeof(int));
    for (int i = 0; i < ir->label_count; i++) map[i] = -1;
    list_t<int> used = {};
    int most = 0;
    for (int f = 0; f < ir->funcs.count; f++)
    {
        ir_func_t * fn = ir->funcs[f];
        int n = 0;
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (!is_label_ref(ins.op)) continue;
            int old = (int)ins.a;
            if (map[old] < 0) { map[old] = n++; push(used, old); }
            ins.a = map[old];
        }
        for (int k = 0; k < used.count; k++) map[used[k]] = -1;
        used.count = 0;
        fn->label_count = n;
        if (n > most) most = n;
    }
    ir->label_count = most; // now: the most any one function has
    free(map);
    free(used.items);
}

// the frame slot containing rbp offset `off` (slots are recorded in
// allocation order: offsets strictly decreasing), or -1
static int slot_index(ir_func_t * fn, int64_t off)
{
    int lo = 0, hi = fn->slots.count - 1;
    while (lo <= hi)
    {
        int mid = (lo + hi) / 2;
        ir_slot_t & s = fn->slots[mid];
        if (off < s.offset) lo = mid + 1;
        else if (off >= s.offset + s.size) hi = mid - 1;
        else return mid;
    }
    return -1;
}

static bool spills_stack(ir_op_t op) // ops after which nothing stays in registers
{
    switch (op)
    {
        case IR_JMP: case IR_JZ: case IR_JNZ: case IR_CALL: case IR_CALL_PTR:
        case IR_SYSCALL: case IR_CLONE: case IR_XCHG: case IR_ATOMIC: case IR_CALL_C: case IR_PUSH_RT:
        case IR_U2F: case IR_RET: case IR_RET_VOID: case IR_MEMCOPY: case IR_MEMFILL: case IR_JTABLE:
            return true;
        default:
            return false;
    }
}

// slots whose address never escapes and that can be split into independent
// 8 byte fields (scalar replacement). their address must only ever be used -
// as is or plus a constant - by an 8 byte load / store, whole by zero / copy,
// or dropped; and never sit on the stack across a label, jump or call (in the
// backend it exists only inside the compiler). simulated over the IR with
// symbolic addresses. depth_at: from ir_label_depths.
static void ir_splittable(ir_func_t * fn, int * depth_at, bool * sra, int min_size, int max_size)
{
    int ns = fn->slots.count, n = fn->code.count;
    for (int s = 0; s < ns; s++) sra[s] = fn->slots[s].size >= min_size && fn->slots[s].size <= max_size;

    struct sv_t { int slot; int64_t off; bool cst; int64_t v; }; // slot >= 0: &slot + off
    list_t<sv_t> st = {};
    sv_t unk = { -1, 0, false, 0 };
    bool live = true;
    #define FAIL(e) do { if ((e).slot >= 0) sra[(e).slot] = false; } while (0)
    #define FAIL_ALL() do { for (int k_ = 0; k_ < st.count; k_++) FAIL(st[k_]); } while (0)
    #define FIELD_OK(e, bytes) ((bytes) == 8 && (e).off % 8 == 0 && (e).off >= 0 \
                                && (e).off + 8 <= fn->slots[(e).slot].size)
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op == IR_LABEL)
        {
            FAIL_ALL();
            int d = depth_at[ins.a];
            live = d >= 0;
            st.count = 0;
            for (int k = 0; k < d; k++) push(st, unk);
            continue;
        }
        if (!live) continue;
        switch (ins.op)
        {
            case IR_NOP: case IR_INLINE_BEGIN: case IR_INLINE_END: break;
            case IR_LOCAL_ADDR:
            {
                sv_t v = unk;
                int sl = ins.a < 0 ? slot_index(fn, ins.a) : -1;
                if (sl >= 0) { v.slot = sl; v.off = ins.a - fn->slots[sl].offset; }
                push(st, v);
                break;
            }
            case IR_PUSH_INT: { sv_t v = unk; v.cst = true; v.v = ins.a; push(st, v); break; }
            case IR_ADD: case IR_SUB:
            {
                sv_t b = pop(st), a = pop(st), r = unk;
                bool add = ins.op == IR_ADD;
                if (a.slot >= 0 && b.cst)              { r = a; r.off += add ? b.v : -b.v; }
                else if (add && b.slot >= 0 && a.cst)  { r = b; r.off += a.v; }
                else
                {
                    FAIL(a); FAIL(b);
                    if (a.cst && b.cst) { r.cst = true; r.v = add ? a.v + b.v : a.v - b.v; }
                }
                push(st, r);
                break;
            }
            case IR_LOAD:
            {
                sv_t a = pop(st);
                if (a.slot >= 0 && !FIELD_OK(a, ins.a)) FAIL(a);
                push(st, unk);
                break;
            }
            case IR_STORE:
            {
                sv_t a = pop(st), v = pop(st);
                if (a.slot >= 0 && !FIELD_OK(a, ins.a)) FAIL(a);
                FAIL(v); // an address stored somewhere escapes
                push(st, unk);
                break;
            }
            case IR_ZERO:
            {
                sv_t & a = st[st.count - 1];
                if (a.slot >= 0 && !(a.off == 0 && ins.a == fn->slots[a.slot].size)) FAIL(a);
                if (ins.a > 64) FAIL_ALL(); // the large form spills
                break;
            }
            case IR_COPY:
            {
                sv_t d = pop(st), sr = pop(st);
                if (d.slot >= 0 && !(d.off == 0 && ins.a == fn->slots[d.slot].size)) FAIL(d);
                if (sr.slot >= 0 && !(sr.off == 0 && ins.a == fn->slots[sr.slot].size)) FAIL(sr);
                if (ins.a > 64) { FAIL(d); FAIL(sr); FAIL_ALL(); }
                push(st, d);
                break;
            }
            case IR_POP: pop(st); break;
            case IR_DUP: FAIL(st[st.count - 1]); push(st, st[st.count - 1]); break;
            default:
            {
                int pops, pushes;
                stack_effect(ins, &pops, &pushes);
                for (int k = 0; k < pops; k++) FAIL(st[st.count - 1 - k]);
                st.count -= pops;
                if (spills_stack(ins.op)) FAIL_ALL();
                if (pushes < 0) { live = false; st.count = 0; break; }
                for (int k = 0; k < pushes; k++) push(st, unk);
                if (ins.op == IR_JMP) live = false;
                break;
            }
        }
    }
    #undef FAIL
    #undef FAIL_ALL
    #undef FIELD_OK
    free(st.items);
}

// which 16 byte slots are vector values the backend may keep in one xmm
// register: every use of the slot's address is a whole-value operand of
// IR_SIMD, IR_COPY 16 or IR_ZERO 16, consumed in the same straight run of code
// (no label or jump while it waits on the stack). lane access (v.x, v[i]),
// partial stores and escaping addresses leave the slot in memory.
// used_until[s]: the last instruction consuming the slot's address (its live
// range must reach it: an address can wait on the stack for a later op)
static void ir_vector_slots(ir_func_t * fn, int * depth_at, const bool * sra, bool * vec, int * used_until)
{
    int ns = fn->slots.count, n = fn->code.count;
    for (int s = 0; s < ns; s++) { vec[s] = fn->slots[s].size == 16 && !sra[s]; used_until[s] = 0; }
    struct sv_t { int slot; int64_t off; };
    list_t<sv_t> st = {};
    sv_t unk = { -1, 0 };
    bool live = true;
    #define FAIL(e) do { if ((e).slot >= 0) vec[(e).slot] = false; } while (0)
    #define FAIL_ALL() do { for (int k_ = 0; k_ < st.count; k_++) FAIL(st[k_]); } while (0)
    #define WHOLE(e) ((e).slot < 0 || (e).off == 0)
    #define USE(e) do { if ((e).slot >= 0 && used_until[(e).slot] < i) used_until[(e).slot] = i; } while (0)
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op == IR_LABEL)
        {
            FAIL_ALL();
            int d = depth_at[ins.a];
            live = d >= 0;
            st.count = 0;
            for (int k = 0; k < d; k++) push(st, unk);
            continue;
        }
        if (!live) continue;
        switch (ins.op)
        {
            case IR_NOP: case IR_INLINE_BEGIN: case IR_INLINE_END: break;
            case IR_LOCAL_ADDR:
            {
                sv_t v = unk;
                int sl = ins.a < 0 ? slot_index(fn, ins.a) : -1;
                if (sl >= 0) { v.slot = sl; v.off = ins.a - fn->slots[sl].offset; }
                push(st, v);
                break;
            }
            case IR_SIMD:
            {
                sv_t y = pop(st), x = pop(st), d = pop(st);
                bool ok = ins.a != SV_MASK && ins.a != SV_SHL && ins.a != SV_SHR;
                if (!ok || !WHOLE(y)) FAIL(y);
                if (!ok || !WHOLE(x)) FAIL(x);
                if (!ok || !WHOLE(d)) FAIL(d);
                USE(x); USE(y); USE(d);
                push(st, d);
                break;
            }
            case IR_COPY:
            {
                sv_t d = pop(st), sr = pop(st);
                bool split = (d.slot >= 0 && sra[d.slot]) || (sr.slot >= 0 && sra[sr.slot]); // to / from a split struct: memory
                if (ins.a != 16 || !WHOLE(d) || split) FAIL(d);
                if (ins.a != 16 || !WHOLE(sr) || split) FAIL(sr);
                USE(d); USE(sr);
                push(st, d);
                break;
            }
            case IR_ZERO:
            {
                sv_t a = pop(st);
                if (ins.a != 16 || !WHOLE(a)) FAIL(a);
                USE(a);
                push(st, unk);
                break;
            }
            case IR_POP: { sv_t e = pop(st); USE(e); break; }
            default:
            {
                int pops, pushes;
                stack_effect(ins, &pops, &pushes);
                for (int k = 0; k < pops; k++) FAIL(st[st.count - 1 - k]);
                st.count -= pops;
                if (ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ || spills_stack(ins.op)) FAIL_ALL();
                if (pushes < 0) { live = false; st.count = 0; break; }
                for (int k = 0; k < pushes; k++) push(st, unk);
                if (ins.op == IR_JMP) live = false;
                break;
            }
        }
    }
    #undef FAIL
    #undef FAIL_ALL
    #undef WHOLE
    #undef USE
    free(st.items);
}

// ---- evaluating ops on constants (the optimizer and the backend fold with these)
//
// results must be bit for bit what the machine would compute: integer
// arithmetic wraps, shift counts are masked to 6 bits, cvttsd2si gives
// INT64_MIN when out of range. operations that trap (division by zero,
// INT64_MIN / -1) and float results that are NaN stay at runtime.

static bool bits_is_nan(int64_t bits) { double d; memcpy(&d, &bits, 8); return d != d; }
static double bits_f(int64_t bits) { double d; memcpy(&d, &bits, 8); return d; }
static int64_t f_bits(double d) { int64_t b; memcpy(&b, &d, 8); return b; }

// what IR_LOAD (size, flags) reads back from memory holding v's low bytes
// (not LD_F32: that is a conversion, not a reinterpretation)
static int64_t load_bits(int64_t v, int size, int flags)
{
    if (size >= 8) return v;
    int sh = 64 - 8 * size;
    return (flags & LD_SIGNED) ? (int64_t)((uint64_t)v << sh) >> sh : (int64_t)(((uint64_t)v << sh) >> sh);
}


static bool eval_binary(ir_op_t op, int64_t a, int64_t b, int64_t * out)
{
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    switch (op)
    {
        case IR_ADD: *out = (int64_t)(ua + ub); return true;
        case IR_SUB: *out = (int64_t)(ua - ub); return true;
        case IR_MUL: *out = (int64_t)(ua * ub); return true;
        case IR_AND: *out = a & b; return true;
        case IR_OR:  *out = a | b; return true;
        case IR_XOR: *out = a ^ b; return true;
        case IR_SHL: *out = (int64_t)(ua << (b & 63)); return true;
        case IR_SHR: *out = (int64_t)(ua >> (b & 63)); return true;
        case IR_SAR: *out = a >> (b & 63); return true;
        case IR_ROR64: { int n = (int)(b & 63); *out = (int64_t)(n ? ua >> n | ua << (64 - n) : ua); return true; }
        case IR_ROR32: { uint32_t x = (uint32_t)ua; int n = (int)(b & 31); *out = (int64_t)(uint32_t)(n ? x >> n | x << (32 - n) : x); return true; }
        case IR_DIV: case IR_MOD:
            if (b == 0 || (a == INT64_MIN && b == -1)) return false;
            *out = op == IR_DIV ? a / b : a % b;
            return true;
        case IR_UDIV: case IR_UMOD:
            if (b == 0) return false;
            *out = (int64_t)(op == IR_UDIV ? ua / ub : ua % ub);
            return true;
        case IR_EQ:  *out = a == b; return true;
        case IR_NE:  *out = a != b; return true;
        case IR_LT:  *out = a < b;  return true;
        case IR_LE:  *out = a <= b; return true;
        case IR_GT:  *out = a > b;  return true;
        case IR_GE:  *out = a >= b; return true;
        case IR_ULT: *out = ua < ub;  return true;
        case IR_ULE: *out = ua <= ub; return true;
        case IR_UGT: *out = ua > ub;  return true;
        case IR_UGE: *out = ua >= ub; return true;
        case IR_FADD: case IR_FSUB: case IR_FMUL: case IR_FDIV:
        {
            double x = bits_f(a), y = bits_f(b);
            double r = op == IR_FADD ? x + y : op == IR_FSUB ? x - y : op == IR_FMUL ? x * y : x / y;
            if (r != r) return false;
            *out = f_bits(r);
            return true;
        }
        case IR_FEQ: case IR_FNE: case IR_FLT: case IR_FLE: case IR_FGT: case IR_FGE:
        {
            if (bits_is_nan(a) || bits_is_nan(b)) return false;
            double x = bits_f(a), y = bits_f(b);
            switch (op)
            {
                case IR_FEQ: *out = x == y; break;
                case IR_FNE: *out = x != y; break;
                case IR_FLT: *out = x < y;  break;
                case IR_FLE: *out = x <= y; break;
                case IR_FGT: *out = x > y;  break;
                default:     *out = x >= y; break;
            }
            return true;
        }
        default: return false;
    }
}

static bool eval_unary(ir_op_t op, int64_t a, int64_t * out, int64_t arg = 0) // arg: the op's ins.a
{
    switch (op)
    {
        case IR_NEG:  *out = (int64_t)(0 - (uint64_t)a); return true;
        case IR_BNOT: *out = ~a; return true;
        case IR_LNOT: *out = a == 0; return true;
        case IR_FNEG: *out = a ^ INT64_MIN; return true;
        case IR_I2F:  *out = f_bits((double)a); return true;
        case IR_U2F:  *out = f_bits((double)(uint64_t)a); return true;
        case IR_SEXT: *out = load_bits(a, (int)(arg / 8), LD_SIGNED); return true;
        case IR_F32:
        {
            double d = bits_f(a);
            if (d != d) return false;
            *out = f_bits((double)(float)d);
            return true;
        }
        case IR_F2I:
        {
            double d = bits_f(a);
            bool fits = d == d && d >= -9223372036854775808.0 && d < 9223372036854775808.0;
            *out = fits ? (int64_t)d : INT64_MIN;
            return true;
        }
        case IR_FSQRT:
        {
            double d = bits_f(a);
            if (arg == 1 && d <= 0.0) { *out = 0; return true; } // the clamped form: +0
            if (!(d >= 0.0)) return false; // NaN result
            *out = f_bits(sqrt(d));
            return true;
        }
        default: return false;
    }
}
