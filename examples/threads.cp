// real kernel threads with a mutex, from lib/thread.cp (linux target).

include "thread"

mutex_t m = {0}
int counter

void worker(int id)
{
    for (let i = 0; i < 10000; i++)
    {
        m.lock()
        counter++
        m.unlock()
    }
}

int main()
{
    thread_t threads[4]
    for (let i = 0; i < 4; i++) threads[i] = spawn(worker, i)
    for (let i = 0; i < 4; i++) join(threads[i])
    print(f"counter = {counter}")   // 40000, every run
    return 0
}
