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

fn main(): i32 {
  puts("hello pit");
  return 0;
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
signature or local type under the cursor. Neovim users: a shipped
filetype/syntax/LSP setup lives in
[editors/nvim](editors/nvim/README.md).

Editor integrations live under [`editors/`](editors/): the
[VS Code extension](editors/vscode/) (TextMate highlighting plus an LSP
client) and the Neovim pack in [`editors/nvim/`](editors/nvim/) — see
each one's README for install steps.

## Layout

- `src/pit/` — the Pit compiler: `lex` → `parse` (+AST) → `sema` →
  `codegen` (LLVM), plus `driver/` and the `lsp/` language server.
- `src/orchard/` — project loading (`build.orchard` manifests via
  dotorchard) and the petal-based `orchard` CLI.
- `src/common/` — shared cursor, I/O (`source_manager`), and lexing
  primitives.
- `tests/` — assert-based CTest binaries, no external framework.
- `examples/` — a runnable collection, one feature per program (see
  `examples/README.md` for the index); `build_sys_test` is the
  build-system fixture and `print_hello` is the C-interop demo.
- `stdlib/pit/std/` — the Pit standard library (`core`, `alloc`,
  `collections`, `text`, `io`, `os`, `sys`), selected with `--std`.

See [AGENTS.md](AGENTS.md) for the project's identity, principles, exact
commands, and target conventions.

## Status (v0.1.0)

Exercised by the tests and examples on the current development branch:
functions and `extern fn` C interop, params and locals with block scoping,
`if`/`else`, `while`/`for` with `break`/`continue`, integer and float
arithmetic, comparisons and short-circuit logic, strings and chars,
modules via `@import`, structs with `impl` blocks and methods, generics,
optionals, and error unions (`try`, `defer`, `errdefer`) — compiled to
native executables and `wasm32-unknown-unknown` modules, with the standard
library available through `--std`.

Known limits: builds are whole-project rebuilds driven by the stamp file
(stamp-based freshness, no per-file caching), and the standard library is
opt-in rather than linked by default. As a v0.1.0
project with no legacy-compatibility constraints, expect the language and
build surface to keep changing — deliberately, and in the open.

## License

Cherry uses a split license (following the Hare language model): the
compiler, driver, and tools are GPL-3.0-only, while the Pit standard
library is MPL-2.0 — you can link it into programs under any terms, but
modifications to Cherry itself, and to the stdlib, stay open. Programs
written in Pit may be distributed under any terms. See [LICENSE](LICENSE)
for the full texts.
