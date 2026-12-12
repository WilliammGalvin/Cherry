# Changelog

## Unreleased

### Added

- Documentation site source under `website/` (Docusaurus, hosted on
  Vercel at cherry.williamgalvin.me): long-form pages are generated
  from the root README at build time, so the hosted language/compiler
  reference cannot drift from the in-repo documentation.
- Pit language server is now whole-program per project group: open
  buffers are grouped by nearest `build.orchard` ancestor (else workspace
  root, else own directory), `@import`s are followed within the group
  (unopened files load from disk on demand), and one shared sema context
  mirrors the driver. New capabilities alongside diagnostics and hover:
  go-to-definition, references, hierarchical document symbols, and
  completion (member access incl. call-result receivers, plus a bare
  keyword/visible-def/local set) with `.` as trigger character.
  `initializationOptions.stdRoot` (or a workspace ancestor search) locates
  the Pit standard library; doc comments (`///`, `/** … */`) on functions
  and structs surface in hover and completion.
- Editor support: VS Code extension (TextMate grammar + LSP client) and a
  Neovim pack (filetype/syntax/LSP setup, incl. a LazyVim snippet) under
  `editors/`. Both grammars cover all 25 lexer keywords.
- Standard library docstrings across `core`, `alloc`, `collections`,
  `text`, `io`, `os`, and `sys`.

### Fixed

- Generic mangling labels are now signedness- and width-exact (derived
  from Pit type-argument nodes at call sites; struct cache keys include
  argument signedness/labels), so instantiations such as `half<i16>` and
  `half<u16>` no longer collide and reuse the wrong body.
- Sema now enforces `const` through field/index/deref chains rooted at a
  non-pointer const local (assignment and address-of), while a const
  pointer binding may still mutate its pointee.
- Pointer `==`/`!=` now requires equal pointee types (generic
  placeholders remain permissive).
- Generic struct instantiation is canonicalized across label paths
  (concrete type nodes vs. method/generic signature substitution), so
  e.g. `map<u8, u8>.new()` no longer splits one Pit type into two LLVM
  struct types and fails conversion.

### Documentation

- README rewritten as a Pit language and compiler-pipeline reference
  built from the implementation and tests. Corrections include: array
  types are postfix `T[N]` (not `[N]T`), `defer`/`errdefer` are
  block-scoped, the executable `fn main(): i32` check inspects only the
  return type (parameters are not rejected; `orchard run` supplies none),
  and known remaining quirks (`try` payload conversion rules, unchecked
  struct-field visibility, unbound selective imports, substituted
  pointer/array mangling labels) are listed as implemented.

## 0.1.0 - 2026-12-11

First public release: one source file in, a runnable program out — on Linux
and in the browser. Pins: petal v2.0.0, dotorchard v1.0.1, LLVM 17...23
(CI matrices LLVM 22 and 23).

### Added

- Pit language: `fn` and `extern fn` declarations (C interop), params,
  `Type name` / `const` / `let` locals with block scoping and shadowing,
  `if` / `else` (incl. if-let), `while` / `for` with `break` / `continue`,
  integer and float arithmetic, comparisons, short-circuiting `&&` / `||`,
  strings and chars, `@import` modules (whole-module and selective),
  structs with `impl` blocks and methods, generics, optionals (`?T`, `??`),
  error unions (`!T`, `try`, `error.X`, `defer` / `errdefer`), `as` casts,
  and `@size_of`. Types: `void`, `bool`, `i8`–`i128` / `u8`–`u128`,
  `isize` / `usize`, `f32` / `f64`, `error`, `*T` / `T*`, `T[N]`, structs
  and aliases, `?T`, `!T`.
- Two compile targets: native executables and `wasm32-unknown-unknown`
  modules (`build --target wasm32`; wasm obj/ir artifacts carry a `-wasm`
  infix). `extern fn` decls link libc natively and become `env` imports
  on wasm; every function is exported for the host.
- `orchard` CLI (petal-based): `check`, `build`, `run`, `--emit exe|obj|ir`,
  `--opt 0-3`, `--dump-tokens/--dump-ast/--dump-ir`, `--force`, `--target`,
  `--help`, `--version` (single-sourced from the CMake project version).
- Build system: `build.orchard` manifests (dotorchard) with an embedded
  `@orchard` schema pipeline (`build.schema.orchard`, validated at load;
  manifests without the directive fail closed), `entry` validation,
  `fn main(): i32` required for executables, and `run` with exit-code
  forwarding (native directly, wasm via an embedded node host).
- Pit language server (`orchard lsp`): JSON-RPC over stdio with
  `publishDiagnostics` (lexer, parser, and sema errors; clearing
  diagnostics on close) and hover showing resolved signatures and local
  types, with UTF-16 positions. No third-party JSON dependency.
- Stdlib linked into builds via `--std <dir>` (CLI-only discovery; no
  implicit std root): `core`, `alloc`, `collections`, `text`, `io`, `os`,
  `sys` (34 `.pit` files). CI builds the full std to IR and smoke-tests
  `hello`, `print_hello` (native + wasm), `hello_std`, and `std_modules`.
- Located diagnostics everywhere: `path:line:col` from sema (with notes)
  and codegen.
- Twelve assert-based CTest binaries covering the cursor, CLI, I/O,
  lexer, AST, parser, sema, driver, codegen, project loading, the
  language server, and the stdlib tree end to end.
- Split licensing (Hare model): Cherry is GPL-3.0-only; the Pit standard
  library is MPL-2.0 (see root `LICENSE`).

### Changed

- Manifest validation: `project` must be a single path component,
  `entry` an existing regular file under `source_dir`, and `source_dir`
  contained in the project root. Scan failures carry rendered diagnostics
  and are printed to stderr (exit 2 unchanged).
- Freshness is stamp-based (`<output>.stamp` records flags and every
  compiled input): `--opt`/`--std` changes, edited `@import`s, deleted
  sources, and missing `--dump-ir` sidecars all rebuild.
- `orchard run` forwards signal deaths as `128 + signo` and never
  reports success when reaping a child fails.
- Sema runs before codegen on every build; file visibility and `const`
  locals are enforced, missing returns are errors, and executables
  require `fn main(): i32`.

### Fixed

- Unsigned comparisons, division, conversions, and literals now follow
  unsigned semantics end-to-end.
- LLVM 22/23: `hasTerminator()` migration, imported-target linking,
  native target datalayout, and an explicit LLVM 17...23 configure guard.
- Lexer symbol-token offsets, parser recursion depth limits with located
  errors, and a bundle of sema/codegen coherence gaps (call-arg
  conversions, block-scoped `defer`, float suffixes, slice validation,
  and more).

### Known limits

- No `main` arguments and no string formatting in the core language
  (the opt-in stdlib provides `text.from_int` / `io.print.print_int`);
  whole-project rebuilds only (stamp-based freshness, no per-file
  caching).
