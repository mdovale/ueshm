---
name: small-commits
description: >-
  Slice a task into small focused commits and create each one by following
  the commit skill. Use when the user runs /small-commits, attaches this
  skill, or asks for the work to land as a series of small commits.
disable-model-invocation: true
---

# Small commits

The user asked for the commits by attaching this skill or running `/small-commits`. Create each one. Do not wait for a separate "commit" message. Do not push.

Follow `.cursor/skills/commit/SKILL.md` for every commit. That skill owns the message, the staging, and the git safety rules. This skill owns only the cut.

## Cut

Before editing, list the slices in order. One slice is one commit. Each entry names the subject you expect and the files it needs.

A slice has one reason to change the tree:

- A refactor that keeps current behavior, or
- One new behavior, the doc that owns it, and the test that locks it

If the subject needs "and", split it. A layout change is still one slice: `common/` and the plugin that reads it ship together, with `docs/protocol.md` in that same commit. A demo program is its own slice, and it lands after the library it calls. A step the task says to prove before the next one is its own slice.

State the list, then start. Ask only when two cuts both fit the task and you cannot tell which one it requires.

Leave paths that were already dirty out of every slice. Say which paths you left alone.

## Each slice

1. Edit only that slice. Do not start the next slice's files.
2. When the slice changes CMake targets, `common/`, `tool/`, or `tests/`, run this from the repo root and require it to pass:

```
cmake -S . -B build && cmake --build build && ctest --test-dir build
```

Windows flags are in `docs/build.md`. A red slice is not committed. Fix it here.

3. `ctest` does not start Unreal. A plugin slice the tests cannot see is still committed once it builds as far as this repo can check.
4. Read `.cursor/skills/commit/SKILL.md` and follow it. Stage this slice. Leave every other change unstaged.
5. Confirm `git status` no longer shows this slice, then start the next one.

Do not amend. Do not save slices for one commit at the end. If a later slice shows an earlier commit was wrong, add a new commit.

## Docs

`.cursor/rules/docs-sync.mdc` applies inside the slice. The owning doc moves in the same commit as the code. Do not save the docs for a trailing commit.

## Stop

After the last slice, report the subjects in order. If a slice cannot be made to build, stop. Leave it uncommitted and say what failed.

## Size

This is the grain, not a task:

1. `refactor(uectl): extract the session library` — tool only, commands unchanged.
2. `feat(protocol): add the entity table` — header, plugin reader, `docs/protocol.md`, `docs/plugin.md`, the layout test. One commit, because both sides ship together.
3. `feat(demo): add ping` — one program, the CMake target, and the docs that name it.
4. The next program is the next commit.
