---
id: contributing
title: Contributing
sidebar_label: Contributing
---

Cherry is public and intended to grow a public ecosystem, but today it
has a single curator. Contributions are welcome in that spirit:
small, coherent, piece-by-piece changes that stay runnable.

## Develop

`develop` is the mainline branch; feature work happens on separate
branches/worktrees. Build and test from the repo root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

Warnings are strict (`-Wall -Wextra -Wpedantic -Wconversion`); new
code must be warning-clean, and `-DCHERRY_WARNINGS_AS_ERRORS=ON`
promotes them to errors in CI. Supported LLVM is 17–23 (CI matrices
22 and 23). The
[full contributor guide](https://github.com/WilliammGalvin/Cherry/blob/develop/AGENTS.md)
covers targets, layout, the language server, and project gotchas.

## Documentation

In-repo prose documentation lives in the root `README.md` and
per-area READMEs — not in a top-level `docs/` folder. This site is
published from `website/` in the same repository: long-form pages are
generated from `README.md` at build time (`scripts/sync-readme.mjs`),
so edit the README, not the generated pages.

```sh
npm --prefix website ci
npm --prefix website run build
```
