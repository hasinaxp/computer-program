// constants that flow through reassigned locals and branches, and calls with
// constant arguments that run at compile time - with results identical to -O0

int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)

int pow_int(int b, int e)
{
    int r = 1
    while (e > 0) { if (e % 2 == 1) r *= b; b *= b; e /= 2 }
    return r
}

int table_sum(int n)                       // a local array, a loop, a struct
{
    int t[8] = {0}
    for (let i in 0..8) t[i] = i * i
    int s = 0
    for (let i in 0..n) s += t[i % 8]
    return s
}

struct pt { int x; int y }
pt mid(int a, int b) { pt p = {a / 2, b / 2}; return p }
int dist(int a, int b) { pt p = mid(a, b); return p.x * p.x + p.y * p.y }

int noisy(int x) { println(f"noisy {x}"); return x }   // a side effect: runs at run time
int div0(int a, int b) => a / b
int counter = 0
int bump() { counter = counter + 1; return counter } // touches a global: run time

int pick(int mode)
{
    int x = 3
    x = x * 4                              // reassigned: still known (12)
    int y = 0
    if (mode > 0) { y = x + 1 } else { y = 13 }  // both paths: 13
    int z = 1
    for (int i = 0; i < mode; i++) z *= 2  // changes in the loop: unknown
    return x + y * 100 + z * 10000
}

int main()
{
    println(fib(20), pow_int(3, 13), table_sum(20), dist(10, 20))
    println(fib(32))                         // too long to run at compile time
    println(noisy(7), bump(), bump(), counter)
    println(pick(0), pick(3), pick(argc()))
    if (argc() > 5) println(div0(1, 0))        // never runs: must not be folded into a crash
    return 0
}
