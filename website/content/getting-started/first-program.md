---
id: first-program
title: Your first Pit program
sidebar_label: Your first Pit program
---

## Say hello (native)

The `print_hello` example declares the C library's `puts` with
`extern fn`, calls it through a helper, and returns `20 + 22`:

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

From a Cherry checkout, after [building Cherry](/generated/building-cherry):

```sh
$ ./build/tools/orchard build examples/print_hello
built examples/print_hello/build/print_hello
$ ./examples/print_hello/build/print_hello
hello pit
$ echo $?
42
```

`orchard run examples/print_hello` builds if stale and runs in one
step, forwarding the exit code.

## The same program as WebAssembly

```sh
$ ./build/tools/orchard run --target wasm32 examples/print_hello
hello pit
$ echo $?
42
```

On wasm32, `extern fn` declarations become `env` host imports; the
embedded node host bridges `puts`/`putchar` (node is required).
See [Targets and artifacts](/generated/compiler-pipeline) for output
naming (`<project>.wasm`, `-wasm.o`, `-wasm.ll`).

## With the standard library

Standard-library modules are opt-in via `--std`:

```sh
$ ./build/tools/orchard run examples/hello_std --std stdlib/pit/std/src
hello std
$ echo $?
40
```

See [Standard library](/generated/standard-library) for the module map.

## More examples

`examples/` holds a runnable collection — one feature per program.
The index in
[examples/README.md](https://github.com/WilliammGalvin/Cherry/blob/develop/examples/README.md)
lists each example, what it shows, and what it prints.
