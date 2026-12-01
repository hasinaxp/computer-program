// clustering: k-means (k = 24) over 300k 4-d points stored as an array of structs, 25 iterations
struct point { float a; float b; float c; float d }

uint seed = 11u

float rnd()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (float)(int)(seed >> 40u) / 16777216.0
}

float dist2(point & p, point & q)
{
    let da = p.a - q.a
    let db = p.b - q.b
    let dc = p.c - q.c
    let dd = p.d - q.d
    return da * da + db * db + dc * dc + dd * dd
}

int main()
{
    let n = 300000
    let k = 24
    let pts = point[n]
    let centers = point[k]
    let sums = point[k]
    let counts = int[k]
    let owner = int[n]
    // points scattered around k hidden centers
    for (let i = 0; i < k; i++)
    {
        centers[i].a = rnd() * 100.0
        centers[i].b = rnd() * 100.0
        centers[i].c = rnd() * 100.0
        centers[i].d = rnd() * 100.0
    }
    for (let i = 0; i < n; i++)
    {
        let h = &centers[i % k]
        pts[i].a = h->a + (rnd() - 0.5) * 30.0
        pts[i].b = h->b + (rnd() - 0.5) * 30.0
        pts[i].c = h->c + (rnd() - 0.5) * 30.0
        pts[i].d = h->d + (rnd() - 0.5) * 30.0
    }
    for (let i = 0; i < k; i++) centers[i] = pts[i * 7]   // start from data points
    let moved = 0
    for (let it = 0; it < 25; it++)
    {
        moved = 0
        for (let j = 0; j < k; j++) { sums[j].a = 0.0; sums[j].b = 0.0; sums[j].c = 0.0; sums[j].d = 0.0; counts[j] = 0 }
        for (let i = 0; i < n; i++)
        {
            let best = 0
            let bd = dist2(pts[i], centers[0])
            for (let j = 1; j < k; j++)
            {
                let dd = dist2(pts[i], centers[j])
                if (dd < bd) { bd = dd; best = j }
            }
            if (owner[i] != best) { owner[i] = best; moved++ }
            sums[best].a += pts[i].a
            sums[best].b += pts[i].b
            sums[best].c += pts[i].c
            sums[best].d += pts[i].d
            counts[best]++
        }
        for (let j = 0; j < k; j++)
            if (counts[j] > 0)
            {
                centers[j].a = sums[j].a / (float)counts[j]
                centers[j].b = sums[j].b / (float)counts[j]
                centers[j].c = sums[j].c / (float)counts[j]
                centers[j].d = sums[j].d / (float)counts[j]
            }
    }
    float inertia = 0.0
    for (let i = 0; i < n; i++) inertia += dist2(pts[i], centers[owner[i]])
    println(f"{moved} {(int)(inertia * 1000.0)}")
    return 0
}
