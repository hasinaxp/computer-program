// ============================================================================
//  math.cp - numbers beyond + - * /                           import "math"
//
//      println(math.sin(math.PI / 2), math.pow(2.0, 0.5))       // 1 1.414..
//      math.seed(42); let d = math.rand_range(1, 7)            // a die roll
//      let f = math.big(1)
//      for (let i = 1; i <= 30; i++) f = f * i
//      println(f, f.digits())                                    // 30! and 33
//
//  CONSTANTS       PI TAU E SQRT2 LN2 LN10
//                  inf() nan() is_nan(x) is_inf(x)
//  FLOATS          (all take and give float)
//      roots       cbrt hypot(x, y)                    (sqrt is std)
//      rounding    floor ceil trunc round fmod(a, b)
//      exp / log   exp log log2 log10 pow(x, y)
//      trig        sin cos tan asin acos atan atan2(y, x) sinh cosh tanh
//  INTEGERS        gcd(a, b) lcm(a, b)
//  RANDOM          seed(s)           the same seed, the same numbers
//                  rand() -> uint    64 random bits
//                  random()          a float in [0, 1)
//                  rand_range(lo, hi)  an int in [lo, hi)
//                  uniform(lo, hi)     a float in [lo, hi)
//  BIGINT          arbitrary precision integers
//      big(int) big("123..")            make one
//      + - * / % == < (with a bigint or an int)   println(b) / f"{b}"
//      clone divmod(a, b, q, r) pow(b, e) abs sign is_zero to_int digits
//
//  NOTES
//      floats are written over + - * / and sqrtsd (no libm), about 1 ulp on
//      the usual ranges (sin / cos lose precision past |x| ~ 1e6). random is
//      xorshift64, not for cryptography. min, max, abs, clamp, swap are std.
//      a bigint frees itself at scope exit; clone copies one.
// ============================================================================

// ---- constants -------------------------------------------------------------------

define PI    3.141592653589793   // half a turn in radians
define TAU   6.283185307179586   // a full turn in radians (2 pi)
define E     2.718281828459045   // euler's number
define SQRT2 1.4142135623730951   // the square root of 2
define LN2   0.6931471805599453   // the natural log of 2
define LN10  2.302585092994046   // the natural log of 10

float inf() { float z = 0.0; return 1.0 / z }   // +infinity (-math.inf() for the other)
float nan() { float z = 0.0; return z / z }     // not a number: x != x
bool  is_nan(float x) => x != x   // is x not a number?
bool  is_inf(float x) => x == x && x - x != x - x   // is x +inf or -inf?

int   _fbits(float f) => *(int *)&f   // a float's bits as an int
float _bitsf(int b)   => *(float *)&b

// ---- roots and powers ------------------------------------------------------------

float sqrt(float x) => __sqrt0(x)   // one sqrtsd, correctly rounded; 0 for x <= 0, without a branch
// the cube root (negative for negative x)
float cbrt(float x)
{
    if (x == 0.0 || x != x || is_inf(x)) return x
    let a = abs(x)
    let r = exp(log(a) / 3.0)
    r = r - (r * r * r - a) / (3.0 * r * r)   // one newton step: about 1 ulp
    return x < 0.0 ? -r : r
}
float hypot(float x, float y)   // sqrt(x^2 + y^2) without overflowing on the way
{
    x = abs(x)
    y = abs(y)
    if (is_inf(x) || is_inf(y)) return inf()
    let m = max(x, y)
    if (m == 0.0) return 0.0
    let a = x / m, b = y / m
    return m * sqrt(a * a + b * b)
}
float pow(float base, int e) => __powi(base, e)   // by squaring: exact for small ints

// ---- exp, log, rounding, trigonometry ----------------------------------------

// the largest whole number <= x
float floor(float x)
{
    if (!(abs(x) < 4503599627370496.0)) return x   // 2^52 and up, inf, nan: already whole
    let t = (float)(int)x
    return t > x ? t - 1.0 : t
}
float ceil(float x)  => -floor(-x)   // the smallest whole number >= x
float trunc(float x) => x < 0.0 ? ceil(x) : floor(x)   // x without its fraction (toward zero)
float round(float x) => x < 0.0 ? -floor(0.5 - x) : floor(x + 0.5)   // halves away from zero
float fmod(float a, float b) => a - b * trunc(a / b)   // the remainder of a / b, with a's sign

float _scale2(float x, int k)   // x * 2^k
{
    while (k > 1023)  { x = x * 8.98846567431158e307; k -= 1023 }
    while (k < -1022) { x = x * 2.2250738585072014e-308; k += 1022 }
    return x * _bitsf((k + 1023) << 52)
}

// e to the power x
float exp(float x)
{
    if (x != x) return x
    if (x > 709.782712893384) return inf()
    if (x < -745.1332191019411) return 0.0
    let k = (int)floor(x * 1.4426950408889634 + 0.5)
    let fk = (float)k
    let r = x - fk * 0.6931471803691238 - fk * 1.9082149292705877e-10   // |r| <= ln2 / 2
    let p = 1.0 + r * (1.0 + r * (0.5 + r * (1.0 / 6.0 + r * (1.0 / 24.0 + r * (1.0 / 120.0
          + r * (1.0 / 720.0 + r * (1.0 / 5040.0 + r * (1.0 / 40320.0 + r * (1.0 / 362880.0
          + r * (1.0 / 3628800.0 + r * (1.0 / 39916800.0 + r * (1.0 / 479001600.0))))))))))))
    return _scale2(p, k)
}

float log(float x)   // natural log
{
    if (x != x || x < 0.0) return nan()
    if (x == 0.0) return -inf()
    if (is_inf(x)) return x
    let adj = 0
    if (x < 2.2250738585072014e-308) { x = x * 18014398509481984.0; adj = 54 }   // subnormal
    let b = _fbits(x)
    let e = ((b >> 52) & 2047) - 1023 - adj
    let m = _bitsf((b & 4503599627370495) | (1023 << 52))   // [1, 2)
    if (m > 1.4142135623730951) { m = m * 0.5; e++ }
    let f = (m - 1.0) / (m + 1.0)
    let s = f * f
    let t = s * (1.0 / 3.0 + s * (1.0 / 5.0 + s * (1.0 / 7.0 + s * (1.0 / 9.0 + s * (1.0 / 11.0
          + s * (1.0 / 13.0 + s * (1.0 / 15.0 + s * (1.0 / 17.0 + s * (1.0 / 19.0)))))))))
    return (float)e * 0.6931471805599453 + 2.0 * f * (1.0 + t)
}
float log2(float x)  => log(x) * 1.4426950408889634   // log base 2
float log10(float x) => log(x) * 0.4342944819032518   // log base 10

// x to the power y
float pow(float x, float y)
{
    if (abs(y) < 9007199254740992.0 && (float)(int)y == y) return __powi(x, (int)y)
    if (x < 0.0) return nan()
    if (x == 0.0) return y > 0.0 ? 0.0 : inf()
    return exp(y * log(x))
}

// |r| <= pi/4
float _sin_k(float r)
{
    let s = r * r
    return r + r * s * (-1.0 / 6.0 + s * (1.0 / 120.0 + s * (-1.0 / 5040.0 + s * (1.0 / 362880.0
         + s * (-1.0 / 39916800.0 + s * (1.0 / 6227020800.0 + s * (-1.0 / 1307674368000.0)))))))
}
float _cos_k(float r)
{
    let s = r * r
    return 1.0 + s * (-0.5 + s * (1.0 / 24.0 + s * (-1.0 / 720.0 + s * (1.0 / 40320.0
         + s * (-1.0 / 3628800.0 + s * (1.0 / 479001600.0 + s * (-1.0 / 87178291200.0
         + s * (1.0 / 20922789888000.0))))))))
}
// x = k pi/2 + r: returns r, and k's quadrant (0..3) in q
float _reduce(float x, int & q)
{
    let k = (int)floor(x * 0.6366197723675814 + 0.5)
    let fk = (float)k
    q = k & 3
    return ((x - fk * 1.5707963267341256) - fk * 6.077100506303966e-11) - fk * 2.0222662487111665e-21
}
// sine of x radians
float sin(float x)
{
    if (!(abs(x) < 1e15)) return nan()
    int q
    let r = _reduce(x, q)
    if (q == 0) return _sin_k(r)
    if (q == 1) return _cos_k(r)
    if (q == 2) return -_sin_k(r)
    return -_cos_k(r)
}
// cosine of x radians
float cos(float x)
{
    if (!(abs(x) < 1e15)) return nan()
    int q
    let r = _reduce(x, q)
    if (q == 0) return _cos_k(r)
    if (q == 1) return -_sin_k(r)
    if (q == 2) return -_cos_k(r)
    return _sin_k(r)
}
float tan(float x) => sin(x) / cos(x)   // tangent of x radians

// arc tangent, in -pi/2 .. pi/2
float atan(float x)
{
    if (x != x) return x
    let neg = x < 0.0
    if (neg) x = -x
    let big = x > 1.0
    if (big) x = 1.0 / x
    x = x / (1.0 + sqrt(1.0 + x * x))   // atan(x) = 2 atan(x / (1 + sqrt(1 + x^2))), twice:
    x = x / (1.0 + sqrt(1.0 + x * x))   // |x| <= tan(pi/16)
    let s = x * x
    let r = 4.0 * x * (1.0 + s * (-1.0 / 3.0 + s * (1.0 / 5.0 + s * (-1.0 / 7.0 + s * (1.0 / 9.0
          + s * (-1.0 / 11.0 + s * (1.0 / 13.0 + s * (-1.0 / 15.0 + s * (1.0 / 17.0
          + s * (-1.0 / 19.0 + s * (1.0 / 21.0 + s * (-1.0 / 23.0))))))))))))
    if (big) r = 1.5707963267948966 - r
    return neg ? -r : r
}
// the angle of the point (x, y), in -pi .. pi
float atan2(float y, float x)
{
    if (x != x || y != y) return nan()
    if (x > 0.0) return atan(y / x)
    if (x < 0.0) return y < 0.0 ? atan(y / x) - PI : atan(y / x) + PI
    if (y > 0.0) return PI / 2.0
    if (y < 0.0) return -PI / 2.0
    return 0.0
}
float asin(float x) => abs(x) > 1.0 ? nan() : atan2(x, sqrt(1.0 - x * x))   // arc sine, nan outside -1..1
float acos(float x) => abs(x) > 1.0 ? nan() : atan2(sqrt(1.0 - x * x), x)   // arc cosine, nan outside -1..1

float sinh(float x) { let a = exp(x); return (a - 1.0 / a) / 2.0 }   // hyperbolic sine
float cosh(float x) { let a = exp(x); return (a + 1.0 / a) / 2.0 }   // hyperbolic cosine
// hyperbolic tangent
float tanh(float x)
{
    if (x > 20.0) return 1.0
    if (x < -20.0) return -1.0
    let a = exp(2.0 * x)
    return (a - 1.0) / (a + 1.0)
}

// ---- integers ----------------------------------------------------------------------

// the greatest common divisor (always >= 0)
int gcd(int a, int b)
{
    a = abs(a)
    b = abs(b)
    while (b) { let t = a % b; a = b; b = t }
    return a
}
int lcm(int a, int b) => a == 0 || b == 0 ? 0 : abs(a / gcd(a, b) * b)   // the least common multiple

// ---- random numbers ----------------------------------------------------------------
// xorshift64: fast and good enough for games and simulations, not for secrets.
// seeded from the clock on first use; seed(n) makes runs repeatable.

uint _state

void seed(uint s) { _state = s ? s : 0x9e3779b97f4a7c15u }   // seed the random generator: the same seed gives the same numbers
uint rand()   // 64 random bits
{
    if (_state == 0u) seed((uint)time_ms() * 2654435761u + 1u)
    let x = _state
    x = x ^ (x << 13)
    x = x ^ (x >> 7)
    x = x ^ (x << 17)
    _state = x
    return x
}
float random() => (float)(rand() >> 11) * (1.0 / 9007199254740992.0)   // [0, 1)
int rand_range(int lo, int hi) => lo + (int)(rand() % (uint)(hi - lo))   // [lo, hi)
float uniform(float lo, float hi) => lo + (hi - lo) * random()            // [lo, hi)

// ---- bigint: arbitrary precision integers ------------------------------------------
//     let a = math.big(2)    let b = math.big("123456789012345678901234567890")
//     a + b   a - b   a * b   a / b   a % b   -a   (either side may be an int)
//     == != < <= > >=    a += b    println(a)    f"{a}"    math.pow(a, 100)
//     a.clone()    a.to_int()    a.is_zero()    a.sign()    a.digits()    math.abs(a)
//     math.divmod(a, b, q, r)
// sign and magnitude, base 10^9 limbs (printing is cheap). frees its limbs when
// it goes out of scope; `let b = a` moves a (use a.clone() for a second copy).
// / and % truncate toward zero like int: -7 / 2 is -3, -7 % 2 is -1.

define _BASE 1000000000

struct bigint { int * d; int n; int cap; bool neg }   // d[0] lowest; n == 0: zero

void _on_destroy(bigint & a) { free((char *)a.d) }

void _reserve(bigint & a, int n)
{
    if (n <= a.cap) return
    let c = a.cap ? a.cap : 4
    while (c < n) c *= 2
    a.d = (int *)realloc((char *)a.d, c * 8)
    a.cap = c
}
void _push(bigint & a, int limb) { _reserve(a, a.n + 1); a.d[a.n] = limb; a.n++ }
void _trim(bigint & a)   // drop leading zero limbs; zero has no sign
{
    while (a.n > 0 && a.d[a.n - 1] == 0) a.n--
    if (a.n == 0) a.neg = false
}

// an int as a bigint
bigint big(int v)
{
    bigint r
    r.neg = v < 0
    let u = r.neg ? 0u - (uint)v : (uint)v   // works for the smallest int too
    while (u) { _push(r, (int)(u % 1000000000u)); u = u / 1000000000u }
    return r
}
bigint big(const char * s)   // "-123...": optional sign, then digits (panics on anything else)
{
    bigint r
    let i = 0
    let neg = s[0] == '-'
    if (s[0] == '-' || s[0] == '+') i = 1
    let n = len(s)
    if (i == n) __panic(f"math.big: no digits in \"{s}\"")
    for (let k = i; k < n; k++) if (s[k] < '0' || s[k] > '9') __panic(f"math.big: not a number: \"{s}\"")
    for (let end = n; end > i; end -= 9)   // 9 digits a limb, from the right
    {
        let start = max(i, end - 9)
        let limb = 0
        for (let k = start; k < end; k++) limb = limb * 10 + (s[k] - '0')
        _push(r, limb)
    }
    r.neg = neg
    _trim(r)
    return r
}
// an independent copy (let b = a moves instead)
bigint clone(const bigint & a)
{
    bigint r
    _reserve(r, a.n)
    for (let i = 0; i < a.n; i++) r.d[i] = a.d[i]
    r.n = a.n
    r.neg = a.neg
    return r
}
bool is_zero(const bigint & a) => a.n == 0   // is it 0?
int sign(const bigint & a) => a.n == 0 ? 0 : (a.neg ? -1 : 1)   // -1, 0 or 1
bigint abs(const bigint & a) { let r = clone(a); r.neg = false; return r }   // the absolute value, a new bigint
int to_int(const bigint & a)   // the low 64 bits (wraps when it doesn't fit)
{
    uint r = 0u
    for (let i = a.n - 1; i >= 0; i--) r = r * 1000000000u + (uint)a.d[i]
    return a.neg ? (int)(0u - r) : (int)r
}

int _cmp_abs(const bigint & a, const bigint & b)
{
    if (a.n != b.n) return a.n < b.n ? -1 : 1
    for (let i = a.n - 1; i >= 0; i--) if (a.d[i] != b.d[i]) return a.d[i] < b.d[i] ? -1 : 1
    return 0
}
bigint _add_abs(const bigint & a, const bigint & b)
{
    bigint r
    let n = max(a.n, b.n)
    _reserve(r, n + 1)
    let carry = 0
    for (let i = 0; i < n; i++)
    {
        let s = carry + (i < a.n ? a.d[i] : 0) + (i < b.n ? b.d[i] : 0)
        carry = s >= _BASE ? 1 : 0
        r.d[i] = s - carry * _BASE
    }
    r.n = n
    if (carry) _push(r, carry)
    return r
}
bigint _sub_abs(const bigint & a, const bigint & b)   // |a| >= |b|
{
    bigint r
    _reserve(r, a.n)
    let borrow = 0
    for (let i = 0; i < a.n; i++)
    {
        let s = a.d[i] - borrow - (i < b.n ? b.d[i] : 0)
        borrow = s < 0 ? 1 : 0
        r.d[i] = s + borrow * _BASE
    }
    r.n = a.n
    _trim(r)
    return r
}
bigint _add(const bigint & a, const bigint & b, bool bneg)   // a + (bneg ? -|b| : |b|)
{
    if (a.neg == bneg) { let r = _add_abs(a, b); r.neg = a.neg; _trim(r); return r }
    if (_cmp_abs(a, b) >= 0) { let r = _sub_abs(a, b); r.neg = a.neg; _trim(r); return r }
    let r = _sub_abs(b, a)
    r.neg = bneg
    _trim(r)
    return r
}

bigint operator+(const bigint & a, const bigint & b) => _add(a, b, b.neg)   // a + b
bigint operator-(const bigint & a, const bigint & b) => _add(a, b, !b.neg)   // a - b
bigint operator-(const bigint & a) { let r = clone(a); if (r.n) r.neg = !r.neg; return r }   // -a
// a * b
bigint operator*(const bigint & a, const bigint & b)
{
    bigint r
    if (a.n == 0 || b.n == 0) return r
    let n = a.n + b.n
    _reserve(r, n)
    for (let i = 0; i < n; i++) r.d[i] = 0
    for (let i = 0; i < a.n; i++)
    {
        let carry = 0
        let x = a.d[i]
        for (let j = 0; j < b.n; j++)   // < 10^18 + 2 10^9: fits an int
        {
            let t = r.d[i + j] + x * b.d[j] + carry
            carry = t / _BASE
            r.d[i + j] = t % _BASE
        }
        for (let k = i + b.n; carry; k++)
        {
            let t = r.d[k] + carry
            carry = t / _BASE
            r.d[k] = t % _BASE
        }
    }
    r.n = n
    r.neg = a.neg != b.neg
    _trim(r)
    return r
}

// q = a / b, r = a % b (truncated, like int). long division a limb at a time;
// each quotient limb is found by binary search (b * x <= the running remainder)
void divmod(const bigint & a, const bigint & b, bigint & q, bigint & r)
{
    if (b.n == 0) __panic("math.bigint: division by zero")
    q.n = 0
    q.neg = false
    r.n = 0
    r.neg = false
    if (_cmp_abs(a, b) < 0) { _reserve(r, a.n); for (let i = 0; i < a.n; i++) r.d[i] = a.d[i]; r.n = a.n; r.neg = a.neg; return }
    _reserve(q, a.n)
    q.n = a.n
    if (b.n == 1)   // one limb: plain short division
    {
        let rem = 0
        let x = b.d[0]
        for (let i = a.n - 1; i >= 0; i--)
        {
            let cur = rem * _BASE + a.d[i]
            q.d[i] = cur / x
            rem = cur % x
        }
        if (rem) _push(r, rem)
    }
    else
    {
        bigint t   // b * x, reused
        _reserve(t, b.n + 1)
        for (let i = a.n - 1; i >= 0; i--)
        {
            _push(r, 0)   // r = r * BASE + a.d[i]
            for (let k = r.n - 1; k > 0; k--) r.d[k] = r.d[k - 1]
            r.d[0] = a.d[i]
            _trim(r)
            let lo = 0, hi = _BASE - 1
            while (lo < hi)   // the largest x with |b| * x <= r
            {
                let mid = (lo + hi + 1) / 2
                _mul_small(t, b, mid)
                if (_cmp_abs(t, r) <= 0) lo = mid
                else hi = mid - 1
            }
            q.d[i] = lo
            if (lo)
            {
                _mul_small(t, b, lo)
                r = _sub_abs(r, t)
            }
        }
    }
    q.neg = a.neg != b.neg
    r.neg = a.neg
    _trim(q)
    _trim(r)
}
void _mul_small(bigint & t, const bigint & b, int x)   // t = |b| * x, x < BASE
{
    t.n = 0
    let carry = 0
    for (let j = 0; j < b.n; j++)
    {
        let v = b.d[j] * x + carry
        carry = v / _BASE
        _push(t, v % _BASE)
    }
    if (carry) _push(t, carry)
    _trim(t)
}
// a / b, truncating toward zero
bigint operator/(const bigint & a, const bigint & b) { bigint q; bigint r; divmod(a, b, q, r); return q }
// a % b, with a's sign
bigint operator%(const bigint & a, const bigint & b) { bigint q; bigint r; divmod(a, b, q, r); return r }

bool operator==(const bigint & a, const bigint & b) => a.neg == b.neg && _cmp_abs(a, b) == 0   // a == b
// a < b
bool operator<(const bigint & a, const bigint & b)
{
    if (a.neg != b.neg) return a.neg
    let c = _cmp_abs(a, b)
    return a.neg ? c > 0 : c < 0
}

// mixed with int: the int becomes a bigint
bigint operator+(const bigint & a, int b) => a + big(b)
bigint operator+(int a, const bigint & b) => big(a) + b   // int + bigint
bigint operator-(const bigint & a, int b) => a - big(b)   // bigint - int
bigint operator-(int a, const bigint & b) => big(a) - b   // int - bigint
bigint operator*(const bigint & a, int b) => a * big(b)   // bigint * int
bigint operator*(int a, const bigint & b) => big(a) * b   // int * bigint
bigint operator/(const bigint & a, int b) => a / big(b)   // bigint / int
bigint operator%(const bigint & a, int b) => a % big(b)   // bigint % int
bool operator==(const bigint & a, int b) => a == big(b)   // bigint == int
bool operator<(const bigint & a, int b) => a < big(b)   // bigint < int
bool operator<(int a, const bigint & b) => big(a) < b   // int < bigint

bigint pow(const bigint & a, int e)   // by squaring; e >= 0
{
    if (e < 0) __panic("math.pow(bigint, e): e must be >= 0")
    let r = big(1)
    let x = clone(a)
    while (e > 0)
    {
        if (e & 1) r = r * x
        e = e >> 1
        if (e) x = x * x
    }
    return r
}

char * __str__(const bigint & a)   // decimal
{
    if (a.n == 0) return to_str("0")
    __sb_t b = {0}
    if (a.neg) __sb_char(b, '-')
    __sb_add(b, a.d[a.n - 1])
    for (let i = a.n - 2; i >= 0; i--)   // the lower limbs: 9 digits each, zero padded
    {
        let x = a.d[i]
        for (let p = 100000000; p > 0; p = p / 10) { __sb_char(b, (char)('0' + x / p % 10)) }
    }
    return __sb_finish(b)
}
int digits(const bigint & a)   // decimal digits (0 has one)
{
    if (a.n == 0) return 1
    let c = (a.n - 1) * 9
    for (let x = a.d[a.n - 1]; x > 0; x = x / 10) c++
    return c
}
