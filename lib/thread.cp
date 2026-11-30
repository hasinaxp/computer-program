// ============================================================================
//  thread.cp - built in threading for the computer program language
//
//      import "thread"
//
//  real kernel threads via clone(2), joined and synchronized with futex(2).
//  no runtime, no pthread - the compiler's __clone builtin does the delicate
//  assembly part, everything else is ordinary code you can read right here.
//
//  a program linked with the C runtime (it declares an extern library) starts
//  its threads through C's pthread_create instead, so C code they call has
//  thread state of its own (errno, malloc's caches, stdio's locks).
//
//  on windows: CreateThread, joined by waiting on the thread's handle, and
//  WaitOnAddress / WakeByAddressSingle in place of the futex. the compiler
//  emits the thread's entry (__thread_entry: windows calls it with its own
//  abi, it calls f(arg) with ours).
// ============================================================================


struct thread
{
    int    tid
    int *  done    // futex cell: 1 while running, cleared by the kernel on exit
    char * stack
    int    handle  // windows: the thread's handle; with C: its pthread_t
    __thread_start * start   // windows / with C: what the thread runs
}

// what __thread_entry runs: run(self), which sets the thread up and calls f(arg)
struct __thread_start { fn(int) -> void run; int self; fn(int) -> void f; int arg }

void __win_thread_main(int self)
{
    let s = (__thread_start *)self
    __win_stack_guarantee()        // room for a stack overflow's crash trace, as on the main thread
    s->f(s->arg)
}

// a thread started through C's pthread_create runs this
void * __pthread_main(void * s)
{
    let st = (__thread_start *)s
    st->f(st->arg)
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

// ---- mutex ------------------------------------------------------------------

// locked: 0 free, 1 held, 2 held and someone may be waiting. the kernel is
// only involved under contention: an uncontended lock / unlock is a single
// atomic exchange each, no system call.
struct mutex
{
    int locked
}

void lock(mutex & m)
{
    if (__atomic_xchg(&m.locked, 1) == 0) return    // it was free: ours
    while (__atomic_xchg(&m.locked, 2) != 0)        // mark it contended ...
        __addr_wait(&m.locked, 2)                   // ... and sleep while it is
}

void unlock(mutex & m)
{
    if (__atomic_xchg(&m.locked, 0) == 2)           // someone may be asleep
        __addr_wake_one(&m.locked)
}
