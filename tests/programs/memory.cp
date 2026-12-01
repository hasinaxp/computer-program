// the allocator: reuse after free, zeroed blocks, big blocks, freeable std
// strings, and a panic (not heap corruption) on a bogus free.

struct point_t { int x; int y }
char * to_str(point_t p) => f"({p.x}, {p.y})"

int main()
{
    // freed blocks are reused, and come back zeroed
    let a = alloc(40)
    for (let i = 0; i < 40; i++) a[i] = (char)(i + 1)
    let old = (int)a
    free(a)
    let b = alloc(40)
    let nonzero = 0
    for (let i = 0; i < 40; i++) if (b[i] != '\0') nonzero++
    println(f"reused: {old == (int)b}  nonzero bytes: {nonzero}")

    // every size class and the big path
    let total = 0
    for (let n = 1; n < 20000; n = n * 3 + 1)
    {
        let p = alloc(n)
        p[0] = 'x'
        p[n - 1] = 'y'
        total += n
        free(p)
    }
    println(f"classes ok: {total}")

    let big = (int *)alloc(1 << 22)
    big[0] = 7
    big[(1 << 19) - 1] = 9
    println(f"big: {big[0] + big[(1 << 19) - 1]}")
    free((char *)big)

    // std strings are fresh blocks: freeing them is fine
    let s1 = to_str(-12345)
    let s2 = format(3.25, "08.3")
    let s3 = hex(255u)
    let s4 = concat(s1, s3)
    let s5 = to_str("copy")
    let s6 = to_str(true)
    println(f"{s1} {s2} {s3} {s4} {s5} {s6}")
    free(s1); free(s2); free(s3); free(s4); free(s5); free(s6)

    // a steady loop of f-strings, freed as it goes: memory stays flat
    let sum = 0
    for (let i = 0; i < 100000; i++)
    {
        let s = f"item {i:6} = {i * 2.5:.1} {i % 2 == 0} {(char)('a' + i % 26)}"
        sum += len(s)       // s is freed at the end of each iteration
    }
    println(f"f-strings: {sum}")

    point_t pt = {3, -4}
    let empty = ""
    println(f"user type: {pt}")
    println(f"empty: [{empty}] [{empty:3}] [{empty:-2}]")

    free(null)
    let lit = "not from alloc"   // a literal written directly is a compile error
    free(lit)                     // through a variable: caught at run time
    println("never printed")
    return 0
}
