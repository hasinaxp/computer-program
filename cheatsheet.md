# Library cheatsheet

Every public function in `lib/`. `std` is in every program automatically; the
others are modules: `ds` (data structures), `thread`, `net`, `time`. `import
"time"` and call `time.now_utc()` (or `from "time" import now_utc`). Any function can be called UFCS style:
`v.push(3)` is `push(v, 3)`.

**Strings that come back are fresh**: a returned `char *` from `to_str`,
`concat`, `format`, `read_file`, `read_line`, `trim`, `replace` ... is yours to
`free` (or `defer free(s)`). A local initialized from one of them is freed
automatically when it goes out of scope.

---

## Builtins (in the compiler)

| call | what |
|---|---|
| `min(a, b, ...)` / `max(a, b, ...)` | any number of int / uint / float / char, mixed |
| `len(x)` | string length, `__len__(x)` for your types, `args.len` for a pack |
| `sizeof(T)` | compile-time size in bytes |
| `syscall(n, a...)` | raw linux system call, up to 6 arguments; returns the result or `-errno` |
| `__ccall(fn, a...)` | call a C function (platform C ABI), e.g. from `load_dynamic_func` |
| `to_str(x)` / `hash(x)` / `iter(x)` / `next(it)` | call `__str__` / `__hash__` / `__iter__` / `__next__` when the type has one |

```c
let hi = max(3, 9.5, 'a')        // 97.0
let n = len("hello")             // 5
syscall(39)                      // getpid
```

---

## Output

| function | what |
|---|---|
| `print(a, b, ...)` | each value like an f-string hole, space separated, then `\n`. `print()`: an empty line |
| `print<fd>(a, ...)` | the same to a file descriptor: `print<2>("oops", code)` |
| `eprint(s)` | a line to stderr |
| `write(s)` / `write(buf, n)` | raw stdout: no newline, no formatting. `bytes<N>` works too |
| `write<fd>(s)` / `write<fd>(buf, n)` | raw output to `fd` |
| `putstr(s)` | a string to stdout, no newline |
| `flush()` | push buffered stdout out now (also done at exit and before stderr output) |

```c
print("x =", 3, 2.5, true)       // x = 3 2.500000 true
print(f"{name:-10}|{score:6.2}") // left aligned in 10, width 6 with 2 decimals
write("no newline ")             // stays on the same line
print<2>("error:", code)         // to stderr
```

stdout is buffered when it is a file or a pipe and line by line on a terminal.

## Input

| function | what |
|---|---|
| `read_line()` | the next line of stdin without the line break (fresh), `null` at end of input |

```c
write("name? ")
let name = read_line()           // the prompt shows first: stdout is flushed
if (name) print(f"hi {name}")
```

---

## Formatting and conversion

| function | what |
|---|---|
| `to_str(x)` | `int`, `uint`, `float`, `bool`, `char`, `byte`, a string (copy), or your type's `__str__` |
| `format(x, spec)` | `x` formatted like `{x:spec}` |
| `hex(v)` | `uint` as lowercase hex with `0x` |
| `parse_int(s)` | leading `-` and digits, stops at the first non-digit |
| `parse_float(s)` | `"1.5e3"`, `"-0.25"`, `"  42"`: skips leading spaces |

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
let n = parse_int("-17")         // -17
let f = parse_float("2.5e2")     // 250.0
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
print(replace("aXbX", "X", "-"))         // a-b-
if ("b," in t) print(index_of(t, "b"))   // 2
print(to_upper("hey"))                   // HEY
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
| `mem_eq(a, b, n)` | do `n` bytes match |
| `alloc_pages(n)` / `free_pages(p, n)` | whole pages straight from the OS (mmap / VirtualAlloc) |

```c
let buf = alloc(256)
defer free(buf)
memcpy(buf, "hi", 3)
buf = realloc(buf, 1024)
```

The heap is thread safe once a second thread exists.

---

## Generic helpers and math

| function | what |
|---|---|
| `clamp(v, lo, hi)` | any `T` with `<` |
| `swap(a, b)` | swap two `T&` |
| `abs(x)` | `int` or `float` |
| `assert(cond, msg)` | prints `assertion failed: msg` to stderr and exits 1 |
| `sqrt(x)` | one instruction, correctly rounded (0 for x <= 0) |
| `pow(base, int e)` / `pow(x, float y)` | by squaring / general |
| `exp`, `log`, `log2`, `log10` | `log` is natural |
| `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2(y, x)` | radians |
| `floor`, `ceil`, `trunc`, `round`, `fmod(a, b)` | `round`: halves away from zero |
| `is_nan(x)`, `is_inf(x)` | |
| `PI` | 3.141592653589793 |
| `rand()` | `uint`, xorshift64 seeded from the clock |
| `rand_range(lo, hi)` | `int` in `[lo, hi)` |

```c
let r = clamp(x, 0, 255)
let d = sqrt(dx * dx + dy * dy)
let a = atan2(1.0, 1.0) * 180.0 / PI   // 45.0
let die = rand_range(1, 7)             // 1..6
assert(d >= 0.0, "distance is never negative")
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
print(f"took {time_ms() - t0} ms")
```

---

## Files and raw io

| function | what |
|---|---|
| `read_file(path)` | whole file as a fresh string, `null` when it can't be opened |
| `write_file(path, content)` | create / truncate and write; `false` on failure |
| `open(path, mode)` | fopen style modes `"r" "w" "a" "r+" "w+" "a+"`; returns an fd or a negative error (-2: not found) |
| `open(path)` | read only |
| `open(path, flags, mode)` | raw flags: `O_RDONLY O_WRONLY O_RDWR O_CREAT O_EXCL O_TRUNC O_APPEND` |
| `read(fd, buf, n)` / `write(fd, buf, n)` / `close(fd)` | raw; bytes moved or a negative error |
| `temp_dir()` | fresh string: `$TMPDIR` or `/tmp` (windows: `GetTempPathW`), no trailing separator |

```c
write_file("notes.txt", "one\n")
let fd = open("notes.txt", "a")
write(fd, "two\n", 4)
close(fd)
let text = read_file("notes.txt")      // "one\ntwo\n"
if (!text) { eprint("missing"); return 1 }
```

---

## Processes

| function | what |
|---|---|
| `argc()` / `arg(i)` | command line arguments (`arg(0)` is the program) |
| `exit(code)` / `process_exit(code)` | end the process (output flushed, every thread ends) |
| `process_id()` | |
| `process_spawn(path, args...)` | run a child (searched in `$PATH` without a `/`); its pid, or a negative error (-2: no such program) |
| `process_wait(pid)` | its exit code, `128 + n` when signal n ended it, or a negative error |
| `process_terminate(pid)` | SIGTERM (windows: ends it; wait reports 143) |

```c
for (let i in 1..argc()) print(arg(i))
let pid = process_spawn("ls", "-l", "/tmp")
if (pid > 0) print("exit code", process_wait(pid))
```

---

## Dynamic libraries

| function | what |
|---|---|
| `load_dynamic_lib(path)` | `dynlib`; `lib.base == null` on failure. Linux: a self-contained `.so` (`cc -shared -fPIC -nostdlib`); windows: `LoadLibrary` |
| `load_dynamic_func(lib, name)` | the exported function's address, or `null` |

```c
let lib = load_dynamic_lib("./libadd.so")
let add = load_dynamic_func(lib, "add")
print(__ccall(add, 2, 3))              // 5
```

---

## import "ds": data structures and algorithms

Not part of std. Every container frees its memory when it goes out of scope,
and speaks the protocol: `for-in`, `len(c)`, `x in c`, `if (c)`, `print(c)`.
`print(c)` only borrows it. Methods are UFCS: `v.push(1)` is `ds.push(v, 1)`.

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
print(ds.join(parts, " | "))            // a | b | c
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
| `x in v`, `if (v)`, `print(v)`, `for (let& x in v)` | `[1, 2, 3]` when printed |

```c
let v = ds.vector<int>{}
for (let i in 0..5) v.push(i * i)
v[0] = 7
v.sort((int a, int b) => a > b)       // descending
for (let& x in v) x += 1
print(v, len(v), 9 in v)               // [17, 10, 8, 5, 2] 5 false
```

### ds.map<K, V>: hash map

String keys are copied in and freed with the map. Other key types need
`uint __hash__(K)` and `==` (or `bool key_eq(K, K)`).

| function | what |
|---|---|
| `ds.map<K, V>{}` | empty |
| `m.set(k, v)` | insert or overwrite |
| `m[k]` | a reference; inserts a zero value when missing (`m["a"] += 1` counts) |
| `m.get(k)` | `V*`, `null` when missing |
| `m.get(k, fallback)` | `V`, the fallback when missing |
| `m.has(k)` / `k in m` | |
| `m.remove(k)` | `true` when it was there |
| `m.count` / `len(m)`, `if (m)`, `print(m)` | `{"a": 1, "b": 2}` when printed |
| `for (let k in m)` | the keys, in table order |

```c
let counts = ds.map<char *, int>{}
for (const let& w in ds.split("a b a c a", " ")) counts[w] += 1
print(counts["a"], counts.get("z", 0)) // 3 0
for (let k in counts) print(k, counts[k])
```

### ds.list<T>: doubly linked list

O(1) at both ends. Nodes are freed with the list.

| function | what |
|---|---|
| `ds.list<T>{}` | empty |
| `l.push_back(x)` / `l.push_front(x)` | |
| `l.pop_back()` / `l.pop_front()` | remove and return (panics when empty) |
| `l.front()` / `l.back()` | a `T*` to the first / last value |
| `l.remove(x)` | the first `x`; `true` when found |
| `l.reverse()` / `l.clear()` | |
| `l.count` / `len(l)`, `x in l`, `for (let& x in l)`, `print(l)` | |

```c
let l = ds.list<char *>{}
l.push_back("b"); l.push_back("c"); l.push_front("a")
print(l, *l.front(), *l.back())       // ["a", "b", "c"] a c
l.reverse()
print(l.pop_front(), l)               // c ["b", "a"]
```

---

## import "thread"

| function | what |
|---|---|
| `thread.spawn(f, arg)` | run `f(arg)` (`fn(int) -> void`) on a new kernel thread: `thread.thread` |
| `thread.join(t)` | wait for it to finish |
| `thread.mutex` | `{0}` is unlocked |
| `m.lock()` / `m.unlock()` | no system call unless contended |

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
    print(counter)                     // 4000
    return 0
}
```

## import "net"

IPv4 TCP; addresses are dotted quads (no DNS).

| function | what |
|---|---|
| `net.tcp_listen(port, backlog = 16)` | listening fd (port 0: the kernel picks) or a negative error |
| `net.sock_port(fd)` | the local port (after `tcp_listen(0)`) |
| `net.tcp_accept(fd)` | block for a client: the connection fd |
| `net.tcp_connect(ip, port)` | connected fd or a negative error |
| `net.send_str(fd, s)` | write a whole string |
| `net.recv_str(fd, max = 4096)` | one read as a fresh string, `null` on error / close |
| `net.recv_all(fd)` | read until the peer closes |

Sockets are fds: `read`, `write` and `close` work on them (windows too).

```c
import "net"

let fd = net.tcp_listen(0)
let c = net.tcp_connect("127.0.0.1", net.sock_port(fd))
let s = net.tcp_accept(fd)
net.send_str(c, "ping")
print(net.recv_str(s))                 // ping
close(c); close(s); close(fd)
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
| `print(dt)` / `f"{dt}"` | `2026-09-18 12:30:00` |
| `time.timer_start()` | a `timer` |
| `elapsed_ns(t)` / `elapsed_ms(t)` / `elapsed_s(t)` / `restart(t)` | |

```c
import "time"

let now = time.now_utc()
print(now, time.weekday_name(time.day_of_week(time.time_unix())))
let t = time.timer_start()
work()
print(f"{t.elapsed_ms():.3} ms")
```
