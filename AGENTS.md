# AGENTS.md — Cherry monorepo

CMake C++23 monorepo: `pit` (language compiler) + `orchard` (build driver).
`develop` is the mainline branch (`origin/HEAD` -> `origin/develop`); feature
work happens on separate worktree branches. There is no `dev/pit` branch (it
survives only as a stale CI trigger). CMake files are the source of truth.
`docs/` was removed (recreated elsewhere) — do not re-add prose docs here.
In-repo user documentation lives in the root `README.md` (plus per-area
READMEs under `examples/`, `editors/`, and `stdlib/`); keep those accurate
instead of recreating `docs/`.

## Identity

Cherry is William Galvin's long-term passion project and an expression of him
as a developer: creative but professional, real high-complexity systems work
by a low-latency/systems developer — not a toy, and not a generic accumulation
of features. It is a curated experience, in the spirit of Omarchy: designed
first with William's taste in mind, coherent and opinionated, and meant to be
clever, unique and fun while being used for real projects. William is
currently the sole contributor and curator. Cherry is public, though, and is
intended to grow a public repository system that invites others to contribute
ecosystem content around the language.

Origins: Cherry began as William's first language project in high school and
made little progress. It returned at the end of his second year of university
as a transpiler from simple syntax to C, compiled with Clang, and grew into a
compiler through incremental work at each stage. The pipeline made it
possible to build the language piece by piece, and William grew to love both
that process and the study of programming languages. This story is the
inspiration that should shape future documentation, the website and the
README (the in-repo `README.md` at the root; see above on `docs/`).

Principles that should guide future work:

- Freedom from legacy: no legacy compatibility — ever. This is permanent
  policy, not a phase: do not add compatibility shims, migration paths, or
  deprecation cycles for superseded behavior. Redesign freely instead.
- Piece-by-piece growth: build in stages that stay runnable, as the
  transpiler grew into the compiler — no big-bang rewrites.
- Smallness over completeness: keep the features William enjoys from the
  languages he has encountered through passion projects and deliberate
  learning, and leave out the ones he does not. The ecosystem is shaped
  around what he thinks works best.
- A coherent first-party ecosystem: Pit and Orchard develop together with
  `petal` and `dotorchard`; `dotorchard` is intended to become Cherry's
  first-class configuration format in the future (`build.orchard`).
- Interop and portability: C interop (`extern fn`) and native + wasm32
  targets are defining capabilities, not afterthoughts.

Naming and visuals: the names already in use — Cherry (the whole), Pit (the
language), Orchard (the build driver), petal (the CLI library) — set a
direction future ecosystem names should fit, where natural and professional
rather than cute. Visual identity (palette, logo, typography) is open and
undecided: do not present invented visuals as settled.

## Build

- Supported LLVM range is 17...23 (`src/pit/codegen/CMakeLists.txt` guards
  `find_package(LLVM REQUIRED CONFIG)`; CI matrices LLVM 22 and 23).
- Requires `orchard::dot` (dot.orchard) and `petal::petal` (CLI). Root
  `CMakeLists.txt` uses `../dependencies/dotorchard` and `../dependencies/petal`
  when present (offline-friendly; local checkouts must match the pins),
  else FetchContent from GitHub (`WilliammGalvin/dotorchard@v1.0.1`,
  SHA `e03e50ee`; `WilliammGalvin/petal@v2.0.0`, SHA `a8fd61b`).
- Configure once, rebuild incrementally (existing `build/` uses Unix Makefiles):
  - `cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug`
  - `cmake --build build -j"$(nproc)"`
  - `ctest --test-dir build --output-on-failure`
- `include(CTest)` is at the root; `tests/CMakeLists.txt` registers 12 CTest
  binaries (no GTest, no network): cursor, cli, io, lex, ast, parse, sema,
  driver, codegen, project, lsp, stdlib.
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
- Documentation site: `website/` (Docusaurus, hosted on Vercel at
  cherry.williamgalvin.me, production branch `develop`). Long-form pages
  are generated from the root `README.md` by
  `website/scripts/sync-readme.mjs` on prebuild/prestart into
  `website/content/generated/` (gitignored) — edit the README, never the
  generated pages. Build-check locally with `npm --prefix website ci`
  and `npm --prefix website run build` (broken links throw); the
  `Website` workflow build-checks PRs/pushes, Vercel deploys.

## Targets & includes

- Alias convention: `cherry::options`, `common::*`, `pit::*`, `orchard::*`,
  plus external `orchard::dot` and `petal::petal`. Link aliases, never raw
  library names.
- Headers are exported via `FILE_SET HEADERS` with
  `BASE_DIRS ${PROJECT_SOURCE_DIR}/src`, so include
  cross-module headers as `<common/io/source_manager.hpp>`,
  `<pit/lex/lexer.hpp>`, `<orchard/project/project.hpp>` — not relative paths.
- `pit::compiler` aggregates lexer + ast + parser + sema only. It does **not**
  include `pit::codegen`, `pit::driver`, or `pit::lsp` — link those explicitly
  when needed. (Nothing in-tree links `pit::compiler`; tests link stages
  directly.)
- `common::cursor` is a real INTERFACE target (predicates + cursor). `pit::lex`
  links `common::lexing common::cursor common::io`.
- `pit::driver` is built (`driver.cpp` + `sema.cpp` + `emit.cpp` + `dump.cpp`;
  headers `driver.hpp`/`options.hpp`/`result.hpp`) and wraps lex → parse +
  `@import` expansion → whole-program sema (`analyze_all`) → codegen → LLVM
  opt → clang over `common::io::source_manager`. `orchard build` passes the
  scanned inputs and an explicit output `<root>/build/<project>`; the
  standalone driver API derives its output from the first input instead.
  `exe` output requires `fn main(): i32` — checked post-codegen on the
  LLVM return type only; `main` parameters are not inspected, and
  `orchard run` supplies none (native `argc == 1`).
- CLI parsing is `petal::petal` (`orchard::cli` in `src/orchard/cli/`). petal
  configs are `constexpr` structs whose option/positional arrays must have
  static storage duration (`inline constexpr` at namespace scope in
  `cli.hpp`); a plain local `constexpr` array breaks the span. The CLI config
  header is shared by the binary and `test_cli`, so both exercise the same
  dispatch.
- Some libraries keep a `debug/` subdir for future pretty-printers, mostly
  empty placeholders (`common/io`, `pit/{ast,parse,sema,codegen}`;
  `pit/driver/debug` is orphaned — never added as a subdirectory). Only two
  have content: `pit::lexer_debug` re-exports `pit::lex` keyword helpers, and
  `common::lexing_debug` pretty-prints `lex_error` (caret rendering). Link
  debug targets from tools/tests only (currently nothing does).

## Layout

- `src/common/` — `lexing/` (generic token/error), `cursor/` (span cursor +
  predicates), `io/` (block-allocator `source_manager`). The old hand-rolled
  `common/cli/` was deleted; CLI parsing is entirely `petal`.
- `src/pit/` — pipeline order: `lex` → `parse` (produces the AST; there is no
  separate AST stage) → `sema` → `codegen`, plus `driver/` (orchestrates
  lex/parse/`@import` expansion/sema/codegen/opt/link over files) and `lsp/`
  (the language server, `pit::lsp`). Stage boundaries mirror the directories.
- `src/orchard/` — `project/` (manifest via `orchard::dot` + `.pit` discovery),
  `cli/` (`cli.hpp` petal config + `cli.cpp` handlers, built as
  `orchard::cli`), plus `config.hpp` (manifest filename/extension constants —
  see the gotcha below on the extension list being unused). The old
  hand-rolled `manifest/` lexer/parser were deleted; `.orchard` parsing is
  entirely `orchard::dot`.
- `tools/orchard.cpp` is just `return orchard::cli::run(argc, argv)` (built as
  `orchard`). The `check`/`build`/`run`/`lsp` commands live in
  `src/orchard/cli/`; petal supplies help/`--help`, `<cmd> --help`,
  `--version`, and dispatch, but every option is declared and parsed in
  `cli.hpp`/`cli.cpp`: `build` takes `--force`/`-f`,
  `--target <native|wasm32>`, `--emit <exe|obj|ir>`, `-O`/`--opt <0-3>`,
  `--dump-tokens/--dump-ast/--dump-ir`, and `--std <dir>`; `run` takes only
  `--force`/`-f`, `--target`, `--std` (always exe, O0, no dumps); `check` and
  `lsp` take no options. `build` writes `<root>/build/<project>` (native
  `.o`/`.ll` for obj/ir; wasm32 exe `.wasm`, wasm obj `-wasm.o`, wasm ir
  `-wasm.ll`), skips as "up to date" by stamp: `<output>.stamp` records
  target/emit/opt/std root/`--dump-ir`/sidecar plus manifest and every
  compiled input's path + mtime, so flag changes, edited or deleted
  `@import`/`--std` inputs, and a missing `--dump-ir` sidecar all rebuild.
  Residual holes: no tool version in the stamp, `--dump-tokens`/`--dump-ast`
  are not keys, and creating a new file that shadows an `@import` is
  invisible, and
  `run` builds if stale (either target), then fork/execs native (no args) or
  runs wasm32 via an embedded temp node shim (bridges only
  `env.puts`/`env.putchar`), forwarding exit status (signal → 128 + signo).
  `lsp`
  runs the Pit language server on stdio (see below).
- `tests/` — 12 executables + `support/test.hpp` (CHECK macros, no framework).
  Fixtures are inline, under temp dirs, or `examples/build_sys_test/`.
  `test_driver` includes build-and-run cases across the language (control
  flow, structs/methods/generics, optionals, error unions/`defer`, pointers/
  casts, globals/`@size_of`, extern `puts` stdout, wasm magic) plus
  sema-failure and stop-after-stage cases. `@import` expansion is covered
  (`test_compiled_inputs_and_naming` checks `compiled_inputs` naming),
  including real `--std` `std_root` resolution (`test_std_import_runs`
  sets `opts.std_root` to the canonical stdlib and runs `min<i32>` → 40;
  `test_cli` additionally uses `--std` as a freshness key).
  `test_codegen` checks IR text (`@main`, unsigned/float promotion, global
  and slice-layout validation, native datalayout/`@size_of`); `test_cli` drives the real
  petal CLI (`help`/`--version`/unknown/`check`/`build` variants/`run`
  incl. wasm32-under-node; petal streams via `ostringstream` plus fd-1
  capture for handler `printf`); `test_stdlib` lex/parses the canonical
  stdlib tree.

## Pit language server

- `src/pit/lsp/` implements a JSON-RPC 2.0 server over stdio
  (`pit::lsp::run(istream, ostream, version)`, runnable as `orchard lsp`):
  `initialize` (full sync; hover, definition, references, documentSymbol
  providers; completion with triggerCharacters `["."]`; `serverInfo`
  "pit-lsp"/version) / `initialized`, full-sync `didOpen`/`didChange`
  (all changes applied in order, last valid text wins) / `didClose`
  (publishes clearing diagnostics, then erases the doc) with
  `publishDiagnostics`, `hover`, `definition`, `references`,
  `documentSymbol`, `completion`, `shutdown`/`exit`; unknown requests get
  `-32601`. Lifecycle: anything but `exit` before `initialize` gets
  `-32002`, requests after `shutdown` get `-32600`, and `run()` returns 0
  only after shutdown+exit (1 on EOF/`exit` alone), with a 16 MiB
  Content-Length cap. No third-party JSON — `json.{hpp,cpp}` is a
  hand-rolled value model, parser, and serializer.
- Analysis is whole-program per project group, mirroring the driver: open
  buffers are grouped by nearest `build.orchard` ancestor (else workspace
  root, else own directory; non-`file:` documents stay single-file and
  never follow imports), each group gets one shared `sema_context`, and
  `@import`s are followed within the group (unopened files load from disk
  on demand; buffer text wins; cycles dedupe). A lex failure publishes
  only the lex error for that unit, a parse failure pre-empts sema for
  that unit only (other units still analyze), a missing import is a
  per-importer diagnostic that does not stop the rest, and any sema
  (signature-phase) error pre-empts body checking — hence all hover/
  definition/references/completion resolutions — group-wide. Ranges are
  0-based; severity maps error → 1, warning → 2, note → Information (3).
  The stdlib resolves from `initializationOptions.stdRoot` if given,
  else by searching workspace/file ancestors for `stdlib/pit/std/src`;
  the first discovered root is cached session-wide (not per group).
- Hover matches tokens recorded during sema body checking (`resolved_use`
  in `sema/check.hpp`: fn definitions, params, locals/globals, fields,
  methods, calls, captures); detail strings are copied into per-unit
  resolutions and rendered as a ```pit code block, e.g.
  `extern fn puts(s: *u8): i32`, plus any `///`/`/** */` doc comment
  attached to the target fn/struct (methods included; constants/fields
  get no doc even when documented). Definition/references resolve through
  the same records (`def`/`def_file`/`def_token` identity, incl.
  declaration-token requests for locals); document symbols are
  hierarchical (methods nested under their struct, `const`/`static` =
  kind 14) with `range == selectionRange == name-token range`; completion
  is a textual v1 (member access incl. call-result receivers; generic-call
  and indexing receivers return nothing; bare context = 25 keywords +
  visible defs + enclosing params/locals, block-insensitive, no captures;
  items unfiltered/unsorted, client filters).
- Positions convert between byte offsets and UTF-16 code units in both
  directions; documents are keyed by URI and re-analyzed wholesale on
  every change.
- `tests/test_lsp.cpp` drives `run(istream, ostream, version)` in-process
  with scripted sessions (no subprocesses): JSON round-trip,
  initialize/shutdown/exit lifecycle and codes, a broken-then-fixed file,
  hover on a call and on a definition (incl. docstrings and UTF-16),
  definition/references/documentSymbol/completion, multi-file and
  per-project-group analysis, selective-import privacy, stdRoot
  resolution, load-on-demand of unopened files, unknown-method handling.
- Probe the `orchard lsp` binary with piped JSON when behavior is in doubt,
  not just the test harness.

## Orchard / dot.orchard gotchas

- Canonical manifest is `build.orchard` in the project root, dot syntax
  (`key = value;`, `table { ... }`). Discovery scans the root only for stem
  `build` (`config::project_manifest_filename`) with a hardcoded `.orchard`
  extension in `project.cpp` — `config::project_manifest_extensions` lists
  only `.orchard` but is currently unused, and `orchard::dot::load_path`
  rejects any other extension. `build.orch` and `orchard.toml` are legacy
  and are **not** discovered. Manifests must carry the `@orchard` directive
  (first line), which `project::scan()` resolves via a custom resolver to
  the tool-owned schema embedded at configure time from
  `src/orchard/project/build.schema.orchard` (generated header, no sibling
  schema per project); no directive (and no sibling schema) fails closed as
  `manifest_parse_error`, while schema/content failures are
  `manifest_invalid`.
- `orchard::project::scan()` loads via
  `dot::load_model_all<project_manifest>` with the `@orchard` resolver
  (directive → embedded schema validation → `from_value_all` conversion;
  all diagnostics aggregated and rendered, warnings to stderr), over the
  `from_value`/`from_value_all` pair in
  `src/orchard/project/manifest.hpp` (shared field reader + scalar
  validation):
  `project` + `entry` required, `version` defaults to `0.0.1`, `source_dir`
  defaults to `src`, a non-empty `author` (string) merges before `authors`
  (list). Unknown keys are allowed. Then it recursively collects sorted
  `*.pit` under `source_dir` into a single module and fails with
  `entry_not_found` unless `source_dir/entry` exists. `entry` is otherwise
  informational: linking keys off `fn main(): i32`, which the driver
  requires for `exe` output.
- `pit::sema` runs in full on every `orchard build`/`run` (in driver
  `compile`, before codegen; `orchard check` only scans/prints the manifest,
  and the LSP mirrors this whole-program pass per project group): `driver/sema.cpp` collects all
  files' top-level decls into one shared module scope, validates selective
  `@import`s, resolves signatures (structs/impls/aliases/globals), then
  checks bodies per file only if no errors so far. Body checking covers
  declared-before-use locals with block scoping/shadowing (top-level names
  are program-wide), call/method/generic arity + argument compatibility
  (generic types substituted, placeholders otherwise permissive), struct
  fields/literals, assignment/return/literal compatibility, `none`/
  `error.X` acceptance, optionals (`?T`, `??`, if-let, while-let), error
  unions (`!T`, `try`), `as` casts, `&`/`*`/index/field access (auto-deref),
  `@size_of`, pointer arithmetic, boolean conditions, and loop discipline —
  all as `path:line:col` diagnostics with notes. Generic static calls,
  generic methods on generic structs, and qualified type paths (`mod.Type`)
  are rejected. `public`/`private` blocks are enforced (at most one braced
  block of each kind per file — lone `public`/`private` prefixes are not
  counted by the parser's block counters, so multiple lone prefixes are
  possible): same-file use is always allowed, cross-file references,
  methods, and selective `@import`s require `public` (`check_visible`/
  `method_visible` in `check.cpp`, `_check_visible` in `resolve.cpp`,
  driver selective-import validation); struct fields are unchecked, a
  selective import is only checked for existence/publicness (not bound to
  the named module path), and `@import` presence does not gate name use
  (shared scope). `mod.name` still falls back to the bare global when the
  base is neither a local nor a struct/fn name. Diagnostic columns count
  bytes; sema emits no warnings (unused locals/params/imports are
  silent). Codegen errors carry the same locations via `format_location`.
  `try` does not cross-check its payload against the enclosing
  function's success type (annotated bindings convert, direct mismatched
  returns are rejected at the return check). `const` is enforced through
  field/index/deref chains rooted at a non-pointer const local (a const
  pointer binding still aliases a mutable pointee), and pointer `==`/`!=`
  requires equal pointee types (generic placeholders exempt).
- `examples/` holds the runnable collection (see `examples/README.md` for the
  index: hello, countdown, fizzbuzz, factorial, fibonacci, floats, chars,
  multi, print_hello — plus `hello_std`, `std_demo`, `std_modules`, which
  need `--std stdlib/pit/std/src`). `examples/build_sys_test/` is the
  canonical fixture (dot manifest + parseable `fn main(): i32 { return 0; }`
  with unused `void` foo/bar helpers). `@import`/`?T`/`!T`/`try`/`let` now
  parse, but `examples/pit/*.pit` sketches still don't all build (qualified
  type paths like `text.string`, `!!` unwrap, `let sum: 64`) — check before
  using them as fixtures.
- `stdlib/pit/std/` is the canonical Pit stdlib: only `build.orchard`
  (project `std`, entry `src/lib.pit`; the legacy `orchard.toml` was
  removed) plus 34 `.pit` files under `src/` (`core`, `alloc`, `collections`,
  `text`, `io`, `os`, `sys`), annotated with at most one `public {}` (and
  `private {}` where used) per file — enforced (see sema bullet).
  It is selected with `--std stdlib/pit/std/src`, not linked by default;
  `test_stdlib` lex/parses the tree (parse-only gate — full sema/codegen is
  exercised via `orchard build stdlib/pit/std --emit ir` and the `--std`
  demos).
- `pit::lex` keyword table + `token_type_to_str` live in
  `pit/lex/token_type.hpp` (`pit::lex` namespace; includes `public`/`private`,
  `struct`/`impl`, `let`, `static`, `try`/`errdefer`/`defer`, `error`, `as`,
  `type`, plus `none`/`true`/`false` literals — there is no `var` keyword).
  `pit::debug::lex` only re-exports them — don't add new keyword logic in
  debug headers. Only `@import`/`@size_of` are specialized directives; any
  other `@word` lexes as a generic `directive` token the parser rejects
  (there is no `@module`).
- `pit::ast::tree` owns roots in `_roots` (`add_root`/`items`); the primary
  `add(tag, main, node_data = {}, flags = 0)` plus `(tag, tok, node)` /
  `(tag, tok, node, node)` / `(tag, tok, extra, extra)` overloads all take
  optional `node_flags` (read separately via `flags(id)`; `operator[]`
  returns a `node` by value excluding flags), and `add_range` takes
  `span<T>` (mutable or const). Also available: `add_extra`/`extra<T>`/
  `range`/`data_range`/`lhs_extra`/`rhs_extra` and `set_tag`/`set_data`/
  `add_flags`. `node_id::root == node_id::none == 0` is intentional-ish;
  don't rely on distinguishing them. Node tags/extra structs now cover
  structs/impls/generics/optionals/error unions/imports/`let`/`defer` etc.;
  several tags are reserved/dead (`type_path`, `unwrap`, `catch_expr`,
  `directive`, `invalid`, the `assign_*` family — `op=` is built from
  `add`/`sub`/... nodes) — check before using one.
- `codegen` (`src/pit/codegen/codegen.cpp`): `generate` takes all units
  into one LLVM module — pass 0 registers structs/impls/aliases/
  `const`/`static` globals/error sets, pass 1 declares non-generic
  `fn`/`extern fn`, pass 2 emits bodies (for-steps run on `continue`),
  passes 3–4 lazily emit impl methods and generic instantiations (generic
  structs, generic fns, receiver generic methods on non-generic impls;
  mangled `name$T` / `pit.Name<T>`). Supports struct decls/literals/field
  access (auto-deref), methods + static `Type.m()`/`V<T>.m()` calls,
  `Type name`/`const`/`let` locals (block-scoped, shadowing — no `var`
  keyword), `=`/`op=` to locals/globals/fields/index/deref, int/float/
  pointer arithmetic, comparisons + short-circuit `&&`/`||`, `as` casts,
  `@size_of`, string literals (NUL-terminated `__str_N` globals; a literal
  targeting std `slice<u8>` lowers to `{ptr, len}`), char literals,
  `if`/`else` + if-let, `while`/`while-let`/`for` with `break`/`continue`,
  optionals (`?T`, `none`, `??` incl. `?? return/break/continue`), error
  unions (`!T`, `error.X`, `try`), and block-scoped `defer`/`errdefer`
  (LIFO at block exit/return/break/continue; `errdefer` also on error
  propagation through the block). Types:
  `void`, `bool`, `i8`–`i128`/`u8`–`u128` (signed/unsigned share LLVM
  widths), `isize`/`usize`, `f32`/`f64`, `error`, `*T`/`T*`, `T[N]`
  (postfix — `[N]T` does not parse),
  structs/aliases, `?T`, `!T` (mixed int/float converts like C; unsigned
  comparisons, division, conversions, and literals follow unsigned
  semantics). Generic mangling labels are signedness/width-exact from
  Pit type-argument nodes at call sites (`type_node_label`; struct keys
  carry arg unsigneds+labels) — residual: pointer/array element
  signedness reached only through generic-parameter substitution labels
  less precisely. No
  slicing syntax — stdlib uses a `slice<T>` struct + `sub()` method.
- Codegen targets/emit: native (host triple) and wasm32
  (`wasm32-unknown-unknown` + canonical datalayout, via `build --target
wasm32`). `emit.cpp` links via `clang -x ir` (`ir` writes `.ll`; wasm exe
  adds `-nostdlib -Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined`,
  so `extern fn` decls become `env` imports and every function is exported;
  the `obj` path omits those flags). Sema has already rejected errors
  first; remaining codegen failures (generic static calls, generic methods
  on generic structs, unbindable pointer element types, unknown
  names/methods/fields) are located `user_errors` via `format_location`,
  not crashes — note direct `test_codegen` calls bypass sema. No
  `std::dynamic_cast` anywhere (`-fno-rtti` on `pit_codegen` only, and only
  when LLVM was built without RTTI; LLVM's own `dyn_cast` is used freely).
  Runnable C-interop demo: `examples/print_hello/` (`extern fn puts`,
  params, locals, stdout; `run-wasm.mjs` is its node host).
