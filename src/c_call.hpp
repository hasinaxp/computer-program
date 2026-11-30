#pragma once

// ============================================================================
//  c_call.hpp
//
//  IR_CALL_C: calling C code with the platform's C calling convention.
//
//  On entry the machine stack holds (top first): the function's address (when
//  it is called through a pointer), the arguments (last first), and, for a
//  struct result, the address to put it at. Integer arguments are already
//  extended to 64 bits and float32 ones travel as doubles, so each argument
//  is one word; a struct argument's word is its address.
//
//  System V (linux):
//      integers / pointers   rdi rsi rdx rcx r8 r9, then the stack
//      float, float32        xmm0..xmm7, then the stack
//      struct <= 16 bytes    split into eightbytes: one of only floats goes in
//                            an xmm register, any other in an integer one;
//                            on the stack whole if the registers run out
//      bigger struct         copied onto the stack
//      struct result         <= 16 bytes: rax rdx / xmm0 xmm1 by eightbyte;
//                            bigger: written where rdi points (a hidden first
//                            argument), returned in rax
//      varargs               al = how many xmm registers carry arguments
//  Microsoft x64 (windows):
//      four slots            rcx rdx r8 r9 / xmm0..xmm3 by position, then
//                            [rsp + 32 + 8k], above 32 bytes of shadow space
//      struct                of 1, 2, 4 or 8 bytes: its bytes as an integer;
//                            any other size: the address of a copy
//      struct result         1, 2, 4, 8 bytes: in rax; otherwise written
//                            where rcx points (a hidden first argument)
//      varargs               a float goes in its xmm and its integer register
//
//  The frame below the old stack pointer, from rsp up:
//      [shadow space (windows)] [stack arguments] [struct copies (windows)]
//      [saved: old rsp] [the function] [the struct result's address]
//  Our code keeps rbx, rbp, r12..r15 across calls, as both conventions do.
//  System V C code may clobber every xmm register; the optimizing backend
//  saves the ones it uses (xmm8..15) around the call.
// ============================================================================

static const int g_sysv_int_regs[6] = { RDI, RSI, RDX, RCX, R8, R9 };
static const int g_ms_int_regs[4]   = { RCX, RDX, R8, R9 };

#define OP2_MOVSS_LOAD 0x10 // F3 0F 10: xmm <- m32 (upper bits zeroed)

// load n bytes (1..8) at [base + disp] into r, zero extended; rax is scratch
// when n is not a power of two (a struct's last eightbyte: 3, 5, 6, 7 bytes)
static void cc_load_bytes(codegen_t & cg, int r, int base, int disp, int n)
{
    int first = n >= 4 ? 4 : n >= 2 ? 2 : 1;
    if (n == 8) first = 8;
    o_load(cg, first, r, M(base, disp));
    for (int at = first; at < n; )
    {
        int piece = n - at >= 2 ? 2 : 1;
        if (n - at >= 4) piece = 4;
        o_load(cg, piece, RAX, M(base, disp + at));
        e_rr(cg, OP_GRP2_IMM, true, EXT_SHL, RAX); b1(cg, (uint8_t)(8 * at)); // shl rax, 8 * at
        e_rr(cg, OP_OR, true, RAX, r);                                       // or r, rax
        at += piece;
    }
}

// store the low n bytes (1..8) of r at [base + disp]; r is shifted (destroyed)
static void cc_store_bytes(codegen_t & cg, int r, int base, int disp, int n)
{
    for (int at = 0; at < n; )
    {
        int piece = n - at >= 8 ? 8 : n - at >= 4 ? 4 : n - at >= 2 ? 2 : 1;
        o_store(cg, piece, r, M(base, disp + at));
        at += piece;
        if (at < n) { e_rr(cg, OP_GRP2_IMM, true, EXT_SHR, r); b1(cg, (uint8_t)(8 * piece)); }
    }
}

// copy n bytes from the address held in [r10 + src_word] to [rsp + dst]
static void cc_copy_struct(codegen_t & cg, int src_word, int dst, int n)
{
    o_load(cg, 8, RSI, M(R10, src_word));
    o_lea(cg, RDI, M(RSP, dst));
    o_mov_ri(cg, RCX, n, true);
    B(PFX_REP, OP_MOVSB);
}

// System V: how many integer / sse registers a struct's eightbytes need
static void sysv_struct_regs(const c_type_t & t, int * ni, int * ns)
{
    *ni = *ns = 0;
    for (int k = 0; k * 8 < t.size; k++)
        if (t.sse >> k & 1) (*ns)++; else (*ni)++;
}

static bool ms_by_value(const c_type_t & t) { return t.size == 1 || t.size == 2 || t.size == 4 || t.size == 8; }

static void gen_call_c(codegen_t & cg, ir_ins_t & ins)
{
    const c_sig_t & sig = cg.ir->c_sigs[call_c_sig(ins)];
    int import = call_c_import(ins);
    int n = sig.args.count;
    bool win = cg.windows;
    bool sret = sig.ret.cls == C_STRUCT;
    bool ret_mem = sret && (win ? !ms_by_value(sig.ret) : sig.ret.memory);

    // ---- where each argument goes ----
    enum { IN_INT, IN_SSE, IN_STACK };
    int * where = (int *)calloc((size_t)n + 1, sizeof(int)); // IN_*
    int * reg   = (int *)calloc((size_t)n + 1, sizeof(int)); // first register (int / sse index)
    int * at    = (int *)calloc((size_t)n + 1, sizeof(int)); // stack offset (from the stack arguments' start)
    int * copy  = (int *)calloc((size_t)n + 1, sizeof(int)); // windows: the struct copy's offset in the copies area
    int nint = ret_mem ? 1 : 0, nsse = 0, stack = 0, copies = 0;
    for (int i = 0; i < n; i++)
    {
        const c_type_t & t = sig.args[i];
        bool vararg = i >= sig.fixed;
        if (win)
        {
            int slot = i + (ret_mem ? 1 : 0);
            if (t.cls == C_STRUCT && !ms_by_value(t)) { copy[i] = copies; copies += (t.size + 15) & ~15; }
            if (slot < 4) { where[i] = (t.cls == C_F64 || t.cls == C_F32) ? IN_SSE : IN_INT; reg[i] = slot; }
            else { where[i] = IN_STACK; at[i] = 8 * (slot - 4); stack = 8 * (slot - 3); }
            (void)vararg;
            continue;
        }
        if (t.cls == C_F64 || t.cls == C_F32)
        {
            if (nsse < 8) { where[i] = IN_SSE; reg[i] = nsse++; }
            else { where[i] = IN_STACK; at[i] = stack; stack += 8; }
        }
        else if (t.cls == C_STRUCT)
        {
            int ni, ns;
            sysv_struct_regs(t, &ni, &ns);
            if (!t.memory && t.size > 0 && nint + ni <= 6 && nsse + ns <= 8)
            {
                where[i] = IN_INT; reg[i] = nint; // the eightbytes take int / sse registers in order
                at[i] = nsse;                     // (at: its first sse register)
                nint += ni; nsse += ns;
            }
            else { where[i] = IN_STACK; at[i] = stack; stack += (t.size + 7) & ~7; }
        }
        else
        {
            if (nint < 6) { where[i] = IN_INT; reg[i] = nint++; }
            else { where[i] = IN_STACK; at[i] = stack; stack += 8; }
        }
    }
    int shadow   = win ? 32 : 0;
    int args_at  = shadow;                         // stack arguments start here
    int copy_at  = (args_at + stack + 15) & ~15;   // windows struct copies
    int save     = copy_at + copies;               // old rsp, the function, the result's address
    int frame    = save + 24;
    int words    = n + (sret ? 1 : 0);             // the words this call pops (not the function)
    #define ARG(i) (8 * (n - 1 - (i)))              /* argument i, from r10 */

    // ---- the frame ----
    if (import < 0) x_pop_rax(cg);                 // the function's address
    o_mov_rr(cg, R10, RSP);                        // r10: the arguments
    o_alu_ri(cg, EXT_SUB, RSP, frame);
    o_alu_ri(cg, EXT_AND, RSP, -16);
    o_lea(cg, R11, M(R10, 8 * words));
    o_store(cg, 8, R11, M(RSP, save));             // the stack pointer after the call
    if (import >= 0)
    {
        B(REX_W, OP_MOV_IMM + RAX);                // mov rax, &slot ; mov rax, [rax]
        add_fixup(cg, fixup_t::C_IMPORT_ABS64, import);
        b8(cg, 0);
        o_load(cg, 8, RAX, M(RAX, 0));
    }
    o_store(cg, 8, RAX, M(RSP, save + 8));
    if (sret)
    {
        o_load(cg, 8, RAX, M(R10, 8 * n));
        o_store(cg, 8, RAX, M(RSP, save + 16));
    }

    // ---- memory first: stack arguments and struct copies (rsi, rdi, rcx are free yet) ----
    for (int i = 0; i < n; i++)
    {
        const c_type_t & t = sig.args[i];
        if (win && t.cls == C_STRUCT && !ms_by_value(t)) cc_copy_struct(cg, ARG(i), copy_at + copy[i], t.size);
        if (where[i] != IN_STACK) continue;
        int dst = args_at + at[i];
        if (t.cls == C_STRUCT && !(win && !ms_by_value(t)))
        {
            if (win) { o_load(cg, 8, R11, M(R10, ARG(i))); cc_load_bytes(cg, RAX, R11, 0, t.size); o_store(cg, 8, RAX, M(RSP, dst)); }
            else cc_copy_struct(cg, ARG(i), dst, t.size);
        }
        else if (win && t.cls == C_STRUCT) // the address of its copy
        {
            o_lea(cg, RAX, M(RSP, copy_at + copy[i]));
            o_store(cg, 8, RAX, M(RSP, dst));
        }
        else if (t.cls == C_F32 && i < sig.fixed) // a float32 in the low 4 bytes of its slot
        {
            o_sse_rm(cg, PFX_F2, OP2_CVTSS2SD, XMM0, M(R10, ARG(i))); // cvtsd2ss xmm0, [arg]
            o_sse_rm(cg, PFX_F3, OP2_MOVSS_STORE, XMM0, M(RSP, dst));
        }
        else
        {
            o_load(cg, 8, RAX, M(R10, ARG(i)));
            o_store(cg, 8, RAX, M(RSP, dst));
        }
    }

    // ---- xmm registers ----
    for (int i = 0; i < n; i++)
    {
        const c_type_t & t = sig.args[i];
        if (where[i] == IN_SSE)
        {
            if (t.cls == C_F32 && i < sig.fixed) o_sse_rm(cg, PFX_F2, OP2_CVTSS2SD, reg[i], M(R10, ARG(i))); // cvtsd2ss
            else o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, reg[i], M(R10, ARG(i)));
        }
        else if (!win && where[i] == IN_INT && t.cls == C_STRUCT)
        {
            o_load(cg, 8, R11, M(R10, ARG(i)));
            for (int k = 0, x = at[i]; k * 8 < t.size; k++)
            {
                if (!(t.sse >> k & 1)) continue;
                int bytes = t.size - 8 * k < 8 ? t.size - 8 * k : 8;
                o_sse_rm(cg, bytes == 4 ? PFX_F3 : PFX_F2, bytes == 4 ? OP2_MOVSS_LOAD : OP2_MOVSD_LOAD, x++, M(R11, 8 * k));
            }
        }
    }

    // ---- integer registers (last: the copies above used rsi, rdi, rcx) ----
    if (ret_mem) o_load(cg, 8, win ? RCX : RDI, M(RSP, save + 16)); // where the result goes
    for (int i = 0; i < n; i++)
    {
        const c_type_t & t = sig.args[i];
        if (win)
        {
            int r = reg[i] < 4 ? g_ms_int_regs[reg[i]] : -1;
            if (where[i] == IN_SSE && i >= sig.fixed) o_movq_rx(cg, r, reg[i]); // varargs: the int register too
            if (where[i] != IN_INT) continue;
            if (t.cls != C_STRUCT) o_load(cg, 8, r, M(R10, ARG(i)));
            else if (ms_by_value(t)) { o_load(cg, 8, R11, M(R10, ARG(i))); cc_load_bytes(cg, r, R11, 0, t.size); }
            else o_lea(cg, r, M(RSP, copy_at + copy[i]));
            continue;
        }
        if (where[i] != IN_INT) continue;
        if (t.cls != C_STRUCT) { o_load(cg, 8, g_sysv_int_regs[reg[i]], M(R10, ARG(i))); continue; }
        o_load(cg, 8, R11, M(R10, ARG(i)));
        for (int k = 0, r = reg[i]; k * 8 < t.size; k++)
        {
            if (t.sse >> k & 1) continue;
            int bytes = t.size - 8 * k < 8 ? t.size - 8 * k : 8;
            cc_load_bytes(cg, g_sysv_int_regs[r++], R11, 8 * k, bytes);
        }
    }
    if (!win && sig.fixed < n) o_mov_ri(cg, RAX, nsse, false); // varargs: al = xmm registers used

    e_rm(cg, OP_GRP5, false, EXT_CALL, M(RSP, save + 8));       // call [rsp + save + 8]

    // ---- the result, into rax ----
    const c_type_t & r = sig.ret;
    switch (r.cls)
    {
        case C_VOID: e_rr(cg, OP_XOR, false, RAX, RAX); break;
        case C_F64:  o_movq_rx(cg, RAX, XMM0); break;
        case C_F32:  o_sse_rr(cg, PFX_F3, OP2_CVTSS2SD, XMM0, XMM0); o_movq_rx(cg, RAX, XMM0); break;
        case C_INT:  // C leaves the bits above a small result undefined
            if (r.size == 4 && r.is_signed) o_sext(cg, 32, RAX);
            else if (r.size == 4) e_rr(cg, OP_MOV_STORE, false, RAX, RAX);   // mov eax, eax
            else if (r.size < 4 && r.is_signed) o_sext(cg, 8 * r.size, RAX);
            else if (r.size == 2) e_rr(cg, TWO(OP2_MOVZX16), false, RAX, RAX);
            else if (r.size == 1) e_rr(cg, TWO(OP2_MOVZX8), false, RAX, RAX);
            break;
        case C_STRUCT:
            if (ret_mem) break; // rax: the address it was written to
            o_load(cg, 8, R11, M(RSP, save + 16));
            if (win) cc_store_bytes(cg, RAX, R11, 0, r.size);
            else
            {
                int ints[2] = { RAX, RDX }, ni = 0, x = 0;
                for (int k = 0; k * 8 < r.size; k++)
                {
                    int bytes = r.size - 8 * k < 8 ? r.size - 8 * k : 8;
                    if (r.sse >> k & 1)
                        o_sse_rm(cg, bytes == 4 ? PFX_F3 : PFX_F2, bytes == 4 ? OP2_MOVSS_STORE : OP2_MOVSD_STORE, x++, M(R11, 8 * k));
                    else
                    {
                        if (ints[ni] != R10) o_mov_rr(cg, R10, ints[ni]); // rax is the first: keep it intact for rdx's turn
                        ni++;
                        cc_store_bytes(cg, R10, R11, 8 * k, bytes);
                    }
                }
            }
            o_mov_rr(cg, RAX, R11);
            break;
    }
    o_load(cg, 8, RSP, M(RSP, save));               // mov rsp, [rsp + save]: the words popped
    x_push_rax(cg);
    #undef ARG
    free(where); free(reg); free(at); free(copy);
}

// ============================================================================
// C entries: C calling a .cp function (callbacks)
//
// one per (function, C signature), emitted after the functions. it takes the
// arguments the C way, pushes them as .cp words (extended per C's type, a
// float32 widened, a struct as an address: of its bytes gathered from
// registers, or of the caller's copy), calls the function and hands its result
// back the C way. rbp is zeroed across the call so crash traces stop at the
// boundary (C frames need not keep a frame chain).
// ============================================================================

static void cc_call_func(codegen_t & cg, int func)
{
    o_mov_rr(cg, RBX, RBP);                      // rbx: our frame (the callee keeps rbx)
    e_rr(cg, OP_XOR, false, RBP, RBP);           // xor ebp, ebp
    B(OP_CALL_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, func);
    b4(cg, 0);
    o_mov_rr(cg, RBP, RBX);
}

static void gen_c_entry_sysv(codegen_t & cg, const c_sig_t & sig, int func)
{
    int n = sig.args.count;
    bool sret = sig.ret.cls == C_STRUCT, ret_mem = sret && sig.ret.memory;
    // frame: [rbp-8] rbx, [rbp-16-8k] int registers, [rbp-64-8k] xmm registers, then struct temporaries
    int tmp = 128;
    int * word_at = (int *)calloc((size_t)n + 1, sizeof(int)); // temporary (rbp - x) or stack (rbp + x) offset
    int * kind    = (int *)calloc((size_t)n + 1, sizeof(int)); // 0 int reg, 1 sse reg, 2 stack, 3 struct in temp
    int * first   = (int *)calloc((size_t)n + 1, sizeof(int));
    int nint = ret_mem ? 1 : 0, nsse = 0, stack = 16;
    for (int i = 0; i < n; i++)
    {
        const c_type_t & t = sig.args[i];
        if (t.cls == C_STRUCT)
        {
            int ni, ns;
            sysv_struct_regs(t, &ni, &ns);
            if (!t.memory && t.size > 0 && nint + ni <= 6 && nsse + ns <= 8)
            {
                kind[i] = 3; first[i] = nint | nsse << 8;
                tmp += (t.size + 15) & ~15; word_at[i] = tmp;
                nint += ni; nsse += ns;
            }
            else { kind[i] = 2; word_at[i] = stack; stack += (t.size + 7) & ~7; }
        }
        else if (t.cls == C_F64 || t.cls == C_F32)
        {
            if (nsse < 8) { kind[i] = 1; word_at[i] = 64 + 8 * nsse++; }
            else { kind[i] = 2; word_at[i] = stack; stack += 8; }
        }
        else if (nint < 6) { kind[i] = 0; word_at[i] = 16 + 8 * nint++; }
        else { kind[i] = 2; word_at[i] = stack; stack += 8; }
    }
    int ret_tmp = 0;
    if (sret && !ret_mem) { tmp += (sig.ret.size + 15) & ~15; ret_tmp = tmp; }
    int area = ((tmp + 15) & ~15) - 8; // rsp: 16 aligned after push rbp, push rbx, sub area

    x_push(cg, RBP); o_mov_rr(cg, RBP, RSP); x_push(cg, RBX);
    o_alu_ri(cg, EXT_SUB, RSP, area);
    for (int k = 0; k < 6; k++) o_store(cg, 8, g_sysv_int_regs[k], M(RBP, -16 - 8 * k));
    for (int k = 0; k < 8; k++) o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, k, M(RBP, -64 - 8 * k));

    for (int i = 0; i < n; i++) // the arguments as words, pushed left to right
    {
        const c_type_t & t = sig.args[i];
        mem_t m = kind[i] == 2 ? M(RBP, word_at[i]) : M(RBP, -word_at[i]);
        if (t.cls == C_STRUCT)
        {
            if (kind[i] == 3) // gather its eightbytes from the spilled registers
                for (int k = 0, ri = first[i] & 255, rx = first[i] >> 8; k * 8 < t.size; k++)
                {
                    o_load(cg, 8, RAX, (t.sse >> k & 1) ? M(RBP, -64 - 8 * rx++) : M(RBP, -16 - 8 * ri++));
                    o_store(cg, 8, RAX, M(RBP, -word_at[i] + 8 * k));
                }
            o_lea(cg, RAX, m);
        }
        else if (t.cls == C_F32) { o_load_f32(cg, XMM0, m); o_movq_rx(cg, RAX, XMM0); }
        else if (t.cls == C_F64) o_load(cg, 8, RAX, m);
        else o_load(cg, t.size, RAX, m, t.is_signed); // C leaves the bits above a small argument undefined
        x_push_rax(cg);
    }
    if (sret) { if (ret_mem) o_load(cg, 8, RAX, M(RBP, -16)); else o_lea(cg, RAX, M(RBP, -ret_tmp)); x_push_rax(cg); }
    cc_call_func(cg, func);

    const c_type_t & r = sig.ret;
    if (r.cls == C_F64) o_movq_xr(cg, XMM0, RAX);
    else if (r.cls == C_F32) { o_movq_xr(cg, XMM0, RAX); o_sse_rr(cg, PFX_F2, OP2_CVTSS2SD, XMM0, XMM0); }
    else if (sret && !ret_mem) // its eightbytes into rax rdx / xmm0 xmm1
    {
        int ints[2] = { RAX, RDX }, ni = 0, x = 0;
        o_mov_rr(cg, R11, RAX);
        for (int k = 0; k * 8 < r.size; k++)
        {
            if (r.sse >> k & 1) o_sse_rm(cg, PFX_F2, OP2_MOVSD_LOAD, x++, M(R11, 8 * k));
            else o_load(cg, 8, ints[ni++], M(R11, 8 * k));
        }
    }
    o_lea(cg, RSP, M(RBP, -8)); x_pop(cg, RBX); x_pop(cg, RBP);
    B(OP_RET);
    free(word_at); free(kind); free(first);
}

static void gen_c_entry_ms(codegen_t & cg, const c_sig_t & sig, int func)
{
    int n = sig.args.count;
    bool sret = sig.ret.cls == C_STRUCT, ret_ref = sret && !ms_by_value(sig.ret);
    int hidden = ret_ref ? 1 : 0;
    // frame: [rbp-8] rbx, [rbp-16] rsi, [rbp-24] rdi, [rbp-48] xmm6, [rbp-64] xmm7, [rbp-80] a struct result
    // the arguments: slot k at [rbp + 16 + 8k] (the first four spilled to their home slots)
    x_push(cg, RBP); o_mov_rr(cg, RBP, RSP);
    x_push(cg, RBX); x_push(cg, RSI); x_push(cg, RDI);
    o_alu_ri(cg, EXT_SUB, RSP, 72);                              // rsp 16 aligned
    o_sse_rm(cg, 0, OP2_MOVUPS_STORE, XMM0 + 6, M(RBP, -48));
    o_sse_rm(cg, 0, OP2_MOVUPS_STORE, XMM0 + 7, M(RBP, -64));
    for (int k = 0; k < 4; k++)
    {
        int i = k - hidden;
        bool fl = i >= 0 && i < n && (sig.args[i].cls == C_F64 || sig.args[i].cls == C_F32);
        if (fl) o_sse_rm(cg, PFX_F2, OP2_MOVSD_STORE, k, M(RBP, 16 + 8 * k));
        else o_store(cg, 8, g_ms_int_regs[k], M(RBP, 16 + 8 * k));
    }
    for (int i = 0; i < n; i++)
    {
        const c_type_t & t = sig.args[i];
        mem_t m = M(RBP, 16 + 8 * (i + hidden));
        if (t.cls == C_STRUCT) { if (ms_by_value(t)) o_lea(cg, RAX, m); else o_load(cg, 8, RAX, m); }
        else if (t.cls == C_F32) { o_load_f32(cg, XMM0, m); o_movq_rx(cg, RAX, XMM0); }
        else if (t.cls == C_F64) o_load(cg, 8, RAX, m);
        else o_load(cg, t.size, RAX, m, t.is_signed);
        x_push_rax(cg);
    }
    if (sret) { if (ret_ref) o_load(cg, 8, RAX, M(RBP, 16)); else o_lea(cg, RAX, M(RBP, -80)); x_push_rax(cg); }
    cc_call_func(cg, func);

    const c_type_t & r = sig.ret;
    if (r.cls == C_F64) o_movq_xr(cg, XMM0, RAX);
    else if (r.cls == C_F32) { o_movq_xr(cg, XMM0, RAX); o_sse_rr(cg, PFX_F2, OP2_CVTSS2SD, XMM0, XMM0); }
    else if (sret && !ret_ref) o_load(cg, r.size, RAX, M(RAX, 0)); // its bytes in rax
    o_sse_rm(cg, 0, OP2_MOVUPS_LOAD, XMM0 + 6, M(RBP, -48));
    o_sse_rm(cg, 0, OP2_MOVUPS_LOAD, XMM0 + 7, M(RBP, -64));
    o_lea(cg, RSP, M(RBP, -24)); x_pop(cg, RDI); x_pop(cg, RSI); x_pop(cg, RBX); x_pop(cg, RBP);
    B(OP_RET);
}

// every C entry, after the functions: cg.entry_offsets[k] is entry k's code
static void gen_c_entries(codegen_t & cg)
{
    ir_t * ir = cg.ir;
    cg.entry_offsets = allocate<int>(g_arena, ir->c_entries.count + 1);
    for (int k = 0; k < ir->c_entries.count; k++)
    {
        while (cg.code.count % 16) b1(cg, 0xCC);
        cg.entry_offsets[k] = cg.code.count;
        const c_sig_t & sig = ir->c_sigs[ir->c_entries[k].sig];
        if (cg.windows) gen_c_entry_ms(cg, sig, ir->c_entries[k].func);
        else gen_c_entry_sysv(cg, sig, ir->c_entries[k].func);
    }
}
