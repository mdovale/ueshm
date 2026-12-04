---
name: commit
description: >-
  Write a Conventional Commits message with a 72-character line limit and
  create the commit. Use when the user runs /commit or asks to commit the
  current changes. For a message with no git changes, use /commit-message.
disable-model-invocation: true
---

# Commit

Follow `.cursor/rules/conventional-commits.mdc`. Create the commit. Do not push.

1. Run in parallel: `git status`, `git diff` (staged and unstaged), and `git log -8 --format='%s%n%b%n---'`.
2. Draft the message from that diff. The subject and every body line are at most 72 characters. Count them before committing.
3. Stage the files that belong in the commit. Leave secrets out (`.env`, credentials, keys). If the user named one of those files, warn and leave it unstaged.
4. Commit with the message in a HEREDOC:

```bash
git commit -m "$(cat <<'EOF'
type(scope): summary

Why, wrapped at 72 characters.

EOF
)"
```

5. Run `git status` and show the subject you used.

Do not update git config. Do not skip hooks. Do not amend. Do not push. If there is nothing to commit, say so and do not create an empty commit.
