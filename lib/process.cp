// ============================================================================
//  process.cp - child processes: spawn, wait, signal, exec    import "process"
//
//      let pid = process.spawn("ls", "-l")
//      println(process.wait(pid))                     // its exit code
//      let out = process.output("git", "status")      // what it printed
//
//  id parent_id                    this process, its parent
//  spawn(path, args..)             start a child, give its pid
//  spawn_io(in, out, err, path..)  the same, with its stdin / stdout / stderr fds
//  output(path, args..)            run to the end, give its stdout as a string
//  wait(pid)                       its exit code (128 + signal when killed)
//  exit_code(pid)                  the same, without blocking
//  terminate(pid) kill(pid)        SIGTERM / SIGKILL
//  exec(path, args..)              replace this process
//
//  linux: fork + execve, wait4 and kill through syscall(). windows:
//  CreateProcessW, the child's handle kept by pid until waited for, and
//  TerminateProcess for the signals.
// ============================================================================

// this process's id (pid)
int id()
{
    if (__windows()) return __u32(__wincall("GetCurrentProcessId"))
    return syscall(39)                              // getpid
}

// the pid of the process that started this one (0 when windows can't tell)
int parent_id()
{
    if (__windows())
    {
        // PROCESS_BASIC_INFORMATION: the parent's pid is its sixth field
        int info[6] = {0}
        let me = __wincall("GetCurrentProcess")
        if (__i32(__wincall("ntdll!NtQueryInformationProcess", me, 0, info, 48, 0)) != 0) return 0
        return info[5]
    }
    return syscall(110)                             // getppid
}

import "pipe"

// spawn("ls", "-l", dir): run a program as a child, OK(its pid), or
// the error when it can't be started (NOT_FOUND: no such program). a
// name without '/' is searched in $PATH (windows: the system's search
// order). the arguments are strings; the child inherits the environment
// and stdin / stdout / stderr (linux: every open fd but pipe.cp's).
RESULT<int> spawn(const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    return _start(-1, -1, -1, argv)
}

// spawn_io(fd_in, fd_out, fd_err, "sort", "-r"): spawn, the child's stdin / stdout /
// stderr taken from these fds (-1: ours). a pipe end, a file, or 1 for
// out and err both (2>&1):
//     let p = pipe.create()
//     let pid = process.spawn_io(-1, p.write_fd, p.write_fd, "make")
//     p.close_write()                  // our copy: else the read never ends
//     println(p.read_all())
RESULT<int> spawn_io(int fd_in, int fd_out, int fd_err, const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    return _start(fd_in, fd_out, fd_err, argv)
}

// output("git", "rev-parse", "HEAD"): run a program and wait for it, OK(what
// it wrote to stdout) as a fresh string, whatever its exit code. stderr
// stays ours
RESULT<char *> output(const char * path, ...args)
{
    RESULT<pipe.pipe> made = pipe.try_create()
    if (!made) return ERR(made.error())
    pipe.pipe p = unwrap(made)
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    RESULT<int> pid = _start(-1, p.write_fd, -1, argv)
    p.close_write()
    if (!pid) { p.close(); return ERR(pid.error()) }
    RESULT<char *> text = p.read_all()
    p.close()
    wait(pid)
    return text
}

// start argv (freed here) with stdin / stdout / stderr from these fds (-1: ours)
RESULT<int> _start(int fd_in, int fd_out, int fd_err, char ** argv)
{
    let path = argv[0]
    __out_sync()                                    // output so far comes before the child's
    if (__windows()) { let child = __win_spawn(argv, fd_in, fd_out, fd_err); free((char *)argv); return os_result(child) }

    // a failed exec reports its error through a close-on-exec pipe; a
    // successful one closes the pipe unwritten
    int fds = 0                                     // pipe2 writes two 32 bit fds
    let r = syscall(293, &fds, 0x80000)             // pipe2(O_CLOEXEC)
    if (r < 0) { free((char *)argv); return os_result(r) }
    let rd = fds & 0xffffffff
    let wr = fds >> 32
    char ** envp = __argv + __argc + 1
    int pid = syscall(57)                           // fork
    if (pid != 0)
    {
        close(wr)
        int failure = 0
        int n = -4
        while (n == -4) n = syscall(0, rd, &failure, 8) // EINTR
        close(rd)
        free((char *)argv)
        if (pid < 0) return os_result(pid)
        if (n != 8) return OK(pid)                     // the program runs
        int status = 0                              // it never started: reap the child
        while (syscall(61, pid, &status, 0, 0) == -4) {}
        return os_result(failure)
    }
    int io[3] = { fd_in, fd_out, fd_err }
    for (let k = 0; k < 3; k++) if (io[k] >= 0 && io[k] != k) syscall(33, io[k], k)   // dup2: not close-on-exec
    int failed = __exec_search(path, argv, envp)    // only returns on failure
    syscall(1, wr, &failed, 8)
    syscall(231, 127)
    return OK(-1)
}

// execve `path`, or for a name without '/' each $PATH entry in turn. only
// returns on failure, with the error to report: like execvp, an error other
// than "not there" (a permission error, say) beats "not found"
int __exec_search(const char * path, char ** argv, char ** envp)
{
    if (index_of(path, '/') >= 0) return syscall(59, path, argv, envp)
    int err = -2                                    // ENOENT
    char * dirs = null
    for (let e = envp; *e; e++) if (starts_with(*e, "PATH=")) dirs = *e + 5
    if (!dirs) dirs = "/usr/local/bin:/usr/bin:/bin"
    while (*dirs)
    {
        int n = 0
        while (dirs[n] && dirs[n] != ':') n++
        char full[4096]
        if (n + len(path) + 2 < 4096)
        {
            memcpy(full, dirs, n)
            full[n] = '/'
            memcpy(full + n + 1, path, len(path) + 1)
            let r = syscall(59, full, argv, envp)   // execve: only returns on failure
            if (r != -2 && r != -20) err = r        // not ENOENT / ENOTDIR
        }
        dirs += n
        if (*dirs == ':') dirs++
    }
    return err
}

// wait for a child: OK(its exit code), 128 + n when signal n ended it. an
// error when it is not our child, or was already waited for
RESULT<int> wait(int pid)
{
    if (__windows()) return os_result(__win_wait(pid))
    int status = 0
    int r = syscall(61, pid, &status, 0, 0)         // wait4
    while (r == -4) r = syscall(61, pid, &status, 0, 0)  // EINTR
    if (r < 0) return os_result(r)
    if ((status & 127) == 0) return OK((status >> 8) & 255)
    return OK(128 + (status & 127))
}

// ask a child to stop (SIGTERM); OK(0) when the signal was sent. windows has
// no signals: the child ends at once, and wait reports 143 (128 + SIGTERM)
// as it would on linux
RESULT<int> terminate(int pid)
{
    if (__windows()) return os_result(__win_terminate(pid, 143))
    return os_result(syscall(62, pid, 15))
}

// end a child at once (SIGKILL: it can't catch or refuse it); OK(0) when it
// was sent. wait then reports 137 (128 + SIGKILL), on windows too
RESULT<int> kill(int pid)
{
    if (__windows()) return os_result(__win_terminate(pid, 137))
    return os_result(syscall(62, pid, 9))
}

// has a child ended? OK(its exit code, as wait gives it) when it
// has: it is reaped then, as by wait. while it still runs the error
// is OS(11), "try again"; it never blocks
RESULT<int> exit_code(int pid)
{
    if (__windows()) return os_result(__win_poll(pid))
    int status = 0
    int r = syscall(61, pid, &status, 1, 0)         // wait4(WNOHANG)
    while (r == -4) r = syscall(61, pid, &status, 1, 0)
    if (r < 0) return os_result(r)
    if (r == 0) return os_result(-11)               // still running: EAGAIN
    if ((status & 127) == 0) return OK((status >> 8) & 255)
    return OK(128 + (status & 127))
}

// exec("ls", "-l"): replace this program with another (POSIX exec).
// it only returns on failure, with the error; output so far is flushed
// first. a name without '/' is searched in $PATH. windows has no exec: the
// program runs as a child, and this process exits with its exit code when
// it ends (what msvc's _execv does)
RESULT<int> exec(const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    __out_sync()
    if (__windows())
    {
        let child = __win_spawn(argv, -1, -1, -1)
        free((char *)argv)
        if (child < 0) return os_result(child)
        exit(__win_wait(child))
    }
    let err = __exec_search(path, argv, __argv + __argc + 1)
    free((char *)argv)
    return os_result(err)
}

// ---- processes on windows -------------------------------------------------------
// a child is known by its real pid; the process handle that waiting and
// terminating need is kept here until the child is waited for.

struct __win_child { int pid; int handle; __win_child * next }
__win_child * __win_children     // a short list: pid -> process handle
int __win_children_lock

void __win_children_acquire() { if (__threaded) { while (__atomic_xchg(&__win_children_lock, 1) != 0) {} } }
void __win_children_release() { if (__threaded) __win_children_lock = 0 }

int __win_child_handle(int pid)
{
    __win_children_acquire()
    let h = 0
    for (let c = __win_children; c; c = c->next) if (c->pid == pid) h = c->handle
    __win_children_release()
    return h
}

void __win_child_add(int pid, int handle)
{
    let c = (__win_child *)alloc(sizeof(__win_child))
    c->pid = pid
    c->handle = handle
    __win_children_acquire()
    c->next = __win_children
    __win_children = c
    __win_children_release()
}

bool __win_child_remove(int pid)     // false: not there (a second waiter)
{
    __win_children_acquire()
    let at = &__win_children
    while (*at && (*at)->pid != pid) at = &(*at)->next
    let c = *at
    if (c) *at = c->next
    __win_children_release()
    free((char *)c)
    return c != null
}

// append one argument to a windows command line so the child's C runtime
// splits it back exactly (the inverse of __args_init's rules): quoted when
// it is empty or has a space, tab or quote; backslashes doubled only where
// a quote follows them
void __win_quote_arg(__sb_t & b, const char * a)
{
    bool plain = a[0] != 0
    for (let p = a; *p; p++) if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '"') plain = false
    if (plain) { __sb_add(b, a); return }
    __sb_char(b, '"')
    int slashes = 0
    for (let p = a; *p; p++)
    {
        if (*p == '\\') { slashes++; continue }
        if (*p == '"') slashes = slashes * 2 + 1    // each backslash escaped, then the quote
        for (let i = 0; i < slashes; i++) __sb_char(b, '\\')
        slashes = 0
        __sb_char(b, *p)
    }
    for (let i = 0; i < slashes * 2; i++) __sb_char(b, '\\') // they precede the closing quote
    __sb_char(b, '"')
}

int __win_spawn(char ** argv, int fd_in, int fd_out, int fd_err)   // the child's stdin / stdout / stderr, -1: ours
{
    let prog = argv[0]
    if (index_of(prog, '"') >= 0) return -22        // EINVAL: the program name takes no escapes
    __sb_t b = {0}
    let spaced = index_of(prog, ' ') >= 0 || index_of(prog, '\t') >= 0
    if (spaced) __sb_char(b, '"')
    __sb_add(b, prog)
    if (spaced) __sb_char(b, '"')
    for (let i = 1; argv[i] != null; i++) { __sb_char(b, ' '); __win_quote_arg(b, argv[i]) }
    let line = __sb_finish(b)
    let wline = __win_wide(line)                    // CreateProcessW may write into it: our own copy
    free(line)

    // stdin / stdout / stderr as inheritable copies (ours may not be)
    let me = __wincall("GetCurrentProcess")
    int io[3] = { fd_in, fd_out, fd_err }
    int std_h[3]
    for (let i = 0; i < 3; i++)
    {
        std_h[i] = 0
        let fd = io[i] < 0 ? i : io[i]
        let h = fd <= 2 ? __wincall("GetStdHandle", -10 - fd) : fd
        if (h != 0 && h != -1) __wincall("DuplicateHandle", me, h, me, &std_h[i], 0, 1, 2) // inheritable, same access
    }
    // STARTUPINFOW (104 bytes): cb, dwFlags = STARTF_USESTDHANDLES at byte 60,
    // the three handles at 80. PROCESS_INFORMATION: process, thread, pid, tid
    int si[13] = {0}
    si[0] = 104
    si[7] = 0x100 << 32
    si[10] = std_h[0]
    si[11] = std_h[1]
    si[12] = std_h[2]
    int pi[3] = {0}
    let ok = __u32(__wincall("CreateProcessW", 0, wline, 0, 0, 1, 0, 0, 0, si, pi)) != 0
    let err = ok ? 0 : __win_last_error()           // before any other call resets it
    for (let i = 0; i < 3; i++) if (std_h[i] != 0) __wincall("CloseHandle", std_h[i])
    free(wline)
    if (!ok) return err
    __wincall("CloseHandle", pi[1])                 // its main thread: not needed
    let pid = pi[2] & 0xffffffff
    __win_child_add(pid, pi[0])
    return pid
}

int __win_wait(int pid)
{
    let h = __win_child_handle(pid)
    if (h == 0) return -10                          // ECHILD
    __wincall("WaitForSingleObject", h, 0xffffffff) // INFINITE
    int code = 0
    __wincall("GetExitCodeProcess", h, &code)
    let mine = __win_child_remove(pid)              // a second waiter finds it gone
    if (mine) __wincall("CloseHandle", h)
    return __u32(code)
}

int __win_poll(int pid)    // its exit code when it ended (reaped then), -11 while it runs
{
    let h = __win_child_handle(pid)
    if (h == 0) return -10                          // ECHILD
    if (__u32(__wincall("WaitForSingleObject", h, 0)) != 0) return -11 // not signaled: still running
    return __win_wait(pid)
}

int __win_terminate(int pid, int code)   // code: what wait reports (128 + the linux signal)
{
    let h = __win_child_handle(pid)
    if (h == 0) return -3                           // ESRCH
    if (__u32(__wincall("TerminateProcess", h, code)) != 0) return 0
    let err = __win_last_error()
    if (__u32(__wincall("WaitForSingleObject", h, 0)) == 0) return 0 // it had ended already (kill succeeds then too)
    return err
}
