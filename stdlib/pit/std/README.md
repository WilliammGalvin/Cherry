# Pit standard library

The canonical Pit stdlib, selected with `--std stdlib/pit/std/src`
(opt-in; there is no default std root, and nothing is linked unless a
program `@import`s it). Module map (`src/`, 34 `.pit` files; the
barrel files — `core/core.pit`, `alloc/alloc.pit`, etc. — re-export
through nested imports inside one `public {}`):

- `core/` — `error` set (`out_of_memory`, `closed`, `not_found`, …
  compared as `error.<name>`) plus `panic`/`assert`; `slice<T>` with
  `get`/`set`/`sub`/`sort`/`binary_search`; `char` predicates and case
  conversion (`u8`); generic `math` (`min`, `max`, `clamp`, `abs`,
  `div_ceil`, `pow`, `sign`); `memory` (`copy`, `move`, `fill`, `zero`,
  `swap`, `compare`)
- `alloc/` — `heap` (`alloc`/`resize`/`heap_free`), `arena`, and
  `fixed_buffer` allocators over a raw pointer
- `collections/` — `vector<T>`, `map<K,V>`, `set<T>`, `queue<T>`
- `text/` — `string` (growable byte string) and `string_view` (alias of
  `slice<u8>`); `parse_int`, `from_int`/`from_uint`, `trim`, `find`,
  `split_byte`, `join`, `replace`; string literals assign directly to
  `slice<u8>`-typed positions
- `io/` — `stream` (stdin/stdout/stderr) and `file` (open/create/read/
  write/seek); `print`/`println`/`print_int`/`print_uint` (+ `_to`
  stream variants, `eprint` family); `log` (`debug`/`info`/`warn`/`err`
  with levels); `read_byte`/`read_line`/`read_all`
- `os/` — `args` (`init(argc, argv)` saves your `main` parameters for
  `count`/`get_arg`/`program`; `orchard run` itself supplies no arguments
  beyond `argv[0]`), `env` (`get_env`), `path`
  (`basename`/`dirname`/`extension`/`join_path`), `fs` (mkdir/remove/
  rename/exists/cwd/read_dir…), `process` (`exit_process`), `rand`
  (`fill_random`, `rand_u64`), `time` (`monotonic_nanos`, sleep)
- `sys/` — libc bindings (memory, I/O, files, dirs, `getenv`, `errno`)
  declared in an `extern { fn …; }` block inside `public {}`, with
  `O_*`/`SEEK_*`/errno constants

For example, from the repo root:
`orchard run examples/hello_std --std stdlib/pit/std/src`
(`@import core.math.{ min };` then `min<i32>(40, 42)`).

Public declarations are the `public {}` surface: cross-file use of a
non-public stdlib declaration is a sema error. Most public functions and
structs carry `///` (or `/** … */`) doc comments, which `orchard lsp`
shows in hover/completion for functions and structs. `test_stdlib`
lex/parses the tree; CI additionally builds the full stdlib to IR
(`orchard build --emit ir stdlib/pit/std`) and runs the stdlib examples.

Licensed MPL-2.0 (see root `LICENSE`); link it into programs under any
terms.
