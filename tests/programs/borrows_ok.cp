// borrows the dangling check must accept
import "ds"
struct node { int v; node * next }

int main()
{
    let v = ds.vector<int>{}
    for (let i in 0..5) v.push(i)
    let d = v.slice(1, 4)
    v.sort()                      // sort, clear, pop keep the buffer where it is
    println(d, len(d))
    let p = &v[0]
    *p = 9
    v.push(5)                     // p is stale here ...
    p = &v[0]                     // ... and fresh again
    println(*p, v)

    let words = ds.split_view("a,bb,ccc", ",")
    let w = to_str(words[2])      // a copy: owns its text
    println(w)

    // freeing a list while walking it: nx is read before cur is freed
    let head = (node *)alloc(sizeof(node))
    head->next = (node *)alloc(sizeof(node))
    let cur = head, n = 0
    while (cur) { let nx = cur->next; free((char *)cur); cur = nx; n++ }
    println(n)
    return 0
}
