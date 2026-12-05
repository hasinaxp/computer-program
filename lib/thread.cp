// ============================================================================
//  thread.cp - threads, mutexes and condition variables       import "thread"
//
//      thread.mutex lk = {}
//      int total = 0
//      void add(int n) { lk.lock(); total += n; lk.unlock() }
//      let a = thread.spawn(add, 1)
//      let b = thread.spawn(add, 2)
//      a.join(); b.join()                   // total == 3
//
//  spawn(f, arg)   run f(arg) on a new thread; join waits for it, detach
//                  lets it go (its memory is freed when it ends)
//  yield id        give up the cpu / this thread's id
//  mutex           lock unlock try_lock
//  condition       wait(c, m) notify_one notify_all
//
//  linux: clone(2) and futex(2), no pthread. a program linked with the C
//  runtime (it declares an extern library) uses pthread_create instead.
//  windows: CreateThread, WaitOnAddress / WakeByAddress.
// ============================================================================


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
    let stack_size = 1 << 20
    let stack = alloc_pages(stack_size)
    let done = (int *) alloc(8)
    *done = 1

    // CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND
    // | CLONE_THREAD | CLONE_CHILD_CLEARTID
    let flags = 0x210F00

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
    free_pages(t.stack, 1 << 20)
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
        free_pages(d->stack, 1 << 20)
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

void notify_one(condition & c) { __atomic_add(&c.seq, 1); __addr_wake_one(&c.seq) }   // wake one thread waiting on c
void notify_all(condition & c) { __atomic_add(&c.seq, 1); __addr_wake_all(&c.seq) }   // wake every thread waiting on c
