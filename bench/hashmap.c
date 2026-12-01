#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
typedef struct { long * keys, * vals, cap, count; } table;
static uint64_t seed = 7;
static long next_rand(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (long)(seed >> 35);
}
static long slot(table * t, long key)
{
    long mask = t->cap - 1;
    long h = (long)(((uint64_t)key * 11400714819323198485ull) >> 20) & mask;
    while (t->keys[h] != 0 && t->keys[h] != key) h = (h + 1) & mask;
    return h;
}
static void grow(table * t)
{
    long * old_keys = t->keys, * old_vals = t->vals, old_cap = t->cap;
    t->cap = old_cap * 2;
    t->keys = calloc(t->cap, 8);
    t->vals = calloc(t->cap, 8);
    for (long i = 0; i < old_cap; i++)
        if (old_keys[i] != 0)
        {
            long h = slot(t, old_keys[i]);
            t->keys[h] = old_keys[i];
            t->vals[h] = old_vals[i];
        }
    free(old_keys);
    free(old_vals);
}
static void add(table * t, long key, long v)
{
    if (t->count * 4 >= t->cap * 3) grow(t);
    long h = slot(t, key);
    if (t->keys[h] == 0) { t->keys[h] = key; t->count++; }
    t->vals[h] += v;
}
static long get(table * t, long key)
{
    long h = slot(t, key);
    return t->keys[h] == 0 ? 0 : t->vals[h];
}
int main(void)
{
    table t = {calloc(16, 8), calloc(16, 8), 16, 0};
    for (long i = 0; i < 6000000; i++) add(&t, next_rand() % 2000000 + 1, i & 7);
    long hits = 0, total = 0;
    for (long i = 0; i < 6000000; i++)
    {
        long v = get(&t, next_rand() % 4000000 + 1);
        if (v != 0) hits++;
        total += v;
    }
    printf("%ld %ld %ld %ld\n", t.count, t.cap, hits, total);
    free(t.keys); free(t.vals);
    return 0;
}
