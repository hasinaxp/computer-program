// dense switches compile to jump tables: every value in and around the range,
// duplicates (the first wins), fallthrough, defer in a case, signed / uint / char

int classify(int x)
{
    switch (x)
    {
        case -2: return 100
        case -1: return 101
        case 0:  return 102
        case 1:                    // falls into 2
        case 2:  return 103
        case 1:  return 999        // a duplicate: never taken
        case 4:  return 105
        default: return -7
    }
}

int no_default(uint u)
{
    int r = 0
    switch (u)
    {
        case 10u: r = 1; break
        case 11u: r = 2
        case 12u: r = r + 3; break // 11 falls through: 5
        case 13u: r = 4; break
        case 14u:
        {
            defer println("left 14")
            r = 6
            break
        }
    }
    return r
}

int letter(char c)
{
    switch (c)
    {
        case 'a': return 1
        case 'b': return 2
        case 'c': return 3
        case 'e': return 5
        case 'f': return 6
        default:  return 0
    }
}

int sparse(int x) // too sparse for a table: compares
{
    switch (x)
    {
        case 1: return 1
        case 100: return 2
        case 10000: return 3
        case 1000000: return 4
    }
    return 0
}

int main()
{
    for (let i in -4..7) println(f"{i} -> {classify(i)}")
    println(classify(-9223372036854775807 - 1), classify(9223372036854775807))
    for (let k in 8..16) println(f"u{k} -> {no_default((uint)k)}")
    println(no_default((uint)-1), no_default(18446744073709551615u))
    println(letter('a'), letter('c'), letter('d'), letter('f'), letter('g'), letter('A'))
    println(sparse(100), sparse(5), sparse(1000000))
    println(classify(2)) // a constant argument after inlining: no table at all
    return 0
}
