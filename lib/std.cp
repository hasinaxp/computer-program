// ============================================================================
//  std.cp - the computer program standard library
//
//  automatically included into every program. it is written in the language
//  itself and talks to the linux kernel directly through syscall() - there is
//  no libc anywhere underneath.
// ============================================================================

// ---- process ----------------------------------------------------------------

int __argc      // filled in by the runtime before main runs
char ** __argv

int argc() => __argc
char * arg(int i) => __argv[i]

void exit(int code) { __out_sync(); syscall(231, code) }  // exit_group: ends every thread

// nanoseconds since the unix epoch (clock_gettime realtime)
uint now()
{
    int ts[2]
    syscall(228, 0, ts)
    return (uint)ts[0] * 1000000000u + (uint)ts[1]
}

// ---- processes (linux) ------------------------------------------------------

int  process_id() => syscall(39)                  // getpid
void process_exit(int code) { exit(code) }         // flushes output first

// process_spawn("ls", "-l", dir): run a program as a child, returns its pid
// (negative: fork failed). a name without '/' is searched in $PATH. the
// arguments are strings; the child inherits the environment and open files.
int process_spawn(const char * path, ...args)
{
    char ** argv = (char **)alloc(8 * (args.len + 2))
    argv[0] = (char *)path
    int i = 1
    for (v in args) { const char * s = v; argv[i] = (char *)s; i++ }
    char ** envp = __argv + __argc + 1
    __out_sync()                                    // the child must not repeat buffered output
    int pid = syscall(57)                           // fork
    if (pid != 0) { free((char *)argv); return pid }
    if (index_of(path, '/') >= 0) syscall(59, path, argv, envp)
    else
    {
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
                syscall(59, full, argv, envp)       // execve: only returns on failure
            }
            dirs += n
            if (*dirs == ':') dirs++
        }
    }
    syscall(231, 127)                               // exec failed: like a shell, 127
    return -1
}

// wait for a child: its exit code, 128 + n when signal n ended it, or
// a negative error (not our child)
int process_wait(int pid)
{
    int status = 0
    int r = syscall(61, pid, &status, 0, 0)         // wait4
    while (r == -4) r = syscall(61, pid, &status, 0, 0)  // EINTR
    if (r < 0) return r
    if ((status & 127) == 0) return (status >> 8) & 255
    return 128 + (status & 127)
}

// ask a child to stop (SIGTERM); 0 when the signal was sent
int process_terminate(int pid) => syscall(62, pid, 15)

// ---- raw io -----------------------------------------------------------------

// buffered stdout (see print) is flushed first, so output stays in order
int write(int fd, const char * buf, int n)
{
    if (__out_len > 0 && (fd == 1 || fd == 2)) __out_sync()
    return syscall(1, fd, buf, n)
}
int read(int fd, char * buf, int n)  => syscall(0, fd, buf, n)
int open(const char * path, int flags, int mode) => syscall(2, path, flags, mode)
int open(const char * path) => syscall(2, path, 0, 0)  // O_RDONLY
int close(int fd) => syscall(3, fd)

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
    return syscall(2, path, flags, 420)          // 0644
}

// handy open() flag values (o_creat | o_wronly | o_trunc = 577)
define O_RDONLY 0
define O_WRONLY 1
define O_RDWR   2
define O_CREAT  64
define O_TRUNC  512
define O_APPEND 1024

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
    // mmap(0, n, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)
    return (char *) syscall(9, 0, n, 3, 0x22, -1, 0)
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
        syscall(11, h[1], h[2])     // munmap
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
    for (v in args) { if (!first) __sb_char(b, ' '); first = false; __sb_hole(b, v) }
    __sb_line(b, 1)
}

// print<2>("oops", code): the same, to file descriptor fd
void print<int fd>(...args)
{
    __sb_t b = {0}
    bool first = true
    for (v in args) { if (!first) __sb_char(b, ' '); first = false; __sb_hole(b, v) }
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
// into a symbolized stack trace. (linux; on windows __crash_entry() is 0.)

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

void __on_crash(int sig, char * uc)
{
    // whoever held these is never coming back: printing must not wait on them
    __out_lock = 0
    __heap_lock = 0
    __out_flush()                   // what the program printed comes first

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

void __runtime_init()   // called by the runtime before main
{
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
