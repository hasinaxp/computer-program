#pragma once

// ============================================================================
//  link_coff.hpp
//
//  static linking for windows: COFF object files (.obj, .o) and archives
//  (.lib, .a: made by lib.exe, llvm-lib or llvm-ar) from MSVC or clang become
//  part of the PE executable. the counterpart of link.hpp (ELF), filling the
//  same tables: reading archives and pulling in their members is shared.
//
//      extern "./vendor/fast.lib" { int32 dot3(const int32 * a, const int32 * b) }
//
//  what objects leave undefined comes from dlls: the ones the program names
//  in extern blocks, then the UCRT (ucrtbase.dll) and kernel32. `__imp_f` (a
//  dllimport) is f's import slot; a plain call to f goes through a stub that
//  jumps through it. POSIX names find the UCRT's underscored ones (strdup ->
//  _strdup) as oldnames.lib does, and atexit is the UCRT's _crt_atexit.
//
//  the linker provides what MSVC's static runtime would: __chkstk, the /GS
//  cookie and its check, __isa_available, __ImageBase and _fltused.
//  .CRT$XI* and .CRT$XC* initializers (C constructors) run before main, in
//  name order.
//
//  dropped: debug info, .drectve, unwind tables (.pdata / .xdata: fine for C,
//  which doesn't unwind). COMDATs: the first definition is kept.
//  not supported: thread local variables, C++ exceptions, import libraries
//  (name the dll in an extern block instead), /bigobj objects.
// ============================================================================

#define PE_IMAGE_BASE 0x140000000ull

// COFF section flags
#define SCN_CODE        0x00000020u
#define SCN_BSS         0x00000080u
#define SCN_LNK_INFO    0x00000200u   // .drectve
#define SCN_LNK_REMOVE  0x00000800u
#define SCN_COMDAT      0x00001000u
#define SCN_NRELOC_OVFL 0x01000000u
#define SCN_DISCARDABLE 0x02000000u   // debug info
#define SCN_EXECUTE     0x20000000u

static const uint8_t * coff_header(link_t & L, int s) // a linked section's 40 byte header
{
    link_obj_t & o = L.objs[L.secs[s].obj];
    return o.bytes + 20 + lk16(o.bytes + 16) + (uint64_t)L.secs[s].index * 40;
}

static const char * coff_strtab(const uint8_t * b) { return (const char *)b + lk32(b + 8) + (uint64_t)lk32(b + 12) * 18; }

static const char * coff_sec_name(const uint8_t * b, const uint8_t * sh) // "/123": in the string table
{
    if (sh[0] == '/') return coff_strtab(b) + atoi(str_dup((const char *)sh + 1, 7));
    return str_dup((const char *)sh, (int)strnlen((const char *)sh, 8));
}

static bool coff_comdat(link_t & L, int s) { return s >= 0 && L.secs[s].obj >= 0 && (lk32(coff_header(L, s) + 36) & SCN_COMDAT); }

static void coff_object(link_t & L, const char * name, const uint8_t * b, uint64_t size)
{
    if (size >= 4 && lk16(b) == 0 && lk16(b + 2) == 0xffff)
        fatal("%s: an import library member or a /bigobj object: neither can be linked (for a dll's functions, "
              "name the dll in an extern block: extern \"name.dll\" { ... })", name);
    if (size < 20 || lk16(b) != 0x8664) fatal("%s: not an x86-64 COFF object file", name);
    link_obj_t o = {};
    o.name = name; o.bytes = b; o.size = size;
    int oi = L.objs.count;
    int nsec = lk16(b + 2);
    uint64_t shdr = 20 + lk16(b + 16), symoff = lk32(b + 8), nsym = lk32(b + 12);
    if (shdr + (uint64_t)nsec * 40 > size || symoff + nsym * 18 + 4 > size) fatal("%s: damaged COFF headers", name);
    const char * strtab = coff_strtab(b);

    push(o.secs, -1); // sections are numbered from 1
    for (int i = 0; i < nsec; i++)
    {
        const uint8_t * sh = b + shdr + (uint64_t)i * 40;
        const char * sname = coff_sec_name(b, sh);
        uint32_t flags = lk32(sh + 36), raw_size = lk32(sh + 16), raw = lk32(sh + 20);
        push(o.secs, -1);
        if (flags & (SCN_LNK_REMOVE | SCN_LNK_INFO | SCN_DISCARDABLE)) continue;
        if (str_eq(sname, ".pdata") || str_eq(sname, ".xdata")) continue;
        if (strncmp(sname, ".tls", 4) == 0 || strncmp(sname, ".CRT$XL", 7) == 0)
        {
            if (raw_size) fatal("%s: thread local variables (%s) can't be linked", name, sname);
            continue;
        }
        link_sec_t s = {};
        s.obj = oi; s.index = i; s.size = raw_size;
        int a = (flags >> 20) & 15;
        s.align = a ? 1ull << (a - 1) : 16;
        s.place = (flags & SCN_BSS) ? 2 : (flags & (SCN_CODE | SCN_EXECUTE)) ? 0 : 1;
        s.init = strncmp(sname, ".CRT$XI", 7) == 0 || strncmp(sname, ".CRT$XC", 7) == 0;
        if (s.place != 2)
        {
            if ((uint64_t)raw + raw_size > size) fatal("%s: damaged section %s", name, sname);
            s.bytes = b + raw;
        }
        o.secs[i + 1] = L.secs.count;
        if (s.init) push(L.inits, L.secs.count);
        push(L.secs, s);
    }
    push(L.objs, o); // now: coff_comdat below reads this object's section headers

    list_t<int> assoc = {}; // pairs: a section, the COMDAT section it goes with
    for (uint64_t k = 0; k < nsym; k++)
    {
        const uint8_t * s = b + symoff + k * 18;
        int naux = s[17];
        int16_t secn = (int16_t)lk16(s + 12);
        uint8_t cls = s[16];
        link_sym_t y = {};
        y.name = lk32(s) ? str_dup((const char *)s, (int)strnlen((const char *)s, 8)) : strtab + lk32(s + 4);
        y.obj = oi;
        y.value = lk32(s + 8);
        y.global = cls == 2 || cls == 105;  // external, weak external
        y.weak = cls == 105;                // shortcut: an unresolved one is 0, not its default; enough for C
        y.import = -1; y.plt = y.copy = y.got = -1;
        if (secn == -1) y.sec = -1;                                  // absolute
        else if (secn == -2) { y.sec = -6; y.global = false; }      // debug
        else if (secn == 0 && cls == 2 && y.value)                   // common: size in value
        {
            y.sec = -2;
            y.align = y.value >= 16 ? 16 : 8;
        }
        else if (secn == 0) y.sec = -3;
        else y.sec = secn < o.secs.count && o.secs[secn] >= 0 ? o.secs[secn] : -6; // -6: in a section not linked
        if (cls == 3 && naux && secn > 0 && s[18 + 14] == 5 && secn < o.secs.count) // a section's aux: associative COMDAT
        {
            push(assoc, (int)secn);
            push(assoc, (int)lk16(s + 18 + 12));
        }
        int idx = L.syms.count;
        push(L.syms, y);
        for (int x = 0; x <= naux; x++) push(L.objs[oi].syms, idx); // aux records take symbol slots too
        k += naux;
        if (!y.global || !*y.name) continue;
        int prev = link_find(L, y.name);
        if (prev < 0) { strmap_put(L.global, y.name, idx); continue; }
        link_sym_t & p = L.syms[prev];
        // as link.hpp: a definition wins over a reference, a strong one over a
        // weak or common one; of two COMDATs the first stays, the other's section goes
        if (y.sec == -3) { L.syms[idx].sec = -4; continue; }
        if (p.sec == -2 && y.sec == -2)
        {
            if (y.value > p.value) p.value = y.value;
            if (y.align > p.align) p.align = y.align;
            L.syms[idx].sec = -4;
            continue;
        }
        if (p.sec == -3 || (p.weak && !y.weak) || (p.sec == -2 && y.sec != -2)) { p.sec = -4; strmap_put(L.global, y.name, idx); continue; }
        if (y.weak || y.sec == -2) { L.syms[idx].sec = -4; continue; }
        if (coff_comdat(L, y.sec)) { L.secs[y.sec].place = -1; L.syms[idx].sec = -4; continue; }
        if (coff_comdat(L, p.sec)) { L.secs[p.sec].place = -1; p.sec = -4; strmap_put(L.global, y.name, idx); continue; }
        fatal("'%s' is defined twice: in %s and in %s", y.name, L.objs.count > p.obj ? L.objs[p.obj].name : name, name);
    }
    for (int i = 0; i + 1 < assoc.count; i += 2) // goes with a dropped COMDAT: dropped too
    {
        int s = o.secs[assoc[i]], with = assoc[i + 1] < o.secs.count ? o.secs[assoc[i + 1]] : -1;
        if (s >= 0 && (with < 0 || L.secs[with].place < 0)) L.secs[s].place = -1;
    }
    free(assoc.items);
}

// ---- what MSVC's static runtime would provide ----------------------------------

static const uint8_t g_coff_rt[88] = {
    // __chkstk (0): touch every page of a frame of rax bytes below the caller's rsp
    // (windows commits the stack one guard page at a time); rsp is left alone
    0x51,                                     // push rcx
    0x50,                                     // push rax
    0x48, 0x3D, 0x00, 0x10, 0x00, 0x00,       // cmp rax, 4096
    0x48, 0x8D, 0x4C, 0x24, 0x18,             // lea rcx, [rsp+24]   (the caller's rsp)
    0x72, 0x18,                               // jb last
    0x48, 0x81, 0xE9, 0x00, 0x10, 0x00, 0x00, // page: sub rcx, 4096
    0x48, 0x85, 0x09,                         // test [rcx], rcx
    0x48, 0x2D, 0x00, 0x10, 0x00, 0x00,       // sub rax, 4096
    0x48, 0x3D, 0x00, 0x10, 0x00, 0x00,       // cmp rax, 4096
    0x77, 0xE8,                               // ja page
    0x48, 0x29, 0xC1,                         // last: sub rcx, rax
    0x48, 0x85, 0x09,                         // test [rcx], rcx
    0x58,                                     // pop rax
    0x59,                                     // pop rcx
    0xC3,                                     // ret
    // __security_check_cookie (48): rcx = the cookie a /GS function saved
    0x48, 0x3B, 0x0D, 0x11, 0x00, 0x00, 0x00, // cmp rcx, [rip + 17]  (the cookie, at 72)
    0x75, 0x01,                               // jne fail
    0xC3,                                     // ret
    0xB9, 0x02, 0x00, 0x00, 0x00,             // fail: mov ecx, FAST_FAIL_STACK_COOKIE_CHECK_FAILURE
    0xCD, 0x29,                               // int 0x29 (__fastfail: ends the process)
    0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
    // __security_cookie (72). shortcut: a fixed value (MSVC's default) where
    // the CRT would randomize it at startup; randomize it if /GS code matters
    0x32, 0xA2, 0xDF, 0x2D, 0x99, 0x2B, 0x00, 0x00,
    // __isa_available (80): what the msvc vectorizer may use. 1: SSE2, which
    // every x64 cpu has (the CRT would detect AVX and up; the code then just
    // takes its SSE2 path)
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

// define the runtime symbols objects use and nothing defines
static void coff_runtime(link_t & L)
{
    static const struct { const char * name; int at; } rt[] = {
        { "__chkstk", 0 }, { "__security_check_cookie", 48 }, { "__security_cookie", 72 }, { "__isa_available", 80 } };
    int sec = -1;
    for (int i = 0; i < L.syms.count; i++)
    {
        link_sym_t & y = L.syms[i];
        if (!y.global || y.sec != -3 || link_find(L, y.name) != i) continue;
        if (str_eq(y.name, "__ImageBase")) { y.sec = -1; y.value = PE_IMAGE_BASE; continue; }
        if (str_eq(y.name, "_fltused")) { y.sec = -1; y.value = 0x9875; continue; } // only has to exist
        for (size_t k = 0; k < sizeof(rt) / sizeof(rt[0]); k++)
        {
            if (!str_eq(y.name, rt[k].name)) continue;
            if (sec < 0)
            {
                link_sec_t s = {};
                s.obj = -1; s.index = -1; s.bytes = g_coff_rt; s.size = sizeof(g_coff_rt); s.align = 16; s.place = 0;
                sec = L.secs.count;
                push(L.secs, s);
            }
            y.sec = sec;
            y.value = (uint64_t)rt[k].at;
        }
    }
}

// the dll that exports `name` (*as: the name it has there), or null
static c_lib_t * coff_dll_of(ir_t * ir, const char * name, const char ** as)
{
    list_t<c_lib_t *> libs = {};
    for (int k = 0; k < g_c_libs.count; k++) // the program's own dlls (when they could be checked)
        if (g_c_libs[k]->path && !c_is_static_lib(g_c_libs[k]->spec)) push(libs, g_c_libs[k]);
    c_lib_t * ucrt = c_find_lib(ir, "c", ".", src_pos_t{}, false);
    push(libs, ucrt);
    push(libs, c_find_lib(ir, "kernel32", ".", src_pos_t{}, false));
    // shortcut: on a non-windows host the dlls can't be read, so everything
    // unclaimed is taken to be the UCRT's (kernel32 functions included)
    c_lib_t * found = 0;
    for (int k = 0; k < libs.count && !found; k++)
        if (c_lib_has(libs[k], name) || win_stdio_of(libs[k]->needed, name)) found = libs[k];
    free(libs.items);
    *as = name;
    if (found) return found;
    const char * alias = str_eq(name, "atexit") ? "_crt_atexit" : str_format("_%s", name); // oldnames
    if (c_lib_has(ucrt, alias)) { *as = alias; return ucrt; }
    return 0;
}

// the relocations of section s: the first one and how many
static const uint8_t * coff_relocs(link_t & L, int s, uint64_t * n)
{
    link_obj_t & o = L.objs[L.secs[s].obj];
    const uint8_t * sh = coff_header(L, s);
    uint64_t roff = lk32(sh + 24);
    *n = lk16(sh + 32);
    if ((lk32(sh + 36) & SCN_NRELOC_OVFL) && *n == 0xffff) { *n = lk32(o.bytes + roff) - 1; roff += 10; } // the count is in the first
    if (roff + *n * 10 > o.size) fatal("%s: damaged relocations", o.name);
    return o.bytes + roff;
}

// the symbol relocation r of object `obj` refers to (the global, for a global's name)
static link_sym_t & coff_target(link_t & L, int obj, const uint8_t * r)
{
    link_obj_t & o = L.objs[obj];
    uint32_t symi = lk32(r + 4);
    if (symi >= (uint32_t)o.syms.count) fatal("%s: bad symbol in a relocation", o.name);
    link_sym_t & y = L.syms[o.syms[symi]];
    if (y.global && *y.name) { int g = link_find(L, y.name); if (g >= 0) return L.syms[g]; }
    return y;
}

// per symbol: does a linked section refer to it? what only dropped sections
// use (__GSHandlerCheck from unwind tables) needs no definition
static bool * coff_used(link_t & L)
{
    bool * used = allocate<bool>(g_arena, L.syms.count + 1);
    for (int s = 0; s < L.secs.count; s++)
    {
        if (L.secs[s].obj < 0 || L.secs[s].place < 0) continue;
        uint64_t n;
        const uint8_t * r = coff_relocs(L, s, &n);
        for (uint64_t k = 0; k < n; k++, r += 10)
            if (lk16(r + 8) != 0) used[&coff_target(L, L.secs[s].obj, r) - L.syms.items] = true;
    }
    return used;
}

// ---- phase 1: before code generation ------------------------------------------

// read the objects and archives the program's C functions come from, pull in
// what they need, check every function is there, and bind what is still
// undefined to dlls (new c_imports)
static void coff_load(link_t & L, ir_t * ir)
{
    list_t<const char *> wanted = {}, files = {};
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        const c_import_t & c = ir->c_imports[i];
        if (!c_import_static(c)) continue;
        bool seen = false;
        for (int k = 0; k < files.count; k++) seen |= str_eq(files[k], c.lib);
        if (!seen) push(files, c.lib);
        push(wanted, c.name);
    }
    if (!files.count) return;
    L.any = true;
    for (int i = 0; i < files.count; i++)
    {
        list_t<uint8_t> * f = allocate<list_t<uint8_t>>(g_arena);
        if (!c_read_file(files[i], *f)) fatal("can't read '%s'", files[i]);
        if (f->count >= 8 && memcmp(f->items, "!<arch>\n", 8) == 0) { free(f->items); link_archive(L, files[i]); continue; }
        push(L.files, f);
        const char * base = strrchr(files[i], '/') ? strrchr(files[i], '/') + 1 : files[i];
        coff_object(L, base, f->items, (uint64_t)f->count);
    }
    link_pull(L, wanted);
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        const c_import_t & c = ir->c_imports[i];
        if (!c_import_static(c)) continue;
        int s = link_find(L, c.name);
        if (s < 0 || L.syms[s].sec == -3) fatal("C function '%s' is not defined in %s", c.name, c.lib);
    }
    coff_runtime(L);
    bool * used = coff_used(L);
    for (int i = 0; i < L.syms.count; i++)
    {
        link_sym_t & y = L.syms[i];
        if (!y.global || y.sec != -3 || link_find(L, y.name) != i || !used[i]) continue;
        const char * want = strncmp(y.name, "__imp_", 6) == 0 ? y.name + 6 : y.name, * as = want;
        c_lib_t * lib = coff_dll_of(ir, want, &as);
        if (!lib)
        {
            if (y.weak) { y.sec = -1; y.value = 0; continue; }
            fatal("undefined symbol '%s' (needed by %s): define it, or name the dll it is in with extern \"name.dll\" { ... }%s",
                  y.name, L.objs[y.obj].name, strncmp(y.name, "_tls", 4) == 0 ? " (thread local variables can't be linked)" : "");
        }
        y.import = c_import_index(ir, lib->needed, as, false);
    }
    free(wanted.items); free(files.items);
}

// ---- phase 2: placing and relocating ----------------------------------------------

static bool coff_is_iat(const link_sym_t & y) { return strncmp(y.name, "__imp_", 6) == 0; }

// sizes and offsets of everything linked, the stubs for imported functions,
// and the constructor runner; fills L.text / L.data
static void coff_layout(link_t & L)
{
    uint64_t at[3] = { 0, 0, 0 };
    for (int i = 0; i < L.secs.count; i++)
    {
        link_sec_t & s = L.secs[i];
        if (s.place < 0) continue;
        at[s.place] = (at[s.place] + s.align - 1) & ~(s.align - 1);
        s.off = at[s.place];
        at[s.place] += s.size;
    }
    for (int i = 0; i < L.syms.count; i++) // common symbols: zero filled
    {
        link_sym_t & y = L.syms[i];
        if (y.sec != -2) continue;
        at[2] = (at[2] + y.align - 1) & ~(y.align - 1);
        y.addr = at[2];
        at[2] += y.value;
    }
    at[0] = (at[0] + 7) & ~7ull;
    for (int i = 0; i < L.syms.count; i++) // a call to a dll function: jmp [its slot]
        if (L.syms[i].import >= 0 && !coff_is_iat(L.syms[i])) { L.syms[i].plt = (int)at[0]; at[0] += 8; }

    // constructors: the C initializers (.CRT$XI*) before the C++ style ones
    // (.CRT$XC*), each group in name order, as MSVC's runtime runs them
    for (int i = 1; i < L.inits.count; i++)
        for (int k = i; k > 0; k--)
        {
            const char * a = coff_sec_name(L.objs[L.secs[L.inits[k - 1]].obj].bytes, coff_header(L, L.inits[k - 1]));
            const char * c = coff_sec_name(L.objs[L.secs[L.inits[k]].obj].bytes, coff_header(L, L.inits[k]));
            if ((a[6] == 'C' && c[6] == 'I') || (a[6] == c[6] && strcmp(a, c) > 0))
            { int t = L.inits[k]; L.inits[k] = L.inits[k - 1]; L.inits[k - 1] = t; }
        }
    int entries = 0;
    for (int i = 0; i < L.inits.count; i++) if (L.secs[L.inits[i]].place >= 0) entries += (int)(L.secs[L.inits[i]].size / 8);
    L.init_stub = -1;
    if (entries)
    {
        at[0] = (at[0] + 15) & ~15ull;
        L.init_stub = (int)at[0];
        at[0] += 12 + 20 * (uint64_t)entries + 5;
    }
    for (int p = 0; p < 2; p++) { list_t<uint8_t> & b = p ? L.data : L.text; for (uint64_t k = 0; k < at[p]; k++) push(b, (uint8_t)(p ? 0 : 0xCC)); }
    L.bss = at[2];
    for (int i = 0; i < L.secs.count; i++)
        if (L.secs[i].place == 0 || L.secs[i].place == 1)
            memcpy((L.secs[i].place ? L.data : L.text).items + L.secs[i].off, L.secs[i].bytes, L.secs[i].size);
}

// a symbol's final address. slot: per c_import, the address of its import slot
static uint64_t coff_sym_addr(link_t & L, link_sym_t & y, const uint64_t * slot, const char * from)
{
    if (y.import >= 0) return coff_is_iat(y) ? slot[y.import] : L.text_vaddr + (uint64_t)y.plt;
    if (y.sec == -2) return L.bss_vaddr + y.addr;
    if (y.sec == -1) return y.value;
    if (y.sec < 0 || L.secs[y.sec].place < 0)
        fatal("%s: refers to '%s', which is in a section that isn't linked (debug info, unwind tables, "
              "or a duplicate COMDAT)", from, y.name);
    return link_sec_addr(L, y.sec) + y.value;
}

// after link_place: the stubs, the constructor runner and every relocation
static void coff_relocate(link_t & L, const uint64_t * slot)
{
    for (int i = 0; i < L.syms.count; i++)
    {
        link_sym_t & y = L.syms[i];
        if (y.plt < 0) continue;
        uint8_t * p = L.text.items + y.plt;
        uint32_t d = (uint32_t)(slot[y.import] - (L.text_vaddr + (uint64_t)y.plt + 6));
        p[0] = 0xFF; p[1] = 0x25; memcpy(p + 2, &d, 4); // jmp [rip + disp32]
    }
    if (L.init_stub >= 0)
    {
        // push rbp; mov rbp, rsp; and rsp, -16; sub rsp, 32  (the microsoft abi's shadow space)
        // per entry: mov rax, &entry; mov rax, [rax]; test rax, rax; jz +2; call rax
        // mov rsp, rbp; pop rbp; ret
        uint8_t * p = L.text.items + L.init_stub;
        const uint8_t enter[12] = { 0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xE4, 0xF0, 0x48, 0x83, 0xEC, 0x20 };
        memcpy(p, enter, 12); p += 12;
        for (int i = 0; i < L.inits.count; i++)
        {
            if (L.secs[L.inits[i]].place < 0) continue;
            for (uint64_t k = 0; k + 8 <= L.secs[L.inits[i]].size; k += 8)
            {
                uint64_t entry = link_sec_addr(L, L.inits[i]) + k;
                *p++ = 0x48; *p++ = 0xB8; memcpy(p, &entry, 8); p += 8;
                const uint8_t call[10] = { 0x48, 0x8B, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x02, 0xFF, 0xD0 };
                memcpy(p, call, 10); p += 10;
            }
        }
        const uint8_t leave[5] = { 0x48, 0x89, 0xEC, 0x5D, 0xC3 };
        memcpy(p, leave, 5);
    }

    for (int si = 0; si < L.secs.count; si++)
    {
        link_sec_t & ts = L.secs[si];
        if (ts.obj < 0 || ts.place < 0 || ts.place == 2) continue;
        link_obj_t & o = L.objs[ts.obj];
        uint64_t nrel;
        const uint8_t * rel = coff_relocs(L, si, &nrel);
        uint8_t * base = (ts.place ? L.data : L.text).items + ts.off;
        uint64_t sec_addr = link_sec_addr(L, si);
        for (uint64_t k = 0; k < nrel; k++)
        {
            const uint8_t * r = rel + k * 10;
            uint32_t off = lk32(r), type = lk16(r + 8);
            if (type == 0) continue; // IMAGE_REL_AMD64_ABSOLUTE
            link_sym_t * y = &coff_target(L, ts.obj, r);
            if ((uint64_t)off + (type == 1 ? 8 : 4) > ts.size) fatal("%s: relocation outside its section", o.name);
            uint64_t S = coff_sym_addr(L, *y, slot, o.name), P = sec_addr + off;
            uint8_t * at = base + off;
            if (type == 1) { uint64_t v = lk64(at) + S; memcpy(at, &v, 8); continue; } // ADDR64 (addend in place)
            int64_t v;
            if (type == 2) v = (int64_t)(lk32(at) + S);                               // ADDR32
            else if (type == 3) v = (int64_t)(lk32(at) + S - PE_IMAGE_BASE);          // ADDR32NB: an rva
            else if (type >= 4 && type <= 9) v = (int32_t)lk32(at) + (int64_t)(S - (P + 4 + (type - 4))); // REL32, REL32_1..5
            else fatal("%s: relocation type %u is not supported (thread locals and the like)", o.name, type);
            bool relative = type >= 4;
            if (relative ? (v < INT32_MIN || v > INT32_MAX) : (uint64_t)v > 0xffffffffull)
                fatal("%s: a reference to '%s' is out of reach of its 32 bit relocation", o.name, y->name);
            uint32_t w = (uint32_t)v;
            memcpy(at, &w, 4);
        }
    }
}
