// cellular automaton: conway's game of life on a 1024x1024 torus, 250 generations, two swapped buffers
int main()
{
    let n = 1024
    let gens = 250
    let a = (byte *)alloc(n * n)
    let b = (byte *)alloc(n * n)
    uint x = 2024u
    for (let i = 0; i < n * n; i++)
    {
        x = x * 6364136223846793005u + 1442695040888963407u
        a[i] = (x >> 60u) < 5u ? (byte)1 : (byte)0
    }
    for (let g = 0; g < gens; g++)
    {
        for (let y = 0; y < n; y++)
        {
            let up = &a[((y + n - 1) % n) * n]
            let row = &a[y * n]
            let down = &a[((y + 1) % n) * n]
            let out = &b[y * n]
            for (let c = 0; c < n; c++)
            {
                let l = c == 0 ? n - 1 : c - 1
                let r = c == n - 1 ? 0 : c + 1
                let s = ((int)up[l] + (int)up[c] + (int)up[r] + (int)row[l] + (int)row[r]
                      + (int)down[l] + (int)down[c] + (int)down[r])
                out[c] = s == 3 || (s == 2 && row[c] != 0) ? (byte)1 : (byte)0
            }
        }
        let t = a
        a = b
        b = t
    }
    let alive = 0
    uint h = 0u
    for (let i = 0; i < n * n; i++)
    {
        alive += (int)a[i]
        if (a[i] != 0) h = h * 31u + (uint)i
    }
    println(f"{alive} {h % 1000000007u}")
    free(a)
    free(b)
    return 0
}
