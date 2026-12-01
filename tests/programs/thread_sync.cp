// thread.cp beyond spawn / join / mutex: try_lock, condition (wait,
// notify_one, notify_all), detach (before and after the thread ends),
// yield and id. the output doesn't depend on how the threads interleave.
import "thread"

thread.mutex m
thread.condition changed
int queue[16]
int head
int tail
bool finished
int consumed
int eaten[2]

void producer(int n)                     // fills a 16 slot queue, waiting while it is full
{
    for (let i = 1; i <= n; i++)
    {
        thread.lock(m)
        while (tail - head == 16) thread.wait(changed, m)
        queue[tail % 16] = i
        tail++
        thread.notify_all(changed)
        thread.unlock(m)
    }
    thread.lock(m)
    finished = true
    thread.notify_all(changed)
    thread.unlock(m)
}

void consumer(int k)                     // takes until the queue is empty and the producer done
{
    while (true)
    {
        thread.lock(m)
        while (head == tail && !finished) thread.wait(changed, m)
        if (head == tail) { thread.unlock(m); return }
        consumed += queue[head % 16]
        head++
        eaten[k]++
        thread.notify_one(changed)
        thread.unlock(m)
    }
}

bool got_it
void try_it(int x) { got_it = thread.try_lock(m) }

int ids[3]
void record_id(int k) { ids[k] = thread.id() }

int ran
void count(int x) { __atomic_add(&ran, 1) }

int main()
{
    // condition: 1 producer, 2 consumers, 1000 items through 16 slots
    let p  = thread.spawn(producer, 1000)
    let c0 = thread.spawn(consumer, 0)
    let c1 = thread.spawn(consumer, 1)
    thread.join(p); thread.join(c0); thread.join(c1)
    println(f"consumed {consumed} in {eaten[0] + eaten[1]} items")     // 500500 in 1000

    // try_lock: fails while held, works when free
    thread.lock(m)
    let t = thread.spawn(try_it, 0)
    thread.join(t)
    println(f"try_lock while held: {got_it}")                          // false
    thread.unlock(m)
    println(f"try_lock when free: {thread.try_lock(m)}")               // true
    thread.unlock(m)

    // id: every thread its own
    thread.thread w[3]
    for (let i = 0; i < 3; i++) w[i] = thread.spawn(record_id, i)
    for (let i = 0; i < 3; i++) thread.join(w[i])
    let me = thread.id()
    println(f"ids distinct: {ids[0] != ids[1] && ids[1] != ids[2] && ids[0] != ids[2] && ids[0] != me && me > 0}")

    // detach: right away (it may still run), and after it ended
    for (let i = 0; i < 8; i++) { let d = thread.spawn(count, i); thread.detach(d) }
    let late = thread.spawn(count, 8)
    while (__atomic_load(&ran) < 9) thread.yield()
    sleep_ms(20)                                                     // let it finish for good
    thread.detach(late)
    for (let i = 0; i < 4; i++) { let d = thread.spawn(count, i); thread.detach(d) } // reuses what the detached gave back
    while (__atomic_load(&ran) < 13) thread.yield()
    println(f"detached threads ran: {__atomic_load(&ran)}")            // 13
}
