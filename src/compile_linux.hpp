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
};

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

static void x_push_rax(codegen_t & cg) { B(0x50); }
static void x_push_rcx(codegen_t & cg) { B(0x51); }
static void x_pop_rax(codegen_t & cg)  { B(0x58); }
static void x_pop_rcx(codegen_t & cg)  { B(0x59); }
static void x_pop_rdx(codegen_t & cg)  { B(0x5A); }
static void x_pop_rsi(codegen_t & cg)  { B(0x5E); }
static void x_pop_rdi(codegen_t & cg)  { B(0x5F); }

static void x_mov_rax_imm64(codegen_t & cg, uint64_t v) { B(0x48, 0xB8); b8(cg, v); }
static void x_mov_rcx_imm64(codegen_t & cg, uint64_t v) { B(0x48, 0xB9); b8(cg, v); }

static void x_lea_rax_rbp(codegen_t & cg, int32_t disp) { B(0x48, 0x8D, 0x85); b4(cg, (uint32_t)disp); }

static void x_load_rax_from_rax(codegen_t & cg, int size)
{
    if (size == 1) B(0x48, 0x0F, 0xB6, 0x00); // movzx rax, byte [rax]
    else           B(0x48, 0x8B, 0x00);       // mov rax, [rax]
}

static void x_store_rax_to_rcx(codegen_t & cg, int size)
{
    if (size == 1) B(0x88, 0x01);       // mov [rcx], al
    else           B(0x48, 0x89, 0x01); // mov [rcx], rax
}

static void x_test_rax(codegen_t & cg)      { B(0x48, 0x85, 0xC0); }
static void x_movzx_eax_al(codegen_t & cg)  { B(0x0F, 0xB6, 0xC0); }
static void x_setcc_al(codegen_t & cg, uint8_t cc) { B(0x0F, cc, 0xC0); }

static void x_add_rsp(codegen_t & cg, int32_t n) { B(0x48, 0x81, 0xC4); b4(cg, (uint32_t)n); }
static void x_sub_rsp(codegen_t & cg, int32_t n) { B(0x48, 0x81, 0xEC); b4(cg, (uint32_t)n); }

static void x_prologue(codegen_t & cg, int frame)
{
    B(0x55);             // push rbp
    B(0x48, 0x89, 0xE5); // mov rbp, rsp
    if (frame) x_sub_rsp(cg, frame);
}

static void x_epilogue(codegen_t & cg)
{
    B(0x48, 0x89, 0xEC); // mov rsp, rbp
    B(0x5D);             // pop rbp
    B(0xC3);             // ret
}

// float helpers: a in rax, b in rcx -> result bits in rax
static void x_movq_xmm0_rax(codegen_t & cg) { B(0x66, 0x48, 0x0F, 0x6E, 0xC0); }
static void x_movq_xmm1_rcx(codegen_t & cg) { B(0x66, 0x48, 0x0F, 0x6E, 0xC9); }
static void x_movq_rax_xmm0(codegen_t & cg) { B(0x66, 0x48, 0x0F, 0x7E, 0xC0); }

// ============================================================================
// per-instruction code generation
// ============================================================================

static void gen_int_binop(codegen_t & cg, ir_op_t op)
{
    x_pop_rcx(cg); // b
    x_pop_rax(cg); // a
    switch (op)
    {
        case IR_ADD:  B(0x48, 0x01, 0xC8); break; // add rax, rcx
        case IR_SUB:  B(0x48, 0x29, 0xC8); break; // sub rax, rcx
        case IR_MUL:  B(0x48, 0x0F, 0xAF, 0xC1); break; // imul rax, rcx
        case IR_AND:  B(0x48, 0x21, 0xC8); break;
        case IR_OR:   B(0x48, 0x09, 0xC8); break;
        case IR_XOR:  B(0x48, 0x31, 0xC8); break;
        case IR_SHL:  B(0x48, 0xD3, 0xE0); break; // shl rax, cl
        case IR_SHR:  B(0x48, 0xD3, 0xE8); break;
        case IR_SAR:  B(0x48, 0xD3, 0xF8); break;
        case IR_DIV:  B(0x48, 0x99, 0x48, 0xF7, 0xF9); break;             // cqo; idiv rcx
        case IR_MOD:  B(0x48, 0x99, 0x48, 0xF7, 0xF9, 0x48, 0x89, 0xD0); break; // ...; mov rax, rdx
        case IR_UDIV: B(0x31, 0xD2, 0x48, 0xF7, 0xF1); break;             // xor edx,edx; div rcx
        case IR_UMOD: B(0x31, 0xD2, 0x48, 0xF7, 0xF1, 0x48, 0x89, 0xD0); break;
        default: break;
    }
    x_push_rax(cg);
}

static void gen_int_compare(codegen_t & cg, ir_op_t op)
{
    x_pop_rcx(cg);
    x_pop_rax(cg);
    B(0x48, 0x39, 0xC8); // cmp rax, rcx
    uint8_t cc = 0;
    switch (op)
    {
        case IR_EQ:  cc = 0x94; break; case IR_NE:  cc = 0x95; break;
        case IR_LT:  cc = 0x9C; break; case IR_LE:  cc = 0x9E; break;
        case IR_GT:  cc = 0x9F; break; case IR_GE:  cc = 0x9D; break;
        case IR_ULT: cc = 0x92; break; case IR_ULE: cc = 0x96; break;
        case IR_UGT: cc = 0x97; break; case IR_UGE: cc = 0x93; break;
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
        case IR_FADD: B(0xF2, 0x0F, 0x58, 0xC1); x_movq_rax_xmm0(cg); break;
        case IR_FSUB: B(0xF2, 0x0F, 0x5C, 0xC1); x_movq_rax_xmm0(cg); break;
        case IR_FMUL: B(0xF2, 0x0F, 0x59, 0xC1); x_movq_rax_xmm0(cg); break;
        case IR_FDIV: B(0xF2, 0x0F, 0x5E, 0xC1); x_movq_rax_xmm0(cg); break;

        // eq/ne via cmpsd (gets NaN semantics right: NaN != x is true)
        case IR_FEQ:  B(0xF2, 0x0F, 0xC2, 0xC1, 0x00); x_movq_rax_xmm0(cg);
                      B(0x48, 0x83, 0xE0, 0x01); break; // and rax, 1
        case IR_FNE:  B(0xF2, 0x0F, 0xC2, 0xC1, 0x04); x_movq_rax_xmm0(cg);
                      B(0x48, 0x83, 0xE0, 0x01); break;

        // ordered compares via ucomisd + above/above-equal (NaN -> false)
        case IR_FGT:  B(0x66, 0x0F, 0x2E, 0xC1); x_setcc_al(cg, 0x97); x_movzx_eax_al(cg); break; // ucomisd xmm0,xmm1; seta
        case IR_FGE:  B(0x66, 0x0F, 0x2E, 0xC1); x_setcc_al(cg, 0x93); x_movzx_eax_al(cg); break; // setae
        case IR_FLT:  B(0x66, 0x0F, 0x2E, 0xC8); x_setcc_al(cg, 0x97); x_movzx_eax_al(cg); break; // ucomisd xmm1,xmm0
        case IR_FLE:  B(0x66, 0x0F, 0x2E, 0xC8); x_setcc_al(cg, 0x93); x_movzx_eax_al(cg); break;
        default: break;
    }
    x_push_rax(cg);
}

// spawn a thread: pops [arg, fn, ctid, stack_top, flags] (pushed in the
// opposite order), pushes the child tid. the child runs fn(arg) on the new
// stack and exits via SYS_exit (which, under CLONE_THREAD, ends only itself).
static void gen_clone(codegen_t & cg)
{
    if (cg.windows) // threads are linux-only: report failure (-1) cleanly
    {
        x_add_rsp(cg, 40);                             // drop the 5 arguments
        B(0x48, 0xC7, 0xC0, 0xFF, 0xFF, 0xFF, 0xFF);   // mov rax, -1
        x_push_rax(cg);
        return;
    }
    x_pop_rcx(cg); // arg
    x_pop_rax(cg); // fn
    x_pop_rdx(cg); // ctid pointer
    x_pop_rsi(cg); // stack top
    x_pop_rdi(cg); // flags

    B(0x48, 0x89, 0x46, 0xF8); // mov [rsi-8], rax    (fn)
    B(0x48, 0x89, 0x4E, 0xF0); // mov [rsi-16], rcx   (arg)
    B(0x48, 0x83, 0xEE, 0x10); // sub rsi, 16
    B(0x49, 0x89, 0xD2);       // mov r10, rdx        (child_tid, cleared on exit)
    B(0x31, 0xD2);             // xor edx, edx        (parent_tid: unused)
    B(0x45, 0x31, 0xC0);       // xor r8d, r8d        (tls: unused)
    B(0xB8, 0x38, 0x00, 0x00, 0x00); // mov eax, 56   (SYS_clone)
    B(0x0F, 0x05);             // syscall

    B(0x48, 0x85, 0xC0);       // test rax, rax
    int jnz_pos = cg.code.count;
    B(0x75, 0x00);             // jnz parent (patched)

    // ---- child: stack is [arg][fn], call fn(arg) with our convention ----
    B(0x48, 0x8B, 0x44, 0x24, 0x08); // mov rax, [rsp+8]  (fn)
    B(0xFF, 0xD0);                   // call rax          ([rbp+16] = arg inside)
    B(0xB8, 0x3C, 0x00, 0x00, 0x00); // mov eax, 60       (SYS_exit: thread only)
    B(0x31, 0xFF);                   // xor edi, edi
    B(0x0F, 0x05);                   // syscall

    cg.code[jnz_pos + 1] = (uint8_t)(cg.code.count - (jnz_pos + 2));
    x_push_rax(cg); // parent: tid
}

static void gen_syscall(codegen_t & cg, int nargs)
{
    // args land in the same registers on both targets; on windows a shim
    // function (see compile_windows.hpp) translates the linux syscall numbers
    // into kernel32 calls, so the standard library is target independent.
    // stack (top first): last arg ... first arg (the syscall number)
    // argument registers in reverse push order:
    static const uint8_t pops[7][2] = {
        { 0x58, 0 },    // pop rax (number)
        { 0x5F, 0 },    // pop rdi
        { 0x5E, 0 },    // pop rsi
        { 0x5A, 0 },    // pop rdx
        { 0x41, 0x5A }, // pop r10
        { 0x41, 0x58 }, // pop r8
        { 0x41, 0x59 }, // pop r9
    };
    for (int i = nargs - 1; i >= 0; i--)
    {
        b1(cg, pops[i][0]);
        if (pops[i][1]) b1(cg, pops[i][1]);
    }
    if (cg.windows)
    {
        B(0xE8);
        add_fixup(cg, fixup_t::SHIM_REL32, 0);
        b4(cg, 0);
    }
    else
    {
        B(0x0F, 0x05); // syscall
    }
    x_push_rax(cg);
}

static void gen_u2f(codegen_t & cg)
{
    x_pop_rax(cg);
    B(0x48, 0x85, 0xC0);             // test rax, rax
    int js_pos = cg.code.count;
    B(0x78, 0x00);                   // js big (patched)
    B(0xF2, 0x48, 0x0F, 0x2A, 0xC0); // cvtsi2sd xmm0, rax
    int jmp_pos = cg.code.count;
    B(0xEB, 0x00);                   // jmp done (patched)
    cg.code[js_pos + 1] = (uint8_t)(cg.code.count - (js_pos + 2));
    // big: halve with the low bit or-ed in, convert, double
    B(0x48, 0x89, 0xC1);             // mov rcx, rax
    B(0x48, 0xD1, 0xE8);             // shr rax, 1
    B(0x48, 0x83, 0xE1, 0x01);       // and rcx, 1
    B(0x48, 0x09, 0xC8);             // or rax, rcx
    B(0xF2, 0x48, 0x0F, 0x2A, 0xC0); // cvtsi2sd xmm0, rax
    B(0xF2, 0x0F, 0x58, 0xC0);       // addsd xmm0, xmm0
    cg.code[jmp_pos + 1] = (uint8_t)(cg.code.count - (jmp_pos + 2));
    x_movq_rax_xmm0(cg);
    x_push_rax(cg);
}

static void gen_ins(codegen_t & cg, ir_func_t * fn, ir_ins_t & ins,
                    list_t<fixup_t> & label_fixups)
{
    switch (ins.op)
    {
        case IR_NOP: break;

        case IR_PUSH_INT:
            x_mov_rax_imm64(cg, (uint64_t)ins.a);
            x_push_rax(cg);
            break;

        case IR_PUSH_STR:
            B(0x48, 0xB8);
            add_fixup(cg, fixup_t::DATA_ABS64, ins.a);
            b8(cg, 0);
            x_push_rax(cg);
            break;

        case IR_PUSH_FUNC:
            B(0x48, 0xB8);
            add_fixup(cg, fixup_t::FUNC_ABS64, ins.a);
            b8(cg, 0);
            x_push_rax(cg);
            break;

        case IR_LOCAL_ADDR:
            x_lea_rax_rbp(cg, (int32_t)ins.a);
            x_push_rax(cg);
            break;

        case IR_GLOBAL_ADDR:
            B(0x48, 0xB8);
            add_fixup(cg, fixup_t::BSS_ABS64, ins.a);
            b8(cg, 0);
            x_push_rax(cg);
            break;

        case IR_LOAD:
            x_pop_rax(cg);
            x_load_rax_from_rax(cg, (int)ins.a);
            x_push_rax(cg);
            break;

        case IR_STORE:
            x_pop_rcx(cg); // address
            x_pop_rax(cg); // value
            x_store_rax_to_rcx(cg, (int)ins.a);
            x_push_rax(cg);
            break;

        case IR_COPY:
            x_pop_rdi(cg); // dst
            x_pop_rsi(cg); // src
            B(0x57);       // push rdi (rep movsb advances it)
            x_mov_rcx_imm64(cg, (uint64_t)ins.a);
            B(0xF3, 0xA4); // rep movsb
            break;         // dst stays pushed

        case IR_ZERO:
            x_pop_rdi(cg);
            B(0x57);       // push rdi
            x_mov_rcx_imm64(cg, (uint64_t)ins.a);
            B(0x31, 0xC0); // xor eax, eax
            B(0xF3, 0xAA); // rep stosb
            break;

        case IR_POP: x_pop_rax(cg); break;
        case IR_DUP: B(0x48, 0x8B, 0x04, 0x24); x_push_rax(cg); break; // mov rax,[rsp]

        case IR_ADD: case IR_SUB: case IR_MUL: case IR_DIV: case IR_MOD:
        case IR_UDIV: case IR_UMOD: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_SHR: case IR_SAR:
            gen_int_binop(cg, ins.op);
            break;

        case IR_NEG:  x_pop_rax(cg); B(0x48, 0xF7, 0xD8); x_push_rax(cg); break;
        case IR_BNOT: x_pop_rax(cg); B(0x48, 0xF7, 0xD0); x_push_rax(cg); break;
        case IR_LNOT:
            x_pop_rax(cg);
            x_test_rax(cg);
            x_setcc_al(cg, 0x94); // sete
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
            B(0x48, 0x31, 0xC8); // xor rax, rcx
            x_push_rax(cg);
            break;

        case IR_I2F:
            x_pop_rax(cg);
            B(0xF2, 0x48, 0x0F, 0x2A, 0xC0); // cvtsi2sd xmm0, rax
            x_movq_rax_xmm0(cg);
            x_push_rax(cg);
            break;

        case IR_U2F: gen_u2f(cg); break;

        case IR_F2I:
            x_pop_rax(cg);
            x_movq_xmm0_rax(cg);
            B(0xF2, 0x48, 0x0F, 0x2C, 0xC0); // cvttsd2si rax, xmm0
            x_push_rax(cg);
            break;

        case IR_LABEL:
            cg.label_offsets[ins.a] = cg.code.count;
            break;

        case IR_JMP:
        {
            B(0xE9);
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
            B(0x0F, (uint8_t)(ins.op == IR_JZ ? 0x84 : 0x85));
            fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, ins.a };
            push(label_fixups, f);
            b4(cg, 0);
            break;
        }

        case IR_CALL:
            B(0xE8);
            add_fixup(cg, fixup_t::FUNC_REL32, ins.a);
            b4(cg, 0);
            if (ins.b) x_add_rsp(cg, (int32_t)(ins.b * 8));
            x_push_rax(cg);
            break;

        case IR_CALL_PTR:
            x_pop_rax(cg);
            B(0xFF, 0xD0); // call rax
            if (ins.b) x_add_rsp(cg, (int32_t)(ins.b * 8));
            x_push_rax(cg);
            break;

        case IR_RET:
            x_pop_rax(cg);
            x_epilogue(cg);
            break;

        case IR_RET_VOID:
            B(0x31, 0xC0); // xor eax, eax
            x_epilogue(cg);
            break;

        case IR_SYSCALL: gen_syscall(cg, (int)ins.a); break;
        case IR_CLONE:   gen_clone(cg); break;

        case IR_PUSH_RT: // runtime anchor address, or 0 when this target lacks it
        {
            bool have = !cg.windows && (ins.a == 0 || cg.ir->crash_index >= 0);
            if (!have)
            {
                B(0x31, 0xC0); // xor eax, eax
                x_push_rax(cg);
                break;
            }
            static const fixup_t::kind_t kinds[3] =
                { fixup_t::RT_TABLE_ABS64, fixup_t::RT_CRASH_ABS64, fixup_t::RT_SIGRET_ABS64 };
            B(0x48, 0xB8);
            add_fixup(cg, kinds[ins.a], 0);
            b8(cg, 0);
            x_push_rax(cg);
            break;
        }

        case IR_XCHG:
            x_pop_rcx(cg);             // value
            x_pop_rax(cg);             // address
            B(0x48, 0x87, 0x08);       // xchg [rax], rcx   (implicitly locked)
            x_push_rcx(cg);            // the old value
            break;

        case IR_CALL_ABI: // call C code: args into sysv registers, aligned stack
        {
            x_pop_rax(cg); // function address
            static const uint8_t arg_pops[6][2] = {
                { 0x5F, 0 }, { 0x5E, 0 }, { 0x5A, 0 },       // rdi, rsi, rdx
                { 0x59, 0 }, { 0x41, 0x58 }, { 0x41, 0x59 }, // rcx, r8, r9
            };
            for (int i = (int)ins.a - 1; i >= 0; i--)
            {
                b1(cg, arg_pops[i][0]);
                if (arg_pops[i][1]) b1(cg, arg_pops[i][1]);
            }
            B(0x49, 0x89, 0xE2);             // mov r10, rsp
            B(0x48, 0x83, 0xE4, 0xF0);       // and rsp, -16
            B(0x41, 0x52);                   // push r10
            B(0x48, 0x83, 0xEC, 0x08);       // sub rsp, 8    (keep 16 alignment)
            B(0xFF, 0xD0);                   // call rax
            B(0x48, 0x83, 0xC4, 0x08);       // add rsp, 8
            B(0x5C);                         // pop rsp       (restore)
            x_push_rax(cg);
            break;
        }
    }
}

static void gen_func_code(codegen_t & cg, int index)
{
    ir_func_t * fn = cg.ir->funcs[index];
    cg.func_offsets[index] = cg.code.count;

    // reset label table for this function
    for (int i = 0; i < cg.ir->label_count; i++) cg.label_offsets[i] = -1;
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

static void gen_start(codegen_t & cg)
{
    ir_t * ir = cg.ir;
    B(0x31, 0xED);                   // xor ebp, ebp
    B(0x48, 0x8B, 0x04, 0x24);       // mov rax, [rsp]      (argc)
    B(0x48, 0x8D, 0x4C, 0x24, 0x08); // lea rcx, [rsp+8]    (argv)

    if (ir->argc_offset >= 0)
    {
        B(0x48, 0xBA);                              // mov rdx, imm64 (&__argc)
        add_fixup(cg, fixup_t::BSS_ABS64, ir->argc_offset);
        b8(cg, 0);
        B(0x48, 0x89, 0x02);                        // mov [rdx], rax
    }
    if (ir->argv_offset >= 0)
    {
        B(0x48, 0xBA);
        add_fixup(cg, fixup_t::BSS_ABS64, ir->argv_offset);
        b8(cg, 0);
        B(0x48, 0x89, 0x0A);                        // mov [rdx], rcx
    }

    B(0x50);                         // push rax (argc)
    B(0x51);                         // push rcx (argv)   -> main(argc, argv)

    B(0xE8);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->init_index);
    b4(cg, 0);                       // call __global_init

    if (ir->runtime_init_index >= 0)
    {
        B(0xE8);                     // call __runtime_init (installs crash handler)
        add_fixup(cg, fixup_t::FUNC_REL32, ir->runtime_init_index);
        b4(cg, 0);
    }

    B(0xE8);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->main_index);
    b4(cg, 0);                       // call main

    x_add_rsp(cg, 16);
    B(0x48, 0x89, 0xC7);             // mov rdi, rax        (exit code = main's return)
    B(0xB8, 0xE7, 0x00, 0x00, 0x00); // mov eax, 231        (SYS_exit_group: ends
    B(0x0F, 0x05);                   // syscall              every thread)
}

// the kernel invokes signal handlers with the system v abi; this trampoline
// forwards (sig, ucontext) to std's __on_crash using our stack convention.
static void gen_crash_trampolines(codegen_t & cg)
{
    cg.crash_entry_offset = -1;
    cg.sigreturn_offset   = -1;
    if (cg.ir->crash_index < 0) return;

    cg.crash_entry_offset = cg.code.count;
    B(0x57);                         // push rdi   (sig - first argument)
    B(0x52);                         // push rdx   (ucontext*)
    B(0xE8);
    add_fixup(cg, fixup_t::FUNC_REL32, cg.ir->crash_index);
    b4(cg, 0);                       // call __on_crash
    B(0xBF, 0x8B, 0x00, 0x00, 0x00); // mov edi, 139   (if it ever returns: die)
    B(0xB8, 0xE7, 0x00, 0x00, 0x00); // mov eax, 231   (exit_group)
    B(0x0F, 0x05);

    cg.sigreturn_offset = cg.code.count;
    B(0xB8, 0x0F, 0x00, 0x00, 0x00); // mov eax, 15    (rt_sigreturn)
    B(0x0F, 0x05);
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

static void compile_to_elf(ir_t * ir, const char * out_path)
{
    const uint64_t BASE       = 0x400000;
    const uint64_t CODE_VADDR = BASE + 0x1000;

    codegen_t cg = {};
    cg.ir = ir;
    cg.func_offsets  = allocate<int>(g_arena, ir->funcs.count);
    cg.label_offsets = allocate<int>(g_arena, ir->label_count ? ir->label_count : 1);

    // ---- code ----
    gen_start(cg);
    for (int i = 0; i < ir->funcs.count; i++)
    {
        if (!ir->funcs[i]->is_defined)
            fatal("internal: function '%s' was declared but never generated", ir->funcs[i]->name);
        gen_func_code(cg, i);
    }
    gen_crash_trampolines(cg);

    // ---- layout ----
    int      code_size  = cg.code.count;
    uint64_t data_off   = (uint64_t)((0x1000 + code_size + 0xfff) & ~0xfff);
    uint64_t data_vaddr = BASE + data_off;

    // ---- the function table (for stack traces): appended after string data ----
    //   entry: { u64 start_vaddr, u64 end_vaddr, u64 name_vaddr }, zero terminated
    int table_off = (ir->data.len + 15) & ~15;
    list_t<uint8_t> table = {};
    {
        int entries_size = (ir->funcs.count + 1) * 24;
        int name_at = table_off + entries_size;
        for (int i = 0; i < ir->funcs.count; i++)
        {
            uint64_t start = CODE_VADDR + (uint64_t)cg.func_offsets[i];
            uint64_t end   = CODE_VADDR + (uint64_t)(i + 1 < ir->funcs.count
                                 ? cg.func_offsets[i + 1] : code_size);
            uint64_t name  = data_vaddr + (uint64_t)name_at;
            for (int k = 0; k < 8; k++) push(table, (uint8_t)(start >> (k * 8)));
            for (int k = 0; k < 8; k++) push(table, (uint8_t)(end >> (k * 8)));
            for (int k = 0; k < 8; k++) push(table, (uint8_t)(name >> (k * 8)));
            name_at += (int)strlen(ir->funcs[i]->name) + 1;
        }
        for (int k = 0; k < 24; k++) push(table, (uint8_t)0); // sentinel
        for (int i = 0; i < ir->funcs.count; i++)
        {
            const char * n = ir->funcs[i]->name;
            for (const char * c = n; ; c++) { push(table, (uint8_t)*c); if (!*c) break; }
        }
    }
    int      data_size  = table_off + table.count;
    uint64_t bss_vaddr  = (data_vaddr + data_size + 15) & ~15ull;
    uint64_t bss_size   = (uint64_t)(ir->globals_size ? ir->globals_size : 8);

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

    // elf header (64 bytes)
    W1(0x7f); W1('E'); W1('L'); W1('F');
    W1(2); W1(1); W1(1); W1(0);            // 64 bit, little endian, v1, sysv
    for (int i = 0; i < 8; i++) W1(0);     // padding
    W2(2);                                 // ET_EXEC
    W2(0x3e);                              // x86-64
    W4(1);                                 // version
    W8(CODE_VADDR);                        // entry: _start
    W8(64);                                // phoff
    W8(0);                                 // shoff (no sections)
    W4(0);                                 // flags
    W2(64); W2(56); W2(2);                 // ehsize, phentsize, phnum
    W2(0); W2(0); W2(0);                   // shentsize, shnum, shstrndx

    // phdr 1: headers + code, R+X
    W4(1); W4(5);                          // PT_LOAD, R+X
    W8(0); W8(BASE); W8(BASE);             // offset, vaddr, paddr
    W8(0x1000 + (uint64_t)code_size);      // filesz
    W8(0x1000 + (uint64_t)code_size);      // memsz
    W8(0x1000);                            // align

    // phdr 2: data + bss, R+W
    W4(1); W4(6);                          // PT_LOAD, R+W
    W8(data_off); W8(data_vaddr); W8(data_vaddr);
    W8((uint64_t)data_size);
    W8((bss_vaddr + bss_size) - data_vaddr); // memsz includes bss
    W8(0x1000);

    while (wr.code.count < 0x1000) W1(0);
    for (int i = 0; i < cg.code.count; i++) W1(cg.code[i]);
    while ((uint64_t)wr.code.count < data_off) W1(0);
    for (int i = 0; i < ir->data.len; i++) W1((uint8_t)ir->data.data[i]);
    while ((uint64_t)wr.code.count < data_off + (uint64_t)table_off) W1(0);
    for (int i = 0; i < table.count; i++) W1(table[i]);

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
