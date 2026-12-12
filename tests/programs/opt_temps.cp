// pins down what the optimizer's temporary / rotate / register passes must keep:
// single use lets moved to their use, rematerialized addresses, rotates, lent registers

uint rotr32(uint x, uint n) => ((x >> n) | (x << (32u - n))) & 0xffffffffu
uint rotr64(uint x, uint n) => (x >> n) | (x << (64u - n))

struct p2 { float a; float b }

float d2(p2 & p, p2 & q)
{
    let da = p.a - q.a
    let db = p.b - q.b
    return da * da + db * db
}

int div_many(int a, int b, int c, int d, int e) // pressure on the pool around division
{
    let x = a / b + c % d
    let y = (x * e) / (b + 1) - a % (c + 1)
    return x + y + (d << (e & 7)) + (a >> (b & 3))
}

int main()
{
    // 32 bit rotates: a value known below 2^32, and one that isn't (must stay shifts)
    uint h = 0x12345678u
    uint big = 0x1234567890abcdefu
    for (let i = 1; i < 32; i += 7)
        println(f"{rotr32(h, (uint)i)} {rotr32(big, (uint)i)} {rotr64(big, (uint)i)}")

    // a single use temporary must not move past a write to what it reads
    let a = 3
    let b = 4
    let t = a * 10 + b
    a = 100
    let u = a + 1
    println(f"{t} {u}")

    // a temporary moved into its use, with a call in between that doesn't touch it
    let s = b * b
    println("between")
    println(s + 1)

    // inlined reference arguments inside a loop: &pts[i] invariant in the j loop
    let pts = p2[5]
    for (let i = 0; i < 5; i++) { pts[i].a = (float)i; pts[i].b = (float)(i * i) }
    float total = 0.0
    for (let i = 0; i < 5; i++)
    {
        let best = d2(pts[i], pts[0])
        for (let j = 1; j < 5; j++)
        {
            let dd = d2(pts[i], pts[j])
            if (dd > best) best = dd
        }
        total += best
    }
    println((int)total)

    // a loop that never runs: what it would load must not be loaded early
    p2 * nothing = null
    for (let j = 5; j < 3; j++) total += nothing->a
    println((int)total)

    // many live integers in a call-free loop (registers lent from the pool)
    uint v0 = 1u
    uint v1 = 2u
    uint v2 = 3u
    uint v3 = 4u
    uint v4 = 5u
    uint v5 = 6u
    uint v6 = 7u
    uint v7 = 8u
    for (let i = 0; i < 1000; i++)
    {
        let m0 = rotr32(v4, 6u) ^ rotr32(v4, 11u)
        let m1 = (v4 & v5) ^ (~v4 & v6)
        let m2 = (v0 & v1) ^ (v0 & v2) ^ (v1 & v2)
        let n1 = (v7 + m0 + m1 + (uint)i) & 0xffffffffu
        let n2 = (rotr32(v0, 2u) + m2) & 0xffffffffu
        v7 = v6; v6 = v5; v5 = v4
        v4 = (v3 + n1) & 0xffffffffu
        v3 = v2; v2 = v1; v1 = v0
        v0 = (n1 + n2) & 0xffffffffu
    }
    println(f"{v0} {v1} {v2} {v3} {v4} {v5} {v6} {v7}")
    println(div_many(1000, 7, 13, 5, 3))
    return 0
}
