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

Contents

1. Source text and lexing
2. Preprocessing
3. Program structure
4. Types and memory representation
5. Conversions
6. Expressions
7. Statements
8. Functions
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
default sizeof true false null template operator fn include define defer enum
int uint float char bool void`.
`in` is *not* a keyword. It is only recognized inside `for (x in ...)`.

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

**Escapes** in `"..."`, `f"..."` and `'...'`: `\n \t \r \0 \\ \' \" \{ \xHH`.
An unknown escape is an error.

**Strings:**
- `"..."` is null terminated and stored in the data segment. It may contain
  `\0`.
- A newline inside `"..."` is an error.
- `"""..."""` is a raw multiline string with no escape processing.

**f-strings:** `f"text {expr} more {expr:spec}"`. The hole text is parsed as
an expression *after* preprocessing, so macros don't expand inside holes. A
`:` inside a hole starts a format spec, so a ternary in a hole needs parens.

**Newline tracking:** every token records whether a newline came before it.
The statement and expression rules in 3.2 depend on this.

## 2. Preprocessing

Preprocessing works on tokens, before parsing.

- `include "name"` splices the tokens of `name.cp` (or of `name` if it already
  ends in `.cp`) in place. Each file is included at most once. The search path
  is the including file's directory, then `--lib` (default `lib/`).
- `lib/std.cp` is spliced in **before** the user file unless `--no-std` is
  given. So std's globals come before user globals in source order (this
  matters for 9.3).
- `define NAME tokens...` is an object-like macro. The body runs to the end of
  the line. Every later `NAME` token is replaced. There are no function-like
  macros.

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

### 3.2 Statement termination (optional semicolons)

A statement ends at `;`, at a newline, at `}`, or at end of file. Several `;`
in a row are allowed.

Inside `(...)`, `[...]` and `{...}` initializer lists, newlines are ignored.

Outside brackets:
- **A binary operator at the start of a line ends the previous expression.**
  The line `+ x` starts a new statement.
- `(` (call), `[` (index) and postfix `++`/`--` must be on the same line as
  the expression they apply to. On a new line they start a new statement.
- `.` and `->` member access **may** continue on the next line.
- `return` followed by a newline is `return` with no value.

## 4. Types and memory representation

| type | size | align | representation |
|---|---|---|---|
| `void` | 0 | – | no value |
| `bool` | 1 | 1 | byte, normally 0 or 1 (see Q2) |
| `char` | 1 | 1 | **unsigned** byte |
| `int` | 8 | 8 | 64-bit two's complement |
| `uint` | 8 | 8 | 64-bit unsigned |
| `float` | 8 | 8 | IEEE-754 double |
| `T*` | 8 | 8 | address |
| `T&` | 8 | 8 | address, automatically dereferenced; only for parameters and for-in variables |
| `T[n]` | n·size(T) | align(T) | contiguous elements |
| `fn(A, B) -> R` | 8 | 8 | code address |
| `struct` | see below | max field align | C-like layout |
| tuple `(A, B)` | as struct | | anonymous struct with fields `_0`, `_1`, ... |
| enum name | 8 | 8 | alias for `int` |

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

## 5. Conversions

### 5.1 Implicit conversions

Implicit conversions apply in assignment, initialization, `return` and
argument passing. Allowed:

| from → to | what it does |
|---|---|
| same type | nothing |
| any integer kind (`int uint char bool`) → another integer kind | see below |
| integer kind → `float` | `I2F`, or `U2F` from `uint` |
| `T[n]` → `T*` or `void*` | array decays to the address of its first element |
| `void*` ↔ any `T*` | nothing (bits unchanged) |
| `T*` → `U*` | nothing (allowed, C-style laxness) |
| function value → `void*` | nothing |

Integer-to-integer conversions:
- to `char`: masks with `& 0xff`;
- to `bool`: becomes `!= 0`, so 0 or 1;
- `int` ↔ `uint`: bits unchanged.

`float` → integer is **not** implicit. You need a cast.

Overload resolution ranks implicit conversions by cost (see 8.2).

### 5.2 Casts `(T)expr`

| cast | what it does |
|---|---|
| integer kind → `float` | `I2F` (`U2F` from `uint`) |
| `float` → integer kind | `F2I`: truncates toward zero; to `char`, the result is then masked with `& 0xff`. **No normalization for `bool`** (Q2). |
| any → `char` | `& 0xff` |
| any non-float → `bool` | `!= 0` |
| among `int`, `uint`, pointers, function types | nothing (bits unchanged) |
| to or from a struct | error |

`F2I` of NaN or of an out-of-range value gives `0x8000000000000000`
(x86 `cvttsd2si` behavior).

## 6. Expressions

### 6.1 Precedence (highest first)

| level | operators | associativity |
|---|---|---|
| postfix | `f()` `a[i]` `.` `->` `x++` `x--` | left |
| unary | `-` `+` `!` `~` `*` `&` `++x` `--x` `(T)cast` | right |
| multiplicative | `*` `/` `%` | left |
| additive | `+` `-` | left |
| shift | `<<` `>>` | left |
| relational | `<` `<=` `>` `>=` | left |
| equality | `==` `!=` | left |
| bit and / xor / or | `&`, then `^`, then `\|` | left |
| logical | `&&`, then `\|\|` | left |
| ternary | `c ? a : b` | right |
| assignment | `= += -= *= /= %= &= \|= ^= <<= >>=` | right |

Unary `+` does nothing. `(name)` is a parenthesized expression. `(name*)`,
`(int)`, `(fn(...) -> R)` are casts. `(a, b)` is a tuple literal.

### 6.2 Evaluation order

Evaluation order is fixed. Optimizers must keep it whenever a side effect
could be observed.

| construct | order |
|---|---|
| binary operator `a op b` | `a`, then `b` |
| `a = b` (scalar or struct) | **`b` first, then the address of `a`** (verified: `a[bump()] = bump()` writes the first `bump()` result into slot 2) |
| `a op= b` | address of `a` (once), load `a`, then `b` |
| `x++`, `++x` | address once; load; add; store |
| function call `f(x, y)` | arguments left to right, then default arguments left to right, then the call |
| UFCS `o.f(x)` | `o` (its address) is argument 0, so it is evaluated first |
| call through a value `fp(x)` / `s.field(x)` | arguments left to right, **then** the callee expression |
| `__ccall(fn, a, b)` | `a`, `b`, then `fn` |
| `syscall(n, a, b)` | `n`, `a`, `b` |
| `&&`, `\|\|` | short circuit: the right side runs only if needed |
| `c ? a : b` | `c`, then exactly one of `a` or `b` |
| tuple literal / `return a, b` | elements left to right |
| f-string | holes left to right; the literal pieces have no effects |
| switch | scrutinee once; then case labels **at runtime, in order**, until one matches |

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

### 6.4 Comparisons and truth

- All comparison operators give a `bool` with value 0 or 1.
- Integers compare signed, except: if the common type is `uint` **or a
  pointer**, they compare unsigned. So `-1 > 0u` is `true`.
- Floats: `==` is false on NaN, `!=` is true on NaN, and `< <= > >=` are false
  if either side is NaN.
- **Truth test** (in `if`, `while`, `for`, `?:`, `!`, `&&`, `||`): a float is
  true iff `!= 0.0` (so NaN is true). Everything else is true iff any of its
  64 bits is non-zero.
- `!x` gives 0 or 1. `a && b` and `a || b` give 0 or 1, never the operand's
  value.

### 6.5 Ternary

The type is the common type of the two branches:
- the same type if both branches match;
- `float` if either branch is a float and both are numeric;
- the integer common type (6.3) if both are integers;
- the non-`void*` pointer type if both are pointers;
- otherwise an error.

Each branch is converted to that type.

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
  - struct target: error.

### 6.8 Operator overloading

- For `a op b`, where `op` is any binary operator except `&&` and `||`: if
  **either** operand is a struct, the expression becomes a call to
  `operator<op>(a, b)`, resolved like any overloaded call.
- If there is no such function, it's an error. Nothing falls back to bytewise
  comparison.
- Compound assignment on structs is not rewritten (it is an error).
- Unary operators are not overloadable.

### 6.9 f-strings

An f-string evaluates its holes left to right and yields a **fresh string**,
allocated with `alloc`, which the caller may `free`.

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

### 6.10 `sizeof(T)`

`sizeof(T)` is a compile-time `int` constant equal to the size in section 4.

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

**`for (i in a..b)`:**
- `i` is a fresh `int`, initialized to `a`;
- `b` is evaluated **once**, before the first iteration;
- the loop runs while `i < b`, and `i += 1` after each iteration (also on
  `continue`);
- assigning to `i` in the body affects the iteration.

**`for (x in arr)`:**
- `arr` must be a fixed-size array; its address is evaluated once;
- `x` is a **reference** to `arr[k]` for k = 0..n-1;
- n is the compile-time length.

**`switch (e)`:**
- `e` must be an integer kind or a pointer. A `char*` scrutinee compares with
  `str_eq` (by content).
- Case labels are arbitrary expressions, evaluated in order at runtime (6.2).
  The first match wins. If none match, control goes to `default` (wherever it
  is written), or past the switch.
- Bodies fall through as in C; `break` leaves the switch.
- Case bodies do **not** open their own scope.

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
- Falling off the end of a non-`void` function returns 0 (Q4).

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
- Inside a defer body these are errors: `defer`, `return`, and
  `break`/`continue` that would leave the defer body.

## 8. Functions

### 8.1 Declarations

- `R name(T a, U b = default) { ... }` or `R name(T a) => expr`.
- `R1, R2 name(...)` returns a tuple `(R1, R2)`.
- Default values must be trailing. They are evaluated **at each call site,
  in the caller**, every time the call runs. A reference parameter cannot have
  a default.
- Array parameters decay to pointers.
- Parameter passing:
  - scalars by value;
  - `T&` passes the address; the argument must be an lvalue, unless it is a
    struct;
  - **struct by value**: the caller copies the argument into a fresh
    temporary and passes that temporary's address. The callee may modify its
    copy freely.
- Everything is hoisted. Mutual recursion just works.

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

### 8.3 UFCS ("methods")

- `v.f(a)` becomes `f(&v, a)` if `v` is a struct value, or `f(v, a)` if `v` is
  a pointer.
- `p->f(a)` becomes `f(p, a)`.
- The object argument can bind to a `T&`, `T*` or `T` (copied) parameter.
- If the struct has a **field** `f` of function type, `v.f(a)` calls the field
  instead.

### 8.4 Templates

- `template<T, ...>` on a function: template parameters are inferred from the
  arguments by structural unification (`T`, `T*`, `T[n]`, `fn(T)->U`,
  `vec_t<T>`). All parameters must be bound by the arguments.
- There is one instance per distinct binding. Instances are generated on
  demand and type-checked at instantiation.
- You can't take the address of a template.

### 8.5 Function values and lambdas

- A bare non-template function name used as a value is its code address, of
  type `fn(params) -> R`. If the function is overloaded, the first
  declaration with that name is used.
- `(T a, U b) => expr` and `(T a) { ... }` are lambdas. They are hoisted to
  top-level functions named `__lambda_N` and **capture nothing**.
- A lambda's return type is inferred from its first `return`. Lambdas cannot
  return structs.
- Calling through a function value uses the same internal calling convention
  as a direct call (section 11).

### 8.6 Builtins (handled by the compiler, not std)

| builtin | meaning |
|---|---|
| `syscall(n, a1..a6)` | raw Linux syscall; returns `int` (negative errno on failure). Arguments must be integers or pointers. On Windows, it goes through the shim (11.6). |
| `__clone(flags, stack_top, ctid, fn, arg)` | create a kernel thread; returns the child tid, or -1 on Windows. The child runs `fn(arg)` and then `exit` (thread only). |
| `__atomic_xchg(ptr, v)` | atomically sets `*ptr = v` (64-bit) and returns the old value. |
| `__ccall(fn, a1..a6)` | call C code with the System V ABI; integer and pointer arguments only; returns `int` (rax). |
| `__func_table()` | address of the embedded function table (11.4), or 0 if absent. |
| `__crash_entry()`, `__sigreturn_entry()` | addresses of the signal trampolines, or 0 if absent. |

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
  a 64 KiB-aligned base, and `free` unmaps them. (On Windows the unmap is a
  no-op: the shim has no `munmap`.)
- **Threads:** the heap is thread-safe. `spawn` sets std's `__threaded`, and
  from then on `alloc` and `free` take a spin lock. Single-threaded programs
  never touch the lock.
- **Every std function that returns a string returns a fresh block** the
  caller may free: `to_str`, `format`, `hex`, `concat`, `substr`,
  `read_file`, f-strings. That includes `to_str(char *)`, which returns a
  copy, and `to_str(bool)`.
- `print` and `eprint` build the whole line, newline included, and write it
  with **one** `write` call. They allocate nothing unless a line exceeds 80
  bytes.

## 10. Program startup and exit

The entry point is the compiler-generated `_start` (Linux):

1. Store `argc` and `argv` into std's `__argc` / `__argv` globals, if present.
2. Push `argc`, then `argv`, so `main(int argc, char ** argv)` works if
   declared that way.
3. Call `__global_init`.
4. Call std's `__runtime_init` if present. It installs SIGSEGV, SIGFPE and
   SIGBUS handlers.
5. Call `main`.
6. `exit_group(rax)`: main's return value is the exit code. A `void main`
   exits with 0.

`exit(code)` in std is `exit_group`, so it ends every thread.

**Crash output** (std's `__on_crash`): prints
`== <description> ==`, then `  at <fn>`, then one `  by <fn>` per frame
(at most 64), then exits with 128 + signal number. Inlined calls are frames
too. Each one prints as if it hadn't been inlined, so the output is the same
in both builds (see 11.4).

**`--safe` failures** call `__panic("<what> at file:line")`, which prints
`panic: ...` and exits with 134.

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
- Struct by value: the caller passes the address of a caller-made copy (8.1).
- **Preserved across calls** (callee-saved): `rbp`, `rsp`, `rbx`, `r12`–`r15`
  and `xmm8`–`xmm15` (the low 64 bits; only scalar doubles live there). Every
  other register may be clobbered, including `xmm0`–`xmm7`.
  - The optimized build keeps register locals in the preserved registers.
    `-O0` code never touches them, so it preserves them trivially.
  - C code (System V) preserves `rbx`, `r12`–`r15` but no xmm register, so
    a function containing `__ccall` saves and restores `xmm8`–`xmm15` around
    each one.
  - The Windows API preserves all of them.
- The stack is **not** kept 16-byte aligned internally. Only `__ccall` and the
  Windows shim realign.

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

A function value is the absolute address of the function's first byte. An
indirect call uses exactly the convention in 11.1.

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
  `SA_RESTORER`.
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
  the stack itself.
- `__clone` returns -1, there are no crash traces (`IR_PUSH_RT` pushes 0),
  and `argc`/`argv` are not filled in.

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
| `PUSH_FUNC` | a = function index | → addr | code address |
| `LOCAL_ADDR` | a = rbp offset | → rbp+a | params > 0, locals < 0 |
| `GLOBAL_ADDR` | a = bss offset | → addr | |
| `LOAD` | a = 1 or 8, b = 1: float | addr → v | size 1 zero-extends. `b` is only a hint (load into an xmm register) |
| `STORE` | a = 1 or 8 | [v, addr] → v | writes the low `a` bytes; **pushes back the full untruncated `v`** |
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
| `LABEL` | a = id | – | label ids are **global across functions**, unique, not contiguous per function |
| `JMP` | a = label | – | |
| `JZ JNZ` | a = label | v → | tests all 64 bits |
| `CALL` | a = func index, b = arg words | [args...] → rax | callee follows 11.1; the caller removes `b` words |
| `CALL_PTR` | b = arg words | [args..., fn] → rax | |
| `RET` | | v → | `rax = v`; epilogue |
| `RET_VOID` | | – | `rax = 0`; epilogue |
| `SYSCALL` | a = count incl. number | [n, a1..] → result | Linux register order: rax, rdi, rsi, rdx, r10, r8, r9 |
| `CLONE` | | [flags, stack, ctid, fn, arg] → tid | see 11.5 |
| `XCHG` | | [addr, v] → old | locked 64-bit swap |
| `CALL_ABI` | a = arg count | [args..., fn] → rax | System V: rdi, rsi, rdx, rcx, r8, r9; 16-byte aligned |
| `PUSH_RT` | a = 0/1/2 | → addr or 0 | function table / crash trampoline / sigreturn trampoline |
| `INLINE_BEGIN` / `INLINE_END` | a = function index | – | brackets an inlined body (only after inlining). No code. The backend records the range for 11.4 |

### Facts about the IR the frontend produces

- **The stack can be non-empty across a call.** Arguments are the stack slots
  themselves, and computing a later argument may itself contain calls. Defer
  bodies can run while a return value is pending on the stack.
- The stack depth at each label is the same along every incoming edge. For
  example, at the join after `&&`, `||` and `?:`, every path has pushed
  exactly one value.
- `infer_type` builds expressions into a throwaway buffer. As side effects,
  it uses up label ids, frame temporaries and string-table entries, and it
  instantiates functions. So frames contain unused slots, and label ids have
  gaps. This is harmless, but don't assume dense numbering.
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

- **Q1** — Char literals are `int`: `let c = 'a'; print(c)` prints `97`.
  Assigning one to a `char` variable converts as usual.
- **Q2** — `(bool)` of a float doesn't normalize. `(bool)2.5` gives `F2I` = 2,
  and is stored as the byte 2. It is still truthy, but `== true` compares 2
  with 1. Integer-to-bool casts *do* normalize.
- **Q3** — `IR_STORE` pushes back the value before truncation. The frontend
  always converts first (`& 0xff` for `char`, `!= 0` for `bool`), so this is
  only visible to someone writing new IR.
- **Q4** — Falling off the end of a non-void function returns 0. For a
  struct-returning function this returns a **null** result address, and the
  caller then reads through it (a crash).
- **Q6** — Arithmetic on two `char`s is done in `int`. The result is `int`
  until it is stored back.
- **Q7** — Pointer comparisons and `ptr - ptr` mix kinds: comparisons are
  unsigned, the division in `ptr - ptr` is signed.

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
6. Treats `XCHG`, `SYSCALL`, `CLONE` and `CALL_ABI` as full memory barriers:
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

The default build runs these stages; `-O0` skips all of them.

1. **Inlining** (`src/inline.hpp`):
   - Callees of up to 64 IR instructions are inlined, callees first, so
     inlined bodies are themselves inlined.
   - Recursion is never inlined.
   - Arguments go to fresh slots. `ret` becomes a jump to the end, with the
     value left on the stack, so the stack depth after the body equals the
     depth after a call.
   - `INLINE_BEGIN`/`INLINE_END` keep crash traces exact (11.4).
2. **IR passes** (`src/optimize.hpp`):
   - `cleanup`: unreachable code, jumps to the next instruction, unused
     labels, and values pushed only to be popped.
   - `forward`: a slot stored exactly once, with a constant or a frame
     address, is replaced by that value. This relies on the
     initialization-first fact in 12.
   - `fold`: `local_addr x; push k; add` becomes `local_addr x+k` when it
     stays inside x's slot.
   - `copies`: a struct temporary that is a copy of another non-escaping
     slot for its whole (straight-line) life reads that slot instead. Its
     life ends at its last read, including reads through the copy's result.
   - `dead zeroing`: a zeroing that is fully overwritten before any read is
     removed.
3. **Code generation** (`src/codegen_opt.hpp`):
   - The IR stack is simulated at compile time. Constants fold (never a
     trapping division) and address arithmetic folds into
     `[base + index*scale + disp]` operands.
   - Compares fuse with jumps.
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
     - Integers go to `rbx`, `r12`–`r15`; floats to `xmm4`–`xmm7` when no
       call happens while they live, otherwise to `xmm8`–`xmm15`.
   - Rare operations (syscalls, `clone`, `__ccall`, big copies) spill
     everything and reuse the `-O0` code.
   - Direct calls to functions taking register arguments (11.1) move the
     arguments into place as one parallel move, with a cycle broken through
     `r11`.
