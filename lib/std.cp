// ============================================================================
//  std.cp - the computer program standard library
//
//  automatically included into every program. it is written in the language
//  itself and talks to the linux kernel directly through syscall() - there is
//  no libc anywhere underneath. on windows the same functions call win32
//  through __wincall where a linux syscall has no one to one translation
//  (see compile_windows.hpp for the ones that do).
// ============================================================================

// ---- process ----------------------------------------------------------------

int __argc      // filled in by the runtime before main runs
char ** __argv

int argc() => __argc
char * arg(int i) => __argv[i]

// ---- windows ------------------------------------------------------------------
// __wincall("Name", args...) calls a win32 function (microsoft x64 abi) and
// returns rax as is. a function returning a 32 bit value (BOOL, DWORD, int)
// leaves the top half of rax undefined, so those results go through __u32
// (unsigned: DWORD, BOOL) or __i32 (signed: int).

int __u32(int v) => v & 0xffffffff
int __i32(int v) => (v << 32) >> 32

// a win32 error code (GetLastError) as a negative linux errno: the
// convention every std io function reports errors in
int __win_error(int code)
{
    if (code == 2 || code == 3 || code == 15 || code == 123) return -2  // ENOENT: file / path / drive / bad name
    if (code == 5 || code == 32 || code == 33) return -13               // EACCES: denied / sharing / lock
    if (code == 6) return -9                                            // EBADF
    if (code == 8 || code == 14) return -12                             // ENOMEM
    if (code == 80 || code == 183) return -17                           // EEXIST
    if (code == 109) return -32                                         // EPIPE
    if (code == 112) return -28                                         // ENOSPC
    if (code == 145) return -39                                         // ENOTEMPTY
    if (code == 206) return -36                                         // ENAMETOOLONG
    if (code == 267) return -20                                         // ENOTDIR
    return -22                                                          // EINVAL
}
int __win_last_error() => __win_error(__u32(__wincall("GetLastError")))

// windows hands a program one utf-16 command line. convert it to utf-8 and
// split it by the microsoft c runtime's rules, so the arguments arrive as a
// C program would see them:
//   - spaces and tabs separate arguments, except inside "double quotes"
//   - 2n backslashes then " give n backslashes, and the quote opens / closes
//   - 2n+1 backslashes then " give n backslashes and a literal "
//   - inside quotes, "" is a literal "
//   - any other backslash is literal; the program name takes no escapes
// (utf-8 never uses those ascii bytes inside a multibyte character, so
// splitting after the conversion is safe.) the runtime calls this before
// global init: it must not depend on any initialized global.
void __args_init()
{
    let wcmd = __wincall("GetCommandLineW")
    let n = __i32(__wincall("WideCharToMultiByte", 65001, 0, wcmd, -1, 0, 0, 0, 0)) // bytes, with the 0
    if (n <= 0) return
    // one block: the utf-8 command line, the split strings (never longer
    // than it) and the pointers (at most one argument per 2 bytes, + null)
    let ptrs_at = (2 * n + 7) & -8
    let cmd = alloc_pages(ptrs_at + 8 * (n / 2 + 2))
    __wincall("WideCharToMultiByte", 65001, 0, wcmd, -1, cmd, n, 0, 0)
    char * out = cmd + n
    char ** argv = (char **)(cmd + ptrs_at)
    char * p = cmd

    // the program name: quotes only group, up to unquoted whitespace
    argv[0] = out
    int count = 1
    bool quoted = false
    while (*p != 0 && (quoted || (*p != ' ' && *p != '\t')))
    {
        if (*p == '"') quoted = !quoted
        else { *out = *p; out++ }
        p++
    }
    *out = 0
    out++

    while (true)
    {
        while (*p == ' ' || *p == '\t') p++
        if (*p == 0) break
        argv[count] = out
        count++
        quoted = false
        while (*p != 0)
        {
            int slashes = 0
            while (*p == '\\') { slashes++; p++ }
            if (*p == '"')
            {
                for (let i = 0; i < slashes / 2; i++) { *out = '\\'; out++ }
                if (slashes % 2 == 1)            { *out = '"'; out++; p++ }     // escaped quote
                else if (quoted && p[1] == '"')  { *out = '"'; out++; p += 2 }  // "" inside quotes
                else                             { quoted = !quoted; p++ }
                continue
            }
            for (let i = 0; i < slashes; i++) { *out = '\\'; out++ }
            if (*p == 0 || (!quoted && (*p == ' ' || *p == '\t'))) break
            *out = *p
            out++
            p++
        }
        *out = 0
        out++
    }
    argv[count] = null
    __argc = count
    __argv = argv
}

void exit(int code) { __out_sync(); syscall(231, code) }  // exit_group: ends every thread

// nanoseconds since the unix epoch (clock_gettime realtime)
uint now()
{
    int ts[2]
    syscall(228, 0, ts)
    return (uint)ts[0] * 1000000000u + (uint)ts[1]
}

// ---- processes --------------------------------------------------------------

int process_id()
{
    if (__windows()) return __u32(__wincall("GetCurrentProcessId"))
    return syscall(39)                              // getpid
}
void process_exit(int code) { exit(code) }         // flushes output first

// process_spawn("ls", "-l", dir): run a program as a child, returns its pid,
// or a negative error when it can't be started (-2: no such program). a
// name without '/' is searched in $PATH (windows: the system's search
// order). the arguments are strings; the child inherits the environment
// and stdin / stdout / stderr (linux: every open fd).
int process_spawn(const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (const let& v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    __out_sync()                                    // output so far comes before the child's
    if (__windows()) { let child = __win_spawn(argv); free((char *)argv); return child }

    // a failed exec reports its error through a close-on-exec pipe; a
    // successful one closes the pipe unwritten
    int fds = 0                                     // pipe2 writes two 32 bit fds
    let r = syscall(293, &fds, 0x80000)             // pipe2(O_CLOEXEC)
    if (r < 0) { free((char *)argv); return r }
    let rd = fds & 0xffffffff
    let wr = fds >> 32
    char ** envp = __argv + __argc + 1
    int pid = syscall(57)                           // fork
    if (pid != 0)
    {
        close(wr)
        int err = 0
        int n = -4
        while (n == -4) n = syscall(0, rd, &err, 8) // EINTR
        close(rd)
        free((char *)argv)
        if (pid < 0) return pid
        if (n != 8) return pid                      // the program runs
        int status = 0                              // it never started: reap the child
        while (syscall(61, pid, &status, 0, 0) == -4) {}
        return err
    }
    int failed = __exec_search(path, argv, envp)    // only returns on failure
    syscall(1, wr, &failed, 8)
    syscall(231, 127)
    return -1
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

// wait for a child: its exit code, 128 + n when signal n ended it, or
// a negative error (not our child, or already waited for)
int process_wait(int pid)
{
    if (__windows()) return __win_wait(pid)
    int status = 0
    int r = syscall(61, pid, &status, 0, 0)         // wait4
    while (r == -4) r = syscall(61, pid, &status, 0, 0)  // EINTR
    if (r < 0) return r
    if ((status & 127) == 0) return (status >> 8) & 255
    return 128 + (status & 127)
}

// ask a child to stop (SIGTERM); 0 when the signal was sent. windows has no
// signals: the child ends at once, and wait reports 143 (128 + SIGTERM) as
// it would on linux
int process_terminate(int pid)
{
    if (__windows()) return __win_terminate(pid)
    return syscall(62, pid, 15)
}

// ---- processes on windows -------------------------------------------------------
// a child is known by its real pid; the process handle that waiting and
// terminating need is kept here until the child is waited for.

map_t<int, int> __win_children   // pid -> process handle
int __win_children_lock

void __win_children_acquire() { if (__threaded) { while (__atomic_xchg(&__win_children_lock, 1) != 0) {} } }
void __win_children_release() { if (__threaded) __win_children_lock = 0 }

int __win_child_handle(int pid)
{
    __win_children_acquire()
    let h = get(__win_children, pid, 0)
    __win_children_release()
    return h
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

int __win_spawn(char ** argv)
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
    int std_h[3]
    for (let i = 0; i < 3; i++)
    {
        std_h[i] = 0
        let h = __wincall("GetStdHandle", -10 - i)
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
    __win_children_acquire()
    set(__win_children, pid, pi[0])
    __win_children_release()
    return pid
}

int __win_wait(int pid)
{
    let h = __win_child_handle(pid)
    if (h == 0) return -10                          // ECHILD
    __wincall("WaitForSingleObject", h, 0xffffffff) // INFINITE
    int code = 0
    __wincall("GetExitCodeProcess", h, &code)
    __win_children_acquire()
    let mine = remove(__win_children, pid)          // a second waiter finds it gone
    __win_children_release()
    if (mine) __wincall("CloseHandle", h)
    return __u32(code)
}

int __win_terminate(int pid)
{
    let h = __win_child_handle(pid)
    if (h == 0) return -3                           // ESRCH
    if (__u32(__wincall("TerminateProcess", h, 143)) != 0) return 0
    let err = __win_last_error()
    if (__u32(__wincall("WaitForSingleObject", h, 0)) == 0) return 0 // it had ended already (kill succeeds then too)
    return err
}

// utf-8 -> a fresh zero terminated utf-16 string (free it); null if s is too long
char * __win_wide(const char * s)
{
    let n = __i32(__wincall("MultiByteToWideChar", 65001, 0, s, -1, 0, 0)) // units, with the 0
    if (n <= 0) return null
    let w = alloc(2 * n)
    __wincall("MultiByteToWideChar", 65001, 0, s, -1, w, n)
    return w
}

// `units` utf-16 units (-1: up to the 0) -> a fresh utf-8 string
char * __win_utf8(const char * w, int units)
{
    let n = __i32(__wincall("WideCharToMultiByte", 65001, 0, w, units, 0, 0, 0, 0))
    if (n < 0) n = 0
    let s = alloc(n + 1)                            // zeroed: terminated either way
    if (n > 0) __wincall("WideCharToMultiByte", 65001, 0, w, units, s, n, 0, 0)
    return s
}

// ---- files and directories --------------------------------------------------

// the directory for temporary files as a fresh string, without a trailing
// separator: $TMPDIR (or /tmp) on linux, GetTempPathW on windows
char * temp_dir()
{
    char * dir = null
    if (__windows())
    {
        char w[2048]
        let n = __u32(__wincall("GetTempPathW", 1024, w))   // units, ending in '\'
        dir = n > 0 && n < 1024 ? __win_utf8(w, n) : to_str(".")
    }
    else
    {
        for (let e = __argv + __argc + 1; *e; e++)
            if (starts_with(*e, "TMPDIR=") && (*e)[7] != 0) dir = to_str(*e + 7)
        if (!dir) dir = to_str("/tmp")
    }
    let n = len(dir)
    if (n > 1 && (dir[n - 1] == '/' || dir[n - 1] == '\\')) dir[n - 1] = 0
    return dir
}

// ---- raw io -----------------------------------------------------------------

// buffered stdout (see print) is flushed first, so output stays in order
int write(int fd, const char * buf, int n)
{
    if (__out_len > 0 && (fd == 1 || fd == 2)) __out_sync()
    int r = 0
    if (__windows() && __win_socket_hook != null && __win_socket_hook(1, fd, (char *)buf, n, &r)) return r
    return syscall(1, fd, buf, n)
}
int read(int fd, char * buf, int n)
{
    int r = 0
    if (__windows() && __win_socket_hook != null && __win_socket_hook(0, fd, buf, n, &r)) return r
    return syscall(0, fd, buf, n)
}
int open(const char * path, int flags, int mode)
{
    if (__windows()) return __win_open(path, flags)  // no unix permissions: mode is unused
    return syscall(2, path, flags, mode)
}
int open(const char * path) => open(path, 0, 0)  // O_RDONLY
int close(int fd)
{
    int r = 0
    if (__windows() && __win_socket_hook != null && __win_socket_hook(2, fd, null, 0, &r)) return r
    return syscall(3, fd)
}

// windows sockets are not file handles: reading, writing and closing one
// take ws2_32's recv / send / closesocket. lib/net.cp installs this hook
// with its first socket (a program without sockets never loads ws2_32):
// hook(op, fd, buf, n, &result) handles fd and returns true when fd is one
// of its sockets. op: 0 read, 1 write, 2 close. (null on linux.)
fn(int, int, char *, int, int *) -> bool __win_socket_hook

// fopen style: open("log.txt", "a"). modes "r" "w" "a" "r+" "w+" "a+"; files
// are created rw-r--r--. returns the fd, or a negative error (-2: not found).
int open(const char * path, const char * mode)
{
    int flags = -1
    if (str_eq(mode, "r"))       flags = 0
    else if (str_eq(mode, "w"))  flags = 577     // O_WRONLY | O_CREAT | O_TRUNC
    else if (str_eq(mode, "a"))  flags = 1089    // O_WRONLY | O_CREAT | O_APPEND
    else if (str_eq(mode, "r+")) flags = 2
    else if (str_eq(mode, "w+")) flags = 578
    else if (str_eq(mode, "a+")) flags = 1090
    if (flags < 0) return -22                    // EINVAL: unknown mode
    return open(path, flags, 420)                // 0644
}

// handy open() flag values (o_creat | o_wronly | o_trunc = 577)
define O_RDONLY 0
define O_WRONLY 1
define O_RDWR   2
define O_CREAT  64
define O_EXCL   128
define O_TRUNC  512
define O_APPEND 1024

// open() on windows: the linux flags as CreateFileW's access and disposition.
// the path is utf-8; files are shared for read, write and delete, as on linux.
int __win_open(const char * path, int flags)
{
    let acc = flags & 3
    int access = 0
    if (acc != O_WRONLY) access = 0x80000000                // GENERIC_READ
    if (acc != O_RDONLY)
    {
        if ((flags & O_APPEND) != 0) access |= 0x120114     // GENERIC_WRITE without FILE_WRITE_DATA:
        else access |= 0x40000000                           //   every write goes to the end
    }
    int disposition = 3                                     // OPEN_EXISTING
    if ((flags & O_CREAT) != 0)
    {
        if ((flags & O_EXCL) != 0)       disposition = 1    // CREATE_NEW
        else if ((flags & O_TRUNC) != 0) disposition = 2    // CREATE_ALWAYS
        else                             disposition = 4    // OPEN_ALWAYS
    }
    else if ((flags & O_TRUNC) != 0) disposition = 5        // TRUNCATE_EXISTING

    let wpath = __win_wide(path)
    if (wpath == null) return -22
    let h = __wincall("CreateFileW", wpath, access, 7, 0, disposition, 0x80, 0) // share all, normal file
    free(wpath)
    if (h == -1) return __win_last_error()                  // INVALID_HANDLE_VALUE
    return h
}

// ---- memory -------------------------------------------------------------------
// alloc(n) hands out zeroed memory and free(p) takes it back (calloc / free).
// blocks up to 4 KiB come in 16 size classes, carved from 64 KiB spans that
// each hold one class; the span header - found by rounding an address down
// to 64 KiB - says which, so blocks carry no header of their own. bigger
// blocks get a mapping of their own with the same kind of header in front.
// once a second thread exists (spawn sets __threaded) a spin lock guards it.

define __SPAN       65536
define __SPAN_MAGIC 0x5350414e00000000

int    __class_size[16] = {16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048, 3072, 4096}
char * __free_list[16]
char * __span_at[16]
char * __span_end[16]
char * __chunk_at
char * __chunk_end
int    __heap_lock
bool   __threaded

char * alloc_pages(int n)
{
    if (__windows()) return (char *)__wincall("VirtualAlloc", 0, n, 0x3000, 4) // MEM_COMMIT|MEM_RESERVE, PAGE_READWRITE
    // mmap(0, n, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)
    return (char *) syscall(9, 0, n, 3, 0x22, -1, 0)
}

// give back a whole alloc_pages block (p is what it returned, n its size)
void free_pages(char * p, int n)
{
    if (__windows()) __wincall("VirtualFree", p, 0, 0x8000)  // MEM_RELEASE: the whole reservation
    else syscall(11, p, n)                                    // munmap
}

void __heap_acquire() { if (__threaded) { while (__atomic_xchg(&__heap_lock, 1) != 0) {} } }
void __heap_release() { if (__threaded) __heap_lock = 0 }

// zero n bytes: n a multiple of 8, p 8 byte aligned
void __zero8(char * p, int n)
{
    if (n >= 64) { __memset(p, 0, n); return }
    let w = (int *)p
    for (let i = 0; i < n / 8; i++) w[i] = 0
}

void __new_span(int c)
{
    if (__chunk_at == null || __chunk_at + __SPAN > __chunk_end)
    {
        let size = 64 * __SPAN
        let raw = alloc_pages(size + __SPAN)
        __chunk_at  = (char *)(((int)raw + __SPAN - 1) & -__SPAN)
        __chunk_end = __chunk_at + size
    }
    let span = __chunk_at
    __chunk_at = __chunk_at + __SPAN
    *(int *)span = __SPAN_MAGIC | (c + 1)
    __span_at[c]  = span + 16
    __span_end[c] = span + __SPAN
}

// big blocks: header words [magic, raw mapping, mapping size, bytes used].
// "used" is the most the block was ever sized to (alloc / realloc): past it
// the memory is still zero. freed mappings wait in a small cache, so a loop
// allocating and freeing big arrays reuses one instead of mmap + munmap each
// time; reuse zeroes only the used part.
char * __big_cache[8]

char * __alloc_big(int n)
{
    __heap_acquire()
    for (let i = 0; i < 8; i++)
    {
        let b = __big_cache[i]
        if (b == null) continue
        let h = (int *)b
        let cap = h[1] + h[2] - (int)b - 32
        if (cap >= n && cap <= 4 * n + 2 * __SPAN)
        {
            __big_cache[i] = null
            __heap_release()
            if (h[3] > 0) memset(b + 32, 0, h[3])
            h[3] = n
            return b + 32
        }
    }
    __heap_release()
    let total = (n + 32 + 2 * __SPAN + 4095) & -4096
    let raw = alloc_pages(total)
    let base = (char *)(((int)raw + __SPAN - 1) & -__SPAN)
    let h = (int *)base
    h[0] = __SPAN_MAGIC
    h[1] = (int)raw
    h[2] = total
    h[3] = n
    return base + 32
}

char * alloc(int n)
{
    if (n > 4096) return __alloc_big(n)
    let c = 0
    if (n > 16) c = (n - 1) >> 4    // 16, 32, 48, 64: straight from the size
    if (c > 3)                      // then 96, 128, 192, ...
    {
        c = 4
        while (__class_size[c] < n) c++
    }
    let size = __class_size[c]
    __heap_acquire()
    let p = __free_list[c]
    if (p != null)
    {
        __free_list[c] = *(char **)p
        __heap_release()
        __zero8(p, size)            // reused blocks come back zeroed, like fresh ones
        return p
    }
    if (__span_at[c] == null || __span_at[c] + size > __span_end[c]) __new_span(c)
    p = __span_at[c]
    __span_at[c] = p + size
    __heap_release()
    return p
}

// give back a block alloc returned (null is fine). anything else is a bug
// and stops the program, rather than quietly corrupting the heap.
void free(char * p)
{
    if (p == null) return
    let span = (char *)((int)p & -__SPAN)
    let tag = *(int *)span
    if ((tag & -65536) != __SPAN_MAGIC) __panic("free: not a block from alloc")
    let c = (tag & 65535) - 1
    if (c < 0)
    {
        if (p != span + 32) __panic("free: not a block from alloc")
        let h = (int *)span
        if (h[2] <= 16 << 20)       // keep it for the next big alloc
        {
            __heap_acquire()
            for (let i = 0; i < 8; i++)
                if (__big_cache[i] == null)
                {
                    __big_cache[i] = span
                    __heap_release()
                    return
                }
            __heap_release()
        }
        free_pages((char *)h[1], h[2])
        return
    }
    if (c >= 16 || (p - span - 16) % __class_size[c] != 0) __panic("free: not a block from alloc")
    __heap_acquire()
    *(char **)p = __free_list[c]
    __free_list[c] = p
    __heap_release()
}

// the usable size of a block from alloc (at least what was asked for)
int __block_size(char * p)
{
    let span = (char *)((int)p & -__SPAN)
    let tag = *(int *)span
    if ((tag & -65536) != __SPAN_MAGIC) __panic("realloc: not a block from alloc")
    let c = (tag & 65535) - 1
    if (c < 0)
    {
        let h = (int *)span
        return h[1] + h[2] - (int)p     // to the end of its own mapping
    }
    return __class_size[c]
}

// resize a block from alloc, keeping its contents (null: a fresh block).
// like alloc, the bytes past the old contents read as zero.
char * realloc(char * p, int n)
{
    if (p == null) return alloc(n)
    let have = __block_size(p)
    if (n <= have)
    {
        let h = (int *)((int)p & -__SPAN)
        let big = (h[0] & 65535) == 0
        let dirty = big ? h[3] : have   // a big block is zero past its used part
        if (n >= 0 && n < dirty) memset(p + n, 0, dirty - n)
        if (big && n > h[3]) h[3] = n
        return p
    }
    let q = alloc(n)
    memcpy(q, p, have)
    free(p)
    return q
}

// small copies inline, big ones with rep movsb / rep stosb
void memcpy(char * dst, const char * src, int n)
{
    if (n >= 64) { __memcpy(dst, src, n); return }
    let i = 0
    while (i + 8 <= n) { *(int *)(dst + i) = *(int *)(src + i); i += 8 }
    while (i < n) { dst[i] = src[i]; i++ }
}

void memset(char * p, int value, int n)
{
    if (n >= 64) { __memset(p, value, n); return }
    for (let i = 0; i < n; i++) p[i] = (char)value
}

// do n bytes at a and b match? (backs == / != on bytes<N>)
bool __mem_eq(const char * a, const char * b, int n)
{
    let i = 0
    while (i + 8 <= n) { if (*(int *)(a + i) != *(int *)(b + i)) return false; i += 8 }
    while (i < n) { if (a[i] != b[i]) return false; i++ }
    return true
}

bool mem_eq(const char * a, const char * b, int n) => __mem_eq(a, b, n)

// zeroed heap memory; free() it (or `defer free(p)`)
char * allocate(int n) => alloc(n)

// ---- strings ------------------------------------------------------------------

int len(const char * s)
{
    let n = 0
    while (s[n] != '\0') n++
    return n
}

bool str_eq(const char * a, const char * b)
{
    let i = 0
    while (a[i] != '\0' && b[i] != '\0')
    {
        if (a[i] != b[i]) return false
        i++
    }
    return a[i] == b[i]
}

char * concat(const char * a, const char * b)
{
    let la = len(a), lb = len(b)
    let out = alloc(la + lb + 1)
    memcpy(out, a, la)
    memcpy(out + la, b, lb)
    out[la + lb] = '\0'
    return out
}

char * substr(const char * s, int start, int count)
{
    let out = alloc(count + 1)
    memcpy(out, s + start, count)
    out[count] = '\0'
    return out
}

bool starts_with(const char * s, const char * prefix)
{
    let i = 0
    while (prefix[i] != '\0')
    {
        if (s[i] != prefix[i]) return false
        i++
    }
    return true
}

int index_of(const char * s, char c)
{
    for (let i = 0; s[i] != '\0'; i++)
        if (s[i] == c) return i
    return -1
}

int parse_int(const char * s)
{
    let i = 0, sign = 1, v = 0
    if (s[0] == '-') { sign = -1; i = 1 }
    while (s[i] >= '0' && s[i] <= '9')
    {
        v = v * 10 + (s[i] - '0')
        i++
    }
    return v * sign
}

// ---- string builder: what f-strings compile to ------------------------------------
// appends go to a small buffer inside the builder (in the caller's frame) and
// move to the heap only when that fills up; __sb_finish allocates the exact
// result once. every routine that turns a value into text lives here.

struct __sb_t { char * buf; int len; int cap; char small[80] }

void __sb_grow(__sb_t & b, int need)
{
    if (b.cap == 0)
    {
        b.buf = b.small
        b.cap = 80
        if (need <= 80) return
    }
    let cap = b.cap * 2
    if (cap < need) cap = need
    let nb = alloc(cap)
    memcpy(nb, b.buf, b.len)
    if (b.buf != b.small) free(b.buf)
    b.buf = nb
    b.cap = cap
}

void __sb_put(__sb_t & b, const char * s, int n)
{
    if (b.len + n + 1 > b.cap) __sb_grow(b, b.len + n + 1)
    memcpy(b.buf + b.len, s, n)
    b.len += n
}

void __sb_char(__sb_t & b, char c)
{
    if (b.len + 2 > b.cap) __sb_grow(b, b.len + 2)
    b.buf[b.len] = c
    b.len++
}

void __sb_drop(__sb_t & b) { if (b.cap > 0 && b.buf != b.small) free(b.buf) }

// an f-string handed straight to a function that only reads it: the text
// stays in the builder (on the stack while it fits in `small`), and the
// compiler calls __sb_drop once the call returns. nothing to free.
char * __sb_view(__sb_t & b)
{
    if (b.len + 1 > b.cap) __sb_grow(b, b.len + 1)
    b.buf[b.len] = '\0'
    return b.buf
}

char * __sb_finish(__sb_t & b)
{
    let out = alloc(b.len + 1)      // zeroed: the terminator is already there
    if (b.len > 0) memcpy(out, b.buf, b.len)
    __sb_drop(b)
    return out
}

void __sb_add(__sb_t & b, const char * s) { __sb_put(b, s, len(s)) }
void __sb_add(__sb_t & b, char c)   { __sb_char(b, c) }
void __sb_add(__sb_t & b, byte v)   { __sb_add(b, (int)v) }   // a number, not a character

void __sb_add(__sb_t & b, bool v)
{
    if (v) { __sb_put(b, "true", 4) }
    else   { __sb_put(b, "false", 5) }
}

void __sb_add(__sb_t & b, uint v)
{
    char digits[24]
    let n = 0
    if (v == 0u) { digits[0] = '0'; n = 1 }
    while (v > 0u)
    {
        digits[n] = (char)('0' + v % 10u)
        v = v / 10u
        n++
    }
    if (b.len + n + 1 > b.cap) __sb_grow(b, b.len + n + 1)
    while (n > 0)
    {
        n--
        b.buf[b.len] = digits[n]
        b.len++
    }
}

void __sb_add(__sb_t & b, int v)
{
    if (v < 0)
    {
        __sb_char(b, '-')
        __sb_add(b, (uint)(-v))
    }
    else __sb_add(b, (uint)v)
}

// the integer value of a float of at least 2^63, exactly (a little bignum:
// the 53 bit mantissa shifted left by the exponent, then 9 digits at a time)
void __sb_bigfloat(__sb_t & b, float f)
{
    float tmp = f
    let bits = *(uint *)&tmp
    let e = (int)((bits >> 52u) & 2047u) - 1075
    uint limb[40]                   // little endian, 32 bits each
    let n = 2
    limb[0] = bits & 4294967295u
    limb[1] = ((bits >> 32u) & 1048575u) | 1048576u   // + the implicit 1 bit
    for (let k = 0; k < e; k++)
    {
        let carry = 0u
        for (let i = 0; i < n; i++)
        {
            let v = (limb[i] << 1u) | carry
            limb[i] = v & 4294967295u
            carry = v >> 32u
        }
        if (carry != 0u) { limb[n] = carry; n++ }
    }
    char digits[320]
    let nd = 0
    while (n > 0)
    {
        let rem = 0u
        for (let i = n - 1; i >= 0; i--)
        {
            let cur = (rem << 32u) | limb[i]
            limb[i] = cur / 1000000000u
            rem = cur % 1000000000u
        }
        while (n > 0 && limb[n - 1] == 0u) n--
        for (let k = 0; k < 9; k++)  // a full 9 digits, except the leading group
        {
            digits[nd] = (char)('0' + rem % 10u)
            rem = rem / 10u
            nd++
            if (n == 0 && rem == 0u) break
        }
    }
    while (nd > 0) { nd--; __sb_char(b, digits[nd]) }
}

// a float with prec decimal places
void __sb_float(__sb_t & b, float f, int prec)
{
    if (f != f) { __sb_put(b, "nan", 3); return }
    let neg = f < 0.0
    if (neg) f = -f
    if (f >= 9223372036854775808.0)  // beyond int: inf, or an integer valued float
    {
        if (neg) __sb_char(b, '-')
        if (f > 1.7976931348623157e308) { __sb_put(b, "inf", 3); return }
        __sb_bigfloat(b, f)
        if (prec > 0) __sb_char(b, '.')
        for (let z = 0; z < prec; z++) __sb_char(b, '0')
        return
    }

    let scale = 1
    for (let i = 0; i < prec; i++) scale *= 10

    let whole = (int)f
    let scaled = (int)((f - (float)whole) * (float)scale + 0.5)
    if (scaled >= scale) { whole++; scaled = scaled - scale }

    if (neg) __sb_char(b, '-')
    __sb_add(b, whole)
    if (prec > 0)
    {
        __sb_char(b, '.')
        char digits[24]             // the fraction, zero padded to prec digits
        let n = 0
        let fr = (uint)scaled
        if (fr == 0u) { digits[0] = '0'; n = 1 }
        while (fr > 0u)
        {
            digits[n] = (char)('0' + fr % 10u)
            fr = fr / 10u
            n++
        }
        for (let z = n; z < prec; z++) __sb_char(b, '0')
        while (n > 0) { n--; __sb_char(b, digits[n]) }
    }
}

void __sb_add(__sb_t & b, float f) { __sb_float(b, f, 6) }

// ---- format specs: {x:spec} in f-strings, and format() ----------------------
//   {x:8}  width 8, right aligned      {x:-8}   left aligned
//   {x:08} zero padded                 {x:8.2}  width 8, 2 decimals (floats)
//   {s:.5} strings: truncate to 5

int, int, bool, bool __parse_spec(const char * spec)   // width, precision, left, zero
{
    let i = 0
    let left = false, zero = false
    if (spec[i] == '-') { left = true; i++ }
    if (spec[i] == '0') { zero = true; i++ }
    let width = 0
    while (spec[i] >= '0' && spec[i] <= '9') { width = width * 10 + (spec[i] - '0'); i++ }
    let prec = -1
    if (spec[i] == '.')
    {
        i++
        prec = 0
        while (spec[i] >= '0' && spec[i] <= '9') { prec = prec * 10 + (spec[i] - '0'); i++ }
    }
    return width, prec, left, zero
}

// append the l bytes at s, padded out to width
void __sb_pad(__sb_t & b, const char * s, int l, int width, bool left, bool zero)
{
    if (l >= width) { __sb_put(b, s, l); return }
    if (left)
    {
        __sb_put(b, s, l)
        for (let i = l; i < width; i++) __sb_char(b, ' ')
        return
    }
    if (zero && l > 0 && s[0] == '-') // keep the sign in front of the zeros
    {
        __sb_char(b, '-')
        for (let i = 1; i <= width - l; i++) __sb_char(b, '0')
        __sb_put(b, s + 1, l - 1)
        return
    }
    let fill = zero ? '0' : ' '
    for (let i = 0; i < width - l; i++) __sb_char(b, fill)
    __sb_put(b, s, l)
}

void __sb_fmt(__sb_t & b, const char * s, const char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    let l = len(s)
    if (prec >= 0 && prec < l) l = prec
    __sb_pad(b, s, l, width, left, false)
}

void __sb_fmt(__sb_t & b, int v, const char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    __sb_t t = {0}
    __sb_add(t, v)
    __sb_pad(b, t.buf, t.len, width, left, zero)
    __sb_drop(t)
}

void __sb_fmt(__sb_t & b, uint v, const char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    __sb_t t = {0}
    __sb_add(t, v)
    __sb_pad(b, t.buf, t.len, width, left, zero)
    __sb_drop(t)
}

void __sb_fmt(__sb_t & b, float v, const char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    __sb_t t = {0}
    __sb_float(t, v, prec < 0 ? 6 : prec)
    __sb_pad(b, t.buf, t.len, width, left, zero)
    __sb_drop(t)
}

void __sb_fmt(__sb_t & b, bool v, const char * spec)
{
    if (v) { __sb_fmt(b, "true", spec) }
    else   { __sb_fmt(b, "false", spec) }
}

void __sb_fmt(__sb_t & b, byte v, const char * spec) { __sb_fmt(b, (int)v, spec) }
void __sb_fmt(__sb_t & b, char c, const char * spec)
{
    char s[2]
    s[0] = c
    __sb_fmt(b, s, spec)
}

// ---- to_str / format / hex: every one returns a fresh string, which the
// caller may free ---------------------------------------------------------------

char * to_str(const char * s)
{
    let n = len(s)
    let out = alloc(n + 1)
    memcpy(out, s, n)
    return out
}

char * to_str(uint v)  { __sb_t b = {0}; __sb_add(b, v); return __sb_finish(b) }
char * to_str(int v)   { __sb_t b = {0}; __sb_add(b, v); return __sb_finish(b) }
char * to_str(bool v)  { __sb_t b = {0}; __sb_add(b, v); return __sb_finish(b) }
char * to_str(char c)  { __sb_t b = {0}; __sb_add(b, c); return __sb_finish(b) }
char * to_str(byte v)  { __sb_t b = {0}; __sb_add(b, v); return __sb_finish(b) }
char * to_str(float f) { __sb_t b = {0}; __sb_add(b, f); return __sb_finish(b) }

char * __ftoa(float f, int prec) { __sb_t b = {0}; __sb_float(b, f, prec); return __sb_finish(b) }

char * hex(uint v)
{
    let digits = "0123456789abcdef"
    char buf[20]
    let n = 0
    if (v == 0u) { buf[0] = '0'; n = 1 }
    while (v > 0u)
    {
        buf[n] = digits[(int)(v & 15u)]
        v = v >> 4
        n++
    }
    __sb_t b = {0}
    __sb_put(b, "0x", 2)
    while (n > 0) { n--; __sb_char(b, buf[n]) }
    return __sb_finish(b)
}

char * format(int v, const char * spec)    { __sb_t b = {0}; __sb_fmt(b, v, spec); return __sb_finish(b) }
char * format(uint v, const char * spec)   { __sb_t b = {0}; __sb_fmt(b, v, spec); return __sb_finish(b) }
char * format(float v, const char * spec)  { __sb_t b = {0}; __sb_fmt(b, v, spec); return __sb_finish(b) }
char * format(const char * s, const char * spec) { __sb_t b = {0}; __sb_fmt(b, s, spec); return __sb_finish(b) }
char * format(bool v, const char * spec)   { __sb_t b = {0}; __sb_fmt(b, v, spec); return __sb_finish(b) }
char * format(char c, const char * spec)   { __sb_t b = {0}; __sb_fmt(b, c, spec); return __sb_finish(b) }
char * format(byte v, const char * spec)   { __sb_t b = {0}; __sb_fmt(b, v, spec); return __sb_finish(b) }

// ---- print --------------------------------------------------------------------
// when stdout is a file or a pipe, print collects output in a 4 KiB buffer
// and writes it a buffer at a time (the same as C's stdio); on a terminal
// every line goes out at once. the buffer is flushed when it fills, before
// anything goes to stderr or through write(), at exit() and when main
// returns, and by the crash handler - so output is never lost or reordered.

char   __out_buf[4096]
int    __out_len
bool   __out_buffered       // set by __runtime_init when stdout is not a terminal
int    __out_lock

void __out_acquire() { if (__threaded) { while (__atomic_xchg(&__out_lock, 1) != 0) {} } }
void __out_release() { if (__threaded) __out_lock = 0 }

void __out_raw(const char * s, int n)     // all of it, past short writes
{
    while (n > 0)
    {
        let k = syscall(1, 1, s, n)
        if (k == -4) continue       // EINTR
        if (k <= 0) return
        s = s + k
        n -= k
    }
}

void __out_flush() { __out_raw(__out_buf, __out_len); __out_len = 0 }
void __out_sync()  { if (__out_len > 0) { __out_acquire(); __out_flush(); __out_release() } }

void __out_put(const char * s, int n)
{
    __out_acquire()
    if (__out_len + n > 4096) __out_flush()
    if (n > 4096) __out_raw(s, n)
    else
    {
        memcpy(__out_buf + __out_len, s, n)
        __out_len += n
    }
    __out_release()
}

void putstr(const char * s)
{
    if (__out_buffered) __out_put(s, len(s))
    else write(1, s, len(s))
}

// the line goes out in one piece
void __sb_line(__sb_t & b, int fd)
{
    __sb_char(b, '\n')
    if (fd == 1 && __out_buffered) __out_put(b.buf, b.len)
    else write(fd, b.buf, b.len)
    __sb_drop(b)
}

void print(const char * s)  { __sb_t b = {0}; __sb_add(b, s); __sb_line(b, 1) }
void print(int v)     { __sb_t b = {0}; __sb_add(b, v); __sb_line(b, 1) }
void print(uint v)    { __sb_t b = {0}; __sb_add(b, v); __sb_line(b, 1) }
void print(float v)   { __sb_t b = {0}; __sb_add(b, v); __sb_line(b, 1) }
void print(bool v)    { __sb_t b = {0}; __sb_add(b, v); __sb_line(b, 1) }
void print(char c)    { __sb_t b = {0}; __sb_add(b, c); __sb_line(b, 1) }
void print(byte v)    { __sb_t b = {0}; __sb_add(b, v); __sb_line(b, 1) }

void eprint(const char * s) { __sb_t b = {0}; __sb_add(b, s); __sb_line(b, 2) }

// print(a, b, c): python style. each value formatted like an f-string hole
// ({v}: to_str for your own types), separated by spaces, then a newline.
// print() alone prints an empty line.
void print(...args)
{
    __sb_t b = {0}
    bool first = true
    for (let& v in args) { if (!first) __sb_char(b, ' '); first = false; __sb_hole(b, v) }
    __sb_line(b, 1)
}

// print<2>("oops", code): the same, to file descriptor fd
void print<int fd>(...args)
{
    __sb_t b = {0}
    bool first = true
    for (let& v in args) { if (!first) __sb_char(b, ' '); first = false; __sb_hole(b, v) }
    __sb_line(b, fd)
}

// raw output, no newline, no formatting: write(s) / write(buf, n) to stdout,
// write<fd>(...) anywhere (write(fd, buf, n) is the raw syscall form)
int write(const char * buf, int n)        { if (__out_buffered) { __out_put(buf, n); return n } return write(1, buf, n) }
int write(const char * s)                 => write(s, len(s))
int write<int fd>(const char * buf, int n) => fd == 1 ? write(buf, n) : write(fd, buf, n)
int write<int fd>(const char * s)          => fd == 1 ? write(s, len(s)) : write(fd, s, len(s))

// push buffered stdout out now (it also happens at exit and before stderr output)
void flush() { __out_sync() }

// ---- generic helpers ------------------------------------------------------------

// min / max are built into the compiler for numbers: min(a, b, c, ...) with
// any mix of int / uint / float / char. other types declare their own.
template<T> T clamp(T v, T lo, T hi) => v < lo ? lo : (v > hi ? hi : v)
template<T> void swap(T & a, T & b) { T t = a; a = b; b = t }

int abs(int v)     => v < 0 ? -v : v
float abs(float v) => v < 0.0 ? -v : v

float sqrt(float x) => x <= 0.0 ? 0.0 : __sqrt(x)   // one sqrtsd, correctly rounded

float pow(float base, int e)  // by squaring: log2(e) multiplications
{
    let r = 1.0
    let neg = e < 0
    if (neg) e = -e
    while (e > 0)
    {
        if (e & 1) r = r * base
        base = base * base
        e = e >> 1
    }
    return neg ? 1.0 / r : r
}

void assert(bool cond, const char * msg)
{
    if (!cond)
    {
        eprint(concat("assertion failed: ", msg))
        exit(1)
    }
}

// ---- math ----------------------------------------------------------------------
// written here over + - * / and sqrtsd; accurate to about 1 ulp on the usual
// ranges (sin / cos lose precision past |x| ~ 1e6, like most fast libms).

define PI 3.141592653589793

int   __fbits(float f) => *(int *)&f        // a float's bits as an int
float __bitsf(int b)   => *(float *)&b
bool  is_nan(float x) => x != x
bool  is_inf(float x) => x == x && x - x != x - x
float __inf() { float z = 0.0; return 1.0 / z }
float __nan() { float z = 0.0; return z / z }

float floor(float x)
{
    if (!(abs(x) < 4503599627370496.0)) return x   // 2^52 and up, inf, nan: already whole
    let t = (float)(int)x
    return t > x ? t - 1.0 : t
}
float ceil(float x)  => -floor(-x)
float trunc(float x) => x < 0.0 ? ceil(x) : floor(x)
float round(float x) => x < 0.0 ? -floor(0.5 - x) : floor(x + 0.5)   // halves away from zero
float fmod(float a, float b) => a - b * trunc(a / b)

float __scale2(float x, int k)   // x * 2^k
{
    while (k > 1023)  { x = x * 8.98846567431158e307; k -= 1023 }
    while (k < -1022) { x = x * 2.2250738585072014e-308; k += 1022 }
    return x * __bitsf((k + 1023) << 52)
}

float exp(float x)
{
    if (x != x) return x
    if (x > 709.782712893384) return __inf()
    if (x < -745.1332191019411) return 0.0
    let k = (int)floor(x * 1.4426950408889634 + 0.5)
    let fk = (float)k
    let r = x - fk * 0.6931471803691238 - fk * 1.9082149292705877e-10   // |r| <= ln2 / 2
    let p = 1.0 + r * (1.0 + r * (0.5 + r * (1.0 / 6.0 + r * (1.0 / 24.0 + r * (1.0 / 120.0
          + r * (1.0 / 720.0 + r * (1.0 / 5040.0 + r * (1.0 / 40320.0 + r * (1.0 / 362880.0
          + r * (1.0 / 3628800.0 + r * (1.0 / 39916800.0 + r * (1.0 / 479001600.0))))))))))))
    return __scale2(p, k)
}

float log(float x)   // natural log
{
    if (x != x || x < 0.0) return __nan()
    if (x == 0.0) return -__inf()
    if (is_inf(x)) return x
    let adj = 0
    if (x < 2.2250738585072014e-308) { x = x * 18014398509481984.0; adj = 54 }   // subnormal
    let b = __fbits(x)
    let e = ((b >> 52) & 2047) - 1023 - adj
    let m = __bitsf((b & 4503599627370495) | (1023 << 52))   // [1, 2)
    if (m > 1.4142135623730951) { m = m * 0.5; e++ }
    let f = (m - 1.0) / (m + 1.0)
    let s = f * f
    let t = s * (1.0 / 3.0 + s * (1.0 / 5.0 + s * (1.0 / 7.0 + s * (1.0 / 9.0 + s * (1.0 / 11.0
          + s * (1.0 / 13.0 + s * (1.0 / 15.0 + s * (1.0 / 17.0 + s * (1.0 / 19.0)))))))))
    return (float)e * 0.6931471805599453 + 2.0 * f * (1.0 + t)
}
float log2(float x)  => log(x) * 1.4426950408889634
float log10(float x) => log(x) * 0.4342944819032518

float pow(float x, float y)
{
    if (abs(y) < 9007199254740992.0 && (float)(int)y == y) return pow(x, (int)y)
    if (x < 0.0) return __nan()
    if (x == 0.0) return y > 0.0 ? 0.0 : __inf()
    return exp(y * log(x))
}

// |r| <= pi/4
float __sin_k(float r)
{
    let s = r * r
    return r + r * s * (-1.0 / 6.0 + s * (1.0 / 120.0 + s * (-1.0 / 5040.0 + s * (1.0 / 362880.0
         + s * (-1.0 / 39916800.0 + s * (1.0 / 6227020800.0 + s * (-1.0 / 1307674368000.0)))))))
}
float __cos_k(float r)
{
    let s = r * r
    return 1.0 + s * (-0.5 + s * (1.0 / 24.0 + s * (-1.0 / 720.0 + s * (1.0 / 40320.0
         + s * (-1.0 / 3628800.0 + s * (1.0 / 479001600.0 + s * (-1.0 / 87178291200.0
         + s * (1.0 / 20922789888000.0))))))))
}
// x = k pi/2 + r: returns r, and k's quadrant (0..3) in q
float __reduce(float x, int & q)
{
    let k = (int)floor(x * 0.6366197723675814 + 0.5)
    let fk = (float)k
    q = k & 3
    return ((x - fk * 1.5707963267341256) - fk * 6.077100506303966e-11) - fk * 2.0222662487111665e-21
}
float sin(float x)
{
    if (!(abs(x) < 1e15)) return __nan()
    int q
    let r = __reduce(x, q)
    if (q == 0) return __sin_k(r)
    if (q == 1) return __cos_k(r)
    if (q == 2) return -__sin_k(r)
    return -__cos_k(r)
}
float cos(float x)
{
    if (!(abs(x) < 1e15)) return __nan()
    int q
    let r = __reduce(x, q)
    if (q == 0) return __cos_k(r)
    if (q == 1) return -__sin_k(r)
    if (q == 2) return -__cos_k(r)
    return __sin_k(r)
}
float tan(float x) => sin(x) / cos(x)

float atan(float x)
{
    if (x != x) return x
    let neg = x < 0.0
    if (neg) x = -x
    let big = x > 1.0
    if (big) x = 1.0 / x
    x = x / (1.0 + sqrt(1.0 + x * x))   // atan(x) = 2 atan(x / (1 + sqrt(1 + x^2))), twice:
    x = x / (1.0 + sqrt(1.0 + x * x))   // |x| <= tan(pi/16)
    let s = x * x
    let r = 4.0 * x * (1.0 + s * (-1.0 / 3.0 + s * (1.0 / 5.0 + s * (-1.0 / 7.0 + s * (1.0 / 9.0
          + s * (-1.0 / 11.0 + s * (1.0 / 13.0 + s * (-1.0 / 15.0 + s * (1.0 / 17.0
          + s * (-1.0 / 19.0 + s * (1.0 / 21.0 + s * (-1.0 / 23.0))))))))))))
    if (big) r = 1.5707963267948966 - r
    return neg ? -r : r
}
float atan2(float y, float x)
{
    if (x != x || y != y) return __nan()
    if (x > 0.0) return atan(y / x)
    if (x < 0.0) return y < 0.0 ? atan(y / x) - PI : atan(y / x) + PI
    if (y > 0.0) return PI / 2.0
    if (y < 0.0) return -PI / 2.0
    return 0.0
}
float asin(float x) => abs(x) > 1.0 ? __nan() : atan2(x, sqrt(1.0 - x * x))
float acos(float x) => abs(x) > 1.0 ? __nan() : atan2(sqrt(1.0 - x * x), x)

// ---- time ----------------------------------------------------------------------

void sleep_ms(int ms)
{
    int ts[2]
    ts[0] = ms / 1000
    ts[1] = (ms % 1000) * 1000000
    syscall(35, ts, 0)          // nanosleep
}

int time_ms()
{
    int ts[2]
    syscall(228, 1, ts)         // clock_gettime(CLOCK_MONOTONIC)
    return ts[0] * 1000 + ts[1] / 1000000
}

// ---- (pseudo) random ------------------------------------------------------------

uint __rand_state

uint rand()
{
    if (__rand_state == 0u) __rand_state = (uint)time_ms() * 2654435761u + 1u
    let x = __rand_state       // xorshift64
    x = x ^ (x << 13)
    x = x ^ (x >> 7)
    x = x ^ (x << 17)
    __rand_state = x
    return x
}

int rand_range(int lo, int hi) => lo + (int)(rand() % (uint)(hi - lo))

// ---- files -----------------------------------------------------------------------

// whole file as a string (null when it cannot be opened)
char * read_file(const char * path)
{
    let fd = open(path)
    if (fd < 0) return null

    let cap = 1 << 16
    let buf = alloc(cap + 1)
    let total = 0
    for (;;)
    {
        let n = read(fd, buf + total, cap - total)
        if (n <= 0) break
        total = total + n
        if (total == cap)
        {
            let bigger = alloc(cap * 2 + 1)
            memcpy(bigger, buf, total)
            free(buf)
            buf = bigger
            cap = cap * 2
        }
    }
    close(fd)
    buf[total] = '\0'
    return buf
}

bool write_file(const char * path, const char * content)
{
    let fd = open(path, 577, 420)   // creat|wronly|trunc, 0644
    if (fd < 0) return false
    write(fd, content, len(content))
    close(fd)
    return true
}

// ---- input -----------------------------------------------------------------------

char __in_buf[4096]
int  __in_at
int  __in_len

// the next line of stdin without its line break; null at the end of input.
// the line is a fresh string: free it (or `defer free(line)`).
char * read_line()
{
    __sb_t b = {0}
    let any = false
    for (;;)
    {
        if (__in_at == __in_len)
        {
            __out_sync()   // a prompt printed without a newline shows first
            __in_at = 0
            __in_len = read(0, __in_buf, 4096)
            if (__in_len <= 0) { __in_len = 0; break }
        }
        let c = __in_buf[__in_at]
        __in_at++
        any = true
        if (c == '\n') break
        __sb_char(b, c)
    }
    if (!any) { __sb_drop(b); return null }
    let out = __sb_finish(b)
    let n = len(out)
    if (n > 0 && out[n - 1] == '\r') out[n - 1] = '\0'
    return out
}

// ---- more strings: each one that returns a string returns a fresh one --------------

bool __is_space(int c) => c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 11 || c == 12

bool ends_with(const char * s, const char * suffix)
{
    let a = len(s), b = len(suffix)
    return b <= a && mem_eq(s + a - b, suffix, b)
}

int index_of(const char * s, const char * sub, int from = 0)   // -1 when absent
{
    let n = len(s), m = len(sub)
    for (let i = from; i + m <= n; i++)
        if (mem_eq(s + i, sub, m)) return i
    return -1
}
bool contains(const char * s, const char * sub) => index_of(s, sub) >= 0

char * trim(const char * s)
{
    let a = 0, b = len(s)
    while (a < b && __is_space(s[a])) a++
    while (b > a && __is_space(s[b - 1])) b--
    return substr(s, a, b - a)
}

char * to_upper(const char * s)
{
    let out = to_str(s)
    for (let i = 0; out[i]; i++) if (out[i] >= 'a' && out[i] <= 'z') out[i] = out[i] - 32
    return out
}
char * to_lower(const char * s)
{
    let out = to_str(s)
    for (let i = 0; out[i]; i++) if (out[i] >= 'A' && out[i] <= 'Z') out[i] = out[i] + 32
    return out
}

char * replace(const char * s, const char * from, const char * to)   // every occurrence
{
    let m = len(from)
    if (m == 0) return to_str(s)
    __sb_t b = {0}
    let i = 0
    for (;;)
    {
        let j = index_of(s, from, i)
        if (j < 0) break
        __sb_put(b, s + i, j - i)
        __sb_add(b, to)
        i = j + m
    }
    __sb_add(b, s + i)
    return __sb_finish(b)
}

// "1.5e3", "-0.25", "  42": leading spaces skipped, stops at the first bad character
float parse_float(const char * s)
{
    let i = 0
    while (__is_space(s[i])) i++
    let neg = s[i] == '-'
    if (s[i] == '-' || s[i] == '+') i++
    let mant = 0u
    let digits = 0, exp10 = 0
    while (s[i] >= '0' && s[i] <= '9')
    {
        if (digits < 19) { mant = mant * 10u + (uint)(s[i] - '0'); if (mant != 0u) digits++ }
        else exp10++
        i++
    }
    if (s[i] == '.')
    {
        i++
        while (s[i] >= '0' && s[i] <= '9')
        {
            if (digits < 19) { mant = mant * 10u + (uint)(s[i] - '0'); if (mant != 0u) digits++; exp10-- }
            i++
        }
    }
    if (s[i] == 'e' || s[i] == 'E')
    {
        i++
        let eneg = s[i] == '-'
        if (s[i] == '-' || s[i] == '+') i++
        let e = 0
        while (s[i] >= '0' && s[i] <= '9') { if (e < 100000) e = e * 10 + (s[i] - '0'); i++ }
        exp10 += eneg ? -e : e
    }
    let r = (float)mant
    if (exp10 > 0) r = r * pow(10.0, exp10)
    else if (exp10 < 0)
    {
        if (exp10 < -300) { r = r / 1e300; exp10 += 300 }
        r = r / pow(10.0, -exp10)
    }
    return neg ? -r : r
}

// ---- vec_t<T>: a growable array ----------------------------------------------------
//     let v = vec_t<int>{}       v.push(3)    v[0] = 4    v.count    v.pop()
//     for (let& x in v) x *= 2         `3 in v`     len(v)     if (v)     print(v)
// it frees its buffer when it goes out of scope (it has _on_destroy, so a copy
// out of a local moves it). elements are copied in and out as plain bytes:
// they are not destroyed with it (free strings with free_all).

template<T> struct vec_t { T * items; int count; int cap }

template<T> void _on_destroy(vec_t<T> & v) { free((char *)v.items) }

template<T> void reserve(vec_t<T> & v, int n)
{
    if (n <= v.cap) return
    v.items = (T *)realloc((char *)v.items, n * sizeof(T))
    memset((char *)(v.items + v.cap), 0, (n - v.cap) * sizeof(T))
    v.cap = n
}
template<T> void push(vec_t<T> & v, T item)
{
    if (v.count == v.cap) reserve(v, v.cap ? v.cap * 2 : 8)
    v.items[v.count] = item
    v.count++
}
template<T> T pop(vec_t<T> & v)
{
    if (v.count == 0) __panic("pop: the vec is empty")
    v.count--
    return v.items[v.count]
}
template<T> T * operator[](vec_t<T> & v, int i)
{
    if ((uint)i >= (uint)v.count) __panic(f"vec index {i} out of range (count {v.count})")
    return &v.items[i]
}
template<T> T last(vec_t<T> & v) => v[v.count - 1]
template<T> void clear(vec_t<T> & v) { v.count = 0 }
template<T> void insert(vec_t<T> & v, int i, T item)
{
    if (i < 0 || i > v.count) __panic(f"insert at {i}: out of range (count {v.count})")
    push(v, item)
    for (let k = v.count - 1; k > i; k--) v.items[k] = v.items[k - 1]
    v.items[i] = item
}
template<T> T remove_at(vec_t<T> & v, int i)   // keeps the order
{
    let item = v[i]
    for (let k = i; k < v.count - 1; k++) v.items[k] = v.items[k + 1]
    v.count--
    return item
}
template<T> void sort(vec_t<T> & v, fn(T, T) -> bool less) { __sort(v.items, 0, v.count - 1, less) }
template<T> void sort(vec_t<T> & v) { __sort(v.items, 0, v.count - 1, (T a, T b) => a < b) }
template<T> void __sort(T * a, int lo, int hi, fn(T, T) -> bool less)   // quicksort, insertion sort below 16
{
    while (hi - lo >= 16)
    {
        let mid = lo + (hi - lo) / 2
        if (less(a[mid], a[lo])) swap(a[mid], a[lo])
        if (less(a[hi], a[lo]))  swap(a[hi], a[lo])
        if (less(a[hi], a[mid])) swap(a[hi], a[mid])
        let p = a[mid]
        let i = lo, j = hi
        while (i <= j)
        {
            while (less(a[i], p)) i++
            while (less(p, a[j])) j--
            if (i <= j) { swap(a[i], a[j]); i++; j-- }
        }
        if (j - lo < hi - i) { __sort(a, lo, j, less); lo = i }   // recurse into the smaller half
        else { __sort(a, i, hi, less); hi = j }
    }
    for (let i = lo + 1; i <= hi; i++)
    {
        let x = a[i]
        let k = i - 1
        while (k >= lo && less(x, a[k])) { a[k + 1] = a[k]; k-- }
        a[k + 1] = x
    }
}

void free_all(vec_t<char *> & v)   // free every string in v, then empty it
{
    for (let i = 0; i < v.count; i++) free(v.items[i])
    v.count = 0
}

vec_t<char *> split(const char * s, const char * sep)   // free the parts with free_all
{
    vec_t<char *> parts
    let m = len(sep), i = 0
    if (m > 0)
        for (;;)
        {
            let j = index_of(s, sep, i)
            if (j < 0) break
            parts.push(substr(s, i, j - i))
            i = j + m
        }
    parts.push(to_str(s + i))
    return parts
}

char * join(vec_t<char *> & parts, const char * sep)
{
    __sb_t b = {0}
    for (let i = 0; i < parts.count; i++)
    {
        if (i > 0) __sb_add(b, sep)
        __sb_add(b, parts.items[i])
    }
    return __sb_finish(b)
}

// ---- map_t<K, V>: a hash map ---------------------------------------------------------
//     let m = map_t<char *, int>{}    m.set("a", 1)    m["b"] += 2    m.get("a") (a V*, null
//     when missing)    m.has("a")    m.remove("a")    m.count
//     for (let k in m) print(k, m[k])     `k in m`    len(m)    if (m)    print(m)
// string keys are copied in (and freed with the map). other key types work when
// they have `uint __hash__(K)` and `==` (or `bool key_eq(K, K)`).

uint __hash__(int k) { let x = (uint)k * 11400714819323198485u; return x ^ (x >> 29) }
uint __hash__(const char * s)   // fnv-1a
{
    let h = 14695981039346656037u
    for (let i = 0; s[i]; i++) h = (h ^ (uint)s[i]) * 1099511628211u
    return h
}
template<T> bool key_eq(T a, T b) => a == b
bool key_eq(char * a, char * b) => str_eq(a, b)
template<T> T __key_own(T k) => k
char * __key_own(char * k) => to_str(k)
template<T> void __key_drop(T k) {}
void __key_drop(char * k) { free(k) }

template<K, V> struct map_t { K * keys; V * vals; byte * used; int count; int cap }

template<K, V> void _on_destroy(map_t<K, V> & m)
{
    for (let i = 0; i < m.cap; i++) if (m.used[i]) __key_drop(m.keys[i])
    free((char *)m.keys); free((char *)m.vals); free((char *)m.used)
}
template<K, V> int __slot(map_t<K, V> & m, K key)   // where key is, or the free slot it goes in
{
    let mask = m.cap - 1
    let i = (int)(__hash__(key) & (uint)mask)
    while (m.used[i] && !key_eq(m.keys[i], key)) i = (i + 1) & mask
    return i
}
template<K, V> void __grow(map_t<K, V> & m)
{
    let ok = m.keys, ov = m.vals, ou = m.used, oc = m.cap
    m.cap = oc ? oc * 2 : 16
    m.keys = (K *)alloc(m.cap * sizeof(K))
    m.vals = (V *)alloc(m.cap * sizeof(V))
    m.used = (byte *)alloc(m.cap)
    for (let i = 0; i < oc; i++)
        if (ou[i])
        {
            let j = __slot(m, ok[i])
            m.used[j] = 1
            m.keys[j] = ok[i]
            m.vals[j] = ov[i]
        }
    free((char *)ok); free((char *)ov); free((char *)ou)
}
template<K, V> void set(map_t<K, V> & m, K key, V val)
{
    if ((m.count + 1) * 4 > m.cap * 3) __grow(m)
    let i = __slot(m, key)
    if (!m.used[i]) { m.used[i] = 1; m.keys[i] = __key_own(key); m.count++ }
    m.vals[i] = val
}
template<K, V> V * get(map_t<K, V> & m, K key)
{
    if (m.count == 0) return null
    let i = __slot(m, key)
    if (m.used[i]) return &m.vals[i]
    return null
}
template<K, V> V get(map_t<K, V> & m, K key, V fallback)
{
    let p = get(m, key)
    if (p) return *p
    return fallback
}
template<K, V> bool has(map_t<K, V> & m, K key) => get(m, key) != null
template<K, V> V * operator[](map_t<K, V> & m, K key)   // inserts a zero value when missing
{
    if (!has(m, key)) { V zero; set(m, key, zero) }
    return &m.vals[__slot(m, key)]
}
template<K, V> bool remove(map_t<K, V> & m, K key)
{
    if (m.count == 0) return false
    let mask = m.cap - 1
    let i = __slot(m, key)
    if (!m.used[i]) return false
    __key_drop(m.keys[i])
    m.used[i] = 0
    m.count--
    let j = i
    for (;;)   // shift the rest of the run back over the hole
    {
        j = (j + 1) & mask
        if (!m.used[j]) break
        let h = (int)(__hash__(m.keys[j]) & (uint)mask)
        if (j > i ? (h <= i || h > j) : (h <= i && h > j))
        {
            m.keys[i] = m.keys[j]
            m.vals[i] = m.vals[j]
            m.used[i] = 1
            m.used[j] = 0
            i = j
        }
    }
    return true
}

// ---- special functions of the std types -------------------------------------------
// the python style protocol (manual 8.9): for-in calls __iter__ / __next__,
// len() __len__, `x in c` __contains__, print and f-strings __str__, and a
// struct in a condition __bool__ (or __len__ != 0).

// strings: for (let c in s) gives each char; "ab" in s and 'a' in s search s
struct __str_iter_t { const char * at }
__str_iter_t __iter__(const char * s) => __str_iter_t{s}
const char * __next__(__str_iter_t & it)
{
    if (*it.at == '\0') return null
    let p = it.at
    it.at++
    return p
}
bool __contains__(const char * s, const char * sub) => index_of(s, sub) >= 0
bool __contains__(const char * s, char c) => index_of(s, c) >= 0

// how an element looks inside a printed container: strings quoted
void __repr_add(__sb_t & b, char * s) { __sb_char(b, '"'); __sb_add(b, s); __sb_char(b, '"') }
template<T> void __repr_add(__sb_t & b, T x) { let s = to_str(x); __sb_add(b, s); free(s) }

template<T> int __len__(vec_t<T> & v) => v.count
template<T> struct __vec_iter_t { T * at; T * end }
template<T> __vec_iter_t<T> __iter__(vec_t<T> & v) => __vec_iter_t<T>{v.items, v.items + v.count}
template<T> T * __next__(__vec_iter_t<T> & it)
{
    if (it.at == it.end) return null
    let p = it.at
    it.at++
    return p
}
template<T> bool __contains__(vec_t<T> & v, T x)
{
    for (let i = 0; i < v.count; i++) if (key_eq(v.items[i], x)) return true
    return false
}
template<T> char * __str__(vec_t<T> & v)   // [1, 2, 3]
{
    __sb_t b = {0}
    __sb_char(b, '[')
    for (let i = 0; i < v.count; i++)
    {
        if (i > 0) __sb_add(b, ", ")
        __repr_add(b, v.items[i])
    }
    __sb_char(b, ']')
    return __sb_finish(b)
}

template<K, V> int __len__(map_t<K, V> & m) => m.count
template<K, V> bool __contains__(map_t<K, V> & m, K key) => has(m, key)
template<K, V> struct __map_iter_t { map_t<K, V> * m; int i }
template<K, V> __map_iter_t<K, V> __iter__(map_t<K, V> & m) => __map_iter_t<K, V>{&m, 0}
template<K, V> K * __next__(__map_iter_t<K, V> & it)   // the keys, in table order
{
    while (it.i < it.m->cap)
    {
        let i = it.i
        it.i++
        if (it.m->used[i]) return &it.m->keys[i]
    }
    return null
}
template<K, V> char * __str__(map_t<K, V> & m)   // {"a": 1, "b": 2}
{
    __sb_t b = {0}
    __sb_char(b, '{')
    let first = true
    for (let i = 0; i < m.cap; i++)
        if (m.used[i])
        {
            if (!first) __sb_add(b, ", ")
            first = false
            __repr_add(b, m.keys[i])
            __sb_add(b, ": ")
            __repr_add(b, m.vals[i])
        }
    __sb_char(b, '}')
    return __sb_finish(b)
}

// ---- dynamic libraries ------------------------------------------------------------
// a minimal ELF64 loader: maps a self-contained shared object (built with
// `cc -shared -fPIC -nostdlib`) and resolves symbols from its .dynsym.
// call loaded C functions through __ccall(fn, args...) - it bridges into the
// system v abi. see examples/dynlib.cp.

struct dynlib_t
{
    char * base     // where the library got mapped (null on failure)
    char * symtab
    char * strtab
}

// windows has a real loader: LoadLibrary does what the ELF code below does
// by hand (dependencies included), and lib.base is the module's handle,
// which is its load address. a relative path means relative to the current
// directory, as on linux: LoadLibrary would try it against its own search
// order instead (the program's directory first), so make it absolute first.
// that also gives it the backslashes LoadLibrary requires.
dynlib_t __win_load_lib(const char * path)
{
    dynlib_t lib = {0}
    let wpath = __win_wide(path)
    if (wpath == null) return lib
    let n = __u32(__wincall("GetFullPathNameW", wpath, 0, 0, 0))   // units, with the 0
    if (n > 0)
    {
        let full = alloc(2 * n)
        if (__u32(__wincall("GetFullPathNameW", wpath, n, full, 0)) < n)
            lib.base = (char *)__wincall("LoadLibraryExW", full, 0, 8)  // LOAD_WITH_ALTERED_SEARCH_PATH:
        free(full)                                                    //   its dlls are found next to it
    }
    free(wpath)
    return lib
}

// little endian read of n bytes
uint __ru(char * p, int n)
{
    uint v = 0u
    let i = n - 1
    while (i >= 0)
    {
        v = (v << 8) | (uint)p[i]
        i--
    }
    return v
}

dynlib_t load_dynamic_lib(const char * path)
{
    if (__windows()) return __win_load_lib(path)
    dynlib_t lib = {0}
    let file = read_file(path)
    if (file == null) return lib

    let phoff = (int)__ru(file + 0x20, 8)
    let phent = (int)__ru(file + 0x36, 2)
    let phnum = (int)__ru(file + 0x38, 2)

    // total mapping size = highest vaddr+memsz over the PT_LOAD headers
    uint total = 0u
    for (let i = 0; i < phnum; i++)
    {
        let ph = file + phoff + i * phent
        if ((int)__ru(ph, 4) == 1)  // PT_LOAD
        {
            let end = __ru(ph + 0x10, 8) + __ru(ph + 0x28, 8)
            if (end > total) total = end
        }
    }
    if (total == 0u) return lib

    // map rwx and copy each segment to its virtual address
    let base = alloc_pages((int)((total + 4095u) & (uint)(-4096)))
    syscall(10, base, (int)total, 7)   // mprotect rwx
    for (let i = 0; i < phnum; i++)
    {
        let ph = file + phoff + i * phent
        if ((int)__ru(ph, 4) == 1)
            memcpy(base + (int)__ru(ph + 0x10, 8),
                   file + (int)__ru(ph + 0x08, 8),
                   (int)__ru(ph + 0x20, 8))
    }

    // walk the PT_DYNAMIC table: relocations + symbol / string tables
    for (let i = 0; i < phnum; i++)
    {
        let ph = file + phoff + i * phent
        if ((int)__ru(ph, 4) != 2) continue   // PT_DYNAMIC

        let dyn = base + (int)__ru(ph + 0x10, 8)
        uint rela = 0u, relasz = 0u
        while ((int)__ru(dyn, 8) != 0)
        {
            let tag = (int)__ru(dyn, 8)
            let val = __ru(dyn + 8, 8)
            if (tag == 5) lib.strtab = base + (int)val   // DT_STRTAB
            if (tag == 6) lib.symtab = base + (int)val   // DT_SYMTAB
            if (tag == 7) rela = val                     // DT_RELA
            if (tag == 8) relasz = val                   // DT_RELASZ
            dyn = dyn + 16
        }

        uint r = 0u
        while (r < relasz)   // apply R_X86_64_RELATIVE relocations
        {
            let e = base + (int)rela + (int)r
            if ((__ru(e + 8, 8) & 0xffffffffu) == 8u)
            {
                let slot = (uint *)(base + (int)__ru(e, 8))
                *slot = (uint)(int)base + __ru(e + 16, 8)
            }
            r = r + 24u
        }
    }

    if (lib.symtab == null || lib.strtab == null) return lib
    lib.base = base
    return lib
}

// ---- crash handling ---------------------------------------------------------
// the compiler embeds a table of every function's [start, end) address and
// name, and emits a signal trampoline. this ordinary .cp code turns a crash
// into a symbolized stack trace. linux reaches it through a signal handler,
// windows through a vectored exception handler; both end in __crash_report.

void __panic(const char * msg)   // also used by --safe bounds / null checks
{
    eprint(concat("panic: ", msg))
    exit(134)
}

// print one frame per function table entry containing addr. inlined bodies
// have entries of their own, listed innermost first before the functions, so
// a crash inside inlined code still names every call it went through.
void __print_frames(int addr, bool first)
{
    let t = __func_table()
    if (t == null) return
    for (let i = 0; ; i++)
    {
        let entry = t + i * 24
        let start = *(int *)entry
        if (start == 0) return
        if (addr >= start && addr < *(int *)(entry + 8))
        {
            let name = (char *)(*(int *)(entry + 16))
            if (first) eprint(f"  at {name}")
            else       eprint(f"  by {name}")
            first = false
        }
    }
}

// linux: the signal handler (the compiler's trampoline calls it)
void __on_crash(int sig, char * uc)
{
    // ucontext_t offsets on linux x86-64: gregs start at 40; RBP=10, RSP=15,
    // RIP=16, CR2 (the faulting address) = 22
    let rip   = *(int *)(uc + 168)
    let rbp   = *(int *)(uc + 120)
    let rsp   = *(int *)(uc + 160)
    let fault = *(int *)(uc + 216)

    let what = "fatal signal"
    if (sig == 11) what = "segmentation fault (invalid memory access)"
    if (sig == 11 && fault > rsp - 65536 && fault < rsp + 65536)
        what = "stack overflow (runaway recursion?)"
    if (sig == 8)  what = "arithmetic fault (division by zero?)"
    if (sig == 7)  what = "bus error"
    __crash_report(what, rip, rbp, sig)
}

// windows: the vectored exception handler (the compiler's trampoline calls
// it). info is EXCEPTION_POINTERS: { EXCEPTION_RECORD *, CONTEXT * }. it
// sees every exception in the process, most of them not crashes (a dll
// raising and catching its own, debugger notifications): only a fatal one
// in our code is reported; for anything else it returns 0
// (EXCEPTION_CONTINUE_SEARCH) and windows looks on.
int __on_win_exception(char * info)
{
    let rec  = *(char **)info
    let ctx  = *(char **)(info + 8)
    let code = __u32(*(int *)rec)            // ExceptionCode
    let rsp  = *(int *)(ctx + 0x98)          // CONTEXT (x64): Rsp, Rbp, Rip
    let rbp  = *(int *)(ctx + 0xA0)
    let rip  = *(int *)(ctx + 0xF8)

    let what = "fatal exception"
    int sig = 0                              // the linux signal it amounts to
    if (code == 0xC0000005)                  // ACCESS_VIOLATION: ExceptionInformation[1] is the address
    {
        sig = 11
        let fault = *(int *)(rec + 40)
        what = "segmentation fault (invalid memory access)"
        if (fault > rsp - 65536 && fault < rsp + 65536) what = "stack overflow (runaway recursion?)"
    }
    if (code == 0xC00000FD) { sig = 11; what = "stack overflow (runaway recursion?)" }   // STACK_OVERFLOW
    if (code == 0xC0000094 || code == 0xC0000095)                                        // INT_DIVIDE_BY_ZERO,
        { sig = 8; what = "arithmetic fault (division by zero?)" }                       //   INT_OVERFLOW
    if (code == 0xC0000006) { sig = 7; what = "bus error" }  // IN_PAGE_ERROR: a mapped page couldn't be read
    if (sig == 0 || !__in_our_code(rip)) return 0
    __crash_report(what, rip, rbp, sig)
    return 0
}

// is addr inside one of our functions?
bool __in_our_code(int addr)
{
    let t = __func_table()
    if (t == null) return false
    for (let e = t; *(int *)e != 0; e = e + 24)
        if (addr >= *(int *)e && addr < *(int *)(e + 8)) return true
    return false
}

// what the program printed, a headline, then a frame per line: the faulting
// instruction, then each return address up the rbp chain. never returns:
// exits with 128 + sig, the way a shell reports a signal
void __crash_report(const char * what, int rip, int rbp, int sig)
{
    // whoever held these is never coming back: printing must not wait on them
    __out_lock = 0
    __heap_lock = 0
    __out_flush()                   // what the program printed comes first
    eprint(f"\n== {what} ==")

    __print_frames(rip, true)

    let depth = 0
    while (rbp > 4096 && depth < 64)
    {
        let ret = *(int *)(rbp + 8)
        if (ret == 0) break
        __print_frames(ret - 1, false)  // -1: the call itself, not what follows it
        rbp = *(int *)rbp
        depth++
    }
    exit(128 + sig)
}

// windows runs an exception handler on the faulting thread's own stack. keep
// 64 KiB of it for that (linux's alternate signal stack is the same size), so
// a stack overflow still gets its trace. per thread: thread.cp calls it too.
void __win_stack_guarantee()
{
    int size = 65536
    __wincall("SetThreadStackGuarantee", &size)
}

void __runtime_init()   // called by the runtime before main
{
    if (__windows())
    {
        // stdout: buffered unless it is a console (FILE_TYPE_CHAR)
        let out = __wincall("GetStdHandle", -11)
        __out_buffered = __u32(__wincall("GetFileType", out)) != 2
        let handler = __crash_entry()
        if (handler == 0) return
        __win_stack_guarantee()
        __wincall("AddVectoredExceptionHandler", 1, handler)    // first in line
        return
    }
    let entry = __crash_entry()
    if (entry == 0) return   // this target has no signal handling (and no buffering)

    // stdout: buffered unless it is a terminal (TCGETS only works on one)
    int termios[8]
    __out_buffered = syscall(16, 1, 0x5401, termios) != 0

    // the handler runs on a stack of its own, so a stack overflow still
    // gets its trace:  sigaltstack({ sp, flags, size })
    int ss[3]
    ss[0] = (int)alloc_pages(65536)
    ss[1] = 0
    ss[2] = 65536
    syscall(131, ss, 0)

    // struct sigaction { handler, flags, restorer, mask }
    int sa[4]
    sa[0] = entry
    sa[1] = 0x0C000004       // SA_SIGINFO | SA_RESTORER | SA_ONSTACK
    sa[2] = __sigreturn_entry()
    sa[3] = 0
    syscall(13, 11, sa, 0, 8)   // rt_sigaction(SIGSEGV)
    syscall(13, 8, sa, 0, 8)    // SIGFPE
    syscall(13, 7, sa, 0, 8)    // SIGBUS
}

void __runtime_fini() { __out_sync() }   // called by the runtime after main returns

// resolve an exported function; call the result with __ccall(fn, args...)
char * load_dynamic_func(dynlib_t & lib, const char * name)
{
    if (lib.base == null) return null
    if (__windows()) return (char *)__wincall("GetProcAddress", lib.base, name)
    let count = (int)(lib.strtab - lib.symtab) / 24  // .dynsym precedes .dynstr
    for (let i = 0; i < count; i++)
    {
        let sym = lib.symtab + i * 24
        let sym_name = lib.strtab + (int)__ru(sym, 4)
        if (str_eq(sym_name, name))
        {
            let value = __ru(sym + 8, 8)
            if (value != 0u) return lib.base + (int)value
        }
    }
    return null
}
