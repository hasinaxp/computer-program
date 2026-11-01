// defer inside switch cases: a defer in a case body runs once, when control
// leaves that body (break, fallthrough, return), and only if it was reached.

void t(int x)
{
    print(f"-- x={x}")
    switch (x)
    {
        case 1: { defer print("d1") } break
        case 2: print("in case 2"); break
    }
    print("after switch")
}

void cases(int x)
{
    print(f"-- cases {x}")
    switch (x)
    {
        case 1:
            defer print("leaving case 1")
            print("in case 1")
            break
        case 2:
            defer print("leaving case 2")
            print("in case 2, falling through")
        case 3:
            defer print("leaving case 3")
            print("in case 3")
            break
        default:
            defer print("leaving default")
            print("in default")
    }
    print("after switch")
}

int early(int x)
{
    defer print("leaving early()")
    switch (x)
    {
        case 1:
            defer print("leaving case 1 by return")
            return 10
        default:
            break
    }
    return 20
}

void u(bool c)
{
    if (c) return
    defer print("never registered")
}

int main()
{
    t(1)
    t(2)
    for (let i = 1; i <= 4; i++) cases(i)
    print(early(1))
    print(early(2))
    u(true)
    return 0
}
