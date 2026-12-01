#include <stdio.h>
static long tak(long x, long y, long z) { return y < x ? tak(tak(x - 1, y, z), tak(y - 1, z, x), tak(z - 1, x, y)) : z; }
static long ack(long m, long n)
{
    if (m == 0) return n + 1;
    if (n == 0) return ack(m - 1, 1);
    return ack(m - 1, ack(m, n - 1));
}
int main(void)
{
    long t = 0;
    for (long i = 0; i < 6; i++) t += tak(24 + i % 3, 16, 8);
    long a = 0;
    for (long i = 0; i < 20; i++) a += ack(2, 2000 + i) + ack(3, 9);
    printf("%ld %ld\n", t, a);
    return 0;
}
