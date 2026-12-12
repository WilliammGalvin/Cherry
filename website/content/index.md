---
slug: /
title: Welcome
sidebar_label: Welcome
---

<div className="cherry-hero">

<div className="cherry-eyebrow">Pit language · Orchard build driver · Native + wasm32</div>

# A small compiled language, grown piece by piece.

Cherry is a small compiled language and its build driver, curated by
William Galvin as a long-term passion project. The language is **Pit**;
the build system and CLI driver is **Orchard**. Pit compiles to native
executables and to `wasm32-unknown-unknown`, with C interop through
`extern fn` as a defining capability, not an afterthought.

<div className="cherry-cta-row">

<a className="button button--primary button--lg" href="/getting-started/">Get started</a>

<a className="button button--secondary button--lg" href="/generated/language-tour">Take the language tour</a>

</div>

</div>

<div className="cherry-hero-code">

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

```sh
$ ./build/tools/orchard build examples/print_hello
built examples/print_hello/build/print_hello
$ ./examples/print_hello/build/print_hello
hello pit
$ echo $?
42
```

</div>

<div className="cherry-features">

<div className="cherry-feature-card">

### Pit, the language

Structs and impls, generics, optionals, error unions with `try` and
`defer`, pointers and casts — a small, deliberate feature set,
[type-checked whole-program](/generated/language-typing-rules) before
any code is generated.

[Read the language reference](/generated/language-lexical-rules)

</div>

<div className="cherry-feature-card">

### One pipeline, two targets

Lex → parse → sema → LLVM codegen → `clang`. The same source builds
a native executable or a `wasm32-unknown-unknown` module where
`extern fn` declarations become `env` host imports.

[See the compiler pipeline](/generated/compiler-pipeline)

</div>

<div className="cherry-feature-card">

### Orchard, the build driver

Projects are `build.orchard` manifests, validated against an embedded
schema. `orchard check`, `build`, and `run` handle discovery,
stamp-based freshness, and exit-code forwarding — CLI parsing by
[petal](https://petal.williamgalvin.me).

[Manifests and commands](/generated/orchard-projects)

</div>

</div>

## How Cherry is put together

<div className="cherry-pipeline">

<div className="cherry-pipeline-stage">

**Lex** — tokens, literals, doc comments

</div>

<div className="cherry-pipeline-arrow" aria-hidden="true">→</div>

<div className="cherry-pipeline-stage">

**Parse** — Pit source to AST

</div>

<div className="cherry-pipeline-arrow" aria-hidden="true">→</div>

<div className="cherry-pipeline-stage">

**Sema** — whole-program checks

</div>

<div className="cherry-pipeline-arrow" aria-hidden="true">→</div>

<div className="cherry-pipeline-stage">

**Codegen** — one LLVM module

</div>

<div className="cherry-pipeline-arrow" aria-hidden="true">→</div>

<div className="cherry-pipeline-stage">

**Link** — `clang`, native or wasm32

</div>

</div>

Orchard drives the whole pipeline over `source_dir/**/*.pit` plus
`@import` expansions, optimizes in-process at `-O1`–`-O3`, and links
through `clang -x ir`. [The pipeline in full](/generated/compiler-pipeline)
covers targets, artifact names, and stamp-based freshness.

## From clone to running program

<ol className="cherry-steps">

<li>

**Build Cherry** — CMake, LLVM, `ctest`. Full requirements on the
[Building Cherry](/generated/building-cherry) page.

</li>

<li>

**Run `print_hello`** — native, then as WebAssembly through the
embedded node host. Step by step in
[Your first Pit program](/getting-started/first-program).

</li>

<li>

**Read the tour** — one verified program using externs, generics,
optionals, error unions, and block-scoped `defer`.

</li>

</ol>

## Explore the documentation

<div className="cherry-features">

<div className="cherry-feature-card">

### Getting started

Prerequisites, the first build, your first program, and
troubleshooting — the short path from clone to running code.

[Start here](/getting-started/)

</div>

<div className="cherry-feature-card">

### The Pit language

Programs and modules, literals, types, declarations, statements,
expressions, typing rules, and what Pit deliberately does not have.

[Language reference](/generated/language-lexical-rules)

</div>

<div className="cherry-feature-card">

### Compiler and Orchard

The pipeline and diagnostics, targets and artifacts, `build.orchard`
manifests, and every `orchard` command and option.

[Compiler pipeline](/generated/compiler-pipeline)

</div>

<div className="cherry-feature-card">

### Standard library and editors

The opt-in `--std` modules, and the language server: diagnostics,
hover with docstrings, definition, references, symbols, completion.

[Standard library](/generated/standard-library) · [Editors and LSP](/generated/editor-support)

</div>

</div>

## One ecosystem, three names

Cherry is the whole project; Pit and Orchard are its two halves, and
the same naming extends to the libraries underneath them:
[dot.orchard](https://dotorchard.williamgalvin.me) is the configuration
format `build.orchard` manifests are written in, and
[petal](https://petal.williamgalvin.me) is the CLI library behind
`orchard` itself. The Pit standard library — `core`, `alloc`,
`collections`, `text`, `io`, `os`, `sys` — is opt-in via `--std`
rather than linked by default.

## Where it came from

Cherry began as William's first language project in high school and
returned years later as a simple Pit-to-C transpiler, then grew piece
by piece into a compiler. That origin sets its principles: freedom
from legacy compatibility, runnable growth one stage at a time, and
smallness over completeness — keep the features worth keeping, leave
out the rest.

<div className="cherry-cta-band">

### Build it yourself

Clone, build with CMake, and run the C-interop demo — native or as
WebAssembly. Then browse the
[examples](https://github.com/WilliammGalvin/Cherry/tree/develop/examples)
and the [status page](/generated/status-and-known-limits) for what
v0.1.0 (beta) does today.

<div className="cherry-cta-row">

<a className="button button--primary button--lg" href="/getting-started/">Get started</a>

<a className="button button--secondary button--lg" href="https://github.com/WilliammGalvin/Cherry">View on GitHub</a>

</div>

</div>
