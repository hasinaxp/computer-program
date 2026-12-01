// graph search: shortest paths on a 400k node random graph (csr arrays + a binary heap)
uint seed = 99u

int next_rand()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (int)(seed >> 33u)
}

// heap of (dist << 20 | node), smallest first
void push(int * heap, int & n, int key)
{
    let i = n
    n++
    while (i > 0)
    {
        let p = (i - 1) / 2
        if (heap[p] <= key) break
        heap[i] = heap[p]
        i = p
    }
    heap[i] = key
}

int pop(int * heap, int & n)
{
    let top = heap[0]
    n--
    let key = heap[n]
    let i = 0
    while (true)
    {
        let c = i * 2 + 1
        if (c >= n) break
        if (c + 1 < n && heap[c + 1] < heap[c]) c++
        if (key <= heap[c]) break
        heap[i] = heap[c]
        i = c
    }
    heap[i] = key
    return top
}

int main()
{
    let nodes = 400000
    let degree = 6
    let edges = nodes * degree
    let target = int[edges]
    let weight = int[edges]
    for (let v = 0; v < nodes; v++)
        for (let k = 0; k < degree; k++)
        {
            let e = v * degree + k
            // mostly local edges plus some long jumps
            target[e] = k < 4 ? (v + 1 + next_rand() % 64) % nodes : next_rand() % nodes
            weight[e] = 1 + next_rand() % 100
        }
    let dist = int[nodes]
    let heap = int[edges + nodes]
    let mask = (1 << 20) - 1
    let total = 0
    let reached = 0
    for (let src = 0; src < 5; src++)
    {
        for (let v = 0; v < nodes; v++) dist[v] = -1
        let n = 0
        let start = src * 77777
        push(heap, n, start)
        while (n > 0)
        {
            let key = pop(heap, n)
            let v = key & mask
            let d = key >> 20
            if (dist[v] >= 0) continue
            dist[v] = d
            reached++
            total += d
            for (let e = v * degree; e < v * degree + degree; e++)
                if (dist[target[e]] < 0) push(heap, n, ((d + weight[e]) << 20) | target[e])
        }
    }
    println(f"{reached} {total}")
    return 0
}
