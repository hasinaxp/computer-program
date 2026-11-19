#pragma once

// ============================================================================
//  compile_windows.hpp
//
//  ir -> x86-64 machine code -> PE64 executable for windows 10/11 x64.
//
//  It reuses the whole instruction encoder from compile_linux.hpp; the only
//  target differences are:
//
//    1. the container: a hand-written PE/COFF file instead of ELF, with an
//       import table for kernel32.dll (windows has no stable raw syscalls).
//    2. IR_SYSCALL: instead of the `syscall` instruction, code calls a small
//       shim (emitted below) that translates the linux syscall numbers the
//       standard library uses into kernel32 calls:
//
//           0 read     -> ReadFile / GetStdHandle      35 nanosleep -> Sleep
//           1 write    -> WriteFile / GetStdHandle    228 clock_get -> GetTickCount64
//           2 open     -> CreateFileA                  60/231 exit  -> ExitProcess
//           3 close    -> CloseHandle                  10 mprotect  -> (no-op)
//           9 mmap     -> VirtualAlloc                 anything else -> -38 (ENOSYS)
//
//       so print / files / alloc / time / f-strings work unchanged.
//    3. threads (clone/futex) and the ELF dynamic loader are linux-only;
//       __clone reports failure (-1) here.
// ============================================================================

#include "compile_linux.hpp"

static void compile_to_pe(ir_t * ir, const char * out_path);

// ============================================================================
// implementation
// ============================================================================

// kernel32 imports, in IAT order (the IMP_ index names an entry)
#define IMP_EXIT_PROCESS     0
#define IMP_GET_STD_HANDLE   1
#define IMP_WRITE_FILE       2
#define IMP_READ_FILE        3
#define IMP_CREATE_FILE_A    4
#define IMP_CLOSE_HANDLE     5
#define IMP_VIRTUAL_ALLOC    6
#define IMP_SLEEP            7
#define IMP_GET_TICK_COUNT64 8
#define IMP_GET_SYSTEM_TIME  9

static const char * g_win_imports[] = {
    "ExitProcess",
    "GetStdHandle",
    "WriteFile",
    "ReadFile",
    "CreateFileA",
    "CloseHandle",
    "VirtualAlloc",
    "Sleep",
    "GetTickCount64",
    "GetSystemTimeAsFileTime",
};
static const int g_win_import_count = sizeof(g_win_imports) / sizeof(g_win_imports[0]);

// win32 constants the shim passes along
#define STD_INPUT_HANDLE      ((uint32_t)-10)  // -11 stdout, -12 stderr follow
#define WIN_GENERIC_READ      0x80000000u
#define WIN_GENERIC_RW        0xC0000000u
#define WIN_CREATE_ALWAYS     2
#define WIN_OPEN_EXISTING     3
#define WIN_FILE_SHARE_RW     3
#define WIN_FILE_ATTR_NORMAL  0x80
#define WIN_MEM_COMMIT_RESERVE 0x3000
#define WIN_PAGE_RWX          0x40
#define WIN_EPOCH_DELTA_100NS 116444736000000000ull  // 1601 -> 1970, in 100ns units

// linux values the shim interprets
#define LINUX_O_ACCMODE  3     // O_WRONLY | O_RDWR
#define LINUX_O_CREAT    0x40
#define LINUX_ENOSYS     38
#define SYS_READ          0
#define SYS_WRITE         1
#define SYS_OPEN          2
#define SYS_CLOSE         3
#define SYS_MMAP          9
#define SYS_MPROTECT     10
#define SYS_NANOSLEEP    35
#define SYS_CLOCK_GETTIME 228

// call a kernel32 import: mov rax, <&IAT[i]> ; call [rax]
static void w_call_import(codegen_t & cg, int import_index)
{
    B(REX_W, OP_MOV_IMM + RAX);
    add_fixup(cg, fixup_t::IMPORT_ABS64, import_index);
    b8(cg, 0);
    B(OP_GRP5, MODRM(MOD_IND, EXT_CALL, RAX));
}

// ---- the syscall translation shim --------------------------------------------
// on entry (loaded by IR_SYSCALL): rax = number, rdi/rsi/rdx/r10 = args 1..4.
// small enough to read as an assembly listing.

enum shim_label_t
{
    L_WRITE, L_READ, L_OPEN, L_CLOSE, L_MMAP, L_RET0, L_SLEEP, L_TIME,
    L_EXIT, L_DONE, L_WFD, L_WGO, L_RFD, L_RGO, L_TMONO, L_COUNT
};

struct shim_jumps_t { list_t<fixup_t> jumps; int labels[L_COUNT]; };

static void s_rel32(codegen_t & cg, shim_jumps_t & sj, int label)
{
    fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, label };
    push(sj.jumps, f);
    b4(cg, 0);
}
static void s_jmp(codegen_t & cg, shim_jumps_t & sj, int label)
{
    b1(cg, OP_JMP_REL32);
    s_rel32(cg, sj, label);
}
static void s_jcc(codegen_t & cg, shim_jumps_t & sj, int cc, int label)
{
    B(OP_ESC, (uint8_t)(OP2_JCC32 + cc));
    s_rel32(cg, sj, label);
}
static void s_label(codegen_t & cg, shim_jumps_t & sj, int label) { sj.labels[label] = cg.code.count; }

// [rsp + disp8] operands: the shim's scratch slots above the shadow space
#define RSP_DISP8(reg, disp) MODRM(MOD_DISP8, reg, RSP), SIB_RSP, (disp)

// cmp rbx, n  (the syscall number) then je label
static void s_case(codegen_t & cg, shim_jumps_t & sj, int number, int label)
{
    if (number < 128) B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_CMP, RBX), (uint8_t)number);
    else            { B(REX_W, OP_GRP1_IMM32, MODRM_RR(EXT_CMP, RBX)); b4(cg, (uint32_t)number); }
    s_jcc(cg, sj, CC_E, label);
}

// fd 0/1/2 -> GetStdHandle(-10/-11/-12), anything else is already a handle.
// leaves the handle in rax.
static void s_fd_to_handle(codegen_t & cg, shim_jumps_t & sj, int l_real, int l_go)
{
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_CMP, RDI), 3); s_jcc(cg, sj, CC_AE, l_real); // fd >= 3: a real handle
    x_mov_r32_imm(cg, RCX, STD_INPUT_HANDLE);                      // mov ecx, -10
    B(OP_SUB, MODRM_RR(RDI, RCX));                                 // sub ecx, edi (0/1/2 -> -10/-11/-12)
    w_call_import(cg, IMP_GET_STD_HANDLE);
    s_jmp(cg, sj, l_go);
    s_label(cg, sj, l_real);
    B(REX_W, OP_MOV_STORE, MODRM_RR(RDI, RAX));                    // mov rax, rdi
    s_label(cg, sj, l_go);
}

// ReadFile / WriteFile(handle = rax, buf = rsi, n = r12, &done, null) -> rax = done
static void s_read_write(codegen_t & cg, int import_index)
{
    B(REX_W, OP_MOV_STORE, MODRM_RR(RAX, RCX));                    // mov rcx, rax  (handle)
    B(REX_W, OP_MOV_STORE, MODRM_RR(RSI, RDX));                    // mov rdx, rsi  (buffer)
    B(REX_W | REX_R | REX_B, OP_MOV_STORE, MODRM_RR(R12, R8));     // mov r8, r12   (count)
    B(REX_W | REX_R, OP_LEA, RSP_DISP8(R9, 0x30));                 // lea r9, [rsp+0x30]
    B(REX_W, OP_MOV_IMM32, RSP_DISP8(0, 0x30)); b4(cg, 0);         // [rsp+0x30] = 0 (&done)
    B(REX_W, OP_MOV_IMM32, RSP_DISP8(0, 0x20)); b4(cg, 0);         // [rsp+0x20] = 0 (overlapped)
    w_call_import(cg, import_index);
    B(REX_W, OP_MOV_LOAD, RSP_DISP8(RAX, 0x30));                   // mov rax, [rsp+0x30]
}

static int gen_windows_shim(codegen_t & cg)
{
    int shim_offset = cg.code.count;
    shim_jumps_t sj = {};

    // prologue: save non-volatile registers, align, 0x40 of scratch/shadow
    x_push(cg, RBX);
    x_push(cg, RSI);
    x_push(cg, RDI);
    x_push(cg, R12);
    x_push(cg, R13);
    x_push(cg, RBP);
    B(REX_W, OP_MOV_STORE, MODRM_RR(RSP, RBP));                    // mov rbp, rsp
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_AND, RSP), (uint8_t)-16);  // and rsp, -16
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_SUB, RSP), 0x40);          // sub rsp, 0x40
    B(REX_W, OP_MOV_STORE, MODRM_RR(RAX, RBX));                    // mov rbx, rax    (number)
    B(REX_W | REX_B, OP_MOV_STORE, MODRM_RR(RDX, R12));            // mov r12, rdx    (arg 3)
    B(REX_W | REX_R | REX_B, OP_MOV_STORE, MODRM_RR(R10, R13));    // mov r13, r10    (arg 4; rdi/rsi survive ms-abi calls)

    // dispatch on the syscall number
    s_case(cg, sj, SYS_WRITE,         L_WRITE);
    s_case(cg, sj, SYS_READ,          L_READ);
    s_case(cg, sj, SYS_OPEN,          L_OPEN);
    s_case(cg, sj, SYS_CLOSE,         L_CLOSE);
    s_case(cg, sj, SYS_MMAP,          L_MMAP);
    s_case(cg, sj, SYS_MPROTECT,      L_RET0);
    s_case(cg, sj, SYS_NANOSLEEP,     L_SLEEP);
    s_case(cg, sj, SYS_CLOCK_GETTIME, L_TIME);
    s_case(cg, sj, SYS_EXIT,          L_EXIT);
    s_case(cg, sj, SYS_EXIT_GROUP,    L_EXIT);
    B(REX_W, OP_MOV_IMM32, MODRM_RR(0, RAX)); b4(cg, (uint32_t)-LINUX_ENOSYS); // mov rax, -ENOSYS
    s_jmp(cg, sj, L_DONE);

    // ---- write(fd, buf, n) ----
    s_label(cg, sj, L_WRITE);
    s_fd_to_handle(cg, sj, L_WFD, L_WGO);
    s_read_write(cg, IMP_WRITE_FILE);
    s_jmp(cg, sj, L_DONE);

    // ---- read(fd, buf, n) ----
    s_label(cg, sj, L_READ);
    s_fd_to_handle(cg, sj, L_RFD, L_RGO);
    s_read_write(cg, IMP_READ_FILE);
    s_jmp(cg, sj, L_DONE);

    // ---- open(path, flags, mode) ----
    s_label(cg, sj, L_OPEN);
    x_mov_r32_imm(cg, RDX, WIN_GENERIC_READ);                        // mov edx, GENERIC_READ
    B(OP_GRP3, MODRM_RR(EXT_TEST, RSI)); b4(cg, LINUX_O_ACCMODE);    // test esi, O_WRONLY|O_RDWR
    B(OP_JCC8 + CC_E, 5);                                            // jz +5
    x_mov_r32_imm(cg, RDX, WIN_GENERIC_RW);                          // mov edx, GENERIC_READ|WRITE
    x_mov_r32_imm(cg, RAX, WIN_OPEN_EXISTING);                       // mov eax, OPEN_EXISTING
    B(OP_GRP3, MODRM_RR(EXT_TEST, RSI)); b4(cg, LINUX_O_CREAT);      // test esi, O_CREAT
    B(OP_JCC8 + CC_E, 5);                                            // jz +5
    x_mov_r32_imm(cg, RAX, WIN_CREATE_ALWAYS);                       // mov eax, CREATE_ALWAYS
    B(REX_W, OP_MOV_STORE, RSP_DISP8(RAX, 0x20));                    // [rsp+0x20] = disposition
    B(REX_W, OP_MOV_IMM32, RSP_DISP8(0, 0x28)); b4(cg, WIN_FILE_ATTR_NORMAL); // [rsp+0x28] = attributes
    B(REX_W, OP_MOV_IMM32, RSP_DISP8(0, 0x30)); b4(cg, 0);           // [rsp+0x30] = no template
    B(REX_W, OP_MOV_STORE, MODRM_RR(RDI, RCX));                      // mov rcx, rdi (path)
    x_mov_r32_imm(cg, R8, WIN_FILE_SHARE_RW);         // mov r8d, share read|write
    B(REX_R | REX_B, OP_XOR, MODRM_RR(R9, R9));                      // xor r9d, r9d (security)
    w_call_import(cg, IMP_CREATE_FILE_A);                            // CreateFileA (-1 on failure)
    s_jmp(cg, sj, L_DONE);

    // ---- close(fd) ----
    s_label(cg, sj, L_CLOSE);
    B(REX_W, OP_MOV_STORE, MODRM_RR(RDI, RCX));                      // mov rcx, rdi
    w_call_import(cg, IMP_CLOSE_HANDLE);
    B(OP_XOR, MODRM_RR(RAX, RAX));
    s_jmp(cg, sj, L_DONE);

    // ---- mmap(0, size, ...) -> VirtualAlloc(0, size, commit|reserve, rwx) ----
    s_label(cg, sj, L_MMAP);
    B(REX_W, OP_XOR, MODRM_RR(RCX, RCX));                            // xor rcx, rcx
    B(REX_W, OP_MOV_STORE, MODRM_RR(RSI, RDX));                      // mov rdx, rsi (size)
    x_mov_r32_imm(cg, R8, WIN_MEM_COMMIT_RESERVE);    // mov r8d, MEM_COMMIT|MEM_RESERVE
    x_mov_r32_imm(cg, R9, WIN_PAGE_RWX);              // mov r9d, PAGE_EXECUTE_READWRITE
    w_call_import(cg, IMP_VIRTUAL_ALLOC);
    s_jmp(cg, sj, L_DONE);

    // ---- mprotect and friends: succeed silently ----
    s_label(cg, sj, L_RET0);
    B(OP_XOR, MODRM_RR(RAX, RAX));
    s_jmp(cg, sj, L_DONE);

    // ---- nanosleep(ts) -> Sleep(ms) ----
    s_label(cg, sj, L_SLEEP);
    B(REX_W | REX_R, OP_MOV_LOAD, MODRM(MOD_IND, R8, RDI));          // mov r8, [rdi]      (seconds)
    B(REX_W | REX_R | REX_B, OP_IMUL_IMM32, MODRM_RR(R8, R8)); b4(cg, 1000); // imul r8, r8, 1000
    B(REX_W, OP_MOV_LOAD, MODRM(MOD_DISP8, RAX, RDI), 8);            // mov rax, [rdi+8]   (nanoseconds)
    B(REX_W | REX_B, OP_MOV_IMM32, MODRM_RR(0, R9)); b4(cg, 1000000); // mov r9, 1000000
    B(REX_W, OP_CQO);                                                // cqo
    B(REX_W | REX_B, OP_GRP3, MODRM_RR(EXT_IDIV, R9));               // idiv r9
    B(REX_W | REX_R, OP_ADD, MODRM_RR(R8, RAX));                     // add rax, r8
    B(REX_W, OP_MOV_STORE, MODRM_RR(RAX, RCX));                      // mov rcx, rax
    w_call_import(cg, IMP_SLEEP);
    B(OP_XOR, MODRM_RR(RAX, RAX));
    s_jmp(cg, sj, L_DONE);

    // ---- clock_gettime(clk, ts) ----
    //   clk 0 (realtime)  -> GetSystemTimeAsFileTime (unix epoch conversion)
    //   otherwise         -> GetTickCount64 (monotonic-ish milliseconds)
    s_label(cg, sj, L_TIME);
    B(REX_W, OP_TEST, MODRM_RR(RDI, RDI));                           // test rdi, rdi
    s_jcc(cg, sj, CC_NE, L_TMONO);                                   // jnz -> monotonic
    B(REX_W, OP_LEA, RSP_DISP8(RCX, 0x30));                          // lea rcx, [rsp+0x30]
    w_call_import(cg, IMP_GET_SYSTEM_TIME);                          // GetSystemTimeAsFileTime
    B(REX_W, OP_MOV_LOAD, RSP_DISP8(RAX, 0x30));                     // mov rax, [rsp+0x30]
    B(REX_W | REX_B, OP_MOV_IMM + LO3(R9)); b8(cg, WIN_EPOCH_DELTA_100NS); // mov r9, epoch delta
    B(REX_W | REX_R, OP_SUB, MODRM_RR(R9, RAX));                     // sub rax, r9
    B(REX_W | REX_B, OP_MOV_IMM32, MODRM_RR(0, R9)); b4(cg, 10000000); // mov r9, 10000000
    B(OP_XOR, MODRM_RR(RDX, RDX));                                   // xor edx, edx
    B(REX_W | REX_B, OP_GRP3, MODRM_RR(EXT_DIV, R9));                // div r9  (rax=sec, rdx=rem 100ns)
    B(REX_W, OP_MOV_STORE, MODRM(MOD_IND, RAX, RSI));                // mov [rsi], rax
    B(REX_W, OP_IMUL_IMM8, MODRM_RR(RDX, RDX), 100);                 // imul rdx, rdx, 100
    B(REX_W, OP_MOV_STORE, MODRM(MOD_DISP8, RDX, RSI), 8);           // mov [rsi+8], rdx
    B(OP_XOR, MODRM_RR(RAX, RAX));
    s_jmp(cg, sj, L_DONE);
    s_label(cg, sj, L_TMONO);
    w_call_import(cg, IMP_GET_TICK_COUNT64);                         // GetTickCount64 (ms)
    B(REX_W | REX_B, OP_MOV_IMM32, MODRM_RR(0, R9)); b4(cg, 1000);   // mov r9, 1000
    B(OP_XOR, MODRM_RR(RDX, RDX));                                   // xor edx, edx
    B(REX_W | REX_B, OP_GRP3, MODRM_RR(EXT_DIV, R9));                // div r9
    B(REX_W, OP_MOV_STORE, MODRM(MOD_IND, RAX, RSI));                // mov [rsi], rax     (seconds)
    B(REX_W, OP_IMUL_IMM32, MODRM_RR(RDX, RDX)); b4(cg, 1000000);    // imul rdx, rdx, 1000000
    B(REX_W, OP_MOV_STORE, MODRM(MOD_DISP8, RDX, RSI), 8);           // mov [rsi+8], rdx   (nanoseconds)
    B(OP_XOR, MODRM_RR(RAX, RAX));
    s_jmp(cg, sj, L_DONE);

    // ---- exit(code) ----
    s_label(cg, sj, L_EXIT);
    B(REX_W, OP_MOV_STORE, MODRM_RR(RDI, RCX));                      // mov rcx, rdi
    w_call_import(cg, IMP_EXIT_PROCESS);

    // ---- epilogue ----
    s_label(cg, sj, L_DONE);
    B(REX_W, OP_MOV_STORE, MODRM_RR(RBP, RSP));                      // mov rsp, rbp
    x_pop(cg, RBP);
    x_pop(cg, R13);
    x_pop(cg, R12);
    x_pop(cg, RDI);
    x_pop(cg, RSI);
    x_pop(cg, RBX);
    B(OP_RET);

    for (int i = 0; i < sj.jumps.count; i++)
    {
        fixup_t & f = sj.jumps[i];
        patch32(cg, f.pos, (uint32_t)(sj.labels[f.target] - (f.pos + 4)));
    }
    free(sj.jumps.items);
    return shim_offset;
}

// windows entry point: run global init, call main(0, null), ExitProcess(result)
static void gen_start_windows(codegen_t & cg)
{
    ir_t * ir = cg.ir;
    B(OP_CALL_REL32);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->init_index);
    b4(cg, 0);                       // call __global_init

    if (ir->runtime_init_index >= 0)
    {
        B(OP_CALL_REL32);            // call __runtime_init (no-op here: no signals)
        add_fixup(cg, fixup_t::FUNC_REL32, ir->runtime_init_index);
        b4(cg, 0);
    }

    B(OP_XOR, MODRM_RR(RAX, RAX));   // xor eax, eax
    x_push(cg, RAX);                 // push rax (argc = 0)
    x_push(cg, RAX);                 // push rax (argv = null)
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

    B(REX_W, OP_MOV_STORE, MODRM_RR(RAX, RCX));                    // mov rcx, rax
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_AND, RSP), (uint8_t)-16);  // and rsp, -16
    B(REX_W, OP_GRP1_IMM8, MODRM_RR(EXT_SUB, RSP), 0x20);          // sub rsp, 0x20 (shadow space)
    w_call_import(cg, IMP_EXIT_PROCESS);
}

// ---- PE writer ----------------------------------------------------------------

static void o1(list_t<uint8_t> & out, uint8_t v)  { push(out, v); }
static void o2(list_t<uint8_t> & out, uint16_t v) { o1(out, (uint8_t)v); o1(out, (uint8_t)(v >> 8)); }
static void o4(list_t<uint8_t> & out, uint32_t v) { for (int i = 0; i < 4; i++) o1(out, (uint8_t)(v >> (i * 8))); }
static void o8(list_t<uint8_t> & out, uint64_t v) { for (int i = 0; i < 8; i++) o1(out, (uint8_t)(v >> (i * 8))); }
static void opad(list_t<uint8_t> & out, int to)   { while (out.count < to) o1(out, 0); }
static void oname(list_t<uint8_t> & out, const char * s) // 8 byte section name
{
    for (int i = 0; i < 8; i++) o1(out, (uint8_t)(i < (int)strlen(s) ? s[i] : 0));
}

static uint32_t align_to(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }

static void compile_to_pe(ir_t * ir, const char * out_path)
{
    const uint64_t BASE      = 0x140000000ull;
    const uint32_t TEXT_RVA  = 0x1000;
    const uint32_t FILE_ALIGN = 0x200, SECT_ALIGN = 0x1000;

    // ---- code ----
    codegen_t cg = {};
    cg.ir = ir;
    cg.windows = true;
    cg.func_offsets  = allocate<int>(g_arena, ir->funcs.count);
    cg.label_offsets = allocate<int>(g_arena, ir->label_count ? ir->label_count : 1);

    gen_start_windows(cg);
    for (int i = 0; i < ir->funcs.count; i++)
        gen_func_code(cg, i);
    int shim_offset = gen_windows_shim(cg);

    // ---- .rdata: import table + string data ----
    list_t<uint8_t> rdata = {};
    int n = g_win_import_count;
    uint32_t rdata_rva = align_to(TEXT_RVA + (uint32_t)cg.code.count, SECT_ALIGN);
    uint32_t idt_off  = 0;                       // import directory (1 entry + null)
    uint32_t ilt_off  = 40;                      // import lookup table
    uint32_t iat_off  = ilt_off + (uint32_t)(n + 1) * 8;
    uint32_t name_off = iat_off + (uint32_t)(n + 1) * 8;

    // hint/name entry offsets (computed first so the tables can point at them)
    uint32_t hint_off[32];
    uint32_t at = name_off + 14; // "kernel32.dll\0" + pad to even
    for (int i = 0; i < n; i++)
    {
        hint_off[i] = at;
        at += 2 + (uint32_t)strlen(g_win_imports[i]) + 1;
        at = (at + 1) & ~1u;
    }
    uint32_t data_blob_off = align_to(at, 16);

    // import directory table
    o4(rdata, rdata_rva + ilt_off); o4(rdata, 0); o4(rdata, 0);
    o4(rdata, rdata_rva + name_off);
    o4(rdata, rdata_rva + iat_off);
    for (int i = 0; i < 5; i++) o4(rdata, 0); // null terminator entry

    // ilt + iat (identical before the loader patches the iat)
    for (int pass = 0; pass < 2; pass++)
    {
        for (int i = 0; i < n; i++) o8(rdata, rdata_rva + hint_off[i]);
        o8(rdata, 0);
    }

    // dll name
    const char * dll = "kernel32.dll";
    for (const char * c = dll; *c; c++) o1(rdata, (uint8_t)*c);
    o1(rdata, 0);
    opad(rdata, (int)name_off + 14);

    // hint/name entries
    for (int i = 0; i < n; i++)
    {
        opad(rdata, (int)hint_off[i]);
        o2(rdata, 0);
        for (const char * c = g_win_imports[i]; *c; c++) o1(rdata, (uint8_t)*c);
        o1(rdata, 0);
    }
    opad(rdata, (int)data_blob_off);
    for (int i = 0; i < ir->data.len; i++) o1(rdata, (uint8_t)ir->data.data[i]);

    // ---- layout ----
    uint32_t text_size  = (uint32_t)cg.code.count;
    uint32_t rdata_size = (uint32_t)rdata.count;
    uint32_t bss_rva    = align_to(rdata_rva + rdata_size, SECT_ALIGN);
    uint32_t bss_size   = (uint32_t)(ir->globals_size ? ir->globals_size : 16);
    uint32_t image_size = align_to(bss_rva + bss_size, SECT_ALIGN);
    uint32_t text_raw   = 0x400;
    uint32_t rdata_raw  = text_raw + align_to(text_size, FILE_ALIGN);

    // ---- fixups ----
    for (int i = 0; i < cg.fixups.count; i++)
    {
        fixup_t & f = cg.fixups[i];
        uint64_t addr = 0;
        switch (f.kind)
        {
            case fixup_t::FUNC_REL32:
                patch32(cg, f.pos, (uint32_t)(cg.func_offsets[f.target] - (f.pos + 4)));
                continue;
            case fixup_t::SHIM_REL32:
                patch32(cg, f.pos, (uint32_t)(shim_offset - (f.pos + 4)));
                continue;
            case fixup_t::DATA_REL32:
                patch32(cg, f.pos, (uint32_t)(rdata_rva + data_blob_off + (uint32_t)f.target
                                              - (TEXT_RVA + (uint32_t)f.pos + 4)));
                continue;
            case fixup_t::FUNC_ABS64:   addr = BASE + TEXT_RVA + (uint64_t)cg.func_offsets[f.target]; break;
            case fixup_t::DATA_ABS64:   addr = BASE + rdata_rva + data_blob_off + (uint64_t)f.target; break;
            case fixup_t::BSS_ABS64:    addr = BASE + bss_rva + (uint64_t)f.target; break;
            case fixup_t::IMPORT_ABS64: addr = BASE + rdata_rva + iat_off + (uint64_t)f.target * 8; break;
            default: continue;
        }
        for (int k = 0; k < 8; k++) cg.code[f.pos + k] = (uint8_t)(addr >> (k * 8));
    }

    // ---- assemble the file ----
    list_t<uint8_t> out = {};

    // dos header (0x40 bytes): just MZ + e_lfanew
    o2(out, 0x5A4D);
    opad(out, 0x3C);
    o4(out, 0x40);

    // pe signature + coff header
    o4(out, 0x00004550);          // "PE\0\0"
    o2(out, 0x8664);              // x86-64
    o2(out, 3);                   // 3 sections
    o4(out, 0);                   // timestamp
    o4(out, 0); o4(out, 0);       // symbol table
    o2(out, 240);                 // optional header size
    o2(out, 0x0023);              // executable | relocs stripped | large address aware

    // optional header
    o2(out, 0x20B);               // PE32+
    o1(out, 0); o1(out, 0);       // linker version
    o4(out, align_to(text_size, FILE_ALIGN));   // size of code
    o4(out, align_to(rdata_size, FILE_ALIGN));  // size of initialized data
    o4(out, 0);                   // size of uninitialized data (bss counted in image)
    o4(out, TEXT_RVA);            // entry point (start is emitted first)
    o4(out, TEXT_RVA);            // base of code
    o8(out, BASE);                // image base
    o4(out, SECT_ALIGN); o4(out, FILE_ALIGN);
    o2(out, 6); o2(out, 0);       // os version 6.0
    o2(out, 0); o2(out, 0);       // image version
    o2(out, 6); o2(out, 0);       // subsystem version 6.0
    o4(out, 0);                   // win32 version
    o4(out, image_size);
    o4(out, 0x400);               // size of headers
    o4(out, 0);                   // checksum
    o2(out, 3);                   // subsystem: console
    o2(out, 0x0100);              // dll characteristics: nx compatible
    o8(out, 0x100000); o8(out, 0x10000); // stack reserve / commit
    o8(out, 0x100000); o8(out, 0x1000);  // heap reserve / commit
    o4(out, 0);                   // loader flags
    o4(out, 16);                  // number of data directories
    for (int i = 0; i < 16; i++)
    {
        if (i == 1)       { o4(out, rdata_rva + idt_off); o4(out, 40); }           // imports
        else if (i == 12) { o4(out, rdata_rva + iat_off); o4(out, (uint32_t)(n + 1) * 8); } // iat
        else              { o4(out, 0); o4(out, 0); }
    }

    // section headers
    oname(out, ".text");
    o4(out, text_size); o4(out, TEXT_RVA);
    o4(out, align_to(text_size, FILE_ALIGN)); o4(out, text_raw);
    o4(out, 0); o4(out, 0); o4(out, 0);
    o4(out, 0x60000020);          // code | execute | read

    oname(out, ".rdata");
    o4(out, rdata_size); o4(out, rdata_rva);
    o4(out, align_to(rdata_size, FILE_ALIGN)); o4(out, rdata_raw);
    o4(out, 0); o4(out, 0); o4(out, 0);
    o4(out, 0x40000040);          // initialized data | read

    oname(out, ".bss");
    o4(out, bss_size); o4(out, bss_rva);
    o4(out, 0); o4(out, 0);       // no raw data
    o4(out, 0); o4(out, 0); o4(out, 0);
    o4(out, 0xC0000080);          // uninitialized data | read | write

    // raw section data
    opad(out, (int)text_raw);
    for (int i = 0; i < cg.code.count; i++) o1(out, cg.code[i]);
    opad(out, (int)rdata_raw);
    for (int i = 0; i < rdata.count; i++) o1(out, rdata[i]);
    opad(out, (int)(rdata_raw + align_to(rdata_size, FILE_ALIGN)));

    write_file_bytes(out_path, out);
    free(out.items);
    free(rdata.items);
    free(cg.code.items);
    free(cg.fixups.items);
}
