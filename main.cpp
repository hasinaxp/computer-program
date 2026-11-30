// ============================================================================
//  cpc - the computer program compiler
//
//  usage:
//      cpc file.cp [-o out] [-O0] [--emit-tokens] [--emit-ast] [--emit-ir]
//                  [--lib dir] [--no-std] [--check] [--stdin]
//
//  pipeline (one header per stage, see src/):
//      preprocess -> lex -> ast -> ir -> compile_linux (x86-64 ELF)
// ============================================================================

#include "src/utils.hpp"
#include "src/dtypes.hpp"
#include "src/lex.hpp"
#include "src/preprocess.hpp"
#include "src/ast.hpp"
#include "src/ir.hpp"
#include "src/compile_linux.hpp"
#include "src/compile_windows.hpp"
#include "src/inline.hpp"
#include "src/optimize.hpp"

static void usage()
{
    printf("cpc - compiler for the computer program language (.cp)\n\n");
    printf("usage: cpc <file.cp> [options]\n\n");
    printf("options:\n");
    printf("  -o <path>          output executable (default: a.out / a.exe)\n");
    printf("  --target <os>      'linux' (ELF) or 'windows' (PE); default: host os\n");
    printf("  --safe             insert runtime bounds and null pointer checks\n");
    printf("  -O0                no optimization: a literal translation of the ir\n");
    printf("  --emit-tokens      print the token stream and stop\n");
    printf("  --emit-ast         print the syntax tree and stop\n");
    printf("  --emit-ir          print the intermediate representation and stop\n");
    printf("  --lib <dir>        extra directory to search for includes\n");
    printf("  --no-std           do not preload the standard library\n");
    printf("  --check            stop after type checking (no output file)\n");
    printf("  --stdin            read the main file's text from stdin (editors)\n");
    exit(1);
}

static char * read_stdin()
{
    size_t cap = 1 << 16, n = 0, got;
    char * buf = (char *)malloc(cap);
    while ((got = fread(buf + n, 1, cap - n - 1, stdin)) > 0)
        if ((n += got) + 1 == cap) buf = (char *)realloc(buf, cap *= 2);
    buf[n] = 0;
    return buf;
}

int main(int argc, char ** argv)
{
    const char * in_path  = 0;
    const char * out_path = 0;
    const char * lib_dir  = "lib";
#ifdef _WIN32
    bool windows = true;
#else
    bool windows = false;
#endif
    bool emit_tokens = false, emit_ast = false, emit_ir = false, no_std = false,
         check = false, from_stdin = false;

    for (int i = 1; i < argc; i++)
    {
        if      (str_eq(argv[i], "-o") && i + 1 < argc) out_path = argv[++i];
        else if (str_eq(argv[i], "--lib") && i + 1 < argc) lib_dir = argv[++i];
        else if (str_eq(argv[i], "--target") && i + 1 < argc)
        {
            const char * t = argv[++i];
            if      (str_eq(t, "linux"))   windows = false;
            else if (str_eq(t, "windows")) windows = true;
            else fatal("unknown target '%s' (use 'linux' or 'windows')", t);
        }
        else if (str_eq(argv[i], "--safe"))         g_safe_mode = true;
        else if (str_eq(argv[i], "-O0"))            g_optimize = false;
        else if (str_eq(argv[i], "-O") || str_eq(argv[i], "-O1")) g_optimize = true;
        else if (str_eq(argv[i], "--emit-tokens")) emit_tokens = true;
        else if (str_eq(argv[i], "--emit-ast"))    emit_ast = true;
        else if (str_eq(argv[i], "--emit-ir"))     emit_ir = true;
        else if (str_eq(argv[i], "--no-std"))      no_std = true;
        else if (str_eq(argv[i], "--check"))       check = g_check_only = true;
        else if (str_eq(argv[i], "--stdin"))       from_stdin = true;
        else if (argv[i][0] == '-') usage();
        else in_path = argv[i];
    }
    if (!in_path) usage();
    g_main_path = in_path;
    g_target_windows = windows; // std picks its os code with __windows()
    if (!out_path) out_path = windows ? "a.exe" : "a.out";

    // 1. preprocess (includes + macros) and lex
    preprocessor_t pp = {};
    pp.lib_dir = lib_dir;
    g_lib_dir  = lib_dir;
    pp.no_std  = no_std;
    if (from_stdin) pp.main_src = read_stdin();
    list_t<token_t> tokens = preprocess_file(pp, in_path);

    if (emit_tokens)
    {
        for (int i = 0; i < tokens.count; i++)
        {
            token_t & t = tokens[i];
            printf("%s:%d:%d\t%s%s\n", t.pos.file ? t.pos.file->path : "?",
                   t.pos.line, t.pos.col, t.text, t.newline_before ? "  <nl>" : "");
        }
        return 0;
    }

    // 2. parse
    ast_node_t * program = parse_program(tokens);
    free(tokens.items); // the tree holds everything it needs
    tokens = {};
    if (emit_ast) { dump_ast(program); return 0; }

    // 3. semantic analysis + ir
    ir_t * ir = generate_ir(program);
    if (check) return 0;
    if (g_optimize) inline_program(ir);
    renumber_labels(ir); // dense label ids per function from here on
    if (g_optimize) optimize_program(ir);
    if (emit_ir) { dump_ir(ir); return 0; }

    // 4. machine code + executable container
    if (windows) compile_to_pe(ir, out_path);
    else         compile_to_elf(ir, out_path);
    return 0;
}
