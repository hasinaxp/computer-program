#include <stdio.h>
enum { HALT, PUSH, LOAD, STORE, ADD, SUB, MUL, MOD, LT, JZ, JMP, DUP };
static long run(long * code, long * vars)
{
    long stack[256], sp = 0, pc = 0, steps = 0;
    for (;;)
    {
        steps++;
        switch (code[pc])
        {
            case HALT: return steps;
            case PUSH:  stack[sp] = code[pc + 1]; sp++; pc += 2; break;
            case LOAD:  stack[sp] = vars[code[pc + 1]]; sp++; pc += 2; break;
            case STORE: sp--; vars[code[pc + 1]] = stack[sp]; pc += 2; break;
            case ADD:   sp--; stack[sp - 1] = stack[sp - 1] + stack[sp]; pc++; break;
            case SUB:   sp--; stack[sp - 1] = stack[sp - 1] - stack[sp]; pc++; break;
            case MUL:   sp--; stack[sp - 1] = stack[sp - 1] * stack[sp]; pc++; break;
            case MOD:   sp--; stack[sp - 1] = stack[sp - 1] % stack[sp]; pc++; break;
            case LT:    sp--; stack[sp - 1] = stack[sp - 1] < stack[sp] ? 1 : 0; pc++; break;
            case JZ:    sp--; pc = stack[sp] == 0 ? code[pc + 1] : pc + 2; break;
            case JMP:   pc = code[pc + 1]; break;
            case DUP:   stack[sp] = stack[sp - 1]; sp++; pc++; break;
            default:    return -1;
        }
    }
}
int main(void)
{
    long code[64] = {
        PUSH, 0, STORE, 0,
        PUSH, 1, STORE, 1,
        LOAD, 0, PUSH, 20000000, LT, JZ, 41,
        LOAD, 1, PUSH, 31, MUL, LOAD, 0, DUP, MUL, ADD,
        PUSH, 1000003, MOD, STORE, 1,
        LOAD, 0, PUSH, 1, ADD, STORE, 0,
        JMP, 8,
        0, 0,
        HALT };
    long vars[4] = {0};
    long steps = run(code, vars);
    printf("%ld %ld\n", vars[1], steps);
    return 0;
}
