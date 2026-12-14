---
name: cttp-release
description: "Cut a cttp release: bump the version in core.h, write the changelog section, tag it, and let the release pipeline publish. Use for 发版 / 发一版 / 发布 cttp / cut a release / 打 tag / bump version / 写 changelog / release notes / xmake release, and for questions about how cttp's 发布流程 works or what belongs in its changelog."
---

## When to Use

A version of cttp is about to ship, someone asks how releases work here, or a changelog entry is being written. Not for ordinary commits: `xmake audit` gates the changelog on its own.

The pieces: `plugins/audit/changelog.lua` is the gate (the `changelog` check inside `xmake audit`), `plugins/release/xmake.lua` is the `xmake release` task, `.github/workflows/release.yml` is the pipeline.

## Writing the changelog section

What earns a line is a change a caller of the library can notice: behavior, a declaration, a default, an error code, a build requirement. What does not: refactors, tests, CI, tooling, comments, formatting, benchmark numbers, and anything a reader has to open a file to feel. The audience is someone upgrading, not someone reviewing the diff.

- **Added** — a new declaration, header or capability.
- **Changed** — something that still exists but behaves differently, or a default that moved.
- **Deprecated** — still works, planned to go in a later major.
- **Removed** — gone, and the caller has to change.
- **Fixed** — a defect a caller could hit; write what they saw, not where the bug was.
- **Security** — a defect a caller could be attacked through.

One line per entry, one fact per line, no `path/file.c:123`, no function-level internals, no commit or PR numbers (the release links to the diff, the changelog links to the release), and no "various fixes": an entry a reader cannot act on does not belong. Empty groups are left out entirely.

A first release lists what the library is under `Added` and says nothing under `Fixed`, because nobody ran the versions before it. Later releases lead with what changed for a caller.

The gate enforces the shape, so match it: newest section on top, heading `## [x.y.z] - YYYY-MM-DD`, dates non-increasing, every section and every group non-empty, one line per entry (no wrapped bullets, no prose inside a section), and a link definition per version at the bottom — `compare/v<older>...v<newer>`, or `releases/tag/v<newer>` for the first.

## Procedure

1. Run `xmake audit` and get it green before touching the version. The `changelog` check holds `CTTP_VERSION_*` in `include/cttp/core.h` to the newest `## [x.y.z] - YYYY-MM-DD` heading in `CHANGELOG.md`; a bare version bump is already red here.
2. Pick the bump by SemVer, remembering the tree is still 0.y.z: new declarations are `minor`, fixes that add none are `patch`, removing or reshaping a declaration is `major`. No leading zeros anywhere.
3. In one commit on `main`, do both halves: make `CTTP_VERSION_MAJOR/MINOR/PATCH` and `CTTP_VERSION_STRING` in `include/cttp/core.h` agree, and put the new section at the top of `CHANGELOG.md` with today's date, written by the rules above. Done when `xmake audit` prints `no findings` again.
4. Build and run the suite on the commit you are about to tag: `xmake f -c -y`, `xmake -y`, `xmake run tests --quiet`. If the case count changed, update the `--expect` values in `.github/workflows/ci.yml` and `release.yml` in the same commit — a lower printed count is a regression even when the run passes.
5. Push `main`: `git push origin main`. There is no pull request here; the release run itself waits for the `ci` check-run on the commit it is about to publish, so a red push cannot ship — it fails the release instead.
6. Wait for that `ci` to finish green before tagging (`gh run list --workflow=ci.yml --commit $(git rev-parse HEAD) --json conclusion`). Tagging earlier works because the pipeline polls, but a red `ci` then leaves a pushed tag pointing at a commit that cannot publish.
7. Tag the release commit, annotated and lowercase: `git tag -a v<version> -m "cttp <version>"`. The tag must sit on a commit `origin/main` carries, because the workflow re-checks ancestry.
8. Run `xmake release`. It refuses unless the tag names the version the tree declares, points at HEAD, the tree is clean, HEAD is on `main` and `origin/main` has it; on success it prints one line with the tag, the commit and both dates. Preview the release body with `xmake release --notes=y`.
9. Push the tag: `git push origin v<version>`. The pipeline then verifies tag/version/changelog/ancestry, polls the commit's `ci` check-run, and runs one job per toolchain beside the source archive job — each configuring shared and static, building, running the suite, staging headers, archive, license and its own checksum. `publish` needs all of them and creates or updates the GitHub release with the source archives, the per-toolchain archives, `SHA256SUMS` and the changelog section as its body.
10. Once the tag is on the remote, bump `tests/compat/tag` to it and push: the cross-version target pins the last released tag, and a release that leaves the pin behind keeps compiling headers from an older release — the abi job is the only place that proves a caller built against the release still links and runs.

## Pitfalls

- Bare long task flags do not parse on the pinned xmake: write `xmake release --notes=y`.
- The root scope of `xmake.lua` has no `io`, `import` or `pcall`, so the version cannot be read there; the `cttp.version` rule reads `core.h` in `on_load`, which is where `set_version` gets its value. Keep version handling inside that rule.
- `--cttp_shared=y` names the file `libcttp.so.<major>` (semver major == soname major) through `set_version(v, {soname = true})`. Windows DLLs have no soname, and a shared build there does not link at all (nothing is `__declspec(dllexport)`), which is why CI builds static on Windows.
- The archives are built with `git archive` and `gzip -9n`, so a published checksum can be recomputed from the tag. Publish assets through the pipeline; replacing them by hand breaks that.
- `tests/compat/tag` cannot move in the version commit: the tag it names does not exist yet, the abi job runs on that push, and its `git show <tag>:include/cttp/<name>` fails the whole job. The pin moves in the commit after the tag is pushed.
- The tag is local until it is pushed, so `git tag -f` before the push is free. If a pushed tag's release run published nothing, moving it is still the right repair (`git tag -f` and `git push -f origin v<version>`); once assets exist, cut a new patch version instead.
- The version changes only in a release commit: the tree always claims the last released version, so the macros and the newest changelog section move together or not at all.

## Verification

1. `xmake audit` ends with `no findings`.
2. `xmake release` prints the single success line naming the tag, HEAD and the changelog date.
3. `xmake release --notes=y` prints the section body ending in the `**Full changelog**` line, and that text is exactly what the release page will show.
4. After the tag push, `gh release view v<version> --json assets --jq '.assets[].name'` lists `cttp-<version>.tar.gz`, `cttp-<version>.zip`, `SHA256SUMS`, one archive plus `.sha256` per toolchain, and `cd dist && sha256sum -c SHA256SUMS` passes on a downloaded copy.
5. `tests/compat/tag` names the tag just published, and `ci` is green on the commit that moved it.
