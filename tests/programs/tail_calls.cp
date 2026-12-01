// `return f(...)` as the last thing a function does becomes a jump in the
// optimized build: deep tail recursion runs in constant stack space

int sum_to(int n, int acc)
{
    if (n == 0) return acc
    return sum_to(n - 1, acc + n)
}

bool is_even(int n) { if (n == 0) return true; return is_odd(n - 1) }
bool is_odd(int n)  { if (n == 0) return false; return is_even(n - 1) }

int gcd(int a, int b) => b == 0 ? a : gcd(b, a % b)

struct pair { int a; int b }
pair fib_pair(int n, int a, int b)
{
    if (n == 0) { pair p = {a, b}; return p }
    return fib_pair(n - 1, b, a + b)      // also builds the result in the caller's slot
}

int bump(int * p) { *p = *p + 1; return *p }
int keep_frame(int n)                     // &x escapes: no tail call here
{
    int x = n
    bump(&x)
    if (x > 3) return x
    return keep_frame(x)
}

int main()
{
    println(sum_to(50000, 0), is_even(30001), is_odd(30001), gcd(1071, 462))
    let p = fib_pair(90, 0, 1)
    println(p.a, p.b, keep_frame(0))
    return 0
}
