# Cherry

Cherry is a small compiled language and its build driver, curated by
William Galvin as a long-term passion project. The language is **Pit**;
the build system and CLI driver is **Orchard**. Projects are configured
with `build.orchard` manifests (via `orchard::dot`, intended to become
Cherry's first-class configuration format), and the `orchard` CLI is built
on `petal`.

Cherry is designed first around its author's taste — creative but
professional systems work by a low-latency/systems developer, meant to be
clever, unique and fun while being used for real projects. It is a curated
experience rather than a committee design: William is currently its sole
contributor and curator, and the long-term intent is a public ecosystem
that others can build on and contribute to. Cherry began as his first
language project in high school, returned at the end of his second year of
university as a simple Pit-to-C transpiler compiled with Clang, and grew
piece by piece into a compiler. That origin sets its principles: freedom
from legacy compatibility, runnable growth one stage at a time, smallness
over completeness — keep the features worth keeping, leave out the rest.

```pit
extern fn puts(*u8 s): i32;

fn shout(*u8 msg): i32 {
  return puts(msg);
}

fn main(): i32 {
  const i32 a = 20;
  const i32 b = 22;
  shout("hello pit");
  return a + b;
}
```

```
$ ./build/tools/orchard build examples/print_hello
built examples/print_hello/build/print_hello
$ ./examples/print_hello/build/print_hello
hello pit
$ echo $?
42
```

The same source also compiles to WebAssembly, where `extern fn`
declarations become host imports. `orchard run --target wasm32` executes
it through an embedded node host (node required):

```
$ ./build/tools/orchard run --target wasm32 examples/print_hello
hello pit
$ echo $?
42
```

`orchard run` forwards the program's exit code (42 above). Standard-library
modules are opt-in via `--std`. For example:

```
$ ./build/tools/orchard run examples/hello_std --std stdlib/pit/std/src
hello std
$ echo $?
40
```

## Requirements

- CMake 3.28+, a C++23 compiler (GCC 13+ or Clang 17+), `clang` on `PATH`
  (used as the link driver; its major version should match your LLVM —
  it assembles the IR we print), LLVM 17–23 dev files (CI tests 22 and 23),
  and `node` 18+ (only for running wasm targets). Linking wasm32
  executables additionally requires `lld`/`wasm-ld` on `PATH` — clang
  alone cannot link wasm32 executables.
- The `orchard::dot` (`.orchard` files) and `petal::petal` (CLI) libraries
  are picked up from `../dependencies/` when present, otherwise fetched
  from GitHub automatically (needs network on first configure).

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
./build/tools/orchard --help
```

Useful `orchard` commands (run from the repo root):

```sh
./build/tools/orchard check examples/print_hello   # manifest + modules
./build/tools/orchard build examples/print_hello   # native exe
./build/tools/orchard run examples/print_hello     # build if stale, then run
./build/tools/orchard run examples/print_hello --target wasm32
./build/tools/orchard run examples/std_demo --std stdlib/pit/std/src
./build/tools/orchard build --emit ir examples/print_hello   # dump LLVM IR
./build/tools/orchard build --dump-tokens --dump-ast examples/print_hello
```

Treat warnings as errors with `-DCHERRY_WARNINGS_AS_ERRORS=ON`.

## The Pit language

This section is a reference for the language as implemented by the
compiler and exercised by the tests and examples — not a design sketch.
Anything not listed here does not exist yet.

### A whole program, one module

A Pit program is every `.pit` file collected from a project's
`source_dir` (recursively, sorted), plus every file reached through
`@import` (and through `--std`), compiled together into one LLVM module.
Top-level names from all files share one namespace; a function in one file
can call a function declared later in another file. There is no per-file
compilation. Executables (`--emit exe`) additionally require a
`fn main(): i32` somewhere in the program: after codegen the driver checks
that an LLVM `main` returning `i32` exists. It does **not** check `main`'s
parameters: declaring `fn main(argc: i32, argv: u8**): i32` is accepted
(and is the pattern `os.args.init` expects), but `orchard run` supplies
no arguments — natively the program sees `argc == 1` with `argv[0]` its
own path (see "Known limits").

### Lexical rules

- Identifiers start with an ASCII letter or `_` and continue with ASCII
  letters, digits, or `_`. Non-ASCII bytes are not identifier characters.
- Whitespace is space, tab, LF, and CR. There is no BOM handling.
- Line comments start with `//`. Block comments `/* … */` **nest**; an
  unterminated block comment is a lex error.
- Doc comments are lexed into a sidecar channel (they power LSP hover):
  `///` is a line doc only when exactly three slashes are used (`////` is
  a plain comment), and `/** … */` is a block doc unless it is `/**/` or
  the fourth character is `*` (so `/*** … */` is a plain comment). Block
  docs nest like plain block comments. A doc group immediately before a
  `fn`/`extern fn`/`struct` declaration (including methods) attaches to
  it; docs elsewhere attach to nothing.
- Keywords (25, exact whole-word matches; `true`/`false`/`none` are
  literal tokens): `public private const if else while for fn extern
  return continue break struct impl let static try errdefer defer error
  as type none true false`. There is **no** `var`, `self`, `enum`,
  `match`, `class`, `interface`, `in`, `foreach`, `pub`, or `elseif`
  keyword (`var_decl` exists only as an internal AST tag for `Type name`
  locals). Keywords cannot be used as identifiers.

### Literals

| Form | Spelling | Notes |
|---|---|---|
| Integer | `42`, `0xFF`, `0X10`, `1_000`, `0xFF_FF` | Decimal and hex only. Single `_` separators between digits only (no leading/trailing/doubled `_`, no `0x_FF`). Checked against `u64` while lexing — overflow is `invalid_number`, never silent truncation. No `u`/`l`/`i32` suffixes. Inferred type `i32`; values above `i32::MAX` are emitted as `i64` bit patterns. |
| Float | `3.5`, `.5`, `1e10`, `1E-3`, `1.5e-3f`, `1f`, `1_0.5_0e1_0` | A trailing `.` is not part of the number (`1.` is `1` then `.`). An exponent is consumed only if a digit follows the optional sign. One trailing `f`/`F` makes an integer spelling a float literal, but the value is always an `f64` constant in codegen. Inferred type `f64`. |
| Char | `'a'`, `'\n'` | Exactly one byte or one escape. Escapes: `\n \t \r \0 \\ \' \"` only (no `\xHH`). Inferred type `u8`; emitted as an `i8`. |
| String | `"hello\n"` | Double-quoted, single-line, same seven escapes only. A literal newline, EOF, or any other escape is an error. The token keeps the raw escape spellings; codegen `--dump` shows them undecoded. No raw/multiline strings. |
| Bool | `true`, `false` | Type `bool`. |
| None | `none` | Only meaningful where a `?T` (or `!?T`) is expected; standalone it cannot be inferred ("cannot infer the type of 'none' here"). Needs an annotation or a typed context. |

The lexer reports only its first error (`unterminated_string`,
`unterminated_block_comment`, `invalid_escape_sequence`,
`unexpected_character`, `invalid_number`). The parser likewise reports a
single error and offers no recovery. Both are bounded against pathological
nesting (shared depth/height budget of 512): deeply nested input produces
a located "maximum nesting depth exceeded" error, not a crash.

### Types

Primitive: `void`, `bool`, integers `i8 i16 i32 i64 i128 isize` and
`u8 u16 u32 u64 u128 usize`, floats `f32 f64`, and `error`.
`isize`/`usize` are 32-bit on 32-bit targets and 64-bit otherwise. There is
no `char` type name (char literals are values, inferred `u8`).

Compound types:

| Spelling | Meaning |
|---|---|
| `*T` or `T*` | Pointer to `T`. Both spellings parse and mean the same thing; the stdlib mostly uses `T*` in declarations and `*T` in extern signatures. |
| `T[N]` | Array of `N` elements of `T`. **Postfix**: `u8[20]`, **not** `[N]T`. `N` must be a decimal/hex integer-literal token — not a name, constant, or expression. There are no array literals. |
| `?T` | Optional. |
| `!T` | Error union. `!void` is the unit-valued form. |
| `Name<A, B>` | Generic struct instantiation. |
| `Name` | A struct or alias name. |

Prefix `?`/`!`/`*` stack by recursion (`?*T`, `!*T`, `**T`). There are no
postfix `T?`/`T!`, no function types, no tuples, no `&T` reference type,
and no parenthesized types. Qualified type paths (`mod.Type`) do not
parse in type position at all. `?void` is rejected in body type positions
(and in codegen); it is not checked in signature positions, so a signature
can smuggle it through sema only to fail later.

### Declarations

Top level accepts `fn`, `extern fn`, `struct`, `impl`, `error`, `type`
aliases, top-level `const`/`static`, `@import`, `extern { … }` blocks, and
`public`/`private` visibility (below). Anything else is "expected a
top-level declaration".

**Functions.** `fn name(params): Return { … }` — the parenthesized
parameter list, the colon, the return type, and the block body are all
required; there is no declaration-only free `fn`. Parameters come in two
spellings, both accepted everywhere parameters appear (except methods,
below):

```pit
fn f(a: i32, b: T): void {}     // name: Type (current style)
fn f(i32 a): void {}             // Type name (legacy style, used by examples)
```

A trailing comma in the parameter list is accepted. Unnamed parameters
do not exist: a lone type is read in legacy style and then a name is
expected. `extern fn name(params): Return;` is the C-interop declaration
(semicolon required, no body, no generics). `extern { fn puts(s: *u8): i32; }`
groups several extern declarations; entries there never inherit a pending
doc comment.

**Generics.** `<T, U>` lists bare identifiers only — no bounds, defaults,
or `where` clauses, and no trailing comma. Generic parameters may appear
on free functions, structs, impls, and methods. They are monomorphized by
codegen (see "Compiler pipeline" for mangling). Limits, enforced in sema:

- a generic function must be called with explicit type arguments
  (`min<i32>(a, b)`);
- generic methods work on **non-generic** impls when called through a
  receiver (`x.pick<i32>(…)`);
- non-generic methods on generic structs work, with the struct's type
  arguments substituted;
- generic static calls (`Type.m<T>(…)`) are rejected;
- generic methods on generic structs are rejected;
- calling a generic method without explicit type arguments is rejected.

**Structs.** `struct Name[<T>] { field: Type; … }` — fields are
semicolon-terminated `name: Type` pairs, never comma-separated, with no
defaults and no per-field visibility. Empty structs are allowed. A struct
cannot contain itself by value (through a pointer it can).

**Impls and methods.** `impl[<T>] Target { fn … }` where `Target` is a
struct type (generic targets need their arguments: `impl<T> Box<T>`).
Inside an impl, a parameter is either `name: Type` or a bare identifier,
which the parser records as a receiver candidate regardless of spelling;
sema then requires it to be first and named `self` (a bare parameter with
any other name, or in any other position, is an error, as is `self` in a
free function). A method whose first parameter is `self` (bare or typed,
e.g. `self: Counter*`) takes a receiver; calling an associated function
(no receiver) on a value, or a receiver method as `Type.m()`, is an error.
Static/generic-receiver calls are written `Type.m(…)` /
`Box<i32>.m(…)` and assigned through the normal field-access call syntax.

**Aliases.** `type Name = Target;` — the target may be any type. Aliases
are transparent (no generics on the alias name itself; a generic alias
cannot be named `Name<T>` — instantiate the underlying struct instead).

**Error sets.** `error { out_of_memory, closed, }` declares error *names*
(trailing comma allowed, empty set allowed). Semantically each member is
just a top-level name in the shared namespace — there is no distinct
error-set type — and `error.<name>` looks that name up program-wide. Because members live in
the shared top-level namespace, the same member name in two sets (or a
member colliding with any other top-level name) is a duplicate-definition
error — sets cannot reuse names such as `not_found` independently.
Legal example from the stdlib: `core.error` declares
`error { out_of_memory, closed, interrupted, end_of_stream, invalid_input,
not_found, permission_denied, already_exists, invalid_arg, overflow,
out_of_range, broken_pipe }`, compared as `error.out_of_memory`.

**Globals.** `const NAME[: Type][= expr];` and `static NAME[: Type][= expr];`
at top level. Sema requires an annotated type for a top-level global and
an initializer that is an integer literal (optionally `as`-cast), so
float, string, struct, and array global initializers are rejected before
codegen; codegen additionally range-checks the literal against the
declared type (pointer globals accept only `0`). A `const` global has no
LLVM storage — it is substituted as an `i64` constant at each use.
A `static` global is a mutable internal-linkage variable. (A top-level
`let` also parses as a declaration but is gathered as a `const`-like
global; do not rely on local-`let` rules at top level.)

**Visibility.** `public { … }` / `private { … }` blocks and lone
`public fn …` / `private fn …` prefixes mark declarations public or not.
At most one braced `public {}` and one braced `private {}` block are
allowed per file; lone prefixes are not counted by that limit, so several
lone `public` declarations may coexist with (or instead of) a block.
Inside an `impl`, `public { … }` / `private { … }` sub-blocks mark methods
(no lone-prefix form, no one-each limit). Enforcement, in sema: a
declaration in another file may only be *named* (called, used as a type,
selected by `@import`, called as a method) if it is public; same-file use
is always allowed, and a declaration with no visibility marker at all is
**not** public — cross-file use of an unmarked declaration fails exactly
like `private`. Two holes: struct **fields** are never visibility-checked,
and `mod.name` in value position falls back to a same-named top-level
global when the base is neither a local nor a struct/function name
(checked for visibility, but the base name is not required to come from
an imported module; `@import` presence does not gate name use at all —
see below).

**Imports.** `@import a.b.c;` or `@import a.b.c.{name, other};` (trailing
comma allowed, semicolon optional). Dotted segments are identifiers
(`error` is specially accepted as a segment). There is no string path,
rename, glob, or nested selective path. Imports are top-level only.
Resolution searches, in order: the importing file's directory, then each
ancestor (up to 7, i.e. 8 bases total), then `--std <dir>` if given — at
each base trying `<segments>.pit` first and then the nested
`<segments>/<last>.pit` (so `@import core.math` finds
`core/math.pit` at the base, and `@import a.b` also finds `a/b/b.pit`).
Import cycles and self-imports terminate (canonical-path dedupe). A
missing module aborts the whole compile immediately with
`cannot find module '<dotted>'` at `1:1` of the importing file — in the
driver; the LSP reports it per-file and keeps analyzing. Selective
imports are validated for existence and publicness, but sema does **not**
check that the selected name actually came from the named module path —
any public global with that name anywhere in the program satisfies it.

### Statements

All statements inside blocks. A statement needs its terminating `;`
where shown; there is no empty statement (`;` alone is an error).

**Locals.** Three forms:

```pit
let name[: Type][= expr];        // annotation optional, initializer optional
const Type name = expr;          // type-first; initializer required in practice
Type name[= expr];               // plain typed local ("var_decl" internally)
```

`let` without annotation infers the initializer's type; `let name: Type;`
may be left uninitialized, but `let name;` (no type, no initializer) is an
error, as is a missing initializer for the other two forms. Locals are
declared-before-use in their block (the initializer is checked before the
binding is inserted, so `let x = x;` refers to an outer `x` or is
unknown), block-scoped, and shadow bindings from outer blocks — but
redeclaring in the *same* block is an error. Parameters are mutable
locals. A local `const` may not be assigned nor have its address taken
(`cannot assign to constant 'x'` / `cannot take the address of const 'x'`),
including through a field/index/deref chain rooted at the const binding
(`const P p = …; p.x = 41;` and `&p.x` are both rejected). The exception
is a const *pointer* binding: `const P* p = &holder; p.x = 42;` is legal,
because the binding is immutable but its pointee is not. There is no local
`static`, no destructuring, and no `let mut`.

**Assignment.** `target = expr;` and `target +=|-=|*=|/=|%= expr;` are
statements only (never expressions). Targets must parse as an identifier,
field access, index, or dereference. Compound assignment is built as
`target = target <op> expr`. For field/index/deref targets the left side
is evaluated **after** the right side (except `none`/`error.X`/string
literals, which need the target type first), and an address is taken once.

**Conditions and loops.** `if`, `while`, and `for` bodies are either a
block or a single braceless statement. A condition may be parenthesized
(`if (a && b) { … }` — a leading `(` must wrap the *whole* condition, so
`if ((a) * b)` needs the inner parens) or bare (`if ready { … }`).
Conditions must have type `bool` (note: `true == true` is *not* a bool
expression — comparisons require numbers, see below).

```pit
if cond { … } else if cond2 { … } else { … }
if opt |value| { … }          // if-let: capture binds the payload inside the then-block
while cond { … }
while opt |value| { … }       // while-let
for init; cond; step { … }    // C-style only
```

If-let/while-let captures are mutable bindings of the payload type,
visible only in the then/body block. An optional condition without a
capture is an error ("if on optional needs a capture"); a capture on a
non-optional is an error. Multiple captures (`|a, b|`) are rejected.
`for` is strictly C-style: initializer (local declaration or
assignment/expression statement), required condition expression, and a
step statement, each separated as shown — there is no for-in, no range,
and no omittable part. A `for` step runs on `continue`. `break`/`continue`
(and `?? break`/`?? continue`, below) outside a loop are errors. There is
no `do…while` and no loop labels.

**Bare blocks** `{ … }` are statements and introduce a scope.

**`return;` / `return expr;` / `break;` / `continue;`** — no labels, no
`break` values. Statements after a `return` are still checked by sema.
Missing-return discipline: a non-void function must provably return on
every path; an `if` without `else` never counts as returning, a
`while true` whose body returns does, `while`/`for` in general and
while-let never do, `!void` functions and the `error` return type are
exempt from needing a value.

**`defer expr;` / `errdefer expr;`** — `expr` is any expression (in
practice a call; assignment is not an expression, so
`defer x = 1;` does not parse, and there is no `defer { … }` block form).
Defers are **block-scoped** and run LIFO: plain defers run at block exit,
at `break`/`continue` (for frames inside the loop), and on function
return; `errdefer`s additionally run when an error propagates through
that block (`try` failure or `return error.…`). A plain `defer` registered
in an inner block runs when that block exits, not at function end.
Deferred expressions read locals at drain time.

### Expressions and precedence

From loosest to tightest (all left-associative except `??`):

| Precedence | Operators |
|---|---|
| 0 | `??` (right-associative) |
| 1 | `\|\|` |
| 2 | `&&` |
| 3 | `==` `!=` |
| 4 | `<` `<=` `>` `>=` |
| 5 | `+` `-` |
| 6 | `*` `/` `%` |

Unary prefix: `try`, `!` (logical not), `-` (negate), `*` (dereference),
`&` (address-of). There is no unary `+` and no `++`/`--`. `try` applies
to the following unary/postfix operand only, so `try f()` works but
`try a + b` tries only `a`.

Postfix: calls `f(args)`, generic calls `f<T>(args)`, field access
`x.field`, indexing `a[i]`, and static-style calls `Type.m(args)` /
`Type<T>.m(args)` (all just field-access calls syntactically). Trailing
commas in argument lists are accepted. There is no postfix `!` unwrap,
no `?.`, and no slicing syntax (`a[1..2]` does not parse; use the
stdlib's `slice.sub`).

`as` casts bind to the operand on their left at cast precedence:
`a + b as T` casts only `b`; write `(a + b) as T` for the sum. Chained
casts parse left-to-right. Allowed casts: numeric↔numeric, pointer↔pointer,
integer→pointer, pointer→integer. `bool` is not numeric, so
`x as bool` / `b as i32` are rejected.

Primary expressions: integer/float/string/char/bool/`none` literals,
identifiers, `error.<name>`, `@size_of(Type)`, parenthesized expressions
(no node is created), and struct literals (`Name { f: expr, … }`,
`Name<T> { … }`, trailing comma allowed). Struct literals must name
**every** field exactly once (unknown, duplicate, and missing fields are
sema errors). In a bare condition, an empty `Name {}` is read as the body
block, not a struct literal; parenthesize the condition to force a
literal. `@size_of` takes exactly one parenthesized type and yields a
`usize` constant of the allocated size. Any other `@word` (`@module`,
`@foo`) is rejected by the parser. There are no array/tuple literals,
lambdas, `if` expressions, or block expressions.

**Coalesce.** `a ?? b` requires `a: ?T` and yields the payload `T` (falling
back to `b`, which must be assignable to `T`, literals included).
`a ?? return;`, `a ?? return expr;`, `a ?? break;`, and `a ?? continue;`
are the control forms: when `a` is none, the jump runs instead (loop
context and return-type rules are checked like ordinary jumps, roughly).
`??` reads **right-associatively**: `a ?? b ?? c` is `a ?? (b ?? c)`.

**Calls and methods.** Argument counts must match exactly. A function
name used as a value is not a first-class function — callee names resolve
only in the module namespace, never to locals. Method calls auto-deref
and auto-address the receiver as needed (`*T` receivers work for fields
and methods without explicit `*`). A method defined in an `impl` for an
unknown struct is an error at lookup ("unknown method"), and duplicate
methods within one impl are rejected (duplicate methods across separate
impl blocks for the same struct are not diagnosed — one wins).

### Typing rules that surprise

- **No implicit widening by assignment except narrowing coercions.**
  A value is assignable to a target type when they are equal, when the
  target is `?T`/`!T` and the value coerces to `T`, when it is a
  *narrowing* integer conversion (signed→signed, unsigned→unsigned, or
  unsigned→signed, strictly narrower only — `u32 -> i32` needs a cast),
  when it is `f32 -> f64`, or when it is **any integer → any float**.
  Signed→unsigned implicit conversion is never allowed; use `as`.
  `isize`/`usize` coerce to/from nothing except themselves (cast
  explicitly).
- **Untyped literals** coerce by kind: integer literals to any integer
  type, float literals to any float type, char literals to any integer
  type, string literals only to a struct named exactly `slice` with one
  `u8` argument (the stdlib `slice<u8>`: `{ptr, len}`). Sema does no
  range checking on literals — codegen range-checks constants against
  their targets and rejects e.g. `let x: u8 = 300;` with
  "integer out of range for target type". A `*u8` variable is *not*
  assignable to `slice<u8>`; only a literal in a slice-typed position
  (argument, return, local init with annotation, assignment, struct
  field) becomes a slice.
- **Arithmetic** requires numbers (or pointer ± integer). The result type
  takes the wider operand's width (codegen promotion; sema reports the
  left operand's type for integers, so chained narrowing is the safe
  style). Mixed int/float promotes like C: the integer is converted to
  the float type (`f64` if either side is `f64`, else `f32`).
  `*`/`/`/`%` on pointers is rejected; there is no pointer−pointer.
- **Comparisons** require numbers and yield `bool` — except `error` values
  (`==`/`!=` between two `error.X` expressions) and pointers
  (`==`/`!=` only, and only between pointers with the same pointee type
  — `*i32 == *u8` is rejected; ordering a pointer is also rejected.
  Generic-placeholder pointees stay permissive until monomorphization).
  `bool == bool`,
  struct equality, and `!flag` on a non-bool are all errors.
- **Pointers.** `&x` is allowed only on an identifier, field access,
  index, or dereference (and not on a plain `const` local). `*p` requires
  a pointer. Indexing works on arrays and pointers (so indexing a string
  literal works, as `*u8`). Pointer types are opaque in LLVM (`ptr`); the
  pointee type is tracked by the compiler — indexing/dereferencing a
  pointer whose pointee cannot be determined statically (e.g. the result
  of an unannotated `let` fed a pointer, or a cast result used opaquely)
  is a codegen error ("bind the pointer first"). Annotate such bindings.
- **`none` and `error.X`** are context-sensitive literals, not values with
  a fixed type: they are accepted where the expected type is `?T`
  (resp. `!T` or `error`), including call arguments, returns, `let`
  initializers *with annotation*, assignments, and struct fields. A bare
  `let x = none;` fails inference. (Generic-*method* calls are the
  exception: they do not special-case `none` arguments, so a `none`
  argument there fails with "cannot infer the type of 'none' here".)
  `try error.X` is also handled specially (below).
- **Optionals.** `?T` values are created by wrapping a `T` where `?T` is
  expected, read with `??`, `if x |v|`, or `while x |v|`. There is no
  unwrap operator.
- **Error unions.** `!T` bundles a success payload with an error code.
  `try expr` requires `expr: !U` **and** an enclosing function returning
  some `!V` (the error then propagates out of the enclosing function).
  Sema does not cross-check the payload `U` against the enclosing
  success type `V`: the result of `try` has type `U`, so an annotated
  binding (`let v: f64 = try some_i32_result;`) converts `U` to the
  declared type through the usual coercion rules, while returning a
  mismatched payload directly is rejected at the return check. Prefer
  matching payload types. `try error.X` propagates that
  error directly. Returning `error.X` from a `!T` function, or storing it
  in a `!T`/`error` binding, builds the union/`i32` code. Error codes are
  the declaration encounter order across the whole program (internal
  detail; compare values with `==`, never assume numbers). Passing
  `error.X` as an argument to a plain function works where the parameter
  is `!T` or `error`; as a *method* argument only `!T`/`error`-union
  parameters accept it (an `error`-typed method parameter rejects it).
- **No warnings.** Sema emits errors and duplicate-definition *notes*
  only; unused variables, parameters, and imports are silent. Diagnostics
  are `path:line:col: error: message` on stderr with **byte** columns
  (tabs and multibyte UTF-8 count per byte). Exit statuses: success 0,
  user (lex/parse/sema/codegen) errors 1, I/O and usage errors 2.

### A longer example

Every feature above in one runnable program (verified against this
compiler; prints `tour`, `big`, `in block`, `deferred` and exits 30):

```pit
extern { fn puts(s: *u8): i32; }

struct Box<T> { v: T; }
impl<T> Box<T> {
  fn get(self): T { return self.v; }
  fn is_big(self): bool { return self.v > 10; }
}

error { boom }
static total: i32 = 0;

fn half(x: ?i32): i32 { return x ?? 7; }

fn fail(ok: bool): !i32 {
  errdefer puts("errdefer");
  if ok { return 3; }
  return error.boom;
}

fn work(): !i32 {
  let v: i32 = try fail(true);
  total = v;
  return v;
}

fn main(): i32 {
  puts("tour");
  let b: Box<i32> = Box<i32> { v: 20 };
  if b.is_big() { puts("big"); }
  let arr: i32[3];              // postfix array; no array literals yet
  arr[0] = b.get();
  arr[1] = half(none);
  let ok: !i32 = work();
  {
    defer puts("deferred");     // runs at block exit, before main returns
    puts("in block");
  }
  return arr[0] + arr[1] + total;
}
```

### What Pit does not have (yet)

No `var`/`self`/`enum`/`match`/`class` keywords, no bitwise `&`/`|`
operators (single `&` is address-of, `|` only appears in captures), no
shifts, no ternary, no `++`/`--`, no postfix `!` unwrap, no `?.`, no
closures or lambdas, no tuples, no array or tuple literals (struct
literals exist, above), no qualified types `mod.Type`, no string formatting in the core
language (the stdlib provides `text.from_int`/`io.print.print_int`),
no slicing syntax (stdlib `slice.sub`), no `main` arguments supplied by
`orchard run`, and no formatter.

## Compiler pipeline

`orchard build`/`run` drive one whole-program pipeline
(`src/pit/driver/`):

1. **Lex** each input (first lex error aborts the compile).
2. **Parse** each file (first parse error aborts), then expand `@import`s
   with a worklist (canonical-path dedupe; a missing module aborts at
   `1:1`). `--dump-tokens`/`--dump-ast` print here, in worklist order;
   they are not freshness keys (below).
3. **Sema** (`analyze_all`) over all units in one shared scope: collect
   top-level declarations (duplicates across files collide), validate
   selective imports, resolve all signatures, then — only if no errors so
   far — check bodies. Any signature-phase error pre-empts all body
   checking program-wide. `--dump-*` output appears before sema errors.
4. **Codegen** to one LLVM module: register errors/structs/aliases/
   globals, declare non-generic functions (verbatim names — `main` stays
   `@main`), emit bodies, then lazily emit methods and generic
   instantiations. Symbol naming: methods are `<Struct>.<method>`
   (`pit.Counter.get`), generic functions `<name>$<arg>…`
   (`min$i32`), generic methods `<Struct>.<method>$<arg>…`,
   `static` globals `pit.global.<name>` (internal linkage), string
   literals `__str_N` (private, NUL-terminated). Type labels in the `$…`
   mangling are signedness- and width-exact at call sites (derived from
   the Pit type-argument nodes, so `i16`/`u16`, `i32`/`u32`, etc. never
   share a label, and generic-struct cache keys include each argument's
   signedness and label). One residual: pointer/array element signedness
   reached only through generic-parameter substitution labels less
   precisely (opaque `ptr` carries no pointee), so e.g. substituting
   `T = *u16` through a parameter may not canonicalize with a direct
   `*u16` argument.
   Type lowering: `bool`→`i1`, integers to their LLVM widths
   (`isize`/`usize`→`i32`/`i64` by target), `f32`/`f64`→`float`/`double`,
   pointers→opaque `ptr`, `error`→`i32`, `?T`→`{i1, T}`, `!T`→
   `{i1, T, i32}` (`!void`→`{i1, i32}`). Codegen failures after sema are
   located `user_errors`, not crashes; calling `pit::codegen::generate`
   directly (as `test_codegen` does) bypasses sema and can reach failures
   the driver never shows.
5. **Optimize** in-process with LLVM's default pipeline when `-O`
   is 1–3 (`-O0` is a no-op pass-through). No opt flags go to clang.
6. **Emit**: `--emit ir` writes the `.ll` text and stops. `--dump-ir`
   writes `<output>.ll` as a sidecar for exe/obj builds too. Linking goes
   through `clang -x ir` (no target flags for native). Remaining codegen
   failures surface here as located errors with exit 1.

Targets: native (host triple and host datalayout) and `wasm32`
(`wasm32-unknown-unknown` with a canonical datalayout). Artifacts under
`<root>/build/`: native exe `<project>`, obj `<project>.o`, ir
`<project>.ll`; wasm32 exe `<project>.wasm`, obj `<project>-wasm.o`, ir
`<project>-wasm.ll`. Wasm executables link with
`-nostdlib -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined`, so
every `extern fn` becomes an `env` import and every Pit function is
exported; wasm obj omits those flags.

Freshness is stamp-based, not incremental: `<output>.stamp` records
target/emit/`-O`/`--std`/dump-ir sidecar plus the manifest and every
compiled input's path and mtime. Changing any of those, editing or
deleting a compiled input (including `@import`ed/`--std` files), adding a
`*.pit` file under `source_dir`, or deleting the `--dump-ir` sidecar
rebuilds; otherwise the build reports `up to date:`. Known holes: the
stamp carries no tool version, `--dump-tokens`/`--dump-ast` are not keys
(changing only those flags does not reprint), and creating a new file in
an importer ancestor or `--std` directory that would shadow a previous
`@import` resolution is invisible until something else changes.

## Orchard projects

A project is a directory containing `build.orchard` (dot syntax:
`key = value;`, `table { … }`). The manifest must start with the
`@orchard` directive on its first line, which resolves to the schema
embedded in the tool from `src/orchard/project/build.schema.orchard`; a
manifest without the directive (and no sibling schema) fails closed
(`manifest_parse_error`), as does a malformed file, while
schema/content failures are `manifest_invalid`. Fields: `project` and
`entry` are required (single path components; `entry` must be an existing
regular file under `source_dir`), `version` defaults to `0.0.1`,
`source_dir` defaults to `src` (must stay inside the project root,
symlinks resolved), `author` (non-empty string) merges before `authors`
(list). Unknown keys are allowed. Discovery is root-only and looks for
exactly `build.orchard` (legacy `build.orch`/`orchard.toml` are not
found). All `*.pit` files under `source_dir` are collected recursively,
sorted, into one module — `entry` is otherwise informational, because
linking keys off `fn main(): i32`.

Commands (petal-dispatched; `--help`/`--version` are petal's):

- `orchard check [dir]` — scan and print the manifest fields, module
  count, and file count per module. No sema, no codegen. Authors are not
  printed. Scan failures exit 2.
- `orchard build [dir]` — compile to `<root>/build/<project>` (see
  pipeline). Options: `-f`/`--force`, `--target native|wasm32`,
  `--emit exe|obj|ir`, `-O`/`--opt 0–3`, `--dump-tokens`, `--dump-ast`,
  `--dump-ir`, `--std <dir>`. Invalid option values exit 2 and print
  `error: unknown …` to stderr.
- `orchard run [dir]` — build if stale, then run. Only `-f`/`--force`,
  `--target`, and `--std` exist (always exe at `-O0`, no dumps). Native
  runs are `fork`/`exec` of the built executable with **no arguments**
  (the program sees `argc == 1`, `argv[0]` = its path). Wasm runs embed a
  temporary node shim bridging only `env.puts`/`env.putchar`; any other
  import fails instantiation with exit 2. The child's exit code is
  forwarded; death by signal forwards as `128 + signo` (a segfault in
  the child exits 139).
- `orchard lsp` — the language server (below). No options.

`[dir]` defaults to the current directory for `check`/`build`/`run`.

## Standard library

`stdlib/pit/std/` (34 `.pit` files) is **opt-in**: nothing links it by
default and there is no implicit std root. Pass
`--std stdlib/pit/std/src` and import what you need, e.g.
`@import core.math.{ min };`. Modules (each with a barrel file that
re-exports through nested imports inside one `public {}`):

- `core/` — `error` set + `panic`/`assert`, `slice<T>` (get/set/sub/
  sort/binary_search…), `char` predicates, generic `math` (`min`, `max`,
  `clamp`, `abs`, `pow`, …), `memory` (`copy`, `fill`, `zero`, `swap`,
  `compare`);
- `alloc/` — `heap`, `arena`, `fixed_buffer` allocators;
- `collections/` — `vector<T>`, `map<K,V>`, `set<T>`, `queue<T>`;
- `text/` — `string` + `string_view` (`slice<u8>` alias), parsing
  (`parse_int`), formatting (`from_int`/`from_uint`), `trim`, `split_byte`,
  `join`, `replace`;
- `io/` — `stream`/`file`, `print`/`println`/`print_int`…,
  `log` (`debug`/`info`/`warn`/`err`), `read_line`/`read_all`;
- `os/` — `args`, `env`, `path`, `fs`, `process`, `rand`, `time`;
- `sys/` — libc bindings (`malloc`, `open`, `read`, …) declared in an
  `extern { fn …; }` block inside `public {}`.

Public declarations carry `///` or `/** … */` doc comments, which the
language server surfaces in hover/completion for functions and structs.
`sema` enforces each file's `public {}`: cross-file use of a non-public
stdlib declaration is an error, so import and call the public surface.
`test_stdlib` lex/parses the whole tree; full sema/codegen of the stdlib
is exercised by CI (`orchard build --emit ir stdlib/pit/std`) and by the
`--std` examples. See [stdlib/pit/std/README.md](stdlib/pit/std/README.md).

## Documentation site

This README is also published as a documentation site at
<https://cherry.williamgalvin.me>, hosted on Vercel. The site source
lives in [`website/`](website/) (Docusaurus); its long-form pages are
generated from this README at build time (`website/scripts/sync-readme.mjs`),
so this file stays canonical — edit here, not in the generated pages.
Build it locally with:

```sh
npm --prefix website ci
npm --prefix website run build
```

Production deploys come from Vercel watching `develop` (root directory
`website/`); PRs get preview deployments, and the `Website` workflow
build-checks every relevant change on GitHub.

## Editor support

`orchard lsp` runs a Pit language server over stdio (JSON-RPC 2.0,
`Content-Length` framing; `Content-Length` bodies over 16 MiB are
rejected). Any editor that speaks LSP can use it:

```json
{
  "command": ["orchard", "lsp"]
}
```

It advertises full-document sync and: published diagnostics, hover,
go-to-definition, references, document symbols, and completion
(trigger character `.`). The server reports `serverInfo` as
`pit-lsp` with the tool version and hard-codes UTF-16 position encoding
(it does not negotiate `positionEncodings`). Analysis is **whole-program
per project**: open buffers are grouped by nearest `build.orchard`
ancestor (else workspace root, else their own directory), `@import`s are
followed within the group (unopened imported files are loaded from disk
on demand), and each group gets one shared sema context mirroring the
driver — signature errors anywhere in the group pre-empt body checking
and therefore hover/definition/references/completion results, while a
lex/parse failure affects only its own file's diagnostics. The standard
library resolves from `initializationOptions.stdRoot` when the client
provides it (file URI or path), else by searching ancestors of the
workspace root/file for `stdlib/pit/std/src`; the first discovered root
is cached for the session. Hover renders the resolved signature (or
`local`/`param`/`global`/`field`/`capture` type) as a `pit` code block
plus any attached doc comment for functions and structs. Document
symbols are hierarchical (methods nest under their struct; `const`/
`static` use kind Constant) with `range` and `selectionRange` both set
to the declaration-name token. Completion (no filtering or sorting —
the client filters) offers: after `.`, the receiver struct's fields then
its visible methods (including call-result receivers; generic-call and
indexing receivers return nothing), and in bare context the 25 keywords,
visible top-level definitions, and enclosing-function params/locals
(heuristic, block-insensitive; if-let/while-let captures are not
offered). Exit status is 0 only after `shutdown` then `exit`; EOF or
`exit` without `shutdown` returns 1. There is no formatting support.

Neovim users: a shipped filetype/syntax/LSP setup lives in
[editors/nvim](editors/nvim/README.md). VS Code users: see
[editors/vscode](editors/vscode/README.md).

Editor integrations live under [`editors/`](editors/); see each one's
README for install steps.

## Layout

- `src/pit/` — the Pit compiler: `lex` → `parse` (+AST) → `sema` →
  `codegen` (LLVM), plus `driver/` and the `lsp/` language server.
- `src/orchard/` — project loading (`build.orchard` manifests via
  dotorchard) and the petal-based `orchard` CLI.
- `src/common/` — shared cursor, I/O (`source_manager`, `@import`
  resolution), and lexing primitives.
- `tests/` — 12 assert-based CTest binaries (cursor, cli, io, lex, ast,
  parse, sema, driver, codegen, project, lsp, stdlib), no framework.
- `examples/` — a runnable collection, one feature per program (see
  `examples/README.md` for the index); `build_sys_test` is the
  build-system fixture and `print_hello` is the C-interop demo.
  `examples/pit/` holds future-syntax sketches that do not all build —
  do not use them as fixtures.
- `stdlib/pit/std/` — the Pit standard library (`core`, `alloc`,
  `collections`, `text`, `io`, `os`, `sys`), selected with `--std`.

See [AGENTS.md](AGENTS.md) for the project's identity, principles, exact
commands, and target conventions.

## Status (v0.1.0)

Exercised by the tests and examples on the current development branch:
functions and `extern fn`/`extern {}` C interop, params and locals with
block scoping, `if`/`else` and if-let, `while`/`while-let`/`for` with
`break`/`continue`, integer and float arithmetic, comparisons and
short-circuit logic, strings and chars, modules via `@import`, structs
with `impl` blocks and methods, generics (with the limits above),
optionals, error unions (`try`, `defer`, `errdefer`), `as` casts,
`@size_of`, `public`/`private` visibility, doc comments, type aliases,
error sets, `const`/`static` globals — compiled to native executables
and `wasm32-unknown-unknown` modules, with the standard library
available through `--std`.

Known limits and quirks (all as implemented today):

- Builds are whole-project rebuilds driven by the stamp file
  (stamp-based freshness, no per-file caching; holes listed under
  "Compiler pipeline").
- The standard library is opt-in rather than linked by default.
- Generic mangling is exact for direct type arguments; pointer/array
  element signedness reached only through generic-parameter substitution
  may still label less precisely (see "Compiler pipeline").
- Struct fields and selective-import targets are not fully
  visibility/module-bound (see "Visibility").
- No language-level string formatting, no `main` arguments supplied by
  `orchard run` (though declaring `main` parameters is not rejected —
  the executable check verifies only the `i32` return), and no formatter.
- As a v0.1.0 project with no legacy-compatibility constraints, expect
  the language and build surface to keep changing — deliberately, and
  in the open.

## License

Cherry uses a split license (following the Hare language model): the
compiler, driver, and tools are GPL-3.0-only, while the Pit standard
library is MPL-2.0 — you can link it into programs under any terms, but
modifications to Cherry itself, and to the stdlib, stay open. Programs
written in Pit may be distributed under any terms. See [LICENSE](LICENSE)
for the full texts.
