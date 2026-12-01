// the C calling convention, corner by corner, against tests/programs/c_abi.c
// (built into c_abi.so by tests/run_tests.sh): many arguments, every struct
// class, struct results, small integer results, varargs, and callbacks

struct two_ints { int a; int b }
struct two_doubles { float x; float y }
struct mixed { int id; float w }
struct vec3f { float32 x; float32 y; float32 z }
struct rgb { char r; char g; char b }
struct odd7 { int32 a; int16 b; char c }
struct big { int a; int b; int c; float d }

extern "./c_abi.so" {
    int sum10(int a, int b, int c, int d, int e, int f, int g, int h, int i, int j)
    float fsum10(float a, float b, float c, float d, float e, float f, float g, float h, float i, float j)
    float mix(int32 a, float b, float32 c, int8 d, float e, uint16 f, float32 g)
    float32 half(float32 x)
    int8 neg8(int8 x)
    int16 mul16(int16 a, int16 b)
    uint32 big32()
    int32 minus1()
    bool is_even(int x)

    int two_ints_sum(two_ints t)
    float two_doubles_dot(two_doubles p, two_doubles q)
    float mixed_val(mixed m)
    float32 vec3f_len2(vec3f v)
    int rgb_pack(rgb c)
    int odd7_sum(odd7 o)
    float big_sum(big b)
    int late_struct(int a, int b, int c, int d, int e, two_ints t)

    two_ints make_two_ints(int a, int b)
    two_doubles make_two_doubles(float x, float y)
    mixed make_mixed(int id, float w)
    vec3f make_vec3f(float32 x, float32 y, float32 z)
    rgb make_rgb(int32 r, int32 g, int32 b)
    big make_big(int a)

    int vsum(int32 n, ...)
    float vfsum(int32 n, ...)

    int apply(extern fn(int, int) -> int f, int a, int b)
    float apply_f(extern fn(float, float32) -> float f, float x)
    int apply_struct(extern fn(two_ints, mixed) -> int f, int k)
    two_doubles apply_ret(extern fn(float) -> two_doubles f, float x)
    int apply_many(extern fn(int, int, int, int, int, int, int, int) -> int f)
}

int sub(int a, int b) => a - b
float scale(float x, float32 k) => x * k
int peek(two_ints t, mixed m) => t.a * 1000 + t.b * 100 + m.id + (int)(m.w * 10)
two_doubles pair(float x) => two_doubles{ x, x * 2 }
int weigh(int a, int b, int c, int d, int e, int f, int g, int h) => a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h

int main()
{
    println(f"sum10 {sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10)} fsum10 {fsum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10.5)}")
    println(f"mix {mix(3, 2.5, 1.5, -4, 0.125, 65535, 8)}")
    println(f"half {half(5)} neg8 {neg8(-128)} {neg8(5)} mul16 {mul16(300, 300)} big32 {big32()} minus1 {minus1()}")
    println(f"is_even {is_even(10)} {is_even(7)}")

    println(f"two_ints {two_ints_sum(two_ints{ 4, 2 })} dot {two_doubles_dot(two_doubles{ 1, 2 }, two_doubles{ 3, 4 })}")
    println(f"mixed {mixed_val(mixed{ 40, 0.5 })} vec3f {vec3f_len2(vec3f{ 1, 2, 3 })}")
    println(f"rgb {rgb_pack(rgb{ 'A', 'B', 'C' })} odd7 {odd7_sum(odd7{ 100000, -5, 'x' })} big {big_sum(big{ 1, 2, 3, 0.25 })}")
    println(f"late_struct {late_struct(1, 2, 3, 4, 5, two_ints{ 6, 7 })}")

    let t = make_two_ints(-3, 9)
    let d = make_two_doubles(1.5, -2)
    let m = make_mixed(77, 0.75)
    let v = make_vec3f(0.5, 1.5, -2.25)
    let c = make_rgb(1, 2, 255)
    let b = make_big(10)
    println(f"made {t.a} {t.b} / {d.x} {d.y} / {m.id} {m.w} / {v.x} {v.y} {v.z} / {(int)c.r} {(int)c.g} {(int)c.b} / {b.a} {b.b} {b.c} {b.d}")

    println(f"vsum {vsum(4, 10, 20, 30, 40)} vfsum {vfsum(3, 0.5, 1.25, 2.0)}")
    let small = (int8)-1
    println(f"varargs promote: {vsum(2, small, (int16)300)}")

    println(f"callbacks: {apply(sub, 10, 3)} {apply_f(scale, 6)} {apply_struct(peek, 5)}")
    let p = apply_ret(pair, 1.25)
    println(f"struct result through a callback: {p.x} {p.y}; eight arguments: {apply_many(weigh)}")
    println(f"lambda: {apply((int a, int b) => a * b, 6, 7)}")

    extern fn(int, int) -> int f = sub
    println(f"through a variable: {apply(f, 1, 2)}, called from .cp: {f(9, 4)}")
    return 0
}
