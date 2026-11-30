/* the C side of tests/programs/c_abi.cp: one function per corner of the
 * System V calling convention. built by tests/run_tests.sh when a C compiler
 * is around:  cc -shared -fPIC -o tests/programs/c_abi.so tests/programs/c_abi.c
 */
#include <stdarg.h>
#include <stdint.h>

typedef struct { int64_t a, b; } two_ints;               /* INTEGER, INTEGER */
typedef struct { double x, y; } two_doubles;              /* SSE, SSE */
typedef struct { int64_t id; double w; } mixed;           /* INTEGER, SSE */
typedef struct { float x, y, z; } vec3f;                  /* SSE (2 floats), SSE (1 float) */
typedef struct { char r, g, b; } rgb;                     /* 3 bytes, INTEGER */
typedef struct { int32_t a; int16_t b; char c; } odd7;    /* 8 bytes (7 + pad), INTEGER */
typedef struct { int64_t a, b, c; double d; } big;        /* 32 bytes: MEMORY */

int64_t sum10(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h, int64_t i, int64_t j)
{ return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j; }

double fsum10(double a, double b, double c, double d, double e, double f, double g, double h, double i, double j)
{ return a + 2*b + 3*c + 4*d + 5*e + 6*f + 7*g + 8*h + 9*i + 10*j; }

double mix(int32_t a, double b, float c, int8_t d, double e, uint16_t f, float g)
{ return a * 1000000.0 + b * 1000.0 + c * 100.0 + d * 10.0 + e + f * 0.5 + g * 0.25; }

float half(float x) { return x / 2; }
int8_t neg8(int8_t x) { return (int8_t)-x; }
int16_t mul16(int16_t a, int16_t b) { return (int16_t)(a * b); }
uint32_t big32(void) { return 4000000000u; }
int32_t minus1(void) { return -1; }
_Bool is_even(int64_t x) { return x % 2 == 0; }

int64_t two_ints_sum(two_ints t) { return t.a * 10 + t.b; }
double two_doubles_dot(two_doubles p, two_doubles q) { return p.x * q.x + p.y * q.y; }
double mixed_val(mixed m) { return m.id + m.w; }
float vec3f_len2(vec3f v) { return v.x * v.x + v.y * v.y + v.z * v.z; }
int64_t rgb_pack(rgb c) { return c.r * 65536 + c.g * 256 + c.b; }
int64_t odd7_sum(odd7 o) { return o.a + o.b + o.c; }
double big_sum(big b) { return b.a + b.b + b.c + b.d; }

/* registers run out: the struct goes to the stack whole */
int64_t late_struct(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, two_ints t) { return a + b + c + d + e + t.a * 100 + t.b; }

two_ints make_two_ints(int64_t a, int64_t b) { two_ints t = { a, b }; return t; }
two_doubles make_two_doubles(double x, double y) { two_doubles t = { x, y }; return t; }
mixed make_mixed(int64_t id, double w) { mixed m = { id, w }; return m; }
vec3f make_vec3f(float x, float y, float z) { vec3f v = { x, y, z }; return v; }
rgb make_rgb(int r, int g, int b) { rgb c = { (char)r, (char)g, (char)b }; return c; }
big make_big(int64_t a) { big b = { a, a * 2, a * 3, a * 0.5 }; return b; }

int64_t vsum(int n, ...)
{
    va_list ap;
    va_start(ap, n);
    int64_t s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, int64_t);
    va_end(ap);
    return s;
}

double vfsum(int n, ...) /* doubles through `...`: al counts the xmm registers */
{
    va_list ap;
    va_start(ap, n);
    double s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, double);
    va_end(ap);
    return s;
}

/* calls back into .cp */
int64_t apply(int64_t (*f)(int64_t, int64_t), int64_t a, int64_t b) { return f(a, b); }
double apply_f(double (*f)(double, float), double x) { return f(x, 0.5f); }
int64_t apply_struct(int64_t (*f)(two_ints, mixed), int64_t k)
{
    two_ints t = { k, k + 1 };
    mixed m = { k * 10, 0.5 };
    return f(t, m);
}
two_doubles apply_ret(two_doubles (*f)(double), double x) { return f(x); }
int64_t apply_many(int64_t (*f)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t))
{ return f(1, 2, 3, 4, 5, 6, 7, 8); }
