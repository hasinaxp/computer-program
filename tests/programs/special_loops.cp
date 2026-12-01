import "ds"
int total(ds.vector<int> & v) { let t = 0; for (let x in v) t += x; return t }
int first_big(ds.vector<int> & v) { for (let x in v) if (x > 2) return x; return -1 }
int main()
{
    let v = ds.vector<int>{}
    for (let i in 0..6) v.push(i)
    let s = 0
    for (let x in v)
    {
        defer s += 100
        if (x == 1) continue
        if (x == 4) break
        for (let y in v) if (y < x) s += 1
    }
    println(s, total(v), first_big(v))
    let n = 0
    let in = 2
    n = in
    in = 7
    println(n, in)
    for (let p in ds.split("a b c", " ")) println(p)
    return 0
}
