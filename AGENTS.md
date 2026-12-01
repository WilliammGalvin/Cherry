# AGENTS.md — Cherry monorepo

CMake C++23 monorepo: `pit` (language compiler) + `orchard` (build driver).
Active work is on `dev/pit`. `README.md` is one line; CMake files are the source
of truth. `docs/` was removed (recreated elsewhere) — do not re-add prose docs
here.

## Build

- Requires LLVM (`src/pit/codegen/CMakeLists.txt` does `find_package(LLVM REQUIRED CONFIG)`).
- Requires `orchard::dot` (dot.orchard) and `petal::petal` (CLI). Root
  `CMakeLists.txt` uses `../dependencies/dotorchard` and `../dependencies/petal`
  when present (offline-friendly), else FetchContent from GitHub
  (`WilliammGalvin/dotorchard@v1.0.0`, `WilliammGalvin/petal@v0.3.0`).
- Configure once, rebuild incrementally (existing `build/` uses Unix Makefiles):
  - `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug`
  - `cmake --build build -j"$(nproc)"`
  - `ctest --test-dir build --output-on-failure`
- `include(CTest)` is at the root; `tests/CMakeLists.txt` registers 10 CTest
  binaries (no GTest, no network): cursor, cli, io, lex, ast, parse, sema,
  driver, codegen, project.
- Warnings are strict: `-Wall -Wextra -Wpedantic -Wconversion` via
  `cherry::options`. New code must be warning-clean, including implicit
  conversions. `-DCHERRY_WARNINGS_AS_ERRORS=ON` promotes to errors (CI uses
  it); sanitizer builds use clang (`-fsanitize=address,undefined`) because
  GCC's ASan runtime breaks petal's `constexpr` handler validation.
- Do not use `<print>` / `std::println`: Ubuntu 24.04 ships GCC 13, which
  lacks it. `printf` (see `cli.cpp`, `dump.cpp`) or petal's output helpers.
- On Fedora, local sanitizer builds mix ASan runtimes (system clang +
  static LLVM archives pull in GCC's `libasan`); run sanitizers in the
  Ubuntu container or CI instead — see `.github/workflows/ci.yml`, which is
  the supported matrix (Linux GCC/Clang Release, Clang sanitizers, install
  smoke test).
- `cmake_minimum_required(VERSION 3.28)` — FILE_SET HEADERS is used everywhere,
  so don't downgrade.
- `orchard --version` is single-sourced from the CMake project version
  (`CHERRY_VERSION` compile definition on `orchard::cli`); never hardcode
  it again.
- `build/`, `.cache/`, `Testing/` are gitignored build artifacts; never commit
  them.

## Targets & includes

- Alias convention: `cherry::options`, `common::*`, `pit::*`, `orchard::*`,
  plus external `orchard::dot` and `petal::petal`. Link aliases, never raw
  library names.
- Headers are exported via `FILE_SET HEADERS` with `BASE_DIRS src`, so include
  cross-module headers as `<common/io/source_manager.hpp>`,
  `<pit/lex/lexer.hpp>`, `<orchard/project/project.hpp>` — not relative paths.
- `pit::compiler` aggregates lexer + ast + parser + sema only. It does **not**
  include `pit::codegen` or `pit::driver` — link those explicitly when needed.
- `common::cursor` is a real INTERFACE target (predicates + cursor). `pit::lex`
  links `common::lexing common::cursor common::io`.
- `pit::driver` is built (`driver.cpp` + `emit.cpp` + `options.hpp`/`result.hpp`)
  and wraps the `run_lexer` → `run_parser` → codegen → clang pipeline over
  `common::io::source_manager`. `orchard build` drives it and writes
  `<root>/build/<project>`.
- CLI parsing is `petal::petal` (`orchard::cli` in `src/orchard/cli/`). petal
  configs are `constexpr` structs whose option/positional arrays must have
  static storage duration (`inline constexpr` at namespace scope in
  `cli.hpp`); a plain local `constexpr` array breaks the span. The CLI config
  header is shared by the binary and `test_cli`, so both exercise the same
  dispatch.
- Every library keeps a (usually empty) `debug/` subdir for future
  pretty-printers. Only `pit::lexer_debug` has content and it just re-exports
  `pit::lex` keyword helpers. Link debug targets from tools/tests only.

## Layout

- `src/common/` — `lexing/` (generic token/error), `cursor/` (span cursor +
  predicates), `io/` (block-allocator `source_manager`). The old hand-rolled
  `common/cli/` was deleted; CLI parsing is entirely `petal`.
- `src/pit/` — pipeline order: `lex` → `parse` → `ast` → `sema` → `codegen`,
  plus `driver/` (orchestrates lex/parse/codegen/link over files). Stage
  boundaries mirror the directories.
- `src/orchard/` — `project/` (manifest via `orchard::dot` + `.pit` discovery)
  and `cli/` (`cli.hpp` petal config + `cli.cpp` handlers, built as
  `orchard::cli`). The old hand-rolled `manifest/` lexer/parser were deleted;
  `.orchard` parsing is entirely `orchard::dot`.
- `tools/orchard.cpp` is just `return orchard::cli::run(argc, argv)`. The
  `check`/`build`/`run`/`lsp` commands live in `src/orchard/cli/`;
  `--help`, `<cmd> --help`, `--force`/`-f`, `--target <native|wasm32>`,
  `--emit <exe|obj|ir>`, `--opt <0-3>`, `--dump-tokens/--dump-ast/--dump-ir`,
  and `--version` come free from petal. `build` writes `<root>/build/<project>`
  (plus `.wasm`/`.ll`/`.o` for non-default emits), skips when the output is
  newer than the manifest + all sources ("up to date"), and `run` builds (if
  stale, native only — wasm runs via the embedded node host) then execs
  the binary, forwarding its exit code. `lsp` runs the Pit language server
  on stdio (see below).
- `tests/` — 11 executables + `support/test.hpp` (CHECK macros, no framework).
  Fixtures are inline or under temp dirs; the repo fixture is
  `examples/build_sys_test/`. `test_driver` includes a build-and-run case
  (`return 42` → exit 42); `test_codegen` checks IR text for `@main`;
  `test_cli` drives the real petal CLI (`help`/`--version`/`check`/`build`,
  output captured via streams).

## Pit language server

- `src/pit/lsp/` implements a JSON-RPC 2.0 server over stdio (`pit::lsp`,
  runnable as `orchard lsp`): full-sync `didOpen`/`didChange` with
  `publishDiagnostics`, `hover`, `shutdown`/`exit`. No third-party JSON —
  `json.{hpp,cpp}` is a hand-rolled value model, parser, and serializer.
- Diagnostics come straight from the real pipeline: lexer errors, parser
  errors, and sema diagnostics (converted to 0-based LSP ranges; the note
  level maps to Hint).
- Hover resolves identifiers and call targets recorded during sema body
  checking (`resolved_use` in `sema/check.hpp`, collected per document and
  kept alive with the document's `sema_context`); rendered as a ```pit
  code block, e.g. `extern fn puts(s: *u8): i32`.
- Positions are byte offsets (UTF-16-correct only for ASCII); documents are
  keyed by URI and re-analyzed wholesale on every change.
- `tests/test_lsp.cpp` drives `run(istream, ostream)` in-process with
  scripted sessions (no subprocesses): JSON round-trip, a broken-then-fixed
  file, hover on a call and on a definition, unknown-method handling.
- The driver binary is the client-tested path: probe it with piped JSON
  (`orchard lsp`), not the test harness, when behavior is in doubt.

## Orchard / dot.orchard gotchas

- Canonical manifest is `build.orchard` in the project root, dot syntax
  (`key = value;`, `table { ... }`). `orchard::dot::load_path` rejects any
  other extension, so `config.hpp` lists only `.orchard` — `build.orch` and
  `orchard.toml` are legacy and are **not** discovered.
- `orchard::project::scan()` loads via `dot::load_path`, converts with
  `from_value<project_manifest>` (`src/orchard/project/manifest.hpp`):
  `project` + `entry` required, `version` defaults to `0.0.1`, `source_dir`
  defaults to `src`, `author` (string) and `authors` (list) merge. Unknown keys
  are allowed. Then it recursively collects `*.pit` under `source_dir` and
  fails with `entry_not_found` unless `source_dir/entry` exists. `entry` is
  otherwise informational: linking keys off the `main` symbol, and the driver
  rejects `exe` output with no `main`.
- `pit::sema` runs in full on every build (`src/pit/sema/check.cpp`):
  signatures first, then body checking (declared-before-use with block
  scoping, call arity/argument compatibility, assignment and return
  compatibility, boolean conditions, loop discipline) — all reported as
  `path:line:col` diagnostics with notes. Codegen errors carry the same
  locations via `format_location`.
- `examples/` holds the runnable collection (see `examples/README.md` for the
  index: hello, countdown, fizzbuzz, factorial, fibonacci, floats, chars,
  multi, print_hello). `examples/build_sys_test/` is the canonical fixture
  (dot manifest + parseable `fn main(): void { ... }` files).
  `examples/pit/*.pit` and most of `stdlib/` still use `@import`/`try`/`!void`
  future syntax the current parser does not accept — don't use them as parse
  fixtures.
- `stdlib/pit/std/` has both legacy `orchard.toml` and canonical
  `build.orchard`. Only `build.orchard` is read.
- `pit::lex` keyword table + `token_type_to_str` live in
  `pit/lex/token_type.hpp` (`pit::lex` namespace). `pit::debug::lex` only
  re-exports them — don't add new keyword logic in debug headers.
- `pit::ast::tree` owns roots in `_roots` (`add_root`/`items`); `add_range`
  takes `span<T>` (mutable or const), `add` has `(tag, tok, node)` /
  `(tag, tok, node, node)` / `(tag, tok, extra, extra)` overloads, and
  `operator[]` returns a `node` by value. `node_id::root == node_id::none == 0`
  is intentional-ish; don't rely on distinguishing them.
- `codegen` (`src/pit/codegen/`) supports: top-level `fn` + `extern fn`
  decls, params, `const`/`var` locals with block scoping and shadowing,
  `=`/`op=` assignment, integer and float arithmetic, string literals
  (NUL-terminated globals), char literals, and `return`/expr statements;
  `if`/`else` with merge blocks, `while`/`for` loops with `break`/`continue`
  (for-steps run on `continue`). Types: `void`, `i32`/`i64`/`u32`/`u64`/`u8`,
  `bool`, `f32`/`f64`, `*T` (mixed int/float converts like C; unsigned
  comparisons use signed predicates — documented limitation). One LLVM
  module per whole program: `generate` takes all translation units,
  declares every function first (so cross-file calls resolve), then emits
  bodies — string globals get program-unique names. Two codegen targets:
  native (host triple) and
  wasm32 (`wasm32-unknown-unknown` + canonical datalayout, via `build
  --target wasm32`). The wasm link is `clang -nostdlib --no-entry
  --export-all --allow-undefined`, so `extern fn` decls become `env` imports
  and every function is exported; `examples/print_hello/run-wasm.mjs` is the
  minimal node host. Unsupported constructs (e.g. `if`/`while`,
  comparisons, unknown names) are clean `user_errors`, not crashes. No sema
  runs before codegen yet; no `dynamic_cast`/RTTI-dependent code (LLVM is
  `-fno-rtti`). Emit kinds: `ir` writes `.ll`, `obj`/`exe` go through
  `clang -x ir` in `emit.cpp` (wasm appends `.wasm` to the output name).
  Runnable C-interop demo:
  `examples/print_hello/` (`extern fn puts`, params, locals, stdout).
