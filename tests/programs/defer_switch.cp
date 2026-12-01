// defer inside switch cases: a defer in a case body runs once, when control
// leaves that body (break, fallthrough, return), and only if it was reached.

void t(int x)
{
    println(f"-- x={x}")
    switch (x)
    {
        case 1: { defer println("d1") } break
        case 2: println("in case 2"); break
    }
    println("after switch")
}

void cases(int x)
{
    println(f"-- cases {x}")
    switch (x)
    {
        case 1:
            defer println("leaving case 1")
            println("in case 1")
            break
        case 2:
            defer println("leaving case 2")
            println("in case 2, falling through")
        case 3:
            defer println("leaving case 3")
            println("in case 3")
            break
        default:
            defer println("leaving default")
            println("in default")
    }
    println("after switch")
}

int early(int x)
{
    defer println("leaving early()")
    switch (x)
    {
        case 1:
            defer println("leaving case 1 by return")
            return 10
        default:
            break
    }
    return 20
}

void u(bool c)
{
    if (c) return
    defer println("never registered")
}

int main()
{
    t(1)
    t(2)
    for (let i = 1; i <= 4; i++) cases(i)
    println(early(1))
    println(early(2))
    u(true)
    return 0
}
