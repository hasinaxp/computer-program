// ============================================================================
//  process.cp - child processes: spawn, wait, signal, exec    import "process"
//
//      let pid = process.spawn("ls", "-l")
//      println(process.wait(pid))                     // its exit code: 0
//      let out = process.output("git", "status")      // what it printed
//
//  THIS PROCESS
//      id() -> int                             its pid
//      parent_id() -> int                      its parent's pid (windows may say 0)
//      exec(path, args..)                      replace it with another program
//      exe_path() -> RESULT<char *>            its executable file
//
//  ENVIRONMENT                                 children get it as it is when they start
//      env(name) -> OPTION<char *>             its value (fresh), NONE when unset
//      set_env(name, value) unset_env(name)    change it for us and later children
//      environment() -> vector<char *>         every "NAME=value" (ds.free_all)
//
//  CHILDREN                                    a path without / is searched in $PATH
//      spawn(path, args..) -> RESULT<int>      start one, OK(its pid)
//      spawn_io(in, out, err, path, args..)    the same, with its stdin / stdout /
//                                              stderr set to these fds (pipe.cp)
//      output(path, args..) -> RESULT<char *>  run it to the end, OK(its stdout)
//      run(path, args..) -> RESULT<int>        run it to the end, OK(its exit code)
//      run_in(dir, ..) output_in(dir, ..)      the same, the child working in dir
//      spawn_with(opts, path, args..)          options { dir stdin_fd stdout_fd
//                                              stderr_fd }: zero is "as ours"
//      wait(pid) -> RESULT<int>                block until it ends: OK(exit code),
//                                              128 + n when signal n killed it
//      exit_code(pid) -> RESULT<int>           the same without blocking: OS(11)
//                                              while it still runs
//      terminate(pid) / kill(pid)              ask it to stop (SIGTERM) / end it
//                                              at once (SIGKILL)
//
//  NOTES
//      every call that can fail returns a RESULT: use it as a plain value
//      and an error stops the program, or handle it (or_else, `?`, match).
//      linux: fork + execve, wait4, kill through syscall(). windows:
//      CreateProcessW; the child's handle is kept by pid until waited for,
//      and terminate / kill are TerminateProcess (wait still says 143 / 137).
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
import "ds"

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

// how to start a child: spawn_with(opts, path, args..). zero is "as ours":
//     process.options o = {.dir = "build", .stdout_fd = log_fd}
struct options
{
    const char * dir       // its working directory (null: ours)
    int stdin_fd           // its stdin / stdout / stderr (0: ours)
    int stdout_fd
    int stderr_fd
}

// spawn with options: a working directory, stdin / stdout / stderr
RESULT<int> spawn_with(const options & o, const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    return _start(o.stdin_fd > 0 ? o.stdin_fd : -1, o.stdout_fd > 0 ? o.stdout_fd : -1,
                  o.stderr_fd > 0 ? o.stderr_fd : -1, argv, o.dir)
}

// run_in("build", "make", "-j8"): run in that directory and wait: OK(its exit code)
RESULT<int> run_in(const char * dir, const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    int pid = _start(-1, -1, -1, argv, dir)?
    return wait(pid)
}

// output_in("repo", "git", "status"): output, run in that directory
RESULT<char *> output_in(const char * dir, const char * path, ...args)
{
    RESULT<pipe.pipe> made = pipe.try_create()
    if (!made) return ERR(made.error())
    pipe.pipe p = unwrap(made)
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    RESULT<int> pid = _start(-1, p.write_fd, -1, argv, dir)
    p.close_write()
    if (!pid) { p.close(); return ERR(pid.error()) }
    RESULT<char *> text = p.read_all()
    p.close()
    wait(pid)
    return text
}

// run("make", "-j8"): spawn and wait for it: OK(its exit code)
RESULT<int> run(const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    int pid = _start(-1, -1, -1, argv)?
    return wait(pid)
}

// the path of this program's executable file (a fresh string)
RESULT<char *> exe_path()
{
    char buf[8192]
    if (__windows())
    {
        let n = __u32(__wincall("GetModuleFileNameW", 0, buf, 4096))   // utf-16 units
        if (n == 0) return ERR(os_error(__win_last_error()))
        return OK(__win_utf8(buf, n))
    }
    let n = syscall(89, "/proc/self/exe", buf, 8192)   // readlink
    if (n < 0) return ERR(os_error(n))
    return OK(substr(buf, 0, n))
}

// ---- environment ------------------------------------------------------------------
// children (spawn, output, run, exec) get the environment as it is then.
// linux: the first change copies it into __env, which owns its strings.
// windows: the process environment itself (Get / SetEnvironmentVariableW)

char ** __env          // "NAME=value" strings, null terminated; null: still the one we started with
int     __env_count

char ** __environ() => __env != null ? __env : __argv + __argc + 1

// the index of name's entry, or -1
int __env_find(const char * name)
{
    let n = len(name)
    let e = __environ()
    for (let i = 0; e[i] != null; i++)
        if (memcmp(e[i], name, n) == 0 && e[i][n] == '=') return i
    return -1
}

// make __env our own copy, so entries can change
void __env_own()
{
    if (__env != null) return
    let e = __argv + __argc + 1
    int n = 0
    while (e[n] != null) n++
    __env = (char **)alloc(8 * (n + 1))
    for (let i = 0; i < n; i++) __env[i] = to_str(e[i])
    __env_count = n
}

// env("HOME"): SOME(its value, a fresh string), NONE when it isn't set
OPTION<char *> env(const char * name)
{
    if (__windows())
    {
        let w = __win_wide(name)
        let n = __u32(__wincall("GetEnvironmentVariableW", w, 0, 0))   // units, with the 0
        if (n == 0) { free(w); return NONE }
        let buf = alloc(2 * n)
        let got = __u32(__wincall("GetEnvironmentVariableW", w, buf, n))
        let s = __win_utf8(buf, got)
        free(w); free(buf)
        return SOME(s)
    }
    let i = __env_find(name)
    if (i < 0) return NONE
    return SOME(to_str(__environ()[i] + len(name) + 1))
}

// set name to value for this process and the children it starts from now
// on. INVALID for an empty name or one holding '='
RESULT<int> set_env(const char * name, const char * value)
{
    if (len(name) == 0 || index_of(name, '=') >= 0) return ERR(INVALID)
    if (__windows())
    {
        let w = __win_wide(name), v = __win_wide(value)
        let ok = __u32(__wincall("SetEnvironmentVariableW", w, v))
        free(w); free(v)
        return ok != 0 ? OK(0) : os_result(__win_last_error())
    }
    __env_own()
    let entry = to_str(f"{name}={value}")               // the f-string is freed at the block end
    let i = __env_find(name)
    if (i >= 0) { free(__env[i]); __env[i] = entry; return OK(0) }
    __env = (char **)realloc((char *)__env, 8 * (__env_count + 2))
    __env[__env_count] = entry
    __env_count++
    __env[__env_count] = null
    return OK(0)
}

// remove name from the environment (fine when it isn't there)
RESULT<int> unset_env(const char * name)
{
    if (len(name) == 0 || index_of(name, '=') >= 0) return ERR(INVALID)
    if (__windows())
    {
        let w = __win_wide(name)
        __wincall("SetEnvironmentVariableW", w, 0)
        free(w)
        return OK(0)
    }
    __env_own()
    let i = __env_find(name)
    if (i < 0) return OK(0)
    free(__env[i])
    __env_count--
    __env[i] = __env[__env_count]                    // order doesn't matter
    __env[__env_count] = null
    return OK(0)
}

// every variable as "NAME=value" (fresh strings: ds.free_all)
ds.vector<char *> environment()
{
    ds.vector<char *> out = {}
    if (__windows())
    {
        let block = (char *)__wincall("GetEnvironmentStringsW")
        let p = block
        while (p[0] != 0 || p[1] != 0)
        {
            let n = 0                                // utf-16 units up to the 0
            while (p[2 * n] != 0 || p[2 * n + 1] != 0) n++
            if (p[0] != '=') out.push(__win_utf8(p, n))   // "=C:=C:\x": the hidden per-drive dirs
            p += 2 * (n + 1)
        }
        __wincall("FreeEnvironmentStringsW", block)
        return out
    }
    let e = __environ()
    for (let i = 0; e[i] != null; i++) out.push(to_str(e[i]))
    return out
}

// start argv (freed here) with stdin / stdout / stderr from these fds (-1:
// ours), in directory dir (null: ours)
RESULT<int> _start(int fd_in, int fd_out, int fd_err, char ** argv, const char * dir = null)
{
    let path = argv[0]
    __out_sync()                                    // output so far comes before the child's
    if (__windows()) { let child = __win_spawn(argv, fd_in, fd_out, fd_err, dir); free((char *)argv); return os_result(child) }

    // a failed exec reports its error through a close-on-exec pipe; a
    // successful one closes the pipe unwritten
    int fds = 0                                     // pipe2 writes two 32 bit fds
    let r = syscall(293, &fds, 0x80000)             // pipe2(O_CLOEXEC)
    if (r < 0) { free((char *)argv); return os_result(r) }
    let rd = fds & 0xffffffff
    let wr = fds >> 32
    char ** envp = __environ()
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
    int failed = dir != null ? syscall(80, dir) : 0 // chdir: a relative path runs from there
    if (failed == 0) failed = __exec_search(path, argv, envp)   // only returns on failure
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
    let err = __exec_search(path, argv, __environ())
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

int __win_spawn(char ** argv, int fd_in, int fd_out, int fd_err, const char * dir = null)   // the child's stdin / stdout / stderr, -1: ours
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
    let wdir = dir != null ? __win_wide(dir) : null // its working directory
    let ok = __u32(__wincall("CreateProcessW", 0, wline, 0, 0, 1, 0, 0, wdir, si, pi)) != 0
    let err = ok ? 0 : __win_last_error()           // before any other call resets it
    if (wdir != null) free(wdir)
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
