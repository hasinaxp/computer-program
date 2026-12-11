#pragma once

// ============================================================================
//  sema.hpp
//
//  The semantic core shared by expression (expr.hpp) and statement
//  (ir.hpp) generation: ast -> typed stack machine ir.
//
//    - types               : type_t construction, sizes, equality, struct layout
//    - type resolution     : ast type nodes -> type_t, templates, typedefs
//    - hoisting            : declarations are registered before any body is
//                            compiled, so file order never matters
//    - overload resolution : print(int) vs print(char*), templates unified from
//                            the arguments, named and default arguments
//    - escape analysis     : can a pointer parameter outlive the call?
//    - inference           : the type of an expression, generated only once
//
//  The ir is a tiny stack machine (see dtypes.hpp): every value is one 64 bit
//  word; structs travel as addresses with copy semantics enforced here.
// ============================================================================

#include "ast.hpp"

static ir_t * generate_ir(ast_node_t * program);
static void   dump_ir(ir_t * ir);

// ============================================================================
// types
// ============================================================================

// the scalar types by name: size in memory, and how a value is extended to 64 bits
struct prim_info_t { type_kind_t kind; const char * name; int size; bool is_signed; };
static const prim_info_t g_prims[] = {
    { TYPE_VOID,    "void",    0, false },
    { TYPE_BOOL,    "bool",    1, false },
    { TYPE_CHAR,    "char",    1, false },
    { TYPE_INT,     "int",     8, true  },
    { TYPE_UINT,    "uint",    8, false },
    { TYPE_FLOAT,   "float",   8, true  },
    { TYPE_BYTE,    "byte",    1, false },
    { TYPE_INT8,    "int8",    1, true  },
    { TYPE_INT16,   "int16",   2, true  },
    { TYPE_INT32,   "int32",   4, true  },
    { TYPE_UINT16,  "uint16",  2, false },
    { TYPE_UINT32,  "uint32",  4, false },
    { TYPE_FLOAT32, "float32", 4, true  },
};
#define PRIM_COUNT ((int)(sizeof(g_prims) / sizeof(g_prims[0])))

static const prim_info_t * prim_info(type_kind_t k) { return k < PRIM_COUNT ? &g_prims[k] : 0; }
static const prim_info_t * prim_named(const char * name)
{
    for (int i = 0; i < PRIM_COUNT; i++) if (str_eq(g_prims[i].name, name)) return &g_prims[i];
    return 0;
}

static type_t * type_prim(type_kind_t kind)
{
    static type_t prims[PRIM_COUNT];
    static bool init = false;
    if (!init)
    {
        for (int i = 0; i < PRIM_COUNT; i++) prims[i].kind = (type_kind_t)i;
        init = true;
    }
    return &prims[kind];
}

// pointer and reference types are built once per pointee and then shared
// (never mutated): less memory, and type_equal mostly hits on `a == b`
static type_t * type_ptr(type_t * inner)
{
    if (inner->ptr_to) return inner->ptr_to;
    type_t * t = allocate<type_t>(g_arena);
    t->kind = TYPE_PTR;
    t->inner = inner;
    inner->ptr_to = t;
    return t;
}

static type_t * type_ref(type_t * inner)
{
    if (inner->ref_to) return inner->ref_to;
    type_t * t = allocate<type_t>(g_arena);
    t->kind = TYPE_REF;
    t->inner = inner;
    inner->ref_to = t;
    return t;
}

static type_t * type_array(type_t * inner, int size)
{
    type_t * t = allocate<type_t>(g_arena);
    t->kind = TYPE_ARRAY;
    t->inner = inner;
    t->array_size = size;
    return t;
}

static type_t * type_struct(struct_info_t * info)
{
    type_t * t = allocate<type_t>(g_arena);
    t->kind = TYPE_STRUCT;
    t->strct = info;
    return t;
}

// `const T`: the same type, read only. const variants are built once per type
// and point back at the plain one (`base`).
static type_t * type_const(type_t * t)
{
    if (t->is_const) return t;
    if (t->const_of) return t->const_of;
    type_t * c = allocate<type_t>(g_arena);
    *c = *t;
    c->is_const = true;
    c->base     = t;
    c->ptr_to = c->ref_to = c->const_of = 0;
    t->const_of = c;
    return c;
}

static type_t * unconst(type_t * t) { return t->is_const ? t->base : t; }

// is the memory behind a pointer / array / reference of this type read only?
static bool pointee_const(type_t * t)
{
    if (t->kind == TYPE_ARRAY) return t->is_const || t->inner->is_const;
    return (t->kind == TYPE_PTR || t->kind == TYPE_REF) && t->inner->is_const;
}

// top level const is ignored (a const value copies into a plain one); a
// pointee's constness is part of the type: const int* != int*
static bool type_equal(type_t * a, type_t * b)
{
    if (a == b) return true;
    a = unconst(a);
    b = unconst(b);
    if (a == b) return true;
    if (a->kind != b->kind) return false;
    switch (a->kind)
    {
        case TYPE_PTR: case TYPE_REF:
            return a->inner->is_const == b->inner->is_const && type_equal(a->inner, b->inner);
        case TYPE_ARRAY:  return a->array_size == b->array_size && type_equal(a->inner, b->inner);
        case TYPE_STRUCT: return a->strct == b->strct;
        case TYPE_FUNC:
        {
            if (a->c_abi != b->c_abi || !type_equal(a->inner, b->inner)) return false;
            if (a->params.count != b->params.count) return false;
            for (int i = 0; i < a->params.count; i++)
                if (!type_equal(a->params[i], b->params[i])) return false;
            return true;
        }
        default: return true;
    }
}

static int type_size(type_t * t)
{
    if (const prim_info_t * p = prim_info(t->kind)) return p->size;
    switch (t->kind)
    {
        case TYPE_ARRAY:  return type_size(t->inner) * t->array_size;
        case TYPE_STRUCT: return t->strct->size;
        default:          return 8;
    }
}

static int type_align(type_t * t)
{
    if (const prim_info_t * p = prim_info(t->kind)) return p->size ? p->size : 1;
    switch (t->kind)
    {
        case TYPE_ARRAY:  return type_align(t->inner);
        case TYPE_STRUCT: return t->strct->align;
        default:          return 8;
    }
}

static bool is_float_type(type_t * t) { return t->kind == TYPE_FLOAT || t->kind == TYPE_FLOAT32; }

static bool is_int_family(type_t * t)
{
    switch (t->kind)
    {
        case TYPE_INT: case TYPE_UINT: case TYPE_CHAR: case TYPE_BOOL: case TYPE_BYTE:
        case TYPE_INT8: case TYPE_INT16: case TYPE_INT32: case TYPE_UINT16: case TYPE_UINT32:
            return true;
        default: return false;
    }
}

// int8 int16 int32 uint16 uint32 (not char / byte / bool / int / uint)
static bool is_sized_int(type_t * t) { return t->kind >= TYPE_INT8 && t->kind <= TYPE_UINT32; }

static bool is_number(type_t * t) { return is_int_family(t) || is_float_type(t); }

// IR_LOAD flags for a scalar of type t (LD_*)
static int load_flags(type_t * t)
{
    if (t->kind == TYPE_FLOAT)   return LD_FLOAT;
    if (t->kind == TYPE_FLOAT32) return LD_FLOAT | LD_F32;
    const prim_info_t * p = prim_info(t->kind);
    return p && p->is_signed && p->size < 8 ? LD_SIGNED : 0;
}

static const char * type_to_string(type_t * t)
{
    if (t->is_const) return str_format("const %s", type_to_string(t->base));
    if (const prim_info_t * p = prim_info(t->kind)) return p->name;
    switch (t->kind)
    {
        case TYPE_PTR:   return str_format("%s*", type_to_string(t->inner));
        case TYPE_REF:   return str_format("%s&", type_to_string(t->inner));
        case TYPE_ARRAY: return str_format("%s[%d]", type_to_string(t->inner), t->array_size);
        case TYPE_STRUCT: return t->strct->name;
        case TYPE_FUNC:
        {
            sb_t sb = {};
            sb_append(sb, t->c_abi ? "extern fn(" : "fn(");
            for (int i = 0; i < t->params.count; i++)
                sb_printf(sb, "%s%s", i ? ", " : "", type_to_string(t->params[i]));
            sb_printf(sb, ") -> %s", type_to_string(t->inner));
            return sb_finish(sb);
        }
        default: break;
    }
    return "?";
}

// ============================================================================
// semantic context
// ============================================================================

struct binding_t // template parameter binding: T -> int
{
    const char * name;
    type_t *     type;
};

struct global_var_t
{
    const char * name;
    type_t *     type;
    int          offset; // in bss, or in the thread_local block when tls
    bool         tls;    // thread_local: one per thread
};

struct func_inst_t // one concrete, compilable function
{
    ast_node_t *      node;      // AST_FUNC or AST_LAMBDA
    list_t<binding_t> bindings;  // template arguments (empty for plain funcs)
    const char *      display;   // "max<int>", "print", "__lambda_3"
    list_t<type_t*>   param_types;
    list_t<const char*> param_names;
    type_t *          ret;       // null while a lambda's return is being inferred
    bool              has_sret;  // struct return via hidden pointer arg
    int               index;     // index into ir->funcs
    bool              generated;

    // variadic: `...args` became pack_count hidden params "args#0", "args#1", ...
    // starting at param pack_first, each typed by its argument at the call
    // a lambda that uses its enclosing function's locals: what it captures (by
    // reference, through the record its function value points at)
    list_t<const char*> cap_names;
    list_t<type_t*>     cap_types;

    const char *      pack_name;
    int               pack_first;
    int               pack_count;
};

struct string_entry_t { int offset; int len; };

struct constant_t { const char * name; int64_t value; }; // enum members

// --safe: insert bounds / null checks at every risky access
static bool g_safe_mode = false;
static bool g_check_only = false; // --check: a file without main (a library) is fine
static bool g_target_windows = false; // --target windows: __windows() is true, __wincall is live
static const char * g_main_path = ""; // the file named on the command line

struct sema_t
{
    int                    behind_ptr;   // resolving a pointer's target: an incomplete struct is fine
    ptrmap_t               escape_state; // AST_PARAM -> 1 analyzing, 2 reads, 3 maybe keeps, 4 keeps
    list_t<ast_node_t*>    inferring;    // functions whose result type is being inferred
    list_t<ast_node_t*>    func_srcs;    // AST_FUNC decls (incl. templates & operators)
    list_t<ast_node_t*>    struct_srcs;  // AST_STRUCT decls (incl. templates)
    list_t<struct_info_t*> structs;      // resolved / instantiated structs
    list_t<global_var_t>   globals;
    list_t<constant_t>     constants;    // enum members
    list_t<const char*>    enum_names;   // enum type names (aliases for int)
    list_t<func_inst_t*>   instances;
    list_t<func_inst_t*>   queue;        // instances waiting for body generation
    list_t<string_entry_t> strings;      // interned literals in ir->data
    ir_t *                 ir;
    int                    lambda_count;
    int                    fstring_count; // names the hidden builder of each f-string

    // lookup tables (everything above stays the source of truth)
    strmap_t               func_by_name;  // name -> first func_srcs index with it ...
    list_t<int>            func_next;     // ... and per func_src the next one (-1: last)
    strmap_t               global_by_name;
    strmap_t               constant_by_name;
    strmap_t               struct_src_by_name;
    strmap_t               struct_by_name;  // resolved structs by (mangled) name
    strmap_t               enum_by_name;
    strmap_t               variant_by_name; // tagged union variant name -> its union src ...
    list_t<ast_node_t*>    variant_src;     // ... in here, with its index in
    list_t<int>            variant_k;       //     the union, in here
    strmap_t               alias_by_name;   // typedef name -> its AST_TYPEDEF ...
    list_t<ast_node_t*>    aliases;         // ... in here
    ptrmap_t               inst_by_node;    // ast node -> first instance of it ...
    list_t<int>            inst_next;       // ... and per instance the next of the same node
    int *                  str_slots;       // string literal dedup: offset + 1, 0 = empty
    int                    str_cap;
};

struct scope_t;
struct local_t
{
    const char * name;
    type_t *     type;
    int          offset;     // rbp relative: params > 0, locals < 0
    char         auto_free;  // 'o': owns a scoped heap block (let s = f"..." / T[n]),
                             // 'd': freed by a `defer free(x)`, 'a': points into
                             // one of those (let p = s), 0: none of these
    int          alive;      // owns a value with _on_destroy: the slot of its alive flag (else 0)
    int          loops;      // loops around its declaration (it can't be moved in a deeper one)
    int          moved_line; // its value was moved away there (until assigned again)
};

struct scope_t
{
    list_t<local_t> locals;
    scope_t *       parent;
};

// the code and type an expression generated while its type was being
// inferred: the real generation splices that code in instead of generating
// the expression again (see infer_type)
struct infer_entry_t
{
    ast_node_t *     node;     // 0: empty slot
    scope_t *        scope;    // the context it was generated in: same scope ...
    int              version;  // ... and no name declared since
    type_t *         type;
    list_t<ir_ins_t> code;
    bool             pending;  // code is waiting to be spliced
};

struct genfn_t // per-function generation state
{
    int               simd_dst;  // a vector local's slot the next vector op may compute into (v = a op b), or 0
    const char *      fs_view_builder; // builder of the last f-string generated as a view
    sema_t *          sema;
    ir_func_t *       out;
    func_inst_t *     inst;      // null for __global_init
    list_t<binding_t> bindings;
    scope_t *         scope;
    int               frame_size;
    type_t *          ret;       // null => inferring (lambda)
    bool              is_lambda;
    bool              in_return; // generating a return: its moves end with that path
    int               ref_addr;  // gen_addr of a call: 1 asks to keep a returned T&'s address, 2 = kept
    bool              infer_ret;  // the first `return` decides the result type (see infer_return)
    list_t<int>       break_labels;
    list_t<int>       continue_labels;

    // defer: pending statements, re-emitted at every exit from their scope.
    list_t<ast_node_t*> defers;
    list_t<scope_t*>    defer_scopes;        // where each defer was written (its names)
    list_t<int>         break_defer_base;    // defers alive when the loop began
    list_t<int>         continue_defer_base;
    bool                in_defer;
    ast_node_t *        expect_node;  // an expression whose type is known from where it goes ...
    type_t *            expect_type;  // ... (lets `return err("x")` pick result<int>)

    // inference cache (infer_type / gen_expr)
    infer_entry_t *     infer;
    int                 infer_cap;
    int                 infer_count;
    int                 scope_version;       // bumped whenever a user visible name is declared
    int                 inferring;           // > 0: generating only to learn a type

    // a struct result built in place (see gen_into): the call node, where, and whether it was
    ast_node_t *        sret_node;
    struct addr_t *     sret_into;
    bool                sret_done;
};

// ---- small helpers ----------------------------------------------------------

// `node` is going where a value of type t is wanted (see gen_variant)
static void expect(genfn_t & g, ast_node_t * node, type_t * t) { g.expect_node = node; g.expect_type = t; }

static void emit(genfn_t & g, ir_op_t op, int64_t a = 0, int64_t b = 0)
{
    ir_ins_t ins = { op, a, b };
    push(g.out->code, ins);
}

static int new_label(genfn_t & g)
{
    return g.sema->ir->label_count++;
}

static void push_scope(genfn_t & g)
{
    scope_t * s = allocate<scope_t>(g_arena);
    s->parent = g.scope;
    g.scope = s;
}

static void pop_scope(genfn_t & g)
{
    g.scope = g.scope->parent;
}

static local_t * find_local(genfn_t & g, const char * name)
{
    for (scope_t * s = g.scope; s; s = s->parent)
        for (int i = 0; i < s->locals.count; i++)
            if (str_eq(s->locals[i].name, name)) return &s->locals[i];
    return 0;
}

// which 8 byte words of a value of type t, placed at byte `at`, hold a float
// (the backend keeps those in xmm registers)
static uint64_t float_words(type_t * t, int at)
{
    if (at >= 512) return 0;
    switch (t->kind)
    {
        case TYPE_FLOAT: return at % 8 == 0 ? 1ull << (at / 8) : 0;
        case TYPE_STRUCT:
        {
            uint64_t m = 0;
            if (t->strct->simd_n) return 0; // vectors live in memory, never in float registers
            for (int i = 0; i < t->strct->fields.count; i++)
                m |= float_words(t->strct->fields[i].type, at + t->strct->fields[i].offset);
            return m;
        }
        case TYPE_ARRAY:
        {
            uint64_t m = 0;
            int es = type_size(t->inner);
            for (int i = 0; i < t->array_size && at + i * es < 512; i++)
                m |= float_words(t->inner, at + i * es);
            return m;
        }
        default: return 0;
    }
}

static local_t * add_local(genfn_t & g, const char * name, type_t * type, src_pos_t pos,
                           bool hidden = false)
{
    for (int i = 0; i < g.scope->locals.count; i++)
        if (str_eq(g.scope->locals[i].name, name))
            error_at(pos, "redefinition of '%s'", name);
    for (source_file_t * f = hidden ? 0 : pos.file; f; f = f->parent) // a submodule block: its parent's too
      for (int i = 0; i < f->imports.count; i++)
        if (str_eq(f->imports[i].a, name))
            error_at(pos, "'%s' names a module imported in this file: pick another name, "
                          "or import it as something else (import \"...\" as m)", name);
    if (!hidden) g.scope_version++; // names resolve differently from here on
    int size  = type_size(type) < 8 ? 8 : type_size(type);
    size = (size + 7) & ~7;
    g.frame_size += size;
    local_t local = { name, type, -g.frame_size };
    ir_slot_t slot = { -g.frame_size, size, float_words(type, 0) };
    push(g.out->slots, slot);
    push(g.scope->locals, local);
    return &g.scope->locals[g.scope->locals.count - 1];
}

static int alloc_temp(genfn_t & g, int size, uint64_t float_mask = 0)
{
    size = (size + 7) & ~7;
    g.frame_size += size;
    ir_slot_t slot = { -g.frame_size, size, float_mask };
    push(g.out->slots, slot);
    return -g.frame_size;
}

// a temporary holding a value of type t
static int alloc_temp_of(genfn_t & g, type_t * t) { return alloc_temp(g, type_size(t), float_words(t, 0)); }

// store the value on the stack into the address on the stack (value below
// addr); pushes the stored value back. structs and arrays are copied.
static void emit_store(genfn_t & g, type_t * t)
{
    if (t->kind == TYPE_STRUCT || t->kind == TYPE_ARRAY) emit(g, IR_COPY, type_size(t));
    else if (t->kind == TYPE_FUNC) emit(g, IR_STORE, 8);
    else emit(g, IR_STORE, type_size(t), t->kind == TYPE_FLOAT32 ? LD_F32 : 0);
}

// pop the word on the stack into the local slot `off`
static void emit_set_local(genfn_t & g, int off)
{
    emit(g, IR_LOCAL_ADDR, off);
    emit(g, IR_STORE, 8);
    emit(g, IR_POP);
}

static void emit_get_local(genfn_t & g, int off, bool is_float = false)
{
    emit(g, IR_LOCAL_ADDR, off);
    emit(g, IR_LOAD, 8, is_float);
}

// ---- re-emittable addresses -------------------------------------------------

// an address that can be emitted any number of times without side effects:
// a local slot or global (plus a constant offset), or the pointer held in a
// local slot (indirect) plus an offset.
struct addr_t
{
    ir_op_t op;       // IR_LOCAL_ADDR or IR_GLOBAL_ADDR
    int64_t a;        // its operand
    bool    indirect; // load the pointer stored there first
    int64_t offset;   // then add this
};

static void emit_addr(genfn_t & g, addr_t t)
{
    if (!t.indirect) { emit(g, t.op, t.a + t.offset); return; }
    emit(g, t.op, t.a);
    emit(g, IR_LOAD, 8);
    if (t.offset) { emit(g, IR_PUSH_INT, t.offset); emit(g, IR_ADD); }
}

// ---- modules: which declaration a bare name means ----------------------------
// code in a module sees its own names first ("geometry.dist"), then the names
// it took with `from ... import`, then the global ones (std, the main file).

static source_file_t * g_ctx; // the file whose code is being compiled

template<typename F> static auto in_scope(const char * name, F find) -> decltype(find(name))
{
    for (source_file_t * f = g_ctx; f && !strchr(name, '.'); f = f->parent) // a submodule block, then its parent
    {
        char buf[256];
        if (f->module && snprintf(buf, sizeof(buf), "%s.%s", f->module, name) < (int)sizeof(buf))
            if (auto r = find(buf)) return r;
        for (int i = 0; i < f->froms.count; i++)
            if (str_eq(f->froms[i].a, name))
                if (auto r = find(f->froms[i].b)) return r;
    }
    return find(name);
}

// the dot ending a qualified name's module ("geo.shapes.box_t<a.b>": the
// second one), 0 for a bare name
static const char * module_dot(const char * n)
{
    const char * end = strchr(n, '<'), * dot = 0;
    for (const char * c = n; *c && c != end; c++) if (*c == '.') dot = c;
    return dot;
}

// "geometry.circle" -> "circle" (a union member is matched by either)
static const char * bare_name(const char * n)
{
    const char * dot = module_dot(n);
    return dot ? dot + 1 : n;
}

struct ctx_scope_t // compile with `file`'s names until the end of this scope
{
    source_file_t * saved;
    ctx_scope_t(source_file_t * file) : saved(g_ctx) { if (file) g_ctx = file; }
    ~ctx_scope_t() { g_ctx = saved; }
};

// the overload chains `name` can mean here: every visible one (a module's
// own print() overloads std's rather than hiding it). `ufcs` adds the chain
// in the module that declares the object's struct: p.norm() finds geometry.norm.
static int func_heads(sema_t & sema, const char * name, int heads[4], type_t * ufcs = 0)
{
    int n = 0;
    auto add = [&](const char * q) {
        int * h = strmap_find(sema.func_by_name, q);
        for (int k = 0; h && k < n; k++) if (heads[k] == *h) h = 0;
        if (h && n < 4) heads[n++] = *h;
    };
    for (source_file_t * f = g_ctx; f && !strchr(name, '.'); f = f->parent)
    {
        if (f->module) add(str_format("%s.%s", f->module, name));
        for (int i = 0; i < f->froms.count; i++)
            if (str_eq(f->froms[i].a, name)) add(f->froms[i].b);
    }
    add(name);
    while (ufcs && (ufcs->kind == TYPE_REF || ufcs->kind == TYPE_PTR)) ufcs = ufcs->inner;
    if (ufcs && ufcs->kind == TYPE_STRUCT && !strchr(name, '.'))
    {
        const char * sn = ufcs->strct->name;
        const char * dot = module_dot(sn);
        if (dot) add(str_format("%.*s.%s", (int)(dot - sn), sn, name));
    }
    return n;
}

// " (did you mean geometry.dist? ...)" when only a module declares `name`
static const char * module_hint(sema_t & sema, const char * name)
{
    strmap_t * maps[] = { &sema.func_by_name, &sema.struct_src_by_name, &sema.global_by_name,
                          &sema.constant_by_name, &sema.variant_by_name };
    int n = (int)strlen(name);
    for (strmap_t * m : maps)
        for (int i = 0; i < m->cap; i++)
        {
            const char * k = m->keys[i];
            int kn = k ? (int)strlen(k) : 0;
            if (kn > n + 1 && k[kn - n - 1] == '.' && str_eq(k + kn - n, name) && !is_private_name(name))
                return str_format(" (did you mean %s? import its module, then write it that way)", k);
        }
    return "";
}

static bool has_func(sema_t & sema, const char * name)
{
    int heads[4];
    return func_heads(sema, name, heads) > 0;
}

static global_var_t * find_global(sema_t & sema, const char * name)
{
    int * i = in_scope(name, [&](const char * n) { return strmap_find(sema.global_by_name, n); });
    return i ? &sema.globals[*i] : 0;
}

static void add_global(sema_t & sema, global_var_t gv)
{
    strmap_put(sema.global_by_name, gv.name, sema.globals.count);
    push(sema.globals, gv);
}

// the declared type of variable `name` (references stay references), or null
static type_t * var_type(genfn_t & g, const char * name)
{
    if (local_t * l = find_local(g, name)) return l->type;
    global_var_t * gv = find_global(*g.sema, name);
    return gv ? gv->type : 0;
}

static constant_t * find_constant(sema_t & sema, const char * name)
{
    int * i = in_scope(name, [&](const char * n) { return strmap_find(sema.constant_by_name, n); });
    return i ? &sema.constants[*i] : 0;
}

static bool is_enum_name(sema_t & sema, const char * name)
{
    return in_scope(name, [&](const char * n) { return strmap_find(sema.enum_by_name, n); }) != 0;
}

// a string literal's offset in the data segment (each distinct one stored once)
static int intern_string(sema_t & sema, const char * s, int len)
{
    if ((sema.strings.count + 1) * 2 > sema.str_cap)
    {
        free(sema.str_slots);
        sema.str_cap   = sema.str_cap ? sema.str_cap * 2 : 256;
        sema.str_slots = (int *)calloc((size_t)sema.str_cap, sizeof(int));
        for (int k = 0; k < sema.strings.count; k++)
        {
            string_entry_t & e = sema.strings[k];
            int i = (int)(hash_bytes(sema.ir->data.data + e.offset, (size_t)e.len) & (uint64_t)(sema.str_cap - 1));
            while (sema.str_slots[i]) i = (i + 1) & (sema.str_cap - 1);
            sema.str_slots[i] = k + 1;
        }
    }
    int i = (int)(hash_bytes(s, (size_t)len) & (uint64_t)(sema.str_cap - 1));
    for (; sema.str_slots[i]; i = (i + 1) & (sema.str_cap - 1))
    {
        string_entry_t & e = sema.strings[sema.str_slots[i] - 1];
        if (e.len == len && memcmp(sema.ir->data.data + e.offset, s, (size_t)len) == 0)
            return e.offset;
    }
    int offset = sema.ir->data.len;
    sb_append(sema.ir->data, s, len);
    sb_append_char(sema.ir->data, 0);
    string_entry_t e = { offset, len };
    push(sema.strings, e);
    sema.str_slots[i] = sema.strings.count;
    return offset;
}

// ============================================================================
// type resolution (ast type nodes -> type_t, template aware)
// ============================================================================

static type_t * resolve_type(sema_t & sema, ast_node_t * node, list_t<binding_t> & bindings);

static ast_node_t * find_alias(sema_t & sema, const char * name)
{
    int * i = in_scope(name, [&](const char * n) { return strmap_find(sema.alias_by_name, n); });
    return i ? sema.aliases[*i] : 0;
}

static ast_node_t * find_struct_src(sema_t & sema, const char * name)
{
    int * i = in_scope(name, [&](const char * n) { return strmap_find(sema.struct_src_by_name, n); });
    return i ? sema.struct_srcs[*i] : 0;
}

static struct_info_t * find_struct_info(sema_t & sema, const char * mangled)
{
    int * i = strmap_find(sema.struct_by_name, mangled);
    return i ? sema.structs[*i] : 0;
}

static void add_struct_info(sema_t & sema, struct_info_t * info)
{
    strmap_put(sema.struct_by_name, info->name, sema.structs.count);
    push(sema.structs, info);
}

// bytes<N>: N raw bytes with value semantics. it rides on the struct
// machinery (copies, by-value params, struct returns) as a fieldless struct
// of size N, align 1, interned per N.
static type_t * type_bytes(sema_t & sema, int64_t n, src_pos_t pos)
{
    if (n <= 0 || n > (1 << 30)) error_at(pos, "bytes<%lld>: the size must be 1 or more", (long long)n);
    const char * name = str_format("bytes<%lld>", (long long)n);
    struct_info_t * info = find_struct_info(sema, name);
    if (!info)
    {
        info = allocate<struct_info_t>(g_arena);
        info->name     = name;
        info->size     = (int)n;
        info->align    = 1;
        info->complete = true;
        info->bytes_n  = (int)n;
        add_struct_info(sema, info);
    }
    return type_struct(info);
}

static bool is_bytes(type_t * t) { return t->kind == TYPE_STRUCT && t->strct->bytes_n > 0; }
static bool is_union(type_t * t) { return t->kind == TYPE_STRUCT && t->strct->is_union; }

// the built in vector types (g_simd): 16 bytes of lanes, operated on with sse
// (simd.hpp). they ride on the struct machinery like bytes<N>; up to 4 lanes
// are also fields x y z w
static type_t * type_simd(sema_t & sema, const char * name)
{
    for (const simd_info_t & v : g_simd)
    {
        if (!str_eq(v.name, name)) continue;
        struct_info_t * info = find_struct_info(sema, name);
        if (!info)
        {
            info = allocate<struct_info_t>(g_arena);
            info->name      = v.name;
            info->size      = 16;
            info->align     = 16;
            info->complete  = true;
            info->simd_n    = v.n;
            info->simd_lane = v.lane;
            info->drop      = 1;
            static const char * xyzw[] = { "x", "y", "z", "w" };
            int ls = 16 / v.n;
            for (int i = 0; i < v.n && v.n <= 4; i++) push(info->fields, field_info_t{ xyzw[i], type_prim(v.lane), i * ls });
            add_struct_info(sema, info);
        }
        return type_struct(info);
    }
    return 0;
}

static bool is_simd(type_t * t) { return t && t->kind == TYPE_STRUCT && t->strct->simd_n > 0; }

// "<open>A, B<close>": names template instances and tuples
static const char * type_list_name(const char * open, list_t<type_t*> & ts, const char * close)
{
    sb_t sb = {};
    sb_append(sb, open);
    for (int i = 0; i < ts.count; i++)
        sb_printf(sb, "%s%s", i ? ", " : "", type_to_string(ts[i]));
    sb_append(sb, close);
    return sb_finish(sb);
}

// lay out the (typed) fields in order, c style: each at its alignment
static void layout_fields(struct_info_t * info)
{
    int offset = 0, align = 1;
    for (int i = 0; i < info->fields.count; i++)
    {
        field_info_t & f = info->fields[i];
        int fa = type_align(f.type);
        offset = (offset + fa - 1) & ~(fa - 1);
        f.offset = offset;
        offset += type_size(f.type);
        if (fa > align) align = fa;
    }
    info->size     = (offset + align - 1) & ~(align - 1);
    if (info->size == 0) info->size = 1;
    info->align    = align;
    info->complete = true;
}

// instantiate (or fetch) a struct: `node` is its AST_STRUCT, `args` bind its
// template parameters (empty for plain structs).
static struct_info_t * instantiate_struct(sema_t & sema, ast_node_t * node,
                                          list_t<type_t*> & args, src_pos_t pos)
{
    if (node->template_params.count != args.count)
        error_at(pos, "struct '%s' expects %d template argument(s), got %d",
                 node->name, node->template_params.count, args.count);

    const char * mangled = args.count ? type_list_name(str_format("%s<", node->name), args, ">") : node->name;

    struct_info_t * info = find_struct_info(sema, mangled);
    if (info)
    {
        if (!info->complete && !sema.behind_ptr)
            error_at(pos, "struct '%s' contains itself by value (use a pointer)", mangled);
        return info;
    }

    info = allocate<struct_info_t>(g_arena);
    info->name       = mangled;
    info->templ_name = node->name;
    info->templ_args = args;
    add_struct_info(sema, info); // register before fields: self pointers are fine
    int behind = sema.behind_ptr; // its own fields are checked from scratch
    sema.behind_ptr = 0;

    list_t<binding_t> bindings = {};
    for (int i = 0; i < node->template_params.count; i++)
    {
        binding_t b = { node->template_params[i], args[i] };
        push(bindings, b);
    }

    if (node->op && str_eq(node->op, "union")) // the 8 byte tag, then each variant's fields (overlapping)
    {
        int size = 8, align = 8;
        for (int v = 0; v < node->children.count; v++)
        {
            ast_node_t * params = node->children[v]->children[0];
            struct_info_t lay = {};
            for (int i = 0; i < params->children.count; i++)
            {
                field_info_t f = { params->children[i]->name, resolve_type(sema, params->children[i]->children[0], bindings), 0 };
                if (type_size(f.type) == 0) error_at(params->children[i]->pos, "'%s' has incomplete type", f.name);
                push(lay.fields, f);
            }
            if (lay.fields.count) layout_fields(&lay);
            for (int i = 0; i < lay.fields.count; i++) lay.fields[i].offset += 8;
            variant_info_t var = { node->children[v]->name, lay.fields };
            push(info->variants, var);
            if (lay.fields.count && 8 + lay.size > size) size = 8 + lay.size;
            if (lay.align > align) align = lay.align;
        }
        info->is_union = true;
        info->size     = (size + align - 1) & ~(align - 1);
        info->align    = align;
        info->complete = true;
        sema.behind_ptr = behind;
        return info;
    }

    for (int i = 0; i < node->children.count; i++)
    {
        ast_node_t * field = node->children[i];
        field_info_t f = {};
        f.name = field->name;
        f.type = resolve_type(sema, field->children[0], bindings);
        if (type_size(f.type) == 0) error_at(field->pos, "field '%s' has incomplete type", f.name);
        push(info->fields, f);
    }
    layout_fields(info);
    sema.behind_ptr = behind;
    return info;
}

static field_info_t * find_field(struct_info_t * info, const char * name)
{
    for (int i = 0; i < info->fields.count; i++)
        if (str_eq(info->fields[i].name, name)) return &info->fields[i];
    return 0;
}

// multiple return values are lowered to an anonymous struct "(int, int)" with
// fields _0, _1, ... - after that the whole struct machinery just works.
static type_t * tuple_type(sema_t & sema, list_t<type_t*> & types)
{
    const char * name = type_list_name("(", types, ")");
    struct_info_t * info = find_struct_info(sema, name);
    if (!info)
    {
        info = allocate<struct_info_t>(g_arena);
        info->name = name;
        for (int i = 0; i < types.count; i++)
        {
            field_info_t f = {};
            f.name = str_format("_%d", i);
            f.type = types[i];
            push(info->fields, f);
        }
        layout_fields(info);
        add_struct_info(sema, info);
    }
    return type_struct(info);
}

static bool is_tuple(type_t * t)
{
    return t->kind == TYPE_STRUCT && t->strct->name[0] == '(';
}

static type_t * resolve_type(sema_t & sema, ast_node_t * node, list_t<binding_t> & bindings)
{
    switch (node->kind)
    {
        case AST_TYPE_TUPLE:
        {
            list_t<type_t*> types = {};
            for (int i = 0; i < node->children.count; i++)
                push(types, resolve_type(sema, node->children[i], bindings));
            type_t * t = tuple_type(sema, types);
            free(types.items);
            return t;
        }
        case AST_TYPE_CONST: return type_const(resolve_type(sema, node->children[0], bindings));
        case AST_TYPE_BYTES:
        {
            int64_t n = node->int_val;
            if (node->name && node->name[0])
            {
                ctx_scope_t ctx(node->pos.file);
                constant_t * c = find_constant(sema, node->name);
                if (!c) error_at(node->pos, "bytes<%s>: '%s' is not a constant", node->name, node->name);
                n = c->value;
            }
            return type_bytes(sema, n, node->pos);
        }
        case AST_TYPE_PTR:
        {
            sema.behind_ptr++;
            type_t * t = resolve_type(sema, node->children[0], bindings);
            sema.behind_ptr--;
            return type_ptr(t);
        }
        case AST_TYPE_REF:   return type_ref(resolve_type(sema, node->children[0], bindings));
        case AST_TYPE_ARRAY:
        {
            int64_t n = node->int_val;
            if (node->name && node->name[0]) // int a[N]: a named constant
            {
                ctx_scope_t ctx(node->pos.file); // N as the declaring module sees it
                constant_t * c = find_constant(sema, node->name);
                if (!c) error_at(node->pos, "array size '%s' is not a constant", node->name);
                if (c->value <= 0) error_at(node->pos, "array size '%s' is %lld", node->name, (long long)c->value);
                n = c->value;
            }
            return type_array(resolve_type(sema, node->children[0], bindings), (int)n);
        }
        case AST_TYPE_FUNC:
        {
            type_t * t = allocate<type_t>(g_arena);
            t->kind  = TYPE_FUNC;
            t->c_abi = node->op && str_eq(node->op, "extern");
            t->inner = resolve_type(sema, node->children[0], bindings);
            for (int i = 1; i < node->children.count; i++)
                push(t->params, resolve_type(sema, node->children[i], bindings));
            return t;
        }
        case AST_TYPE_NAME:
        {
            ctx_scope_t ctx(node->pos.file); // a module's types name its own structs
            const char * n = node->name;
            if (node->children.count == 0)
            {
                if (const prim_info_t * p = prim_named(n)) return type_prim(p->kind);
                for (int i = 0; i < bindings.count; i++)
                    if (str_eq(bindings[i].name, n)) return bindings[i].type;
                if (is_enum_name(sema, n)) return type_prim(TYPE_INT); // enums alias int
            }
            if (ast_node_t * td = find_alias(sema, n)) // typedef: the very same type
            {
                if (node->children.count)
                    error_at(node->pos, "'%s' is a typedef: it takes no template arguments", n);
                if (td->int_val == 1) error_at(td->pos, "typedef '%s' refers to itself", n);
                td->int_val = 1; // resolving (catches typedef a b / typedef b a)
                list_t<binding_t> none = {};
                type_t * t = resolve_type(sema, td->children[0], none);
                td->int_val = 0;
                return t;
            }
            ast_node_t * src = find_struct_src(sema, n);
            if (!src && !node->children.count)
                if (type_t * v = type_simd(sema, n)) return v;
            if (!src) error_at(node->pos, "unknown type '%s'%s", n, module_hint(sema, n));
            list_t<type_t*> args = {};
            for (int i = 0; i < node->children.count; i++)
                push(args, resolve_type(sema, node->children[i], bindings));
            return type_struct(instantiate_struct(sema, src, args, node->pos));
        }
        default:
            error_at(node->pos, "expected a type");
            return 0;
    }
}

// ============================================================================
// function instances, overload resolution, template unification
// ============================================================================

static void gen_function(sema_t & sema, func_inst_t * inst); // fwd
static type_t * infer_return(sema_t & sema, func_inst_t * inst);

static bool bindings_equal(list_t<binding_t> & a, list_t<binding_t> & b)
{
    if (a.count != b.count) return false;
    for (int i = 0; i < a.count; i++)
        if (!str_eq(a[i].name, b[i].name) || !type_equal(a[i].type, b[i].type)
            || a[i].type->is_const != b[i].type->is_const) return false;
    return true;
}

static ast_node_t * func_params_node(ast_node_t * fn)
{
    return fn->children[fn->kind == AST_LAMBDA || fn->is_lambda ? 0 : 1];
}

static bool is_variadic(ast_node_t * fn)
{
    ast_node_t * params = func_params_node(fn);
    return params->children.count && str_eq(params->children[params->children.count - 1]->op, "...");
}

static ast_node_t * func_body_node(ast_node_t * fn)
{
    return fn->children[fn->kind == AST_LAMBDA || fn->is_lambda ? 1 : 2];
}

static bool needs_drop(sema_t & sema, type_t * t);
static func_inst_t * get_instance(sema_t & sema, ast_node_t * node, list_t<binding_t> bindings, src_pos_t pos)
{
    int * head = ptrmap_find(sema.inst_by_node, node);
    for (int i = head ? *head : -1; i >= 0; i = sema.inst_next[i])
        if (bindings_equal(sema.instances[i]->bindings, bindings))
            return sema.instances[i];

    func_inst_t * inst = allocate<func_inst_t>(g_arena);
    inst->node     = node;
    inst->bindings = bindings;

    bool lambda = node->kind == AST_LAMBDA || node->is_lambda;
    if (lambda)
    {
        inst->display = str_format("__lambda_%d", sema.lambda_count++);
        inst->ret     = 0; // inferred from the body
    }
    else
    {
        if (node->children[0]->kind != AST_NOP) // (a result is a fresh value: never const)
            inst->ret = unconst(resolve_type(sema, node->children[0], bindings));
        list_t<type_t*> ts = {};
        for (int i = 0; i < bindings.count; i++) push(ts, bindings[i].type);
        inst->display = ts.count ? type_list_name(str_format("%s<", node->name), ts, ">") : node->name;
        free(ts.items);
    }

    ast_node_t * params = func_params_node(node);
    bool saw_default = false;
    for (int i = 0; i < params->children.count; i++)
    {
        ast_node_t * param = params->children[i];
        if (str_eq(param->op, "...")) // the pack: one parameter per extra argument
        {
            if (lambda) error_at(param->pos, "lambdas can't take '...%s'", param->name);
            if (saw_default) error_at(param->pos, "a function with '...%s' can't have defaults", param->name);
            inst->pack_name  = param->name;
            inst->pack_first = inst->param_types.count;
            for (int b = 0; b < bindings.count; b++)
                if (str_eq(bindings[b].name, "..."))
                {
                    // a value with _on_destroy is lent, not given: print(v) leaves v alone
                    type_t * pt = bindings[b].type;
                    push(inst->param_types, pt->kind == TYPE_STRUCT && needs_drop(sema, pt) ? type_ref(pt) : pt);
                    push(inst->param_names, (const char*)str_format("%s#%d", param->name, inst->pack_count++));
                }
            continue;
        }
        type_t * t = resolve_type(sema, param->children[0], bindings);
        if (t->kind == TYPE_ARRAY) t = type_ptr(t->inner); // arrays decay
        if (param->children.count > 1) // has a default value
        {
            saw_default = true;
            if (t->kind == TYPE_REF)
                error_at(param->pos, "reference parameter '%s' cannot have a default", param->name);
        }
        else if (saw_default)
            error_at(param->pos, "parameter '%s' needs a default (defaults must be trailing)", param->name);
        push(inst->param_types, t);
        push(inst->param_names, param->name);
    }

    if (!lambda && !inst->ret) // `square(int x) => x * x`: the result's type comes from the body
    {
        for (int i = 0; i < sema.inferring.count; i++)
            if (sema.inferring[i] == node)
                error_at(pos, "'%s' calls itself, so its result type can't be inferred: write it", node->name);
        push(sema.inferring, node);
        inst->ret = unconst(infer_return(sema, inst));
        sema.inferring.count--;
    }
    inst->has_sret = inst->ret && inst->ret->kind == TYPE_STRUCT;

    ir_func_t * f = allocate<ir_func_t>(g_arena);
    f->name      = inst->display;
    f->arg_words = inst->param_types.count + (inst->has_sret ? 1 : 0);
    inst->index  = sema.ir->funcs.count;
    push(sema.ir->funcs, f);

    int * first = ptrmap_find(sema.inst_by_node, node); // (newest first: order does not matter)
    push(sema.inst_next, first ? *first : -1);
    ptrmap_put(sema.inst_by_node, node, sema.instances.count);
    push(sema.instances, inst);
    push(sema.queue, inst);
    return inst;
}

// try to make `param_ast` (a template function's parameter type) match the
// concrete `arg` type, filling in bindings for the template parameters.
static bool unify_type(sema_t & sema, ast_node_t * param_ast, type_t * arg,
                       list_t<const char*> & tparams, list_t<binding_t> & bindings)
{
    switch (param_ast->kind)
    {
        case AST_TYPE_BYTES:
        {
            list_t<binding_t> none = {};
            return type_equal(resolve_type(sema, param_ast, none), arg);
        }
        case AST_TYPE_CONST: // const T against int or const int: T = int
            return unify_type(sema, param_ast->children[0], unconst(arg), tparams, bindings);
        case AST_TYPE_REF:
            return unify_type(sema, param_ast->children[0], arg, tparams, bindings);
        case AST_TYPE_PTR:
        {
            if (arg->kind == TYPE_PTR)   return unify_type(sema, param_ast->children[0], arg->inner, tparams, bindings);
            if (arg->kind == TYPE_ARRAY) return unify_type(sema, param_ast->children[0], arg->inner, tparams, bindings);
            return false;
        }
        case AST_TYPE_ARRAY:
            return arg->kind == TYPE_ARRAY
                && (param_ast->int_val == 0 || param_ast->int_val == arg->array_size)
                && unify_type(sema, param_ast->children[0], arg->inner, tparams, bindings);
        case AST_TYPE_FUNC:
        {
            if (arg->kind != TYPE_FUNC) return false;
            if (arg->c_abi != (param_ast->op && str_eq(param_ast->op, "extern"))) return false;
            if (arg->params.count != param_ast->children.count - 1) return false;
            if (!unify_type(sema, param_ast->children[0], arg->inner, tparams, bindings)) return false;
            for (int i = 0; i < arg->params.count; i++)
                if (!unify_type(sema, param_ast->children[i + 1], arg->params[i], tparams, bindings))
                    return false;
            return true;
        }
        case AST_TYPE_NAME:
        {
            // is it one of the function's template parameters?
            bool is_tparam = false;
            for (int i = 0; i < tparams.count; i++)
                if (str_eq(tparams[i], param_ast->name)) { is_tparam = true; break; }

            if (is_tparam)
            {
                if (param_ast->children.count) return false; // T<...> is meaningless
                for (int i = 0; i < bindings.count; i++)
                    if (str_eq(bindings[i].name, param_ast->name))
                        return type_equal(bindings[i].type, arg);
                binding_t b = { param_ast->name, arg };
                push(bindings, b);
                return true;
            }

            if (param_ast->children.count) // e.g. vec_t<T> against vec_t<int>
            {
                if (arg->kind != TYPE_STRUCT || !arg->strct->templ_name) return false;
                ctx_scope_t ctx(param_ast->pos.file); // `box<T>` in module m is m.box
                ast_node_t * src = find_struct_src(sema, param_ast->name);
                if (!str_eq(arg->strct->templ_name, src ? src->name : param_ast->name)) return false;
                if (arg->strct->templ_args.count != param_ast->children.count) return false;
                for (int i = 0; i < param_ast->children.count; i++)
                {
                    // template args unify structurally: wrap concrete arg types
                    ast_node_t * sub = param_ast->children[i];
                    if (!unify_type(sema, sub, arg->strct->templ_args[i], tparams, bindings))
                        return false;
                }
                return true;
            }

            // a concrete type name: resolve and compare
            list_t<binding_t> none = {};
            if (const prim_info_t * p = prim_named(param_ast->name)) return arg->kind == p->kind;
            if (!find_struct_src(sema, param_ast->name) && !find_alias(sema, param_ast->name)) return false;
            return type_equal(resolve_type(sema, param_ast, none), arg);
        }
        default: return false;
    }
}

// how expensive is passing `from` where `to` is expected? -1 = impossible.
// `ufcs_obj` marks the object argument of a `x.f()` / `p->f()` call, which may
// implicitly move between T* and T&/T.
// the type of a `{...}` argument: it fits any struct parameter, and becomes one there
static type_t * init_list_type()
{
    static struct_info_t info;
    static type_t t;
    if (!t.strct) { info.name = "{...}"; info.complete = true; t.kind = TYPE_STRUCT; t.strct = &info; }
    return &t;
}

// std's RESULT<T> / OPTION<T> (any T)
static bool is_wrapper(type_t * t)
{
    if (t->kind == TYPE_REF) t = t->inner;
    if (t->kind != TYPE_STRUCT || !t->strct->is_union || !t->strct->templ_name) return false;
    return str_eq(t->strct->templ_name, "RESULT") || str_eq(t->strct->templ_name, "OPTION");
}

// the T of a RESULT<T> / OPTION<T> that is used as a plain T where one is
// wanted (an ERR / NONE stops the program), or 0. not arrays
static type_t * wrapped_value(type_t * t)
{
    if (!is_wrapper(t)) return 0;
    if (t->kind == TYPE_REF) t = t->inner;
    type_t * v = t->strct->variants[0].fields[0].type;
    return v->kind == TYPE_ARRAY ? 0 : v;
}

static int conv_cost(type_t * from, type_t * to, bool lvalue, bool ufcs_obj)
{
    if (type_t * v = wrapped_value(from)) // RESULT<int> -> int: unwrapped (an exact match wins)
        if (to->kind != TYPE_REF && !type_equal(from, to) && !is_wrapper(to))
        {
            int c = conv_cost(v, to, false, false);
            return c < 0 ? -1 : c + 20; // after any `...` overload: print(r) shows the error
        }
    if (from == init_list_type()) return to->kind == TYPE_STRUCT ? 1 : -1;
    if (to->kind == TYPE_REF)
    {
        // binding a reference: const may be added (cost 1), never dropped
        type_t * obj = 0;
        if (type_equal(from, to->inner) && (lvalue || from->kind == TYPE_STRUCT)) obj = from;
        else if (ufcs_obj && from->kind == TYPE_PTR && type_equal(from->inner, to->inner)) obj = from->inner;
        if (!obj) return -1;
        if (obj->is_const && !to->inner->is_const) return -1;
        return obj->is_const == to->inner->is_const ? 0 : 1;
    }
    // a pointer must not lose the const of what it points to
    if (to->kind == TYPE_PTR && (from->kind == TYPE_PTR || from->kind == TYPE_ARRAY)
        && pointee_const(from) && !to->inner->is_const)
        return -1;
    if (type_equal(from, to)) return 0;
    if (is_bytes(from) && to->kind == TYPE_PTR) // bytes<N> -> char* / void*: a view of its bytes
    {
        type_t * pt = unconst(to->inner);
        if (pt->kind != TYPE_CHAR && pt->kind != TYPE_BYTE && pt->kind != TYPE_VOID) return -1;
        return from->is_const && !to->inner->is_const ? -1 : 1;
    }
    if (from->kind == TYPE_PTR && to->kind == TYPE_PTR && to->inner->is_const
        && type_equal(from->inner, to->inner)) return 1; // T* -> const T*
    if (to->kind == TYPE_STRUCT)
    {
        if (ufcs_obj && from->kind == TYPE_PTR && type_equal(from->inner, to)) return 1; // a copy: const is fine
        return -1;
    }
    if (is_int_family(from) && is_int_family(to))
    {
        // a sized int promotes to int, as in C: f(int) beats f(uint) / f(char) for an int32
        bool sized = is_sized_int(from) || is_sized_int(to);
        return sized && to->kind != TYPE_INT ? 2 : 1;
    }
    if (is_int_family(from) && is_float_type(to)) return 2;
    if (from->kind == TYPE_FLOAT32 && to->kind == TYPE_FLOAT) return 1; // widening: exact
    if (from->kind == TYPE_FLOAT && to->kind == TYPE_FLOAT32) return 2; // rounds, as in C
    if (from->kind == TYPE_ARRAY && to->kind == TYPE_PTR
        && (type_equal(from->inner, to->inner) || unconst(to->inner)->kind == TYPE_VOID)) return 1;
    if (from->kind == TYPE_PTR && to->kind == TYPE_PTR)
    {
        if (unconst(from->inner)->kind == TYPE_VOID || unconst(to->inner)->kind == TYPE_VOID) return 1;
        return 2; // c style laxness
    }
    if (from->kind == TYPE_FUNC && to->kind == TYPE_PTR && to->inner->kind == TYPE_VOID) return 1;
    // a .cp function where C expects one: a callback (a function itself, made
    // callable from C at the call; checked there, see gen_c_entry)
    if (from->kind == TYPE_FUNC && to->kind == TYPE_FUNC && !from->c_abi && to->c_abi
        && from->params.count == to->params.count) return 1;
    if (from->kind == TYPE_FUNC && to->kind == TYPE_FUNC && to->inner->kind == TYPE_VOID // its result is ignored
        && from->params.count == to->params.count && from->c_abi == to->c_abi)
    {
        for (int i = 0; i < from->params.count; i++) if (!type_equal(from->params[i], to->params[i])) return -1;
        return 1;
    }
    return -1;
}

struct candidate_t
{
    ast_node_t *      node;
    list_t<binding_t> bindings;
    int               cost;
};

// which argument fills each parameter: positional ones in order, named ones
// (names[a] != 0) by name, the rest must have defaults. slot[k] is the
// argument index for parameter k, or -1. returns 0, or why the call can't fit.
static const char * map_args(ast_node_t * params, list_t<const char*> * names, int nargs, int * slot)
{
    int n = params->children.count;
    for (int k = 0; k < n; k++) slot[k] = -1;
    for (int a = 0; a < nargs; a++)
    {
        const char * nm = names ? (*names)[a] : 0;
        int k = a;
        if (nm)
        {
            for (k = 0; k < n && !str_eq(params->children[k]->name, nm); k++) {}
            if (k == n) return str_format("no parameter named '%s'", nm);
        }
        else if (k >= n) return str_format("takes at most %d argument(s), got %d", n, nargs);
        if (slot[k] >= 0) return str_format("parameter '%s' is given twice", params->children[k]->name);
        slot[k] = a;
    }
    for (int k = 0; k < n; k++)
        if (slot[k] < 0 && params->children[k]->children.count < 2)
            return str_format("missing argument for parameter '%s'", params->children[k]->name);
    return 0;
}

// is `pt` exactly one of fn's template parameters (a bare `T`)? its index, else -1
static int tparam_index(ast_node_t * fn, ast_node_t * pt)
{
    if (pt->kind != AST_TYPE_NAME || pt->children.count) return -1;
    for (int t = 0; t < fn->template_params.count; t++)
        if (str_eq(pt->name, fn->template_params[t])) return t;
    return -1;
}
// does the parameter type name any of fn's template parameters?
static bool mentions_tparam(ast_node_t * fn, ast_node_t * pt)
{
    if (!pt) return false;
    if (pt->kind == AST_TYPE_NAME && pt->name)
        for (int t = 0; t < fn->template_params.count; t++)
            if (str_eq(pt->name, fn->template_params[t])) return true;
    for (int i = 0; i < pt->children.count; i++)
        if (mentions_tparam(fn, pt->children[i])) return true;
    return false;
}

// does fn fit? parameter k < n takes argument slot[k] (-1: its default).
// adds the conversion costs and template bindings to cand.
static bool fit_params(sema_t & sema, ast_node_t * fn, int n, int * slot, list_t<type_t*> & arg_types,
                       list_t<bool> & arg_lvalue, bool ufcs_obj, candidate_t & cand)
{
    ast_node_t * params = func_params_node(fn);
    bool templ = fn->template_params.count > 0;
    // a template's bare `T` parameters wait until the others have bound T:
    // `vec_t<T> + T` then takes `v + 2` with T = float (2 converts).
    // bare Ts bound only by each other stay exact (max(1, 2.5) is an error).
    int bound0 = 0; // bindings made by the non-bare parameters
    for (int pass = 0; pass < (templ ? 2 : 1); pass++, bound0 = cand.bindings.count)
    for (int k = 0; k < n; k++)
    {
        int a = slot[k];
        if (a < 0) continue;
        ast_node_t * pt = params->children[k]->children[0];
        bool ufcs = ufcs_obj && a == 0;
        int bare = templ ? tparam_index(fn, pt) : -1;
        if (templ && (bare >= 0) != (pass == 1)) continue;
        if (bare >= 0 && !ufcs)
        {
            type_t * bound = 0;
            for (int i = 0; i < bound0; i++)
                if (str_eq(cand.bindings[i].name, pt->name)) bound = cand.bindings[i].type;
            type_t * at = unconst(arg_types[a]->kind == TYPE_REF ? arg_types[a]->inner : arg_types[a]);
            if (bound && is_number(bound) && is_number(at))
            {
                int c = conv_cost(at, bound, arg_lvalue[a], false);
                if (c < 0) return false;
                cand.cost += c;
                continue;
            }
        }
        if (!templ || !mentions_tparam(fn, pt))
        {
            type_t * t = resolve_type(sema, pt, cand.bindings);
            if (t->kind == TYPE_ARRAY) t = type_ptr(t->inner);
            int c = conv_cost(arg_types[a], t, arg_lvalue[a], ufcs);
            if (c < 0) return false;
            cand.cost += c;
            continue;
        }
        type_t * arg = arg_types[a];
        if (arg == init_list_type()) return false; // nothing to infer a T from
        if (arg->kind == TYPE_REF) arg = arg->inner;
        // ufcs object: `s.push(x)` hands a stack_t<int>* to a `stack_t<T> &`
        // parameter - unify against the pointee.
        // a by-value struct parameter (`view<T> d`) takes a copy of the pointee too.
        bool param_is_t = false;
        for (int t = 0; t < fn->template_params.count; t++)
            if (pt->kind == AST_TYPE_NAME && str_eq(pt->name, fn->template_params[t])) param_is_t = true;
        if (ufcs && arg->kind == TYPE_PTR && arg->inner->kind == TYPE_STRUCT
            && (pt->kind == AST_TYPE_REF || (pt->kind == AST_TYPE_NAME && !param_is_t))) arg = arg->inner;
        else if (ufcs && arg->kind == TYPE_PTR && pt->kind == AST_TYPE_REF) arg = arg->inner;
        // a by-value T copies: a const argument still makes a plain T.
        // through T& / T* the constness stays part of T.
        if (pt->kind != AST_TYPE_REF) arg = unconst(arg);
        if (!unify_type(sema, pt, arg, fn->template_params, cand.bindings)) return false;
        if (pt->kind == AST_TYPE_REF && !arg_lvalue[a] && arg_types[a]->kind != TYPE_STRUCT && !ufcs)
            return false; // a T& still needs an lvalue
    }
    if (!templ) return true;
    cand.cost += 1; // prefer exact non-template matches
    return cand.bindings.count == fn->template_params.count;
}

// resolve `name(arg_types...)` over all declared functions. `names` holds
// each argument's name (0 when positional), or is null when none are named.
static bool resolve_overload(sema_t & sema, const char * name,
                             list_t<type_t*> & arg_types, list_t<bool> & arg_lvalue,
                             bool ufcs_obj, src_pos_t pos, bool required,
                             candidate_t * out, list_t<const char*> * names = 0)
{
    int seen = 0;              // functions with this name, for a precise error
    const char * why = 0;      // why the only one didn't fit
    candidate_t best = {};
    int best_key = 1 << 30;    // the cost, then the nearest scope breaks a tie
    int best_count = 0;

    int heads[4];
    int nh = func_heads(sema, name, heads, ufcs_obj && arg_types.count ? arg_types[0] : 0);
    for (int h = 0, i = nh ? heads[0] : -1; i >= 0; i = sema.func_next[i] >= 0 ? sema.func_next[i] : (++h < nh ? heads[h] : -1))
    {
        ast_node_t * fn = sema.func_srcs[i];
        int np = func_params_node(fn)->children.count;
        seen++;

        // variadic: the fixed parameters as usual, then every extra argument
        // joins the pack with its own type (bindings named "..."). a pack is
        // the last resort: any non-variadic overload that fits wins.
        bool variadic = is_variadic(fn);
        int nf = variadic ? np - 1 : np;
        if (variadic && names) { why = "named arguments can't be passed to a function with '...'"; continue; }
        if (variadic && arg_types.count < nf)
        {
            why = str_format("takes at least %d argument(s), got %d", nf, arg_types.count);
            continue;
        }
        int slot_buf[16];
        int * slot = np <= 16 ? slot_buf : (int*)malloc(sizeof(int) * (size_t)np);
        for (int k = 0; k < nf; k++) slot[k] = k;
        const char * miss = variadic ? 0 : map_args(func_params_node(fn), names, arg_types.count, slot);
        if (miss) why = miss;

        candidate_t cand = {};
        cand.node = fn;
        cand.cost = variadic ? 10 : 0;
        bool ok = !miss && fit_params(sema, fn, nf, slot, arg_types, arg_lvalue, ufcs_obj, cand);
        if (slot != slot_buf) free(slot);
        for (int a = nf; variadic && ok && a < arg_types.count; a++)
        {
            type_t * t = arg_types[a];
            if (t->kind == TYPE_REF) t = t->inner;
            if (t->kind == TYPE_VOID) ok = false;
            else if (t->kind == TYPE_ARRAY) t = type_ptr(pointee_const(t) ? type_const(t->inner) : t->inner);
            else t = unconst(t);
            binding_t b = { "...", t };
            push(cand.bindings, b);
        }
        if (!ok) continue;
        int key = cand.cost * 8 + h; // own module, from-imports, global, the object's module
        if (key < best_key) { best = cand; best_key = key; best_count = 1; }
        else if (key == best_key) best_count++;
    }

    if (best_count == 0)
    {
        if (!required) return false;
        if (seen == 1 && why) error_at(pos, "cannot call '%s': %s", name, why);
        sb_t sb = {};
        for (int i = 0; i < arg_types.count; i++)
        {
            sb_printf(sb, "%s", i ? ", " : "");
            if (names && (*names)[i]) sb_printf(sb, "%s = ", (*names)[i]);
            sb_printf(sb, "%s", type_to_string(arg_types[i]));
        }
        bool any_const = false;
        for (int i = 0; i < arg_types.count; i++)
            any_const |= arg_types[i]->is_const || pointee_const(arg_types[i]);
 error_at(pos, "no matching function '%s(%s)'%s%s", name, sb_finish(sb), seen ? "" : module_hint(sema, name),
                 any_const ? " (const data can't be passed to a T* or T& parameter that "
                             "isn't const: make the parameter const, or pass a copy)" : "");
    }
    if (best_count > 1)
        error_at(pos, "ambiguous call to '%s' (%d equally good overloads)", name, best_count);
    *out = best;
    return true;
}

// ---- can a pointer parameter outlive the call? ------------------------------
//
// an f-string passed straight to a parameter that only reads it is built on
// the stack and released when the call returns: print(f"...") never touches
// the heap and leaves nothing to free. a parameter *escapes* when the function
// may keep the pointer past its return: stores it in a global, a field or an
// array, returns it, captures it in a lambda, takes its address, casts it, or
// hands it to a function (or function value) that may keep it. local copies
// (let p = s; p++) are followed. anything the walk doesn't understand counts
// as escaping, and so does recursion back into a parameter being analyzed: a
// wrong answer costs one allocation, never a dangling pointer.

// 0: only reads it, 1: might keep it (or can't tell), 2: definitely keeps it
// (stores it somewhere lasting, or frees it)
static int param_keep_code(sema_t & sema, ast_node_t * fn, int k);
static bool param_escapes(sema_t & sema, ast_node_t * fn, int k) { return param_keep_code(sema, fn, k) != 0; }
static bool param_keeps(sema_t & sema, ast_node_t * fn, int k)   { return param_keep_code(sema, fn, k) == 2; }

static bool name_in(list_t<const char*> & l, const char * n)
{
    for (int i = 0; i < l.count; i++) if (str_eq(l[i], n)) return true;
    return false;
}

// may the function `name` keep the argument at position k (or named pname)?
// every overload that could take a pointer there must only read it. returns
// a keep code (see param_keep_code), the worst over the overloads.
static int callee_keeps(sema_t & sema, const char * name, int k, const char * pname)
{
    if (str_eq(name, "syscall") || str_eq(name, "__memcpy") || str_eq(name, "__memset")
        || str_eq(name, "__sb_hole")) return 0;
    if (str_eq(name, "free") || str_eq(name, "realloc")) return 2; // takes ownership
    int heads[4];
    int nh = func_heads(sema, name, heads);
    if (!nh) return 1;
    int worst = 0;
    for (int h = 0, i = heads[0]; i >= 0; i = sema.func_next[i] >= 0 ? sema.func_next[i] : (++h < nh ? heads[h] : -1))
    {
        ast_node_t * fn = sema.func_srcs[i];
        ast_node_t * params = func_params_node(fn);
        int pk = k;
        int np = params->children.count;
        if (pname)
        {
            pk = -1;
            for (int j = 0; j < np; j++)
                if (str_eq(params->children[j]->name, pname)) pk = j;
        }
        else if (is_variadic(fn) && pk >= np - 1) pk = np - 1;
        if (pk < 0 || pk >= np) continue;
        ast_node_t * t = params->children[pk]->children[0];
        if (t->kind == AST_TYPE_REF) { if (worst < 1) worst = 1; continue; }
        bool generic = (t->kind == AST_TYPE_NAME && name_in(fn->template_params, t->name))
                    || t->kind == AST_NOP; // a ...pack element: any type
        if (t->kind != AST_TYPE_PTR && t->kind != AST_TYPE_FUNC && !generic) continue; // can't hold a pointer
        int c = param_keep_code(sema, fn, pk);
        if (c > worst) worst = c;
    }
    return worst;
}

struct escape_t
{
    sema_t *            sema;
    list_t<const char*> aliases; // the parameter and locals that copied it
    list_t<const char*> locals;  // every local name in the function
    const char *        pack;    // analyzing a ...pack: its name
    bool                grew;
    int                 code;    // worst keep code seen so far
};

static int child_index(ast_node_t * p, ast_node_t * c)
{
    for (int i = 0; i < p->children.count; i++) if (p->children[i] == c) return i;
    return -1;
}

static void add_alias(escape_t & e, const char * name)
{
    if (!name_in(e.aliases, name)) { push(e.aliases, name); e.grew = true; }
}

static bool is_function_value(escape_t & e, const char * name)
{
    return name_in(e.locals, name) || find_global(*e.sema, name);
}

// path[at] holds the pointer (an alias, or arithmetic on one). what keep code does
// this use give (0 safe, 1 maybe, 2 stored)?
static int escape_use(escape_t & e, list_t<ast_node_t*> & path, int at)
{
    for (; at > 0; at--)
    {
        ast_node_t * cur = path[at], * p = path[at - 1];
        if (e.pack && cur->kind == AST_IDENT && str_eq(cur->name, e.pack)) // args.len / .values[i] / for-in
        {
            int qi = at - 1;
            if (p->kind == AST_MEMBER && str_eq(p->name, "len")) return 0;
            if (p->kind == AST_MEMBER && str_eq(p->name, "values"))
            {
                cur = p;
                if (--qi < 0) return 1;
                p = path[qi];
            }
            if (p->kind == AST_FOR_IN && child_index(p, cur) == 0) { add_alias(e, p->name); return 0; }
            if (p->kind == AST_INDEX && child_index(p, cur) == 0) { at = qi + 1; continue; } // the element
            return 1;
        }
        int idx = child_index(p, cur);
        switch (p->kind)
        {
            case AST_INDEX: case AST_POSTOP: case AST_EXPR_STMT: case AST_SIZEOF:
            case AST_FSTRING: case AST_IF: case AST_WHILE: case AST_FOR: case AST_SWITCH:
                return 0;                           // reads, conditions, a copy of the text
            case AST_UNOP:
                return str_eq(p->op, "&") ? 1 : 0;  // *s !s are reads; &s escapes
            case AST_BINOP:
                if (str_eq(p->op, "+") || str_eq(p->op, "-")) continue; // still the pointer
                return 0;                           // comparisons, && ||
            case AST_TERNARY:
                if (idx == 0) return 0;
                continue;                           // the result may be the pointer
            case AST_CAST: // (int *)(s + i) is still the pointer; (int)s is not followed
                if (p->children[0]->kind == AST_TYPE_PTR && idx == 1) continue;
                return 1;
            case AST_ASSIGN:
                if (idx == 0) return 0;             // p = ..., p += 1 move the copy
                if (str_eq(p->op, "=") && p->children[0]->kind == AST_IDENT
                    && name_in(e.locals, p->children[0]->name))
                { add_alias(e, p->children[0]->name); continue; }
                return 2;                           // stored somewhere lasting
            case AST_VAR:
                add_alias(e, p->name);              // let p = s
                return 0;
            case AST_ARROW:
                if (idx == 0 && at >= 2 && path[at - 2]->kind == AST_CALL
                    && child_index(path[at - 2], p) == 0)
                    return callee_keeps(*e.sema, p->name, 0, 0); // s->f(): ufcs
                return 0;                           // s->x reads through it
            case AST_MEMBER:
                if (idx == 0 && at >= 2 && path[at - 2]->kind == AST_CALL
                    && child_index(path[at - 2], p) == 0)
                    return callee_keeps(*e.sema, p->name, 0, 0); // s.f(): ufcs
                return 1;
            case AST_CALL:
            {
                if (idx == 0) return 0;             // calling a function value keeps nothing
                ast_node_t * callee = p->children[0];
                if (callee->kind == AST_IDENT && !is_function_value(e, callee->name))
                    return callee_keeps(*e.sema, callee->name, idx - 1, 0);
                if (callee->kind == AST_MEMBER || callee->kind == AST_ARROW)
                    return callee_keeps(*e.sema, callee->name, idx, 0);
                return 1;                           // a function value: unknown
            }
            case AST_NAMED_ARG:
            {
                if (at < 2) return 1;
                ast_node_t * callee = path[at - 2]->children[0];
                if (callee->kind == AST_IDENT && !is_function_value(e, callee->name))
                    return callee_keeps(*e.sema, callee->name, -1, p->name);
                if (callee->kind == AST_MEMBER || callee->kind == AST_ARROW)
                    return callee_keeps(*e.sema, callee->name, -1, p->name);
                return 1;
            }
            default:
                return 1;                           // return, init lists, ...
        }
    }
    return 1;
}

static void escape_walk(escape_t & e, ast_node_t * n, list_t<ast_node_t*> & path, bool in_lambda)
{
    if (!n || e.code == 2) return;
    push(path, n);
    if (n->kind == AST_IDENT && name_in(e.aliases, n->name))
    {
        int c = in_lambda ? 1 : escape_use(e, path, path.count - 1);
        if (c > e.code) e.code = c;
    }
    bool lam = in_lambda || n->kind == AST_LAMBDA || n->is_lambda;
    for (int i = 0; i < n->children.count && e.code < 2; i++)
        escape_walk(e, n->children[i], path, lam);
    path.count--;
}

static void collect_locals(ast_node_t * n, list_t<const char*> & out)
{
    if (!n) return;
    if (n->kind == AST_VAR || n->kind == AST_FOR_IN) push(out, n->name);
    if (n->kind == AST_LET_TUPLE)
        for (int i = 0; i < n->template_params.count; i++) push(out, n->template_params[i]);
    for (int i = 0; i < n->children.count; i++) collect_locals(n->children[i], out);
}

static int param_keep_code(sema_t & sema, ast_node_t * fn, int k)
{
    ast_node_t * params = func_params_node(fn);
    int np = params->children.count;
    if (is_variadic(fn) && k >= np - 1) k = np - 1; // in the pack
    ast_node_t * param = params->children[k];
    int * st = ptrmap_find(sema.escape_state, param);
    if (st) return *st == 1 ? 1 : *st - 2; // analyzing (recursion): can't tell
    ptrmap_put(sema.escape_state, param, 1);

    int esc = 1;
    if (fn->children.count > (fn->kind == AST_LAMBDA || fn->is_lambda ? 1 : 2)) // has a body
    {
        escape_t e = {};
        e.sema = &sema;
        for (int i = 0; i < params->children.count; i++) push(e.locals, params->children[i]->name);
        collect_locals(func_body_node(fn), e.locals);
        push(e.aliases, param->name);
        if (str_eq(param->op, "...")) e.pack = param->name;
        list_t<ast_node_t*> path = {};
        do { e.grew = false; path.count = 0; escape_walk(e, func_body_node(fn), path, false); }
        while (e.grew && e.code < 2);
        esc = e.code;
        free(path.items); free(e.aliases.items); free(e.locals.items);
    }
    ptrmap_put(sema.escape_state, param, esc + 2); // 2 reads, 3 maybe, 4 keeps
    return esc;
}

// ============================================================================
// generation helpers shared by expressions and statements
// ============================================================================

static type_t * gen_expr(genfn_t & g, ast_node_t * node);
static ast_node_t * synth_call(const char * name, src_pos_t pos, ast_node_t * a,
                               ast_node_t * b = 0, ast_node_t * c = 0);
static type_t * gen_expr_now(genfn_t & g, ast_node_t * node);
static type_t * gen_addr(genfn_t & g, ast_node_t * node);
static void     gen_stmt(genfn_t & g, ast_node_t * node);
static void     gen_defers(genfn_t & g, int base);
static void     gen_discarded(genfn_t & g, ast_node_t * expr);
static void     note_move(genfn_t & g, ast_node_t * src, type_t * t);
static void     gen_init_target(genfn_t & g, type_t * type, ast_node_t * init, src_pos_t pos, addr_t target);
static bool     has_exact_sb_overload(genfn_t & g, const char * name, type_t * sb,
                                      ast_node_t * v, type_t * extra);
static type_t * common_type(type_t * a, type_t * b);

// ---- type inference ---------------------------------------------------------
//
// the type of an expression is learned by generating it into a fragment of
// its own. the fragment is kept: when the expression is then generated for
// real - same scope, no name declared in between - the fragment is spliced
// in instead. so every expression is generated once, not once per enclosing
// expression that asks for its type (which was exponential in the nesting
// depth: `a + b + c + ...` or `f(g(h(...)))`). a fragment is spliced at most
// once; generating the same node again (a defer at several exits, a default
// argument at several calls) generates it afresh.

static void free_infer_cache(genfn_t & g)
{
    for (int i = 0; i < g.infer_cap; i++) free(g.infer[i].code.items);
    free(g.infer);
    g.infer = 0;
    g.infer_cap = g.infer_count = 0;
}

static infer_entry_t * infer_slot(genfn_t & g, ast_node_t * node, bool insert)
{
    if (insert && (g.infer_count + 1) * 2 > g.infer_cap)
    {
        infer_entry_t * old = g.infer;
        int old_cap = g.infer_cap;
        g.infer_cap = old_cap ? old_cap * 2 : 256;
        g.infer = (infer_entry_t *)calloc((size_t)g.infer_cap, sizeof(infer_entry_t));
        for (int i = 0; i < old_cap; i++)
        {
            if (!old[i].node) continue;
            int j = (int)(hash_ptr(old[i].node) & (uint64_t)(g.infer_cap - 1));
            while (g.infer[j].node) j = (j + 1) & (g.infer_cap - 1);
            g.infer[j] = old[i];
        }
        free(old);
    }
    if (!g.infer_cap) return 0;
    for (int i = (int)(hash_ptr(node) & (uint64_t)(g.infer_cap - 1)); ; i = (i + 1) & (g.infer_cap - 1))
    {
        infer_entry_t & e = g.infer[i];
        if (e.node == node) return &e;
        if (!e.node)
        {
            if (!insert) return 0;
            e.node = node;
            g.infer_count++;
            return &e;
        }
    }
}

static bool infer_current(genfn_t & g, infer_entry_t * e)
{
    return e && e->scope == g.scope && e->version == g.scope_version;
}

static type_t * infer_type(genfn_t & g, ast_node_t * node)
{
    // an f-string is always a char *. generating it just for that would cost
    // it a builder slot and fix it as a heap string before the call decides
    if (node->kind == AST_FSTRING) return type_ptr(type_prim(TYPE_CHAR));
    if (node->kind == AST_INIT_LIST) return init_list_type(); // takes the type it is given
    infer_entry_t * e = infer_slot(g, node, false);
    if (infer_current(g, e)) return e->type;

    list_t<ir_ins_t> saved = g.out->code;
    g.out->code = {};
    g.inferring++;
    type_t * t = gen_expr_now(g, node);
    g.inferring--;
    list_t<ir_ins_t> frag = g.out->code;
    g.out->code = saved;

    e = infer_slot(g, node, true); // (generation may have grown the table)
    free(e->code.items);
    e->scope   = g.scope;
    e->version = g.scope_version;
    e->type    = t;
    e->code    = frag;
    e->pending = true;
    return t;
}

// is `node` expected to be a C function here? (a function used as a callback)
static type_t * c_fn_expected(genfn_t & g, ast_node_t * node)
{
    if (node != g.expect_node || !g.expect_type) return 0;
    type_t * t = unconst(g.expect_type);
    return t->kind == TYPE_FUNC && t->c_abi ? t : 0;
}

static type_t * gen_expr(genfn_t & g, ast_node_t * node)
{
    ctx_scope_t ctx(node->pos.file);
    infer_entry_t * e = infer_slot(g, node, false);
    if (infer_current(g, e) && e->pending && !c_fn_expected(g, node)) // generated while inferring: splice it
                                                                     // (a callback is generated differently)
    {
        for (int i = 0; i < e->code.count; i++) push(g.out->code, e->code[i]);
        free(e->code.items);
        e->code    = {};
        e->pending = false;
        return e->type;
    }
    type_t * t = gen_expr_now(g, node);
    e = infer_slot(g, node, true); // remember the type: inferring it later is free
    free(e->code.items);
    e->code    = {};
    e->pending = false;
    e->scope   = g.scope;
    e->version = g.scope_version;
    e->type    = t;
    return t;
}

static bool is_lvalue_node(genfn_t & g, ast_node_t * node)
{
    switch (node->kind)
    {
        case AST_IDENT:  return find_local(g, node->name) || find_global(*g.sema, node->name);
        case AST_MEMBER: case AST_ARROW: case AST_INDEX: return true;
        case AST_UNOP:   return str_eq(node->op, "*");
        case AST_CALL:   infer_type(g, node); return node->ref_call; // f() returning T&
        default:         return false;
    }
}

static ast_node_t * synth_ident(const char * name, src_pos_t pos);
static ast_node_t * synth_op(ast_kind_t kind, const char * op, src_pos_t pos, ast_node_t * a, ast_node_t * b);

// would `name(a)` / `name(a, b)` resolve? (special functions: __len__, __iter__, ...)
static bool resolves(genfn_t & g, const char * name, ast_node_t * a, ast_node_t * b = 0)
{
    if (!has_func(*g.sema, name)) return false;
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, infer_type(g, a)); push(lv, is_lvalue_node(g, a));
    if (b) { push(ts, infer_type(g, b)); push(lv, is_lvalue_node(g, b)); }
    candidate_t cand;
    bool ok = resolve_overload(*g.sema, name, ts, lv, false, a->pos, false, &cand);
    free(ts.items); free(lv.items);
    return ok;
}

static bool is_struct_node(genfn_t & g, ast_node_t * n)
{
    type_t * t = infer_type(g, n);
    if (t->kind == TYPE_REF) t = t->inner;
    return unconst(t)->kind == TYPE_STRUCT;
}

// a struct as a truth value, python style: __bool__(x), else __len__(x) != 0.
// null when it has neither (or isn't a struct).
static ast_node_t * truth_of(genfn_t & g, ast_node_t * n)
{
    if (!is_struct_node(g, n)) return 0;
    if (resolves(g, "__bool__", n)) return synth_call("__bool__", n->pos, n);
    if (resolves(g, "__len__", n))
    {
        ast_node_t * zero = make_node(AST_INT_LIT, n->pos);
        return synth_op(AST_BINOP, "!=", n->pos, synth_call("__len__", n->pos, n), zero);
    }
    return 0;
}

// do `a && b`, `a || b`, `!a` (b null) mean truth tests? (no struct operand, or
// struct operands with __bool__ / __len__ and no operator&& / || / ! of their own)
static bool logical_plain(genfn_t & g, const char * op, ast_node_t * a, ast_node_t * b)
{
    bool sa = is_struct_node(g, a), sb = b && is_struct_node(g, b);
    if (!sa && !sb) return true;
    if (resolves(g, str_format("operator%s", op), a, b)) return false;
    return (!sa || truth_of(g, a)) && (!sb || truth_of(g, b));
}

// value is on the stack; make sure it is a clean 0/1 style truth value where
// needed (floats compare against 0.0, everything else tests raw bits).
static void gen_truthy(genfn_t & g, type_t * t)
{
    if (is_float_type(t))
    {
        emit(g, IR_PUSH_INT, 0); // bits of 0.0
        emit(g, IR_FNE);
    }
}

// jump to `label` when the truth of `node` is `when`, fall through otherwise.
// && || ! become jumps instead of a 0 / 1 value that is then tested again
// (same evaluation order, same short circuit).
static void gen_branch(genfn_t & g, ast_node_t * node, int label, bool when)
{
    if (node->kind == AST_BINOP && (str_eq(node->op, "&&") || str_eq(node->op, "||"))
        && logical_plain(g, node->op, node->children[0], node->children[1]))
    {
        bool is_and = str_eq(node->op, "&&");
        if (is_and != when) // either side alone decides the jump
        {
            gen_branch(g, node->children[0], label, when);
            gen_branch(g, node->children[1], label, when);
        }
        else                // both sides must agree
        {
            int skip = new_label(g);
            gen_branch(g, node->children[0], skip, !when);
            gen_branch(g, node->children[1], label, when);
            emit(g, IR_LABEL, skip);
        }
        return;
    }
    if (node->kind == AST_UNOP && str_eq(node->op, "!")
        && logical_plain(g, "!", node->children[0], 0))
    {
        gen_branch(g, node->children[0], label, !when);
        return;
    }
    if (ast_node_t * truth = truth_of(g, node)) node = truth; // if (v): __bool__ / __len__
    else if (is_simd(unconst(infer_type(g, node))))
        error_at(node->pos, "%s is lane by lane, not one truth value: test it with any(m) or all(m)", type_to_string(infer_type(g, node)));
    else if (is_struct_node(g, node))
        error_at(node->pos, "'%s' is not a truth value: give it bool __bool__(%s) or int __len__(%s)",
                 type_to_string(infer_type(g, node)), type_to_string(infer_type(g, node)), type_to_string(infer_type(g, node)));
    type_t * t = gen_expr(g, node);
    gen_truthy(g, t);
    emit(g, when ? IR_JNZ : IR_JZ, label);
}

// can every value of integer type `from` be held by `to` unchanged?
static bool int_range_fits(type_t * from, type_t * to)
{
    if (to->kind == TYPE_INT || to->kind == TYPE_UINT) return true; // int <-> uint: the same bits
    const prim_info_t * f = prim_info(from->kind), * t = prim_info(to->kind);
    int fb = from->kind == TYPE_BOOL ? 1 : f->size * 8, tb = t->size * 8;
    if (f->is_signed && !t->is_signed) return false;
    return f->is_signed == t->is_signed ? fb <= tb : fb < tb;
}

// convert the value on the stack from one type to another. numbers convert
// between any two numeric types (narrowing wraps, float -> int truncates);
// everything else legal (ptr <-> ptr, array -> ptr, ...) is the same bits.
// a .cp function value (a variable, a closure) can't become a C function
// pointer: C can only call a function known now (gen_c_entry turns those into
// C entries before this point is reached)
static void c_fn_value_check(type_t * from, type_t * to, src_pos_t pos)
{
    from = unconst(from); to = unconst(to);
    if (from->kind == TYPE_FUNC && to->kind == TYPE_FUNC && !from->c_abi && to->c_abi)
        error_at(pos, "C can only call a function named here (or a lambda written here that captures nothing), "
                      "not a .cp function value");
}

static void emit_conversion(genfn_t & g, type_t * from, type_t * to)
{
    from = unconst(from); to = unconst(to);
    if (type_equal(from, to) || !is_number(from) || !is_number(to)) return;
    if (is_float_type(to))
    {
        if (is_int_family(from)) emit(g, from->kind == TYPE_UINT ? IR_U2F : IR_I2F);
        if (to->kind == TYPE_FLOAT32 && from->kind != TYPE_FLOAT32) emit(g, IR_F32);
        return;
    }
    if (is_float_type(from)) { emit(g, IR_F2I); from = type_prim(TYPE_INT); }
    if (to->kind == TYPE_BOOL) { emit(g, IR_PUSH_INT, 0); emit(g, IR_NE); return; }
    if (int_range_fits(from, to)) return;
    const prim_info_t * t = prim_info(to->kind);
    if (t->is_signed) emit(g, IR_SEXT, t->size * 8);
    else { emit(g, IR_PUSH_INT, (int64_t)((1ull << (t->size * 8)) - 1)); emit(g, IR_AND); }
}

static bool emit_helper_call(genfn_t & g, const char * name, type_t ** ts, int n, src_pos_t pos, bool required);
static type_t * load_value(genfn_t & g, type_t * t);

// the address of std's RESULT / OPTION is on the stack: check it (an ERR or a
// NONE stops the program: "unhandled error: not found (at f.cp:12)") and
// load its value - what using one as a plain value means
static type_t * emit_unwrap(genfn_t & g, type_t * u, src_pos_t pos)
{
    if (u->kind == TYPE_REF) u = u->inner;
    const char * where = str_format("%s:%d", pos.file ? pos.file->path : "?", pos.line);
    type_t * ts[2] = { type_ptr(type_prim(TYPE_CHAR)), type_ptr(type_prim(TYPE_CHAR)) };
    emit(g, IR_PUSH_STR, intern_string(*g.sema, where, (int)strlen(where)));
    emit_helper_call(g, str_eq(u->strct->templ_name, "OPTION") ? "__unwrap_option" : "__unwrap_result", ts, 2, pos, true);
    field_info_t & f = u->strct->variants[0].fields[0];
    emit(g, IR_PUSH_INT, f.offset);
    emit(g, IR_ADD);
    return load_value(g, f.type);
}

// convert with legality check (used by assignments, returns, initializers)
static void convert_or_error(genfn_t & g, type_t * from, type_t * to, src_pos_t pos)
{
    if (wrapped_value(from) && !type_equal(from, to) && !is_wrapper(to)) from = emit_unwrap(g, from, pos);
    if (conv_cost(from, to, true, false) < 0)
        error_at(pos, "cannot convert '%s' to '%s'", type_to_string(from), type_to_string(to));
    c_fn_value_check(from, to, pos);
    emit_conversion(g, from, to);
}

// load the value at the address on the stack (structs stay as addresses)
static type_t * load_value(genfn_t & g, type_t * t)
{
    if (t->kind == TYPE_STRUCT || t->kind == TYPE_ARRAY) return t;
    if (t->kind == TYPE_FUNC) { emit(g, IR_LOAD, 8); return t; }
    emit(g, IR_LOAD, type_size(t), load_flags(t));
    return t;
}

// ---- calls ------------------------------------------------------------------

static ast_node_t * synth_ident(const char * name, src_pos_t pos)
{
    ast_node_t * n = make_node(AST_IDENT, pos);
    n->name = name;
    return n;
}

// `a op b` (or `op a` / a cast when kind says so), built for lowering
static ast_node_t * synth_op(ast_kind_t kind, const char * op, src_pos_t pos, ast_node_t * a, ast_node_t * b = 0)
{
    ast_node_t * n = make_node(kind, pos);
    n->op = op;
    add_child(n, a);
    if (b) add_child(n, b);
    return n;
}

// push the one word that passes `arg` as a parameter of type pt
// (`ufcs_first`: a UFCS object, a T* may feed a T& / T parameter)
static void emit_call_arg(genfn_t & g, type_t * pt, ast_node_t * arg, bool ufcs_first)
{
    if (pt->kind == TYPE_REF)
    {
        type_t * at = infer_type(g, arg);
        if (ufcs_first && at->kind == TYPE_PTR)
            gen_expr(g, arg); // already a pointer: pass through
        else
            gen_addr(g, arg);
    }
    else if (pt->kind == TYPE_STRUCT) // by value: a fresh copy
    {
        int tmp = alloc_temp_of(g, pt);
        addr_t at = { IR_LOCAL_ADDR, tmp, false, 0 };
        if (arg->kind == AST_INIT_LIST) { gen_init_target(g, pt, arg, arg->pos, at); emit(g, IR_LOCAL_ADDR, tmp); return; }
        type_t * vt = gen_expr(g, arg); // address of the struct (or T*)
        if (wrapped_value(vt) && !is_wrapper(pt)) emit_unwrap(g, vt, arg->pos); // a RESULT<T> for a T: its value
        emit(g, IR_LOCAL_ADDR, tmp);
        emit(g, IR_COPY, type_size(pt));
        note_move(g, arg, pt);
    }
    else
    {
        expect(g, arg, pt);
        type_t * at = gen_expr(g, arg);
        if (wrapped_value(at) && !is_wrapper(pt)) at = emit_unwrap(g, at, arg->pos);
        c_fn_value_check(at, pt, arg->pos);
        emit_conversion(g, at, pt);
    }
}

// the fn(...) -> r type of an instance, for using it as a value
static type_t * func_type_of(func_inst_t * inst)
{
    type_t * t = allocate<type_t>(g_arena);
    t->kind  = TYPE_FUNC;
    t->inner = inst->ret ? inst->ret : type_prim(TYPE_VOID);
    for (int i = 0; i < inst->param_types.count; i++) push(t->params, inst->param_types[i]);
    return t;
}

// call name(<n rvalues of types ts>) whose arguments are already pushed
// (a runtime helper: __panic, str_eq, __mem_eq). false if none fits.
static bool emit_helper_call(genfn_t & g, const char * name, type_t ** ts, int n, src_pos_t pos, bool required)
{
    list_t<type_t*> tl = {};
    list_t<bool> lv = {};
    for (int i = 0; i < n; i++) { push(tl, ts[i]); push(lv, false); }
    candidate_t cand;
    bool ok = resolve_overload(*g.sema, name, tl, lv, false, pos, required, &cand);
    if (ok) emit(g, IR_CALL, get_instance(*g.sema, cand.node, cand.bindings, pos)->index, n);
    free(tl.items);
    free(lv.items);
    return ok;
}

// the hidden struct result pointer: `into` (the result is built in place), or a temporary
static void emit_sret_arg(genfn_t & g, type_t * ret, addr_t * into)
{
    if (into) { emit_addr(g, *into); g.sret_done = true; }
    else emit(g, IR_LOCAL_ADDR, alloc_temp_of(g, ret));
}

static type_t * finish_call(genfn_t & g, func_inst_t * inst, int pushed_args, addr_t * into)
{
    if (inst->has_sret) emit_sret_arg(g, inst->ret, into);
    emit(g, IR_CALL, inst->index, pushed_args + (inst->has_sret ? 1 : 0));
    return inst->ret;
}

// an integer expression of literals and named constants, folded now
static int64_t fold_const(sema_t & sema, ast_node_t * n, bool * ok)
{
    *ok = true;
    switch (n->kind)
    {
        case AST_INT_LIT: case AST_CHAR_LIT: case AST_BOOL_LIT: return n->int_val;
        case AST_IDENT:
        {
            constant_t * c = find_constant(sema, n->name);
            if (c) return c->value;
            break;
        }
        case AST_UNOP:
        {
            int64_t v = fold_const(sema, n->children[0], ok);
            if (!*ok) return 0;
            if (str_eq(n->op, "-")) return (int64_t)(0 - (uint64_t)v);
            if (str_eq(n->op, "~")) return ~v;
            if (str_eq(n->op, "!")) return !v;
            break;
        }
        case AST_BINOP:
        {
            int64_t a = fold_const(sema, n->children[0], ok);
            if (!*ok) return 0;
            int64_t b = fold_const(sema, n->children[1], ok);
            if (!*ok) return 0;
            const char * op = n->op;
            uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
            if (str_eq(op, "+"))  return (int64_t)(ua + ub);
            if (str_eq(op, "-"))  return (int64_t)(ua - ub);
            if (str_eq(op, "*"))  return (int64_t)(ua * ub);
            if (str_eq(op, "/") && b && !(a == INT64_MIN && b == -1)) return a / b;
            if (str_eq(op, "%") && b && !(a == INT64_MIN && b == -1)) return a % b;
            if (str_eq(op, "&"))  return a & b;
            if (str_eq(op, "|"))  return a | b;
            if (str_eq(op, "^"))  return a ^ b;
            if (str_eq(op, "<<") && b >= 0 && b < 64) return (int64_t)(ua << b);
            if (str_eq(op, ">>") && b >= 0 && b < 64) return a >> b;
            break;
        }
        default: break;
    }
    *ok = false;
    return 0;
}

// ---- _on_destroy: values that clean up after themselves -------------------------
//
// a struct with an `_on_destroy(T&)` - or a field (an array element) that has
// one - is destroyed when its owner goes away: a local at every exit from its
// scope, a temporary nobody keeps at the end of its statement. copying it out
// of a local moves it: the local's hidden alive flag drops, so each value is
// destroyed exactly once. fields, elements, references and globals can't give
// theirs away. types without one pay nothing.

// the user's `_on_destroy(T&)` for exactly struct type t, or null
static func_inst_t * dtor_of(sema_t & sema, type_t * t)
{
    struct_info_t * s = t->strct;
    if (s->drop) return (func_inst_t *)s->dtor;
    s->drop = 1;
    if (!strmap_find(sema.func_by_name, "_on_destroy") || s->is_union || s == init_list_type()->strct) return 0;
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, unconst(t)); push(lv, true);
    candidate_t cand;
    src_pos_t pos = {};
    // an exact match (a template one costs 1: template<T> _on_destroy(vec_t<T> &) counts)
    if (resolve_overload(sema, "_on_destroy", ts, lv, false, pos, false, &cand)
        && cand.cost == (cand.node->template_params.count ? 1 : 0))
    {
        if (func_params_node(cand.node)->children[0]->children[0]->kind != AST_TYPE_REF)
            error_at(cand.node->pos, "_on_destroy takes its value by reference: _on_destroy(%s & x)", s->name);
        s->dtor = get_instance(sema, cand.node, cand.bindings, cand.node->pos);
    }
    free(ts.items); free(lv.items);
    return (func_inst_t *)s->dtor;
}

static bool needs_drop(sema_t & sema, type_t * t)
{
    t = unconst(t);
    if (t->kind == TYPE_ARRAY) return needs_drop(sema, t->inner);
    if (t->kind != TYPE_STRUCT) return false;
    struct_info_t * s = t->strct;
    if (s->drop == 0)
    {
        dtor_of(sema, t);
        s->drop = s->dtor ? 2 : 1;
        for (int i = 0; i < s->fields.count && s->drop == 1; i++)
            if (needs_drop(sema, s->fields[i].type)) s->drop = 2;
        for (int k = 0; s->is_union && k < s->variants.count && s->drop == 1; k++) // OK(ds.vector<..>)
            for (int i = 0; i < s->variants[k].fields.count; i++)
                if (needs_drop(sema, s->variants[k].fields[i].type)) s->drop = 2;
    }
    return s->drop == 2;
}

// destroy the value of type t at `at`: its _on_destroy, then its fields, last first
static void emit_destroy(genfn_t & g, type_t * t, addr_t at)
{
    t = unconst(t);
    if (!needs_drop(*g.sema, t)) return;
    if (t->kind == TYPE_ARRAY) // each element: a loop over the larger ones
    {
        int es = type_size(t->inner), n = t->array_size;
        if (n <= 8) { for (int i = n - 1; i >= 0; i--) { addr_t e = at; e.offset += (int64_t)i * es; emit_destroy(g, t->inner, e); } return; }
        int idx = alloc_temp(g, 8), p = alloc_temp(g, 8), l_top = new_label(g), l_end = new_label(g);
        emit(g, IR_PUSH_INT, n); emit_set_local(g, idx);
        emit(g, IR_LABEL, l_top);
        emit_get_local(g, idx); emit(g, IR_PUSH_INT, 0); emit(g, IR_GT); emit(g, IR_JZ, l_end);
        emit_get_local(g, idx); emit(g, IR_PUSH_INT, 1); emit(g, IR_SUB); emit_set_local(g, idx);
        emit_addr(g, at); emit_get_local(g, idx); emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); emit(g, IR_ADD);
        emit_set_local(g, p);
        emit_destroy(g, t->inner, addr_t{ IR_LOCAL_ADDR, p, true, 0 });
        emit(g, IR_JMP, l_top);
        emit(g, IR_LABEL, l_end);
        return;
    }
    if (t->strct->is_union) // the variant it holds (its tag, at offset 0, says which)
    {
        int l_end = new_label(g);
        for (int k = 0; k < t->strct->variants.count; k++)
        {
            variant_info_t & v = t->strct->variants[k];
            bool any = false;
            for (int i = 0; i < v.fields.count; i++) any |= needs_drop(*g.sema, v.fields[i].type);
            if (!any) continue;
            int l_next = new_label(g);
            emit_addr(g, at); emit(g, IR_LOAD, 8); emit(g, IR_PUSH_INT, k); emit(g, IR_EQ); emit(g, IR_JZ, l_next);
            for (int i = v.fields.count - 1; i >= 0; i--)
            {
                addr_t f = at;
                f.offset += v.fields[i].offset;
                emit_destroy(g, v.fields[i].type, f);
            }
            emit(g, IR_JMP, l_end);
            emit(g, IR_LABEL, l_next);
        }
        emit(g, IR_LABEL, l_end);
        return;
    }
    if (func_inst_t * d = dtor_of(*g.sema, t))
    {
        emit_addr(g, at);
        emit(g, IR_CALL, d->index, 1);
        emit(g, IR_POP);
    }
    for (int i = t->strct->fields.count - 1; i >= 0; i--)
    {
        addr_t f = at;
        f.offset += t->strct->fields[i].offset;
        emit_destroy(g, t->strct->fields[i].type, f);
    }
}

// local `name` (just declared, holding its value) owns it: an alive flag, and
// its destruction queued like a defer (run at every exit from the scope)
static void own_value(genfn_t & g, const char * name, src_pos_t pos)
{
    local_t * l = find_local(g, name);
    type_t * t = l->type->kind == TYPE_REF ? l->type->inner : l->type;
    if (!needs_drop(*g.sema, t)) return;
    int flag = alloc_temp(g, 8);
    l = find_local(g, name);
    l->alive = flag;
    l->loops = g.continue_labels.count;
    emit(g, IR_PUSH_INT, 1);
    emit_set_local(g, flag);
    ast_node_t * d = make_node(AST_DESTROY, pos);
    d->name = name;
    push(g.defers, d);
    push(g.defer_scopes, g.scope);
}

// a fresh value nobody else holds: a call's result, a T{...}, an operator's result
static bool is_temporary(ast_node_t * n)
{
    if (n->kind == AST_POSTOP && (str_eq(n->op, "?") || str_eq(n->op, "unwrap"))) return true; // moved out of its RESULT
    return n->kind == AST_CALL || n->kind == AST_CAST || n->kind == AST_BINOP || n->kind == AST_TUPLE_LIT
        || (n->kind == AST_UNOP && (str_eq(n->op, "-") || str_eq(n->op, "~") || str_eq(n->op, "!")));
}

// the value of type t is copied out of `src` and kept elsewhere: a local
// hands it over (its alive flag drops); a temporary simply is handed over
static void note_move(genfn_t & g, ast_node_t * src, type_t * t)
{
    if (!needs_drop(*g.sema, t)) return;
    if (src->kind == AST_IDENT)
    {
        local_t * l = find_local(g, src->name);
        if (!l && in_scope(src->name, [&](const char * n) { return strmap_find(g.sema->variant_by_name, n); }))
            return; // NONE: a fresh value, like a call's
        if (!l || !l->alive)
            error_at(src->pos, "'%s' can't give its value away (it has _on_destroy, and '%s' is %s): "
                     "pass it by reference (T&)", src->name, src->name, l ? "a reference" : "a global");
        if (g.continue_labels.count > l->loops)
            error_at(src->pos, "'%s' is moved inside a loop, so it would be gone the next time round: "
                     "declare it in the loop", src->name);
        emit(g, IR_PUSH_INT, 0);
        emit_set_local(g, l->alive);
        if (!g.inferring) l->moved_line = src->pos.line;
        return;
    }
    if (!is_temporary(src))
        error_at(src->pos, "this value has _on_destroy: it can only be moved out of a local variable "
                 "(fields, elements and pointers keep theirs: use a reference T&)");
}
