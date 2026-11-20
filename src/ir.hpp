#pragma once

// ============================================================================
//  ir.hpp
//
//  The semantic heart of the compiler: ast -> typed stack machine ir.
//
//  This stage owns:
//    - hoisting            : all top level declarations are registered before
//                            any body is compiled, so file order never matters.
//    - type resolution     : ast type nodes -> type_t (incl. struct layout)
//    - type inference      : `let x = expr`
//    - overload resolution : print(int) vs print(char*) vs print(float) ...
//    - operator overloading: `a + b` on structs -> operator+(a, b)
//    - UFCS                : v.norm()  ->  norm(v&)     p->push(1) -> push(p, 1)
//    - templates           : max<T> instantiated on demand from call sites
//    - lambdas             : hoisted into anonymous functions
//    - f-strings           : lowered to concat(to_str(...), ...) calls
//    - switch on char*     : lowered to str_eq(...) chains
//
//  The ir itself is a tiny stack machine (see dtypes.hpp): every value is one
//  64 bit word; structs travel as addresses with copy semantics enforced here.
// ============================================================================

#include "ast.hpp"

static ir_t * generate_ir(ast_node_t * program);
static void   dump_ir(ir_t * ir);

// ============================================================================
// types
// ============================================================================

static type_t * type_prim(type_kind_t kind)
{
    static type_t prims[7];
    static bool init = false;
    if (!init)
    {
        for (int i = 0; i <= TYPE_BYTE; i++) prims[i].kind = (type_kind_t)i;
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
            if (!type_equal(a->inner, b->inner)) return false;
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
    switch (t->kind)
    {
        case TYPE_VOID:   return 0;
        case TYPE_BOOL:   case TYPE_CHAR: case TYPE_BYTE: return 1;
        case TYPE_ARRAY:  return type_size(t->inner) * t->array_size;
        case TYPE_STRUCT: return t->strct->size;
        default:          return 8;
    }
}

static int type_align(type_t * t)
{
    switch (t->kind)
    {
        case TYPE_BOOL: case TYPE_CHAR: case TYPE_BYTE: return 1;
        case TYPE_ARRAY:  return type_align(t->inner);
        case TYPE_STRUCT: return t->strct->align;
        default:          return 8;
    }
}

static bool is_int_family(type_t * t)
{
    return t->kind == TYPE_INT || t->kind == TYPE_UINT || t->kind == TYPE_CHAR || t->kind == TYPE_BOOL
        || t->kind == TYPE_BYTE;
}

static const char * type_to_string(type_t * t)
{
    if (t->is_const) return str_format("const %s", type_to_string(t->base));
    switch (t->kind)
    {
        case TYPE_VOID:  return "void";
        case TYPE_BOOL:  return "bool";
        case TYPE_CHAR:  return "char";
        case TYPE_BYTE:  return "byte";
        case TYPE_INT:   return "int";
        case TYPE_UINT:  return "uint";
        case TYPE_FLOAT: return "float";
        case TYPE_PTR:   return str_format("%s*", type_to_string(t->inner));
        case TYPE_REF:   return str_format("%s&", type_to_string(t->inner));
        case TYPE_ARRAY: return str_format("%s[%d]", type_to_string(t->inner), t->array_size);
        case TYPE_STRUCT: return t->strct->name;
        case TYPE_FUNC:
        {
            sb_t sb = {};
            sb_append(sb, "fn(");
            for (int i = 0; i < t->params.count; i++)
                sb_printf(sb, "%s%s", i ? ", " : "", type_to_string(t->params[i]));
            sb_printf(sb, ") -> %s", type_to_string(t->inner));
            return sb_finish(sb);
        }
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
    int          offset; // in bss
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
    const char *      pack_name;
    int               pack_first;
    int               pack_count;
};

struct string_entry_t { int offset; int len; };

struct constant_t { const char * name; int64_t value; }; // enum members

// --safe: insert bounds / null checks at every risky access
static bool g_safe_mode = false;

struct sema_t
{
    ptrmap_t               escape_state; // AST_PARAM -> 1 analyzing, 2 reads, 3 maybe keeps, 4 keeps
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
    scope_t *    freed_in;   // set by a `free(x)` statement, until that block ends
    int          freed_line;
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
    const char *      fs_view_builder; // builder of the last f-string generated as a view
    sema_t *          sema;
    ir_func_t *       out;
    func_inst_t *     inst;      // null for __global_init
    list_t<binding_t> bindings;
    scope_t *         scope;
    int               frame_size;
    type_t *          ret;       // null => inferring (lambda)
    bool              is_lambda;
    list_t<int>       break_labels;
    list_t<int>       continue_labels;

    // defer: pending statements, re-emitted at every exit from their scope.
    list_t<ast_node_t*> defers;
    list_t<scope_t*>    defer_scopes;        // where each defer was written (its names)
    list_t<int>         break_defer_base;    // defers alive when the loop began
    list_t<int>         continue_defer_base;
    bool                in_defer;

    // inference cache (infer_type / gen_expr)
    infer_entry_t *     infer;
    int                 infer_cap;
    int                 infer_count;
    int                 scope_version;       // bumped whenever a user visible name is declared
};

// ---- small helpers ----------------------------------------------------------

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

static global_var_t * find_global(sema_t & sema, const char * name)
{
    int * i = strmap_find(sema.global_by_name, name);
    return i ? &sema.globals[*i] : 0;
}

static void add_global(sema_t & sema, global_var_t gv)
{
    strmap_put(sema.global_by_name, gv.name, sema.globals.count);
    push(sema.globals, gv);
}

static constant_t * find_constant(sema_t & sema, const char * name)
{
    int * i = strmap_find(sema.constant_by_name, name);
    return i ? &sema.constants[*i] : 0;
}

static bool is_enum_name(sema_t & sema, const char * name)
{
    return strmap_find(sema.enum_by_name, name) != 0;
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
    int * i = strmap_find(sema.alias_by_name, name);
    return i ? sema.aliases[*i] : 0;
}

static ast_node_t * find_struct_src(sema_t & sema, const char * name)
{
    int * i = strmap_find(sema.struct_src_by_name, name);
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

// instantiate (or fetch) a struct: `node` is its AST_STRUCT, `args` bind its
// template parameters (empty for plain structs).
static struct_info_t * instantiate_struct(sema_t & sema, ast_node_t * node,
                                          list_t<type_t*> & args, src_pos_t pos)
{
    if (node->template_params.count != args.count)
        error_at(pos, "struct '%s' expects %d template argument(s), got %d",
                 node->name, node->template_params.count, args.count);

    const char * mangled = node->name;
    if (args.count)
    {
        sb_t sb = {};
        sb_printf(sb, "%s<", node->name);
        for (int i = 0; i < args.count; i++)
            sb_printf(sb, "%s%s", i ? ", " : "", type_to_string(args[i]));
        sb_append(sb, ">");
        mangled = sb_finish(sb);
    }

    struct_info_t * info = find_struct_info(sema, mangled);
    if (info)
    {
        if (!info->complete)
            error_at(pos, "struct '%s' contains itself by value (use a pointer)", mangled);
        return info;
    }

    info = allocate<struct_info_t>(g_arena);
    info->name       = mangled;
    info->templ_name = node->name;
    info->templ_args = args;
    add_struct_info(sema, info); // register before fields: self pointers are fine

    list_t<binding_t> bindings = {};
    for (int i = 0; i < node->template_params.count; i++)
    {
        binding_t b = { node->template_params[i], args[i] };
        push(bindings, b);
    }

    int offset = 0, align = 1;
    for (int i = 0; i < node->children.count; i++)
    {
        ast_node_t * field = node->children[i];
        field_info_t f = {};
        f.name = field->name;
        f.type = resolve_type(sema, field->children[0], bindings);
        int fa = type_align(f.type);
        int fs = type_size(f.type);
        if (fs == 0) error_at(field->pos, "field '%s' has incomplete type", f.name);
        offset = (offset + fa - 1) & ~(fa - 1);
        f.offset = offset;
        offset += fs;
        if (fa > align) align = fa;
        push(info->fields, f);
    }
    info->size     = (offset + align - 1) & ~(align - 1);
    if (info->size == 0) info->size = 1;
    info->align    = align;
    info->complete = true;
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
    sb_t sb = {};
    sb_append(sb, "(");
    for (int i = 0; i < types.count; i++)
        sb_printf(sb, "%s%s", i ? ", " : "", type_to_string(types[i]));
    sb_append(sb, ")");
    const char * name = sb_finish(sb);

    struct_info_t * info = find_struct_info(sema, name);
    if (!info)
    {
        info = allocate<struct_info_t>(g_arena);
        info->name = name;
        int offset = 0, align = 1;
        for (int i = 0; i < types.count; i++)
        {
            field_info_t f = {};
            f.name = str_format("_%d", i);
            f.type = types[i];
            int fa = type_align(f.type);
            offset = (offset + fa - 1) & ~(fa - 1);
            f.offset = offset;
            offset += type_size(f.type);
            if (fa > align) align = fa;
            push(info->fields, f);
        }
        info->size     = (offset + align - 1) & ~(align - 1);
        info->align    = align;
        info->complete = true;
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
                constant_t * c = find_constant(sema, node->name);
                if (!c) error_at(node->pos, "bytes<%s>: '%s' is not a constant", node->name, node->name);
                n = c->value;
            }
            return type_bytes(sema, n, node->pos);
        }
        case AST_TYPE_PTR:   return type_ptr(resolve_type(sema, node->children[0], bindings));
        case AST_TYPE_REF:   return type_ref(resolve_type(sema, node->children[0], bindings));
        case AST_TYPE_ARRAY:
        {
            int64_t n = node->int_val;
            if (node->name && node->name[0]) // int a[N]: a named constant
            {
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
            t->inner = resolve_type(sema, node->children[0], bindings);
            for (int i = 1; i < node->children.count; i++)
                push(t->params, resolve_type(sema, node->children[i], bindings));
            return t;
        }
        case AST_TYPE_NAME:
        {
            const char * n = node->name;
            if (node->children.count == 0)
            {
                if (str_eq(n, "void"))  return type_prim(TYPE_VOID);
                if (str_eq(n, "bool"))  return type_prim(TYPE_BOOL);
                if (str_eq(n, "char"))  return type_prim(TYPE_CHAR);
                if (str_eq(n, "byte"))  return type_prim(TYPE_BYTE);
                if (str_eq(n, "int"))   return type_prim(TYPE_INT);
                if (str_eq(n, "uint"))  return type_prim(TYPE_UINT);
                if (str_eq(n, "float")) return type_prim(TYPE_FLOAT);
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
            if (!src) error_at(node->pos, "unknown type '%s'", n);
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
    ast_node_t * params = fn->children[fn->kind == AST_LAMBDA || fn->is_lambda ? 0 : 1];
    return params->children.count && str_eq(params->children[params->children.count - 1]->op, "...");
}

static ast_node_t * func_body_node(ast_node_t * fn)
{
    return fn->children[fn->kind == AST_LAMBDA || fn->is_lambda ? 1 : 2];
}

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
        inst->ret = unconst(resolve_type(sema, node->children[0], bindings)); // a result is a fresh value
        if (bindings.count)
        {
            sb_t sb = {};
            sb_printf(sb, "%s<", node->name);
            for (int i = 0; i < bindings.count; i++)
                sb_printf(sb, "%s%s", i ? ", " : "", type_to_string(bindings[i].type));
            sb_append(sb, ">");
            inst->display = sb_finish(sb);
        }
        else inst->display = node->name;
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
                    push(inst->param_types, bindings[b].type);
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
                if (!str_eq(arg->strct->templ_name, param_ast->name)) return false;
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
            if (str_eq(param_ast->name, "int"))   return arg->kind == TYPE_INT;
            if (str_eq(param_ast->name, "uint"))  return arg->kind == TYPE_UINT;
            if (str_eq(param_ast->name, "float")) return arg->kind == TYPE_FLOAT;
            if (str_eq(param_ast->name, "char"))  return arg->kind == TYPE_CHAR;
            if (str_eq(param_ast->name, "byte"))  return arg->kind == TYPE_BYTE;
            if (str_eq(param_ast->name, "bool"))  return arg->kind == TYPE_BOOL;
            if (str_eq(param_ast->name, "void"))  return arg->kind == TYPE_VOID;
            if (!find_struct_src(sema, param_ast->name) && !find_alias(sema, param_ast->name)) return false;
            return type_equal(resolve_type(sema, param_ast, none), arg);
        }
        default: return false;
    }
}

// how expensive is passing `from` where `to` is expected? -1 = impossible.
// `ufcs_obj` marks the object argument of a `x.f()` / `p->f()` call, which may
// implicitly move between T* and T&/T.
static int conv_cost(type_t * from, type_t * to, bool lvalue, bool ufcs_obj)
{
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
    if (is_int_family(from) && is_int_family(to)) return 1;
    if (is_int_family(from) && to->kind == TYPE_FLOAT) return 2;
    if (from->kind == TYPE_ARRAY && to->kind == TYPE_PTR
        && (type_equal(from->inner, to->inner) || unconst(to->inner)->kind == TYPE_VOID)) return 1;
    if (from->kind == TYPE_PTR && to->kind == TYPE_PTR)
    {
        if (unconst(from->inner)->kind == TYPE_VOID || unconst(to->inner)->kind == TYPE_VOID) return 1;
        return 2; // c style laxness
    }
    if (from->kind == TYPE_FUNC && to->kind == TYPE_PTR && to->inner->kind == TYPE_VOID) return 1;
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
    best.cost = 1 << 30;
    int best_count = 0;

    int * head = strmap_find(sema.func_by_name, name);
    for (int i = head ? *head : -1; i >= 0; i = sema.func_next[i])
    {
        ast_node_t * fn = sema.func_srcs[i];
        ast_node_t * params = func_params_node(fn);
        int np = params->children.count;

        // variadic: the fixed parameters as usual, then every extra argument
        // joins the pack with its own type (bindings named "..."). a pack is
        // the last resort: any non-variadic overload that fits wins.
        if (np && str_eq(params->children[np - 1]->op, "..."))
        {
            seen++;
            int nf = np - 1;
            if (names) { why = "named arguments can't be passed to a function with '...'"; continue; }
            if (arg_types.count < nf)
            {
                why = str_format("takes at least %d argument(s), got %d", nf, arg_types.count);
                continue;
            }
            candidate_t cand = {};
            cand.node = fn;
            bool ok = true;
            if (fn->template_params.count)
            {
                for (int k = 0; k < nf && ok; k++)
                {
                    type_t * arg = arg_types[k];
                    if (arg->kind == TYPE_REF) arg = arg->inner;
                    ast_node_t * pt = params->children[k]->children[0];
                    if (ufcs_obj && k == 0 && arg->kind == TYPE_PTR && pt->kind == AST_TYPE_REF) arg = arg->inner;
                    if (pt->kind != AST_TYPE_REF) arg = unconst(arg);
                    ok = unify_type(sema, pt, arg, fn->template_params, cand.bindings);
                }
                if (ok && cand.bindings.count != fn->template_params.count) ok = false;
                cand.cost = 11;
            }
            else
            {
                cand.cost = 10;
                for (int k = 0; k < nf && ok; k++)
                {
                    type_t * pt = resolve_type(sema, params->children[k]->children[0], cand.bindings);
                    if (pt->kind == TYPE_ARRAY) pt = type_ptr(pt->inner);
                    int c = conv_cost(arg_types[k], pt, arg_lvalue[k], ufcs_obj && k == 0);
                    if (c < 0) ok = false;
                    else cand.cost += c;
                }
            }
            for (int a = nf; a < arg_types.count && ok; a++)
            {
                type_t * t = arg_types[a];
                if (t->kind == TYPE_REF) t = t->inner;
                if (t->kind == TYPE_VOID) { ok = false; break; }
                if (t->kind == TYPE_ARRAY) t = type_ptr(pointee_const(t) ? type_const(t->inner) : t->inner);
                else t = unconst(t);
                binding_t b = { "...", t };
                push(cand.bindings, b);
            }
            if (!ok) continue;
            if (cand.cost < best.cost) { best = cand; best_count = 1; }
            else if (cand.cost == best.cost) best_count++;
            continue;
        }

        int slot_buf[16];
        int * slot = np <= 16 ? slot_buf : (int*)malloc(sizeof(int) * (size_t)np);
        seen++;
        why = map_args(params, names, arg_types.count, slot);
        if (why) { if (slot != slot_buf) free(slot); continue; }

        candidate_t cand = {};
        cand.node = fn;
        bool ok = true;

        if (fn->template_params.count)
        {
            for (int k = 0; k < np && ok; k++)
            {
                int a = slot[k];
                if (a < 0) continue;
                type_t * arg = arg_types[a];
                if (arg->kind == TYPE_REF) arg = arg->inner;
                // ufcs object: `s.push(x)` hands a stack_t<int>* to a
                // `stack_t<T> &` parameter - unify against the pointee.
                if (ufcs_obj && a == 0 && arg->kind == TYPE_PTR
                    && params->children[k]->children[0]->kind == AST_TYPE_REF)
                    arg = arg->inner;
                // a by-value T copies: a const argument still makes a plain T.
                // through T& / T* the constness stays part of T.
                if (params->children[k]->children[0]->kind != AST_TYPE_REF) arg = unconst(arg);
                ok = unify_type(sema, params->children[k]->children[0], arg,
                                fn->template_params, cand.bindings);
            }
            if (ok && cand.bindings.count != fn->template_params.count) ok = false;
            cand.cost = 1; // prefer exact non-template matches
            if (ok)
            {
                // template params must still respect ref lvalue rules
                for (int k = 0; k < np && ok; k++)
                {
                    int a = slot[k];
                    if (a < 0) continue;
                    ast_node_t * pt = params->children[k]->children[0];
                    if (pt->kind == AST_TYPE_REF && !arg_lvalue[a]
                        && arg_types[a]->kind != TYPE_STRUCT
                        && !(ufcs_obj && a == 0))
                        ok = false;
                }
            }
        }
        else
        {
            cand.cost = 0;
            for (int k = 0; k < np && ok; k++)
            {
                int a = slot[k];
                if (a < 0) continue;
                type_t * pt = resolve_type(sema, params->children[k]->children[0], cand.bindings);
                if (pt->kind == TYPE_ARRAY) pt = type_ptr(pt->inner);
                int c = conv_cost(arg_types[a], pt, arg_lvalue[a], ufcs_obj && a == 0);
                if (c < 0) ok = false;
                else cand.cost += c;
            }
        }
        if (slot != slot_buf) free(slot);
        if (!ok) continue;

        if (cand.cost < best.cost) { best = cand; best_count = 1; }
        else if (cand.cost == best.cost) best_count++;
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
        error_at(pos, "no matching function '%s(%s)'%s", name, sb_finish(sb),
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
    int * head = strmap_find(sema.func_by_name, name);
    if (!head) return 1;
    int worst = 0;
    for (int i = *head; i >= 0; i = sema.func_next[i])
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
        else if (np && str_eq(params->children[np - 1]->op, "...") && pk >= np - 1) pk = np - 1;
        if (pk < 0 || pk >= np) continue;
        ast_node_t * t = params->children[pk]->children[0];
        if (t->kind == AST_TYPE_REF) { if (worst < 1) worst = 1; continue; }
        bool generic = (t->kind == AST_TYPE_NAME && name_in(fn->template_params, t->name))
                    || t->kind == AST_NOP; // a ...pack element: any type
        if (t->kind != AST_TYPE_PTR && !generic) continue; // can't hold a pointer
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
                if (idx == 0) return 1;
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
    if (np && str_eq(params->children[np - 1]->op, "...") && k >= np - 1) k = np - 1; // in the pack
    ast_node_t * param = params->children[k];
    int * st = ptrmap_find(sema.escape_state, param);
    if (st) return *st == 1 ? 1 : *st - 2; // analyzing (recursion): can't tell
    ptrmap_put(sema.escape_state, param, 1);

    int body_at = fn->kind == AST_LAMBDA || fn->is_lambda ? 1 : 2;
    int esc = 1;
    if (fn->children.count > body_at)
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
// expression / statement generation
// ============================================================================

static type_t * gen_expr(genfn_t & g, ast_node_t * node);
static ast_node_t * synth_call(const char * name, src_pos_t pos, ast_node_t * a,
                               ast_node_t * b = 0, ast_node_t * c = 0);
static type_t * gen_expr_now(genfn_t & g, ast_node_t * node);
static type_t * gen_addr(genfn_t & g, ast_node_t * node);
static void     gen_stmt(genfn_t & g, ast_node_t * node);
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
    infer_entry_t * e = infer_slot(g, node, false);
    if (infer_current(g, e)) return e->type;

    list_t<ir_ins_t> saved = g.out->code;
    g.out->code = {};
    type_t * t = gen_expr_now(g, node);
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

static type_t * gen_expr(genfn_t & g, ast_node_t * node)
{
    infer_entry_t * e = infer_slot(g, node, false);
    if (infer_current(g, e) && e->pending) // generated while inferring: splice it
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
        default:         return false;
    }
}

// value is on the stack; make sure it is a clean 0/1 style truth value where
// needed (floats compare against 0.0, everything else tests raw bits).
static type_t * gen_expr(genfn_t & g, ast_node_t * node);
static int new_label(genfn_t & g);

static void gen_truthy(genfn_t & g, type_t * t)
{
    if (t->kind == TYPE_FLOAT)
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
        && infer_type(g, node->children[0])->kind != TYPE_STRUCT
        && infer_type(g, node->children[1])->kind != TYPE_STRUCT)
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
        && infer_type(g, node->children[0])->kind != TYPE_STRUCT)
    {
        gen_branch(g, node->children[0], label, !when);
        return;
    }
    type_t * t = gen_expr(g, node);
    gen_truthy(g, t);
    emit(g, when ? IR_JNZ : IR_JZ, label);
}

static void emit_conversion(genfn_t & g, type_t * from, type_t * to)
{
    if (type_equal(from, to)) return;
    if (to->kind == TYPE_FLOAT && is_int_family(from))
    {
        emit(g, from->kind == TYPE_UINT ? IR_U2F : IR_I2F);
        return;
    }
    if ((to->kind == TYPE_CHAR || to->kind == TYPE_BYTE) && is_int_family(from) && type_size(from) > 1)
    {
        emit(g, IR_PUSH_INT, 0xff);
        emit(g, IR_AND);
        return;
    }
    if (to->kind == TYPE_BOOL && is_int_family(from))
    {
        emit(g, IR_PUSH_INT, 0);
        emit(g, IR_NE);
        return;
    }
    // remaining legal conversions (ptr<->ptr, array->ptr, int<->uint, ...)
    // are representation-identical: nothing to emit.
}

// convert with legality check (used by assignments, returns, initializers)
static void convert_or_error(genfn_t & g, type_t * from, type_t * to, src_pos_t pos)
{
    if (conv_cost(from, to, true, false) < 0)
        error_at(pos, "cannot convert '%s' to '%s'", type_to_string(from), type_to_string(to));
    emit_conversion(g, from, to);
}

// load the value at the address on the stack (structs stay as addresses)
static type_t * load_value(genfn_t & g, type_t * t)
{
    if (t->kind == TYPE_STRUCT || t->kind == TYPE_ARRAY) return t;
    if (t->kind == TYPE_FUNC) { emit(g, IR_LOAD, 8); return t; }
    emit(g, IR_LOAD, type_size(t), t->kind == TYPE_FLOAT); // b = 1: a float (for xmm)
    return t;
}

// ---- calls ------------------------------------------------------------------

static ast_node_t * synth_node(ast_kind_t kind, src_pos_t pos) { return make_node(kind, pos); }

static ast_node_t * synth_ident(const char * name, src_pos_t pos)
{
    ast_node_t * n = make_node(AST_IDENT, pos);
    n->name = name;
    return n;
}

// emit the argument pushes for a call with known parameter types.
// `ufcs_obj` marks args[0] as a UFCS object (T* may feed T& / T params).
// push the one word that passes `arg` as a parameter of type pt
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
    else if (pt->kind == TYPE_STRUCT)
    {
        gen_expr(g, arg); // address of the struct (or T*)
        int tmp = alloc_temp_of(g, pt);
        emit(g, IR_LOCAL_ADDR, tmp);
        emit(g, IR_COPY, type_size(pt)); // by-value: copy into a fresh temp
    }
    else
    {
        type_t * at = gen_expr(g, arg);
        emit_conversion(g, at, pt);
    }
}

static void emit_call_args(genfn_t & g, list_t<type_t*> & params,
                           list_t<ast_node_t*> & args, bool ufcs_obj)
{
    for (int i = 0; i < args.count; i++)
        emit_call_arg(g, params[i], args[i], ufcs_obj && i == 0);
}

static type_t * finish_call(genfn_t & g, func_inst_t * inst, int pushed_args)
{
    int words = pushed_args;
    if (inst->has_sret)
    {
        int tmp = alloc_temp_of(g, inst->ret);
        emit(g, IR_LOCAL_ADDR, tmp);
        words++;
    }
    emit(g, IR_CALL, inst->index, words);
    return inst->ret;
}

// ---- ownership: scoped heap blocks, free and defer checks ------------------
//
// `let s = f"..."` and `let a = int[n]` own a heap block that is freed when
// their block ends (an implicit `defer free(s)`); `defer free(p)` does the
// same for a manual alloc. the compiler refuses what would turn either into a
// dangling pointer or a double free: freeing it again, returning it, storing
// it somewhere that outlives the block, moving it (s = ..., s++), or handing
// it to a function that keeps or frees its argument.

static const char * auto_free_why(local_t * l)
{
    return l->auto_free == 'o' ? "is freed automatically when its block ends"
         : l->auto_free == 'd' ? "is freed by its 'defer free'"
         : "points into a block that is freed when its owner's block ends";
}

// how many scopes out from the current one `name` is declared (-1: not a local)
static int local_depth(genfn_t & g, const char * name)
{
    int d = 0;
    for (scope_t * s = g.scope; s; s = s->parent, d++)
        for (int i = 0; i < s->locals.count; i++)
            if (str_eq(s->locals[i].name, name)) return d;
    return -1;
}

// the auto-freed local a pointer expression is rooted in: s, s + 1, (T*)s, c ? s : t
static local_t * auto_freed_root(genfn_t & g, ast_node_t * n)
{
    for (;;)
    {
        if (n->kind == AST_IDENT)
        {
            local_t * l = find_local(g, n->name);
            return l && l->auto_free ? l : 0;
        }
        if (n->kind == AST_BINOP && (str_eq(n->op, "+") || str_eq(n->op, "-")))
        {
            local_t * l = auto_freed_root(g, n->children[0]);
            if (l) return l;
            n = n->children[1];
        }
        else if (n->kind == AST_CAST) n = n->children[1];
        else if (n->kind == AST_TERNARY)
        {
            local_t * l = auto_freed_root(g, n->children[1]);
            if (l) return l;
            n = n->children[2];
        }
        else return 0;
    }
}

// `pt_t[n]` / `T[n]` parse as indexing; return the element type node when the
// base names a type rather than a variable, else null
static ast_node_t * index_as_type(genfn_t & g, ast_node_t * node)
{
    if (node->kind != AST_INDEX || node->children[0]->kind != AST_IDENT) return 0;
    const char * name = node->children[0]->name;
    if (find_local(g, name) || find_global(*g.sema, name)) return 0;
    bool bound = false;
    for (int i = 0; i < g.bindings.count; i++) if (str_eq(g.bindings[i].name, name)) bound = true;
    if (!bound && !find_struct_src(*g.sema, name) && !is_enum_name(*g.sema, name)
        && !find_alias(*g.sema, name)) return 0;
    ast_node_t * t = make_node(AST_TYPE_NAME, node->children[0]->pos);
    t->name = name;
    return t;
}

// is this initializer a fresh scoped heap block?
static bool is_owning_expr(genfn_t & g, ast_node_t * n)
{
    return n && (n->kind == AST_FSTRING || n->kind == AST_NEW_ARRAY || index_as_type(g, n));
}

static int64_t const_int(ast_node_t * n, bool * ok)
{
    *ok = true;
    if (n->kind == AST_INT_LIT) return n->int_val;
    if (n->kind == AST_UNOP && str_eq(n->op, "-") && n->children[0]->kind == AST_INT_LIT)
        return -n->children[0]->int_val;
    *ok = false;
    return 0;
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

// int[n] / pt_t[n]: n zeroed elements from alloc, typed T*
static type_t * gen_new_array(genfn_t & g, ast_node_t * type_node, ast_node_t * count, src_pos_t pos)
{
    type_t * et = resolve_type(*g.sema, type_node, g.bindings);
    if (et->kind == TYPE_VOID || et->kind == TYPE_REF)
        error_at(pos, "cannot make an array of '%s'", type_to_string(et));
    if (!strmap_find(g.sema->func_by_name, "alloc"))
        error_at(pos, "'%s[n]' needs std's allocator", type_to_string(et));
    bool lit;
    int64_t n = const_int(count, &lit);
    if (lit && n < 0) error_at(count->pos, "array size is negative (%lld)", (long long)n);
    type_t * ct = infer_type(g, count);
    if (!is_int_family(ct)) error_at(count->pos, "array size must be an integer, not '%s'", type_to_string(ct));
    ast_node_t * bytes = make_node(AST_BINOP, pos);
    bytes->op = "*";
    add_child(bytes, count);
    ast_node_t * sz = make_node(AST_INT_LIT, pos);
    sz->int_val = type_size(et);
    add_child(bytes, sz);
    gen_expr(g, synth_call("alloc", pos, bytes));
    return type_ptr(et);
}

// free(x) / realloc(x, n) written by hand: refuse what can't be a live block from alloc
static void check_free_arg(genfn_t & g, const char * fname, ast_node_t * arg)
{
    while (arg->kind == AST_CAST) arg = arg->children[1]; // free((char *)&x) is still &x
    if (arg->kind == AST_STR_LIT)
        error_at(arg->pos, "%s of a string literal: literals aren't from alloc", fname);
    if (arg->kind == AST_UNOP && str_eq(arg->op, "&"))
        error_at(arg->pos, "%s of an address ('&...'): only blocks from alloc can be freed", fname);
    if (arg->kind == AST_FSTRING)
        error_at(arg->pos, "%s of an f-string: one passed straight to a call cleans up by itself", fname);
    if (arg->kind == AST_IDENT)
    {
        local_t * l = find_local(g, arg->name);
        global_var_t * gv = l ? 0 : find_global(*g.sema, arg->name);
        type_t * t = l ? l->type : gv ? gv->type : 0;
        if (t && t->kind == TYPE_ARRAY)
            error_at(arg->pos, "%s of '%s': it is a fixed array, not a block from alloc", fname, arg->name);
        if (l && l->freed_in)
            error_at(arg->pos, "double free: '%s' was already freed on line %d", arg->name, l->freed_line);
    }
    local_t * own = auto_freed_root(g, arg);
    if (own && str_eq(fname, "realloc") && own->auto_free == 'd' && arg->kind == AST_IDENT)
        own = 0; // p = realloc(p, n) under `defer free(p)`: the defer frees the new block
    if (own)
        error_at(arg->pos, "%s of '%s': it %s (remove this %s)", fname, own->name, auto_free_why(own), fname);
}

// call through a function pointer value; `callee` pushed after the args.
static type_t * gen_call_ptr(genfn_t & g, ast_node_t * callee, type_t * fn_type,
                             list_t<ast_node_t*> & args, src_pos_t pos)
{
    if (args.count != fn_type->params.count)
        error_at(pos, "function takes %d argument(s), got %d", fn_type->params.count, args.count);
    emit_call_args(g, fn_type->params, args, false);
    int words = args.count;
    if (fn_type->inner->kind == TYPE_STRUCT)
    {
        int tmp = alloc_temp_of(g, fn_type->inner);
        emit(g, IR_LOCAL_ADDR, tmp);
        words++;
    }
    gen_expr(g, callee); // the function address, on top
    emit(g, IR_CALL_PTR, 0, words);
    return fn_type->inner;
}

// the general named call path: overloads, templates, ufcs.
static type_t * gen_call_named(genfn_t & g, const char * name,
                               list_t<ast_node_t*> & args, bool ufcs_obj, src_pos_t pos)
{
    // ---- builtins ----
    if (str_eq(name, "syscall"))
    {
        if (args.count < 1 || args.count > 7)
            error_at(pos, "syscall takes 1..7 arguments (number, up to 6 args)");
        for (int i = 0; i < args.count; i++)
        {
            type_t * t = gen_expr(g, args[i]);
            if (t->kind == TYPE_FLOAT || t->kind == TYPE_STRUCT)
                error_at(args[i]->pos, "syscall arguments must be integers or pointers");
        }
        emit(g, IR_SYSCALL, args.count);
        return type_prim(TYPE_INT);
    }
    if (str_eq(name, "__clone"))
    {
        if (args.count != 5)
            error_at(pos, "__clone(flags, stack_top, ctid_ptr, fn, arg) takes 5 arguments");
        for (int i = 0; i < args.count; i++) gen_expr(g, args[i]);
        emit(g, IR_CLONE);
        return type_prim(TYPE_INT);
    }
    if (str_eq(name, "__atomic_xchg")) // atomically swap *p and v, return the old value
    {
        if (args.count != 2) error_at(pos, "__atomic_xchg(ptr, value) takes 2 arguments");
        type_t * pt = gen_expr(g, args[0]);
        if (pt->kind != TYPE_PTR) error_at(args[0]->pos, "__atomic_xchg needs a pointer");
        gen_expr(g, args[1]);
        emit(g, IR_XCHG);
        return type_prim(TYPE_INT);
    }
    if (str_eq(name, "__sqrt")) // sqrtsd: correctly rounded square root
    {
        if (args.count != 1) error_at(pos, "__sqrt takes 1 argument");
        type_t * t = gen_expr(g, args[0]);
        if (is_int_family(t)) emit_conversion(g, t, type_prim(TYPE_FLOAT));
        else if (t->kind != TYPE_FLOAT) error_at(args[0]->pos, "__sqrt needs a number");
        emit(g, IR_FSQRT);
        return type_prim(TYPE_FLOAT);
    }
    if (str_eq(name, "__memcpy") || str_eq(name, "__memset")) // rep movsb / rep stosb
    {
        if (args.count != 3) error_at(pos, "%s takes 3 arguments (dst, %s, n)", name,
                                      str_eq(name, "__memcpy") ? "src" : "byte");
        for (int i = 0; i < 3; i++)
        {
            type_t * t = gen_expr(g, args[i]);
            if (t->kind == TYPE_FLOAT || t->kind == TYPE_STRUCT)
                error_at(args[i]->pos, "%s arguments must be integers or pointers", name);
        }
        emit(g, str_eq(name, "__memcpy") ? IR_MEMCOPY : IR_MEMFILL);
        return type_prim(TYPE_VOID);
    }
    // runtime anchors used by std's crash tracer (0 when the target lacks them)
    if (str_eq(name, "__func_table") || str_eq(name, "__crash_entry") || str_eq(name, "__sigreturn_entry"))
    {
        if (args.count != 0) error_at(pos, "%s takes no arguments", name);
        int which = str_eq(name, "__func_table") ? 0 : str_eq(name, "__crash_entry") ? 1 : 2;
        emit(g, IR_PUSH_RT, which);
        return which == 0 ? type_ptr(type_prim(TYPE_CHAR)) : type_prim(TYPE_INT);
    }
    if (str_eq(name, "__ccall")) // call into C code (system v abi): __ccall(fn, a, b, ...)
    {
        if (args.count < 1 || args.count > 7)
            error_at(pos, "__ccall takes a function address plus up to 6 arguments");
        for (int i = 1; i < args.count; i++)
        {
            type_t * t = gen_expr(g, args[i]);
            if (t->kind == TYPE_FLOAT || t->kind == TYPE_STRUCT)
                error_at(args[i]->pos, "__ccall arguments must be integers or pointers");
        }
        gen_expr(g, args[0]); // function address on top
        emit(g, IR_CALL_ABI, args.count - 1);
        return type_prim(TYPE_INT);
    }

    // __sb_hole(b, v): append v to a string builder exactly as an f-string
    // hole {v} would (backs print(a, b, c))
    if (str_eq(name, "__sb_hole"))
    {
        if (args.count != 2) error_at(pos, "__sb_hole(builder, value) takes 2 arguments");
        type_t * sbt = infer_type(g, args[0]);
        if (sbt->kind == TYPE_REF) sbt = sbt->inner;
        ast_node_t * v = args[1];
        ast_node_t * call = has_exact_sb_overload(g, "__sb_add", sbt, v, 0)
            ? synth_call("__sb_add", pos, args[0], v)
            : synth_call("__sb_add", pos, args[0], synth_call("to_str", pos, v));
        return gen_expr(g, call);
    }

    // min(a, b, ...) / max(a, b, ...) on numbers: built in, any count, mixed
    // int / uint / float / char (the result has their common type). structs
    // and other types use whatever min / max overloads are declared.
    if ((str_eq(name, "min") || str_eq(name, "max")) && args.count >= 1)
    {
        bool prim = true;
        type_t * common = 0;
        for (int i = 0; i < args.count && prim; i++)
        {
            if (args[i]->kind == AST_NAMED_ARG) { prim = false; break; }
            type_t * t = infer_type(g, args[i]);
            if (t->kind == TYPE_REF) t = t->inner;
            t = unconst(t);
            if (!is_int_family(t) && t->kind != TYPE_FLOAT) prim = false;
            else common = !common ? t : (type_equal(common, t) ? common : common_type(common, t));
        }
        if (prim)
        {
            bool is_max = str_eq(name, "max");
            int m = alloc_temp(g, 8, common->kind == TYPE_FLOAT);
            int t = alloc_temp(g, 8, common->kind == TYPE_FLOAT);
            ir_op_t better = common->kind == TYPE_FLOAT ? (is_max ? IR_FGT : IR_FLT)
                           : common->kind == TYPE_UINT  ? (is_max ? IR_UGT : IR_ULT)
                           : (is_max ? IR_GT : IR_LT);
            for (int i = 0; i < args.count; i++)
            {
                type_t * at = gen_expr(g, args[i]);
                emit_conversion(g, at, common);
                emit(g, IR_LOCAL_ADDR, i == 0 ? m : t);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
                if (i == 0) continue;
                int skip = new_label(g);
                emit(g, IR_LOCAL_ADDR, t); emit(g, IR_LOAD, 8, common->kind == TYPE_FLOAT);
                emit(g, IR_LOCAL_ADDR, m); emit(g, IR_LOAD, 8, common->kind == TYPE_FLOAT);
                emit(g, better);
                emit(g, IR_JZ, skip);
                emit(g, IR_LOCAL_ADDR, t); emit(g, IR_LOAD, 8, common->kind == TYPE_FLOAT);
                emit(g, IR_LOCAL_ADDR, m);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
                emit(g, IR_LABEL, skip);
            }
            emit(g, IR_LOCAL_ADDR, m);
            emit(g, IR_LOAD, 8, common->kind == TYPE_FLOAT);
            return common;
        }
    }

    // ---- named arguments: f(a, b, name = v) - after all positional ones ----
    list_t<ast_node_t*> vals  = {}; // the argument expressions
    list_t<const char*> names = {}; // each one's name, 0 when positional
    bool any_named = false;
    for (int i = 0; i < args.count; i++)
    {
        bool named = args[i]->kind == AST_NAMED_ARG;
        if (!named && any_named)
            error_at(args[i]->pos, "a positional argument cannot follow a named one");
        any_named |= named;
        push(vals, named ? args[i]->children[0] : args[i]);
        push(names, named ? args[i]->name : (const char*)0);
    }

    // ---- infer argument types (throwaway generation) ----
    list_t<type_t*> arg_types = {};
    list_t<bool>    arg_lvalue = {};
    for (int i = 0; i < vals.count; i++)
    {
        push(arg_types, infer_type(g, vals[i]));
        push(arg_lvalue, is_lvalue_node(g, vals[i]));
    }

    candidate_t cand;
    resolve_overload(*g.sema, name, arg_types, arg_lvalue, ufcs_obj, pos, true, &cand,
                     any_named ? &names : 0);
    func_inst_t * inst = get_instance(*g.sema, cand.node, cand.bindings, pos);

    ast_node_t * params = func_params_node(inst->node);
    int np = inst->param_types.count;
    int * slot = (int*)malloc(sizeof(int) * (size_t)(np + 1));
    if (inst->pack_name) for (int k = 0; k < np; k++) slot[k] = k; // every argument in place
    else map_args(params, any_named ? &names : 0, vals.count, slot);
    bool in_order = true; // every argument sits in its own position
    for (int k = 0; k < np; k++) if (slot[k] >= 0 && slot[k] != k) in_order = false;

    // an f-string argument for a parameter that only reads it stays on the
    // stack (see param_escapes) and its builder is dropped after the call
    bool can_view = find_struct_src(*g.sema, "__sb_t") && strmap_find(g.sema->func_by_name, "__sb_view");
    for (int k = 0; k < np && can_view; k++)
    {
        type_t * pt = inst->param_types[k];
        if (slot[k] >= 0 && vals[slot[k]]->kind == AST_FSTRING
            && pt->kind == TYPE_PTR && pt->inner->kind == TYPE_CHAR
            && !param_escapes(*g.sema, inst->node, k))
            vals[slot[k]]->fs_view = true;
    }
    list_t<const char*> drops = {};

    // an auto-freed block handed to a parameter that keeps or frees it would
    // dangle (or be freed twice) once its block ends
    if (!str_eq(name, "free") && !str_eq(name, "realloc"))
        for (int k = 0; k < np; k++)
        {
            if (slot[k] < 0 || inst->param_types[k]->kind != TYPE_PTR) continue;
            local_t * own = auto_freed_root(g, vals[slot[k]]);
            if (own && param_keeps(*g.sema, inst->node, k))
                error_at(vals[slot[k]]->pos, "'%s' %s, but '%s' keeps or frees its '%s' parameter: "
                         "pass a copy (to_str(%s) for a string)", own->name, auto_free_why(own),
                         name, inst->param_names[k], own->name);
        }

    // arguments run left to right as written, then the defaults left to right.
    // named ones out of parameter order are evaluated into temporaries first.
    int * held = 0;
    if (in_order)
        for (int a = 0; a < vals.count; a++)
        {
            emit_call_arg(g, inst->param_types[a], vals[a], ufcs_obj && a == 0);
            if (vals[a]->fs_view) { push(drops, g.fs_view_builder); vals[a]->fs_view = false; }
        }
    else
    {
        held = (int*)malloc(sizeof(int) * (size_t)np);
        for (int a = 0; a < vals.count; a++)
        {
            int k = 0;
            while (slot[k] != a) k++;
            type_t * pt = inst->param_types[k];
            emit_call_arg(g, pt, vals[a], ufcs_obj && a == 0);
            if (vals[a]->fs_view) { push(drops, g.fs_view_builder); vals[a]->fs_view = false; }
            held[k] = alloc_temp(g, 8, pt->kind == TYPE_FLOAT ? 1 : 0);
            emit(g, IR_LOCAL_ADDR, held[k]);
            emit(g, IR_STORE, 8);
            emit(g, IR_POP);
        }
    }

    for (int k = 0; k < np; k++)
    {
        if (slot[k] >= 0)
        {
            if (held) { emit(g, IR_LOCAL_ADDR, held[k]); emit(g, IR_LOAD, 8); }
            continue;
        }
        // a default value the caller left out, evaluated here at the call
        type_t * pt = inst->param_types[k];
        ast_node_t * dv = params->children[k]->children[1];
        if (dv->kind == AST_INIT_LIST) // pt_t p = {1, 2}
        {
            if (pt->kind != TYPE_STRUCT)
                error_at(dv->pos, "a {...} default needs a struct parameter");
            int tmp = alloc_temp_of(g, pt);
            addr_t target = { IR_LOCAL_ADDR, tmp, false, 0 };
            gen_init_target(g, pt, dv, dv->pos, target);
            emit(g, IR_LOCAL_ADDR, tmp);
            continue;
        }
        type_t * at = gen_expr(g, dv);
        if (pt->kind == TYPE_STRUCT)
        {
            int tmp = alloc_temp_of(g, pt);
            emit(g, IR_LOCAL_ADDR, tmp);
            emit(g, IR_COPY, type_size(pt));
        }
        else emit_conversion(g, at, pt);
    }

    type_t * ret = finish_call(g, inst, np);
    for (int i = 0; i < drops.count; i++) // release the stack f-strings' spill, if any
    {
        gen_expr(g, synth_call("__sb_drop", pos, synth_ident(drops[i], pos)));
        emit(g, IR_POP);
    }

    free(drops.items);
    free(held);
    free(slot);
    free(vals.items);
    free(names.items);
    free(arg_types.items);
    free(arg_lvalue.items);
    return ret;
}

static type_t * gen_call(genfn_t & g, ast_node_t * node)
{
    ast_node_t * callee = node->children[0];
    list_t<ast_node_t*> args = {};
    for (int i = 1; i < node->children.count; i++) push(args, node->children[i]);

    // f(...) where f is a variable holding a function
    if (callee->kind == AST_IDENT)
    {
        local_t * local = find_local(g, callee->name);
        global_var_t * global = local ? 0 : find_global(*g.sema, callee->name);
        type_t * vt = local ? local->type : (global ? global->type : 0);
        if (vt && vt->kind == TYPE_REF) vt = vt->inner;
        if (vt && vt->kind == TYPE_FUNC)
            return gen_call_ptr(g, callee, vt, args, node->pos);
        if (vt && unconst(vt)->kind == TYPE_STRUCT) // f(x) on a struct -> operator()(f, x)
        {
            list_t<ast_node_t*> full = {};
            push(full, callee);
            for (int i = 0; i < args.count; i++) push(full, args[i]);
            type_t * r = gen_call_named(g, "operator()", full, false, node->pos);
            free(full.items);
            free(args.items);
            return r;
        }
        if (vt)
            error_at(node->pos, "'%s' is not a function", callee->name);
        bool is_free = str_eq(callee->name, "free"), is_realloc = str_eq(callee->name, "realloc");
        if ((is_free || is_realloc) && args.count >= 1 && !(node->op && str_eq(node->op, "auto")))
            check_free_arg(g, callee->name, args[0]);
        if (str_eq(callee->name, "alloc") && args.count == 1)
        {
            bool lit;
            int64_t n = const_int(args[0], &lit);
            if (lit && n < 0) error_at(args[0]->pos, "alloc of a negative size (%lld)", (long long)n);
        }
        return gen_call_named(g, callee->name, args, false, node->pos);
    }

    // obj.f(...) / ptr->f(...): field call or ufcs
    if (callee->kind == AST_MEMBER || callee->kind == AST_ARROW)
    {
        ast_node_t * obj = callee->children[0];
        type_t * ot = infer_type(g, obj);
        struct_info_t * info = 0;
        if (ot->kind == TYPE_STRUCT) info = ot->strct;
        else if (ot->kind == TYPE_PTR && ot->inner->kind == TYPE_STRUCT) info = ot->inner->strct;

        if (info)
        {
            field_info_t * field = find_field(info, callee->name);
            if (field && field->type->kind == TYPE_FUNC)
                return gen_call_ptr(g, callee, field->type, args, node->pos);
        }

        // ufcs: v.f(a) -> f(&v, a)      p->f(a) -> f(p, a)
        list_t<ast_node_t*> full = {};
        if (callee->kind == AST_MEMBER && ot->kind != TYPE_PTR)
        {
            ast_node_t * addr = make_node(AST_UNOP, callee->pos);
            addr->op = "&";
            add_child(addr, obj);
            push(full, addr);
        }
        else push(full, obj);
        for (int i = 0; i < args.count; i++) push(full, args[i]);
        type_t * result = gen_call_named(g, callee->name, full, true, node->pos);
        free(full.items);
        free(args.items);
        return result;
    }

    // anything else: an expression producing a function value
    type_t * ft = infer_type(g, callee);
    if (ft->kind != TYPE_FUNC)
        error_at(node->pos, "called value is not a function (type '%s')", type_to_string(ft));
    return gen_call_ptr(g, callee, ft, args, node->pos);
}

// ---- binary operations ------------------------------------------------------

struct binop_kinds_t { const char * op; ir_op_t i, u, f; bool cmp; };

static binop_kinds_t g_binop_kinds[] = {
    { "+",  IR_ADD, IR_ADD,  IR_FADD, false },
    { "-",  IR_SUB, IR_SUB,  IR_FSUB, false },
    { "*",  IR_MUL, IR_MUL,  IR_FMUL, false },
    { "/",  IR_DIV, IR_UDIV, IR_FDIV, false },
    { "%",  IR_MOD, IR_UMOD, IR_NOP,  false },
    { "&",  IR_AND, IR_AND,  IR_NOP,  false },
    { "|",  IR_OR,  IR_OR,   IR_NOP,  false },
    { "^",  IR_XOR, IR_XOR,  IR_NOP,  false },
    { "<<", IR_SHL, IR_SHL,  IR_NOP,  false },
    { ">>", IR_SAR, IR_SHR,  IR_NOP,  false },
    { "==", IR_EQ,  IR_EQ,   IR_FEQ,  true },
    { "!=", IR_NE,  IR_NE,   IR_FNE,  true },
    { "<",  IR_LT,  IR_ULT,  IR_FLT,  true },
    { "<=", IR_LE,  IR_ULE,  IR_FLE,  true },
    { ">",  IR_GT,  IR_UGT,  IR_FGT,  true },
    { ">=", IR_GE,  IR_UGE,  IR_FGE,  true },
};

static binop_kinds_t * find_binop(const char * op)
{
    for (size_t i = 0; i < sizeof(g_binop_kinds) / sizeof(g_binop_kinds[0]); i++)
        if (str_eq(g_binop_kinds[i].op, op)) return &g_binop_kinds[i];
    return 0;
}

// both operands (converted to `common`) are on the stack; emit the operation.
static type_t * emit_binop(genfn_t & g, const char * op, type_t * common, src_pos_t pos)
{
    binop_kinds_t * k = find_binop(op);
    if (!k) error_at(pos, "unsupported operator '%s'", op);
    if (common->kind == TYPE_FLOAT)
    {
        if (k->f == IR_NOP) error_at(pos, "operator '%s' does not apply to floats", op);
        emit(g, k->f);
        return k->cmp ? type_prim(TYPE_BOOL) : type_prim(TYPE_FLOAT);
    }
    bool uns = common->kind == TYPE_UINT || common->kind == TYPE_PTR;
    emit(g, uns ? k->u : k->i);
    if (k->cmp) return type_prim(TYPE_BOOL);
    return common->kind == TYPE_PTR ? common : common;
}

// pick the arithmetic common type of two operand types
static type_t * common_type(type_t * a, type_t * b)
{
    if (a->kind == TYPE_FLOAT || b->kind == TYPE_FLOAT) return type_prim(TYPE_FLOAT);
    if (a->kind == TYPE_PTR) return a;
    if (b->kind == TYPE_PTR) return b;
    if (a->kind == TYPE_FUNC) return a;
    if (b->kind == TYPE_FUNC) return b;
    if (a->kind == TYPE_UINT || b->kind == TYPE_UINT) return type_prim(TYPE_UINT);
    return type_prim(TYPE_INT);
}

// ---- operator overloading ---------------------------------------------------
//
// overloads are ordinary free functions named operator<op>. a struct operand
// turns `a op b` into operator<op>(a, b), `op a` into operator<op>(a),
// v[i] into *operator[](v, i) and v(x) into operator()(v, x).

// does operator<op>(a[, b]) resolve? (types only: generates nothing)
static bool has_operator(genfn_t & g, const char * op, ast_node_t * a, ast_node_t * b)
{
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, infer_type(g, a)); push(lv, is_lvalue_node(g, a));
    if (b) { push(ts, infer_type(g, b)); push(lv, is_lvalue_node(g, b)); }
    candidate_t cand;
    bool ok = resolve_overload(*g.sema, str_format("operator%s", op), ts, lv, false,
                               a->pos, false, &cand);
    free(ts.items);
    free(lv.items);
    return ok;
}

static type_t * gen_operator_call(genfn_t & g, const char * op, ast_node_t * a, ast_node_t * b, src_pos_t pos)
{
    list_t<ast_node_t*> args = {};
    push(args, a);
    if (b) push(args, b);
    type_t * r = gen_call_named(g, str_format("operator%s", op), args, false, pos);
    free(args.items);
    return r;
}

// `lhs` is about to be written: refuse a const target
// the type of an assignment target, without reading it (a freed variable may
// be assigned again). null for an unknown name.
static type_t * target_type(genfn_t & g, ast_node_t * lhs)
{
    if (lhs->kind != AST_IDENT) return infer_type(g, lhs);
    local_t * l = find_local(g, lhs->name);
    global_var_t * gv = l ? 0 : find_global(*g.sema, lhs->name);
    type_t * t = l ? l->type : gv ? gv->type : 0;
    return t && t->kind == TYPE_REF ? t->inner : t;
}

static void check_mutable(genfn_t & g, ast_node_t * lhs, src_pos_t pos)
{
    type_t * t = target_type(g, lhs);
    if (!t)
    {
        if (find_constant(*g.sema, lhs->name))
            error_at(pos, "cannot modify '%s': it is a constant", lhs->name);
        return; // unknown: reported when it is generated
    }
    if (!t->is_const) return;
    ast_node_t * root = lhs;
    while (root->kind == AST_MEMBER || root->kind == AST_INDEX) root = root->children[0];
    if (root->kind == AST_IDENT && root == lhs)
        error_at(pos, "cannot modify '%s': it is const", root->name);
    if (root->kind == AST_IDENT)
        error_at(pos, "cannot modify this: it is part of '%s', which is const (or read only "
                 "through a const pointer / reference)", root->name);
    error_at(pos, "cannot modify this: it is read only (written through a const pointer or "
             "reference)");
}

// generate lhs/rhs with promotion, then the op. handles pointer arithmetic
// and struct operator overloading.
static type_t * gen_binop(genfn_t & g, ast_node_t * node)
{
    const char * op = node->op;
    ast_node_t * lhs = node->children[0];
    ast_node_t * rhs = node->children[1];

    // short circuit && / || (on structs: an overload, both sides evaluated)
    if ((str_eq(op, "&&") || str_eq(op, "||"))
        && infer_type(g, lhs)->kind != TYPE_STRUCT && infer_type(g, rhs)->kind != TYPE_STRUCT)
    {
        bool is_and = str_eq(op, "&&");
        int l_short = new_label(g);
        int l_end   = new_label(g);
        type_t * lt = gen_expr(g, lhs);
        gen_truthy(g, lt);
        emit(g, is_and ? IR_JZ : IR_JNZ, l_short);
        type_t * rt = gen_expr(g, rhs);
        gen_truthy(g, rt);
        emit(g, is_and ? IR_JZ : IR_JNZ, l_short);
        emit(g, IR_PUSH_INT, is_and ? 1 : 0);
        emit(g, IR_JMP, l_end);
        emit(g, IR_LABEL, l_short);
        emit(g, IR_PUSH_INT, is_and ? 0 : 1);
        emit(g, IR_LABEL, l_end);
        return type_prim(TYPE_BOOL);
    }

    type_t * lt = infer_type(g, lhs);
    type_t * rt = infer_type(g, rhs);

    // struct operands -> operator overload:  a + b  ->  operator+(a, b)
    // bytes<N> == bytes<N>: bytewise (unless an overload says otherwise)
    if (is_bytes(lt) && type_equal(lt, rt) && (str_eq(op, "==") || str_eq(op, "!="))
        && !has_operator(g, op, lhs, rhs))
    {
        int n = lt->strct->bytes_n;
        gen_expr(g, lhs);
        gen_expr(g, rhs);
        emit(g, IR_PUSH_INT, n);
        list_t<type_t*> ts = {};
        list_t<bool> lv = {};
        type_t * cp = type_ptr(type_const(type_prim(TYPE_CHAR)));
        push(ts, cp); push(ts, cp); push(ts, type_prim(TYPE_INT));
        push(lv, false); push(lv, false); push(lv, false);
        candidate_t cand;
        resolve_overload(*g.sema, "__mem_eq", ts, lv, false, node->pos, true, &cand);
        func_inst_t * inst = get_instance(*g.sema, cand.node, cand.bindings, node->pos);
        emit(g, IR_CALL, inst->index, 3);
        free(ts.items);
        free(lv.items);
        if (str_eq(op, "!=")) emit(g, IR_LNOT);
        return type_prim(TYPE_BOOL);
    }

    if (lt->kind == TYPE_STRUCT || rt->kind == TYPE_STRUCT)
    {
        // comparisons nobody wrote come from the ones that exist:
        //   a != b  ->  !(a == b)     a > b   ->  b < a
        //   a <= b  ->  !(b < a)      a >= b  ->  !(a < b)
        if (!has_operator(g, op, lhs, rhs))
        {
            const char * via = 0;
            bool swap = false, negate = false;
            if (str_eq(op, "!="))      { via = "==";                }
            else if (str_eq(op, ">"))  { via = "<"; swap = true;    }
            else if (str_eq(op, "<=")) { via = "<"; swap = true;  negate = true; }
            else if (str_eq(op, ">=")) { via = "<";               negate = true; }
            if (str_eq(op, "!=")) negate = true;
            if (via && has_operator(g, via, swap ? rhs : lhs, swap ? lhs : rhs))
            {
                type_t * r = gen_operator_call(g, via, swap ? rhs : lhs, swap ? lhs : rhs, node->pos);
                if (negate)
                {
                    gen_truthy(g, r);
                    emit(g, IR_LNOT);
                    return type_prim(TYPE_BOOL);
                }
                return r;
            }
        }
        return gen_operator_call(g, op, lhs, rhs, node->pos);
    }

    // pointer arithmetic
    bool l_ptr = lt->kind == TYPE_PTR || lt->kind == TYPE_ARRAY;
    bool r_ptr = rt->kind == TYPE_PTR || rt->kind == TYPE_ARRAY;
    if ((l_ptr || r_ptr) && (str_eq(op, "+") || str_eq(op, "-")))
    {
        if (l_ptr && r_ptr) // ptr - ptr => element count
        {
            if (!str_eq(op, "-")) error_at(node->pos, "cannot add two pointers");
            gen_expr(g, lhs);
            gen_expr(g, rhs);
            emit(g, IR_SUB);
            int es = type_size(lt->inner);
            if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_DIV); }
            return type_prim(TYPE_INT);
        }
        ast_node_t * pnode = l_ptr ? lhs : rhs;
        ast_node_t * inode = l_ptr ? rhs : lhs;
        type_t * pt = l_ptr ? lt : rt;
        int es = type_size(pt->inner);
        gen_expr(g, pnode);
        type_t * it = gen_expr(g, inode);
        if (!is_int_family(it)) error_at(inode->pos, "pointer offset must be an integer");
        if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); }
        emit(g, str_eq(op, "+") ? IR_ADD : IR_SUB);
        return pt->kind == TYPE_ARRAY ? type_ptr(pt->inner) : pt;
    }

    if (str_eq(op, "@"))
        error_at(node->pos, "'@' has no built-in meaning: it needs a struct operand and an "
                 "operator@ overload");
    type_t * common = common_type(lt, rt);
    type_t * a = gen_expr(g, lhs);
    if (common->kind == TYPE_FLOAT) emit_conversion(g, a, common);
    type_t * b = gen_expr(g, rhs);
    if (common->kind == TYPE_FLOAT) emit_conversion(g, b, common);
    return emit_binop(g, op, common, node->pos);
}

// ---- assignment / inc-dec ---------------------------------------------------

// store the value on the stack into the address on the stack (value below
// addr); pushes the stored value back. structs use IR_COPY.
static void emit_store(genfn_t & g, type_t * t)
{
    if (t->kind == TYPE_STRUCT || t->kind == TYPE_ARRAY) emit(g, IR_COPY, type_size(t));
    else emit(g, IR_STORE, type_size(t) < 8 ? 1 : 8);
}

// an lvalue whose address can be re-emitted freely: computing it has no side
// effects and nothing else in the expression can change where it points
// (a variable, a reference parameter, or a field of one held by value).
static type_t * pure_lvalue(genfn_t & g, ast_node_t * node, addr_t * out)
{
    if (node->kind == AST_IDENT)
    {
        local_t * local = find_local(g, node->name);
        if (local)
        {
            bool ref = local->type->kind == TYPE_REF;
            *out = { IR_LOCAL_ADDR, local->offset, ref, 0 };
            return ref ? local->type->inner : local->type;
        }
        global_var_t * global = find_global(*g.sema, node->name);
        if (global)
        {
            *out = { IR_GLOBAL_ADDR, global->offset, false, 0 };
            return global->type;
        }
        return 0;
    }
    if (node->kind == AST_MEMBER)
    {
        addr_t base;
        type_t * bt = pure_lvalue(g, node->children[0], &base);
        if (!bt || bt->kind != TYPE_STRUCT) return 0;
        field_info_t * field = find_field(bt->strct, node->name);
        if (!field) return 0;
        base.offset += field->offset;
        *out = base;
        return bt->is_const ? type_const(field->type) : field->type;
    }
    return 0;
}

// a's address for a compound update: re-emitted when pure, otherwise computed
// once and kept in a temporary. returns a's type, address on the stack.
static type_t * gen_update_addr(genfn_t & g, ast_node_t * lhs, addr_t * again)
{
    type_t * t = pure_lvalue(g, lhs, again);
    if (t)
    {
        emit_addr(g, *again);
        return t;
    }
    int tmp = alloc_temp(g, 8);
    t = gen_addr(g, lhs);
    emit(g, IR_LOCAL_ADDR, tmp);
    emit(g, IR_STORE, 8);                       // save the address, keep it pushed
    *again = { IR_LOCAL_ADDR, tmp, true, 0 };
    return t;
}

// can `lhs` only live as long as the current block? (a local, or a field of a
// local struct) - storing an auto-freed block there can't dangle past it
static bool is_local_storage(genfn_t & g, ast_node_t * lhs)
{
    while (lhs->kind == AST_MEMBER) lhs = lhs->children[0];
    if (lhs->kind != AST_IDENT) return false;
    local_t * l = find_local(g, lhs->name);
    return l && l->type->kind != TYPE_REF && l->offset < 0;
}

static type_t * gen_assign(genfn_t & g, ast_node_t * node)
{
    ast_node_t * lhs = node->children[0];
    ast_node_t * rhs = node->children[1];

    // struct targets: operator=(a, b) / operator+=(a, b) when declared
    // (they take the target as T&). a missing operator+= falls back to
    // a = a + b, through operator+.
    type_t * tt = rhs->kind != AST_INIT_LIST ? target_type(g, lhs) : 0;
    if (tt && tt->kind == TYPE_STRUCT)
    {
        if (has_operator(g, node->op, lhs, rhs))
        {
            check_mutable(g, lhs, node->pos);
            return gen_operator_call(g, node->op, lhs, rhs, node->pos);
        }
        if (!str_eq(node->op, "="))
        {
            check_mutable(g, lhs, node->pos);
            char op[4] = {};
            memcpy(op, node->op, strlen(node->op) - 1);
            ast_node_t * target = lhs;
            addr_t pure;
            if (!pure_lvalue(g, lhs, &pure)) // evaluate the target once: p = &lhs
            {
                const char * tmp = str_format("__opt%d", g.frame_size);
                ast_node_t * addr = make_node(AST_UNOP, lhs->pos);
                addr->op = "&";
                add_child(addr, lhs);
                type_t * pt = gen_expr(g, addr);
                local_t * l = add_local(g, tmp, pt, node->pos, true);
                emit(g, IR_LOCAL_ADDR, l->offset);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
                target = make_node(AST_UNOP, lhs->pos);
                target->op = "*";
                add_child(target, synth_ident(tmp, lhs->pos));
            }
            ast_node_t * bin = make_node(AST_BINOP, node->pos);
            bin->op = str_format("%s", op);
            add_child(bin, target);
            add_child(bin, rhs);
            ast_node_t * as = make_node(AST_ASSIGN, node->pos);
            as->op = "=";
            add_child(as, target);
            add_child(as, bin);
            return gen_assign(g, as);
        }
    }
    check_mutable(g, lhs, node->pos);

    if (lhs->kind == AST_IDENT)
        if (local_t * l = find_local(g, lhs->name))
        {
            if (l->auto_free == 'o')
                error_at(node->pos, "'%s' owns a heap block freed when its block ends; it can't be "
                         "reassigned (declare a new variable)", l->name);
            if (l->auto_free == 'd' && !str_eq(node->op, "="))
                error_at(node->pos, "'%s %s' moves '%s', and its 'defer free' would free the wrong "
                         "address", l->name, node->op, l->name);
            if (str_eq(node->op, "="))
            {
                l->freed_in = 0;                       // assigned again: alive
                if (l->auto_free == 'a') l->auto_free = 0; // re-marked below if it still aliases
            }
        }
    if (local_t * own = auto_freed_root(g, rhs))
    {
        ast_node_t * base = lhs;
        while (base->kind == AST_MEMBER) base = base->children[0];
        if (!is_local_storage(g, lhs))
            error_at(rhs->pos, "storing '%s' here leaves a dangling pointer: it %s "
                     "(store a copy, e.g. to_str(%s), or use alloc)", own->name, auto_free_why(own), own->name);
        if (local_depth(g, base->name) > local_depth(g, own->name))
            error_at(rhs->pos, "'%s' outlives '%s', which %s", base->name, own->name, auto_free_why(own));
        if (lhs->kind == AST_IDENT)
            if (local_t * l = find_local(g, lhs->name)) if (!l->auto_free) l->auto_free = 'a';
    }

    if (str_eq(node->op, "="))
    {
        type_t * lt = infer_type(g, lhs);
        if (rhs->kind == AST_INIT_LIST)
        {
            addr_t target;
            if (!pure_lvalue(g, lhs, &target)) // evaluate the address once, up front
            {
                int tmp = alloc_temp(g, 8);
                gen_addr(g, lhs);
                emit(g, IR_LOCAL_ADDR, tmp);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
                target = { IR_LOCAL_ADDR, tmp, true, 0 };
            }
            gen_init_target(g, lt, rhs, node->pos, target);
            emit(g, IR_PUSH_INT, 0); // an init-list assignment has no useful value
            return type_prim(TYPE_INT);
        }
        type_t * rt = gen_expr(g, rhs);
        convert_or_error(g, rt, lt, node->pos);
        gen_addr(g, lhs);
        emit_store(g, lt);
        return lt;
    }

    // compound: a op= b   =>   a = a op b   (a's address evaluated once)
    char op[4] = {};
    memcpy(op, node->op, strlen(node->op) - 1); // "+=" -> "+", "<<=" -> "<<"

    type_t * rt = infer_type(g, rhs);
    addr_t again;
    type_t * lt = gen_update_addr(g, lhs, &again);
    emit(g, IR_LOAD, type_size(lt) < 8 ? 1 : 8, lt->kind == TYPE_FLOAT); // current value

    if (lt->kind == TYPE_PTR) // ptr += n
    {
        type_t * it = gen_expr(g, rhs);
        if (!is_int_family(it)) error_at(rhs->pos, "pointer offset must be an integer");
        int es = type_size(lt->inner);
        if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); }
        if (str_eq(op, "+")) emit(g, IR_ADD);
        else if (str_eq(op, "-")) emit(g, IR_SUB);
        else error_at(node->pos, "operator '%s=' does not apply to pointers", op);
    }
    else
    {
        type_t * common = common_type(lt, rt);
        emit_conversion(g, lt, common);
        type_t * rt2 = gen_expr(g, rhs);
        emit_conversion(g, rt2, common);
        emit_binop(g, op, common, node->pos);
        if (common->kind == TYPE_FLOAT && lt->kind != TYPE_FLOAT) emit(g, IR_F2I);
    }

    emit_addr(g, again);
    emit(g, IR_STORE, type_size(lt) < 8 ? 1 : 8);
    return lt;
}

static type_t * gen_incdec(genfn_t & g, ast_node_t * node, bool postfix)
{
    bool inc = str_eq(node->op, "++");
    if (infer_type(g, node->children[0])->kind == TYPE_STRUCT) // operator++(T& x)
    {
        check_mutable(g, node->children[0], node->pos);
        return gen_operator_call(g, node->op, node->children[0], 0, node->pos);
    }
    check_mutable(g, node->children[0], node->pos);
    if (node->children[0]->kind == AST_IDENT)
        if (local_t * l = find_local(g, node->children[0]->name))
            if (l->auto_free == 'o' || l->auto_free == 'd')
                error_at(node->pos, "'%s%s' moves '%s', which %s: the free would get the wrong "
                         "address (walk a copy: let p = %s)", l->name, node->op, l->name,
                         auto_free_why(l), l->name);

    addr_t again;
    type_t * t = gen_update_addr(g, node->children[0], &again); // stack: [addr]
    if (!is_int_family(t) && t->kind != TYPE_PTR)
        error_at(node->pos, "'%s' needs an integer or pointer operand", node->op);
    int delta = t->kind == TYPE_PTR ? type_size(t->inner) : 1;
    int size  = type_size(t) < 8 ? 1 : 8;

    emit(g, IR_LOAD, size); // stack: [old]
    if (postfix) emit(g, IR_DUP);
    emit(g, IR_PUSH_INT, delta);
    emit(g, inc ? IR_ADD : IR_SUB); // [old?, new]
    emit_addr(g, again);
    emit(g, IR_STORE, size); // stores new, pushes new
    if (postfix) emit(g, IR_POP); // drop new, keep old
    return t;
}

// ---- initializer lists ------------------------------------------------------

// fill the object at `target` from `init`. the target address is re-emitted
// at each store, so it must be side effect free (see addr_t).
static void gen_init_target(genfn_t & g, type_t * type, ast_node_t * init, src_pos_t pos, addr_t target)
{
    if (is_bytes(type) && init->kind == AST_STR_LIT) // bytes<16> name = "bob": zero padded
    {
        if (init->str_len > type_size(type))
            error_at(pos, "the string is %d bytes: it doesn't fit %s", init->str_len, type_to_string(type));
        emit_addr(g, target);
        emit(g, IR_ZERO, type_size(type));
        emit(g, IR_POP);
        if (init->str_len)
        {
            emit(g, IR_PUSH_STR, intern_string(*g.sema, init->str_val, init->str_len));
            emit_addr(g, target);
            emit(g, IR_COPY, init->str_len);
            emit(g, IR_POP);
        }
        return;
    }
    if (init->kind != AST_INIT_LIST) // plain expression initializer
    {
        if (type->kind == TYPE_STRUCT || type->kind == TYPE_ARRAY)
        {
            type_t * vt = gen_expr(g, init);
            if (!type_equal(vt, type))
                error_at(pos, "cannot initialize '%s' from '%s'",
                         type_to_string(type), type_to_string(vt));
            emit_addr(g, target);
            emit(g, IR_COPY, type_size(type));
            emit(g, IR_POP);
        }
        else
        {
            type_t * vt = gen_expr(g, init);
            convert_or_error(g, vt, type, pos);
            emit_addr(g, target);
            emit(g, IR_STORE, type_size(type) < 8 ? 1 : 8);
            emit(g, IR_POP);
        }
        return;
    }

    // zero everything first: {} and {0} mean "all zero", and partial
    // initializers leave the rest zeroed - like modern c++.
    emit_addr(g, target);
    emit(g, IR_ZERO, type_size(type));
    emit(g, IR_POP);

    if (is_bytes(type)) // {1, 2, 0xff}: one byte each
    {
        if (init->children.count > type->strct->bytes_n)
            error_at(init->pos, "too many initializers (%d) for %s", init->children.count, type_to_string(type));
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            if (item->name && item->name[0])
                error_at(item->pos, "designated initializers only apply to structs");
            addr_t at = target;
            at.offset += i;
            gen_init_target(g, type_prim(TYPE_BYTE), item->children[0], item->pos, at);
        }
    }
    else if (type->kind == TYPE_STRUCT)
    {
        struct_info_t * info = type->strct;
        int next_field = 0;
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            field_info_t * field;
            if (item->name && item->name[0]) // {.name = value}
            {
                field = find_field(info, item->name);
                if (!field) error_at(item->pos, "'%s' has no field '%s'", info->name, item->name);
                for (int fi = 0; fi < info->fields.count; fi++)
                    if (&info->fields[fi] == field) next_field = fi + 1;
            }
            else
            {
                if (next_field >= info->fields.count)
                    error_at(item->pos, "too many initializers for '%s'", info->name);
                field = &info->fields[next_field++];
            }
            // `0` in a brace initializer means "leave it zeroed", whatever the
            // field type (this is what makes the classic `= {0}` work).
            ast_node_t * value = item->children[0];
            if (value->kind == AST_INT_LIT && value->int_val == 0) continue;
            addr_t at = target;
            at.offset += field->offset;
            gen_init_target(g, field->type, value, item->pos, at);
        }
    }
    else if (type->kind == TYPE_ARRAY)
    {
        int es = type_size(type->inner);
        if (init->children.count > type->array_size)
            error_at(init->pos, "too many initializers (%d) for array of %d",
                     init->children.count, type->array_size);
        for (int i = 0; i < init->children.count; i++)
        {
            ast_node_t * item = init->children[i];
            if (item->name && item->name[0])
                error_at(item->pos, "designated initializers only apply to structs");
            addr_t at = target;
            at.offset += (int64_t)i * es;
            gen_init_target(g, type->inner, item->children[0], item->pos, at);
        }
    }
    else // scalar with braces: int x = {5}
    {
        if (init->children.count > 1)
            error_at(init->pos, "too many initializers for a scalar");
        if (init->children.count == 1)
            gen_init_target(g, type, init->children[0]->children[0], pos, target);
    }
}

// ---- defer ------------------------------------------------------------------

// emit the pending defers above `base`, newest first, without popping them
// (an early `return` must not steal them from the fallthrough path).
static void gen_defers(genfn_t & g, int base)
{
    if (g.defers.count <= base) return;
    bool saved_in = g.in_defer;
    g.in_defer = true;

    // a defer body cannot break/continue out of enclosing loops
    list_t<int> sb = g.break_labels, sc = g.continue_labels;
    list_t<int> sbd = g.break_defer_base, scd = g.continue_defer_base;
    g.break_labels = {}; g.continue_labels = {};
    g.break_defer_base = {}; g.continue_defer_base = {};

    // a defer's names resolve where it was written, not where it runs: a
    // `return` inside an inner block that declares its own `x` must not
    // change which `x` an outer defer means. (a fresh scope on top keeps
    // anything the defer body declares to this one emission.)
    for (int i = g.defers.count - 1; i >= base; i--)
    {
        scope_t * here = g.scope;
        scope_t * s = allocate<scope_t>(g_arena);
        s->parent = g.defer_scopes[i];
        g.scope = s;
        gen_stmt(g, g.defers[i]);
        g.scope = here;
    }

    free(g.break_labels.items); free(g.continue_labels.items);
    free(g.break_defer_base.items); free(g.continue_defer_base.items);
    g.break_labels = sb; g.continue_labels = sc;
    g.break_defer_base = sbd; g.continue_defer_base = scd;
    g.in_defer = saved_in;
}

// ---- --safe checks ------------------------------------------------------------

// call std's __panic("<what> at file:line") - the caller emits the test/jump.
static void emit_panic_call(genfn_t & g, const char * what, src_pos_t pos)
{
    const char * msg = str_format("%s at %s:%d", what,
                                  pos.file ? pos.file->path : "?", pos.line);
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, type_ptr(type_prim(TYPE_CHAR)));
    push(lv, false);
    candidate_t cand;
    if (resolve_overload(*g.sema, "__panic", ts, lv, false, pos, false, &cand))
    {
        func_inst_t * inst = get_instance(*g.sema, cand.node, cand.bindings, pos);
        emit(g, IR_PUSH_STR, intern_string(*g.sema, msg, (int)strlen(msg)));
        emit(g, IR_CALL, inst->index, 1);
        emit(g, IR_POP);
    }
    free(ts.items);
    free(lv.items);
}

// stack top is a pointer that must not be null (left untouched)
static void emit_null_check(genfn_t & g, src_pos_t pos)
{
    if (!g_safe_mode) return;
    int l_ok = new_label(g);
    emit(g, IR_DUP);
    emit(g, IR_JNZ, l_ok);
    emit_panic_call(g, "null pointer dereference", pos);
    emit(g, IR_LABEL, l_ok);
}

// stack top is an index that must satisfy (uint)idx < size (left untouched)
static void emit_bounds_check(genfn_t & g, int size, src_pos_t pos)
{
    if (!g_safe_mode) return;
    int l_ok = new_label(g);
    emit(g, IR_DUP);
    emit(g, IR_PUSH_INT, size);
    emit(g, IR_ULT);
    emit(g, IR_JNZ, l_ok);
    emit_panic_call(g, "index out of range", pos);
    emit(g, IR_LABEL, l_ok);
}

// ---- ...packs -----------------------------------------------------------------
//
// inside `f(int a, ...args)`: args.len is a constant, args.values[k] (k a
// constant) is the k-th extra argument with its own type, and
// for (v in args) is unrolled once per argument. args.values used as an
// array (a run-time index, or passed on) needs all arguments of one type.

static bool is_pack_ident(genfn_t & g, ast_node_t * n)
{
    return n->kind == AST_IDENT && g.inst && g.inst->pack_name
        && str_eq(n->name, g.inst->pack_name) && !find_local(g, n->name);
}

// args or args.values
static bool is_pack_values(genfn_t & g, ast_node_t * n)
{
    if (is_pack_ident(g, n)) return true;
    return n->kind == AST_MEMBER && str_eq(n->name, "values") && is_pack_ident(g, n->children[0]);
}

static ast_node_t * pack_elem(genfn_t & g, int k, src_pos_t pos)
{
    return synth_ident(str_format("%s#%d", g.inst->pack_name, k), pos);
}

// args.values[k] with a constant k: the element's name, else null
static ast_node_t * pack_index(genfn_t & g, ast_node_t * node)
{
    if (node->kind != AST_INDEX || !is_pack_values(g, node->children[0])) return 0;
    bool ok;
    int64_t k = fold_const(*g.sema, node->children[1], &ok);
    if (!ok) return 0;
    if (k < 0 || k >= g.inst->pack_count)
        error_at(node->pos, "%s.values[%lld]: there %s %d argument(s)", g.inst->pack_name, (long long)k,
                 g.inst->pack_count == 1 ? "is" : "are", g.inst->pack_count);
    return pack_elem(g, (int)k, node->pos);
}

// args.values as a real array (a stack copy): only when every argument has one type
static type_t * gen_pack_array(genfn_t & g, src_pos_t pos)
{
    func_inst_t * in = g.inst;
    int n = in->pack_count;
    if (!n) // no arguments: an empty int array (a loop over it never runs)
    {
        emit(g, IR_LOCAL_ADDR, alloc_temp(g, 8));
        return type_array(type_prim(TYPE_INT), 0);
    }
    type_t * et = in->param_types[in->pack_first];
    for (int k = 1; k < n; k++)
        if (!type_equal(in->param_types[in->pack_first + k], et))
            error_at(pos, "'%s.values' as an array needs arguments of one type (got '%s' and '%s'): "
                     "index it with a constant, or use for (v in %s)", in->pack_name, type_to_string(et),
                     type_to_string(in->param_types[in->pack_first + k]), in->pack_name);
    type_t * at = type_array(et, n);
    int tmp = alloc_temp_of(g, at);
    int es = type_size(et);
    for (int k = 0; k < n; k++)
    {
        gen_expr(g, pack_elem(g, k, pos));
        emit(g, IR_LOCAL_ADDR, tmp + k * es);
        emit_store(g, et);
        emit(g, IR_POP);
    }
    emit(g, IR_LOCAL_ADDR, tmp);
    return at;
}

// for (v in args): the body once per argument, v a reference to it
static void gen_pack_for(genfn_t & g, ast_node_t * node)
{
    ast_node_t * body = node->children[1];
    int l_end = new_label(g);
    push(g.break_labels, l_end);
    push(g.break_defer_base, g.defers.count);
    for (int k = 0; k < g.inst->pack_count; k++)
    {
        push_scope(g);
        int dbase = g.defers.count;
        int l_next = new_label(g);
        push(g.continue_labels, l_next);
        push(g.continue_defer_base, g.defers.count);
        type_t * t = g.inst->param_types[g.inst->pack_first + k];
        local_t * var = add_local(g, node->name, type_ref(t), node->pos);
        int off = var->offset;
        gen_addr(g, pack_elem(g, k, node->pos));
        emit(g, IR_LOCAL_ADDR, off);
        emit(g, IR_STORE, 8);
        emit(g, IR_POP);
        gen_stmt(g, body);
        pop(g.continue_labels);
        pop(g.continue_defer_base);
        emit(g, IR_LABEL, l_next);
        gen_defers(g, dbase);
        g.defers.count = g.defer_scopes.count = dbase;
        pop_scope(g);
    }
    pop(g.break_labels);
    pop(g.break_defer_base);
    emit(g, IR_LABEL, l_end);
}

// ---- lvalues ----------------------------------------------------------------

static type_t * gen_addr(genfn_t & g, ast_node_t * node)
{
    switch (node->kind)
    {
        case AST_IDENT:
        {
            local_t * local = find_local(g, node->name);
            if (local)
            {
                emit(g, IR_LOCAL_ADDR, local->offset);
                if (local->type->kind == TYPE_REF) // references auto-deref
                {
                    emit(g, IR_LOAD, 8);
                    return local->type->inner;
                }
                return local->type;
            }
            global_var_t * global = find_global(*g.sema, node->name);
            if (global)
            {
                emit(g, IR_GLOBAL_ADDR, global->offset);
                return global->type;
            }
            error_at(node->pos, "unknown variable '%s'", node->name);
        }
        case AST_MEMBER:
        case AST_ARROW:
        {
            ast_node_t * obj = node->children[0];
            if (node->kind == AST_MEMBER && is_pack_ident(g, obj))
            {
                if (str_eq(node->name, "values")) return gen_pack_array(g, node->pos);
                error_at(node->pos, "'%s.%s': a ...pack has .len and .values", obj->name, node->name);
            }
            type_t * ot = infer_type(g, obj);
            struct_info_t * info = 0;
            if (node->kind == AST_MEMBER && ot->kind == TYPE_STRUCT)
            {
                info = ot->strct;
                gen_addr(g, obj);
            }
            else if (ot->kind == TYPE_PTR && ot->inner->kind == TYPE_STRUCT)
            {
                info = ot->inner->strct;
                gen_expr(g, obj);
                emit_null_check(g, node->pos);
            }
            else
                error_at(node->pos, "'%s' is not a struct%s", type_to_string(ot),
                         node->kind == AST_ARROW ? " pointer" : "");
            field_info_t * field = find_field(info, node->name);
            if (!field) error_at(node->pos, "'%s' has no field '%s'", info->name, node->name);
            if (field->offset) { emit(g, IR_PUSH_INT, field->offset); emit(g, IR_ADD); }
            // a field of a const struct (or of one behind a const T*) is const
            bool ro = ot->kind == TYPE_PTR ? ot->inner->is_const : ot->is_const;
            return ro ? type_const(field->type) : field->type;
        }
        case AST_INDEX:
        {
            if (ast_node_t * e = pack_index(g, node)) return gen_addr(g, e);
            ast_node_t * base = node->children[0];
            if (is_pack_ident(g, base)) // args[i] == args.values[i]
            {
                ast_node_t * m = make_node(AST_MEMBER, base->pos);
                m->name = "values";
                add_child(m, base);
                base = m;
            }
            type_t * bt = infer_type(g, base);
            type_t * elem;
            if (is_bytes(bt)) // b[i]: the i-th byte
            {
                gen_addr(g, base);
                type_t * it = gen_expr(g, node->children[1]);
                if (!is_int_family(it)) error_at(node->children[1]->pos, "index must be an integer");
                emit_bounds_check(g, bt->strct->bytes_n, node->pos);
                emit(g, IR_ADD);
                return bt->is_const ? type_const(type_prim(TYPE_BYTE)) : type_prim(TYPE_BYTE);
            }
            if (bt->kind == TYPE_STRUCT) // v[i] -> *operator[](v, i)
            {
                type_t * r = gen_operator_call(g, "[]", node->children[0], node->children[1], node->pos);
                if (r->kind == TYPE_PTR) { emit_null_check(g, node->pos); return r->inner; }
                if (r->kind == TYPE_STRUCT) return r;
                error_at(node->pos, "operator[] returns '%s': return a pointer to assign "
                         "through v[i]", type_to_string(r));
            }
            if (bt->kind == TYPE_ARRAY) { gen_addr(g, base); elem = bt->is_const ? type_const(bt->inner) : bt->inner; }
            else if (bt->kind == TYPE_PTR) { gen_expr(g, base); elem = bt->inner; }
            else
            {
                error_at(node->pos, "cannot index '%s'", type_to_string(bt));
                return 0;
            }
            type_t * it = gen_expr(g, node->children[1]);
            if (!is_int_family(it)) error_at(node->children[1]->pos, "index must be an integer");
            if (bt->kind == TYPE_ARRAY) emit_bounds_check(g, bt->array_size, node->pos);
            int es = type_size(elem);
            if (es > 1) { emit(g, IR_PUSH_INT, es); emit(g, IR_MUL); }
            emit(g, IR_ADD);
            return elem;
        }
        case AST_UNOP:
        {
            if (str_eq(node->op, "*"))
            {
                if (infer_type(g, node->children[0])->kind == TYPE_STRUCT) // *p -> *operator*(p)
                {
                    type_t * r = gen_operator_call(g, "*", node->children[0], 0, node->pos);
                    if (r->kind == TYPE_PTR) { emit_null_check(g, node->pos); return r->inner; }
                    if (r->kind == TYPE_STRUCT) return r;
                    error_at(node->pos, "unary operator* returns '%s': return a pointer to assign "
                             "through *p", type_to_string(r));
                }
                type_t * t = gen_expr(g, node->children[0]);
                if (t->kind != TYPE_PTR) error_at(node->pos, "cannot dereference '%s'", type_to_string(t));
                emit_null_check(g, node->pos);
                return t->inner;
            }
            break;
        }
        default: break;
    }
    // fall back: struct rvalues (call results, ternaries) already live at an
    // address, so taking "the address" is just evaluating them.
    type_t * t = gen_expr(g, node);
    if (t->kind == TYPE_STRUCT) return t;
    error_at(node->pos, "expression is not addressable");
    return 0;
}

// ---- lambdas ----------------------------------------------------------------

static type_t * gen_lambda(genfn_t & g, ast_node_t * node)
{
    func_inst_t * inst = get_instance(*g.sema, node, g.bindings, node->pos);
    if (!inst->generated) gen_function(*g.sema, inst); // eager: we need its return type
    emit(g, IR_PUSH_FUNC, inst->index);

    type_t * t = allocate<type_t>(g_arena);
    t->kind  = TYPE_FUNC;
    t->inner = inst->ret ? inst->ret : type_prim(TYPE_VOID);
    for (int i = 0; i < inst->param_types.count; i++) push(t->params, inst->param_types[i]);
    return t;
}

// ---- f-strings --------------------------------------------------------------

static ast_node_t * synth_call(const char * name, src_pos_t pos, ast_node_t * a,
                               ast_node_t * b, ast_node_t * c)
{
    ast_node_t * call = make_node(AST_CALL, pos);
    add_child(call, synth_ident(name, pos));
    add_child(call, a);
    if (b) add_child(call, b);
    if (c) add_child(call, c);
    return call;
}

// does `name(__sb_t &, <arg types>)` exist with an exact match (no conversion)?
static bool has_exact_sb_overload(genfn_t & g, const char * name, type_t * sb,
                                  ast_node_t * v, type_t * extra)
{
    list_t<type_t*> ts = {};
    list_t<bool> lv = {};
    push(ts, sb); push(lv, true);
    type_t * vt = infer_type(g, v);
    if (vt->kind == TYPE_REF) vt = vt->inner;
    push(ts, vt); push(lv, is_lvalue_node(g, v));
    if (extra) { push(ts, extra); push(lv, false); }
    candidate_t cand;
    // exact, or text that only gains a const (char*, char[n], bytes<N> -> const char*)
    bool text = ((vt->kind == TYPE_PTR || vt->kind == TYPE_ARRAY) && unconst(vt->inner)->kind == TYPE_CHAR)
             || is_bytes(vt);
    bool ok = resolve_overload(*g.sema, name, ts, lv, false, v->pos, false, &cand)
           && (cand.cost == 0 || (text && cand.cost == 1));
    free(ts.items);
    free(lv.items);
    return ok;
}

static type_t * gen_fstring(genfn_t & g, ast_node_t * node)
{
    // with std: one builder, every piece appended in order, one allocation
    //   f"x = {x}!"  =>  __sb_t b; __sb_put(b, "x = ", 4); __sb_add(b, x);
    //                    __sb_put(b, "!", 1); __sb_finish(b)
    // built-in types format straight into the builder (and {x:spec} through
    // __sb_fmt); anything else goes through its to_str / format.
    ast_node_t * sb_src = find_struct_src(*g.sema, "__sb_t");
    if (sb_src)
    {
        list_t<type_t*> none = {};
        type_t * sbt = type_struct(instantiate_struct(*g.sema, sb_src, none, node->pos));
        const char * name = str_format("__fs%d", g.sema->fstring_count++);
        local_t * b = add_local(g, name, sbt, node->pos, true);
        emit(g, IR_LOCAL_ADDR, b->offset);
        emit(g, IR_ZERO, type_size(sbt));
        emit(g, IR_POP);
        src_pos_t pos = node->pos;
        type_t * str = type_ptr(type_prim(TYPE_CHAR));
        for (int i = 0; i < node->children.count; i++)
        {
            ast_node_t * part = node->children[i];
            ast_node_t * call;
            if (part->kind == AST_STR_LIT)
            {
                if (!part->str_len) continue;
                ast_node_t * n = make_node(AST_INT_LIT, pos);
                n->int_val = part->str_len;
                call = synth_call("__sb_put", pos, synth_ident(name, pos), part, n);
            }
            else if (part->kind == AST_CALL && part->op && str_eq(part->op, "fspec"))
            {
                ast_node_t * v = part->children[1], * spec = part->children[2];
                if (has_exact_sb_overload(g, "__sb_fmt", sbt, v, str))
                    call = synth_call("__sb_fmt", pos, synth_ident(name, pos), v, spec);
                else
                    call = synth_call("__sb_add", pos, synth_ident(name, pos), part);
            }
            else if (has_exact_sb_overload(g, "__sb_add", sbt, part, 0))
                call = synth_call("__sb_add", pos, synth_ident(name, pos), part);
            else
                call = synth_call("__sb_add", pos, synth_ident(name, pos), synth_call("to_str", pos, part));
            gen_expr(g, call);
            emit(g, IR_POP);
        }
        if (node->fs_view) // the caller drops the builder after its call
        {
            g.fs_view_builder = name;
            return gen_expr(g, synth_call("__sb_view", pos, synth_ident(name, pos)));
        }
        return gen_expr(g, synth_call("__sb_finish", pos, synth_ident(name, pos)));
    }

    // without std: f"x = {x}!"  =>  concat(concat("x = ", to_str(x)), "!")
    ast_node_t * acc = 0;
    for (int i = 0; i < node->children.count; i++)
    {
        ast_node_t * part = node->children[i];
        if (part->kind != AST_STR_LIT)
        {
            ast_node_t * call = make_node(AST_CALL, part->pos);
            add_child(call, synth_ident("to_str", part->pos));
            add_child(call, part);
            part = call;
        }
        if (!acc) { acc = part; continue; }
        ast_node_t * call = make_node(AST_CALL, part->pos);
        add_child(call, synth_ident("concat", part->pos));
        add_child(call, acc);
        add_child(call, part);
        acc = call;
    }
    gen_expr(g, acc);
    return type_ptr(type_prim(TYPE_CHAR));
}

// ---- expressions ------------------------------------------------------------

static type_t * gen_expr_now(genfn_t & g, ast_node_t * node)
{
    if (node->kind == AST_INDEX) // pt_t[n] / T[n]: a heap array, not indexing
        if (ast_node_t * et = index_as_type(g, node))
            return gen_new_array(g, et, node->children[1], node->pos);
    switch (node->kind)
    {
        case AST_INT_LIT:
            emit(g, IR_PUSH_INT, node->int_val);
            return type_prim(node->op && str_eq(node->op, "u") ? TYPE_UINT : TYPE_INT);

        case AST_FLOAT_LIT:
        {
            int64_t bits;
            memcpy(&bits, &node->float_val, 8);
            emit(g, IR_PUSH_INT, bits);
            return type_prim(TYPE_FLOAT);
        }

        case AST_BOOL_LIT:
            emit(g, IR_PUSH_INT, node->int_val);
            return type_prim(TYPE_BOOL);

        case AST_NULL_LIT:
            emit(g, IR_PUSH_INT, 0);
            return type_ptr(type_prim(TYPE_VOID));

        case AST_STR_LIT:
            emit(g, IR_PUSH_STR, intern_string(*g.sema, node->str_val, node->str_len));
            return type_ptr(type_prim(TYPE_CHAR));

        case AST_FSTRING:
            return gen_fstring(g, node);

        case AST_NEW_ARRAY:
            return gen_new_array(g, node->children[0], node->children[1], node->pos);

        case AST_NAMED_ARG:
            error_at(node->pos, "named argument '%s = ...' needs a call to a declared function "
                     "(not a builtin or a function value)", node->name);

        case AST_IDENT:
        {
            local_t * local = find_local(g, node->name);
            global_var_t * global = local ? 0 : find_global(*g.sema, node->name);
            if (local && local->freed_in)
                error_at(node->pos, "use of '%s' after free (freed on line %d)", node->name, local->freed_line);
            if (local || global)
            {
                type_t * t = gen_addr(g, node);
                return load_value(g, t);
            }
            if (is_pack_ident(g, node))
                error_at(node->pos, "'%s' is the function's ...pack: use %s.len, %s.values[i] "
                         "or for (v in %s)", node->name, node->name, node->name, node->name);
            constant_t * c = find_constant(*g.sema, node->name); // enum member
            if (c)
            {
                emit(g, IR_PUSH_INT, c->value);
                return type_prim(TYPE_INT);
            }
            // maybe a function used as a value (the first declaration with the name)
            int * first = strmap_find(g.sema->func_by_name, node->name);
            for (int i = first ? *first : -1; i >= 0; i = -1)
            {
                ast_node_t * fn = g.sema->func_srcs[i];
                if (fn->template_params.count || is_variadic(fn))
                    error_at(node->pos, "cannot take the address of %s '%s' "
                             "(call it, or wrap it in a lambda)",
                             is_variadic(fn) ? "variadic function" : "template", node->name);
                list_t<binding_t> none = {};
                func_inst_t * inst = get_instance(*g.sema, fn, none, node->pos);
                emit(g, IR_PUSH_FUNC, inst->index);
                type_t * t = allocate<type_t>(g_arena);
                t->kind  = TYPE_FUNC;
                t->inner = inst->ret;
                for (int k = 0; k < inst->param_types.count; k++) push(t->params, inst->param_types[k]);
                return t;
            }
            error_at(node->pos, "unknown identifier '%s'", node->name);
        }

        case AST_MEMBER: case AST_ARROW: case AST_INDEX:
        {
            if (node->kind == AST_MEMBER && is_pack_ident(g, node->children[0]) && str_eq(node->name, "len"))
            {
                emit(g, IR_PUSH_INT, g.inst->pack_count);
                return type_prim(TYPE_INT);
            }
            if (ast_node_t * e = pack_index(g, node)) return gen_expr(g, e);
            if (node->kind == AST_INDEX && infer_type(g, node->children[0])->kind == TYPE_STRUCT
                && !is_bytes(infer_type(g, node->children[0])))
            {
                type_t * r = gen_operator_call(g, "[]", node->children[0], node->children[1], node->pos);
                if (r->kind != TYPE_PTR) return r; // operator[] returning a value
                emit_null_check(g, node->pos);
                return load_value(g, r->inner);
            }
            type_t * t = gen_addr(g, node);
            return load_value(g, t);
        }

        case AST_CALL:    return gen_call(g, node);
        case AST_BINOP:   return gen_binop(g, node);
        case AST_ASSIGN:  return gen_assign(g, node);
        case AST_LAMBDA:  return gen_lambda(g, node);
        case AST_POSTOP:  return gen_incdec(g, node, true);

        case AST_UNOP:
        {
            const char * op = node->op;
            if (str_eq(op, "&"))
            {
                type_t * t = gen_addr(g, node->children[0]);
                return type_ptr(t);
            }
            if (str_eq(op, "*"))
            {
                if (infer_type(g, node->children[0])->kind == TYPE_STRUCT)
                {
                    type_t * r = gen_operator_call(g, "*", node->children[0], 0, node->pos);
                    if (r->kind != TYPE_PTR) return r;
                    emit_null_check(g, node->pos);
                    return load_value(g, r->inner);
                }
                type_t * t = gen_addr(g, node); // gen_addr handles the deref
                return load_value(g, t);
            }
            if (str_eq(op, "++") || str_eq(op, "--"))
                return gen_incdec(g, node, false);
            if (infer_type(g, node->children[0])->kind == TYPE_STRUCT) // -v -> operator-(v)
                return gen_operator_call(g, op, node->children[0], 0, node->pos);

            type_t * t = gen_expr(g, node->children[0]);
            if (str_eq(op, "-"))
            {
                if (t->kind == TYPE_FLOAT) { emit(g, IR_FNEG); return t; }
                if (!is_int_family(t)) error_at(node->pos, "cannot negate '%s'", type_to_string(t));
                emit(g, IR_NEG);
                return t->kind == TYPE_UINT ? t : type_prim(TYPE_INT);
            }
            if (str_eq(op, "!"))
            {
                gen_truthy(g, t);
                emit(g, IR_LNOT);
                return type_prim(TYPE_BOOL);
            }
            if (str_eq(op, "~"))
            {
                if (!is_int_family(t)) error_at(node->pos, "'~' needs an integer");
                emit(g, IR_BNOT);
                return t;
            }
            error_at(node->pos, "unsupported unary operator '%s'", op);
        }

        case AST_TERNARY:
        {
            int l_else = new_label(g);
            int l_end  = new_label(g);
            gen_branch(g, node->children[0], l_else, false);

            type_t * at = infer_type(g, node->children[1]);
            type_t * bt = infer_type(g, node->children[2]);
            type_t * common = at;
            if (!type_equal(at, bt))
            {
                if ((at->kind == TYPE_FLOAT || bt->kind == TYPE_FLOAT)
                    && (is_int_family(at) || at->kind == TYPE_FLOAT)
                    && (is_int_family(bt) || bt->kind == TYPE_FLOAT))
                    common = type_prim(TYPE_FLOAT);
                else if (is_int_family(at) && is_int_family(bt))
                    common = common_type(at, bt);
                else if (at->kind == TYPE_PTR && bt->kind == TYPE_PTR)
                    common = at->inner->kind == TYPE_VOID ? bt : at;
                else
                    error_at(node->pos, "ternary branches have different types ('%s' vs '%s')",
                             type_to_string(at), type_to_string(bt));
            }
            type_t * t1 = gen_expr(g, node->children[1]);
            emit_conversion(g, t1, common);
            emit(g, IR_JMP, l_end);
            emit(g, IR_LABEL, l_else);
            type_t * t2 = gen_expr(g, node->children[2]);
            emit_conversion(g, t2, common);
            emit(g, IR_LABEL, l_end);
            return common;
        }

        case AST_CAST:
        {
            type_t * to = resolve_type(*g.sema, node->children[0], g.bindings);
            type_t * from = gen_expr(g, node->children[1]);
            if (type_equal(from, to)) return to;
            if (to->kind == TYPE_FLOAT)
            {
                if (is_int_family(from)) emit(g, from->kind == TYPE_UINT ? IR_U2F : IR_I2F);
                else if (from->kind != TYPE_FLOAT) error_at(node->pos, "cannot cast '%s' to float", type_to_string(from));
                return to;
            }
            if (from->kind == TYPE_FLOAT)
            {
                if (!is_int_family(to)) error_at(node->pos, "cannot cast float to '%s'", type_to_string(to));
                emit(g, IR_F2I);
                if (to->kind == TYPE_CHAR || to->kind == TYPE_BYTE) { emit(g, IR_PUSH_INT, 0xff); emit(g, IR_AND); }
                return to;
            }
            if (to->kind == TYPE_STRUCT || from->kind == TYPE_STRUCT)
                error_at(node->pos, "cannot cast between struct types");
            if ((to->kind == TYPE_CHAR || to->kind == TYPE_BYTE) && type_size(from) > 1) { emit(g, IR_PUSH_INT, 0xff); emit(g, IR_AND); }
            if (to->kind == TYPE_BOOL) { emit(g, IR_PUSH_INT, 0); emit(g, IR_NE); }
            return to; // int <-> uint <-> ptr conversions are free
        }

        case AST_SIZEOF:
        {
            type_t * t = resolve_type(*g.sema, node->children[0], g.bindings);
            emit(g, IR_PUSH_INT, type_size(t));
            return type_prim(TYPE_INT);
        }

        case AST_TUPLE_LIT: // (a, b) -> a value of the anonymous struct "(A, B)"
        {
            list_t<type_t*> types = {};
            for (int i = 0; i < node->children.count; i++)
            {
                type_t * t = infer_type(g, node->children[i]);
                if (t->kind == TYPE_REF) t = t->inner;
                if (t->kind == TYPE_VOID)
                    error_at(node->children[i]->pos, "tuple elements cannot be void");
                push(types, t);
            }
            type_t * tt = tuple_type(*g.sema, types);
            free(types.items);

            struct_info_t * info = tt->strct;
            int tmp = alloc_temp_of(g, tt);
            for (int i = 0; i < node->children.count; i++)
            {
                field_info_t & f = info->fields[i];
                type_t * t = gen_expr(g, node->children[i]);
                if (f.type->kind == TYPE_STRUCT || f.type->kind == TYPE_ARRAY)
                {
                    emit(g, IR_LOCAL_ADDR, tmp + f.offset);
                    emit(g, IR_COPY, type_size(f.type));
                }
                else
                {
                    emit_conversion(g, t, f.type);
                    emit(g, IR_LOCAL_ADDR, tmp + f.offset);
                    emit(g, IR_STORE, type_size(f.type) < 8 ? 1 : 8);
                }
                emit(g, IR_POP);
            }
            emit(g, IR_LOCAL_ADDR, tmp);
            return tt;
        }

        case AST_INIT_LIST:
            error_at(node->pos, "initializer lists are only valid as initializers "
                     "(let has no target type to build)");

        default:
            error_at(node->pos, "invalid expression");
    }
    return 0;
}

// ---- statements -------------------------------------------------------------

// an expression evaluated only for its effects. `x++` whose old value nobody
// reads is the same as `++x`, which needs no copy of the old value.
static void gen_discarded(genfn_t & g, ast_node_t * expr)
{
    if (expr->kind == AST_POSTOP) gen_incdec(g, expr, false);
    else gen_expr(g, expr);
    emit(g, IR_POP);
}

static void gen_var_stmt(genfn_t & g, ast_node_t * node)
{
    ast_node_t * type_node = node->children[0];
    ast_node_t * init = node->children.count > 1 ? node->children[1] : 0;

    type_t * type;
    if (type_node->kind == AST_NOP) // let: infer
    {
        if (!init || init->kind == AST_INIT_LIST)
            error_at(node->pos, "'let %s' cannot infer a type from an initializer list "
                     "(name the type instead)", node->name);
        type = infer_type(g, init);
        if (type->kind == TYPE_VOID) error_at(node->pos, "cannot infer 'void' for '%s'", node->name);
        if (type->kind == TYPE_REF)  type = type->inner;
        type = unconst(type); // let copies the value: the copy is writable
        if (node->op && str_eq(node->op, "const")) type = type_const(type);
    }
    else
    {
        type = resolve_type(*g.sema, type_node, g.bindings);
        if (type->kind == TYPE_ARRAY && type->array_size == 0)
        {
            if (!init || init->kind != AST_INIT_LIST)
                error_at(node->pos, "array '%s[]' needs an initializer list to size it", node->name);
            type = type_array(type->inner, init->children.count);
        }
        if (type->kind == TYPE_VOID || type->kind == TYPE_REF)
            error_at(node->pos, "variables cannot be of type '%s'", type_to_string(type));
        if (type->is_const && !init)
            error_at(node->pos, "const '%s' needs an initializer", node->name);
    }

    bool owns = is_owning_expr(g, init);
    bool alias = !owns && init && init->kind != AST_INIT_LIST && auto_freed_root(g, init);
    local_t * local = add_local(g, node->name, type, node->pos);
    if (owns) local->auto_free = 'o';
    if (alias) local->auto_free = 'a'; // let p = s: same rules, but it may move

    if (init)
    {
        addr_t target = { IR_LOCAL_ADDR, local->offset, false, 0 };
        gen_init_target(g, type, init, node->pos, target);
    }
    else // everything is zero initialized: no uninitialized memory, ever.
    {
        emit(g, IR_LOCAL_ADDR, local->offset);
        emit(g, IR_ZERO, type_size(type) < 8 ? 8 : type_size(type));
        emit(g, IR_POP);
    }

    if (owns) // freed when the block ends, on every way out: an implicit defer
    {
        ast_node_t * call = synth_call("free", node->pos, synth_ident(node->name, node->pos));
        call->op = "auto";
        ast_node_t * stmt = make_node(AST_EXPR_STMT, node->pos);
        add_child(stmt, call);
        push(g.defers, stmt);
        push(g.defer_scopes, g.scope);
    }
}

static void gen_switch(genfn_t & g, ast_node_t * node)
{
    type_t * vt = infer_type(g, node->children[0]);
    bool is_string = vt->kind == TYPE_PTR && vt->inner->kind == TYPE_CHAR;
    if (!is_int_family(vt) && !is_string && vt->kind != TYPE_PTR)
        error_at(node->pos, "cannot switch on '%s'", type_to_string(vt));

    int tmp = alloc_temp(g, 8);
    gen_expr(g, node->children[0]);
    emit(g, IR_LOCAL_ADDR, tmp);
    emit(g, IR_STORE, 8);
    emit(g, IR_POP);

    int l_end = new_label(g);
    int l_default = -1;
    list_t<int> body_labels = {};

    // tests, in order
    for (int i = 1; i < node->children.count; i++)
    {
        ast_node_t * c = node->children[i];
        int label = new_label(g);
        push(body_labels, label);
        if (c->kind == AST_DEFAULT) { l_default = label; continue; }

        emit(g, IR_LOCAL_ADDR, tmp);
        emit(g, IR_LOAD, 8);
        type_t * ct = gen_expr(g, c->children[0]);
        if (is_string)
        {
            if (ct->kind != TYPE_PTR || ct->inner->kind != TYPE_CHAR)
                error_at(c->pos, "case label must be a string here");
            list_t<type_t*> ts = {};
            list_t<bool> lv = {};
            push(ts, vt); push(ts, vt);
            push(lv, false); push(lv, false);
            candidate_t cand;
            resolve_overload(*g.sema, "str_eq", ts, lv, false, c->pos, true, &cand);
            func_inst_t * inst = get_instance(*g.sema, cand.node, cand.bindings, c->pos);
            emit(g, IR_CALL, inst->index, 2);
            free(ts.items); free(lv.items);
        }
        else
        {
            emit_conversion(g, ct, common_type(vt, ct));
            emit(g, IR_EQ);
        }
        emit(g, IR_JNZ, label);
    }
    emit(g, IR_JMP, l_default >= 0 ? l_default : l_end);

    // bodies, in order (fallthrough works like c). a defer in a case body
    // belongs to that body: it runs when control leaves it - break, return,
    // or falling through into the next case - and only if it was reached.
    // (variables still share the switch's scope.)
    push(g.break_labels, l_end);
    push(g.break_defer_base, g.defers.count);
    for (int i = 1; i < node->children.count; i++)
    {
        ast_node_t * c = node->children[i];
        emit(g, IR_LABEL, body_labels[i - 1]);
        int dbase = g.defers.count;
        int first_stmt = c->kind == AST_CASE ? 1 : 0;
        for (int s = first_stmt; s < c->children.count; s++)
            gen_stmt(g, c->children[s]);
        gen_defers(g, dbase);
        g.defers.count = g.defer_scopes.count = dbase;
    }
    pop(g.break_labels);
    pop(g.break_defer_base);
    emit(g, IR_LABEL, l_end);
    free(body_labels.items);
}

static void gen_stmt(genfn_t & g, ast_node_t * node)
{
    switch (node->kind)
    {
        case AST_NOP: return;

        case AST_BLOCK:
        {
            bool scoped = !(node->op && str_eq(node->op, "no_scope"));
            int dbase = g.defers.count;
            if (scoped) push_scope(g);
            for (int i = 0; i < node->children.count; i++)
            {
                ast_node_t * st = node->children[i];
                gen_stmt(g, st);
                // `free(x)` as a statement: x is dead for the rest of this block
                // (until it is assigned again)
                ast_node_t * e = st->kind == AST_EXPR_STMT ? st->children[0] : 0;
                if (e && e->kind == AST_CALL && e->children[0]->kind == AST_IDENT
                    && str_eq(e->children[0]->name, "free") && e->children.count == 2
                    && e->children[1]->kind == AST_IDENT)
                    if (local_t * l = find_local(g, e->children[1]->name))
                    { l->freed_in = g.scope; l->freed_line = e->pos.line; }
            }
            if (scoped)
            {
                gen_defers(g, dbase);       // scope exit: run this block's defers
                g.defers.count = g.defer_scopes.count = dbase;
            }
            for (scope_t * s = g.scope; s; s = s->parent) // frees made here end here
                for (int k = 0; k < s->locals.count; k++)
                    if (s->locals[k].freed_in == g.scope) s->locals[k].freed_in = 0;
            if (scoped) pop_scope(g);
            return;
        }

        case AST_DEFER:
            if (g.in_defer) error_at(node->pos, "defer inside defer is not allowed");
            {
                ast_node_t * st = node->children[0];
                ast_node_t * e = st->kind == AST_EXPR_STMT ? st->children[0] : st;
                if (e->kind == AST_CALL && e->children[0]->kind == AST_IDENT
                    && str_eq(e->children[0]->name, "free") && e->children.count == 2)
                {
                    check_free_arg(g, "free", e->children[1]); // also catches a second defer free
                    if (e->children[1]->kind == AST_IDENT)
                        if (local_t * l = find_local(g, e->children[1]->name)) l->auto_free = 'd';
                    e->op = "auto"; // checked here; runs at scope exit
                }
            }
            push(g.defers, node->children[0]);
            push(g.defer_scopes, g.scope);
            return;

        case AST_VAR: gen_var_stmt(g, node); return;

        case AST_LET_TUPLE: // let x, y = get_pos()
        {
            type_t * t = gen_expr(g, node->children[0]); // tuple address
            if (!is_tuple(t))
                error_at(node->pos, "'let a, b = ...' needs a call returning "
                         "multiple values (got '%s')", type_to_string(t));
            struct_info_t * info = t->strct;
            if (info->fields.count != node->template_params.count)
                error_at(node->pos, "call returns %d values, but %d names given",
                         info->fields.count, node->template_params.count);

            int tmp = alloc_temp(g, 8);
            emit(g, IR_LOCAL_ADDR, tmp);
            emit(g, IR_STORE, 8); // save the tuple address
            emit(g, IR_POP);

            for (int i = 0; i < info->fields.count; i++)
            {
                field_info_t & f = info->fields[i];
                local_t * local = add_local(g, node->template_params[i], f.type, node->pos);
                emit(g, IR_LOCAL_ADDR, tmp);
                emit(g, IR_LOAD, 8);
                if (f.offset) { emit(g, IR_PUSH_INT, f.offset); emit(g, IR_ADD); }
                if (f.type->kind == TYPE_STRUCT || f.type->kind == TYPE_ARRAY)
                {
                    emit(g, IR_LOCAL_ADDR, local->offset);
                    emit(g, IR_COPY, type_size(f.type));
                }
                else
                {
                    emit(g, IR_LOAD, type_size(f.type) < 8 ? 1 : 8, f.type->kind == TYPE_FLOAT);
                    emit(g, IR_LOCAL_ADDR, local->offset);
                    emit(g, IR_STORE, type_size(f.type) < 8 ? 1 : 8);
                }
                emit(g, IR_POP);
            }
            return;
        }

        case AST_EXPR_STMT:
            gen_discarded(g, node->children[0]);
            return;

        case AST_IF:
        {
            int l_else = new_label(g);
            int l_end  = new_label(g);
            gen_branch(g, node->children[0], l_else, false);
            gen_stmt(g, node->children[1]);
            emit(g, IR_JMP, l_end);
            emit(g, IR_LABEL, l_else);
            if (node->children.count > 2) gen_stmt(g, node->children[2]);
            emit(g, IR_LABEL, l_end);
            return;
        }

        // loops are rotated: one jump to the condition at the bottom, which
        // then branches back to the body - one conditional jump per iteration.
        case AST_WHILE:
        {
            int l_body = new_label(g);
            int l_cond = new_label(g);
            int l_end  = new_label(g);
            emit(g, IR_JMP, l_cond);
            emit(g, IR_LABEL, l_body);
            push(g.break_labels, l_end);
            push(g.continue_labels, l_cond);
            push(g.break_defer_base, g.defers.count);
            push(g.continue_defer_base, g.defers.count);
            gen_stmt(g, node->children[1]);
            pop(g.break_labels);
            pop(g.continue_labels);
            pop(g.break_defer_base);
            pop(g.continue_defer_base);
            emit(g, IR_LABEL, l_cond);
            gen_branch(g, node->children[0], l_body, true);
            emit(g, IR_LABEL, l_end);
            return;
        }

        case AST_FOR_IN:
        {
            if (!str_eq(node->op, "range") && is_pack_values(g, node->children[0]))
            {
                gen_pack_for(g, node);
                return;
            }
            push_scope(g);
            int dbase = g.defers.count;
            int l_body = new_label(g);
            int l_cond = new_label(g);
            int l_inc  = new_label(g);
            int l_end  = new_label(g);
            bool range = str_eq(node->op, "range");
            ast_node_t * body = node->children[range ? 2 : 1];

            local_t * var = 0;
            int end_tmp = alloc_temp(g, 8);   // range end / array base
            int idx_tmp = alloc_temp(g, 8);   // array index

            int elem_size = 0, count = 0;
            if (range) // for (i in a..b)
            {
                var = add_local(g, node->name, type_prim(TYPE_INT), node->pos);
                type_t * st = gen_expr(g, node->children[0]);
                if (!is_int_family(st)) error_at(node->pos, "range bounds must be integers");
                emit(g, IR_LOCAL_ADDR, var->offset);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
                type_t * et = gen_expr(g, node->children[1]); // end, evaluated once
                if (!is_int_family(et)) error_at(node->pos, "range bounds must be integers");
                emit(g, IR_LOCAL_ADDR, end_tmp);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
            }
            else // for (x in arr): x is a reference to each element
            {
                type_t * at = infer_type(g, node->children[0]);
                if (is_bytes(at)) // for (b in raw): each byte, as a char&
                {
                    type_t * arr = type_array(type_prim(TYPE_BYTE), at->strct->bytes_n);
                    at = at->is_const ? type_const(arr) : arr;
                }
                if (at->kind != TYPE_ARRAY)
                    error_at(node->pos, "for-in iterates fixed size arrays or a..b "
                             "ranges (got '%s')", type_to_string(at));
                elem_size = type_size(at->inner);
                count = at->array_size;
                var = add_local(g, node->name, type_ref(at->is_const ? type_const(at->inner) : at->inner), node->pos);
                gen_addr(g, node->children[0]);
                emit(g, IR_LOCAL_ADDR, end_tmp);  // array base
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
                emit(g, IR_PUSH_INT, 0);
                emit(g, IR_LOCAL_ADDR, idx_tmp);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
            }

            emit(g, IR_JMP, l_cond);
            emit(g, IR_LABEL, l_body);
            if (!range) // x = &base[idx]
            {
                emit(g, IR_LOCAL_ADDR, end_tmp);
                emit(g, IR_LOAD, 8);
                emit(g, IR_LOCAL_ADDR, idx_tmp);
                emit(g, IR_LOAD, 8);
                if (elem_size > 1) { emit(g, IR_PUSH_INT, elem_size); emit(g, IR_MUL); }
                emit(g, IR_ADD);
                emit(g, IR_LOCAL_ADDR, var->offset);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
            }

            push(g.break_labels, l_end);
            push(g.continue_labels, l_inc);
            push(g.break_defer_base, g.defers.count);
            push(g.continue_defer_base, g.defers.count);
            gen_stmt(g, body);
            pop(g.break_labels);
            pop(g.continue_labels);
            pop(g.break_defer_base);
            pop(g.continue_defer_base);

            emit(g, IR_LABEL, l_inc);
            {
                int slot = range ? var->offset : idx_tmp;
                emit(g, IR_LOCAL_ADDR, slot);
                emit(g, IR_LOAD, 8);
                emit(g, IR_PUSH_INT, 1);
                emit(g, IR_ADD);
                emit(g, IR_LOCAL_ADDR, slot);
                emit(g, IR_STORE, 8);
                emit(g, IR_POP);
            }
            emit(g, IR_LABEL, l_cond);
            if (range)
            {
                emit(g, IR_LOCAL_ADDR, var->offset);
                emit(g, IR_LOAD, 8);
                emit(g, IR_LOCAL_ADDR, end_tmp);
                emit(g, IR_LOAD, 8);
            }
            else
            {
                emit(g, IR_LOCAL_ADDR, idx_tmp);
                emit(g, IR_LOAD, 8);
                emit(g, IR_PUSH_INT, count);
            }
            emit(g, IR_LT);
            emit(g, IR_JNZ, l_body);
            emit(g, IR_LABEL, l_end);
            gen_defers(g, dbase);
            g.defers.count = g.defer_scopes.count = dbase;
            pop_scope(g);
            return;
        }

        case AST_FOR:
        {
            push_scope(g);
            int dbase = g.defers.count;
            gen_stmt(g, node->children[0]); // init
            int l_body = new_label(g);
            int l_cond = new_label(g);
            int l_inc  = new_label(g);
            int l_end  = new_label(g);
            emit(g, IR_JMP, l_cond);
            emit(g, IR_LABEL, l_body);
            push(g.break_labels, l_end);
            push(g.continue_labels, l_inc);
            push(g.break_defer_base, g.defers.count);
            push(g.continue_defer_base, g.defers.count);
            gen_stmt(g, node->children[3]); // body
            pop(g.break_labels);
            pop(g.continue_labels);
            pop(g.break_defer_base);
            pop(g.continue_defer_base);
            emit(g, IR_LABEL, l_inc);
            if (node->children[2]->kind != AST_NOP)
                gen_discarded(g, node->children[2]);
            emit(g, IR_LABEL, l_cond);
            if (node->children[1]->kind != AST_NOP)
                gen_branch(g, node->children[1], l_body, true);
            else emit(g, IR_JMP, l_body);
            emit(g, IR_LABEL, l_end);
            gen_defers(g, dbase);
            g.defers.count = g.defer_scopes.count = dbase;
            pop_scope(g);
            return;
        }

        case AST_RETURN:
        {
            if (g.in_defer) error_at(node->pos, "'return' is not allowed inside defer");
            for (int i = 0; i < node->children.count; i++)
                if (local_t * own = auto_freed_root(g, node->children[i]))
                    error_at(node->children[i]->pos, "returning '%s' leaves a dangling pointer: it %s "
                             "(return the f-string or T[n] itself to hand it to the caller)",
                             own->name, auto_free_why(own));

            // return x, y  ->  build the anonymous tuple, then return it
            if (node->children.count > 1)
            {
                if (!g.ret || !is_tuple(g.ret))
                    error_at(node->pos, "this function does not return multiple values");
                struct_info_t * info = g.ret->strct;
                if (info->fields.count != node->children.count)
                    error_at(node->pos, "function returns %d values, got %d",
                             info->fields.count, node->children.count);

                int tmp = alloc_temp_of(g, g.ret);
                for (int i = 0; i < node->children.count; i++)
                {
                    field_info_t & f = info->fields[i];
                    if (f.type->kind == TYPE_STRUCT || f.type->kind == TYPE_ARRAY)
                    {
                        type_t * t = gen_expr(g, node->children[i]); // [src]
                        if (!type_equal(t, f.type))
                            error_at(node->children[i]->pos, "cannot return '%s' as '%s'",
                                     type_to_string(t), type_to_string(f.type));
                        emit(g, IR_LOCAL_ADDR, tmp + f.offset);
                        emit(g, IR_COPY, type_size(f.type));
                    }
                    else
                    {
                        type_t * t = gen_expr(g, node->children[i]);
                        convert_or_error(g, t, f.type, node->children[i]->pos);
                        emit(g, IR_LOCAL_ADDR, tmp + f.offset);
                        emit(g, IR_STORE, type_size(f.type) < 8 ? 1 : 8);
                    }
                    emit(g, IR_POP);
                }
                gen_defers(g, 0);             // run every pending defer
                emit(g, IR_LOCAL_ADDR, tmp);  // [src]
                emit(g, IR_LOCAL_ADDR, 16);   // hidden sret pointer slot
                emit(g, IR_LOAD, 8);
                emit(g, IR_COPY, info->size);
                emit(g, IR_RET);
                return;
            }

            ast_node_t * expr = node->children.count ? node->children[0] : 0;

            if (!g.ret && g.is_lambda) // infer the lambda's return type
                g.ret = expr ? infer_type(g, expr) : type_prim(TYPE_VOID);

            if (!g.ret || g.ret->kind == TYPE_VOID)
            {
                if (expr)
                {
                    gen_expr(g, expr);
                    emit(g, IR_POP);
                }
                gen_defers(g, 0);
                emit(g, IR_RET_VOID);
                return;
            }

            if (!expr) error_at(node->pos, "non-void function must return a value");

            if (g.ret->kind == TYPE_STRUCT)
            {
                if (g.is_lambda) error_at(node->pos, "lambdas cannot return structs");
                type_t * t = gen_expr(g, expr); // [src addr]
                if (!type_equal(t, g.ret))
                    error_at(node->pos, "returning '%s' from a function returning '%s'",
                             type_to_string(t), type_to_string(g.ret));
                emit(g, IR_LOCAL_ADDR, 16); // hidden sret pointer is the last pushed arg
                emit(g, IR_LOAD, 8);
                emit(g, IR_COPY, type_size(g.ret));
                gen_defers(g, 0);
                emit(g, IR_RET); // returns the sret pointer in rax
                return;
            }

            type_t * t = gen_expr(g, expr);
            convert_or_error(g, t, g.ret, node->pos);
            gen_defers(g, 0);
            emit(g, IR_RET);
            return;
        }

        case AST_BREAK:
            if (g.in_defer) error_at(node->pos, "'break' is not allowed inside defer");
            if (!g.break_labels.count) error_at(node->pos, "'break' outside a loop or switch");
            gen_defers(g, g.break_defer_base[g.break_defer_base.count - 1]);
            emit(g, IR_JMP, g.break_labels[g.break_labels.count - 1]);
            return;

        case AST_CONTINUE:
            if (g.in_defer) error_at(node->pos, "'continue' is not allowed inside defer");
            if (!g.continue_labels.count) error_at(node->pos, "'continue' outside a loop");
            gen_defers(g, g.continue_defer_base[g.continue_defer_base.count - 1]);
            emit(g, IR_JMP, g.continue_labels[g.continue_labels.count - 1]);
            return;

        case AST_SWITCH: gen_switch(g, node); return;

        default:
            error_at(node->pos, "invalid statement");
    }
}

// ---- whole functions --------------------------------------------------------

static void gen_function(sema_t & sema, func_inst_t * inst)
{
    if (inst->generated) return;
    inst->generated = true;

    genfn_t g = {};
    g.sema      = &sema;
    g.out       = sema.ir->funcs[inst->index];
    g.inst      = inst;
    g.bindings  = inst->bindings;
    g.ret       = inst->ret;
    g.is_lambda = inst->node->kind == AST_LAMBDA || inst->node->is_lambda;

    emit(g, IR_NOP); // placeholder, becomes the frame setup (patched below)

    push_scope(g);

    // parameters: pushed left to right, so the last one sits at [rbp+16].
    int total_slots = inst->param_types.count + (inst->has_sret ? 1 : 0);
    for (int w = 0; w < total_slots; w++) push(g.out->param_float, false);
    for (int i = 0; i < inst->param_types.count; i++)
    {
        g.out->param_float[total_slots - 1 - i] = inst->param_types[i]->kind == TYPE_FLOAT;
        type_t * t = inst->param_types[i];
        // by-value struct params arrive as the address of a caller-made copy;
        // internally that is exactly a reference.
        if (t->kind == TYPE_STRUCT) t = type_ref(t);
        local_t local = { inst->param_names[i], t, 16 + 8 * (total_slots - 1 - i) };
        push(g.scope->locals, local);
    }

    gen_stmt(g, func_body_node(inst->node));

    if (g.is_lambda && !g.ret) g.ret = type_prim(TYPE_VOID);
    if (g.is_lambda) inst->ret = g.ret;

    // falling off the end
    if (!g.ret || g.ret->kind == TYPE_VOID) emit(g, IR_RET_VOID);
    else { emit(g, IR_PUSH_INT, 0); emit(g, IR_RET); }

    pop_scope(g);

    g.out->frame_size = (g.frame_size + 15) & ~15;
    g.out->code[0].op = IR_NOP;
    g.out->code[0].a  = g.out->frame_size; // read by the ENTER emitted in codegen
    g.out->is_defined = true;

    free(g.break_labels.items);
    free(g.continue_labels.items);
    free(g.defers.items);
    free(g.defer_scopes.items);
    free_infer_cache(g);
}

// ============================================================================
// program level: hoisting, globals, main
// ============================================================================

static ir_t * generate_ir(ast_node_t * program)
{
    sema_t sema = {};
    sema.ir = allocate<ir_t>(g_arena);
    sema.ir->main_index  = -1;
    sema.ir->init_index  = -1;
    sema.ir->argc_offset = -1;
    sema.ir->argv_offset = -1;
    sema.ir->runtime_init_index = -1;
    sema.ir->runtime_fini_index = -1;
    sema.ir->crash_index = -1;

    // ---- pass 1: hoist every declaration ----
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * decl = program->children[i];
        if (decl->kind == AST_STRUCT)
        {
            if (find_struct_src(sema, decl->name) || find_alias(sema, decl->name))
                error_at(decl->pos, "duplicate struct '%s'", decl->name);
            strmap_put(sema.struct_src_by_name, decl->name, sema.struct_srcs.count);
            push(sema.struct_srcs, decl);
        }
        else if (decl->kind == AST_FUNC)
        {
            push(sema.func_srcs, decl);
        }
        else if (decl->kind == AST_TYPEDEF)
        {
            if (find_alias(sema, decl->name) || find_struct_src(sema, decl->name)
                || is_enum_name(sema, decl->name))
                error_at(decl->pos, "'%s' is already a type", decl->name);
            strmap_put(sema.alias_by_name, decl->name, sema.aliases.count);
            push(sema.aliases, decl);
        }
        else if (decl->kind == AST_ENUM)
        {
            if (is_enum_name(sema, decl->name) || find_alias(sema, decl->name))
                error_at(decl->pos, "duplicate enum '%s'", decl->name);
            strmap_put(sema.enum_by_name, decl->name, sema.enum_names.count);
            push(sema.enum_names, decl->name);
            for (int m = 0; m < decl->children.count; m++)
            {
                ast_node_t * member = decl->children[m];
                if (find_constant(sema, member->name))
                    error_at(member->pos, "duplicate enum member '%s'", member->name);
                constant_t c = { member->name, member->int_val };
                strmap_put(sema.constant_by_name, member->name, sema.constants.count);
                push(sema.constants, c);
            }
        }
    }

    // alloc / free / realloc are the language's memory core: only std defines them
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (!(str_eq(fn->name, "alloc") || str_eq(fn->name, "free") || str_eq(fn->name, "realloc"))) continue;
        const char * path = fn->pos.file ? fn->pos.file->path : "";
        int n = (int)strlen(path);
        if (n < 6 || strcmp(path + n - 6, "std.cp") != 0)
            error_at(fn->pos, "'%s' is part of the language's memory core and can't be redefined", fn->name);
    }

    // overload sets: chain the functions sharing a name, in declaration order
    for (int i = 0; i < sema.func_srcs.count; i++) push(sema.func_next, -1);
    for (int i = sema.func_srcs.count - 1; i >= 0; i--)
    {
        int * head = strmap_find(sema.func_by_name, sema.func_srcs[i]->name);
        sema.func_next[i] = head ? *head : -1;
        strmap_put(sema.func_by_name, sema.func_srcs[i]->name, i);
    }

    // ---- pass 2: globals (typed ones now, `let` ones as their init runs) ----
    list_t<binding_t> no_bindings = {};

    // `const N = 64` / `const int N = 64` with an integer value known now:
    // a compile-time constant (no storage; usable as an array size)
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * decl = program->children[i];
        if (decl->kind != AST_VAR || decl->children.count < 2) continue;
        ast_node_t * tn = decl->children[0];
        bool is_const = (tn->kind == AST_NOP && decl->op && str_eq(decl->op, "const"))
                     || (tn->kind == AST_TYPE_CONST && tn->children[0]->kind == AST_TYPE_NAME
                         && (str_eq(tn->children[0]->name, "int") || str_eq(tn->children[0]->name, "uint")
                             || str_eq(tn->children[0]->name, "char") || str_eq(tn->children[0]->name, "bool")
                             || str_eq(tn->children[0]->name, "byte")
                             || is_enum_name(sema, tn->children[0]->name)));
        if (!is_const) continue;
        bool ok;
        int64_t v = fold_const(sema, decl->children[1], &ok);
        if (!ok) continue;
        if (find_constant(sema, decl->name) || find_global(sema, decl->name))
            error_at(decl->pos, "duplicate global '%s'", decl->name);
        constant_t c = { decl->name, v };
        strmap_put(sema.constant_by_name, decl->name, sema.constants.count);
        push(sema.constants, c);
        decl->kind = AST_NOP; // nothing left to store or initialize
    }
    for (int i = 0; i < program->children.count; i++)
    {
        ast_node_t * decl = program->children[i];
        if (decl->kind != AST_VAR) continue;
        if (find_global(sema, decl->name)) error_at(decl->pos, "duplicate global '%s'", decl->name);
        if (decl->children[0]->kind == AST_NOP) continue; // let: handled below

        global_var_t gv = {};
        gv.name = decl->name;
        gv.type = resolve_type(sema, decl->children[0], no_bindings);
        if (gv.type->kind == TYPE_ARRAY && gv.type->array_size == 0)
        {
            ast_node_t * init = decl->children.count > 1 ? decl->children[1] : 0;
            if (!init || init->kind != AST_INIT_LIST)
                error_at(decl->pos, "array '%s[]' needs an initializer list to size it", decl->name);
            gv.type = type_array(gv.type->inner, init->children.count);
        }
        int align = type_align(gv.type) < 8 ? 8 : type_align(gv.type);
        sema.ir->globals_size = (sema.ir->globals_size + align - 1) & ~(align - 1);
        gv.offset = sema.ir->globals_size;
        sema.ir->globals_size += type_size(gv.type);
        add_global(sema, gv);
    }

    // ---- pass 3: build __global_init (also registers `let` globals) ----
    ir_func_t * initf = allocate<ir_func_t>(g_arena);
    initf->name = "__global_init";
    sema.ir->init_index = sema.ir->funcs.count;
    push(sema.ir->funcs, initf);

    {
        genfn_t g = {};
        g.sema = &sema;
        g.out  = initf;
        g.ret  = type_prim(TYPE_VOID);
        emit(g, IR_NOP);
        push_scope(g);

        for (int i = 0; i < program->children.count; i++)
        {
            ast_node_t * decl = program->children[i];
            if (decl->kind != AST_VAR) continue;

            if (decl->children[0]->kind == AST_NOP) // let global: infer + register
            {
                ast_node_t * init = decl->children[1];
                type_t * t = infer_type(g, init);
                if (t->kind == TYPE_REF) t = t->inner;
                if (t->kind == TYPE_VOID) error_at(decl->pos, "cannot infer 'void' for '%s'", decl->name);
                t = unconst(t);
                if (decl->op && str_eq(decl->op, "const")) t = type_const(t);
                global_var_t gv = {};
                gv.name = decl->name;
                gv.type = t;
                sema.ir->globals_size = (sema.ir->globals_size + 7) & ~7;
                gv.offset = sema.ir->globals_size;
                sema.ir->globals_size += type_size(t) < 8 ? 8 : type_size(t);
                add_global(sema, gv);
            }

            global_var_t * gv = find_global(sema, decl->name);
            if (decl->children.count > 1)
            {
                addr_t target = { IR_GLOBAL_ADDR, gv->offset, false, 0 };
                gen_init_target(g, gv->type, decl->children[1], decl->pos, target);
            }
        }

        emit(g, IR_RET_VOID);
        pop_scope(g);
        free_infer_cache(g);
        initf->frame_size = (g.frame_size + 15) & ~15;
        initf->code[0].a  = initf->frame_size;
        initf->is_defined = true;
    }

    // ---- pass 4: instantiate main and everything it drags in ----
    ast_node_t * main_src = 0;
    for (int i = 0; i < sema.func_srcs.count; i++)
        if (str_eq(sema.func_srcs[i]->name, "main") && !sema.func_srcs[i]->template_params.count)
            main_src = sema.func_srcs[i];
    if (!main_src) fatal("no 'main' function found");

    func_inst_t * main_inst = get_instance(sema, main_src, no_bindings, main_src->pos);
    sema.ir->main_index = main_inst->index;

    // std's runtime hooks: __runtime_init installs the crash handler at startup,
    // __on_crash prints the stack trace (both optional, both plain .cp code)
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (fn->template_params.count) continue;
        if (str_eq(fn->name, "__runtime_init"))
            sema.ir->runtime_init_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
        if (str_eq(fn->name, "__runtime_fini"))
            sema.ir->runtime_fini_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
        if (str_eq(fn->name, "__on_crash"))
            sema.ir->crash_index = get_instance(sema, fn, no_bindings, fn->pos)->index;
    }

    // every function of the program itself is compiled (and so checked) even
    // if nothing calls it; library functions only when used
    size_t libn = strlen(g_lib_dir);
    for (int i = 0; i < sema.func_srcs.count; i++)
    {
        ast_node_t * fn = sema.func_srcs[i];
        if (fn->template_params.count || fn->is_lambda || fn->kind != AST_FUNC) continue;
        if (is_variadic(fn)) continue; // like a template: compiled per call shape
        const char * path = fn->pos.file ? fn->pos.file->path : "";
        if (strncmp(path, g_lib_dir, libn) == 0 && path[libn] == '/') continue;
        if (fn->children.count < 3) continue; // a declaration without a body
        get_instance(sema, fn, no_bindings, fn->pos);
    }

    while (sema.queue.count)
        gen_function(sema, pop(sema.queue));

    // ---- argc / argv globals (declared by std.cp, filled by _start) ----
    global_var_t * argc = find_global(sema, "__argc");
    global_var_t * argv = find_global(sema, "__argv");
    if (argc) sema.ir->argc_offset = argc->offset;
    if (argv) sema.ir->argv_offset = argv->offset;

    return sema.ir;
}

// ============================================================================
// debug dump (--emit-ir)
// ============================================================================

static void dump_ir(ir_t * ir)
{
    static const char * names[] = {
        "nop", "push_int", "push_str", "push_func", "local_addr", "global_addr",
        "load", "store", "copy", "zero", "pop", "dup",
        "add", "sub", "mul", "div", "mod", "udiv", "umod",
        "and", "or", "xor", "shl", "shr", "sar", "neg", "bnot", "lnot",
        "eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge",
        "fadd", "fsub", "fmul", "fdiv", "fneg",
        "feq", "fne", "flt", "fle", "fgt", "fge",
        "i2f", "f2i", "u2f",
        "label", "jmp", "jz", "jnz",
        "call", "call_ptr", "ret", "ret_void",
        "syscall", "clone", "xchg", "call_abi", "push_rt",
        "inline_begin", "inline_end",
        "fsqrt", "memcopy", "memfill",
    };
    for (int f = 0; f < ir->funcs.count; f++)
    {
        ir_func_t * fn = ir->funcs[f];
        printf("fn %s  (frame %d, arg words %d)\n", fn->name, fn->frame_size, fn->arg_words);
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t & ins = fn->code[i];
            if (ins.op == IR_LABEL) { printf("  L%lld:\n", (long long)ins.a); continue; }
            printf("    %-12s", names[ins.op]);
            if (ins.op == IR_CALL) printf(" %s, %lld", ir->funcs[(int)ins.a]->name, (long long)ins.b);
            else if (ins.op == IR_PUSH_FUNC || ins.op == IR_INLINE_BEGIN || ins.op == IR_INLINE_END)
                printf(" %s", ir->funcs[(int)ins.a]->name);
            else if (ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ) printf(" L%lld", (long long)ins.a);
            else if (ins.a || ins.b || ins.op == IR_PUSH_INT)
                printf(" %lld%s%s", (long long)ins.a, ins.b ? ", " : "",
                                            ins.b ? str_format("%lld", (long long)ins.b) : "");
            printf("\n");
        }
        printf("\n");
    }
    printf("globals: %d bytes, data: %d bytes, %d functions\n",
           ir->globals_size, ir->data.len, ir->funcs.count);
}
