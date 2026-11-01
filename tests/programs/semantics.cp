int side(int v) { print(f"side {v}"); return v }
int g
int bump() { g++; return g }
int ret_defer() { int x = 1; defer x = 99; return x }
int main()
{
    let c = 'a'
    print(sizeof(char))
    print(c + 1)
    let b = (bool)2.5
    print(b)
    let s = 1 << 65
    print(s)
    let m = -7 / 2
    print(m)
    print(-7 % 2)
    print((int)-2.7)
    print(side(1) - side(2))
    int a[3]
    a[bump()] = bump()
    print(f"{a[0]} {a[1]} {a[2]}")
    print(ret_defer())
    char ch = 300
    print((int)ch)
    print(-1 > 0u)
    uint u = 0u - 1u
    print(u >> 60)
    print(-16 >> 2)
    float f = 7
    print(f / 2)
    print(7 / 2.0)
    return 3
}
