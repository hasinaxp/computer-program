#pragma once

// ============================================================================
//  lex.hpp
//
//  Turns source text into a flat list of token_t.
//
//  Notable properties:
//    - every token records whether a newline appeared before it
//      (`newline_before`) - this is what makes semicolons optional.
//    - f-strings (f"a = {x}") are lexed as a single TOK_FSTR token holding
//      the raw body; the parser decodes the text pieces and re-lexes each
//      `{...}` hole with `lex_source()` at the hole's own line and column.
//      f-strings may span lines (plain "..." strings may not), and a hole is
//      plain code, so quotes nest in it: f"{concat(a, "!")}".
// ============================================================================

#include "dtypes.hpp"

static list_t<token_t> lex_file(source_file_t * file);            // whole file
static list_t<token_t> lex_source(source_file_t * file,           // substring,
                                  const char * src, src_pos_t at);// for f-strings

// ============================================================================
// implementation
// ============================================================================

static const char * g_keywords[] = {
    "if", "else", "while", "for", "return", "break", "continue",
    "struct", "let", "switch", "case", "default", "sizeof", "match",
    "true", "false", "null", "template", "operator", "fn",
    "include", "define", "defer", "enum", "const", "typedef", "extern",
    "int", "uint", "float", "char", "bool", "void", "byte", "bytes",
    "int8", "int16", "int32", "uint16", "uint32", "float32",
};

static bool is_keyword(const char * s)
{
    for (size_t i = 0; i < sizeof(g_keywords) / sizeof(g_keywords[0]); i++)
        if (str_eq(s, g_keywords[i])) return true;
    return false;
}

static bool is_type_keyword(const char * s)
{
    static const char * names[] = { "int", "uint", "float", "char", "bool", "void", "byte", "bytes",
                                    "int8", "int16", "int32", "uint16", "uint32", "float32" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (str_eq(s, names[i])) return true;
    return false;
}

struct lexer_t
{
    source_file_t * file;
    const char *    src;
    const char *    at;
    int             line;
    int             col;
    bool            saw_newline;
};

static src_pos_t lexer_pos(lexer_t & lx)
{
    src_pos_t pos = { lx.file, lx.line, lx.col };
    return pos;
}

static char lexer_advance(lexer_t & lx)
{
    char c = *lx.at++;
    if (c == '\n') { lx.line++; lx.col = 1; }
    else           { lx.col++; }
    return c;
}

static void skip_whitespace_and_comments(lexer_t & lx)
{
    for (;;)
    {
        char c = *lx.at;
        if (c == '\n') { lx.saw_newline = true; lexer_advance(lx); }
        else if (c == ' ' || c == '\t' || c == '\r') lexer_advance(lx);
        else if (c == '/' && lx.at[1] == '/')
        {
            while (*lx.at && *lx.at != '\n') lexer_advance(lx);
        }
        else if (c == '/' && lx.at[1] == '*')
        {
            src_pos_t start = lexer_pos(lx);
            lexer_advance(lx); lexer_advance(lx);
            while (*lx.at && !(lx.at[0] == '*' && lx.at[1] == '/'))
            {
                if (*lx.at == '\n') lx.saw_newline = true;
                lexer_advance(lx);
            }
            if (!*lx.at) error_at(start, "unterminated /* comment");
            lexer_advance(lx); lexer_advance(lx);
        }
        else break;
    }
}

static bool is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(char c)       { return c >= '0' && c <= '9'; }
static bool is_ident_char(char c)  { return is_ident_start(c) || is_digit(c); }

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char decode_escape(lexer_t & lx)
{
    src_pos_t pos = lexer_pos(lx);
    char c = lexer_advance(lx);
    switch (c)
    {
        case 'n':  return '\n';
        case 't':  return '\t';
        case 'r':  return '\r';
        case '0':  return '\0';
        case '\\': return '\\';
        case '\'': return '\'';
        case '"':  return '"';
        case '{':  return '{';   // escaped brace inside f-strings
        case '}':  return '}';
        case 'x':
        {
            int hi = hex_digit(lexer_advance(lx));
            int lo = hi < 0 ? -1 : hex_digit(lexer_advance(lx)); // never past a \0
            if (hi < 0 || lo < 0) error_at(pos, "bad \\x escape");
            return (char)(hi * 16 + lo);
        }
    }
    error_at(pos, "unknown escape '\\%c'", c);
    return 0;
}

// """ was the old multiline string; any """ is now an error that says what
// replaced it (it can't be valid code: adjacent string literals don't join).
static void reject_triple_quote(lexer_t & lx, src_pos_t start)
{
    if (lx.at[0] == '"' && lx.at[1] == '"' && lx.at[2] == '"')
        error_at(start, "\"\"\" strings are gone: an f-string can span lines (f\"...\")");
}

// lex one "..." body. returns decoded content.
static void lex_string_body(lexer_t & lx, token_t & tok)
{
    src_pos_t start = lexer_pos(lx);
    reject_triple_quote(lx, start);
    lexer_advance(lx); // opening "

    sb_t sb = {};
    for (;;)
    {
        char c = *lx.at;
        if (!c) error_at(start, "unterminated string");
        if (c == '"') { lexer_advance(lx); break; }
        if (c == '\n') error_at(start, "newline in string (an f-string can span lines: f\"...\")");
        lexer_advance(lx);
        if (c == '\\') sb_append_char(sb, decode_escape(lx));
        else            sb_append_char(sb, c);
    }
    tok.kind    = TOK_STR;
    tok.str_len = sb.len;
    tok.str_val = sb_finish(sb);
    tok.text    = tok.str_val;
}

// an f-string hole is code running from just past its '{' to the matching
// '}'. braces nest, and "..." / '.' literals inside are skipped whole (they may
// hold braces and quotes, but not newlines). returns the code's length, or -1
// if the hole is never closed. shared by the lexer and the parser.
static int fstring_hole_len(const char * s)
{
    int depth = 1;
    for (int i = 0; s[i]; i++)
    {
        char c = s[i];
        if (c == '"' || c == '\'')
        {
            for (i++; s[i] != c; i++)
            {
                if (!s[i] || s[i] == '\n') return -1;
                if (s[i] == '\\' && s[i + 1] && s[i + 1] != '\n') i++;
            }
        }
        else if (c == '{') depth++;
        else if (c == '}' && --depth == 0) return i;
    }
    return -1;
}

// f"..." keeps its body raw (escapes and holes untouched): the parser splits
// and decodes it. the body may span lines; a hole may hold its own quotes.
static void lex_fstring_body(lexer_t & lx, token_t & tok)
{
    src_pos_t start = tok.pos; // the 'f'
    reject_triple_quote(lx, start);
    lexer_advance(lx); // opening "
    const char * body = lx.at;
    for (;;)
    {
        char c = *lx.at;
        if (!c) error_at(start, "unterminated f-string");
        if (c == '"') break;
        if (c == '{')
        {
            int n = fstring_hole_len(lx.at + 1);
            if (n < 0) error_at(lexer_pos(lx), "unmatched '{' in f-string (use \\{ for a literal brace)");
            for (int k = 0; k < n + 2; k++) lexer_advance(lx); // { code }
            continue;
        }
        lexer_advance(lx);
        if (c == '\\' && *lx.at) lexer_advance(lx); // an escape stays whole: \" \{
    }
    int n = (int)(lx.at - body);
    lexer_advance(lx); // closing "
    tok.kind    = TOK_FSTR;
    tok.str_val = str_dup(body, n);
    tok.str_len = n;
    tok.text    = tok.str_val;
}

static void lex_number(lexer_t & lx, token_t & tok)
{
    src_pos_t pos = lexer_pos(lx);
    const char * start = lx.at;

    if (lx.at[0] == '0' && (lx.at[1] == 'x' || lx.at[1] == 'X'))
    {
        lexer_advance(lx); lexer_advance(lx);
        uint64_t v = 0;
        while (hex_digit(*lx.at) >= 0) v = v * 16 + (uint64_t)hex_digit(lexer_advance(lx));
        tok.kind = TOK_INT;
        tok.int_val = (int64_t)v;
    }
    else
    {
        bool is_float = false;
        while (is_digit(*lx.at)) lexer_advance(lx);
        if (*lx.at == '.' && is_digit(lx.at[1]))
        {
            is_float = true;
            lexer_advance(lx);
            while (is_digit(*lx.at)) lexer_advance(lx);
        }
        if (*lx.at == 'e' || *lx.at == 'E')
        {
            is_float = true;
            lexer_advance(lx);
            if (*lx.at == '+' || *lx.at == '-') lexer_advance(lx);
            while (is_digit(*lx.at)) lexer_advance(lx);
        }
        char buf[64];
        int n = (int)(lx.at - start);
        if (n >= (int)sizeof(buf)) error_at(pos, "number literal too long");
        memcpy(buf, start, (size_t)n);
        buf[n] = 0;
        if (is_float) { tok.kind = TOK_FLOAT; tok.float_val = strtod(buf, 0); }
        else          { tok.kind = TOK_INT;   tok.int_val = (int64_t)strtoull(buf, 0, 10); }
    }
    if (*lx.at == 'u' || *lx.at == 'U')
    {
        lexer_advance(lx);
        if (tok.kind != TOK_INT) error_at(pos, "'u' suffix only valid on integers");
        tok.kind = TOK_UINT;
    }
    tok.text = intern(start, (int)(lx.at - start));
}

// longest-match punctuation table (order matters: longest first)
static const char * g_puncts[] = {
    "<<=", ">>=", "...",
    "==", "!=", "<=", ">=", "&&", "||", "++", "--",
    "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "@=",
    "<<", ">>", "->", "=>", "::", "..",
    "+", "-", "*", "/", "%", "=", "<", ">", "!", "~", "&", "|", "^",
    "(", ")", "{", "}", "[", "]", ",", ";", ":", ".", "?", "@", "#",
};

static list_t<token_t> lex_source(source_file_t * file, const char * src, src_pos_t at)
{
    lexer_t lx = {};
    lx.file = file;
    lx.src  = src;
    lx.at   = src;
    lx.line = at.line;
    lx.col  = at.col;

    list_t<token_t> tokens = {};
    for (;;)
    {
        skip_whitespace_and_comments(lx);

        token_t tok = {};
        tok.pos            = lexer_pos(lx);
        tok.newline_before = lx.saw_newline;
        lx.saw_newline     = false;

        char c = *lx.at;
        if (!c)
        {
            tok.kind = TOK_EOF;
            tok.text = "<eof>";
            tok.newline_before = true;
            push(tokens, tok);
            break;
        }

        if (is_ident_start(c))
        {
            const char * start = lx.at;
            while (is_ident_char(*lx.at)) lexer_advance(lx);

            // f"..." string prefix
            if (lx.at - start == 1 && *start == 'f' && *lx.at == '"')
            {
                lex_fstring_body(lx, tok);
                push(tokens, tok);
                continue;
            }
            tok.text = intern(start, (int)(lx.at - start)); // one copy per spelling
            tok.kind = is_keyword(tok.text) ? TOK_KEYWORD : TOK_IDENT;
            push(tokens, tok);
            continue;
        }

        if (is_digit(c))
        {
            lex_number(lx, tok);
            push(tokens, tok);
            continue;
        }

        if (c == '"')
        {
            lex_string_body(lx, tok);
            push(tokens, tok);
            continue;
        }

        if (c == '\'')
        {
            src_pos_t pos = lexer_pos(lx);
            lexer_advance(lx);
            char v = lexer_advance(lx);
            if (v == '\\') v = decode_escape(lx);
            if (lexer_advance(lx) != '\'') error_at(pos, "unterminated char literal");
            tok.kind = TOK_INT;
            tok.int_val = (unsigned char)v;
            tok.text = str_format("'%c'", v);
            push(tokens, tok);
            continue;
        }

        bool matched = false;
        for (size_t i = 0; i < sizeof(g_puncts) / sizeof(g_puncts[0]); i++)
        {
            size_t n = strlen(g_puncts[i]);
            if (strncmp(lx.at, g_puncts[i], n) == 0)
            {
                for (size_t k = 0; k < n; k++) lexer_advance(lx);
                tok.kind = TOK_PUNCT;
                tok.text = g_puncts[i];
                push(tokens, tok);
                matched = true;
                break;
            }
        }
        if (!matched) error_at(tok.pos, "unexpected character '%c'", c);
    }
    return tokens;
}

static list_t<token_t> lex_file(source_file_t * file)
{
    src_pos_t start = { file, 1, 1 };
    return lex_source(file, file->src, start);
}
