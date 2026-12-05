// ============================================================================
//  pipe.cp - anonymous pipes: a one way byte channel          import "pipe"
//
//      let p = pipe.create()
//      p.write("hello\n")
//      p.close_write()
//      println(p.read_line())         // hello
//
//  pipe          { read_fd, write_fd } (-1 once closed)
//  create        a new pipe (try_create: the RESULT instead of stopping)
//  read write    read(p, buf, n), write(p, buf, n) / write(p, str)
//  read_all      the text until every write end closes
//  read_line     OPTION: NONE at the end of input
//  close_read close_write close
//
//  reading blocks until there is data. hand an end to a child with
//  process.spawn_io (process.output does it for you). linux: pipe2 with
//  O_CLOEXEC; windows: CreatePipe. writing to a pipe nobody reads is
//  ERR(CLOSED) (linux: only after signal.ignore(signal.PIPE)).
// ============================================================================

// a pipe's two ends: bytes written to write_fd come out of read_fd
struct pipe
{
    int read_fd     // -1 once closed
    int write_fd
}

// a new pipe. it can only fail when the program is out of fds or memory:
// that stops the program, as an unhandled error does (try_create: handle it)
pipe create()
{
    RESULT<pipe> r = try_create()
    if (!r) __panic(f"unhandled error: {r.error()} (pipe.create)")
    return unwrap(r)
}

// a new pipe: OK(its two ends), or the error (too many open files, say)
RESULT<pipe> try_create()
{
    pipe p = {0}
    if (__windows())
    {
        int rd = 0
        int wr = 0
        if (__u32(__wincall("CreatePipe", &rd, &wr, 0, 0)) == 0) return ERR(os_error(__win_last_error()))
        p.read_fd = rd
        p.write_fd = wr
        return OK(p)
    }
    int fds = 0                                     // pipe2 writes two 32 bit fds
    let r = syscall(293, &fds, 0x80000)             // pipe2(O_CLOEXEC)
    if (r < 0) return ERR(os_error(r))
    p.read_fd = fds & 0xffffffff
    p.write_fd = fds >> 32
    return OK(p)
}

// up to n bytes into buf: OK(how many), OK(0) at the end of input. blocks
// until something is there
RESULT<int> read(pipe & p, char * buf, int n)
{
    if (p.read_fd < 0) return ERR(CLOSED)
    let r = read(p.read_fd, buf, n)
    while (r == -4) r = read(p.read_fd, buf, n)     // EINTR
    if (r == -32) return OK(0)                      // windows: every writer gone
    return os_result(r)
}

// all of buf, however many writes that takes: OK(n)
RESULT<int> write(pipe & p, const char * buf, int n)
{
    if (p.write_fd < 0) return ERR(CLOSED)
    let done = 0
    while (done < n)
    {
        let r = write(p.write_fd, buf + done, n - done)
        if (r == -4) continue                       // EINTR
        if (r < 0) return ERR(os_error(r))
        if (r == 0) return ERR(CLOSED)              // windows: the reader is gone
        done += r
    }
    return OK(n)
}

RESULT<int> write(pipe & p, const char * s) => write(p, s, len(s))   // write all of s into the pipe; OK(bytes written)

// everything until every write end is closed, as a fresh string
RESULT<char *> read_all(pipe & p)
{
    __sb_t b = {0}
    char chunk[4096]
    for (;;)
    {
        RESULT<int> r = read(p, chunk, 4096)
        if (!r) { __sb_drop(b); return ERR(r.error()) }
        int n = r
        if (n == 0) break
        __sb_put(b, chunk, n)
    }
    return OK(__sb_finish(b))
}

// the next line without its "\n" / "\r\n", a fresh string; NONE at the end
// of input. reads a byte at a time, so the rest stays in the pipe (for a
// child, or a later read_all)
OPTION<char *> read_line(pipe & p)
{
    __sb_t b = {0}
    char c = 0
    let got = false
    for (;;)
    {
        RESULT<int> r = read(p, &c, 1)
        if (!r) break
        int n = r
        if (n == 0) break
        got = true
        if (c == '\n') break
        __sb_char(b, c)
    }
    if (!got) { __sb_drop(b); return NONE }
    if (b.len > 0 && __sb_view(b)[b.len - 1] == '\r') b.len--
    return SOME(__sb_finish(b))
}

// close one end: the reader sees the end of input once every write end is
// closed (a child's copy too), the writer ERR(CLOSED) once no read end is
// left. closing a closed end does nothing
void close_read(pipe & p)  { if (p.read_fd >= 0)  close(p.read_fd);  p.read_fd = -1 }
// close the write end: the reader then sees the end of input
void close_write(pipe & p) { if (p.write_fd >= 0) close(p.write_fd); p.write_fd = -1 }
void close(pipe & p) { close_read(p); close_write(p) }   // close both ends
