#pragma once

// ============================================================================
//  link.hpp
//
//  static linking: C object files (.o) and archives (.a) become part of the
//  executable - cpc is its own linker, nothing else is run.
//
//      extern "./vendor/libsum.a" { int sum(int * xs, int n) }
//
//  what is linked: every .o named; from an archive, the members that define
//  a symbol something needs (the program's extern functions, then whatever
//  those members need, until nothing new is pulled in).
//
//  where it goes: executable sections after the program's code, the rest of
//  the data after its data, zero filled sections (and common symbols) after
//  its globals.
//
//  what objects leave undefined comes from shared libraries: the ones the
//  program names in extern blocks, then the C runtime (libc, libm, libpthread,
//  libdl) - a C library usually needs libc. a function is called through a
//  small stub that jumps through its GOT slot; data a non-PIC object
//  addresses directly (stdout) is copied into the executable by the loader
//  (a copy relocation), as a system linker would do.
//
//  .init_array functions (constructors) run before main. not supported:
//  thread local variables, .fini_array, C++ exceptions' unwinding tables.
// ============================================================================

struct link_sec_t
{
    int        obj;       // which object
    int        index;     // its section index there
    const uint8_t * bytes; // contents (0: zero filled)
    uint64_t   size;
    uint64_t   align;
    int        place;     // 0 text, 1 data, 2 bss, -1 not linked
    uint64_t   off;       // offset within its place
    bool       init;      // .init_array: pointers to run before main
};

struct link_sym_t
{
    const char * name;
    int        obj;
    int        sec;       // a link_sec_t index; -1 absolute, -2 common, -3 undefined,
                          //   -4 a reference to a global defined elsewhere, -5 _GLOBAL_OFFSET_TABLE_
    uint64_t   value;     // within its section (absolute: the value; common: the size)
    uint64_t   size;
    uint64_t   align;     // common: its alignment
    bool       weak;
    bool       global;
    uint64_t   addr;      // its final address
    int        import;    // a shared library's: the c_import (else -1)
    bool       data;      // an import that is data (copied into the executable when addressed directly)
    int        plt;       // an imported function's stub: offset in the text (-1 none)
    int        copy;      // an imported data object addressed directly: offset in the bss (-1 none)
    int        got;       // a slot in the local GOT holding its address: offset in the data (-1 none)
};

struct link_obj_t
{
    const char *     name;   // "libsum.a(sum.o)"
    const uint8_t *  bytes;
    uint64_t         size;
    list_t<int>      secs;   // per section index: its link_sec_t (-1 none)
    list_t<int>      syms;   // per symbol index: its link_sym_t
};

struct link_archive_t
{
    const char *     path;
    list_t<uint8_t>  bytes;
    list_t<const char *> sym_names;  // the archive's symbol table ...
    list_t<uint64_t>     sym_member; // ... and the member defining each (header offset)
    list_t<uint64_t>     loaded;     // members already linked
    const char *     long_names;
};

struct link_t
{
    list_t<link_obj_t>     objs;
    list_t<link_archive_t> archives;
    list_t<link_sec_t>     secs;
    list_t<link_sym_t>     syms;
    strmap_t               global;   // name -> link_sym_t index (+1)
    list_t<list_t<uint8_t>*> files;  // owned .o contents

    list_t<uint8_t> text, data;      // the linked bytes
    uint64_t   bss;                  // the linked zero filled bytes
    uint64_t   text_vaddr, data_vaddr, bss_vaddr;
    int        init_stub;            // offset of the code that runs .init_array (-1 none)
    list_t<int> inits;               // .init_array sections
    uint64_t * import_slot;          // per c_import from a static library: its local GOT slot's address
    bool       any;
};

static uint16_t lk16(const uint8_t * p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t lk32(const uint8_t * p) { return (uint32_t)lk16(p) | (uint32_t)lk16(p + 2) << 16; }
static uint64_t lk64(const uint8_t * p) { return (uint64_t)lk32(p) | (uint64_t)lk32(p + 4) << 32; }
static uint32_t lk32be(const uint8_t * p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static bool c_import_static(const c_import_t & c) { return c_is_static_lib(c.lib); }

static void coff_object(link_t & L, const char * name, const uint8_t * b, uint64_t size); // link_coff.hpp: windows objects

static int link_find(link_t & L, const char * name)
{
    int * at = strmap_find(L.global, name);
    return at ? *at : -1;
}

// ---- reading objects ------------------------------------------------------------

static void link_object(link_t & L, const char * name, const uint8_t * e, uint64_t size)
{
    if (size < 64 || memcmp(e, "\x7f" "ELF", 4) != 0 || e[4] != 2 || e[5] != 1 || lk16(e + 16) != 1 || lk16(e + 18) != 0x3e)
        fatal("%s: not a 64 bit x86-64 ELF object file", name);
    link_obj_t o = {};
    o.name = name; o.bytes = e; o.size = size;
    int oi = L.objs.count;
    uint64_t shoff = lk64(e + 0x28);
    int shnum = lk16(e + 0x3c), shent = lk16(e + 0x3a), shstr = lk16(e + 0x3e);
    if (shoff + (uint64_t)shnum * shent > size) fatal("%s: damaged section table", name);
    #define SH(i) (e + shoff + (uint64_t)(i) * shent)
    const char * shnames = (const char *)e + lk64(SH(shstr) + 0x18);
    for (int i = 0; i < shnum; i++) push(o.secs, -1);
    int symtab = -1;
    for (int i = 0; i < shnum; i++)
    {
        const uint8_t * sh = SH(i);
        uint32_t type = lk32(sh + 4);
        uint64_t flags = lk64(sh + 8);
        const char * sname = shnames + lk32(sh);
        if (type == 2) symtab = i; // SHT_SYMTAB
        if (!(flags & 2)) continue; // not SHF_ALLOC
        if (str_eq(sname, ".eh_frame") || type == 0x70000001 || type == 7 || type == 0x11) continue; // unwind tables, notes, groups
        if (strncmp(sname, ".fini_array", 11) == 0 || type == 15 || str_eq(sname, ".fini") || str_eq(sname, ".init") || strncmp(sname, ".dtors", 6) == 0)
            continue;
        if (flags & 0x400) // SHF_TLS
        {
            if (lk64(sh + 0x20)) fatal("%s: thread local variables (%s) can't be linked", name, sname);
            continue;
        }
        link_sec_t s = {};
        s.obj = oi; s.index = i;
        s.size = lk64(sh + 0x20);
        s.align = lk64(sh + 0x30) ? lk64(sh + 0x30) : 1;
        s.init = type == 14 || type == 16 || strncmp(sname, ".init_array", 11) == 0 || strncmp(sname, ".ctors", 6) == 0;
        s.place = type == 8 ? 2 : (flags & 4) ? 0 : 1;   // NOBITS / EXECINSTR / the rest
        if (type != 8)
        {
            if (lk64(sh + 0x18) + s.size > size) fatal("%s: damaged section %s", name, sname);
            s.bytes = e + lk64(sh + 0x18);
        }
        o.secs[i] = L.secs.count;
        if (s.init) push(L.inits, L.secs.count);
        push(L.secs, s);
    }
    if (symtab >= 0)
    {
        const uint8_t * sh = SH(symtab);
        const uint8_t * syms = e + lk64(sh + 0x18);
        uint64_t n = lk64(sh + 0x20) / 24;
        const char * strs = (const char *)e + lk64(SH(lk32(sh + 0x28)) + 0x18);
        for (uint64_t k = 0; k < n; k++)
        {
            const uint8_t * s = syms + k * 24;
            link_sym_t y = {};
            y.name = strs + lk32(s);
            y.obj = oi;
            int bind = s[4] >> 4, type = s[4] & 15;
            uint16_t shndx = lk16(s + 6);
            y.value = lk64(s + 8); y.size = lk64(s + 16);
            y.weak = bind == 2; y.global = bind != 0;
            y.import = -1; y.plt = y.copy = y.got = -1;
            if (type == 6) fatal("%s: thread local variable '%s' can't be linked", name, y.name);
            if (shndx == 0) y.sec = -3;
            else if (shndx == 0xfff1) y.sec = -1;
            else if (shndx == 0xfff2) { y.sec = -2; y.align = y.value ? y.value : 8; y.value = y.size; }
            else y.sec = shndx < o.secs.count ? o.secs[shndx] : -1;
            if (type == 3) y.sec = shndx < o.secs.count ? o.secs[shndx] : -1; // a section symbol
            int idx = L.syms.count;
            push(L.syms, y);
            push(o.syms, idx);
            if (!y.global || !*y.name) continue;
            int prev = link_find(L, y.name);
            if (prev < 0) { strmap_put(L.global, y.name, idx); continue; }
            link_sym_t & p = L.syms[prev];
            // the definition wins over a reference, a strong one over a weak or common one
            // (-4: a mere reference now; link_target finds the global by name)
            bool p_def = p.sec != -3, y_def = y.sec != -3;
            if (!y_def) { L.syms[idx].sec = -4; continue; }
            if (p.sec == -2 && y.sec == -2) // two common ones: one, of the larger size
            {
                if (y.value > p.value) p.value = y.value;
                if (y.align > p.align) p.align = y.align;
                L.syms[idx].sec = -4;
                continue;
            }
            if (!p_def || (p.weak && !y.weak) || (p.sec == -2 && y.sec != -2)) { p.sec = -4; strmap_put(L.global, y.name, idx); continue; }
            if (y.weak || y.sec == -2) { L.syms[idx].sec = -4; continue; }
            fatal("'%s' is defined twice: in %s and in %s", y.name, L.objs.count > p.obj ? L.objs[p.obj].name : name, name);
        }
    }
    #undef SH
    push(L.objs, o);
}

static void link_archive(link_t & L, const char * path)
{
    link_archive_t a = {};
    a.path = path;
    if (!c_read_file(path, a.bytes)) fatal("can't read '%s'", path);
    const uint8_t * b = a.bytes.items;
    uint64_t n = (uint64_t)a.bytes.count;
    if (n < 8 || memcmp(b, "!<arch>\n", 8) != 0) fatal("'%s' is not an archive (.a)", path);
    for (uint64_t at = 8; at + 60 <= n; )
    {
        const uint8_t * h = b + at;
        uint64_t size = strtoull(str_dup((const char *)h + 48, 10), 0, 10);
        const uint8_t * body = h + 60;
        if (h[0] == '/' && (h[1] == ' ' || memcmp(h, "/SYM64/", 7) == 0) && !a.sym_names.count) // the symbol table (lib.exe adds a second, other format: skipped)
        {
            bool wide = h[1] == 'S';
            int w = wide ? 8 : 4;
            uint64_t count = wide ? (uint64_t)lk32be(body) << 32 | lk32be(body + 4) : lk32be(body);
            const char * names = (const char *)body + w + count * w;
            for (uint64_t k = 0; k < count && names < (const char *)body + size; k++)
            {
                const uint8_t * p = body + w + k * w;
                push(a.sym_member, wide ? (uint64_t)lk32be(p) << 32 | lk32be(p + 4) : (uint64_t)lk32be(p));
                push(a.sym_names, names);
                names += strlen(names) + 1;
            }
        }
        else if (h[0] == '/' && h[1] == '/') a.long_names = (const char *)body; // long member names
        at = (at + 60 + size + 1) & ~1ull;
    }
    if (!a.sym_names.count) fatal("'%s' has no symbol table (make it with `ar rcs`)", path);
    push(L.archives, a);
}

// link the archive member whose header is at `at`
static void link_member(link_t & L, link_archive_t & a, uint64_t at)
{
    for (int i = 0; i < a.loaded.count; i++) if (a.loaded[i] == at) return;
    push(a.loaded, at);
    const uint8_t * h = a.bytes.items + at;
    uint64_t size = strtoull(str_dup((const char *)h + 48, 10), 0, 10);
    char nm[17]; memcpy(nm, h, 16); nm[16] = 0;
    const char * member = nm;
    if (nm[0] == '/' && a.long_names) // "/123": the long name table at 123, up to "/\n" (lib.exe: up to a 0)
    {
        const char * ln = a.long_names + atoi(nm + 1);
        member = str_dup(ln, (int)strcspn(ln, "/\n"));
    }
    else if (char * slash = strchr(nm, '/')) *slash = 0;
    else for (int k = 15; k >= 0 && nm[k] == ' '; k--) nm[k] = 0;
    const char * base = strrchr(a.path, '/') ? strrchr(a.path, '/') + 1 : a.path;
    if (g_target_windows) coff_object(L, str_format("%s(%s)", base, member), h + 60, size); // link_coff.hpp
    else link_object(L, str_format("%s(%s)", base, member), h + 60, size);
}

// pull in archive members until every wanted or referenced symbol that some
// member defines is defined
static void link_pull(link_t & L, list_t<const char *> & wanted)
{
    for (bool more = true; more; )
    {
        more = false;
        list_t<const char *> need = {};
        for (int i = 0; i < wanted.count; i++) push(need, wanted[i]);
        for (int i = 0; i < L.syms.count; i++)
            if (L.syms[i].global && L.syms[i].sec == -3 && link_find(L, L.syms[i].name) == i) push(need, L.syms[i].name);
        for (int i = 0; i < need.count; i++)
        {
            int at = link_find(L, need[i]);
            if (at >= 0 && L.syms[at].sec != -3) continue;
            for (int k = 0; k < L.archives.count; k++)
            {
                link_archive_t & a = L.archives[k];
                for (int s = 0; s < a.sym_names.count; s++)
                    if (str_eq(a.sym_names[s], need[i]))
                    {
                        int before = L.objs.count;
                        link_member(L, a, a.sym_member[s]);
                        more |= L.objs.count > before;
                        k = L.archives.count; // found
                        break;
                    }
            }
        }
        free(need.items);
    }
}

// ---- phase 1: before code generation ------------------------------------------

// read the static libraries the program's C functions come from, pull in what
// they need, check every function is there, and bind what they leave
// undefined to shared libraries (new c_imports)
static void link_load(link_t & L, ir_t * ir)
{
    list_t<const char *> wanted = {};
    list_t<const char *> files = {};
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
        size_t n = strlen(files[i]);
        if (str_eq(files[i] + n - 2, ".a")) { link_archive(L, files[i]); continue; }
        list_t<uint8_t> * f = allocate<list_t<uint8_t>>(g_arena);
        if (!c_read_file(files[i], *f)) fatal("can't read '%s'", files[i]);
        push(L.files, f);
        const char * base = strrchr(files[i], '/') ? strrchr(files[i], '/') + 1 : files[i];
        link_object(L, base, f->items, (uint64_t)f->count);
    }
    link_pull(L, wanted);
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        const c_import_t & c = ir->c_imports[i];
        if (!c_import_static(c)) continue;
        int s = link_find(L, c.name);
        if (s < 0 || L.syms[s].sec == -3)
            fatal("C function '%s' is not defined in %s", c.name, c.lib);
    }

    // what is still undefined: from a shared library (the program's own, then the C runtime's)
    static const char * runtime[] = { "c", "m", "pthread", "dl" };
    for (int i = 0; i < L.syms.count; i++)
    {
        link_sym_t & y = L.syms[i];
        if (!y.global || y.sec != -3 || link_find(L, y.name) != i) continue;
        if (str_eq(y.name, "_GLOBAL_OFFSET_TABLE_")) { y.sec = -5; continue; } // the linker's own: the GOT's base
        c_lib_t * lib = 0;
        for (int k = 0; k < g_c_libs.count && !lib; k++)
            if (g_c_libs[k]->path && !c_is_static_lib(g_c_libs[k]->spec) && c_lib_has(g_c_libs[k], y.name)) lib = g_c_libs[k];
        for (size_t k = 0; k < sizeof(runtime) / sizeof(runtime[0]) && !lib; k++)
        {
            c_lib_t * l = c_find_lib(ir, runtime[k], ".", src_pos_t{}, false);
            if (!l) continue;
            if (c_lib_has(l, y.name)) lib = l;
        }
        if (!lib)
        {
            if (y.weak) { y.sec = -1; y.value = 0; continue; } // an undefined weak symbol is 0
            fatal("undefined symbol '%s' (needed by %s): define it, or name the shared library it is in "
                  "with extern \"lib\" { ... }", y.name, L.objs[y.obj].name);
        }
        y.import = c_import_index(ir, lib->needed, y.name, false);
        y.data = c_lib_is_data(lib, y.name, &y.size);
    }
    free(wanted.items); free(files.items);
}

// ---- phase 2: placing and relocating ----------------------------------------------

// the symbol a relocation in object `obj` names (a local, or the global it refers to)
static link_sym_t & link_target(link_t & L, int obj, uint32_t symi)
{
    link_obj_t & o = L.objs[obj];
    if (symi >= (uint32_t)o.syms.count) fatal("%s: bad symbol in a relocation", o.name);
    link_sym_t & y = L.syms[o.syms[symi]];
    if (y.global && *y.name) { int g = link_find(L, y.name); if (g >= 0) return L.syms[g]; }
    return y;
}

// sizes and offsets of everything linked (independent of where it ends up), and
// which imports need a stub, a GOT slot or a copy
static void link_layout(link_t & L, ir_t * ir)
{
    uint64_t at[3] = { 0, 0, 0 };
    for (int i = 0; i < L.secs.count; i++)
    {
        link_sec_t & s = L.secs[i];
        at[s.place] = (at[s.place] + s.align - 1) & ~(s.align - 1);
        s.off = at[s.place];
        at[s.place] += s.size;
    }
    for (int i = 0; i < L.syms.count; i++) // common symbols: zero filled
    {
        link_sym_t & y = L.syms[i];
        if (y.sec != -2) continue;
        at[2] = (at[2] + y.align - 1) & ~(y.align - 1);
        y.addr = at[2]; // an offset in the bss for now
        at[2] += y.value ? y.value : 1;
    }
    // what each relocation needs
    for (int oi = 0; oi < L.objs.count; oi++)
    {
        link_obj_t & o = L.objs[oi];
        const uint8_t * e = o.bytes;
        uint64_t shoff = lk64(e + 0x28);
        int shnum = lk16(e + 0x3c), shent = lk16(e + 0x3a);
        for (int i = 0; i < shnum; i++)
        {
            const uint8_t * sh = e + shoff + (uint64_t)i * shent;
            uint32_t target = lk32(sh + 0x2c);
            if (lk32(sh + 4) != 4 || target >= (uint32_t)o.secs.count || o.secs[target] < 0) continue; // SHT_RELA of a linked section
            for (uint64_t k = 0; k + 24 <= lk64(sh + 0x20); k += 24)
            {
                const uint8_t * r = e + lk64(sh + 0x18) + k;
                uint32_t type = (uint32_t)lk64(r + 8);
                link_sym_t & y = link_target(L, oi, (uint32_t)(lk64(r + 8) >> 32));
                bool got = type == 9 || type == 41 || type == 42 || type == 3;
                if (y.import >= 0 && !got && !y.data && y.plt < 0) { y.plt = (int)at[0]; at[0] += 16; }
                if (y.import >= 0 && !got && y.data && y.copy < 0)
                {
                    at[2] = (at[2] + 15) & ~15ull;
                    y.copy = (int)at[2]; at[2] += y.size ? y.size : 8;
                }
                if (y.import < 0 && got && y.got < 0)
                {
                    at[1] = (at[1] + 7) & ~7ull;
                    y.got = (int)at[1];
                    at[1] += 8;
                }
            }
        }
    }
    // slots for the program's calls into static code, and the .init_array runner
    L.import_slot = allocate<uint64_t>(g_arena, ir->c_imports.count + 1);
    at[1] = (at[1] + 7) & ~7ull;
    for (int i = 0; i < ir->c_imports.count; i++)
        if (c_import_static(ir->c_imports[i])) { L.import_slot[i] = at[1]; at[1] += 8; }
    L.init_stub = -1;
    if (L.inits.count) // sub rsp, 8 / 16 bytes per constructor / add rsp, 8; ret
    {
        at[0] = (at[0] + 15) & ~15ull;
        L.init_stub = (int)at[0];
        at[0] += 16;
        for (int i = 0; i < L.inits.count; i++) at[0] += 16 * (L.secs[L.inits[i]].size / 8);
    }
    for (int p = 0; p < 2; p++) { list_t<uint8_t> & b = p ? L.data : L.text; for (uint64_t k = 0; k < at[p]; k++) push(b, (uint8_t)(p ? 0 : 0xCC)); }
    L.bss = at[2];
    for (int i = 0; i < L.secs.count; i++)
        if (L.secs[i].place < 2) memcpy((L.secs[i].place ? L.data : L.text).items + L.secs[i].off, L.secs[i].bytes, L.secs[i].size);
}

static uint64_t link_sec_addr(link_t & L, int s)
{
    link_sec_t & x = L.secs[s];
    return (x.place == 0 ? L.text_vaddr : x.place == 1 ? L.data_vaddr : L.bss_vaddr) + x.off;
}

static uint64_t link_sym_addr(link_t & L, link_sym_t & y, const uint64_t * import_slot)
{
    if (y.copy >= 0) return L.bss_vaddr + (uint64_t)y.copy;
    if (y.plt >= 0) return L.text_vaddr + (uint64_t)y.plt;
    if (y.import >= 0) return import_slot[y.import]; // (only GOT relocations reach here)
    if (y.sec == -2) return L.bss_vaddr + y.addr;
    if (y.sec == -5) return L.data_vaddr; // _GLOBAL_OFFSET_TABLE_: where the local GOT slots are relative to
    if (y.sec == -1) return y.value;
    if (y.sec < 0) return 0;
    return link_sec_addr(L, y.sec) + y.value;
}

// where the linked text / data / bss go: their final addresses, then every
// relocation applied. dyn_slot: per c_import, its GOT slot (shared libraries)
static void link_relocate(link_t & L, ir_t * ir, const uint64_t * dyn_slot)
{
    // the stubs: jmp [GOT slot]
    for (int i = 0; i < L.syms.count; i++)
    {
        link_sym_t & y = L.syms[i];
        if (y.plt < 0) continue;
        uint8_t * p = L.text.items + y.plt;
        uint64_t from = L.text_vaddr + (uint64_t)y.plt + 6;
        p[0] = 0xFF; p[1] = 0x25; // jmp [rip + disp32]
        uint32_t d = (uint32_t)(dyn_slot[y.import] - from);
        memcpy(p + 2, &d, 4);
    }
    for (int i = 0; i < ir->c_imports.count; i++) // the program's own slots: the functions' addresses
        if (c_import_static(ir->c_imports[i]))
        {
            link_sym_t & y = L.syms[link_find(L, ir->c_imports[i].name)];
            uint64_t a = link_sym_addr(L, y, dyn_slot);
            memcpy(L.data.items + L.import_slot[i], &a, 8);
            L.import_slot[i] += L.data_vaddr;
        }
    for (int i = 0; i < L.syms.count; i++) // the local GOT
    {
        link_sym_t & y = L.syms[i];
        if (y.got < 0) continue;
        uint64_t a = link_sym_addr(L, y, dyn_slot);
        memcpy(L.data.items + y.got, &a, 8);
    }
    if (L.init_stub >= 0) // sub rsp, 8; (mov rax, f; call rax)...; add rsp, 8; ret
    {
        uint8_t * p = L.text.items + L.init_stub;
        const uint8_t sub[4] = { 0x48, 0x83, 0xEC, 0x08 };
        memcpy(p, sub, 4); p += 4;
        for (int i = 0; i < L.inits.count; i++)
            for (uint64_t k = 0; k + 8 <= L.secs[L.inits[i]].size; k += 8)
            {
                *p++ = 0x48; *p++ = 0xB8; // mov rax, &init_array[k] (relocated below to hold the function)
                uint64_t slot = link_sec_addr(L, L.inits[i]) + k;
                memcpy(p, &slot, 8); p += 8;
                *p++ = 0xFF; *p++ = 0x10; // call [rax]
                for (int z = 0; z < 4; z++) *p++ = 0x90;
            }
        const uint8_t add[5] = { 0x48, 0x83, 0xC4, 0x08, 0xC3 };
        memcpy(p, add, 5);
    }

    for (int oi = 0; oi < L.objs.count; oi++)
    {
        link_obj_t & o = L.objs[oi];
        const uint8_t * e = o.bytes;
        uint64_t shoff = lk64(e + 0x28);
        int shnum = lk16(e + 0x3c), shent = lk16(e + 0x3a);
        for (int i = 0; i < shnum; i++)
        {
            const uint8_t * sh = e + shoff + (uint64_t)i * shent;
            uint32_t ti = lk32(sh + 0x2c);
            if (lk32(sh + 4) != 4 || ti >= (uint32_t)o.secs.count || o.secs[ti] < 0) continue;
            link_sec_t & ts = L.secs[o.secs[ti]];
            if (ts.place == 2) continue;
            uint8_t * base = (ts.place ? L.data : L.text).items + ts.off;
            uint64_t sec_addr = link_sec_addr(L, o.secs[ti]);
            for (uint64_t k = 0; k + 24 <= lk64(sh + 0x20); k += 24)
            {
                const uint8_t * r = e + lk64(sh + 0x18) + k;
                uint64_t off = lk64(r), info = lk64(r + 8);
                int64_t addend = (int64_t)lk64(r + 16);
                uint32_t type = (uint32_t)info;
                link_sym_t & y = link_target(L, oi, (uint32_t)(info >> 32));
                if (off + 8 > ts.size + 4 && type != 0) fatal("%s: relocation outside its section", o.name);
                uint64_t S = link_sym_addr(L, y, dyn_slot), P = sec_addr + off;
                uint64_t G = y.import >= 0 ? dyn_slot[y.import] : L.data_vaddr + (uint64_t)(y.got >= 0 ? y.got : 0);
                uint64_t got_base = L.data_vaddr;
                uint8_t * at = base + off;
                int64_t v;
                switch (type)
                {
                    case 0: continue;                                       // R_X86_64_NONE
                    case 1: v = (int64_t)(S + addend); memcpy(at, &v, 8); continue;        // 64
                    case 24: v = (int64_t)(S + addend - P); memcpy(at, &v, 8); continue;   // PC64
                    case 25: v = (int64_t)(S + addend - got_base); memcpy(at, &v, 8); continue; // GOTOFF64
                    case 2: case 4: v = (int64_t)(S + addend - P); break;  // PC32, PLT32
                    case 9: case 41: case 42: v = (int64_t)(G + addend - P); break; // GOTPCREL(X)
                    case 26: v = (int64_t)(got_base + addend - P); break;  // GOTPC32
                    case 10: case 11: v = (int64_t)(S + addend);           // 32, 32S
                        if (type == 10 ? (uint64_t)v > 0xffffffffull : (v < INT32_MIN || v > INT32_MAX))
                            fatal("%s: an address doesn't fit a 32 bit relocation", o.name);
                        { uint32_t w = (uint32_t)v; memcpy(at, &w, 4); }
                        continue;
                    default:
                        fatal("%s: relocation type %u is not supported (thread locals and the like)", o.name, type);
                }
                if (v < INT32_MIN || v > INT32_MAX) fatal("%s: a relative reference is out of reach", o.name);
                uint32_t w = (uint32_t)v;
                memcpy(at, &w, 4);
            }
        }
    }
}

// place the linked bytes: text after the program's code, data and bss after its own
static void link_place(link_t & L, uint64_t text_vaddr, uint64_t data_vaddr, uint64_t bss_vaddr)
{
    L.text_vaddr = text_vaddr; L.data_vaddr = data_vaddr; L.bss_vaddr = bss_vaddr;
}
