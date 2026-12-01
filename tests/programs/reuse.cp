// repeated loads and loop invariants are computed once - unless something in
// between (a store through a pointer, a call) could have changed them

struct vec { int * data; int len }

int total = 0

int sum(vec * v)
{
    int s = 0
    for (int i = 0; i < v->len; i++)      // v->len and v->data: loaded once, before the loop
        s += v->data[i]
    return s
}

int sum_bumping(vec * v)                  // the loop writes memory: nothing is hoisted
{
    int s = 0
    for (int i = 0; i < v->len; i++) { v->data[i] = v->data[i] + 1; s += v->data[i] }
    return s
}

int twice(vec * v) => v->len * 100 + v->len    // the same load twice: once

int after_store(vec * v)
{
    int a = v->len
    v->len = 3                            // the store in between: loaded again
    return a * 10 + v->len
}

int scaled(int * p, int n, int d)
{
    int s = 0
    int i = 0
    while (i < n) { s += p[i] / d + total / d; i++ }   // total / d: hoisted (d != 0 when the loop runs)
    return s
}

int may_skip(vec * v, int n)              // v may be null when n == 0: v->len must not run early
{
    int s = 0
    for (int i = 0; i < n; i++) s += v->len
    return s
}

int main()
{
    int raw[5] = {1, 2, 3, 4, 5}
    vec v = {raw, 5}
    total = 50
    println(sum(&v), twice(&v), sum_bumping(&v), sum(&v))
    println(after_store(&v), v.len, scaled(raw, 5, 3), scaled(raw, 0, 0))
    println(may_skip(null, 0), may_skip(&v, 4))
    return 0
}
