# xi-on-anything — agent rules

Code standards are in [docs/style.md](docs/style.md). Read it before
writing code. The rules below are the ones agents most often break.

## Comments

- Comment only what the code cannot say: why it exists, a non-obvious
  contract, or how a subsystem fits into the rest. Self-explanatory code
  gets no comment.
- Plain English, short sentences, simple words. No jargon chains, no
  colon-and-semicolon run-ons.
- Never narrate the change ("now", "fixed", "was", "updated to",
  "as requested"). That goes in the commit message.
- No hedging ("probably", "just in case"), no restating the code, no
  commented-out code.
- When you change code, fix or delete any comment it made untrue.

## Style

- C: Linux kernel style (tabs, 80 columns, K&R braces, `/* */` comments).
- Python: Google style (4 spaces, 80 columns, module docstrings).
- Do not reformat code you are not otherwise changing. Reformatting goes
  in its own commit.

## Before committing

```bash
python3 tools/lint.py
```

It must pass. Run `python3 tools/lint.py --setup` once first. It checks
the lines you changed:

- C, C++, Objective-C: clang-format with the kernel layout (`--fix`
  rewrites the lines for you).
- C: the kernel's `checkpatch.pl`, plus `/* */` comments and 80 columns.
- Python: pylint with Google's rules.

## Pull requests

Use [.github/pull_request_template.md](.github/pull_request_template.md)
for the description, including when you open a PR with `gh pr create`.

- Same rules as comments: plain English, short, no filler.
- Explain why and the approach. Do not walk through the diff.
- Report only tests you ran and what they showed. Say what you did not
  test.
- About 300 words at most, unless the change needs more.

## 3DS player's manual

[docs/platforms/3ds-manual.md](docs/platforms/3ds-manual.md) is for people
who play on the 3DS. Update it in the same commit when a change alters what
they see or do:

- installing, the builder's pages, or updating from the app
- the Sign in page, profiles, or the menus after signing in
- buttons, the hotbar, Config, or the offline server settings
- any of the four ways to play: regular online, Forever Offline online,
  Forever Offline on the 3DS, LandSandBoat on the 3DS

Take new Azahar screenshots for `docs/images/3ds/` when a pictured page
looks different. They must show no real account, password, address or
player name. If you cannot take them, say so in the handoff.
