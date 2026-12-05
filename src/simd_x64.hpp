#pragma once

// ============================================================================
//  simd_x64.hpp - IR_SIMD as sse instructions, for both backends
//
//      movups x0, [x]        x0 = x's 16 bytes (unaligned is fine)
//      movups x1, [y]
//      addps  x0, x1         the operation (one instruction, or a few)
//      movups [dst], x0
//
//  the caller has the three addresses as memory operands and two free xmm
//  registers; r11 is the only other register touched (bitmask's result).
//  opcodes are written whole: 0x0F58 is 0F 58, 0x0F3840 is 0F 38 40.
//  the front end (simd.hpp) only emits what simd_native allows.
// ============================================================================

static void sx_rr(codegen_t & cg, int pfx, int op, int xd, int xs) { if (pfx) b1(cg, (uint8_t)pfx); e_rr(cg, op, false, xd, xs); }
static void sx_rm(codegen_t & cg, int pfx, int op, int x, mem_t m)  { if (pfx) b1(cg, (uint8_t)pfx); e_rm(cg, op, false, x, m); }
static void sx_ri(codegen_t & cg, int pfx, int op, int xd, int xs, int imm) { sx_rr(cg, pfx, op, xd, xs); b1(cg, (uint8_t)imm); }

// scale 0: m is xmm register m.base (a vector local the backend keeps in a register)
static void sx_load(codegen_t & cg, int x, mem_t m)  { if (!m.scale) { if (x != m.base) sx_rr(cg, 0, 0x0F28, x, m.base); } else sx_rm(cg, 0, 0x0F10, x, m); }   // movups x, [m]
static void sx_store(codegen_t & cg, int x, mem_t m) { if (!m.scale) { if (x != m.base) sx_rr(cg, 0, 0x0F28, m.base, x); } else sx_rm(cg, 0, 0x0F11, x, m); }   // movups [m], x
static void sx_ones(codegen_t & cg, int x)           { sx_rr(cg, PFX_66, 0x0F76, x, x); } // pcmpeqd x, x
static void sx_not(codegen_t & cg, int x, int t)     { sx_ones(cg, t); sx_rr(cg, PFX_66, 0x0FEF, x, t); } // pxor x, ~0

static void gen_simd(codegen_t & cg, int op, int64_t b, mem_t d, mem_t mx, mem_t my, int x0, int x1)
{
    int sl = (int)(b & 0xff), extra = (int)(b >> 8);
    bool f = sl_float(sl), s = sl_signed(sl);
    int w = sl_width(sl), k = w == 1 ? 0 : w == 2 ? 1 : w == 4 ? 2 : 3; // lane width: byte word dword qword
    int fp = sl == SL_F64 ? PFX_66 : 0;  // floats: ps (none) or pd (66)
    static const int add[4] = { 0x0FFC, 0x0FFD, 0x0FFE, 0x0FD4 }, sub[4] = { 0x0FF8, 0x0FF9, 0x0FFA, 0x0FFB };
    static const int mins[3] = { 0x0F3838, 0x0FEA, 0x0F3839 }, minu[3] = { 0x0FDA, 0x0F383A, 0x0F383B };
    static const int maxs[3] = { 0x0F383C, 0x0FEE, 0x0F383D }, maxu[3] = { 0x0FDE, 0x0F383E, 0x0F383F };
    static const int eq[4]  = { 0x0F74, 0x0F75, 0x0F76, 0x0F3829 }, gt[4] = { 0x0F64, 0x0F65, 0x0F66, 0x0F3837 };
    static const int shl[4] = { 0, 0x0FF1, 0x0FF2, 0x0FF3 }, shr[4] = { 0, 0x0FD1, 0x0FD2, 0x0FD3 }, sar[4] = { 0, 0x0FE1, 0x0FE2, 0 };
    static const int pabs[3] = { 0x0F381C, 0x0F381D, 0x0F381E };
    // compares with the operands the other way round: floats gt / ge (as lt / le), integers lt / ge (gt)
    bool swap = f ? op == SV_GT || op == SV_GE : op == SV_LT || op == SV_GE;
    // a vector local destination in a register: compute right there (unless an operand lives in it too)
    if (!d.scale && op != SV_SELECT && op != SV_MASK && (mx.scale || mx.base != d.base) && (my.scale || my.base != d.base)) x0 = d.base;
    if (op == SV_SPLAT && mx.scale && w >= 4) sx_rm(cg, w == 8 ? PFX_F2 : PFX_F3, 0x0F10, x0, mx); // movss / movsd: just the
    else sx_load(cg, x0, swap ? my : mx);                                                  // lane, which a narrow store forwards
    switch (op)
    {
        case SV_ADD: case SV_SUB: case SV_MUL: case SV_DIV: case SV_MIN: case SV_MAX: case SV_AND: case SV_OR: case SV_XOR:
        {
            if (my.scale) sx_load(cg, x1, my);
            else x1 = my.base; // a register vector local: read in place
            int o;
            if (f) o = op == SV_ADD ? 0x0F58 : op == SV_SUB ? 0x0F5C : op == SV_MUL ? 0x0F59
                     : op == SV_DIV ? 0x0F5E : op == SV_MIN ? 0x0F5D : 0x0F5F;
            else switch (op)
            {
                case SV_ADD: o = add[k]; break;
                case SV_SUB: o = sub[k]; break;
                case SV_MUL: o = k == 1 ? 0x0FD5 : 0x0F3840; break;      // pmullw / pmulld
                case SV_MIN: o = s ? mins[k] : minu[k]; break;
                case SV_MAX: o = s ? maxs[k] : maxu[k]; break;
                case SV_AND: o = 0x0FDB; break;
                case SV_OR:  o = 0x0FEB; break;
                default:     o = 0x0FEF; break;
            }
            sx_rr(cg, f ? fp : PFX_66, o, x0, x1);
            break;
        }
        case SV_EQ: case SV_NE: case SV_LT: case SV_LE: case SV_GT: case SV_GE:
            sx_load(cg, x1, swap ? mx : my);
            if (f) // cmpps: eq 0, lt 1, le 2, neq 4 (gt / ge: lt / le the other way round)
            {
                int pred = op == SV_EQ ? 0 : op == SV_NE ? 4 : op == SV_LT || op == SV_GT ? 1 : 2;
                sx_ri(cg, fp, 0x0FC2, x0, x1, pred);
                break;
            }
            // integers: eq, gt; lt = gt swapped; ne, le, ge: the opposite of eq, gt, lt
            sx_rr(cg, PFX_66, op == SV_EQ || op == SV_NE ? eq[k] : gt[k], x0, x1);
            if (op == SV_NE || op == SV_LE || op == SV_GE) sx_not(cg, x0, x1);
            break;
        case SV_SHL: case SV_SHR:
            sx_rm(cg, PFX_F3, 0x0F7E, x1, my);                          // movq x1, [count]
            sx_rr(cg, PFX_66, op == SV_SHL ? shl[k] : s ? sar[k] : shr[k], x0, x1);
            break;
        case SV_NEG:
            if (f) // flip the sign bits
            {
                sx_ones(cg, x1);
                sx_ri(cg, PFX_66, w == 4 ? 0x0F72 : 0x0F73, 6, x1, w * 8 - 1); // pslld / psllq x1, 31 / 63
                sx_rr(cg, 0, 0x0F57, x0, x1);                                  // xorps
                break;
            }
            sx_rr(cg, 0, 0x0F28, x1, x0);                                      // movaps x1, x0
            sx_rr(cg, PFX_66, 0x0FEF, x0, x0);                                 // 0
            sx_rr(cg, PFX_66, sub[k], x0, x1);                                 // 0 - x
            break;
        case SV_ABS:
            if (f) // clear the sign bits
            {
                sx_ones(cg, x1);
                sx_ri(cg, PFX_66, w == 4 ? 0x0F72 : 0x0F73, 2, x1, 1);         // psrld / psrlq x1, 1
                sx_rr(cg, 0, 0x0F54, x0, x1);                                  // andps
            }
            else if (s) sx_rr(cg, PFX_66, pabs[k], x0, x0);                    // unsigned: already
            break;
        case SV_NOT:  sx_not(cg, x0, x1); break;
        case SV_SQRT: sx_rr(cg, fp, 0x0F51, x0, x0); break;
        case SV_SPLAT: // lane 0 everywhere
            if (k == 0) sx_rr(cg, PFX_66, 0x0F60, x0, x0);                     // punpcklbw: byte 0 -> word 0
            if (k <= 1) sx_ri(cg, PFX_F2, 0x0F70, x0, x0, 0);                  // pshuflw: word 0 -> dword 0
            sx_ri(cg, PFX_66, 0x0F70, x0, x0, k == 3 ? 0x44 : 0);              // pshufd
            break;
        case SV_SHUFFLE: sx_ri(cg, PFX_66, 0x0F70, x0, x0, extra); break;    // pshufd
        case SV_SWIZZLE:
            sx_load(cg, x1, my);
            sx_rr(cg, PFX_66, 0x0F3800, x0, x1);                               // pshufb
            break;
        case SV_SELECT: // y ^ ((x ^ y) & mask), the mask in dst
            sx_load(cg, x1, my);
            sx_rr(cg, PFX_66, 0x0FEF, x0, x1);
            sx_load(cg, x1, d);
            sx_rr(cg, PFX_66, 0x0FDB, x0, x1);
            sx_load(cg, x1, my);
            sx_rr(cg, PFX_66, 0x0FEF, x0, x1);
            break;
        case SV_MASK: // the lanes' top bits into r11, stored as 8 bytes
            if (k == 1) sx_rr(cg, PFX_66, 0x0F63, x0, x0);                     // packsswb: words -> bytes
            if (k <= 1) sx_rr(cg, PFX_66, 0x0FD7, R11, x0);                    // pmovmskb
            else sx_rr(cg, k == 3 ? PFX_66 : 0, 0x0F50, R11, x0);              // movmskps / movmskpd
            if (k == 1) o_movzx8_rr(cg, R11, R11);                             // (the packed copy's bits)
            o_store(cg, 8, R11, d);
            return;
        case SV_CVT:
            if (extra == SL_I32) sx_rr(cg, PFX_F3, 0x0F5B, x0, x0);            // cvttps2dq
            else sx_rr(cg, 0, 0x0F5B, x0, x0);                                 // cvtdq2ps
            break;
    }
    sx_store(cg, x0, d);
}
