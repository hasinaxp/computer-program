#pragma once

// ============================================================================
//  x64.hpp
//
//  Names for the x86-64 encoding bytes the backends emit, so an instruction
//  reads as its parts instead of as hex:
//
//      B(REX_W, OP_ADD, MODRM_RR(RCX, RAX));    // add rax, rcx
//
//  Encoding cheat sheet:
//      [prefix] [REX] opcode [ModRM] [SIB] [disp] [imm]
//      REX    = 0100WRXB   W: 64-bit operand, R: ModRM.reg >= r8, B: ModRM.rm >= r8
//      ModRM  = mm rrr bbb mm: addressing mode, rrr: reg (or /ext), bbb: r/m
//
//  Only what the backends use is named here. No behaviour, only constants.
// ============================================================================

// ---- registers (the low 3 bits go into ModRM / opcode, bit 3 into REX) ----
#define RAX  0
#define RCX  1
#define RDX  2
#define RBX  3
#define RSP  4
#define RBP  5
#define RSI  6
#define RDI  7
#define R8   8
#define R9   9
#define R10  10
#define R11  11
#define R12  12
#define R13  13
#define R14  14
#define R15  15

#define XMM0 0
#define XMM1 1

#define LO3(r) ((r) & 7)

// ---- prefixes ----
#define REX      0x40
#define REX_W    0x48   // 64-bit operand size
#define REX_R    0x44   // ModRM.reg is r8..r15
#define REX_B    0x41   // ModRM.rm / opcode register is r8..r15
#define REX_X    0x42   // SIB.index is r8..r15
#define PFX_66   0x66   // operand size / sse "packed double" selector
#define PFX_F2   0xF2   // sse scalar double
#define PFX_REP  0xF3
#define PFX_F3   0xF3   // sse scalar single (the same byte as rep)

// ---- ModRM / SIB ----
#define MOD_IND    0    // [rm]
#define MOD_DISP8  1    // [rm + disp8]
#define MOD_DISP32 2    // [rm + disp32]
#define MOD_REG    3    // rm is a register

#define MODRM(mod, reg, rm) ((uint8_t)(((mod) << 6) | (LO3(reg) << 3) | LO3(rm)))
#define MODRM_RR(reg, rm)   MODRM(MOD_REG, reg, rm)
#define SIB_RSP    0x24 // [rsp] base, no index: needed whenever rm = rsp

// ---- one byte opcodes ----
#define OP_ADD          0x01  // add  r/m, r
#define OP_OR           0x09  // or   r/m, r
#define OP_AND          0x21  // and  r/m, r
#define OP_SUB          0x29  // sub  r/m, r
#define OP_XOR          0x31  // xor  r/m, r
#define OP_CMP          0x39  // cmp  r/m, r
#define OP_PUSH         0x50  // push r     (+ register)
#define OP_POP          0x58  // pop  r     (+ register)
#define OP_IMUL_IMM32   0x69  // imul r, r/m, imm32
#define OP_IMUL_IMM8    0x6B  // imul r, r/m, imm8
#define OP_JCC8         0x70  // jcc  rel8  (+ condition)
#define OP_GRP1_IMM32   0x81  // add/or/and/sub/xor/cmp r/m, imm32  (/ext)
#define OP_GRP1_IMM8    0x83  // same with a sign extended imm8     (/ext)
#define OP_TEST         0x85  // test r/m, r
#define OP_XCHG         0x87  // xchg r/m, r   (locked when r/m is memory)
#define OP_MOV8_STORE   0x88  // mov  r/m8, r8
#define OP_MOV_STORE    0x89  // mov  r/m, r
#define OP_MOV_LOAD     0x8B  // mov  r, r/m
#define OP_LEA          0x8D  // lea  r, m
#define OP_MOVSXD       0x63  // movsxd r64, r/m32
#define OP_CQO          0x99  // sign extend rax into rdx (with REX_W)
#define OP_MOVSB        0xA4  // with PFX_REP: memcpy rsi -> rdi, rcx bytes
#define OP_STOSB        0xAA  // with PFX_REP: memset rdi = al, rcx bytes
#define OP_MOV_IMM      0xB8  // mov  r, imm32 / imm64 with REX_W  (+ register)
#define OP_RET          0xC3
#define OP_MOV_IMM32    0xC7  // mov  r/m, sign extended imm32     (/0)
#define OP_GRP2_1       0xD1  // shl/shr/sar r/m, 1                (/ext)
#define OP_GRP2_CL      0xD3  // shl/shr/sar r/m, cl               (/ext)
#define OP_CALL_REL32   0xE8
#define OP_JMP_REL32    0xE9
#define OP_JMP_REL8     0xEB
#define OP_GRP3         0xF7  // test imm32/not/neg/div/idiv r/m   (/ext)
#define OP_GRP5         0xFF  // call r/m                          (/ext)
#define OP_ESC          0x0F  // two byte opcode escape

// ---- /ext values: the ModRM.reg field selects the operation ----
#define EXT_ADD   0   // grp1
#define EXT_OR    1
#define EXT_AND   4
#define EXT_SUB   5
#define EXT_CMP   7
#define EXT_SHL   4   // grp2
#define EXT_ROR   1
#define EXT_SHR   5
#define EXT_SAR   7
#define EXT_TEST  0   // grp3
#define EXT_NOT   2
#define EXT_NEG   3
#define EXT_DIV   6
#define EXT_IDIV  7
#define EXT_CALL  2   // grp5
#define EXT_JMP   4
#define EXT_MUL   4   // grp3: rdx:rax = rax * r/m (unsigned)
#define EXT_IMUL1 5   //       rdx:rax = rax * r/m (signed)

// ---- two byte opcodes (after OP_ESC) ----
#define OP2_SYSCALL    0x05
#define OP2_CVTSI2SD   0x2A  // F2 [REX_W] 0F 2A: xmm <- int64
#define OP2_CVTTSD2SI  0x2C  // F2 [REX_W] 0F 2C: int64 <- xmm, truncating
#define OP2_UCOMISD    0x2E  // 66 0F 2E: ordered compare, sets ZF/CF/PF
#define OP2_SQRTSD     0x51  // F2 0F 51: xmm <- sqrt(xmm / m64)
#define OP2_MAXSD      0x5F  // F2 0F 5F: xmm <- xmm > xmm/m64 ? xmm : xmm/m64 (the source when unordered)
#define OP2_ANDPD      0x54  // 66 0F 54: xmm <- xmm & xmm
#define OP2_ADDSD      0x58
#define OP2_MULSD      0x59
#define OP2_SUBSD      0x5C
#define OP2_DIVSD      0x5E
#define OP2_MOVQ_X_R   0x6E  // 66 REX_W 0F 6E: xmm <- r64
#define OP2_MOVQ_R_X   0x7E  // 66 REX_W 0F 7E: r64 <- xmm
#define OP2_JCC32      0x80  // jcc rel32 (+ condition)
#define OP2_SETCC      0x90  // setcc r/m8 (+ condition)
#define OP2_IMUL       0xAF  // imul r, r/m
#define OP2_MOVZX8     0xB6  // movzx r, r/m8
#define OP2_MOVZX16    0xB7  // movzx r, r/m16
#define OP2_MOVSX8     0xBE  // movsx r, r/m8   (REX_W: to 64 bits)
#define OP2_MOVSX16    0xBF  // movsx r, r/m16
#define OP2_CVTSS2SD   0x5A  // F3 0F 5A: xmm <- float32 widened; F2 0F 5A (cvtsd2ss): rounded to float32
#define OP2_MOVSS_STORE 0x11 // F3 0F 11: m32 <- xmm (low float32)
#define OP2_MOVUPS_LOAD  0x10 // 0F 10: xmm <- m128
#define OP2_MOVUPS_STORE 0x11 // 0F 11: m128 <- xmm
#define OP2_CMPSD      0xC2  // F2 0F C2 /r imm8: compare predicate below

#define CMPSD_EQ   0
#define CMPSD_NEQ  4

// ---- condition codes (added to OP_JCC8 / OP2_JCC32 / OP2_SETCC) ----
#define CC_B    0x2   // unsigned <
#define CC_AE   0x3   // unsigned >=
#define CC_E    0x4   // ==  (also: zero)
#define CC_NE   0x5   // !=  (also: not zero)
#define CC_BE   0x6   // unsigned <=
#define CC_A    0x7   // unsigned >
#define CC_S    0x8   // sign bit set
#define CC_L    0xC   // signed <
#define CC_GE   0xD   // signed >=
#define CC_LE   0xE   // signed <=
#define CC_G    0xF   // signed >

// ---- linux syscall numbers the backend emits directly ----
#define SYS_RT_SIGRETURN 15
#define SYS_CLONE        56
#define SYS_EXIT         60   // ends the calling thread only
#define SYS_EXIT_GROUP   231  // ends every thread in the process
