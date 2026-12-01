// allocation heavy: millions of small heap nodes built, walked and freed recursively
struct node { node * left; node * right }

node * make(int depth)
{
    let n = (node *)alloc(sizeof(node))
    if (depth > 0)
    {
        n->left = make(depth - 1)
        n->right = make(depth - 1)
    }
    return n
}

int check(node * n) => n->left ? 1 + check(n->left) + check(n->right) : 1

void destroy(node * n)
{
    if (n->left) { destroy(n->left); destroy(n->right) }
    free(n)
}

int main()
{
    let max_depth = 18
    let stretch = make(max_depth + 1)
    println(f"stretch {max_depth + 1} {check(stretch)}")
    destroy(stretch)

    let long_lived = make(max_depth)
    for (let d = 4; d <= max_depth; d += 2)
    {
        let iters = 1 << (max_depth - d + 4)
        let total = 0
        for (let i = 0; i < iters; i++)
        {
            let t = make(d)
            total += check(t)
            destroy(t)
        }
        println(f"{iters} trees of depth {d} check {total}")
    }
    println(f"long lived {max_depth} {check(long_lived)}")
    destroy(long_lived)
    return 0
}
