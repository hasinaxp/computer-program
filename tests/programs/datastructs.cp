// lib/ds.cp: vector, map, list, algorithms; plus what they needed along the way:
// module templates called UFCS style from inside the module, self referential
// structs, (node<T> *) casts, and print(x) lending (not moving) an _on_destroy value

import "ds"

struct node { int v; node * next }   // a struct pointing at its own kind

int main()
{
    let v = ds.vector<int>{}
    for (let i in 0..6) v.push((i * 7) % 5)
    print(v, len(v), 3 in v, v.find(4))
    v.sort()
    print(v, v.binary_search(3), v.binary_search(9))
    v.reverse()
    print(v)                                  // v is still usable after print
    v.sort((int a, int b) => a > b)
    print(v, v.last(), v.pop(), v.count)

    let m = ds.map<char *, int>{}
    for (const let& w in ds.split("to be or not to be", " ")) m[w] += 1
    print(m["to"], m["be"], m.get("xyz", -1), m.has("or"), len(m))
    m.remove("or")
    print("or" in m, m.count)

    let l = ds.list<char *>{}
    l.push_back("b"); l.push_back("c"); l.push_front("a")
    print(l, l.count, "c" in l, *l.front(), *l.back())
    l.reverse()
    print(l, l.pop_front(), l.pop_back(), l)
    l.remove("b")
    print(l, len(l), l ? "full" : "empty")

    let parts = ds.split("x,y,z", ",")
    print(ds.join(parts, "-"), parts.count)
    ds.free_all(parts)

    node c = {3, null}
    node b = {2, &c}
    node a = {1, &b}
    let s = 0
    for (let p = &a; p; p = p->next) s += p->v
    print(s)
    return 0
}
