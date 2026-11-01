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

// kernel32 imports, in IAT order
static const char * g_win_imports[] = {
    "ExitProcess",    // 0
    "GetStdHandle",   // 1
    "WriteFile",      // 2
    "ReadFile",       // 3
    "CreateFileA",    // 4
    "CloseHandle",    // 5
    "VirtualAlloc",   // 6
    "Sleep",          // 7
    "GetTickCount64", // 8
    "GetSystemTimeAsFileTime", // 9
};
static const int g_win_import_count = sizeof(g_win_imports) / sizeof(g_win_imports[0]);

// call a kernel32 import: mov rax, <&IAT[i]> ; call [rax]
static void w_call_import(codegen_t & cg, int import_index)
{
    B(0x48, 0xB8);
    add_fixup(cg, fixup_t::IMPORT_ABS64, import_index);
    b8(cg, 0);
    B(0xFF, 0x10);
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

static void s_jump(codegen_t & cg, shim_jumps_t & sj, uint8_t op1, uint8_t op2, int label)
{
    if (op1) b1(cg, op1);
    b1(cg, op2);
    fixup_t f = { fixup_t::LABEL_REL32, cg.code.count, label };
    push(sj.jumps, f);
    b4(cg, 0);
}
static void s_label(codegen_t & cg, shim_jumps_t & sj, int label) { sj.labels[label] = cg.code.count; }

static int gen_windows_shim(codegen_t & cg)
{
    int shim_offset = cg.code.count;
    shim_jumps_t sj = {};

    // prologue: save non-volatile registers, align, 0x40 of scratch/shadow
    B(0x53);                   // push rbx
    B(0x56);                   // push rsi
    B(0x57);                   // push rdi
    B(0x41, 0x54);             // push r12
    B(0x41, 0x55);             // push r13
    B(0x55);                   // push rbp
    B(0x48, 0x89, 0xE5);       // mov rbp, rsp
    B(0x48, 0x83, 0xE4, 0xF0); // and rsp, -16
    B(0x48, 0x83, 0xEC, 0x40); // sub rsp, 0x40
    B(0x48, 0x89, 0xC3);       // mov rbx, rax    (number)
    B(0x49, 0x89, 0xD4);       // mov r12, rdx    (arg 3)
    B(0x4D, 0x89, 0xD5);       // mov r13, r10    (arg 4; rdi/rsi survive ms-abi calls)

    // dispatch on the syscall number
    B(0x48, 0x83, 0xFB, 0x01); s_jump(cg, sj, 0x0F, 0x84, L_WRITE);  // write
    B(0x48, 0x83, 0xFB, 0x00); s_jump(cg, sj, 0x0F, 0x84, L_READ);   // read
    B(0x48, 0x83, 0xFB, 0x02); s_jump(cg, sj, 0x0F, 0x84, L_OPEN);   // open
    B(0x48, 0x83, 0xFB, 0x03); s_jump(cg, sj, 0x0F, 0x84, L_CLOSE);  // close
    B(0x48, 0x83, 0xFB, 0x09); s_jump(cg, sj, 0x0F, 0x84, L_MMAP);   // mmap
    B(0x48, 0x83, 0xFB, 0x0A); s_jump(cg, sj, 0x0F, 0x84, L_RET0);   // mprotect
    B(0x48, 0x83, 0xFB, 0x23); s_jump(cg, sj, 0x0F, 0x84, L_SLEEP);  // nanosleep
    B(0x48, 0x81, 0xFB, 0xE4, 0x00, 0x00, 0x00); s_jump(cg, sj, 0x0F, 0x84, L_TIME); // clock_gettime
    B(0x48, 0x83, 0xFB, 0x3C); s_jump(cg, sj, 0x0F, 0x84, L_EXIT);   // exit
    B(0x48, 0x81, 0xFB, 0xE7, 0x00, 0x00, 0x00); s_jump(cg, sj, 0x0F, 0x84, L_EXIT); // exit_group
    B(0x48, 0xC7, 0xC0, 0xDA, 0xFF, 0xFF, 0xFF); // mov rax, -38 (ENOSYS)
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- write(fd, buf, n) ----
    s_label(cg, sj, L_WRITE);
    B(0x48, 0x83, 0xFF, 0x03); s_jump(cg, sj, 0x0F, 0x83, L_WFD);    // fd >= 3: a real handle
    B(0xB9, 0xF6, 0xFF, 0xFF, 0xFF);                                 // mov ecx, -10
    B(0x29, 0xF9);                                                   // sub ecx, edi (0/1/2 -> -10/-11/-12)
    w_call_import(cg, 1);                                            // GetStdHandle
    s_jump(cg, sj, 0, 0xE9, L_WGO);
    s_label(cg, sj, L_WFD);
    B(0x48, 0x89, 0xF8);                                             // mov rax, rdi
    s_label(cg, sj, L_WGO);
    B(0x48, 0x89, 0xC1);                                             // mov rcx, rax  (handle)
    B(0x48, 0x89, 0xF2);                                             // mov rdx, rsi  (buffer)
    B(0x4D, 0x89, 0xE0);                                             // mov r8, r12   (count)
    B(0x4C, 0x8D, 0x4C, 0x24, 0x30);                                 // lea r9, [rsp+0x30]
    B(0x48, 0xC7, 0x44, 0x24, 0x30, 0x00, 0x00, 0x00, 0x00);         // [rsp+0x30] = 0 (&written)
    B(0x48, 0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00);         // [rsp+0x20] = 0 (overlapped)
    w_call_import(cg, 2);                                            // WriteFile
    B(0x48, 0x8B, 0x44, 0x24, 0x30);                                 // mov rax, [rsp+0x30]
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- read(fd, buf, n) ----
    s_label(cg, sj, L_READ);
    B(0x48, 0x83, 0xFF, 0x03); s_jump(cg, sj, 0x0F, 0x83, L_RFD);
    B(0xB9, 0xF6, 0xFF, 0xFF, 0xFF);
    B(0x29, 0xF9);
    w_call_import(cg, 1);                                            // GetStdHandle
    s_jump(cg, sj, 0, 0xE9, L_RGO);
    s_label(cg, sj, L_RFD);
    B(0x48, 0x89, 0xF8);
    s_label(cg, sj, L_RGO);
    B(0x48, 0x89, 0xC1);
    B(0x48, 0x89, 0xF2);
    B(0x4D, 0x89, 0xE0);
    B(0x4C, 0x8D, 0x4C, 0x24, 0x30);
    B(0x48, 0xC7, 0x44, 0x24, 0x30, 0x00, 0x00, 0x00, 0x00);
    B(0x48, 0xC7, 0x44, 0x24, 0x20, 0x00, 0x00, 0x00, 0x00);
    w_call_import(cg, 3);                                            // ReadFile
    B(0x48, 0x8B, 0x44, 0x24, 0x30);
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- open(path, flags, mode) ----
    s_label(cg, sj, L_OPEN);
    B(0xBA, 0x00, 0x00, 0x00, 0x80);                                 // mov edx, GENERIC_READ
    B(0xF7, 0xC6, 0x03, 0x00, 0x00, 0x00);                           // test esi, O_WRONLY|O_RDWR
    B(0x74, 0x05);                                                   // jz +5
    B(0xBA, 0x00, 0x00, 0x00, 0xC0);                                 // mov edx, GENERIC_READ|WRITE
    B(0xB8, 0x03, 0x00, 0x00, 0x00);                                 // mov eax, OPEN_EXISTING
    B(0xF7, 0xC6, 0x40, 0x00, 0x00, 0x00);                           // test esi, O_CREAT
    B(0x74, 0x05);                                                   // jz +5
    B(0xB8, 0x02, 0x00, 0x00, 0x00);                                 // mov eax, CREATE_ALWAYS
    B(0x48, 0x89, 0x44, 0x24, 0x20);                                 // [rsp+0x20] = disposition
    B(0x48, 0xC7, 0x44, 0x24, 0x28, 0x80, 0x00, 0x00, 0x00);         // [rsp+0x28] = FILE_ATTRIBUTE_NORMAL
    B(0x48, 0xC7, 0x44, 0x24, 0x30, 0x00, 0x00, 0x00, 0x00);         // [rsp+0x30] = no template
    B(0x48, 0x89, 0xF9);                                             // mov rcx, rdi (path)
    B(0x41, 0xB8, 0x03, 0x00, 0x00, 0x00);                           // mov r8d, share read|write
    B(0x45, 0x31, 0xC9);                                             // xor r9d, r9d (security)
    w_call_import(cg, 4);                                            // CreateFileA (-1 on failure)
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- close(fd) ----
    s_label(cg, sj, L_CLOSE);
    B(0x48, 0x89, 0xF9);                                             // mov rcx, rdi
    w_call_import(cg, 5);                                            // CloseHandle
    B(0x31, 0xC0);
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- mmap(0, size, ...) -> VirtualAlloc(0, size, commit|reserve, rwx) ----
    s_label(cg, sj, L_MMAP);
    B(0x48, 0x31, 0xC9);                                             // xor rcx, rcx
    B(0x48, 0x89, 0xF2);                                             // mov rdx, rsi (size)
    B(0x41, 0xB8, 0x00, 0x30, 0x00, 0x00);                           // mov r8d, 0x3000
    B(0x41, 0xB9, 0x40, 0x00, 0x00, 0x00);                           // mov r9d, PAGE_EXECUTE_READWRITE
    w_call_import(cg, 6);                                            // VirtualAlloc
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- mprotect and friends: succeed silently ----
    s_label(cg, sj, L_RET0);
    B(0x31, 0xC0);
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- nanosleep(ts) -> Sleep(ms) ----
    s_label(cg, sj, L_SLEEP);
    B(0x4C, 0x8B, 0x07);                                             // mov r8, [rdi]      (seconds)
    B(0x4D, 0x69, 0xC0, 0xE8, 0x03, 0x00, 0x00);                     // imul r8, r8, 1000
    B(0x48, 0x8B, 0x47, 0x08);                                       // mov rax, [rdi+8]   (nanoseconds)
    B(0x49, 0xC7, 0xC1, 0x40, 0x42, 0x0F, 0x00);                     // mov r9, 1000000
    B(0x48, 0x99);                                                   // cqo
    B(0x49, 0xF7, 0xF9);                                             // idiv r9
    B(0x4C, 0x01, 0xC0);                                             // add rax, r8
    B(0x48, 0x89, 0xC1);                                             // mov rcx, rax
    w_call_import(cg, 7);                                            // Sleep
    B(0x31, 0xC0);
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- clock_gettime(clk, ts) ----
    //   clk 0 (realtime)  -> GetSystemTimeAsFileTime (unix epoch conversion)
    //   otherwise         -> GetTickCount64 (monotonic-ish milliseconds)
    s_label(cg, sj, L_TIME);
    B(0x48, 0x85, 0xFF);                                             // test rdi, rdi
    s_jump(cg, sj, 0x0F, 0x85, L_TMONO);                             // jnz -> monotonic
    B(0x48, 0x8D, 0x4C, 0x24, 0x30);                                 // lea rcx, [rsp+0x30]
    w_call_import(cg, 9);                                            // GetSystemTimeAsFileTime
    B(0x48, 0x8B, 0x44, 0x24, 0x30);                                 // mov rax, [rsp+0x30]
    B(0x49, 0xB9); b8(cg, 116444736000000000ull);                    // mov r9, epoch delta (100ns units)
    B(0x4C, 0x29, 0xC8);                                             // sub rax, r9
    B(0x49, 0xC7, 0xC1, 0x80, 0x96, 0x98, 0x00);                     // mov r9, 10000000
    B(0x31, 0xD2);                                                   // xor edx, edx
    B(0x49, 0xF7, 0xF1);                                             // div r9  (rax=sec, rdx=rem 100ns)
    B(0x48, 0x89, 0x06);                                             // mov [rsi], rax
    B(0x48, 0x6B, 0xD2, 0x64);                                       // imul rdx, rdx, 100
    B(0x48, 0x89, 0x56, 0x08);                                       // mov [rsi+8], rdx
    B(0x31, 0xC0);
    s_jump(cg, sj, 0, 0xE9, L_DONE);
    s_label(cg, sj, L_TMONO);
    w_call_import(cg, 8);                                            // GetTickCount64 (ms)
    B(0x49, 0xC7, 0xC1, 0xE8, 0x03, 0x00, 0x00);                     // mov r9, 1000
    B(0x31, 0xD2);                                                   // xor edx, edx
    B(0x49, 0xF7, 0xF1);                                             // div r9
    B(0x48, 0x89, 0x06);                                             // mov [rsi], rax     (seconds)
    B(0x48, 0x69, 0xD2, 0x40, 0x42, 0x0F, 0x00);                     // imul rdx, rdx, 1000000
    B(0x48, 0x89, 0x56, 0x08);                                       // mov [rsi+8], rdx   (nanoseconds)
    B(0x31, 0xC0);
    s_jump(cg, sj, 0, 0xE9, L_DONE);

    // ---- exit(code) ----
    s_label(cg, sj, L_EXIT);
    B(0x48, 0x89, 0xF9);                                             // mov rcx, rdi
    w_call_import(cg, 0);                                            // ExitProcess

    // ---- epilogue ----
    s_label(cg, sj, L_DONE);
    B(0x48, 0x89, 0xEC);       // mov rsp, rbp
    B(0x5D);                   // pop rbp
    B(0x41, 0x5D);             // pop r13
    B(0x41, 0x5C);             // pop r12
    B(0x5F);                   // pop rdi
    B(0x5E);                   // pop rsi
    B(0x5B);                   // pop rbx
    B(0xC3);                   // ret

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
    B(0xE8);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->init_index);
    b4(cg, 0);                       // call __global_init

    if (ir->runtime_init_index >= 0)
    {
        B(0xE8);                     // call __runtime_init (no-op here: no signals)
        add_fixup(cg, fixup_t::FUNC_REL32, ir->runtime_init_index);
        b4(cg, 0);
    }

    B(0x31, 0xC0);                   // xor eax, eax
    B(0x50);                         // push rax (argc = 0)
    B(0x50);                         // push rax (argv = null)
    B(0xE8);
    add_fixup(cg, fixup_t::FUNC_REL32, ir->main_index);
    b4(cg, 0);                       // call main
    x_add_rsp(cg, 16);

    B(0x48, 0x89, 0xC1);             // mov rcx, rax
    B(0x48, 0x83, 0xE4, 0xF0);       // and rsp, -16
    B(0x48, 0x83, 0xEC, 0x20);       // sub rsp, 0x20 (shadow space)
    w_call_import(cg, 0);            // ExitProcess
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
