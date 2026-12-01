// fewer annotations: inferred result types, T{...} values, {...} where the
// type is known (arguments, returns)

struct pt { int x; int y }

square(int x) => x * x                     // int
half(float f) => f / 2.0                   // float
mid(pt a, pt b) => pt{(a.x + b.x) / 2, (a.y + b.y) / 2}   // a struct
label(int n)                               // a block body: the first return decides
{
    if (n < 0) return "negative"
    return "not negative"
}
log(char * s) { println(s) }                 // no return: void

pt flip(pt p) { return {p.y, p.x} }        // {...} built straight into the result
int dot(pt a, pt b) => a.x * b.x + a.y * b.y

int main()
{
    let p = pt{3, 4}
    let q = mid(p, pt{.x = 7, .y = 8})
    println(square(9), half(5.0), q.x, q.y, label(-3), label(2))
    log("hi")
    println(dot({1, 2}, {3, 4}), flip({5, 6}).x, pt{1, 2}.y)
    let r = flip(p)
    println(r.x, r.y)
    return 0
}
