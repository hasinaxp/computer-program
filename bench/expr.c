#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
typedef struct node { long kind, value; struct node * left, * right; } node;
static uint64_t seed = 3;
static long next_rand(void)
{
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return (long)(seed >> 33);
}
static char * buf;
static long blen;
static void emit(char c) { buf[blen++] = c; }
static void gen(long depth)
{
    if (depth == 0 || next_rand() % 5 == 0)
    {
        if (next_rand() % 3 == 0) { emit('x'); return; }
        long v = next_rand() % 1000;
        if (v >= 100) emit((char)('0' + v / 100));
        if (v >= 10) emit((char)('0' + v / 10 % 10));
        emit((char)('0' + v % 10));
        return;
    }
    int paren = next_rand() % 2 == 0;
    if (paren) emit('(');
    gen(depth - 1);
    emit(' ');
    long op = next_rand() % 3;
    emit(op == 0 ? '+' : op == 1 ? '-' : '*');
    emit(' ');
    gen(depth - 1);
    if (paren) emit(')');
}
static const char * src;
static long pos;
static node * make(long kind, long value, node * l, node * r)
{
    node * n = calloc(1, sizeof(node));
    n->kind = kind; n->value = value; n->left = l; n->right = r;
    return n;
}
static void skip(void) { while (src[pos] == ' ') pos++; }
static node * expr(void);
static node * atom(void)
{
    skip();
    if (src[pos] == '(') { pos++; node * e = expr(); skip(); pos++; return e; }
    if (src[pos] == 'x') { pos++; return make(1, 0, NULL, NULL); }
    long v = 0;
    while (src[pos] >= '0' && src[pos] <= '9') { v = v * 10 + src[pos] - '0'; pos++; }
    return make(0, v, NULL, NULL);
}
static node * term(void)
{
    node * l = atom();
    for (;;)
    {
        skip();
        if (src[pos] != '*') return l;
        pos++;
        l = make(4, 0, l, atom());
    }
}
static node * expr(void)
{
    node * l = term();
    for (;;)
    {
        skip();
        char c = src[pos];
        if (c != '+' && c != '-') return l;
        pos++;
        l = make(c == '+' ? 2 : 3, 0, l, term());
    }
}
static long apply(long kind, long a, long b)
{
    switch (kind)
    {
        case 2: return (a + b) % 1000003;
        case 3: return (a - b) % 1000003;
        case 4: return a * b % 1000003;
    }
    return 0;
}
static node * fold(node * n)
{
    if (n->kind < 2) return n;
    n->left = fold(n->left);
    n->right = fold(n->right);
    if (n->left->kind == 0 && n->right->kind == 0)
    {
        n->value = apply(n->kind, n->left->value, n->right->value);
        n->kind = 0;
        free(n->left); free(n->right);
        n->left = NULL; n->right = NULL;
    }
    return n;
}
static long eval(node * n, long x)
{
    switch (n->kind)
    {
        case 0: return n->value;
        case 1: return x;
    }
    return apply(n->kind, eval(n->left, x), eval(n->right, x));
}
static long size(node * n) { return n ? 1 + size(n->left) + size(n->right) : 0; }
static void destroy(node * n)
{
    if (!n) return;
    destroy(n->left); destroy(n->right);
    free(n);
}
int main(void)
{
    buf = calloc(1 << 16, 1);
    long total = 0, nodes = 0, chars = 0;
    for (long e = 0; e < 3000; e++)
    {
        blen = 0;
        gen(11);
        buf[blen] = 0;
        chars += blen;
        src = buf;
        pos = 0;
        node * tree = fold(expr());
        nodes += size(tree);
        for (long x = 0; x < 400; x++) total = (total + eval(tree, x)) % 1000000007;
        destroy(tree);
    }
    free(buf);
    printf("%ld %ld %ld\n", chars, nodes, total);
    return 0;
}
