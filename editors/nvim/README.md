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

### LazyVim

No separate plugin repository is needed: register this checkout as a
local lazy.nvim plugin with a spec file (for example
`~/.config/nvim/lua/plugins/pit.lua`). The `init` step puts
`editors/nvim` on `runtimepath` at startup so filetype detection works
for the first `.pit` buffer; the `config` step registers the server:

```lua
-- lua/plugins/pit.lua
local cherry = vim.fn.expand('~/projects/compilers/Cherry')

return {
  {
    dir = cherry,
    ft = 'pit',
    init = function()
      vim.opt.runtimepath:append(cherry .. '/editors/nvim')
    end,
    config = function()
      vim.lsp.config('pit', {
        cmd = { 'orchard', 'lsp' },
        filetypes = { 'pit' },
        root_markers = { 'build.orchard', '.git' },
      })
      vim.lsp.enable('pit')
    end,
  },
}
```

Adjust `cherry` to your checkout path (and `cmd` to an absolute
`orchard` path if it is not on `PATH`). This snippet targets Neovim
0.11+ (`vim.lsp.config`); on older versions use the `vim.lsp.start`
autocmd above inside `config` instead.

## Known limits

The server (`orchard lsp`) advertises full-document sync,
diagnostics, hover (with docstrings), definition, references,
document symbols, and completion:

- Analysis is per project: open buffers are grouped by nearest
  `build.orchard` ancestor (else workspace root, else their own
  directory), and `@import`s are followed within the group, so
  cross-file diagnostics/hover/definition work inside a project.
  The standard library resolves via the workspace search or
  `initializationOptions.stdRoot`.
- Hover shows the resolved signature plus any doc comment.
- Completion covers member access (including call results) and a
  bare-context v1 set (keywords, visible defs, enclosing locals);
  generic-call and indexing receivers return no items yet.
- There is no formatting support (Pit has no formatter yet).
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
