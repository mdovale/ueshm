---
name: onboard-codebase
description: >-
  Brief the reader on the ueshm layout, build, tests, and which doc owns
  which facts. Use when the user runs /onboard or asks to onboard or get
  oriented in this codebase.
disable-model-invocation: true
---

# Onboard

Read the repo and answer in the order below. Quote paths. Do not configure, build, or launch the engine.

1. Read `README.md` through the Docs table.
2. Read `CMakeLists.txt` and `.github/workflows/ci.yml`.
3. Read `.cursor/rules/docs-sync.mdc` and `.cursor/rules/conventional-commits.mdc`.
4. Skim `docs/build.md` for the plugin build, CI, and host limits. Read `WINDOWS.md` when the question is Windows.

Report:

- What `uectl` and `UEShmBridge` are, and that the plugin only opens a region the tool creates.
- Where sources live: `common/`, `tool/`, `plugin/`, `tests/`, `project/`.
- How to build the tool and the tests, and that the plugin is a separate Unreal build.
- The ctest names.
- Which doc owns protocol, tool, plugin, build, and Windows.
- The project rules: commit lines at 72 characters, and living docs move with the code.
- The other commands: `/commit`, `/commit-message`, and `/doc-drift`.

Stop there. Go into one doc only if asked.
