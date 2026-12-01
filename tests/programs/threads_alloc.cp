// four threads allocating and freeing at once: the heap lock keeps it sane
import "thread"

int results[4]

void worker(int id)
{
    let sum = 0
    for (let i = 0; i < 20000; i++)
    {
        let s = f"{id}:{i}"
        sum += len(s)
        let p = (int *)alloc(64)
        p[7] = i
        sum += p[7] - i
        free((char *)p)
    }
    results[id] = sum
}

int main()
{
    thread.thread t[4]
    for (let i = 0; i < 4; i++) t[i] = thread.spawn(worker, i)
    for (let i = 0; i < 4; i++) thread.join(t[i])
    println(f"{results[0]} {results[1]} {results[2]} {results[3]}")
    return 0
}
