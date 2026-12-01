#include <stdio.h>
#include <stdlib.h>
int main(void)
{
    long n = 700;
    double * a = calloc(n * n, 8), * b = calloc(n * n, 8), * c = calloc(n * n, 8), * bt = calloc(n * n, 8);
    for (long i = 0; i < n; i++)
        for (long j = 0; j < n; j++)
        {
            a[i * n + j] = (double)((i * 7 + j * 3) % 17) * 0.25 - 2.0;
            b[i * n + j] = (double)((i * 5 + j * 11) % 13) * 0.5 - 3.0;
        }
    for (long rep = 0; rep < 3; rep++)
    {
        for (long i = 0; i < n * n; i++) c[i] = 0.0;
        for (long i = 0; i < n; i++)
            for (long k = 0; k < n; k++)
            {
                double aik = a[i * n + k], * row = &c[i * n], * brow = &b[k * n];
                for (long j = 0; j < n; j++) row[j] += aik * brow[j];
            }
        for (long i = 0; i < n; i++)
            for (long j = 0; j < n; j++) bt[j * n + i] = c[i * n + j]  / 64.0;
        for (long i = 0; i < n * n; i++) b[i] = bt[i];
    }
    double trace = 0.0, sum = 0.0;
    for (long i = 0; i < n; i++) trace += c[i * n + i];
    for (long i = 0; i < n * n; i++) sum += c[i];
    printf("%ld %ld\n", (long)(trace * 1000.0), (long)(sum * 1000.0));
    free(a); free(b); free(c); free(bt);
    return 0;
}
