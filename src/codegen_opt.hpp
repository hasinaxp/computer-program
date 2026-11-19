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
//    - pool registers (rax rcx rdx rsi rdi r8 r9 r10) belong to exactly one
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
// encoder: general forms (any register, any [base + index*scale + disp])
// ============================================================================

#define OP_PUSH_IMM8   0x6A
#define OP_PUSH_IMM32  0x68
#define OP_MOV8_IMM    0xC6  // mov r/m8, imm8           (/0)
#define OP_GRP2_IMM    0xC1  // shl/shr/sar r/m, imm8    (/ext)
#define OP_LEAVE       0xC9
#define OP2_BT_IMM     0xBA  // bt/bts/btr/btc r/m, imm8 (/ext)
#define EXT_XOR        6
#define EXT_BTC        7
#define NO_REG         (-1)

#define SIB(ss, idx, base) ((uint8_t)(((ss) << 6) | (LO3(idx) << 3) | LO3(base)))
#define TWO(op2) (0x0F00 | (op2))

static uint32_t reg_bit(int r) { return r >= 0 ? 1u << r : 0; }

static bool fits_i32(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }
static bool fits_i8(int64_t v)  { return v >= -128 && v <= 127; }

// a memory operand: [base + idx * scale + disp]; base / idx may be NO_REG
struct mem_t
{
    int     base;
    int     idx;
    int     scale;
    int32_t disp;
};

static mem_t M(int base, int32_t disp) { mem_t m = { base, NO_REG, 1, disp }; return m; }

// REX: w = 64-bit operand; reg / index / base extension bits. `byte_reg`
// names a register used as 8 bits: spl/bpl/sil/dil need a REX prefix.
static void e_rex(codegen_t & cg, bool w, int reg, int idx, int base, int byte_reg = NO_REG)
{
    uint8_t rex = (uint8_t)(REX | (w ? 8 : 0) | (reg >= 8 ? 4 : 0) | (idx >= 8 ? 2 : 0) | (base >= 8 ? 1 : 0));
    if (rex != REX || (byte_reg >= 4 && byte_reg < 8)) b1(cg, rex);
}

static void e_opcode(codegen_t & cg, int op)
{
    if (op > 0xFF) b1(cg, (uint8_t)(op >> 8));
    b1(cg, (uint8_t)op);
}

// ModRM (+ SIB, + displacement) for a memory operand
static void e_mem(codegen_t & cg, int reg, mem_t m)
{
    if (m.idx == NO_REG)
    {
        int mod = (m.disp == 0 && LO3(m.base) != RBP) ? MOD_IND : fits_i8(m.disp) ? MOD_DISP8 : MOD_DISP32;
        b1(cg, MODRM(mod, reg, m.base));
        if (LO3(m.base) == RSP) b1(cg, SIB_RSP);
        if (mod == MOD_DISP8)  b1(cg, (uint8_t)m.disp);
        if (mod == MOD_DISP32) b4(cg, (uint32_t)m.disp);
        return;
    }
    int ss = m.scale == 1 ? 0 : m.scale == 2 ? 1 : m.scale == 4 ? 2 : 3;
    if (m.base == NO_REG) // [idx * scale + disp32]
    {
        b1(cg, MODRM(MOD_IND, reg, RSP));
        b1(cg, SIB(ss, m.idx, RBP));
        b4(cg, (uint32_t)m.disp);
        return;
    }
    int mod = (m.disp == 0 && LO3(m.base) != RBP) ? MOD_IND : fits_i8(m.disp) ? MOD_DISP8 : MOD_DISP32;
    b1(cg, MODRM(mod, reg, RSP));
    b1(cg, SIB(ss, m.idx, m.base));
    if (mod == MOD_DISP8)  b1(cg, (uint8_t)m.disp);
    if (mod == MOD_DISP32) b4(cg, (uint32_t)m.disp);
}

// op r/m, r  (register form)
static void e_rr(codegen_t & cg, int op, bool w, int reg, int rm, int byte_reg = NO_REG)
{
    e_rex(cg, w, reg, NO_REG, rm, byte_reg);
    e_opcode(cg, op);
    b1(cg, MODRM_RR(reg, rm));
}

// op with a memory operand
static void e_rm(codegen_t & cg, int op, bool w, int reg, mem_t m, int byte_reg = NO_REG)
{
    e_rex(cg, w, reg, m.idx, m.base, byte_reg);
    e_opcode(cg, op);
    e_mem(cg, reg, m);
}

static void o_mov_rr(codegen_t & cg, int dst, int src) { if (dst != src) e_rr(cg, OP_MOV_STORE, true, src, dst); }
static void o_lea(codegen_t & cg, int dst, mem_t m)    { e_rm(cg, OP_LEA, true, dst, m); }

// load a constant. `flags_ok` allows `xor r, r` (which clobbers the flags).
static void o_mov_ri(codegen_t & cg, int r, int64_t v, bool flags_ok)
{
    if (v == 0 && flags_ok)          { e_rr(cg, OP_XOR, false, r, r); return; }
    if ((uint64_t)v <= 0xFFFFFFFFull) { if (r >= R8) b1(cg, REX_B); b1(cg, (uint8_t)(OP_MOV_IMM + LO3(r))); b4(cg, (uint32_t)v); return; }
    if (fits_i32(v))                  { e_rr(cg, OP_MOV_IMM32, true, 0, r); b4(cg, (uint32_t)v); return; }
    b1(cg, (uint8_t)(REX_W | (r >= R8 ? 1 : 0)));
    b1(cg, (uint8_t)(OP_MOV_IMM + LO3(r)));
    b8(cg, (uint64_t)v);
}

static void o_load(codegen_t & cg, int size, int dst, mem_t m)
{
    if (size == 1) e_rm(cg, TWO(OP2_MOVZX8), false, dst, m); // movzx r32, byte [m]
    else           e_rm(cg, OP_MOV_LOAD, true, dst, m);
}

static void o_store(codegen_t & cg, int size, int src, mem_t m)
{
    if (size == 1) e_rm(cg, OP_MOV8_STORE, false, src, m, src);
    else           e_rm(cg, OP_MOV_STORE, true, src, m);
}

static void o_store_imm(codegen_t & cg, int size, mem_t m, int32_t v)
{
    if (size == 1) { e_rm(cg, OP_MOV8_IMM, false, 0, m); b1(cg, (uint8_t)v); }
    else           { e_rm(cg, OP_MOV_IMM32, true, 0, m); b4(cg, (uint32_t)v); }
}

// alu r, imm  (ext: EXT_ADD / EXT_OR / EXT_AND / EXT_SUB / EXT_XOR / EXT_CMP)
static void o_alu_ri(codegen_t & cg, int ext, int r, int32_t v)
{
    if (fits_i8(v)) { e_rr(cg, OP_GRP1_IMM8, true, ext, r);  b1(cg, (uint8_t)v); }
    else            { e_rr(cg, OP_GRP1_IMM32, true, ext, r); b4(cg, (uint32_t)v); }
}

static void o_shift_ri(codegen_t & cg, int ext, int r, int n) { e_rr(cg, OP_GRP2_IMM, true, ext, r); b1(cg, (uint8_t)n); }

static void o_setcc(codegen_t & cg, int cc, int r)
{
    e_rex(cg, false, 0, NO_REG, r, r);
    b1(cg, OP_ESC);
    b1(cg, (uint8_t)(OP2_SETCC + cc));
    b1(cg, MODRM_RR(0, r));
}

static void o_movzx8_rr(codegen_t & cg, int dst, int src) // movzx r32, r8 (zero extends to 64)
{
    e_rex(cg, false, dst, NO_REG, src, src);
    b1(cg, OP_ESC);
    b1(cg, OP2_MOVZX8);
    b1(cg, MODRM_RR(dst, src));
}

static void o_push_imm(codegen_t & cg, int32_t v)
{
    if (fits_i8(v)) { b1(cg, OP_PUSH_IMM8); b1(cg, (uint8_t)v); }
    else            { b1(cg, OP_PUSH_IMM32); b4(cg, (uint32_t)v); }
}

// ---- sse ----
#define OP2_MOVSD_LOAD   0x10  // F2 0F 10: xmm <- m64
#define OP2_MOVSD_STORE  0x11  // F2 0F 11: m64 <- xmm
#define OP2_MOVAPS       0x28  //    0F 28: xmm <- xmm
#define OP2_XORPS        0x57  //    0F 57 (66: xorpd)

static void o_movq_xr(codegen_t & cg, int x, int r) { b1(cg, PFX_66); e_rr(cg, TWO(OP2_MOVQ_X_R), true, x, r); }
static void o_movq_rx(codegen_t & cg, int r, int x) { b1(cg, PFX_66); e_rr(cg, TWO(OP2_MOVQ_R_X), true, x, r); }

// [prefix] op xd, xs   (prefix 0: none)
static void o_sse_rr(codegen_t & cg, int prefix, int op2, int xd, int xs)
{
    if (prefix) b1(cg, (uint8_t)prefix);
    e_rr(cg, TWO(op2), false, xd, xs);
}

static void o_sse_rm(codegen_t & cg, int prefix, int op2, int x, mem_t m)
{
    if (prefix) b1(cg, (uint8_t)prefix);
    e_rm(cg, TWO(op2), false, x, m);
}

// [prefix] op x, [rip + data offset]
static void o_sse_rip(codegen_t & cg, int prefix, int op2, int x, int data_off)
{
    if (prefix) b1(cg, (uint8_t)prefix);
    if (x >= 8) b1(cg, REX_R);
    b1(cg, OP_ESC);
    b1(cg, (uint8_t)op2);
    b1(cg, MODRM(MOD_IND, x, RBP)); // mod 00, rm 101: rip relative
    add_fixup(cg, fixup_t::DATA_REL32, data_off);
    b4(cg, 0);
}

static void o_movaps(codegen_t & cg, int xd, int xs) { if (xd != xs) o_sse_rr(cg, 0, OP2_MOVAPS, xd, xs); }
static void o_xzero(codegen_t & cg, int x)           { o_sse_rr(cg, 0, OP2_XORPS, x, x); } // flag safe

// a 16 byte aligned, 16 byte long constant in the data segment (deduplicated)
static int const_pool(codegen_t & cg, int64_t bits)
{
    for (int i = 0; i < cg.const_bits.count; i++)
        if (cg.const_bits[i] == bits) return cg.const_offs[i];
    sb_t & d = cg.ir->data;
    while (d.len % 16) sb_append_char(d, 0);
    int off = d.len;
    for (int k = 0; k < 8; k++) sb_append_char(d, (char)(bits >> (k * 8)));
    for (int k = 0; k < 8; k++) sb_append_char(d, 0);
    push(cg.const_bits, bits);
    push(cg.const_offs, off);
    return off;
}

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

static vval_t v_reg(int r, int64_t disp = 0)
{
    vval_t x = {};
    x.kind = V_REG; x.base = r; x.idx = NO_REG; x.scale = 1; x.val = disp;
    return x;
}

// registers values may be allocated to (r11 is the spill scratch)
static const int g_pool[] = { RAX, RCX, RDX, RSI, RDI, R8, R9, R10 };
static const int g_pool_count = sizeof(g_pool) / sizeof(g_pool[0]);

// callee-saved registers locals are promoted into
static const int g_saved_pool[] = { RBX, R12, R13, R14, R15 };
static const int g_saved_pool_count = sizeof(g_saved_pool) / sizeof(g_saved_pool[0]);

static bool is_pool(int r) { return r >= 0 && r != RBX && r != RSP && r != RBP && r != R11 && r < R12; }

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
    int             abi_save_off;// 64 bytes for xmm8..15 around __ccall, 0 if none
    int             frame;       // bytes below the saved registers
    list_t<int>     inl_open;    // code offsets of inlined bodies not closed yet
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

// a free pool register outside `avoid`, spilling from the bottom if needed
static int alloc_reg(opt_t & o, uint32_t avoid)
{
    for (;;)
    {
        for (int k = 0; k < g_pool_count; k++)
        {
            int r = g_pool[k];
            if (!(avoid & reg_bit(r)) && !reg_in_use(o, r)) return r;
        }
        int i = 0;
        while (i < o.stack.count && o.stack[i].kind == V_SPILL) i++;
        if (i == o.stack.count) fatal("internal: out of registers in %s", o.fn->name);
        spill_entry(o, i);
    }
}

// a free temporary xmm register outside `avoid`, spilling if needed
static int alloc_xreg(opt_t & o, uint32_t avoid)
{
    for (;;)
    {
        for (int x = 0; x < XMM_TEMPS; x++)
            if (!(avoid & reg_bit(x)) && !xreg_in_use(o, x)) return x;
        int i = 0;
        while (i < o.stack.count && o.stack[i].kind == V_SPILL) i++;
        if (i == o.stack.count) fatal("internal: out of xmm registers in %s", o.fn->name);
        spill_entry(o, i);
    }
}

// materialize v as a plain value in a pool register it owns
static int to_reg(opt_t & o, vval_t & v, uint32_t avoid)
{
    codegen_t & cg = *o.cg;
    int r;
    switch (v.kind)
    {
        case V_REG:
            if (is_plain(v) && is_pool(v.base)) return v.base;
            if (is_pool(v.base)) r = v.base;
            else if (is_pool(v.idx)) r = v.idx;
            else
            {
                r = alloc_reg(o, avoid | owned(v));
                if (v.kind == V_SPILL) return r; // a stack entry that got spilled: already a copy
            }
            if (v.idx == NO_REG && v.val == 0) o_mov_rr(cg, r, v.base);
            else o_lea(cg, r, mem_of_reg(v));
            break;
        case V_IMM: r = alloc_reg(o, avoid); o_mov_ri(cg, r, v.val, !o.flags_live); break;
        case V_SYM: r = alloc_reg(o, avoid); o_mov_sym(o, r, v); break;
        case V_XREG:
        {
            int x = v.base;
            r = alloc_reg(o, avoid);
            if (v.kind == V_SPILL) return r;
            o_movq_rx(cg, r, x);
            break;
        }
        case V_CMP:
            r = alloc_reg(o, avoid);
            o_setcc(cg, v.cc, r);
            o_movzx8_rr(cg, r, r);
            break;
        default:
            fatal("internal: cannot materialize value in %s", o.fn->name);
            return 0;
    }
    v = v_reg(r);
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
        default: fatal("internal: cannot move value in %s", o.fn->name);
    }
    v = v_reg(r);
}

// the memory operand addressed by the value v
static mem_t mem_of(opt_t & o, vval_t & v, uint32_t avoid)
{
    if (v.kind == V_REG) return mem_of_reg(v);
    return M(to_reg(o, v, avoid), 0);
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

static void emit_epilogue(opt_t & o)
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
    b1(cg, OP_RET);
}

// ============================================================================
// frame analysis: which slots live in registers, where the rest go
// ============================================================================

static int find_slot(ir_func_t * fn, int64_t off) { return slot_index(fn, off); }

// scalar replacement candidates: struct slots of 16..64 bytes
static void sra_analysis(opt_t & o, bool * sra) { ir_splittable(o.fn, o.label_depth_pre, sra, 16, 64); }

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

    sra_analysis(o, p.sra);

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
    int *     first   = (int *)calloc((size_t)ncand + 1, sizeof(int));
    int *     last    = (int *)calloc((size_t)ncand + 1, sizeof(int));
    for (int sl = 0; sl < p.nslots; sl++)
    {
        int cells = p.sra[sl] ? fn->slots[sl].size / 8 : 1;
        for (int k = 0; k < cells; k++) isf[p.cell_base[sl] + k] = (fn->slots[sl].float_mask >> k) & 1;
        if (!p.sra[sl] && fn->slots[sl].size != 8) escapes[p.cell_base[sl]] = true;
    }
    for (int w = 0; w < p.nparams; w++)
        isf[ncells + w] = w < fn->param_float.count && fn->param_float[w];

    // calls_upto[i]: calls among the first i instructions (anything that may
    // clobber xmm4..xmm7: calls, syscalls (the windows shim calls kernel32))
    int * calls_upto = (int *)calloc((size_t)n + 2, sizeof(int));
    for (int i = 0; i < n; i++)
    {
        ir_op_t op = fn->code[i].op;
        bool call = op == IR_CALL || op == IR_CALL_PTR || op == IR_SYSCALL || op == IR_CALL_ABI
                 || op == IR_CLONE || op == IR_U2F;
        calls_upto[i + 1] = calls_upto[i] + (call ? 1 : 0);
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
            int sl = find_slot(fn, ins.a);
            if (sl < 0) fatal("internal: local offset %lld outside every slot in %s", (long long)ins.a, fn->name);
            int off = (int)(ins.a - fn->slots[sl].offset);
            if (p.sra[sl])
            {
                c0 = p.cell_base[sl];
                c1 = c0 + fn->slots[sl].size / 8;
                if ((next == IR_LOAD || next == IR_STORE) && off % 8 == 0) { c0 += off / 8; c1 = c0 + 1; }
                direct = true; // split fields never escape (sra_analysis)
            }
            else
            {
                c0 = p.cell_base[sl]; c1 = c0 + 1;
                direct = off == 0 && (((next == IR_LOAD || next == IR_STORE) && next_a == 8)
                         || (next == IR_ZERO && next_a == 8 && i + 2 < n && fn->code[i + 2].op == IR_POP));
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
            last[c] = i;
            weight[c] += (int64_t)1 << (depth > 6 ? 18 : depth * 3);
            if (!direct) escapes[c] = true;
        }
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
        int xfirst = call_free ? XMM_FREE_FIRST : XMM_SAVED_FIRST;
        int npool = isf[best] ? 16 - xfirst : g_saved_pool_count;
        for (int k = 0; k < npool; k++)
        {
            int r = isf[best] ? XREG(xfirst + k) : g_saved_pool[k];
            bool clash = false;
            for (int c = 0; c < ncand && !clash; c++)
                if (assigned[c] == r && first[c] <= last[best] && first[best] <= last[c]) clash = true;
            if (clash) continue;
            assigned[best] = r;
            reg_used[r] = true;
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

    bool calls_c = false; // C code may clobber every xmm register
    for (int i = 0; i < n; i++) if (fn->code[i].op == IR_CALL_ABI) calls_c = true;

    // below the pushed registers: preserved xmm registers, the __ccall save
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

    free(assigned); free(first); free(last); free(isf); free(calls_upto);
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
        int sl = find_slot(o.fn, ins.a);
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

static bool eval_cc(int cc, int64_t a, int64_t b)
{
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    switch (cc)
    {
        case CC_E: return a == b;  case CC_NE: return a != b;
        case CC_L: return a < b;   case CC_LE: return a <= b;
        case CC_G: return a > b;   case CC_GE: return a >= b;
        case CC_B: return ua < ub; case CC_BE: return ua <= ub;
        case CC_A: return ua > ub; default:    return ua >= ub;
    }
}

static int log2_exact(int64_t v) // k if v == 2^k (k >= 1), else -1
{
    if (v < 2 || (v & (v - 1))) return -1;
    int k = 0;
    while (((int64_t)1 << k) != v) k++;
    return k;
}

// fold a op b when both are constants; false if it must happen at runtime
// (division by zero and INT_MIN / -1 trap, which is observable)
static bool fold_int(ir_op_t op, int64_t a, int64_t b, int64_t * out)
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
        case IR_DIV: case IR_MOD:
            if (b == 0 || (a == INT64_MIN && b == -1)) return false;
            *out = op == IR_DIV ? a / b : a % b;
            return true;
        case IR_UDIV: case IR_UMOD:
            if (b == 0) return false;
            *out = (int64_t)(op == IR_UDIV ? ua / ub : ua % ub);
            return true;
        default: return false;
    }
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
    if (a.kind == V_IMM && b.kind == V_IMM && fold_int(op, a.val, b.val, &folded))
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

    if (b.kind == V_IMM)
    {
        int64_t k = b.val;
        // identities
        if ((k == 0 && (op == IR_ADD || op == IR_SUB || op == IR_OR || op == IR_XOR
                        || op == IR_SHL || op == IR_SHR || op == IR_SAR))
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
        if (op == IR_DIV || op == IR_MOD || op == IR_UDIV || op == IR_UMOD) { gen_divmod(o, op, a, b); return; }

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
        else if (fits_i32(k)) o_alu_ri(cg, alu_ext(op), r, (int32_t)k);
        else { o_mov_ri(cg, R11, k, true); e_rr(cg, alu_op(op), true, R11, r); }
        vpush(o, v_reg(r));
        return;
    }

    if (op == IR_DIV || op == IR_MOD || op == IR_UDIV || op == IR_UMOD) { gen_divmod(o, op, a, b); return; }

    if (op == IR_SHL || op == IR_SHR || op == IR_SAR) // count must be in cl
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
        e_rr(cg, OP_GRP2_CL, true, shift_ext(op), ra);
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
    if (a.kind == V_IMM && b.kind == V_IMM) { vpush(o, v_imm(eval_cc(cc, a.val, b.val))); return; }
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

static bool is_float_nan_bits(int64_t bits) { double d; memcpy(&d, &bits, 8); return d != d; }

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
        if (a.kind == V_XREG) o_movaps(*o.cg, t, a.base);
        else if (a.kind == V_IMM && a.val == 0) o_xzero(*o.cg, t);
        else if (a.kind == V_IMM) o_sse_rip(*o.cg, PFX_F2, OP2_MOVSD_LOAD, t, const_pool(*o.cg, a.val));
        else o_movq_xr(*o.cg, t, reg_of(o, a, 0));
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

    if (a.kind == V_IMM && b.kind == V_IMM && (op == IR_FADD || op == IR_FSUB || op == IR_FMUL || op == IR_FDIV))
    {
        double x, y, r;
        memcpy(&x, &a.val, 8);
        memcpy(&y, &b.val, 8);
        r = op == IR_FADD ? x + y : op == IR_FSUB ? x - y : op == IR_FMUL ? x * y : x / y;
        int64_t bits;
        memcpy(&bits, &r, 8);
        if (!is_float_nan_bits(bits)) { vpush(o, v_imm(bits)); return; }
    }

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
    bool c_call = ins.op == IR_CALL_ABI && o.abi_save_off;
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
    int k = 0;
    for (; k + 8 <= n; k += 8)
    {
        mem_t s = ms, d = md;
        s.disp += k; d.disp += k;
        o_load(cg, 8, R11, s);
        o_store(cg, 8, R11, d);
    }
    for (; k < n; k++)
    {
        mem_t s = ms, d = md;
        s.disp += k; d.disp += k;
        o_load(cg, 1, R11, s);
        o_store(cg, 1, R11, d);
    }
    vpush(o, dst);
}

static void gen_zero_small(opt_t & o, int n)
{
    codegen_t & cg = *o.cg;
    vval_t dst = vpop(o);
    mem_t md = mem_of(o, dst, 0);
    int k = 0;
    for (; k + 8 <= n; k += 8) { mem_t d = md; d.disp += k; o_store_imm(cg, 8, d, 0); }
    for (; k < n; k++)         { mem_t d = md; d.disp += k; o_store_imm(cg, 1, d, 0); }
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
    if (r >= 0) { vval_t x = {}; x.kind = V_PLOCAL; x.base = r; return x; }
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

static void compute_label_depths(opt_t & o, int * depth_of) { ir_label_depths(o.cg->ir, o.fn, depth_of); }

// a call to a function taking its arguments in registers. the top ins.b
// stack entries are the arguments, left to right.
static void gen_regcall(opt_t & o, ir_ins_t & ins)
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
    int entry[5] = { ir->main_index, ir->init_index, ir->runtime_init_index, ir->crash_index,
                     ir->runtime_fini_index };
    for (int k = 0; k < 5; k++) if (entry[k] >= 0) cg.regcall[entry[k]] = false;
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
            vpush(o, v);
            break;
        }

        case IR_LOCAL_ADDR:
        {
            int sl = ins.a < 0 ? find_slot(fn, ins.a) : -1;
            if (sl >= 0 && plan.sra[sl])
            {
                vval_t v = {};
                v.kind = V_SRA;
                v.base = sl;
                v.val  = ins.a - fn->slots[sl].offset;
                vpush(o, v);
                break;
            }
            int pr = promoted_reg(o, ins);
            if (pr >= 0)
            {
                vval_t v = {};
                v.kind = V_PLOCAL;
                v.base = pr;
                vpush(o, v);
                break;
            }
            int64_t off = ins.a;
            if (off < 0)
            {
                int s = find_slot(fn, off);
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
            if (ins.b && ins.a == 8) // a float: straight into an xmm register
            {
                int x = alloc_xreg(o, 0);
                o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, x, m);
                vpush(o, v_xreg(x));
                break;
            }
            int r = load_dest(o, m);
            o_load(cg, (int)ins.a, r, m);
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
                unshare_x(o, x);
                if (val.kind == V_XREG) o_movaps(cg, x, val.base);
                else if (val.kind == V_IMM && val.val == 0) o_xzero(cg, x);
                else if (val.kind == V_IMM) o_sse_rip(cg, PFX_F2, OP2_MOVSD_LOAD, x, const_pool(cg, val.val));
                else o_movq_xr(cg, x, reg_of(o, val, 0));
                vpush(o, next == IR_POP ? v_imm(0) : v_xreg(x));
                break;
            }
            if (addr.kind == V_PLOCAL)
            {
                unshare(o, addr.base);
                move_to(o, val, addr.base);
                vpush(o, next == IR_POP ? v_imm(0) : v_reg(addr.base));
                break;
            }
            mem_t m = mem_of(o, addr, owned(val));
            if (val.kind == V_IMM && fits_i32(val.val))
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
            if (top(o).kind == V_SRA || (o.stack.count > 1 && o.stack[o.stack.count - 2].kind == V_SRA))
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
        case IR_SHL: case IR_SHR: case IR_SAR:
            gen_int_op(o, ins.op);
            break;

        case IR_NEG: case IR_BNOT:
        {
            vval_t v = vpop(o);
            if (v.kind == V_IMM)
            {
                vpush(o, v_imm(ins.op == IR_NEG ? (int64_t)(0 - (uint64_t)v.val) : ~v.val));
                break;
            }
            int r = own_left(o, v, inplace_target(o, v), 0);
            e_rr(cg, OP_GRP3, true, ins.op == IR_NEG ? EXT_NEG : EXT_NOT, r);
            vpush(o, v_reg(r));
            break;
        }

        case IR_LNOT:
        {
            vval_t v = vpop(o);
            if (v.kind == V_CMP) { vpush(o, v_cmp(invert_cc(v.cc))); break; }
            if (v.kind == V_IMM) { vpush(o, v_imm(v.val == 0)); break; }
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
            if (v.kind == V_IMM) { vpush(o, v_imm(v.val ^ INT64_MIN)); break; }
            int x = own_left_x(o, v, inplace_target_x(o, v), 0);
            o_sse_rip(cg, PFX_66, OP2_XORPS, x, const_pool(cg, INT64_MIN)); // xorpd: flip the sign
            vpush(o, v_xreg(x));
            break;
        }

        case IR_I2F:
        {
            vval_t v = vpop(o);
            if (v.kind == V_IMM)
            {
                double d = (double)v.val;
                int64_t bits;
                memcpy(&bits, &d, 8);
                vpush(o, v_imm(bits));
                break;
            }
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
            if (v.kind == V_IMM)
            {
                double d;
                memcpy(&d, &v.val, 8);
                bool fits = d == d && d >= -9223372036854775808.0 && d < 9223372036854775808.0;
                vpush(o, v_imm(fits ? (int64_t)d : INT64_MIN)); // cvttsd2si semantics
                break;
            }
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
            if (v.kind == V_IMM)
            {
                double d;
                memcpy(&d, &v.val, 8);
                if (d >= 0.0) // sqrt is correctly rounded: folding gives the same bits
                {
                    d = sqrt(d);
                    int64_t bits;
                    memcpy(&bits, &d, 8);
                    vpush(o, v_imm(bits));
                    break;
                }
            }
            int x = to_xreg(o, v, 0);
            o_sse_rr(cg, PFX_F2, OP2_SQRTSD, x, x);
            vpush(o, v_xreg(x));
            break;
        }

        case IR_MEMCOPY: case IR_MEMFILL: gen_fallback(o, ins, 3, 1); break;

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

        case IR_CALL:
        {
            if (cg.regcall[ins.a]) { gen_regcall(o, ins); break; }
            spill_all(o);
            b1(cg, OP_CALL_REL32);
            add_fixup(cg, fixup_t::FUNC_REL32, ins.a);
            b4(cg, 0);
            if (ins.b) o_alu_ri(cg, EXT_ADD, RSP, (int32_t)(ins.b * 8));
            o.stack.count -= (int)ins.b;
            vpush(o, v_reg(RAX));
            break;
        }

        case IR_CALL_PTR:
        {
            vval_t f = vpop(o);
            spill_all(o);
            int r = is_plain(f) ? f.base : R11;
            if (r == R11) move_to(o, f, R11);
            e_rr(cg, OP_GRP5, false, EXT_CALL, r);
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
        case IR_CALL_ABI: gen_fallback(o, ins, (int)ins.a + 1, 1); break;
        case IR_PUSH_RT:  gen_fallback(o, ins, 0, 1); break;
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
    o.label_depth = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    for (int i = 0; i < fn->label_count; i++) o.label_depth[i] = -1;
    o.label_depth_pre = (int *)malloc(((size_t)fn->label_count + 1) * sizeof(int));
    compute_label_depths(o, o.label_depth_pre);

    frame_plan_t plan = plan_frame(o);
    o.plan = &plan;

    // prologue: frame pointer (the crash tracer walks the rbp chain), saved
    // registers, locals, then promoted parameters into their registers
    x_push(cg, RBP);
    o_mov_rr(cg, RBP, RSP);
    for (int i = 0; i < o.nsaved; i++) x_push(cg, o.saved[i]);
    if (o.frame) o_alu_ri(cg, EXT_SUB, RSP, o.frame);
    for (int i = 0; i < o.nxsaved; i++)
        o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, o.xsaved[i], M(RBP, o.xsave_off[i]));
    for (int w = 0; w < plan.nparams; w++)
    {
        int r = plan.param_reg[w];
        if (o.regcall) // word w is argument nparams-1-w, in its register
        {
            int in = g_arg_regs[plan.nparams - 1 - w];
            if (r >= 16)     o_movq_xr(cg, r - 16, in);
            else if (r >= 0) o_mov_rr(cg, r, in);
            else if (plan.param_home[w]) o_store(cg, 8, in, M(RBP, plan.param_home[w]));
        }
        else if (r >= 16) o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, r - 16, M(RBP, 16 + 8 * w));
        else if (r >= 0)  o_load(cg, 8, r, M(RBP, 16 + 8 * w));
    }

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
}
