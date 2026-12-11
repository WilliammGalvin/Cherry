# Pit standard library

The canonical Pit stdlib, selected with `--std stdlib/pit/std/src`
(opt-in; there is no default std root). Module map (`src/`):

- `core/` — errors, slices, chars, math, memory
- `alloc/` — heap, arena, fixed-buffer allocators
- `collections/` — vector, map, set, queue
- `text/` — string/string_view, parsing and formatting helpers
- `io/` — file, stream, print, log, read
- `os/` — args, env, path, fs, process, rand, time
- `sys/` — libc bindings

For example, from the repo root:
`orchard run examples/hello_std --std stdlib/pit/std/src`.

Licensed MPL-2.0 (see root `LICENSE`); link it into programs under any
terms.
