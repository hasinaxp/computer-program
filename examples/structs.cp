// structs, initializer lists, operator overloading, ufcs method calls.
// note that main comes first: declaration order never matters (hoisting).

import "math"

int main()
{
    vec2_t a = {.x = 3.0, .y = 4.0}   // designated initializers
    vec2_t b = {1.0, 2.0}             // positional

    let c = a + b                     // operator overloading
    println(f"c = ({c.x}, {c.y})")

    println(f"|a| = {a.length()}")      // ufcs: any func(vec2_t&) is a method

    a.scale(2.0)                      // mutates a through the reference
    println(f"a = ({a.x}, {a.y})")

    let p = &b
    println(f"|b| = {p->length()}")     // ufcs through a pointer

    println(f"a == a is {a == a}")
    return 0
}

struct vec2_t
{
    float x
    float y
}

vec2_t operator + (vec2_t a, vec2_t b)
{
    vec2_t r = {a.x + b.x, a.y + b.y}
    return r
}

bool operator == (vec2_t a, vec2_t b) => a.x == b.x && a.y == b.y

float length(vec2_t & v) => math.sqrt(v.x * v.x + v.y * v.y)

void scale(vec2_t & v, float s)
{
    v.x *= s
    v.y *= s
}
