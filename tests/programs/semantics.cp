int side(int v) { println(f"side {v}"); return v }
int g
int bump() { g++; return g }
int ret_defer() { int x = 1; defer x = 99; return x }
int main()
{
    let c = 'a'
    println(sizeof(char))
    println(c + 1)
    let b = (bool)2.5
    println(b)
    let s = 1 << 65
    println(s)
    let m = -7 / 2
    println(m)
    println(-7 % 2)
    println((int)-2.7)
    println(side(1) - side(2))
    int a[3]
    a[bump()] = bump()
    println(f"{a[0]} {a[1]} {a[2]}")
    println(ret_defer())
    char ch = 300
    println((int)ch)
    println(-1 > 0u)
    uint u = 0u - 1u
    println(u >> 60)
    println(-16 >> 2)
    float f = 7
    println(f / 2)
    println(7 / 2.0)
    return 3
}
