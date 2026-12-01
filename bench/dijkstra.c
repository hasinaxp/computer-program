#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
static uint64_t seed = 99;
static long next_rand(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (long)(seed >> 33);
}
static void push(long * heap, long * n, long key)
{
    long i = *n;
    (*n)++;
    while (i > 0)
    {
        long p = (i - 1) / 2;
        if (heap[p] <= key) break;
        heap[i] = heap[p];
        i = p;
    }
    heap[i] = key;
}
static long pop(long * heap, long * n)
{
    long top = heap[0];
    (*n)--;
    long key = heap[*n], i = 0;
    for (;;)
    {
        long c = i * 2 + 1;
        if (c >= *n) break;
        if (c + 1 < *n && heap[c + 1] < heap[c]) c++;
        if (key <= heap[c]) break;
        heap[i] = heap[c];
        i = c;
    }
    heap[i] = key;
    return top;
}
int main(void)
{
    long nodes = 400000, degree = 6, edges = nodes * degree;
    long * target = calloc(edges, 8), * weight = calloc(edges, 8);
    for (long v = 0; v < nodes; v++)
        for (long k = 0; k < degree; k++)
        {
            long e = v * degree + k;
            target[e] = k < 4 ? (v + 1 + next_rand() % 64) % nodes : next_rand() % nodes;
            weight[e] = 1 + next_rand() % 100;
        }
    long * dist = calloc(nodes, 8), * heap = calloc(edges + nodes, 8);
    long mask = (1L << 20) - 1, total = 0, reached = 0;
    for (long src = 0; src < 5; src++)
    {
        for (long v = 0; v < nodes; v++) dist[v] = -1;
        long n = 0;
        push(heap, &n, src * 77777);
        while (n > 0)
        {
            long key = pop(heap, &n);
            long v = key & mask, d = key >> 20;
            if (dist[v] >= 0) continue;
            dist[v] = d;
            reached++;
            total += d;
            for (long e = v * degree; e < v * degree + degree; e++)
                if (dist[target[e]] < 0) push(heap, &n, ((d + weight[e]) << 20) | target[e]);
        }
    }
    printf("%ld %ld\n", reached, total);
    free(target); free(weight); free(dist); free(heap);
    return 0;
}
