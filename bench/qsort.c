#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static uint64_t seed = 42;
static long next_rand(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (long)(seed >> 33);
}
static void quicksort(long * a, long lo, long hi)
{
    while (lo < hi)
    {
        long p = a[(lo + hi) / 2];
        long i = lo, j = hi;
        while (i <= j)
        {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) { long t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (j - lo < hi - i) { quicksort(a, lo, j); lo = i; }
        else                 { quicksort(a, i, hi); hi = j; }
    }
}
int main(void)
{
    long n = 5000000;
    long * a = malloc(n * 8);
    for (long i = 0; i < n; i++) a[i] = next_rand();
    quicksort(a, 0, n - 1);
    long bad = 0;
    for (long i = 1; i < n; i++) if (a[i - 1] > a[i]) bad++;
    printf("%ld %ld %ld %ld\n", bad, a[0], a[n / 2], a[n - 1]);
    return 0;
}
