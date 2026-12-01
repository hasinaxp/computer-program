// call overhead: naive recursion
int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)

int main()
{
    println(fib(38))
    return 0
}
