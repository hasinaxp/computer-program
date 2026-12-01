// struct results built straight into a fresh local / the caller's result:
// nested calls in the arguments must keep their own temporaries

struct v3 { int x; int y; int z }

v3 mk(int a, int b, int c) { v3 r = {a, b, c}; return r }
v3 operator+(v3 a, v3 b) => mk(a.x + b.x, a.y + b.y, a.z + b.z)
v3 scale(v3 v, int k) => mk(v.x * k, v.y * k, v.z * k)
v3 shifted(v3 v) { return scale(v, 2) + mk(1, 1, 1) }  // return f(...): built in the caller's slot
v3 swap_xz(v3 & v) { return mk(v.z, v.y, v.x) }         // reads through a reference while building

int sum(v3 v) => v.x + v.y + v.z

int main()
{
    v3 a = mk(1, 2, 3)
    let b = scale(mk(4, 5, 6), 10)            // nested: the inner result is a temporary
    v3 c = a + b
    let d = shifted(c)
    v3 e = swap_xz(d)
    let fp = scale
    v3 g = fp(e, 3)                          // through a function value
    v3 h = e.scale(-1)                       // ufcs
    println(sum(a), sum(b), sum(c), sum(d), sum(e), sum(g), sum(h))
    a = swap_xz(a)                           // reassigned: no in-place build, a stays whole
    println(a.x, a.y, a.z)
    a = mk(a.z, a.x, a.y) + a
    println(a.x, a.y, a.z)
    return 0
}
