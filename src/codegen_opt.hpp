#pragma once

// ============================================================================
//  codegen_opt.hpp
//
//  The optimizing code generator (the default; -O0 selects the literal
//  stack machine translation in compile_linux.hpp).
//
//  It walks the same IR, but simulates the IR stack at compile time instead
//  of mirroring it on the machine stack. Each stack entry is a description:
//
//      V_IMM     a constant                     (folded, used as an immediate)
//      V_REG     base + index * scale + disp    (an x86 address expression:
//                                                lea'd only when needed)
//      V_SYM     an absolute address            (string / global / function)
//      V_XREG    a float in an xmm register
//      V_CMP     the result of a compare still in the flags
//      V_PLOCAL  the address of a local living in a register (consumed at once)
//      V_SRA     the address of a struct split into independent 8 byte fields
//                (scalar replacement: each field its own register or slot)
//      V_SPILL   a value pushed on the machine stack
//
//  so `local_addr x; load` is one mov (or nothing at all for a register
//  local), constants fold, compares fuse with the jump that follows, and
//  `a[i]` becomes a single [rbp + i*8 - 80] operand.
//
//  Registers in a V_REG are either owned or viewed:
//    - pool registers (rax rcx rdx rsi rdi r8) belong to exactly one
//      stack entry, which may overwrite them.
//    - rbp and the registers of promoted locals are only ever read through
//      a view. before a promoted local is written, views of it are copied
//      out (unshare).
//
//  Invariants:
//    - spilled entries are always a prefix of the stack, in machine stack
//      order, so the top spilled entry is at [rsp].
//    - at every label and jump the stack is canonical: all entries spilled
//      except the top one, which is in rax. (the frontend guarantees equal
//      depth on every path into a label - language_manual.md section 12.)
//    - calls spill everything: the arguments end up pushed in order, exactly
//      the internal calling convention, and no caller-saved register is live.
//    - r11 is never allocated: it is the scratch for spilling and copies.
//
//  Calls: a function of at most 6 argument words whose address is never
//  taken takes its arguments in rdi rsi rdx rcx r8 r9 (left to right, floats
//  as raw bits). everything else - and every -O0 build - keeps the pushed
//  convention, which is what _start, the trampolines and indirect calls use.
//
//  Frame: scalar 8-byte locals and parameters whose address never escapes
//  (only ever loaded / stored / zeroed directly) live in registers that every
//  function preserves: rbx, r12..r15 for integers and pointers, xmm8..xmm15
//  for floats. Remaining slots are re-laid out, unused ones dropped. Float
//  constants come from a pool in the data segment (rip relative).
// ============================================================================

// ============================================================================
// the simulated stack
// ============================================================================

enum vkind_t { V_IMM, V_REG, V_XREG, V_SYM, V_CMP, V_PLOCAL, V_SRA, V_SPILL };

struct vval_t
{
    vkind_t kind;
    int     base;   // V_REG: base register or NO_REG.  V_XREG: xmm number.
                    // V_PLOCAL: the local's register (16 + n for xmm n)
                    // V_SRA: slot index of a split struct (val: byte offset)
    int     idx;    // V_REG: index register or NO_REG
    int     scale;  // V_REG: 1 2 4 8
    int64_t val;    // V_IMM: the value.  V_REG / V_SYM: displacement
    int     sym;    // V_SYM: fixup kind
    int64_t target; // V_SYM: fixup target
    int     cc;     // V_CMP: condition under which the value is 1
};

static vval_t v_imm(int64_t v) { vval_t x = {}; x.kind = V_IMM; x.val = v; return x; }
static vval_t v_cmp(int cc)    { vval_t x = {}; x.kind = V_CMP; x.cc = cc; return x; }
static vval_t v_spill()        { vval_t x = {}; x.kind = V_SPILL; return x; }
static vval_t v_xreg(int x)    { vval_t v = {}; v.kind = V_XREG; v.base = x; return v; }
static vval_t v_of(vkind_t kind, int base, int64_t val = 0) { vval_t v = {}; v.kind = kind; v.base = base; v.val = val; return v; }

static vval_t v_reg(int r, int64_t disp = 0)
{
    vval_t x = {};
    x.kind = V_REG; x.base = r; x.idx = NO_REG; x.scale = 1; x.val = disp;
    return x;
}

// registers values may be allocated to (r11 is the spill scratch)
static const int g_pool[] = { RAX, RCX, RDX, RSI, RDI, R8 };
static const int g_pool_count = sizeof(g_pool) / sizeof(g_pool[0]);

// callee-saved registers locals are promoted into
static const int g_saved_pool[] = { RBX, R12, R13, R14, R15 };
static const int g_saved_pool_count = sizeof(g_saved_pool) / sizeof(g_saved_pool[0]);

// caller-saved registers for integer locals whose life contains no call
// (nothing to preserve, like xmm4..xmm7). r9 carries the 6th argument word,
// so it is only used in functions with fewer
static const int g_free_pool[] = { R10, R9 };
static const int g_free_pool_count = sizeof(g_free_pool) / sizeof(g_free_pool[0]);

// pool registers lent to locals in call-free stretches of the current
// function (rdi r8: never needed by a fixed-register sequence). rax rcx rdx
// rsi stay temporaries, enough for divmod / shifts
static const int g_lend_pool[] = { RDI, R8 };
static uint32_t g_lent = 0;

static bool is_pool(int r) { return r >= 0 && r != RBX && r != RSP && r != RBP && r < R9 && !(g_lent & (1u << r)); }

// xmm0..xmm3 hold temporaries; xmm4..xmm7 hold float locals whose life
// contains no call; xmm8..xmm15 hold float locals (preserved by every function)
#define XMM_TEMPS       4
#define XMM_FREE_FIRST  4
#define XMM_SAVED_FIRST 8
#define XREG(n) (16 + (n))  // how a promoted float local's register is recorded

static const int g_arg_regs[6] = { RDI, RSI, RDX, RCX, R8, R9 };

struct frame_plan_t
{
    int    nslots;
    int *  new_offset;  // per slot (memory slots)
    int *  preg;        // per 8 byte slot: promoted register (XREG(n) for xmm) or -1
    bool * sra;         // per slot: split into independent 8 byte fields
    int *  cell_base;   // per slot: its first entry in cell_reg
    int *  cell_reg;    // per field of a split slot: register or -1 (memory)
    int    nparams;
    int *  param_reg;   // per parameter word: promoted register or -1
    int *  param_home;  // register arguments not promoted: their frame slot (0: none)
};

struct opt_t
{
    codegen_t *     cg;
    ir_func_t *     fn;
    frame_plan_t *  plan;
    bool            regcall;     // this function takes its arguments in registers
    bool            tail_ok;     // no frame address escapes: `call f; ret` may become a jump
    int             at;          // index of the instruction being generated
    list_t<vval_t>  stack;
    bool            dead;        // after an unconditional jump / return
    bool            flags_live;  // emitting between a compare and its jump
    int *           label_depth; // stack depth at each label, -1 unknown
    int *           label_depth_pre; // the same, computed ahead of time (for labels after dead code)
    list_t<fixup_t> label_fixups;

    // frame
    int             nsaved;
    int             saved[5];
    int             nxsaved;     // preserved xmm registers used ...
    int             xsaved[8];
    int             xsave_off[8];// ... and where they are kept (rbp relative)
    int             abi_save_off;// 64 bytes for xmm8..15 around C calls (system v), 0 if none
    int             frame;       // bytes below the saved registers
    list_t<int>     inl_open;    // code offsets of inlined bodies not closed yet
    int             skip;        // instructions already done by a fused one
    bool *          loop_head;   // per label: a backward jump's target
};

static vval_t & top(opt_t & o) { return o.stack[o.stack.count - 1]; }

// pool registers an entry owns
static uint32_t owned(vval_t & v)
{
    if (v.kind != V_REG) return 0;
    return (is_pool(v.base) ? reg_bit(v.base) : 0) | (is_pool(v.idx) ? reg_bit(v.idx) : 0);
}

static bool refers_to(vval_t & v, int r) { return v.kind == V_REG && (v.base == r || v.idx == r); }

static bool is_plain(vval_t & v) { return v.kind == V_REG && v.idx == NO_REG && v.val == 0 && v.base != NO_REG; }

static mem_t mem_of_reg(vval_t & v) { mem_t m = { v.base, v.idx, v.scale, (int32_t)v.val }; return m; }

static bool reg_in_use(opt_t & o, int r)
{
    for (int i = 0; i < o.stack.count; i++)
        if (refers_to(o.stack[i], r)) return true;
    return false;
}

static uint32_t xowned(vval_t & v) { return v.kind == V_XREG && v.base < XMM_TEMPS ? reg_bit(v.base) : 0; }

static bool xreg_in_use(opt_t & o, int x)
{
    for (int i = 0; i < o.stack.count; i++)
        if (o.stack[i].kind == V_XREG && o.stack[i].base == x) return true;
    return false;
}

// emit the absolute address of a symbol into r
static void o_mov_sym(opt_t & o, int r, vval_t & v)
{
    codegen_t & cg = *o.cg;
    int64_t target = v.target;
    int64_t extra  = 0;
    if (v.sym == fixup_t::FUNC_ABS64) extra = v.val; // function fixups take no addend
    else target += v.val;
    b1(cg, (uint8_t)(REX_W | (r >= R8 ? 1 : 0)));
    b1(cg, (uint8_t)(OP_MOV_IMM + LO3(r)));
    add_fixup(cg, (fixup_t::kind_t)v.sym, target);
    b8(cg, 0);
    if (extra) o_alu_ri(cg, EXT_ADD, r, (int32_t)extra);
}

// push stack entry i onto the machine stack (only mov / lea / push: flag safe)
static void spill_entry(opt_t & o, int i)
{
    codegen_t & cg = *o.cg;
    vval_t & v = o.stack[i];
    switch (v.kind)
    {
        case V_SPILL: return;
        case V_PLOCAL: return; // a vector local's address: nothing to save (scalar ones never wait here)
        case V_IMM:
            if (fits_i32(v.val)) o_push_imm(cg, (int32_t)v.val);
            else { o_mov_ri(cg, R11, v.val, false); x_push(cg, R11); }
            break;
        case V_REG:
            if (is_plain(v)) x_push(cg, v.base);
            else { o_lea(cg, R11, mem_of_reg(v)); x_push(cg, R11); }
            break;
        case V_SYM:
            o_mov_sym(o, R11, v);
            x_push(cg, R11);
            break;
        case V_XREG:
            o_movq_rx(cg, R11, v.base);
            x_push(cg, R11);
            break;
        default:
            fatal("internal: cannot spill a %s value in %s",
                  v.kind == V_CMP ? "compare" : "register-local / split struct address", o.fn->name);
    }
    v = v_spill();
}

static void spill_all(opt_t & o)
{
    for (int i = 0; i < o.stack.count; i++) spill_entry(o, i);
}

// out of registers: spill the bottom entry that is not spilled yet
static void spill_lowest(opt_t & o, const char * what)
{
    int i = 0;
    while (i < o.stack.count && (o.stack[i].kind == V_SPILL || o.stack[i].kind == V_PLOCAL)) i++;
    if (i == o.stack.count) fatal("internal: out of %s registers in %s", what, o.fn->name);
    spill_entry(o, i);
}

// a free pool register outside `avoid`, spilling from the bottom if needed
static int alloc_reg(opt_t & o, uint32_t avoid)
{
    for (;; spill_lowest(o, "general"))
        for (int k = 0; k < g_pool_count; k++)
            if (!(avoid & reg_bit(g_pool[k])) && is_pool(g_pool[k]) && !reg_in_use(o, g_pool[k])) return g_pool[k];
}

// a free temporary xmm register outside `avoid`, spilling if needed
static int alloc_xreg(opt_t & o, uint32_t avoid)
{
    for (;; spill_lowest(o, "xmm"))
        for (int x = 0; x < XMM_TEMPS; x++)
            if (!(avoid & reg_bit(x)) && !xreg_in_use(o, x)) return x;
}

static void move_to(opt_t & o, vval_t & v, int r);

// materialize v as a plain value in a pool register it owns
static int to_reg(opt_t & o, vval_t & v, uint32_t avoid)
{
    int r;
    if (v.kind == V_REG && is_pool(v.base)) { if (is_plain(v)) return v.base; r = v.base; }
    else if (v.kind == V_REG && is_pool(v.idx)) r = v.idx;
    else
    {
        bool copyable = v.kind == V_REG || v.kind == V_XREG;
        r = alloc_reg(o, avoid | owned(v));
        if (copyable && v.kind == V_SPILL) return r; // a stack entry that got spilled: already a copy
    }
    move_to(o, v, r);
    return r;
}

// a register holding v's value, for reading only (may be a view)
static int reg_of(opt_t & o, vval_t & v, uint32_t avoid)
{
    if (is_plain(v)) return v.base;
    return to_reg(o, v, avoid);
}

// move v into exactly register r (r must hold no other live value)
static void move_to(opt_t & o, vval_t & v, int r)
{
    codegen_t & cg = *o.cg;
    switch (v.kind)
    {
        case V_REG:
            if (is_plain(v)) o_mov_rr(cg, r, v.base);
            else o_lea(cg, r, mem_of_reg(v));
            break;
        case V_IMM: o_mov_ri(cg, r, v.val, !o.flags_live); break;
        case V_SYM: o_mov_sym(o, r, v); break;
        case V_XREG: o_movq_rx(cg, r, v.base); break;
        case V_CMP: o_setcc(cg, v.cc, r); o_movzx8_rr(cg, r, r); break;
        default: fatal("internal: cannot move value (kind %d base %d) in %s", v.kind, v.base, o.fn->name);
    }
    v = v_reg(r);
}

// the memory operand addressed by the value v
static mem_t mem_of(opt_t & o, vval_t & v, uint32_t avoid)
{
    if (v.kind == V_REG) return mem_of_reg(v);
    return M(to_reg(o, v, avoid), 0);
}

// a 16 byte vector operand: memory, or (scale 0) the xmm register of a vector local
static mem_t vec_mem(opt_t & o, vval_t & v, uint32_t avoid)
{
    if (v.kind == V_PLOCAL && v.base >= 16) { mem_t m = { v.base - 16, NO_REG, 0, 0 }; return m; }
    return mem_of(o, v, avoid);
}

// materialize v as a float in a temporary xmm register it owns
static int to_xreg(opt_t & o, vval_t & v, uint32_t xavoid)
{
    codegen_t & cg = *o.cg;
    int x;
    if (v.kind == V_XREG)
    {
        if (v.base < XMM_TEMPS) return v.base;
        int src = v.base;
        x = alloc_xreg(o, xavoid);
        if (v.kind == V_SPILL) return x; // a stack entry that got spilled: already a copy
        o_movaps(cg, x, src);
    }
    else if (v.kind == V_IMM)
    {
        x = alloc_xreg(o, xavoid);
        if (v.val == 0) o_xzero(cg, x);
        else o_sse_rip(cg, PFX_F2, OP2_MOVSD_LOAD, x, const_pool(cg, v.val));
    }
    else
    {
        int r = reg_of(o, v, 0);
        x = alloc_xreg(o, xavoid);
        if (v.kind == V_SPILL) return x;
        o_movq_xr(cg, x, r);
    }
    v = v_xreg(x);
    return x;
}

// an xmm register holding v, for reading only (may be a float local's)
static int xreg_of(opt_t & o, vval_t & v, uint32_t xavoid)
{
    if (v.kind == V_XREG) return v.base;
    return to_xreg(o, v, xavoid);
}

// put v's value (an xmm, a constant, or integer bits) into xmm x
static void o_xset(opt_t & o, int x, vval_t & v)
{
    if (v.kind == V_XREG) o_movaps(*o.cg, x, v.base);
    else if (v.kind == V_IMM && v.val == 0) o_xzero(*o.cg, x);
    else if (v.kind == V_IMM) o_sse_rip(*o.cg, PFX_F2, OP2_MOVSD_LOAD, x, const_pool(*o.cg, v.val));
    else o_movq_xr(*o.cg, x, reg_of(o, v, 0));
}

// sse op x, v  with v from a register, or straight from the constant pool
static void o_sse_op(opt_t & o, int prefix, int op2, int x, vval_t & v)
{
    if (v.kind == V_IMM) o_sse_rip(*o.cg, prefix, op2, x, const_pool(*o.cg, v.val));
    else o_sse_rr(*o.cg, prefix, op2, x, xreg_of(o, v, reg_bit(x)));
}

// a float local's xmm register is about to change: copy out every view of it
static void unshare_x(opt_t & o, int x, uint32_t xavoid = 0)
{
    for (int i = 0; i < o.stack.count; i++)
        if (o.stack[i].kind == V_XREG && o.stack[i].base == x) to_xreg(o, o.stack[i], xavoid);
}

// make sure no stack entry occupies pool register r (moving it elsewhere)
static void evict(opt_t & o, int r, uint32_t avoid)
{
    for (int i = 0; i < o.stack.count; i++)
    {
        if (!refers_to(o.stack[i], r)) continue;
        int nr = alloc_reg(o, avoid | reg_bit(r) | owned(o.stack[i]));
        vval_t & v = o.stack[i];
        if (!refers_to(v, r)) return; // alloc spilled it
        if (v.base == r) { o_mov_rr(*o.cg, nr, r); v.base = nr; }
        else             { o_mov_rr(*o.cg, nr, r); v.idx = nr; }
        return;
    }
}

// a promoted local's register is about to change: copy out every view of it
static void unshare(opt_t & o, int r, uint32_t avoid = 0)
{
    for (int i = 0; i < o.stack.count; i++)
        if (refers_to(o.stack[i], r)) to_reg(o, o.stack[i], avoid);
}

// pop the top entry; spilled values come back into a register
static vval_t vpop(opt_t & o, uint32_t avoid = 0)
{
    vval_t v = pop(o.stack);
    if (v.kind == V_SPILL)
    {
        int r = alloc_reg(o, avoid);
        x_pop(*o.cg, r);
        v = v_reg(r);
    }
    return v;
}

static void vpush(opt_t & o, vval_t v) { push(o.stack, v); }

// ============================================================================
// control flow
// ============================================================================

// bring the stack to the canonical shape shared by every label / jump:
// all entries spilled except the top, which goes to rax. flag safe.
static void canonicalize(opt_t & o)
{
    int n = o.stack.count;
    if (!n) return;
    for (int i = 0; i < n - 1; i++) spill_entry(o, i);
    vval_t & t = o.stack[n - 1];
    if (t.kind == V_SPILL) { x_pop(*o.cg, RAX); t = v_reg(RAX); return; }
    move_to(o, t, RAX);
}

static void set_canonical(opt_t & o, int depth)
{
    o.stack.count = 0;
    for (int i = 0; i < depth; i++) vpush(o, i == depth - 1 ? v_reg(RAX) : v_spill());
}

static void note_label_depth(opt_t & o, int label)
{
    int d = o.stack.count;
    if (o.label_depth[label] < 0) o.label_depth[label] = d;
    else if (o.label_depth[label] != d)
        fatal("internal: stack depth %d vs %d at label L%d in %s",
              d, o.label_depth[label], label, o.fn->name);
}

// jump (cc < 0: always) to label; the stack must already be canonical
static void emit_jump(opt_t & o, int cc, int label)
{
    codegen_t & cg = *o.cg;
    note_label_depth(o, label);
    if (cc < 0) b1(cg, OP_JMP_REL32);
    else        B(OP_ESC, (uint8_t)(OP2_JCC32 + cc));
    fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, label };
    push(o.label_fixups, f);
    b4(cg, 0);
}

// restore and return - or, for a tail call, jump to function `tail_to`
static void emit_epilogue(opt_t & o, int64_t tail_to = -1)
{
    codegen_t & cg = *o.cg;
    for (int i = 0; i < o.nxsaved; i++)
        o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, o.xsaved[i], M(RBP, o.xsave_off[i]));
    if (o.nsaved)
    {
        o_lea(cg, RSP, M(RBP, -8 * o.nsaved));
        for (int i = o.nsaved - 1; i >= 0; i--) x_pop(cg, o.saved[i]);
        x_pop(cg, RBP);
    }
    else b1(cg, OP_LEAVE);
    if (tail_to < 0) { b1(cg, OP_RET); return; }
    b1(cg, OP_JMP_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, tail_to);
    b4(cg, 0);
}

// ============================================================================
// frame analysis: which slots live in registers, where the rest go
// ============================================================================

static frame_plan_t plan_frame(opt_t & o)
{
    ir_func_t * fn = o.fn;
    int n = fn->code.count;
    frame_plan_t p = {};
    p.nslots     = fn->slots.count;
    p.new_offset = allocate<int>(g_arena, p.nslots + 1);
    p.preg       = allocate<int>(g_arena, p.nslots + 1);
    p.sra        = allocate<bool>(g_arena, p.nslots + 1);
    p.cell_base  = allocate<int>(g_arena, p.nslots + 1);
    p.nparams    = fn->arg_words;
    p.param_reg  = allocate<int>(g_arena, p.nparams + 1);

    ir_splittable(o.fn, o.label_depth_pre, p.sra, 16, 64);
    // vector locals (f32x4 ...) used only whole: one xmm register each
    bool * vec = (bool *)calloc((size_t)p.nslots + 1, sizeof(bool));
    int * vec_until = (int *)calloc((size_t)p.nslots + 1, sizeof(int));
    ir_vector_slots(o.fn, o.label_depth_pre, p.sra, vec, vec_until);

    // candidates ("cells"): one per 8 byte slot, one per field of a split
    // slot, then one per parameter word
    int ncells = 0;
    for (int sl = 0; sl < p.nslots; sl++)
    {
        p.cell_base[sl] = ncells;
        ncells += p.sra[sl] ? fn->slots[sl].size / 8 : 1;
    }
    p.cell_reg = allocate<int>(g_arena, ncells + 1);
    int ncand = ncells + p.nparams;

    // loops: every backward jump closes one, [label position, jump]
    int * label_pos = (int *)calloc((size_t)fn->label_count + 1, sizeof(int));
    int * nest      = (int *)calloc((size_t)n + 1, sizeof(int));
    list_t<int> loop_lo = {}, loop_hi = {};
    for (int i = 0; i < n; i++)
        if (fn->code[i].op == IR_LABEL) label_pos[fn->code[i].a] = i + 1; // +1: 0 = unseen
    for (int i = 0; i < n; i++)
    {
        ir_op_t op = fn->code[i].op;
        if (op != IR_JMP && op != IR_JZ && op != IR_JNZ) continue;
        int at = label_pos[fn->code[i].a] - 1;
        if (at >= 0 && at < i)
        {
            nest[at]++; nest[i + 1]--;
            push(loop_lo, at); push(loop_hi, i);
        }
    }

    // per candidate: escapes? how hot? where live? float?
    bool *    escapes = (bool *)calloc((size_t)ncand + 1, sizeof(bool));
    int64_t * weight  = (int64_t *)calloc((size_t)ncand + 1, sizeof(int64_t));
    bool *    used    = (bool *)calloc((size_t)ncand + 1, sizeof(bool));
    bool *    isf     = (bool *)calloc((size_t)ncand + 1, sizeof(bool));
    bool *    isv     = (bool *)calloc((size_t)ncand + 1, sizeof(bool));
    int *     first   = (int *)calloc((size_t)ncand + 1, sizeof(int));
    int *     last    = (int *)calloc((size_t)ncand + 1, sizeof(int));
    for (int sl = 0; sl < p.nslots; sl++)
    {
        int cells = p.sra[sl] ? fn->slots[sl].size / 8 : 1;
        for (int k = 0; k < cells; k++) isf[p.cell_base[sl] + k] = (fn->slots[sl].float_mask >> k) & 1;
        if (!p.sra[sl] && fn->slots[sl].size != 8) escapes[p.cell_base[sl]] = true;
        if (vec[sl]) { int c = p.cell_base[sl]; escapes[c] = false; isf[c] = isv[c] = true; }
    }
    for (int w = 0; w < p.nparams; w++)
        isf[ncells + w] = w < fn->param_float.count && fn->param_float[w];

    // calls_upto[i]: calls among the first i instructions (anything that may
    // clobber xmm4..xmm7: calls, syscalls (the windows shim calls kernel32))
    int * calls_upto = (int *)calloc((size_t)n + 2, sizeof(int));
    int * clob_upto  = (int *)calloc((size_t)n + 2, sizeof(int));
    bool lend = true;
    g_lent = 0;
    for (int i = 0; i < n; i++)
    {
        ir_op_t op = fn->code[i].op;
        bool call = op == IR_CALL || op == IR_CALL_PTR || op == IR_SYSCALL || op == IR_CALL_C
                 || op == IR_CLONE || op == IR_U2F;
        calls_upto[i + 1] = calls_upto[i] + (call ? 1 : 0);
        // ... and what the -O0 fallback runs with rdi / rsi / rcx (rep movsb / stosb)
        bool rep = op == IR_MEMCOPY || op == IR_MEMFILL || ((op == IR_COPY || op == IR_ZERO) && fn->code[i].a > 64);
        if (op == IR_SIMD) lend = false; // up to three addresses at once: keep the whole pool
        clob_upto[i + 1] = clob_upto[i] + (call || rep ? 1 : 0);
    }

    int depth = 0;
    for (int i = 0; i < n; i++)
    {
        depth += nest[i];
        ir_ins_t & ins = fn->code[i];
        if (ins.op != IR_LOCAL_ADDR) continue;
        ir_op_t next = i + 1 < n ? fn->code[i + 1].op : IR_NOP;
        int64_t next_a = i + 1 < n ? fn->code[i + 1].a : 0;
        int c0, c1; // touched cells [c0, c1)
        bool direct = false;
        if (ins.a < 0)
        {
            int sl = slot_index(fn, ins.a);
            if (sl < 0) fatal("internal: local offset %lld outside every slot in %s", (long long)ins.a, fn->name);
            int off = (int)(ins.a - fn->slots[sl].offset);
            if (p.sra[sl])
            {
                c0 = p.cell_base[sl];
                c1 = c0 + fn->slots[sl].size / 8;
                if ((next == IR_LOAD || next == IR_STORE) && off % 8 == 0) { c0 += off / 8; c1 = c0 + 1; }
                direct = true; // split fields never escape (ir_splittable)
            }
            else
            {
                c0 = p.cell_base[sl]; c1 = c0 + 1;
                direct = vec[sl] || (off == 0 && (((next == IR_LOAD || next == IR_STORE) && next_a == 8)
                         || (next == IR_ZERO && next_a == 8 && i + 2 < n && fn->code[i + 2].op == IR_POP)));
            }
        }
        else
        {
            int word = (int)(ins.a - 16) / 8;      // [rbp+16] is the last word
            if (ins.a < 16 || word >= p.nparams) fatal("internal: bad parameter offset in %s", fn->name);
            c0 = ncells + word; c1 = c0 + 1;
            direct = ins.a == 16 + 8 * word && (next == IR_LOAD || next == IR_STORE) && next_a == 8;
        }
        for (int c = c0; c < c1; c++)
        {
            if (!used[c]) first[c] = c < ncells ? i : 0; // parameters are live from entry
            used[c] = true;
            last[c] = i + 1; // through the next push: a copy's source and target are live together
            weight[c] += (int64_t)1 << (depth > 6 ? 18 : depth * 3);
            if (!direct) escapes[c] = true;
        }
    }

    // a vector local's address may wait on the stack: live until its last consumer
    for (int sl = 0; sl < p.nslots; sl++)
    {
        int c = p.cell_base[sl];
        if (vec[sl] && used[c] && last[c] < vec_until[sl] + 1) last[c] = vec_until[sl] + 1;
    }

    // a value can travel around a loop's back edge: an interval that touches a
    // loop without being inside it is live across the whole loop
    for (bool changed = true; changed; )
    {
        changed = false;
        for (int c = 0; c < ncand; c++)
        {
            if (!used[c]) continue;
            for (int k = 0; k < loop_lo.count; k++)
            {
                int lo = loop_lo[k], hi = loop_hi[k];
                bool touches = first[c] <= hi && last[c] >= lo;
                bool inside  = first[c] >= lo && last[c] <= hi;
                if (!touches || inside) continue;
                if (lo < first[c]) { first[c] = lo; changed = true; }
                if (hi > last[c])  { last[c] = hi;  changed = true; }
            }
        }
    }

    // hottest first, each into the first preserved register whose other
    // occupants are never live at the same time
    int * assigned = (int *)malloc(((size_t)ncand + 1) * sizeof(int));
    for (int c = 0; c < ncand; c++) assigned[c] = -1;
    bool reg_used[32] = {};
    for (;;)
    {
        int best = -1;
        for (int c = 0; c < ncand; c++)
        {
            if (!used[c] || escapes[c] || weight[c] < 4 || assigned[c] != -1) continue;
            if (best < 0 || weight[c] > weight[best]) best = c;
        }
        if (best < 0) break;
        assigned[best] = -2; // considered
        // floats: xmm4..7 (nothing to preserve) when no call happens while
        // the value lives, then the preserved xmm8..15
        bool call_free = calls_upto[last[best] + 1] == calls_upto[first[best]];
        if (isv[best] && !call_free) continue; // a call keeps only the low 8 bytes of xmm8..15
        int xfirst = call_free ? XMM_FREE_FIRST : XMM_SAVED_FIRST;
        int nfree = isf[best] || !call_free ? 0 : p.nparams < 6 ? 2 : 1;
        int nlend = !isf[best] && lend && clob_upto[last[best] + 1] == clob_upto[first[best]] ? 2 : 0;
        int npool = isf[best] ? 16 - xfirst : nfree + nlend + g_saved_pool_count;
        for (int k = 0; k < npool; k++)
        {
            int r = isf[best] ? XREG(xfirst + k) : k < nfree ? g_free_pool[k]
                  : k < nfree + nlend ? g_lend_pool[k - nfree] : g_saved_pool[k - nfree - nlend];
            bool clash = false;
            for (int c = 0; c < ncand && !clash; c++)
                if (assigned[c] == r && first[c] <= last[best] && first[best] <= last[c]) clash = true;
            if (clash) continue;
            assigned[best] = r;
            reg_used[r] = true;
            if (r == RDI || r == R8) g_lent |= reg_bit(r);
            break;
        }
    }
    for (int c = 0; c < ncells; c++) p.cell_reg[c] = assigned[c] >= 0 ? assigned[c] : -1;
    for (int sl = 0; sl < p.nslots; sl++) p.preg[sl] = p.sra[sl] ? -1 : p.cell_reg[p.cell_base[sl]];
    for (int w = 0; w < p.nparams; w++) p.param_reg[w] = assigned[ncells + w] >= 0 ? assigned[ncells + w] : -1;

    o.nsaved = 0;
    for (int k = 0; k < g_saved_pool_count; k++)
        if (reg_used[g_saved_pool[k]]) o.saved[o.nsaved++] = g_saved_pool[k];
    o.nxsaved = 0;
    for (int x = XMM_SAVED_FIRST; x < 16; x++)
        if (reg_used[XREG(x)]) o.xsaved[o.nxsaved++] = x;

    // system v C code may clobber every xmm register; the microsoft abi
    // preserves xmm6..15, which covers the xmm8..15 our float locals live in
    bool calls_c = false;
    for (int i = 0; i < n; i++) if (fn->code[i].op == IR_CALL_C && !o.cg->windows) calls_c = true;

    // below the pushed registers: preserved xmm registers, the C call save
    // area, then every slot that still needs memory
    int at = 8 * o.nsaved;
    for (int i = 0; i < o.nxsaved; i++) { at += 8; o.xsave_off[i] = -at; }
    o.abi_save_off = 0;
    if (calls_c) { at += 64; o.abi_save_off = -at; }
    p.param_home = allocate<int>(g_arena, p.nparams + 1);
    for (int w = 0; w < p.nparams && o.regcall; w++)  // arguments that arrive in
        if (used[ncells + w] && p.param_reg[w] < 0)   // registers but stay in memory
        {
            at += 8;
            p.param_home[w] = -at;
        }
    for (int sl = 0; sl < p.nslots; sl++)
    {
        int cells = p.sra[sl] ? fn->slots[sl].size / 8 : 1;
        bool need = false;
        for (int k = 0; k < cells; k++)
        {
            int c = p.cell_base[sl] + k;
            if (used[c] && p.cell_reg[c] < 0) need = true;
        }
        if (!need) continue;
        at += fn->slots[sl].size;
        p.new_offset[sl] = -at;
    }
    o.frame = at - 8 * o.nsaved;

    free(assigned); free(first); free(last); free(isf); free(isv); free(vec); free(vec_until); free(calls_upto); free(clob_upto);
    free(loop_lo.items); free(loop_hi.items);
    free(label_pos); free(nest); free(escapes); free(weight); free(used);
    return p;
}

// the register a local_addr instruction's local lives in, or -1
static int promoted_reg(opt_t & o, ir_ins_t & ins)
{
    if (ins.op != IR_LOCAL_ADDR) return -1;
    if (ins.a < 0)
    {
        int sl = slot_index(o.fn, ins.a);
        ir_slot_t & slot = o.fn->slots[sl];
        if (o.plan->sra[sl]) // a field of a split struct
        {
            int off = (int)(ins.a - slot.offset);
            return off % 8 ? -1 : o.plan->cell_reg[o.plan->cell_base[sl] + off / 8];
        }
        return slot.offset == ins.a ? o.plan->preg[sl] : -1;
    }
    return o.plan->param_reg[(ins.a - 16) / 8];
}

// ============================================================================
// per instruction
// ============================================================================

static int invert_cc(int cc) { return cc ^ 1; }

static int swap_cc(int cc) // condition for (b op a) given (a op b)
{
    switch (cc)
    {
        case CC_L: return CC_G;  case CC_G: return CC_L;
        case CC_LE: return CC_GE; case CC_GE: return CC_LE;
        case CC_B: return CC_A;  case CC_A: return CC_B;
        case CC_BE: return CC_AE; case CC_AE: return CC_BE;
        default: return cc;      // E, NE
    }
}

static int cmp_cc(ir_op_t op)
{
    switch (op)
    {
        case IR_EQ: return CC_E;   case IR_NE: return CC_NE;
        case IR_LT: return CC_L;   case IR_LE: return CC_LE;
        case IR_GT: return CC_G;   case IR_GE: return CC_GE;
        case IR_ULT: return CC_B;  case IR_ULE: return CC_BE;
        case IR_UGT: return CC_A;  default:     return CC_AE; // IR_UGE
    }
}

static int log2_exact(int64_t v) // k if v == 2^k (k >= 1), else -1
{
    if (v < 2 || (v & (v - 1))) return -1;
    int k = 0;
    while (((int64_t)1 << k) != v) k++;
    return k;
}

// d / n as a multiply by a fixed point reciprocal (Hacker's Delight 10-1, 10-9)
// signed, 2 <= ad < 2^63: q = (mulhs(M, n) [+ n when M < 0]) >> s, plus 1 when negative
static void magic_signed(uint64_t ad, uint64_t * M, int * s)
{
    const uint64_t two63 = 1ull << 63;
    uint64_t anc = two63 - 1 - two63 % ad;
    uint64_t q1 = two63 / anc, r1 = two63 - q1 * anc;
    uint64_t q2 = two63 / ad,  r2 = two63 - q2 * ad;
    uint64_t delta;
    int p = 63;
    do
    {
        p++;
        q1 *= 2; r1 *= 2;
        if (r1 >= anc) { q1++; r1 -= anc; }
        q2 *= 2; r2 *= 2;
        if (r2 >= ad) { q2++; r2 -= ad; }
        delta = ad - r2;
    } while (q1 < delta || (q1 == delta && r1 == 0));
    *M = q2 + 1;
    *s = p - 64;
}

// unsigned, d >= 2: q = mulhu(M, n) >> s, or with *add: (((n - t) >> 1) + t) >> (s - 1)
static void magic_unsigned(uint64_t d, uint64_t * M, int * s, bool * add)
{
    const uint64_t two63 = 1ull << 63;
    uint64_t nc = ~0ull - (0 - d) % d;
    uint64_t q1 = two63 / nc, r1 = two63 - q1 * nc;
    uint64_t q2 = (two63 - 1) / d, r2 = (two63 - 1) - q2 * d;
    uint64_t delta;
    int p = 63;
    *add = false;
    do
    {
        p++;
        if (r1 >= nc - r1) { q1 = 2 * q1 + 1; r1 = 2 * r1 - nc; }
        else               { q1 = 2 * q1;     r1 = 2 * r1; }
        if (r2 + 1 >= d - r2) { if (q2 >= two63 - 1) *add = true; q2 = 2 * q2 + 1; r2 = 2 * r2 + 1 - d; }
        else                  { if (q2 >= two63) *add = true;     q2 = 2 * q2;     r2 = 2 * r2 + 1; }
        delta = d - 1 - r2;
    } while (p < 128 && (q1 < delta || (q1 == delta && r1 == 0)));
    *M = q2 + 1;
    *s = p - 64;
}

static int alu_op(ir_op_t op) // register form opcode
{
    switch (op)
    {
        case IR_ADD: return OP_ADD; case IR_SUB: return OP_SUB;
        case IR_AND: return OP_AND; case IR_OR:  return OP_OR;
        default:     return OP_XOR;
    }
}

static int alu_ext(ir_op_t op) // immediate form /ext
{
    switch (op)
    {
        case IR_ADD: return EXT_ADD; case IR_SUB: return EXT_SUB;
        case IR_AND: return EXT_AND; case IR_OR:  return EXT_OR;
        default:     return EXT_XOR;
    }
}

static int shift_ext(ir_op_t op) { return op == IR_SHL ? EXT_SHL : op == IR_SHR ? EXT_SHR : EXT_SAR; }

// `x = x op y` on a register local: the op can write the local's register
// directly when the next two instructions store the result straight back.
static int inplace_target(opt_t & o, vval_t & a)
{
    if (!is_plain(a) || is_pool(a.base) || a.base == RBP) return -1;
    ir_func_t * fn = o.fn;
    if (o.at + 2 >= fn->code.count) return -1;
    ir_ins_t & st = fn->code[o.at + 2];
    if (st.op != IR_STORE || st.a != 8) return -1;
    return promoted_reg(o, fn->code[o.at + 1]) == a.base ? a.base : -1;
}

// the result goes straight into a register local (the next two instructions
// store it there) that the right operand does not read: compute it there
static int store_target(opt_t & o, vval_t & b)
{
    ir_func_t * fn = o.fn;
    if (o.at + 2 >= fn->code.count) return -1;
    ir_ins_t & st = fn->code[o.at + 2];
    if (st.op != IR_STORE || st.a != 8) return -1;
    int r = promoted_reg(o, fn->code[o.at + 1]);
    if (r < 0 || r >= 16 || refers_to(b, r)) return -1;
    return r;
}

// a register for the left operand that the op may overwrite
static int own_left(opt_t & o, vval_t & a, int inplace, uint32_t avoid, vval_t * b = 0)
{
    if (inplace >= 0) { unshare(o, inplace); return inplace; }
    int t = b ? store_target(o, *b) : -1;
    if (t >= 0)
    {
        unshare(o, t, avoid);
        move_to(o, a, t);
        return t;
    }
    return to_reg(o, a, avoid);
}

// a / d, a % d by a constant d (not 0, +-1, INT64_MIN): the high half of a
// multiply by a magic reciprocal, then shifts. ~4 cycles instead of ~30.
static void gen_magic_divmod(opt_t & o, ir_op_t op, vval_t a, int64_t d)
{
    codegen_t & cg = *o.cg;
    bool is_signed = op == IR_DIV || op == IR_MOD;
    int rn; // the dividend, readable throughout (mul takes rax and rdx)
    if (is_plain(a) && a.base != RAX && a.base != RDX) rn = a.base;
    else { rn = alloc_reg(o, reg_bit(RAX) | reg_bit(RDX) | owned(a)); move_to(o, a, rn); }
    evict(o, RAX, reg_bit(rn));
    evict(o, RDX, reg_bit(rn) | reg_bit(RAX));

    uint64_t M; int s; bool add = false;
    if (is_signed) magic_signed(d < 0 ? 0 - (uint64_t)d : (uint64_t)d, &M, &s);
    else magic_unsigned((uint64_t)d, &M, &s, &add);
    o_mov_ri(cg, RAX, (int64_t)M, true);
    e_rr(cg, OP_GRP3, true, is_signed ? EXT_IMUL1 : EXT_MUL, rn); // rdx = high half of M * n
    int q = RDX;
    if (is_signed)
    {
        if ((int64_t)M < 0) e_rr(cg, OP_ADD, true, rn, RDX);
        if (s) o_shift_ri(cg, EXT_SAR, RDX, s);
        o_mov_rr(cg, RAX, RDX);                    // + 1 when negative: rounds toward zero
        o_shift_ri(cg, EXT_SHR, RAX, 63);
        e_rr(cg, OP_ADD, true, RAX, RDX);
        if (d < 0) e_rr(cg, OP_GRP3, true, EXT_NEG, RDX);
    }
    else if (!add) { if (s) o_shift_ri(cg, EXT_SHR, RDX, s); }
    else // the reciprocal needs 65 bits: q = (((n - t) >> 1) + t) >> (s - 1)
    {
        o_mov_rr(cg, RAX, rn);
        e_rr(cg, OP_SUB, true, RDX, RAX);
        o_shift_ri(cg, EXT_SHR, RAX, 1);
        e_rr(cg, OP_ADD, true, RDX, RAX);
        if (s > 1) o_shift_ri(cg, EXT_SHR, RAX, s - 1);
        q = RAX;
    }
    if (op == IR_MOD || op == IR_UMOD) // n - q * d
    {
        if (fits_i8(d))       { e_rr(cg, OP_IMUL_IMM8, true, q, q); b1(cg, (uint8_t)d); }
        else if (fits_i32(d)) { e_rr(cg, OP_IMUL_IMM32, true, q, q); b4(cg, (uint32_t)d); }
        else { o_mov_ri(cg, R11, d, true); e_rr(cg, TWO(OP2_IMUL), true, q, R11); }
        o_mov_rr(cg, R11, rn);
        e_rr(cg, OP_SUB, true, q, R11);
        o_mov_rr(cg, q, R11);
    }
    vpush(o, v_reg(q));
}

static void gen_divmod(opt_t & o, ir_op_t op, vval_t a, vval_t b)
{
    codegen_t & cg = *o.cg;
    bool is_signed = op == IR_DIV || op == IR_MOD;
    bool want_rem  = op == IR_MOD || op == IR_UMOD;
    uint32_t fixed = reg_bit(RAX) | reg_bit(RDX);

    // power of two divisors: shifts and masks (signed ones round toward zero)
    int k = b.kind == V_IMM ? log2_exact(b.val) : -1;
    if (k > 0 && (!is_signed || k <= 31))
    {
        int r = to_reg(o, a, 0);
        if (!is_signed)
        {
            if (!want_rem) o_shift_ri(cg, EXT_SHR, r, k);
            else if (k <= 31) o_alu_ri(cg, EXT_AND, r, (int32_t)((1ll << k) - 1));
            else { o_mov_ri(cg, R11, (1ll << k) - 1, true); e_rr(cg, OP_AND, true, R11, r); }
            vpush(o, v_reg(r));
            return;
        }
        // bias = (a < 0) ? 2^k - 1 : 0
        int t = alloc_reg(o, reg_bit(r));
        o_mov_rr(cg, t, r);
        if (k > 1) o_shift_ri(cg, EXT_SAR, t, 63);
        o_shift_ri(cg, EXT_SHR, t, 64 - k);
        if (!want_rem)
        {
            e_rr(cg, OP_ADD, true, t, r);                    // r += bias
            o_shift_ri(cg, EXT_SAR, r, k);
        }
        else
        {
            e_rr(cg, OP_ADD, true, r, t);                    // t = r + bias
            o_alu_ri(cg, EXT_AND, t, (int32_t)-(1ll << k));  // t &= -2^k
            e_rr(cg, OP_SUB, true, t, r);                    // r -= t
        }
        vpush(o, v_reg(r));
        return;
    }

    if (b.kind == V_IMM && (is_signed ? b.val != INT64_MIN && (b.val < -1 || b.val > 1) : (uint64_t)b.val > 1))
    {
        gen_magic_divmod(o, op, a, b.val);
        return;
    }

    // general: dividend in rax, rdx clobbered, divisor elsewhere
    int rb;
    if (is_plain(b) && b.base != RAX && b.base != RDX) rb = b.base;
    else
    {
        rb = alloc_reg(o, fixed | owned(a));
        move_to(o, b, rb);
    }
    int ra = to_reg(o, a, reg_bit(rb));
    if (ra != RAX)
    {
        evict(o, RAX, reg_bit(ra) | reg_bit(rb));
        o_mov_rr(cg, RAX, ra);
    }
    evict(o, RDX, reg_bit(RAX) | reg_bit(rb));
    if (is_signed) { B(REX_W, OP_CQO); e_rr(cg, OP_GRP3, true, EXT_IDIV, rb); }
    else           { e_rr(cg, OP_XOR, false, RDX, RDX); e_rr(cg, OP_GRP3, true, EXT_DIV, rb); }
    vpush(o, v_reg(want_rem ? RDX : RAX));
}

// try to express a + b as one address: base + index * scale + disp
static bool combine_add(vval_t & a, vval_t & b, vval_t * out)
{
    if (a.kind != V_REG || b.kind != V_REG) return false;
    vval_t r = v_reg(NO_REG);
    if (a.idx == NO_REG && b.idx == NO_REG && a.base != NO_REG && b.base != NO_REG)
    {
        bool swap = b.base == RBP;   // keep rbp as the base
        r.base = swap ? b.base : a.base;
        r.idx  = swap ? a.base : b.base;
    }
    else if (a.base == NO_REG && b.idx == NO_REG && b.base != NO_REG)
    {
        r.base = b.base; r.idx = a.idx; r.scale = a.scale;
    }
    else if (b.base == NO_REG && a.idx == NO_REG && a.base != NO_REG)
    {
        r.base = a.base; r.idx = b.idx; r.scale = b.scale;
    }
    else return false;
    if (r.idx == RSP) return false;
    int64_t disp = a.val + b.val;
    if (!fits_i32(disp)) return false;
    r.val = disp;
    *out = r;
    return true;
}

static void gen_int_op(opt_t & o, ir_op_t op)
{
    codegen_t & cg = *o.cg;
    vval_t b = vpop(o);
    vval_t a = vpop(o, owned(b));

    int64_t folded;
    if (a.kind == V_IMM && b.kind == V_IMM && eval_binary(op, a.val, b.val, &folded))
    {
        vpush(o, v_imm(folded));
        return;
    }

    bool commutative = op == IR_ADD || op == IR_MUL || op == IR_AND || op == IR_OR || op == IR_XOR;
    if (commutative && a.kind == V_IMM) { vval_t t = a; a = b; b = t; }

    // address arithmetic stays lazy: [base + idx*scale + disp]
    if ((op == IR_ADD || op == IR_SUB) && b.kind == V_IMM && (a.kind == V_REG || a.kind == V_SYM || a.kind == V_SRA))
    {
        int64_t nv = op == IR_ADD ? a.val + b.val : a.val - b.val;
        if (fits_i32(nv)) { a.val = nv; vpush(o, a); return; }
    }
    vval_t combined;
    if (op == IR_ADD && combine_add(a, b, &combined)) { vpush(o, combined); return; }
    // global[i]: the symbol's address becomes the base of [base + i*scale + disp]
    if (op == IR_ADD && (a.kind == V_SYM) != (b.kind == V_SYM))
    {
        vval_t & sym = a.kind == V_SYM ? a : b;
        vval_t & off = a.kind == V_SYM ? b : a;
        if (off.kind == V_REG && off.base == NO_REG && off.idx != NO_REG && sym.sym != fixup_t::FUNC_ABS64)
        {
            int base = alloc_reg(o, owned(off));
            o_mov_sym(o, base, sym);
            off.base = base;
            vpush(o, off);
            return;
        }
    }
    if ((op == IR_MUL || op == IR_SHL) && b.kind == V_IMM && a.kind == V_REG
        && a.idx == NO_REG && a.base != NO_REG && a.base != RSP)
    {
        int s = op == IR_SHL ? (b.val >= 1 && b.val <= 3 ? (int)b.val : -1)
                             : (b.val == 2 ? 1 : b.val == 4 ? 2 : b.val == 8 ? 3 : -1);
        int64_t disp = a.val << (s > 0 ? s : 0);
        if (s > 0 && fits_i32(disp) && inplace_target(o, a) < 0)
        {
            vval_t r = v_reg(NO_REG);
            r.idx = a.base; r.scale = 1 << s; r.val = disp;
            vpush(o, r);
            return;
        }
    }

    int inplace = inplace_target(o, a);

    // clobber an owned right operand instead of copying a viewed left one
    if (commutative && inplace < 0 && !owned(a) && is_plain(b) && is_pool(b.base))
    {
        vval_t t = a; a = b; b = t;
    }

    if (b.kind == V_IMM && !(op == IR_DIV || op == IR_MOD || op == IR_UDIV || op == IR_UMOD))
    {
        int64_t k = b.val;
        // identities
        if ((k == 0 && (op == IR_ADD || op == IR_SUB || op == IR_OR || op == IR_XOR
                        || op == IR_SHL || op == IR_SHR || op == IR_SAR || op == IR_ROR64))
            || (k == 1 && op == IR_MUL) || (k == -1 && op == IR_AND))
        {
            vpush(o, a);
            return;
        }
        if (k == 0 && (op == IR_MUL || op == IR_AND))
        {
            vpush(o, v_imm(0));
            return;
        }
        int r = own_left(o, a, inplace, 0);
        if (op == IR_MUL)
        {
            int s = log2_exact(k);
            if (s > 0) o_shift_ri(cg, EXT_SHL, r, s);
            else if (fits_i8(k))  { e_rr(cg, OP_IMUL_IMM8, true, r, r); b1(cg, (uint8_t)k); }
            else if (fits_i32(k)) { e_rr(cg, OP_IMUL_IMM32, true, r, r); b4(cg, (uint32_t)k); }
            else { o_mov_ri(cg, R11, k, true); e_rr(cg, TWO(OP2_IMUL), true, r, R11); }
        }
        else if (op == IR_SHL || op == IR_SHR || op == IR_SAR) o_shift_ri(cg, shift_ext(op), r, (int)(k & 63));
        else if (op == IR_ROR32 || op == IR_ROR64)
        {
            bool w = op == IR_ROR64; // (a count of 0 may leave the high half: mov r32, r32)
            if (!(k & (w ? 63 : 31))) e_rr(cg, OP_MOV_STORE, false, r, r);
            else { e_rr(cg, OP_GRP2_IMM, w, EXT_ROR, r); b1(cg, (uint8_t)(k & (w ? 63 : 31))); }
        }
        else if (op == IR_AND && k == 0xFFFFFFFFll) e_rr(cg, OP_MOV_STORE, false, r, r); // mov r32, r32: the low half
        else if (fits_i32(k)) o_alu_ri(cg, alu_ext(op), r, (int32_t)k);
        else { o_mov_ri(cg, R11, k, true); e_rr(cg, alu_op(op), true, R11, r); }
        vpush(o, v_reg(r));
        return;
    }

    if (op == IR_DIV || op == IR_MOD || op == IR_UDIV || op == IR_UMOD) { gen_divmod(o, op, a, b); return; }

    if (op == IR_SHL || op == IR_SHR || op == IR_SAR || op == IR_ROR32 || op == IR_ROR64) // count must be in cl
    {
        int rb = reg_of(o, b, owned(a));
        int ra = own_left(o, a, inplace, reg_bit(rb));
        if (rb != RCX)
        {
            if (ra == RCX)
            {
                int nr = alloc_reg(o, reg_bit(RCX) | reg_bit(rb));
                o_mov_rr(cg, nr, ra);
                ra = nr;
            }
            evict(o, RCX, reg_bit(ra) | reg_bit(rb));
            o_mov_rr(cg, RCX, rb);
        }
        bool ror = op == IR_ROR32 || op == IR_ROR64;
        e_rr(cg, OP_GRP2_CL, op != IR_ROR32, ror ? EXT_ROR : shift_ext(op), ra);
        if (op == IR_ROR32) e_rr(cg, OP_MOV_STORE, false, ra, ra); // a count of 0 writes nothing
        vpush(o, v_reg(ra));
        return;
    }

    int ra = own_left(o, a, inplace, owned(b), &b);
    int rb = reg_of(o, b, reg_bit(ra));
    if (op == IR_MUL) e_rr(cg, TWO(OP2_IMUL), true, ra, rb);
    else              e_rr(cg, alu_op(op), true, rb, ra);
    vpush(o, v_reg(ra));
}

static void gen_compare(opt_t & o, ir_op_t op)
{
    codegen_t & cg = *o.cg;
    vval_t b = vpop(o);
    vval_t a = vpop(o, owned(b));
    int cc = cmp_cc(op);
    int64_t folded;
    if (a.kind == V_IMM && b.kind == V_IMM && eval_binary(op, a.val, b.val, &folded)) { vpush(o, v_imm(folded)); return; }
    if (a.kind == V_IMM) { vval_t t = a; a = b; b = t; cc = swap_cc(cc); }

    int ra = reg_of(o, a, owned(b));
    if (b.kind == V_IMM && fits_i32(b.val))
    {
        if (b.val == 0) e_rr(cg, OP_TEST, true, ra, ra);
        else            o_alu_ri(cg, EXT_CMP, ra, (int32_t)b.val);
    }
    else
    {
        int rb = reg_of(o, b, reg_bit(ra));
        e_rr(cg, OP_CMP, true, rb, ra);
    }
    vpush(o, v_cmp(cc));
}


// `x = x op y` on a float local: the op can write its xmm register directly
static int inplace_target_x(opt_t & o, vval_t & a)
{
    if (a.kind != V_XREG || a.base < XMM_TEMPS) return -1;
    ir_func_t * fn = o.fn;
    if (o.at + 2 >= fn->code.count) return -1;
    ir_ins_t & st = fn->code[o.at + 2];
    if (st.op != IR_STORE || st.a != 8) return -1;
    return promoted_reg(o, fn->code[o.at + 1]) == XREG(a.base) ? a.base : -1;
}

// float version of store_target: a float local's xmm register
static int store_target_x(opt_t & o, vval_t & b)
{
    ir_func_t * fn = o.fn;
    if (o.at + 2 >= fn->code.count) return -1;
    ir_ins_t & st = fn->code[o.at + 2];
    if (st.op != IR_STORE || st.a != 8) return -1;
    int r = promoted_reg(o, fn->code[o.at + 1]);
    if (r < 16) return -1;
    r -= 16;
    if (b.kind == V_XREG && b.base == r) return -1;
    return r;
}

static int own_left_x(opt_t & o, vval_t & a, int inplace, uint32_t xavoid, vval_t * b = 0)
{
    if (inplace >= 0) { unshare_x(o, inplace); return inplace; }
    int t = b ? store_target_x(o, *b) : -1;
    if (t >= 0)
    {
        unshare_x(o, t, xavoid);
        o_xset(o, t, a);
        a = v_xreg(t);
        return t;
    }
    return to_xreg(o, a, xavoid);
}

static void gen_float_op(opt_t & o, ir_op_t op)
{
    codegen_t & cg = *o.cg;
    vval_t b = vpop(o);
    vval_t a = vpop(o, owned(b));

    int64_t folded;
    if (a.kind == V_IMM && b.kind == V_IMM && eval_binary(op, a.val, b.val, &folded)) { vpush(o, v_imm(folded)); return; }

    if (op == IR_FLT || op == IR_FLE || op == IR_FGT || op == IR_FGE)
    {
        // ordered compares: ucomisd + above / above-equal, so NaN -> false.
        // a < b is tested as b > a.
        bool swap = op == IR_FLT || op == IR_FLE;
        vval_t & l = swap ? b : a;
        vval_t & r = swap ? a : b;
        int xl = xreg_of(o, l, xowned(r));
        o_sse_op(o, PFX_66, OP2_UCOMISD, xl, r);
        vpush(o, v_cmp(op == IR_FGT || op == IR_FLT ? CC_A : CC_AE));
        return;
    }

    if (op == IR_FEQ || op == IR_FNE) // cmpsd gets NaN right: NaN == x false, NaN != x true
    {
        // both operands in registers: cmpsd ends in an imm8 predicate, so a
        // rip relative constant operand (whose disp32 must end the
        // instruction) would be read one byte off
        int xa = to_xreg(o, a, xowned(b));
        int xb = xreg_of(o, b, reg_bit(xa));
        o_sse_rr(cg, PFX_F2, OP2_CMPSD, xa, xb);
        b1(cg, op == IR_FEQ ? CMPSD_EQ : CMPSD_NEQ);
        int r = alloc_reg(o, 0);
        o_movq_rx(cg, r, xa);
        o_alu_ri(cg, EXT_AND, r, 1);
        vpush(o, v_reg(r));
        return;
    }

    int inplace = inplace_target_x(o, a);
    bool commutative = op == IR_FADD || op == IR_FMUL;
    // the destination local is the right operand: `t = x + t` is `t += x`
    if (commutative && inplace < 0 && b.kind == V_XREG && b.base >= XMM_TEMPS && inplace_target_x(o, b) >= 0)
    {
        vval_t t = a; a = b; b = t;
        inplace = a.base;
    }
    // overwrite an owned right operand rather than copying the left one
    if (commutative && inplace < 0 && !xowned(a) && xowned(b)) { vval_t t = a; a = b; b = t; }
    int xa = own_left_x(o, a, inplace, xowned(b), &b);
    int op2 = op == IR_FADD ? OP2_ADDSD : op == IR_FSUB ? OP2_SUBSD : op == IR_FMUL ? OP2_MULSD : OP2_DIVSD;
    o_sse_op(o, PFX_F2, op2, xa, b);
    vpush(o, v_xreg(xa));
}

// rare / register hungry ops: spill everything and use the -O0 code, which
// pops its operands from and pushes its result to the machine stack.
static void gen_fallback(opt_t & o, ir_ins_t & ins, int n_in, int n_out)
{
    codegen_t & cg = *o.cg;
    spill_all(o);
    bool c_call = ins.op == IR_CALL_C && o.abi_save_off;
    if (c_call) // C code preserves no xmm register; ours keep xmm8..15
        for (int k = 0; k < 8; k++)
            o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, XMM_SAVED_FIRST + k, M(RBP, o.abi_save_off + 8 * k));
    gen_ins(cg, o.fn, ins, o.label_fixups);
    if (c_call)
        for (int k = 0; k < 8; k++)
            o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, XMM_SAVED_FIRST + k, M(RBP, o.abi_save_off + 8 * k));
    o.stack.count -= n_in;
    for (int i = 0; i < n_out; i++) vpush(o, v_spill());
}

// inline copy / zero of small blocks (8 byte chunks, then single bytes)
static void gen_copy_small(opt_t & o, int n)
{
    codegen_t & cg = *o.cg;
    vval_t dst = vpop(o);
    vval_t src = vpop(o, owned(dst));
    mem_t md = mem_of(o, dst, owned(src));
    mem_t ms = mem_of(o, src, owned(dst));
    int x = n >= 16 ? alloc_xreg(o, 0) : -1;
    for (int k = 0, w; k < n; k += w)
    {
        w = n - k >= 16 ? 16 : n - k >= 8 ? 8 : 1;
        mem_t s = ms, d = md;
        s.disp += k; d.disp += k;
        if (w == 16) { sx_load(cg, x, s); sx_store(cg, x, d); continue; } // movups
        o_load(cg, w, R11, s);
        o_store(cg, w, R11, d);
    }
    vpush(o, dst);
}

static void gen_zero_small(opt_t & o, int n)
{
    codegen_t & cg = *o.cg;
    vval_t dst = vpop(o);
    mem_t md = mem_of(o, dst, 0);
    for (int k = 0, w; k < n; k += w)
    {
        w = n - k >= 8 ? 8 : 1;
        mem_t d = md;
        d.disp += k;
        o_store_imm(cg, w, d, 0);
    }
    vpush(o, dst);
}

// a register owned by nobody that may receive a loaded value: one of the
// address's own pool registers if possible
static int load_dest(opt_t & o, mem_t m)
{
    if (is_pool(m.base)) return m.base;
    if (is_pool(m.idx))  return m.idx;
    return alloc_reg(o, reg_bit(m.base) | reg_bit(m.idx));
}

// field at byte `off` of a split struct: its register (XREG(n) for xmm), or
// -1 with its memory operand in *m
static int sra_field(opt_t & o, vval_t & v, int off, mem_t * m)
{
    int sl = v.base;
    off += (int)v.val;
    *m = M(RBP, o.plan->new_offset[sl] + off);
    return o.plan->cell_reg[o.plan->cell_base[sl] + off / 8];
}

// a split struct field address as the plain kinds the load / store code
// knows: a register local, or a frame address
static vval_t sra_resolve(opt_t & o, vval_t & v)
{
    mem_t m;
    int r = sra_field(o, v, 0, &m);
    if (r >= 0) return v_of(V_PLOCAL, r);
    return v_reg(RBP, m.disp);
}

// move one 8 byte cell: registers (r >= 0, XREG for xmm) or memory (r < 0)
static void move_cell(opt_t & o, int sr, mem_t sm, int dr, mem_t dm)
{
    codegen_t & cg = *o.cg;
    if (sr >= 0 && sr == dr) return;
    bool sx = sr >= 16, dx = dr >= 16;
    if (dr < 0)
    {
        if (sr < 0)  { o_load(cg, 8, R11, sm); o_store(cg, 8, R11, dm); }
        else if (sx) o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, sr - 16, dm);
        else         o_store(cg, 8, sr, dm);
    }
    else if (dx)
    {
        if (sr < 0)  o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, dr - 16, sm);
        else if (sx) o_movaps(cg, dr - 16, sr - 16);
        else         o_movq_xr(cg, dr - 16, sr);
    }
    else
    {
        if (sr < 0)  o_load(cg, 8, dr, sm);
        else if (sx) o_movq_rx(cg, dr, sr - 16);
        else         o_mov_rr(cg, dr, sr);
    }
}

// copy / zero where at least one side is a split struct: field by field
static void gen_copy_sra(opt_t & o, int n)
{
    vval_t dst = vpop(o);
    vval_t src = vpop(o, owned(dst));
    mem_t ms = M(RBP, 0), md = M(RBP, 0);
    if (src.kind != V_SRA) ms = mem_of(o, src, owned(dst));
    if (dst.kind != V_SRA) md = mem_of(o, dst, owned(src));
    uint32_t keep = owned(src) | owned(dst);
    uint32_t dregs = 0; // the source address must survive the target's registers being written
    for (int off = 0; dst.kind == V_SRA && src.kind != V_SRA && off < n; off += 8)
    {
        mem_t m;
        int r = sra_field(o, dst, off, &m);
        if (r >= 0 && r < 16) dregs |= reg_bit(r);
    }
    if (dregs & (reg_bit(ms.base) | reg_bit(ms.idx)))
    {
        int r = alloc_reg(o, dregs | owned(dst));
        o_lea(*o.cg, r, ms);
        ms = M(r, 0);
    }
    for (int off = 0; off < n; off += 8)
    {
        mem_t sm = ms, dm = md;
        sm.disp += off; dm.disp += off;
        int sr = src.kind == V_SRA ? sra_field(o, src, off, &sm) : -1;
        int dr = dst.kind == V_SRA ? sra_field(o, dst, off, &dm) : -1;
        if (dr >= 16)     unshare_x(o, dr - 16);
        else if (dr >= 0) unshare(o, dr, keep);
        move_cell(o, sr, sm, dr, dm);
    }
    vpush(o, dst);
}

static void gen_zero_sra(opt_t & o, int n)
{
    codegen_t & cg = *o.cg;
    vval_t dst = top(o);
    for (int off = 0; off < n; off += 8)
    {
        mem_t m;
        int r = sra_field(o, dst, off, &m);
        if (r >= 16)     { unshare_x(o, r - 16); o_xzero(cg, r - 16); }
        else if (r >= 0) { unshare(o, r); e_rr(cg, OP_XOR, false, r, r); }
        else o_store_imm(cg, 8, m, 0);
    }
}


// a call to a function taking its arguments in registers. the top ins.b
// stack entries are the arguments, left to right.
static void gen_regcall(opt_t & o, ir_ins_t & ins, bool tail)
{
    codegen_t & cg = *o.cg;
    int n = (int)ins.b;
    int base = o.stack.count - n;
    for (int i = 0; i < base; i++) spill_entry(o, i); // these must survive the call

    // an address expression reading an argument register (which the moves
    // below may overwrite) becomes one plain register first; others are
    // lea'd straight into place
    uint32_t targets = 0;
    for (int i = 0; i < n; i++) targets |= reg_bit(g_arg_regs[i]);
    for (int i = 0; i < n; i++)
    {
        vval_t & v = o.stack[base + i];
        bool reads_target = v.kind == V_REG && !is_plain(v) && ((reg_bit(v.base) | reg_bit(v.idx)) & targets);
        if (v.kind == V_CMP || reads_target) to_reg(o, o.stack[base + i], 0);
    }
    bool spilled = false;
    for (int i = 0; i < n; i++) if (o.stack[base + i].kind == V_SPILL) spilled = true;

    if (spilled) // some argument is on the machine stack: push the rest, pop all into place
    {
        spill_all(o);
        for (int i = n - 1; i >= 0; i--) x_pop(cg, g_arg_regs[i]);
    }
    else
    {
        // register to register moves as a parallel move (a cycle is broken
        // through r11), then everything that reads no argument register
        int src[6];
        bool pending[6];
        for (int i = 0; i < n; i++)
        {
            vval_t & v = o.stack[base + i];
            src[i] = is_plain(v) ? v.base : -1;
            pending[i] = src[i] >= 0 && src[i] != g_arg_regs[i];
        }
        for (;;)
        {
            bool any = false, progress = false;
            for (int i = 0; i < n; i++)
            {
                if (!pending[i]) continue;
                any = true;
                bool blocked = false;
                for (int j = 0; j < n; j++)
                    if (j != i && pending[j] && src[j] == g_arg_regs[i]) blocked = true;
                if (blocked) continue;
                o_mov_rr(cg, g_arg_regs[i], src[i]);
                pending[i] = false;
                progress = true;
            }
            if (!any) break;
            if (progress) continue;
            for (int i = 0; i < n; i++) // a cycle: park one destination's value in r11
            {
                if (!pending[i]) continue;
                int d = g_arg_regs[i];
                o_mov_rr(cg, R11, d);
                for (int j = 0; j < n; j++) if (pending[j] && src[j] == d) src[j] = R11;
                break;
            }
        }
        for (int i = 0; i < n; i++)
            if (src[i] < 0) move_to(o, o.stack[base + i], g_arg_regs[i]);
    }
    o.stack.count = base;
    if (tail) // the callee returns straight to our caller: our frame goes first
    {
        emit_epilogue(o, ins.a);
        o.dead = true;
        return;
    }
    b1(cg, OP_CALL_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, ins.a);
    b4(cg, 0);
    vpush(o, v_reg(RAX));
}

// which functions take their arguments in registers: those that are only
// ever called directly (their address never taken), with at most 6 words
static void plan_calls(codegen_t & cg)
{
    ir_t * ir = cg.ir;
    cg.regcall = allocate<bool>(g_arena, ir->funcs.count + 1);
    for (int f = 0; f < ir->funcs.count; f++) cg.regcall[f] = ir->funcs[f]->arg_words <= 6;
    // called by the runtime's own code (_start, trampolines), which pushes the arguments
    int entry[] = { ir->main_index, ir->init_index, ir->runtime_init_index, ir->crash_index,
                    ir->runtime_fini_index, ir->args_init_index, ir->win_exception_index };
    for (size_t k = 0; k < sizeof(entry) / sizeof(entry[0]); k++) if (entry[k] >= 0) cg.regcall[entry[k]] = false;
    for (int k = 0; k < ir->c_entries.count; k++) cg.regcall[ir->c_entries[k].func] = false; // C entries push their words
    for (int f = 0; f < ir->funcs.count; f++)
    {
        ir_func_t * fn = ir->funcs[f];
        for (int i = 0; i < fn->code.count; i++)
            if (fn->code[i].op == IR_PUSH_FUNC) cg.regcall[fn->code[i].a] = false;
    }
}

// is `label` among the labels directly after instruction i?
static bool falls_into(opt_t & o, int i, int label)
{
    for (int k = i + 1; k < o.fn->code.count; k++)
    {
        ir_ins_t & ins = o.fn->code[k];
        if (ins.op == IR_LABEL && ins.a == label) return true;
        if (ins.op != IR_LABEL && ins.op != IR_NOP) return false;
    }
    return false;
}

static void gen_ins_opt(opt_t & o, int i)
{
    codegen_t & cg = *o.cg;
    ir_func_t * fn = o.fn;
    frame_plan_t & plan = *o.plan;
    ir_ins_t & ins = fn->code[i];
    ir_op_t next = i + 1 < fn->code.count ? fn->code[i + 1].op : IR_NOP;
    o.at = i;
    if (o.skip) { o.skip--; return; }

    int64_t k;
    if (o.stack.count && top(o).kind == V_IMM && eval_unary(ins.op, top(o).val, &k, ins.a))
    {
        top(o) = v_imm(k); // a unary op on a constant: folded (same bits as the machine)
        return;
    }

    switch (ins.op)
    {
        case IR_NOP: break;

        case IR_INLINE_BEGIN: push(o.inl_open, cg.code.count); break;
        case IR_INLINE_END:   // inner bodies close first: the table lists them first
            push(cg.inl_start, pop(o.inl_open));
            push(cg.inl_end, cg.code.count);
            push(cg.inl_func, (int)ins.a);
            break;

        case IR_PUSH_INT: vpush(o, v_imm(ins.a)); break;

        case IR_PUSH_STR: case IR_PUSH_FUNC: case IR_GLOBAL_ADDR:
        {
            vval_t v = {};
            v.kind   = V_SYM;
            v.sym    = ins.op == IR_PUSH_STR ? fixup_t::DATA_ABS64
                     : ins.op == IR_PUSH_FUNC ? fixup_t::FUNC_ABS64 : fixup_t::BSS_ABS64;
            v.target = ins.a;
            if (ins.op == IR_PUSH_FUNC) v.val = -8; // a function value: the record before its code
            vpush(o, v);
            break;
        }

        case IR_LOCAL_ADDR:
        {
            int sl = ins.a < 0 ? slot_index(fn, ins.a) : -1;
            if (sl >= 0 && plan.sra[sl]) { vpush(o, v_of(V_SRA, sl, ins.a - fn->slots[sl].offset)); break; }
            int pr = promoted_reg(o, ins);
            if (pr >= 0) { vpush(o, v_of(V_PLOCAL, pr)); break; }
            int64_t off = ins.a;
            if (off < 0)
            {
                int s = slot_index(fn, off);
                off = plan.new_offset[s] + (off - fn->slots[s].offset);
            }
            else if (o.regcall)
            {
                int w = (int)(off - 16) / 8;
                off = plan.param_home[w] + (off - (16 + 8 * w));
            }
            vpush(o, v_reg(RBP, off));
            break;
        }

        case IR_LOAD:
        {
            vval_t addr = vpop(o);
            if (addr.kind == V_SRA) addr = sra_resolve(o, addr);
            if (addr.kind == V_PLOCAL) // a view of the local's register, no copy
            {
                vpush(o, addr.base >= 16 ? v_xreg(addr.base - 16) : v_reg(addr.base));
                break;
            }
            mem_t m = mem_of(o, addr, 0);
            ir_op_t nop = next;
            if ((ins.b & LD_FLOAT) && !(ins.b & LD_F32) && o.stack.count && top(o).kind != V_SRA && top(o).kind != V_PLOCAL
                && (nop == IR_FADD || nop == IR_FSUB || nop == IR_FMUL || nop == IR_FDIV))
            {   // the right operand of a float op: straight from memory (addsd x, [m])
                o.at = i + 1; // what follows is seen from the float op (store targets)
                o.skip = 1;
                vval_t a = vpop(o, owned(addr));
                vval_t none = v_imm(0);
                int xa = inplace_target_x(o, a);
                if (xa >= 0) unshare_x(o, xa);
                else if ((xa = store_target_x(o, none)) >= 0) { unshare_x(o, xa); o_xset(o, xa, a); }
                else xa = to_xreg(o, a, 0);
                int op2 = nop == IR_FADD ? OP2_ADDSD : nop == IR_FSUB ? OP2_SUBSD : nop == IR_FMUL ? OP2_MULSD : OP2_DIVSD;
                o_sse_rm(cg, PFX_F2, op2, xa, m);
                vpush(o, v_xreg(xa));
                break;
            }
            if (ins.b & LD_FLOAT) // a float: straight into an xmm register
            {
                int x = alloc_xreg(o, 0);
                if (ins.b & LD_F32) o_load_f32(cg, x, m);
                else o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, x, m);
                vpush(o, v_xreg(x));
                break;
            }
            int r = load_dest(o, m);
            o_load(cg, (int)ins.a, r, m, (ins.b & LD_SIGNED) != 0);
            vpush(o, v_reg(r));
            break;
        }

        case IR_STORE:
        {
            vval_t addr = vpop(o);
            vval_t val  = vpop(o, owned(addr));
            int size = (int)ins.a;
            if (addr.kind == V_SRA) addr = sra_resolve(o, addr);
            if (addr.kind == V_PLOCAL && addr.base >= 16) // float local in xmm
            {
                int x = addr.base - 16;
                unshare_x(o, x, val.kind == V_XREG ? reg_bit(val.base) : 0); // (not into the value being stored)
                o_xset(o, x, val);
                vpush(o, next == IR_POP ? v_imm(0) : v_xreg(x));
                break;
            }
            if (addr.kind == V_PLOCAL)
            {
                unshare(o, addr.base, owned(val)); // views of the old value move out, not into val's register
                move_to(o, val, addr.base);
                vpush(o, next == IR_POP ? v_imm(0) : v_reg(addr.base));
                break;
            }
            mem_t m = mem_of(o, addr, owned(val));
            if (ins.b & LD_F32) // the double, rounded to float32
            {
                int x = xreg_of(o, val, 0);
                int t = alloc_xreg(o, reg_bit(x)); // x stays the store's result
                o_store_f32(cg, t, x, m);
            }
            else if (val.kind == V_IMM && fits_i32(val.val))
                o_store_imm(cg, size, m, (int32_t)val.val);
            else if (val.kind == V_XREG && size == 8)
                o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, val.base, m);
            else
            {
                int r = reg_of(o, val, reg_bit(m.base) | reg_bit(m.idx));
                o_store(cg, size, r, m);
            }
            vpush(o, next == IR_POP ? v_imm(0) : val);
            break;
        }

        case IR_COPY:
            if (ins.a == 16 && (top(o).kind == V_PLOCAL || o.stack[o.stack.count - 2].kind == V_PLOCAL))
            {   // a vector local in an xmm register: movaps / movups
                vval_t d = vpop(o);
                vval_t sr = vpop(o, owned(d));
                mem_t md = vec_mem(o, d, owned(sr)), ms = vec_mem(o, sr, owned(d));
                if (ms.scale && md.scale) { int t = alloc_xreg(o, 0); sx_load(cg, t, ms); sx_store(cg, t, md); }
                else if (ms.scale) sx_load(cg, md.base, ms);
                else sx_store(cg, ms.base, md);
                vpush(o, d);
            }
            else if (top(o).kind == V_SRA || (o.stack.count > 1 && o.stack[o.stack.count - 2].kind == V_SRA))
                gen_copy_sra(o, (int)ins.a);
            else if (ins.a <= 64) gen_copy_small(o, (int)ins.a);
            else gen_fallback(o, ins, 2, 1);
            break;

        case IR_ZERO:
            if (top(o).kind == V_SRA) gen_zero_sra(o, (int)ins.a);
            else if (top(o).kind == V_PLOCAL)
            {
                vval_t addr = vpop(o);
                if (addr.base >= 16) { unshare_x(o, addr.base - 16); o_xzero(cg, addr.base - 16); }
                else { unshare(o, addr.base); e_rr(cg, OP_XOR, false, addr.base, addr.base); }
                vpush(o, v_imm(0)); // the address result is always popped
            }
            else if (ins.a <= 64) gen_zero_small(o, (int)ins.a);
            else gen_fallback(o, ins, 1, 1);
            break;

        case IR_POP:
        {
            vval_t v = pop(o.stack);
            if (v.kind == V_SPILL) o_alu_ri(cg, EXT_ADD, RSP, 8);
            break;
        }

        case IR_DUP:
        {
            vval_t t = top(o);
            if (t.kind == V_SPILL)
            {
                int r = alloc_reg(o, 0);
                o_load(cg, 8, r, M(RSP, 0));
                vpush(o, v_reg(r));
            }
            else if (xowned(t))
            {
                int x = alloc_xreg(o, reg_bit(t.base));
                o_movaps(cg, x, t.base);
                vpush(o, v_xreg(x));
            }
            else if (t.kind == V_CMP || owned(t))
            {
                int src = reg_of(o, top(o), 0);
                int r = alloc_reg(o, reg_bit(src));
                o_mov_rr(cg, r, src);
                vpush(o, v_reg(r));
            }
            else vpush(o, t); // constants and views duplicate for free
            break;
        }

        case IR_ADD: case IR_SUB: case IR_MUL: case IR_DIV: case IR_MOD:
        case IR_UDIV: case IR_UMOD: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_SHR: case IR_SAR: case IR_ROR32: case IR_ROR64:
            gen_int_op(o, ins.op);
            break;

        case IR_SEXT:
        {
            vval_t v = vpop(o);
            int r = own_left(o, v, inplace_target(o, v), 0);
            o_sext(cg, (int)ins.a, r);
            vpush(o, v_reg(r));
            break;
        }

        case IR_F32:
        {
            vval_t v = vpop(o);
            int x = to_xreg(o, v, 0);
            o_round_f32(cg, x, x);
            vpush(o, v_xreg(x));
            break;
        }

        case IR_NEG: case IR_BNOT:
        {
            vval_t v = vpop(o);
            int r = own_left(o, v, inplace_target(o, v), 0);
            e_rr(cg, OP_GRP3, true, ins.op == IR_NEG ? EXT_NEG : EXT_NOT, r);
            vpush(o, v_reg(r));
            break;
        }

        case IR_LNOT:
        {
            vval_t v = vpop(o);
            if (v.kind == V_CMP) { vpush(o, v_cmp(invert_cc(v.cc))); break; }
            int r = reg_of(o, v, 0);
            e_rr(cg, OP_TEST, true, r, r);
            vpush(o, v_cmp(CC_E));
            break;
        }

        case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
        case IR_ULT: case IR_ULE: case IR_UGT: case IR_UGE:
            gen_compare(o, ins.op);
            break;

        case IR_FADD: case IR_FSUB: case IR_FMUL: case IR_FDIV:
        case IR_FEQ: case IR_FNE: case IR_FLT: case IR_FLE: case IR_FGT: case IR_FGE:
            gen_float_op(o, ins.op);
            break;

        case IR_FNEG:
        {
            vval_t v = vpop(o);
            int x = own_left_x(o, v, inplace_target_x(o, v), 0);
            o_sse_rip(cg, PFX_66, OP2_XORPS, x, const_pool(cg, INT64_MIN)); // xorpd: flip the sign
            vpush(o, v_xreg(x));
            break;
        }

        case IR_I2F:
        {
            vval_t v = vpop(o);
            int src = reg_of(o, v, 0);
            int x = alloc_xreg(o, 0);
            o_xzero(cg, x);                 // break the false dependency on x
            b1(cg, PFX_F2);
            e_rr(cg, TWO(OP2_CVTSI2SD), true, x, src);
            vpush(o, v_xreg(x));
            break;
        }

        case IR_F2I:
        {
            vval_t v = vpop(o);
            int x = xreg_of(o, v, 0);
            int r = alloc_reg(o, 0);
            b1(cg, PFX_F2);
            e_rr(cg, TWO(OP2_CVTTSD2SI), true, r, x);
            vpush(o, v_reg(r));
            break;
        }

        case IR_U2F: gen_fallback(o, ins, 1, 1); break;

        case IR_FSQRT:
        {
            vval_t v = vpop(o);
            int x = to_xreg(o, v, 0);
            if (ins.a == 1) // 0 for x <= 0: sqrt(max(0, x)), then the sign off (-0 gives +0)
            {
                int t = alloc_xreg(o, reg_bit(x));
                o_xzero(cg, t);
                o_sse_rr(cg, PFX_F2, OP2_MAXSD, t, x);   // t = 0 > x ? 0 : x  (a nan stays)
                o_sse_rr(cg, PFX_F2, OP2_SQRTSD, x, t);
                o_sse_rip(cg, PFX_F2, OP2_MOVSD_LOAD, t, const_pool(cg, 0x7FFFFFFFFFFFFFFFll));
                o_sse_rr(cg, PFX_66, OP2_ANDPD, x, t);
            }
            else o_sse_rr(cg, PFX_F2, OP2_SQRTSD, x, x);
            vpush(o, v_xreg(x));
            break;
        }

        case IR_MEMCOPY: case IR_MEMFILL: gen_fallback(o, ins, 3, 1); break;

        case IR_SIMD: // three addresses as memory operands, two temporary xmm registers
        {
            vval_t y = vpop(o);
            vval_t x = vpop(o, owned(y));
            vval_t d = vpop(o, owned(x) | owned(y));
            mem_t md = vec_mem(o, d, owned(x) | owned(y));
            mem_t mx = vec_mem(o, x, owned(d) | owned(y));
            mem_t my = vec_mem(o, y, owned(d) | owned(x));
            int x0 = alloc_xreg(o, 0), x1 = alloc_xreg(o, reg_bit(x0));
            gen_simd(cg, (int)ins.a, ins.b, md, mx, my, x0, x1);
            vpush(o, d);
            break;
        }

        case IR_LABEL:
        {
            int l = (int)ins.a;
            if (!o.dead)
            {
                canonicalize(o);
                note_label_depth(o, l);
            }
            else
            {
                if (o.label_depth[l] < 0) o.label_depth[l] = o.label_depth_pre[l];
                if (o.label_depth[l] < 0) break; // no path reaches it: still dead code
                set_canonical(o, o.label_depth[l]);
                if (o.loop_head[l]) while (cg.code.count % 16) b1(cg, 0x90); // a rotated loop's body: only jumped to
            }
            o.dead = false;
            cg.label_offsets[l] = cg.code.count;
            break;
        }

        case IR_JMP:
            if (falls_into(o, i, (int)ins.a)) break; // the label follows: fall through
            canonicalize(o);
            emit_jump(o, -1, (int)ins.a);
            o.dead = true;
            break;

        case IR_JTABLE: // index in r11, the rest canonical, then the entries inline
        {
            canonicalize(o); // the index is now in rax, everything below spilled
            o_mov_rr(cg, R11, RAX);
            o.stack.count--;
            if (o.stack.count) { x_pop(cg, RAX); top(o) = v_reg(RAX); }
            emit_jtable_dispatch(cg);
            for (int k = 1; k <= ins.a; k++)
            {
                int label = (int)fn->code[i + k].a;
                note_label_depth(o, label);
                fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, label };
                push(o.label_fixups, f);
                b4(cg, 0);
            }
            o.dead = true; // the IR_CASE entries that follow are skipped
            break;
        }
        case IR_CASE: break;

        case IR_JZ: case IR_JNZ:
        {
            vval_t v = vpop(o);
            if (v.kind == V_IMM)
            {
                bool taken = (ins.op == IR_JZ) == (v.val == 0);
                if (taken)
                {
                    canonicalize(o);
                    emit_jump(o, -1, (int)ins.a);
                    o.dead = true;
                }
                break;
            }
            int cc;
            if (v.kind == V_CMP) cc = v.cc;
            else
            {
                int r = reg_of(o, v, 0);
                e_rr(cg, OP_TEST, true, r, r);
                cc = CC_NE;
            }
            if (falls_into(o, i, (int)ins.a)) break; // both ways lead to the same place
            if (ins.op == IR_JZ) cc = invert_cc(cc);
            o.flags_live = true;
            canonicalize(o);
            o.flags_live = false;
            emit_jump(o, cc, (int)ins.a);
            break;
        }

        case IR_CALL: case IR_CALL_PTR:
        {
            if (ins.op == IR_CALL && cg.regcall[ins.a])
            {
                // a tail call: only markers and labels (other paths joining) until the ret,
                // nothing else on the stack
                int k = i + 1;
                while (k < fn->code.count && (fn->code[k].op == IR_NOP || fn->code[k].op == IR_INLINE_END
                                              || fn->code[k].op == IR_LABEL)) k++;
                bool tail = o.tail_ok && k < fn->code.count && fn->code[k].op == IR_RET && o.stack.count == ins.b;
                gen_regcall(o, ins, tail);
                break;
            }
            if (ins.op == IR_CALL)
            {
                spill_all(o);
                b1(cg, OP_CALL_REL32);
                add_fixup(cg, fixup_t::FUNC_REL32, ins.a);
                b4(cg, 0);
            }
            else
            {
                vval_t f = vpop(o); // a record: [code, ...], passed in r11
                spill_all(o);
                move_to(o, f, R11);
                e_rm(cg, OP_GRP5, false, EXT_CALL, M(R11, 0));
            }
            if (ins.b) o_alu_ri(cg, EXT_ADD, RSP, (int32_t)(ins.b * 8));
            o.stack.count -= (int)ins.b;
            vpush(o, v_reg(RAX));
            break;
        }

        case IR_RET:
        {
            vval_t v = vpop(o);
            move_to(o, v, RAX);
            emit_epilogue(o);
            o.dead = true;
            break;
        }

        case IR_RET_VOID:
            e_rr(cg, OP_XOR, false, RAX, RAX);
            emit_epilogue(o);
            o.dead = true;
            break;

        case IR_SYSCALL:  gen_fallback(o, ins, (int)ins.a, 1); break;
        case IR_CLONE:    gen_fallback(o, ins, 5, 1); break;
        case IR_XCHG:     gen_fallback(o, ins, 2, 1); break;
        case IR_ATOMIC:   gen_fallback(o, ins, ins.a == ATOMIC_LOAD ? 1 : ins.a == ATOMIC_ADD ? 2 : 3, 1); break;
        case IR_CALL_C:
        {
            int pops, pushes;
            stack_effect(ins, &pops, &pushes);
            gen_fallback(o, ins, pops, 1);
            break;
        }
        case IR_PUSH_RT:
            if (ins.a == 7) // the thread_local block: a register (linux: tls_size below the thread pointer)
            {
                int r = alloc_reg(o, reg_bit(R11));
                x_tls_base(cg, r);
                vpush(o, v_reg(r, cg.windows ? 0 : -(int64_t)cg.ir->tls_size));
                break;
            }
            gen_fallback(o, ins, 0, 1);
            break;
    }

    // a compare result stays in the flags only for a jump / not / pop right after
    if (o.stack.count && top(o).kind == V_CMP && next != IR_JZ && next != IR_JNZ
        && next != IR_LNOT && next != IR_POP)
        to_reg(o, top(o), 0);
}

static void gen_func_code_opt(codegen_t & cg, int index)
{
    ir_func_t * fn = cg.ir->funcs[index];
    cg.func_offsets[index] = cg.code.count;
    for (int i = 0; i < fn->label_count; i++) cg.label_offsets[i] = -1;

    if (!cg.regcall) plan_calls(cg);
    opt_t o = {};
    o.cg = &cg;
    o.fn = fn;
    o.regcall = cg.regcall[index];
    o.tail_ok = true; // every local address is used on the spot, by a load / store / zero
    for (int i = 0; i + 1 < fn->code.count; i++)
    {
        ir_op_t next = fn->code[i + 1].op;
        if (fn->code[i].op == IR_LOCAL_ADDR && next != IR_LOAD && next != IR_STORE && next != IR_ZERO) o.tail_ok = false;
    }
    o.label_depth = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    for (int i = 0; i < fn->label_count; i++) o.label_depth[i] = -1;
    o.label_depth_pre = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    ir_label_depths(o.cg->ir, o.fn, o.label_depth_pre);

    frame_plan_t plan = plan_frame(o);
    o.plan = &plan;
    o.loop_head = (bool *)calloc((size_t)fn->label_count + 1, sizeof(bool));
    int * lpos = (int *)calloc((size_t)fn->label_count + 1, sizeof(int)); // label position + 1
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (ins.op == IR_LABEL) lpos[ins.a] = i + 1;
        else if ((ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ) && lpos[ins.a]) o.loop_head[ins.a] = true;
    }
    free(lpos);

    // prologue: frame pointer (the crash tracer walks the rbp chain), saved
    // registers, locals, then promoted parameters into their registers
    x_push(cg, RBP);
    o_mov_rr(cg, RBP, RSP);
    for (int i = 0; i < o.nsaved; i++) x_push(cg, o.saved[i]);
    x_alloc_frame(cg, o.frame);
    for (int i = 0; i < o.nxsaved; i++)
        o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, o.xsaved[i], M(RBP, o.xsave_off[i]));
    int lent_dst[2], lent_src[2], nlent = 0;
    for (int w = 0; w < plan.nparams; w++)
    {
        int r = plan.param_reg[w];
        if (o.regcall) // word w is argument nparams-1-w, in its register
        {
            int in = g_arg_regs[plan.nparams - 1 - w];
            if (r >= 16)     o_movq_xr(cg, r - 16, in);
            else if (r >= 0 && (g_lent & reg_bit(r))) { lent_dst[nlent] = r; lent_src[nlent++] = in; }
            else if (r >= 0) o_mov_rr(cg, r, in);
            else if (plan.param_home[w]) o_store(cg, 8, in, M(RBP, plan.param_home[w]));
        }
        else if (r >= 16) o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, r - 16, M(RBP, 16 + 8 * w));
        else if (r >= 0)  o_load(cg, 8, r, M(RBP, 16 + 8 * w));
    }
    // lent registers are argument registers too: a parallel move through r11
    if (nlent == 2) o_mov_rr(cg, R11, lent_src[1]);
    if (nlent >= 1) o_mov_rr(cg, lent_dst[0], lent_src[0]);
    if (nlent == 2) o_mov_rr(cg, lent_dst[1], R11);

    for (int i = 0; i < fn->code.count; i++)
    {
        ir_op_t op = fn->code[i].op;
        if (o.dead && op != IR_LABEL && op != IR_INLINE_BEGIN && op != IR_INLINE_END) continue; // unreachable
        gen_ins_opt(o, i);
    }
    if (!o.dead) fatal("internal: function '%s' falls off its end", fn->name);

    for (int i = 0; i < o.label_fixups.count; i++)
    {
        fixup_t & f = o.label_fixups[i];
        int target = cg.label_offsets[f.target];
        if (target < 0) fatal("internal: unresolved label L%lld in %s", (long long)f.target, fn->name);
        patch32(cg, f.pos, (uint32_t)(target - (f.pos + 4)));
    }
    free(o.label_fixups.items);
    free(o.stack.items);
    free(o.label_depth);
    free(o.label_depth_pre);
    free(o.inl_open.items);
    free(o.loop_head);
}
