// an interpreter: a stack machine running bytecode through a switch jump table
define HALT 0
define PUSH 1
define LOAD 2
define STORE 3
define ADD 4
define SUB 5
define MUL 6
define MOD 7
define LT 8
define JZ 9
define JMP 10
define DUP 11

int run(int * code, int * vars)
{
    int stack[256]
    let sp = 0
    let pc = 0
    let steps = 0
    while (true)
    {
        steps++
        switch (code[pc])
        {
            case HALT: return steps
            case PUSH:  stack[sp] = code[pc + 1]; sp++; pc += 2; break
            case LOAD:  stack[sp] = vars[code[pc + 1]]; sp++; pc += 2; break
            case STORE: sp--; vars[code[pc + 1]] = stack[sp]; pc += 2; break
            case ADD:   sp--; stack[sp - 1] = stack[sp - 1] + stack[sp]; pc++; break
            case SUB:   sp--; stack[sp - 1] = stack[sp - 1] - stack[sp]; pc++; break
            case MUL:   sp--; stack[sp - 1] = stack[sp - 1] * stack[sp]; pc++; break
            case MOD:   sp--; stack[sp - 1] = stack[sp - 1] % stack[sp]; pc++; break
            case LT:    sp--; stack[sp - 1] = stack[sp - 1] < stack[sp] ? 1 : 0; pc++; break
            case JZ:    sp--; pc = stack[sp] == 0 ? code[pc + 1] : pc + 2; break
            case JMP:   pc = code[pc + 1]; break
            case DUP:   stack[sp] = stack[sp - 1]; sp++; pc++; break
            default:    return -1
        }
    }
    return 0
}

int main()
{
    // i = 0; acc = 1; while (i < n) { acc = (acc * 31 + i * i) % 1000003; i = i + 1 }
    int code[64] = {
        PUSH, 0, STORE, 0,
        PUSH, 1, STORE, 1,
        LOAD, 0, PUSH, 20000000, LT, JZ, 41,             // 8
        LOAD, 1, PUSH, 31, MUL, LOAD, 0, DUP, MUL, ADD,  // 15
        PUSH, 1000003, MOD, STORE, 1,                    // 25
        LOAD, 0, PUSH, 1, ADD, STORE, 0,                 // 30
        JMP, 8,                                          // 37
        0, 0,                                            // 39
        HALT }                                           // 41
    int vars[4]
    let steps = run(code, vars)
    println(f"{vars[1]} {steps}")
    return 0
}
