// what the inliner and the passes after it must keep: self recursion unrolled
// into itself, calls in loops inlined, returns from the middle of an
// expression (never inlined), scalar arguments read from their source, the
// branch free math.sqrt, global arrays indexed with a register
import "math"

struct v3 { float x; float y; float z }

int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)
int tak(int x, int y, int z) => y < x ? tak(tak(x - 1, y, z), tak(y - 1, z, x), tak(z - 1, x, y)) : z
int ack(int m, int n)
{
    if (m == 0) return n + 1
    if (n == 0) return ack(m - 1, 1)
    return ack(m - 1, ack(m, n - 1))
}
int depth(int n) => n == 0 ? 0 : 1 + depth(n - 1)          // deep: every level still returns
int collatz(int n, int steps) => n == 1 ? steps : collatz(n % 2 == 0 ? n / 2 : 3 * n + 1, steps + 1)

struct tree { tree * l; tree * r; int v }
tree * build(int d, int v)
{
    let t = (tree *)alloc(sizeof(tree))
    t->v = v
    if (d > 0) { t->l = build(d - 1, v * 2); t->r = build(d - 1, v * 2 + 1) }
    return t
}
int walk(tree * t) => t ? t->v + walk(t->l) + walk(t->r) : 0
void drop(tree * t) { if (!t) return; drop(t->l); drop(t->r); free(t) }

// a return from the middle of an expression: more than its value on the stack
RESULT<int> half(int n)
{
    if (n % 2 == 0) return OK(n / 2)
    return ERR(INVALID)
}
RESULT<int> quarter_plus(int n, int k) => OK(k + half(half(n)?)?)

// scalar arguments of an inlined call, with the source changing afterwards
uint rotr(uint x, uint n) => ((x >> n) | (x << (32u - n))) & 0xffffffffu
uint mix(uint a, uint b) => rotr(a, 7u) ^ rotr(b, 13u) ^ (a + b)

int pick(int kind, int a, int b)
{
    switch (kind)
    {
        case 0: return a + b
        case 1: return a - b
        case 2: return a * b
        case 3: return a / (b == 0 ? 1 : b)
    }
    return 0
}

float len3(v3 & a) => math.sqrt(a.x * a.x + a.y * a.y + a.z * a.z)
float dist(v3 & a, v3 & b)
{
    v3 d = {a.x - b.x, a.y - b.y, a.z - b.z}
    return len3(d)
}

int table[16]
uint32 words[8] = {1, 2, 3, 0xffffffff, 5, 6, 7, 8}

int main()
{
    println(fib(27), tak(18, 12, 6), ack(2, 300), ack(3, 5), depth(50000), collatz(27, 0))
    let t = build(10, 1)
    println(walk(t))
    drop(t)

    let good = 0
    let bad = 0
    for (let i = 0; i < 40; i++)
    {
        RESULT<int> q = quarter_plus(i, 100)
        if (q) good += q.or_else(0)
        else bad++
    }
    println(good, bad)

    uint a = 0x12345678u
    uint b = 0x9abcdef0u
    for (let i = 0; i < 1000; i++)
    {
        let m = mix(a, b)
        a = b                        // the arguments' sources change right after the call
        b = m & 0xffffffffu
    }
    println(a, b)

    let acc = 0
    for (let i = 0; i < 2000; i++) acc += pick(i % 5, i, i % 7)
    println(acc)

    v3 p = {1.0, 2.0, 2.0}
    v3 q = {4.0, 6.0, 2.0}
    float s = 0.0
    for (let i = 0; i < 100; i++)
    {
        p.x += 0.5
        s += dist(p, q) / (1.0 + len3(p))
    }
    println(s, math.sqrt(-4.0), math.sqrt(0.0), 1.0 / math.sqrt(-0.0), math.sqrt(2.25))

    for (let i = 0; i < 16; i++) table[i] = i * i + (int)words[i % 8]
    let ts = 0
    for (let i = 0; i < 16; i++) ts += table[i] ^ (int)words[(i * 3) % 8]
    println(ts)
    return 0
}
