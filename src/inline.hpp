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
//  already inlined; recursion (direct or mutual) is never inlined.
// ============================================================================

static const int INLINE_MAX_SIZE   = 64;    // callee instructions, after its own inlining
static const int INLINE_MAX_CALLER = 6000;  // stop growing a caller beyond this

struct inliner_t
{
    ir_t * ir;
    int *  state;   // per function: 0 = untouched, 1 = in progress, 2 = done
    int *  size;    // per function: inline_size once done, -1 before
};

static int inline_size(ir_func_t * fn)
{
    int n = 0;
    for (int i = 0; i < fn->code.count; i++)
    {
        ir_op_t op = fn->code[i].op;
        if (op != IR_NOP && op != IR_LABEL && op != IR_INLINE_BEGIN && op != IR_INLINE_END) n++;
    }
    return n;
}

static void inline_function(inliner_t & in, int index);

static bool can_inline(inliner_t & in, int caller, int callee)
{
    ir_t * ir = in.ir;
    if (callee == caller || callee == ir->main_index || callee == ir->init_index) return false;
    if (in.state[callee] == 1) return false; // recursion
    inline_function(in, callee);
    ir_func_t * f = ir->funcs[callee];
    if (in.size[callee] < 0) in.size[callee] = inline_size(f); // final now: count it once
    return f->is_defined && in.size[callee] <= INLINE_MAX_SIZE;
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

static void inline_call(inliner_t & in, ir_func_t * caller, list_t<ir_ins_t> & out, ir_ins_t & call)
{
    ir_t * ir = in.ir;
    ir_func_t * callee = ir->funcs[(int)call.a];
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

static void inline_function(inliner_t & in, int index)
{
    if (in.state[index]) return;
    in.state[index] = 1;
    ir_func_t * fn = in.ir->funcs[index];

    bool any = false;
    for (int i = 0; i < fn->code.count; i++)
        if (fn->code[i].op == IR_CALL && can_inline(in, index, (int)fn->code[i].a)) any = true;

    if (any)
    {
        list_t<ir_ins_t> out = {};
        for (int i = 0; i < fn->code.count; i++)
        {
            ir_ins_t ins = fn->code[i];
            if (ins.op == IR_CALL && out.count < INLINE_MAX_CALLER && can_inline(in, index, (int)ins.a))
                inline_call(in, fn, out, ins);
            else
                push(out, ins);
        }
        free(fn->code.items);
        fn->code = out;
    }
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
}
