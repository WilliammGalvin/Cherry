# Changelog

## Unreleased

### Added

- Pit language server (`orchard lsp`): JSON-RPC over stdio with
  `publishDiagnostics` (lexer, parser, and sema errors) and hover
  showing resolved function signatures and local types. No third-party
  JSON dependency; scripted in-process session tests.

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
