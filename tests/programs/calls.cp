// calling conventions: register arguments (direct calls, <= 6 words),
// pushed arguments (more words, or the address is taken), and the moves
// between them.

int sub3(int a, int b, int c) => a - b * 2 + c * 3
int rot(int a, int b, int c, int d, int e, int f) => a + 2*b + 3*c + 4*d + 5*e + 6*f
int seven(int a, int b, int c, int d, int e, int f, int g) => a - b + c - d + e - f + g * 100
float fmix(float x, int k, float y) => x * k - y
int apply(fn(int, int, int) -> int f, int a) => f(a, a + 1, a + 2)
int depth(int n, int acc) => n == 0 ? acc : depth(n - 1, acc + n)

// recursive, so never inlined: real calls with the arguments rotated (a move
// cycle), floats as arguments, and values pending across the calls
int perm(int n, int a, int b, int c) => n == 0 ? a * 100 + b * 10 + c : perm(n - 1, c, a, b)
int swap6(int n, int a, int b, int c, int d, int e) => n == 0 ? a + 2*b + 3*c + 4*d + 5*e : swap6(n - 1, b, a, d, c, e + 1)
float fdown(int n, float x, float y) => n == 0 ? x - y : fdown(n - 1, y * 0.5, x + 1.0)
int many(int n, int a, int b, int c, int d, int e, int f) => n == 0 ? a + b + c + d + e + f : 1 + many(n - 1, f, e, d, c, b, a) + many(n - 1, a, a, a, a, a, a)

struct pair_t { int a; int b }
pair_t mkpair(int a, int b) { pair_t p = {a, b}; return p }
int psum(pair_t p, int k) => (p.a + p.b) * k

int g = 5
int side(int v) { g = g * 10 + v; return v }

int main()
{
    int a = 1, b = 2, c = 3
    print(sub3(a, b, c))
    print(sub3(c, a, b))                      // a permutation: a move cycle
    print(sub3(b, c, a))
    print(rot(a, b, c, a + b, b + c, c + a))
    print(rot(c, b, a, c, b, a))
    print(seven(1, 2, 3, 4, 5, 6, 7))         // too many words: pushed
    print(f"{fmix(1.5, 3, 0.25):.3}")
    print(apply(sub3, 10))                    // address taken: pushed convention
    print(sub3(10, 11, 12))                   // ... for direct calls too
    print(depth(1000, 0))
    print(psum(mkpair(3, 4), sub3(a, b, c)))
    print(sub3(side(1), side(2), side(3)))    // arguments evaluate left to right
    print(g)
    print(sub3(sub3(1, 2, 3), sub3(4, 5, 6), sub3(c, b, a)) + sub3(a, a, a))
    print(perm(1, 1, 2, 3))
    print(perm(2, 1, 2, 3))
    print(perm(7, 1, 2, 3))
    print(swap6(5, 1, 2, 3, 4, 5))
    print(f"{fdown(9, 3.0, 1.0):.4}")
    print(many(3, 1, 2, 3, 4, 5, 6))
    return 0
}
