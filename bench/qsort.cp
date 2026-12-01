// pointers, indexing, recursion, data dependent branches
uint seed = 42u

int next_rand()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (int)(seed >> 33u)
}

void quicksort(int * a, int lo, int hi)
{
    while (lo < hi)
    {
        let p = a[(lo + hi) / 2]
        let i = lo
        let j = hi
        while (i <= j)
        {
            while (a[i] < p) i++
            while (a[j] > p) j--
            if (i <= j)
            {
                let t = a[i]
                a[i] = a[j]
                a[j] = t
                i++
                j--
            }
        }
        if (j - lo < hi - i) { quicksort(a, lo, j); lo = i }
        else                 { quicksort(a, i, hi); hi = j }
    }
}

int main()
{
    let n = 5000000
    let a = (int *)alloc(n * 8)
    for (let i = 0; i < n; i++) a[i] = next_rand()
    quicksort(a, 0, n - 1)
    let bad = 0
    for (let i = 1; i < n; i++) if (a[i - 1] > a[i]) bad++
    println(f"{bad} {a[0]} {a[n / 2]} {a[n - 1]}")
    return 0
}
