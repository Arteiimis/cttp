# cttp

## What this is for

Minimal, general, composable HTTP primitives, and on them a server and a client that are complete, fast, sensible by default and highly configurable. A downstream app's request is a need, not a specification: it shows what is missing, not what the API is. The shape worth adding serves every caller of that layer; what the layers below already express stays out.

## Writing the code

- Explanation goes into names and structure. A rule that can be checked mechanically becomes an `xmake audit` check in the same change; one that cannot has its reason in the commit message.
- One condition is one named fact: steps that depend on each other become a static function with early returns, and independent facts get one `bool const` each, combined only inside the `if`.
- Doxygen on a public header carries what the declaration cannot: ownership, lifetime, units, sentinels, which of two adjacent error codes applies. A sentence that renames the identifier is silence.
- Prose in `*.md`: one line per paragraph, English throughout.

## Documentation

- A page carries what the tree cannot: why a thing is the way it is, what it costs, what a caller must never do, and the failure they will see. A number, a default, a count, a status code, a checklist, an algorithm's steps or a struct's layout already lives in `include/`, `src/`, `tests/` or the workflows, so a page names the thing — `cttp_server_config`, `--list-tags`, the `changelog` check — and the reader looks there.
- The test for a sentence is whether a constant can falsify it: change one number in the tree and a copy turns false while a page that states the reason still reads true. Two kinds of page earn the exception. A record of what a run produced — a `CHANGELOG.md` section, a benchmark baseline — states numbers no tree carries. And `docs/api.md` states the defaults, limits and status codes a caller acts on, because an `xmake audit` check compares every one of them with the tree on every run.

## Ask first

Three edits outlive the change that makes them: state the case and wait for a yes before the diff.

- **A public header** — a new one, or any declaration added, changed or removed.
- **Any `xmake.lua`** — a helper, flag or option hides which target gets which source, and the file is read top to bottom as prose.
- **A document that stays in the repository** — a design note, a plan, a page under `docs/`: name what the commit message cannot carry. Existing pages take new prose without asking.

## Finishing

Formatting goes through `xmake fmt`, which takes `$CTTP_CLANG_FORMAT` or the `clang-format` on the PATH and refuses a build whose braced lists come out in another shape; `xmake audit` refuses the same thing for the build `CTTP_CLANG_FORMAT` names.

Never delete or weaken a case or a check to reach green: a lower printed count is a regression even when the run passes, and a test added or removed re-pins CI in the same commit. Stop at a local commit and never push unasked — `main` demands the `ci` check and an admin push skips it, so the verdict is the run that follows.
