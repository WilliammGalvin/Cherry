---
id: principles
title: Principles
sidebar_label: Principles
---

Cherry is William Galvin's long-term passion project: creative but
professional systems work by a low-latency/systems developer — not a
toy, and not a generic accumulation of features. It is a curated
experience: designed first around its author's taste, coherent and
opinionated, meant to be clever, unique, and fun while being used for
real projects. William is currently the sole contributor and curator;
the long-term intent is a public ecosystem others can build on.

Cherry began as his first language project in high school. It returned
at the end of his second year of university as a transpiler from
simple syntax to C, compiled with Clang, and grew into a compiler
through incremental work at each stage. The pipeline made it possible
to build the language piece by piece.

The principles that guide the work:

- **Freedom from legacy:** no legacy compatibility — ever. No shims,
  migration paths, or deprecation cycles; redesign freely instead.
- **Piece-by-piece growth:** stages that stay runnable, as the
  transpiler grew into the compiler — no big-bang rewrites.
- **Smallness over completeness:** keep the features worth keeping,
  leave out the rest. The ecosystem is shaped around what works best,
  not feature checklists.
- **A coherent first-party ecosystem:** Pit and Orchard develop
  together with `petal` (the CLI library) and `dotorchard` (the
  `.orchard` configuration format, intended to become Cherry's
  first-class configuration format).
- **Interop and portability:** C interop (`extern fn`) and native +
  wasm32 targets are defining capabilities, not afterthoughts.

The names set the direction for the ecosystem: Cherry (the whole),
Pit (the language), Orchard (the build driver), petal (the CLI
library) — natural and professional rather than cute. Visual identity
(palette, logo, typography) is open and undecided; this site uses the
default Docusaurus theme until it is settled.

The full text lives in
[AGENTS.md](https://github.com/WilliammGalvin/Cherry/blob/develop/AGENTS.md)
in the repository.
