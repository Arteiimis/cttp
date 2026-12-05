# cttp

## What this is for

Minimal, general, composable HTTP primitives, and on them a server and a client that are complete, fast, sensible by default and highly configurable. A downstream app's request is a need, not a specification: it shows what is missing, not what the API is. The shape worth adding serves every caller of that layer; what the layers below already express stays out.

## Writing the code

- Explanation goes into names and structure. A rule that can be checked mechanically becomes an `xmake audit` check in the same change; one that cannot has its reason in the commit message.
- One condition is one named fact: steps that depend on each other become a static function with early returns, and independent facts get one `bool const` each, combined only inside the `if`.
- Doxygen on a public header carries what the declaration cannot: ownership, lifetime, units, sentinels, which of two adjacent error codes applies. A sentence that renames the identifier is silence.
- Prose in `*.md`: one line per paragraph, English throughout.

## Ask first

Three edits outlive the change that makes them: state the case and wait for a yes before the diff.

- **A public header** — a new one, or any declaration added, changed or removed.
- **Any `xmake.lua`** — a helper, flag or option hides which target gets which source, and the file is read top to bottom as prose.
- **A document that stays in the repository** — a design note, a plan, a page under `docs/`: name what the commit message cannot carry. Existing pages take new prose without asking.

## Finishing

Never delete or weaken a case or a check to reach green: a lower printed count is a regression even when the run passes, and a test added or removed re-pins CI in the same commit. Stop at a local commit and never push unasked — `main` demands the `ci` check and an admin push skips it, so the verdict is the run that follows.
