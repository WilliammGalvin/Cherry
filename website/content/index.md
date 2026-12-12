---
slug: /
title: Welcome
sidebar_label: Welcome
---

# A small compiled language, grown piece by piece.

Cherry is a small compiled language and its build driver, curated by
William Galvin as a long-term passion project. The language is **Pit**;
the build system and CLI driver is **Orchard**. Pit compiles to native
executables and to `wasm32-unknown-unknown`, with C interop through
`extern fn` as a defining capability, not an afterthought.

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

Cherry began as William's first language project in high school and
returned years later as a simple Pit-to-C transpiler, then grew piece
by piece into a compiler. That origin sets its principles: freedom
from legacy compatibility, runnable growth one stage at a time, and
smallness over completeness — keep the features worth keeping, leave
out the rest.

## Where to go next

- [Your first Pit program](/getting-started/first-program): build and
  run the example above, natively and as WebAssembly.
- [Building Cherry](/generated/building-cherry): requirements and the
  CMake build/test commands.
- [The Pit language](/generated/language-lexical-rules): literals,
  types, declarations, statements, expressions, and typing rules.
- [Compiler pipeline](/generated/compiler-pipeline): how lexing,
  parsing, sema, codegen, optimization, and linking fit together.
- [Orchard projects](/generated/orchard-projects): `build.orchard`
  manifests and the `check` / `build` / `run` commands.
- [Examples](https://github.com/WilliammGalvin/Cherry/tree/develop/examples):
  a runnable collection, one feature per program.
