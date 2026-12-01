// typedef: another name for an existing type

typedef int          id_t
typedef const char * cstr
typedef float        vec3_t[3]
typedef fn(int, int) -> int binop_t
typedef bytes<16>    hash_t
typedef point_t      pos_t          // may name a struct declared later
typedef pos_t *      pos_ptr        // and other typedefs
typedef stack_t<id_t> id_stack

struct point_t { int x; int y }
template<T> struct stack_t { T items[8]; int count }

template<T> void push(stack_t<T> & s, T v) { s.items[s.count] = v; s.count++ }

int apply(binop_t f, id_t a, id_t b) => f(a, b)
float length2(vec3_t v) => v[0] * v[0] + v[1] * v[1] + v[2] * v[2]
void greet(cstr who) { println(f"hello {who}") }
int sum_x(pos_ptr p, int n) { int s = 0; for (let i in 0..n) s += p[i].x; return s }

int main()
{
    id_t a = 40
    int b = a + 2                    // the same type as int: mixes freely
    println(b)                         // 42

    println(apply((int x, int y) => x * y, 6, 7))   // 42
    vec3_t v = {1, 2, 2}
    println(length2(v))                // 9.000000
    greet("typedef")

    pos_t pts[2] = {{1, 2}, {3, 4}}
    println(sum_x(pts, 2))             // 4
    point_t q = pts[1]               // pos_t and point_t are one type
    println(q.y)                       // 4

    hash_t h = "abc"
    hash_t h2 = h
    println(h == h2, sizeof(hash_t))   // true 16

    id_stack s = {}
    s.push(5)
    s.push(7)
    println(s.count, s.items[1])       // 2 7

    let ids = id_t[3]                // heap arrays through the alias
    ids[2] = 9
    println(ids[2], sizeof(id_t), sizeof(vec3_t))   // 9 8 24
    return 0
}
