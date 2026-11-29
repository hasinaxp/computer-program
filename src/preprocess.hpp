#pragma once

// ============================================================================
//  preprocess.hpp
//
//  Token level preprocessor. Runs between the lexer and the parser:
//
//    include "path"        splice another file's tokens in place (deduped,
//                          so mutual includes are fine). "std" and "thread"
//                          resolve from the standard library directory.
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

#ifdef __linux__
#include <unistd.h>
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
    return ".";
}

static char * pp_resolve_path(preprocessor_t & pp, const char * name, const char * from_dir)
{
    // bare names like "std" mean "std.cp"
    const char * file = strchr(name, '.') ? name : str_format("%s.cp", name);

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

static macro_t * pp_find_macro(preprocessor_t & pp, const char * name)
{
    for (int i = 0; i < pp.macros.count; i++)
        if (str_eq(pp.macros[i].name, name)) return &pp.macros[i];
    return 0;
}

static void pp_process(preprocessor_t & pp, const char * path, list_t<token_t> & out);

// expand one file's token list into `out`
static void pp_process_tokens(preprocessor_t & pp, list_t<token_t> & tokens,
                              const char * path, list_t<token_t> & out)
{
    const char * my_dir = dir_of(path);

    for (int i = 0; i < tokens.count; i++)
    {
        token_t tok = tokens[i];
        if (tok.kind == TOK_EOF) break; // caller appends the final EOF

        // ---- include "name" ----
        if (tok.kind == TOK_KEYWORD && str_eq(tok.text, "include"))
        {
            token_t & arg = tokens[i + 1];
            if (arg.kind != TOK_STR) error_at(tok.pos, "expected string after 'include'");
            char * full = pp_resolve_path(pp, arg.str_val, my_dir);
            if (!full) error_at(arg.pos, "cannot find include '%s'", arg.str_val);
            pp_process(pp, full, out);
            i++; // skip the string token
            continue;
        }

        // ---- define NAME tokens-until-end-of-line ----
        if (tok.kind == TOK_KEYWORD && str_eq(tok.text, "define"))
        {
            token_t & name = tokens[i + 1];
            if (name.kind != TOK_IDENT) error_at(tok.pos, "expected name after 'define'");
            macro_t macro = {};
            macro.name = name.text;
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
            macro_t * m = pp_find_macro(pp, tok.text);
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

static void pp_process(preprocessor_t & pp, const char * path, list_t<token_t> & out)
{
    if (pp_already_included(pp, path)) return;
    push(pp.included, (const char *)str_dup(path));

    char * src = pp.main_src ? pp.main_src : read_entire_file(path);
    pp.main_src = 0; // std is preprocessed first, so steer it past std
    if (!src) fatal("cannot read file '%s'", path);

    source_file_t * file = allocate<source_file_t>(g_arena);
    file->path = str_dup(path);
    file->src  = src;

    list_t<token_t> tokens = lex_file(file);
    pp_process_tokens(pp, tokens, path, out);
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
        if (!same_file(std_path, path)) pp_process(pp, std_path, out); // editing std itself
        pp.main_src = main_src;
    }

    pp_process(pp, path, out);

    token_t eof = {};
    eof.kind = TOK_EOF;
    eof.text = "<eof>";
    eof.newline_before = true;
    push(out, eof);
    return out;
}
