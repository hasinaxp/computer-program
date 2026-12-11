// ============================================================================
//  thread.cp - threads, locks, atomics and channels            import "thread"
//
//      thread.mutex lk = {}
//      int total = 0
//      void add(int n) { lk.lock(); total += n; lk.unlock() }
//      let a = thread.spawn(add, 1)
//      let b = thread.spawn(add, 2)
//      a.join(); b.join()                       // total == 3
//
//  THREADS
//      spawn(f, arg) -> thread       run f(arg) on a new thread (f: fn(int) -> void)
//      t.join()                      wait for it to finish, then free its stack
//      t.detach()                    let it run on its own (freed when it ends)
//      yield()                       give the rest of this time slice away
//      id() -> int                   the calling thread's id
//      cpu_count() -> int            cpus this process may use: a worker count
//
//  MUTEX                             mutex m = {}: unlocked
//      m.lock() m.unlock()           take it (sleeping while it's held) / release it
//      m.try_lock() -> bool          take it only if free: true when it's ours
//
//  CONDITION                         condition c = {}
//      c.wait(m)                     release m, sleep until notified, take m again
//      c.wait_ms(m, ms) -> bool      the same, false when ms ran out first
//      c.notify_one() notify_all()   wake one / every waiting thread
//
//  RWLOCK                            rwlock l = {}: many readers or one writer
//      l.read_lock() read_unlock()   share it (waits while a writer holds or wants it)
//      l.write_lock() write_unlock() hold it alone
//      l.try_read_lock() try_write_lock() -> bool
//
//  SEMAPHORE                         semaphore s = {n}: n free slots
//      s.acquire() s.release(n = 1)  take a slot (sleeping while none) / give back
//      s.try_acquire() -> bool       take one only if free
//
//  ATOMIC                            atomic a = {0}: an int shared without a lock
//      a.load() a.store(v)
//      a.add(v) a.sub(v) -> int      the new value
//      a.exchange(v) -> int          the old value
//      a.compare_swap(old, new) -> bool   set new if it still holds old
//
//  CHANNEL<T>                        channel<T> ch = {}: a queue between threads
//      ch.send(x) -> bool            queue x; false once closed
//      ch.recv() -> OPTION<T>        wait for the next; NONE once closed and empty
//      ch.try_recv() -> OPTION<T>    without waiting
//      ch.close()                    no more sends: receivers drain, then NONE
//      len(ch)   for (let x in ch)   recv until closed and empty
//
//  NOTES
//      pass a struct's address as the int to hand a thread more than one value.
//      per thread globals are the language's: thread_local int x (zeroed in
//      every thread); spawn gives each new thread its block.
//      keep recv's result whole with OPTION<T> x = ch.recv() (let unwraps it).
//      an uncontended lock / unlock is one atomic op, no system call.
//      linux: clone(2) and futex(2), no pthread; a program linked with the C
//      runtime (it declares an extern library) uses pthread_create instead.
//      windows: CreateThread and WaitOnAddress / WakeByAddress.
// ============================================================================

import "ds"


// a running thread: join it to wait for it
struct thread
{
    int    tid
    int *  done    // futex cell: 1 while running, cleared by the kernel on exit
    char * stack
    int    handle  // windows: the thread's handle; with C: its pthread_t
    __thread_start * start   // windows / with C: what the thread runs
}

// what __thread_entry runs: run(self), which sets the thread up and calls f(arg).
// state: 0 running, 1 finished, 2 detached - whichever of the thread's end
// and detach comes second frees it
struct __thread_start { fn(int) -> void run; int self; fn(int) -> void f; int arg; int state }

void __thread_finish(__thread_start * s) { if (__atomic_xchg(&s->state, 1) == 2) free((char *)s) }

void __win_thread_main(int self)
{
    let s = (__thread_start *)self
    __win_stack_guarantee()        // room for a stack overflow's crash trace, as on the main thread
    s->f(s->arg)
    __thread_finish(s)
}

// a thread started through C's pthread_create runs this
void * __pthread_main(void * s)
{
    let st = (__thread_start *)s
    st->f(st->arg)
    __thread_finish(st)
    return null
}

// run f(arg) on a new kernel thread:   let t = spawn(worker, 3)
thread spawn(fn(int) -> void f, int arg)
{
    __threaded = true              // from now on the heap takes its lock
    if (__windows()) return __win_spawn_thread(f, arg)
    let create = __libc("pthread_create", "pthread")
    if (create != null)            // linked with C: a thread C knows about
    {
        thread t = {0}
        let start = (__thread_start *)alloc(sizeof(__thread_start))
        start->f   = f
        start->arg = arg
        let r = ((extern fn(int *, void *, extern fn(void *) -> void *, void *) -> int32)create)(&t.handle, null, __pthread_main, start)
        if (r != 0) { free((char *)start); t.tid = -r; return t }   // an errno: negative, like a failed clone
        t.tid   = 1
        t.start = start
        return t
    }
    __detached_reap()              // stacks of detached threads that have ended
    // the stack, and above its top the thread's thread_local block and
    // thread pointer (__tls_size: 0 without thread_locals). __clone hands
    // that pointer to CLONE_SETTLS
    let stack_size = 1 << 20
    let stack = alloc_pages(stack_size + __tls_size())
    let done = (int *) alloc(8)
    *done = 1

    // CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND
    // | CLONE_THREAD | CLONE_CHILD_CLEARTID
    let flags = 0x210F00
    if (__tls_size() > 0)
    {
        let tp = (int *)(stack + stack_size + __tls_size() - 16)
        *tp = (int)tp                                // the thread pointer points at itself
        flags |= 0x80000                             // CLONE_SETTLS
    }

    thread t = {0}
    t.done  = done
    t.stack = stack
    t.tid   = __clone(flags, (int)(stack + stack_size), done, f, arg)
    return t
}

// block until the thread finishes, then give back its stack
void join(thread & t)
{
    if (__windows()) { __win_join(t); return }
    if (t.start != null)           // started through C
    {
        let cjoin = __libc("pthread_join", "pthread")
        ((extern fn(int, void *) -> int32)cjoin)(t.handle, null)
        free((char *)t.start)
        t.start = null
        return
    }
    if (t.done == null) return     // already joined
    while (*t.done != 0)
        syscall(202, t.done, 0, *t.done, 0, 0, 0)   // FUTEX_WAIT while running
    // the kernel clears `done` once the thread is gone for good
    free_pages(t.stack, (1 << 20) + __tls_size())
    free((char *)t.done)
    t.done  = null
    t.stack = null
}

// let t run on its own: what it holds is given back when it ends, and it
// can't be joined any more
void detach(thread & t)
{
    if (__windows() || t.start != null)    // a windows thread, or one started through C
    {
        if (__windows() && t.handle != 0) __wincall("CloseHandle", t.handle)
        if (!__windows()) ((extern fn(int) -> int32)__libc("pthread_detach", "pthread"))(t.handle)
        if (t.start != null && __atomic_xchg(&t.start->state, 2) == 1) free((char *)t.start) // it ended already
    }
    else if (t.done != null)               // a clone: its stack is in use until it ends
    {
        let d = (__detached *)alloc(sizeof(__detached))
        d->stack = t.stack
        d->done  = t.done
        __detached_acquire()
        d->next = __detached_list
        __detached_list = d
        __detached_release()
        __detached_reap()
    }
    t.handle = 0
    t.start  = null
    t.done   = null
    t.stack  = null
}

// detached clone threads: a thread can't free the stack it runs on, so the
// stack waits here until the kernel clears `done` (the thread is gone), and
// the next spawn or detach gives it back
struct __detached { char * stack; int * done; __detached * next }
__detached * __detached_list
int __detached_lock
void __detached_acquire() { while (__atomic_xchg(&__detached_lock, 1) != 0) {} }
void __detached_release() { __atomic_xchg(&__detached_lock, 0) }

void __detached_reap()
{
    if (__detached_list == null) return
    __detached_acquire()
    let at = &__detached_list
    while (*at)
    {
        let d = *at
        if (__atomic_load(d->done) != 0) { at = &d->next; continue }
        *at = d->next
        free_pages(d->stack, (1 << 20) + __tls_size())
        free((char *)d->done)
        free((char *)d)
    }
    __detached_release()
}

// give the rest of this time slice to another thread that is ready to run
void yield()
{
    if (__windows()) __wincall("SwitchToThread")
    else syscall(24)                               // sched_yield
}

// the calling thread's id, the system's (gettid / GetCurrentThreadId): the
// main thread's is the process id on linux
int id()
{
    if (__windows()) return __u32(__wincall("GetCurrentThreadId"))
    return syscall(186)                            // gettid
}

// how many cpus this process may run on (sched_getaffinity / windows'
// active processors): a good number of worker threads
int cpu_count()
{
    if (__windows()) return __u32(__wincall("GetActiveProcessorCount", 0xffff))   // ALL_PROCESSOR_GROUPS
    int mask[16] = {0}                             // room for 1024 cpus
    let n = syscall(204, 0, 128, mask)             // sched_getaffinity: bytes filled
    int count = 0
    for (let i = 0; i < n / 8; i++) { let w = mask[i]; while (w != 0) { w &= w - 1; count++ } }
    return count > 0 ? count : 1
}

// windows threads run on the stack CreateThread makes (the system tracks its
// limits and grows it through a guard page): reserve 1 MiB, as on linux,
// and let it be committed as it is used
thread __win_spawn_thread(fn(int) -> void f, int arg)
{
    thread t = {0}
    let start = (__thread_start *)alloc(sizeof(__thread_start))
    start->run  = __win_thread_main
    start->self = (int)start
    start->f    = f
    start->arg  = arg
    int tid = 0
    t.handle = __wincall("CreateThread", 0, 1 << 20, __thread_entry(), start, 0x10000, &tid) // STACK_SIZE_PARAM_IS_A_RESERVATION
    if (t.handle == 0)
    {
        t.tid = __win_last_error()   // a negative errno, like a failed clone
        free((char *)start)
        return t
    }
    t.tid   = tid & 0xffffffff
    t.start = start
    return t
}

void __win_join(thread & t)
{
    if (t.handle == 0) return      // already joined, or never started
    __wincall("WaitForSingleObject", t.handle, 0xffffffff)   // INFINITE
    __wincall("CloseHandle", t.handle)
    free((char *)t.start)
    t.handle = 0
    t.start  = null
}

// sleep while *p == v (it may wake without a change: callers loop), and
// wake one sleeper on p. the 8 bytes at p are the cell.
void __addr_wait(int * p, int v)
{
    if (__windows()) __wincall("api-ms-win-core-synch-l1-2-0!WaitOnAddress", p, &v, 8, 0xffffffff)
    else syscall(202, p, 128, v, 0, 0, 0)          // FUTEX_WAIT_PRIVATE
}
// __addr_wait for at most ms milliseconds: false when the time ran out
bool __addr_wait_ms(int * p, int v, int ms)
{
    if (__windows()) return __u32(__wincall("api-ms-win-core-synch-l1-2-0!WaitOnAddress", p, &v, 8, ms)) != 0
    int ts[2] = { ms / 1000, (ms % 1000) * 1000000 }
    return syscall(202, p, 128, v, ts, 0, 0) != -110   // FUTEX_WAIT_PRIVATE, relative; ETIMEDOUT
}
void __addr_wake_one(int * p)
{
    if (__windows()) __wincall("api-ms-win-core-synch-l1-2-0!WakeByAddressSingle", p)
    else syscall(202, p, 129, 1, 0, 0, 0)          // FUTEX_WAKE_PRIVATE one
}
void __addr_wake_all(int * p)
{
    if (__windows()) __wincall("api-ms-win-core-synch-l1-2-0!WakeByAddressAll", p)
    else syscall(202, p, 129, 0x7fffffff, 0, 0, 0) // FUTEX_WAKE_PRIVATE all
}

// ---- mutex ------------------------------------------------------------------

// locked: 0 free, 1 held, 2 held and someone may be waiting. the kernel is
// only involved under contention: an uncontended lock / unlock is a single
// atomic exchange each, no system call.
struct mutex
{
    int locked
}

// take the mutex, sleeping while another thread holds it
void lock(mutex & m)
{
    if (__atomic_xchg(&m.locked, 1) == 0) return    // it was free: ours
    while (__atomic_xchg(&m.locked, 2) != 0)        // mark it contended ...
        __addr_wait(&m.locked, 2)                   // ... and sleep while it is
}

// release the mutex, waking one waiting thread
void unlock(mutex & m)
{
    if (__atomic_xchg(&m.locked, 0) == 2)           // someone may be asleep
        __addr_wake_one(&m.locked)
}

// take m if it is free, without waiting: true when it is ours now. (a
// compare-and-swap: an exchange would lose the "someone is waiting" mark)
bool try_lock(mutex & m) => __atomic_cas(&m.locked, 0, 1) == 0

// ---- condition ----------------------------------------------------------------

// a condition variable. wait(c, m) gives up m (held by the caller) and sleeps
// until notified, then takes m again. a wakeup can come without a notify, so
// wait in a loop on what you're waiting for:
//     lock(m); while (!ready) wait(c, m); ...; unlock(m)
// seq counts notifies: a notify between unlock and sleep changes it, and the
// sleep then returns at once instead of missing it
struct condition
{
    int seq
}

// release m, sleep until notified, then take m again
void wait(condition & c, mutex & m)
{
    let seen = __atomic_load(&c.seq)
    unlock(m)
    __addr_wait(&c.seq, seen)
    lock(m)
}

// wait(c, m), giving up after ms milliseconds: false on the timeout (m is
// held again either way)
bool wait_ms(condition & c, mutex & m, int ms)
{
    let seen = __atomic_load(&c.seq)
    unlock(m)
    let woke = __addr_wait_ms(&c.seq, seen, ms < 0 ? 0 : ms)
    lock(m)
    return woke
}

void notify_one(condition & c) { __atomic_add(&c.seq, 1); __addr_wake_one(&c.seq) }   // wake one thread waiting on c
void notify_all(condition & c) { __atomic_add(&c.seq, 1); __addr_wake_all(&c.seq) }   // wake every thread waiting on c

// ---- rwlock -------------------------------------------------------------------

// many readers or one writer. state: the readers inside (> 0), -1 a writer,
// 0 free. a waiting writer holds new readers back (writers_waiting), so a
// steady stream of readers can't starve it; sleepers wait on state and
// waiters says whether an unlock must wake them (no syscall otherwise)
struct rwlock
{
    int state
    int writers_waiting
    int waiters
}

// share it with other readers, sleeping while a writer holds it or waits
void read_lock(rwlock & l)
{
    for (;;)
    {
        let s = __atomic_load(&l.state)
        if (s >= 0 && __atomic_load(&l.writers_waiting) == 0)
        {
            if (__atomic_cas(&l.state, s, s + 1) == s) return
            continue
        }
        __atomic_add(&l.waiters, 1)
        __addr_wait(&l.state, s)
        __atomic_add(&l.waiters, -1)
    }
}

// share it if no writer holds it or waits, without sleeping: true when taken
bool try_read_lock(rwlock & l)
{
    let s = __atomic_load(&l.state)
    return s >= 0 && __atomic_load(&l.writers_waiting) == 0 && __atomic_cas(&l.state, s, s + 1) == s
}

void read_unlock(rwlock & l)
{
    if (__atomic_add(&l.state, -1) == 1 && __atomic_load(&l.waiters) > 0)   // the last reader out
        __addr_wake_all(&l.state)
}

// hold it alone, sleeping while readers or a writer are inside
void write_lock(rwlock & l)
{
    if (__atomic_cas(&l.state, 0, -1) == 0) return
    __atomic_add(&l.writers_waiting, 1)
    for (;;)
    {
        let s = __atomic_load(&l.state)
        if (s == 0 && __atomic_cas(&l.state, 0, -1) == 0) break
        if (s == 0) continue
        __atomic_add(&l.waiters, 1)
        __addr_wait(&l.state, s)
        __atomic_add(&l.waiters, -1)
    }
    __atomic_add(&l.writers_waiting, -1)
    if (__atomic_load(&l.waiters) > 0) __addr_wake_all(&l.state)   // readers held back may wait on 0 -> -1
}

// hold it alone if it is free, without sleeping: true when taken
bool try_write_lock(rwlock & l) => __atomic_cas(&l.state, 0, -1) == 0

void write_unlock(rwlock & l)
{
    __atomic_xchg(&l.state, 0)
    if (__atomic_load(&l.waiters) > 0) __addr_wake_all(&l.state)
}

// ---- semaphore ----------------------------------------------------------------

// a counter of free slots: semaphore s = {3} lets three threads in at once.
// acquire takes a slot (sleeping while there is none), release gives it back
struct semaphore
{
    int count
}

void acquire(semaphore & s)
{
    for (;;)
    {
        let c = __atomic_load(&s.count)
        if (c > 0) { if (__atomic_cas(&s.count, c, c - 1) == c) return }
        else __addr_wait(&s.count, c)
    }
}

// take a slot if one is free, without waiting: true when it is taken
bool try_acquire(semaphore & s)
{
    let c = __atomic_load(&s.count)
    return c > 0 && __atomic_cas(&s.count, c, c - 1) == c
}

// give back n slots, waking the threads that can take them
void release(semaphore & s, int n = 1)
{
    __atomic_add(&s.count, n)
    if (n == 1) __addr_wake_one(&s.count)
    else __addr_wake_all(&s.count)
}

// ---- atomic -------------------------------------------------------------------

// an int that threads share without a lock: each call is one atomic
// instruction, ordered with every other atomic and lock
//     thread.atomic hits = {0}      hits.add(1)      println(hits.load())
struct atomic
{
    int value
}

int  load(atomic & a) => __atomic_load(&a.value)
void store(atomic & a, int v) { __atomic_xchg(&a.value, v) }
int  add(atomic & a, int v) => __atomic_add(&a.value, v) + v       // add v: the new value
int  sub(atomic & a, int v) => __atomic_add(&a.value, -v) - v      // subtract v: the new value
int  exchange(atomic & a, int v) => __atomic_xchg(&a.value, v)     // set v: the old value
// set desired if it still holds expected: true when it did
bool compare_swap(atomic & a, int expected, int desired) => __atomic_cas(&a.value, expected, desired) == expected

// ---- channel ------------------------------------------------------------------

// a queue between threads: send from any thread, recv takes in order and
// waits while it is empty. close it to tell the receivers no more is coming:
//     thread.channel<int> jobs = {}
//     void worker(int id) { for (let j in jobs) work(j) }    // until closed and empty
//     jobs.send(1); jobs.send(2); jobs.close()
// (recv / try_recv give an OPTION<T>: keep it whole with OPTION<T> x = ..)
// a channel is unbounded; values are copied as plain bytes (as in ds)
template<T> struct channel
{
    ds.deque<T> items
    mutex       m
    condition   ready
    bool        closed
}

// queue x: false (x not queued) once the channel is closed
template<T> bool send(channel<T> & ch, T x)
{
    lock(ch.m)
    let open = !ch.closed
    if (open) ch.items.push_back(x)
    unlock(ch.m)
    if (open) notify_one(ch.ready)
    return open
}

// the next value, waiting for one: NONE once it is closed and empty
template<T> OPTION<T> recv(channel<T> & ch)
{
    lock(ch.m)
    while (ch.items.count == 0 && !ch.closed) wait(ch.ready, ch.m)
    if (ch.items.count == 0) { unlock(ch.m); return NONE }
    T x = ch.items.pop_front()
    unlock(ch.m)
    return SOME(x)
}

// the next value if one is there, without waiting: NONE when it is empty
template<T> OPTION<T> try_recv(channel<T> & ch)
{
    lock(ch.m)
    if (ch.items.count == 0) { unlock(ch.m); return NONE }
    T x = ch.items.pop_front()
    unlock(ch.m)
    return SOME(x)
}

// no more sends: receivers drain what is queued, then get NONE
template<T> void close(channel<T> & ch)
{
    lock(ch.m)
    ch.closed = true
    unlock(ch.m)
    notify_all(ch.ready)
}

// len(ch): how many values wait in the channel
template<T> int __len__(channel<T> & ch)
{
    lock(ch.m)
    let n = ch.items.count
    unlock(ch.m)
    return n
}

// for (let x in ch): recv until the channel is closed and empty
template<T> struct channel_iter { channel<T> * ch; T cur }
template<T> channel_iter<T> __iter__(channel<T> & ch)
{
    channel_iter<T> it = {0}
    it.ch = &ch
    return it
}
template<T> T * __next__(channel_iter<T> & it)
{
    OPTION<T> x = recv(*it.ch)
    if (!x) return null
    it.cur = unwrap(x)
    return &it.cur
}
