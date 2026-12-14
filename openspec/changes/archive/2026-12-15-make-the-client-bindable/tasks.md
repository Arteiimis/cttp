# Tasks

## 1. A version word in the three configuration structs

- [x] 1.1 Add `CTTP_ABI_VERSION` to `include/cttp/core.h` and `uint32_t abi_version` plus `void* reserved[4]` to `cttp_client_config`, `cttp_server_config` and `cttp_tls_config`, and set the word at every construction site in `tests/`, `examples/` and `bench/` — verify `xmake` builds and `xmake run tests` is green.
- [x] 1.2 Refuse a zero word and a word newer than the library in `cttp_client_open`, `cttp_server_open` and `cttp_tls_open`, before any other field is read — verify three name-tagged cases (zero, current, newer) pass under `xmake run tests --tag=client,server,tls`.
- [x] 1.3 Add a case that a word this library does not know is refused without a byte past the word being read, with a four-byte buffer standing in for the caller's struct, and record that the older-caller prefix is proven by the cross-version test once a tag carries the word — verify `xmake run tests --name=abi` is green.
- [x] 1.4 State the rule where a caller reads it: the version paragraph and the new first field in each configuration table of `docs/api.md`, and the doc comment on the macro — verify `xmake audit` passes with the page and the headers agreeing.

## 2. The two fields the freeze waits for

- [x] 2.1 Add `bool omit_sni` to `cttp_tls_config`, split `set_peer_name` into announcing and verifying, and keep the address branch as it is — verify `xmake run tests --tag=tls` passes a case where a server reports a null server name and the certificate still verifies.
- [x] 2.2 Cover the three outcomes of 2.1: the default announces, omitting against a default certificate that carries the peer name succeeds, and omitting against one that carries another name fails as a verification failure — verify the three cases pass under `--tag=tls,net`.
- [x] 2.3 Add `bool expect_continue` to `cttp_client_config`, write the head alone when it is set, and let the existing sub-200 skip carry the interim head before the body goes out — verify a case against `cttp_server` (which already answers the expectation) passes under `--tag=client,net`.
- [x] 2.4 Make the wait bounded by `read_ms` and make its expiry write the body instead of failing the call, and tag that case `slow` — verify `xmake run tests --name=expect --tag=slow` passes and `--tag=client,net` stays green.
- [x] 2.5 Add a case where the server answers the head with a final status: no body is written and the call reports that status — verify it passes under `--tag=client,net`.
- [x] 2.6 Document both fields in the client and TLS tables of `docs/api.md`, including that omitting the name on shared hosting is an unreachable handshake rather than a workaround — verify `xmake audit` passes.
- [x] 2.7 Move roadmap rows R2 and R8 to `done` in the commits that close them, once their done-when sentences hold in this tree — verify `docs/roadmap.md` shows both as `done` and names what closed them.

## 3. What a caller can see

- [x] 3.1 Add `cttp_client_stats` with `dials`, `reuses`, `expiries` and `calls`, incremented at the dial, at the reuse site and at the deadline, and read through `cttp_client_stats()` by value — verify a case of two sequential calls to one authority reports one dial and one reuse under `--tag=client,net`.
- [x] 3.2 Add a case where a call ends at a read deadline: the expiry count rises by one and `cttp_call_result` says the call ended at a deadline — verify it passes under `--tag=client,net,slow`.
- [x] 3.3 Add `cttp_call_reason` returning a borrowed string filled when a handshake fails, from `SSL_get_verify_result` or the top of the OpenSSL queue, valid until `on_finish` returns — verify a case under `--tag=tls` reads a reason on a failed handshake.
- [x] 3.4 Add the two fixtures those cases need — a certificate for another name and one whose validity has passed — and teach `tests/` to find them beside the existing pair — verify the expired and mismatched cases pass under `--tag=tls`.
- [x] 3.5 Document the counters and the reason in `docs/api.md`, with the borrowed lifetime stated the way the other views are — verify `xmake audit` passes.
- [x] 3.6 Move roadmap row R9 to `done` in the commit that closes it — verify `docs/roadmap.md` shows it as `done`.

## 4. The exported set and the previous tag

- [x] 4.1 Add an audit check beside `nodeps` that parses the declarations in `include/cttp/*.h`, reads the dynamic symbols of the shared archive, and reports both directions — verify `xmake f --cttp_shared=y && xmake && xmake audit` prints the compared set.
- [x] 4.2 Prove the check fails: give one test-only translation unit an undeclared external function, confirm the check names it, and take it out — verify the check is green again after the removal.
- [x] 4.3 Add `-Wl,--exclude-libs,ALL` to the shared link under GNU ld and lld so the Android archive stops exporting the statically linked OpenSSL — verify the Android shared object's dynamic table holds only `cttp_*` and the check passes there.
- [x] 4.4 Add `tests/compat/tag`, the `tests_compat` target compiled against that tag's headers and linked against this tree, and a program that opens a client, sends one call and finishes it — verify it builds and runs locally with the tag fetched.
- [x] 4.5 Make the compatibility target fail loudly when the tag is absent rather than skipping — verify removing the tag from the clone turns the target red.
- [x] 4.6 Wire it into CI: one job configuring `--cttp_shared=y` before `xmake audit`, and a checkout deep enough to reach the pinned tag — verify the workflow run is green and the audit prints what it compared.
- [x] 4.7 Move roadmap row R7 to `done` in the commit that closes it — verify `docs/roadmap.md` shows it as `done`.

## 5. The Android tier runs

- [x] 5.1 Make `tests/` read `CTTP_TEST_CERT` and `CTTP_TEST_KEY` from the environment first, falling back to the compile-time define — verify the desktop suite passes and a run with the variables pointed at a copied fixture passes `--tag=tls`.
- [x] 5.2 Add the emulator job: an API 35 image, the test binary and the fixtures pushed to `/data/local/tmp`, the suite run there with its own `--expect` — verify one manual dispatch prints the selection's count and passes.
- [x] 5.3 Add the two triggers: a `schedule:` entry running the whole suite, and a pull request filter on `src/net/`, `src/tls/`, `xmake.lua` and `tests/` running `--not-tag=slow` with its own `--expect` — verify a documentation-only pull request skips the job and one touching `src/net/` runs the smaller selection.
- [x] 5.4 Record the split in `docs/testing.md`: which tier omits the clock tests, and that the scheduled run owns the whole claim — verify the page states it and `xmake audit` passes.
- [x] 5.5 Move roadmap row R4 to `done` in the commit that closes it — verify `docs/roadmap.md` shows it as `done`.

## 6. Release artifacts

- [x] 6.1 Add one artifact job per named toolchain, each configuring, building, running the suite and staging headers, archive and license — verify a `workflow_dispatch` run produces four archives.
- [x] 6.2 Name the exact static OpenSSL the Android archive linked, in the file the archive carries — verify the staged Android archive's description holds a version and a way to obtain the same build.
- [x] 6.3 Publish checksums with each archive, computed from the bytes that job built — verify each published `SHA256SUMS` matches its archive on download.
- [x] 6.4 Make `publish` need all four jobs so an archive whose tests failed cannot reach the release — verify a run with one failing job publishes nothing. Proven by the v0.6.0 tag run, where `publish` waited for all four and published the archives; the same run found the one real defect in the path, a publish step that looked for a `dist/` level the artifact root does not carry, now fixed.

## 7. Integration checks

- [x] 7.1 `xmake audit` passes in both configurations: default static and `--cttp_shared=y`.
- [x] 7.2 The whole suite is green on Linux, Windows, macOS and the Android emulator, and `--tag=client --repeat=20` finds no flake in the new state machine.
- [x] 7.3 The compatibility target runs against the last released tag in CI, and the audit's export check names the same set in the static and the shared build.

## 8. What verification found

- [x] 8.1 Give `cttp_transport` the version word and the reserved tail every caller-filled struct carries, make `cttp_net_set_transport` answer with a result, and teach the case in `tests/test_net.c` to check that a refused table leaves the installed one alone — verify `--tag=net` passes and the audit still finds no stray symbol.
- [x] 8.2 Let the three open calls accept a word older than this library's instead of only the exact one, so the word means a prefix as the requirement says — verify the existence and refusal halves still pass and `docs/api.md` agrees with the headers.
- [x] 8.3 Record the size and every public offset of the types a caller allocates whole, in a case that fails to compile when one moves — verify `xmake -y` compiles `tests/headers/abi_layout.c` and the numbers match the headers.
- [x] 8.4 Narrow the export check's declared set to headers, so a function that gains external linkage in a `.c` without a declaration is reported, and hide the three h2 helpers that a private header declares so the shared library exports only the public set — verify an injected symbol fails the shared audit, its removal restores it, and `libcttp.so` exports 114 names with the helpers absent.
- [x] 8.5 Count a deadline expiry only where a call was waiting for the response, not where it was still dialling — verify `connect_timeout` reports zero and `read_timeout` still reports one.
- [x] 8.6 Decide whether a change reaches the device in its own job, so a documentation-only pull request schedules the device tier not at all rather than scheduling it with every step skipped — verify such a pull request leaves the job unstarted and a green `ci`.

## Workflow follow-up

- Released as v0.6.0 on 2026-12-15; `tests/compat/tag` now pins that tag, so the compatibility target links the previous release's headers and runs the full exchange.
- Roadmap row R6 moved to `done` on the tag that published the four archives.
- Archive this change now that the release is out and `ci` is green on `main`.
