#pragma once

// ============================================================================
//  inline.hpp
//
//  IR level inlining of small functions (part of the optimized build; -O0
//  skips it). A call
//
//      <args pushed>  call f, n
//
//  becomes
//
//      local_addr p0; store 8; pop     ... one fresh slot per argument word
//      inline_begin f                  (the last pushed word is word 0)
//      <f's body: locals moved into the caller's frame, labels renamed,
//       `ret` -> jump to the end with the value left on the stack,
//       `ret_void` -> push 0 and jump to the end>
//      L_end:
//      inline_end
//
//  The stack depth at L_end is the depth before the call plus one on every
//  path, exactly what the call left, so everything downstream is unchanged.
//  The inline_begin / inline_end markers let the backend record the machine
//  code range of each inlined body: crash traces still name inlined frames.
//
//  Functions are processed callees first, so inlined bodies are themselves
//  already inlined. Mutual recursion is never inlined; a small function that
//  calls itself is unrolled into itself (inline_self).
// ============================================================================

static const int INLINE_MAX_SIZE   = 64;    // callee instructions, after its own inlining
static const int INLINE_MAX_LOOP   = 128;   // the same for a call inside a loop: where the time goes
static const int INLINE_MAX_CALLER = 6000;  // stop growing a caller beyond this

struct inliner_t
{
    ir_t * ir;
    int *  state;   // per function: 0 = untouched, 1 = in progress, 2 = done
    int *  size;    // per function: inline_size once done, -1 before
    int *  label_at;    // per label id: its position in the function being scanned ...
    int *  label_fn;    // ... valid when this is that function's index + 1
    int    label_cap;
};

static int inline_size(ir_func_t * fn)
{
    int n = 0;
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_op_t op = fn->code[i].op;
        // addresses, constants and pops are operands of the stack ir, not work
        if (op != IR_NOP && op != IR_LABEL && op != IR_INLINE_BEGIN && op != IR_INLINE_END
            && op != IR_LOCAL_ADDR && op != IR_GLOBAL_ADDR && op != IR_PUSH_INT && op != IR_POP) n++;
    }
    return n;
}

// does every `ret` leave exactly its value on the stack (and `ret_void`
// nothing)? a return from the middle of an expression (`f(x)? + 1` passing an
// error up) has more below it: fine for a real ret, which drops the frame,
// but as a jump to the end of an inlined body the depths would not agree.
static bool inline_rets_clean(ir_func_t * fn)
{
    list_t<int64_t> labels = {};
    list_t<int>     depths = {};
    bool clean = true;
    for (int pass = 0; pass < 2 && clean; pass++) // the 2nd pass: labels only reached by a backward jump
    {
        int d = 0, table_d = -1; // table_d: the depth a jump table's entries are entered with
        for (int i = 0; i < fn->code.count && clean; i++)
        {
            ir_ins_t & ins = fn->code[i];
            bool jump = ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ || ins.op == IR_CASE;
            if (ins.op == IR_JTABLE && d >= 0) table_d = d - 1;
            int pops = 0, pushes = 0;
            if (ins.op != IR_LABEL) stack_effect(ins, &pops, &pushes);
            if (d >= 0 && ins.op == IR_RET && d != 1) clean = false;
            if (d >= 0 && ins.op == IR_RET_VOID && d != 0) clean = false;
            if (d >= 0 && pushes >= 0) d += pushes - pops;
            if (pushes < 0) d = -1;
            if (ins.op != IR_LABEL && !jump) continue;
            int k = 0;
            while (k < labels.count && labels[k] != ins.a) k++;
            if (k == labels.count) { push(labels, ins.a); push(depths, -1); }
            if (ins.op == IR_LABEL) { if (d < 0) d = depths[k]; else depths[k] = d; }
            else if (ins.op == IR_CASE) { if (table_d >= 0) depths[k] = table_d; }
            else
            {
                if (d >= 0) depths[k] = d;
                if (ins.op == IR_JMP) d = -1;
            }
        }
    }
    free(labels.items);
    free(depths.items);
    return clean;
}

static void inline_function(inliner_t & in, int index);

// the per label tables cover every label id handed out so far
static void inline_label_room(inliner_t & in)
{
    if (in.label_cap >= in.ir->label_count) return;
    int cap = in.ir->label_count * 2 + 64;
    in.label_at = (int *)realloc(in.label_at, (size_t)cap * sizeof(int));
    in.label_fn = (int *)realloc(in.label_fn, (size_t)cap * sizeof(int));
    memset(in.label_fn + in.label_cap, 0, (size_t)(cap - in.label_cap) * sizeof(int));
    in.label_cap = cap;
}

// a function whose callees are in gets its passes right away: what callers
// then measure, and paste, is the cleaned up body (a struct argument's copies
// gone, constants folded), often half the size. the passes want dense label
// ids, so the function gets its own first; a caller renames them as it
// pastes the body. everything is optimized once more at the end, as a whole.
static void inline_settle(inliner_t & in, int index)
{
    ir_func_t * fn = in.ir->funcs[index];
    if (!fn->is_defined) return;
    inline_label_room(in);
    int stamp = -(index + 1), count = 0; // negative: not a loop scan's stamp
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if (!is_label_ref(ins.op)) continue;
        if (in.label_fn[ins.a] != stamp) { in.label_fn[ins.a] = stamp; in.label_at[ins.a] = count++; }
        ins.a = in.label_at[ins.a];
    }
    // the renamed ids are small numbers again: forget what was recorded for them
    for (int i = 0; i < count; i++) if (in.label_fn[i] == stamp) in.label_fn[i] = 0;
    fn->label_count = count;
    optimize_function(in.ir, fn, false);
}

static bool can_inline(inliner_t & in, int caller, int callee, bool in_loop = false)
{
    ir_t * ir = in.ir;
    if (callee == caller || callee == ir->main_index || callee == ir->init_index) return false;
    if (in.state[callee] == 1) return false; // recursion
    inline_function(in, callee);
    ir_func_t * f = ir->funcs[callee];
    return f->is_defined && in.size[callee] <= (in_loop ? INLINE_MAX_LOOP : INLINE_MAX_SIZE);
}

static void emit_into(list_t<ir_ins_t> & out, ir_op_t op, int64_t a = 0, int64_t b = 0)
{
    ir_ins_t ins = { op, a, b };
    push(out, ins);
}

// append a new 8 byte slot to fn's frame, returns its offset
static int inline_new_slot(ir_func_t * fn, bool is_float)
{
    fn->frame_size += 8;
    ir_slot_t s = { -fn->frame_size, 8, is_float ? 1ull : 0ull };
    push(fn->slots, s);
    return -fn->frame_size;
}

static void inline_call(inliner_t & in, ir_func_t * caller, list_t<ir_ins_t> & out, ir_ins_t & call,
                        ir_func_t * callee = 0)
{
    ir_t * ir = in.ir;
    if (!callee) callee = ir->funcs[(int)call.a];
    int words = (int)call.b;

    // arguments: the top of the stack is word 0 ([rbp+16] in the callee)
    int * param_slot = (int *)malloc(((size_t)words + 1) * sizeof(int));
    for (int w = 0; w < words; w++)
    {
        bool f = w < callee->param_float.count && callee->param_float[w];
        param_slot[w] = inline_new_slot(caller, f);
        emit_into(out, IR_LOCAL_ADDR, param_slot[w]);
        emit_into(out, IR_STORE, 8);
        emit_into(out, IR_POP);
    }

    // the callee's locals go below everything the caller has
    int shift = -caller->frame_size;
    for (int i = 0; i < callee->slots.count; i++)
    {
        ir_slot_t s = callee->slots[i];
        s.offset += shift;
        push(caller->slots, s);
    }
    caller->frame_size += callee->frame_size;

    // fresh labels
    list_t<int64_t> old_labels = {}, new_labels = {};
    int l_end = ir->label_count++;

    emit_into(out, IR_INLINE_BEGIN, call.a);
    for (int i = 0; i < callee->code.count; i++)
    {
        ir_ins_t ins = callee->code[i];
        switch (ins.op)
        {
            case IR_NOP: continue;
            case IR_LOCAL_ADDR:
                if (ins.a < 0) ins.a += shift;
                else
                {
                    int w = (int)(ins.a - 16) / 8;
                    ins.a = param_slot[w] + (ins.a - (16 + 8 * w));
                }
                break;
            case IR_LABEL: case IR_JMP: case IR_JZ: case IR_JNZ: case IR_CASE:
            {
                int k = 0;
                while (k < old_labels.count && old_labels[k] != ins.a) k++;
                if (k == old_labels.count) { push(old_labels, ins.a); push(new_labels, (int64_t)ir->label_count++); }
                ins.a = new_labels[k];
                break;
            }
            case IR_RET:      ins.op = IR_JMP; ins.a = l_end; break;
            case IR_RET_VOID: emit_into(out, IR_PUSH_INT, 0); ins.op = IR_JMP; ins.a = l_end; break;
            default: break;
        }
        push(out, ins);
    }
    emit_into(out, IR_LABEL, l_end);
    emit_into(out, IR_INLINE_END, call.a);

    free(old_labels.items);
    free(new_labels.items);
    free(param_slot);
}

// a small function that calls itself gets its own (original) body in place of
// those calls, twice over: fib's body then holds three levels of the
// recursion and makes a call for every seventh fib it computes. the calls
// that remain are still calls to the function, so any depth works as before.
static const int INLINE_SELF_SIZE   = 40;   // the original body, at most
static const int INLINE_SELF_GROWN  = 420;  // stop once the body is this big
static const int INLINE_SELF_ROUNDS = 2;

static void inline_self(inliner_t & in, int index)
{
    ir_func_t * fn = in.ir->funcs[index];
    if (!fn->is_defined || index == in.ir->main_index || index == in.ir->init_index) return;
    int self = 0, size = inline_size(fn);
    for (int i = 0; i < fn->code.count; i++)
        if (fn->code[i].op == IR_CALL && (int)fn->code[i].a == index) self++;
    if (!self || size > INLINE_SELF_SIZE || !inline_rets_clean(fn)) return;
    int per_body = self;

    ir_func_t orig = *fn; // the body every round pastes in: its own copies of the lists
    orig.code = {}; orig.slots = {};
    for (int i = 0; i < fn->code.count; i++)  push(orig.code, fn->code[i]);
    for (int i = 0; i < fn->slots.count; i++) push(orig.slots, fn->slots[i]);

    for (int round = 0; round < INLINE_SELF_ROUNDS; round++)
    {
        if (inline_size(fn) + self * size > INLINE_SELF_GROWN) break;
        list_t<ir_ins_t> out = {};
        int calls = 0;
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t ins = fn->code[i];
            if (ins.op == IR_CALL && (int)ins.a == index) { inline_call(in, fn, out, ins, &orig); calls++; }
            else push(out, ins);
        }
        free(fn->code.items);
        fn->code = out;
        self = calls * per_body; // every pasted body brought its own self calls
    }
    free(orig.code.items);
    free(orig.slots.items);
}

static void inline_function(inliner_t & in, int index)
{
    if (in.state[index]) return;
    in.state[index] = 1;
    ir_func_t * fn = in.ir->funcs[index];

    // nest[i] > 0: instruction i is inside a loop (between a label and a jump back to it)
    int n = fn->code.count;
    inline_label_room(in);
    int * nest = (int *)calloc((size_t)n + 2, sizeof(int));
    for (int i = 0; i < n; i++)
        if (fn->code[i].op == IR_LABEL) { in.label_at[fn->code[i].a] = i; in.label_fn[fn->code[i].a] = index + 1; }
    for (int i = 0; i < n; i++)
    {
        ir_ins_t & ins = fn->code[i];
        if ((ins.op == IR_JMP || ins.op == IR_JZ || ins.op == IR_JNZ)
            && in.label_fn[ins.a] == index + 1 && in.label_at[ins.a] < i) { nest[in.label_at[ins.a]]++; nest[i + 1]--; }
    }
    for (int i = 1; i <= n; i++) nest[i] += nest[i - 1];

    bool any = false;
    for (int i = 0; i < n; i++)
        if (fn->code[i].op == IR_CALL && can_inline(in, index, (int)fn->code[i].a, nest[i] > 0)) any = true;

    if (any)
    {
        list_t<ir_ins_t> out = {};
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t ins = fn->code[i];
            if (ins.op == IR_CALL && out.count < INLINE_MAX_CALLER && can_inline(in, index, (int)ins.a, nest[i] > 0))
                inline_call(in, fn, out, ins);
            else
                push(out, ins);
        }
        free(fn->code.items);
        fn->code = out;
    }
    free(nest);
    inline_settle(in, index);
    inline_self(in, index);
    in.size[index] = inline_rets_clean(fn) ? inline_size(fn) : 1 << 30; // what callers see (never, if not clean)
    in.state[index] = 2;
}

static void inline_program(ir_t * ir)
{
    inliner_t in = {};
    in.ir = ir;
    in.state = (int *)calloc((size_t)ir->funcs.count + 1, sizeof(int));
    in.size  = (int *)malloc(((size_t)ir->funcs.count + 1) * sizeof(int));
    for (int i = 0; i < ir->funcs.count; i++) in.size[i] = -1;
    for (int i = 0; i < ir->funcs.count; i++) inline_function(in, i);
    free(in.state);
    free(in.size);
    free(in.label_at);
    free(in.label_fn);
}
