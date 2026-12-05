# computer program (.cp)

**A C-like language with Python's comfort and compile-time memory checks, and an
optimizing x86-64 compiler for it written from scratch in C++.**

![language: C++14](https://img.shields.io/badge/compiler-C%2B%2B14%2C%20header--only-blue)
![dependencies: none](https://img.shields.io/badge/dependencies-none-brightgreen)
![targets](https://img.shields.io/badge/targets-Linux%20x64%20%7C%20Windows%20x64-lightgrey)
![tests](https://img.shields.io/badge/tests-132%20passing-brightgreen)

No LLVM, no lex/yacc, no assembler, no linker, no libc. `cpc` turns source into
machine code byte by byte and writes the ELF / PE file itself. The programs it
produces run within a few tens of percent of `gcc -O2` (see
[Performance](#performance)) and start with about 200 KB of memory. When you
want C's libraries, `extern "z" { ... }` calls them directly, and cpc links C
archives into the executable itself.

```c
import "ds"

struct vec2_t { float x; float y }
vec2_t operator+(vec2_t a, vec2_t b) => vec2_t{a.x + b.x, a.y + b.y}
char * __str__(vec2_t v) => f"({v.x:.1}, {v.y:.1})"

enum shape_t { circle(float r), rect(float w, float h) }
float area(shape_t s) => match (s) { circle(r) => 3.14159 * r * r, rect(w, h) => w * h }

int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)

int main()
{
    let counts = ds.hashmap<char *, int>{}
    for (let w in ds.split("the cat saw the dog", " ")) counts[w] += 1
    println(counts.get("the", 0))                      // 2

    let shapes = ds.vector<shape_t>{}
    shapes.push(circle(1.0)); shapes.push(rect(2.0, 3.0))
    for (let s in shapes) println(f"area {s.area():.2}")  // area 3.14, area 6.00

    println(vec2_t{1.0, 2.0} + vec2_t{3.0, 4.0})       // (4.0, 6.0)

    let n = parse_int(argc() > 1 ? arg(1) : "x").or_else(20)   // errors only when you care
    println(f"fib({n}) = {fib(n)}")                    // fib(20) = 6765
}
```

```
$ ./cpc show.cp -o show && ./show 30
2
area 3.14
area 6.00
(4.0, 6.0)
fib(30) = 832040
```

## Highlights

- **Feels like C, types less:** optional semicolons, `let` inference, `=>`
  function bodies, f-strings, default and named arguments, and methods on any
  struct (UFCS), without classes.
- **Memory without a GC and without annotations:** `let s = f"..."` and
  `let a = int[n]` free themselves at the end of their block. The compiler
  rejects double frees, use after free, dangling returns and leaked `alloc`
  blocks at compile time, at no run time cost.
- **Errors without ceremony:** functions that can fail return `RESULT`, but
  ignoring it is fine: the program stops with `file:line`. Use `?`, `or_else`
  or `if (r)` only where you care.
- **Modern types:** tagged unions with exhaustive `match`, templates, tuples,
  lambdas, operator overloading, destructors (`_on_destroy`), and Python-style
  special functions (`__str__`, `__len__`, `__iter__`, ...).
- **SIMD as values:** `f32x4`, `i32x4`, `u8x16` and the rest are built in types;
  `a * 2.0 + b`, compares into masks, `select`, `shuffle`, `sum` compile to SSE.
- **Modules and packages** the Python way: `import "geo"`, `geo.shapes.area`,
  `_package.cp`, relative imports, `_private` names.
- **C when you want it:** declare C functions in an `extern` block and call any
  shared library (libc, libz, sqlite, Win32), with structs by value, varargs
  and callbacks. Libraries are checked at compile time, and cpc links C
  archives (`.a`) and objects (`.o`) itself. Programs without C stay static
  and libc-free.
- **The library is written in the language itself:**
  - core: strings, files, processes, data structures, regular expressions,
    bigint math and time;
  - concurrency: TCP sockets and real kernel threads;
  - runtime: dynamic library loading and crash stack traces.
- **Two targets from any host:** Linux ELF over raw syscalls (static, or
  dynamic when the program uses C libraries), and Windows PE over kernel32.
- **Tooling:** a VS Code extension with live errors, go to definition, hover
  and completion. Errors show `file:line:col` with a caret.

## Quick start

```sh
git clone https://github.com/hasinaxp/computer-program.git
cd computer-program
sh scripts/compile.sh                 # builds ./cpc (any C++14 compiler)
./cpc examples/hello.cp -o hello && ./hello
./cpc examples/tour.cp -o tour && ./tour   # a walk through the language
```

**Documentation**

- This README: the language in five minutes.
- [language_manual.md](language_manual.md): the exact semantics, every
  section with examples.
- [cheatsheet.md](cheatsheet.md): every library function.
- [examples/](examples/): eighteen small programs.

## Contents

- [Building the compiler](#building-the-compiler) · [Performance](#performance)
- [The language in five minutes](#the-language-in-five-minutes)
- [Modules and packages](#modules-and-packages) · [Errors without ceremony](#errors-without-ceremony)
- [The standard library](#the-standard-library-libstdcp) · [Regular expressions](#regular-expressions-libregexcp) · [Calling C](#calling-c)
- [Project structure](#project-structure) · [How the backend works](#how-the-backend-works)
- [Design notes & limits](#design-notes--limits-honest-section)

---

## Building the compiler

```sh
sh scripts/compile.sh    # g++ -std=c++14 -O2 -o cpc main.cpp
sh scripts/install.sh    # build + symlink cpc into /usr/local/bin (BIN_DIR=... to change)
sh tests/run_tests.sh    # every example + test program, optimized and -O0, diffed
sh tests/run_tests_windows.sh   # the same on windows (git bash), with windows only tests
sh bench/run.sh          # cpc vs gcc -O0/-O1/-O2: time and peak memory
```

Any C++14 compiler works (`CXX=clang++ sh scripts/compile.sh`). On Windows, build
`main.cpp` with MinGW g++ or clang (`scripts\compile.bat` does it with clang++;
`scripts\install.bat` also puts the project folder on your user PATH); the compiler runs anywhere, and `--target`
picks what it produces:

```sh
./cpc prog.cp -o prog            # ELF for linux   (default on linux)
./cpc prog.cp --target windows   # PE for windows  (default on windows) -> a.exe
./cpc prog.cp -O0                # no optimization: a literal translation of the ir
./cpc --manual                   # the standard libraries, one line each
./cpc --manual net               # one library's manual: example + every public name
```

### Performance

Optimized builds (the default) against gcc on equivalent C programs
(`sh bench/run.sh`, i7-12700H, best of 3; the outputs are checked identical):

| benchmark | what it stresses               | cpc     | gcc -O0 | gcc -O1 | gcc -O2 |
|-----------|--------------------------------|---------|---------|---------|---------|
| loop      | array indexing, loop counters  | 0.063s  | 0.314s  | 0.074s  | 0.059s  |
| qsort     | pointers, recursion, branches  | 0.397s  | 0.600s  | 0.389s  | 0.376s  |
| sieve     | byte arrays                    | 0.384s  | 0.831s  | 0.291s  | 0.288s  |
| mandel    | float arithmetic               | 0.210s  | 0.397s  | 0.175s  | 0.176s  |
| vec       | small structs by value, operators | 0.022s | 0.125s | 0.015s  | 0.017s  |
| strings   | f-strings, alloc / free        | 0.160s  | 0.123s  | 0.127s  | 0.130s  |
| fib       | call overhead                  | 0.195s  | 0.167s  | 0.162s  | 0.089s  |

Peak memory is lower than C across the board (about 200 KB against about
1.3 MB for the non-allocating ones), since there is no libc to load.

Beyond the kernels above:

- **Output** is buffered like C's stdio when stdout is a file or a pipe:
  a million `print`s take 0.03s (the same as `printf`), not 0.24s.
- **SIMD**: `y = k * x + y` over a million `float32`s, written with `f32x4`,
  runs 14x faster than the scalar loop (0.39 ms against 5.6 ms a pass).
- **`math.sqrt`** is one `sqrtsd` instruction: exact over the whole double range
  and about as fast as C's.
- **The compiler** runs in time linear in the program: deeply nested
  expressions (`a + b + c + ...`, `f(g(h(...)))`) and programs with
  thousands of functions compile in milliseconds (30k lines: 0.17s, 72 MB).
- **Threads** give their stack back on `join`, and an uncontended mutex
  costs one atomic exchange per lock and unlock, no system call.

Debugging the compiler itself: `--emit-tokens`, `--emit-ast`, `--emit-ir` print
each stage and stop. `--safe` compiles in runtime bounds and null checks.

**Editor support:** `vscode-cp/` is a VS Code extension (highlighting, live
errors, outline, go to definition, hover, completion, signature help, F5 to
run). It checks with `cpc file.cp --check --stdin` (type check only, the text
of the main file comes from stdin). Install:
`cd vscode-cp && npx @vscode/vsce package && code --install-extension cp-language-0.1.0.vsix`.

---

## The language in five minutes

### Hello, semicolons are optional

```c
int main()
{
    let name = "world"          // let infers the type
    println(f"hello, {name}!")    // python style f-strings
    return 0
}
```

Statements end at a newline, a `;`, or `}` — your choice (JavaScript-style ASI).
Inside any `(...)` or `[...]` newlines are ignored, so long expressions just get
wrapped in parens.

### Variables and types

```c
int    i = -42        // 64 bit signed
uint   u = 42u        // 64 bit unsigned (built in)
float  f = 3.14       // 64 bit ieee double
char   c = 'a'        // unsigned byte
bool   b = true
char * s = "text"     // strings are char*, always null terminated
int    a[8] = {1, 2}  // arrays; the rest is zeroed
byte   n = 200        // unsigned 8 bit number (char is the same size, but text)
int32  w = -5         // also int8 int16 uint16 uint32 float32: C's sizes, for C data
                      //   and compact structs; arithmetic promotes to int, as in C
bytes<16> k = "key"   // n raw bytes as a value: copies, == compares, b[i] is a byte

typedef const char * cstr      // a second name for a type (an alias, as in C)
typedef float vec3_t[3]
let    x = f * 2.0    // inferred

int  n                // every variable is ZERO initialized - no garbage, ever
```

Casts are C style for primitives and pointers: `(int)f`, `(char*)p`,
`(fn(int)->int)addr`. `sizeof(type)` works as expected.

### Functions, references, arrow bodies

```c
int square(int x) => x * x                 // arrow functions

void bump(int & x, int by) { x += by }     // & references, like c++

int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)

half(float f) => f / 2.0                   // the result type can be left out
mid(pt a, pt b) => pt{(a.x + b.x) / 2, (a.y + b.y) / 2}   // T{...}: a value anywhere
dot({1, 2}, {3, 4})                        // {...} where the type is known
```

Declaration order **never matters** — everything at file scope is hoisted, so
`main` can sit at the top of the file.

### Multiple return values & tuples

```c
int, int minmax(int * a, int n)
{
    ...
    return lo, hi
}

let lo, hi = minmax(data, 6)     // destructure with let
```

Tuples are first class anonymous structs:

```c
let p = (3, 4)                       // tuple literal, inferred (int, int)
println(f"{p._0}, {p._1}")             // elements are fields _0, _1, ...
(int, char *) tagged = (42, "hi")    // tuple types work anywhere a type does
let a, b = swap_pair(p)              // destructure any tuple expression
```

### defer

```c
let fd = open(path)
defer close(fd)          // runs at scope exit - on every path out
defer println("done")      // registered later -> runs first (reverse order)
```

`defer` fires at the end of its scope, before `return`, `break` and `continue`
leave it. (Not allowed to `return` from inside a defer.)

### for-in loops

```c
for (let i in 0..n)  println(i)      // half open range
for (let& x in arr)  x *= 2        // fixed arrays; x is a REFERENCE to the element
for (let& x in v)    x *= 2        // anything with __iter__ / __next__ (ds.vector, ds.hashmap keys, strings)
```

### Special functions (python style)

Like operator overloading, plain functions with reserved names hook a type
into the syntax: `for (let x in c)` → `__iter__` / `__next__` (or `__len__` +
`operator[]`), `x in c` → `__contains__`, `if (c)` / `!c` / `&&` →
`__bool__` (or `__len__ != 0`), `len(c)` → `__len__`, `println(c)` / `f"{c}"` →
`__str__`, `hash(k)` → `__hash__`. They inline like any call.

```c
struct range_t { int at; int end; int cur }
int * __next__(range_t & r) { if (r.at >= r.end) return null; r.cur = r.at; r.at += 2; return &r.cur }

struct bag_t { int items[8]; int n }
int    __len__(bag_t & b) => b.n
int *  operator[](bag_t & b, int i) => &b.items[i]
bool   __contains__(bag_t & b, int x) { for (let y in b) if (y == x) return true; return false }
char * __str__(bag_t & b) => f"bag of {b.n}"

for (let e in range_t{0, 7, 0}) println(e)        // 0 2 4 6
bag_t b = {{4, 8}, 2}
println(8 in b, len(b), b, b ? "full" : "empty")   // true 2 bag of 2 full
let names = ds.vector<char *>{}          // import "ds"
names.push("ada")
println(names, "ada" in names)                 // ["ada"] true
```

### Enums and default parameters

```c
enum weekday_t { monday, tuesday, saturday = 10, sunday }   // int constants

char * describe(int day, char * suffix = "!")   // trailing defaults
describe(monday)          // uses "!"
describe(friday, "!!!")
describe(suffix = "?", day = monday)   // named arguments, any order, python style
```

### Tagged unions, match and `?`

```c
enum shape { circle(float r), rect(float w, float h), empty }

area(shape s) => match (s)
{
    circle(r)  => 3.14 * r * r      // every member covered, or `else =>`
    rect(w, h) => w * h
    empty      => 0.0
}

RESULT<int> sum2(char * a, char * b)   // std's RESULT: OK(value) or ERR(ERROR)
{
    int x = parse_int(a)?           // OK: the value; ERR: returned to the caller
    return OK(x + parse_int(b)?)
}
```

### Structs, initializer lists, methods (UFCS)

```c
struct vec2_t { float x; float y }

vec2_t a = {.x = 3.0, .y = 4.0}    // designated
vec2_t b = {1.0, 2.0}              // positional
vec2_t z = {0}                     // all zero

float length(vec2_t & v) => math.sqrt(v.x * v.x + v.y * v.y)

a.length()      // any func(vec2_t&, ...) is callable as a method
p->length()     // and through pointers with ->
```

There are no classes — a "method" is a plain function whose first parameter is
the struct (by reference, pointer, or value). `v.f(x)` rewrites to `f(&v, x)`,
`p->f(x)` to `f(p, x)`.

### Destructors: `_on_destroy`

```c
struct file_t { int fd }
void _on_destroy(file_t & f) { if (f.fd > 0) close(f.fd) }

void run()
{
    file_t a = open_log()
    archive(a)          // by value: moved, archive closes it
    file_t b = open_log()
}                       // b is closed here - on every way out, exactly once
```

Copies out of a local move it; types without `_on_destroy` pay nothing.

### Operator overloading

```c
vec2_t operator + (vec2_t a, vec2_t b)
{
    vec2_t r = {a.x + b.x, a.y + b.y}
    return r
}

bool operator == (vec2_t a, vec2_t b) => a.x == b.x && a.y == b.y
```

Plain free functions named `operator+`, `operator==`, ... — used automatically when
an operand is a struct. Everything but `.` and `->` can be overloaded: unary
`-`/`!`/`~`, `++`/`--`, `=`, `+=` (or derived from `+`), `[]` (return a pointer
and `v[i]` is assignable), `()`, `&&`/`||`, and `@`, an operator with no
built-in meaning made for overloads. `!=`, `>`, `<=` and `>=` are derived from
`==` and `<` when not written.

```c
float operator @ (vec2_t a, vec2_t b) => a.x * b.x + a.y * b.y   // dot product
int * operator [] (ivec_t & v, int i) => &v.items[i]
println(a @ b);  v[2] = 7;  a += b
```

### const

```c
const N = 64                       // a compile-time constant: int table[N]
const vec2_t origin = {}           // read-only binding (fields too)
int sum(const int * p, int n)      // read-only view: *p = 1 is an error
char * q = some_const_ptr          // error: const T* never silently becomes T*
```

Checked entirely at compile time, zero run-time cost.

### Templates

```c
template<T> T larger(T a, T b) => a > b ? a : b

template<T> struct stack_t { T * items; int count; int cap }

template<T> void push(stack_t<T> & s, T item) { ... }

stack_t<int> s = {0}
s.push(42)                  // T inferred from the call, per instantiation
larger(2.5, 1.5)            // works for any T with operator>
```

Instantiation happens on demand from call sites; type errors point at the use.

### Lambdas and function values

```c
let asc = (int a, int b) => a < b       // parameters are typed
sort(nums, 8, asc)
sort(nums, 8, (int a, int b) => a > b)  // or inline

int total = 0
each(nums, 8, (int v) => total += v)    // captures locals by reference
                                        // (and can't outlive them: checked)

struct calc_t { char * name; fn(int) -> int apply }   // fn types as fields
```

`fn(args) -> ret` is the function-pointer type. A bare function name is a value:
`let f = square`.

### Overloading

Functions overload by parameter types — that's how `print` and `to_str` handle
every type, and how f-strings work under the hood:

```c
println(42)  println(3.14)  println("hi")  println(true)
f"x = {x}" // becomes concat("x = ", to_str(x)) via overload resolution
```

### switch — including on strings

```c
switch (word)                    // char* cases compare by content (str_eq)
{
    case "add":
    case "sub": return "arithmetic"
    case "jmp": return "control flow"
    default:    return "unknown"
}
```

Integer switches behave exactly like C, fallthrough and all.

### Strings

```c
let s = f"value = {x}, twice = {x * 2}"   // f-strings (any expression inside {})
let m = f"line one
line two: {concat(s, "!")}"               // f-strings may span lines; quotes nest in {}
len(s)  concat(a, b)  substr(s, 1, 3)  str_eq(a, b)  parse_int(s)  starts_with(...)
```

**Memory: C speed, compiler-checked.** There is no garbage collector; the
compiler places the frees and refuses the usual bugs:

```c
{
    let name = f"arthur {2 + 1}"   // heap string, freed when this block ends
    let data = int[10000]          // 10000 zeroed ints on the heap, freed at block end
    println(f"{name} {data[0]}")     // a temporary f-string: on the stack, gone after the call
    let p = alloc(64)              // manual memory...
    defer free(p)                  // ...freed at block end, with the same checks
}
```

At compile time it rejects double frees, use after `free`, returning or
storing a scoped value where it would dangle, freeing literals, arrays or
`&x`, handing a scoped value to a function that keeps or frees it, and
leaving an `alloc` block unfreed where nothing can reach it any more (a
`return`, the end of its block, an assignment over it).
Every function in your program is checked, even one nothing calls. Details
are in the manual, section 9.5.

f-strings take python style format specs after a `:` in the hole:

```c
f"{x:8}"      // width 8, right aligned        f"{x:-8}"  left aligned
f"{n:04}"     // zero padded (sign aware)      f"{f:.2}"  2 decimals
f"{pi:10.3}"  // width and precision           f"{s:.5}"  truncate a string
```

### Modules and packages

Every file is a module. Its top-level names are reached through the module's
name; names starting with `_` stay private to it.

```c
// geometry.cp
struct point_t { float x; float y }
float dist(point_t a, point_t b) => math.sqrt(_sq(b.x - a.x) + _sq(b.y - a.y))
float norm(point_t p) => dist(point_t{0.0, 0.0}, p)
point_t operator+(point_t a, point_t b) => point_t{a.x + b.x, a.y + b.y}
float _sq(float v) => v * v                  // private
define UNIT 1.0                              // geometry.UNIT
```

```c
// main.cp
import "geometry"                            // next to this file, else lib/
import "thread" as th                        // another name for it
from "geometry" import point_t               // unqualified

int main()
{
    point_t a = {3.0, 4.0}
    geometry.point_t b = a + a               // operators are found by type
    println(geometry.dist(a, b))               // 5.000000
    println(a.norm())                          // methods: geometry.norm, found via a's type
    geometry._sq(2.0)                        // error: '_sq' is private to module 'geometry'
}
```

A module can hold submodules as blocks: `submodule path { ... }` in files.cp
is `files.path`, and code in it sees the enclosing module's names.

Each module loads once (import cycles are fine). std is always there,
unprefixed. Special functions (`__len__`, `__str__`, ...) and operators are
found by type, so they work across modules with no import.

A folder with a `_package.cp` is a **package**, with Python's rules:

```
geo/_package.cp        // geo.describe(): runs first; from "shapes" import area -> geo.area
geo/shapes.cp          // geo.shapes.area()
geo/solid/cube.cp      // geo.solid.cube.edges(): packages nest
```

```c
import "geo"
from "geo" import shapes, area     // a submodule, a re-exported name
println(geo.solid.cube.edges())      // submodules load on first use
// inside the package: import "." (this package), ".shapes", ".." (the parent)
// _names are private to the package, shared by its files
```

### Macros

```c
define MAX_SIZE 4096   // object-like macros, one line (a module's: mod.MAX_SIZE)
```

### Errors without ceremony

Functions that can fail return a `RESULT` (`OK(value)` / `ERR(ERROR)`), but
you never have to touch it: used as a plain value it *is* the value, and an
error stops the program with a message naming the line. Handle it where you
care to:

```c
let text = files.read("config.txt")         // a string; a missing file stops the program
let port = parse_int(arg(1)) + 1            // so does "12x"
let n = parse_int(s).or_else(0)             // ...or give a fallback
RESULT<int> fd = files.open("data.bin", "r") // ...or keep the error
if (!fd) println(f"can't open: {fd.error()}") // can't open: not found
RESULT<int> sum(char * a, char * b) => OK(parse_int(a)? + parse_int(b)?)   // ...or pass it up
```

### The standard library (lib/std.cp)

Always available, written in the language itself, readable code over raw
syscalls: `println(a, b, ...) putstr eprint(a, b, ...)` · `len concat substr
str_eq starts_with index_of parse_int to_str hex` · `max min` (built in, any count,
numbers only) `clamp swap abs` · `allocate alloc realloc free alloc_pages
memcpy memmove memset memcmp mem_eq` · `open read write seek tell flush close` (raw) · `now sleep_ms time_ms` · `argc arg exit process_exit
assert` · `syscall(n, ...)` for anything else · `load_dynamic_lib load_dynamic_func`
· `read_line` · `parse_float trim to_upper to_lower
replace ends_with contains index_of(s, sub)` · `RESULT OPTION ERROR or_else unwrap
message os_error`. Every function is listed in
[cheatsheet.md](cheatsheet.md).

### Math (lib/math.cp)

`import "math"`: `math.sqrt cbrt hypot pow exp log log2 log10 floor ceil trunc
round fmod sin cos tan asin acos atan atan2 sinh cosh tanh gcd lcm`, the
constants `math.PI TAU E SQRT2 LN2 LN10`, random numbers (`math.seed rand
random rand_range uniform`), and `math.bigint`, arbitrary precision integers
with the usual operators:

```c
import "math"

let f = math.big(1)
for (let i in 1..31) f *= i
println(f, f % 1000007, math.pow(math.big(2), 200) / f)   // exact, any size
println(math.atan2(1.0, 1.0) * 180.0 / math.PI)            // 45.000000
math.seed(7u)
println(math.rand_range(1, 7), math.random())              // a die, a float in [0, 1)
```

### Data structures and algorithms (lib/ds.cp)

Not part of std: `import "ds"` for `ds.vector<T>`, `ds.hashmap<K, V>`,
`ds.hashset<T>`, `ds.deque<T>` (both ends), `ds.data_view<T>` (a borrowed slice,
and a string view for `char`), `sort reverse find binary_search`, and the
string helpers that make vectors, `ds.split ds.join ds.free_all`:

```c
import "ds"

let counts = ds.hashmap<char *, int>{}
let line = read_line()                   // null at the end of input
defer free(line)
let words = ds.split(line, " ")          // a ds.vector<char *>
for (const let& w in words) counts[w] += 1
words.free_all()                         // split's strings; the vector frees itself
println(counts.get("the", 0))

let seen = ds.hashset<char *>{}
if (!seen.add("x")) println("again")        // add: true when new

let parts = ds.split_view("k=v", "=")    // data_view<char>s into the string: no allocation
println(parts[0], parts[1] == ds.view("v"))  // k true

let q = ds.deque<int>{}
q.push_back(2); q.push_front(1)
println(q, q.pop_back(), *q.front(), q[0]) // [1, 2] 2 1 1

let v = ds.vector<float>{}
v.push(2.5); v.push(-1.0)
v.sort()                                 // or v.sort((float a, float b) => a > b)
println(v[0], v.count, v.binary_search(2.5))
```

### SIMD vectors

`f32x4 f64x2 i8x16 u8x16 i16x8 u16x8 i32x4 u32x4 i64x2 u64x2` are built in:
16 bytes of lanes, operated on with SSE. Operators work lane by lane, a
number is splat to every lane, and compares give masks:

```c
f32x4 a = {1, 2, 3, 4}
let b = a * 2.0 + a                      // [3, 6, 9, 12]: mulps, addps
println(sum(b), b.x, b[3], min(a, 2.5))    // 30 3 12 [1, 2, 2.5, 2.5]
let m = a > 2.0                          // i32x4 [0, 0, -1, -1]
println(any(m), bitmask(m), select(m, a, 0.0))   // true 12 [0, 0, 3, 4]

for (int i = 0; i + 4 <= n; i += 4)      // y = k * x + y, four floats a step
{
    let p = (f32x4 *)&y[i]
    *p = *(f32x4 *)&x[i] * k + *p
}
```

`shuffle(v, 3, 2, 1, 0)`, `swizzle(bytes, idx)` (`pshufb`), `dot`, `abs`,
`sqrt`, `(i32x4)f` conversions; what SSE lacks (64 bit multiply, integer
division, ...) is compiled lane by lane. The manual's "Vectors (SIMD)" has it all.

### Regular expressions (lib/regex.cp)

Python's `re` syntax, without the exponential blowup: matching takes at most
pattern × text steps, so `(a+)+$` answers at once where Python never finishes.

```c
import "regex"

let re = regex.compile("(\\w+)@(\\w+)\\.com")
let m = re.search("mail bob@example.com today")
if (m) println(m.group(1), m.group(2), m.start())             // bob example 5
println(regex.compile("-?\\d+").find_all("x=10, y=-3"))         // ["10", "-3"]
println(regex.replace("(\\w+)=(\\w+)", "a=1 b=2", "\\2=\\1"))    // 1=a 2=b
for (let w in regex.compile("\\b\\w").matches("the fox")) println(w)   // t, f
```

### Variadic functions

```c
void log(char * tag, ...args)          // each extra argument keeps its own type
{
    eprintln(tag, args.len, "values:")
    for (let v in args) eprintln("  ", v)  // unrolled per argument: v is int, then char*, ...
}
int sum(...n) { int s = 0; for (let i in 0..n.len) s += n.values[i]; return s }

log("start", 42, "ok", 2.5)
println("total", sum(1, 2, 3), "max", max(4, 9.5, 1))   // total 6 max 9.500000
int pid = process.spawn("ls", "-l")      // import "process"; a RESULT used as a plain int
println("ls exited with", process.wait(pid))
```

`alloc` returns zeroed memory, `realloc` grows or shrinks a block keeping its
contents, and `free` takes it back (a size-class allocator, thread-safe once a
thread is spawned). `print` buffers when stdout is a file or a pipe and flushes
at exit, before stderr output, and on a crash, so nothing is lost or
reordered. Every string a std function or an f-string returns is a fresh block
you may `free`:

```c
let s = f"item {i} = {i * 3}"
println(s)
free(s)
```

### Files (lib/files.cp)

```c
import "files"

files.write("notes.txt", "one\n")
files.append("notes.txt", "two\n")
let text = files.read("notes.txt")                  // an error stops the program...
let cfg = files.read("app.conf").or_else("")        // ...unless you handle it
files.replace("app.conf", "port=80", "port=8080")    // llm edit style: exactly one match
files.copy("notes.txt", "b.txt")  files.move("b.txt", "c.txt")  files.delete("c.txt")

files.directory.create("out/logs", true)            // mkdir -p
for (let name in files.directory.list(".")) println(name)
let m = files.path.metadata("notes.txt")             // size, mode, modified, is_file, ...
println(files.path.join("out", "a.txt"), files.path.extension("a.tar.gz"))   // out/a.txt gz
```

### Time (lib/time.cp)

```c
import "time"

let d = time.now_utc()                   // time.datetime {year, month, day, ...}
println(f"today is {d}")                   // "2026-09-18 12:30:00" via __str__
println(time.weekday_name(time.day_of_week(time.time_unix())))
time.unix_from_datetime(d)  time.datetime_from_unix(u)   // exact civil calendar math

let t = time.timer_start()
work()
println(f"took {t.elapsed_ms():.2} ms")    // monotonic nanosecond timers
```

UTC only (no timezone database). Works on both targets - the windows syscall
shim translates the realtime clock to GetSystemTimeAsFileTime.

### Pipes and signals (lib/pipe.cp, lib/signal.cp)

```c
import "pipe"
import "process"
import "signal"

let out = pipe.create()
let pid = process.spawn_io(-1, out.write_fd, -1, "ls", "-l")   // the child's stdout
out.close_write()
println(out.read_all())
println(process.output("git", "rev-parse", "HEAD"))            // or in one call

signal.catch(signal.INT)                                     // Ctrl-C: stop cleanly
while (!signal.caught(signal.INT)) work()
signal.register(signal.USR1, on_usr1)                         // or a handler
```

### Networking (lib/net.cp)

```c
import "net"

let fd = net.tcp_listen(8080)             // or net.tcp_listen(0) + net.sock_port(fd)
let client = net.tcp_accept(fd)
let request = net.recv_str(client)
net.send_str(client, "hello over tcp")
close(client)

let c = net.tcp_connect("example.com", 80, 3000)   // a name or "1.2.3.4", 3 s timeout
net.set_timeout(c, 5000)                           // reads give up: ERR(TIMEOUT)
println(net.recv_line(c))

let u = net.udp_bind(9000)                         // udp: send_to / recv_from
```

TCP and UDP, DNS without libc, raw sockets over syscalls on Linux, winsock on Windows (where sockets go
through `read` / `write` / `close` just the same) - `examples/netping.cp`
runs a server thread and a client in one process.

### HTTP (lib/web.cp)

```c
import "web"
from "web" import request, http_server

let r = request.get("http://example.com/")      // status, headers, body; redirects followed
println(r.status, r.header("content-type"))

void hello(http_server.req & q) => q.reply(200, f"hi {q.path}\n")
http_server.serve(8080, hello)                 // a thread per connection, keep-alive
```

### Threads (lib/thread.cp, linux)

```c
import "thread"

thread.mutex m = {0}
int counter

void worker(int id)
{
    for (let i = 0; i < 10000; i++) { m.lock(); counter++; m.unlock() }
}

int main()
{
    thread.thread t[4]
    for (let i = 0; i < 4; i++) t[i] = thread.spawn(worker, i)
    for (let i = 0; i < 4; i++) thread.join(t[i])
    println(f"counter = {counter}")   // 40000
}
```

Real kernel threads: `spawn` is built on the compiler's `__clone` builtin
(clone(2) with a fresh stack), `join`, `mutex` and `condition` on futex(2),
and the compiler's atomic builtins. `detach`, `try_lock`, `yield` and `id`
are there too. Read lib/thread.cp; it is short.

### Calling C

```c
extern "c" {
    int32 printf(const char * fmt, ...)
    void qsort(void * base, uint n, uint size, extern fn(const void *, const void *) -> int32 cmp)
}
extern "z" uint compressBound(uint n)              // libz, found and checked at compile time
extern "./vendor/libfast.a" int32 dot3(const int32 * a, const int32 * b)  // linked in by cpc

int32 by_value(const void * a, const void * b) => (int32)(*(int *)a - *(int *)b)

int main()
{
    int xs[4] = { 3, 1, 2, 0 }
    qsort(xs, 4u, 8u, by_value)                      // a .cp function as a C callback
    printf("%d %d %lu\n", xs[0], xs[3], compressBound(1000u))
    println("print and printf share C's stdout buffer: their order holds")
}
```

- **Signatures:** write C's types in .cp (`int32`, `float32`, structs with the
  same fields, `extern fn(...)` for function pointers). The compiler passes
  them as the platform's C ABI says (System V or Microsoft x64), structs by
  value and varargs included.
- **Shared libraries:** cpc finds each one as the system loader will, records
  its SONAME, and fails the build if a declared function isn't in it. The
  executable becomes a dynamic one that `ld-linux` loads.
- **Static C code:** `.a` and `.o` files (on Windows also `.lib` and `.obj`,
  from MSVC or clang) are linked into the executable by cpc's own linker,
  with the C runtime coming from the system as needed.
- **No C, no change:** a program with no `extern` library is the same
  static, libc-free executable as before.
- **Loading at run time:** `load_dynamic_lib` / `load_dynamic_func` (`dlopen`,
  or `LoadLibrary`) give an address you cast to `extern fn(...)`.

### Crash stack traces

Every binary embeds a function table, and std installs a signal handler
(ordinary .cp code - see the crash section of lib/std.cp). A crash prints
where you were instead of just "Segmentation fault":

```
== segmentation fault (invalid memory access) ==
  at boom
  by trigger
  by main
```

Covers SIGSEGV, SIGFPE (division by zero) and SIGBUS on linux. The handler
runs on a stack of its own, so runaway recursion is reported too, as
`== stack overflow (runaway recursion?) ==` with its trace.

### --safe mode

`cpc prog.cp --safe` inserts a bounds check on every fixed-array index and a
null check on every pointer dereference:

```
panic: index out of range at examples/safe.cp:13
```

---

## Project structure

```
main.cpp                 driver: args -> preprocess -> lex -> ast -> ir -> binary
scripts/
    compile.sh           builds ./cpc (run from the project folder)
    compile.bat          builds cpc.exe on Windows (clang++, or %CXX%)
    install.sh           builds cpc and symlinks it onto PATH
    install.bat          builds cpc.exe and adds the project folder to the user PATH
src/
    utils.hpp            arena allocator, list_t, string builder, diagnostics
    dtypes.hpp           token_t, type_t, ast_node_t, ir_t - the shared vocabulary
    preprocess.hpp       modules and packages (import / from, a.b.name) + define macros
    lex.hpp              tokenizer: multiline f-strings, the newline flags ASI needs
    ast.hpp              recursive descent parser -> ast
    sema.hpp             types, hoisting, overloads, templates, escape analysis,
                         type inference: what expr.hpp and ir.hpp share
    expr.hpp             expressions -> ir: calls, ufcs, operators, lambdas, f-strings
    simd.hpp             the vector types (f32x4 ...): operators, builtins, lane by lane fallbacks
    ir.hpp               statements, functions and the program -> a tiny stack-machine ir
    inline.hpp           optimizer: inlining of small functions (ir -> ir)
    optimize.hpp         optimizer: constant folding + propagation, compile-time evaluation,
                         cleanup, forwarding, copy propagation,
                         reuse (cse + loop invariants), dead stores (ir -> ir)
    ir_util.hpp          ir facts + constant evaluation shared by the optimizer and codegen
    x64.hpp              named x86-64 encoding bytes (registers, opcodes, ModRM)
    simd_x64.hpp         IR_SIMD as sse instructions (both backends)
    codegen_opt.hpp      optimizing code generator: registers, folding, scalar replacement,
                         magic-number division, jump tables
    c_interop.hpp        extern C functions: C types, finding + checking libraries, bridges, callbacks
    c_call.hpp           the C calling conventions (System V, Microsoft x64), both directions
    link.hpp             the static linker: .o / .a into the executable, relocations, PLT/GOT, copies
    link_coff.hpp        the same for windows: COFF .obj / .lib, COMDATs, import stubs, MSVC runtime bits
    compile_linux.hpp    x86-64 encoder (both backends), -O0 code, ELF64 writer (static or
                         dynamic), _start
    compile_windows.hpp  PE64 writer + import table + syscall shim
lib/
    std.cp               the standard library, incl. the crash tracer (in .cp)
    thread.cp            threads + mutexes (in .cp)
    time.cp              dates, clocks, timers (in .cp)
    net.cp               tcp/ip sockets (in .cp)
    regex.cp             regular expressions, python syntax, never exponential (in .cp)
examples/                eighteen programs covering every feature
tests/run_tests.sh       golden-output test suite (both builds)
tests/run_tests_windows.sh  the same on windows; tests/windows/ holds the windows only programs
tests/programs/          programs pinning down semantics the optimizer must keep
bench/                   benchmarks with equivalent C, and bench/run.sh
language_manual.md       the precise semantics, abi and ir contract
lib/math.cp              floats, random numbers, bigint (import "math")
lib/ds.cp                vector, hashmap, set, deque, data_view, algorithms (import "ds")
cheatsheet.md            every library function, one table per area, with examples
```

Each stage is one readable header with one job; `--emit-tokens/-ast/-ir` let you
watch a program move through the pipeline. `language_manual.md` is the
reference: every section has worked examples.

### How the backend works

The IR is a stack machine: one 64-bit word per value, structs travel as pointers
with copy semantics enforced by the IR generator.

- `-O0` maps it 1:1 onto the hardware stack, small enough to audit
  instruction by instruction. It's also the reference every optimized build
  is tested against.
- The optimized build:
  - inlines small functions;
  - folds constants at the IR level, in a loop with forwarding, so they flow
    through variables and inlined calls and decide branches at compile time
    (`if (DEBUG)` with `define DEBUG 0` leaves no code);
  - cleans up and removes struct copies at the IR level;
  - then simulates the IR stack at compile time, so values live in
    registers, constants fold and address arithmetic becomes x86 addressing
    modes;
  - keeps hot locals, and the fields of small structs, in callee-saved
    registers (xmm registers for floats).

  Crash traces still name inlined functions.
  `language_manual.md` section 15 has the details.

Executables are freestanding:
`_start` is emitted by the compiler, the standard library reaches the kernel
through the `syscall` builtin, and the ELF/PE files are written field by field.
A program that declares C libraries gets the dynamic linking tables
(`PT_INTERP`, `.dynamic`, a GOT the loader fills) written the same way, and C
archives are linked in by cpc's own linker.

On Windows there are no stable syscalls, so `IR_SYSCALL` compiles to a call into
a generated shim that translates the Linux numbers std.cp uses for its hot
paths into kernel32 calls (WriteFile, ReadFile, Sleep, ...). Everything else
is `.cp` code in std that calls Win32 directly with `__wincall` (Microsoft x64
ABI) under `if (__windows())`: argv, open, processes, threads.

## Design notes & limits (honest section)

- `int`/`uint` are 64-bit; `float` is a double. `char` is an unsigned byte.
  The sized types (`int8`..`uint32`, `float32`) promote to them in arithmetic.
- Everything is zero initialized, including `alloc`'d memory.
- Lambdas capture enclosing locals by reference, so a capturing lambda can't
  escape its scope (the ownership checks refuse it).
- Ternaries in an f-string hole need parens (`{(a ? b : c)}`) since `:`
  starts a format spec.
- A line beginning with a binary operator starts a NEW statement (that's the
  price of optional semicolons) - wrap multi-line expressions in parens.
- Plain `enum` members are int constants and `switch` over them is not
  exhaustiveness-checked (`match` over a tagged union is).
- A non-`void` function that can reach its end without `return` is a compile
  error (`main` returns 0). Integer division by a literal 0 and a literal index
  outside a fixed array are compile errors; other indexes are checked at run
  time for `ds.vector` always, for arrays under `--safe`.
- `ds.vector` / `ds.hashmap` / `ds.hashset` / `ds.deque` copy elements as plain bytes: elements with
  `_on_destroy` are not destroyed with the container.
- Directly called functions take up to 6 arguments in registers; calls through
  function values (and `-O0` builds) push them. There is no auto-vectorization:
  SIMD is explicit, with the vector types (`f32x4` ...), SSE only (no AVX).
- Everything in std and lib/ (threads, processes, sockets, crash traces,
  dynamic libraries, argv, files, print, time) works on both targets.
- C interop is declared by hand for now (C header import comes later). Not
  supported: `long double`, unions and bitfields by value, thread local
  variables in linked C code, and C++ exceptions in linked code.
- Error messages carry file:line:col plus the offending source line and caret.
```
examples/hello.cp:3:15: error: no matching function 'flurp(int)'
     3 |     let x = flurp(3)
       |               ^
```
