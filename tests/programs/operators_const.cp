// operator overloading (free functions) and const

const N = 4
const int SHIFT = N * 2 + 1
const float SCALE = 1.5
enum mode_t { slow, fast }
const mode_t DEFAULT_MODE = fast

struct vec2_t { float x; float y }

vec2_t operator + (vec2_t a, vec2_t b) { vec2_t r = {a.x + b.x, a.y + b.y}; return r }
vec2_t operator - (vec2_t a, vec2_t b) { vec2_t r = {a.x - b.x, a.y - b.y}; return r }
vec2_t operator - (vec2_t a) { vec2_t r = {-a.x, -a.y}; return r }                 // unary
vec2_t operator * (vec2_t a, float k) { vec2_t r = {a.x * k, a.y * k}; return r }
vec2_t operator * (float k, vec2_t a) { vec2_t r = {a.x * k, a.y * k}; return r }
float  operator @ (vec2_t a, vec2_t b) => a.x * b.x + a.y * b.y // dot
bool   operator == (const vec2_t & a, const vec2_t & b) => a.x == b.x && a.y == b.y
bool   operator < (vec2_t a, vec2_t b) => a.x * a.x + a.y * a.y < b.x * b.x + b.y * b.y

struct ivec_t { int items[N]; int len }

int * operator [] (ivec_t & v, int i) => &v.items[i]
const int * operator [] (const ivec_t & v, int i) => &v.items[i]
void operator += (ivec_t & v, int x) { v.items[v.len] = x; v.len++ }
int  operator () (ivec_t & v, int scale) { int s = 0; for (let i in 0..v.len) s += v.items[i] * scale; return s }

struct flag_t { bool on }
flag_t operator && (flag_t a, flag_t b) { flag_t r = {a.on && b.on}; return r }
bool   operator ! (flag_t a) => !a.on
void   operator ++ (flag_t & f) { f.on = true }

struct count_t { int n }
count_t operator + (count_t a, int b) { count_t r = {a.n + b}; return r }

int sum(const int * p, int n)
{
    int s = 0
    for (let i in 0..n) s += p[i]
    return s
}

int total(const ivec_t & v) => v[0] + v[v.len - 1]

int main()
{
    vec2_t a = {1, 2}, b = {3, 4}
    let c = a + b * 2.0
    print(f"{c.x} {c.y}")                  // 7 10
    let d = -a
    print(f"{d.x} {d.y}")                  // -1 -2
    print(a @ b)                           // 11
    vec2_t two = {2, 4}
    print(2.0 * a == two)                  // true
    print(a != b)                          // true: !(a == b)
    print(f"{a < b} {a > b} {a <= b} {b >= a}") // true false true true

    ivec_t v = {}
    v += 10
    v += 20
    v += 30
    v[1] = 25                              // *operator[](v, 1) = 25
    v[2] += 5
    print(f"{v[0]} {v[1]} {v[2]} {v.len}") // 10 25 35 3
    print(v(2))                            // operator(): 140
    print(total(v))                        // 45

    flag_t f = {true}, g = {false}
    print(f"{(f && g).on} {!g}")          // false true
    ++g
    print(g.on)                            // true

    count_t k = {1}
    k += 41                                // k = k + 41 through operator+
    print(k.n)                             // 42

    const x = 5
    const int y = x * 2
    let z = x                              // a copy: writable
    z++
    print(f"{x} {y} {z}")                  // 5 10 6

    const int table[4] = {1, 2, 3, 4}
    print(sum(table, N))                   // 10: const int[4] -> const int*
    int buf[N] = {5, 5, 5, 5}
    print(sum(buf, N))                     // 20: int* -> const int* is fine

    const vec2_t origin = {}
    vec2_t moved = origin                  // copying a const value is fine
    moved.x = 3
    print(f"{moved.x} {origin.x}")        // 3 0

    print(f"{SHIFT} {SCALE} {DEFAULT_MODE}") // 9 1.5 1
    int big[SHIFT] = {}
    print(sizeof(ivec_t))                  // 40
    return 0
}
