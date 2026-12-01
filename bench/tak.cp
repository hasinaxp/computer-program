// function call heavy: takeuchi + ackermann, deep non-tail recursion
int tak(int x, int y, int z) => y < x ? tak(tak(x - 1, y, z), tak(y - 1, z, x), tak(z - 1, x, y)) : z

int ack(int m, int n)
{
    if (m == 0) return n + 1
    if (n == 0) return ack(m - 1, 1)
    return ack(m - 1, ack(m, n - 1))
}

int main()
{
    let t = 0
    for (let i = 0; i < 6; i++) t += tak(24 + i % 3, 16, 8)
    let a = 0
    for (let i = 0; i < 20; i++) a += ack(2, 2000 + i) + ack(3, 9)
    println(f"{t} {a}")
    return 0
}
