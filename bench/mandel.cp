// float arithmetic in a hot loop
int main()
{
    let w = 1000
    let h = 1000
    let count = 0
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++)
        {
            float cr = 2.0 * x / w - 1.5
            float ci = 2.0 * y / h - 1.0
            float zr = 0.0
            float zi = 0.0
            int it = 0
            while (it < 200 && zr * zr + zi * zi < 4.0)
            {
                let t = zr * zr - zi * zi + cr
                zi = 2.0 * zr * zi + ci
                zr = t
                it++
            }
            count += it
        }
    println(count)
    return 0
}
