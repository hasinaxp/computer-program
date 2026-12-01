// int8 int16 int32 uint16 uint32 float32: C's sizes and layout, values that
// wrap like C's, float32 arithmetic rounded like C's

struct pixel { uint16 r; uint16 g; uint16 b; byte a }        // 8 bytes, as in C
struct rec { int8 tag; int32 id; int16 kind; float32 w; int x } // 24 bytes

int32 add32(int32 a, int32 b) => a + b          // promotes to int, wraps on return
float32 half(float32 x) => x / 2
float32 * first(float32 * p) => p

int main()
{
    println(f"sizes {sizeof(int8)} {sizeof(int16)} {sizeof(int32)} {sizeof(uint16)} {sizeof(uint32)} {sizeof(float32)}")
    println(f"pixel {sizeof(pixel)}, rec {sizeof(rec)}")

    // narrowing wraps, sign extension survives memory
    int8 a = 200
    uint16 b = -1
    int32 c = 3000000000
    uint32 d = -1
    int16 e = 40000
    println(f"{a} {b} {c} {d} {e}")
    a = 127
    a++
    println(f"int8 127 + 1 = {a}")
    a -= 1
    println(f"then -1 = {a}")
    d += 2
    println(f"uint32 max + 2 = {d}")

    // arithmetic promotes to int (no overflow in between)
    int32 big = 2000000000
    println(f"big + big as int = {big + big}, stored back in int32: {add32(big, big)}")

    // arrays and pointers of sized types
    let xs = int16[5]
    for (let i = 0; i < 5; i++) xs[i] = -1000 * i
    int sum = 0
    for (let i = 0; i < 5; i++) sum += xs[i]
    println(f"int16 sum {sum}, 3rd {xs[3]}, bytes apart {(char *)&xs[1] - (char *)&xs[0]}")
    int32 cells[4] = { -1, 2, -3, 4 }
    int32 * p = cells
    p += 2
    println(f"*p = {*p}, p[1] = {p[1]}")

    // struct layout and fields
    rec r = { -5, 123456, -2, 1.5, 99 }
    r.kind--
    println(f"rec {r.tag} {r.id} {r.kind} {r.w} {r.x}")
    pixel px = { 65535, 1, 2, 255 }
    px.r += 1
    println(f"pixel {px.r} {px.g} {px.b} {px.a}")

    // float32: every result rounded to single precision
    float32 f = 0.1
    float32 g = 0.2
    float64_check(f, g)
    float32 h = half(3)
    println(f"half(3) = {h}, f + g = {f + g}, as float {(float)f}")
    float32 third = 1.0 / 3
    println(f"1/3 as float32 = {third}")
    float32 vals[3] = { 1.25, 2.5, 16777217 }
    println(f"{vals[0]} {vals[1]} {vals[2]} (2^24 + 1 rounds)")
    println(f"*first = {*first(vals)}, sum {vals[0] + vals[1]}")

    // conversions and casts
    println(f"(int8)300 = {(int8)300}, (uint16)70000 = {(uint16)70000}, (int32)-1.9 = {(int32)-1.9}")
    println(f"(int8)200.0 = {(int8)200.0}, (float32)16777217 = {(float32)16777217}")
    int8 m = -1
    uint32 u = m
    println(f"int8 -1 -> uint32 {u}, -> int {(int)m}, ~m {~m}")
    println(f"compare: {m < 0} {u > 0} {(int16)-1 == m}")
    return 0
}

void float64_check(float32 a, float32 b)
{
    float32 s = a + b
    float32 want = 0.3
    println(f"0.1f + 0.2f == 0.3f: {s == want}, exactly single: {(float)s == 0.30000001192092896} {(float)a != 0.1}")
}
