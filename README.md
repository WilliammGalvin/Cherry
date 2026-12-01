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
$ node examples/print_hello/run-wasm.mjs build/print_hello.wasm
```

## Requirements

- CMake 3.28+, a C++23 compiler (GCC 13+ or Clang 17+), `clang` on `PATH`
  (used as the link driver), LLVM 22 dev files, and `node` 18+ (only for
  running wasm targets).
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
./build/tools/orchard build --target wasm32 examples/print_hello
./build/tools/orchard build --emit ir examples/print_hello   # dump LLVM IR
./build/tools/orchard build --dump-tokens --dump-ast examples/print_hello
```

Treat warnings as errors with `-DCHERRY_WARNINGS_AS_ERRORS=ON`.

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
- `tests/` — ten assert-based CTest binaries, no external framework.
- `examples/` — `build_sys_test` (build-system fixture) and `print_hello`
  (C-interop demo, native + wasm).
- `stdlib/` — early standard library sketches (not yet linked into builds).

See [AGENTS.md](AGENTS.md) for contributor notes: exact commands, target
conventions, and the current language subset.

## Status (v0.1.0)

Working end to end: functions, `extern fn`, params, locals with block
scoping, `if`/`else`, `while`/`for` with `break`/`continue`, integer and
float arithmetic, comparisons, short-circuit logic, strings and chars —
compiled to native executables and `wasm32-unknown-unknown` modules.

Known limits: no `for`-style beyond C-style init/cond/step, no `main`
arguments, unsigned comparisons use signed predicates, whole-project
rebuilds only (no per-file caching), stdlib not linked yet.
