// a user type with the whole protocol
import "ds"
struct deck_t { int cards[8]; int n }
int __len__(deck_t & d) => d.n
int * operator[](deck_t & d, int i) => &d.cards[i]
bool __contains__(deck_t & d, int c) { for (let x in d) if (x == c) return true; return false }
char * __str__(deck_t & d) => f"deck of {d.n}"

// an iterator type: counts down, yields values it stores itself
struct countdown_t { int at; int cur }
int * __next__(countdown_t & c) { if (c.at <= 0) return null; c.cur = c.at; c.at--; return &c.cur }

struct flag_t { bool on }
bool __bool__(flag_t f) => f.on

struct pt_t { int x; int y }
uint __hash__(pt_t p) => (uint)(p.x * 31 + p.y)
bool operator == (pt_t a, pt_t b) => a.x == b.x && a.y == b.y

int main()
{
    deck_t d = {{5, 3, 9}, 3}
    for (let& c in d) c *= 10                    // __len__ + operator[]: c is a reference
    println(d.cards[0], d.cards[1], d.cards[2], len(d), 30 in d, 31 in d, d)
    println(f"{d}! empty? {!d}")
    if (d) println("non-empty deck")

    let cd = countdown_t{3, 0}
    for (let v in cd) println(v)                  // an iterator itself: __next__ only

    flag_t f = {true}, g = {false}
    println(f && !g, f || g, !f, f ? "on" : "off")
    while (f) f.on = false

    let v = ds.vector<int>{}
    for (let i in 0..5) v.push(i * i)
    for (let& x in v) x += 1
    println(v, len(v), 9 in v, 10 in v, v ? "full" : "empty")
    let w = ds.vector<char *>{}
    w.push("a"); w.push("b")
    println(w, "b" in w)
    let e = ds.vector<float>{}
    if (!e) println("e is empty", e)

    let m = ds.hashmap<char *, int>{}
    m["one"] = 1
    m["two"] = 2
    let keys = 0
    for (let k in m) keys += m[k]
    println(keys, len(m), "one" in m, "six" in m, m.count == 2)
    let pm = ds.hashmap<pt_t, char *>{}
    pm.set(pt_t{1, 2}, "a")
    println(pt_t{1, 2} in pm, pt_t{2, 1} in pm, hash(pt_t{0, 7}), hash(42) == hash(42))

    let s = "hello"
    let n = 0
    for (let ch in s) if (ch == 'l') n++
    println(n, "ell" in s, 'z' in s, 'h' in s)
    let in_ = 3                              // `in` is still usable as a name
    let iter = 5
    println(in_ + iter)
    return 0
}
