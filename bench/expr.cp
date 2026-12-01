// a tiny language front end: generate 3000 expression strings, tokenize + parse them into heap
// allocated syntax trees (recursive descent), constant fold, then evaluate each tree 400 times
struct node { int kind; int value; node * left; node * right }   // kind: 0 num, 1 x, 2 +, 3 -, 4 *

uint seed = 3u

int next_rand()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (int)(seed >> 33u)
}

// ---- generating source text
char * buf
int blen

void emit(char c) { buf[blen] = c; blen++ }

void gen(int depth)
{
    if (depth == 0 || next_rand() % 5 == 0)
    {
        if (next_rand() % 3 == 0) { emit('x'); return }
        let v = next_rand() % 1000
        if (v >= 100) emit((char)('0' + v / 100))
        if (v >= 10) emit((char)('0' + v / 10 % 10))
        emit((char)('0' + v % 10))
        return
    }
    let paren = next_rand() % 2 == 0
    if (paren) emit('(')
    gen(depth - 1)
    emit(' ')
    let op = next_rand() % 3
    emit(op == 0 ? '+' : op == 1 ? '-' : '*')
    emit(' ')
    gen(depth - 1)
    if (paren) emit(')')
}

// ---- parsing
char * src
int pos

node * make(int kind, int value, node * l, node * r)
{
    let n = (node *)alloc(sizeof(node))
    n->kind = kind
    n->value = value
    n->left = l
    n->right = r
    return n
}

void skip() { while (src[pos] == ' ') pos++ }

node * atom()
{
    skip()
    if (src[pos] == '(')
    {
        pos++
        let e = expr()
        skip()
        pos++       // ')'
        return e
    }
    if (src[pos] == 'x') { pos++; return make(1, 0, null, null) }
    let v = 0
    while (src[pos] >= '0' && src[pos] <= '9') { v = v * 10 + (int)src[pos] - '0'; pos++ }
    return make(0, v, null, null)
}

node * term()
{
    let l = atom()
    while (true)
    {
        skip()
        if (src[pos] != '*') return l
        pos++
        l = make(4, 0, l, atom())
    }
    return l
}

node * expr()
{
    let l = term()
    while (true)
    {
        skip()
        let c = src[pos]
        if (c != '+' && c != '-') return l
        pos++
        l = make(c == '+' ? 2 : 3, 0, l, term())
    }
    return l
}

// ---- passes
int apply(int kind, int a, int b)
{
    switch (kind)
    {
        case 2: return (a + b) % 1000003
        case 3: return (a - b) % 1000003
        case 4: return a * b % 1000003
    }
    return 0
}

node * fold(node * n)
{
    if (n->kind < 2) return n
    n->left = fold(n->left)
    n->right = fold(n->right)
    if (n->left->kind == 0 && n->right->kind == 0)
    {
        n->value = apply(n->kind, n->left->value, n->right->value)
        n->kind = 0
        free(n->left)
        free(n->right)
        n->left = null
        n->right = null
    }
    return n
}

int eval(node * n, int x)
{
    switch (n->kind)
    {
        case 0: return n->value
        case 1: return x
    }
    return apply(n->kind, eval(n->left, x), eval(n->right, x))
}

int size(node * n) => n ? 1 + size(n->left) + size(n->right) : 0

void destroy(node * n)
{
    if (!n) return
    destroy(n->left)
    destroy(n->right)
    free(n)
}

int main()
{
    buf = (char *)alloc(1 << 16)
    let total = 0
    let nodes = 0
    let chars = 0
    for (let e = 0; e < 3000; e++)
    {
        blen = 0
        gen(11)
        buf[blen] = (char)0
        chars += blen
        src = buf
        pos = 0
        let tree = fold(expr())
        nodes += size(tree)
        for (let x = 0; x < 400; x++) total = (total + eval(tree, x)) % 1000000007
        destroy(tree)
    }
    free(buf)
    println(f"{chars} {nodes} {total}")
    return 0
}
