# Neovim support for Pit

Filetype detection, syntax highlighting, and LSP setup for editing Pit
(`*.pit`) files with `orchard lsp` in Neovim.

Layout:

- `ftdetect/pit.vim` — registers `*.pit` as filetype `pit`.
- `syntax/pit.vim` — regex highlighting mirroring the Pit lexer: the
  keyword table in `src/pit/lex/token_type.hpp`, builtin types, decimal /
  hex / float literals (including the `f` float suffix), char and string
  literals, `//` and nested `/* */` comments, `///` and `/** */` doc
  comments (`pitDocComment`), and the `@import` / `@size_of` directives.
- `tests/lsp_smoke.lua` — headless smoke test (see below).

## Install the editor files

Recommended: add this directory to `runtimepath` in your `init.lua`, so
updates to the files track the repo checkout:

```lua
vim.opt.runtimepath:append('<repo>/editors/nvim')
```

Alternatively copy the files into your config:

```sh
mkdir -p ~/.config/nvim/ftdetect ~/.config/nvim/syntax
cp editors/nvim/ftdetect/pit.vim ~/.config/nvim/ftdetect/
cp editors/nvim/syntax/pit.vim ~/.config/nvim/syntax/
```

With the runtimepath entry (or the copies) in place, detection and
highlighting work with no further setup. If you only want detection and
skip the shipped files, register the extension directly:

```lua
vim.filetype.add({ extension = { pit = 'pit' } })
```

## LSP setup

`orchard lsp` runs the Pit language server over stdio. If `orchard` is
not on your `PATH`, use the absolute path to your built binary instead
of `'orchard'` (for example `'/path/to/Cherry/build/tools/orchard'`).

### Neovim 0.11 and later

```lua
vim.lsp.config('pit', {
  cmd = { 'orchard', 'lsp' },
  filetypes = { 'pit' },
  root_markers = { 'build.orchard', '.git' },
})
vim.lsp.enable('pit')
```

The project root is the nearest directory containing `build.orchard`
(or a `.git` directory).

### Neovim before 0.11

Start the server from a `FileType` autocmd with `vim.lsp.start`:

```lua
vim.api.nvim_create_autocmd('FileType', {
  pattern = 'pit',
  callback = function(ev)
    local root = (vim.fs.root and vim.fs.root(ev.buf, { 'build.orchard', '.git' }))
      or vim.fn.getcwd()
    vim.lsp.start({
      name = 'pit',
      cmd = { 'orchard', 'lsp' },
      root_dir = root,
    }, { bufnr = ev.buf })
  end,
})
```

## Known limits

At the time of writing the server (`orchard lsp`) advertises only
full-document sync, diagnostics, and hover — that is all this setup
enables:

- Diagnostics are per open file: the server lexes, parses, and checks
  the single document and does not follow `@import`, so cross-file
  errors are not reported in the editor.
- Hover answers for tokens sema resolved while checking the file
  (function definitions, parameters, locals/globals, fields, methods,
  calls) and shows the resolved signature or type.
- There is no goto-definition, references, completion, or formatting
  support yet.
- Positions are exchanged in UTF-16 code units, per the LSP default.
- The syntax file is lexical only (no semantic highlighting, no
  tree-sitter grammar is shipped).

## Smoke test

`tests/lsp_smoke.lua` drives a headless Neovim against a temp Pit
project and a built `orchard` binary, asserting filetype detection,
diagnostic arrival/clearing, hover text, and a syntax group:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target orchard_cli -j"$(nproc)"
CHERRY_ORCHARD="$PWD/build/tools/orchard" \
  nvim --headless -u NONE \
    --cmd "set runtimepath+=$PWD/editors/nvim" \
    -c "luafile editors/nvim/tests/lsp_smoke.lua" -c "qa!"
```

It prints one `PASS …` line per check and exits nonzero on failure
(set `CHERRY_ORCHARD` to use an `orchard` from elsewhere).
