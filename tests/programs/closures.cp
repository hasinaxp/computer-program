// lambdas capture the enclosing function's locals by reference: they read
// and write them in place, and can't outlive them

void each(int * a, int n, fn(int) -> void visit) { for (let i in 0..n) visit(a[i]) }
int apply(fn(int) -> int f, int x) => f(x)
int twice(int x) => x * 2

struct acc { int sum; int count }

int scaled_total(acc a, int k)            // captures a by-value struct parameter
{
    int t = 0
    int xs[3] = {1, 2, 3}
    each(xs, 3, (int v) => t += v * k + a.count)
    return t
}

int main()
{
    int xs[5] = {4, 9, 2, 7, 1}
    int total = 0
    int biggest = 0
    each(xs, 5, (int v) => total += v)
    each(xs, 5, (int v) => { if (v > biggest) biggest = v })
    println(total, biggest)

    acc a = {0, 0}
    each(xs, 5, (int v) => { a.sum += v; a.count++ })
    println(a.sum, a.count, scaled_total(a, 10))

    int base = 100
    let add_base = (int x) => x + base     // a closure in a local
    println(apply(add_base, 1), add_base(2))
    base = 200                             // captured by reference: sees the change
    println(add_base(3), apply(twice, 21), apply((int x) => x - 1, 8))

    int n = 0
    for (let i in 0..3)
    {
        int step = i * 10
        each(xs, 2, (int v) => { n += v + step })
    }
    let outer = (int x) => apply((int y) => y + base + x, 1)   // nested closures
    println(n, outer(5))
    return 0
}
