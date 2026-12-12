#pragma once

// ============================================================================
//  compile_linux.hpp
//
//  ir -> x86-64 machine code -> statically linked ELF64 executable.
//
//  There is no assembler and no linker underneath: instructions are encoded
//  byte by byte and the ELF file is laid out by hand. The result runs on any
//  x86-64 linux with zero runtime dependencies (not even libc - the standard
//  library speaks to the kernel through `syscall`).
//
//  Layout:
//      0x400000  ELF header + program headers      (R X segment)
//      0x401000  code: _start, then every function
//      next page string data                        (R W segment)
//      after     bss (globals, zero initialized)
//
//  Calling convention (internal, deliberately simple):
//      - arguments are pushed left to right; the callee sees the last one at
//        [rbp+16]. the caller cleans up.
//      - every value is one 64-bit slot. structs are passed/returned via
//        pointers (by-value copies are made by the caller / sret).
//      - return value in rax. floats travel as raw bits in rax.
// ============================================================================

#include "ir.hpp"
#include "x64.hpp"
#include "link.hpp"

#ifdef __linux__
#include <sys/stat.h>
#endif

static void compile_to_elf(ir_t * ir, const char * out_path);

// ============================================================================
// byte buffer + fixups
// ============================================================================

struct fixup_t
{
    enum kind_t
    {
        FUNC_REL32, FUNC_ABS64, DATA_ABS64, BSS_ABS64, LABEL_REL32,
        SHIM_REL32,   // windows only: call into the syscall translation shim
        IMPORT_ABS64, // windows only: address of an IAT slot (kernel32 import)
        RT_TABLE_ABS64,  // address of the embedded function table (stack traces)
        RT_CRASH_ABS64,  // address of the crash signal trampoline
        RT_SIGRET_ABS64, // address of the sigreturn trampoline
        DATA_REL32,      // rip relative data reference (disp32 ends the instruction)
        RT_THREAD_ABS64, // windows only: address of the thread entry trampoline
        C_ENTRY_ABS64,   // address of C entry ir->c_entries[target] (a callback)
        C_INIT_REL32,    // linux: the linked C code's constructor runner (link.hpp)
        C_IMPORT_ABS64,  // address of the slot holding C function ir->c_imports[target]
                         //   (linux: its GOT entry; windows: its IAT entry)
    } kind;
    int     pos;    // where in the code buffer to patch
    int64_t target; // function index / data offset / bss offset / label id
};

struct codegen_t
{
    ir_t *          ir;
    list_t<uint8_t> code;
    list_t<fixup_t> fixups;
    int *           func_offsets;  // code offset of each function
    int *           label_offsets; // reused per function
    bool            windows;       // target: linux syscalls vs kernel32 shim
    int             crash_entry_offset;  // signal trampoline (-1 if absent)
    int             sigreturn_offset;    // rt_sigreturn trampoline (-1 if absent)
    int             thread_entry_offset; // windows: CreateThread's start routine
    list_t<int64_t> const_bits;          // float constant pool: value bits ...
    list_t<int>     const_offs;          // ... and their offsets in ir->data
    list_t<int>     inl_start;           // inlined bodies: code range ...
    list_t<int>     inl_end;
    list_t<int>     inl_func;            // ... and which function (innermost first)
    bool *          regcall;             // optimized: functions taking arguments in registers
    bool *          import_live;         // per ir->c_imports: bound (a weak one may not be)
    int *           entry_offsets;       // per ir->c_entries: its code
};

#define NO_REG         (-1)
// a memory operand: [base + idx * scale + disp]; base / idx may be NO_REG
struct mem_t
{
    int     base;
    int     idx;
    int     scale;
    int32_t disp;
};

static mem_t M(int base, int32_t disp) { mem_t m = { base, NO_REG, 1, disp }; return m; }

static void b1(codegen_t & cg, uint8_t v) { push(cg.code, v); }
static void b4(codegen_t & cg, uint32_t v) { for (int i = 0; i < 4; i++) b1(cg, (uint8_t)(v >> (i * 8))); }
static void b8(codegen_t & cg, uint64_t v) { for (int i = 0; i < 8; i++) b1(cg, (uint8_t)(v >> (i * 8))); }
static void bytes(codegen_t & cg, const char * hex_free_bytes, int n)
{
    for (int i = 0; i < n; i++) b1(cg, (uint8_t)hex_free_bytes[i]);
}
#define B(...) do { const uint8_t tmp_[] = { __VA_ARGS__ }; \
                    for (size_t i_ = 0; i_ < sizeof(tmp_); i_++) b1(cg, tmp_[i_]); } while (0)

static void patch32(codegen_t & cg, int pos, uint32_t v)
{
    for (int i = 0; i < 4; i++) cg.code[pos + i] = (uint8_t)(v >> (i * 8));
}

static void add_fixup(codegen_t & cg, fixup_t::kind_t kind, int64_t target)
{
    fixup_t f = { kind, cg.code.count, target };
    push(cg.fixups, f);
}

// ============================================================================
// instruction helpers (only what the ir needs)
// ============================================================================

// push / pop any general register (r8..r15 need REX.B)
static void x_push(codegen_t & cg, int r) { if (r >= R8) b1(cg, REX_B); b1(cg, (uint8_t)(OP_PUSH + LO3(r))); }
static void x_pop(codegen_t & cg, int r)  { if (r >= R8) b1(cg, REX_B); b1(cg, (uint8_t)(OP_POP + LO3(r))); }

static void x_push_rax(codegen_t & cg) { x_push(cg, RAX); }
static void x_push_rcx(codegen_t & cg) { x_push(cg, RCX); }
static void x_pop_rax(codegen_t & cg)  { x_pop(cg, RAX); }
static void x_pop_rcx(codegen_t & cg)  { x_pop(cg, RCX); }
static void x_pop_rdx(codegen_t & cg)  { x_pop(cg, RDX); }
static void x_pop_rsi(codegen_t & cg)  { x_pop(cg, RSI); }
static void x_pop_rdi(codegen_t & cg)  { x_pop(cg, RDI); }

// mov r32, imm32 (zero extends into the full register)
static void x_mov_r32_imm(codegen_t & cg, int r, uint32_t v)
{
    if (r >= R8) b1(cg, REX_B);
    b1(cg, (uint8_t)(OP_MOV_IMM + LO3(r)));
    b4(cg, v);
}

static void x_mov_rax_imm64(codegen_t & cg, uint64_t v) { B(REX_W, OP_MOV_IMM + RAX); b8(cg, v); }
static void x_mov_rcx_imm64(codegen_t & cg, uint64_t v) { B(REX_W, OP_MOV_IMM + RCX); b8(cg, v); }

static void x_lea_rax_rbp(codegen_t & cg, int32_t disp)
{
    B(REX_W, OP_LEA, MODRM(MOD_DISP32, RAX, RBP)); // lea rax, [rbp + disp32]
    b4(cg, (uint32_t)disp);
}

static void x_test_rax(codegen_t & cg)      { B(REX_W, OP_TEST, MODRM_RR(RAX, RAX)); }
static void x_movzx_eax_al(codegen_t & cg)  { B(OP_ESC, OP2_MOVZX8, MODRM_RR(RAX, RAX)); }
static void x_setcc_al(codegen_t & cg, int cc) { B(OP_ESC, (uint8_t)(OP2_SETCC + cc), MODRM_RR(0, RAX)); }

static void x_add_rsp(codegen_t & cg, int32_t n) { B(REX_W, OP_GRP1_IMM32, MODRM_RR(EXT_ADD, RSP)); b4(cg, (uint32_t)n); }
static void x_sub_rsp(codegen_t & cg, int32_t n) { B(REX_W, OP_GRP1_IMM32, MODRM_RR(EXT_SUB, RSP)); b4(cg, (uint32_t)n); }

// windows emitters, defined in compile_windows.hpp
static void w_stack_probe(codegen_t & cg, int frame);
static void gen_call_c(codegen_t & cg, ir_ins_t & ins);
static void gen_c_entries(codegen_t & cg);
static void o_load(codegen_t & cg, int size, int dst, mem_t m, bool sign = false);
static void o_store(codegen_t & cg, int size, int src, mem_t m);
static void gen_simd(codegen_t & cg, int op, int64_t b, mem_t d, mem_t mx, mem_t my, int x0, int x1);
static void o_sext(codegen_t & cg, int bits, int r);
static void o_load_f32(codegen_t & cg, int x, mem_t m);
static void o_store_f32(codegen_t & cg, int tmp, int x, mem_t m);
static void o_round_f32(codegen_t & cg, int xd, int xs);

// sub rsp, frame - on windows a frame of a page or more is probed page by page
static void x_alloc_frame(codegen_t & cg, int frame)
{
    if (cg.windows && frame >= 4096) w_stack_probe(cg, frame);
    else if (frame >= 128) x_sub_rsp(cg, frame);
    else if (frame) B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_SUB, RSP), (uint8_t)frame); // sub rsp, imm8
}

static void x_prologue(codegen_t & cg, int frame)
{
    x_push(cg, RBP);                             // push rbp
    B(REX_W, OP_MOV_STORE, MODRM_RR(RSP, RBP));  // mov rbp, rsp
    x_alloc_frame(cg, frame);
}

static void x_epilogue(codegen_t & cg)
{
    B(REX_W, OP_MOV_STORE, MODRM_RR(RBP, RSP));  // mov rsp, rbp
    x_pop(cg, RBP);                              // pop rbp
    B(OP_RET);                                   // ret
}

// float helpers: a in rax, b in rcx -> result bits in rax
static void x_movq_xmm0_rax(codegen_t & cg) { B(PFX_66, REX_W, OP_ESC, OP2_MOVQ_X_R, MODRM_RR(XMM0, RAX)); }
static void x_movq_xmm1_rcx(codegen_t & cg) { B(PFX_66, REX_W, OP_ESC, OP2_MOVQ_X_R, MODRM_RR(XMM1, RCX)); }
static void x_movq_rax_xmm0(codegen_t & cg) { B(PFX_66, REX_W, OP_ESC, OP2_MOVQ_R_X, MODRM_RR(XMM0, RAX)); }

// ============================================================================
// per-instruction code generation
// ============================================================================

static void gen_int_binop(codegen_t & cg, ir_op_t op)
{
    x_pop_rcx(cg); // b
    x_pop_rax(cg); // a
    switch (op)
    {
        case IR_ADD:  B(REX_W, OP_ADD, MODRM_RR(RCX, RAX)); break;           // add rax, rcx
        case IR_SUB:  B(REX_W, OP_SUB, MODRM_RR(RCX, RAX)); break;           // sub rax, rcx
        case IR_MUL:  B(REX_W, OP_ESC, OP2_IMUL, MODRM_RR(RAX, RCX)); break; // imul rax, rcx
        case IR_AND:  B(REX_W, OP_AND, MODRM_RR(RCX, RAX)); break;
        case IR_OR:   B(REX_W, OP_OR,  MODRM_RR(RCX, RAX)); break;
        case IR_XOR:  B(REX_W, OP_XOR, MODRM_RR(RCX, RAX)); break;
        case IR_SHL:  B(REX_W, OP_GRP2_CL, MODRM_RR(EXT_SHL, RAX)); break;  // shl rax, cl
        case IR_SHR:  B(REX_W, OP_GRP2_CL, MODRM_RR(EXT_SHR, RAX)); break;
        case IR_SAR:  B(REX_W, OP_GRP2_CL, MODRM_RR(EXT_SAR, RAX)); break;
        case IR_ROR64: B(REX_W, OP_GRP2_CL, MODRM_RR(EXT_ROR, RAX)); break; // ror rax, cl
        case IR_ROR32: B(OP_GRP2_CL, MODRM_RR(EXT_ROR, RAX), OP_MOV_STORE, MODRM_RR(RAX, RAX)); break; // ror eax, cl; mov eax, eax
        case IR_DIV:  B(REX_W, OP_CQO,                                       // cqo
                        REX_W, OP_GRP3, MODRM_RR(EXT_IDIV, RCX)); break;     // idiv rcx
        case IR_MOD:  B(REX_W, OP_CQO,
                        REX_W, OP_GRP3, MODRM_RR(EXT_IDIV, RCX),
                        REX_W, OP_MOV_STORE, MODRM_RR(RDX, RAX)); break;     // mov rax, rdx
        case IR_UDIV: B(OP_XOR, MODRM_RR(RDX, RDX),                          // xor edx, edx
                        REX_W, OP_GRP3, MODRM_RR(EXT_DIV, RCX)); break;      // div rcx
        case IR_UMOD: B(OP_XOR, MODRM_RR(RDX, RDX),
                        REX_W, OP_GRP3, MODRM_RR(EXT_DIV, RCX),
                        REX_W, OP_MOV_STORE, MODRM_RR(RDX, RAX)); break;
        default: break;
    }
    x_push_rax(cg);
}

static void gen_int_compare(codegen_t & cg, ir_op_t op)
{
    x_pop_rcx(cg);
    x_pop_rax(cg);
    B(REX_W, OP_CMP, MODRM_RR(RCX, RAX)); // cmp rax, rcx
    int cc = 0;
    switch (op)
    {
        case IR_EQ:  cc = CC_E; break; case IR_NE:  cc = CC_NE; break;
        case IR_LT:  cc = CC_L; break; case IR_LE:  cc = CC_LE; break;
        case IR_GT:  cc = CC_G; break; case IR_GE:  cc = CC_GE; break;
        case IR_ULT: cc = CC_B; break; case IR_ULE: cc = CC_BE; break;
        case IR_UGT: cc = CC_A; break; case IR_UGE: cc = CC_AE; break;
        default: break;
    }
    x_setcc_al(cg, cc);
    x_movzx_eax_al(cg);
    x_push_rax(cg);
}

static void gen_float_op(codegen_t & cg, ir_op_t op)
{
    x_pop_rcx(cg); // b
    x_pop_rax(cg); // a
    x_movq_xmm0_rax(cg);
    x_movq_xmm1_rcx(cg);
    switch (op)
    {
        case IR_FADD: B(PFX_F2, OP_ESC, OP2_ADDSD, MODRM_RR(XMM0, XMM1)); x_movq_rax_xmm0(cg); break;
        case IR_FSUB: B(PFX_F2, OP_ESC, OP2_SUBSD, MODRM_RR(XMM0, XMM1)); x_movq_rax_xmm0(cg); break;
        case IR_FMUL: B(PFX_F2, OP_ESC, OP2_MULSD, MODRM_RR(XMM0, XMM1)); x_movq_rax_xmm0(cg); break;
        case IR_FDIV: B(PFX_F2, OP_ESC, OP2_DIVSD, MODRM_RR(XMM0, XMM1)); x_movq_rax_xmm0(cg); break;

        // eq/ne via cmpsd (gets NaN semantics right: NaN != x is true)
        case IR_FEQ:  B(PFX_F2, OP_ESC, OP2_CMPSD, MODRM_RR(XMM0, XMM1), CMPSD_EQ); x_movq_rax_xmm0(cg);
                      B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_AND, RAX), 1); break; // and rax, 1
        case IR_FNE:  B(PFX_F2, OP_ESC, OP2_CMPSD, MODRM_RR(XMM0, XMM1), CMPSD_NEQ); x_movq_rax_xmm0(cg);
                      B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_AND, RAX), 1); break;

        // ordered compares via ucomisd + above/above-equal (NaN -> false)
        case IR_FGT:  B(PFX_66, OP_ESC, OP2_UCOMISD, MODRM_RR(XMM0, XMM1)); x_setcc_al(cg, CC_A);  x_movzx_eax_al(cg); break; // ucomisd xmm0,xmm1; seta
        case IR_FGE:  B(PFX_66, OP_ESC, OP2_UCOMISD, MODRM_RR(XMM0, XMM1)); x_setcc_al(cg, CC_AE); x_movzx_eax_al(cg); break; // setae
        case IR_FLT:  B(PFX_66, OP_ESC, OP2_UCOMISD, MODRM_RR(XMM1, XMM0)); x_setcc_al(cg, CC_A);  x_movzx_eax_al(cg); break; // ucomisd xmm1,xmm0
        case IR_FLE:  B(PFX_66, OP_ESC, OP2_UCOMISD, MODRM_RR(XMM1, XMM0)); x_setcc_al(cg, CC_AE); x_movzx_eax_al(cg); break;
        default: break;
    }
    x_push_rax(cg);
}

// spawn a thread: pops [arg, fn, ctid, stack_top, flags] (pushed in the
// opposite order), pushes the child tid. the child runs fn(arg) on the new
// stack and exits via SYS_exit (which, under CLONE_THREAD, ends only itself).
// r = this thread's thread_local block. linux: the thread pointer fs:[0]
// points at itself, and the block is the tls_size bytes below it (glibc's
// layout for the program's PT_TLS, and the one _start / spawn build without
// libc): the caller subtracts tls_size. windows: the loader's block for the
// image, TEB.ThreadLocalStoragePointer[_tls_index] (r11 is clobbered)
static void x_tls_base(codegen_t & cg, int r)
{
    uint8_t rex = (uint8_t)(REX_W | (r >= 8 ? REX_R : 0));
    if (!cg.windows) { B(0x64, rex, OP_MOV_LOAD, MODRM(MOD_IND, r, RSP), 0x25, 0, 0, 0, 0); return; }  // mov r, fs:[0]
    B(0x65, rex, OP_MOV_LOAD, MODRM(MOD_IND, r, RSP), 0x25, 0x58, 0, 0, 0);    // mov r, gs:[0x58]
    B(REX_W | REX_B, OP_MOV_IMM + LO3(R11));                                  // mov r11, &_tls_index
    add_fixup(cg, fixup_t::BSS_ABS64, cg.ir->tls_area + cg.ir->tls_size);
    b8(cg, 0);
    B(REX_R | REX_B, OP_MOV_LOAD, MODRM(MOD_IND, R11, R11));                  // mov r11d, [r11]
    uint8_t rx = (uint8_t)(REX_W | REX_X | (r >= 8 ? REX_R | REX_B : 0));
    uint8_t sib = (uint8_t)((3 << 6) | (LO3(R11) << 3) | LO3(r));             // [r + r11*8]
    if (LO3(r) == RBP) B(rx, OP_MOV_LOAD, MODRM(MOD_DISP8, r, RSP), sib, 0);
    else               B(rx, OP_MOV_LOAD, MODRM(MOD_IND, r, RSP), sib);
}

static void gen_clone(codegen_t & cg)
{
    if (cg.windows) // threads are linux-only: report failure (-1) cleanly
    {
        x_add_rsp(cg, 40);                                // drop the 5 arguments
        B(REX_W, OP_MOV_IMM32, MODRM_RR(0, RAX));         // mov rax, -1
        b4(cg, (uint32_t)-1);
        x_push_rax(cg);
        return;
    }
    x_pop_rcx(cg); // arg
    x_pop_rax(cg); // fn
    x_pop_rdx(cg); // ctid pointer
    x_pop_rsi(cg); // stack top
    x_pop_rdi(cg); // flags

    B(REX_W, OP_MOV_STORE, MODRM(MOD_DISP8, RAX, RSI), (uint8_t)-8);  // mov [rsi-8], rax    (fn)
    B(REX_W, OP_MOV_STORE, MODRM(MOD_DISP8, RCX, RSI), (uint8_t)-16); // mov [rsi-16], rcx   (arg)
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_SUB, RSI), 16);       // sub rsi, 16
    B(REX_W | REX_B, OP_MOV_STORE, MODRM_RR(RDX, R10));       // mov r10, rdx  (child_tid, cleared on exit)
    B(OP_XOR, MODRM_RR(RDX, RDX));                            // xor edx, edx  (parent_tid: unused)
    // tls (used with CLONE_SETTLS): the thread pointer, tls_size bytes above the
    // stack top: spawn puts the thread's block there (see __tls_size)
    B(REX_W | REX_R, OP_LEA, MODRM(MOD_DISP32, R8, RSI));     // lea r8, [rsi + tls_size + 16]
    b4(cg, (uint32_t)(cg.ir->tls_size + 16));
    x_mov_r32_imm(cg, RAX, SYS_CLONE);                        // mov eax, SYS_clone
    B(OP_ESC, OP2_SYSCALL);                                   // syscall

    x_test_rax(cg);                                           // test rax, rax
    int jnz_pos = cg.code.count;
    B(OP_JCC8 + CC_NE, 0x00);                                 // jnz parent (patched)

    // ---- child: stack is [arg][fn], call fn(arg) with our convention ----
    B(REX_W, OP_MOV_LOAD, MODRM(MOD_DISP8, RAX, RSP), SIB_RSP, 8); // mov rax, [rsp+8]  (fn)
    B(OP_GRP5, MODRM_RR(EXT_CALL, RAX));                      // call rax  ([rbp+16] = arg inside)
    x_mov_r32_imm(cg, RAX, SYS_EXIT);                         // mov eax, SYS_exit (thread only)
    B(OP_XOR, MODRM_RR(RDI, RDI));                            // xor edi, edi
    B(OP_ESC, OP2_SYSCALL);                                   // syscall

    cg.code[jnz_pos + 1] = (uint8_t)(cg.code.count - (jnz_pos + 2));
    x_push_rax(cg); // parent: tid
}

static void gen_syscall(codegen_t & cg, int nargs)
{
    // args land in the same registers on both targets; on windows a shim
    // function (see compile_windows.hpp) translates the linux syscall numbers
    // into kernel32 calls, so the standard library is target independent.
    // stack (top first): last arg ... first arg (the syscall number)
    // registers in linux syscall order, popped in reverse push order:
    static const int regs[7] = { RAX /* number */, RDI, RSI, RDX, R10, R8, R9 };
    for (int i = nargs - 1; i >= 0; i--)
        x_pop(cg, regs[i]);
    if (cg.windows)
    {
        B(OP_CALL_REL32);
        add_fixup(cg, fixup_t::SHIM_REL32, 0);
        b4(cg, 0);
    }
    else
    {
        B(OP_ESC, OP2_SYSCALL); // syscall
    }
    x_push_rax(cg);
}

static void gen_u2f(codegen_t & cg)
{
    x_pop_rax(cg);
    x_test_rax(cg);                                                  // test rax, rax
    int js_pos = cg.code.count;
    B(OP_JCC8 + CC_S, 0x00);                                         // js big (patched)
    B(PFX_F2, REX_W, OP_ESC, OP2_CVTSI2SD, MODRM_RR(XMM0, RAX));     // cvtsi2sd xmm0, rax
    int jmp_pos = cg.code.count;
    B(OP_JMP_REL8, 0x00);                                            // jmp done (patched)
    cg.code[js_pos + 1] = (uint8_t)(cg.code.count - (js_pos + 2));
    // big: halve with the low bit or-ed in, convert, double
    B(REX_W, OP_MOV_STORE, MODRM_RR(RAX, RCX));                      // mov rcx, rax
    B(REX_W, OP_GRP2_1, MODRM_RR(EXT_SHR, RAX));                     // shr rax, 1
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_AND, RCX), 1);               // and rcx, 1
    B(REX_W, OP_OR, MODRM_RR(RCX, RAX));                             // or rax, rcx
    B(PFX_F2, REX_W, OP_ESC, OP2_CVTSI2SD, MODRM_RR(XMM0, RAX));     // cvtsi2sd xmm0, rax
    B(PFX_F2, OP_ESC, OP2_ADDSD, MODRM_RR(XMM0, XMM0));              // addsd xmm0, xmm0
    cg.code[jmp_pos + 1] = (uint8_t)(cg.code.count - (jmp_pos + 2));
    x_movq_rax_xmm0(cg);
    x_push_rax(cg);
}

// jump through the table that follows this code: int32 entries, each the
// distance from its own end to its label. the index is in r11; rcx and rdx
// are clobbered (rax, the top of a canonical stack, is kept). both backends.
static void emit_jtable_dispatch(codegen_t & cg)
{
    B(REX_W, OP_LEA, 0x0D, 14, 0, 0, 0);  // lea rcx, [rip + 14]   (the table, after this code)
    B(REX_W | REX_X, OP_LEA, 0x4C, 0x99, 4); // lea rcx, [rcx + r11*4 + 4]   (the entry's end)
    B(REX_W, OP_MOVSXD, 0x51, 0xFC);      // movsxd rdx, dword [rcx - 4]
    B(REX_W, OP_ADD, MODRM_RR(RDX, RCX)); // add rcx, rdx
    B(OP_GRP5, MODRM_RR(EXT_JMP, RCX));   // jmp rcx
}

static void gen_ins(codegen_t & cg, ir_func_t * fn, ir_ins_t & ins,
                    list_t<fixup_t> & label_fixups)
{
    switch (ins.op)
    {
        case IR_NOP: case IR_INLINE_BEGIN: case IR_INLINE_END: break;

        case IR_PUSH_INT:
            x_mov_rax_imm64(cg, (uint64_t)ins.a);
            x_push_rax(cg);
            break;

        case IR_PUSH_STR:
            B(REX_W, OP_MOV_IMM + RAX);
            add_fixup(cg, fixup_t::DATA_ABS64, ins.a);
            b8(cg, 0);
            x_push_rax(cg);
            break;

        case IR_PUSH_FUNC: // a function value: its record, the 8 bytes before its code
            B(REX_W, OP_MOV_IMM + RAX);
            add_fixup(cg, fixup_t::FUNC_ABS64, ins.a);
            b8(cg, 0);
            B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_SUB, RAX), 8); // sub rax, 8
            x_push_rax(cg);
            break;

        case IR_LOCAL_ADDR:
            x_lea_rax_rbp(cg, (int32_t)ins.a);
            x_push_rax(cg);
            break;

        case IR_GLOBAL_ADDR:
            B(REX_W, OP_MOV_IMM + RAX);
            add_fixup(cg, fixup_t::BSS_ABS64, ins.a);
            b8(cg, 0);
            x_push_rax(cg);
            break;

        case IR_LOAD:
            x_pop_rax(cg);
            if (ins.b & LD_F32) { o_load_f32(cg, XMM0, M(RAX, 0)); x_movq_rax_xmm0(cg); }
            else o_load(cg, (int)ins.a, RAX, M(RAX, 0), (ins.b & LD_SIGNED) != 0);
            x_push_rax(cg);
            break;

        case IR_STORE:
            x_pop_rcx(cg); // address
            x_pop_rax(cg); // value
            if (ins.b & LD_F32) { x_movq_xmm0_rax(cg); o_store_f32(cg, XMM1, XMM0, M(RCX, 0)); }
            else o_store(cg, (int)ins.a, RAX, M(RCX, 0));
            x_push_rax(cg);
            break;

        case IR_SEXT:
            x_pop_rax(cg);
            o_sext(cg, (int)ins.a, RAX);
            x_push_rax(cg);
            break;

        case IR_F32:
            x_pop_rax(cg);
            x_movq_xmm0_rax(cg);
            o_round_f32(cg, XMM0, XMM0);
            x_movq_rax_xmm0(cg);
            x_push_rax(cg);
            break;

        case IR_COPY:
            x_pop_rdi(cg);                 // dst
            x_pop_rsi(cg);                 // src
            x_push(cg, RDI);               // push rdi (rep movsb advances it)
            x_mov_rcx_imm64(cg, (uint64_t)ins.a);
            B(PFX_REP, OP_MOVSB);          // rep movsb
            break;                         // dst stays pushed

        case IR_ZERO:
            x_pop_rdi(cg);
            x_push(cg, RDI);               // push rdi
            x_mov_rcx_imm64(cg, (uint64_t)ins.a);
            B(OP_XOR, MODRM_RR(RAX, RAX)); // xor eax, eax
            B(PFX_REP, OP_STOSB);          // rep stosb
            break;

        case IR_POP: x_pop_rax(cg); break;
        case IR_DUP: // mov rax, [rsp]
            B(REX_W, OP_MOV_LOAD, MODRM(MOD_IND, RAX, RSP), SIB_RSP);
            x_push_rax(cg);
            break;

        case IR_ADD: case IR_SUB: case IR_MUL: case IR_DIV: case IR_MOD:
        case IR_UDIV: case IR_UMOD: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_SHR: case IR_SAR: case IR_ROR32: case IR_ROR64:
            gen_int_binop(cg, ins.op);
            break;

        case IR_NEG:  x_pop_rax(cg); B(REX_W, OP_GRP3, MODRM_RR(EXT_NEG, RAX)); x_push_rax(cg); break;
        case IR_BNOT: x_pop_rax(cg); B(REX_W, OP_GRP3, MODRM_RR(EXT_NOT, RAX)); x_push_rax(cg); break;
        case IR_LNOT:
            x_pop_rax(cg);
            x_test_rax(cg);
            x_setcc_al(cg, CC_E); // sete
            x_movzx_eax_al(cg);
            x_push_rax(cg);
            break;

        case IR_EQ: case IR_NE: case IR_LT: case IR_LE: case IR_GT: case IR_GE:
        case IR_ULT: case IR_ULE: case IR_UGT: case IR_UGE:
            gen_int_compare(cg, ins.op);
            break;

        case IR_FADD: case IR_FSUB: case IR_FMUL: case IR_FDIV:
        case IR_FEQ: case IR_FNE: case IR_FLT: case IR_FLE: case IR_FGT: case IR_FGE:
            gen_float_op(cg, ins.op);
            break;

        case IR_FNEG:
            x_pop_rax(cg);
            x_mov_rcx_imm64(cg, 0x8000000000000000ull);
            B(REX_W, OP_XOR, MODRM_RR(RCX, RAX)); // xor rax, rcx
            x_push_rax(cg);
            break;

        case IR_I2F:
            x_pop_rax(cg);
            B(PFX_F2, REX_W, OP_ESC, OP2_CVTSI2SD, MODRM_RR(XMM0, RAX));  // cvtsi2sd xmm0, rax
            x_movq_rax_xmm0(cg);
            x_push_rax(cg);
            break;

        case IR_U2F: gen_u2f(cg); break;

        case IR_F2I:
            x_pop_rax(cg);
            x_movq_xmm0_rax(cg);
            B(PFX_F2, REX_W, OP_ESC, OP2_CVTTSD2SI, MODRM_RR(RAX, XMM0)); // cvttsd2si rax, xmm0
            x_push_rax(cg);
            break;

        case IR_LABEL:
            cg.label_offsets[ins.a] = cg.code.count;
            break;

        case IR_JMP:
        {
            B(OP_JMP_REL32);
            fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, ins.a };
            push(label_fixups, f);
            b4(cg, 0);
            break;
        }
        case IR_JTABLE:
            x_pop(cg, R11);
            emit_jtable_dispatch(cg);
            break;
        case IR_CASE:
        {
            fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, ins.a };
            push(label_fixups, f);
            b4(cg, 0);
            break;
        }
        case IR_JZ:
        case IR_JNZ:
        {
            x_pop_rax(cg);
            x_test_rax(cg);
            B(OP_ESC, (uint8_t)(OP2_JCC32 + (ins.op == IR_JZ ? CC_E : CC_NE)));
            fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, ins.a };
            push(label_fixups, f);
            b4(cg, 0);
            break;
        }

        case IR_CALL:
            B(OP_CALL_REL32);
            add_fixup(cg, fixup_t::FUNC_REL32, ins.a);
            b4(cg, 0);
            if (ins.b) x_add_rsp(cg, (int32_t)(ins.b * 8));
            x_push_rax(cg);
            break;

        case IR_CALL_PTR: // through a record: its first word is the code; the record goes in r11
            x_pop_rax(cg);
            B(REX_W | REX_B, OP_MOV_STORE, MODRM_RR(RAX, R11)); // mov r11, rax
            B(OP_GRP5, MODRM(MOD_IND, EXT_CALL, RAX));          // call [rax]
            if (ins.b) x_add_rsp(cg, (int32_t)(ins.b * 8));
            x_push_rax(cg);
            break;

        case IR_RET:
            x_pop_rax(cg);
            x_epilogue(cg);
            break;

        case IR_RET_VOID:
            B(OP_XOR, MODRM_RR(RAX, RAX)); // xor eax, eax
            x_epilogue(cg);
            break;

        case IR_SYSCALL: gen_syscall(cg, (int)ins.a); break;
        case IR_CLONE:   gen_clone(cg); break;

        case IR_PUSH_RT: // runtime anchor address, or 0 when this target lacks it
        {
            if (ins.a == 3) { x_push(cg, R11); break; } // a closure's record (r11 on entry)
            if (ins.a == 7)                              // this thread's thread_local block
            {
                x_tls_base(cg, RAX);
                if (!cg.windows) { B(REX_W, OP_GRP1_IMM32, MODRM_RR(EXT_SUB, RAX)); b4(cg, (uint32_t)cg.ir->tls_size); }
                x_push_rax(cg);
                break;
            }
            if (ins.a == 6) // a C entry (a callback's address)
            {
                B(REX_W, OP_MOV_IMM + RAX);
                add_fixup(cg, fixup_t::C_ENTRY_ABS64, ins.b);
                b8(cg, 0);
                x_push_rax(cg);
                break;
            }
            if (ins.a == 4) // a C function's address (0: a weak import this program doesn't bind)
            {
                if (!cg.import_live[ins.b]) { B(OP_XOR, MODRM_RR(RAX, RAX)); x_push_rax(cg); break; }
                B(REX_W, OP_MOV_IMM + RAX);
                add_fixup(cg, fixup_t::C_IMPORT_ABS64, ins.b);
                b8(cg, 0);
                B(REX_W, OP_MOV_LOAD, MODRM(MOD_IND, RAX, RAX)); // mov rax, [rax]
                x_push_rax(cg);
                break;
            }
            if (ins.a == 5)                                           // the windows thread entry
            {
                if (!cg.windows) { B(OP_XOR, MODRM_RR(RAX, RAX)); x_push_rax(cg); break; }
                B(REX_W, OP_MOV_IMM + RAX);
                add_fixup(cg, fixup_t::RT_THREAD_ABS64, 0);
                b8(cg, 0);
                x_push_rax(cg);
                break;
            }
            bool have = cg.windows // windows: the table, and the exception handler's entry
                ? ins.a == 0 || (ins.a == 1 && cg.ir->win_exception_index >= 0)
                : ins.a == 0 || cg.ir->crash_index >= 0;
            if (!have)
            {
                B(OP_XOR, MODRM_RR(RAX, RAX)); // xor eax, eax
                x_push_rax(cg);
                break;
            }
            static const fixup_t::kind_t kinds[3] =
                { fixup_t::RT_TABLE_ABS64, fixup_t::RT_CRASH_ABS64, fixup_t::RT_SIGRET_ABS64 };
            B(REX_W, OP_MOV_IMM + RAX);
            add_fixup(cg, kinds[ins.a], 0);
            b8(cg, 0);
            x_push_rax(cg);
            break;
        }

        case IR_XCHG:
            x_pop_rcx(cg);                                    // value
            x_pop_rax(cg);                                    // address
            B(REX_W, OP_XCHG, MODRM(MOD_IND, RCX, RAX));      // xchg [rax], rcx   (implicitly locked)
            x_push_rcx(cg);                                   // the old value
            break;

        case IR_ATOMIC:
            if (ins.a == ATOMIC_LOAD)                         // a plain load: x86 orders it (its
            {                                                 // stores are xchg); being an op of its own
                x_pop_rax(cg);                                //   keeps the optimizer from hoisting it
                B(REX_W, OP_MOV_LOAD, MODRM(MOD_IND, RAX, RAX)); // mov rax, [rax]
                x_push_rax(cg);
            }
            else if (ins.a == ATOMIC_ADD)
            {
                x_pop_rcx(cg);                                // value
                x_pop_rax(cg);                                // address
                B(0xF0, REX_W, OP_ESC, 0xC1, MODRM(MOD_IND, RCX, RAX)); // lock xadd [rax], rcx
                x_push_rcx(cg);                               // the old value
            }
            else
            {
                x_pop_rcx(cg);                                // desired
                x_pop_rax(cg);                                // expected (cmpxchg compares with rax)
                x_pop_rdx(cg);                                // address
                B(0xF0, REX_W, OP_ESC, 0xB1, MODRM(MOD_IND, RCX, RDX)); // lock cmpxchg [rdx], rcx
                x_push_rax(cg);                               // the old value
            }
            break;

        case IR_FSQRT:
            x_pop_rax(cg);
            x_movq_xmm0_rax(cg);
            if (ins.a == 1) // 0 for x <= 0: sqrt(max(0, x)), then the sign off (-0 gives +0)
            {
                B(OP_ESC, 0x57, MODRM_RR(XMM1, XMM1));               // xorps xmm1, xmm1
                B(PFX_F2, OP_ESC, OP2_MAXSD, MODRM_RR(XMM1, XMM0));  // maxsd xmm1, xmm0 (a nan stays)
                B(PFX_F2, OP_ESC, OP2_SQRTSD, MODRM_RR(XMM0, XMM1)); // sqrtsd xmm0, xmm1
                x_movq_rax_xmm0(cg);
                B(REX_W, OP_ESC, 0xBA, MODRM_RR(6, RAX), 63);        // btr rax, 63
                x_push_rax(cg);
                break;
            }
            B(PFX_F2, OP_ESC, OP2_SQRTSD, MODRM_RR(XMM0, XMM0)); // sqrtsd xmm0, xmm0
            x_movq_rax_xmm0(cg);
            x_push_rax(cg);
            break;

        case IR_SIMD:                      // [dst, x, y] -> dst
            x_pop_rcx(cg);
            x_pop_rax(cg);
            x_pop_rdx(cg);
            gen_simd(cg, (int)ins.a, ins.b, M(RDX, 0), M(RAX, 0), M(RCX, 0), XMM0, XMM1);
            x_push(cg, RDX);
            break;

        case IR_MEMCOPY:                   // [dst, src, n] -> dst
            x_pop_rcx(cg);                 // n
            x_pop_rsi(cg);                 // src
            x_pop_rdi(cg);                 // dst
            x_push(cg, RDI);               // the result: dst (rep movsb advances rdi)
            B(PFX_REP, OP_MOVSB);          // rep movsb
            break;

        case IR_MEMFILL:                   // [dst, byte, n] -> dst
            x_pop_rcx(cg);                 // n
            x_pop_rax(cg);                 // the byte, in al
            x_pop_rdi(cg);                 // dst
            x_push(cg, RDI);
            B(PFX_REP, OP_STOSB);          // rep stosb
            break;

        case IR_CALL_C: gen_call_c(cg, ins); break;
    }
}

// the optimizing generator (codegen_opt.hpp) is the default; -O0 selects the
// literal one below, which mirrors the IR stack on the machine stack.
static bool g_optimize = true;
static void gen_func_code_opt(codegen_t & cg, int index);

static void gen_func_code(codegen_t & cg, int index)
{
    // the function's record, right before its code: what its function values
    // point at (padded so the code starts 16 byte aligned)
    while ((cg.code.count + 8) % 16) b1(cg, 0xCC);
    add_fixup(cg, fixup_t::FUNC_ABS64, index);
    b8(cg, 0);
    if (g_optimize) { gen_func_code_opt(cg, index); return; }
    ir_func_t * fn = cg.ir->funcs[index];
    cg.func_offsets[index] = cg.code.count;

    // reset label table for this function
    for (int i = 0; i < fn->label_count; i++) cg.label_offsets[i] = -1;
    list_t<fixup_t> label_fixups = {};

    x_prologue(cg, fn->frame_size);
    for (int i = 0; i < fn->code.count; i++)
        gen_ins(cg, fn, fn->code[i], label_fixups);

    for (int i = 0; i < label_fixups.count; i++)
    {
        fixup_t & f = label_fixups[i];
        int target = cg.label_offsets[f.target];
        if (target < 0) fatal("internal: unresolved label L%lld in %s", (long long)f.target, fn->name);
        patch32(cg, f.pos, (uint32_t)(target - (f.pos + 4)));
    }
    free(label_fixups.items);
}

// ============================================================================
// _start and the elf container
// ============================================================================

// call C function ir->c_imports[i] (arguments already in registers, rsp aligned)
static void x_call_import(codegen_t & cg, int i)
{
    B(REX_W, OP_MOV_IMM + RAX);
    add_fixup(cg, fixup_t::C_IMPORT_ABS64, i);
    b8(cg, 0);                                                  // mov rax, &slot
    B(OP_GRP5, MODRM(MOD_IND, EXT_CALL, RAX));                  // call [rax]
}

// the program entry. a dynamic program (one using shared libraries) is
// entered by the system loader after it has loaded and started them, with rdx
// = its cleanup function: registered with libc, and the program ends through
// libc's exit, so C's buffered output is flushed and library destructors run.
static void gen_start(codegen_t & cg, int c_exit, int c_atexit, bool c_inits)
{
    ir_t * ir = cg.ir;
    if (c_atexit >= 0)
    {
        B(REX_W, OP_MOV_STORE, MODRM_RR(RDX, RDI));             // mov rdi, rdx
        B(OP_XOR, MODRM_RR(RSI, RSI));                          // xor esi, esi
        B(OP_XOR, MODRM_RR(RDX, RDX));                          // xor edx, edx
        x_call_import(cg, c_atexit);                            // __cxa_atexit(rtld_fini, 0, 0)
    }
    if (ir->tls_size && c_exit < 0) // no libc to set up thread_locals: the main thread's block is in bss
    {
        B(REX_W, OP_MOV_IMM + RSI);                             // mov rsi, &thread pointer
        add_fixup(cg, fixup_t::BSS_ABS64, ir->tls_area + ir->tls_size);
        b8(cg, 0);
        B(REX_W, OP_MOV_STORE, MODRM(MOD_IND, RSI, RSI));       // mov [rsi], rsi   (it points at itself)
        x_mov_r32_imm(cg, RDI, 0x1002);                         // ARCH_SET_FS
        x_mov_r32_imm(cg, RAX, 158);                            // arch_prctl
        B(OP_ESC, OP2_SYSCALL);
    }
    B(OP_XOR, MODRM_RR(RBP, RBP));                              // xor ebp, ebp
    B(REX_W, OP_MOV_LOAD, MODRM(MOD_IND, RAX, RSP), SIB_RSP);   // mov rax, [rsp]      (argc)
    B(REX_W, OP_LEA, MODRM(MOD_DISP8, RCX, RSP), SIB_RSP, 8);   // lea rcx, [rsp+8]    (argv)

    if (ir->argc_offset >= 0)
    {
        B(REX_W, OP_MOV_IMM + RDX);                             // mov rdx, imm64 (&__argc)
        add_fixup(cg, fixup_t::BSS_ABS64, ir->argc_offset);
        b8(cg, 0);
        B(REX_W, OP_MOV_STORE, MODRM(MOD_IND, RAX, RDX));       // mov [rdx], rax
    }
    if (ir->argv_offset >= 0)
    {
        B(REX_W, OP_MOV_IMM + RDX);
        add_fixup(cg, fixup_t::BSS_ABS64, ir->argv_offset);
        b8(cg, 0);
        B(REX_W, OP_MOV_STORE, MODRM(MOD_IND, RCX, RDX));       // mov [rdx], rcx
    }

    x_push(cg, RAX);                 // push rax (argc)
    x_push(cg, RCX);                 // push rcx (argv)   -> main(argc, argv)

    if (c_inits)                     // linked C code's constructors (.init_array) first
    {
        B(OP_CALL_REL32);
        add_fixup(cg, fixup_t::C_INIT_REL32, 0);
        b4(cg, 0);
    }

    B(OP_CALL_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->init_index);
    b4(cg, 0);                       // call __global_init

    if (ir->runtime_init_index >= 0)
    {
        B(OP_CALL_REL32);            // call __runtime_init (installs crash handler)
        add_fixup(cg, fixup_t::FUNC_REL32, ir->runtime_init_index);
        b4(cg, 0);
    }

    B(OP_CALL_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->main_index);
    b4(cg, 0);                       // call main

    x_add_rsp(cg, 16);
    if (ir->runtime_fini_index >= 0)
    {
        x_push(cg, RAX);             // keep main's result
        B(OP_CALL_REL32);            // call __runtime_fini (flushes buffered output)
        add_fixup(cg, fixup_t::FUNC_REL32, ir->runtime_fini_index);
        b4(cg, 0);
        x_pop(cg, RAX);
    }
    B(REX_W, OP_MOV_STORE, MODRM_RR(RAX, RDI)); // mov rdi, rax  (exit code = main's return)
    if (c_exit >= 0) { x_call_import(cg, c_exit); return; } // libc's exit(code): rsp is as on entry
    x_mov_r32_imm(cg, RAX, SYS_EXIT_GROUP);     // mov eax, SYS_exit_group (ends every thread)
    B(OP_ESC, OP2_SYSCALL);                     // syscall
}

// which C imports the program binds: every strong one; a weak one when the C
// runtime is there anyway (linux: in every dynamic program, the system's
// libraries are always there to bind; windows: from kernel32, in every program,
// or a dll the program imports from itself)
static bool * c_imports_live(ir_t * ir, bool windows)
{
    int n = ir->c_imports.count;
    bool * live = allocate<bool>(g_arena, n + 1);
    bool dynamic = false;
    for (int i = 0; i < n; i++)
        if (!ir->c_imports[i].weak) { live[i] = true; dynamic |= !c_is_static_lib(ir->c_imports[i].lib); }
    for (int i = 0; i < n; i++)
    {
        const c_import_t & w = ir->c_imports[i];
        if (!w.weak) continue;
        live[i] = windows ? str_eq(w.lib, "kernel32.dll") : dynamic;
        for (int j = 0; j < n && !live[i]; j++) live[i] = !ir->c_imports[j].weak && str_eq(ir->c_imports[j].lib, w.lib);
    }
    return live;
}

// ---- dynamic linking --------------------------------------------------------
// what the system loader (ld-linux) reads: the libraries to load, the symbols
// to look up, and where to write their addresses (one GOT slot per import,
// bound when the program starts). all of it lives in the data segment.

struct elf_dynamic_t
{
    list_t<uint8_t> bytes;    // the block, placed at `vaddr`
    uint64_t        vaddr;
    uint64_t        interp, interp_size, dynamic, dynamic_size;
    uint64_t *      slot;     // per c_import: its GOT slot's address (0: not bound)
};

static void put_u(list_t<uint8_t> & b, uint64_t v, int n) { for (int k = 0; k < n; k++) push(b, (uint8_t)(v >> (8 * k))); }

// "$ORIGIN/../lib": `to_dir` as seen from the executable's directory
static const char * origin_path(const char * out_path, const char * to_dir)
{
    char from[4096], to[4096];
    const char * slash = strrchr(out_path, '/');
    const char * od = slash ? str_dup(out_path, (int)(slash - out_path)) : ".";
#ifdef _WIN32
    (void)od; (void)from; (void)to;
    return to_dir; // not reached: only a linux host fills c_runpath (c_interop.hpp)
#else
    if (!realpath(*od ? od : "/", from) || !realpath(to_dir, to)) return to_dir;
#endif
    size_t common = 0;
    for (size_t i = 0; from[i] && from[i] == to[i]; i++)
        if (from[i + 1] == 0 ? (to[i + 1] == 0 || to[i + 1] == '/') : from[i + 1] == '/' && (to[i + 1] == '/' || to[i + 1] == 0)) common = i + 1;
    if (str_eq(from, "/")) common = 0;
    sb_t sb = {};
    sb_append(sb, "$ORIGIN");
    for (const char * c = from + common; *c; c++) if (*c == '/') sb_append(sb, "/..");
    sb_append(sb, to + common);
    return sb_finish(sb);
}

// copy: per c_import, where a data object the loader copies into the
// executable lives (0: a function, bound through its GOT slot)
static elf_dynamic_t build_elf_dynamic(ir_t * ir, bool * live, const uint64_t * copy, const uint64_t * copy_size,
                                       uint64_t vaddr, const char * out_path)
{
    elf_dynamic_t d = {};
    d.vaddr = vaddr;
    d.slot = allocate<uint64_t>(g_arena, ir->c_imports.count + 1);
    list_t<uint8_t> & b = d.bytes;
    const char * interp = "/lib64/ld-linux-x86-64.so.2"; // the x86-64 ABI's loader path

    // the string table: libraries, symbols, the run path
    sb_t str = {};
    sb_append_char(str, 0);
    list_t<int> needed = {};
    list_t<const char *> libs = {};
    int * name_at = allocate<int>(g_arena, ir->c_imports.count + 1);
    int nsym = 1; // symbol 0 is the null symbol
    int * sym_of = allocate<int>(g_arena, ir->c_imports.count + 1);
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        if (!live[i] || c_is_static_lib(ir->c_imports[i].lib)) continue;
        const c_import_t & c = ir->c_imports[i];
        bool seen = false;
        for (int k = 0; k < libs.count; k++) seen |= str_eq(libs[k], c.lib);
        if (!seen) { push(libs, c.lib); push(needed, str.len); sb_append(str, c.lib); sb_append_char(str, 0); }
        name_at[i] = str.len;
        sb_append(str, c.name); sb_append_char(str, 0);
        sym_of[i] = nsym++;
    }
    int runpath = 0;
    if (ir->c_runpath.count)
    {
        runpath = str.len;
        for (int k = 0; k < ir->c_runpath.count; k++)
        {
            if (k) sb_append_char(str, ':');
            sb_append(str, origin_path(out_path, ir->c_runpath[k]));
        }
        sb_append_char(str, 0);
    }

    // layout: interp, strings, symbols, hash, relocations, GOT, dynamic
    #define ALIGN8() while (b.count % 8) push(b, (uint8_t)0)
    d.interp = vaddr + (uint64_t)b.count; d.interp_size = strlen(interp) + 1;
    for (const char * c = interp; ; c++) { push(b, (uint8_t)*c); if (!*c) break; }
    uint64_t strtab = vaddr + (uint64_t)b.count;
    for (int i = 0; i < str.len; i++) push(b, (uint8_t)str.data[i]);
    ALIGN8();
    uint64_t symtab = vaddr + (uint64_t)b.count;
    put_u(b, 0, 24);                                     // the null symbol
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        if (!sym_of[i]) continue;
        put_u(b, (uint64_t)name_at[i], 4);               // st_name
        if (copy && copy[i]) // defined here: the loader copies the library's data to it, and binds everyone to it
        {
            push(b, (uint8_t)0x11); push(b, (uint8_t)0);  // global object
            put_u(b, 0xfff1, 2);                          // SHN_ABS
            put_u(b, copy[i], 8); put_u(b, copy_size[i], 8);
            continue;
        }
        push(b, (uint8_t)(ir->c_imports[i].weak ? 0x22 : 0x12)); // st_info: (weak|global) << 4 | func
        push(b, (uint8_t)0);                             // st_other
        put_u(b, 0, 2);                                  // st_shndx: undefined
        put_u(b, 0, 8); put_u(b, 0, 8);                  // st_value, st_size
    }
    uint64_t hash = vaddr + (uint64_t)b.count;           // one bucket: a chain through every symbol
    put_u(b, 1, 4); put_u(b, (uint64_t)nsym, 4);
    put_u(b, (uint64_t)(nsym - 1), 4);
    for (int k = 0; k < nsym; k++) put_u(b, (uint64_t)(k ? k - 1 : 0), 4);
    ALIGN8();
    uint64_t rela = vaddr + (uint64_t)b.count;
    int ncopies = 0;
    for (int i = 0; i < ir->c_imports.count; i++) ncopies += sym_of[i] && copy && copy[i] ? 1 : 0;
    uint64_t got = rela + 24 * (uint64_t)(nsym - 1 + ncopies);
    for (int i = 0, k = 0; i < ir->c_imports.count; i++)
    {
        if (!sym_of[i]) continue;
        d.slot[i] = got + 8 * (uint64_t)k++;
        put_u(b, d.slot[i], 8);                          // r_offset
        put_u(b, (uint64_t)sym_of[i] << 32 | 6, 8);      // r_info: R_X86_64_GLOB_DAT
        put_u(b, 0, 8);                                  // r_addend
    }
    int ncopy = 0;
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        if (!sym_of[i] || !copy || !copy[i]) continue;
        put_u(b, copy[i], 8);                            // r_offset: the copy
        put_u(b, (uint64_t)sym_of[i] << 32 | 5, 8);      // R_X86_64_COPY
        put_u(b, 0, 8);
        ncopy++;
    }
    put_u(b, 0, 8 * (nsym - 1));                         // the GOT
    d.dynamic = vaddr + (uint64_t)b.count;
    #define DYN(tag, val) do { put_u(b, (uint64_t)(tag), 8); put_u(b, (uint64_t)(val), 8); } while (0)
    for (int k = 0; k < needed.count; k++) DYN(1, needed[k]);   // DT_NEEDED
    if (runpath) DYN(29, runpath);                              // DT_RUNPATH
    DYN(4, hash);                                               // DT_HASH
    DYN(5, strtab); DYN(10, str.len);                           // DT_STRTAB, DT_STRSZ
    DYN(6, symtab); DYN(11, 24);                                // DT_SYMTAB, DT_SYMENT
    DYN(7, rela); DYN(8, 24 * (nsym - 1 + ncopy)); DYN(9, 24); // DT_RELA, DT_RELASZ, DT_RELAENT
    DYN(30, 8);                                                 // DT_FLAGS: DF_BIND_NOW
    DYN(0x6ffffffb, 1);                                         // DT_FLAGS_1: DF_1_NOW
    DYN(21, 0);                                                 // DT_DEBUG (the loader fills it)
    DYN(0, 0);                                                  // DT_NULL
    d.dynamic_size = vaddr + (uint64_t)b.count - d.dynamic;
    #undef DYN
    #undef ALIGN8
    free(str.data); free(needed.items); free(libs.items);
    return d;
}

// the kernel invokes signal handlers with the system v abi; this trampoline
// forwards (sig, ucontext) to std's __on_crash using our stack convention.
static void gen_crash_trampolines(codegen_t & cg)
{
    cg.crash_entry_offset = -1;
    cg.sigreturn_offset   = -1;
    if (cg.ir->crash_index < 0) return;

    cg.crash_entry_offset = cg.code.count;
    x_push(cg, RDI);                         // push rdi   (sig - first argument)
    x_push(cg, RDX);                         // push rdx   (ucontext*)
    B(OP_CALL_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, cg.ir->crash_index);
    b4(cg, 0);                               // call __on_crash
    x_mov_r32_imm(cg, RDI, 128 + 11);        // mov edi, 139   (if it ever returns: die as SIGSEGV)
    x_mov_r32_imm(cg, RAX, SYS_EXIT_GROUP);  // mov eax, SYS_exit_group
    B(OP_ESC, OP2_SYSCALL);

    cg.sigreturn_offset = cg.code.count;
    x_mov_r32_imm(cg, RAX, SYS_RT_SIGRETURN); // mov eax, SYS_rt_sigreturn
    B(OP_ESC, OP2_SYSCALL);
}

static void write_file_bytes(const char * path, list_t<uint8_t> & bytes_out)
{
    FILE * f = fopen(path, "wb");
    if (!f) fatal("cannot write output file '%s'", path);
    fwrite(bytes_out.items, 1, (size_t)bytes_out.count, f);
    fclose(f);
#ifdef __linux__
    chmod(path, 0755);
#endif
}

// the function table std's crash tracer reads (__func_table()), to be loaded
// at table_vaddr with the code at code_vaddr:
//   entry: { u64 start_vaddr, u64 end_vaddr, u64 name_vaddr }, zero terminated,
//   then the names. inlined bodies come first, innermost before outer, then
//   the functions: every entry containing an address is one frame, in
//   printing order. the last function ends at code offset funcs_end.
static list_t<uint8_t> build_func_table(codegen_t & cg, uint64_t code_vaddr, uint64_t table_vaddr, int funcs_end)
{
    ir_t * ir = cg.ir;
    list_t<uint8_t> table = {};
    uint64_t names_vaddr = table_vaddr + (uint64_t)(ir->funcs.count + cg.inl_func.count + 1) * 24;
    uint64_t * name_of = (uint64_t *)malloc(((size_t)ir->funcs.count + 1) * sizeof(uint64_t));
    uint64_t at = names_vaddr;
    for (int i = 0; i < ir->funcs.count; i++)
    {
        name_of[i] = at;
        at += strlen(ir->funcs[i]->name) + 1;
    }
    for (int i = 0; i < cg.inl_func.count; i++)
    {
        uint64_t start = code_vaddr + (uint64_t)cg.inl_start[i];
        uint64_t end   = code_vaddr + (uint64_t)cg.inl_end[i];
        uint64_t name  = name_of[cg.inl_func[i]];
        for (int k = 0; k < 8; k++) push(table, (uint8_t)(start >> (k * 8)));
        for (int k = 0; k < 8; k++) push(table, (uint8_t)(end >> (k * 8)));
        for (int k = 0; k < 8; k++) push(table, (uint8_t)(name >> (k * 8)));
    }
    for (int i = 0; i < ir->funcs.count; i++)
    {
        uint64_t start = code_vaddr + (uint64_t)cg.func_offsets[i];
        uint64_t end   = code_vaddr + (uint64_t)(i + 1 < ir->funcs.count ? cg.func_offsets[i + 1] : funcs_end);
        for (int k = 0; k < 8; k++) push(table, (uint8_t)(start >> (k * 8)));
        for (int k = 0; k < 8; k++) push(table, (uint8_t)(end >> (k * 8)));
        for (int k = 0; k < 8; k++) push(table, (uint8_t)(name_of[i] >> (k * 8)));
    }
    free(name_of);
    for (int k = 0; k < 24; k++) push(table, (uint8_t)0); // sentinel
    for (int i = 0; i < ir->funcs.count; i++)
    {
        const char * n = ir->funcs[i]->name;
        for (const char * c = n; ; c++) { push(table, (uint8_t)*c); if (!*c) break; }
    }
    return table;
}

static void compile_to_elf(ir_t * ir, const char * out_path)
{
    const uint64_t BASE       = 0x400000;
    const uint64_t CODE_VADDR = BASE + 0x1000;

    codegen_t cg = {};
    cg.ir = ir;
    cg.func_offsets  = allocate<int>(g_arena, ir->funcs.count);
    cg.label_offsets = allocate<int>(g_arena, ir->label_count ? ir->label_count : 1);

    // C object files and archives: read and resolved now (they may need
    // shared libraries: new imports), placed after the code is generated
    link_t L = {};
    link_load(L, ir);

    // a program using shared libraries is dynamic: the loader binds them, and
    // libc starts and ends it (see gen_start)
    cg.import_live = c_imports_live(ir, false);
    bool dynamic = false;
    for (int i = 0; i < ir->c_imports.count; i++) dynamic |= cg.import_live[i] && !c_is_static_lib(ir->c_imports[i].lib);
    int c_exit = -1, c_atexit = -1;
    if (dynamic)
    {
        c_exit   = c_import_index(ir, "libc.so.6", "exit", false);
        c_atexit = c_import_index(ir, "libc.so.6", "__cxa_atexit", false);
        cg.import_live = c_imports_live(ir, false);
    }

    // ---- code ----
    gen_start(cg, c_exit, c_atexit, L.inits.count > 0);
    for (int i = 0; i < ir->funcs.count; i++)
    {
        if (!ir->funcs[i]->is_defined)
            fatal("internal: function '%s' was declared but never generated", ir->funcs[i]->name);
        gen_func_code(cg, i);
    }
    gen_crash_trampolines(cg);
    gen_c_entries(cg);

    // ---- layout ----
    // code: ours, then the linked C code. data: strings, the function table,
    // linked C data, the dynamic linking block. bss: our globals, then C's
    int      funcs_end  = cg.code.count;
    link_layout(L, ir);
    int      ltext_off  = (cg.code.count + 15) & ~15;
    int      code_size  = ltext_off + L.text.count;
    uint64_t data_off   = (uint64_t)((0x1000 + code_size + 0xfff) & ~0xfff);
    uint64_t data_vaddr = BASE + data_off;

    // ---- the function table (for stack traces): appended after string data ----
    int table_off = (ir->data.len + 15) & ~15;
    list_t<uint8_t> table = build_func_table(cg, CODE_VADDR, data_vaddr + (uint64_t)table_off, funcs_end);
    int      ldata_off  = (table_off + table.count + 15) & ~15;
    int      data_size  = ldata_off + L.data.count;
    int      dyn_off    = (data_size + 15) & ~15;
    uint64_t * copy = allocate<uint64_t>(g_arena, ir->c_imports.count + 1);
    uint64_t * copy_size = allocate<uint64_t>(g_arena, ir->c_imports.count + 1);
    elf_dynamic_t dyn = {};
    if (dynamic) // (its size first: the bss comes after it)
    {
        for (int i = 0; i < L.syms.count; i++) if (L.syms[i].copy >= 0) copy[L.syms[i].import] = 1;
        dyn = build_elf_dynamic(ir, cg.import_live, copy, copy_size, data_vaddr + (uint64_t)dyn_off, out_path);
        data_size = dyn_off + dyn.bytes.count;
    }
    uint64_t bss_vaddr  = (data_vaddr + data_size + 15) & ~15ull;
    uint64_t globals    = (uint64_t)((ir->globals_size + 15) & ~15);
    uint64_t bss_size   = globals + L.bss;
    if (!bss_size) bss_size = 8;
    if (L.any)
    {
        link_place(L, CODE_VADDR + (uint64_t)ltext_off, data_vaddr + (uint64_t)ldata_off, bss_vaddr + globals);
        if (dynamic)
        {
            for (int i = 0; i < L.syms.count; i++)
                if (L.syms[i].copy >= 0)
                {
                    copy[L.syms[i].import] = L.bss_vaddr + (uint64_t)L.syms[i].copy;
                    copy_size[L.syms[i].import] = L.syms[i].size;
                }
            free(dyn.bytes.items);
            dyn = build_elf_dynamic(ir, cg.import_live, copy, copy_size, data_vaddr + (uint64_t)dyn_off, out_path);
        }
        link_relocate(L, ir, dyn.slot);
    }

    // ---- apply fixups ----
    for (int i = 0; i < cg.fixups.count; i++)
    {
        fixup_t & f = cg.fixups[i];
        switch (f.kind)
        {
            case fixup_t::FUNC_REL32:
            {
                int target = cg.func_offsets[f.target];
                patch32(cg, f.pos, (uint32_t)(target - (f.pos + 4)));
                break;
            }
            case fixup_t::FUNC_ABS64:
            {
                uint64_t addr = CODE_VADDR + (uint64_t)cg.func_offsets[f.target];
                for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
                break;
            }
            case fixup_t::DATA_ABS64:
            {
                uint64_t addr = data_vaddr + (uint64_t)f.target;
                for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
                break;
            }
            case fixup_t::BSS_ABS64:
            {
                uint64_t addr = bss_vaddr + (uint64_t)f.target;
                for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
                break;
            }
            case fixup_t::DATA_REL32:
            {
                uint64_t addr = data_vaddr + (uint64_t)f.target;
                patch32(cg, f.pos, (uint32_t)(addr - (CODE_VADDR + (uint64_t)f.pos + 4)));
                break;
            }
            case fixup_t::C_ENTRY_ABS64:
            {
                uint64_t addr = CODE_VADDR + (uint64_t)cg.entry_offsets[f.target];
                for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
                break;
            }
            case fixup_t::C_INIT_REL32:
                patch32(cg, f.pos, (uint32_t)(ltext_off + L.init_stub - (f.pos + 4)));
                break;
            case fixup_t::C_IMPORT_ABS64:
            {
                uint64_t addr = c_is_static_lib(ir->c_imports[f.target].lib) ? L.import_slot[f.target] : dyn.slot[f.target];
                for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
                break;
            }
            case fixup_t::RT_TABLE_ABS64:
            case fixup_t::RT_CRASH_ABS64:
            case fixup_t::RT_SIGRET_ABS64:
            {
                uint64_t addr = 0;
                if (f.kind == fixup_t::RT_TABLE_ABS64)
                    addr = data_vaddr + (uint64_t)table_off;
                else if (f.kind == fixup_t::RT_CRASH_ABS64 && cg.crash_entry_offset >= 0)
                    addr = CODE_VADDR + (uint64_t)cg.crash_entry_offset;
                else if (f.kind == fixup_t::RT_SIGRET_ABS64 && cg.sigreturn_offset >= 0)
                    addr = CODE_VADDR + (uint64_t)cg.sigreturn_offset;
                for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
                break;
            }
            default: break;
        }
    }

    // ---- assemble the elf file ----
    list_t<uint8_t> out = {};
    codegen_t wr = {}; // reuse the byte helpers on `out`
    wr.code = out;

    #define W1(v) push(wr.code, (uint8_t)(v))
    #define W2(v) do { uint16_t t = (uint16_t)(v); W1(t); W1(t >> 8); } while (0)
    #define W4(v) do { uint32_t t = (uint32_t)(v); for (int k_ = 0; k_ < 4; k_++) W1(t >> (k_ * 8)); } while (0)
    #define W8(v) do { uint64_t t = (uint64_t)(v); for (int k_ = 0; k_ < 8; k_++) W1(t >> (k_ * 8)); } while (0)

    const int ELFCLASS64 = 2, ELFDATA2LSB = 1, EV_CURRENT = 1, ELFOSABI_SYSV = 0;
    const int ET_EXEC = 2, EM_X86_64 = 0x3e;
    const int PT_LOAD = 1, PT_DYNAMIC = 2, PT_INTERP = 3, PF_X = 1, PF_W = 2, PF_R = 4;
    const uint32_t PT_GNU_STACK = 0x6474e551;
    const int PT_TLS = 7;
    int phnum = (dynamic ? 5 : 3) + (ir->tls_size ? 1 : 0);
    const int EHDR_SIZE = 64, PHDR_SIZE = 56;

    // elf header (64 bytes)
    W1(0x7f); W1('E'); W1('L'); W1('F');
    W1(ELFCLASS64); W1(ELFDATA2LSB); W1(EV_CURRENT); W1(ELFOSABI_SYSV);
    for (int i = 0; i < 8; i++) W1(0);     // padding
    W2(ET_EXEC);
    W2(EM_X86_64);
    W4(EV_CURRENT);                        // version
    W8(CODE_VADDR);                        // entry: _start
    W8(EHDR_SIZE);                         // phoff: right after this header
    W8(0);                                 // shoff (no sections)
    W4(0);                                 // flags
    W2(EHDR_SIZE); W2(PHDR_SIZE); W2(phnum); // ehsize, phentsize, phnum
    W2(0); W2(0); W2(0);                   // shentsize, shnum, shstrndx

    if (dynamic) // the loader to run: it must come before the loadable segments
    {
        W4(PT_INTERP); W4(PF_R);
        W8(data_off + (dyn.interp - data_vaddr)); W8(dyn.interp); W8(dyn.interp);
        W8(dyn.interp_size); W8(dyn.interp_size); W8(1);
    }

    // phdr 1: headers + code, R+X
    W4(PT_LOAD); W4(PF_R | PF_X);
    W8(0); W8(BASE); W8(BASE);             // offset, vaddr, paddr
    W8(0x1000 + (uint64_t)code_size);      // filesz
    W8(0x1000 + (uint64_t)code_size);      // memsz
    W8(0x1000);                            // align

    // phdr 2: data + bss, R+W
    W4(PT_LOAD); W4(PF_R | PF_W);
    W8(data_off); W8(data_vaddr); W8(data_vaddr);
    W8((uint64_t)data_size);
    W8((bss_vaddr + bss_size) - data_vaddr); // memsz includes bss
    W8(0x1000);

    if (dynamic)
    {
        W4(PT_DYNAMIC); W4(PF_R | PF_W);
        W8(data_off + (dyn.dynamic - data_vaddr)); W8(dyn.dynamic); W8(dyn.dynamic);
        W8(dyn.dynamic_size); W8(dyn.dynamic_size); W8(8);
    }

    if (ir->tls_size) // thread_locals: zeroed (no initial image), placed by the loader / libc
    {
        uint64_t at = bss_vaddr + (uint64_t)ir->tls_area;
        W4(PT_TLS); W4(PF_R);
        W8(data_off + (at - data_vaddr)); W8(at); W8(at);
        W8(0); W8((uint64_t)ir->tls_size); W8(16);
    }

    // a stack that is not executable
    W4(PT_GNU_STACK); W4(PF_R | PF_W);
    W8(0); W8(0); W8(0); W8(0); W8(0); W8(16);

    while (wr.code.count < 0x1000) W1(0);
    for (int i = 0; i < cg.code.count; i++) W1(cg.code[i]);
    while (wr.code.count < 0x1000 + ltext_off) W1(0xCC);
    for (int i = 0; i < L.text.count; i++) W1(L.text[i]);
    while ((uint64_t)wr.code.count < data_off) W1(0);
    for (int i = 0; i < ir->data.len; i++) W1((uint8_t)ir->data.data[i]);
    while ((uint64_t)wr.code.count < data_off + (uint64_t)table_off) W1(0);
    for (int i = 0; i < table.count; i++) W1(table[i]);
    while ((uint64_t)wr.code.count < data_off + (uint64_t)ldata_off) W1(0);
    for (int i = 0; i < L.data.count; i++) W1(L.data[i]);
    if (dynamic)
    {
        while ((uint64_t)wr.code.count < data_off + (dyn.vaddr - data_vaddr)) W1(0);
        for (int i = 0; i < dyn.bytes.count; i++) W1(dyn.bytes[i]);
        free(dyn.bytes.items);
    }

    write_file_bytes(out_path, wr.code);
    free(wr.code.items);
    free(table.items);
    free(cg.code.items);
    free(cg.fixups.items);

    #undef W1
    #undef W2
    #undef W4
    #undef W8
}

// ============================================================================
// encoder: general forms (any register, any [base + index*scale + disp]),
// used by the optimizing generator (codegen_opt.hpp)
// ============================================================================

#define OP_PUSH_IMM8   0x6A
#define OP_PUSH_IMM32  0x68
#define OP_MOV8_IMM    0xC6  // mov r/m8, imm8           (/0)
#define OP_GRP2_IMM    0xC1  // shl/shr/sar r/m, imm8    (/ext)
#define OP_LEAVE       0xC9
#define OP2_BT_IMM     0xBA  // bt/bts/btr/btc r/m, imm8 (/ext)
#define EXT_XOR        6
#define EXT_BTC        7

#define SIB(ss, idx, base) ((uint8_t)(((ss) << 6) | (LO3(idx) << 3) | LO3(base)))
#define TWO(op2) (0x0F00 | (op2))

static uint32_t reg_bit(int r) { return r >= 0 ? 1u << r : 0; }

static bool fits_i32(int64_t v) { return v >= INT32_MIN && v <= INT32_MAX; }
static bool fits_i8(int64_t v)  { return v >= -128 && v <= 127; }


// REX: w = 64-bit operand; reg / index / base extension bits. `byte_reg`
// names a register used as 8 bits: spl/bpl/sil/dil need a REX prefix.
static void e_rex(codegen_t & cg, bool w, int reg, int idx, int base, int byte_reg = NO_REG)
{
    uint8_t rex = (uint8_t)(REX | (w ? 8 : 0) | (reg >= 8 ? 4 : 0) | (idx >= 8 ? 2 : 0) | (base >= 8 ? 1 : 0));
    if (rex != REX || (byte_reg >= 4 && byte_reg < 8)) b1(cg, rex);
}

static void e_opcode(codegen_t & cg, int op)
{
    if (op > 0xFFFF) b1(cg, (uint8_t)(op >> 16)); // 0F 38 xx / 0F 3A xx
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

// load `size` bytes (1, 2, 4, 8) into dst, zero or sign extended to 64 bits
static void o_load(codegen_t & cg, int size, int dst, mem_t m, bool sign)
{
    switch (size)
    {
        case 1:  e_rm(cg, TWO(sign ? OP2_MOVSX8 : OP2_MOVZX8), sign, dst, m); break;   // movsx r64 / movzx r32, byte
        case 2:  e_rm(cg, TWO(sign ? OP2_MOVSX16 : OP2_MOVZX16), sign, dst, m); break; // ..., word
        case 4:  e_rm(cg, sign ? OP_MOVSXD : OP_MOV_LOAD, sign, dst, m); break;        // movsxd / mov r32 (zero extends)
        default: e_rm(cg, OP_MOV_LOAD, true, dst, m); break;
    }
}

static void o_store(codegen_t & cg, int size, int src, mem_t m)
{
    switch (size)
    {
        case 1:  e_rm(cg, OP_MOV8_STORE, false, src, m, src); break;
        case 2:  b1(cg, PFX_66); e_rm(cg, OP_MOV_STORE, false, src, m); break;
        case 4:  e_rm(cg, OP_MOV_STORE, false, src, m); break;
        default: e_rm(cg, OP_MOV_STORE, true, src, m); break;
    }
}

static void o_store_imm(codegen_t & cg, int size, mem_t m, int32_t v)
{
    switch (size)
    {
        case 1:  e_rm(cg, OP_MOV8_IMM, false, 0, m); b1(cg, (uint8_t)v); break;
        case 2:  b1(cg, PFX_66); e_rm(cg, OP_MOV_IMM32, false, 0, m); b1(cg, (uint8_t)v); b1(cg, (uint8_t)(v >> 8)); break;
        case 4:  e_rm(cg, OP_MOV_IMM32, false, 0, m); b4(cg, (uint32_t)v); break;
        default: e_rm(cg, OP_MOV_IMM32, true, 0, m); b4(cg, (uint32_t)v); break;
    }
}

// sign extend the low `bits` (8, 16, 32) of r to 64 bits, in place
static void o_sext(codegen_t & cg, int bits, int r)
{
    if (bits == 8)       e_rr(cg, TWO(OP2_MOVSX8), true, r, r, r);
    else if (bits == 16) e_rr(cg, TWO(OP2_MOVSX16), true, r, r);
    else                 e_rr(cg, OP_MOVSXD, true, r, r);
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

// float32 in memory <-> a double in an xmm register
static void o_load_f32(codegen_t & cg, int x, mem_t m) { o_sse_rm(cg, PFX_F3, OP2_CVTSS2SD, x, m); } // cvtss2sd x, [m]
static void o_store_f32(codegen_t & cg, int tmp, int x, mem_t m) // tmp: a free xmm (may be x)
{
    o_sse_rr(cg, PFX_F2, OP2_CVTSS2SD, tmp, x);     // cvtsd2ss tmp, x
    o_sse_rm(cg, PFX_F3, OP2_MOVSS_STORE, tmp, m);  // movss [m], tmp
}
static void o_round_f32(codegen_t & cg, int xd, int xs) // xd = (double)(float)xs
{
    o_sse_rr(cg, PFX_F2, OP2_CVTSS2SD, xd, xs);     // cvtsd2ss
    o_sse_rr(cg, PFX_F3, OP2_CVTSS2SD, xd, xd);     // cvtss2sd
}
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

#include "simd_x64.hpp"
#include "c_call.hpp"
#include "ir_util.hpp"
#include "codegen_opt.hpp"
