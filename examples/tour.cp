// a quick tour of the smaller features, doubling as the language's stress test.

define GREETING "computer program"

let answer = 6 * 7          // `let` works for globals too (inferred: int)
int table[4] = {1, 2, 3}    // partial initializers zero the rest

int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)

void bump(int & x, int by) { x += by }   // references

int main()
{
    println(concat(GREETING, f": the answer is {answer}"))   // macro + hoisted globals
    println(f"fib(20) = {fib(20)}")

    // references mutate the caller's variable
    let v = 10
    bump(v, 32)
    println(f"bumped to {v}")

    // pointers and pointer arithmetic
    let p = &table[0]
    p++
    *p = 20
    println(f"table = {table[0]} {table[1]} {table[2]} {table[3]}")
    println(f"p - table = {p - &table[0]}")

    // uint is unsigned in division, shifts and comparisons
    uint u = 0 - 1u
    println(f"uint wraps: {u / 2u > 100u}")

    // compound assignment, ++/--, casts
    let x = 7
    x <<= 2
    x--
    println(f"x = {x}, as char = {(char)(x + 70)}, as float = {(float)x / 2.0}")

    // hex + bitwise
    let mask = 0xF0 | 0x0F
    println(f"mask = {mask}, ~0 = {~0}")

    // break / continue / nested loops
    let found = 0
    for (let i = 2; i < 100; i++)
    {
        let prime = true
        for (let j = 2; j * j <= i; j++)
            if (i % j == 0) { prime = false; break }
        if (!prime) continue
        found++
    }
    println(f"primes below 100: {found}")

    // a lambda kept in a struct field
    calc_t c = {.name = "doubler", .apply = (int a) => a * 2}
    println(f"{c.name}(21) = {c.apply(21)}")

    // strings are just char*: index, compare, slice
    let s = concat("com", "puter")
    println(f"s = {s}, s[3] = {(char)s[3]}, mid = {substr(s, 3, 3)}")
    return 0
}

struct calc_t
{
    char * name
    fn(int) -> int apply
}
