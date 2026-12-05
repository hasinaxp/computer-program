# computer program (.cp) — language manual

This is the reference for what a `.cp` program **means**. The README teaches the
language; this file pins down the semantics so that compiler changes (new
optimizer passes, a new backend, register allocation, ...) can be checked
against it.

Rules for using this document:

- Everything here describes the compiler **as it behaves today**. A backend or
  optimizer change must not change any observable behavior listed here.
- Section 13 ("Quirks") lists behavior that is surprising or arguably wrong. It
  is still the behavior. Changing one of those items is a *language* change: do
  it on purpose, update this file, and add a test.
- "Observable" means: program output (stdout/stderr), exit code, memory
  contents reachable through pointers, the order of side effects, and the
  crash-trace output.
- There are two builds. The default is optimized (section 15). `-O0` is a
  literal translation of the IR, and it is the reference: every program must
  behave identically in both. The test suite checks this (section 14).
- Every section ends with examples. The comment after a statement shows what
  it prints or what it evaluates to.

Contents

1. Source text and lexing
2. Modules, packages and macros
3. Program structure
4. Types and memory representation
5. Conversions
6. Expressions
7. Statements
8. Functions (8.10: errors)
9. Initialization and storage
10. Program startup and exit
11. Runtime ABI (the backend contract)
12. The IR (frontend ↔ backend contract)
13. Quirks
14. Invariants checklist for optimizer and backend work
15. The optimizer

---

## 1. Source text and lexing

**Comments:** `// line` and `/* block */`.

**Keywords:** `if else while for return break continue struct let switch case
default sizeof true false null template operator fn define defer enum
const typedef int uint float char byte bool void bytes`.
`in` is *not* a keyword: it is recognized in `for (let x in ...)` and as the
binary operator `x in c` (8.9), and stays usable as a name. `import`, `from`
and `as` aren't either: they only mean something at the start of a line
followed by a string (2.1).

**Integer literals:**
- decimal `42`, hex `0xff`;
- a `u`/`U` suffix makes the literal `uint` (`42u`);
- otherwise the literal is `int`;
- values are parsed as unsigned 64-bit and reinterpreted, so
  `9223372036854775808` wraps to `INT_MIN`.

**Float literals:** `3.14`, `1e9`, `2.5e-3`. A literal is a float if it has a
fractional part (`.` followed by a digit) or an exponent. It is always a
64-bit double.

**Char literals:** `'a'`, `'\n'`. The value is the byte value (0–255) and the
type is **`int`**, not `char` (see quirk Q1).

**Escapes** in `"..."`, `f"..."` and `'...'`: `\n \t \r \0 \\ \' \" \{ \} \xHH`.
An unknown escape is an error.

**Strings:**
- `"..."` is null terminated and stored in the data segment. It may contain
  `\0`.
- A newline inside `"..."` is an error: text that spans lines is an f-string.
- There is no `"""` string. Writing one is an error that points to f-strings.

**f-strings:** `f"text {expr} more {expr:spec}"`. The hole text is parsed as
an expression *after* preprocessing, so macros don't expand inside holes. A
`:` inside a hole starts a format spec, so a ternary in a hole needs parens.
- An f-string may span lines. Newlines and each line's indentation are kept
  as written (a CRLF in the source becomes `\n`). A `\` at the end of a line
  joins the next line on, dropping the newline.
- A hole is plain code: it may hold quotes (`{concat(a, "!")}`), nested
  braces and newlines. An error inside a hole points at its own line and
  column.
- `\{` and `\}` are literal braces.
- Where an f-string lives (stack temporary or heap string) is described in
  6.9.

**Newline tracking:** every token records whether a newline came before it.
The statement and expression rules in 3.2 depend on this.

```c
let i = 42             // int
let h = 0xff           // int 255
let u = 42u            // uint
let big = 9223372036854775808   // wraps: int -9223372036854775808
let f = 2.5e-3         // float (a 64 bit double)
let c = 'a'            // int 97, not char (Q1)
let s = "tab\tend"     // char *, null terminated, escapes decoded
let m = f"{i} items at {f:.4} each"   // "42 items at 0.0025 each"
let t = f"<p>
  {concat(s, "!")} \{literal\}
</p>"                  // three lines; quotes nest inside the hole
let j = f"one long line, \
split in the source"   // the trailing \ drops the newline
```

## 2. Modules, packages and macros

### 2.1 Modules

Every `.cp` file is a module. `import` loads one; its top-level names are then
reached as `module.name`.

```c
// geometry.cp
struct point_t { float x; float y }
enum shape_t { circle(float r), square(float side), empty }
int made = 0                                   // module state: geometry.made
define UNIT 1.0                                // geometry.UNIT

point_t point(float x, float y) { made++; return point_t{x, y} }
float dist(point_t a, point_t b) => math.sqrt(_sq(b.x - a.x) + _sq(b.y - a.y))
float norm(point_t p) => dist(point_t{0.0, 0.0}, p)
point_t operator+(point_t a, point_t b) => point(a.x + b.x, a.y + b.y)
char * __str__(point_t p) => f"({p.x:.1}, {p.y:.1})"
float _sq(float v) => v * v                    // _name: private to geometry
```

```c
// main.cp
import "geometry"                  // geometry.cp next to this file, else in --lib
import "net/http" as web           // net/http.cp, called web here (default: http)
from "geometry" import point_t, dist   // these two also without the prefix

int main()
{
    let a = geometry.point(3.0, 4.0)
    point_t b = {6.0, 8.0}
    geometry.point_t c = a + b     // operator+ is found by type: no prefix
    println(c)                       // (9.0, 12.0): __str__ too
    println(a.norm())                // 5.000000: UFCS also searches a's struct's module
    println(dist(a, b))              // the from-import
    let s = geometry.circle(1.0)   // union members, enum members: geometry.<name>
    let u = geometry.UNIT          // defines too
    geometry._sq(2.0)              // error: '_sq' is private to module 'geometry'
    norm(a)                        // error: ... (did you mean geometry.norm? ...)
    let geometry = 1               // error: 'geometry' names a module imported in this file
}
```

- **Where:** `import "x"` looks for `x.cp` next to the importing file, then in
  `--lib` (default `lib/`), then in `<compiler>/lib`. The `.cp` is optional and
  a path may have folders (`"../shared/util"`). Imports belong at the top
  level of a file, at the start of a line.
- **Once:** each file loads once however often it is imported. Import cycles
  are fine (declaration order never matters, 3.1).
- **Names:** `import "x"` binds the name `x` (the file's name, which must be an
  identifier); `as y` picks another. Every top-level name of the module is
  `x.name`: functions, structs, enums and their members, union members,
  globals, typedefs, `define`s. `x.name` also works in f-string holes.
- **`from "x" import a, b`** loads `x` the same way and makes `a`, `b` usable
  without the prefix in this file (they stay `x.a` / `x.b` too).
- **Private:** a name starting with `_` can't be reached from another file
  (`x._helper`, `from "x" import _helper` are errors). Special functions
  (`__len__`, `__str__`, ... 8.9) and `_on_destroy` are not private.
- **Inside a module** a bare name means, in order: the module's own, a name
  from a `from` import, then a global one (std, and the main file's).
  Overloads from all of these join; on a tie the nearer one wins, so a
  module's private `_sq` never clashes with another file's `_sq`.
- **Found by type, no prefix needed:** operators and special functions stay
  global, so `a + b`, `for (let x in v)`, `println(v)`, `len(v)` work on a module's
  types anywhere. A UFCS call `p.norm()` also searches the module that declares
  `p`'s struct; a plain call `norm(p)` does not.
- **`match`** arms name union members bare or qualified:
  `circle(r) =>` and `geometry.circle(r) =>` both work.
- **std** is always loaded and unprefixed (`print`, `len`, `alloc`, ...).
  `lib/ds.cp`, `lib/math.cp`, `lib/regex.cp`, `lib/thread.cp`, `lib/net.cp`, `lib/web.cp`, `lib/time.cp`, `lib/process.cp`, `lib/pipe.cp`, `lib/signal.cp` are ordinary modules:
  `import "thread"` then `thread.spawn(f, 1)`, `m.lock()`. `lib/nums/` is a
  package (2.4).
- **`cpc --manual net`** prints a library's top comment: an example and an
  index of every public name. `cpc --manual` alone lists the libraries; a
  package and its modules work too (`cpc --manual nums`, `cpc --manual nums.tensor`).
- **Locals** can't take the name of a module imported in their file: pick
  another name or import it `as` something else.
- Error messages and `--emit-ast` show a module's names qualified:
  `geometry.point_t`.

`include` is gone: it pasted a file's text in. A program that still uses it
gets an error pointing at `import`.

### 2.2 Packages

A folder with a `_package.cp` file in it is a **package**. The rules follow
Python's (`_package.cp` plays the role of `__init__.py`):

```
geo/
  _package.cp      // geo.<name>: runs first, re-exports
  shapes.cp        // geo.shapes.<name>
  lines.cp         // geo.lines.<name>
  solid/
    _package.cp    // geo.solid.<name>: a package inside a package
    cube.cp        // geo.solid.cube.<name>
```

```c
// geo/_package.cp
from "shapes" import area, circle, square   // re-exported: geo.area, geo.circle
import "solid"                              // geo.solid
define VERSION 2
float _scale = 2.0                          // private to the package
char * describe() => f"geo v{VERSION}"

// geo/shapes.cp
import "."                                  // this package, as geo
enum shape_t { circle(float r), square(float side) }
float area(shape_t s) => match (s) { circle(r) => 3.0 * r * r, square(x) => x * x }
float scaled(float v) => v * geo._scale     // fine: same package

// geo/solid/cube.cp
import ".."                                 // the parent package: geo
int edges() => 12
```

```c
// main.cp
import "geo"                         // geo/_package.cp
import "geo.shapes" as sh            // or "geo/shapes"; default name: shapes
from "geo" import describe, lines    // a name, and a whole module
from "geo/solid" import volume

int main()
{
    println(geo.describe(), geo.VERSION)              // geo v2 2
    println(geo.area(geo.circle(1.0)))                // 3.000000: re-exported
    println(sh.area(sh.square(3.0)))                  // 9.000000
    println(geo.lines.length(3.0, 4.0))               // 10.000000: loaded on first use
    println(geo.solid.cube.edges())                   // 12
    geo.shapes.shape_t s = geo.square(2.0)          // types: the full path works too
    geo._scale                                      // error: '_scale' is private to module 'geo'
}
```

- **What a package is:** `import "geo"` finds the folder `geo/` (next to this
  file, then in `--lib`, ...). If it holds `_package.cp`, that file is the
  module `geo`. A package wins over a `geo.cp` next to it. A folder without
  `_package.cp` is an error that says so. The file can be empty.
- **Names:** a file in a package is `<package>.<file>`, so `geo/shapes.cp`'s
  `area` is `geo.shapes.area` and `geo/solid/cube.cp`'s is `geo.solid.cube.edges`.
  The folder names must be identifiers.
- **Python's order:** loading any module of a package loads `_package.cp`
  first. A package inside a package loads its parent's first.
- **Dotted access** walks the modules: `geo.shapes.area`. A submodule that no
  one imported is loaded the first time code names it (`geo.lines.length`).
  Python would need `import geo.lines` first. When a module and a name
  collide, the module wins.
- **Re-exports:** a `from` import in a module is visible through it, so the
  package's `from "shapes" import area` makes `geo.area` work everywhere, and
  `from "geo" import area` too.
- **`from "geo" import lines`** binds a submodule (like Python). `import
  "geo.shapes"` and `import "geo/shapes"` are the same. Both bind `shapes`,
  or the name you give with `as`.
- **Relative imports**, as in Python:
  - `"."` is this file's package, and `".shapes"` is `shapes` in it;
  - `".."` is the parent package, and `"..util"` is `util` in it;
  - they look only next to the file, never in `--lib`.
- **Private names:** `_name` is private to the **package**, not just the file.
  Every module inside `geo` (and inside `geo.solid`) can use `geo._scale`;
  code outside the package can't.
- **std libs** can be packages too: drop a folder with `_package.cp` into
  `lib/`.

**Submodules in one file.** A module can hold submodules as blocks, without
a folder: `submodule name { ... }` at the top level of a module makes
`<module>.name`. lib/files.cp is built this way (`files.directory.list`,
`files.path.join`).

```c
// geo.cp
define SCALE 10
int _secret() => 7
submodule inner
{
    int scaled(int v) => v * SCALE + _secret()     // the parent's macros and names, private ones too
    int via_sibling() => other.twice(3)            // a sibling by its short name
    submodule deep { int f() => inner.scaled(1) }  // nested: geo.inner.deep.f
}
submodule other { int twice(int v) => v * 2 }
int use() => inner.scaled(2)                       // the module uses it by its short name

// main.cp
import "geo"
from "geo" import inner
println(geo.inner.scaled(1), inner.scaled(0), geo.inner.deep.f())
```

- Code in a block sees its own names first, then the enclosing module's
  (macros, imports and `_private` names included), then the global ones.
- Inside the module, a submodule is used by its short name (`inner.scaled`),
  from any block, before or after its definition. A local can't take that name.
- Only modules have them: a block in the main file is an error.

### 2.3 Macros

Macros work on tokens, before parsing.

- `define NAME tokens...` is an object-like macro. The body runs to the end of
  the line. Every later `NAME` token is replaced. There are no function-like
  macros. A module's defines are `module.NAME` elsewhere.
- `lib/std.cp` is loaded **before** the user file unless `--no-std` is given,
  so std's globals come before user globals in source order (this matters
  for 9.3).

```c
define BUF_SIZE 4096     // every later BUF_SIZE token becomes 4096
define GREETING "hello"  // any tokens up to the end of the line

char buf[BUF_SIZE]
println(GREETING)          // hello
println(f"{BUF_SIZE}")     // error: unknown identifier (no macros in f-string holes)
```

### 2.4 `nums`: tensors (numpy / pytorch style)

`import "nums"` loads the package `lib/nums/`. Its first module,
`nums.tensor`, is an n-dimensional array, `nums.tensor<T>` for any number
type (every name is also `nums.<name>`). It runs on the cpu; float32 and
float work in SIMD lanes and matmul is split over threads.

```c
import "nums"

let a = nums.arange(6.0).reshape(2, 3)     // [[0, 1, 2], [3, 4, 5]]: float, like numpy
let w = nums.randn(3, 4)                   // math.seed(n) makes it repeatable
let y = a @ w + 1.0                        // matmul, then a number broadcast to every element
println(y.shape_str(), y.sum(), y.mean(0))   // (2, 4) ... [.., .., .., ..]: dim 0 reduced
println(a)                                 // [[0.0000, 1.0000, 2.0000],
                                           //  [3.0000, 4.0000, 5.0000]]

let x = nums.arange(-3, 4)                 // ints: the type comes from the arguments
println(x * x, x > 0, nums.where(x > 0, x, 0))   // a tensor<bool> mask, then a pick
let f = nums.full((float32)0.5, 1024, 1024)      // float32: half the memory, 4 lanes per op
let g = f.to_float()                       // to_float / to_float32 / to_int / cast(t, (int8)0)
```

**Views share memory.** `reshape`, `transpose`, `permute`, `slice`,
`t[i]`, `select`, `unsqueeze`, `squeeze` and `expand` return a new tensor
over the same buffer, like pytorch. The buffer is reference counted: each
view keeps it alive and the last one frees it. Writes through a view are
seen by every other view. `clone` copies; `contiguous` copies only when it
has to.

```c
let m = nums.zeros(3, 4)
m[1].fill(7.0)                     // row 1 (a view) of m
m.slice(1, 2, 4).fill(-1.0)        // columns 2 and 3
m.at(0, 0) = 5.0                   // at(...) is a T&: an element
m.transpose().at(3, 2) = 9.0       // m[2][3]
let col = m.slice(1, 0, 1)         // shape (3, 1): still m's memory
let copy = m.clone()               // its own buffer
```

**Broadcasting** follows numpy: shapes line up from the right, and a size-1
(or missing) dimension stretches to match. A plain number works on either side
of `+ - * /`. It converts to the element type, so `t + 2` works on a float
tensor. `+= -= *= /=` write in place, through views too.

```c
let col = nums.arange(3.0).reshape(3, 1)
let row = nums.arange(4.0)
println(col + row)                   // (3, 4)
println(10.0 - row, 2 * row)
row *= 0.5                         // in place
```

| group | names |
|---|---|
| create | `zeros ones full(v, ...dims) arange linspace eye array(...values) from_ptr rand randn zeros_like ones_like full_like empty_like` |
| views | `reshape(...dims)` (one -1 is inferred) `flatten transpose permute slice(dim, lo, hi, step) t[i] select(dim, i) squeeze unsqueeze expand share contiguous clone` |
| elementwise | `+ - * /`, `-t`, `abs sqrt exp log sin cos tanh sigmoid relu square pow clamp maximum minimum map(f)` |
| masks | `< <= > >= == !=` give `tensor<bool>`; `where any all count_nonzero equal allclose` |
| reductions | `sum prod mean max min var std norm argmax argmin`: over everything (a number), or `(dim, keepdim = false)` (a tensor) |
| linear algebra | `matmul` / `@` (1-d, 2-d, batched over leading dims), `dot outer`; `nums.set_threads(n)` (0: every cpu) |

How it is fast:
- Elementwise ops walk all operands together in memory order. Adjacent
  dimensions that are contiguous in every operand merge into one, so a
  contiguous op (or one with a broadcast number) is a single flat loop of
  `f32x4` / `f64x2` operations.
- matmul keeps a 4 x 8 (float32) or 4 x 4 (float) block of the result in
  registers while it runs down k, over cache-sized panels. Large products are
  split by rows over threads. That is about 20 GFLOPS per core in float32.
- Reductions use four vector accumulators.
- Integer `/` is C's (it truncates). Indexes, `dim` and `slice` bounds may be
  negative (counted from the end), and they are always checked.

## 3. Program structure

### 3.1 Top level

A file is a sequence of:
- `struct`, optionally `template<T, ...> struct`;
- `enum`;
- functions, optionally templated, including `operator<sym>` functions;
- global variables (`type name [= init]`, `let name = init`; several can share
  one declaration with commas).

Top-level **declaration order never matters** for name lookup: structs,
functions and enums are hoisted (registered before any body is compiled).
Global *initializers* still run in source order (9.3).

```c
int main() => helper(2)              // helper is declared further down: fine

int helper(int x) => x * 21

struct node_t { int value; node_t * next }   // contains itself through a pointer
enum color_t { red, green, blue = 10 }       // int constants: 0, 1, 10

int counter = 1, limit = 100         // typed globals
let greeting = "hi"                  // a global with an inferred type
```

### 3.2 Statement termination (optional semicolons)

A statement ends at `;`, at a newline, at `}`, or at end of file. Several `;`
in a row are allowed.

Inside `(...)`, `[...]` and `{...}` initializer lists, newlines are ignored.

Outside brackets:
- **A binary operator at the start of a line ends the previous expression.**
  The line `+ x` starts a new statement, and since a statement whose value
  is dropped and that does nothing (`+ x`, `a == b`, `x`) is an error
  (*expression result unused*), the mistake doesn't compile. Wrap a
  multi-line expression in `( )`, or end each line with the operator.
- `(` (call), `[` (index) and postfix `++`/`--` must be on the same line as
  the expression they apply to. On a new line they start a new statement.
- `.` and `->` member access **may** continue on the next line.
- `return` followed by a newline is `return` with no value.

```c
let a = 1
let b = 2; let c = 3          // ';' separates statements on one line

let total = (a                // inside ( ) newlines are ignored
             + b
             + c)             // 6

let sum = a +                 // a trailing operator continues the expression
          b                   // 3

let oops = a
    + b                       // error: expression result unused (+b is its own statement)
a == b                        // error: the same (did you mean a = b?)

let px = point
    .x                        // member access may continue on the next line

return                        // `return` then a newline: returns nothing ...
    42                        // ... and this is the next statement
```

## 4. Types and memory representation

| type | size | align | representation |
|---|---|---|---|
| `void` | 0 | – | no value |
| `bool` | 1 | 1 | byte, normally 0 or 1 (see Q2) |
| `char` | 1 | 1 | **unsigned** byte, text: prints as a character |
| `byte` | 1 | 1 | unsigned byte, a number: prints as 0..255 |
| `int` | 8 | 8 | 64-bit two's complement |
| `uint` | 8 | 8 | 64-bit unsigned |
| `float` | 8 | 8 | IEEE-754 double |
| `int8` `int16` `int32` | 1 2 4 | = size | signed two's complement; a value is held sign extended to 64 bits |
| `uint16` `uint32` | 2 4 | = size | unsigned; held zero extended (`byte` is the unsigned 8-bit one) |
| `float32` | 4 | 4 | IEEE-754 single; held as a double, every result rounded to single |
| `T*` | 8 | 8 | address |
| `T&` | 8 | 8 | address, automatically dereferenced; only for parameters, results and for-in variables |
| `T[n]` | n·size(T) | align(T) | contiguous elements |
| `bytes<N>` | N | 1 | N raw bytes, a value (see below) |
| `fn(A, B) -> R` | 8 | 8 | a function value (a record, 11.3) |
| `extern fn(A, B) -> R` | 8 | 8 | a C function's address, called the C way (8.11) |
| `struct` | see below | max field align | C-like layout |
| tuple `(A, B)` | as struct | | anonymous struct with fields `_0`, `_1`, ... |
| enum name | 8 | 8 | alias for `int` |

**Sized types** (`int8 int16 int32 uint16 uint32 float32`) exist for C's
data and for compact storage. They follow the rules `char` and `byte`
already follow:
- arithmetic promotes them, as in C: `int32 + int32` is an `int`, so it
  can't overflow on the way;
- storing narrows: assigning an `int` to an `int32` wraps, like C's cast;
- `++`, `--` and `op=` wrap in the variable's own type (`int8` 127 + 1 is -128);
- a `float32` computes in double and rounds to single after every
  operation. For `+ - * /` and square root that gives exactly the result C's
  `float` arithmetic gives.

```c
struct pixel { uint16 r; uint16 g; uint16 b; byte a }   // 8 bytes, as in C
int32 a = 2000000000
println(a + a)              // 4000000000: an int, no overflow on the way
int32 b = a + a           // stored: wraps to -294967296
int8 small = 127
small++                   // -128
uint32 u = -1             // 4294967295
float32 f = 0.1
float32 g = 0.2
println(f + g == (float32)0.3) // true: single precision, as C's 0.1f + 0.2f == 0.3f
println(f + g == 0.3)       // false: 0.3 is a double, so the comparison is in double
println((float)f == 0.1)    // false: f holds the single nearest 0.1
```

**Struct layout:**
- fields are placed in declaration order;
- each field's offset is rounded up to its alignment;
- total size is rounded up to the struct's alignment;
- an empty struct has size 1.

A struct that contains itself by value is an error; through a pointer is fine.

**Template structs** are instantiated per distinct argument list.
`stack_t<int>` and `stack_t<float>` are different types. The mangled name is
`name<arg, ...>`.

**Type identity:** primitives by kind; pointers, references and arrays
structurally (arrays include their length); structs by instance; function
types structurally (return type and parameter types).

**Strings** are plain `char*`. There is no string type.

**`typedef T name`** gives an existing type a second name at top level. It
is an alias, not a new type: `name` and `T` are interchangeable everywhere
(assignments, overloads, templates). `T` can be any type: a pointer, a
`const` view, an array (C style suffix), a function type, `bytes<N>`, a
template instance, or another typedef. The target may be declared later in
the file; cycles are an error. A typedef takes no template arguments of its
own, and it can't be declared inside a function.

```c
typedef int                 id_t
typedef const char *        cstr
typedef float               vec3_t[3]          // the array size goes after the name, as in C
typedef fn(int, int) -> int binop_t
typedef bytes<32>           hash_t
typedef stack_t<id_t>       id_stack           // a template instance
typedef node_t *            node_ptr           // node_t may come later

id_t a = 40
int b = a + 2                                  // same type: mixes freely with int
int apply(binop_t f, int x, int y) => f(x, y)
vec3_t v = {1, 2, 2}
let ids = id_t[16]                             // heap arrays work through the alias
println(sizeof(vec3_t))                          // 24
```

**`char` vs `byte`:** both are one unsigned byte and convert freely, like
every integer type. The only difference is meaning. `char` is text (it
prints as a character, and `char*` is a string). `byte` is a number (it
prints as 0..255, and `byte*` is just memory).

```c
char c = 'A'
byte b = 200
println(c)            // A
println(b)            // 200
println((byte)c)      // 65
byte w = 300        // stores the low 8 bits: 44
```

**`bytes<N>`** is a primitive of N raw bytes (N ≥ 1: a literal or a named
constant) that behaves as a *value*, unlike `char[N]`. It is meant for keys,
hashes, addresses, fixed-width names and wire formats.
- It copies on assignment, passes and returns **by value** (like a struct), and
  is zero initialized.
- `b[i]` is a `byte` lvalue (a number 0..255). Under `--safe` it is bounds checked against N.
- `==` / `!=` compare bytewise between two `bytes<N>` of the same N. Sizes that
  differ don't compare.
- Initialize from `{1, 2, 3}` (one byte each, the rest zero) or from a string
  literal (zero padded; a string longer than N is an error).
- It converts implicitly to `char*`, `byte*` and `void*` (and their const
  forms), a view of its bytes, so std's string and memory functions accept it.
  A `const bytes<N>` only converts to the const forms.
- `for (let& x in b)` walks its bytes as `byte&` (`let x`: copies).
- An operator overload on `bytes<N>` takes priority over the built-in `==`.

```c
const KEY = 8
struct entry_t { bytes<KEY> key; int value }   // sizeof(entry_t) == 16

bytes<4> ip = {192, 168, 1, 20}
bytes<4> copy = ip               // a real copy
copy[3] = 21
println(copy == ip)                // false: bytewise compare
println(ip[0])                     // 192: b[i] is a byte

bytes<16> name = "bob"           // zero padded
println(name)                      // bob: a const char* view
memcpy(name, "alice", 5)         // a char* view: writes into name

int checksum(bytes<4> b) { int s = 0; for (let x in b) s += x; return s }  // by value
bytes<2> bad = "abc"             // error: the string is 3 bytes: it doesn't fit bytes<2>
```

```c
struct header_t { char tag; int size; bool live }
println(sizeof(header_t))      // 24: tag at 0, size at 8 (aligned), live at 16, rounded up

(int, char *) pair = (1, "one")   // a tuple: an anonymous struct with fields _0, _1
println(pair._1)                    // one

template<T> struct box_t { T value }
box_t<int> a = {5}                // box_t<int> and box_t<float> are different types
box_t<float> b = {2.5}

enum level_t { low, high }
level_t l = high                  // just an int
int n = l + 1                     // 2
```

### Vectors (SIMD)

Ten built in **vector types** hold the lanes of one 16 byte SSE register, as
values. They need no import:

| type | lanes | | type | lanes |
|---|---|---|---|---|
| `f32x4` | 4 × `float32` | | `f64x2` | 2 × `float` |
| `i8x16` / `u8x16` | 16 × `int8` / `byte` | | `i16x8` / `u16x8` | 8 × `int16` / `uint16` |
| `i32x4` / `u32x4` | 4 × `int32` / `uint32` | | `i64x2` / `u64x2` | 2 × `int` / `uint` |

Every operator works **lane by lane** and compiles to SSE instructions
(`addps`, `pmulld`, `pcmpgtb`, ...). A number on either side is **splat** to
every lane; a constant splat is 16 bytes of data, with no code at run time.

```c
f32x4 a = {1, 2, 3, 4}           // an initializer list fills lanes in order (the rest stay 0)
f32x4 one = 1.0                  // a number: every lane
let b = a * 2.0 + a              // [3, 6, 9, 12]
b -= one                         // compound assignment: [2, 5, 8, 11]
let c = f32x4{4, 3, 2, 1}        // a literal, like a struct's
println(b, b.x, b[3], sizeof(f32x4))   // [2.000000, 5.000000, 8.000000, 11.000000] 2.000000 11.000000 16
b[0] = 7                         // v[i] is lane i, an lvalue; checked like an array index
b.w = 0                          // up to 4 lanes are also fields x y z w

i32x4 i = {1, -2, 3, -4}
println(i * i, i << 2, i >> 1, i & 3, ~i, -i)   // shifts: every lane by one integer count
println(i / 2, i % 3)              // integer division: lane by lane (no SSE instruction)
```

**Comparisons** give a **mask**: the signed integer vector of the same lane
width (`f32x4` → `i32x4`, `f64x2` → `i64x2`), each lane all ones (`-1`) where
true. A mask is not a truth value: test it with `any` / `all`, or use it with
`select` and the bit operators.

```c
f32x4 a = {1, 2, 3, 4}
let m = a > 2.0                  // i32x4 [0, 0, -1, -1]
println(any(m), all(m), bitmask(m))   // true false 12  (bitmask: lane i's top bit in bit i)
println(select(m, a, 0.0))         // [0, 0, 3, 4]: a where m is set, else 0
let big = m & (a < 4.0)          // combine masks with & | ^ ~
if (a > 2.0) ...                 // error: i32x4 is lane by lane, not one truth value
```

**Builtins** (the compiler's; also as methods: `v.sum()`, `a.min(b)`):

| call | result |
|---|---|
| `min(a, b)` / `max(a, b)` | lane by lane (`b` may be a number) |
| `min(v)` / `max(v)` / `sum(v)` | over the lanes: a scalar (`int`, `uint`, `float32` or `float`) |
| `dot(a, b)` | `sum(a * b)` |
| `abs(v)` / `sqrt(v)` | lane by lane (`sqrt`: float lanes) |
| `any(m)` / `all(m)` / `bitmask(m)` | some lane / every lane set / the lanes' top bits as an int |
| `select(m, a, b)` | `a`'s lanes where mask `m` is set, `b`'s elsewhere (bit by bit) |
| `shuffle(v, 3, 2, 1, 0)` | lane `i` is `v`'s lane `args[i]`: one constant per lane (`pshufd` for 32 / 64 bit lanes) |
| `swizzle(v, idx)` | bytes (`u8x16` / `i8x16`): lane `i` is `v[idx[i] & 15]`, 0 where `idx[i] >= 128` (`pshufb`: a 16 entry table lookup) |
| `to_str(v)` / `println(v)` | `[1, 2, 3, 4]` |

```c
f32x4 v = {3, 1, 4, 1}
println(sum(v), min(v), max(v), dot(v, v))     // 9 1 4 27
println(shuffle(v, 3, 2, 1, 0), v.sqrt())     // [1, 4, 1, 3] [1.732051, 1, 2, 1]
u8x16 hex = {'0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'}
u8x16 nib = {1, 15, 0, 10}
println(swizzle(hex, nib))          // [49, 102, 48, 97, 48, ...]: "1f0a0..."
```

**Conversions**: `(T)v` between vectors with the same number of lanes
converts each lane, as `(T)x` does a scalar (`f32x4` ↔ `i32x4` in one
`cvttps2dq` / `cvtdq2ps`; `i32x4` ↔ `u32x4` keep the bits; others lane by
lane). `(T)x` of a number splats it. To see the same 16 bytes as another
type, go through a pointer.

```c
f32x4 n = {-1.5, 2.7, -0.2, 9.9}
println((i32x4)n)                  // [-1, 2, 0, 9]: toward zero
let bits = *(u32x4 *)&n          // the same bytes, as u32x4
let h = (i16x8)7                 // every lane 7
let w = (f64x2)i64x2{3, -4}      // [3, -4]
(i64x2)i32x4{1, 2, 3, 4}         // error: the lane counts differ
```

**Memory**: a vector is 16 bytes, aligned to 16 inside a struct. Load
and store any 16 bytes through a pointer cast. Unaligned addresses are fine
(`movups`).

```c
float32 * x = (float32 *)alloc(n * 4)      // y = 0.5 * x + y, four lanes at a time
for (int i = 0; i + 4 <= n; i += 4)
{
    let p = (f32x4 *)&y[i]
    *p = *(f32x4 *)&x[i] * 0.5 + *p
}

struct particle { f32x4 pos; f32x4 vel }    // fields, by value params, returns, arrays,
void step(particle & p, float32 dt) { p.pos += p.vel * dt }   // ds.vector<f32x4>: all as any struct
f32x4 lerp(f32x4 a, f32x4 b, float32 t) => a + (b - a) * t
```

- Floats take `+ - * /`, compares, `min max abs sqrt`; no bit operators
  (compare into a mask, then `select`). Integers take everything but `sqrt`;
  `+ - *` wrap around like the lane type.
- What SSE has no instruction for is compiled lane by lane, with the same
  result: `*` on 8 and 64 bit lanes, `/` and `%`, `<` on unsigned lanes,
  shifts of 8 bit lanes, `>>` of `i64x2`, `min` / `max` / `abs` of 64 bit
  lanes, `shuffle` of 8 / 16 bit lanes.
- A shift by the lane width or more gives 0 (`>>` of a signed lane: its
  sign), as the SSE instructions do.
- The instructions are SSE2 plus SSE4.1 / 4.2 and SSSE3 (`pmulld`, `pminsd`,
  `pcmpgtq`, `pabsd`, `pshufb`): every x86-64 CPU since about 2009. No AVX.
- A vector crosses into C as a struct of its lanes (`struct { float x, y, z, w; }`),
  not as `__m128`.
- **Speed:** in the optimized build a vector local lives in an xmm register
  when it is only used whole (operators, assignment, `+=`) and no call
  happens while it lives. Reading or writing one lane (`v.x`, `v[i]`)
  keeps it in memory. `acc += x * b` computes straight into `acc`.
  `f32x4 x = a[i]` splats from memory in two instructions (`movss`,
  `pshufd`). Keep a hot loop's vectors whole and its calls outside.

### Tagged unions

An `enum` whose members carry values is a **tagged union**: an 8 byte tag
(the member's index) followed by the largest member's values. Members are
built by name, read with `match`, and `?` passes failures up.

```c
enum shape { circle(float r), rect(float w, float h), empty }
template<T> enum result { ok(T value), err(char * msg) }   // unions may be templates

shape s = circle(2.0)                 // a member with values: called like a function
shape e = empty                       // one without: just its name
area(shape s) => match (s)
{
    circle(r)  => 3.14 * r * r        // r, w, h: references into s
    rect(w, h) => w * h
    else       => 0.0                 // or list every member
}

result<int> parse(char * s)
{
    if (!s[0]) return err("empty")    // result<int> comes from the function's type
    return ok(s[0] - '0')
}
result<int> sum2(char * a, char * b)
{
    int x = parse(a)?                 // ok: its value; err: returned as is
    return ok(x + parse(b)?)
}
```

- std's own `RESULT<T>`, `OPTION<T>` and `ERROR` are tagged unions like
  these, with error handling built around them (8.10).
- Member names are global: one can't be reused by another union, a function
  or an enum constant.
- A template union's arguments come from the member's values, or from where
  the value goes (a declared variable, an assignment, a `return`). When
  neither says, `err("x")` is an error: give the variable a type.
- **`match (u) { ... }`**: one arm per member (`name(a, b) => ...`, `_` skips a
  value; `a, b => ...` covers several members without values), or `else =>`.
  A missing member is a compile error. When every arm is an expression the
  match is a value of their common type; an arm with a `{ block }` makes it a
  statement. Arms bind references: assigning to them changes the subject.
  From 4 members up it dispatches through a jump table.
- **`u?`**: `u`'s first member is the success: `u?` is its (single) value.
  Any other member returns from the current function at once (running its
  defers), as the member with the same name and values of the function's own
  result type, so `result<int>`'s `err` passes up through a function
  returning `result<float>`.

## 5. Conversions

### 5.1 Implicit conversions

Implicit conversions apply in assignment, initialization, `return` and
argument passing. Allowed:

| from → to | what it does |
|---|---|
| same type | nothing |
| any integer kind (`int uint char byte bool`, the sized ints) → another integer kind | see below |
| integer kind → `float` / `float32` | `I2F` (`U2F` from `uint`), then rounded for `float32` |
| `float32` → `float` | nothing (it is held as a double) |
| `float` → `float32` | rounds to single precision, as in C |
| a named function → `extern fn(...)` | where C expects a function: a callback (8.11) |
| `T[n]` → `T*` or `void*` | array decays to the address of its first element |
| `void*` ↔ any `T*` | nothing (bits unchanged) |
| `T*` → `U*` | nothing (allowed, C-style laxness) |
| function value → `void*` | nothing |

Integer-to-integer conversions:
- to `char`, `byte`, `uint16`, `uint32`: keeps the low bits (masks);
- to `int8`, `int16`, `int32`: keeps the low bits, sign extended (`SEXT`);
- to `bool`: becomes `!= 0`, so 0 or 1;
- `int` ↔ `uint`: bits unchanged;
- a value that already fits (`int16` → `int32`, `byte` → `int16`) costs nothing.

Overloads prefer `int` for a sized int: `println(int32)` picks `println(int)`
over `println(uint)` or `println(char)`, as C's integer promotion would.

`float` → integer is **not** implicit. You need a cast.

Overload resolution ranks implicit conversions by cost (see 8.2).

```c
char  c = 300            // integer -> char masks: 44
bool  b = 7              // integer -> bool: true (1)
float f = 3              // integer -> float: 3.0
uint  u = -1             // int -> uint: the bits are unchanged
int arr[4]
int * p = arr            // an array decays to a pointer to its first element
void * v = p             // any pointer <-> void *
char * bytes = p         // T* -> U*: allowed, like C
int n = 2.5              // error: cannot convert 'float' to 'int' (use a cast)
```

### 5.2 Casts `(T)expr`

| cast | what it does |
|---|---|
| integer kind → `float` | `I2F` (`U2F` from `uint`) |
| `float` → integer kind | `F2I`: truncates toward zero, then narrows like any int (`(int8)200.0` is -56). **No normalization for `bool`** (Q2). |
| between any two numeric types | as the implicit conversions above |
| any → `char` | `& 0xff` |
| any non-float → `bool` | `!= 0` |
| among `int`, `uint`, pointers, function types | nothing (bits unchanged) |
| pointer → `extern fn(...)` | nothing: a C function's address (from `load_dynamic_func`) |
| `fn(...)` ↔ `extern fn(...)` | error: a .cp function value is not a C function (8.11) |
| to or from a struct | error |

`F2I` of NaN or of an out-of-range value gives `0x8000000000000000`
(x86 `cvttsd2si` behavior).

```c
println((int)3.99)         // 3: truncates toward zero
println((int)-3.99)        // -3
println((char)-1)          // 255 as a char, printed as that byte
println((int)(char)-1)     // 255
println((bool)42)          // true
println((uint)-1)          // 18446744073709551615
println((int)(0.0 / 0.0))  // -9223372036854775808: NaN has no integer value
let f = (fn(int) -> int)address   // integers, pointers and functions: bits unchanged
println((int8)300, (uint16)70000, (int32)-1.9)  // 44 4464 -1
```

## 6. Expressions

### 6.1 Precedence (highest first)

| level | operators | associativity |
|---|---|---|
| postfix | `f()` `a[i]` `.` `->` `x++` `x--` | left |
| unary | `-` `+` `!` `~` `*` `&` `++x` `--x` `(T)cast` | right |
| multiplicative | `*` `/` `%` `@` | left |
| additive | `+` `-` | left |
| shift | `<<` `>>` | left |
| relational | `<` `<=` `>` `>=` | left |
| equality | `==` `!=` | left |
| bit and / xor / or | `&`, then `^`, then `\|` | left |
| logical | `&&`, then `\|\|` | left |
| ternary | `c ? a : b` | right |
| assignment | `= += -= *= /= %= &= \|= ^= <<= >>= @=` | right |

Unary `+` does nothing. `(name)` is a parenthesized expression. `(name*)`,
`(int)`, `(fn(...) -> R)` are casts. `(a, b)` is a tuple literal.

```c
println(1 + 2 * 3 << 1)    // 14: ((1 + (2 * 3)) << 1)
println(5 & 4 == 4)        // 1: == binds tighter than & (as in C): 5 & (4 == 4)
println(-2 * -3)           // 6: unary minus binds tighter than *
let x = flag ? 1 : 2     // the ternary binds looser than everything but assignment
a = b = 0                // assignment is right associative: a = (b = 0)
```

### 6.2 Evaluation order

Evaluation order is fixed. Optimizers must keep it whenever a side effect
could be observed.

| construct | order |
|---|---|
| binary operator `a op b` | `a`, then `b` |
| `a = b` (scalar or struct) | **`b` first, then the address of `a`** (verified: `a[bump()] = bump()` writes the first `bump()` result into slot 2) |
| `a op= b` | address of `a` (once), load `a`, then `b` |
| `x++`, `++x` | address once; load; add; store |
| function call `f(x, y)` | arguments left to right as written (named ones too), then omitted defaults in parameter order, then the call |
| UFCS `o.f(x)` | `o` (its address) is argument 0, so it is evaluated first |
| call through a value `fp(x)` / `s.field(x)` | arguments left to right, **then** the callee expression |
| C function pointer `cf(a, b)` | `a`, `b`, then `cf` (as any call through a value) |
| `syscall(n, a, b)` | `n`, `a`, `b` |
| `&&`, `\|\|` | short circuit: the right side runs only if needed |
| `c ? a : b` | `c`, then exactly one of `a` or `b` |
| tuple literal / `return a, b` | elements left to right |
| f-string | holes left to right; the literal pieces have no effects |
| switch | scrutinee once; then case labels **at runtime, in order**, until one matches |

```c
int counter
int next() { counter++; return counter }

int a[4]
a[next()] = next()           // the right side first: a[2] = 1
println(f"{next()} {next()}")  // holes left to right: "3 4"
println(next() - next())       // left operand first: 5 - 6 = -1
```

### 6.3 Arithmetic

The operands' common type is found in this order:
1. if either is `float` → `float`;
2. else if either is a pointer → that pointer type;
3. else if either is a function → that function type;
4. else if either is `uint` → `uint`;
5. else `int`.

So `char` and `bool` operands are promoted to `int`.

Integer arithmetic is 64-bit and **wraps on overflow** (no traps, no UB
exploitation).

| op | `int` | `uint` / pointer | `float` |
|---|---|---|---|
| `+ - *` | wrapping | wrapping | IEEE |
| `/` | signed, truncates toward zero (`-7/2 == -3`) | unsigned | IEEE |
| `%` | sign follows the dividend (`-7%2 == -1`) | unsigned | **error** |
| `& \| ^` | bitwise | bitwise | error |
| `<<` | shift; **count taken mod 64** (`1<<65 == 2`) | same | error |
| `>>` | **arithmetic** shift (`-16>>2 == -4`) | **logical** shift | error |

- Integer `/` or `%` by zero raises **SIGFPE**, and so does `INT_MIN / -1`.
  With std linked, this prints a crash trace and exits with 136.
- Unary `-`: integer negation (result `int`, or `uint` for a `uint` operand)
  or float negation (sign-bit flip, so `-0.0` works).
- `~` is a bitwise not and keeps the operand's type.

**Pointer arithmetic:**
- `p + i`, `i + p`, `p - i`: `i` is scaled by the element size; the result has
  the pointer type, and an array operand decays to a pointer.
- `p - q` gives the element count: the byte difference is divided (with
  *signed* division) by the element size; the result is `int`.
- `p + q` is an error.

```c
println(-7 / 2)                // -3: truncates toward zero
println(-7 % 2)                // -1: the sign follows the dividend
println(1 << 65)               // 2: the shift count is taken mod 64
println(-16 >> 2)              // -4: arithmetic shift on int
println((uint)16 >> 2u)        // 4: logical shift on uint
println(9223372036854775807 + 1)   // -9223372036854775808: wraps, never traps
println(7 / 0)                 // SIGFPE: crash trace, exit code 136

int a[8]
int * p = a
int * q = p + 3              // three elements on: 24 bytes
println(q - p)                 // 3
```

### 6.4 Comparisons and truth

- All comparison operators give a `bool` with value 0 or 1.
- Integers compare signed, except: if the common type is `uint` **or a
  pointer**, they compare unsigned. So `-1 > 0u` is `true`.
- Floats: `==` is false on NaN, `!=` is true on NaN, and `< <= > >=` are false
  if either side is NaN.
- **Truth test** (in `if`, `while`, `for`, `?:`, `!`, `&&`, `||`): a float is
  true iff `!= 0.0` (so NaN is true). A struct is true by `__bool__(x)`, else
  `__len__(x) != 0` (8.9), and is an error with neither. Everything else is
  true iff any of its 64 bits is non-zero.
- `!x` gives 0 or 1. `a && b` and `a || b` give 0 or 1, never the operand's
  value.

```c
println(-1 > 0u)               // true: compared as uint
let nan = 0.0 / 0.0
println(nan == nan)            // false
println(nan != nan)            // true
println(nan < 1.0)             // false
if (nan) println("NaN is truthy")   // printed: a float is true iff != 0.0
println(!5)                    // false
println(3 && 4)                // true (1), never the operand's value
```

### 6.5 Ternary

The type is the common type of the two branches:
- the same type if both branches match;
- `float` if either branch is a float and both are numeric;
- the integer common type (6.3) if both are integers;
- the non-`void*` pointer type if both are pointers;
- otherwise an error.

Each branch is converted to that type.

```c
let x = big ? 1 : 2.5        // float: the int branch converts to 1.0
char * p = full ? buf : null // char *: null (void *) takes the other side's type
let s = n > 1 ? "items" : "item"
```

### 6.6 Member, index and dereference

- `s.f` on a struct value or reference; `p->f` on a struct pointer.
  `s.f` where `s` is a pointer is an error. `p->f` with `--safe` null-checks
  `p`.
- `a[i]` works on arrays and pointers; `i` must be an integer type. Arrays are
  bounds-checked only with `--safe`, as `(uint)i < n`. Pointers are never
  bounds-checked.
- `*p` reads through `p`; `--safe` null-checks it. `&x` takes the address of
  any lvalue. A struct rvalue (a call result, say) already lives in a
  temporary, so `&` of it gives the temporary's address.
- Lvalues: variables, `s.f`, `p->f`, `a[i]`, `*p`.

```c
struct pt_t { int x; int y }
pt_t p = {1, 2}
pt_t * pp = &p
p.x = 5                      // on a value (or a reference)
pp->y = 6                    // through a pointer (null checked with --safe)
(*pp).x = 7                  // the same as pp->x
int a[3]
a[1] = 9                     // bounds checked with --safe
int * at = &a[1]             // the address of any lvalue
```

### 6.7 Assignment

- The value of `a = b` is the stored value, converted to `a`'s type.
- Struct and array assignment is a byte copy (`memcpy` semantics). Copying
  between *partially* overlapping memory is unspecified. That can only happen
  through pointer casts, and the optimized build copies 8 bytes at a time.
  Copying an object onto itself is fine.
- `x = {...}` (an initializer list) zeroes `x` and then fills it (see 9.2).
  The expression's value is `int` 0.
- Compound assignment:
  - integer target with a float right side: computed in float, then `F2I`
    back to the target;
  - pointer target: only `+=` and `-=`, scaled by the element size;
  - struct target: `operator op=` or `operator op` (see 6.8).
- The target must not be `const` (see 9.6).

```c
pt_t a = {1, 2}
pt_t b = a              // a byte copy: b is independent of a
b.x = 10                // a.x is still 1
a = {.y = 5}            // zero all of a, then fill: a is {0, 5}
int n = 10
n += 2.7                // computed in float, truncated back: 12
char * s = "hello"
s += 1                  // pointers: += and -= only, scaled by the element size
println(s)                // ello
let v = (n = 3) * 2     // an assignment's value is the stored value: 6
```

### 6.8 Operator overloading

An overload is a plain **free function** named `operator<sym>`, declared at
top level like any other function. There are no member operators. It is used
when an operand is a struct, and resolved like any overloaded call, so it can
be a template, take `T&` / `const T&`, mix in primitives (`float * vec2_t`),
and so on.

| written | becomes | notes |
|---|---|---|
| `a op b` | `operator op(a, b)` | any binary op, including `@`, `&&` and `\|\|`. Either operand may be the struct. |
| `op a` | `operator op(a)` | unary `-` `!` `~`. Same name as the binary form; the argument count picks it. |
| `++a` / `a++` / `--a` | `operator++(a)` / `operator--(a)` | take the target as `T&`. Prefix and postfix call the same function. |
| `a = b` | `operator=(a, b)` | only if declared; otherwise a struct assignment is a byte copy. |
| `a op= b` | `operator op=(a, b)` | if declared, else `a = a op b` through `operator op`. `a` is evaluated once. |
| `a[i]` | `*operator[](a, i)` | return a `T*` and `a[i]` is an lvalue: read, assign and `&a[i]` all work. Return a value and it's read only. |
| `*a` | `*operator*(a)` | like `[]`: return a pointer to get an lvalue (smart pointers). |
| `f(x, y)` | `operator()(f, x, y)` | `f` is a struct variable. |

- **Not overloadable:** `.` and `->` always mean the field. Unary `&` always
  takes the address, because the compiler uses it for `v.f()` and `T&`
  arguments. Declaring `operator .` or `operator ->` is an error.
- **`@` has no built-in meaning.** It sits at `*` precedence and exists only
  for overloads (dot products, matrix products, composition). `2 @ 3` is an
  error.
- **Derived comparisons:** when `!=`, `>`, `<=` or `>=` has no overload of its
  own, it is built from `==` and `<`: `a != b` is `!(a == b)`, `a > b` is
  `b < a`, `a <= b` is `!(b < a)`, and `a >= b` is `!(a < b)`. Write
  `operator==` and `operator<` and all six work.
- On struct operands `&&` and `||` are ordinary calls: both sides are
  evaluated, with no short circuit.
- With no matching overload it's an error. Nothing falls back to bytewise
  comparison.
- Constness is respected. Overloads can be split on `T&` vs `const T&` (see
  `operator[]` below). A `const` operand only matches by-value or `const T&`
  parameters.

```c
struct vec2_t { float x; float y }

vec2_t operator + (vec2_t a, vec2_t b) { vec2_t r = {a.x + b.x, a.y + b.y}; return r }
vec2_t operator - (vec2_t a)           { vec2_t r = {-a.x, -a.y}; return r }       // unary
vec2_t operator * (float k, vec2_t a)  { vec2_t r = {a.x * k, a.y * k}; return r } // float * vec
float  operator @ (vec2_t a, vec2_t b) => a.x * b.x + a.y * b.y                  // dot product
bool   operator == (const vec2_t & a, const vec2_t & b) => a.x == b.x && a.y == b.y
bool   operator < (vec2_t a, vec2_t b) => a.x * a.x + a.y * a.y < b.x * b.x + b.y * b.y

vec2_t a = {1, 2}, b = {3, 4}
let c = a + 2.0 * b        // operator+(a, operator*(2.0, b)): {7, 10}
let d = -a                 // {-1, -2}
println(a @ b)               // 11
println(a != b)              // true: !(a == b), derived
println(a >= b)              // false: !(a < b), derived
a += b                     // no operator+= declared: a = a + b

// a container: [] returns a pointer, so v[i] is assignable
struct ivec_t { int items[16]; int len }
int *       operator [] (ivec_t & v, int i)       => &v.items[i]
const int * operator [] (const ivec_t & v, int i) => &v.items[i]   // picked for const v
void        operator += (ivec_t & v, int x) { v.items[v.len] = x; v.len++ }
int         operator () (ivec_t & v, int k) => v.items[0] * k

ivec_t v = {}
v += 10                    // operator+=(v, 10): push
v[0] = 25                  // *operator[](v, 0) = 25
v[0] += 5                  // 30
println(v(2))                // operator()(v, 2): 60

int first(const ivec_t & v) => v[0]   // const overload: v[0] = 1 here is an error
```

### 6.9 f-strings

An f-string evaluates its holes left to right. **Where the string lives
depends on how it is used, and you never have to guess:**

- **Passed straight to a function that only reads it, it is a temporary.**
  `println(f"...")`, `len(f"...")`, `str_eq(f"...", s)` and `log(f"...")` all
  qualify. It is built in a stack buffer and released automatically when
  the call returns. There is nothing to free, and nothing allocated unless
  the text passes 80 bytes (then a spill buffer is used and freed right
  after the call).
- **Bound with `let`, it is a scoped heap string.** `let s = f"..."` is a
  fresh block from `alloc` at its exact size, freed automatically when the
  block that declares it ends (9.5). Don't `free` it: that's a compile
  error.
- **Returned, or passed to a function that keeps it, it is a heap string
  the receiver owns.** That covers `return f"..."` (the caller owns the
  result) and `remember(f"...")`. Whoever keeps it frees it.

Rule of thumb: **hand it to a call and it is gone after the call; name it and
it is gone at the end of the block; return it and the caller owns it.**

The compiler decides "only reads it" from the called function's body (no
annotations). A `char *` parameter is *kept* if the function might hold the
pointer after it returns, which happens when it:
- stores it in a global, field or array element;
- returns it;
- captures it in a lambda;
- takes its address or casts it to an integer;
- passes it to `free`/`realloc`, to a function value, or to any function
  whose parameter is kept.

Local copies (`let p = s; p++`) are followed, and reads (`s[i]`, `*p`,
comparisons, holes of other f-strings) are fine. When the compiler can't
tell (recursion back into the same parameter, calls through function
pointers), it picks the heap. So a temporary can never dangle; the worst
case is a string you have to free.

How a hole becomes text:
- A hole of a built-in type (`int uint float bool char char*`) is formatted
  exactly like `to_str` of it. Floats print with 6 decimals (or the spec's
  precision), like C's `%f`, including exact digits beyond the `int` range.
  `nan`, `inf` and `-inf` print as those words.
- `{x:spec}` is formatted like `format(x, spec)`. The supported specs are
  listed in the README.
- Any other type goes through overload resolution on `to_str(T)` (or
  `format(T, char*)` with a spec). That's how user types become printable.

With std, the compiler lowers an f-string onto a hidden builder (std's
`__sb_t`). Pieces are appended in order, built-in types are formatted
straight into it (`__sb_add`, `__sb_fmt`), and the result is allocated once,
at its exact size. Only the result is allocated: a user type's `to_str`
result is appended, not freed, because the compiler can't know where it came
from. Without std (`--no-std`) the old lowering remains:
`concat(concat("a", to_str(x)), ...)`.

```c
let name = "ada", n = 3, price = 2.5
println(f"{name} bought {n} at {price:.2}")       // ada bought 3 at 2.50
println(f"[{n:5}] [{n:-5}] [{n:05}] [{name:.2}]")  // [    3] [3    ] [00003] [ad]
println(f"{n > 2} {price}")                        // true 2.500000
println(f"{(n > 2 ? 1 : 0)}")                      // a ternary in a hole needs parens
println(f"total: {
    n * price:.2
}")                                              // total: 7.50 (holes may span lines)

struct pt_t { int x; int y }
char * to_str(pt_t p) => f"({p.x}, {p.y})"
pt_t p = {1, 2}
println(f"p = {p}")          // p = (1, 2): through your to_str
let s = f"{n} items"       // named: freed when this block ends
```

Temporaries versus owned strings:

```c
char * last                              // a global
void remember(char * s) { last = s }     // keeps s: callers pass heap strings
int vowels(char * s) {                   // only reads s: callers pass temporaries
    let n = 0
    for (let p = s; *p; p++) if (*p == 'a' || *p == 'e') n++
    return n
}

for (let i in 0..1000000) {
    println(f"row {i}")                    // temporary: no alloc, nothing to free
    let v = vowels(f"name {i}")          // temporary too
}
remember(f"kept {42}")                   // heap: remember keeps it (and must free it)
let msg = f"total {n}"                   // named: freed at the end of the block
```

### 6.10 `sizeof(T)`

`sizeof(T)` is a compile-time `int` constant equal to the size in section 4.

```c
println(sizeof(int))                        // 8
println(sizeof(char *))                     // 8
println(sizeof(pt_t))                       // 16
let nums = (int *)alloc(100 * sizeof(int))
```

## 7. Statements

**Blocks** `{ ... }` open a scope. Redeclaring a name in the *same* scope is
an error; shadowing a name from an outer scope is allowed.

**Variable declaration:** `T x`, `T x = e`, `T x = {...}`, `let x = e`,
`int a, b = 2`.
- `let` takes its type from `e`, with references stripped. `let x = {...}` is
  an error.
- `T x[] = {...}` takes its length from the initializer list.
- A local is zeroed or initialized **every time the declaration executes**.
  A declaration inside a loop is re-zeroed on every iteration.

**`if` / `else`:** as in C.

**`while`:** as in C.

**`for (init; cond; inc)`:**
- `init` can declare variables, which are scoped to the loop;
- an empty `cond` means forever;
- `continue` jumps to `inc`.

**`for (decl in ...)`:** C++'s range for, with `in` for `:`. The variable's
declaration is required, because it says how each element is taken:

| written | `x` is | like C++ |
|---|---|---|
| `for (let x in c)` | a fresh **copy** of each element (writable, changes stay local) | `auto x` |
| `for (const let x in c)` | a read only copy | `const auto x` |
| `for (let& x in c)` | a **reference** to the element: writes change `c` | `auto & x` |
| `for (const let& x in c)` | a read only reference: no copy | `const auto & x` |
| `for (T x in c)`, `for (T& x in c)`, `for (const T& x in c)` | the same, with the type named; a value `T` converts each element | `T x`, ... |

```c
int xs[3] = {1, 2, 3}
for (let x in xs) x *= 10          // xs unchanged: x is a copy
for (let& x in xs) x *= 10         // xs is {10, 20, 30}
for (const let& s in names) println(s)
for (float f in xs) println(f / 4.0) // each int converted
for (i in xs) ...                  // error: for-in needs the variable's type
```

- A copy follows the rules of `T x = element`: an element type with
  `_on_destroy` can't be copied (use `let&` / `const let&`).
- A reference keeps the element's constness, like `auto&`: `let&` over const
  elements is a const reference; a named `T&` over them is an error (`const T&`).

**`for (let i in a..b)`:**
- `a` and `b` are any integer expressions: literals, variables of any
  integer type (`int uint char byte int32 ...`, `const`, a `&` parameter),
  enum members, calls. The values are `int`s, so `i` is a value (`let i`,
  `int i`, `float i`...; a reference is an error);
- `a` then `b` are evaluated **once**, before the first iteration;
- the end is excluded, and the direction follows the bounds: `a <= b`
  counts **up** (`a, a+1, ..., b-1`), `a > b` counts **down**
  (`a, a-1, ..., b+1`); `a == b` runs no iterations. With two constants the
  direction is fixed at compile time; otherwise it is picked once, before the
  loop;
- the hidden counter steps after each iteration (also on `continue`); `i` is
  a copy of it, so assigning to `i` does not change the iteration.

```c
for (let i in 0..5) print(i)      // 0 1 2 3 4
for (let i in 5..0) print(i)      // 5 4 3 2 1
int lo = 2, hi = -2
for (let i in lo..hi) print(i)    // 2 1 0 -1
for (let i in hi..lo) print(i)    // -2 -1 0 1
for (let i in n - 1..-1) a[i]     // n-1 down to 0: a reverse walk
for (let c in BLUE..RED) print(c) // enum members: 2 1
```

**`for (decl x in arr)`:**
- on a fixed-size array: its address is evaluated once, `x` is taken from
  `arr[k]` for k = 0..n-1, n is the compile-time length;
- on anything else, the iteration protocol of 8.9 (`__iter__` / `__next__`,
  or `__len__` + `operator[]`), each element taken as `decl` says.
- A temporary (`for (const let& p in ds.split(s, " "))`) is kept alive until the loop ends.

**`switch (e)`:**
- `e` must be an integer kind or a pointer. A `char*` scrutinee compares with
  `str_eq` (by content).
- Case labels are arbitrary expressions, evaluated in order at runtime (6.2).
  The first match wins. If none match, control goes to `default` (wherever it
  is written), or past the switch.
- Bodies fall through as in C; `break` leaves the switch.
- Case bodies do **not** open their own scope.
- When every case of an integer switch is a constant, there are at least 4,
  and they fill at least a third of their range (at most 4096 values), the
  switch compiles to one bounds check and a jump table: constant time, the
  same result (constant labels have no effects to order).

  ```c
  switch (op)            // case 0 .. 9: one compare, one indexed jump
  {
      case OP_ADD: ...
      case OP_SUB: ...
      ...
  }
  ```

**`break` / `continue`** target the innermost loop (`break` also targets the
innermost switch). Using them outside one is an error.

**`return`:**
- `return e` converts `e` to the return type.
- `return a, b` builds the return tuple.
- In a `void` function, `return e` still evaluates `e` for its side effects.
- The return value is fully computed (and for struct returns, already copied
  into the caller's buffer) **before** pending defers run. So
  `int x = 1; defer x = 99; return x` returns 1. This is verified for scalar,
  struct and tuple returns.
- A non-`void` function whose end is reachable is a compile error: `'f' can
  reach its end without returning a value`. Reachability follows the IR's
  jumps, so `if/else` that both return, `while (true)` / `for (;;)` without a
  `break`, a `switch` with `default`, an exhaustive `match`, and a call to
  `exit` / `process_exit` / `__panic` all end a path. `main` is exempt: its
  end returns 0, as in C. (This was quirk Q4.)

**Constant checks:** an integer `/` or `%` (or `/=`, `%=`) by a literal `0`
is a compile error (`integer division by zero`); a float one is `inf` / `nan`
as usual. A literal index outside a fixed size array (`int a[3]; a[3]`,
`a[-1]`) or a `bytes<N>` is an error too. Run time indexes are checked only
under `--safe`.

**`defer stmt`:**
- `stmt` runs when control leaves the enclosing block, in LIFO order (the most
  recently registered runs first).
- It runs **at exit time**: it sees variables' values at that moment, not
  their values when the `defer` was reached.
- Exits that trigger defers:
  - falling out of the block runs that block's defers;
  - `break` and `continue` run the defers registered inside the loop (or
    switch) being left;
  - `return` runs **every** pending defer in the function, innermost first.
- **A defer directly in a `switch` case body belongs to that case body.** It
  runs when control leaves the body: at `break`, at `return`, or when falling
  through into the next case. Case bodies still share the switch's scope for
  *variables*.
- Only defers whose `defer` statement was actually reached at runtime run.
  The deferred code is re-emitted at each exit point of the region it was
  registered in, after the statement in source order.
- **Names in a defer resolve where the defer is written**, not where it
  runs: a `return` inside an inner block that declares its own `x` does not
  change which `x` an outer defer means.
- Inside a defer body these are errors: `defer`, `return`, `break` and
  `continue`.
- `defer free(p)` makes `p` auto-freed, with the ownership checks of 9.5: a
  later `free(p)`, `return p`, storing `p` where it outlives the block, or
  `p++` / `p += n` is a compile error. `p = realloc(p, n)` is fine, because
  the defer then frees the new block.

Declarations and loops:

```c
int a, b = 2                  // a == 0, b == 2
let name = "x"                // char *
int primes[] = {2, 3, 5}      // int[3]: sized by the initializer
{
    int a = 7                 // shadows the outer a inside this block
}
for (let i = 0; i < 3; i++)
{
    int fresh                 // zeroed again on every iteration
    fresh += i
}
for (let i = 0; i < 10; i++)
{
    if (i % 2) continue       // continue runs i++
    if (i > 6) break
    println(i)                  // 0 2 4 6
}
for (;;) { if (done()) break }   // an empty condition loops forever

for (let i in 0..5) println(i)     // 0 1 2 3 4: the end is evaluated once
int xs[4] = {1, 2, 3, 4}
for (let& x in xs) x *= 10        // x is a reference: xs is {10, 20, 30, 40}
```

`switch`:

```c
switch (code)
{
    case 1:
    case 2:     println("one or two")   // falls through like C
                break
    case limit + 1: println("labels are expressions, tested in order")
                break
    default:    println("other")
}

switch (command)                      // a char * scrutinee: compared by content
{
    case "start": start(); break
    case "stop":  stop(); break
}
```

`return` and multiple values:

```c
int, int divmod(int a, int b) { return a / b, a % b }
let q, r = divmod(17, 5)     // 3, 2

int value_before_defers()
{
    int x = 1
    defer x = 99
    return x                 // returns 1: the value is computed before defers run
}
```

`defer`:

```c
bool copy_file(char * from, char * to)
{
    let src = open(from)
    if (src < 0) return false
    defer close(src)                       // runs on every way out of this block

    let dst = open(to, O_CREAT | O_WRONLY | O_TRUNC, 420)
    if (dst < 0) return false              // closes src
    defer close(dst)

    let data = files.read(from)            // import "files"
    defer free(data)
    write(dst, data, len(data))
    return true                            // frees data, closes dst, closes src
}

int x = 1
defer println(x)          // means this x, wherever the defer runs
{
    int x = 2
    return 0            // prints 1
}
```

## 8. Functions

### 8.1 Declarations

- `R name(T a, U b = default) { ... }` or `R name(T a) => expr`.
- **The result type may be left out**: `name(T a) => expr` or `name(T a) { ... }`.
  It is the type of the first `return` (void without one). A function that
  calls itself, directly or through others, needs its result type written.

  ```c
  square(int x) => x * x                  // int
  mid(pt_t a, pt_t b) => pt_t{(a.x + b.x) / 2, (a.y + b.y) / 2}
  label(int n) { if (n < 0) return "negative"; return "fine" }   // char *
  ```
- **`T{...}` is a value of struct type T** anywhere an expression goes
  (`let p = pt_t{1, 2}`, `f(pt_t{.x = 3})`), and a bare `{...}` works wherever
  the type is already known: a struct parameter (`dot({1, 2}, {3, 4})`) and
  `return {a, b}` in a function returning a struct.
- `R1, R2 name(...)` returns a tuple `(R1, R2)`.
- Default values must be trailing. They are evaluated **at each call site,
  in the caller**, every time the call runs. A reference parameter cannot have
  a default. A struct parameter's default may be an initializer list
  (`pt_t p = {0, 0}`). A lambda parameter cannot have a default, because a
  function value doesn't carry its defaults.
- **Named arguments**, Python style: `f(a, name = value)`. Named arguments
  come after all positional ones, in any order, and may skip defaulted
  parameters in between. Naming an unknown parameter, giving one twice, or
  leaving out one with no default is an error. Overload resolution only
  considers functions that have parameters with those names.
- Arguments are evaluated in the order they are written, then the omitted
  defaults in parameter order. Named arguments only work in calls to declared
  functions, not to builtins or function values.
- Array parameters decay to pointers.
- Parameter passing:
  - scalars by value;
  - `T&` passes the address; the argument must be an lvalue, unless it is a
    struct;
  - **struct by value**: the caller copies the argument into a fresh
    temporary and passes that temporary's address. The callee may modify its
    copy freely.
- Everything is hoisted. Mutual recursion just works.

```c
int add(int a, int b = 10) => a + b    // defaults are trailing, evaluated per call
void grow(int & x) { x *= 2 }          // a reference: the caller's variable
void reset(pt_t p) { p.x = 0 }         // by value: the caller's struct is untouched
int sum(int a[], int n) => n > 0 ? a[0] + sum(a + 1, n - 1) : 0  // int a[] is int * a

let n = 5
grow(n)                                // n == 10
grow(5)                                // error: no matching function (a reference needs an lvalue)
println(add(1))                          // 11
```

A function can **return a reference** (`T&` or `const T&`): the call is the
lvalue it returned, so it can be assigned, updated, or passed on to a `T&`
parameter; read as a value it is a copy. The result must outlive the call: a
reference parameter's data, a pointer's target, or a global. Returning a local
or a by-value parameter is an error, and so is returning read only data as a
plain `T&`.

```c
struct grid_t { int w; int h; int * data }
int & at(grid_t & m, int x, int y) => m.data[y * m.w + x]
const int & peek(const grid_t & m, int x, int y) => m.data[y * m.w + x]

m.at(1, 2) = 5                         // writes into m.data
m.at(1, 2) += 1                        // 6
grow(m.at(1, 2))                       // binds to the int & parameter: 12
let v = m.at(1, 2)                     // a copy
m.peek(1, 2) = 0                       // error: read only
int & bad(int x) => x                  // error: x lives on bad's stack
```

Defaults and named arguments:

```c
struct pt_t { int x; int y }

char * greet(char * name, char * greeting = "hello", bool loud = false) =>
    loud ? f"{greeting}, {name}!" : f"{greeting} {name}"
int area(pt_t p = {3, 4}, int scale = 1) => p.x * p.y * scale

println(greet("ada"))                                // hello ada
println(greet("ada", loud = true))                   // hello, ada!  (skips greeting)
println(greet(loud = true, name = "bob", greeting = "hi"))  // hi, bob!  (any order)
println(area())                                      // 12: the {3, 4} default
println(area(scale = 2))                             // 24
pt_t q = {5, 6}
println(q.area(scale = 10))                          // 300: works with UFCS too

greet("ada", lod = true)     // error: cannot call 'greet': no parameter named 'lod'
greet(loud = true, "ada")    // error: a positional argument cannot follow a named one
greet(loud = true)           // error: cannot call 'greet': missing argument for parameter 'name'
let f = (int a, int b = 2) => a + b  // error: a lambda parameter cannot have a default
```

### 8.2 Overload resolution

The candidates are all functions with the name, including templates, whose
required/total parameter counts fit the call. Each argument costs:

| match | cost |
|---|---|
| exact type | 0 |
| `T` lvalue (or struct rvalue) → `T&` | 0 |
| UFCS object `T*` → `T&` | 0 |
| UFCS object `T*` → `T` | 1 |
| integer kind → integer kind | 1 |
| array → pointer, any pointer ↔ `void*`, function → `void*` | 1 |
| integer kind → `float` | 2 |
| `T*` → `U*` (unrelated types) | 2 |
| anything else | not viable |

- A template candidate costs a flat 1 and must unify each parameter exactly
  (no conversions). This means exact non-template matches win.
- The lowest total cost wins. A tie for the lowest is an "ambiguous call"
  error.

```c
void show(int x)    { println(f"int {x}") }
void show(float x)  { println(f"float {x}") }
void show(char * s) { println(f"str {s}") }

show(3)          // int 3:   exact match, cost 0
show(2.5)        // float 2.500000
show('c')        // int 99:  char literals are int (Q1)
show(true)       // int 1:   bool -> int costs 1, bool -> float costs 2
show("hi")       // str hi
```

### 8.3 UFCS ("methods")

- `v.f(a)` becomes `f(&v, a)` if `v` is a struct value, or `f(v, a)` if `v` is
  a pointer.
- `p->f(a)` becomes `f(p, a)`.
- The object argument can bind to a `T&`, `T*` or `T` (copied) parameter.
  That includes a template's struct parameter: `d.find(x)` calls
  `template<T> int find(data_view<T> d, T x)` with a copy of `d`. (A bare
  `T` parameter stays the address.)
- If the struct has a **field** `f` of function type, `v.f(a)` calls the field
  instead.

```c
struct counter_t { int n }
void bump(counter_t & c, int by = 1) { c.n += by }

counter_t c = {0}
c.bump()          // bump(c)
c.bump(5)         // bump(c, 5)
counter_t * p = &c
p->bump()         // bump(*p): the pointer binds to the reference
println(c.n)        // 7
```

### 8.4 Templates

- `template<T, ...>` on a function: template parameters are inferred from the
  arguments by structural unification (`T`, `T*`, `T[n]`, `fn(T)->U`,
  `vec_t<T>`). All parameters must be bound by the arguments.
- There is one instance per distinct binding. Instances are generated on
  demand and type-checked at instantiation.
- A plain `T` parameter that another parameter already binds (`tensor<T>`,
  `T *`) takes any number and converts it, so `t + 2` calls
  `operator+(const tensor<T> &, T)` with `T = float`. When only plain `T`s
  bind `T` (`max(T a, T b)`), the arguments must match exactly. A parameter
  that doesn't mention `T` (`float s`) converts like any other.
- `(T)x` casts to a template parameter inside a template's body.
- You can't take the address of a template.

```c
template<T> T largest(T * a, int n)
{
    T best = a[0]
    for (let i = 1; i < n; i++) if (a[i] > best) best = a[i]
    return best
}
int xs[3] = {4, 9, 2}
println(largest(xs, 3))        // 9: T = int, from int[3] against T *

template<T> struct vec_t { T * items; int count; int cap }

template<T> void push(vec_t<T> & v, T item)
{
    if (v.count == v.cap)
    {
        v.cap = v.cap ? v.cap * 2 : 8
        v.items = (T *)realloc((char *)v.items, v.cap * sizeof(T))
    }
    v.items[v.count] = item
    v.count++
}

vec_t<float> v = {0}
v.push(2.5)                  // T = float, unified through vec_t<T>
v.push(3)                    // 3 converts: v already made T = float
let w = vec_t<int>{}         // a template struct value: its arguments written out

template<T> T half(T x) => x / (T)2     // (T)x: a cast to T
```

### 8.5 Function values and lambdas

- A bare non-template function name used as a value is its code address, of
  type `fn(params) -> R`. If the function is overloaded, the first
  declaration with that name is used.
- `(T a, U b) => expr` and `(T a) => { ... }` are lambdas. They are hoisted to
  top-level functions named `__lambda_N`.
- **A lambda captures the enclosing function's locals by reference**: it reads
  and writes them in place. Such a lambda lives in the function's frame, so it
  can't outlive it: returning it, storing it somewhere longer lived, or
  passing it to a parameter that keeps it is a compile error (the same checks
  as scoped heap blocks, 9.5). A thread can't run one.

  ```c
  int total = 0
  each(xs, 5, (int v) => total += v)     // total changes in place
  let add_base = (int x) => x + base     // fine as a local; returning it is an error
  ```
- A function value with a result fits a `fn(...) -> void` parameter: the
  result is ignored.
- A lambda's return type is inferred from its first `return`. Lambdas cannot
  return structs.
- Calling through a function value uses the same internal calling convention
  as a direct call (section 11).

```c
int twice(int x) => x * 2
let f = twice                           // fn(int) -> int
println(f(21))                            // 42

let add = (int a, int b) => a + b       // a lambda (no captures)
fn(int, int) -> int op = add
println(op(2, 3))                         // 5

void each(int * a, int n, fn(int) -> void visit) { for (let i in 0..n) visit(a[i]) }
each(xs, 3, (int v) => println(v))        // 4 9 2

struct button_t { char * label; fn(int) -> int on_click }
button_t b = {"ok", twice}
println(b.on_click(4))                    // 8: a field of function type is called
```

### 8.6 Variadic functions: `...args`

The last parameter may be `...name`. It collects every remaining argument,
and **each one keeps its own type**. It works like C's `...`, but nothing is
lost, and there are no `va_start` / `va_arg` / format strings to get wrong.

| inside the function | meaning |
|---|---|
| `args.len` | how many extra arguments came: a compile-time `int` |
| `args.values[k]` | the k-th one, with its own type (`k` a constant; also `args[k]`) |
| `for (let& v in args)` | the body runs once per argument, `v` a `T&` of that argument's type (`let v`: a copy, `const let& v`: read only); `break` / `continue` work |
| `args.values` as an array | a stack array `T[len]`: a run-time index `args.values[i]`, or passing it on. Only when every argument has the same type (zero arguments: an empty `int` array) |

- **How it compiles:** each distinct call shape (the extra arguments' types)
  compiles its own copy of the function, like a template. That makes it zero
  cost, and `for (let v in args)` resolves overloads per element.
- **Passing:** extra arguments pass **by value**. Arrays decay to pointers and
  `const` drops (they are copies). Writing to `v` changes the copy, not the
  caller's variable. A struct with `_on_destroy` is the exception: it is lent
  by reference, so `println(v)` leaves `v` usable (and `args.values` can't be
  made into an array of them).
- **Overloads:** a variadic overload is the last resort. Any non-variadic
  overload that fits wins, so `println(x)` still uses the fast single-value
  `print`.
- **Not allowed:** named arguments, default parameters next to `...`, taking
  the function's address, and `...` in lambdas. A function without a body
  can't be variadic either.
- **When it compiles:** like a template, a variadic function compiles only
  when something calls it.

```c
int sum(...nums)                      // one type: nums.values is an array
{
    int s = 0
    for (let i in 0..nums.len) s += nums.values[i]
    return s
}
sum(1, 2, 3)                          // 6
sum()                                 // 0

void describe(char * label, ...args)  // mixed types: unrolled per argument
{
    println(label, args.len)
    for (let v in args) println("  ", v)    // v is int, then float, then char*, ...
}
describe("mixed", 1, 2.5, "three", true)

float avg(float first, ...rest)
{
    float s = first
    for (let v in rest) s += v            // int and float both add into s
    return s / (rest.len + 1)
}

void show(...a) { println(a.values[0], a[1]) }    // constant indexes: any types
void bad(...a) { int i = 1; println(a.values[i]) } // error when called with mixed types
```

**Value template arguments: `f<V>(...)`.** A function can declare leading
*value* parameters in angle brackets: `void log<int level>(...args)`. It is
called as `log<2>("x")`. The value (an integer literal or a named constant /
variable) is passed as the first argument of a function named `log<>`, so
it never collides with plain `log(...)` overloads.

```c
void log<int level>(...args) { if (level >= 2) eprintln("warn:", args.values[0]) }
log<3>("disk almost full")
```

### 8.7 Core functions (shipped with the language)

These are available in every program without an import. Most are plain
`.cp` code in the automatically loaded `lib/std.cp`; `sizeof`, `min` and
`max` are compiled in.

| function | meaning |
|---|---|
| `print(a, b, ...)` | python style: each value formatted like an f-string hole (your `to_str` for structs), space separated. No newline |
| `println(a, b, ...)` | the same, then a newline. `println()` prints an empty line |
| `eprint(a, b, ...)` / `eprintln(a, b, ...)` | the same, to stderr. Other fds take the raw `write(fd, buf, n)` |
| `write(s)` / `write(buf, n)` | raw output to stdout: no newline, no formatting. `bytes<N>` works too |
| `flush()` | push buffered stdout out now (also automatic at exit, before stderr, on a crash) |
| `system(cmd)` | run a shell command (`sh -c`; windows `cmd /c`) and wait, like C's: its exit code, 128 + n when signal n ended it, -1 when the shell can't start. Output so far is flushed first |
| `open(path)` / `open(path, flags, perm)` | raw: an fd or a negative errno. `read(fd, buf, n)` / `write(fd, buf, n)` likewise. `O_RDONLY O_WRONLY O_RDWR O_CREAT O_EXCL O_TRUNC O_APPEND`. The `RESULT` versions are in `import "files"` |
| `close(fd)` | close an fd |
| `seek(fd, offset, whence)` / `tell(fd)` | raw: move the position (`SEEK_SET` from the start, `SEEK_CUR` from here, `SEEK_END` from the end) / read it. The new position or a negative errno; `seek(fd, 0, SEEK_END)` is the file size |
| `sizeof(T)` | size in bytes (compile time) |
| `allocate(n)` | `n` zeroed bytes from the heap (same as `alloc`); give them back with `free` |
| `free(p)` | release `allocate` / `alloc` / f-string memory |
| `now()` | `uint` nanoseconds since the unix epoch |
| `min(a, b, ...)` / `max(a, b, ...)` | any count of numbers, mixing `int` / `uint` / `float` / `char`; the result has their common type. **Only primitives**: other types declare their own `min` / `max` overloads, which are then used |
| `process_exit(code)` | the same as `exit`: flush output and exit (all threads) |
| `read_line()` | the next line of stdin without its `\n` / `\r\n`, a fresh string; `null` at the end of input |
| `parse_int(s)` / `parse_float(s)` | `" -42 "`, `"1.5e3"`: `RESULT`, `INVALID` unless the whole string (spaces aside) is a number that fits |
| `trim to_upper to_lower replace(s, from, to)` | fresh strings |
| `ends_with contains index_of(s, sub, from = 0)` | |

`min`, `max`, `abs`, `clamp` and `swap` are generic and stay in std. The
rest of the math is a module: `import "math"` (lib/math.cp) for

| function | notes |
|---|---|
| `math.sqrt cbrt hypot(x, y)` | `sqrt` is one `sqrtsd`, correctly rounded (0 for x <= 0) |
| `math.floor ceil trunc round fmod` | `round` rounds halves away from zero |
| `math.exp log log2 log10 pow(x, y)` | `pow(float, int)` multiplies by squaring; `pow(float, float)` is `exp(y log x)` |
| `math.sin cos tan atan atan2 asin acos sinh cosh tanh` | about 1 ulp; `sin` / `cos` lose precision past \|x\| ~ 1e6 |
| `math.PI TAU E SQRT2 LN2 LN10` · `math.inf() nan() is_nan(x) is_inf(x)` | |
| `math.gcd(a, b)` / `math.lcm(a, b)` | integers |
| `math.seed(n)` · `math.rand()` · `math.random()` · `math.rand_range(lo, hi)` · `math.uniform(lo, hi)` | xorshift64, seeded from the clock unless `seed` is called: 64 random bits / a `float` in `[0, 1)` / an `int` in `[lo, hi)` / a `float` in `[lo, hi)`. Not for cryptography |
| `math.bigint` | arbitrary precision integer: `math.big(42)`, `math.big("123...")`; `+ - * / %` (truncating, like `int`), unary `-`, all six comparisons, either side may be an `int`; `math.pow(a, n)`, `math.abs(a)`, `math.divmod(a, b, q, r)`; `a.clone() to_int() is_zero() sign() digits()`; prints in decimal. Frees its limbs at scope exit; `let b = a` moves it |

```c
import "math"

println(math.sin(math.PI / 6.0), math.pow(2.0, 10), math.hypot(3.0, 4.0))  // 0.500000 1024.000000 5.000000
math.seed(42u)                               // repeatable runs
let die = math.rand_range(1, 7)              // 1..6
let f = math.big(1)
for (let i in 1..31) f = f * i               // f *= i works too
println(f, f.digits())                         // 265252859812191058636308480000000 33
println(math.pow(math.big(2), 100) % 1000007)  // temporaries are fine: a + b * c
```

`import "files"` (lib/files.cp) is the file API over the raw calls, each a
`RESULT` (8.10):

| function | what |
|---|---|
| `files.read(path)` | `RESULT<char *>`: the whole file as a fresh string |
| `files.write(path, s, size = 0)` | create / truncate and write `size` bytes of `s` (0: up to its terminating 0): `RESULT<int>` (bytes written) |
| `files.append(path, s, size = 0)` | the same at the end of the file, created when missing |
| `files.exists(path)` / `files.size(path)` | a file (not a directory) is there: `bool` / its size, `RESULT<int>` |
| `files.truncate(path, n = 0)` / `files.delete(path)` | cut or zero extend to `n` bytes / delete the file |
| `files.copy(from, to)` / `files.move(from, to)` | copy bytes and permissions, `OK(bytes)` / rename, replacing `to` (copy + delete across file systems) |
| `files.replace(path, old, new, all = false)` | edit the file in place like an llm edit tool: `old` must appear exactly once, else `NOT_FOUND` (missing) / `INVALID` (ambiguous, or `old` empty). `all = true` replaces every occurrence. `RESULT<int>`: how many were replaced |
| `files.open(path, mode)` | fopen style: `"r" "w" "a" "r+" "w+" "a+"`, new files `rw-r--r--`. `RESULT<int>`: the fd (`INVALID` for a bad mode) |
| `files.temp_dir()` | the directory for temporary files, a fresh string without a trailing separator: `$TMPDIR` or `/tmp` on Linux, the user's temp folder on Windows |

`files.directory` (`RESULT<int>`, `OK(0)`, unless noted):

| function | what |
|---|---|
| `create(path, all = false)` | make it; `all` makes missing parents too and accepts an existing one (`mkdir -p`) |
| `remove(path, all = false)` | remove an empty directory; `all` removes its contents first (symlinks not followed) |
| `exists(path)` | `bool`: a directory is there |
| `list(path)` | `RESULT<ds.vector<char *>>`: the names in it, sorted, no `.` / `..`. `ds.free_all(v)` frees them |
| `walk(path)` | `RESULT<ds.vector<char *>>`: every path below it (`path/a`, `path/a/b`), each directory before its contents |
| `current()` / `set_current(path)` | the working directory (a fresh string) / change it |

`files.path`: the string functions return fresh strings and never touch
the disk (`/` separates; on Windows `\` too):

| function | what |
|---|---|
| `join(a, b)` | `"out" + "a.txt"` = `out/a.txt`; an absolute `b` is `b` |
| `normalize(p)` | `a/./b/../c//d/` = `a/c/d`, never empty (`.`) |
| `absolute(p)` / `relative(p, base = null)` | from the working directory, normalized / the way from `base` (default the working directory): `relative("/a/b/c", "/a/d")` = `../b/c` |
| `filename(p)` / `basename(p)` / `extension(p)` / `dirname(p)` | for `a/b.tar.gz`: `b.tar.gz` / `b.tar` / `gz` / `a` |
| `is_absolute(p)` | starts at a root (`/`, `C:/`) |
| `exists(p)` / `is_file(p)` / `is_directory(p)` / `is_symlink(p)` | `bool`; only `is_symlink` doesn't follow links |
| `metadata(p)` | `RESULT<files.metadata_t>`: `size mode modified is_file is_directory is_symlink` |
| `permissions(p)` / `set_permissions(p, mode)` | the mode bits (`420` = `0644`) / chmod. Windows only knows read only (no `0200` bit) |
| `symlink(target, link)` | make `link` point at `target` |
| `canonicalize(p)` | `RESULT<char *>`: the real absolute path, links resolved; `p` must exist |

```c
import "files"
files.write("notes.txt", "one\n")
let fd = files.open("notes.txt", "a")      // a plain int: an error stops the program
write(fd, "two\n", 4)                      // raw write to any fd
close(fd)
let text = files.read("notes.txt")         // "one\ntwo\n"
let cfg = files.read("app.conf").or_else("")
files.append("log.txt", "started\n")
files.directory.create("out/logs", true)
for (let name in files.directory.list(".")) println(name, files.path.extension(name))
let m = files.path.metadata("log.txt")       // the struct: an error stops the program
println(m.size, m.modified, files.path.absolute("out/../log.txt"))
files.replace("app.conf", "port=80", "port=8080")   // exactly one match, or an error
```

`import "process"` (lib/process.cp) runs and controls child processes:

| function | what |
|---|---|
| `process.spawn(prog, args...)` | run a child: string arguments, `$PATH` searched when `prog` has no `/`, environment and stdin / stdout / stderr inherited (Linux: every open fd). `RESULT<int>`: the pid, or why it couldn't start (`NOT_FOUND`) |
| `process.wait(pid)` | wait for a child: `RESULT<int>`, its exit code, `128 + n` if signal `n` ended it; an error if not a child |
| `process.terminate(pid)` | send SIGTERM; `OK(0)` when sent. Windows has no signals: the child ends at once, and `process.wait` reports 143 as on Linux |
| `process.kill(pid)` | send SIGKILL, which can't be caught; `OK(0)` when sent. Windows: the child ends at once, and `process.wait` reports 137 |
| `process.exit_code(pid)` | never blocks: `OK(code)` (as `process.wait` gives it, and the child is reaped) once it ended; `OS(11)`, "try again", while it runs; an error if not a child |
| `process.exec(prog, args...)` | replace this program with `prog` (POSIX exec, `$PATH` searched as for spawn), output flushed first. Only returns on failure, with the error. Windows has no exec: `prog` runs as a child and this process exits with its exit code (as MSVC's `_execv` does) |
| `process.spawn_io(in, out, err, prog, args...)` | `spawn`, with the child's stdin / stdout / stderr taken from these fds (`-1`: ours): a pipe end, a file, the same fd twice for `2>&1` |
| `process.output(prog, args...)` | run it and wait: `RESULT<char *>`, everything it wrote to stdout (a fresh string), whatever its exit code; stderr stays ours |
| `process.id()` | this process's pid |
| `process.parent_id()` | the parent's pid (Windows: 0 if it can't be told) |

```c
import "process"

int pid = process.spawn("ls", "-l", "/tmp")
int code = process.wait(pid)             // 0
pid = process.spawn("sleep", "10")
process.terminate(pid)
println(process.wait(pid))                 // 143: 128 + SIGTERM

char * head = process.output("git", "rev-parse", "HEAD")   // its stdout
```

On Linux the process functions use fork / execve / wait4 / kill, on Windows
CreateProcessW / WaitForSingleObject / TerminateProcess, with the arguments
quoted so the child's C runtime splits them back exactly. `process.spawn`
flushes buffered output first, so the child never repeats it and its output
comes after ours.

`import "pipe"` (lib/pipe.cp) adds anonymous pipes: a one way byte channel,
`write_fd` in, `read_fd` out. Reads block until there is data and give the
end of input once every write end is closed, a child's copy included. On
Linux the ends are close-on-exec, so a child only gets the ones
`process.spawn_io` hands it.

| function | what |
|---|---|
| `pipe.create()` | a `pipe.pipe { read_fd, write_fd }`; failing (out of fds) stops the program. `pipe.try_create()`: a `RESULT<pipe.pipe>` |
| `p.write(s)` / `p.write(buf, n)` | all of it: `RESULT<int>`, `CLOSED` when no reader is left |
| `p.read(buf, n)` | up to `n` bytes: `RESULT<int>`, `OK(0)` at the end of input |
| `p.read_all()` | everything until the end of input: `RESULT<char *>`, a fresh string |
| `p.read_line()` | the next line without `\n` / `\r\n`: `OPTION<char *>`, `NONE` at the end |
| `p.close_read()` / `p.close_write()` / `p.close()` | close one end / both; closing twice is fine |

```c
import "pipe"
import "process"

let p = pipe.create()                    // within one program
p.write("one\ntwo\n")
p.close_write()
println(p.read_line(), p.read_all())       // one two
p.close()

let in = pipe.create()                   // feed a child and read what it says
let out = pipe.create()
let pid = process.spawn_io(in.read_fd, out.write_fd, -1, "tr", "a-z", "A-Z")
in.close_read()                          // the child has its own copies now
out.close_write()                        // else read_all never sees the end
in.write("shout\n")
in.close_write()                         // tr sees the end of its input
println(out.read_all())                    // SHOUT
process.wait(pid)
```

Writing to a pipe nobody reads raises SIGPIPE on Linux, which ends the
program as in C; after `signal.ignore(signal.PIPE)` the write is
`ERR(CLOSED)` instead (as on Windows).

`import "signal"` (lib/signal.cp) handles signals. Names: `signal.HUP INT
QUIT KILL USR1 USR2 PIPE ALRM TERM CHLD CONT STOP WINCH` (Linux numbers; any
other number 1..64 works too).

| function | what |
|---|---|
| `signal.register(sig, handler)` | run `handler(sig)` when `sig` comes: a named function (or a lambda that captures nothing) taking an `int`. `RESULT<int>`; `INVALID` for `KILL`, `STOP` and the crash signals `SEGV FPE BUS` (std's crash trace keeps those) |
| `signal.ignore(sig)` | let it pass unnoticed |
| `signal.restore(sig)` | back to the default action (most signals end the program, `128 + sig` for `process.wait`) |
| `signal.catch(sig)` | count it instead, no handler code runs |
| `signal.caught(sig)` | how many came since the last look (0: none), for `catch`ed signals |
| `signal.wait(sig)` | block until it comes (`catch`ing it if nothing else was set): `RESULT<int>`, how many came |
| `signal.raise(sig)` | send it to this program (output flushed first) |
| `signal.send(pid, sig)` | send it to another process (`kill(2)`); `sig` 0 only checks the process exists |
| `signal.name(sig)` | `"SIGINT"`, `"SIG40"`: a fresh string |

A handler interrupts the program wherever it is, like C's. Keep it to setting
a variable, `write`, or `exit`: allocating or `print` may find the heap or
the output buffer halfway through an update on the same thread. `catch` /
`caught` / `wait` run no code in the signal at all, so they are the safe
way to react in the program's own time.

```c
import "signal"

bool stop
void on_int(int sig) { stop = true }

signal.register(signal.INT, on_int)      // Ctrl-C: finish the loop, then clean up
while (!stop) work()

signal.catch(signal.TERM)                // a server: poll between requests
while (!signal.caught(signal.TERM)) serve_one()

signal.wait(signal.USR1)                 // sleep until someone sends USR1
signal.ignore(signal.PIPE)               // a closed pipe / socket: ERR(CLOSED), not death
signal.send(pid, signal.TERM)
println(signal.name(signal.TERM))          // SIGTERM
```

Windows has no signals. A console's Ctrl-C arrives as `INT`, Ctrl-Break as
`QUIT`, closing the window or logging off as `TERM` (Windows ends the program
once the handler returns); handlers run on a thread of their own there.
`raise` calls the handler directly (as C's `raise` does on Windows), and
`send` to another process ends it with exit code `128 + sig`, as an unhandled
signal would on Linux.

`import "net"` (lib/net.cp) adds IPv4 TCP and UDP. A socket is an `int`:
the helpers below take it, and `read`, `write` and `close` work on it too
(Windows included). Every call that can fail returns a `RESULT`: the peer
closing is `ERR(CLOSED)` (sending never raises SIGPIPE), a timeout
`ERR(TIMEOUT)`, an unknown host `ERR(NOT_FOUND)`.

| function | what |
|---|---|
| `net.tcp_listen(port, backlog = 16, host = "0.0.0.0")` | a listening socket; port 0: the kernel picks (`net.sock_port(fd)`) |
| `net.tcp_accept(fd)` | block for a client: its socket |
| `net.tcp_connect(host, port, timeout_ms = 0)` | a connected socket; `host` is a name or `"1.2.3.4"` |
| `net.udp_bind(port = 0, host = "0.0.0.0")` | a udp socket |
| `net.send_to(fd, host, port, s)` · `send_to(fd, addr, buf, n)` | one datagram |
| `net.recv_from(fd, buf, n, from)` | one datagram into `buf`, its sender into `from` (a `net.address`) |
| `net.send_all(fd, buf, n)` · `net.send_str(fd, s)` | all of it, however many writes that takes |
| `net.recv(fd, buf, n)` | what arrives: `OK(0)` once the peer has closed |
| `net.recv_exact(fd, buf, n)` | exactly n bytes (`CLOSED` if the peer stops early) |
| `net.recv_line(fd)` · `net.recv_str(fd, max = 4096)` · `net.recv_all(fd)` | a line without `\n` / `\r\n`, one read, everything until close (fresh strings) |
| `net.close_write(fd)` | done sending: the peer reads the end, this side can still read |
| `net.set_timeout(fd, ms)` · `net.set_nodelay(fd)` | reads / writes give up with `TIMEOUT` (0: never) · Nagle off |
| `net.wait_readable(fd, timeout_ms = -1)` | `OK(true)` once there is data / a client / a close, `OK(false)` on timeout |
| `net.peer(fd)` · `net.local(fd)` · `net.sock_port(fd)` | a `net.address { ip, port }` (prints as `1.2.3.4:80`) · the local port |
| `net.resolve(host)` · `net.parse_ip(s)` · `net.ip_str(ip)` | a name to an ip (an int: `0x7f000001` is 127.0.0.1) and back |
| `net.reader_of(fd, size = 8192)` | a buffered `net.reader`: `read_line(max)`, `read_exact(buf, n)`, `read(buf, n)`, `read_all()`, `buffered()`; frees its buffer at scope exit (the socket stays open) |
| `net.poll(fds, n, timeout_ms = -1)` | wait on many: `net.pollfd { fd, events, ready }` with `net.READ` / `net.WRITE`; `OK(how many are ready)` |
| `net.set_blocking(fd, on)` · `set_keepalive` · `set_broadcast` · `set_option(fd, level, name, value)` | non-blocking calls fail with `TIMEOUT` instead of waiting · raw setsockopt |

```c
import "net"

let s = net.tcp_connect("example.com", 80, 3000)   // a name, given up on after 3 s
net.set_timeout(s, 5000)
net.send_str(s, "HEAD / HTTP/1.0\r\nHost: example.com\r\n\r\n")
println(net.recv_line(s))                         // HTTP/1.1 200 OK
close(s)

let srv = net.tcp_listen(8080)                    // a server
for (;;)
{
    let c = net.tcp_accept(srv)
    println(f"{net.peer(c)} says {net.recv_line(c)}")   // 127.0.0.1:50312 says hi
    net.send_str(c, "bye\n")
    close(c)
}

let u = net.udp_bind(9000)                        // udp: an echo
char buf[1500]
net.address from = {0}
let n = net.recv_from(u, buf, 1500, from)
net.send_to(u, from, buf, n)

RESULT<int> r = net.tcp_connect("10.0.0.9", 22, 500)
if (!r) println(r.error())                         // timed out / connection refused
```

```c
net.reader rd = net.reader_of(c)                  // lines without a syscall per byte
let status = rd.read_line()
char hdr[16]
rd.read_exact(hdr, 16)

net.pollfd ps[2]                                  // one thread, many sockets
ps[0].fd = srv;  ps[0].events = net.READ
ps[1].fd = u;    ps[1].events = net.READ
net.poll(ps, 2, 1000)
if (ps[0].ready & net.READ) handle(net.tcp_accept(srv))
```

Names resolve without libc: a dotted quad, `localhost`, `/etc/hosts`, then
a DNS query over UDP to the first `nameserver` in `/etc/resolv.conf` (two
tries of 2 s); Windows asks winsock's `getaddrinfo`. Sockets are made
close-on-exec, so a spawned child doesn't inherit them.

`import "web"` (lib/web.cp) is HTTP/1.1 on top of net, in two submodules:
`web.request`, the client, and `web.http_server`. `web` itself holds what
both use. Plain http only: an `https://` url is `ERR(INVALID)` (no TLS).

| function | what |
|---|---|
| `request.get(url, timeout_ms = 30000)` | a `request.response { status, reason, headers, body, size }`, whatever its status; `r.header(name)` (any case) is an `OPTION<char *>`; prints as `200 OK` |
| `request.post(url, body, content_type = form)` · `request.send(method, url, body = null, headers = "", timeout_ms)` | other methods; `headers`: `"Name: value"` lines separated by `\n` |
| `request.fetch(url)` | just the body (a fresh string); 404 is `NOT_FOUND`, 401 / 403 `DENIED`, other 4xx / 5xx `INVALID` |
| `http_server.serve(port, handler, host = "0.0.0.0")` | answer every request, a thread per connection; returns only if it can't listen |
| `http_server.handle_connection(fd, handler)` | the requests of one accepted connection (your own accept loop) |
| `q.reply(status, body, content_type = "text/plain; charset=utf-8", headers = "")` · `q.reply_bytes(status, data, n, ...)` · `q.redirect(location, status = 302)` | answer an `http_server.req { method, path, query, headers, body, size, fd }` |
| `q.param(name)` · `q.header(name)` | a decoded query parameter · a header (`OPTION<char *>`) |
| `web.parse_url(s)` · `web.url_encode(s)` / `url_decode` · `web.query_value(query, name)` · `web.status_text(404)` | a `web.url { scheme, host, port, path }` · `%XX` · `a=1&b=2` lookup · `"Not Found"` |

```c
import "web"
from "web" import request, http_server

let r = request.get("http://example.com/")
println(r, r.size, r.header("content-type"))          // 200 OK 1256 text/html
println(request.fetch("http://example.com/missing"))   // error: not found

void hello(http_server.req & q)
{
    if (str_eq(q.path, "/api")) { q.reply(200, q.body, "application/json"); return }
    let name = or_else(q.param("name"), to_str("you"))
    let s = f"hi {name}\n"
    q.reply(200, s)
    free(name)
}                                         // no reply: the server answers 404

int main() { http_server.serve(8080, hello) }   // curl 'localhost:8080/?name=web' -> hi web
```

The client follows up to 5 redirects (a 303, or a 301 / 302 after a POST,
becomes a GET) and reads content-length, chunked and until-close bodies.
The server keeps HTTP/1.1 connections alive, answers `Expect: 100-continue`,
reads content-length and chunked bodies (over 16 MiB: 413), answers 400 to
what isn't HTTP and drops a client idle for 30 s.

`import "ds"` (lib/ds.cp, not part of std) adds the containers:

| function | notes |
|---|---|
| `ds.split(s, sep)` → `ds.vector<char *>` · `ds.join(parts, sep)` · `ds.free_all(parts)` | `split` allocates each part: `free_all` frees them |
| `sort(v)` / `sort(v, less)` · `reverse` · `find(v, x)` · `binary_search(v, x)` | on a `ds.vector`; `find` / `binary_search` give an index or -1 |
| `ds.vector<T>` | growable array: `push pop last insert remove_at clear reserve sort(v)` / `sort(v, less)`; `v[i]` is bounds checked (a panic with a trace); `v.count`; frees its buffer at scope exit |
| `ds.hashmap<K, V>` | hash map: `set get(k)` (a `V*`, `null` when missing) `get(k, fallback) has remove`; `m[k]` inserts a zero value when missing (`m[w] += 1`); `char *` keys are copied in; other key types need `uint hash(K)` and `==` (or `key_eq`); frees everything at scope exit |
| `ds.hashset<T>` | hash set: `add(x)` (`true` when new) `has remove clear union_with intersect_with subtract is_subset`; keys as in `ds.hashmap`; frees everything at scope exit |
| `ds.data_view<T>` | a borrowed slice `{items, count}`: `ds.view(p, n)`, `ds.view(v)` (a vector), `ds.view("text")`, `slice(lo, hi)` (on a view or a vector) `find starts_with ends_with sort reverse binary_search to_vector`, `==`; `d[i]` is bounds checked. Owns nothing: valid while its owner lives and isn't resized. `data_view<char>` is a string view: prints as its text, `to_str(d)` copies it, `ds.split_view(s, sep)` cuts `s` (a string or a view) into views without allocating |
| `ds.deque<T>` | ring buffer, O(1) at both ends and by index: `push_back push_front pop_back pop_front front back` (pointers) `clear`; `d[i]` is bounds checked; frees its buffer at scope exit |

`import "regex"` (lib/regex.cp) adds regular expressions with Python's `re`
syntax:
- characters and classes: `.`, `[abc]`, `[^a-z]`, `\d \w \s \D \W \S`;
- anchors: `\b \B ^ $`;
- groups and alternatives: `( )`, `(?: )`, `|`;
- repeats: `* + ? {n} {n,} {,m} {n,m}`, and their lazy forms with `?` after;
- `(?i)` at the very start ignores case.

There are no backreferences, and `^` / `$` mean the start and end of the
whole string. Matching takes at most (pattern size × text length) steps, so a
pattern like `(a+)+$` can't hang the way it does in Python or Perl. The
engine keeps a visited set over a backtracking instruction list (RE2's
"bit state").

| function | notes |
|---|---|
| `regex.compile(pat)` → `regex.pattern` | a bad pattern stops the program with what is wrong; `regex.is_valid(pat)` checks first; frees itself |
| `re.search(s)` / `re.search(s, from)` → `regex.found` | the leftmost match: `if (m)`, `m.group(i)` (a fresh string, `""` for a group that didn't take part), `m.start(i)` `m.end(i)` (-1 for none), `m.count` (groups + 1), `println(m)` |
| `re.test(s)` · `re.full(s)` | a match anywhere · the whole string matches |
| `re.matches(s)` | every match, for `for (let m in ...)` |
| `re.find_all(s)` · `re.count(s)` | the matched texts (a `ds.vector<char *>`, `free_all`) · how many |
| `re.replace(s, with)` | a fresh string; `\1` .. `\9` (`\0`: the whole match) in `with` insert groups |
| `re.split(s)` | the text between matches (`free_all`) |
| `regex.test(pat, s)` · `regex.replace(pat, s, with)` | one-off: compile, use, free |

```c
import "regex"

let re = regex.compile("(\\w+)@(\\w+)\\.com")
let m = re.search("mail bob@example.com today")
if (m) println(m.group(1), m.group(2), m.start(), m.end())   // bob example 5 20
println(regex.compile("-?\\d+").find_all("x=10, y=-3"))       // ["10", "-3"]
println(regex.replace("(\\w+)=(\\w+)", "a=1 b=2", "\\2=\\1"))  // 1=a 2=b
for (let w in regex.compile("\\b\\w").matches("the quick fox")) println(w.start(), w)   // 0 t, 4 q, 10 f
regex.compile("a(b")                                       // panic: regex: missing ) at 3 in 'a(b'
```

```c
println("x =", x, "pt =", p, 2.5)          // x = 3 pt = (1, 2) 2.500000
eprintln("error:", code)                  // to stderr

let fd = files.open("log.txt", "a")       // import "files"
write(fd, "one line\n", 9)
close(fd)

write("progress: 50%\r")                 // raw, no newline
flush()

println(max(3, 9.5, 4), min(5u, 2u))       // 9.500000 2
uint t0 = now()


### 8.8 Builtins (handled by the compiler, not std)

| builtin | meaning |
|---|---|
| `min(...)`, `max(...)` on numbers | see 8.7 |
| `__sb_hole(builder, v)` | append `v` to a string builder exactly as the f-string hole `{v}` does (backs `println(a, b, ...)`) |
| `syscall(n, a1..a6)` | raw Linux syscall; returns `int` (negative errno on failure). Arguments must be integers or pointers. On Windows, it goes through the shim (11.6). |
| `__clone(flags, stack_top, ctid, fn, arg)` | create a kernel thread; returns the child tid, or -1 on Windows (where `spawn` uses `CreateThread`). The child runs `fn(arg)` and then `exit` (thread only). |
| `__windows()` | `true` when compiling for Windows: a constant, so the other branch costs nothing |
| `__wincall("Name", args...)` | call a Win32 function (Microsoft x64 ABI, up to 12 integer / pointer arguments); `"dll!Name"` for a dll other than kernel32. Returns `rax` as an `int`. On Linux it compiles to 0. (std's own Windows code uses it; programs declare Win32 functions with `extern "user32" { ... }`, 8.11) |
| `__libc("name")`, `__libc("name", "lib")` | the address of a C runtime function when the program links the C runtime anyway (it declares an extern library), else `null`. A *weak* import: it never makes a program depend on C. std uses it to cooperate with C (8.11) |
| `__atomic_xchg(ptr, v)` | atomically sets `*ptr = v` (64-bit) and returns the old value. |
| `__atomic_load(ptr)` | reads `*ptr` (64-bit), ordered like the others. Never hoisted or cached by the optimizer, unlike a plain `*ptr`: what a spin loop needs. |
| `__atomic_add(ptr, v)` | atomically `*ptr += v` (`lock xadd`) and returns the old value. |
| `__atomic_cas(ptr, expected, desired)` | atomically: if `*ptr == expected` it becomes `desired` (`lock cmpxchg`). Returns the old value, which is `expected` exactly when it swapped. |
| `__sqrt(x)` | square root (`sqrtsd`): correctly rounded, NaN below zero. An integer argument converts to float. |
| `__sqrt0(x)` | the same, but `+0` for `x <= 0` (a NaN stays a NaN), without a branch. This is `math.sqrt`. |
| `__memcpy(dst, src, n)` | copy `n` bytes front to back (`rep movsb`); `void`. `n` must not be negative. |
| `__memset(dst, byte, n)` | set `n` bytes to the low byte of `byte` (`rep stosb`); `void`. |
| `__func_table()` | address of the embedded function table (11.4), or 0 if absent. |
| `__crash_entry()`, `__sigreturn_entry()` | addresses of the signal trampolines, or 0 if absent. |

```c
let pid = syscall(39)                   // getpid
let old = __atomic_xchg(&flag, 1)       // set flag to 1, get what it was
let r = __sqrt(2.0)                     // 1.414214
__memcpy(dst, src, 4096)                // std's memcpy uses this from 64 bytes up
```

### 8.9 Special functions (python style)

A type takes part in the language's syntax through **special functions**:
plain free functions with reserved names, declared like any other (they can
be templates, overloaded, take `T&`). The compiler calls them; nothing is
virtual and a call that the optimizer inlines costs what the body costs.

| written | calls | notes |
|---|---|---|
| `for (let x in c)` | `it = __iter__(c)`, then `__next__(it)` until null | `__next__` returns a **pointer** to the next element, `null` at the end; `x` is taken from it (`let&`: a reference). Without `__iter__`, a `c` with `__next__` is the iterator and is advanced in place. |
| `for (let x in c)` (no `__iter__` / `__next__`) | `__len__(c)` once, then `c[i]` for i = 0..len-1 | the sequence protocol: `operator[]` must return a pointer |
| `x in c` | `__contains__(c, x)` | at the precedence of `<`. `c` is evaluated first. Not on a new line (that starts a statement). |
| `if (c)`, `while (c)`, `!c`, `c && d`, `c ? a : b` | `__bool__(c)`, else `__len__(c) != 0` | `&&` / `\|\|` short circuit. A declared `operator&&` / `operator!` wins. A struct with neither is an error. |
| `len(c)` | `__len__(c)` | |
| `println(c)`, `f"{c}"`, `to_str(c)` | `__str__(c)` | returns a fresh string. Before `__str__`, a `to_str` overload of your own does the same. |
| `hash(k)` | `__hash__(k)` | `ds.hashmap` keys use it (with `==` or `key_eq`) |
| `iter(c)`, `next(it)` | `__iter__(c)`, `__next__(it)` | manual iteration |

The rest of python's list already has a form: `a[i]` is `operator[]`, `f(x)`
on a struct is `operator()`, `==` / `<` / `+` ... are `operator==` ... (6.8),
and the destructor is `_on_destroy` (9.7).

std gives strings (`for (let c in s)` walks the chars, `"ab" in s`, `'a' in s`),
and lib/ds gives `ds.vector` / `ds.deque` (iterate, `in`, `len`, truth, print as
`[1, 2]`), `ds.hashset` (the same, printed as `{1, 2}`) and `ds.hashmap` (iterates its keys, `in`, `len`, truth, prints as
`{"a": 1}`) these.

```c
struct deck_t { int cards[52]; int n }
int    __len__(deck_t & d) => d.n
int *  operator[](deck_t & d, int i) => &d.cards[i]          // with __len__: for-in works
bool   __contains__(deck_t & d, int c) { for (let x in d) if (x == c) return true; return false }
char * __str__(deck_t & d) => f"deck of {d.n}"

struct countdown_t { int at; int cur }                       // an iterator: values it makes itself
int * __next__(countdown_t & c) { if (c.at <= 0) return null; c.cur = c.at; c.at--; return &c.cur }

deck_t d = {{5, 3, 9}, 3}
for (let& c in d) c *= 10          // c is a reference: d.cards is {50, 30, 90, ...}
println(30 in d, len(d), d)     // true 3 deck of 3
if (d) println("not empty")     // __len__(d) != 0
for (let v in countdown_t{3, 0}) println(v)   // 3 2 1

let v = ds.vector<int>{}
v.push(1); v.push(4)
for (let& x in v) x += 1           // [2, 5]
println(v, 5 in v, len(v))      // [2, 5] true 2
for (let ch in "hello") if (ch == 'l') println("l")
```

### 8.10 Errors: `RESULT`, `OPTION`, `ERROR`

Functions that can fail return a `RESULT`. **You don't have to handle it**:
code written like C gets the plain value, and an error stops the program
with a message saying what failed and where. Handling an error is your
choice, not something the compiler forces on you.

```c
enum ERROR { NOT_FOUND, EXISTS, DENIED, INVALID, EOF, TIMEOUT, CLOSED, NO_MEMORY, OS(int code) }
template<T> enum RESULT { OK(T value), ERR(ERROR e) }
template<T> enum OPTION { SOME(T value), NONE }
```

**Used as a plain value**, a `RESULT<T>` or `OPTION<T>` is its value. This
applies when the value is a number, a pointer or a struct (not an array),
and when it is:

- declared with `let` or a type (`let n = parse_int(s)`, `int fd = files.open(p, "r")`,
  `let m = files.path.metadata(p)` gives the struct),
- assigned or returned,
- passed to a parameter of type `T`,
- an operand of arithmetic or a comparison (`parse_int(s) + 1`),
- used with `?` in a function that doesn't return a `RESULT` (such as `main`),
- ignored, written as a statement on its own.

An `ERR` (or `NONE`) at any of these points stops the program with
`panic: unhandled error: not found (at main.cp:7)` and exit code 134.

**Handling it** is up to you:

| form | meaning |
|---|---|
| `RESULT<int> r = f()` | keep the whole result: a declared `RESULT` type is not unwrapped |
| `if (r)` / `if (!r)` / `r ? a : b` | did it work |
| `r.error()` | its `ERROR` (`OS(0)`, "no error", for an `OK`) |
| `e == NOT_FOUND` | compare errors |
| `x?` | in a function returning a `RESULT` (or any tagged union with a matching member), an `ERR` returns from it at once, running its defers |
| `or_else(r, fallback)` | the value, or `fallback` on an `ERR` / `NONE` |
| `unwrap(r)` | the value, or stop the program |
| `match (r) { OK(v) => ..., ERR(e) => ... }` | both cases |
| `println(r)` / `f"{r}"` | the value, `error: not found`, or `none` |
| `message(e)` | the error in words, a static string: `"not found"` |
| `os_error(n)` | a negative errno as an `ERROR`: -2 is `NOT_FOUND`, an unlisted one is `OS(n)` |
| `os_result(n)` | a raw call's result: `OK(n)`, or `ERR(os_error(n))` when it is negative |

std returns a `RESULT` from:

- parsing: `parse_int`, `parse_float` (`INVALID` unless the whole string is a number, overflow included);
- files (`import "files"`): `files.read`, `files.write` (`OK(bytes written)`), the fopen-style `files.open(path, mode)`;
- processes (`import "process"`): `process.spawn`, `process.spawn_io`, `process.output`, `process.wait`, `process.terminate`, `process.kill`, `process.exit_code`, `process.exec`;
- pipes and signals: `pipe.try_create`, a pipe's `read` / `write` / `read_all` (`OPTION` from `read_line`), and every `signal.*` but `caught` and `name`;
- net: every `net.*` call but `ip_str` (`CLOSED` when the peer has closed, `TIMEOUT` after `set_timeout`, `NOT_FOUND` for an unknown host).

The raw calls stay as in C, returning a negative errno: `syscall`,
`open(path, flags, perm)`, `read`, `write` and `close`.

```c
let text = files.read("config.txt")        // the string; a missing file stops the program
let port = parse_int(arg(1)) + 1           // so does a bad number
files.write("out.txt", text)               // ignored: an error still stops the program

println(parse_int("12x"))                    // error: invalid
let n = parse_int("12x").or_else(0)        // 0
RESULT<int> fd = files.open("data.bin", "r")
if (!fd) println(f"can't open: {fd.error()}")
else if (fd.error() == NOT_FOUND) ...

RESULT<int> total(char * a, char * b)      // ?: pass the error up
{
    return OK(parse_int(a)? + parse_int(b)?)
}

OPTION<int> find(int * a, int n, int x)
{
    for (let i in 0..n) if (a[i] == x) return SOME(i)
    return NONE
}
int at = find(xs, 4, 13)                   // NONE would stop the program
```

Your own functions can return `RESULT` the same way: `return OK(v)` or
`return ERR(INVALID)`. The function's result type supplies the `T`.
`?`, `match` and the members work on any tagged union (4); the plain-value
rule applies only to std's `RESULT` and `OPTION`. When an overload takes
the `RESULT` itself or `...` (as `print` does), it is chosen over the
unwrapped value.

### 8.11 C functions: `extern`

A program can call C code: the system's libraries, any shared library, C
object files and archives linked into the executable, and C can call back.
C is opt in: a program that declares no `extern` library is a static
executable with no libc in it, exactly as before.

```c
extern "c" {                                   // libc
    int32 printf(const char * fmt, ...)
    uint c_strlen(const char * s) as "strlen"  // `as`: the C name, when the .cp one differs
    void qsort(void * base, uint n, uint size, extern fn(const void *, const void *) -> int32 cmp)
}
extern "m" float cos(float x)                  // libm. one declaration needs no braces
extern "z" uint compressBound(uint n)          // libz: lib<name>.so

int32 by_value(const void * a, const void * b) => (int32)(*(int *)a - *(int *)b)

int main()
{
    printf("%d %s %.3f\n", 42, "from C", cos(0))
    int xs[5] = { 4, 1, 3, 0, 2 }
    qsort(xs, 5u, 8u, by_value)                // a .cp function where C expects one: a callback
    println(xs[0], xs[4], c_strlen("abc"), compressBound(1000u))
    return 0
}
```

**Declarations.** A declaration is a C prototype in .cp types: parameter
names are optional, `f(void)` means no parameters, `...` is C's varargs, and
`as "symbol"` gives the C name when the .cp name has to differ (std already
has an `exit`, a `strlen`). An extern function is an ordinary .cp function to
the rest of the program: overloads, UFCS (`"abc".c_strlen()`), function
values. Each becomes a small bridge function whose body is one `CALL_C`; the
optimizer inlines it, so a call costs what the C call costs.

**Types.** Write the C type's .cp equivalent; the compiler passes each the way
the platform's C calling convention says (System V on Linux, Microsoft x64
on Windows):

| C | .cp |
|---|---|
| `char` (as a number), `signed char` | `int8` |
| `unsigned char` | `byte` (or `char` for text) |
| `short`, `unsigned short` | `int16`, `uint16` |
| `int`, `unsigned` | `int32`, `uint32` |
| `long long`, `size_t`, `ptrdiff_t`; Linux `long` | `int`, `uint` |
| Windows `long` | `int32` |
| `double`, `float` | `float`, `float32` |
| `_Bool` | `bool` |
| `T *`, `const T *` | `T *`, `const T *` (`char *` strings as they are) |
| `struct s` by value | a .cp `struct` with the same fields: the layout is C's |
| a function pointer | `extern fn(A, B) -> R` |

- C leaves the bits above a small result undefined. The bridge extends an
  `int32` result to 64 bits; a C function declared as returning `int` (64 bits)
  when it returns a C `int` would hand back garbage in the top half.
- A struct goes by value as C does: in registers when System V says so
  (eightbyte by eightbyte, floats in xmm), otherwise on the stack, or by
  hidden pointer for the result. A struct with `_on_destroy` can't be passed
  by value (pass a pointer).
- References don't exist in C: an extern function takes `T *`, not `T &`.
- Through `...` the C default promotions apply: a `float32` goes as a
  double, small integers as 64-bit words. A struct can't go through `...`.
  Literals keep their own type: `printf("%f", 2)` passes an integer, as it
  would in C (write `2.0`).

**Libraries.** The string names the library:

| written | Linux | Windows |
|---|---|---|
| `"c"`, `"m"` | `libc.so.6`, `libm.so.6` | `ucrtbase.dll` (the UCRT; `printf`, `sprintf`, `scanf` and the rest of the stdio family that its headers define inline are generated by cpc) |
| `"dl"`, `"pthread"`, `"rt"` | `libdl.so.2`, `libpthread.so.0`, `librt.so.1` (since glibc 2.34 libc has their functions; either works) | – |
| `"z"`, `"sqlite3"` | `lib<name>.so`, else `lib<name>.so.N` | `<name>.dll` |
| `"libz.so.1"`, `"user32.dll"` | that file | that dll |
| `"./vendor/libfoo.so"` | that file, relative to the source file | `./vendor/libfoo.dll` (the same library built for Windows) |
| `"libfoo.a"`, `"./obj/foo.o"` | linked into the executable (below) | the same, COFF objects |
| `"fast.lib"`, `"./obj/foo.obj"` | – | linked into the executable (below) |

On Linux cpc finds the library as the system loader will (`LD_LIBRARY_PATH`,
`/etc/ld.so.conf`, the standard directories), asks the loader for it by its
SONAME (`libz.so.1`), and checks that every declared function is in it:

```
x.cp:1:18: error: C function 'compres' is not in libz.so.1 (/lib/x86_64-linux-gnu/libz.so)
```

A library given by path is found at run time through the executable's
RUNPATH (`$ORIGIN/../vendor`): ship the library at the same place relative
to the program. A program using shared libraries is a dynamic executable:
the system loader (`ld-linux`) loads them and binds every C function before
`main` runs. Nothing else is involved. cpc writes the dynamic executable
itself and never runs a C compiler or a linker.

**C function pointers.** `extern fn(A) -> R` is a C function's address. A
.cp function value (`fn(A) -> R`) is something else (a record, 11.3), so
the two don't convert into each other. Where a C function pointer is
expected, a named .cp function, or a lambda written there that captures
nothing, becomes one: cpc generates a C entry for it, which takes the
arguments the C way and calls the .cp function. That is a callback.

```c
extern "c" void qsort(void * base, uint n, uint size, extern fn(const void *, const void *) -> int32 cmp)

int32 desc(const void * a, const void * b) => (int32)(*(int *)b - *(int *)a)

int xs[4] = { 1, 3, 2, 4 }
qsort(xs, 4u, 8u, desc)                                                  // a named function
qsort(xs, 4u, 8u, (const void * a, const void * b) => (int32)(*(int *)a - *(int *)b)) // a lambda
extern fn(const void *, const void *) -> int32 cmp = desc               // stored, then passed
let c = (extern fn(int32) -> int32)load_dynamic_func(lib, "abs")        // from an address
println(c(-5))                                                             // called from .cp: 5
```

A callback's parameters must take what C passes: the same types, or a wider
integer (`int` for C's `int32`), or `float` for C's `float32`. A lambda that
captures locals can't be one: C passes no context. Pass state through the C
function's user data pointer instead, as C does.

**Loading at run time.** `load_dynamic_lib(path)` (the system's `dlopen` on
Linux, `LoadLibrary` on Windows) and `load_dynamic_func(lib, name)` give an
address to cast to its type:

```c
let lib = load_dynamic_lib("./plugin.so")
if (!lib) { println(dynamic_error()); return 1 }
let add = (extern fn(int, int) -> int)load_dynamic_func(lib, "add")
println(add(20, 22))                          // 42
```

A program that uses them links libdl (so it is dynamic). Libraries a program
always needs are better declared in an `extern` block: the loader binds those
before `main`, and cpc checks them while compiling.

**Static linking.** An `extern` library ending in `.a` or `.o` is linked into
the executable by cpc. It reads the objects and pulls in each archive member
that defines something the program or an earlier member needs. It places their
code after the program's and applies their relocations. What the C code needs
from shared libraries (libc, libm, ...) the loader provides, as with a system
linker. A C object that needs nothing from libc leaves the program static.

```c
extern "./vendor/libfast.a" {               // cc -c fast.c && ar rcs libfast.a fast.o
    int32 dot3(const int32 * a, const int32 * b)
}
int32 a[3] = { 1, 2, 3 }
int32 b[3] = { 4, 5, 6 }
println(dot3(a, b))                           // 32
```

Objects can be built with any of the usual code models (PIE, `-fPIC`,
`-fno-pic`). Their constructors (`.init_array`) run before `main`. Not
supported: thread local variables (`__thread`), `.fini_array`, C++
exception tables.

On Windows the objects are COFF, from MSVC (`cl`) or clang (`clang`,
`clang-cl`), and the archives come from `lib.exe`, `llvm-lib` or `llvm-ar`
(`.lib` or `.a`); src/link_coff.hpp links them. What they leave undefined
comes from the program's dlls, then the UCRT and kernel32, either through
`__imp_` slots (`dllimport`) or through stubs for plain calls. POSIX names
find the UCRT's underscored ones (`strdup` -> `_strdup`, as oldnames.lib
does). cpc provides what MSVC's static runtime would: `__chkstk`, the `/GS`
cookie and its check, `__isa_available`, `__ImageBase` and `_fltused`.
`.CRT$XI*` / `.CRT$XC*` initializers run before `main`. Debug info and
unwind tables (`.pdata` / `.xdata`) are dropped, which is fine for C; of
duplicate COMDATs the first is kept. Not supported: thread local variables,
C++ exceptions, import libraries (name the dll in an `extern` block
instead) and `/bigobj` objects.

**C and std together.** std never needs C itself, but when a program links
the C runtime anyway, std cooperates with it:
- **Output:** `print` writes through C's `stdout`, so `print` and `printf`
  share one buffer and keep their order (also in a pipe).
- **Exit:** `exit` and returning from `main` end through C's `exit`, which
  flushes C's buffered output and runs `atexit` functions and library
  destructors.
- **Threads:** `thread.spawn` starts threads with `pthread_create`, so C code
  called on them has thread state of its own (`errno`, malloc's caches,
  stdio's locks).

These use `__libc("name")` (8.8): weak imports that cost a static program
nothing.

**Not yet:** C headers (declarations are written by hand for now), C's
`long double`, unions passed by value, bitfields, variadic C function
pointers (`extern fn(..., ...)`).

## 9. Initialization and storage

### 9.1 Zero initialization

Every variable is zero-initialized. There is never uninitialized memory:
- **locals**: zeroed at their declaration (each time it executes);
- **globals**: live in `.bss`, so they are zero at start.

### 9.2 Initializer lists

- `T x = {...}`: zero the whole object first, then assign the listed items.
- Struct items are either positional (the next field) or designated
  (`.name = v`). After a designated item, positional items continue from the
  field after it.
- Array items are positional only. More items than elements is an error.
- Nested lists initialize nested aggregates.
- **A literal `0` item means "leave this zeroed"**, whatever the field's type.
  That's what makes `= {0}` work for any struct.
- `int x = {5}` is a scalar in braces, which is fine.

```c
int x                    // 0
char * p                 // null
pt_t pt                  // {0, 0}

struct rect_t { pt_t min; pt_t max; char * name }
rect_t r = {{0, 0}, {.x = 10, .y = 5}, "box"}   // nested lists
rect_t s = {.max = {3, 4}}                      // everything else stays zero
rect_t z = {0}                                  // all zero, whatever the fields
int digits[10] = {1, 2}                         // {1, 2, 0, 0, ...}
int n = {5}                                     // a scalar in braces
```

### 9.3 Globals

- Typed globals are laid out in source order, each aligned to `max(8, align)`.
  Globals declared with `let` are laid out afterwards, each 8-aligned.
- Global initializers run in `__global_init`, in source order (std's first,
  since std is spliced in first), before `main`. Initializers may call
  functions.

### 9.4 The heap (std, not the compiler)

`alloc(n)` returns **zeroed**, 16-byte aligned memory. `free(p)` gives it back
(like `calloc` / `free`).
- `free(null)` does nothing.
- Freeing anything `alloc` didn't return stops the program with
  `panic: free: not a block from alloc` (exit 134). That covers literals,
  stack memory, interior pointers and `alloc_pages` memory, but **not** a
  double free, which corrupts the heap as in C.
- **Size classes:** blocks up to 4 KiB come in 16 classes (16 to 4096 bytes).
  Each class is carved from 64 KiB spans holding only that class. The span's
  header, found by rounding the address down to 64 KiB, records the class, so
  blocks have no header of their own. A freed block goes on its class's free
  list and is zeroed again when reused.
- Bigger blocks get their own `mmap`, with a header in the first 32 bytes of
  a 64 KiB-aligned base. `free` keeps up to 8 freed mappings (each up to 16
  MiB) in a cache that the next big `alloc` of a similar size reuses,
  re-zeroing only the part that was used. A loop that allocates and frees a
  big array costs no system calls. Mappings past the cache are unmapped
  (`free_pages`: `munmap`, on Windows `VirtualFree`).
- **Threads:** the heap is thread-safe. `spawn` sets std's `__threaded`, and
  from then on `alloc` and `free` take a spin lock. Single-threaded programs
  never touch the lock.
- `realloc(p, n)` resizes a block, keeping its contents: `realloc(null, n)`
  is `alloc(n)`; within the block's size class it returns `p` itself.
  Bytes past the old contents read as zero, like `alloc`.
- `memcpy` / `memset` copy and fill with `rep movsb` / `rep stosb` from 64
  bytes up, and with an inline loop below that.
- **Every std function that returns a string returns a fresh block** the
  caller may free: `to_str`, `format`, `hex`, `concat`, `substr`,
  `files.read`. That includes `to_str(char *)`, which returns a copy, and
  `to_str(bool)`. An f-string is a fresh block only when you keep it; handed
  straight to a call that only reads it, it is a stack temporary (6.9).
- **Standard output is buffered when it is not a terminal** (a file or a
  pipe): `print` and `putstr` collect output in a 4 KiB buffer, written a
  buffer at a time, like C's stdio. On a terminal every line goes out at
  once. The buffer is flushed when it fills, before anything is written to
  stderr or through `write()` (so stdout and stderr stay in order), by
  `exit()`, when `main` returns, and by the crash handler. Only a kill from
  outside (`SIGKILL`, an unhandled signal) or a raw `syscall(60, ...)` can
  lose buffered output. With threads, the buffer is guarded by a spin lock
  like the heap. (Windows: a console counts as the terminal.)
- A line built by `print` / `eprint` allocates nothing unless it exceeds 80
  bytes.

```c
let p = alloc(100)        // 100 zero bytes (from the 128 byte class)
p = realloc(p, 1000)      // contents kept, the new 900 bytes are zero
free(p)
free(null)                // fine
free("literal")           // panic: free: not a block from alloc (exit 134)

let s = to_str(42)        // every string std returns is yours to free
println(s)
free(s)

for (let i = 0; i < 1000000; i++) println(i)   // to a file or pipe: ~250 writes, not a million
```

### 9.5 Ownership: scoped heap memory and compile-time checks

Memory is managed as in C, by `alloc` / `free` (fast, explicit, no garbage
collector, no reference counts). The compiler makes the common cases
automatic and refuses the usual memory bugs at compile time. All checks run
at compile time, and an automatic free is the same `free` call you would have
written, so there is no runtime cost.

**Scoped heap values.** A `let` (or typed declaration) initialized with a
fresh heap value *owns* it. The value is freed when the block that declares
it ends, on every way out (falling off the end, `return`, `break`,
`continue`), like an implicit `defer free(x)`:
- `let s = f"..."`: a string;
- `let a = int[n]`: `n` zeroed elements on the heap, typed `int *`. It works
  for any element type: `float[n]`, `char[n]`, `char *[n]`, `pt_t[n]`, and a
  template's `T[n]`. `n` may be any integer expression.

At top level (a global), these values simply live until the program ends.

**Manual memory.** `alloc(n)` returns a block that is yours to `free`. Write
`defer free(p)` right after it to get the same scoped behavior and checks.
`T[n]` or `f"..."` used as a plain expression, not bound by `let` (for
example `return int[n]` or `make(int[n])`), is a fresh heap block that
whoever receives it owns.

**What the compiler refuses**, each with an error that names the fix:

| code | error |
|---|---|
| `free(s)` where `s` is scoped or `defer free`d | it is already freed automatically |
| `free(p); free(p)` | double free: 'p' was already freed on line N |
| `free(p); p[0] = 1` | use of 'p' after free (until `p` is assigned again) |
| `if (c) free(p); free(p)` | double free: 'p' may already be freed (on some path) |
| `if (c) free(p); p[0] = 1` | use of 'p', which may be freed |
| `for (let i in 0..2) free(p)` | double free: 'p' may already be freed (the 2nd turn) |
| `return s` (or `s + 1`, or an alias `t = s`) | returning it leaves a dangling pointer |
| `return h_t{s}`, `return (s, 1)`, `h.name = s; return h` | returning it leaves a dangling pointer |
| `int x; return &x` (or `&x.f`, `&arr[i]`, `arr`) | returning the address of 'x' leaves a dangling pointer |
| `global = s`, `obj->name = s`, `arr[i] = s` | storing it here leaves a dangling pointer |
| `outer = s` where `outer` is declared outside `s`'s block | 'outer' outlives 's' |
| `s = ...`, `s++`, `s += 1` on a scoped value | it can't be moved or reassigned; walk a copy (`let p = s`) |
| `keep(s)` where `keep` stores or frees its parameter | pass a copy (`to_str(s)`) |
| `free("literal")`, `free(&x)`, `free(buf)` (a fixed array) | not a block from alloc |
| `alloc(-1)`, `int[-4]` | negative size |
| defining `alloc`, `free` or `realloc` yourself | part of the language's memory core |
| `return` / `break` / `continue` / `defer` inside a defer | not allowed inside defer |
| `let p = alloc(n)` ... `return` with `p` not freed | memory leak: 'p' is never freed: the return on line N leaves it allocated |
| `{ let p = alloc(n); use(p) }` | memory leak: 'p' is never freed: it is still allocated when its block ends |
| `let p = alloc(8); p = alloc(16)` | memory leak: assigning to 'p' loses the block it got from alloc on line N |

**Every path is checked.** The compiler follows each local pointer through
the function's branches and loops (`src/analysis.hpp`): at each point it is
live, freed, or *maybe freed* (freed on some paths only). Where paths join,
after an `if`, a loop, a `switch`, a `match`, `&&` / `||` or `?:`, the
states merge. Freeing or using a maybe-freed pointer is an error, just like a
freed one. To free on one path only, set the pointer to `null` after the
`free`: assigning makes it live again, and `free(null)` does nothing.
Comparing a freed pointer with `null` is allowed. A path that ends
(`return`, `break`, `continue`, `exit()`) doesn't reach the join.

```c
let p = alloc(64)
if (done) free(p)
free(p)                         // error: double free: 'p' may already be freed

let q = alloc(64)
if (done) { free(q); q = null } // fine: q is live (null) on both paths
free(q)

let r = alloc(64)
if (bad) { free(r); return 1 }  // fine: that path left the function
free(r)
```

Aliases are followed: `let p = s` gives `p` the same restrictions, except
that `p` may move (`p++`). Whether a function "stores or frees" its
parameter comes from its body (the same analysis as 6.9). Only a definite
store or free is an error; when the compiler can't tell (a call through a
function value, recursion), the call is allowed.

Every function in your program is compiled and checked, even one nothing
calls. Library functions are compiled only when used.

**Leaks are refused too.** A local that receives `alloc(...)` *holds* that
block until it is freed, or until its value goes anywhere at all: returned,
assigned to another variable, stored in a field, an array or a global, put
in an initializer, captured by a lambda, named in a `defer`, its address
taken, or passed to a function that might keep it. Reading through it is
only a loan: `p[i]`, `p->f`, `*p`, a comparison, and an argument for a
pointer parameter the callee only reads (the same analysis as 6.9). A block
that is still held where the variable can no longer be reached (a `return`,
a `break` or `continue` out of its block, the end of its block, or an
assignment over it) can never be freed, and the program doesn't compile.
This costs nothing at run time: nothing is inserted, the leak just never
gets built.

```c
int parse(char * text)
{
    let buf = alloc(256)
    if (!text) return -1        // error: memory leak: 'buf' is never freed:
    ...                         //        the return on line 4 leaves it allocated
    free(buf)
    return 0
}

for (let i in 0..n) {
    let row = (int *)alloc(8 * w)   // error: ... still allocated when its block ends
    total += sum(row, w)            // sum only reads row: a loan, not a new owner
}

let p = alloc(64)
if (!p) return -1               // fine: p holds nothing on this path
list.push(p)                    // fine: the list has it now
```

Three fixes, as the error says: `free` it on that path, write `defer free(p)`
right after the `alloc`, or use `T[n]`, which is freed automatically. Only a
certain leak is an error. A block held on one path and not on another
(`if (c) p = alloc(8)`) is no longer followed, and neither is anything the
walk can't see through (a call through a function value, a `T&` or template
parameter). `main`'s own returns are exempt: the process ends there, and
freeing first would be wasted work. A block inside a loop or an inner block
of `main` is still checked.

**Limits.** These are checks, not a proof. Memory can still be misused
through raw pointers the compiler can't follow: a pointer cast to an
integer and back, a pointer kept in a block that outlives it, a field
of a struct (`free(h.p)` is not tracked, only plain locals), or a stack
address returned through a variable (`let q = &x; return q`), or a `free`
inside a lambda (its body runs at another time, so it isn't followed). A `ds.data_view` borrows: nothing
stops it from outliving its owner (`return ds.view(s)` of a scoped string)
or from seeing a vector move when it grows. A double `free` through two
different manual pointers (`let q = p; free(p); free(q)` on an `alloc`
block) is not caught, and corrupts the heap as in C. The runtime check
`free` makes ("not a block from alloc") remains as a backstop.

```c
struct pt_t { int x; int y }

int total(int * a, int n) { let t = 0; for (let i in 0..n) t += a[i]; return t }
char * label(int i) => f"item {i}"          // returned: the caller owns it

int main() {
    for (let i in 0..1000000) {
        let name = f"arthur {i}"            // freed at the end of each iteration
        let data = int[10000]               // zeroed, freed at the end of the iteration
        let pts  = pt_t[4]
        data[9999] = i
        pts[3].y = 7
        if (i == 5) continue                // still freed: every exit runs it
        println(f"{name} {total(data, 10000)}")
    }

    let buf = alloc(64)                     // manual
    defer free(buf)
    buf = realloc(buf, 4096)                // fine: the defer frees the new block

    let l = label(3)                        // a heap string the caller owns
    println(l)
    free(l)                                 // manual, since label() made it

    let s = f"x"
    free(s)          // error: free of 's': it is freed automatically when its block ends
    return 0
}
```

**Dangling pointers and views.** A local *borrows* from a variable `v`
when it is set to `&v`, `&v.f`, `&v[i]`, a copy of `v`'s pointer (`let q =
p + 1`), or what a call returns that points into `v`: `ds.view(v)`,
`v.slice(1, 3)`, `d.front()`, `m.get(k)`. Which calls those are, and which
calls *move* a container's storage, is read from the callee's body, so it
works for your own types too:

- a call **moves** `v` when it reallocates, frees or replaces a pointer
  field of it, reassigns it, or passes it on to one that does: `push`,
  `insert`, `reserve`, a hashmap's `set`, `push_back` / `push_front` move;
  `clear`, `pop`, `remove_at`, `sort`, `reverse` don't;
- a call **returns a borrow** of its argument when it returns a pointer, or
  a struct holding pointers that owns nothing (no `_on_destroy`, like
  `data_view`), built from that argument. `to_str(d)` and `to_vector(d)`
  return copies, not borrows.

The borrow dangles when `v` is moved by a call, freed (`free(p)`,
`realloc(p, n)`), or its block ends, and using it after that **on any path**
is an error. Taking it again (`p = &v[0]`) makes it fresh. Like the rest of
9.5 this is all decided at compile time from the tree: nothing is added to
the program.

| Code | Error |
|---|---|
| `let p = &v[0]; v.push(x); *p` | 'p' is dangling: it points into 'v', whose items may have moved in push() on line N |
| `let d = ds.view(s, n); free(s); d[0]` | 'd' is dangling: it points into 's', freed on line N |
| `int * p; { int x = 3; p = &x } *p` | 'p' is dangling: it points into 'x', whose block (line N) has ended |
| `return v.slice(0, 2)` (v a local vector) | returning a view into 'v' leaves it dangling: 'v' is gone when this function returns |
| `g = &x` (g a global, x a local) | storing a pointer into 'x' in 'g' leaves it dangling |
| `for (let x in v) v.push(x)` | push() may move the items of 'v' while a 'for ... in v' walks them |

```c
import "ds"

ds.data_view<int> first2(ds.vector<int> & v) => v.slice(0, 2)  // fine: v is the caller's

int main()
{
    let v = ds.vector<int>{}
    for (let i in 0..5) v.push(i)

    let d = v.slice(1, 4)        // borrows v's items
    v.sort()                     // fine: sort keeps the buffer where it is
    println(d)                   // [1, 2, 3]

    let p = &v[0]
    v.push(5)                    // may reallocate v's buffer
    // println(*p)               // error: 'p' is dangling: ... moved in push() on line 13
    p = &v[0]                    // take it again: fresh
    println(*p)                  // 0

    let w = to_str(ds.view("abc"))  // a copy, not a borrow: always fine

    let cur = make_list()        // freeing a list while walking it is fine:
    while (cur) { let nx = cur->next; free((char *)cur); cur = nx }  // nx is read first
    return 0
}
```

The check is conservative where it can't be sure: on two paths that borrow
from different places it stops following the variable, and calls through a
function value never move anything.

### 9.6 `const`

`const` is checked entirely at compile time. It costs nothing at run time,
and nothing about storage or layout changes.

**Read-only names.** `const` in front of a type (or `const name = expr` with an
inferred type) makes the binding read only. Assignment, `op=`, `++`/`--` and
binding to a non-const `T&` are errors. That reaches through fields and
elements: a field of a const struct and an element of a const array are
const too. A const local or parameter must be initialized.

```c
const limit = 100            // inferred, like let
const int primes[] = {2, 3, 5, 7}
const vec2_t origin = {}

limit = 5                    // error: cannot modify 'limit': it is const
primes[0] = 1                // error: part of 'primes', which is const
origin.x = 1                 // error
let copy = origin            // fine: a copy is a new, writable value
copy.x = 1
```

**Read-only pointers and references.** In a type, `const` qualifies the
named type, so `const T*` and `const T&` are read-only views of the memory.
The pointer itself can still move.

- `T*` converts to `const T*` implicitly; `const T*` never silently becomes
  `T*` (that needs an explicit cast).
- Writing through a `const T*` / `const T&` (`*p = ..`, `p->f = ..`,
  `p[i] = ..`) is an error.
- `&x` of a const `x` is a `const T*`. A const array decays to `const T*`.
- A const value can be passed by value, to `const T&`, or to `const T*`. A
  non-const `T&` / `T*` parameter refuses it. That includes method calls:
  `origin.normalize()` is an error when `normalize` takes `vec2_t&`.
- Overloads may differ only in constness: a const argument picks the
  `const T&` / `const T*` version, and a writable one prefers the plain one.
- Templates keep constness through `T*` / `T&`, so `T` binds to `const int`.
  By-value `T` drops it, because the parameter is a copy.

```c
int sum(const int * p, int n) { int s = 0; for (let i in 0..n) s += p[i]; return s }
void scale(vec2_t & v, float k) { v.x *= k; v.y *= k }

int buf[4] = {1, 2, 3, 4}
println(sum(buf, 4))           // int* -> const int*: fine
const char * name = "cp"
println(name)                  // std's string functions take const char*
char * p = name              // error: cannot convert 'const char*' to 'char*'
char * q = (char *)name      // an explicit cast is the escape hatch
origin.scale(2.0)            // error: no matching function 'scale(const vec2_t*)'
                             //   (const data can't be passed to a T* or T& parameter ...)
```

**Compile-time constants.** A global `const` whose value is an integer
expression of literals, enum members and other such constants
(`+ - * / % & | ^ << >> ~ !`) is a true constant. It has no storage, it folds
into the code, and it can size arrays. Other global consts (floats, strings,
structs) are ordinary read-only globals.

```c
const N = 64
const int MASK = N - 1
const SHIFT = N * 2 + 1
const float SCALE = 1.5          // a read-only global, not a constant

int  table[N]                    // array sizes may name a constant (or an enum member)
struct ring_t { int items[N]; int head }
int wrap(int i) => i & MASK
N = 3                            // error: cannot modify 'N': it is a constant
```

String literals stay `char*` for C compatibility. std's read-only string
functions (`print`, `len`, `str_eq`, `concat`, `to_str`, `format`, ...) take
`const char*`, so both kinds of string work everywhere.

### 9.7 `_on_destroy`: values that clean up after themselves

Declare `void _on_destroy(T & x)` and every `T` value is destroyed exactly once,
when its owner goes away. Types without one (and without a field that has
one) are untouched: no flags, no calls, no cost.

- **Locals and by-value parameters** are destroyed at every exit from their
  scope (end of block, `return`, `break`, `continue`), last declared first.
- **A struct with such fields** destroys them (last field first) after its own
  `_on_destroy`, if it has one. Arrays destroy their elements. A zero value
  (a field left out of an initializer, a declaration without one) is
  destroyed too, so `_on_destroy` should accept zeros.
- **Copying out of a local moves it**: `let b = a`, `b = a`, `take(a)` (a
  by-value parameter), `return a`. The local's hidden alive flag drops and it
  is not destroyed again. Using it afterwards is an error until it is
  assigned again. A move inside a loop of a local declared outside it is an
  error (it would be gone the next time round).
- **Assignment** destroys the old value first.
- **Temporaries**: a call result discarded as a statement is destroyed at
  once. One passed to a `T&` / `const T&` parameter (`a + b * c` with
  operators taking `const T&`, `make().f()`) is lent for the call and
  destroyed right after it. Taking its address otherwise (`make().x`) is an
  error: store it in a variable first.
- **A `return` moves only on its own path**: `if (n == 0) return r` leaves
  `r` usable below.
- **Fields, elements, references and globals can't give their value away**:
  moving out of them is an error; pass them by reference (`T&`).
- Globals are never destroyed.
- **Tagged unions** (`RESULT<T>`, `OPTION<T>`, your own enums with values)
  can hold such a value: the union destroys the variant it holds. Taking
  the value out moves it, so it is destroyed once: `let v = r`, `T v = r`,
  `take(r)`, `r?` (which uses `r` up either way: the value moves out, or the
  error is returned), `or_else(r, fallback)`. `if (r)`, `r.error()`,
  `println(r)` and `match` only look (a match's names are references).

```c
RESULT<ds.vector<char *>> list(const char * dir) { ... return OK(out) }   // out moves in

let names = files.directory.list(".")      // the vector itself: an error stops the program
RESULT<ds.vector<char *>> r = files.directory.list("x")
if (!r) println(r.error())                 // r still owns whatever it holds
ds.vector<char *> v = r                    // moved out: r is used up
```

```c
struct file_t { int fd }
void _on_destroy(file_t & f) { if (f.fd > 0) close(f.fd) }

file_t open_log() => file_t{open("log.txt", 1)}
void archive(file_t f) { ... }     // by value: archive destroys it

void run()
{
    file_t a = open_log()
    file_t b = open_log()
    archive(a)                      // moved: run won't close it again
    if (bad) return                 // b is closed here ...
}                                   // ... or here
```

## 10. Program startup and exit

The entry point is the compiler-generated `_start` (Linux):

1. Store `argc` and `argv` into std's `__argc` / `__argv` globals, if present.
2. Push `argc`, then `argv`, so `main(int argc, char ** argv)` works if
   declared that way.
3. Call `__global_init`.
4. Call std's `__runtime_init` if present. It decides whether stdout is
   buffered (9.4), gives signal handlers an alternate stack of their own
   (`sigaltstack`, 64 KiB), and installs SIGSEGV, SIGFPE and SIGBUS
   handlers on it.
5. Call `main`.
6. Call std's `__runtime_fini` if present: it flushes buffered stdout.
7. `exit_group(rax)`: main's return value is the exit code. A `void main`
   exits with 0.

A **dynamic** program (one using a shared C library, 8.11) is entered by the
system loader after it has loaded the libraries, run their initializers and
bound every C function. `_start` then registers the loader's cleanup with
`__cxa_atexit`, runs as above, and ends through libc's `exit(code)` instead of
`exit_group`. A program with statically linked C code calls its
constructors (`.init_array`) before `__global_init`.

`exit(code)` in std flushes stdout, then calls `exit_group`, so it ends
every thread.

**Crash output** (std's `__on_crash`): flushes buffered stdout, prints
`== <description> ==`, then `  at <fn>`, then one `  by <fn>` per frame
(at most 64), then exits with 128 + signal number. A SIGSEGV whose
faulting address lies within 64 KiB of the stack pointer is reported as
`stack overflow (runaway recursion?)`; the handler can still run because
it has a stack of its own. Inlined calls are frames
too. Each one prints as if it hadn't been inlined, so the output is the same
in both builds (see 11.4).

**`--safe` failures** call `__panic("<what> at file:line")`, which prints
`panic: ...` and exits with 134.

```c
int main(int argc, char ** argv)    // or int main() / void main()
{
    for (let i in 0..argc) println(argv[i])
    if (argc < 2) exit(2)           // exit code 2 (stdout is flushed first)
    return 0                        // the exit code
}
```

A crash, and what it prints (stderr, after everything already printed):

```c
int down(int n) => n == 0 ? 0 : 1 + down(n - 1)

int main()
{
    println("before")
    println(down(100000000))
    return 0
}
```

```
before

== stack overflow (runaway recursion?) ==
  at down
  by down
  ...
```

## 11. Runtime ABI (the backend contract)

This is what generated code, std.cp, the signal trampoline and the thread
spawner all rely on. A new backend may change the inside of a function freely,
but these rules hold at every boundary.

### 11.1 Internal calling convention

- **Pushed convention** (every call in `-O0`; in the optimized build, every
  call to a function whose address is taken, or that has more than 6
  argument words, or that is `main`, `__global_init` or a runtime hook):
  - Arguments are pushed **left to right**, one 8-byte slot each. The
    **caller pops them** after the call.
  - In the callee, parameter `i` of `N` total slots is at
    `[rbp + 16 + 8*(N-1-i)]`. The last argument is at `[rbp+16]`.
  - This is the convention `_start`, the crash trampoline, the thread child,
    `CALL_PTR` and function values use, so a function reachable through any
    of them must take it.
- **Register convention** (optimized build, every other function): argument
  word `i` (left to right, sret last as usual) is in `rdi, rsi, rdx, rcx, r8,
  r9`, nothing is pushed, and floats travel as raw bits. The callee moves
  them into its register locals, or into frame slots if a parameter's
  address escapes.
- Floats travel as raw bits in integer slots and in `rax`. No xmm registers
  cross a call.
- Return value in `rax`. A `void` function sets `rax = 0`.
- **Struct return (sret):** the caller allocates a temporary and pushes its
  address as an extra **last** argument, so it is at `[rbp+16]`. The callee
  copies the result there and returns that address in `rax`. The caller uses
  the returned `rax` as the address of the result.
  When the destination is one nothing else can see yet, the caller passes it
  instead of a temporary, so the result is built in place with no copy:
  a freshly declared local (`T x = f()`, `let v = a + b` with an
  `operator+`), and `return f()`, which hands on the caller's own hidden
  pointer. Assignments to existing variables keep the temporary, because the
  callee might read the target while building the result.
- Struct by value: the caller passes the address of a caller-made copy (8.1).
- **Preserved across calls** (callee-saved): `rbp`, `rsp`, `rbx`, `r12`–`r15`
  and `xmm8`–`xmm15` (the low 64 bits; only scalar doubles live there). Every
  other register may be clobbered, including `xmm0`–`xmm7`.
  - The optimized build keeps register locals in the preserved registers.
    `-O0` code never touches them, so it preserves them trivially.
  - C code (System V) preserves `rbx`, `r12`–`r15` but no xmm register, so
    on Linux a function containing a C call (`CALL_C`) saves and restores
    `xmm8`–`xmm15` around each one.
  - The Windows ABI preserves all of them (and `xmm6`–`xmm15` whole), so
    C calls there need no saves.
- The stack is **not** kept 16-byte aligned internally. Only C calls, C
  entries and the Windows shim realign.

**C calls** (`CALL_C`, `src/c_call.hpp`) take their words off the machine
stack and pass them the C way: System V (`rdi rsi rdx rcx r8 r9`,
`xmm0`–`xmm7`, structs split into eightbytes, `al` = xmm count for varargs)
or Microsoft x64 (four positional slots, 32 bytes of shadow space, struct
copies by address, varargs floats in both registers). The frame they build
below the old `rsp` holds the stack arguments, the saved `rsp`, the
function and the struct result's address. **C entries** (callbacks) do the
reverse: they spill the C argument registers, push the arguments as words,
call the .cp function with `rbp` zeroed (crash traces stop at the boundary),
and return its result in `rax` / `xmm0` / `rdx:rax` as C expects.

A call `f(a, b)` in each convention:

```
; pushed convention                      ; register convention
push a              ; [rbp+24] in f      mov rdi, a
push b              ; [rbp+16] in f      mov rsi, b
call f                                   call f
add rsp, 16         ; the caller pops    ; result in rax either way
```

### 11.2 Frames

Every function sets up `rbp`:

```
push rbp; mov rbp, rsp
push <preserved registers it uses>         (optimized build)
sub rsp, frame
movsd [rbp - k], xmm8..15 it uses           (optimized build)
...
restore xmm; lea rsp, [rbp - 8*pushed]; pop ...; pop rbp; ret   (or leave; ret)
```

- Locals are at negative offsets from `rbp`, at least 8 bytes per slot.
- `-O0` keeps the frontend's layout, with `frame_size` rounded up to 16.
- The optimized build re-lays out the frame:
  - slots it keeps in registers take no space;
  - unused slots are dropped;
  - the rest go below the pushed registers and the xmm save area.
- Parameters stay where 11.1 puts them, above `rbp`.
- **The rbp chain is required:** the crash tracer walks `[rbp]` (the saved
  rbp) and `[rbp+8]` (the return address). Removing frame pointers breaks
  stack traces.

### 11.3 Function values

A function value points at a **record** whose first word is the code address.
A plain function's record is the 8 bytes right before its code (written by the
backend); a capturing lambda's record is `[code, &capture0, &capture1, ...]`
in the frame that made it. An indirect call loads the code from the record,
passes the record in `r11`, and otherwise uses exactly the convention in 11.1.
A lambda with captures saves `r11` first thing (`PUSH_RT 3`). `__clone`
takes the code address out of a function value itself. A C function pointer
(`extern fn`) is not a record: it is the code address, and only C calls use it.

### 11.4 Function table (for stack traces)

The table is stored in the data segment after the string data, 16-byte
aligned. Each entry is
`{ u64 start, u64 end, u64 name_ptr }` (24 bytes), and a zero entry ends it.
Function names follow the entries as C strings.
- The table starts with **inlined bodies**: one entry per inlined call,
  covering the code it became, innermost before outer. The functions follow.
  Every entry that contains an address is one frame, printed in table order:
  innermost inlined call first, the real function last.
- std's tracer looks up the crash `rip` itself and `ret - 1` for return
  addresses, so a call that ends an inlined range is attributed to that
  range.
- `start`/`end` are virtual addresses, with `end` exclusive.
- An entry's `end` is the next function's `start`. **This assumes functions
  are emitted contiguously, in IR index order.**
- Code that is not a function (`_start`, trampolines) is not covered,
  *except* that the last function's range extends to the end of the code,
  which includes the trampolines.

### 11.5 Trampolines and threads

- **Crash trampoline:** the kernel enters with the System V ABI
  (`rdi` = signal, `rdx` = ucontext). It pushes `rdi`, then `rdx`, and calls
  `__on_crash(sig, uc)` with the internal convention. `__on_crash` reads RIP
  at `uc+168` and RBP at `uc+120`.
- **Sigreturn trampoline:** `mov eax, 15; syscall`, installed with
  `SA_RESTORER`. The handlers are installed with `SA_ONSTACK` and run on the
  alternate stack `__runtime_init` sets up (main thread only; threads made
  by `spawn` run their handler on their own stack).
- **Thread child** (`__clone`): starts on the new stack, where the top two
  words are `[arg][fn]`. It calls `fn` with `arg` as the single pushed
  argument (at `[rbp+16]` inside `fn`), then calls `SYS_exit(0)`. So **a
  spawned function takes exactly one word-sized argument.**

### 11.6 Windows (PE target)

- The code generator is the same. `IR_SYSCALL` becomes a call into a shim
  that maps Linux syscall numbers to kernel32:

  | Linux syscall | kernel32 call |
  |---|---|
  | 0 read | ReadFile |
  | 1 write | WriteFile (fd 0/1/2 → GetStdHandle) |
  | 2 open | CreateFileA |
  | 3 close | CloseHandle |
  | 9 mmap | VirtualAlloc |
  | 10 mprotect | no-op, returns 0 |
  | 35 nanosleep | Sleep |
  | 228 clock_gettime | GetTickCount64 / GetSystemTimeAsFileTime |
  | 60, 231 exit | ExitProcess |
  | anything else | returns -38 (ENOSYS) |

- The shim saves the registers that are non-volatile on Windows and realigns
  the stack itself. std uses it for the hot paths (print, read, write, time).
- Everything that is not a one-to-one translation is ordinary `.cp` code in
  std, picked with `__windows()` (a compile-time constant) and calling Win32
  with `__wincall("Name", args...)`: open (`CreateFileW`), processes
  (`CreateProcessW`), argv, page allocation, threads, dynamic libraries
  (`LoadLibraryExW` / `GetProcAddress`; Linux uses `dlopen`). `"dll!Name"` imports
  from another dll; a bare name comes from kernel32. The import table lists
  each dll once.
- C calls (`extern` functions, `__wincall`) use the Microsoft x64
  convention: arguments 1-4 in `rcx`, `rdx`, `r8`, `r9`, the rest on the
  stack above 32 bytes of shadow space, `rsp` 16-byte aligned. An `extern`
  declaration's result is extended by its type; `__wincall` returns all of
  `rax`, so std reads 32-bit Win32 results through `__u32` / `__i32`.
- The import table lists kernel32 (the shim's functions first), then every
  dll the program's C functions come from. A program that uses the UCRT ends
  through its `exit`, which flushes C's output; `print` then writes through C's
  `stdout` (binary mode, so `\n` stays `\n`) and the two keep their order.
- **Startup:** the loader passes no `argc` / `argv`. The entry code first
  calls std's `__args_init`, which converts `GetCommandLineW` to UTF-8 and
  splits it by the Microsoft C runtime's rules, then runs global init and
  calls `main(argc, argv)`.
- **Stack:** 8 MiB reserved, as on Linux. Windows commits stack memory one
  guard page at a time, so a function whose frame is a page (4 KiB) or more
  moves `rsp` down a page at a time and touches each one (like MSVC's
  `__chkstk`) before using it.
- **Threads:** `spawn` uses `CreateThread` (1 MiB reserved). Windows calls a
  thread's start routine with its own convention, so the compiler emits an
  entry trampoline (`__thread_entry()`) that saves what the Windows ABI
  requires kept, calls the function value with ours, and returns 0. Mutexes
  sleep with `WaitOnAddress` / `WakeByAddressSingle` where Linux uses the
  futex. `__clone` itself is Linux-only (it returns -1 on Windows).
- **Sockets:** lib/net.cp uses winsock (`ws2_32`, started on the first
  socket). A Windows socket is not a file handle, so net.cp keeps the set of
  live sockets and installs std's `__win_socket_hook`, through which `read`,
  `write` and `close` reach `recv`, `send` and `closesocket` for them; code
  uses a socket exactly as on Linux. A program without sockets never loads
  ws2_32. `tcp_listen` sets `SO_EXCLUSIVEADDRUSE` there: Windows'
  `SO_REUSEADDR` would let another socket take the port, and rebinding past
  TIME_WAIT (what Linux's gives) is already the default.
- **Crash traces:** `__runtime_init` installs a vectored exception handler
  (`AddVectoredExceptionHandler`). Windows calls it before any frame-based
  unwinding (our code has no `.pdata`), so it is reached however broken the
  stack is. It sees every exception in the process, so std's
  `__on_win_exception` reports only fatal ones (access violation, stack
  overflow, integer divide / overflow, in-page error) raised **in our code**,
  checked against the function table; anything else, such as an exception a
  dll raises and handles itself, is passed on. The trace and exit code
  (`128 + signal`) are the same as on Linux. The handler runs on the
  faulting thread's stack: `SetThreadStackGuarantee` keeps 64 KiB of it for
  that on every thread, so a stack overflow, in `main` or a spawned thread,
  still gets its trace.

## 12. The IR (frontend ↔ backend contract)

The IR is a stack machine with **one 64-bit word per stack value**:
- primitives are the value itself;
- structs and arrays are represented by their address.

In `-O0` the IR stack is the hardware stack. The optimized backend keeps
values in registers (section 15). Either way, the effects below are the
contract.

Notation: `[a, b]` means `b` is on top of the stack.

| op | operands | stack effect | semantics |
|---|---|---|---|
| `NOP` | a | – | nothing. `code[0]` is always a NOP whose `a` = frame size; codegen reads `fn->frame_size` instead. |
| `PUSH_INT` | a = imm64 | → v | also floats (raw bits) |
| `PUSH_STR` | a = data offset | → addr | absolute address of a string in the data segment |
| `PUSH_FUNC` | a = function index | → addr | the function's record (its code address - 8, see 11.3) |
| `LOCAL_ADDR` | a = rbp offset | → rbp+a | params > 0, locals < 0 |
| `GLOBAL_ADDR` | a = bss offset | → addr | |
| `LOAD` | a = 1, 2, 4 or 8; b = `LD_*` flags | addr → v | zero extends, or sign extends with `LD_SIGNED`. `LD_FLOAT`: the value is a double (a hint: load into an xmm register). `LD_F32` (a = 4): memory holds a float32, widened to a double |
| `STORE` | a = 1, 2, 4 or 8; b = `LD_F32` or 0 | [v, addr] → v | writes the low `a` bytes (`LD_F32`: the double rounded to a float32); **pushes back the full `v`** |
| `COPY` | a = bytes | [src, dst] → dst | front to back; `a` may be 0. Partial overlap unspecified (6.7) |
| `ZERO` | a = bytes | addr → addr | zero `a` bytes |
| `POP` | | v → | |
| `DUP` | | v → v v | |
| `ADD SUB MUL AND OR XOR` | | [a, b] → a op b | 64-bit, wrapping |
| `DIV MOD` | | [a, b] → | signed (`idiv`); traps on /0 and `INT_MIN/-1` |
| `UDIV UMOD` | | [a, b] → | unsigned; traps on /0 |
| `SHL SHR SAR` | | [a, b] → | count = `b & 63` |
| `NEG BNOT` | | a → | two's-complement negation / bitwise not |
| `LNOT` | | a → (a == 0) | |
| `EQ NE LT LE GT GE` | | [a, b] → 0/1 | signed |
| `ULT ULE UGT UGE` | | [a, b] → 0/1 | unsigned |
| `FADD FSUB FMUL FDIV` | | [a, b] → | doubles as bits |
| `FNEG` | | a → a ^ (1<<63) | sign flip, not `0 - a` |
| `FEQ FNE` | | [a, b] → 0/1 | unordered: FEQ false, FNE true |
| `FLT FLE FGT FGE` | | [a, b] → 0/1 | false if unordered |
| `I2F` | | i → f | signed |
| `U2F` | | u → f | correct for u ≥ 2^63 |
| `F2I` | | f → i | truncates; NaN or out of range → INT_MIN |
| `SEXT` | a = 8, 16, 32 | v → v | sign extend the low `a` bits (int8 / int16 / int32) |
| `F32` | | f → f | round a double to float32 precision (`cvtsd2ss` + `cvtss2sd`) |
| `LABEL` | a = id | – | while generating and inlining, label ids are unique across the program; `renumber_labels` (before the optimizer passes and the backend) then gives each function dense ids `0 .. label_count-1` |
| `JMP` | a = label | – | |
| `JZ JNZ` | a = label | v → | tests all 64 bits |
| `JTABLE` | a = n | k → | jumps to the label of the k-th of the `n` `CASE` entries right after it (0 ≤ k < n: the frontend checks first); the path ends here |
| `CASE` | a = label | – | a jump table entry: data, not an instruction; a table and its entries are kept or removed together |
| `CALL` | a = func index, b = arg words | [args...] → rax | callee follows 11.1; the caller removes `b` words |
| `CALL_PTR` | b = arg words | [args..., fn] → rax | `fn` is a record: calls its first word, with the record in `r11` |
| `RET` | | v → | `rax = v`; epilogue |
| `RET_VOID` | | – | `rax = 0`; epilogue |
| `SYSCALL` | a = count incl. number | [n, a1..] → result | Linux register order: rax, rdi, rsi, rdx, r10, r8, r9 |
| `CLONE` | | [flags, stack, ctid, fn, arg] → tid | see 11.5 |
| `XCHG` | | [addr, v] → old | locked 64-bit swap |
| `CALL_C` | a = words popped, b = signature + import | [[result addr], args..., [fn]] → rax | a C call (11.1): `b & 0xffffffff` indexes `ir->c_sigs`, `b >> 32` is the import (1 based) or 0 for a pointer on top. A struct argument's word is its address; a struct result's address is below the arguments and comes back |
| `PUSH_RT` | a = 0..6 | → addr or 0 | function table / crash trampoline / sigreturn trampoline / this closure's record (`r11` on entry: only as a lambda's first instruction) / C import `b`'s address (0 when a weak import is unbound) / windows thread entry / C entry `b` (a callback) |
| `INLINE_BEGIN` / `INLINE_END` | a = function index | – | brackets an inlined body (only after inlining). No code. The backend records the range for 11.4 |
| `FSQRT` | | f → sqrt(f) | `sqrtsd`: correctly rounded; NaN below zero |
| `MEMCOPY` | | [dst, src, n] → dst | copy `n` bytes front to back (`rep movsb`); partial overlap as in 6.7 |
| `MEMFILL` | | [dst, byte, n] → dst | set `n` bytes to the low byte of `byte` (`rep stosb`) |
| `SIMD` | a = `SV_*` op, b = `SL_*` lane kind \| extra << 8 | [dst, x, y] → dst | 16 byte vectors at those addresses: dst = x op y (`movups` in, one or a few SSE instructions, `movups` out). `y` is ignored by the unary ops and is the 8 byte count for shifts; `SELECT` reads its mask from `dst`; `MASK` writes an 8 byte int. Reads `x` and `y` before writing `dst`. src/simd.hpp, src/simd_x64.hpp |

`int clamp0(int x) => x < 0 ? 0 : x`, as `--emit-ir -O0` prints it:

```
fn clamp0  (frame 0, arg words 1)
    nop
    local_addr   16          ; x: the only argument word, at [rbp+16]
    load         8
    push_int     0
    lt
    jz           L0          ; the condition is a branch, not a 0/1 value
    push_int     0
    jmp          L1
  L0:
    local_addr   16
    load         8
  L1:                        ; one value on the stack along both paths
    ret
    push_int     0           ; the end (unreachable: an error if it weren't, 7)
    ret
```

### Facts about the IR the frontend produces

- **The stack can be non-empty across a call.** Arguments are the stack slots
  themselves, and computing a later argument may itself contain calls. Defer
  bodies can run while a return value is pending on the stack.
- The stack depth at each label is the same along every incoming edge. For
  example, at the join after `&&`, `||` and `?:`, every path has pushed
  exactly one value.
- `infer_type` learns an expression's type by generating it into a fragment
  of its own, which the real generation then splices in (same scope, no
  name declared in between). So each expression is generated once, not once
  per enclosing expression that asks for its type. When the context did
  change (a `let`'s initializer, after its name is declared), the expression
  is generated again, and the first attempt's frame temporaries stay unused.
  Inference also instantiates functions and interns strings. Frames can
  contain unused slots; don't assume every slot is referenced.
- Temporaries (`alloc_temp`) are never reused within a function.
- Every frame slot is recorded in `ir_func_t::slots` (offset, size, and a
  mask of which 8-byte words hold floats). Every negative `LOCAL_ADDR` lands
  inside exactly one slot. Slots are listed in allocation order, with
  strictly decreasing offsets.
- `ir_func_t::param_float` says which parameter words are floats.
- A slot's first store is its initialization, which comes before every use:
  a declaration, or the argument stores at the top of an inlined body.
  `forward` (section 15) relies on this.
- Function index order is the order instances were *created* (on demand,
  starting from `__global_init` and `main`), not source order.

## 13. Quirks

Current behavior. Keep it unless you change it on purpose.

- **Q1** — Char literals are `int`: `let c = 'a'; println(c)` prints `97`.
  Assigning one to a `char` variable converts as usual.
- **Q2** — `(bool)` of a float doesn't normalize. `(bool)2.5` gives `F2I` = 2,
  and is stored as the byte 2. It is still truthy, but `== true` compares 2
  with 1. Integer-to-bool casts *do* normalize.
- **Q3** — `IR_STORE` pushes back the value before truncation. The frontend
  always converts first (`& 0xff` for `char`, `!= 0` for `bool`), so this is
  only visible to someone writing new IR.
- **Q6** — Arithmetic on two `char`s is done in `int`. The result is `int`
  until it is stored back.
- **Q7** — Pointer comparisons and `ptr - ptr` mix kinds: comparisons are
  unsigned, the division in `ptr - ptr` is signed.

```c
let c = 'a'
println(c)                  // 97 (Q1)
char d = 'a'
println(d)                  // a

let b = (bool)2.5         // Q2: stored as the byte 2
if (b) println("truthy")    // printed
println(b == true)          // false: 2 != 1

char x = 200, y = 100
let z = x + y             // Q6: int 300, not a wrapped char
```

## 14. Invariants checklist for optimizer and backend work

Before merging a backend or optimizer change, confirm that it:

1. Keeps the evaluation order of 6.2 for anything with side effects: calls,
   stores, `syscall`, volatile-looking memory such as futex words, and
   loads that could trap.
2. Keeps traps: integer `/` and `%` by a value that is not a provably
   non-zero constant must still trap. Don't fold `x/0` away, and don't
   reorder trapping operations past side effects.
3. Keeps wrapping, shift-count masking, signed/unsigned choice, NaN rules and
   `F2I` saturation behavior (sections 6.3, 6.4, 5.2).
4. Keeps zero initialization at each declaration execution (9.1), and the
   zero-then-fill order of initializer lists (9.2).
5. Keeps the ABI in section 11 at every call, return, indirect call,
   trampoline and thread entry. In particular:
   - the rbp frame chain;
   - left-to-right pushed arguments with the caller cleaning up;
   - sret as the last argument;
   - exactly the preserved registers of 11.1;
   - functions emitted contiguously in index order (the function table),
     with inlined ranges recorded.
6. Treats `XCHG`, `SYSCALL`, `CLONE` and `CALL_C` as full memory barriers:
   no loads or stores move across them, and no memory is cached in registers
   across them.
7. Assumes nothing about memory reached through a pointer after any store or
   call. Pointers can alias anything (`T*` → `U*` casts are free).
8. Passes `sh tests/run_tests.sh`. The suite builds every example and every
   program in `tests/programs/` (programs that pin down semantics, with
   expected output from `-O0`) in **both** builds and diffs them. Also check
   `--target windows` where applicable, and add a test to `tests/programs/`
   for any section of this document the change touches.
9. Doesn't regress `sh bench/run.sh`, which checks every benchmark's output
   against gcc's and prints the timings.

## 15. The optimizer

The default build runs these stages; `-O0` skips all of them (it still
runs `renumber_labels`, which changes no behavior).

Two things happen earlier, in the frontend, for both builds: conditions of
`if`, `while`, `for` and `?:` are generated as jumps (`a && b` jumps out as
soon as `a` is false, instead of computing 0 or 1 and testing that), and
type inference reuses the code it generated (section 12), so compile time
grows linearly with the size of an expression.

1. **Inlining** (`src/inline.hpp`):
   - Functions are handled callees first. Once a function's own calls are
     inlined it gets every IR pass of step 3 (except `evaluate`) right away,
     so what its callers measure and paste is the cleaned-up body: a
     by-value struct argument's copies are gone, constants are folded.
   - A callee of up to 64 instructions is inlined; 128 when the call is
     inside a loop of the caller. Addresses, constants and pops, the
     operands of the stack IR, don't count.
   - A function that returns from the middle of an expression (`f(x)? + 1`
     passing an error up: more than the return value is on the stack) is
     never inlined.
   - Mutual recursion is never inlined. A small function that calls itself
     (up to 40 instructions) gets its own body in place of those calls,
     twice over, while the result stays under 420 instructions. `fib` then
     holds three levels of the recursion and makes a real call for every
     seventh `fib` it computes; the calls that remain are still calls to the
     function, so any depth works as before.

     ```c
     int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)
     // fib(38): 0.19 s before, 0.09 s with the body unrolled into itself
     ```
   - Arguments go to fresh slots. `ret` becomes a jump to the end, with the
     value left on the stack, so the stack depth after the body equals the
     depth after a call.
   - `INLINE_BEGIN`/`INLINE_END` keep crash traces exact (11.4).
2. **Label renumbering** (`renumber_labels` in `src/ir_util.hpp`): each
   function gets dense label ids, so every per function table below is sized
   by the function, not by the program (compile time stays linear in the
   number of functions).
3. **IR passes** (`src/optimize.hpp`):
   - `cleanup`: unreachable code, jumps to the next instruction, unused
     labels, and values pushed only to be popped.
   - `fold`: constant folding. An operation on constants becomes its
     result, bit for bit what the machine computes (integers wrap, shift
     counts are masked to 6 bits, an out of range float to int conversion
     gives `INT64_MIN`). Division by zero, `INT64_MIN / -1` and float
     results that are NaN stay at run time. `x + 0`, `x * 1`, `x / 1` and
     shifts by 0 disappear. A branch on a constant becomes a jump, or
     nothing, and `cleanup` then removes the dead side.
   - `forward`: a slot stored exactly once, with a constant or a frame
     address, is replaced by that value. This relies on the
     initialization-first fact in 12. A 1-byte load (a `bool` or `char`
     parameter) gets the low byte.
   - `scalar copies` (`forward_copies`): a slot stored exactly once, with
     the value just loaded from another local, reads that local instead and
     loses its store. An inlined call's scalar arguments are exactly this.
     Both must only ever be loaded and stored directly. It applies when the
     source is itself written once (or is a parameter never written), or
     when every read of the copy sits in the straight-line code after the
     store, before the next label and the next store to the source.

     ```c
     uint rotr(uint x, uint n) => ((x >> n) | (x << (32u - n))) & 0xffffffffu
     s1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u)   // reads e's register six times:
     e = d + t1                                       // no copies of e into argument slots
     ```
   - `propagate`: flow-sensitive constant propagation over locals whose
     address is never taken. What each local holds is followed along every
     path; paths merging with different values, or a loop changing it, make
     it unknown. A branch on a known value only follows the side that runs.
     A read of a local that holds one constant on every path becomes that
     constant: `int x = 3; x = x * 4` reads as 12 afterwards.
   - `evaluate`: a call whose arguments are all constants runs at compile
     time, in an interpreter of the IR, and becomes its result. Memory is the
     interpreted frames only. Globals, strings, syscalls and calls through
     pointers give up, and so does a run past its step budget (2M steps per
     call, 50M per program); results are memoized.

     ```c
     int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)
     println(fib(20))     // compiles to println(6765)
     println(fib(38))     // too long: runs at run time
     ```
   - `fold`, `forward`, `propagate` and `evaluate` run in a loop until none
     changes anything.
     So constants flow through chains of variables and into the parameters
     of inlined calls, and the branches they decide are removed:

     ```c
     int pick(bool fast, int a, int b) { if (fast) return a; return b }
     define DEBUG 0

     int main() {
         int x = 10 + 20 * 3                    // 70
         if (DEBUG) { println("debug on") }       // removed entirely
         return pick(x > 50, x / 7, x * 1000) + 1
     }
     // main compiles to:  mov eax, 11; ret
     ```

     `-O0` folds nothing. Constant `const` globals are folded by the
     frontend in every build (section 4).
   - `fold`: `local_addr x; push k; add` becomes `local_addr x+k` when it
     stays inside x's slot.
   - `copies`: a struct temporary that is a copy of another non-escaping
     slot for its whole (straight-line) life reads that slot instead. Its
     life ends at its last read, including reads through the copy's result.
   - `dead zeroing`: a zeroing that is fully overwritten before any read is
     removed.
   - `reuse`: a pure expression (constants, addresses, loads, arithmetic)
     that reads memory through a pointer or a global, or divides, is
     computed once when it repeats: again later in the same block with no
     store through a pointer or call in between (common subexpression), or
     inside a loop that can't change it (hoisted before the loop). A hoisted
     expression must not crash where the loop wouldn't have run: a pointer
     load is hoisted only when its base was dereferenced on the way in (the
     start of the condition, or the code just before the loop).

     ```c
     for (int i = 0; i < v->len; i++)   // v->len and v->data: loaded once, before the loop
         s += v->data[i]
     ```
   - `dead stores`: a slot that is only ever written (stored to, zeroed,
     copied into) and never read or addressed otherwise loses its writes.
     The values are still computed, for their side effects. Inlining leaves
     these for parameters the body never reads.
   - `frame`: slots nothing refers to any more are dropped and the IR frame
     size shrinks to match (what `--emit-ir` shows; the backend lays the
     frame out again from the slots still in use).
4. **Code generation** (`src/codegen_opt.hpp`):
   - The IR stack is simulated at compile time. Constants fold (never a
     trapping division) and address arithmetic folds into
     `[base + index*scale + disp]` operands.
   - Compares fuse with jumps.
   - Division and remainder by a constant never use `div` / `idiv`: powers
     of two become shifts and masks, any other divisor a multiply by a
     "magic" fixed-point reciprocal (Hacker's Delight 10-1 / 10-9) plus
     shifts. Exact for every dividend, signed and unsigned:

     ```
     x / 10   ->   mov rax, 0x6666666666666667
                   imul rcx              ; rdx = high half of rax * x
                   sar rdx, 2
                   mov rax, rdx
                   shr rax, 63           ; + 1 when negative: round toward zero
                   add rdx, rax
     ```
   - Floats live in xmm registers, with constants in a rip-relative pool.
   - Labels and jumps meet in one canonical state: everything spilled except
     the top value, in `rax`.
   - Calls spill everything, which is exactly the pushed-argument
     convention.
   - **Frame planning:**
     - 8-byte slots and parameters whose address never escapes, and struct
       slots split into 8-byte fields (scalar replacement), get registers;
       the hottest first, weighted by loop depth.
     - Values whose live ranges don't overlap share a register. A range is
       extended over any loop it partly covers.
     - Integers go to `r10` and `r9` when no call happens while they live
       (nothing to save or restore; `r9` only in functions with fewer than
       six argument words, since it carries the sixth), otherwise to `rbx`,
       `r12`–`r15`. Floats go to `xmm4`–`xmm7` when no call happens while
       they live, otherwise to `xmm8`–`xmm15`. Expression temporaries use
       `rax rcx rdx rsi rdi r8`.
     - **Vector locals** (16-byte slots, `ir_vector_slots`) whose every use
       of the address is a whole operand of `SIMD`, `COPY 16` or `ZERO 16`
       get one xmm register (`xmm4`–`xmm15`). Their addresses must be used up
       before any label or jump, and no call may happen while they live:
       preserved registers are saved as 8 bytes. An address may wait on the
       stack for a later `SIMD`, so the range runs to its last consumer. On the
       simulated stack it is a `V_PLOCAL` that takes no machine stack when
       spilled, and `gen_simd` reads and writes the register in place
       (`mem_t` with scale 0).
   - `x & 0xffffffff` is `mov r32, r32`. `global[i]` keeps the index in the
     address: `mov rcx, &global` then `[rcx + i*8]`.
   - `math.sqrt` (`fsqrt 1` in the IR: 0 for x <= 0) is branch free:
     `sqrt(max(0, x))` with `maxsd`, then the sign bit cleared so `-0`
     gives `+0`. A NaN stays a NaN. Values waiting on the stack around a
     call to it stay in their registers.
   - Rare operations (syscalls, `clone`, C calls, big copies) spill
     everything and reuse the `-O0` code.
   - Direct calls to functions taking register arguments (11.1) move the
     arguments into place as one parallel move, with a cycle broken through
     `r11`.
   - **Tail calls:** such a call followed only by `ret` becomes the epilogue
     and a `jmp`, so tail recursion (direct or mutual) runs in constant stack
     space. It is skipped when the function lets a local's address escape (a
     pointer into the frame being torn down), and in `-O0`. A tail-called
     function's caller is missing from crash traces.

     ```c
     int sum_to(int n, int acc)
     {
         if (n == 0) return acc
         return sum_to(n - 1, acc + n)   // a jump: sum_to(10000000, 0) needs no stack
     }
     ```

What it produces: `int fib(int n) => n < 2 ? n : fib(n - 1) + fib(n - 2)`
becomes

```
push rbp; mov rbp, rsp; push rbx    ; n lives in rbx across the calls
mov rbx, rdi                        ; register argument
cmp rbx, 2
jge L_rec
mov rax, rbx
jmp L_ret
L_rec:
lea rdi, [rbx-1]                    ; n - 1 straight into the argument register
call fib
push rax                            ; the left result waits on the stack
lea rdi, [rbx-2]
call fib
pop rcx
lea rax, [rcx+rax]
L_ret:
lea rsp, [rbp-8]; pop rbx; pop rbp; ret
```
