# Cherry examples

Small, runnable programs — one language feature each. Every example is a
complete `orchard` project: `orchard build examples/<name>` produces
`examples/<name>/build/<name>`, and `orchard run examples/<name>` builds
(if stale) and runs it. `orchard run --target wasm32 examples/<name>`
runs a WebAssembly build through orchard's embedded node host — prefer
this form for the self-contained examples. The embedded host bridges
only `env.puts`/`env.putchar`, so the `--std` examples that import
additional libc symbols (`std_demo`, `std_modules`) cannot instantiate
under it and exit 2; run those natively. The standalone script also works, from the repo root after a
wasm build:
`node examples/print_hello/run-wasm.mjs examples/print_hello/build/print_hello.wasm`
(it exits 42, like the program).

| Example | Shows | Run | Prints / exits |
|---|---|---|---|
| `hello` | Minimal program, `extern fn` | `orchard run examples/hello` | `hello, pit!`, exit 0 |
| `countdown` | `while` loop, locals, assignment | `orchard run examples/countdown` | `3`, `2`, `1`, `liftoff` (newline-separated), exit 0 |
| `fizzbuzz` | `for` loop, `if`/`else` chains, calls | `orchard run examples/fizzbuzz` | 1–15 FizzBuzz, exit 0 |
| `factorial` | Recursion | `orchard run examples/factorial` | `120`, exit 0 |
| `fibonacci` | Recursion, multiple calls | `orchard run examples/fibonacci` | `55`, exit 0 |
| `floats` | `f64` arithmetic and comparison | `orchard run examples/floats` | `big`, exit 1 |
| `chars` | Char literals, `putchar` | `orchard run examples/chars` | `Hi!`, exit 0 |
| `multi` | Two files, cross-file calls | `orchard run examples/multi` | `42` twice (newline-separated), exit 0 |
| `print_hello` | C interop end to end, native + wasm | see its README | `hello pit`, exit 42 |
| `hello_std` | Std imports + generic call (`min<i32>`), needs `--std` | `orchard run examples/hello_std --std stdlib/pit/std/src` | `hello std`, exit 40 |
| `std_demo` | Vectors, strings, files via std (`--std`), error propagation | `orchard run examples/std_demo --std stdlib/pit/std/src` | `std demo done`, exit 42; writes `/tmp/cherry_std_demo.txt` |
| `std_modules` | Broad std coverage: map/set/queue, print/log, string/slice/char/math/memory, args/env/path, rand/time, fs (`--std`) | `orchard run examples/std_modules --std stdlib/pit/std/src` | section labels (`map`, `set`, `queue`, `print`, `string`, `slice`, `char`, `math`, `memory`, `args`, `env`, `path`, `rand`, `time`, `fs`, `readdir`) plus print/log output, ending `std modules done`, exit 42 |
| `build_sys_test` | Build-system fixture (not a demo) | `orchard check` / `build` | — |

Notes:

- Programs print with `puts`/`putchar` from libc (native) or from the
  wasm host's `env` import. Self-contained examples have no string
  formatting, so numbers are printed digit by digit; the stdlib provides
  `text.from_int` and `io.print.print_int` (`std_modules` uses them).
- Every example except `hello_std`, `std_demo`, and `std_modules` is
  self-contained (tiny helpers like `print_num` are copied per example).
  Those three import from the standard library and need
  `--std stdlib/pit/std/src` (stdlib discovery is CLI-only; there is no
  default std root). Thirteen projects are indexed above;
  `examples/pit/` holds future-syntax sketches, not projects.
- `extern fn` must be declared once per program: declaring the same
  external twice (even in different files) is a duplicate definition.
- `examples/pit/` holds future-syntax sketches; `@import`, `?T`/`!T`,
  and `let` now parse, but qualified type paths (`text.string`), postfix
  `!!` unwrap, `let sum: 64`, and `echo.pit`'s `@import std;io;` line
  still do not — do not use `examples/pit/` as a reference without
  checking it builds.
