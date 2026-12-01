#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef struct { char * word; long count; } entry;
static uint64_t seed = 1;
static long next_rand(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (long)(seed >> 33);
}
static entry * table;
static long cap = 1024, used = 0;
static uint64_t hash(const char * s)
{
    uint64_t h = 14695981039346656037ull;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ull; }
    return h;
}
static long * slot(entry * t, long n, const char * w)
{
    uint64_t i = hash(w) & (n - 1);
    while (t[i].word && strcmp(t[i].word, w) != 0) i = (i + 1) & (n - 1);
    return (long *)&t[i];
}
static void bump(const char * w)
{
    if (used * 4 >= cap * 3)
    {
        entry * old = table;
        long old_cap = cap;
        cap *= 2;
        table = calloc(cap, sizeof(entry));
        for (long i = 0; i < old_cap; i++)
            if (old[i].word) *(entry *)slot(table, cap, old[i].word) = old[i];
        free(old);
    }
    entry * e = (entry *)slot(table, cap, w);
    if (!e->word) { e->word = strdup(w); used++; }
    e->count++;
}
static int cmp(const void * pa, const void * pb)
{
    const entry * a = pa, * b = pb;
    if (a->count != b->count) return a->count > b->count ? -1 : 1;
    return strcmp(a->word, b->word);
}
int main(void)
{
    long words = 5000000, p = 0;
    char * text = calloc(words * 16, 1);
    for (long i = 0; i < words; i++)
    {
        long id = next_rand() % (1 + next_rand() % 80000);
        long x = id;
        for (;;) { text[p++] = (char)('a' + x % 26); x /= 26; if (x == 0) break; }
        text[p] = (char)('a' + id * 7 % 26);
        text[p + 1] = ' ';
        p += 2;
    }
    table = calloc(cap, sizeof(entry));
    long start = 0;
    for (long i = 0; i < p; i++)
        if (text[i] == ' ') { text[i] = 0; bump(text + start); start = i + 1; }
    entry * ranked = malloc(used * sizeof(entry));
    long n = 0;
    for (long i = 0; i < cap; i++) if (table[i].word) ranked[n++] = table[i];
    qsort(ranked, n, sizeof(entry), cmp);
    long check = 0;
    for (long i = 0; i < n; i++) check = (check + (i + 1) * ranked[i].count * (long)strlen(ranked[i].word)) % 1000000007;
    printf("%ld %s:%ld %s:%ld %s:%ld %ld\n", n, ranked[0].word, ranked[0].count, ranked[1].word, ranked[1].count,
           ranked[2].word, ranked[2].count, check);
    for (long i = 0; i < cap; i++) free(table[i].word);
    free(table); free(ranked); free(text);
    return 0;
}
