#pragma once

// ============================================================================
//  c_interop.hpp
//
//  C functions in .cp:
//
//      extern "c" {                       // libc
//          int32 printf(const char * fmt, ...)
//          uint c_strlen(const char * s) as "strlen"
//      }
//      extern "m" float cos(float x)       // libm: C's double is .cp's float
//
//  Each declaration becomes a small .cp function, a bridge, whose body is a
//  single IR_CALL_C: overloads, UFCS, defaults, function values and inlining
//  all work on it like on any other function, and the optimizer inlines it.
//
//  Libraries: "c", "m", "dl", "pthread" name the system's libc and friends;
//  "z" means libz (lib<name>.so, else lib<name>.so.N); "libz.so.1" a file
//  name; "./lib/my.so" a file relative to the source. On linux the library is
//  found as the system loader would (LD_LIBRARY_PATH, /etc/ld.so.conf, the
//  standard directories), its SONAME becomes what the program asks the loader
//  for, and every function is checked to be there: a typo is a compile error,
//  not a crash at startup. On windows "c" and "m" are the UCRT (ucrtbase.dll,
//  the C runtime MSVC and clang build against), any other name is <name>.dll;
//  on a windows host a dll that is found (next to the source, or in System32)
//  is checked the same way, through its export table.
//
//  A program with no extern library is still a static executable without
//  libc: C is only there when a program asks for it.
// ============================================================================

#ifdef __linux__
#include <dirent.h>
#endif

// ---- registries -------------------------------------------------------------

static int c_import_index(ir_t * ir, const char * lib, const char * name, bool weak)
{
    for (int i = 0; i < ir->c_imports.count; i++)
    {
        c_import_t & c = ir->c_imports[i];
        if (!str_eq(c.lib, lib) || !str_eq(c.name, name)) continue;
        if (!weak) c.weak = false; // wanted for real now
        return i;
    }
    c_import_t c = { lib, name, weak };
    push(ir->c_imports, c);
    return ir->c_imports.count - 1;
}

static bool c_type_equal(const c_type_t & a, const c_type_t & b)
{
    return a.cls == b.cls && a.size == b.size && a.is_signed == b.is_signed && a.sse == b.sse && a.memory == b.memory;
}

static int c_sig_index(ir_t * ir, c_sig_t & sig)
{
    for (int i = 0; i < ir->c_sigs.count; i++)
    {
        c_sig_t & o = ir->c_sigs[i];
        bool same = o.fixed == sig.fixed && o.args.count == sig.args.count && c_type_equal(o.ret, sig.ret);
        for (int k = 0; same && k < sig.args.count; k++) same = c_type_equal(o.args[k], sig.args[k]);
        if (same) { free(sig.args.items); return i; }
    }
    push(ir->c_sigs, sig);
    return ir->c_sigs.count - 1;
}

// ---- .cp types as C sees them ------------------------------------------------

// the System V class of every eightbyte a value of type t at byte `at` touches:
// bit k of *ints = eightbyte k holds something that is not a float
static void c_classify(type_t * t, int at, uint32_t * ints, uint32_t * any)
{
    if (t->kind == TYPE_STRUCT && !t->strct->is_union && !t->strct->bytes_n)
    {
        for (int i = 0; i < t->strct->fields.count; i++)
            c_classify(t->strct->fields[i].type, at + t->strct->fields[i].offset, ints, any);
        return;
    }
    if (t->kind == TYPE_ARRAY)
    {
        for (int i = 0; i < t->array_size; i++) c_classify(t->inner, at + i * type_size(t->inner), ints, any);
        return;
    }
    int size = type_size(t);
    for (int b = at / 8; b * 8 < at + size && b < 32; b++)
    {
        *any |= 1u << b;
        if (!is_float_type(t)) *ints |= 1u << b;
    }
}

// how a value of .cp type t crosses into C. `what` names it for errors.
static c_type_t c_type_of(type_t * t, src_pos_t pos, const char * what)
{
    c_type_t c = {};
    t = unconst(t);
    if (t->kind == TYPE_REF)
        error_at(pos, "%s: C has no references; use a pointer (%s*)", what, type_to_string(unconst(t->inner)));
    if (t->kind == TYPE_VOID) { c.cls = C_VOID; return c; }
    if (t->kind == TYPE_FLOAT) { c.cls = C_F64; c.size = 8; return c; }
    if (t->kind == TYPE_FLOAT32) { c.cls = C_F32; c.size = 4; return c; }
    if (t->kind == TYPE_STRUCT)
    {
        c.cls = C_STRUCT;
        c.size = type_size(t);
        uint32_t ints = 0, any = 0;
        c_classify(t, 0, &ints, &any);
        c.sse = (uint8_t)(any & ~ints & 3);
        c.memory = c.size > 16;
        return c;
    }
    c.cls = C_INT;
    c.size = 8;
    if (const prim_info_t * p = prim_info(t->kind)) { c.size = p->size; c.is_signed = p->is_signed; }
    return c; // pointers, arrays (decayed), function values: an address
}

// ---- finding shared libraries --------------------------------------------------

struct c_lib_t
{
    const char * spec;    // as written: "z", "c", "./my.so"
    const char * dir;     // the source file's directory (relative specs)
    const char * needed;  // the loader's name for it: its SONAME ("libz.so.1"), a dll name
    const char * path;    // the file found (linux host), 0 when not checked
    strmap_t     symbols; // its exported symbols -> their size, negative for data (when found)
};
static list_t<c_lib_t *> g_c_libs;

static bool c_read_file(const char * path, list_t<uint8_t> & out)
{
    FILE * f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) for (size_t i = 0; i < n; i++) push(out, buf[i]);
    fclose(f);
    return true;
}

static uint64_t c_rd(const uint8_t * p, int n) { uint64_t v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i]; return v; }

// a 64 bit x86-64 shared object: its SONAME and exported (defined) symbols.
// false if `path` is not one (a linker script, another architecture, ...)
static bool c_read_shared(const char * path, const char ** soname, strmap_t & symbols)
{
    list_t<uint8_t> f = {};
    if (!c_read_file(path, f)) return false;
    const uint8_t * e = f.items;
    bool ok = f.count > 64 && memcmp(e, "\x7f" "ELF", 4) == 0 && e[4] == 2 && e[5] == 1
           && c_rd(e + 16, 2) == 3 && c_rd(e + 18, 2) == 0x3e; // ELF64, little endian, ET_DYN, x86-64
    if (ok)
    {
        uint64_t shoff = c_rd(e + 0x28, 8), shentsize = c_rd(e + 0x3a, 2), shnum = c_rd(e + 0x3c, 2);
        for (uint64_t i = 0; i < shnum && shoff + (i + 1) * shentsize <= (uint64_t)f.count; i++)
        {
            const uint8_t * sh = e + shoff + i * shentsize;
            uint32_t type = (uint32_t)c_rd(sh + 4, 4);
            uint64_t off = c_rd(sh + 0x18, 8), size = c_rd(sh + 0x20, 8), link = c_rd(sh + 0x28, 4);
            if (off + size > (uint64_t)f.count || link >= shnum) continue;
            const uint8_t * lsh = e + shoff + link * shentsize;
            uint64_t stroff = c_rd(lsh + 0x18, 8), strsize = c_rd(lsh + 0x20, 8);
            if (stroff + strsize > (uint64_t)f.count) continue;
            const char * strs = (const char *)e + stroff;
            if (type == 11) // SHT_DYNSYM
                for (uint64_t k = 24; k + 24 <= size; k += 24)
                {
                    const uint8_t * sym = e + off + k;
                    uint32_t name = (uint32_t)c_rd(sym, 4);
                    int bind = sym[4] >> 4, stype = sym[4] & 15;
                    if (c_rd(sym + 6, 2) == 0 || name >= strsize || (bind != 1 && bind != 2)) continue; // undefined / local
                    if (stype != 2 && stype != 10 && stype != 1) continue; // func, ifunc, object
                    int sz = (int)c_rd(sym + 16, 8);
                    if (!strmap_find(symbols, strs + name) || bind == 1)  // a global one over a weak one
                        strmap_put(symbols, str_dup(strs + name), stype == 1 ? -(sz ? sz : 1) : sz);
                }
            if (type == 6) // SHT_DYNAMIC: DT_SONAME
                for (uint64_t k = 0; k + 16 <= size; k += 16)
                    if (c_rd(e + off + k, 8) == 14 && c_rd(e + off + k + 8, 8) < strsize)
                        *soname = str_dup(strs + c_rd(e + off + k + 8, 8));
        }
    }
    free(f.items);
    return ok;
}

// the global symbols a static library defines: an archive's symbol table, or
// an object file's defined globals. false if it is neither.
static bool c_read_static(const char * path, strmap_t & symbols)
{
    list_t<uint8_t> f = {};
    if (!c_read_file(path, f)) return false;
    const uint8_t * b = f.items;
    uint64_t n = (uint64_t)f.count;
    bool ok = false;
    if (n > 68 && memcmp(b, "!<arch>\n", 8) == 0 && b[8] == '/' && b[9] == ' ') // GNU archive: "/" first
    {
        uint64_t size = strtoull(str_dup((const char *)b + 8 + 48, 10), 0, 10);
        const uint8_t * body = b + 68;
        uint64_t count = (uint64_t)body[0] << 24 | body[1] << 16 | body[2] << 8 | body[3];
        const char * names = (const char *)body + 4 + 4 * count;
        for (uint64_t k = 0; k < count && names < (const char *)body + size; k++, names += strlen(names) + 1)
            strmap_put(symbols, str_dup(names), 1);
        ok = true;
    }
    else if (n > 64 && memcmp(b, "\x7f" "ELF", 4) == 0 && c_rd(b + 16, 2) == 1) // a relocatable object
    {
        uint64_t shoff = c_rd(b + 0x28, 8), shent = c_rd(b + 0x3a, 2), shnum = c_rd(b + 0x3c, 2);
        for (uint64_t i = 0; i < shnum && shoff + (i + 1) * shent <= n; i++)
        {
            const uint8_t * sh = b + shoff + i * shent;
            if (c_rd(sh + 4, 4) != 2) continue; // SHT_SYMTAB
            const uint8_t * strsh = b + shoff + c_rd(sh + 0x28, 4) * shent;
            const char * strs = (const char *)b + c_rd(strsh + 0x18, 8);
            for (uint64_t k = 24; k + 24 <= c_rd(sh + 0x20, 8); k += 24)
            {
                const uint8_t * s = b + c_rd(sh + 0x18, 8) + k;
                if ((s[4] >> 4) != 0 && c_rd(s + 6, 2) != 0) strmap_put(symbols, str_dup(strs + c_rd(s, 4)), 1);
            }
        }
        ok = true;
    }
    else if (n > 20 && c_rd(b, 2) == 0x8664) // a COFF object (windows): its defined external symbols
    {
        uint64_t symoff = c_rd(b + 8, 4), nsym = c_rd(b + 12, 4);
        const char * strs = (const char *)b + symoff + nsym * 18;
        for (uint64_t k = 0; k < nsym && symoff + (k + 1) * 18 <= n; k++)
        {
            const uint8_t * s = b + symoff + k * 18;
            if (s[16] == 2 && (int16_t)c_rd(s + 12, 2) > 0)
                strmap_put(symbols, c_rd(s, 4) ? str_dup((const char *)s, (int)strnlen((const char *)s, 8))
                                               : str_dup(strs + c_rd(s + 4, 4)), 1);
            k += s[17]; // its aux records
        }
        ok = true;
    }
    free(f.items);
    return ok;
}

// a 64 bit PE dll's exported names. false if `path` is not one
static bool c_read_dll(const char * path, strmap_t & symbols)
{
    list_t<uint8_t> f = {};
    if (!c_read_file(path, f)) return false;
    const uint8_t * b = f.items;
    uint64_t n = (uint64_t)f.count;
    uint64_t pe = n > 0x40 ? c_rd(b + 0x3c, 4) : 0;
    bool ok = pe && pe + 0x18 + 0x70 + 8 <= n && memcmp(b + pe, "PE\0\0", 4) == 0 && c_rd(b + pe + 4, 2) == 0x8664
           && c_rd(b + pe + 0x18, 2) == 0x20b; // x86-64, PE32+
    if (ok)
    {
        const uint8_t * opt = b + pe + 0x18;
        const uint8_t * sects = opt + c_rd(b + pe + 0x14, 2);
        int nsect = (int)c_rd(b + pe + 6, 2);
        uint32_t exp_rva = (uint32_t)c_rd(opt + 0x70, 4); // data directory 0
        auto file_of = [&](uint32_t rva) -> uint64_t  // an rva's file offset, 0 when it has none
        {
            for (int i = 0; i < nsect && (uint64_t)(sects - b) + (i + 1) * 40 <= n; i++)
            {
                const uint8_t * s = sects + i * 40;
                uint32_t va = (uint32_t)c_rd(s + 12, 4), vsize = (uint32_t)c_rd(s + 8, 4), raw = (uint32_t)c_rd(s + 20, 4);
                if (rva >= va && rva < va + vsize) return (uint64_t)raw + (rva - va);
            }
            return 0;
        };
        uint64_t ed = exp_rva ? file_of(exp_rva) : 0;
        if (ed && ed + 40 <= n)
        {
            uint32_t count = (uint32_t)c_rd(b + ed + 24, 4);
            uint64_t names = file_of((uint32_t)c_rd(b + ed + 32, 4));
            for (uint32_t k = 0; names && k < count && names + 4 * (k + 1) <= n; k++)
            {
                uint64_t s = file_of((uint32_t)c_rd(b + names + 4 * k, 4));
                if (s && s < n && memchr(b + s, 0, n - s)) strmap_put(symbols, str_dup((const char *)b + s), 1);
            }
        }
    }
    free(f.items);
    return ok;
}

// the classic stdio functions are inline in the UCRT's headers, not exports of
// ucrtbase.dll. cpc generates each one (compile_windows.hpp) over the export
// the header would call; args says what that export gets, in order
enum { WS_OPT = 10, WS_STREAM, WS_NOLIMIT, WS_NULL, WS_VA }; // or 0..3: the caller's argument i
struct win_stdio_t
{
    const char * name;
    const char * common;  // the ucrtbase export
    int          fixed;   // fixed parameters; a variadic one's arguments follow them
    bool         variadic;
    int          stream;  // WS_STREAM is __acrt_iob_func(stream): 0 stdin, 1 stdout
    int          options; // _CRT_INTERNAL_PRINTF_*: 1 legacy sprintf termination, 2 C99 snprintf
    int          nargs;
    int          args[6];
};
static const win_stdio_t g_win_stdio[] = {
    { "printf",    "__stdio_common_vfprintf", 1, true,  1, 0, 5, { WS_OPT, WS_STREAM, 0, WS_NULL, WS_VA } },
    { "vprintf",   "__stdio_common_vfprintf", 2, false, 1, 0, 5, { WS_OPT, WS_STREAM, 0, WS_NULL, 1 } },
    { "fprintf",   "__stdio_common_vfprintf", 2, true,  0, 0, 5, { WS_OPT, 0, 1, WS_NULL, WS_VA } },
    { "vfprintf",  "__stdio_common_vfprintf", 3, false, 0, 0, 5, { WS_OPT, 0, 1, WS_NULL, 2 } },
    { "sprintf",   "__stdio_common_vsprintf", 2, true,  0, 1, 6, { WS_OPT, 0, WS_NOLIMIT, 1, WS_NULL, WS_VA } },
    { "vsprintf",  "__stdio_common_vsprintf", 3, false, 0, 1, 6, { WS_OPT, 0, WS_NOLIMIT, 1, WS_NULL, 2 } },
    { "snprintf",  "__stdio_common_vsprintf", 3, true,  0, 2, 6, { WS_OPT, 0, 1, 2, WS_NULL, WS_VA } },
    { "vsnprintf", "__stdio_common_vsprintf", 4, false, 0, 2, 6, { WS_OPT, 0, 1, 2, WS_NULL, 3 } },
    { "scanf",     "__stdio_common_vfscanf",  1, true,  0, 0, 5, { WS_OPT, WS_STREAM, 0, WS_NULL, WS_VA } },
    { "vscanf",    "__stdio_common_vfscanf",  2, false, 0, 0, 5, { WS_OPT, WS_STREAM, 0, WS_NULL, 1 } },
    { "fscanf",    "__stdio_common_vfscanf",  2, true,  0, 0, 5, { WS_OPT, 0, 1, WS_NULL, WS_VA } },
    { "vfscanf",   "__stdio_common_vfscanf",  3, false, 0, 0, 5, { WS_OPT, 0, 1, WS_NULL, 2 } },
    { "sscanf",    "__stdio_common_vsscanf",  2, true,  0, 0, 6, { WS_OPT, 0, WS_NOLIMIT, 1, WS_NULL, WS_VA } },
    { "vsscanf",   "__stdio_common_vsscanf",  3, false, 0, 0, 6, { WS_OPT, 0, WS_NOLIMIT, 1, WS_NULL, 2 } },
};

// the generated stdio function `name` of `lib`, or null
static const win_stdio_t * win_stdio_of(const char * lib, const char * name)
{
    if (!str_eq(lib, "ucrtbase.dll")) return 0;
    for (size_t i = 0; i < sizeof(g_win_stdio) / sizeof(g_win_stdio[0]); i++)
        if (str_eq(g_win_stdio[i].name, name)) return &g_win_stdio[i];
    return 0;
}

// where the system loader looks for libraries
static list_t<const char *> c_search_dirs()
{
    static list_t<const char *> dirs = {};
    if (dirs.count) return dirs;
    if (const char * env = getenv("LD_LIBRARY_PATH"))
        for (const char * p = env; *p; )
        {
            const char * end = strchr(p, ':');
            int n = end ? (int)(end - p) : (int)strlen(p);
            if (n) push(dirs, (const char *)str_dup(p, n));
            p += n + (end ? 1 : 0);
        }
#ifdef __linux__
    // /etc/ld.so.conf and the files it includes (one directory per line)
    list_t<const char *> confs = {};
    push(confs, "/etc/ld.so.conf");
    for (int c = 0; c < confs.count && c < 64; c++)
    {
        list_t<uint8_t> text = {};
        if (!c_read_file(confs[c], text)) continue;
        push(text, (uint8_t)0);
        for (char * line = (char *)text.items; line && *line; )
        {
            char * nl = strchr(line, '\n');
            if (nl) *nl = 0;
            while (*line == ' ' || *line == '\t') line++;
            if (strncmp(line, "include ", 8) == 0) // include /etc/ld.so.conf.d/*.conf
            {
                const char * pat = line + 8;
                while (*pat == ' ') pat++;
                const char * star = strchr(pat, '*');
                const char * slash = strrchr(pat, '/');
                if (star && slash && slash < star)
                {
                    const char * dir = str_dup(pat, (int)(slash - pat));
                    const char * suffix = star + 1;
                    if (DIR * d = opendir(dir))
                    {
                        while (struct dirent * ent = readdir(d))
                        {
                            size_t ln = strlen(ent->d_name), ls = strlen(suffix);
                            if (ln >= ls && str_eq(ent->d_name + ln - ls, suffix))
                                push(confs, (const char *)str_format("%s/%s", dir, ent->d_name));
                        }
                        closedir(d);
                    }
                }
            }
            else if (*line == '/')
            {
                char * end = line + strlen(line);
                while (end > line && (end[-1] == ' ' || end[-1] == '\r')) *--end = 0;
                push(dirs, (const char *)str_dup(line));
            }
            line = nl ? nl + 1 : 0;
        }
        free(text.items);
    }
    free(confs.items);
#endif
    static const char * std_dirs[] = { "/lib/x86_64-linux-gnu", "/usr/lib/x86_64-linux-gnu", "/lib64", "/usr/lib64",
                                       "/lib", "/usr/lib", "/usr/local/lib" };
    for (size_t i = 0; i < sizeof(std_dirs) / sizeof(std_dirs[0]); i++) push(dirs, std_dirs[i]);
    return dirs;
}

// the first file named `name` in the search directories that is a usable shared object
static bool c_find_in_dirs(const char * name, c_lib_t & lib)
{
    list_t<const char *> dirs = c_search_dirs();
    for (int i = 0; i < dirs.count; i++)
    {
        const char * path = str_format("%s/%s", dirs[i], name);
        strmap_t syms = {};
        if (c_read_shared(path, &lib.needed, syms)) { lib.path = path; lib.symbols = syms; return true; }
    }
    return false;
}

#ifdef __linux__
// lib<name>.so.N (no development symlink installed): the one with the shortest name
static bool c_find_versioned(const char * name, c_lib_t & lib)
{
    const char * prefix = str_format("lib%s.so.", name);
    list_t<const char *> dirs = c_search_dirs();
    for (int i = 0; i < dirs.count; i++)
    {
        DIR * d = opendir(dirs[i]);
        if (!d) continue;
        const char * best = 0;
        while (struct dirent * ent = readdir(d))
            if (strncmp(ent->d_name, prefix, strlen(prefix)) == 0 && (!best || strlen(ent->d_name) < strlen(best)))
                best = str_dup(ent->d_name);
        closedir(d);
        if (best && c_find_in_dirs(best, lib)) return true;
    }
    return false;
}
#endif

static bool c_is_static_lib(const char * spec)
{
    size_t n = strlen(spec);
    if (g_target_windows && n > 4 && (str_eq(spec + n - 4, ".lib") || str_eq(spec + n - 4, ".obj"))) return true;
    return n > 2 && (str_eq(spec + n - 2, ".a") || str_eq(spec + n - 2, ".o"));
}

// the library `spec` (written in a file in `dir`), found and read once. a
// static library (.a / .o): its path. `required`: not finding it is an error
// (else null)
static c_lib_t * c_find_lib(ir_t * ir, const char * spec, const char * dir, src_pos_t pos, bool required = true)
{
    bool relative = strchr(spec, '/') != 0 || c_is_static_lib(spec);
    for (int i = 0; i < g_c_libs.count; i++)
        if (str_eq(g_c_libs[i]->spec, spec) && (!relative || str_eq(g_c_libs[i]->dir, dir))) return g_c_libs[i];
    c_lib_t & lib = *allocate<c_lib_t>(g_arena);
    lib.spec = spec;
    lib.dir = dir;
    const char * base = strrchr(spec, '/') ? strrchr(spec, '/') + 1 : spec;

    if (g_target_windows && !c_is_static_lib(spec))
    {
        // "z" -> z.dll, "./c_abi.so" -> ./c_abi.dll: a .so is the same library built for windows
        size_t n = strlen(spec);
        const char * file = n > 3 && str_eq(spec + n - 3, ".so") ? str_format("%.*s.dll", (int)(n - 3), spec)
                          : n > 4 && (str_eq(spec + n - 4, ".dll") || str_eq(spec + n - 4, ".DLL")) ? spec
                          : str_format("%s.dll", spec);
        lib.needed = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
        if (str_eq(spec, "c") || str_eq(spec, "m")) lib.needed = "ucrtbase.dll";
        char * low = (char *)str_dup(lib.needed);
        for (char * c = low; *c; c++) *c = (char)tolower((unsigned char)*c);
        lib.needed = low;
#ifdef _WIN32
        // checked when found where we can look: next to the source, else System32
        // (one that only sits next to the executable at run time stays unchecked)
        const char * sysroot = getenv("SystemRoot");
        const char * near = file[0] == '/' || strchr(file, ':') ? file // absolute
                          : str_format("%s/%s", dir && *dir ? dir : ".", relative ? file : lib.needed);
        if (c_read_dll(near, lib.symbols)) lib.path = near;
        else if (!relative && sysroot && c_read_dll(str_format("%s/System32/%s", sysroot, lib.needed), lib.symbols))
            lib.path = str_format("%s/System32/%s", sysroot, lib.needed);
#endif
        push(g_c_libs, &lib);
        return &lib;
    }
    if (c_is_static_lib(spec)) // linked into the executable (link.hpp): a path, or a name in the library directories
    {
        const char * path = spec[0] == '/' ? spec : str_format("%s/%s", dir && *dir ? dir : ".", spec); // next to the source
        FILE * f = fopen(path, "rb");
        list_t<const char *> dirs = c_search_dirs();
        for (int i = 0; !f && !strchr(spec, '/') && i < dirs.count; i++) // libz.a: the library directories
            if ((f = fopen(path = str_format("%s/%s", dirs[i], spec), "rb"))) break;
        if (!f)
        {
            if (!required) return 0;
            error_at(pos, "can't find the C library '%s' (looked next to the source%s)", spec,
                     strchr(spec, '/') ? "" : " and in the library directories");
        }
        fclose(f);
        lib.needed = path;
        lib.path = path;
        if (!c_read_static(path, lib.symbols))
            error_at(pos, "'%s' is neither an archive (.a, made by `ar rcs`) nor an x86-64 object file (.o)", path);
        push(g_c_libs, &lib);
        return &lib;
    }

    static const char * known[][2] = { { "c", "libc.so.6" }, { "m", "libm.so.6" }, { "dl", "libdl.so.2" },
                                       { "pthread", "libpthread.so.0" }, { "rt", "librt.so.1" } };
    const char * file = 0;
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) if (str_eq(spec, known[i][0])) file = known[i][1];
#ifdef __linux__
    bool found = false;
    if (relative)
    {
        const char * path = spec[0] == '/' ? spec : str_format("%s/%s", dir && *dir ? dir : ".", spec);
        if (!c_read_shared(path, &lib.needed, lib.symbols))
        {
            if (!required) return 0;
            error_at(pos, "'%s' is not a 64 bit x86-64 shared library (or can't be read)", path);
        }
        lib.path = path;
        if (!lib.needed) lib.needed = base;
        char real[4096];
        const char * rdir = dir_of(realpath(path, real) ? real : path);
        bool have = false;
        for (int i = 0; i < ir->c_runpath.count; i++) have |= str_eq(ir->c_runpath[i], rdir);
        if (!have) push(ir->c_runpath, rdir);
        found = true;
    }
    else if (file || strstr(spec, ".so")) found = c_find_in_dirs(file ? file : spec, lib);
    else found = c_find_in_dirs(str_format("lib%s.so", spec), lib) || c_find_versioned(spec, lib);
    if (!found && !required) return 0;
    if (!found)
        error_at(pos, "can't find the C library '%s' (looked for %s in LD_LIBRARY_PATH, /etc/ld.so.conf "
                      "and the standard directories)", spec,
                 file ? file : strstr(spec, ".so") ? spec : str_format("lib%s.so", spec));
    if (!lib.needed) lib.needed = strrchr(lib.path, '/') + 1;
#else
    (void)ir; (void)pos;
    lib.needed = file ? file : strstr(spec, ".so") ? base : str_format("lib%s.so", spec); // not checked: not a linux host
#endif
    push(g_c_libs, &lib);
    return &lib;
}

static bool c_lib_has(c_lib_t * lib, const char * sym)
{
    if (!lib->path) return true; // not checked (not a linux host)
    return strmap_find(lib->symbols, sym) != 0;
}

// is `sym` in shared library `lib` data (not a function)? *size: its size
static bool c_lib_is_data(c_lib_t * lib, const char * sym, uint64_t * size)
{
    int * v = lib->path ? strmap_find(lib->symbols, sym) : 0;
    if (!v || *v >= 0) return false;
    *size = (uint64_t)-*v;
    return true;
}

// ---- callbacks: C calling .cp ----------------------------------------------------

// can C call `inst` as a function of type `to` (an extern fn)? the C side's
// value must become the .cp parameter's unchanged, and the .cp result C's.
static bool c_entry_fits(func_inst_t * inst, type_t * to)
{
    if (inst->param_types.count != to->params.count) return false;
    for (int i = 0; i <= to->params.count; i++)
    {
        type_t * c = unconst(i < to->params.count ? to->params[i] : to->inner);
        type_t * mine = unconst(i < to->params.count ? inst->param_types[i] : (inst->ret ? inst->ret : type_prim(TYPE_VOID)));
        if (type_equal(c, mine)) continue;
        bool ret = i == to->params.count;
        if (is_int_family(c) && is_int_family(mine) && (ret || mine->kind == TYPE_INT || mine->kind == TYPE_UINT)) continue;
        if (c->kind == TYPE_PTR && mine->kind == TYPE_PTR) // void* vs T*: C doesn't check either, but const stays
        {
            if (!ret && pointee_const(c) && !mine->inner->is_const) return false;
            continue;
        }
        if (c->kind == TYPE_FLOAT32 && mine->kind == TYPE_FLOAT && !ret) continue; // widened exactly
        return false;
    }
    return true;
}

// the address of a C entry into `inst`, typed `to`: what a function used where
// an extern fn is expected becomes
static type_t * gen_c_entry(genfn_t & g, func_inst_t * inst, type_t * to, src_pos_t pos)
{
    if (inst->node->c_lib) // already a C function: its own address
    {
        emit(g, IR_PUSH_RT, 4, c_import_index(g.sema->ir, c_find_lib(g.sema->ir, inst->node->c_lib,
             inst->node->pos.file ? dir_of(inst->node->pos.file->path) : ".", inst->node->pos)->needed, inst->node->c_sym, false));
        return to;
    }
    if (inst->cap_names.count)
        error_at(pos, "a lambda that captures locals can't be called from C: C passes no context (capture nothing, "
                      "or pass what it needs through the C function's user data pointer)");
    if (!c_entry_fits(inst, to))
        error_at(pos, "'%s' is %s; C would call it as %s", inst->display, type_to_string(func_type_of(inst)), type_to_string(to));
    c_sig_t sig = {};
    sig.ret = c_type_of(to->inner, pos, "a callback's result");
    for (int i = 0; i < to->params.count; i++) push(sig.args, c_type_of(to->params[i], pos, "a callback's parameter"));
    sig.fixed = sig.args.count;
    c_entry_t e = { inst->index, c_sig_index(g.sema->ir, sig) };
    ir_t * ir = g.sema->ir;
    int k = 0;
    while (k < ir->c_entries.count && !(ir->c_entries[k].func == e.func && ir->c_entries[k].sig == e.sig)) k++;
    if (k == ir->c_entries.count) push(ir->c_entries, e);
    emit(g, IR_PUSH_RT, 6, k);
    return to;
}

// ---- bridges ------------------------------------------------------------------

// the body of extern function inst: hand its parameters to the C function and
// return what it returns. its parameters are already locals (gen_body).
static void gen_c_bridge(genfn_t & g, func_inst_t * inst)
{
    ast_node_t * fn = inst->node;
    const char * what = str_format("'%s'", fn->name);
    const char * dir = fn->pos.file ? dir_of(fn->pos.file->path) : ".";
    c_lib_t * lib = c_find_lib(g.sema->ir, fn->c_lib, dir, fn->pos);
    bool merged = str_eq(fn->c_lib, "dl") || str_eq(fn->c_lib, "pthread") || str_eq(fn->c_lib, "rt");
    if (merged && !g_target_windows && !c_lib_has(lib, fn->c_sym)) // glibc 2.34 moved these into libc
        lib = c_find_lib(g.sema->ir, "c", dir, fn->pos);
    bool generated = g_target_windows && win_stdio_of(lib->needed, fn->c_sym); // compile_windows.hpp makes it
    if (!generated && !c_lib_has(lib, fn->c_sym))
        error_at(fn->pos, "C function '%s' is not in %s%s%s%s", fn->c_sym, lib->needed,
                 str_eq(lib->needed, lib->path) ? "" : " (", str_eq(lib->needed, lib->path) ? "" : lib->path,
                 str_eq(lib->needed, lib->path) ? "" : ")");

    c_sig_t sig = {};
    sig.ret = c_type_of(inst->ret, fn->pos, str_format("%s's result", what));
    int np = inst->param_types.count;
    sig.fixed = inst->pack_name ? inst->pack_first : np;
    for (int i = 0; i < np; i++)
    {
        type_t * pt = inst->param_types[i];
        if (pt->kind == TYPE_STRUCT && needs_drop(*g.sema, pt))
            error_at(fn->pos, "%s: a '%s' has _on_destroy, so it can't be handed to C by value (pass a pointer)",
                     what, type_to_string(pt));
        c_type_t c = c_type_of(pt, fn->pos, what);
        if (i >= sig.fixed) // C's default promotions for `...`: float32 -> double, small ints -> int
        {
            if (c.cls == C_STRUCT) error_at(fn->pos, "%s: a struct can't be passed through '...'", what);
            if (c.cls == C_F32) { c.cls = C_F64; c.size = 8; }
            if (c.cls == C_INT) { c.size = 8; }
        }
        push(sig.args, c);
    }
    int s = c_sig_index(g.sema->ir, sig);
    int imp = c_import_index(g.sema->ir, lib->needed, fn->c_sym, false);

    // the words: [result address], the arguments in order (a struct: its address)
    int total = np + (inst->has_sret ? 1 : 0);
    if (inst->has_sret) emit_get_local(g, 16);
    for (int i = 0; i < np; i++)
        emit_get_local(g, 16 + 8 * (total - 1 - i), is_float_type(inst->param_types[i]));
    emit(g, IR_CALL_C, total, call_c_operand(s, imp));
    if (!inst->ret || inst->ret->kind == TYPE_VOID) { emit(g, IR_POP); emit(g, IR_RET_VOID); }
    else emit(g, IR_RET);
}
