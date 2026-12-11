-- Headless smoke test for the Neovim support pack (editors/nvim).
--
-- Run from the repo root against a freshly built orchard, e.g.:
--
--   cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
--   cmake --build build --target orchard_cli -j"$(nproc)"
--   CHERRY_ORCHARD="$PWD/build/tools/orchard" \
--     nvim --headless -u NONE \
--       --cmd "set runtimepath+=$PWD/editors/nvim" \
--       -c "luafile editors/nvim/tests/lsp_smoke.lua" -c "qa!"
--
-- The script appends editors/nvim to runtimepath itself (derived from its
-- own location), enables filetype/syntax, creates a temp Pit project with
-- a build.orchard, and asserts: (1) *.pit is detected as filetype pit
-- without any manual setf, (2) a type-error diagnostic arrives over LSP,
-- (3) fixing the buffer clears it, (4) hover returns signature text, and
-- (5) the syntax file puts a highlight group on a keyword token.
-- On failure it prints FAIL and exits nonzero (cquit 1).
--
-- CHERRY_ORCHARD overrides the orchard binary; default is "orchard" on
-- PATH. Requires the server's initialize/diagnostics/hover surface.

local function main()
  local script = debug.getinfo(1, 'S').source:sub(2)
  local editors_nvim = vim.fn.fnamemodify(script, ':h:h')
  vim.opt.runtimepath:append(editors_nvim)
  vim.cmd('filetype on')
  vim.cmd('syntax on')

  local orchard = vim.env.CHERRY_ORCHARD or 'orchard'

  -- LSP setup via the mechanism for this Neovim version: vim.lsp.config +
  -- vim.lsp.enable on 0.11+, vim.lsp.start fallback before that.
  if vim.lsp.config then
    vim.lsp.config('pit', {
      cmd = { orchard, 'lsp' },
      filetypes = { 'pit' },
      root_markers = { 'build.orchard', '.git' },
    })
    vim.lsp.enable('pit')
  else
    vim.api.nvim_create_autocmd('FileType', {
      pattern = 'pit',
      callback = function(ev)
        local root = (vim.fs.root and vim.fs.root(ev.buf, { 'build.orchard', '.git' }))
          or vim.fn.getcwd()
        vim.lsp.start({
          name = 'pit',
          cmd = { orchard, 'lsp' },
          root_dir = root,
        }, { bufnr = ev.buf })
      end,
    })
  end

  -- Temp project: root marker + entry file with a type error.
  local root = vim.fn.tempname() .. '_pit_lsp_smoke'
  vim.fn.mkdir(root .. '/src', 'p')
  vim.fn.writefile({
    '@orchard',
    'project = "lsp_smoke";',
    'version = "0.0.1";',
    'source_dir = "src";',
    'entry = "main.pit";',
  }, root .. '/build.orchard')
  local main_pit = root .. '/src/main.pit'
  vim.fn.writefile({
    'fn f(): nosuch {',
    '  return;',
    '}',
  }, main_pit)

  vim.cmd('edit ' .. vim.fn.fnameescape(main_pit))
  local buf = vim.api.nvim_get_current_buf()

  -- (1) Filetype detected from ftdetect, no manual setf.
  assert(vim.bo[buf].filetype == 'pit',
    'filetype is "' .. vim.bo[buf].filetype .. '", expected pit')
  print('PASS filetype detected as pit')

  -- LSP client attaches (via the config above).
  local attached = vim.wait(15000, function()
    return #vim.lsp.get_clients({ bufnr = buf }) > 0
  end, 100)
  assert(attached, 'no LSP client attached within 15s')
  print('PASS LSP client attached')

  -- (2) The type-error diagnostic arrives.
  local got_diag = vim.wait(15000, function()
    return #vim.diagnostic.get(buf) > 0
  end, 100)
  assert(got_diag, 'no diagnostic arrived within 15s')
  print('PASS diagnostic arrived: ' .. vim.diagnostic.get(buf)[1].message)

  -- (3) Fixing the buffer clears diagnostics.
  vim.api.nvim_buf_set_lines(buf, 0, -1, false, {
    'extern fn puts(*u8 s): i32;',
    'fn add(i32 a, i32 b): i32 {',
    '  return a + b;',
    '}',
    'fn main(): i32 {',
    '  puts("hi");',
    '  return add(1, 2);',
    '}',
  })
  local cleared = vim.wait(15000, function()
    return #vim.diagnostic.get(buf) == 0
  end, 100)
  assert(cleared, 'diagnostics did not clear after fix')
  print('PASS diagnostics cleared after fix')

  -- (4) Hover on the puts call returns its signature text.
  local params = {
    textDocument = { uri = vim.uri_from_bufnr(buf) },
    position = { line = 5, character = 4 },
  }
  local result, err = vim.lsp.buf_request_sync(buf, 'textDocument/hover', params, 10000)
  assert(result ~= nil, 'hover request failed: ' .. tostring(err))
  local text = vim.inspect(result)
  assert(text:find('extern fn puts(s: *u8): i32', 1, true) ~= nil,
    'hover text missing signature, got: ' .. text)
  print('PASS hover returned signature text')

  -- (5) Syntax group on a keyword token (`fn` on line 2, col 1).
  local group = vim.fn.synIDattr(vim.fn.synID(2, 1, 0), 'name')
  assert(group == 'pitKeyword', 'syntax group at fn is "' .. group .. '", expected pitKeyword')
  print('PASS syntax group pitKeyword on fn')

  vim.fn.delete(root, 'rf')
  print('PASS all checks')
end

local ok, err = pcall(main)
if not ok then
  print('FAIL: ' .. tostring(err))
  vim.cmd('cquit 1')
end
