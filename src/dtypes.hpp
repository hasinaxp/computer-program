#pragma once

// ============================================================================
//  dtypes.hpp
//
//  Every data type shared between compiler stages:
//
//      source -> [lex] -> token_t -> [ast] -> ast_node_t
//             -> [ir]  -> type_t / ir_t -> [compile_linux] -> ELF binary
//
//  Nothing in here has behaviour - it is the vocabulary of the compiler.
// ============================================================================

#include "utils.hpp"

// ----------------------------------------------------------------------------
// tokens
// ----------------------------------------------------------------------------

enum token_kind_t
{
    TOK_EOF = 0,
    TOK_IDENT,      // foo
    TOK_KEYWORD,    // if, while, struct, ...
    TOK_INT,        // 42, 0xff, 'a'
    TOK_UINT,       // 42u
    TOK_FLOAT,      // 3.14, 1e9
    TOK_STR,        // "hello" (one line; f-strings may span lines)
    TOK_FSTR,       // f"x = {x}"   (raw text kept, parser splits the {})
    TOK_PUNCT,      // + - * / == != <= => -> ...
};

struct token_t
{
    token_kind_t kind;
    const char * text;           // interned, null terminated
    src_pos_t    pos;
    bool         newline_before; // true if a '\n' appeared before this token.
                                 // this powers optional semicolons (ASI).
    int64_t      int_val;        // TOK_INT / TOK_UINT
    double       float_val;      // TOK_FLOAT
    const char * str_val;        // TOK_STR: decoded content. TOK_FSTR: raw body
    int          str_len;        // its length (a TOK_STR may contain \0)
};

// ----------------------------------------------------------------------------
// types
// ----------------------------------------------------------------------------

struct struct_info_t; // fwd
struct type_t;        // fwd

enum type_kind_t
{
    TYPE_VOID = 0,
    TYPE_BOOL,   // 1 byte in memory, 0 or 1
    TYPE_CHAR,   // 1 byte, unsigned
    TYPE_INT,    // 64 bit signed
    TYPE_UINT,   // 64 bit unsigned
    TYPE_FLOAT,  // 64 bit ieee double
    TYPE_BYTE,   // 1 byte, unsigned: a number (char is the same size but text)
    TYPE_INT8,   // the sized types, for C data and compact storage. values are
    TYPE_INT16,  //   kept extended to 64 bits (sign or zero) and promote to int
    TYPE_INT32,  //   in arithmetic, like char and byte
    TYPE_UINT16,
    TYPE_UINT32,
    TYPE_FLOAT32, // 32 bit ieee float: kept as a double, rounded after every operation
    TYPE_PTR,    // inner*
    TYPE_REF,    // inner&   (only valid on parameters / behaves like auto-deref ptr)
    TYPE_ARRAY,  // inner[n]
    TYPE_STRUCT,
    TYPE_FUNC,   // fn(params) -> ret   (used through pointers)
};

struct type_t
{
    type_kind_t     kind;
    type_t *        inner;      // PTR / REF / ARRAY element, FUNC return type
    int             array_size; // ARRAY
    struct_info_t * strct;      // STRUCT
    list_t<type_t*> params;     // FUNC parameter types
    type_t *        ptr_to;     // cached `this*`  (built once, then shared)
    type_t *        ref_to;     // cached `this&`
    bool            is_const;   // `const T`: read only through this name / pointer
    type_t *        base;       // const variant -> the plain type it qualifies
    type_t *        const_of;   // cached `const this`
    bool            c_abi;      // FUNC: `extern fn(...)`, a C function's address (not a .cp function value)
};

struct field_info_t
{
    const char * name;
    type_t *     type;
    int          offset;
};

// one variant of a tagged union: its fields sit after the 8 byte tag
struct variant_info_t
{
    const char *         name;
    list_t<field_info_t> fields;
};

struct struct_info_t
{
    const char *         name;   // possibly mangled: "vec_t<int>"
    list_t<field_info_t> fields;
    int                  size;
    int                  align;
    bool                 complete;

    // template origin (null for plain structs). lets `vec_t<T>` in a function
    // template unify against a concrete `vec_t<int>` argument.
    const char *         templ_name;
    list_t<type_t*>      templ_args;

    int                  bytes_n; // > 0: the primitive bytes<N> (no fields, N bytes)

    bool                   is_union; // a tagged union: `enum shape { circle(float r), ... }`
    list_t<variant_info_t> variants; // (tag = index; no fields of its own)

    int                    simd_n;    // > 0: a built in vector type (f32x4 ...): simd_n lanes of simd_lane
    type_kind_t            simd_lane; //   (16 bytes, see simd.hpp)

    char                   drop;     // 0 unknown, 1 nothing to destroy, 2 needs destroying (_on_destroy)
    void *                 dtor;     // its own _on_destroy (a func_inst_t), or null
};

// ----------------------------------------------------------------------------
// ast
// ----------------------------------------------------------------------------

enum ast_kind_t
{
    AST_PROGRAM = 0,

    // declarations
    AST_FUNC,        // name; children: [type_node ret, AST_PARAMS, body block]
    AST_PARAMS,      // children: AST_PARAM*
    AST_PARAM,       // name; children: [type_node]
    AST_STRUCT,      // name; children: AST_FIELD*
    AST_FIELD,       // name; children: [type_node]
    AST_VAR,         // name; children: [type_node?, init?]  (locals & globals; type null => let)

    // statements
    AST_BLOCK,
    AST_IF,          // children: [cond, then, else?]
    AST_WHILE,       // children: [cond, body]
    AST_FOR,         // children: [init?, cond?, inc?, body]  (missing => AST_NOP)
    AST_RETURN,      // children: [expr?]
    AST_BREAK,
    AST_CONTINUE,
    AST_EXPR_STMT,   // children: [expr]
    AST_SWITCH,      // children: [expr, AST_CASE*, AST_DEFAULT?] (cases in order)
    AST_CASE,        // children: [value_expr, stmts...]
    AST_DEFAULT,     // children: [stmts...]
    AST_NOP,

    // expressions
    AST_INT_LIT,     // int_val
    AST_FLOAT_LIT,   // float_val
    AST_STR_LIT,     // str_val/str_len
    AST_CHAR_LIT,    // int_val
    AST_BOOL_LIT,    // int_val 0/1
    AST_NULL_LIT,
    AST_IDENT,       // name
    AST_BINOP,       // op ("+", "==", "&&", ...); children: [lhs, rhs]
    AST_UNOP,        // op ("-", "!", "~", "*", "&", "++", "--"); children: [operand]
    AST_POSTOP,      // op ("++", "--"); children: [operand]
    AST_ASSIGN,      // op ("=", "+=", ...); children: [lhs, rhs]
    AST_TERNARY,     // children: [cond, a, b]
    AST_CALL,        // children: [callee, args...]
    AST_MEMBER,      // name; children: [object]           obj.name
    AST_ARROW,       // name; children: [object]           obj->name
    AST_INDEX,       // children: [array, index]
    AST_CAST,        // children: [type_node, expr]
    AST_SIZEOF,      // children: [type_node]
    AST_LAMBDA,      // children: [type_node ret?, AST_PARAMS, body]
    AST_INIT_LIST,   // children: AST_INIT_ITEM*
    AST_INIT_ITEM,   // name ("" for positional); children: [value]
    AST_FSTRING,     // children: alternating AST_STR_LIT / expr parts

    // type nodes (types are parsed as ast, resolved in sema.hpp so that
    // template parameters can be substituted at instantiation time)
    AST_TYPE_NAME,   // name ("int", "vec_t", template param "T"); children: template args
    AST_TYPE_PTR,    // children: [inner]
    AST_TYPE_REF,    // children: [inner]
    AST_TYPE_ARRAY,  // int_val size; children: [inner]  (size 0 => from initializer)
    AST_TYPE_FUNC,   // children: [ret, params...]        fn(int, int) -> int

    // multiple return values:  int, int get_pos() { return x, y }
    AST_TYPE_TUPLE,  // children: return types            (lowered to a struct)
    AST_LET_TUPLE,   // let a, b = f()   names in template_params; children: [expr]

    AST_TUPLE_LIT,   // (a, b, c) - a tuple literal (an anonymous struct value)
    AST_DEFER,       // defer stmt   children: [stmt], run at scope exit
    AST_FOR_IN,      // for (let x in a..b) / for (let x in arr)
                     //   name = x; op = "range"|"array"
                     //   children: [start, end, body]  or  [array_expr, body]
    AST_ENUM,        // enum name { a, b = 4, c }  children: AST_FIELD with int_val
    AST_NAMED_ARG,   // f(x, name = v)  name; children: [value]
    AST_NEW_ARRAY,   // int[n]: a zeroed heap array   children: [type_node, count]
    AST_TYPE_CONST,  // const T   children: [inner]
    AST_TYPE_BYTES,  // bytes<N>  int_val = N, or name = a named constant
    AST_TYPEDEF,     // typedef T name   name; children: [type_node]
    AST_MATCH,       // children: [subject, AST_ARM*]
    AST_DESTROY,     // name: a local whose value is destroyed here, if still alive (a queued defer)
    AST_ARM,         // children: [body (expression or block), patterns: AST_IDENT* (name "_": else;
                     //            template_params: the bound names; op "()": written with parens)]
};

struct ast_node_t
{
    ast_kind_t          kind;
    src_pos_t           pos;
    const char *        name;    // ident / member / decl name / operator text
    const char *        op;
    int64_t             int_val;
    double              float_val;
    const char *        str_val;
    int                 str_len;
    list_t<ast_node_t*> children;

    // AST_FUNC extras
    list_t<const char*> template_params; // empty => normal function / struct
    const char *        c_lib;  // an extern C function: its library as written ("c", "z", "./my.so")
    const char *        c_sym;  //   and its symbol (`as "name"`, or its own name)
    bool                is_lambda;
    bool                fs_view;  // AST_FSTRING passed to a param that only reads it
    bool                ref_call; // AST_CALL that returned a T&: an lvalue
    ast_node_t *        var_type; // AST_FOR_IN: the variable's type (AST_NOP op "let" / "let&" / "const let&" ...)
};

static ast_node_t * make_node(ast_kind_t kind, src_pos_t pos)
{
    ast_node_t * n = allocate<ast_node_t>(g_arena);
    n->kind = kind;
    n->pos  = pos;
    n->name = "";
    n->op   = "";
    return n;
}

static void add_child(ast_node_t * parent, ast_node_t * child)
{
    push(parent->children, child);
}

// ----------------------------------------------------------------------------
// ir - a compact stack machine
//
// every value on the virtual stack is one 64 bit machine word.
//   - primitives are the value itself
//   - structs / arrays are represented by their address
// this keeps both ir generation and codegen small and easy to verify.
// ----------------------------------------------------------------------------

enum ir_op_t
{
    IR_NOP = 0,

    // pushes
    IR_PUSH_INT,     // a = imm64 (also floats: raw bit pattern)
    IR_PUSH_STR,     // a = offset into ir data blob    -> pushes absolute address
    IR_PUSH_FUNC,    // a = function index              -> pushes code address
    IR_LOCAL_ADDR,   // a = rbp offset                  -> pushes rbp + a
    IR_GLOBAL_ADDR,  // a = offset into bss             -> pushes absolute address

    // memory
    IR_LOAD,         // a = size (1, 2, 4 or 8)   pop addr, push value. b = LD_* flags:
                     //   LD_FLOAT  the value is a double (a hint for register choice)
                     //   LD_SIGNED sign extend (default: zero extend)
                     //   LD_F32    memory holds a float32 (a = 4): widened to a double
    IR_STORE,        // a = size (1, 2, 4 or 8)   pop addr, pop value, *addr = value, push
                     //   value. b = LD_F32: the value (a double) is stored as a float32
    IR_COPY,         // a = byte count      pop dst, pop src, memcpy, push dst
    IR_ZERO,         // a = byte count      pop addr, memset(addr, 0, a), push addr

    // stack
    IR_POP,
    IR_DUP,

    // integer arithmetic (pop b, pop a, push a OP b)
    IR_ADD, IR_SUB, IR_MUL, IR_DIV, IR_MOD, IR_UDIV, IR_UMOD,
    IR_AND, IR_OR, IR_XOR, IR_SHL, IR_SHR, IR_SAR,
    IR_ROR32, IR_ROR64, // rotate right; ror32 works on (and leaves) the low 32 bits (made by the optimizer)
    IR_NEG, IR_BNOT, IR_LNOT,

    // integer compares (push 0/1)
    IR_EQ, IR_NE, IR_LT, IR_LE, IR_GT, IR_GE,
    IR_ULT, IR_ULE, IR_UGT, IR_UGE,

    // float arithmetic / compares (operands are doubles in raw bits)
    IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_FNEG,
    IR_FEQ, IR_FNE, IR_FLT, IR_FLE, IR_FGT, IR_FGE,

    // conversions (between IR_ADD and IR_U2F: pure, can't trap)
    IR_I2F, IR_F2I,
    IR_SEXT,         // a = 8, 16 or 32: sign extend the low a bits (int8 / int16 / int32)
    IR_F32,          // round a double to float32 precision (float32 values are kept as doubles)
    IR_U2F,

    // control flow (a = label id)
    IR_LABEL,
    IR_JMP,
    IR_JZ,           // pop, jump if zero
    IR_JNZ,          // pop, jump if not zero

    // calls
    IR_CALL,         // a = function index, b = arg words   (args already pushed
                     //   left to right). pops args, pushes return value (rax).
    IR_CALL_PTR,     // b = arg words. pop function address, then like IR_CALL.
    IR_RET,          // pop return value into rax, epilogue, ret
    IR_RET_VOID,

    // specials
    IR_SYSCALL,      // a = arg count (0..6). pop args (last pushed = last arg),
                     //   raw linux syscall, push result.
    IR_CLONE,        // spawn a thread. pops [flags, stack_top, ctid, fn, arg]
                     //   (pushed in that order), pushes child tid in parent;
                     //   child calls fn(arg) then exits. see compile_linux.hpp.
    IR_XCHG,         // atomic: pop value, pop addr, xchg [addr] <-> value,
                     //   push the old value. backs mutexes in lib/thread.cp.
    IR_ATOMIC,       // the other atomics on 8 bytes, a = which (ATOMIC_*), each
                     //   pushes a value and orders memory like xchg (never
                     //   moved or cached by the optimizer). backs lib/atomic.cp.
    IR_CALL_C,       // call C code with the platform's C ABI (System V on linux,
                     //   Microsoft x64 on windows). a = words popped. b packs the
                     //   signature (ir->c_sigs[b & 0xffffffff]) and the target:
                     //   import b >> 32 (ir->c_imports, 1 based), or 0: the
                     //   function's address is the top word. below it: the
                     //   arguments, pushed left to right (a struct: its address),
                     //   and under those, for a struct result, where to put it.
                     //   pushes the result (a struct result: its address).
    IR_PUSH_RT,      // push a runtime anchor address (0 when unavailable):
                     //   a = 7  this thread's thread_local block
                     //   a = 0  the embedded function table (for stack traces)
                     //   a = 1  the crash signal trampoline
                     //   a = 2  the sigreturn trampoline
                     //   a = 3  a closure's record (r11 on entry)
                     //   a = 4  the address of C function ir->c_imports[b] (0 for
                     //          a weak import the program doesn't link)
                     //   a = 5  windows: the thread entry trampoline (CreateThread's
                     //          start routine, see compile_windows.hpp)
                     //   a = 6  ir->c_entries[b]: C code's way into a .cp function

    // markers around an inlined function body (a = its function index), so
    // crash traces can still name it. no code, no stack effect.
    IR_INLINE_BEGIN,
    IR_INLINE_END,

    IR_FSQRT,        // f -> sqrt(f)  (sqrtsd: correctly rounded, NaN below 0)
                     //   a = 1: +0 for f <= 0 instead (math.sqrt), without a branch
    IR_MEMCOPY,      // [dst, src, n] -> dst   copy n bytes front to back (rep movsb)
    IR_MEMFILL,      // [dst, byte, n] -> dst  set n bytes to byte (rep stosb)

    // jump table: pop an index k (0 <= k < a, checked by the caller) and jump
    // to the label of the k-th of the `a` IR_CASE entries that follow it.
    // the path ends there; the entries are data, not instructions.
    IR_JTABLE,       // a = entry count
    IR_CASE,         // a = label

    IR_SIMD,         // [dst, x, y] -> dst   16 byte vectors at those addresses: dst = x op y
                     //   a = SV_* op, b = SL_* lane kind | extra << 8 (a shuffle's
                     //   pattern, a conversion's target lane). see simd.hpp
};

// ---- simd (IR_SIMD) ----------------------------------------------------------
// what IR_SIMD computes (a) on which kind of lanes (b & 0xff)
enum simd_op_t
{
    SV_ADD, SV_SUB, SV_MUL, SV_DIV, SV_MIN, SV_MAX, SV_AND, SV_OR, SV_XOR,
    SV_EQ, SV_NE, SV_LT, SV_LE, SV_GT, SV_GE,   // lanes all ones / zero
    SV_SHL, SV_SHR,      // by the 8 byte count at y (SHR: arithmetic on signed lanes)
    SV_NEG, SV_ABS, SV_NOT, SV_SQRT,             // unary: y unused
    SV_SPLAT,            // every lane = x's lane 0
    SV_SHUFFLE,          // dst lane i = x's lane (b >> 8 >> 2i) & 3 (32 bit lanes; pshufd)
    SV_SWIZZLE,          // 8 bit lanes: dst lane i = x's lane y[i] & 15, 0 when y[i] >= 128 (pshufb)
    SV_SELECT,           // dst holds a mask: dst = mask ? x : y, bit by bit
    SV_MASK,             // dst (8 bytes) = each lane's top bit, lane 0 in bit 0
    SV_CVT,              // dst = x's lanes converted to lane kind b >> 8 (f32 <-> i32)
    SV_MOD,              // (never emitted: computed lane by lane)
};
enum simd_lane_t { SL_F32, SL_F64, SL_I8, SL_U8, SL_I16, SL_U16, SL_I32, SL_U32, SL_I64, SL_U64 };

// the vector types by name
struct simd_info_t { const char * name; type_kind_t lane; int n; simd_lane_t sl; };
static const simd_info_t g_simd[] = {
    { "f32x4", TYPE_FLOAT32, 4, SL_F32 }, { "f64x2", TYPE_FLOAT,  2,  SL_F64 },
    { "i8x16", TYPE_INT8,   16, SL_I8 },  { "u8x16", TYPE_BYTE,   16, SL_U8 },
    { "i16x8", TYPE_INT16,   8, SL_I16 }, { "u16x8", TYPE_UINT16,  8, SL_U16 },
    { "i32x4", TYPE_INT32,   4, SL_I32 }, { "u32x4", TYPE_UINT32,  4, SL_U32 },
    { "i64x2", TYPE_INT,     2, SL_I64 }, { "u64x2", TYPE_UINT,    2, SL_U64 },
};

// ---- C interop ----------------------------------------------------------------
// how one value crosses into or out of C code
enum c_class_t { C_VOID, C_INT, C_F64, C_F32, C_STRUCT };

struct c_type_t
{
    c_class_t cls;
    int       size;      // bytes: C_INT 1, 2, 4, 8; C_STRUCT the struct's size
    bool      is_signed; // C_INT: how a result is extended to 64 bits
    uint8_t   sse;       // C_STRUCT: bit k = eightbyte k holds only floats (System V passes it in xmm)
    bool      memory;    // C_STRUCT: System V passes it in memory (over 16 bytes, or a misaligned field)
};

struct c_sig_t
{
    c_type_t         ret;
    list_t<c_type_t> args;
    int              fixed;    // arguments before `...` (all of them when not variadic)
};

// a .cp function C code can call (a callback): an entry that takes signature
// `sig` the C way and calls function `func`
struct c_entry_t { int func; int sig; };

// a C function called by name: from a shared library the system loader binds,
// or from code linked into the executable
struct c_import_t
{
    const char * lib;   // the loader's name for it: "libc.so.6", "ucrtbase.dll"
    const char * name;  // the symbol
    bool         weak;  // wanted only if the program is dynamic anyway (0 otherwise)
};

// IR_ATOMIC kinds (ins.a)
enum
{
    ATOMIC_LOAD,     // pop addr; push [addr]
    ATOMIC_ADD,      // pop value, pop addr; lock xadd: [addr] += value, push the old [addr]
    ATOMIC_CAS,      // pop desired, pop expected, pop addr; lock cmpxchg: if [addr] ==
                     //   expected it becomes desired. push the old [addr] (== expected: it worked)
};

// IR_LOAD / IR_STORE flags (ins.b)
enum { LD_FLOAT = 1, LD_SIGNED = 2, LD_F32 = 4 };

struct ir_ins_t
{
    ir_op_t op;
    int64_t a;
    int64_t b;
};

static int call_c_sig(const ir_ins_t & ins)    { return (int)(ins.b & 0xffffffff); }
static int call_c_import(const ir_ins_t & ins) { return (int)(ins.b >> 32) - 1; } // -1: through a pointer
static int64_t call_c_operand(int sig, int import) { return (int64_t)sig | ((int64_t)(import + 1) << 32); }

// one stack frame slot (a local variable or a temporary): every IR_LOCAL_ADDR
// with a negative offset lands inside exactly one slot. the optimizing
// backend uses this to re-lay out the frame and keep scalars in registers.
struct ir_slot_t
{
    int      offset;     // rbp relative, negative
    int      size;       // bytes, a multiple of 8
    uint64_t float_mask; // bit k: the 8 bytes at offset + 8k hold a float
};

struct ir_func_t
{
    const char *      name;
    list_t<ir_ins_t>  code;
    int               frame_size;  // bytes of locals
    int               arg_words;   // parameter slot count
    bool              is_defined;
    list_t<ir_slot_t> slots;
    list_t<bool>      param_float; // per parameter word ([rbp+16] is word 0)
    int               label_count; // labels are 0 .. label_count-1 (after renumber_labels)
};

struct ir_t
{
    list_t<ir_func_t*> funcs;
    sb_t               data;         // string literals & other rodata
    int                globals_size; // bss bytes
    int                tls_size;     // thread_local bytes, rounded to 16 (0: none)
    int                tls_area;     // bss offset of tls_size + 16 bytes: linux, the main thread's
                                     //   block and its thread pointer (static programs);
                                     //   windows, the loader's zero template and its tls index
    int                main_index;   // index into funcs, -1 if missing
    int                init_index;   // __global_init, -1 if not needed
    int                label_count;
    int                argc_offset;  // bss offset of std's __argc global (-1 if absent)
    int                argv_offset;  // bss offset of std's __argv global (-1 if absent)
    int                runtime_init_index; // std's __runtime_init (-1 if absent)
    int                runtime_fini_index; // std's __runtime_fini (-1 if absent): runs after main
    int                crash_index;        // std's __on_crash     (-1 if absent)
    int                win_exception_index; // std's __on_win_exception (-1 if absent): windows' crash handler
    int                args_init_index;    // std's __args_init (-1 if absent): fills __argc /
                                           //   __argv on targets whose loader doesn't (windows)
    list_t<c_sig_t>     c_sigs;            // IR_CALL_C signatures
    list_t<c_import_t>  c_imports;         // C functions called by name
    list_t<c_entry_t>   c_entries;         // .cp functions C calls back
    list_t<const char*> c_runpath;         // linux: where the loader looks for the program's own
                                           //   shared libraries ("$ORIGIN/lib")
};
