---
name: doc-drift
description: >-
  Check living docs against the implementation they own and report
  mismatches. Use when the user runs /doc-drift or asks to check doc drift
  or whether the docs still match the code.
disable-model-invocation: true
---

# Check doc drift

Read-only. Report drift. Do not edit files.

Use the ownership table in `.cursor/rules/docs-sync.mdc`. Skip `docs/milestones/M1.md` and `docs/keynote/`.

If `git diff` or `git diff --cached` is non-empty, check the changed facts first, then the rest of each pair those files belong to. On a clean tree, check every living pair.

Compare claims, not wording:

- `docs/protocol.md` against `common/protocol.h` and `common/ring.h`: version, magic, header size, offsets, order types, bulk split, sync flag.
- `docs/tool.md` and the run section of `README.md` against `tool/`: subcommands, flags, defaults, timeouts, launch line.
- `docs/plugin.md` against `plugin/UEShmBridge/`: startup, ticker, timestep, HUD, which thread pops.
- `docs/build.md` against `CMakeLists.txt` and `.github/workflows/ci.yml`: targets, test names, timeouts, generators, CI matrix.
- `WINDOWS.md` against the Windows branch of those same files.

Report two groups:

- **In sync** — each pair with no mismatch, named once.
- **Drift** — doc path, the sentence or table row, the source path and symbol, and what the source says now.

Leave the milestone record out of the report. Do not apply fixes in this command.
