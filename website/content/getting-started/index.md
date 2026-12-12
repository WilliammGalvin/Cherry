---
id: index
title: Getting started
sidebar_label: Getting started
---

Build the compiler, run your first Pit program natively and as
WebAssembly, and know where to go next. This page is the short path;
the [Building Cherry](/generated/building-cherry) page has the full
requirements and options.

## Prerequisites

- CMake 3.28+ and a C++23 compiler (GCC 13+ or Clang 17+)
- LLVM 17–23 development files, with `clang` on your `PATH`
- `node` 18+ — only for running wasm32 targets
- `lld`/`wasm-ld` on `PATH` — only for linking wasm32 executables

First configure may fetch the `orchard::dot` and `petal::petal`
dependencies from GitHub (needs network), unless they are checked out
next to Cherry in `../dependencies/`.

## 1. Build Cherry

```sh
git clone https://github.com/WilliammGalvin/Cherry.git
cd Cherry
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
./build/tools/orchard --help
```

The test suite is twelve assert-based CTest binaries — no external
framework, no network. See [Building Cherry](/generated/building-cherry)
for the requirements behind each item above.

## 2. Run your first program

[Your first Pit program](/getting-started/first-program) walks through
`print_hello` end to end: an `extern fn` declaration of libc's `puts`,
a native build that exits 42, and the same source running as
WebAssembly through the embedded node host.

## 3. Browse the examples

`examples/` is a runnable collection — one feature per program, from
`hello` and `countdown` through structs, generics, optionals, error
unions, and the `--std` demos. Every example is a complete `orchard`
project:

```sh
./build/tools/orchard run examples/fizzbuzz
./build/tools/orchard run examples/hello_std --std stdlib/pit/std/src
```

The [example index](https://github.com/WilliammGalvin/Cherry/blob/develop/examples/README.md)
lists what each one shows and what it prints.

## 4. Where to go next

- [The Pit language](/generated/language-lexical-rules): literals,
  types, declarations, statements, expressions, and typing rules —
  then the [language tour](/generated/language-tour) for one program
  that uses most of it.
- [Compiler pipeline](/generated/compiler-pipeline): lex → parse →
  sema → codegen, targets, artifacts, and stamp-based freshness.
- [Orchard projects](/generated/orchard-projects): `build.orchard`
  manifests and the `check` / `build` / `run` commands.
- [Standard library](/generated/standard-library): the opt-in `--std`
  modules (`core`, `alloc`, `collections`, `text`, `io`, `os`, `sys`).

## Troubleshooting

- **wasm32 link fails with a `posix_spawn` / linker error:** `wasm-ld`
  is missing. Install `lld` so `wasm-ld` is on your `PATH`; native
  builds are unaffected.
- **`orchard run --target wasm32` cannot instantiate a stdlib
  example:** the embedded node host bridges only
  `env.puts`/`env.putchar`. Run `--std` examples natively, as
  [Your first Pit program](/getting-started/first-program) notes.
- **Problems building the compiler itself:** check your LLVM version
  is in the supported 17–23 range and that `clang`'s major version
  matches it — see [Building Cherry](/generated/building-cherry).
