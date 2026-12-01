struct v2 { float x; float y }
struct mixed { int id; float w; int * p }
struct outer { v2 a; v2 b; int n }
struct small { char c; bool f; int k }
struct arr_s { int a[4] }

v2 add(v2 a, v2 b) { v2 r = {a.x + b.x, a.y + b.y}; return r }
v2 twice(v2 a) => add(a, a)
float len2(v2 v) => v.x * v.x + v.y * v.y
v2 swapxy(v2 v) { let t = v.x; v.x = v.y; v.y = t; return v }

int bump(mixed & m) { m.id++; *m.p += m.id; return m.id }

int, v2 pairish(int k) { v2 v = {(float)k, (float)(k * 2)}; return k + 1, v }

int g_counter
v2 g_vec = {1.0, 2.0}

int sum_arr(arr_s s) { let t = 0; for (let x in s.a) t += x; return t }

void touch(v2 * p) { p->x = p->x + 100.0 }

int main()
{
    v2 p = {0.0, 0.0}
    v2 d = {0.5, 0.25}
    for (let i = 0; i < 1000; i++)
    {
        p = add(p, d)
        if (i % 100 == 0) d = twice(d)
        if (len2(p) > 1e12) p = swapxy(p)
    }
    println(f"p = {p.x:.3} {p.y:.3}  d = {d.x:.3} {d.y:.3}")

    v2 q = p
    q.x = -q.x
    p = p
    v2 t = q
    q = p
    p = t
    println(f"swap {p.x:.3} {q.x:.3}")

    int counter = 5
    mixed m = {7, 1.5, &counter}
    let r1 = bump(m)
    let r2 = m.bump()
    println(f"mixed {m.id} {m.w:.2} {counter} {r1} {r2}")

    outer o = {.a = {1.0, 2.0}, .b = {3.0, 4.0}, .n = 9}
    o.a = add(o.a, o.b)
    o.b = o.a
    o.n += 1
    println(f"outer {o.a.x:.1} {o.a.y:.1} {o.b.x:.1} {o.n}")

    small sm = {'x', true, 41}
    sm.k++
    small sm2 = sm
    sm2.c = 'y'
    println(f"small {sm.c} {sm.f} {sm.k} {sm2.c} {sm2.k}")

    let k, v = pairish(20)
    println(f"tuple {k} {v.x:.1} {v.y:.1}")
    let tt = (3, 4.5)
    println(f"tuple lit {tt._0} {tt._1:.1}")

    arr_s as = {{1, 2, 3, 4}}
    as.a[2] = 30
    println(f"arr {sum_arr(as)}")

    v2 esc = {1.0, 1.0}
    touch(&esc)
    println(f"escaped {esc.x:.1}")

    g_vec = add(g_vec, g_vec)
    println(f"global {g_vec.x:.1} {g_vec.y:.1}")

    v2 acc = {0.0, 0.0}
    for (let i = 0; i < 10; i++) { v2 step = {(float)i, 1.0}; acc = add(acc, step); println(f"{acc.x:.0}") }
    println(f"acc {acc.x:.1} {acc.y:.1}")
    return 0
}
