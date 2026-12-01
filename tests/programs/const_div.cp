// division by constants becomes a multiply by a magic reciprocal: it must
// give exactly what idiv / div give, for every dividend (incl. the extremes)

int vals[12] = {0, 1, -1, 7, -7, 100, -100, 123456789, -987654321,
                9223372036854775807, -9223372036854775807 - 1, 6148914691236517205}

int main()
{
    int h = 0
    for (let i in 0..12)
    {
        int n = vals[i]
        println(f"{n}: {n / 3} {n % 3} {n / 7} {n % 7} {n / 10} {n % 10} {n / -3} {n % -3} {n / -1000} {n % -1000}")
        println(f"  {n / 1000000007} {n % 1000000007} {n / 1099511627776} {n / -1099511627776} {n % 641} {n / 9223372036854775807}")
        uint u = (uint)n
        println(f"  u {u / 3u} {u % 3u} {u / 7u} {u % 7u} {u / 10u} {u % 1000u} {u / 9223372036854775813u} {u % 641u}")
        h = h * 31 + n / 12 + n % 60 + (int)(u / 365u)
    }
    println(h)
    return 0
}
