// floats beyond the int range print exactly, like C's %f; inf prints as inf
int main()
{
    float zero = 0.0
    println((float)18446744073709551615u)
    println(9223372036854775808.0)
    println(-1e20)
    println(f"{1e300:.2}")
    println(1.7976931348623157e308)
    println(1.0 / zero)
    println(-1.0 / zero)
    println(f"{1e19:30.1}")
    println(9223372036854774784.0)
    return 0
}
