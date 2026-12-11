#pragma once

// ============================================================================
//  ast.hpp
//
//  Recursive descent parser: token stream -> ast_node_t tree.
//
//  Design notes:
//    - optional semicolons: a statement ends at ';', or at a newline, or
//      before '}'. inside any (...) or [...] newlines are ignored, so long
//      expressions can be wrapped in parens (same rules as javascript-ish ASI).
//    - types are parsed into ast "type nodes" and resolved later (sema.hpp),
//      which is what lets templates substitute types at instantiation time.
//    - f-strings are split here: the {expr} holes are re-lexed and parsed
//      into ordinary expression subtrees.
//    - lambdas `(int a, int b) => a + b` become AST_LAMBDA; expr.hpp hoists
//      them into anonymous top level functions.
// ============================================================================

#include "preprocess.hpp"

static ast_node_t * parse_program(list_t<token_t> & tokens);
static void         dump_ast(ast_node_t * node, int depth = 0);

// ============================================================================
// implementation
// ============================================================================

struct parser_t
{
    list_t<token_t> tokens;
    int             at;
    int             paren_depth; // > 0 => newlines do not end statements
    list_t<const char*> * tparams; // the template function being parsed: (T)x is a cast
};

// ---- token helpers ----------------------------------------------------------

static token_t & cur(parser_t & p)          { return p.tokens[p.at]; }
static token_t & peek(parser_t & p, int n)  { int i = p.at + n; return p.tokens[i < p.tokens.count ? i : p.tokens.count - 1]; }
static void      advance(parser_t & p)      { if (cur(p).kind != TOK_EOF) p.at++; }

static bool tok_is_punct(token_t & t, const char * s) { return t.kind == TOK_PUNCT && str_eq(t.text, s); }
static bool tok_is_kw(token_t & t, const char * s)    { return t.kind == TOK_KEYWORD && str_eq(t.text, s); }

static bool is_punct(parser_t & p, const char * s) { return tok_is_punct(cur(p), s); }
static bool is_kw(parser_t & p, const char * s)    { return tok_is_kw(cur(p), s); }

static bool match_punct(parser_t & p, const char * s)
{
    if (!is_punct(p, s)) return false;
    advance(p);
    return true;
}

static bool match_kw(parser_t & p, const char * s)
{
    if (!is_kw(p, s)) return false;
    advance(p);
    return true;
}

static void expect_punct(parser_t & p, const char * s)
{
    if (!match_punct(p, s))
        error_at(cur(p).pos, "expected '%s', got '%s'", s, cur(p).text);
}

static const char * expect_ident(parser_t & p)
{
    if (cur(p).kind != TOK_IDENT)
        error_at(cur(p).pos, "expected identifier, got '%s'", cur(p).text);
    const char * name = cur(p).text;
    advance(p);
    return name;
}

// a statement ends at ';', a newline, '}' or eof.
static void end_statement(parser_t & p)
{
    if (match_punct(p, ";")) { while (match_punct(p, ";")) {} return; }
    token_t & t = cur(p);
    if (t.kind == TOK_EOF || tok_is_punct(t, "}") || t.newline_before) return;
    error_at(t.pos, "expected newline or ';' before '%s'", t.text);
}

// ---- forward decls ----------------------------------------------------------

static ast_node_t * parse_type(parser_t & p);
static ast_node_t * parse_expr(parser_t & p);
static ast_node_t * parse_assign_expr(parser_t & p);
static ast_node_t * parse_statement(parser_t & p);
static ast_node_t * parse_block(parser_t & p);
static ast_node_t * parse_initializer(parser_t & p);
static void         parse_var_decls(parser_t & p, ast_node_t * into);

// ---- types ------------------------------------------------------------------

static bool tok_starts_type(token_t & t)
{
    if (t.kind == TOK_IDENT) return true;
    if (t.kind == TOK_KEYWORD && (is_type_keyword(t.text) || str_eq(t.text, "fn") || str_eq(t.text, "const")
                                  || str_eq(t.text, "extern"))) return true;
    return false;
}

// at `name < types > {` on one line (types: names, *, &, [n], commas)?
static bool generic_value_ahead(parser_t & p)
{
    if (!tok_is_punct(peek(p, 1), "<")) return false;
    int depth = 0;
    for (int i = 1; ; i++)
    {
        token_t & t = peek(p, i);
        if (t.kind == TOK_EOF) return false;
        if (tok_is_punct(t, "<")) depth++;
        else if (tok_is_punct(t, ">")) depth--;
        else if (tok_is_punct(t, ">>")) depth -= 2;
        else if (!(t.kind == TOK_IDENT || t.kind == TOK_INT || (t.kind == TOK_KEYWORD && (is_type_keyword(t.text) || str_eq(t.text, "const")))
                   || tok_is_punct(t, "*") || tok_is_punct(t, "&") || tok_is_punct(t, ",") || tok_is_punct(t, "[") || tok_is_punct(t, "]")))
            return false;
        if (depth < 0) return false;
        if (depth == 0) { token_t & n = peek(p, i + 1); return tok_is_punct(n, "{") && !n.newline_before; }
    }
}

static ast_node_t * parse_type(parser_t & p)
{
    src_pos_t pos = cur(p).pos;
    ast_node_t * type = 0;
    bool is_const = match_kw(p, "const"); // const T* : the T is read only

    if (is_punct(p, "(")) // (int, char*) - a tuple type (anonymous struct)
    {
        advance(p);
        type = make_node(AST_TYPE_TUPLE, pos);
        p.paren_depth++;
        for (;;)
        {
            add_child(type, parse_type(p));
            if (!match_punct(p, ",")) break;
        }
        p.paren_depth--;
        expect_punct(p, ")");
        if (type->children.count < 2)
            error_at(pos, "a tuple type needs at least 2 elements");
    }
    else if (match_kw(p, "fn") || (is_kw(p, "extern") && tok_is_kw(peek(p, 1), "fn"))) // fn(int, char*) -> int
    {                                                                                 // extern fn(...): a C function
        type = make_node(AST_TYPE_FUNC, pos);
        if (match_kw(p, "extern")) { advance(p); type->op = "extern"; }
        ast_node_t * ret = 0;
        expect_punct(p, "(");
        p.paren_depth++;
        list_t<ast_node_t*> params = {};
        while (!is_punct(p, ")"))
        {
            push(params, parse_type(p));
            if (!is_punct(p, ")")) expect_punct(p, ",");
        }
        p.paren_depth--;
        expect_punct(p, ")");
        if (match_punct(p, "->")) ret = parse_type(p);
        else { ret = make_node(AST_TYPE_NAME, pos); ret->name = "void"; }
        add_child(type, ret);
        for (int i = 0; i < params.count; i++) add_child(type, params[i]);
        free(params.items);
    }
    else if (match_kw(p, "bytes")) // bytes<16> / bytes<N>: n raw bytes, a value
    {
        type = make_node(AST_TYPE_BYTES, pos);
        if (!is_punct(p, "<")) error_at(cur(p).pos, "bytes needs a size: bytes<16>");
        advance(p);
        if (cur(p).kind == TOK_INT) type->int_val = cur(p).int_val;
        else if (cur(p).kind == TOK_IDENT) type->name = cur(p).text;
        else error_at(cur(p).pos, "bytes<N> needs an integer literal or a constant for N");
        advance(p);
        if (is_punct(p, ">>")) { cur(p).text = ">"; } // bytes<16> closing a template's '<'
        else expect_punct(p, ">");
    }
    else if (cur(p).kind == TOK_IDENT || (cur(p).kind == TOK_KEYWORD && is_type_keyword(cur(p).text)))
    {
        type = make_node(AST_TYPE_NAME, pos);
        type->name = cur(p).text;
        advance(p);
        if (is_punct(p, "<")) // template arguments: vec_t<int>
        {
            advance(p);
            p.paren_depth++;
            for (;;)
            {
                add_child(type, parse_type(p));
                if (match_punct(p, ",")) continue;
                break;
            }
            p.paren_depth--;
            if (is_punct(p, ">>")) { cur(p).text = ">"; } // split '>>' of nested templates
            else expect_punct(p, ">");
        }
    }
    else
    {
        error_at(pos, "expected type, got '%s'", cur(p).text);
    }
    if (is_const)
    {
        ast_node_t * c = make_node(AST_TYPE_CONST, pos);
        add_child(c, type);
        type = c;
    }

    for (;;)
    {
        if (is_punct(p, "*"))
        {
            advance(p);
            ast_node_t * ptr = make_node(AST_TYPE_PTR, pos);
            add_child(ptr, type);
            type = ptr;
        }
        else if (is_punct(p, "&"))
        {
            advance(p);
            ast_node_t * ref = make_node(AST_TYPE_REF, pos);
            add_child(ref, type);
            type = ref;
        }
        else break;
    }
    return type;
}

// wrap `type` with an array suffix if present:  name[4]  /  name[]
static ast_node_t * parse_array_suffix(parser_t & p, ast_node_t * type)
{
    while (is_punct(p, "[") && !cur(p).newline_before)
    {
        src_pos_t pos = cur(p).pos;
        advance(p);
        ast_node_t * arr = make_node(AST_TYPE_ARRAY, pos);
        if (!is_punct(p, "]"))
        {
            if (cur(p).kind == TOK_INT) arr->int_val = cur(p).int_val;
            else if (cur(p).kind == TOK_IDENT) arr->name = cur(p).text; // a named constant
            else error_at(cur(p).pos, "array size must be an integer literal or a constant");
            advance(p);
        }
        expect_punct(p, "]");
        add_child(arr, type);
        type = arr;
    }
    return type;
}

// does the statement starting here look like a variable declaration?
//   int x        vec2_t v       node_t * n      list_t<int> l      fn(int)->int f
static bool looks_like_decl(parser_t & p)
{
    token_t & t = cur(p);
    if (t.kind == TOK_KEYWORD && (is_type_keyword(t.text) || str_eq(t.text, "let") || str_eq(t.text, "fn")
                                  || str_eq(t.text, "const") || str_eq(t.text, "extern")))
        return true;

    // a tuple typed declaration:  (int, char*) pair = ...
    if (tok_is_punct(t, "("))
    {
        token_t & first = p.tokens[p.at + 1];
        if (first.kind != TOK_IDENT
            && !(first.kind == TOK_KEYWORD && (is_type_keyword(first.text) || str_eq(first.text, "fn"))))
            return false;
        int i = p.at + 1, depth = 1;
        bool comma = false;
        while (depth > 0)
        {
            token_t & k = p.tokens[i];
            if (k.kind == TOK_EOF) return false;
            if (tok_is_punct(k, "(")) depth++;
            if (tok_is_punct(k, ")")) depth--;
            if (tok_is_punct(k, ",") && depth == 1) comma = true;
            i++;
        }
        return comma && p.tokens[i].kind == TOK_IDENT;
    }

    if (t.kind != TOK_IDENT) return false;

    int i = p.at + 1;
    if (tok_is_punct(p.tokens[i], "<")) // maybe template args, maybe comparison
    {
        int depth = 1;
        i++;
        while (depth > 0)
        {
            token_t & k = p.tokens[i];
            if (k.kind == TOK_EOF) return false;
            if (tok_is_punct(k, "<")) depth++;
            else if (tok_is_punct(k, ">")) depth--;
            else if (tok_is_punct(k, ">>")) depth -= 2;
            else if (k.kind == TOK_INT && tok_is_kw(p.tokens[i - 2], "bytes")) {} // vec_t<bytes<8>>
            else if (k.kind != TOK_IDENT && !tok_is_punct(k, ",") && !tok_is_punct(k, "*")
                     && !(k.kind == TOK_KEYWORD && is_type_keyword(k.text)))
                return false;
            i++;
        }
    }
    while (tok_is_punct(p.tokens[i], "*") || tok_is_punct(p.tokens[i], "&")) i++;
    return p.tokens[i].kind == TOK_IDENT;
}

// ---- f-strings --------------------------------------------------------------

static ast_node_t * parse_expr_from_text(parser_t & p, const char * text, src_pos_t pos)
{
    parser_t sub = {};
    list_t<token_t> raw = lex_source(pos.file, text, pos);
    for (int i = 0; i < raw.count; i++) // module.name, as the preprocessor does
    {
        token_t t = raw[i];
        i += pos.file ? pp_qualify(0, pos.file, raw, i, t) : 0;
        macro_t * m = g_pp && pos.file && t.kind == TOK_IDENT ? pp_lookup_macro(*g_pp, pos.file, t.text) : 0;
        for (int k = 0; m && k < m->body.count; k++) { token_t b = m->body[k]; b.pos = t.pos; push(sub.tokens, b); }
        if (!m) push(sub.tokens, t);
    }
    free(raw.items);
    sub.paren_depth = 1; // ignore newlines
    ast_node_t * expr = parse_expr(sub);
    if (cur(sub).kind != TOK_EOF)
        error_at(cur(sub).pos, "unexpected '%s' in f-string expression", cur(sub).text);
    free(sub.tokens.items);
    return expr;
}

static ast_node_t * make_str_lit(src_pos_t pos, const char * s, int len)
{
    ast_node_t * n = make_node(AST_STR_LIT, pos);
    n->str_val = str_dup(s, len);
    n->str_len = len;
    return n;
}

// the lexer hands over the raw body (holes already matched). text pieces are
// escape-decoded here, and each hole is lexed at its own line and column, so
// an error inside a multiline f-string points at the right spot.
static ast_node_t * parse_fstring(parser_t & p)
{
    token_t & tok = cur(p);
    ast_node_t * node = make_node(AST_FSTRING, tok.pos);

    lexer_t lx = {};            // walks the body, keeping line and column
    lx.file = tok.pos.file;
    lx.src  = tok.str_val;
    lx.at   = tok.str_val;
    lx.line = tok.pos.line;
    lx.col  = tok.pos.col + 2;  // past f"
    src_pos_t piece = lexer_pos(lx);
    sb_t text = {};
    while (*lx.at)
    {
        char c = *lx.at;
        if (c == '{')
        {
            if (text.len) { add_child(node, make_str_lit(piece, text.data, text.len)); text.len = 0; }
            lexer_advance(lx);
            src_pos_t at = lexer_pos(lx);
            int n = fstring_hole_len(lx.at); // >= 0: the lexer checked it
            char * hole = str_dup(lx.at, n);
            for (int k = 0; k <= n; k++) lexer_advance(lx); // the code and its '}'
            piece = lexer_pos(lx);

            // python style format spec: {expr:spec} - the first top level ':'
            // splits the hole (parenthesize ternaries: {(a ? b : c)})
            char * spec = 0;
            int pd = 0;
            for (char * h = hole; *h; h++)
            {
                if (*h == '"' || *h == '\'') // a literal's ':' doesn't count
                {
                    char q = *h;
                    for (h++; *h && *h != q; h++) if (*h == '\\' && h[1]) h++;
                    if (!*h) break;
                    continue;
                }
                if (*h == '(' || *h == '[' || *h == '{') pd++;
                if (*h == ')' || *h == ']' || *h == '}') pd--;
                if (*h == ':' && pd == 0) { *h = 0; spec = h + 1; break; }
            }
            if (spec) // a multiline hole may end in whitespace: {\n x:.2\n}
                for (int k = (int)strlen(spec); k > 0 && strchr(" \t\r\n", spec[k - 1]); k--)
                    spec[k - 1] = 0;
            ast_node_t * expr = parse_expr_from_text(p, hole, at);
            if (spec) // lower to format(expr, "spec")
            {
                ast_node_t * call = make_node(AST_CALL, at);
                ast_node_t * callee = make_node(AST_IDENT, at);
                callee->name = "format";
                call->op = "fspec"; // lets expr.hpp format straight into the f-string
                add_child(call, callee);
                add_child(call, expr);
                add_child(call, make_str_lit(at, spec, (int)strlen(spec)));
                expr = call;
            }
            add_child(node, expr);
        }
        else if (c == '}')
            error_at(lexer_pos(lx), "unmatched '}' in f-string (use \\} for a literal brace)");
        else if (c == '\\')
        {
            lexer_advance(lx);
            if (lx.at[0] == '\r' && lx.at[1] == '\n') lexer_advance(lx);
            if (*lx.at == '\n') lexer_advance(lx); // '\' at a line end joins the next line
            else sb_append_char(text, decode_escape(lx));
        }
        else
        {
            lexer_advance(lx);
            if (c != '\r' || *lx.at != '\n') sb_append_char(text, c); // CRLF -> LF
        }
    }
    if (text.len || node->children.count == 0)
        add_child(node, make_str_lit(piece, text.data ? text.data : "", text.len));
    free(text.data);
    advance(p);
    return node;
}

// ---- expressions ------------------------------------------------------------

// is the '(' at p.at the start of a lambda `(int a) => ...` ?
static bool is_lambda_start(parser_t & p)
{
    if (!is_punct(p, "(")) return false;
    int i = p.at + 1;
    int depth = 1;
    while (depth > 0)
    {
        token_t & t = p.tokens[i];
        if (t.kind == TOK_EOF) return false;
        if (tok_is_punct(t, "(")) depth++;
        if (tok_is_punct(t, ")")) depth--;
        i++;
    }
    return tok_is_punct(p.tokens[i], "=>");
}

static ast_node_t * parse_params(parser_t & p)
{
    ast_node_t * params = make_node(AST_PARAMS, cur(p).pos);
    expect_punct(p, "(");
    p.paren_depth++;
    while (!is_punct(p, ")"))
    {
        if (is_punct(p, "...")) // ...args: the rest of the arguments, each with its own type
        {
            ast_node_t * pack = make_node(AST_PARAM, cur(p).pos);
            advance(p);
            pack->name = expect_ident(p);
            pack->op = "...";
            add_child(pack, make_node(AST_NOP, pack->pos));
            add_child(params, pack);
            if (!is_punct(p, ")")) error_at(cur(p).pos, "'...%s' must be the last parameter", pack->name);
            break;
        }
        ast_node_t * param = make_node(AST_PARAM, cur(p).pos);
        ast_node_t * type = parse_type(p);
        param->name = expect_ident(p);
        if (match_punct(p, "[")) { expect_punct(p, "]"); // `int a[]` == `int* a`
            ast_node_t * ptr = make_node(AST_TYPE_PTR, param->pos);
            add_child(ptr, type);
            type = ptr;
        }
        add_child(param, type);
        if (match_punct(p, "="))                 // default value: int b = 10, pt_t p = {1, 2}
            add_child(param, parse_initializer(p));
        add_child(params, param);
        if (!is_punct(p, ")")) expect_punct(p, ",");
    }
    p.paren_depth--;
    expect_punct(p, ")");
    return params;
}

static ast_node_t * parse_lambda(parser_t & p)
{
    ast_node_t * lambda = make_node(AST_LAMBDA, cur(p).pos);
    lambda->is_lambda = true;
    ast_node_t * params = parse_params(p);
    for (int i = 0; i < params->children.count; i++) // a function value carries no defaults
        if (params->children[i]->children.count > 1)
            error_at(params->children[i]->pos, "a lambda parameter cannot have a default");
    expect_punct(p, "=>");
    add_child(lambda, params);
    if (is_punct(p, "{"))
    {
        add_child(lambda, parse_block(p));
    }
    else
    {
        ast_node_t * body = make_node(AST_BLOCK, cur(p).pos);
        ast_node_t * ret  = make_node(AST_RETURN, cur(p).pos);
        add_child(ret, parse_assign_expr(p));
        add_child(body, ret);
        add_child(lambda, body);
    }
    return lambda;
}

static ast_node_t * parse_primary(parser_t & p)
{
    token_t & tok = cur(p);
    src_pos_t pos = tok.pos;

    switch (tok.kind)
    {
        case TOK_INT:
        {
            ast_node_t * n = make_node(AST_INT_LIT, pos);
            n->int_val = tok.int_val;
            advance(p);
            return n;
        }
        case TOK_UINT:
        {
            ast_node_t * n = make_node(AST_INT_LIT, pos);
            n->int_val = tok.int_val;
            n->op = "u";
            advance(p);
            return n;
        }
        case TOK_FLOAT:
        {
            ast_node_t * n = make_node(AST_FLOAT_LIT, pos);
            n->float_val = tok.float_val;
            advance(p);
            return n;
        }
        case TOK_STR:
        {
            ast_node_t * n = make_str_lit(pos, tok.str_val, tok.str_len);
            advance(p);
            return n;
        }
        case TOK_FSTR:
            return parse_fstring(p);

        case TOK_KEYWORD:
        {
            if (match_kw(p, "true"))  { ast_node_t * n = make_node(AST_BOOL_LIT, pos); n->int_val = 1; return n; }
            if (match_kw(p, "false")) { ast_node_t * n = make_node(AST_BOOL_LIT, pos); n->int_val = 0; return n; }
            if (match_kw(p, "null"))  { return make_node(AST_NULL_LIT, pos); }
            if (is_type_keyword(tok.text)) // int[n], char*[n]: a zeroed heap array
            {
                ast_node_t * n = make_node(AST_NEW_ARRAY, pos);
                add_child(n, parse_type(p));
                expect_punct(p, "[");
                p.paren_depth++;
                add_child(n, parse_expr(p));
                p.paren_depth--;
                expect_punct(p, "]");
                return n;
            }
            if (match_kw(p, "match")) // match (s) { circle(r) => 3.14 * r * r, rect(w, h) => w * h }
            {
                ast_node_t * m = make_node(AST_MATCH, pos);
                expect_punct(p, "(");
                p.paren_depth++;
                add_child(m, parse_expr(p));
                p.paren_depth--;
                expect_punct(p, ")");
                expect_punct(p, "{");
                int depth = p.paren_depth;
                p.paren_depth = 0; // a newline ends an arm
                while (!is_punct(p, "}"))
                {
                    ast_node_t * arm = make_node(AST_ARM, cur(p).pos);
                    list_t<ast_node_t*> pats = {};
                    do
                    {
                        ast_node_t * pat = make_node(AST_IDENT, cur(p).pos);
                        pat->name = match_kw(p, "else") ? "_" : expect_ident(p);
                        if (match_punct(p, "("))
                        {
                            pat->op = "()";
                            while (!is_punct(p, ")"))
                            {
                                push(pat->template_params, expect_ident(p));
                                if (!is_punct(p, ")")) expect_punct(p, ",");
                            }
                            expect_punct(p, ")");
                        }
                        push(pats, pat);
                    } while (match_punct(p, ","));
                    expect_punct(p, "=>");
                    add_child(arm, is_punct(p, "{") ? parse_block(p) : parse_assign_expr(p));
                    for (int i = 0; i < pats.count; i++) add_child(arm, pats[i]);
                    free(pats.items);
                    add_child(m, arm);
                    match_punct(p, ",");
                }
                p.paren_depth = depth;
                expect_punct(p, "}");
                return m;
            }
            if (match_kw(p, "sizeof"))
            {
                expect_punct(p, "(");
                p.paren_depth++;
                ast_node_t * n = make_node(AST_SIZEOF, pos);
                add_child(n, parse_type(p));
                p.paren_depth--;
                expect_punct(p, ")");
                return n;
            }
            break;
        }
        case TOK_IDENT:
        {
            ast_node_t * n = make_node(AST_IDENT, pos);
            n->name = tok.text;
            // f<V>(...): a value template argument, e.g. log<2>("oops")
            token_t & v = peek(p, 2);
            if (tok_is_punct(peek(p, 1), "<") && tok_is_punct(peek(p, 3), ">") && tok_is_punct(peek(p, 4), "(")
                && (v.kind == TOK_INT || v.kind == TOK_IDENT))
            {
                advance(p); advance(p);
                n->name = str_format("%s<>", tok.text);
                n->op = "tmpl";
                add_child(n, parse_primary(p)); // the value
                advance(p);                    // >
                return n;
            }
            if (generic_value_ahead(p)) // vec_t<int>{...}: a value of a template struct
            {
                ast_node_t * lit = make_node(AST_CAST, pos);
                add_child(lit, parse_type(p));
                add_child(lit, parse_initializer(p));
                return lit;
            }
            advance(p);
            if (is_punct(p, "{") && !cur(p).newline_before) // pt_t{1, 2}: a value of that type
            {
                ast_node_t * lit = make_node(AST_CAST, pos);
                n->kind = AST_TYPE_NAME;
                add_child(lit, n);
                add_child(lit, parse_initializer(p));
                return lit;
            }
            return n;
        }
        case TOK_PUNCT:
        {
            if (is_lambda_start(p)) return parse_lambda(p);
            if (match_punct(p, "("))
            {
                p.paren_depth++;
                ast_node_t * e = parse_assign_expr(p);
                if (is_punct(p, ",")) // (a, b) - a tuple literal
                {
                    ast_node_t * tuple = make_node(AST_TUPLE_LIT, pos);
                    add_child(tuple, e);
                    while (match_punct(p, ","))
                        add_child(tuple, parse_assign_expr(p));
                    e = tuple;
                }
                p.paren_depth--;
                expect_punct(p, ")");
                return e;
            }
            break;
        }
        default: break;
    }
    error_at(pos, "expected expression, got '%s'", tok.text);
    return 0;
}

static ast_node_t * parse_postfix(parser_t & p)
{
    ast_node_t * expr = parse_primary(p);
    for (;;)
    {
        token_t & tok = cur(p);
        bool same_line = !tok.newline_before || p.paren_depth > 0;

        if (tok_is_punct(tok, "(") && same_line) // call
        {
            ast_node_t * call = make_node(AST_CALL, tok.pos);
            add_child(call, expr);
            advance(p);
            p.paren_depth++;
            while (!is_punct(p, ")"))
            {
                if (cur(p).kind == TOK_IDENT && tok_is_punct(peek(p, 1), "=")) // f(x, name = v)
                {
                    ast_node_t * named = make_node(AST_NAMED_ARG, cur(p).pos);
                    named->name = cur(p).text;
                    advance(p); advance(p);
                    add_child(named, parse_initializer(p));
                    add_child(call, named);
                }
                else add_child(call, parse_initializer(p)); // f({1, 2}): a struct parameter's value
                if (!is_punct(p, ")")) expect_punct(p, ",");
            }
            p.paren_depth--;
            expect_punct(p, ")");
            if (expr->kind == AST_IDENT && str_eq(expr->op, "tmpl")) // f<V>(a) -> f<>(V, a)
            {
                list_t<ast_node_t*> kids = {};
                push(kids, expr);
                push(kids, expr->children[0]);
                for (int i = 1; i < call->children.count; i++) push(kids, call->children[i]);
                free(call->children.items);
                call->children = kids;
                expr->children = {};
                expr->op = "";
            }
            expr = call;
        }
        else if (tok_is_punct(tok, "[") && same_line) // index
        {
            ast_node_t * idx = make_node(AST_INDEX, tok.pos);
            add_child(idx, expr);
            advance(p);
            p.paren_depth++;
            add_child(idx, parse_expr(p));
            p.paren_depth--;
            expect_punct(p, "]");
            expr = idx;
        }
        else if (tok_is_punct(tok, ".") || tok_is_punct(tok, "->")) // member (allowed across newlines)
        {
            bool arrow = str_eq(tok.text, "->");
            advance(p);
            ast_node_t * mem = make_node(arrow ? AST_ARROW : AST_MEMBER, tok.pos);
            mem->name = expect_ident(p);
            add_child(mem, expr);
            expr = mem;
        }
        else if (tok_is_punct(tok, "?") && same_line && [&]() { // x? : the success value, or return the failure
                     token_t & n = peek(p, 1);
                     if (n.newline_before || n.kind == TOK_EOF) return true;
                     static const char * ends[] = { ")", ",", ";", "}", "]", ".", "->", "?" };
                     for (const char * e : ends) if (tok_is_punct(n, e)) return true;
                     // `a? + b?`: a ternary only if its ':' comes before the expression ends
                     int depth = 0, open = 0;
                     for (int k = 1; ; k++)
                     {
                         token_t & t = peek(p, k);
                         if (depth == 0 && open == 0 && tok_is_punct(t, ":")) return false;
                         if (t.kind == TOK_EOF || (k > 1 && t.newline_before && depth == 0)) return true;
                         if (t.kind != TOK_PUNCT) continue;
                         if (tok_is_punct(t, "(") || tok_is_punct(t, "[") || tok_is_punct(t, "{")) depth++;
                         else if (tok_is_punct(t, ")") || tok_is_punct(t, "]") || tok_is_punct(t, "}"))
                         { if (--depth < 0) return true; }
                         else if (depth == 0 && (tok_is_punct(t, ",") || tok_is_punct(t, ";"))) return true;
                         else if (depth == 0 && tok_is_punct(t, "?")) open++;
                         else if (depth == 0 && tok_is_punct(t, ":") && open-- == 0) return false;
                     } }())
        {
            ast_node_t * t = make_node(AST_POSTOP, tok.pos);
            t->op = "?";
            add_child(t, expr);
            advance(p);
            expr = t;
        }
        else if ((tok_is_punct(tok, "++") || tok_is_punct(tok, "--")) && same_line)
        {
            ast_node_t * post = make_node(AST_POSTOP, tok.pos);
            post->op = tok.text;
            add_child(post, expr);
            advance(p);
            expr = post;
        }
        else break;
    }
    return expr;
}

// is `( ... )` at p.at a C style cast like (int), (char*), (vec_t*) ?
static bool is_cast_start(parser_t & p)
{
    if (!is_punct(p, "(")) return false;
    token_t & t1 = peek(p, 1);
    if (tok_is_kw(t1, "fn") || tok_is_kw(t1, "extern")) return true; // (fn(int) -> int)ptr, (extern fn() -> int)p
    bool named = (t1.kind == TOK_KEYWORD && is_type_keyword(t1.text));
    for (const simd_info_t & v : g_simd) named = named || (t1.kind == TOK_IDENT && str_eq(t1.text, v.name)); // (f32x4)i
    for (int k = 0; p.tparams && t1.kind == TOK_IDENT && k < p.tparams->count; k++)
        named = named || str_eq(t1.text, (*p.tparams)[k]);                     // (T)x in a template
    if (!named && t1.kind != TOK_IDENT) return false;
    int i = p.at + 2;
    if (!named && tok_is_punct(p.tokens[i], "<")) // (node_t<T> *): template arguments
        for (int depth = 0;; i++)
        {
            token_t & k = p.tokens[i];
            if (tok_is_punct(k, "<")) depth++;
            else if (tok_is_punct(k, ">")) depth--;
            else if (tok_is_punct(k, ">>")) depth -= 2;
            else if (k.kind != TOK_IDENT && !tok_is_punct(k, ",") && !tok_is_punct(k, "*")
                     && !(k.kind == TOK_KEYWORD && is_type_keyword(k.text)))
                return false;
            if (depth <= 0) { i++; break; }
        }
    int stars = 0;
    while (tok_is_punct(p.tokens[i], "*")) { stars++; i++; }
    if (!tok_is_punct(p.tokens[i], ")")) return false;
    // "(int)" is always a cast; "(name)" alone is a parenthesized expression,
    // but "(name*)" or "(name**)" can only be a cast.
    return named || stars > 0;
}

static ast_node_t * parse_unary(parser_t & p)
{
    token_t & tok = cur(p);
    src_pos_t pos = tok.pos;

    if (is_cast_start(p))
    {
        advance(p); // (
        ast_node_t * cast = make_node(AST_CAST, pos);
        add_child(cast, parse_type(p));
        expect_punct(p, ")");
        add_child(cast, parse_unary(p));
        return cast;
    }

    static const char * unary_ops[] = { "-", "+", "!", "~", "*", "&", "++", "--" };
    for (size_t i = 0; i < sizeof(unary_ops) / sizeof(unary_ops[0]); i++)
    {
        if (tok_is_punct(tok, unary_ops[i]))
        {
            advance(p);
            if (str_eq(unary_ops[i], "+")) return parse_unary(p); // unary + is a no-op
            ast_node_t * n = make_node(AST_UNOP, pos);
            n->op = unary_ops[i];
            add_child(n, parse_unary(p));
            return n;
        }
    }
    return parse_postfix(p);
}

struct binop_level_t { const char * ops[5]; };

// lowest to highest precedence
static binop_level_t g_binop_levels[] = {
    {{ "||", 0 }},
    {{ "&&", 0 }},
    {{ "|", 0 }},
    {{ "^", 0 }},
    {{ "&", 0 }},
    {{ "==", "!=", 0 }},
    {{ "<", "<=", ">", ">=", 0 }},
    {{ "<<", ">>", 0 }},
    {{ "+", "-", 0 }},
    {{ "*", "/", "%", "@", 0 }}, // @ has no built-in meaning: only overloads
};
static const int g_binop_level_count = sizeof(g_binop_levels) / sizeof(g_binop_levels[0]);
static const int g_compare_level = 6; // < <= > >= (and `in`)

static ast_node_t * parse_binary(parser_t & p, int level)
{
    if (level >= g_binop_level_count) return parse_unary(p);
    ast_node_t * lhs = parse_binary(p, level + 1);
    for (;;)
    {
        token_t & tok = cur(p);
        if (tok.newline_before && p.paren_depth == 0) break; // ASI: newline ends the expression
        const char * matched = 0;
        for (int i = 0; g_binop_levels[level].ops[i]; i++)
            if (tok_is_punct(tok, g_binop_levels[level].ops[i])) { matched = g_binop_levels[level].ops[i]; break; }
        if (!matched && level == g_compare_level && tok.kind == TOK_IDENT && str_eq(tok.text, "in"))
            matched = "in"; // x in c: __contains__(c, x)
        if (!matched) break;
        advance(p);
        ast_node_t * bin = make_node(AST_BINOP, tok.pos);
        bin->op = matched;
        add_child(bin, lhs);
        add_child(bin, parse_binary(p, level + 1));
        lhs = bin;
    }
    return lhs;
}

static ast_node_t * parse_ternary(parser_t & p)
{
    ast_node_t * cond = parse_binary(p, 0);
    if (!is_punct(p, "?")) return cond;
    src_pos_t pos = cur(p).pos;
    advance(p);
    ast_node_t * n = make_node(AST_TERNARY, pos);
    add_child(n, cond);
    add_child(n, parse_assign_expr(p));
    expect_punct(p, ":");
    add_child(n, parse_assign_expr(p));
    return n;
}

static ast_node_t * parse_assign_expr(parser_t & p)
{
    ast_node_t * lhs = parse_ternary(p);

    static const char * assign_ops[] = { "=", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "@=" };
    for (size_t i = 0; i < sizeof(assign_ops) / sizeof(assign_ops[0]); i++)
    {
        if (is_punct(p, assign_ops[i]))
        {
            src_pos_t pos = cur(p).pos;
            advance(p);
            ast_node_t * n = make_node(AST_ASSIGN, pos);
            n->op = assign_ops[i];
            add_child(n, lhs);
            if (str_eq(assign_ops[i], "=") && is_punct(p, "{"))
                add_child(n, parse_initializer(p));
            else
                add_child(n, parse_assign_expr(p)); // right associative
            return n;
        }
    }
    return lhs;
}

static ast_node_t * parse_expr(parser_t & p)
{
    return parse_assign_expr(p);
}

// { .x = 1, .y = 2 }   { 1, 2, 3 }   { 0 }   nested: { {1,2}, {3,4} }
static ast_node_t * parse_initializer(parser_t & p)
{
    if (!is_punct(p, "{")) return parse_assign_expr(p);
    ast_node_t * init = make_node(AST_INIT_LIST, cur(p).pos);
    advance(p);
    p.paren_depth++;
    while (!is_punct(p, "}"))
    {
        ast_node_t * item = make_node(AST_INIT_ITEM, cur(p).pos);
        if (match_punct(p, "."))
        {
            item->name = expect_ident(p);
            expect_punct(p, "=");
        }
        add_child(item, parse_initializer(p));
        add_child(init, item);
        if (!is_punct(p, "}")) expect_punct(p, ",");
    }
    p.paren_depth--;
    expect_punct(p, "}");
    return init;
}

// ---- statements -------------------------------------------------------------

// `int x = 1, y`  /  `let v = expr`  /  `vec_t<int> list` ... appended to `into`
static void parse_var_decls(parser_t & p, ast_node_t * into)
{
    bool is_let = false, const_let = false;
    ast_node_t * base_type = 0;
    if (match_kw(p, "let")) is_let = true;
    else if (is_kw(p, "const") && peek(p, 1).kind == TOK_IDENT && tok_is_punct(peek(p, 2), "="))
    {
        advance(p); // const x = expr: an inferred, read only binding
        is_let = const_let = true;
    }
    else base_type = parse_type(p);

    // destructuring a multi-return call:  let x, y = get_pos()
    if (is_let && cur(p).kind == TOK_IDENT && tok_is_punct(peek(p, 1), ","))
    {
        ast_node_t * lt = make_node(AST_LET_TUPLE, cur(p).pos);
        push(lt->template_params, expect_ident(p));
        while (match_punct(p, ","))
            push(lt->template_params, expect_ident(p));
        expect_punct(p, "=");
        add_child(lt, parse_expr(p));
        add_child(into, lt);
        return;
    }

    for (;;)
    {
        ast_node_t * var = make_node(AST_VAR, cur(p).pos);
        var->name = expect_ident(p);
        if (const_let) var->op = "const";
        ast_node_t * type = is_let ? make_node(AST_NOP, var->pos) : parse_array_suffix(p, base_type);
        add_child(var, type);
        if (match_punct(p, "="))
            add_child(var, parse_initializer(p));
        else if (is_let)
            error_at(var->pos, "'let %s' needs an initializer to infer its type", var->name);
        add_child(into, var);
        if (!match_punct(p, ",")) break;
    }
}

static ast_node_t * parse_block(parser_t & p)
{
    ast_node_t * block = make_node(AST_BLOCK, cur(p).pos);
    expect_punct(p, "{");
    while (!is_punct(p, "}") && cur(p).kind != TOK_EOF)
        add_child(block, parse_statement(p));
    expect_punct(p, "}");
    return block;
}

static ast_node_t * parse_switch(parser_t & p)
{
    ast_node_t * sw = make_node(AST_SWITCH, cur(p).pos);
    advance(p); // switch
    expect_punct(p, "(");
    p.paren_depth++;
    add_child(sw, parse_expr(p));
    p.paren_depth--;
    expect_punct(p, ")");
    expect_punct(p, "{");

    while (!is_punct(p, "}"))
    {
        ast_node_t * body;
        if (match_kw(p, "case"))
        {
            body = make_node(AST_CASE, cur(p).pos);
            add_child(body, parse_expr(p));
        }
        else if (match_kw(p, "default"))
        {
            body = make_node(AST_DEFAULT, cur(p).pos);
        }
        else
        {
            error_at(cur(p).pos, "expected 'case' or 'default' inside switch");
            return 0;
        }
        expect_punct(p, ":");
        while (!is_punct(p, "}") && !is_kw(p, "case") && !is_kw(p, "default"))
            add_child(body, parse_statement(p));
        add_child(sw, body);
    }
    expect_punct(p, "}");
    return sw;
}

// a statement whose value is dropped and that can do nothing: `+ x`, `a == b`, `x`
static bool expr_is_unused(ast_node_t * e)
{
    switch (e->kind)
    {
        case AST_INT_LIT: case AST_FLOAT_LIT: case AST_BOOL_LIT: case AST_NULL_LIT: case AST_STR_LIT:
        case AST_IDENT: case AST_MEMBER: case AST_ARROW: case AST_SIZEOF:
            return true;
        case AST_UNOP:
            return !str_eq(e->op, "++") && !str_eq(e->op, "--") && expr_is_unused(e->children[0]);
        case AST_BINOP: // && and || run their right side conditionally: `ok && go()` is a statement
            return !str_eq(e->op, "&&") && !str_eq(e->op, "||")
                && expr_is_unused(e->children[0]) && expr_is_unused(e->children[1]);
        default:
            return false;
    }
}

static ast_node_t * parse_statement(parser_t & p)
{
    token_t & tok = cur(p);
    src_pos_t pos = tok.pos;

    if (is_punct(p, "{")) return parse_block(p);
    if (match_punct(p, ";")) return make_node(AST_NOP, pos);
    if (is_kw(p, "typedef"))
        error_at(pos, "typedef belongs at the top level (outside functions)");

    if (match_kw(p, "if"))
    {
        ast_node_t * n = make_node(AST_IF, pos);
        expect_punct(p, "(");
        p.paren_depth++;
        add_child(n, parse_expr(p));
        p.paren_depth--;
        expect_punct(p, ")");
        add_child(n, parse_statement(p));
        if (match_kw(p, "else")) add_child(n, parse_statement(p));
        return n;
    }

    if (match_kw(p, "while"))
    {
        ast_node_t * n = make_node(AST_WHILE, pos);
        expect_punct(p, "(");
        p.paren_depth++;
        add_child(n, parse_expr(p));
        p.paren_depth--;
        expect_punct(p, ")");
        add_child(n, parse_statement(p));
        return n;
    }

    if (match_kw(p, "defer")) // defer close(fd)   - runs at scope exit
    {
        ast_node_t * n = make_node(AST_DEFER, pos);
        add_child(n, parse_statement(p));
        return n;
    }

    if (match_kw(p, "for"))
    {
        // for (let x in 0..10)  /  for (const T & x in arr): `in` before any `;` or `=`
        int k = 1, depth = 0;
        for (; is_punct(p, "(") && cur(p).kind != TOK_EOF; k++)
        {
            token_t & t = peek(p, k);
            if (t.kind == TOK_EOF || tok_is_punct(t, ";") || tok_is_punct(t, "=")) { k = 0; break; }
            if (tok_is_punct(t, "(") || tok_is_punct(t, "[")) depth++;
            if (tok_is_punct(t, ")") || tok_is_punct(t, "]")) { if (--depth < 0) { k = 0; break; } }
            if (depth == 0 && t.kind == TOK_IDENT && str_eq(t.text, "in") && peek(p, k - 1).kind == TOK_IDENT) break;
        }
        if (k > 0 && is_punct(p, "("))
        {
            ast_node_t * n = make_node(AST_FOR_IN, pos);
            advance(p); // (
            p.paren_depth++;
            if (k == 2)
                error_at(cur(p).pos, "for-in needs the variable's type, like C++'s range for: "
                         "for (let %s in ...), let& (a reference), const let& or a type (int %s)",
                         cur(p).text, cur(p).text);
            if (is_kw(p, "let") || (is_kw(p, "const") && tok_is_kw(peek(p, 1), "let")))
            {
                bool c = match_kw(p, "const");
                advance(p); // let
                n->var_type = make_node(AST_NOP, pos);
                n->var_type->op = match_punct(p, "&") ? (c ? "const let&" : "let&") : (c ? "const let" : "let");
            }
            else n->var_type = parse_type(p);
            n->name = expect_ident(p);
            advance(p); // in
            ast_node_t * first = parse_ternary(p);
            if (match_punct(p, ".."))
            {
                n->op = "range";
                add_child(n, first);
                add_child(n, parse_ternary(p));
            }
            else
            {
                n->op = "array";
                add_child(n, first);
            }
            p.paren_depth--;
            expect_punct(p, ")");
            add_child(n, parse_statement(p));
            return n;
        }

        ast_node_t * n = make_node(AST_FOR, pos);
        expect_punct(p, "(");
        p.paren_depth++;
        if (is_punct(p, ";")) add_child(n, make_node(AST_NOP, pos));
        else
        {
            ast_node_t * init = make_node(AST_BLOCK, pos);
            init->op = "no_scope"; // shares the for statement's scope
            if (looks_like_decl(p)) parse_var_decls(p, init);
            else
            {
                ast_node_t * es = make_node(AST_EXPR_STMT, pos);
                add_child(es, parse_expr(p));
                add_child(init, es);
            }
            add_child(n, init);
        }
        expect_punct(p, ";");
        if (is_punct(p, ";")) add_child(n, make_node(AST_NOP, pos));
        else add_child(n, parse_expr(p));
        expect_punct(p, ";");
        if (is_punct(p, ")")) add_child(n, make_node(AST_NOP, pos));
        else add_child(n, parse_expr(p));
        p.paren_depth--;
        expect_punct(p, ")");
        add_child(n, parse_statement(p));
        return n;
    }

    if (match_kw(p, "return"))
    {
        ast_node_t * n = make_node(AST_RETURN, pos);
        token_t & next = cur(p);
        if (!tok_is_punct(next, ";") && !tok_is_punct(next, "}")
            && next.kind != TOK_EOF && !next.newline_before)
        {
            add_child(n, parse_initializer(p)); // return {a, b}: the result's type is known
            while (match_punct(p, ","))         // return x, y   (multiple values)
                add_child(n, parse_expr(p));
        }
        end_statement(p);
        return n;
    }

    if (match_kw(p, "break"))    { end_statement(p); return make_node(AST_BREAK, pos); }
    if (match_kw(p, "continue")) { end_statement(p); return make_node(AST_CONTINUE, pos); }
    if (is_kw(p, "switch"))      { return parse_switch(p); }

    if (looks_like_decl(p))
    {
        ast_node_t * decls = make_node(AST_BLOCK, pos);
        decls->op = "no_scope"; // `int a, b` shares the enclosing scope
        parse_var_decls(p, decls);
        end_statement(p);
        return decls->children.count == 1 ? decls->children[0] : decls;
    }

    ast_node_t * n = make_node(AST_EXPR_STMT, pos);
    add_child(n, parse_expr(p));
    if (expr_is_unused(n->children[0]))
        error_at(pos, "expression result unused (a line starting with an operator begins a new statement: "
                      "wrap a multi-line expression in ( ) or end the line with the operator)");
    end_statement(p);
    return n;
}

// ---- top level --------------------------------------------------------------

static list_t<const char*> parse_template_params(parser_t & p)
{
    list_t<const char*> names = {};
    expect_punct(p, "<");
    for (;;)
    {
        push(names, expect_ident(p));
        if (match_punct(p, ",")) continue;
        break;
    }
    expect_punct(p, ">");
    return names;
}

// enum weekday_t { monday, tuesday, saturday = 10, sunday }
// members become int constants; the enum name becomes an alias for int.
// with values it is a tagged union: enum shape { circle(float r), rect(float w, float h), empty }
// (an AST_STRUCT, op "union", children: AST_FIELD per variant, children[0] its AST_PARAMS)
static ast_node_t * parse_enum_decl(parser_t & p, list_t<const char*> template_params)
{
    ast_node_t * en = make_node(AST_ENUM, cur(p).pos);
    advance(p); // enum
    en->name = expect_ident(p);
    expect_punct(p, "{");
    p.paren_depth++;
    int64_t next = 0;
    bool tagged = template_params.count > 0, valued = false;
    while (!is_punct(p, "}"))
    {
        ast_node_t * member = make_node(AST_FIELD, cur(p).pos);
        member->name = expect_ident(p);
        tagged |= is_punct(p, "(");
        ast_node_t * params = is_punct(p, "(") ? parse_params(p) : make_node(AST_PARAMS, member->pos);
        for (int i = 0; i < params->children.count; i++)
            if (params->children[i]->children.count > 1 || str_eq(params->children[i]->op, "..."))
                error_at(params->children[i]->pos, "a variant's values have no defaults (and no '...')");
        add_child(member, params);
        if (match_punct(p, "="))
        {
            valued = true;
            bool neg = match_punct(p, "-");
            if (cur(p).kind != TOK_INT)
                error_at(cur(p).pos, "enum values must be integer literals");
            next = neg ? -cur(p).int_val : cur(p).int_val;
            advance(p);
        }
        member->int_val = next++;
        add_child(en, member);
        if (!is_punct(p, "}")) expect_punct(p, ",");
    }
    p.paren_depth--;
    expect_punct(p, "}");
    match_punct(p, ";");
    if (tagged)
    {
        if (valued) error_at(en->pos, "an enum with values (a tagged union) can't number its members");
        en->kind = AST_STRUCT;
        en->op = "union";
        en->template_params = template_params;
    }
    return en;
}

static ast_node_t * parse_struct_decl(parser_t & p, list_t<const char*> template_params)
{
    ast_node_t * st = make_node(AST_STRUCT, cur(p).pos);
    advance(p); // struct
    st->name = expect_ident(p);
    st->template_params = template_params;
    expect_punct(p, "{");
    while (!is_punct(p, "}"))
    {
        if (match_punct(p, ";")) continue;
        ast_node_t * base = parse_type(p);
        for (;;)
        {
            ast_node_t * field = make_node(AST_FIELD, cur(p).pos);
            field->name = expect_ident(p);
            add_child(field, parse_array_suffix(p, base));
            add_child(st, field);
            if (!match_punct(p, ",")) break;
        }
        end_statement(p);
    }
    expect_punct(p, "}");
    match_punct(p, ";");
    return st;
}

static ast_node_t * parse_func_decl(parser_t & p, ast_node_t * ret_type,
                                    const char * name, list_t<const char*> template_params)
{
    ast_node_t * fn = make_node(AST_FUNC, cur(p).pos);
    fn->name = name;
    fn->template_params = template_params;
    add_child(fn, ret_type);
    add_child(fn, parse_params(p));
    list_t<const char*> * outer = p.tparams;
    if (template_params.count) p.tparams = &fn->template_params;

    if (match_punct(p, "=>")) // int square(int x) => x * x
    {
        ast_node_t * body = make_node(AST_BLOCK, cur(p).pos);
        ast_node_t * ret  = make_node(AST_RETURN, cur(p).pos);
        add_child(ret, parse_expr(p));
        add_child(body, ret);
        add_child(fn, body);
        end_statement(p);
    }
    else
    {
        add_child(fn, parse_block(p));
    }
    p.tparams = outer;
    return fn;
}

// extern "lib" { declarations }  /  extern "lib" declaration
// C functions: `int32 abs(int32 x)`, parameter names optional, `...` for C
// varargs, `as "symbol"` when the .cp name differs from the C one. each
// becomes an AST_FUNC without a body (a bridge is generated for it).
static void parse_extern(parser_t & p, ast_node_t * program)
{
    src_pos_t at = cur(p).pos;
    advance(p); // extern
    if (cur(p).kind != TOK_STR || !*cur(p).str_val)
        error_at(cur(p).pos, "extern needs the library: extern \"c\" { ... }, extern \"z\", extern \"./mylib.so\"");
    const char * lib = cur(p).str_val;
    advance(p);
    bool block = match_punct(p, "{");
    if (!block && cur(p).newline_before) error_at(at, "extern \"%s\" needs a declaration or a { block }", lib);
    while (block ? !is_punct(p, "}") : true)
    {
        if (block && match_punct(p, ";")) continue;
        if (cur(p).kind == TOK_EOF) error_at(at, "unterminated extern block");
        ast_node_t * ret = parse_type(p);
        ast_node_t * fn = make_node(AST_FUNC, cur(p).pos);
        fn->name = expect_ident(p);
        fn->c_lib = lib;
        fn->c_sym = fn->name;
        add_child(fn, ret);
        ast_node_t * params = make_node(AST_PARAMS, cur(p).pos);
        expect_punct(p, "(");
        p.paren_depth++;
        if (tok_is_kw(cur(p), "void") && tok_is_punct(peek(p, 1), ")")) advance(p); // f(void): none
        while (!is_punct(p, ")"))
        {
            ast_node_t * param = make_node(AST_PARAM, cur(p).pos);
            if (match_punct(p, "...")) // C varargs: each extra argument passed as its own type
            {
                param->name = "#varargs";
                param->op = "...";
                add_child(param, make_node(AST_NOP, param->pos));
                add_child(params, param);
                if (!is_punct(p, ")")) error_at(cur(p).pos, "'...' must be the last parameter");
                break;
            }
            ast_node_t * type = parse_type(p);
            param->name = cur(p).kind == TOK_IDENT ? expect_ident(p) : str_format("#%d", params->children.count);
            if (match_punct(p, "[")) { expect_punct(p, "]"); // int32 a[]: a pointer
                ast_node_t * ptr = make_node(AST_TYPE_PTR, param->pos);
                add_child(ptr, type);
                type = ptr;
            }
            add_child(param, type);
            add_child(params, param);
            if (!is_punct(p, ")")) expect_punct(p, ",");
        }
        p.paren_depth--;
        expect_punct(p, ")");
        add_child(fn, params);
        if (cur(p).kind == TOK_IDENT && str_eq(cur(p).text, "as") && !cur(p).newline_before)
        {
            advance(p);
            if (cur(p).kind != TOK_STR || !*cur(p).str_val) error_at(cur(p).pos, "'as' needs the C name: as \"strlen\"");
            fn->c_sym = cur(p).str_val;
            advance(p);
        }
        if (is_punct(p, "{") || is_punct(p, "=>"))
            error_at(cur(p).pos, "'%s' is a C function: an extern declaration has no body", fn->name);
        add_child(program, fn);
        if (!block) { end_statement(p); return; }
        if (!is_punct(p, "}")) end_statement(p);
    }
    advance(p); // }
}

static ast_node_t * parse_program(list_t<token_t> & tokens)
{
    parser_t p = {};
    p.tokens = tokens;

    ast_node_t * program = make_node(AST_PROGRAM, tokens.count ? tokens[0].pos : src_pos_t{});

    while (cur(p).kind != TOK_EOF)
    {
        if (match_punct(p, ";")) continue;

        list_t<const char*> template_params = {};
        if (match_kw(p, "template"))
            template_params = parse_template_params(p);

        if (is_kw(p, "struct"))
        {
            add_child(program, parse_struct_decl(p, template_params));
            continue;
        }

        if (is_kw(p, "extern") && !tok_is_kw(peek(p, 1), "fn"))
        {
            if (template_params.count) error_at(cur(p).pos, "C functions can't be templates");
            parse_extern(p, program);
            continue;
        }

        if (is_kw(p, "typedef")) // typedef int * handle_t   /   typedef float vec4_t[4]
        {
            if (template_params.count) error_at(cur(p).pos, "typedefs can't be templates");
            ast_node_t * td = make_node(AST_TYPEDEF, cur(p).pos);
            advance(p);
            ast_node_t * type = parse_type(p);
            td->name = expect_ident(p);
            add_child(td, parse_array_suffix(p, type));
            add_child(program, td);
            end_statement(p);
            continue;
        }

        if (is_kw(p, "enum"))
        {
            add_child(program, parse_enum_decl(p, template_params));
            continue;
        }

        if (is_kw(p, "let") // global with inferred type
            || (is_kw(p, "const") && peek(p, 1).kind == TOK_IDENT && tok_is_punct(peek(p, 2), "=")))
        {
            parse_var_decls(p, program);
            end_statement(p);
            continue;
        }

        if (cur(p).kind == TOK_IDENT && tok_is_punct(peek(p, 1), "(")) // square(int x) => x * x: inferred result
        {
            const char * name = cur(p).text;
            advance(p);
            add_child(program, parse_func_decl(p, make_node(AST_NOP, cur(p).pos), name, template_params));
            continue;
        }

        // `thread_local int hits`: a global with one copy per thread
        bool tls = cur(p).kind == TOK_IDENT && str_eq(cur(p).text, "thread_local")
                && !tok_is_punct(peek(p, 1), "(") && !tok_is_punct(peek(p, 1), "=");
        if (tls) advance(p);

        // everything else starts with a type: either a function or a global.
        ast_node_t * type = parse_type(p);

        // `int, int f()` - a function returning multiple values
        if (is_punct(p, ","))
        {
            ast_node_t * tuple = make_node(AST_TYPE_TUPLE, type->pos);
            add_child(tuple, type);
            while (match_punct(p, ","))
                add_child(tuple, parse_type(p));
            type = tuple;
        }

        const char * name;
        if (is_kw(p, "operator")) // vec2_t operator + (vec2_t a, vec2_t b)
        {
            advance(p);
            token_t & op = cur(p);
            if (op.kind != TOK_PUNCT) error_at(op.pos, "expected operator symbol");
            // everything but member access, which always means the field
            if (tok_is_punct(op, ".") || tok_is_punct(op, "->"))
                error_at(op.pos, "'%s' cannot be overloaded: it always accesses a field", op.text);
            static const char * ok[] = {
                "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "@", "&&", "||",
                "==", "!=", "<", "<=", ">", ">=", "!", "~", "++", "--", "=", "[", "(",
                "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "@=",
            };
            bool known = false;
            for (size_t i = 0; i < sizeof(ok) / sizeof(ok[0]); i++) known |= tok_is_punct(op, ok[i]);
            if (!known) error_at(op.pos, "'%s' is not an overloadable operator", op.text);
            name = str_format("operator%s", op.text);
            advance(p);
            if (str_eq(name, "operator[")) { expect_punct(p, "]"); name = "operator[]"; }
            if (str_eq(name, "operator(")) { expect_punct(p, ")"); name = "operator()"; }
        }
        else
        {
            name = expect_ident(p);
        }

        // void log<int level>(...args): value template parameters. called as
        // log<2>(x); they are plain leading parameters of "log<>".
        ast_node_t * value_params = 0;
        if (is_punct(p, "<"))
        {
            value_params = make_node(AST_PARAMS, cur(p).pos);
            advance(p);
            while (!is_punct(p, ">"))
            {
                ast_node_t * vp = make_node(AST_PARAM, cur(p).pos);
                ast_node_t * vt = parse_type(p);
                vp->name = expect_ident(p);
                add_child(vp, vt);
                add_child(value_params, vp);
                if (!is_punct(p, ">")) expect_punct(p, ",");
            }
            advance(p);
            name = str_format("%s<>", name);
            if (!is_punct(p, "(")) error_at(cur(p).pos, "value template parameters only apply to functions");
        }

        if (is_punct(p, "(") || is_kw(p, "operator"))
        {
            if (tls) error_at(cur(p).pos, "thread_local applies to global variables, not functions");
            ast_node_t * fn = parse_func_decl(p, type, name, template_params);
            if (value_params)
            {
                ast_node_t * params = fn->children[1];
                for (int i = 0; i < params->children.count; i++) add_child(value_params, params->children[i]);
                fn->children[1] = value_params;
            }
            add_child(program, fn);
        }
        else // global variable(s)
        {
            if (template_params.count) error_at(cur(p).pos, "templates only apply to functions and structs");
            ast_node_t * var = make_node(AST_VAR, cur(p).pos);
            var->name = name;
            if (tls) var->op = "thread_local";
            add_child(var, parse_array_suffix(p, type));
            if (match_punct(p, "=")) add_child(var, parse_initializer(p));
            add_child(program, var);
            while (match_punct(p, ","))
            {
                ast_node_t * more = make_node(AST_VAR, cur(p).pos);
                if (tls) more->op = "thread_local";
                more->name = expect_ident(p);
                add_child(more, parse_array_suffix(p, type));
                if (match_punct(p, "=")) add_child(more, parse_initializer(p));
                add_child(program, more);
            }
            end_statement(p);
        }
    }

    // a module's top-level names become "<module>.name" (operators and special
    // functions like __len__ and _on_destroy stay global: found by type)
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * d = program->children[i];
        const char * mod = d->pos.file ? d->pos.file->module : 0;
        if (!mod || !d->name) continue;
        int len = (int)strlen(d->name);
        bool special = strncmp(d->name, "operator", 8) == 0 || str_eq(d->name, "_on_destroy")
                    || (len > 4 && d->name[0] == '_' && d->name[1] == '_' && d->name[len - 1] == '_' && d->name[len - 2] == '_');
        if (d->kind != AST_FUNC || !special) d->name = str_format("%s.%s", mod, d->name);
        bool members = d->kind == AST_ENUM || (d->kind == AST_STRUCT && d->op && str_eq(d->op, "union"));
        for (int k = 0; members && k < d->children.count; k++) // enum members, union variants
            d->children[k]->name = str_format("%s.%s", mod, d->children[k]->name);
    }
    return program;
}

// ---- debug dump (--emit-ast) ------------------------------------------------

static const char * ast_kind_name(ast_kind_t kind)
{
    static const char * names[] = {
        "program", "func", "params", "param", "struct", "field", "var",
        "block", "if", "while", "for", "return", "break", "continue",
        "expr_stmt", "switch", "case", "default", "nop",
        "int", "float", "str", "char", "bool", "null", "ident",
        "binop", "unop", "postop", "assign", "ternary", "call",
        "member", "arrow", "index", "cast", "sizeof", "lambda",
        "init_list", "init_item", "fstring",
        "type_name", "type_ptr", "type_ref", "type_array", "type_fn",
        "type_tuple", "let_tuple", "tuple_lit", "defer", "for_in", "enum",
        "named_arg", "new_array", "type_const", "type_bytes", "typedef", "match", "destroy", "arm",
    };
    return names[kind];
}

static void dump_ast(ast_node_t * node, int depth)
{
    for (int i = 0; i < depth; i++) printf("  ");
    printf("%s", ast_kind_name(node->kind));
    if (node->name && node->name[0]) printf(" '%s'", node->name);
    if (node->op && node->op[0])     printf(" (%s)", node->op);
    if (node->kind == AST_INT_LIT)   printf(" %lld", (long long)node->int_val);
    if (node->kind == AST_FLOAT_LIT) printf(" %g", node->float_val);
    if (node->kind == AST_STR_LIT)   printf(" \"%.*s\"", node->str_len > 40 ? 40 : node->str_len, node->str_val);
    printf("\n");
    for (int i = 0; i < node->children.count; i++)
        dump_ast(node->children[i], depth + 1);
}
