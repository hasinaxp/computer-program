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

// block until the thread finishes
void join(thread_t & t)
{
    while (*t.done != 0)
        syscall(202, t.done, 0, *t.done, 0, 0, 0)   // FUTEX_WAIT while running
}

// ---- mutex ------------------------------------------------------------------

struct mutex_t
{
    int locked
}

void lock(mutex_t & m)
{
    while (__atomic_xchg(&m.locked, 1) != 0)
        syscall(202, &m.locked, 0, 1, 0, 0, 0)      // FUTEX_WAIT while locked
}

void unlock(mutex_t & m)
{
    __atomic_xchg(&m.locked, 0)
    syscall(202, &m.locked, 1, 1, 0, 0, 0)          // FUTEX_WAKE one waiter
}
