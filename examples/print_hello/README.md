# Print Hello

Single-file C interop demo: `extern fn` declares a libc function, the
compiler emits a declaration and links with `clang` (libc comes free).

```sh
./build/tools/orchard build examples/print_hello
./examples/print_hello/build/print_hello
```
