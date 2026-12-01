// dense linear algebra: 600x600 matrix multiply (cache friendly i-k-j) plus a transpose
int main()
{
    let n = 700
    let a = float[n * n]
    let b = float[n * n]
    let c = float[n * n]
    let bt = float[n * n]
    for (let i = 0; i < n; i++)
        for (let j = 0; j < n; j++)
        {
            a[i * n + j] = (float)((i * 7 + j * 3) % 17) * 0.25 - 2.0
            b[i * n + j] = (float)((i * 5 + j * 11) % 13) * 0.5 - 3.0
        }
    for (let rep = 0; rep < 3; rep++)
    {
        for (let i = 0; i < n * n; i++) c[i] = 0.0
        for (let i = 0; i < n; i++)
            for (let k = 0; k < n; k++)
            {
                let aik = a[i * n + k]
                let row = &c[i * n]
                let brow = &b[k * n]
                for (let j = 0; j < n; j++) row[j] += aik * brow[j]
            }
        // b = transpose(c) / 64, so the next round depends on this one
        for (let i = 0; i < n; i++)
            for (let j = 0; j < n; j++) bt[j * n + i] = c[i * n + j]  / 64.0
        for (let i = 0; i < n * n; i++) b[i] = bt[i]
    }
    float trace = 0.0
    float sum = 0.0
    for (let i = 0; i < n; i++) trace += c[i * n + i]
    for (let i = 0; i < n * n; i++) sum += c[i]
    println(f"{(int)(trace * 1000.0)} {(int)(sum * 1000.0)}")
    return 0
}
