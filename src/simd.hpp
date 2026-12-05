#pragma once

// ============================================================================
//  simd.hpp - the vector types: f32x4 f64x2 i8x16 u8x16 i16x8 u16x8 i32x4
//  u32x4 i64x2 u64x2, the lanes of one 16 byte sse register, as values
//
//      f32x4 a = {1, 2, 3, 4}
//      let b = a * 2.0 + a          // lane by lane; a number is splat to every lane
//      print(sum(b), b.x, b[3])     // 30 3 12
//      let m = a > 2.0              // an i32x4 mask: all ones where true
//      print(select(m, a, 0.0))     // [0, 0, 3, 4]
//
//  a vector value is the address of its 16 bytes, as for any struct. each
//  operation computes into a fresh temporary with IR_SIMD [dst, x, y]: the
//  backends load x and y into xmm registers, apply one sse instruction (or
//  a few), and store dst. what sse has no instruction for (64 bit and 8 bit
//  multiplies, integer division, unsigned compares, 8 bit shifts, ...) is
//  computed lane by lane here, with the same result.
//
//  the instructions are sse2, plus sse4.1 / 4.2 (pmulld, pminsd, pcmpgtq
//  ...) and ssse3 (pabsd, pshufb): every x86-64 cpu since about 2009.
// ============================================================================

// the vector type t names (through a reference or const), or 0
static type_t * vec_type(type_t * t)
{
    if (t && t->kind == TYPE_REF) t = t->inner;
    if (t) t = unconst(t);
    return is_simd(t) ? t : 0;
}

static int simd_sl(type_t * v)
{
    for (const simd_info_t & s : g_simd) if (s.lane == v->strct->simd_lane) return s.sl;
    return 0;
}
static type_t * simd_lane_type(type_t * v) { return type_prim(v->strct->simd_lane); }
static bool sl_float(int sl)  { return sl <= SL_F64; }
static int  sl_width(int sl)  { return sl == SL_F32 ? 4 : sl == SL_F64 ? 8 : 1 << ((sl - SL_I8) / 2); }
static bool sl_signed(int sl) { return sl_float(sl) || (sl - SL_I8) % 2 == 0; }

// a compare's result: the signed integer vector of the same lane width
static type_t * simd_mask_type(genfn_t & g, type_t * v)
{
    static const char * names[] = { 0, "i8x16", "i16x8", 0, "i32x4", 0, 0, 0, "i64x2" };
    return type_simd(*g.sema, names[sl_width(simd_sl(v))]);
}

// does the backend do op on these lanes with sse? else: lane by lane
static bool simd_native(int op, int sl)
{
    bool f = sl_float(sl), s = sl_signed(sl);
    int w = sl_width(sl);
    switch (op)
    {
        case SV_MUL: return f || w == 2 || w == 4;
        case SV_DIV: case SV_SQRT: return f;
        case SV_MOD: return false;
        case SV_MIN: case SV_MAX: return f || w <= 4;
        case SV_LT: case SV_LE: case SV_GT: case SV_GE: return s;
        case SV_SHL: return w >= 2;
        case SV_SHR: return w >= 2 && !(s && w == 8);
        case SV_ABS: return f || !s || w <= 4;
        default: return true;
    }
}

static bool simd_is_cmp(int op) { return op >= SV_EQ && op <= SV_GE; }

static int simd_op_of(const char * op)
{
    static const char * names[] = { "+", "-", "*", "/", "min", "max", "&", "|", "^",
                                    "==", "!=", "<", "<=", ">", ">=", "<<", ">>" };
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) if (str_eq(names[i], op)) return i;
    return str_eq(op, "%") ? SV_MOD : -1;
}

// floats take no bit operations, integers no sqrt
static void simd_check(int op, type_t * vt, src_pos_t pos, const char * what)
{
    if (op < 0) error_at(pos, "'%s' doesn't apply to vectors", what);
    bool bad = sl_float(simd_sl(vt))
        ? (op >= SV_AND && op <= SV_XOR) || op == SV_SHL || op == SV_SHR || op == SV_NOT || op == SV_MOD
        : op == SV_SQRT;
    if (bad) error_at(pos, "'%s' doesn't apply to %s", what, type_to_string(vt));
}

// push the address of lane byte `off` of the vector whose address is in slot p
static void simd_lane_addr(genfn_t & g, int p, int off)
{
    emit_get_local(g, p);
    if (off) { emit(g, IR_PUSH_INT, off); emit(g, IR_ADD); }
}

// a number is on the stack: replace it with a vector of type vt holding it in every lane
static void emit_splat(genfn_t & g, type_t * from, type_t * vt, src_pos_t pos)
{
    if (from->kind == TYPE_REF) from = from->inner;
    if (!is_number(unconst(from)))
        error_at(pos, "expected a %s or a number, not '%s'", type_to_string(vt), type_to_string(from));
    type_t * lt = simd_lane_type(vt);
    emit_conversion(g, from, lt);
    int tmp = alloc_temp(g, 16);
    emit(g, IR_LOCAL_ADDR, tmp);
    emit_store(g, lt);
    emit(g, IR_POP);
    for (int k = 0; k < 3; k++) emit(g, IR_LOCAL_ADDR, tmp);
    emit(g, IR_SIMD, SV_SPLAT, simd_sl(vt));
}

// a number known now (a literal, a named constant) splat to every lane: 16
// bytes of constant data, pushed as its address (no code at run time)
static bool simd_const_splat(genfn_t & g, ast_node_t * node, type_t * vt)
{
    ast_node_t * n = node;
    bool neg = n->kind == AST_UNOP && str_eq(n->op, "-");
    if (neg) n = n->children[0];
    double fv = 0;
    int64_t iv = 0;
    bool fl = n->kind == AST_FLOAT_LIT, ok = true;
    if (fl) fv = neg ? -n->float_val : n->float_val;
    else iv = fold_const(*g.sema, node, &ok);
    if (!ok) return false;
    type_t * lt = simd_lane_type(vt);
    int ls = type_size(lt);
    char lane[8], data[16];
    if (lt->kind == TYPE_FLOAT32) { float f = fl ? (float)fv : (float)iv; memcpy(lane, &f, 4); }
    else if (lt->kind == TYPE_FLOAT) { double d = fl ? fv : (double)iv; memcpy(lane, &d, 8); }
    else { int64_t v = fl ? (int64_t)fv : iv; memcpy(lane, &v, 8); } // little endian: the low bytes
    for (int i = 0; i < 16; i += ls) memcpy(data + i, lane, (size_t)ls);
    emit(g, IR_PUSH_STR, intern_string(*g.sema, data, 16));
    return true;
}

// push the address of a vector of type vt from node: one of that type, or a
// number splat to every lane
static void gen_simd_operand(genfn_t & g, ast_node_t * node, type_t * vt)
{
    type_t * t = infer_type(g, node);
    if (type_t * v = vec_type(t))
    {
        if (!type_equal(v, vt))
            error_at(node->pos, "'%s' and '%s' in one vector operation: convert one with a cast, (%s)v",
                     type_to_string(v), type_to_string(vt), type_to_string(vt));
        gen_expr(g, node);
        return;
    }
    if (is_number(unconst(t)) && simd_const_splat(g, node, vt)) return;
    // a lane-typed scalar in memory (a[i], *p, s.f): splat it from there - no
    // round trip through a register and a narrow store
    type_t * st = unconst(t->kind == TYPE_REF ? t->inner : t);
    int sl = simd_sl(vt);
    if (st->kind == simd_lane_type(vt)->kind && sl_width(sl) >= 4 && node->kind != AST_IDENT && is_lvalue_node(g, node))
    {
        int tmp = alloc_temp(g, 16);
        emit(g, IR_LOCAL_ADDR, tmp);
        gen_addr(g, node);
        emit(g, IR_DUP);
        emit(g, IR_SIMD, SV_SPLAT, sl);
        return;
    }
    emit_splat(g, gen_expr(g, node), vt, node->pos);
}

// [dst, x, y] -> dst lane by lane, with the scalar operation (y: the shift
// count word for SHL / SHR). rt: dst's type (a compare's mask)
static void simd_lanewise(genfn_t & g, int op, type_t * vt, type_t * rt, src_pos_t pos)
{
    int pd = alloc_temp(g, 8), px = alloc_temp(g, 8), py = alloc_temp(g, 8);
    emit_set_local(g, py);
    emit_set_local(g, px);
    emit_set_local(g, pd);
    type_t * lt = simd_lane_type(vt), * rl = simd_lane_type(rt);
    type_t * ct = common_type(lt, lt); // the arithmetic type: int, uint, float32 or float
    int n = vt->strct->simd_n, es = type_size(lt), rs = type_size(rl);
    bool sgn = sl_signed(simd_sl(vt));
    static const char * ops[] = { "+", "-", "*", "/", "<", ">", "&", "|", "^", "==", "!=", "<", "<=", ">", ">=" };
    for (int i = 0; i < n; i++)
    {
        simd_lane_addr(g, px, i * es);
        emit_conversion(g, load_value(g, lt), ct);
        if (op == SV_SHL || op == SV_SHR)
        {
            emit_get_local(g, py);
            emit(g, IR_LOAD, 8);
            emit(g, op == SV_SHL ? IR_SHL : sgn ? IR_SAR : IR_SHR);
        }
        else if (op == SV_NOT) emit(g, IR_BNOT);
        else if (op == SV_NEG) emit(g, IR_NEG);
        else if (op == SV_ABS || op == SV_MIN || op == SV_MAX) // keep a, or take the other when it's better
        {
            int ta = alloc_temp(g, 8), tb = alloc_temp(g, 8), skip = new_label(g);
            emit_set_local(g, ta);
            if (op == SV_ABS) { emit_get_local(g, ta); emit(g, IR_NEG); }
            else { simd_lane_addr(g, py, i * es); emit_conversion(g, load_value(g, lt), ct); }
            emit_set_local(g, tb);
            emit_get_local(g, tb);
            emit_get_local(g, ta);
            emit_binop(g, op == SV_MIN ? "<" : ">", ct, pos);
            emit(g, IR_JZ, skip);
            emit_get_local(g, tb);
            emit_set_local(g, ta);
            emit(g, IR_LABEL, skip);
            emit_get_local(g, ta);
        }
        else
        {
            simd_lane_addr(g, py, i * es);
            emit_conversion(g, load_value(g, lt), ct);
            type_t * r = emit_binop(g, op == SV_MOD ? "%" : ops[op], ct, pos);
            if (r->kind == TYPE_BOOL) emit(g, IR_NEG); // true: all ones
        }
        simd_lane_addr(g, pd, i * rs);
        emit_store(g, rl);
        emit(g, IR_POP);
    }
    emit_get_local(g, pd);
}

// [dst, x, y] is on the stack: dst = x op y. leaves dst
static void emit_simd_op(genfn_t & g, int op, type_t * vt, type_t * rt, src_pos_t pos)
{
    int sl = simd_sl(vt);
    if (simd_native(op, sl)) emit(g, IR_SIMD, op, sl);
    else simd_lanewise(g, op, vt, rt, pos);
}

// a op b with a vector on one side (the other may be a number); a << n, a >> n
static type_t * gen_simd_bin(genfn_t & g, int op, ast_node_t * lhs, ast_node_t * rhs, src_pos_t pos, const char * what)
{
    type_t * vt = vec_type(infer_type(g, lhs));
    bool shift = op == SV_SHL || op == SV_SHR;
    if (!vt && shift) error_at(pos, "'%s' shifts a vector by an integer: every lane by the same count", what);
    if (!vt) vt = vec_type(infer_type(g, rhs));
    simd_check(op, vt, pos, what);
    type_t * rt = simd_is_cmp(op) ? simd_mask_type(g, vt) : vt;
    int tmp = g.simd_dst && rt == vt ? g.simd_dst : alloc_temp(g, 16);
    g.simd_dst = 0; // only the outermost op
    emit(g, IR_LOCAL_ADDR, tmp);
    gen_simd_operand(g, lhs, vt);
    if (shift)
    {
        type_t * ct = gen_expr(g, rhs);
        if (ct->kind == TYPE_REF) ct = ct->inner;
        if (!is_int_family(unconst(ct)))
            error_at(rhs->pos, "a vector shift count is an integer (the same for every lane), not '%s'", type_to_string(ct));
        emit_conversion(g, ct, type_prim(TYPE_INT));
        int c = alloc_temp(g, 8);
        emit_set_local(g, c);
        emit(g, IR_LOCAL_ADDR, c);
    }
    else gen_simd_operand(g, rhs, vt);
    emit_simd_op(g, op, vt, rt, pos);
    return rt;
}

// -v, ~v, abs(v), sqrt(v)
static type_t * gen_simd_unary(genfn_t & g, int op, ast_node_t * x, src_pos_t pos, const char * what)
{
    type_t * vt = vec_type(infer_type(g, x));
    simd_check(op, vt, pos, what);
    int tmp = alloc_temp(g, 16);
    emit(g, IR_LOCAL_ADDR, tmp);
    gen_expr(g, x);
    emit(g, IR_DUP);
    emit_simd_op(g, op, vt, vt, pos);
    return vt;
}

// sum / min / max of the lanes: an int, uint, float32 or float
static type_t * gen_simd_reduce(genfn_t & g, const char * name, ast_node_t * x, src_pos_t pos)
{
    type_t * vt = vec_type(infer_type(g, x));
    type_t * lt = simd_lane_type(vt), * ct = common_type(lt, lt);
    bool fl = is_float_type(ct), sum = str_eq(name, "sum");
    int p = alloc_temp(g, 8), acc = alloc_temp(g, 8, fl), t = alloc_temp(g, 8, fl);
    gen_expr(g, x);
    emit_set_local(g, p);
    int es = type_size(lt), n = vt->strct->simd_n;
    for (int i = 0; i < n; i++)
    {
        simd_lane_addr(g, p, i * es);
        emit_conversion(g, load_value(g, lt), ct);
        if (i == 0) { emit_set_local(g, acc); continue; }
        if (sum)
        {
            emit_get_local(g, acc, fl);
            emit_binop(g, "+", ct, pos);
            emit_set_local(g, acc);
            continue;
        }
        int skip = new_label(g);
        emit_set_local(g, t);
        emit_get_local(g, t, fl);
        emit_get_local(g, acc, fl);
        emit_binop(g, str_eq(name, "min") ? "<" : ">", ct, pos);
        emit(g, IR_JZ, skip);
        emit_get_local(g, t, fl);
        emit_set_local(g, acc);
        emit(g, IR_LABEL, skip);
    }
    emit_get_local(g, acc, fl);
    return ct;
}

// bitmask(m): each lane's top bit, lane 0 in bit 0. any(m) / all(m): some / every lane set
static type_t * gen_simd_mask(genfn_t & g, const char * name, ast_node_t * x)
{
    type_t * vt = vec_type(infer_type(g, x));
    int tmp = alloc_temp(g, 8);
    emit(g, IR_LOCAL_ADDR, tmp);
    gen_expr(g, x);
    emit(g, IR_DUP);
    emit(g, IR_SIMD, SV_MASK, simd_sl(vt));
    emit(g, IR_LOAD, 8);
    if (str_eq(name, "bitmask")) return type_prim(TYPE_INT);
    bool any = str_eq(name, "any");
    emit(g, IR_PUSH_INT, any ? 0 : (1ll << vt->strct->simd_n) - 1);
    emit(g, any ? IR_NE : IR_EQ);
    return type_prim(TYPE_BOOL);
}

// select(mask, a, b): a's lanes where the mask is set, b's elsewhere (bit by bit)
static type_t * gen_simd_select(genfn_t & g, list_t<ast_node_t*> & args, src_pos_t pos)
{
    if (args.count != 3) error_at(pos, "select(mask, a, b) takes 3 arguments");
    type_t * mt = vec_type(infer_type(g, args[0]));
    type_t * vt = vec_type(infer_type(g, args[1]));
    if (!vt) vt = vec_type(infer_type(g, args[2]));
    if (!vt) error_at(pos, "select(mask, a, b) picks between vectors");
    if (sl_float(simd_sl(mt)) || mt->strct->simd_n != vt->strct->simd_n)
        error_at(args[0]->pos, "select's mask is a compare's result: %s for a %s, not '%s'",
                 type_to_string(simd_mask_type(g, vt)), type_to_string(vt), type_to_string(mt));
    int tmp = alloc_temp(g, 16);
    gen_expr(g, args[0]);
    emit(g, IR_LOCAL_ADDR, tmp);
    emit(g, IR_COPY, 16);          // dst starts as the mask
    gen_simd_operand(g, args[1], vt);
    gen_simd_operand(g, args[2], vt);
    emit(g, IR_SIMD, SV_SELECT, simd_sl(vt));
    return vt;
}

// shuffle(v, 3, 2, 1, 0): lane i of the result is v's lane args[i + 1] (constants)
static type_t * gen_simd_shuffle(genfn_t & g, list_t<ast_node_t*> & args, src_pos_t pos)
{
    type_t * vt = vec_type(infer_type(g, args[0]));
    int n = vt->strct->simd_n, sl = simd_sl(vt), idx[16];
    if (args.count != n + 1)
        error_at(pos, "shuffle(v, ...) takes %d lane numbers for a %s", n, type_to_string(vt));
    for (int i = 0; i < n; i++)
    {
        bool ok;
        int64_t k = fold_const(*g.sema, args[i + 1], &ok);
        if (!ok || k < 0 || k >= n) error_at(args[i + 1]->pos, "a lane number: a constant from 0 to %d", n - 1);
        idx[i] = (int)k;
    }
    int tmp = alloc_temp(g, 16);
    if (sl_width(sl) >= 4) // pshufd: four 2 bit dword numbers
    {
        int imm = 0;
        for (int i = 0; i < 4; i++) imm |= (n == 4 ? idx[i] : idx[i / 2] * 2 + i % 2) << (2 * i);
        emit(g, IR_LOCAL_ADDR, tmp);
        gen_expr(g, args[0]);
        emit(g, IR_DUP);
        emit(g, IR_SIMD, SV_SHUFFLE, sl | (imm << 8));
        return vt;
    }
    type_t * lt = simd_lane_type(vt);
    int p = alloc_temp(g, 8), es = type_size(lt);
    gen_expr(g, args[0]);
    emit_set_local(g, p);
    for (int i = 0; i < n; i++)
    {
        simd_lane_addr(g, p, idx[i] * es);
        load_value(g, lt);
        emit(g, IR_LOCAL_ADDR, tmp + i * es);
        emit_store(g, lt);
        emit(g, IR_POP);
    }
    emit(g, IR_LOCAL_ADDR, tmp);
    return vt;
}

// swizzle(v, idx): 8 bit lanes, lane i = v[idx[i] & 15], 0 where idx[i] >= 128 (pshufb)
static type_t * gen_simd_swizzle(genfn_t & g, list_t<ast_node_t*> & args, src_pos_t pos)
{
    type_t * vt = vec_type(infer_type(g, args[0]));
    type_t * it = vec_type(infer_type(g, args[1]));
    if (sl_width(simd_sl(vt)) != 1 || !it || sl_width(simd_sl(it)) != 1)
        error_at(pos, "swizzle(v, idx) picks bytes: v and idx are u8x16 / i8x16");
    int tmp = alloc_temp(g, 16);
    emit(g, IR_LOCAL_ADDR, tmp);
    gen_expr(g, args[0]);
    gen_expr(g, args[1]);
    emit(g, IR_SIMD, SV_SWIZZLE, simd_sl(vt));
    return vt;
}

// (to)x: a number splat to every lane, or a vector with as many lanes,
// each converted (i32x4 <-> u32x4 keep the bits; f32x4 <-> i32x4 round
// toward zero, as (int) does)
static type_t * gen_simd_cast(genfn_t & g, type_t * to, ast_node_t * x, src_pos_t pos)
{
    type_t * from = vec_type(infer_type(g, x));
    if (!from) { gen_simd_operand(g, x, to); return to; }
    int fs = simd_sl(from), ts = simd_sl(to), n = to->strct->simd_n;
    if (from->strct->simd_n != n)
        error_at(pos, "cannot convert %s to %s: the lane counts differ (to see the same bytes as a %s: *(%s *)&v)",
                 type_to_string(from), type_to_string(to), type_to_string(to), type_to_string(to));
    if (fs == ts || (sl_width(fs) == sl_width(ts) && !sl_float(fs) && !sl_float(ts)))
    {
        gen_expr(g, x); // the same bits, seen as the other type
        return to;
    }
    int tmp = alloc_temp(g, 16);
    if ((fs == SL_F32 && ts == SL_I32) || (fs == SL_I32 && ts == SL_F32))
    {
        emit(g, IR_LOCAL_ADDR, tmp);
        gen_expr(g, x);
        emit(g, IR_DUP);
        emit(g, IR_SIMD, SV_CVT, fs | (ts << 8));
        return to;
    }
    type_t * fl = simd_lane_type(from), * tl = simd_lane_type(to);
    int p = alloc_temp(g, 8);
    gen_expr(g, x);
    emit_set_local(g, p);
    for (int i = 0; i < n; i++)
    {
        simd_lane_addr(g, p, i * type_size(fl));
        emit_conversion(g, load_value(g, fl), tl);
        emit(g, IR_LOCAL_ADDR, tmp + i * type_size(tl));
        emit_store(g, tl);
        emit(g, IR_POP);
    }
    emit(g, IR_LOCAL_ADDR, tmp);
    return to;
}

// the vector builtins, when the first argument is a vector: min max sum dot
// abs sqrt select any all bitmask shuffle swizzle to_str. 0: not one of them
static type_t * gen_simd_call(genfn_t & g, const char * name, list_t<ast_node_t*> & args, bool ufcs_obj, src_pos_t pos)
{
    static const char * names[] = { "min", "max", "sum", "dot", "abs", "sqrt", "select", "any", "all",
                                    "bitmask", "shuffle", "swizzle", "to_str" };
    bool ours = false;
    for (const char * n : names) ours = ours || str_eq(n, name);
    if (!ours || !args.count) return 0;
    for (int i = 0; i < args.count; i++) if (args[i]->kind == AST_NAMED_ARG) return 0;
    type_t * t0 = infer_type(g, args[0]);
    if (ufcs_obj && t0->kind == TYPE_PTR && vec_type(t0->inner)) // v.sum(): the object comes as &v
    {
        ast_node_t * a0 = args[0];
        args[0] = a0->kind == AST_UNOP && str_eq(a0->op, "&") ? a0->children[0] : synth_op(AST_UNOP, "*", a0->pos, a0);
        t0 = infer_type(g, args[0]);
    }
    type_t * vt = vec_type(t0);
    if (!vt) return 0;
    int n = args.count;
    bool mm = str_eq(name, "min") || str_eq(name, "max");
    if (mm && n == 2) return gen_simd_bin(g, name[1] == 'i' ? SV_MIN : SV_MAX, args[0], args[1], pos, name);
    if ((mm || str_eq(name, "sum")) && n == 1) return gen_simd_reduce(g, name, args[0], pos);
    if (str_eq(name, "dot") && n == 2) return gen_simd_reduce(g, "sum", synth_op(AST_BINOP, "*", pos, args[0], args[1]), pos);
    if ((str_eq(name, "abs") || str_eq(name, "sqrt")) && n == 1)
        return gen_simd_unary(g, name[0] == 'a' ? SV_ABS : SV_SQRT, args[0], pos, name);
    if ((str_eq(name, "any") || str_eq(name, "all") || str_eq(name, "bitmask")) && n == 1) return gen_simd_mask(g, name, args[0]);
    if (str_eq(name, "select")) return gen_simd_select(g, args, pos);
    if (str_eq(name, "shuffle")) return gen_simd_shuffle(g, args, pos);
    if (str_eq(name, "swizzle") && n == 2) return gen_simd_swizzle(g, args, pos);
    if (str_eq(name, "to_str") && n == 1) // "[1, 2, 3, 4]", by std's __simd_str
    {
        gen_expr(g, args[0]);
        emit(g, IR_PUSH_INT, vt->strct->simd_n);
        emit(g, IR_PUSH_INT, simd_sl(vt));
        type_t * ts[] = { type_ptr(type_prim(TYPE_BYTE)), type_prim(TYPE_INT), type_prim(TYPE_INT) };
        emit_helper_call(g, "__simd_str", ts, 3, pos, true);
        return type_ptr(type_prim(TYPE_CHAR));
    }
    error_at(pos, "%s: wrong arguments for a %s", name, type_to_string(vt));
    return 0;
}
