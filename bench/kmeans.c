#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
typedef struct { double a, b, c, d; } point;
static uint64_t seed = 11;
static double rnd(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (double)(long)(seed >> 40) / 16777216.0;
}
static double dist2(const point * p, const point * q)
{
    double da = p->a - q->a, db = p->b - q->b, dc = p->c - q->c, dd = p->d - q->d;
    return da * da + db * db + dc * dc + dd * dd;
}
int main(void)
{
    long n = 300000, k = 24;
    point * pts = calloc(n, sizeof(point)), * centers = calloc(k, sizeof(point)), * sums = calloc(k, sizeof(point));
    long * counts = calloc(k, 8), * owner = calloc(n, 8);
    for (long i = 0; i < k; i++)
    {
        centers[i].a = rnd() * 100.0; centers[i].b = rnd() * 100.0;
        centers[i].c = rnd() * 100.0; centers[i].d = rnd() * 100.0;
    }
    for (long i = 0; i < n; i++)
    {
        point * h = &centers[i % k];
        pts[i].a = h->a + (rnd() - 0.5) * 30.0;
        pts[i].b = h->b + (rnd() - 0.5) * 30.0;
        pts[i].c = h->c + (rnd() - 0.5) * 30.0;
        pts[i].d = h->d + (rnd() - 0.5) * 30.0;
    }
    for (long i = 0; i < k; i++) centers[i] = pts[i * 7];
    long moved = 0;
    for (long it = 0; it < 25; it++)
    {
        moved = 0;
        for (long j = 0; j < k; j++) { sums[j].a = 0.0; sums[j].b = 0.0; sums[j].c = 0.0; sums[j].d = 0.0; counts[j] = 0; }
        for (long i = 0; i < n; i++)
        {
            long best = 0;
            double bd = dist2(&pts[i], &centers[0]);
            for (long j = 1; j < k; j++)
            {
                double dd = dist2(&pts[i], &centers[j]);
                if (dd < bd) { bd = dd; best = j; }
            }
            if (owner[i] != best) { owner[i] = best; moved++; }
            sums[best].a += pts[i].a; sums[best].b += pts[i].b; sums[best].c += pts[i].c; sums[best].d += pts[i].d;
            counts[best]++;
        }
        for (long j = 0; j < k; j++)
            if (counts[j] > 0)
            {
                centers[j].a = sums[j].a / (double)counts[j]; centers[j].b = sums[j].b / (double)counts[j];
                centers[j].c = sums[j].c / (double)counts[j]; centers[j].d = sums[j].d / (double)counts[j];
            }
    }
    double inertia = 0.0;
    for (long i = 0; i < n; i++) inertia += dist2(&pts[i], &centers[owner[i]]);
    printf("%ld %ld\n", moved, (long)(inertia * 1000.0));
    free(pts); free(centers); free(sums); free(counts); free(owner);
    return 0;
}
