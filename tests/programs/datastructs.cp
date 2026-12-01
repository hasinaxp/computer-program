// lib/ds.cp: vector, map, set, deque, data_view, algorithms; plus what they needed along the way:
// module templates called UFCS style from inside the module, self referential
// structs, (node<T> *) casts, and println(x) lending (not moving) an _on_destroy value

import "ds"

struct node { int v; node * next }   // a struct pointing at its own kind

int main()
{
    let v = ds.vector<int>{}
    for (let i in 0..6) v.push((i * 7) % 5)
    println(v, len(v), 3 in v, v.find(4))
    v.sort()
    println(v, v.binary_search(3), v.binary_search(9))
    v.reverse()
    println(v)                                  // v is still usable after print
    v.sort((int a, int b) => a > b)
    println(v, v.last(), v.pop(), v.count)

    let m = ds.hashmap<char *, int>{}
    for (const let& w in ds.split("to be or not to be", " ")) m[w] += 1
    println(m["to"], m["be"], m.get("xyz", -1), m.has("or"), len(m))
    m.remove("or")
    println("or" in m, m.count)

    let d = ds.deque<int>{}
    for (let i in 0..6) { d.push_back(i); d.push_front(-i) }   // wraps the ring, grows twice
    println(d, d.count, 3 in d, d[0], d[11], *d.front(), *d.back())
    println(d.pop_front(), d.pop_back(), d.pop_front(), d)
    for (let& x in d) x *= 10
    d[0] = 1
    println(d, len(d))
    while (d) d.pop_back()
    d.push_front(9)
    println(d, d ? "full" : "empty")

    let st = ds.hashset<char *>{}
    for (const let& w in ds.split("to be or not to be", " ")) st.add(w)
    println(len(st), "be" in st, st.has("xyz"), st.add("or"), st.add("new"), st.remove("not"), st.remove("not"))
    let t = ds.hashset<char *>{}
    t.add("to"); t.add("new"); t.add("zzz")
    let n = ds.hashset<int>{}
    for (let i in 0..100) n.add(i * 3)
    for (let i in 0..100) n.remove(i * 6)
    let k = ds.hashset<int>{}
    for (let i in 0..20) k.add(i)
    k.intersect_with(n)
    println(n.count, n.has(3), n.has(6), k, k.is_subset(n), n.is_subset(k))
    st.intersect_with(t)
    println(st.count, "to" in st, "be" in st)
    st.union_with(t)
    st.subtract(t)
    println(st, st ? "full" : "empty")

    let dv = v.slice(1, 4)                 // views: borrowed slices
    dv.sort()
    for (let& x in dv) x += 100
    int arr[5] = {5, 4, 3, 2, 1}
    let av = ds.view(arr, 5)
    av.slice(1, 4).reverse()
    println(v, dv, len(dv), 103 in dv, dv[0], av, av.slice(0, 2) == ds.view(arr, 2), av.starts_with(av.slice(0, 3)))
    let sv = ds.view("hello world")
    let words = ds.split_view("a,bb,,ccc", ",")
    let w3 = to_str(words[3])
    println(sv.slice(6, 11), 'w' in sv, sv.ends_with(ds.view("world")), words, words[1] == ds.view("bb"), w3)
    let copy = av.to_vector()
    copy.push(0)
    println(copy, av)
    free(w3)

    let parts = ds.split("x,y,z", ",")
    println(ds.join(parts, "-"), parts.count)
    ds.free_all(parts)

    node c = {3, null}
    node b = {2, &c}
    node a = {1, &b}
    let s = 0
    for (let p = &a; p; p = p->next) s += p->v
    println(s)
    return 0
}
