#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef unsigned char byte;
static uint64_t seed = 5;
static long next_rand(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (long)(seed >> 33);
}
static long read32(const byte * p) { return (long)p[0] | ((long)p[1] << 8) | ((long)p[2] << 16) | ((long)p[3] << 24); }
static long compress(const byte * src, long n, byte * out, long * table)
{
    for (long i = 0; i < 65536; i++) table[i] = 0;
    long i = 0, o = 0;
    while (i + 4 <= n)
    {
        long h = ((read32(src + i) * 2654435761) & 0xffffffff) >> 16;
        long cand = table[h] - 1;
        table[h] = i + 1;
        if (cand >= 0 && i - cand < (1 << 24) && read32(src + cand) == read32(src + i))
        {
            long len = 4;
            while (i + len < n && len < 255 && src[cand + len] == src[i + len]) len++;
            long off = i - cand;
            out[o] = 1; out[o + 1] = (byte)len;
            out[o + 2] = (byte)off; out[o + 3] = (byte)(off >> 8); out[o + 4] = (byte)(off >> 16);
            o += 5; i += len;
        }
        else { out[o] = 0; out[o + 1] = src[i]; o += 2; i++; }
    }
    while (i < n) { out[o] = 0; out[o + 1] = src[i]; o += 2; i++; }
    return o;
}
static long decompress(const byte * src, long n, byte * out)
{
    long i = 0, o = 0;
    while (i < n)
    {
        if (src[i] == 0) { out[o] = src[i + 1]; o++; i += 2; continue; }
        long len = src[i + 1];
        long off = (long)src[i + 2] | ((long)src[i + 3] << 8) | ((long)src[i + 4] << 16);
        for (long k = 0; k < len; k++) out[o + k] = out[o - off + k];
        o += len; i += 5;
    }
    return o;
}
int main(void)
{
    char * vocab = calloc(512 * 12, 1);
    for (long w = 0; w < 512; w++)
    {
        long l = 2 + next_rand() % 9;
        for (long k = 0; k < l; k++) vocab[w * 12 + k] = (char)('a' + next_rand() % 26);
    }
    long n = 24 * 1024 * 1024;
    byte * text = calloc(n, 1);
    long p = 0;
    while (p < n)
    {
        long w = next_rand() % (1 + next_rand() % 512);
        for (long k = 0; vocab[w * 12 + k] != 0 && p < n; k++) text[p++] = (byte)vocab[w * 12 + k];
        if (p < n) { text[p] = next_rand() % 13 == 0 ? '\n' : ' '; p++; }
    }
    byte * packed = calloc(n * 2 + 16, 1), * back = calloc(n, 1);
    long * table = calloc(65536, 8);
    long size = 0, ok = 0;
    for (long rep = 0; rep < 3; rep++)
    {
        size = compress(text, n, packed, table);
        long m = decompress(packed, size, back);
        if (m == n && memcmp(text, back, n) == 0) ok++;
    }
    uint64_t sum = 0;
    for (long i = 0; i < size; i++) sum = sum * 131 + packed[i];
    printf("%ld %ld %ld %lu\n", n, size, ok, (unsigned long)(sum % 1000000007ull));
    free(vocab); free(text); free(packed); free(back); free(table);
    return 0;
}
