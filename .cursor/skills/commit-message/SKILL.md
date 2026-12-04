---
name: commit-message
description: >-
  Draft a Conventional Commits message with a 72-character line limit
  from the current diff. Use when the user runs /commit-message or asks
  for a commit message without committing.
disable-model-invocation: true
---

# Commit message

Follow `.cursor/rules/conventional-commits.mdc`. Print the message. Do not change git state.

1. Run read-only, in parallel: `git status`, `git diff` (staged and unstaged), and `git log -8 --format='%s%n%b%n---'`.
2. Draft from the staged diff when the index has changes. Otherwise draft from the unstaged diff. If the user named paths, use only those paths.
3. The subject and every body line are at most 72 characters. Count them before answering.
4. Reply with the message in one fenced block. If there is nothing to describe, say so.

Do not stage, restore, commit, amend, push, or update git config. `/commit` is the command that creates the commit.
