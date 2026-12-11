# Changelog

## Unreleased

Remediation waves over the 0.1.0 base: petal v2.0.0 / dotorchard v1.0.1
pins, LLVM 17...23 support, frontend/LSP/sema/codegen hardening, and
orchard manifest/freshness/run fixes. The tree now has 12 CTest
binaries (including `test_lsp` and `test_stdlib`, which gates the exact
34-file std inventory).

### Added

- Pit language server (`orchard lsp`): JSON-RPC over stdio with
  `publishDiagnostics` (lexer, parser, and sema errors) and hover
  showing resolved function signatures and local types. No third-party
  JSON dependency; scripted in-process session tests. Hardened against
  malformed editor input, with UTF-16 positions and correct
  shutdown/exit lifecycle.
- Stdlib linked into builds via `--std <dir>` (CLI-only discovery; no
  implicit std root). CI builds the full std to IR and smoke-tests
  `hello`, `print_hello` (native + wasm), `hello_std`, and
  `std_modules`.

### Changed

- Manifest validation: `project` must be a single path component,
  `entry` an existing regular file under `source_dir`, and
  `source_dir` contained in the project root. Scan failures carry
  rendered diagnostics and are printed to stderr (exit 2 unchanged).
- Freshness is stamp-based (`<output>.stamp` records flags and every
  compiled input): `--opt`/`--std` changes, edited `@import`s, deleted
  sources, and missing `--dump-ir` sidecars all rebuild. Wasm `obj`/`ir`
  artifacts get `-wasm` infixes (`<project>-wasm.o`/`.ll`); the
  `--dump-ir` sidecar is `<output>.ll` appended.
- `orchard run` forwards signal deaths as `128 + signo` and never
  reports success when reaping a child fails.
- Sema runs before codegen on every build; file visibility and `const`
  locals are enforced, missing returns are errors, and executables
  require `fn main(): i32`.

### Fixed

- Unsigned comparisons, division, conversions, and literals now follow
  unsigned semantics end-to-end.
- LLVM 22/23: `hasTerminator()` migration, imported-target linking,
  native target datalayout, and an explicit LLVM 17...23 configure
  guard (CI matrices LLVM 22 and 23).
- Lexer symbol-token offsets, parser recursion depth limits with
  located errors, and a bundle of sema/codegen coherence gaps
  (call-arg conversions, block-scoped `defer`, float suffixes, slice
  validation, and more).

## 0.1.0 - 2026-12-01

First public release: one source file in, a runnable program out — on Linux
and in the browser.

### Added

- Pit language subset: `fn` and `extern fn` declarations, params, `const` /
  `var` locals with block scoping, `if` / `else`, `while` / `for` with
  `break` / `continue`, integer and float arithmetic, comparisons,
  short-circuiting `&&` / `||`, strings and chars, calls with int and
  pointer args. Types: `void`, `i32` / `i64` / `u32` / `u64` / `u8`, `bool`,
  `f32` / `f64`, `*T`.
- Two compile targets: native executables and `wasm32-unknown-unknown`
  modules (`build --target wasm32`). `extern fn` decls link libc natively
  and become `env` imports on wasm; every function is exported for the host.
- `orchard` CLI (petal-based): `check`, `build`, `run`, `--emit exe|obj|ir`,
  `--opt 0-3`, `--dump-tokens/--dump-ast/--dump-ir`, `--force`, `--target`,
  `--help`, `--version`.
- Build system: `build.orchard` manifests (dotorchard), mtime-based
  up-to-date skips, `entry` validation, `main` required for executables,
  `run` with exit-code forwarding (native directly, wasm via an embedded
  node host).
- Located diagnostics everywhere: `path:line:col` from sema (with notes)
  and codegen.
- Ten assert-based CTest binaries covering the lexer, parser, AST, sema,
  driver, codegen, project loading, and the CLI end to end.
- `--version` is single-sourced from the CMake project version.

### Known limits

- No `main` arguments, no struct types, generics, or imports; no string
  type or formatting; stdlib is sketches, not linked.
- Unsigned comparisons use signed predicates; whole-project rebuilds only.
