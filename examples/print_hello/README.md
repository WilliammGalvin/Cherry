# Print Hello

Single-file C interop demo: `extern fn` declares a libc function, the
compiler emits a declaration and links with `clang` (libc comes free).

```sh
./build/tools/orchard build examples/print_hello
./examples/print_hello/build/print_hello
```

## WebAssembly target

The same source compiles to `wasm32-unknown-unknown`; `extern fn` decls
become `env` imports the host provides:

```sh
./build/tools/orchard build --target wasm32 examples/print_hello
node examples/print_hello/run-wasm.mjs examples/print_hello/build/print_hello.wasm
```

`run-wasm.mjs` is a minimal host: it wires `env.puts`/`env.putchar` to
stdout and calls the exported `main`.
