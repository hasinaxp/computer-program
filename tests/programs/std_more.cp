import "ds"
struct pt_t { int x; int y }

int main()
{
    // strings
    let t = trim("  hi there \n")
    defer free(t)
    print(f"[{t}] {ends_with("file.cp", ".cp")} {contains("abcdef", "cde")} {index_of("abcabc", "c", 3)}")
    let up = to_upper("MiXed 1"), lo = to_lower("MiXed 1"), rp = replace("a-b-c", "-", "::")
    print(f"{up} {lo} {rp}")
    print(f"{parse_float("3.25"):.4} {parse_float("-1.5e3")} {parse_float("  0.000125")} {parse_float("1e-310") > 0.0} {parse_float("12345678901234567890123")}")
    let parts = ds.split("a,bb,,ccc", ",")
    print(f"{parts.count} [{parts[0]}] [{parts[2]}] [{parts[3]}]")
    let joined = ds.join(parts, " | ")
    print(joined)
    parts.free_all()

    // vec
    let v = ds.vector<int>{}
    for (let i in 0..100) v.push((i * 37) % 101)
    v.sort()
    print(f"{v.count} {v[0]} {v[1]} {v[99]} {v.last()} {v.pop()} {v.count}")
    v.insert(0, -5)
    print(f"{v[0]} {v[1]} {v.remove_at(0)} {v[0]}")
    let ps = ds.vector<pt_t>{}
    ps.push(pt_t{3, 1}); ps.push(pt_t{1, 2}); ps.push(pt_t{2, 3})
    ps.sort((pt_t a, pt_t b) => a.x < b.x)
    ps[1].y = 99
    print(f"{ps[0].x} {ps[1].x} {ps[1].y} {ps[2].x}")
    let words = ds.vector<char *>{}
    words.push("pear"); words.push("apple"); words.push("fig")
    words.sort((char * a, char * b) => strcmp_lt(a, b))
    print(f"{words[0]} {words[1]} {words[2]}")

    // map
    let m = ds.hashmap<char *, int>{}
    let text = ds.split("the cat and the hat and the bat", " ")
    for (let i in 0..text.count) m[text[i]] += 1
    text.free_all()
    print(f"{m.count} the={*m.get("the")} and={m.get("and", 0)} dog={m.get("dog", -1)} {m.has("cat")} {m.has("dog")}")
    m.remove("the")
    print(f"{m.count} {m.has("the")} {m.get("hat", 0)}")
    let big = ds.hashmap<int, int>{}
    for (let i in 0..10000) big.set(i * 7, i)
    let ok = true
    for (let i in 0..10000) if (big.get(i * 7, -1) != i) ok = false
    for (let i in 0..5000) big.remove(i * 14)
    for (let i in 0..10000) if (big.has(i * 7) != (i % 2 == 1)) ok = false
    print(f"{big.count} {ok}")
    print(v[500])
    return 0
}

bool strcmp_lt(char * a, char * b)
{
    let i = 0
    while (a[i] && a[i] == b[i]) i++
    return a[i] < b[i]
}
