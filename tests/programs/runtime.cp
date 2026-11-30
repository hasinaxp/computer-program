// pins down: lexical defers, branch-style conditions, sqrt / pow, realloc,
// big memcpy / memset, deep expressions, and stdout / stderr ordering with
// buffered output (the harness captures both into one file)

import "math"

int calls
bool t(int id) { calls = calls * 10 + id; return true }
bool f(int id) { calls = calls * 10 + id; return false }

int f1(int x) => x + 1
char * kept
void keep_it(char * s) { let p = s; kept = p }
int vowel_count(char * s) { let n = 0; for (let p = s; *p; p++) if (*p == 'a') n++; return n }
int eat(char * s) { let n = len(s); free(s); return n }
int sum3(int a, int b = 20, int c = 300) => a * 100 + b + c
struct pt_t { int x; int y }
int area(pt_t p = {3, 4}, int scale = 1) => p.x * p.y * scale

int main()
{
    // a defer's names are the ones where it was written
    {
        int x = 1
        defer print(f"defer sees x = {x}")
        {
            int x = 2
            print(f"inner x = {x}")
        }
    }

    // && || ! as control flow: same order, same short circuit
    calls = 0
    if (t(1) && f(2) && t(3)) print("wrong")
    print(calls)                                   // 12
    calls = 0
    if (!(f(1) || t(2)) || t(3)) print("taken")
    print(calls)                                   // 123
    calls = 0
    let n = 0
    while (n < 3 && t(n + 1)) n++
    print(f"{n} {calls}")                          // 3 123
    print(t(7) && !f(8) ? "yes" : "no")

    // sqrt is exact over the whole range; pow by squaring
    print(math.sqrt(2.0))
    print(math.sqrt(1e300) / 1e150)
    print(math.sqrt(1e-300) * 1e150)
    print(math.sqrt(-4.0))
    print(math.pow(2.0, 62) == 4611686018427387904.0)
    print(math.pow(2.0, -2))

    // realloc keeps the contents; the new tail reads as zero
    let p = alloc(10)
    for (let i = 0; i < 10; i++) p[i] = (char)('a' + i)
    p = realloc(p, 5000)
    print(f"{p[0]} {p[9]} {(int)p[10]} {(int)p[4999]}")
    p = realloc(p, 20)
    print(f"{p[3]} {(int)p[19]}")
    free(p)

    // big copies and fills
    let a = alloc(1000), b = alloc(1000)
    memset(a, 7, 1000)
    memcpy(b, a, 999)
    print(f"{(int)b[0]} {(int)b[998]} {(int)b[999]}")
    free(a)
    free(b)

    // deep expressions compile in linear time
    let s = n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n + n
    print(s)
    print(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(f1(0)))))))))))))))))))))))))

    // multiline f-strings: literal braces, quotes in holes, line joins
    let who = "ada"
    print(f"<b>
  {concat(who, "!")} \{x\} {'{'} {
      s / 8:4
  }
</b> one \
line")

    // named arguments run as written, defaults after
    print(sum3(c = f1(2), a = f1(0)))
    print(sum3(1, c = 3))
    print(area())
    print(area(scale = 2))

    // f-string temporaries vs heap strings
    keep_it(f"kept {1}")
    for (let i in 0..3) print(f"temporary {i} reuses the stack ........................................")
    print(kept)
    print(vowel_count(f"banana {2}"))
    print(eat(f"owned {3}"))

    // scoped heap values: freed on every way out of their block
    let acc = 0
    for (let i in 0..2000) {
        let name = f"n{i}"
        let big = int[3000]           // over 4 KiB: the big-block cache
        let pts = pt_t[3]
        big[2999] = i
        pts[2].y = 1
        if (i % 2 == 0) continue
        acc += len(name) + big[2999] + pts[2].y
    }
    print(acc)
    let m = alloc(10)
    defer free(m)
    m = realloc(m, 9000)
    m[8999] = 'z'
    print(m[8999])

    // stdout and stderr stay in order
    print("to stdout")
    eprint("to stderr")
    putstr("putstr\n")
    print("done")
    return 0
}
