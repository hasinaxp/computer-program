# Library cheatsheet

Every public function in `lib/`. `std` is in every program automatically; the
others are modules: `ds` (data structures), `math`, `regex`, `thread`, `net`, `time`. `import
"time"` and call `time.now_utc()` (or `from "time" import now_utc`). Any function can be called UFCS style:
`v.push(3)` is `push(v, 3)`.

**Strings that come back are fresh**: a returned `char *` from `to_str`,
`concat`, `format`, `files.read`, `read_line`, `trim`, `replace` ... is yours to
`free` (or `defer free(s)`). A local initialized from one of them is freed
automatically when it goes out of scope.

---

## Modules and packages

```c
import "geometry"                  // geometry.cp: geometry.dist(a, b)
import "util" as u                 // u.f()
from "geometry" import dist        // dist(a, b)
import "geo"                       // a folder with _package.cp: a package
geo.shapes.area(s)                 // geo/shapes.cp, loaded on first use
from "geo" import shapes, area     // a submodule, a (re-exported) name
import "."    import ".shapes"    import ".."   // relative, inside a package
```

`cpc --manual` lists the standard libraries; `cpc --manual web` prints one's
manual (an example and every public name).

`_name` is private to its file, or to its package when it's in one.

## Builtins (in the compiler)

| call | what |
|---|---|
| `min(a, b, ...)` / `max(a, b, ...)` | any number of int / uint / float / char, mixed |
| `len(x)` | string length, `__len__(x)` for your types, `args.len` for a pack |
| `sizeof(T)` | compile-time size in bytes |
| `syscall(n, a...)` | raw linux system call, up to 6 arguments; returns the result or `-errno` |
| `to_str(x)` / `hash(x)` / `iter(x)` / `next(it)` | call `__str__` / `__hash__` / `__iter__` / `__next__` when the type has one |

```c
let hi = max(3, 9.5, 'a')        // 97.0
let n = len("hello")             // 5
syscall(39)                      // getpid
```

---

## SIMD vectors (in the compiler)

`f32x4 f64x2 i8x16 u8x16 i16x8 u16x8 i32x4 u32x4 i64x2 u64x2`: 16 bytes of
lanes, operated on with SSE. Operators work lane by lane; a number is splat
to every lane. Compares give a mask (`i32x4` for `f32x4`): -1 where true.

| call | what |
|---|---|
| `f32x4 v = {1, 2, 3, 4}` · `f32x4 v = 1.0` · `f32x4{1, 2}` · `(f32x4)x` | lanes in order / every lane / a literal / a splat or a lane by lane conversion |
| `v[i]` · `v.x .y .z .w` | a lane (an lvalue) |
| `+ - * / %` · `& \| ^ ~ << >>` · `== != < <= > >=` | lane by lane (bits and shifts: integer lanes; shift by one integer) |
| `min(a, b)` · `max(a, b)` · `abs(v)` · `sqrt(v)` | lane by lane |
| `sum(v)` · `min(v)` · `max(v)` · `dot(a, b)` | over the lanes: a scalar |
| `any(m)` · `all(m)` · `bitmask(m)` · `select(m, a, b)` | test a mask / its top bits as an int / pick a or b per lane |
| `shuffle(v, 3, 2, 1, 0)` · `swizzle(bytes, idx)` | constant lane order / a 16 entry byte table lookup (`pshufb`) |
| `*(f32x4 *)&a[i]` | load / store 16 bytes anywhere (unaligned is fine) |

```c
f32x4 a = {1, 2, 3, 4}
let b = a * 2.0 + a                     // [3, 6, 9, 12]
println(sum(b), b.max(), b[1])            // 30 12 6
let m = a > 2.0                         // i32x4 [0, 0, -1, -1]
println(any(m), select(m, a, 0.0))        // true [0, 0, 3, 4]
for (int i = 0; i + 4 <= n; i += 4)     // four floats per step
    *(f32x4 *)&y[i] = *(f32x4 *)&x[i] * k + *(f32x4 *)&y[i]
```

---

## Output

| function | what |
|---|---|
| `print(a, b, ...)` | each value like an f-string hole, space separated, no newline |
| `println(a, b, ...)` | the same, then `\n`. `println()`: an empty line |
| `eprint(a, ...)` / `eprintln(a, ...)` | the same, to stderr |
| `write(s)` / `write(buf, n)` | raw stdout: no newline, no formatting. `bytes<N>` works too |
| `putstr(s)` | a string to stdout, no newline |
| `flush()` | push buffered stdout out now (also done at exit and before stderr output) |
| `system(cmd)` | run a shell command and wait: its exit code (`system("ls -l")`) |

```c
println("x =", 3, 2.5, true)       // x = 3 2.500000 true
println(f"{name:-10}|{score:6.2}") // left aligned in 10, width 6 with 2 decimals
print("no newline ")             // stays on the same line
eprintln("error:", code)          // to stderr
```

stdout is buffered when it is a file or a pipe and line by line on a terminal.

## Input

| function | what |
|---|---|
| `read_line()` | the next line of stdin without the line break (fresh), `null` at end of input |

```c
write("name? ")
let name = read_line()           // the prompt shows first: stdout is flushed
if (name) println(f"hi {name}")
```

---

## Formatting and conversion

| function | what |
|---|---|
| `to_str(x)` | `int`, `uint`, `float`, `bool`, `char`, `byte`, a string (copy), or your type's `__str__` |
| `format(x, spec)` | `x` formatted like `{x:spec}` |
| `hex(v)` | `uint` as lowercase hex with `0x` |
| `parse_int(s)` | `" -42 "`: a `RESULT<int>`, `INVALID` unless all of it is a number that fits |
| `parse_float(s)` | `"1.5e3"`, `"-0.25"`, `" 42 "`: a `RESULT<float>`, same rule |

Format specs (f-string `{x:spec}` and `format`):

| spec | meaning |
|---|---|
| `8` | width 8, right aligned |
| `-8` | width 8, left aligned |
| `08` | zero padded (the sign stays in front) |
| `8.2` | width 8, 2 decimals (floats) |
| `.5` | strings: at most 5 characters |

```c
let s = format(42, "05")         // "00042"
let h = hex(255u)                // "0xff"
let n = parse_int("-17")         // -17 (a bad number would stop the program)
let f = parse_float("2.5e2")     // 250.0
let k = parse_int("abc").or_else(0)   // 0
```

---

## Strings

`char *` / `const char *`, zero terminated.

| function | what |
|---|---|
| `len(s)` | length in bytes |
| `str_eq(a, b)` | equal contents |
| `concat(a, b)` | fresh `a + b` |
| `substr(s, start, count)` | fresh copy of `count` bytes from `start` |
| `starts_with(s, prefix)` / `ends_with(s, suffix)` | |
| `index_of(s, c)` | first index of char `c`, or -1 |
| `index_of(s, sub, from = 0)` | first index of `sub` at or after `from`, or -1 |
| `contains(s, sub)` | `index_of(s, sub) >= 0` |
| `trim(s)` | fresh, without leading / trailing whitespace |
| `to_upper(s)` / `to_lower(s)` | fresh, ASCII |
| `replace(s, from, to)` | fresh, every occurrence replaced |

String protocol: `for (let c in s)` walks the chars, `"ab" in s` and `'a' in s`
search. Splitting and joining make vectors, so they live in `ds` (`ds.split`,
`ds.join`).

```c
let line = "  a,b,c  "
let t = trim(line)                       // "a,b,c"
println(replace("aXbX", "X", "-"))         // a-b-
if ("b," in t) println(index_of(t, "b"))   // 2
println(to_upper("hey"))                   // HEY
```

---

## Memory

| function | what |
|---|---|
| `alloc(n)` / `allocate(n)` | `n` zeroed bytes from the heap |
| `free(p)` | give a block back (`null` is fine; anything not from `alloc` stops the program) |
| `realloc(p, n)` | resize keeping the contents; new bytes read as zero; `null` p: a fresh block |
| `memcpy(dst, src, n)` | copy `n` bytes |
| `memset(p, value, n)` | fill `n` bytes |
| `memmove(dst, src, n)` | copy `n` bytes; the regions may overlap |
| `memcmp(a, b, n)` | compare `n` bytes as unsigned: `< 0`, `0`, `> 0` |
| `mem_eq(a, b, n)` | do `n` bytes match |
| `alloc_pages(n)` / `free_pages(p, n)` | whole pages straight from the OS (mmap / VirtualAlloc) |

```c
let buf = alloc(256)
defer free(buf)
memcpy(buf, "hi", 3)
buf = realloc(buf, 1024)
```

The heap is thread safe once a second thread exists.

Compile-time checks (no runtime cost): double free, use after free, leaks, and
dangling borrows: a pointer or view into `v` (`&v[i]`, `ds.view(v)`, `v.slice(..)`)
can't be used after `v` is moved (`push`, `insert`, `reserve`, `set`), freed, or
out of scope, and can't be returned or stored in a global past `v`'s life.

```c
let p = &v[0]
v.push(1)             // may reallocate
println(*p)           // error: 'p' is dangling: it points into 'v', whose items may have moved in push()
p = &v[0]             // fresh again

for (let i in 0..5)   // 0 1 2 3 4
for (let i in 5..0)   // 5 4 3 2 1: a > b counts down (end excluded)
for (let i in lo..hi) // any integer variables; the direction is picked at run time
```

---

## Generic helpers

| function | what |
|---|---|
| `min(...)`, `max(...)` | any count of numbers (built in) |
| `clamp(v, lo, hi)` | any `T` with `<` |
| `swap(a, b)` | swap two `T&` |
| `abs(x)` | `int` or `float` |
| `assert(cond, msg)` | prints `assertion failed: msg` to stderr and exits 1 |

```c
let r = clamp(x, 0, 255)
assert(r >= 0, "never negative")
```

---

## Time (std)

| function | what |
|---|---|
| `time_ms()` | monotonic milliseconds (for measuring) |
| `now()` | `uint` nanoseconds since the unix epoch |
| `sleep_ms(ms)` | |

```c
let t0 = time_ms()
work()
println(f"took {time_ms() - t0} ms")
```

---

## Errors

Functions that can fail return `RESULT<T>`: `OK(value)` or `ERR(ERROR)`.
**Ignore it and write C**: used as a plain value, it is the value, and an
error stops the program (`panic: unhandled error: not found (at a.cp:3)`).
Handle it only where you want to.

```c
let text = files.read("a.txt")            // char *: a missing file stops the program
int n = parse_int(s) + 1                  // arithmetic, passing, returning: the value
files.write("b.txt", text)                // ignored: an error still stops the program

println(parse_int("x"))                     // error: invalid
let v = parse_int("x").or_else(0)         // fallback
RESULT<int> fd = open("c.txt", "r")       // a declared RESULT keeps the error
if (!fd) println(f"failed: {fd.error()}")   // failed: not found
if (fd.error() == NOT_FOUND) ...
match (fd) { OK(f) => println(f"fd {f}"), ERR(e) => println(message(e)) }

RESULT<int> add(char * a, char * b) => OK(parse_int(a)? + parse_int(b)?)  // ?: pass it up
```

| | |
|---|---|
| `ERROR` | `NOT_FOUND EXISTS DENIED INVALID EOF TIMEOUT CLOSED NO_MEMORY OS(code)` |
| `OPTION<T>` | `SOME(value)` / `NONE`: the same rules |
| `if (r)` / `r.error()` / `e == X` | test, get, compare |
| `or_else(r, x)` / `unwrap(r)` | value or fallback / value or stop |
| `message(e)` | `"not found"` (static) |
| `os_error(-2)` / `os_result(n)` | errno to `ERROR` / raw result to `RESULT<int>` |

Raw calls stay C style (negative errno): `syscall`, `open(path, flags, perm)`, `read`, `write`, `close`.

---

## Files and raw io

| function | what |
|---|---|
| `files.read(path)` | `import "files"`. `RESULT<char *>`: the whole file as a fresh string |
| `files.write(path, content, size = 0)` | create / truncate and write it: `size` bytes, or up to the terminating 0 when 0; `RESULT<int>` (bytes) |
| `files.append(path, content, size = 0)` | the same at the end of the file (created when missing) |
| `files.replace(path, old, new, all = false)` | edit in place, llm style: `old` must appear exactly once (`NOT_FOUND` / `INVALID` otherwise), or every one with `all`; `RESULT<int>` (count) |
| `files.open(path, mode)` | fopen style modes `"r" "w" "a" "r+" "w+" "a+"`; `RESULT<int>` (the fd) |
| `open(path)` | read only |
| `open(path, flags, mode)` | raw flags: `O_RDONLY O_WRONLY O_RDWR O_CREAT O_EXCL O_TRUNC O_APPEND` |
| `read(fd, buf, n)` / `write(fd, buf, n)` / `close(fd)` | raw; bytes moved or a negative error |
| `seek(fd, offset, whence)` / `tell(fd)` | `SEEK_SET SEEK_CUR SEEK_END`; the new position or a negative error. `seek(fd, 0, SEEK_END)` is the size |
| `files.exists(p)` `files.size(p)` `files.truncate(p, n = 0)` `files.delete(p)` `files.copy(a, b)` `files.move(a, b)` | the usual file operations, `RESULT`s but `exists` |
| `files.directory.create(p, all = false)` `.remove(p, all = false)` `.exists(p)` `.list(p)` `.walk(p)` `.current()` `.set_current(p)` | directories: `list` / `walk` give a sorted `RESULT<ds.vector<char *>>` |
| `files.path.join normalize absolute relative filename basename extension dirname` | path strings, fresh, no disk access |
| `files.path.exists metadata permissions set_permissions is_file is_directory is_symlink symlink canonicalize` | what is at a path |
| `files.temp_dir()` | fresh string: `$TMPDIR` or `/tmp` (windows: `GetTempPathW`), no trailing separator |

```c
import "files"
files.write("notes.txt", "one\n")
let fd = files.open("notes.txt", "a")
write(fd, "two\n", 4)
close(fd)
let text = files.read("notes.txt")     // "one\ntwo\n"
```

---

## Processes

| function | what |
|---|---|
| `argc()` / `arg(i)` | command line arguments (`arg(0)` is the program) |
| `exit(code)` / `process_exit(code)` | end the process (output flushed, every thread ends) |

child processes: `import "process"` (lib/process.cp)

| function | what |
|---|---|
| `process.id()` | |
| `process.parent_id()` | the parent's pid |
| `process.spawn(path, args...)` | run a child (searched in `$PATH` without a `/`); `RESULT<int>`: its pid (`NOT_FOUND`: no such program) |
| `process.wait(pid)` | `RESULT<int>`: its exit code, `128 + n` when signal n ended it |
| `process.terminate(pid)` | SIGTERM (windows: ends it; wait reports 143); `RESULT<int>` |
| `process.kill(pid)` | SIGKILL, which it can't refuse (wait reports 137, windows too); `RESULT<int>` |
| `process.exit_code(pid)` | without blocking: `OK(exit code)` once it ended (reaped then), `OS(11)` "try again" while it runs |
| `process.spawn_io(in, out, err, path, args...)` | spawn with the child's stdin / stdout / stderr from these fds (`-1`: ours) |
| `process.output(path, args...)` | run and wait; `RESULT<char *>`: its stdout |
| `process.exec(path, args...)` | replace this program (POSIX exec); only returns on failure. windows: runs it and exits with its code |

```c
import "process"

for (let i in 1..argc()) println(arg(i))
let pid = process.spawn("ls", "-l", "/tmp")
println("exit code", process.wait(pid))
```

---

## C functions (`extern`, in the compiler)

```c
extern "c" {                                   // libc ("m" libm, "z" libz, "./my.so", "libfoo.a", "user32")
    int32 printf(const char * fmt, ...)        // C varargs
    uint c_strlen(const char * s) as "strlen"  // as: the C name
    void qsort(void * base, uint n, uint size, extern fn(const void *, const void *) -> int32 cmp)
}
extern "m" float cos(float x)                  // one declaration: no braces

int32 cmp(const void * a, const void * b) => (int32)(*(int *)a - *(int *)b)
qsort(xs, 4u, 8u, cmp)                         // a .cp function as a C callback
```

| C | .cp |
|---|---|
| `int` / `unsigned` / `short` / `signed char` | `int32` / `uint32` / `int16` / `int8` |
| `long long`, `size_t` (linux `long`) | `int`, `uint` |
| `double` / `float` | `float` / `float32` |
| `struct` by value | a struct with the same fields (C layout) |
| function pointer | `extern fn(A, B) -> R` |

Shared libraries are found and checked at compile time (a missing function is
an error) and bound by the system loader. `.a` / `.o` files are linked into the
executable by cpc. No `extern` library: a static program without libc.

## Dynamic libraries (loaded at run time)

| function | what |
|---|---|
| `load_dynamic_lib(path)` | `dynlib`; `if (!lib)` on failure. linux: `dlopen`; windows: `LoadLibrary` |
| `load_dynamic_func(lib, name)` | the exported function's address (`void *`), or `null`: cast it to its `extern fn` type |
| `dynamic_error()` | why the last load failed |

```c
let lib = load_dynamic_lib("./libadd.so")
if (!lib) println(dynamic_error())
let add = (extern fn(int, int) -> int)load_dynamic_func(lib, "add")
println(add(2, 3))                       // 5
```

---

## import "math"

Floats, random numbers and big integers. Everything is `math.name`.

| function | what |
|---|---|
| `math.sqrt(x)` | one instruction, correctly rounded (0 for x <= 0) |
| `math.cbrt(x)` / `math.hypot(x, y)` | cube root / `sqrt(x² + y²)` without overflow |
| `math.pow(base, int e)` / `math.pow(x, float y)` | by squaring / general |
| `exp`, `log`, `log2`, `log10` | `log` is natural |
| `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2(y, x)` | radians |
| `sinh`, `cosh`, `tanh` | |
| `floor`, `ceil`, `trunc`, `round`, `fmod(a, b)` | `round`: halves away from zero |
| `math.gcd(a, b)` / `math.lcm(a, b)` | `int` |
| `math.PI` `TAU` `E` `SQRT2` `LN2` `LN10` | constants |
| `math.inf()`, `math.nan()`, `is_nan(x)`, `is_inf(x)` | |
| `math.seed(n)` | fix the sequence (`uint`); otherwise seeded from the clock |
| `math.rand()` | `uint`: 64 random bits (xorshift64, not for secrets) |
| `math.random()` | `float` in `[0, 1)` |
| `math.rand_range(lo, hi)` / `math.uniform(lo, hi)` | `int` / `float` in `[lo, hi)` |

```c
import "math"

let d = math.sqrt(dx * dx + dy * dy)
let a = math.atan2(1.0, 1.0) * 180.0 / math.PI   // 45.0
math.seed(42u)                                   // the same rolls every run
let die = math.rand_range(1, 7)                  // 1..6
```

### math.bigint: arbitrary precision integers

Frees its memory when it goes out of scope; `let b = a` moves `a` (use
`a.clone()` for a second copy). Temporaries are fine: `a + b * c`.

| function | what |
|---|---|
| `math.big(42)` / `math.big("-123456789012345678901234567890")` | from an `int` / decimal text (panics on bad text) |
| `a + b`, `a - b`, `a * b`, `a / b`, `a % b`, `-a` | `/` `%` truncate like `int` (`-7 / 2` is -3); either side may be an `int` |
| `==` `!=` `<` `<=` `>` `>=`, `a += b` ... | with a bigint or an `int` |
| `math.pow(a, n)` | `n >= 0`, by squaring |
| `math.divmod(a, b, q, r)` | both at once, into `q` and `r` |
| `math.abs(a)`, `a.clone()` | new values |
| `a.to_int()` | the low 64 bits |
| `a.is_zero()`, `a.sign()` (-1 / 0 / 1), `a.digits()` | |
| `println(a)`, `f"{a}"`, `to_str(a)` | decimal |

```c
let f = math.big(1)
for (let i in 1..31) f *= i
println(f, f.digits())                         // 265252859812191058636308480000000 33
let p = math.pow(math.big(2), 200)
println(p / f, p % 1000007, -f < 0)
```

---

## import "ds": data structures and algorithms

Not part of std. Every container frees its memory when it goes out of scope,
and speaks the protocol: `for-in`, `len(c)`, `x in c`, `if (c)`, `println(c)`.
`println(c)` only borrows it. Methods are UFCS: `v.push(1)` is `ds.push(v, 1)`.

### Strings and vectors

| function | what |
|---|---|
| `ds.split(s, sep)` | `ds.vector<char*>` of fresh parts: free them with `free_all` |
| `ds.join(parts, sep)` | fresh string from a `ds.vector<char*>` |
| `ds.free_all(v)` / `v.free_all()` | free every string in the vector, then empty it |

```c
import "ds"

let parts = ds.split("a,b,c", ",")      // ["a", "b", "c"]
defer parts.free_all()
println(ds.join(parts, " | "))            // a | b | c
```

### ds.vector<T>: growable array

Freed when it goes out of scope (it has `_on_destroy`: a copy out of a local
moves it). Elements are plain bytes: strings inside are not freed with it
(use `ds.free_all`).

| function | what |
|---|---|
| `ds.vector<T>{}` | empty |
| `v.push(x)` / `v.pop()` | append / remove and return the last |
| `v[i]` | element `i` (a reference: assignable) |
| `v.count` / `len(v)` | |
| `v.last()` | the last element |
| `v.insert(i, x)` / `v.remove_at(i)` | keep the order |
| `v.clear()` | count to 0, keeps the buffer |
| `v.reserve(n)` | room for `n` without regrowing |
| `v.sort()` / `v.sort(less)` | by `<` / by `fn(T, T) -> bool` |
| `v.reverse()` | in place |
| `v.find(x)` | first index of `x`, or -1 |
| `v.binary_search(x)` | `v` sorted by `<`: an index of `x`, or -1 |
| `x in v`, `if (v)`, `println(v)`, `for (let& x in v)` | `[1, 2, 3]` when printed |

```c
let v = ds.vector<int>{}
for (let i in 0..5) v.push(i * i)
v[0] = 7
v.sort((int a, int b) => a > b)       // descending
for (let& x in v) x += 1
println(v, len(v), 9 in v)               // [17, 10, 8, 5, 2] 5 false
```

### ds.hashmap<K, V>: hash map

String keys are copied in and freed with the map. Other key types need
`uint __hash__(K)` and `==` (or `bool key_eq(K, K)`).

| function | what |
|---|---|
| `ds.hashmap<K, V>{}` | empty |
| `m.set(k, v)` | insert or overwrite |
| `m[k]` | a reference; inserts a zero value when missing (`m["a"] += 1` counts) |
| `m.get(k)` | `V*`, `null` when missing |
| `m.get(k, fallback)` | `V`, the fallback when missing |
| `m.has(k)` / `k in m` | |
| `m.remove(k)` | `true` when it was there |
| `m.count` / `len(m)`, `if (m)`, `println(m)` | `{"a": 1, "b": 2}` when printed |
| `for (let k in m)` | the keys, in table order |

```c
let counts = ds.hashmap<char *, int>{}
for (const let& w in ds.split("a b a c a", " ")) counts[w] += 1
println(counts["a"], counts.get("z", 0)) // 3 0
for (let k in counts) println(k, counts[k])
```

### ds.data_view<T>: a borrowed slice

`{items, count}` over memory something else owns. Copying it copies the
pointer, nothing is freed with it. Valid while its owner is alive and not
resized (a growing vector moves its items). Writes through it change the owner.

| function | what |
|---|---|
| `ds.view(p, n)` / `ds.view(v)` / `ds.view("text")` | `n` elements at `p` / a whole vector / a string (`data_view<char>`) |
| `d.slice(lo, hi)` / `v.slice(lo, hi)` | elements `[lo, hi)`, as a view (panics out of range) |
| `d[i]` | element `i` (a reference; bounds checked) |
| `d.count` / `len(d)`, `x in d`, `if (d)`, `for (let& x in d)`, `println(d)` | |
| `d == e` / `d != e` | same elements |
| `d.find(x)` / `d.binary_search(x)` | an index, or -1 |
| `d.starts_with(e)` / `d.ends_with(e)` | `e` a view |
| `d.sort()` / `d.sort(less)` / `d.reverse()` | in place, in the owner |
| `d.to_vector()` | an owning copy |
| `to_str(d)` | `data_view<char>`: a fresh string; `println(d)` prints the text |
| `ds.split_view(s, sep)` | `ds.vector<data_view<char>>` of views into `s` (a string or a view): nothing to free per part |

```c
let v = ds.vector<int>{}
for (let i in 0..6) v.push(6 - i)          // [6, 5, 4, 3, 2, 1]
let mid = v.slice(1, 5)
mid.sort()                                 // sorts v's middle in place
println(v, mid, mid[0])                      // [6, 2, 3, 4, 5, 1] [2, 3, 4, 5] 2

int arr[4] = {1, 2, 3, 4}
println(ds.view(arr, 4).ends_with(ds.view(arr + 2, 2)))   // true

for (let f in ds.split_view("name=ada;age=36", ";")) {
    let kv = ds.split_view(f, "=")         // a view splits too
    println(kv[0], kv[1])                    // name ada, then age 36
}
```

### ds.hashset<T>: hash set

Same key rules as `ds.hashmap`: strings are copied in and freed with the set.

| function | what |
|---|---|
| `ds.hashset<T>{}` | empty |
| `s.add(x)` | `true` when `x` was not there yet |
| `s.has(x)` / `x in s` | |
| `s.remove(x)` | `true` when it was there |
| `a.union_with(b)` / `a.intersect_with(b)` / `a.subtract(b)` | change `a` in place |
| `a.is_subset(b)` | every element of `a` is in `b` |
| `s.clear()` | |
| `s.count` / `len(s)`, `if (s)`, `for (let x in s)`, `println(s)` | `{1, 2, 3}` when printed, table order |

```c
let seen = ds.hashset<char *>{}
for (const let& w in ds.split("a b a c", " "))
    if (!seen.add(w)) println("repeat:", w)   // repeat: a
let other = ds.hashset<char *>{}
other.add("a"); other.add("z")
seen.intersect_with(other)
println(seen)                                 // {"a"}
```

### ds.deque<T>: double-ended queue

A ring buffer: O(1) at both ends and by index, one block freed with it.
Elements are plain bytes, as in `ds.vector`.

| function | what |
|---|---|
| `ds.deque<T>{}` | empty |
| `d.push_back(x)` / `d.push_front(x)` | |
| `d.pop_back()` / `d.pop_front()` | remove and return (panics when empty) |
| `d.front()` / `d.back()` | a `T*` to the first / last value |
| `d[i]` | element `i` from the front (a reference; bounds checked) |
| `d.clear()` | |
| `d.count` / `len(d)`, `x in d`, `for (let& x in d)`, `println(d)` | |

```c
let q = ds.deque<int>{}               // a bfs queue
q.push_back(1)
while (q) {
    let n = q.pop_front()
    if (n < 8) { q.push_back(n * 2); q.push_back(n * 2 + 1) }
}
q.push_back(2); q.push_front(1)
println(q, q[1], *q.back())             // [1, 2] 2 2
```

---

## import "regex"

Python's `re` syntax: `. [a-z] [^0-9] \d \w \s \b ^ $ ( ) (?: ) | * + ? {n,m}`,
lazy `*? +? ??`, `(?i)` first to ignore case. No backreferences. Never
exponential: at most pattern × text steps.

| function | what |
|---|---|
| `regex.compile(pat)` | a `regex.pattern`; a bad pattern stops the program |
| `regex.is_valid(pat)` | check a pattern from a user first |
| `re.search(s)` / `re.search(s, from)` | a `regex.found`: `if (m)` `m.group(i)` `m.start(i)` `m.end(i)` `println(m)` |
| `re.test(s)` / `re.full(s)` | matches somewhere / matches all of `s` |
| `for (let m in re.matches(s))` | every match |
| `re.find_all(s)` / `re.count(s)` | matched texts (`free_all`) / how many |
| `re.replace(s, with)` | `\1`..`\9`, `\0` in `with` insert groups |
| `re.split(s)` | the text between matches (`free_all`) |
| `regex.test(pat, s)` / `regex.replace(pat, s, with)` | one-off |

```c
import "regex"

let email = regex.compile("(\\w+)@(\\w+)\\.com")
let m = email.search("mail bob@example.com")
if (m) println(m.group(1), m.start())               // bob 5
println(regex.replace("\\s+", "a   b  c", " "))        // a b c
println(regex.compile("[,;]\\s*").split("a, b;c"))     // ["a", "b", "c"]
```

## import "thread"

| function | what |
|---|---|
| `thread.spawn(f, arg)` | run `f(arg)` (`fn(int) -> void`) on a new kernel thread: `thread.thread` |
| `thread.join(t)` | wait for it to finish |
| `thread.detach(t)` | let it run on its own: its stack goes back when it ends; can't be joined after |
| `thread.yield()` | give the rest of the time slice to another ready thread |
| `thread.id()` | the calling thread's id (gettid / GetCurrentThreadId) |
| `sleep_ms(ms)` | (std) sleep the calling thread |
| `thread.mutex` | `{0}` is unlocked |
| `m.lock()` / `m.unlock()` | no system call unless contended |
| `m.try_lock()` | take it if free, without waiting: `bool` |
| `thread.condition` | `{0}`: a condition variable |
| `c.wait(m)` | give up `m` (held), sleep until notified, take `m` again. may wake without a notify: wait in a loop |
| `c.notify_one()` / `c.notify_all()` | wake one / every waiter |

```c
import "thread"

thread.mutex m = {0}
int counter

void worker(int id) { for (let i in 0..1000) { m.lock(); counter++; m.unlock() } }

int main()
{
    thread.thread ts[4]
    for (let i in 0..4) ts[i] = thread.spawn(worker, i)
    for (let& t in ts) thread.join(t)
    println(counter)                     // 4000
    return 0
}
```

## import "net"

IPv4 TCP and UDP; hosts are names (`/etc/hosts`, DNS) or dotted quads.

| function | what |
|---|---|
| `net.tcp_listen(port, backlog = 16, host = "0.0.0.0")` | listening fd (port 0: the kernel picks) |
| `net.tcp_accept(fd)` | block for a client: the connection fd |
| `net.tcp_connect(host, port, timeout_ms = 0)` | connected fd |
| `net.udp_bind(port = 0, host = "0.0.0.0")` | udp fd |
| `net.send_to(fd, host, port, s)` · `net.recv_from(fd, buf, n, from)` | one datagram (`from`: a `net.address`) |
| `net.send_str(fd, s)` · `net.send_all(fd, buf, n)` | write all of it |
| `net.recv(fd, buf, n)` · `net.recv_exact(fd, buf, n)` | what arrives (0: closed) · exactly n bytes |
| `net.recv_line(fd)` · `net.recv_str(fd)` · `net.recv_all(fd)` | a line · one read · until close (fresh strings) |
| `net.close_write(fd)` | done sending (the peer reads the end) |
| `net.set_timeout(fd, ms)` · `net.set_nodelay(fd)` | `TIMEOUT` after ms · Nagle off |
| `net.wait_readable(fd, ms = -1)` | data / client / close ready? (false on timeout) |
| `net.peer(fd)` · `net.local(fd)` · `net.sock_port(fd)` | `net.address { ip, port }` · local port |
| `net.resolve(host)` · `net.parse_ip(s)` · `net.ip_str(ip)` | name → ip int → `"1.2.3.4"` |
| `net.reader_of(fd)` | buffered: `rd.read_line()` `rd.read_exact(buf, n)` `rd.read_all()` |
| `net.poll(fds, n, ms = -1)` | many sockets: `net.pollfd { fd, events, ready }`, `net.READ` / `net.WRITE` |
| `net.set_blocking(fd, on)` · `set_keepalive` · `set_broadcast` · `set_option` | options |

All of these return a `RESULT` (see Errors): `let fd = net.tcp_listen(0)` is the fd, or stops the program.

Sockets are fds: `read`, `write` and `close` work on them (windows too).

```c
import "net"

let fd = net.tcp_listen(0)
let c = net.tcp_connect("localhost", net.sock_port(fd))
let s = net.tcp_accept(fd)
net.send_str(c, "ping\n")
println(net.recv_line(s), net.peer(s))   // ping 127.0.0.1:41234
char buf[64]
net.set_timeout(s, 100)
println(net.recv(s, buf, 64))            // error: timed out
close(c); close(s); close(fd)
```

## import "web"

HTTP/1.1 (no https): `web.request` is the client, `web.http_server` the server.

| function | what |
|---|---|
| `request.get(url)` · `request.post(url, body, type)` · `request.send(method, url, body, headers)` | `request.response { status, reason, headers, body, size }`; `r.header(name)` |
| `request.fetch(url)` | the body; 4xx / 5xx is an error |
| `http_server.serve(port, handler)` | `void handler(http_server.req & q)`, a thread per connection |
| `q.reply(status, body, type)` · `q.redirect(url)` · `q.param(name)` · `q.header(name)` | answer / read a request (`q.method q.path q.query q.body`) |
| `web.parse_url` · `web.url_encode` / `url_decode` · `web.query_value` · `web.status_text` | shared helpers |

```c
import "web"
from "web" import request, http_server

println(request.fetch("http://example.com/"))
void hi(http_server.req & q) => q.reply(200, "hi\n")
http_server.serve(8080, hi)
```

## import "pipe"

| function | what |
|---|---|
| `pipe.create()` | `pipe.pipe { read_fd, write_fd }` (`try_create()`: a `RESULT`) |
| `p.write(s)` / `p.write(buf, n)` | all of it; `CLOSED` when no reader is left |
| `p.read(buf, n)` | `RESULT<int>`, 0 at the end of input |
| `p.read_all()` / `p.read_line()` | a fresh string / `OPTION<char *>`, `NONE` at the end |
| `p.close_read()` / `p.close_write()` / `p.close()` | |

```c
import "pipe"
import "process"

let out = pipe.create()
let pid = process.spawn_io(-1, out.write_fd, -1, "ls", "-l")
out.close_write()                        // our copy: else read_all never ends
println(out.read_all())
process.wait(pid)
println(process.output("ls", "-l"))        // the same in one call
```

## import "signal"

`signal.HUP INT QUIT KILL USR1 USR2 PIPE ALRM TERM CHLD CONT STOP WINCH`

| function | what |
|---|---|
| `signal.register(sig, handler)` | run `handler(int sig)` when it comes (keep it small: set a flag, `exit`) |
| `signal.ignore(sig)` / `signal.restore(sig)` | ignore it / the default action again |
| `signal.catch(sig)` / `signal.caught(sig)` | count it / how many since the last look |
| `signal.wait(sig)` | block until it comes |
| `signal.raise(sig)` / `signal.send(pid, sig)` | to this program / to another |
| `signal.name(sig)` | `"SIGINT"` |

```c
import "signal"

signal.catch(signal.INT)
while (!signal.caught(signal.INT)) work()    // Ctrl-C ends the loop
signal.ignore(signal.PIPE)                   // a closed pipe: ERR(CLOSED)
```

## import "time"

Wall clock time is UTC.

| function | what |
|---|---|
| `time.time_unix()` / `time.time_unix_ms()` | seconds / ms since 1970-01-01 |
| `time.time_ns()` | monotonic nanoseconds (measuring) |
| `time.datetime` | `year month day hour minute second` |
| `time.now_utc()` | `datetime` now |
| `time.datetime_from_unix(secs)` / `time.unix_from_datetime(dt)` | convert |
| `time.day_of_week(secs)` | 0 = sunday ... 6 = saturday |
| `time.weekday_name(dow)` | `"sunday"` ... |
| `println(dt)` / `f"{dt}"` | `2026-09-18 12:30:00` |
| `time.timer_start()` | a `timer` |
| `elapsed_ns(t)` / `elapsed_ms(t)` / `elapsed_s(t)` / `restart(t)` | |

```c
import "time"

let now = time.now_utc()
println(now, time.weekday_name(time.day_of_week(time.time_unix())))
let t = time.timer_start()
work()
println(f"{t.elapsed_ms():.3} ms")
```

---

## import "nums": tensors (numpy / pytorch style)

`nums.tensor<T>`: an n-d array of any number type, cpu only, SIMD for
float32 / float, threaded matmul. Views (`reshape transpose slice t[i]` ...)
share the buffer; `clone` copies. Shapes broadcast like numpy.
`cpc --manual nums.tensor` lists every name.

| call | what |
|---|---|
| `nums.zeros(2, 3)` · `ones` · `full(v, ...dims)` · `rand` · `randn` | new tensors (float; `full`'s type is `v`'s) |
| `nums.arange(n)` · `arange(lo, hi, step)` · `linspace(a, b, n)` · `eye(n)` · `array(1.0, 2, 3)` | ranges, identity, from values |
| `t.shape[i]` · `t.ndim` · `t.size` · `len(t)` · `t.shape_str()` | shape |
| `t.at(i, j) = x` · `t.item()` · `t.fill(v)` · `nums.assign(dst, src)` | elements, in place |
| `t.reshape(2, -1)` · `t.transpose()` · `t.permute(2, 0, 1)` · `t.slice(dim, lo, hi)` · `t[i]` | views |
| `t.unsqueeze(0)` · `t.squeeze()` · `t.expand(4, 3)` · `t.contiguous()` · `t.clone()` | views / copies |
| `a + b` · `a * 2.0` · `1.0 - a` · `a += b` · `-a` | elementwise, broadcasting |
| `t.exp()` `log sqrt abs relu sigmoid tanh square sin cos` · `nums.pow(t, 2.0)` · `t.clamp(lo, hi)` · `t.map(f)` | math |
| `a > 0.5` (a `tensor<bool>`) · `nums.where(m, a, b)` · `any all count_nonzero equal allclose` | masks |
| `t.sum()` · `t.sum(dim, keepdim)` · `mean max min prod var std argmax argmin norm` | reductions |
| `a @ b` · `nums.matmul(a, b)` · `nums.dot(x, y)` · `nums.outer(x, y)` · `nums.set_threads(n)` | linear algebra |
| `t.to_float()` · `to_float32` · `to_int` · `t.cast((int8)0)` | conversions |

```c
import "nums"
import "math"

math.seed(1)
let x = nums.randn(64, 784).to_float32()          // a batch
let w = nums.randn(784, 10).to_float32() * (float32)0.01
let logits = (x @ w).relu()
println(logits.shape_str(), logits.argmax(1)[0], logits.mean())
let m = nums.arange(12).reshape(3, 4)
m[0].fill(0)                                       // a view: writes into m
println(m, m.sum(0), m > 5)
```
