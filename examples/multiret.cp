// functions can return multiple values; unpack them with `let a, b = ...`.

int, int minmax(int * a, int n)
{
    let lo = a[0], hi = a[0]
    for (let i = 1; i < n; i++)
    {
        if (a[i] < lo) lo = a[i]
        if (a[i] > hi) hi = a[i]
    }
    return lo, hi
}

int, int, float summary(int * a, int n)
{
    let total = 0
    for (let i = 0; i < n; i++) total += a[i]
    return n, total, (float)total / (float)n
}

int main()
{
    int data[6] = {31, 4, 15, 92, 6, 53}

    let lo, hi = minmax(data, 6)
    println(f"min {lo}, max {hi}")

    let count, total, mean = summary(data, 6)
    println(f"count {count}, total {total}, mean {mean}")
    return 0
}
