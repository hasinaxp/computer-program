// deliberately crashes. instead of a bare "Segmentation fault", the runtime
// prints a symbolized stack trace (see the crash section of lib/std.cp).

int boom(int * p) => *p

int trigger() => boom(null)

int main()
{
    println("before the crash")
    trigger()
    println("never printed")
    return 0
}
