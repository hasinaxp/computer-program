// leak tracking must only refuse certain leaks: every function here handles
// its blocks in a way the compiler has to accept (the errors are in
// tests/errors/leak_*.cp)
import "ds"

struct node { int value; node * next }
struct box { int * data; int n }

int * g_keep

int sum(int * a, int n) { let s = 0; for (let i = 0; i < n; i++) s += a[i]; return s }
void keep(int * p) { g_keep = p }
void release(int * p) { free(p) }
void out_param(int ** out) { *out = (int *)alloc(8) }
void by_ref(int * & out) { out = (int *)alloc(8) }

int * make(int n)                    // returned: the caller's
{
    let p = (int *)alloc(n * 8)
    for (let i = 0; i < n; i++) p[i] = i
    return p
}

node * push(node * head, int v)      // linked in: reachable from the list
{
    let n = (node *)alloc(sizeof(node))
    n->value = v
    n->next = head
    return n
}

int freed_on_every_path(int n)
{
    let p = (int *)alloc(64)
    p[0] = n
    if (n < 0) { free(p); return -1 }
    let r = sum(p, 8)                // a loan: sum only reads
    free(p)
    return r
}

int deferred(int n)
{
    let p = (int *)alloc(64)
    defer free(p)
    if (n > 5) return 1
    p[1] = n
    return p[1]
}

int handed_on(int n)
{
    let a = (int *)alloc(8)
    keep(a)                          // stored in a global
    let b = (int *)alloc(8)
    release(b)                       // freed by the callee
    let c = (int *)alloc(8)
    box bx = {c, 1}                  // held by a struct
    let d = (int *)alloc(8)
    let alias = d                    // another name has it
    let v = ds.vector<int *>{}
    let e = (int *)alloc(8)
    v.push(e)                        // in a container
    free(bx.data)
    free(alias)
    free(v[0])
    return n
}

int null_checked(int n)
{
    let p = (int *)alloc(n)
    if (!p) return -1                // holds nothing here
    if (p == null) return -2
    p[0] = 1
    free(p)
    return 0
}

int reassigned(int n)
{
    let p = (int *)alloc(8)
    free(p)
    p = (int *)alloc(16)             // the first block is already freed
    p = (int *)realloc(p, 64)        // realloc takes the old one
    p[7] = n
    let r = p[7]
    free(p)
    return r
}

int maybe(int n)
{
    int * p = null
    if (n > 0) p = (int *)alloc(8)   // held on one path only: not judged
    let r = p ? 1 : 0
    free(p)
    return r
}

int looped(int n)
{
    let t = 0
    for (let i = 0; i < n; i++)
    {
        let row = (int *)alloc(64)
        row[0] = i
        if (i == 2) { free(row); continue }
        if (i == 5) { free(row); break }
        t += sum(row, 8)
        free(row)
    }
    return t
}

int captured(int n)
{
    let p = (int *)alloc(8)
    p[0] = n
    let get = () => p[0]             // a lambda has it
    let r = get()
    free(p)
    return r
}

int addressed(int n)
{
    let p = (int *)alloc(8)
    int ** pp = &p                   // its address went somewhere
    (*pp)[0] = n
    let r = p[0]
    free(*pp)
    return r
}

int main()
{
    let a = make(4)
    println(sum(a, 4))
    free(a)
    node * list = null
    for (let i = 0; i < 3; i++) list = push(list, i)
    let s = 0
    while (list) { let next = list->next; s += list->value; free(list); list = next }
    println(s)
    int * o1 = null
    int * o2 = null
    out_param(&o1)
    by_ref(o2)
    free(o1)
    free(o2)
    println(freed_on_every_path(3), freed_on_every_path(-1), deferred(2), deferred(9), handed_on(7))
    println(null_checked(8), reassigned(5), maybe(1), maybe(0), looped(8), captured(6), addressed(4))
    let scratch = alloc(32)          // main's own blocks end with the process
    scratch[0] = 1
    free(g_keep)
    return 0
}
