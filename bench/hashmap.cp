// a hand written open addressing hash table (int -> int) that grows: memory traffic + data dependent branches
struct table { int * keys; int * vals; int cap; int count }

uint seed = 7u

int next_rand()
{
    seed = seed * 6364136223846793005u + 1442695040888963407u
    return (int)(seed >> 35u)
}

int slot(table & t, int key)
{
    let mask = t.cap - 1
    let h = (int)(((uint)key * 11400714819323198485u) >> 20u) & mask
    while (t.keys[h] != 0 && t.keys[h] != key) h = (h + 1) & mask
    return h
}

void grow(table & t)
{
    let old_keys = t.keys
    let old_vals = t.vals
    let old_cap = t.cap
    t.cap = old_cap * 2
    t.keys = (int *)alloc(t.cap * 8)
    t.vals = (int *)alloc(t.cap * 8)
    for (let i = 0; i < old_cap; i++)
        if (old_keys[i] != 0)
        {
            let h = slot(t, old_keys[i])
            t.keys[h] = old_keys[i]
            t.vals[h] = old_vals[i]
        }
    free(old_keys)
    free(old_vals)
}

void add(table & t, int key, int v)
{
    if (t.count * 4 >= t.cap * 3) grow(t)
    let h = slot(t, key)
    if (t.keys[h] == 0) { t.keys[h] = key; t.count++ }
    t.vals[h] += v
}

int get(table & t, int key)
{
    let h = slot(t, key)
    return t.keys[h] == 0 ? 0 : t.vals[h]
}

int main()
{
    table t = {(int *)alloc(16 * 8), (int *)alloc(16 * 8), 16, 0}
    for (let i = 0; i < 6000000; i++) add(t, next_rand() % 2000000 + 1, i & 7)
    let hits = 0
    let total = 0
    for (let i = 0; i < 6000000; i++)
    {
        let v = get(t, next_rand() % 4000000 + 1)
        if (v != 0) hits++
        total += v
    }
    println(f"{t.count} {t.cap} {hits} {total}")
    free(t.keys)
    free(t.vals)
    return 0
}
