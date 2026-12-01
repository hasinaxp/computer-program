#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
typedef unsigned char byte;
int main(void)
{
    long n = 1024, gens = 250;
    byte * a = calloc(n * n, 1), * b = calloc(n * n, 1);
    uint64_t x = 2024;
    for (long i = 0; i < n * n; i++)
    {
        x = x * 6364136223846793005ull + 1442695040888963407ull;
        a[i] = (x >> 60) < 5 ? 1 : 0;
    }
    for (long g = 0; g < gens; g++)
    {
        for (long y = 0; y < n; y++)
        {
            byte * up = &a[((y + n - 1) % n) * n], * row = &a[y * n], * down = &a[((y + 1) % n) * n], * out = &b[y * n];
            for (long c = 0; c < n; c++)
            {
                long l = c == 0 ? n - 1 : c - 1, r = c == n - 1 ? 0 : c + 1;
                long s = up[l] + up[c] + up[r] + row[l] + row[r] + down[l] + down[c] + down[r];
                out[c] = s == 3 || (s == 2 && row[c] != 0) ? 1 : 0;
            }
        }
        byte * t = a; a = b; b = t;
    }
    long alive = 0;
    uint64_t h = 0;
    for (long i = 0; i < n * n; i++) { alive += a[i]; if (a[i]) h = h * 31 + (uint64_t)i; }
    printf("%ld %lu\n", alive, (unsigned long)(h % 1000000007ull));
    free(a); free(b);
    return 0;
}
