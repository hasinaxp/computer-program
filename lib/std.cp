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

void exit(int code) { syscall(231, code) }  // exit_group: ends every thread

// ---- raw io -----------------------------------------------------------------

int write(int fd, char * buf, int n) => syscall(1, fd, buf, n)
int read(int fd, char * buf, int n)  => syscall(0, fd, buf, n)
int open(char * path, int flags, int mode) => syscall(2, path, flags, mode)
int open(char * path) => syscall(2, path, 0, 0)  // O_RDONLY
int close(int fd) => syscall(3, fd)

// handy open() flag values (o_creat | o_wronly | o_trunc = 577)
define O_RDONLY 0
define O_WRONLY 1
define O_RDWR   2
define O_CREAT  64
define O_TRUNC  512
define O_APPEND 1024

// ---- memory: a bump allocator over mmap --------------------------------------
// alloc() never frees; short lived programs simply let the kernel clean up.
// (this is also what makes f-strings and to_str cheap and safe everywhere.)

char * __heap_at
char * __heap_end

char * alloc_pages(int n)
{
    // mmap(0, n, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)
    return (char *) syscall(9, 0, n, 3, 0x22, -1, 0)
}

char * alloc(int n)
{
    n = (n + 15) & -16
    if (__heap_at == null || __heap_at + n > __heap_end)
    {
        let chunk = 1 << 20
        if (n > chunk) chunk = (n + 4095) & -4096
        __heap_at  = alloc_pages(chunk)
        __heap_end = __heap_at + chunk
    }
    let p = __heap_at
    __heap_at = __heap_at + n
    return p
}

void memcpy(char * dst, char * src, int n)
{
    for (let i = 0; i < n; i++) dst[i] = src[i]
}

void memset(char * p, int value, int n)
{
    for (let i = 0; i < n; i++) p[i] = (char)value
}

// ---- strings ------------------------------------------------------------------

int len(char * s)
{
    let n = 0
    while (s[n] != '\0') n++
    return n
}

bool str_eq(char * a, char * b)
{
    let i = 0
    while (a[i] != '\0' && b[i] != '\0')
    {
        if (a[i] != b[i]) return false
        i++
    }
    return a[i] == b[i]
}

char * concat(char * a, char * b)
{
    let la = len(a), lb = len(b)
    let out = alloc(la + lb + 1)
    memcpy(out, a, la)
    memcpy(out + la, b, lb)
    out[la + lb] = '\0'
    return out
}

char * substr(char * s, int start, int count)
{
    let out = alloc(count + 1)
    memcpy(out, s + start, count)
    out[count] = '\0'
    return out
}

bool starts_with(char * s, char * prefix)
{
    let i = 0
    while (prefix[i] != '\0')
    {
        if (s[i] != prefix[i]) return false
        i++
    }
    return true
}

int index_of(char * s, char c)
{
    for (let i = 0; s[i] != '\0'; i++)
        if (s[i] == c) return i
    return -1
}

int parse_int(char * s)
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

// ---- to_str: what f-strings call for every {expr} -----------------------------

char * to_str(char * s) => s

char * to_str(uint v)
{
    let buf = alloc(24)
    let p = buf + 23
    *p = '\0'
    if (v == 0u) { p--; *p = '0' }
    while (v > 0u)
    {
        p--
        *p = (char)('0' + v % 10u)
        v = v / 10u
    }
    return p
}

char * to_str(int v)
{
    if (v < 0) return concat("-", to_str((uint)(-v)))
    return to_str((uint)v)
}

char * to_str(bool b) => b ? "true" : "false"

char * to_str(char c)
{
    let buf = alloc(2)
    buf[0] = c
    buf[1] = '\0'
    return buf
}

// float to string with a chosen number of decimal places
char * __ftoa(float f, int prec)
{
    if (f != f) return "nan"
    let neg = f < 0.0
    if (neg) f = -f

    let scale = 1
    for (let i = 0; i < prec; i++) scale *= 10

    let whole = (int)f
    let scaled = (int)((f - (float)whole) * (float)scale + 0.5)
    if (scaled >= scale) { whole++; scaled = scaled - scale }

    let out = to_str(whole)
    if (prec > 0)
    {
        let frac = to_str((uint)scaled)
        let zeros = alloc(24)
        let zi = 0
        while (zi < prec - len(frac)) { zeros[zi] = '0'; zi++ }
        zeros[zi] = '\0'
        out = concat(concat(concat(out, "."), zeros), frac)
    }
    if (neg) out = concat("-", out)
    return out
}

char * to_str(float f) => __ftoa(f, 6)

char * hex(uint v)
{
    let digits = "0123456789abcdef"
    let buf = alloc(20)
    let p = buf + 19
    *p = '\0'
    if (v == 0u) { p--; *p = '0' }
    while (v > 0u)
    {
        p--
        *p = digits[(int)(v & 15u)]
        v = v >> 4
    }
    return concat("0x", p)
}

// ---- format: what f-string specs call ----------------------------------------
//   {x:8}  width 8, right aligned      {x:-8}   left aligned
//   {x:08} zero padded                 {x:8.2}  width 8, 2 decimals (floats)
//   {s:.5} strings: truncate to 5

int, int, bool, bool __parse_spec(char * spec)   // width, precision, left, zero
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

char * __pad(char * s, int width, bool left, bool zero)
{
    let l = len(s)
    if (l >= width) return s
    let out = alloc(width + 1)
    let fill = zero ? '0' : ' '
    if (left)
    {
        memcpy(out, s, l)
        for (let i = l; i < width; i++) out[i] = ' '
    }
    else if (zero && s[0] == '-') // keep the sign in front of the zeros
    {
        out[0] = '-'
        for (let i = 1; i <= width - l; i++) out[i] = '0'
        memcpy(out + (width - l) + 1, s + 1, l - 1)
    }
    else
    {
        for (let i = 0; i < width - l; i++) out[i] = fill
        memcpy(out + (width - l), s, l)
    }
    out[width] = '\0'
    return out
}

char * format(int v, char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    return __pad(to_str(v), width, left, zero)
}

char * format(uint v, char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    return __pad(to_str(v), width, left, zero)
}

char * format(float v, char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    return __pad(__ftoa(v, prec < 0 ? 6 : prec), width, left, zero)
}

char * format(char * s, char * spec)
{
    let width, prec, left, zero = __parse_spec(spec)
    if (prec >= 0 && prec < len(s)) s = substr(s, 0, prec)
    return __pad(s, width, left, false)
}

char * format(bool b, char * spec) => format(to_str(b), spec)
char * format(char c, char * spec) => format(to_str(c), spec)

// ---- print --------------------------------------------------------------------

void putstr(char * s) { write(1, s, len(s)) }

void print(char * s)  { putstr(s); putstr("\n") }
void print(int v)     { print(to_str(v)) }
void print(uint v)    { print(to_str(v)) }
void print(float v)   { print(to_str(v)) }
void print(bool v)    { print(to_str(v)) }
void print(char c)    { print(to_str(c)) }

void eprint(char * s) { write(2, s, len(s)); write(2, "\n", 1) }

// ---- generic helpers ------------------------------------------------------------

template<T> T max(T a, T b) => a > b ? a : b
template<T> T min(T a, T b) => a < b ? a : b
template<T> T clamp(T v, T lo, T hi) => v < lo ? lo : (v > hi ? hi : v)
template<T> void swap(T & a, T & b) { T t = a; a = b; b = t }

int abs(int v)     => v < 0 ? -v : v
float abs(float v) => v < 0.0 ? -v : v

float sqrt(float x)   // newton's method, converges to double precision
{
    if (x <= 0.0) return 0.0
    let r = x
    for (let i = 0; i < 48; i++) r = 0.5 * (r + x / r)
    return r
}

float pow(float base, int e)
{
    let r = 1.0
    let neg = e < 0
    if (neg) e = -e
    while (e > 0) { r = r * base; e-- }
    return neg ? 1.0 / r : r
}

void assert(bool cond, char * msg)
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
char * read_file(char * path)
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
            buf = bigger
            cap = cap * 2
        }
    }
    close(fd)
    buf[total] = '\0'
    return buf
}

bool write_file(char * path, char * content)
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

dynlib_t load_dynamic_lib(char * path)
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

void __panic(char * msg)   // also used by --safe bounds / null checks
{
    eprint(concat("panic: ", msg))
    exit(134)
}

char * __symbol(int addr)
{
    let t = __func_table()
    if (t == null) return null
    for (let i = 0; ; i++)
    {
        let entry = t + i * 24
        let start = *(int *)entry
        if (start == 0) return null
        if (addr >= start && addr < *(int *)(entry + 8))
            return (char *)(*(int *)(entry + 16))
    }
    return null
}

void __on_crash(int sig, char * uc)
{
    let what = "fatal signal"
    if (sig == 11) what = "segmentation fault (invalid memory access)"
    if (sig == 8)  what = "arithmetic fault (division by zero?)"
    if (sig == 7)  what = "bus error"
    eprint(f"\n== {what} ==")

    // ucontext_t offsets on linux x86-64: gregs start at 40; RBP=10, RIP=16
    let rip = *(int *)(uc + 168)
    let rbp = *(int *)(uc + 120)

    let name = __symbol(rip)
    if (name != null) eprint(f"  at {name}")

    let depth = 0
    while (rbp > 4096 && depth < 64)
    {
        let ret = *(int *)(rbp + 8)
        if (ret == 0) break
        name = __symbol(ret)
        if (name != null) eprint(f"  by {name}")
        rbp = *(int *)rbp
        depth++
    }
    exit(128 + sig)
}

void __runtime_init()   // called by the runtime before main
{
    let entry = __crash_entry()
    if (entry == 0) return   // this target has no signal handling

    // struct sigaction { handler, flags, restorer, mask }
    int sa[4]
    sa[0] = entry
    sa[1] = 0x04000004       // SA_SIGINFO | SA_RESTORER
    sa[2] = __sigreturn_entry()
    sa[3] = 0
    syscall(13, 11, sa, 0, 8)   // rt_sigaction(SIGSEGV)
    syscall(13, 8, sa, 0, 8)    // SIGFPE
    syscall(13, 7, sa, 0, 8)    // SIGBUS
}

// resolve an exported function; call the result with __ccall(fn, args...)
char * load_dynamic_func(dynlib_t & lib, char * name)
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
