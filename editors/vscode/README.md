# Pit for VS Code

Syntax highlighting, basic language configuration (comments, brackets,
auto-closing, indentation), and LSP integration for the Pit language.
The extension starts `orchard lsp` (over stdio) for `.pit` files and
surfaces its diagnostics and hover information in the editor.

## Prerequisites

- [`orchard`](https://github.com/williammgalvin/Cherry) on your `PATH`
  (build Cherry from the repo root; the binary is `tools/orchard`).
- If `orchard` is not on `PATH`, point the extension at it:

  ```json
  {
    "pit.lsp.command": "/absolute/path/to/orchard",
    "pit.lsp.args": ["lsp"]
  }
  ```

  If the configured binary cannot be started, the extension shows an
  error message naming the failure and pointing at `pit.lsp.command`;
  highlighting still works, but diagnostics/hover need a running server.

## Build

```sh
npm install
npm run compile   # produces out/extension.js
```

## Package and install

```sh
npm run package   # produces cherry-pit-0.1.0.vsix (gitignored)
code --install-extension cherry-pit-0.1.0.vsix
```

The publisher name (`cherry`) is a local placeholder; it is fine for a
locally built `.vsix` and would need to be a real publisher id before
publishing to the marketplace.

## Verify the grammar

```sh
npm run check-grammar
```

Tokenizes a sample snippet with `vscode-textmate` and asserts the
scopes for keywords, doc comments, strings, and builtin types.

## Features and limits

At this commit the server (`orchard lsp`) provides single-file
diagnostics (lex/parse/sema errors) and hover. There is no
definition, references, or completion yet. Server capabilities grow
independently of this extension — new server features appear here
automatically once the client requests them.
