#pragma once

// ============================================================================
//  preprocess.hpp
//
//  Token level preprocessor. Runs between the lexer and the parser:
//
//    import "path" [as a]  load a module once (cycles are fine) and splice
//    from "path" import n  its tokens in place. a module's top-level names
//                          are "<module>.name" (the parser prefixes them);
//                          here `a.name` becomes that one identifier, and
//                          `_name` stays private to its module.
//    packages              a folder holding _package.cp. `import "geo"`
//                          loads geo/_package.cp; its files are geo.<file>
//                          (geo.shapes.area), loaded on first use. python's
//                          rules: the package file runs first, it can
//                          re-export (from "shapes" import area -> geo.area),
//                          ".x" / "." / ".." are relative, `_names` are
//                          shared inside the package.
//
//    define NAME tokens... object-like macro; every later NAME is replaced
//                          by the recorded tokens. (one line, like C)
//
//  Templates are NOT handled here - they are real language constructs and
//  live in ast.hpp / sema.hpp where they can be type checked.
//
//  The output is a single flat token stream with correct source positions,
//  which is all the parser ever sees.
// ============================================================================

#include "lex.hpp"
#include <ctype.h>

#ifdef __linux__
#include <unistd.h>
#endif
#ifdef _WIN32 // the one win32 call the compiler makes (windows.h's macros would clash)
extern "C" __declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void * module, char * buf, unsigned long size);
#include <sys/stat.h>
#endif

struct macro_t
{
    const char *    name;
    list_t<token_t> body;
};

struct preprocessor_t
{
    list_t<const char *> included;    // canonical-ish paths already included
    list_t<macro_t>      macros;
    const char *         lib_dir;     // where std.cp / thread.cp live
    bool                 no_std;
    char *               main_src;    // --stdin: the main file's text (editors)
    list_t<token_t>      later;       // modules loaded on first use (geo.shapes.x), spliced at the end
};

struct module_t
{
    const char *    key;     // canonical path
    const char *    prefix;  // its names' prefix ("geo.shapes"; "" = global)
    const char *    package; // the package it belongs to ("geo"), 0 outside packages
    const char *    pkg_dir; // a _package.cp: its folder (where submodules live)
    source_file_t * file;
};
static list_t<module_t> g_modules;
static preprocessor_t * g_pp; // the macros, for f-string holes (parsed later)

// entry point: load `path`, preprocess it (with the std prelude), and return
// the final token stream ready for the parser.
static list_t<token_t> preprocess_file(preprocessor_t & pp, const char * path);

// ============================================================================
// implementation
// ============================================================================

static const char * dir_of(const char * path)
{
    const char * slash = strrchr(path, '/');
#ifdef _WIN32
    const char * back = strrchr(path, '\\'); // windows paths use either
    if (back && (!slash || back > slash)) slash = back;
#endif
    if (!slash) return ".";
    return str_dup(path, (int)(slash - path));
}

// directory containing the running compiler binary (so `cpc` finds lib/
// no matter where it is invoked from). falls back to ".".
static const char * compiler_exe_dir()
{
#ifdef __linux__
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0)
    {
        buf[n] = 0;
        return dir_of(str_dup(buf));
    }
#endif
#ifdef _WIN32
    char buf[4096];
    unsigned long n = GetModuleFileNameA(0, buf, sizeof(buf));
    if (n > 0 && n < sizeof(buf))
    {
        for (char * c = buf; *c; c++) if (*c == '\\') *c = '/'; // dir_of splits at '/'
        return dir_of(str_dup(buf));
    }
#endif
    return ".";
}

static bool file_exists(const char * path)
{
    FILE * f = fopen(path, "rb");
    if (f) fclose(f);
    return f != 0;
}

// a folder is a package when it holds _package.cp
static bool is_package(const char * dir) { return file_exists(str_format("%s/_package.cp", dir)); }

static const char * canon_path(const char * path);
static bool is_ident(const char * s)
{
    bool ok = isalpha((unsigned char)s[0]) || s[0] == '_';
    for (const char * c = s; *c; c++) ok &= isalnum((unsigned char)*c) || *c == '_';
    return ok;
}

// the names' prefix of package folder `dir`: "geo", "geo.solid" (a package
// inside one). 0 when dir isn't a package
static const char * package_prefix(const char * dir, src_pos_t at)
{
    if (!is_package(dir)) return 0;
    char * c = (char *)str_dup(canon_path(dir));
    for (char * k = c; *k; k++) if (*k == '\\') *k = '/';
    const char * base = strrchr(c, '/');
    base = base ? base + 1 : c;
    if (!is_ident(base)) error_at(at, "package folder '%s' must have an identifier for a name", base);
    const char * up = package_prefix(dir_of(c), at);
    return up ? str_format("%s.%s", up, base) : base;
}

// "geo.shapes" -> "geo/shapes"; python's relative names: ".shapes" is next to
// this file, "." this package, "..util" one folder up
static const char * module_path(const char * name)
{
    size_t n = strlen(name);
    if (strchr(name, '/') || (n > 3 && str_eq(name + n - 3, ".cp"))) return name;
    int dots = 0;
    while (name[dots] == '.') dots++;
    char * rest = (char *)str_dup(name + dots);
    for (char * c = rest; *c; c++) if (*c == '.') *c = '/';
    if (!dots) return rest;
    const char * up = ".";
    for (int k = 1; k < dots; k++) up = k == 1 ? ".." : str_format("%s/..", up);
    return *rest ? str_format("%s/%s", up, rest) : up;
}

static char * pp_resolve_path(preprocessor_t & pp, const char * name, const char * from_dir)
{
    // bare names like "std" or "../util" mean "std.cp" / "../util.cp"; a
    // package folder means its _package.cp (it wins over a same-named file)
    name = module_path(name);
    size_t n = strlen(name);
    bool has_ext = n > 3 && str_eq(name + n - 3, ".cp");
    bool relative = name[0] == '.';

    const char * dirs[] = { from_dir, pp.lib_dir, str_format("%s/lib", compiler_exe_dir()), 0 };
    for (int i = 0; i < 4; i++)
    {
        if (relative && i) break;
        const char * base = dirs[i] ? str_format("%s/%s", dirs[i], name) : name;
        if (!has_ext && is_package(base)) return (char *)str_format("%s/_package.cp", base);
        const char * file = has_ext ? base : str_format("%s.cp", base);
        if (file_exists(file)) return (char *)file;
    }
    return 0;
}

static bool pp_already_included(preprocessor_t & pp, const char * path)
{
    for (int i = 0; i < pp.included.count; i++)
        if (str_eq(pp.included[i], path)) return true;
    return false;
}

static bool tok_is_punct_pp(token_t & t, const char * s) { return t.kind == TOK_PUNCT && str_eq(t.text, s); }

static macro_t * pp_find_macro(preprocessor_t & pp, const char * name)
{
    for (int i = 0; i < pp.macros.count; i++)
        if (str_eq(pp.macros[i].name, name)) return &pp.macros[i];
    return 0;
}

static void pp_process(preprocessor_t & pp, const char * path, list_t<token_t> & out, const char * module);

static const char * canon_path(const char * path)
{
#ifdef _WIN32
    char r[1024];
    return _fullpath(r, path, sizeof(r)) ? str_dup(r) : path;
#else
    char r[4096];
    return realpath(path, r) ? str_dup(r) : path;
#endif
}

// "geometry" + "dist" -> "geometry.dist"; the global prefix "" adds nothing
static const char * qualify(const char * prefix, const char * name)
{
    return prefix && *prefix ? str_format("%s.%s", prefix, name) : name;
}

// private to its module: _name (special functions like __len__ and _on_destroy are public)
static bool is_private_name(const char * n)
{
    int len = (int)strlen(n);
    if (n[0] != '_' || str_eq(n, "_on_destroy")) return false;
    return !(len > 4 && n[1] == '_' && n[len - 1] == '_' && n[len - 2] == '_');
}

static module_t * find_module(const char * prefix)
{
    for (int i = 0; i < g_modules.count; i++)
        if (str_eq(g_modules[i].prefix, prefix)) return &g_modules[i];
    return 0;
}

// is `path` inside a library directory (--lib, or lib/ next to the compiler)?
// compared as real paths: the same file named from another directory is the same file
static bool path_in_lib(const char * path)
{
    static const char * dirs[2] = { 0, 0 };
    if (!dirs[0])
    {
        dirs[0] = canon_path(g_lib_dir);
        dirs[1] = canon_path(str_format("%s/lib", compiler_exe_dir()));
    }
    const char * p = canon_path(path);
    for (int i = 0; i < 2; i++)
    {
        size_t n = strlen(dirs[i]);
        if (strncmp(p, dirs[i], n) == 0 && (p[n] == '/' || p[n] == '\\')) return true;
    }
    return false;
}

static source_file_t * new_file(const char * path, const char * module)
{
    source_file_t * file = allocate<source_file_t>(g_arena);
    file->path = str_dup(path);
    file->module = module && *module ? module : 0;
    file->is_lib = path_in_lib(path);
    return file;
}

static void pp_run(preprocessor_t & pp, source_file_t * file, list_t<token_t> & out);

// load the module at `path` once (a package's _package.cp first); returns it
static module_t * pp_module(preprocessor_t & pp, const char * path, list_t<token_t> & out, src_pos_t at)
{
    const char * key = canon_path(path);
    for (int i = 0; i < g_modules.count; i++)
        if (str_eq(g_modules[i].key, key)) return &g_modules[i];
    const char * base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char * dot = strrchr(base, '.');
    const char * stem = str_dup(base, dot ? (int)(dot - base) : -1);
    const char * dir = dir_of(path);
    bool init = str_eq(stem, "_package");
    const char * package = package_prefix(dir, at);
    if (package && !init) // python: the package runs before its modules
        pp_module(pp, str_format("%s/_package.cp", dir), out, at);
    else if (init) // and a package inside one runs after its parent
        if (is_package(dir_of(canon_path(dir)))) pp_module(pp, str_format("%s/../_package.cp", dir), out, at);
    if (!init && !is_ident(stem)) error_at(at, "can't import '%s': a module's file name must be an identifier", base);
    const char * prefix = init ? package : package ? str_format("%s.%s", package, stem) : stem;
    for (int n = 2; !package; n++) // two "util" modules in different folders: util, util2
    {
        if (!find_module(prefix)) break;
        prefix = str_format("%s%d", stem, n);
    }
    module_t m = { key, prefix, package, init ? dir : 0, new_file(path, prefix) };
    push(g_modules, m);
    module_t * r = &g_modules[g_modules.count - 1];
    source_file_t * file = r->file;
    pp_run(pp, file, out);
    return find_module(prefix); // g_modules may have grown
}

static macro_t * pp_lookup_macro(preprocessor_t & pp, source_file_t * file, const char * name)
{
    macro_t * m = 0;
    for (source_file_t * f = file; f && !m; f = f->parent)
    {
        if (f->module && !strchr(name, '.')) m = pp_find_macro(pp, qualify(f->module, name));
        for (int i = 0; !m && i < f->froms.count; i++)
            if (str_eq(f->froms[i].a, name)) m = pp_find_macro(pp, f->froms[i].b);
    }
    return m ? m : pp_find_macro(pp, name);
}

// may code in module `from` use the _names of module `to`? its own ones, and
// (like python's package-internal names) any in the same package
static bool can_see_private(const char * from, const char * to)
{
    if (!*to || (from && str_eq(from, to))) return true;
    size_t t = strlen(to); // a submodule block sees its parent's
    if (from && strncmp(from, to, t) == 0 && from[t] == '.') return true;
    module_t * m = find_module(to);
    const char * pkg = m ? m->package : 0;
    size_t n = pkg ? strlen(pkg) : 0;
    return from && pkg && strncmp(from, pkg, n) == 0 && (from[n] == 0 || from[n] == '.');
}

// the module `name` names inside module `prefix`: a submodule of a package
// (loaded on first use when `pp` is given), or a module it imported
static const char * submodule(preprocessor_t * pp, const char * prefix, const char * name, src_pos_t at)
{
    module_t * m = find_module(prefix);
    if (!m) return 0;
    for (int k = 0; m->file && k < m->file->imports.count; k++)
        if (str_eq(m->file->imports[k].a, name)) return m->file->imports[k].b;
    const char * q = qualify(prefix, name);
    if (find_module(q)) return q;
    if (!pp || !m->pkg_dir) return 0;
    const char * d = str_format("%s/%s", m->pkg_dir, name);
    const char * path = is_package(d) ? str_format("%s/_package.cp", d) : str_format("%s.cp", d);
    if (!file_exists(path)) return 0;
    list_t<token_t> toks = {}; // not in the middle of this statement: after everything
    const char * r = pp_module(*pp, path, toks, at)->prefix;
    for (int i = 0; i < toks.count; i++) push(pp->later, toks[i]);
    free(toks.items);
    return r;
}

// what `name` in module `prefix` means: prefix.name, or what the module
// took with `from` (a package re-exporting: from "shapes" import area)
static const char * member_name(const char * from, const char * prefix, const char * name, src_pos_t at, const char * shown)
{
    if (is_private_name(name) && !can_see_private(from, prefix))
        error_at(at, "'%s' is private to module '%s'", name, shown);
    module_t * m = find_module(prefix);
    for (int k = 0; m && m->file && k < m->file->froms.count; k++)
        if (str_eq(m->file->froms[k].a, name)) return m->file->froms[k].b;
    return qualify(prefix, name);
}

// `alias.name` (or `pkg.sub.name`) at tokens[i], alias imported in `file`:
// one qualified identifier in `tok`. returns the tokens it used up past the first
static int pp_qualify(preprocessor_t * pp, source_file_t * file, list_t<token_t> & tokens, int i, token_t & tok)
{
    if (!(tok.kind == TOK_IDENT && i + 2 < tokens.count && tok_is_punct_pp(tokens[i + 1], ".")
          && tokens[i + 2].kind == TOK_IDENT)) return 0;
    if (i > 0 && (tok_is_punct_pp(tokens[i - 1], ".") || tok_is_punct_pp(tokens[i - 1], "->"))) return 0;
    const char * prefix = 0;
    for (source_file_t * f = file; f && !prefix; f = f->parent) // a submodule block: then its parent's
        for (int k = 0; k < f->imports.count; k++)
            if (str_eq(f->imports[k].a, tok.text)) prefix = f->imports[k].b;
    if (!prefix) return 0;
    const char * shown = tok.text;
    int used = 2;
    while (*prefix && i + used + 2 < tokens.count && tok_is_punct_pp(tokens[i + used + 1], ".")
           && tokens[i + used + 2].kind == TOK_IDENT)
    {
        const char * sub = submodule(pp, prefix, tokens[i + used].text, tokens[i + used].pos);
        if (!sub) break;
        prefix = sub;
        shown = tokens[i + used].text;
        used += 2;
    }
    tok.text = member_name(file->module, prefix, tokens[i + used].text, tokens[i + used].pos, shown);
    return used;
}

// expand one file's token list into `out`
static void pp_process_tokens(preprocessor_t & pp, list_t<token_t> & tokens,
                              source_file_t * top, list_t<token_t> & out)
{
    const char * my_dir = dir_of(top->path);
    int depth = 0; // { } nesting: imports only at the top level

    for (int i = 0; i < tokens.count; i++)
    {
        token_t tok = tokens[i];
        if (tok.kind == TOK_EOF) break; // caller appends the final EOF
        source_file_t * file = tok.pos.file ? tok.pos.file : top; // inside a submodule block: its own
        if (tok_is_punct_pp(tok, "{")) depth++;
        if (tok_is_punct_pp(tok, "}")) depth--;

        if (tok.kind == TOK_KEYWORD && str_eq(tok.text, "include"))
            error_at(tok.pos, "'include' is replaced by modules: import \"name\" (then name.thing), "
                              "or from \"name\" import thing");

        // ---- import "path" [as alias]   /   from "path" import a, b ----
        bool stmt_start = i == 0 || tok.newline_before || tok_is_punct_pp(tokens[i - 1], ";");
        if (tok.kind == TOK_IDENT && stmt_start && tokens[i + 1].kind == TOK_STR
            && (str_eq(tok.text, "import") || str_eq(tok.text, "from")))
        {
            if (depth) error_at(tok.pos, "imports belong at the top level of a file");
            token_t & arg = tokens[i + 1];
            char * full = pp_resolve_path(pp, arg.str_val, my_dir);
            if (!full)
            {
                const char * d = str_format("%s/%s", my_dir, module_path(arg.str_val));
#ifdef _WIN32
                struct _stat st;
                bool folder = _stat(d, &st) == 0 && (st.st_mode & _S_IFDIR); // windows can't fopen a folder
#else
                FILE * f = fopen(str_format("%s/.", d), "rb");
                if (f) fclose(f);
                bool folder = f != 0;
#endif
                error_at(arg.pos, "cannot find module '%s'%s", arg.str_val,
                         folder ? " (the folder is not a package: add a _package.cp to it)" : "");
            }
            if (str_eq(canon_path(full), canon_path(file->path)))
                error_at(arg.pos, "import \"%s\" finds this file itself: rename the file (it hides "
                                  "any module of that name in lib/)", arg.str_val);
            module_t * mod = pp_module(pp, full, out, arg.pos);
            const char * prefix = mod->prefix;
            i += 2;
            if (str_eq(tok.text, "import"))
            {
                const char * alias = mod->package ? strrchr(prefix, '.') : 0;
                alias = alias ? alias + 1 : mod->package ? prefix : 0;
                if (!alias)
                {
                    alias = strrchr(arg.str_val, '/');
                    alias = alias ? alias + 1 : arg.str_val;
                    const char * dot = strrchr(alias, '.');
                    alias = str_dup(alias, dot ? (int)(dot - alias) : -1);
                }
                if (tokens[i].kind == TOK_IDENT && str_eq(tokens[i].text, "as") && !tokens[i].newline_before)
                {
                    if (tokens[i + 1].kind != TOK_IDENT) error_at(tokens[i].pos, "expected a name after 'as'");
                    alias = tokens[i + 1].text;
                    i += 2;
                }
                if (!is_ident(alias)) error_at(arg.pos, "name the module: import \"%s\" as m", arg.str_val);
                name_pair_t im = { alias, prefix };
                push(file->imports, im);
            }
            else
            {
                if (!(tokens[i].kind == TOK_IDENT && str_eq(tokens[i].text, "import")))
                    error_at(tokens[i].pos, "expected 'import' in from \"%s\" import name, ...", arg.str_val);
                for (i++; ; i += 2)
                {
                    token_t & n = tokens[i];
                    if (n.kind != TOK_IDENT) error_at(n.pos, "expected a name to import");
                    const char * sub = *prefix ? submodule(&pp, prefix, n.text, n.pos) : 0;
                    if (sub) // from "geo" import shapes: a module
                    {
                        name_pair_t im = { n.text, sub };
                        push(file->imports, im);
                    }
                    else
                    {
                        name_pair_t f = { n.text, member_name(file->module, prefix, n.text, n.pos, prefix) };
                        push(file->froms, f);
                    }
                    if (!tok_is_punct_pp(tokens[i + 1], ",")) break;
                }
                i++;
            }
            i--;
            continue;
        }

        i += pp_qualify(&pp, file, tokens, i, tok);

        // ---- define NAME tokens-until-end-of-line ----
        if (tok.kind == TOK_KEYWORD && str_eq(tok.text, "define"))
        {
            token_t & name = tokens[i + 1];
            if (name.kind != TOK_IDENT) error_at(tok.pos, "expected name after 'define'");
            macro_t macro = {};
            macro.name = qualify(file->module, name.text);
            int j = i + 2;
            while (j < tokens.count && tokens[j].kind != TOK_EOF && !tokens[j].newline_before)
                push(macro.body, tokens[j++]);
            if (macro.body.count == 0) error_at(name.pos, "empty macro body");
            push(pp.macros, macro);
            i = j - 1;
            continue;
        }

        // ---- macro expansion ----
        if (tok.kind == TOK_IDENT)
        {
            macro_t * m = pp_lookup_macro(pp, file, tok.text);
            if (m)
            {
                for (int k = 0; k < m->body.count; k++)
                {
                    token_t t = m->body[k];
                    t.pos = tok.pos; // report errors at the use site
                    t.newline_before = (k == 0) ? tok.newline_before : false;
                    push(out, t);
                }
                continue;
            }
        }

        push(out, tok);
    }
}

// `submodule name { ... }` at a module's top level: the block is the module
// "<module>.name" (files.path), its tokens given a file of their own that
// sees the enclosing module's names. the header and the closing } go away
static void pp_submodules(list_t<token_t> & in, int from, int to, source_file_t * file, list_t<token_t> & out)
{
    int depth = 0;
    for (int i = from; i < to; i++)
    {
        token_t t = in[i];
        bool stmt_start = i == from || t.newline_before || tok_is_punct_pp(in[i - 1], ";");
        if (!depth && stmt_start && t.kind == TOK_IDENT && str_eq(t.text, "submodule") && i + 2 < to
            && in[i + 1].kind == TOK_IDENT && tok_is_punct_pp(in[i + 2], "{"))
        {
            if (!file->module) error_at(t.pos, "a submodule belongs in a module (a file that is imported)");
            const char * name = in[i + 1].text;
            int close = i + 3;
            for (int d = 1; close < to; close++)
            {
                if (tok_is_punct_pp(in[close], "{")) d++;
                if (tok_is_punct_pp(in[close], "}") && --d == 0) break;
            }
            if (close >= to) error_at(in[i + 2].pos, "submodule '%s' has no closing '}'", name);
            source_file_t * sub = new_file(file->path, qualify(file->module, name));
            sub->src = file->src;
            sub->parent = file;
            if (find_module(sub->module)) error_at(in[i + 1].pos, "'%s' is already a module", sub->module);
            module_t m = { str_format("%s{%s}", canon_path(file->path), sub->module), sub->module, file->module, 0, sub };
            push(g_modules, m);
            name_pair_t alias = { name, sub->module }; // `path.join` in the module and its blocks
            push(file->imports, alias);
            if (in[i + 3].pos.line == t.pos.line) in[i + 3].newline_before = true; // submodule x { int f() ...
            pp_submodules(in, i + 3, close, sub, out);
            i = close;
            continue;
        }
        if (tok_is_punct_pp(t, "{")) depth++;
        if (tok_is_punct_pp(t, "}")) depth--;
        t.pos.file = file;
        push(out, t);
    }
}

static void pp_run(preprocessor_t & pp, source_file_t * file, list_t<token_t> & out)
{
    if (pp_already_included(pp, file->path)) return;
    push(pp.included, (const char *)str_dup(file->path));

    char * src = pp.main_src ? pp.main_src : read_entire_file(file->path);
    pp.main_src = 0; // std is preprocessed first, so steer it past std
    if (!src) fatal("cannot read file '%s'", file->path);
    file->src = src;

    list_t<token_t> raw = lex_file(file);
    if (raw.count) raw[0].newline_before = true; // spliced after another file's last line
    list_t<token_t> tokens = {};
    pp_submodules(raw, 0, raw.count, file, tokens);
    pp_process_tokens(pp, tokens, file, out);
    free(raw.items);
    free(tokens.items);
}

static void pp_process(preprocessor_t & pp, const char * path, list_t<token_t> & out, const char * module)
{
    pp_run(pp, new_file(path, module), out);
}

static bool same_file(const char * a, const char * b)
{
#ifdef _WIN32
    char ra[1024], rb[1024];
    return _fullpath(ra, a, sizeof(ra)) && _fullpath(rb, b, sizeof(rb)) && _stricmp(ra, rb) == 0;
#else
    char ra[4096], rb[4096];
    return realpath(a, ra) && realpath(b, rb) && strcmp(ra, rb) == 0;
#endif
}

static list_t<token_t> preprocess_file(preprocessor_t & pp, const char * path)
{
    list_t<token_t> out = {};
    g_pp = &pp;

    // the std prelude is always available (print, len, alloc, ...)
    if (!pp.no_std)
    {
        char * std_path = pp_resolve_path(pp, "std", dir_of(path));
        if (!std_path) fatal("cannot find standard library 'std.cp' (searched next to "
                             "your file, in --lib dir, and in <compiler>/lib)");
        char * main_src = pp.main_src;
        pp.main_src = 0;
        if (!same_file(std_path, path)) pp_process(pp, std_path, out, 0); // editing std itself
        pp.main_src = main_src;
        module_t s = { canon_path(std_path), "", 0, 0, 0 }; // import "std": the global names
        push(g_modules, s);
    }
    module_t m = { canon_path(path), "", 0, 0, 0 }; // a module importing the main file back
    push(g_modules, m);

    pp_process(pp, path, out, 0);
    for (int i = 0; i < pp.later.count; i++) push(out, pp.later[i]);

    token_t eof = {};
    eof.kind = TOK_EOF;
    eof.text = "<eof>";
    eof.newline_before = true;
    push(out, eof);
    return out;
}
