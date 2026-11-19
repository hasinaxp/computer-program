// ============================================================================
//  thread.cp - built in threading for the computer program language
//
//      include "thread"
//
//  real kernel threads via clone(2), joined and synchronized with futex(2).
//  no runtime, no pthread - the compiler's __clone builtin does the delicate
//  assembly part, everything else is ordinary code you can read right here.
// ============================================================================

include "std"

struct thread_t
{
    int    tid
    int *  done    // futex cell: 1 while running, cleared by the kernel on exit
    char * stack
}

// run f(arg) on a new kernel thread:   let t = spawn(worker, 3)
thread_t spawn(fn(int) -> void f, int arg)
{
    __threaded = true              // from now on the heap takes its lock
    let stack_size = 1 << 20
    let stack = alloc_pages(stack_size)
    let done = (int *) alloc(8)
    *done = 1

    // CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND
    // | CLONE_THREAD | CLONE_CHILD_CLEARTID
    let flags = 0x210F00

    thread_t t = {0}
    t.done  = done
    t.stack = stack
    t.tid   = __clone(flags, (int)(stack + stack_size), done, f, arg)
    return t
}

// block until the thread finishes, then give back its stack
void join(thread_t & t)
{
    if (t.done == null) return     // already joined
    while (*t.done != 0)
        syscall(202, t.done, 0, *t.done, 0, 0, 0)   // FUTEX_WAIT while running
    // the kernel clears `done` once the thread is gone for good
    syscall(11, t.stack, 1 << 20)                   // munmap the stack
    free((char *)t.done)
    t.done  = null
    t.stack = null
}

// ---- mutex ------------------------------------------------------------------

// locked: 0 free, 1 held, 2 held and someone may be waiting. the kernel is
// only involved under contention: an uncontended lock / unlock is a single
// atomic exchange each, no system call.
struct mutex_t
{
    int locked
}

void lock(mutex_t & m)
{
    if (__atomic_xchg(&m.locked, 1) == 0) return    // it was free: ours
    while (__atomic_xchg(&m.locked, 2) != 0)        // mark it contended ...
        syscall(202, &m.locked, 128, 2, 0, 0, 0)    // ... and sleep while it is (FUTEX_WAIT_PRIVATE)
}

void unlock(mutex_t & m)
{
    if (__atomic_xchg(&m.locked, 0) == 2)           // someone may be asleep
        syscall(202, &m.locked, 129, 1, 0, 0, 0)    // FUTEX_WAKE_PRIVATE one
}
