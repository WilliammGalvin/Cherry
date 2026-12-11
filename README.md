# Cherry

Cherry is a small compiled language and its build driver. The language is
**Pit**; the build system and CLI driver is **Orchard**.

```pit
extern fn puts(*u8 s): i32;

fn main(): i32 {
  puts("hello pit");
  return 0;
}
```

```
$ orchard build examples/print_hello
built examples/print_hello/build/print_hello
$ ./examples/print_hello/build/print_hello
hello pit
```

The same source also compiles to WebAssembly, where `extern fn`
declarations become host imports:

```
$ orchard build --target wasm32 examples/print_hello
$ node examples/print_hello/run-wasm.mjs examples/print_hello/build/print_hello.wasm
hello pit
[wasm] exit: 42
```
(`print_hello` returns 42, so the node host exits 42.)

## Requirements

- CMake 3.28+, a C++23 compiler (GCC 13+ or Clang 17+), `clang` and
  `wasm-ld` on `PATH` (used as link drivers), LLVM 17 through 23 dev
  files (configure rejects versions below 17 or 24 and above), and
  `node` 18+ (only for running wasm targets).
- The `orchard::dot` (`.orchard` files) and `petal::petal` (CLI) libraries
  are pinned to dotorchard v1.0.1 and petal v2.0.0. A checkout under
  `../dependencies/` is used when present but must match the pinned
  version (configure fails otherwise); otherwise they are fetched from
  GitHub automatically (needs network on first configure).

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
./build/tools/orchard --help
```

With no `-DCMAKE_BUILD_TYPE`, CMake leaves the build type empty (no
optimization or debug flags); use `Debug` for development and `Release`
for shipped binaries (CI tests `Release`). Treat warnings as errors
with `-DCHERRY_WARNINGS_AS_ERRORS=ON`.

Useful `orchard` commands (run from the repo root):

```sh
./build/tools/orchard check examples/print_hello   # manifest + modules
./build/tools/orchard build examples/print_hello   # native exe
./build/tools/orchard run examples/print_hello     # build if stale, then run
./build/tools/orchard run --target wasm32 examples/print_hello  # embedded node host
./build/tools/orchard build --target wasm32 examples/print_hello
./build/tools/orchard build --emit ir examples/print_hello   # dump LLVM IR
./build/tools/orchard build --dump-tokens --dump-ast examples/print_hello
./build/tools/orchard run --std stdlib/pit/std/src examples/hello_std
```

Rebuilds are stamp-based: a stamp beside each artifact records the
build flags (`--opt`/`--target`/`--std`/`--dump-ir`) and every compiled
input, so changing any of them (or deleting a source) rebuilds instead
of reporting "up to date". Sema runs in full before codegen on every
build.

## Editor support

`orchard lsp` runs a Pit language server over stdio (JSON-RPC with
`Content-Length` framing). Any editor that speaks LSP can use it:

```json
{
  "command": ["orchard", "lsp"]
}
```

It publishes diagnostics (lexer, parser, and type errors with source
positions) as you type, and answers hover requests with the resolved
signature or local type under the cursor.

## Layout

- `src/pit/` — the Pit compiler: `lex` → `parse` → `ast` → `sema` →
  `codegen` (LLVM), plus `driver/` which orchestrates file compilation.
- `src/orchard/` — project loading (`build.orchard` manifests via
  dotorchard) and the petal-based `orchard` CLI.
- `src/common/` — shared cursor, I/O (`source_manager`), and lexing
  primitives.
- `tests/` — twelve assert-based CTest binaries (`test_cursor`,
  `test_cli`, `test_io`, `test_lex`, `test_ast`, `test_parse`,
  `test_sema`, `test_driver`, `test_codegen`, `test_project`,
  `test_lsp`, `test_stdlib`), no external framework.
- `examples/` — thirteen runnable projects (see
  [examples/README.md](examples/README.md)), including `build_sys_test`
  (build-system fixture) and `print_hello` (C-interop demo, native + wasm).
- `stdlib/` — the Pit standard library, linked into builds only via the
  CLI: pass `--std stdlib/pit/std/src` so `@import` can resolve modules
  there. There is no implicit/default std root discovery (deferred
  design decision; manifests are still converted by the hand-written
  `from_value` in `manifest.hpp`).

See [AGENTS.md](AGENTS.md) for contributor notes: exact commands, target
conventions, and the current language subset.

## Status (v0.1.0)

Working end to end: functions, `extern fn`, params, locals with block
scoping, `if`/`else`, `while`/`for` with `break`/`continue`, integer and
float arithmetic, comparisons, short-circuit logic, strings and chars —
compiled to native executables and `wasm32-unknown-unknown` modules.
Unsigned arithmetic, comparisons, division, and conversions follow the
unsigned type's semantics. File-visibility (`public`/`private`) and
`const` locals are enforced by sema, and executables require
`fn main(): i32`.

Known limits: no `main` arguments (and `orchard run` does not forward
program arguments), whole-project rebuilds only (no per-file caching),
stdlib discovery is CLI-only via `--std` (see Layout above).
