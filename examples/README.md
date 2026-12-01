# Cherry examples

Small, runnable programs — one language feature each. Every example is a
complete `orchard` project: `orchard build examples/<name>` produces
`examples/<name>/build/<name>`, and `orchard run examples/<name>` builds
(if stale) and runs it. Append `--target wasm32` and run the result with
`node examples/print_hello/run-wasm.mjs` for the WebAssembly build.

| Example | Shows | Run | Prints / exits |
|---|---|---|---|
| `hello` | Minimal program, `extern fn` | `orchard run examples/hello` | `hello, pit!`, exit 0 |
| `countdown` | `while` loop, locals, assignment | `orchard run examples/countdown` | `3 2 1 liftoff`, exit 0 |
| `fizzbuzz` | `for` loop, `if`/`else` chains, calls | `orchard run examples/fizzbuzz` | 1–15 FizzBuzz, exit 0 |
| `factorial` | Recursion | `orchard run examples/factorial` | `120`, exit 0 |
| `fibonacci` | Recursion, multiple calls | `orchard run examples/fibonacci` | `55`, exit 0 |
| `floats` | `f64` arithmetic and comparison | `orchard run examples/floats` | `big`, exit 1 |
| `chars` | Char literals, `putchar` | `orchard run examples/chars` | `Hi!`, exit 0 |
| `multi` | Two files, cross-file calls | `orchard run examples/multi` | `42`, `42`, exit 0 |
| `print_hello` | C interop end to end, native + wasm | see its README | `hello pit`, exit 42 |
| `build_sys_test` | Build-system fixture (not a demo) | `orchard check` / `build` | — |

Notes:

- Programs print with `puts`/`putchar` from libc (native) or from the
  wasm host's `env` import — there is no string formatting yet, so numbers
  are printed digit by digit.
- Every example keeps its own copy of tiny helpers like `print_num`;
  there are no imports yet, so nothing is shared between projects.
- `extern fn` must be declared once per program: declaring the same
  external twice (even in different files) is a duplicate definition.
- `examples/pit/` holds future-syntax sketches (`@import`, `?u64` and
  `!T` types, `let`) that do not compile yet — do not use them as
  references for what parses today.
