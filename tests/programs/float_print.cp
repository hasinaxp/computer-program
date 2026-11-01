// floats beyond the int range print exactly, like C's %f; inf prints as inf
int main()
{
    float zero = 0.0
    print((float)18446744073709551615u)
    print(9223372036854775808.0)
    print(-1e20)
    print(f"{1e300:.2}")
    print(1.7976931348623157e308)
    print(1.0 / zero)
    print(-1.0 / zero)
    print(f"{1e19:30.1}")
    print(9223372036854774784.0)
    return 0
}
