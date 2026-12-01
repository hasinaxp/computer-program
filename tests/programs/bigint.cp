// lib/math.cp: floats, random, bigint (checked against python), and what bigint needed:
// _on_destroy temporaries lent to T& parameters (a + b * c, make().f()), and an
// early `return r` moving r on its own path only
import "math"
int main() {
    println(math.PI, math.E, math.sqrt(2.0), math.sin(math.PI / 6.0), math.pow(2.0, 10), math.pow(2.0, 0.5), math.cbrt(-27.0), math.hypot(3.0, 4.0))
    println(math.gcd(84, -36), math.lcm(4, 6), math.is_nan(math.nan()), math.is_inf(-math.inf()), math.tanh(0.5))
    math.seed(42u)
    let r1 = math.rand_range(0, 100), f = math.random()
    math.seed(42u)
    println(r1 == math.rand_range(0, 100), f == math.random(), f >= 0.0 && f < 1.0)
    let a = math.big("123456789012345678901234567890")
    let b = math.big(-987654321)
    println(a, b, a + b, a - b, a * b, a / b, a % b, -a)
    let f30 = math.big(1)
    for (let i in 1..31) f30 = f30 * i
    println(f30, f30.digits(), f30 / math.big("1000000000000"), f30 % 1000007)
    println(math.pow(math.big(2), 200))
    let x = math.big(-7), y = math.big(2)
    println(x / y, x % y, x < y, y < x, x == math.big(-7), x != y, x <= -7, math.big(0), math.big(-9223372036854775807 - 1))
    let p = math.pow(math.big(3), 300)
    let q = p / math.pow(math.big(3), 150)
    println(q == math.pow(math.big(3), 150), p % math.pow(math.big(3), 150), (p + 5) % math.pow(math.big(3), 150), math.big(123456789).to_int() + 1)
    let z = a.clone()
    z += 10
    println(z, a, math.abs(b), b.sign(), math.big("-0"))
    return 0
}
