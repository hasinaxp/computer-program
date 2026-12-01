// simd: the vector types f32x4 ... u64x2, their operators and builtins
import "ds"

f32x4 G = {1, 2, 3, 4}
i32x4 ONES = 1
define K 3
struct particle { f32x4 pos; f32x4 vel; int id }
f32x4 lerp(f32x4 a, f32x4 b, float32 t) => a + (b - a) * t
void step(particle & p, float32 dt) { p.pos += p.vel * dt }
float32 len2(const f32x4 & v) => dot(v, v)
i32x4 twice(i32x4 v) { v *= 2; return v }

void basics()
{
    f32x4 a = {1, 2, 3, 4}
    let b = a * 2.0 + a
    println(b, sum(b), b.x, b[3])
    let m = a > 2.0
    println(m, select(m, a, 0.0))
    println(any(m), all(m), bitmask(m))
    f32x4 z = 1.5
    println(z, -a, abs(-a), sqrt(a * a), min(a, 2.5), max(a), min(a))
    i32x4 i = {1, -2, 3, -4}
    println(i * i, i << 2, i >> 1, (u32x4)i >> 1, i & 3, ~i, -i, abs(i))
    println(i == 3, i != 3, i < 0, i <= 1, i > 1, i >= -2)
    println((f32x4)i, (i32x4)(a * 1.7), shuffle(i, 3, 2, 1, 0))
    i64x2 l = {5, -7}
    println(l * l, l / 2, l % 3, min(l, 0), abs(l), l < 0, l >> 1)
    u8x16 s = {1, 2, 3, 250, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}
    println(s + 10, s * 2, s == 3, bitmask(s == 3), s >> 1, shuffle(s, 15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0))
    println(swizzle(s, (u8x16)0), sum(s), max(s))
    i16x8 h = 300
    println(h * h, h - 1000, min(h, 7), bitmask(h > 0))
    f64x2 d = {2.0, 9.0}
    println(sqrt(d), d / 4.0, dot(d, d), d < 5.0)
    a += 1.0
    a *= a
    println(a, a.w)
    a[0] = 7
    println(a, f"{a}")
    float32 arr[8] = {1, 2, 3, 4, 5, 6, 7, 8}
    let p = *(f32x4 *)&arr[4]
    *(f32x4 *)&arr[0] = p * 10.0
    println(arr[0], arr[3], p)
}

void more()
{
    let v = f32x4{4, 3, 2, 1}
    G += v
    println(G, ONES * K, (i32x4)K << 1, -(i16x8)K)
    let m = v >= 2.5
    println(m, select(m, 1.0, v), select(v < 2.0, v, 0.0))
    u64x2 u = {1, 0xFFFFFFFFFFFFFFFF}
    println(u > (u64x2)5, u >> 4, u * 3, min(u, 2))
    u32x4 w = {0, 1, 0x80000000, 0xFFFFFFFF}
    println(w > 1, (f32x4)w, max(w, 5), w / 2)
    i8x16 c = -100
    println(c - 100, abs(c), c >> 2, c << 1, (u8x16)c)
    f32x4 n = {-1.5, 2.7, -0.2, 9.9}
    println((i32x4)n, (f64x2)i64x2{3, -4})
}

int main()
{
    basics()
    more()
    f32x4 a = {0, 0, 0, 0}
    f32x4 b = {10, 20, 30, 40}
    println(lerp(a, b, 0.25))
    particle p = {.pos = {1, 1, 1, 0}, .vel = {2, 0, -2, 0}, .id = 7}
    step(p, 0.5)
    println(p.pos, p.id, len2(p.pos))
    println(b.sum(), b.min(), a.max(b), b.abs().sqrt())
    i32x4 arr[3] = {}
    for (int i = 0; i < 3; i++) arr[i] = (i32x4)i + twice({1, 2, 3, 4})
    println(arr[2], arr[2][3], twice(arr[1]))
    let v = ds.vector<f64x2>{}
    v.push(f64x2{1.0, 2.0})
    v.push((f64x2)3.0)
    println(v[0] + v[1], v.count)
    const f32x4 c = {1, 2, 3, 4}
    println(c * c, c.y, c[2])
    let s = (u8x16)'a'
    println(f"{s == (u8x16)'a'} {sizeof(f32x4)}")
    float32 big[1000] = {}
    for (int i = 0; i < 1000; i++) big[i] = (float32)i
    f32x4 acc = 0
    for (int i = 0; i < 1000; i += 4) acc += *(f32x4 *)&big[i]
    println(sum(acc))
    return 0
}
