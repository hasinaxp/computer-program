#include <stdio.h>
#include <stdlib.h>
typedef struct node { struct node * left, * right; } node;
static node * make(long depth)
{
    node * n = calloc(1, sizeof(node));
    if (depth > 0) { n->left = make(depth - 1); n->right = make(depth - 1); }
    return n;
}
static long check(node * n) { return n->left ? 1 + check(n->left) + check(n->right) : 1; }
static void destroy(node * n)
{
    if (n->left) { destroy(n->left); destroy(n->right); }
    free(n);
}
int main(void)
{
    long max_depth = 18;
    node * stretch = make(max_depth + 1);
    printf("stretch %ld %ld\n", max_depth + 1, check(stretch));
    destroy(stretch);
    node * long_lived = make(max_depth);
    for (long d = 4; d <= max_depth; d += 2)
    {
        long iters = 1L << (max_depth - d + 4), total = 0;
        for (long i = 0; i < iters; i++) { node * t = make(d); total += check(t); destroy(t); }
        printf("%ld trees of depth %ld check %ld\n", iters, d, total);
    }
    printf("long lived %ld %ld\n", max_depth, check(long_lived));
    destroy(long_lived);
    return 0;
}
