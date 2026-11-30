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
    list_t<name_pair_t>  modules;     // canonical path -> module prefix ("" = global)
};

// entry point: load `path`, preprocess it (with the std prelude), and return
// the final token stream ready for the parser.
static list_t<token_t> preprocess_file(preprocessor_t & pp, const char * path);

// ============================================================================
// implementation
// ============================================================================

static const char * dir_of(const char * path)
{
    const char * slash = strrchr(path, '/');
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

static char * pp_resolve_path(preprocessor_t & pp, const char * name, const char * from_dir)
{
    // bare names like "std" or "../util" mean "std.cp" / "../util.cp"
    size_t n = strlen(name);
    const char * file = n > 3 && str_eq(name + n - 3, ".cp") ? name : str_format("%s.cp", name);

    const char * candidates[] = {
        str_format("%s/%s", from_dir, file),
        str_format("%s/%s", pp.lib_dir, file),
        str_format("%s/lib/%s", compiler_exe_dir(), file),
        file,
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++)
    {
        FILE * f = fopen(candidates[i], "rb");
        if (f) { fclose(f); return (char *)candidates[i]; }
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

// load the module at `path` once; returns its prefix
static const char * pp_module(preprocessor_t & pp, const char * path, list_t<token_t> & out, src_pos_t at)
{
    const char * key = canon_path(path);
    for (int i = 0; i < pp.modules.count; i++)
        if (str_eq(pp.modules[i].a, key)) return pp.modules[i].b;
    const char * base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char * dot = strrchr(base, '.');
    const char * stem = str_dup(base, dot ? (int)(dot - base) : -1);
    bool ident = isalpha((unsigned char)stem[0]) || stem[0] == '_';
    for (const char * c = stem; *c; c++) ident &= isalnum((unsigned char)*c) || *c == '_';
    if (!ident) error_at(at, "can't import '%s': a module's file name must be an identifier", base);
    const char * prefix = stem;
    for (int n = 2; ; n++) // two "util" modules in different folders: util, util2
    {
        bool taken = false;
        for (int i = 0; i < pp.modules.count; i++) taken |= str_eq(pp.modules[i].b, prefix);
        if (!taken) break;
        prefix = str_format("%s%d", stem, n);
    }
    name_pair_t m = { key, prefix };
    push(pp.modules, m);
    pp_process(pp, path, out, prefix);
    return prefix;
}

static macro_t * pp_lookup_macro(preprocessor_t & pp, source_file_t * file, const char * name)
{
    macro_t * m = 0;
    if (file->module && !strchr(name, '.')) m = pp_find_macro(pp, qualify(file->module, name));
    for (int i = 0; !m && i < file->froms.count; i++)
        if (str_eq(file->froms[i].a, name)) m = pp_find_macro(pp, file->froms[i].b);
    return m ? m : pp_find_macro(pp, name);
}

// `alias.name` at tokens[i], alias imported in `file`: one qualified
// identifier in `tok`. returns the tokens it used up past the first (0 or 2)
static int pp_qualify(source_file_t * file, list_t<token_t> & tokens, int i, token_t & tok)
{
    if (!(tok.kind == TOK_IDENT && i + 2 < tokens.count && tok_is_punct_pp(tokens[i + 1], ".")
          && tokens[i + 2].kind == TOK_IDENT)) return 0;
    if (i > 0 && (tok_is_punct_pp(tokens[i - 1], ".") || tok_is_punct_pp(tokens[i - 1], "->"))) return 0;
    const char * prefix = 0;
    for (int k = 0; k < file->imports.count; k++)
        if (str_eq(file->imports[k].a, tok.text)) prefix = file->imports[k].b;
    if (!prefix) return 0;
    const char * name = tokens[i + 2].text;
    if (*prefix && is_private_name(name) && !(file->module && str_eq(file->module, prefix)))
        error_at(tokens[i + 2].pos, "'%s' is private to module '%s'", name, tok.text);
    tok.text = qualify(prefix, name);
    return 2;
}

// expand one file's token list into `out`
static void pp_process_tokens(preprocessor_t & pp, list_t<token_t> & tokens,
                              source_file_t * file, list_t<token_t> & out)
{
    const char * my_dir = dir_of(file->path);
    int depth = 0; // { } nesting: imports only at the top level

    for (int i = 0; i < tokens.count; i++)
    {
        token_t tok = tokens[i];
        if (tok.kind == TOK_EOF) break; // caller appends the final EOF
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
            if (!full) error_at(arg.pos, "cannot find module '%s'", arg.str_val);
            const char * prefix = pp_module(pp, full, out, arg.pos);
            i += 2;
            if (str_eq(tok.text, "import"))
            {
                const char * alias = strrchr(arg.str_val, '/');
                alias = alias ? alias + 1 : arg.str_val;
                const char * dot = strrchr(alias, '.');
                alias = str_dup(alias, dot ? (int)(dot - alias) : -1);
                if (tokens[i].kind == TOK_IDENT && str_eq(tokens[i].text, "as") && !tokens[i].newline_before)
                {
                    if (tokens[i + 1].kind != TOK_IDENT) error_at(tokens[i].pos, "expected a name after 'as'");
                    alias = tokens[i + 1].text;
                    i += 2;
                }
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
                    if (*prefix && is_private_name(n.text))
                        error_at(n.pos, "'%s' is private to module '%s'", n.text, prefix);
                    name_pair_t f = { n.text, qualify(prefix, n.text) };
                    push(file->froms, f);
                    if (!tok_is_punct_pp(tokens[i + 1], ",")) break;
                }
                i++;
            }
            i--;
            continue;
        }

        i += pp_qualify(file, tokens, i, tok);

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

static void pp_process(preprocessor_t & pp, const char * path, list_t<token_t> & out, const char * module)
{
    if (pp_already_included(pp, path)) return;
    push(pp.included, (const char *)str_dup(path));

    char * src = pp.main_src ? pp.main_src : read_entire_file(path);
    pp.main_src = 0; // std is preprocessed first, so steer it past std
    if (!src) fatal("cannot read file '%s'", path);

    source_file_t * file = allocate<source_file_t>(g_arena);
    file->path = str_dup(path);
    file->src  = src;
    file->module = module && *module ? module : 0;

    list_t<token_t> tokens = lex_file(file);
    pp_process_tokens(pp, tokens, file, out);
    free(tokens.items);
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
        name_pair_t s = { canon_path(std_path), "" }; // import "std": the global names
        push(pp.modules, s);
    }
    name_pair_t m = { canon_path(path), "" }; // a module importing the main file back
    push(pp.modules, m);

    pp_process(pp, path, out, 0);

    token_t eof = {};
    eof.kind = TOK_EOF;
    eof.text = "<eof>";
    eof.newline_before = true;
    push(out, eof);
    return out;
}
