# Design

## Context

See `proposal.md` for why. What shapes the approach:

- The three configuration structs are allocated by the caller and passed by pointer; their documentation states one rule, "every field is optional, zero means the default", and `config.c` applies it by replacing each zero with the documented value.
- `cttp_head`, `cttp_message`, `cttp_req` and `cttp_res` are also allocated by the caller, and their views borrow the caller's buffer.
- The client is a state machine over `CT_CONN_FREE`, `CONNECT`, `TUNNEL`, `HANDSHAKE`, `HEAD`, `BODY` and `IDLE`. Its head reader already walks past any status below 200 before it hands one to the call, which is the primitive the continuation needs.
- The server already answers a head carrying `Expect: 100-continue`, so it is the peer the new tests need.
- `set_peer_name` in `src/tls/tls.c` sets the `server_name` extension and the verification name from one string, in adjacent lines.
- `--cttp_shared=y` exists in `xmake.lua`; the Android job already builds a shared library and asserts its page alignment.
- The suite is one binary: tests carry tags from a fixed vocabulary, `--expect` fails a run whose selection is the wrong size, and CI runs it twice so a socket crash still reports the parser result.
- Release publishes a source archive per tag after `ci` passed on that commit, rebuilt from the unpacked archive before it is posted.
- `tests/xmake.lua` bakes the certificate and key paths in as compile-time defines.

## Goals / Non-Goals

**Goals:**

- A binary that linked against an earlier release keeps linking and running, and the project finds out from a test rather than from a caller.
- The fields this change adds land before the freeze, so the release that first names an ABI version is the last step of the sequence rather than the first.
- Every promise here is checkable by a command the project already runs: `xmake audit`, `xmake run tests`, a workflow.

**Non-Goals:**

- A binding, an owned copy of a response body, backpressure, a logging hook. The first is the consumer's, and the other three are refused in `docs/roadmap.md` with their reasons.
- HTTP/2 from the client and parallel dialing: their rows change no public API and nothing here waits on them.
- Any change to what a server exports, counts or reports.

## Decisions

### D1: A version word, not a size word

`uint32_t abi_version` becomes the first field of `cttp_client_config`, `cttp_server_config`, `cttp_tls_config` and `cttp_transport`, followed at the end of each struct by `void* reserved[4]`, which a caller zeroes. The transport table is the sharpest case of the four: it is a table of function pointers, so a caller written against an older header hands over a shorter table and an unread install would call through a pointer past its end - which is why installing one answers with a result instead of nothing. `core.h` declares `CTTP_ABI_VERSION`. A call reads only the fields the word covers; a word of zero, or one newer than the library knows, is refused before any other field is touched.

Why not `struct_size` (the Win32 habit): a size follows from the architecture the caller compiled for, so one source declares as many sizes as it has targets, and neither the header nor the changelog can state the value a caller must pass. Android's own NDK guidelines reject size-versioned structs for that reason, and this project ships on Android.

Consequence: a binary compiled before this change passes a struct whose first four bytes are the first half of a pointer. That is almost never `1`, so it is refused rather than misread, which is why the change is marked breaking.

### D2: Structs a caller allocates whole are pinned, not versioned

`cttp_head`, `cttp_message`, `cttp_req`, `cttp_res`, `cttp_header` and `cttp_source` gain no version word. A field added to any of them is a new major version, and the compatibility test is what catches an accidental one.

Why: by the time a library could read a version word out of a message, the caller has already reserved the space, so there is no prefix to speak of and no second chance. A pinning test costs one target; a versioned message costs a branch on every field access and a table of layouts per version.

### D3: The export list is derived from the headers and checked against the object

A new check joins the audit's built-archive set, beside `nodeps`: it parses the declarations in `include/cttp/*.h` — the same scan `plugins/audit/api.lua` already performs — reads the dynamic symbols of the shared archive (`nm -D`, `dumpbin /exports`, `nm -gU`), and reports both directions: declared but not exported, and exported but not declared.

Android links a static OpenSSL, so without a link flag the shared object would also export `OPENSSL_*`. The build gains `-Wl,--exclude-libs,ALL` under GNU ld and lld so the rule holds there; MSVC and ld64 need no equivalent because they export nothing implicit.

Rejected: a hand-maintained version script. It is a third copy of the truth, and the check would then compare two files this project writes instead of a header and an object.

Consequence: the check only runs when a shared archive exists, so one CI job configures `--cttp_shared=y` before `xmake audit`. The Android job already does.

### D4: The compatibility test compiles the previous tag's headers

A separate target, `tests_compat`, is compiled with the include path pointing at headers extracted from a pinned tag at configure time, and linked against this tree's `cttp` and `cttp_tls`. The tag is one line in `tests/compat/tag`, bumped by the release. CI fetches that tag (`fetch-depth: 0`, or a targeted `git fetch`), and a missing tag fails the job rather than skipping it.

The program opens a client against an in-process peer, sends one call and finishes it, so it exercises the layout of a message and a head, the parse path of a response and the symbol addresses of the entry points — the three things that move when an ABI moves.

Rejected: a vendored copy of the previous headers, because two copies of an ABI are the drift this row exists to prevent. Rejected: a committed table of sizes and offsets alone, because it proves nothing about linking.

### D5: The word is `1`, and the release that carries it names it

`CTTP_ABI_VERSION` is `1` from the first commit that ships the mechanism. The version in `core.h` stays 0.x until a release decides otherwise: the word buys the mechanism, and the changelog section for that release is what turns it into a promise.

Why not cut 1.0 here: the version number is R5's decision, made when a tag is made, and this change is not the tag.

### D6: `omit_sni` is a bool whose true value omits

Because zero must mean the default, a field defaulting to "announce" cannot be a `bool sni`. It is `bool omit_sni`, and the default stays the current behavior.

`set_peer_name` splits into two steps: announce the name unless the policy omits it, and verify against the name always. The address branch keeps both of its own, because an address is never announced and is verified as an address.

Rejected: a mode enum. One bit is the whole policy, and an enum invites the combination this API should not express — verifying one name while announcing another, which is a fronting tool rather than an HTTP client.

### D7: `expect_continue` is a client field, and the wait reuses the read deadline

Off by default. When on, the flow is: write the head alone, enter the head state with `awaiting_continue` set, let the existing sub-200 skip consume the interim head, and then either write the body — when a `1xx` arrived and a body remains — or finish the call with the status that arrived.

The bound on the wait is `read_ms`, and the deadline check writes the body when it expires with `awaiting_continue` set instead of failing the call. That is the spec's third scenario, and it is the only place where a deadline expiring is not a failure.

Why reuse `read_ms`: what the client is waiting for is a read, and a second knob is a second value to document, default and test. Rejected: a per-call override, because one field is what the row promises and a caller that needs one call to differ can open a second client.

### D8: Counters live on the client and arrive in one call

`cttp_client_stats` holds `dials`, `reuses`, `expiries` and `calls`, is returned by value like `cttp_server_stats`, and is incremented where the facts already are: a dial, a bind to an idle connection, a deadline, and a finish.

Why "expiries" and not "timeouts": a read deadline and a write deadline are different failures, and the counter says only that a call ended at one of them; `cttp_call_result` says which.

Rejected: extending `cttp_stats` to both roles, because a client has no accepted connection and a server has no queue, and a struct with both would be half zero on each side.

### D9: A failed handshake keeps the reason, for the life of the call

`cttp_call_reason` returns a `cttp_str` into a buffer the connection owns, filled when the handshake fails, valid until `on_finish` returns like every other borrowed view in this layer.

The source is `SSL_get_verify_result` when there is one, else the top of the OpenSSL error queue, written into the buffer as a short sentence by this layer. The `cttp_result` a caller already reads does not change.

Rejected: one result code per cause, because the result is a closed enum shared by every layer and a certificate's reason is not a layer's concern. Rejected: an error queue of our own, because that is a second lifetime for the caller to manage for a string it prints once.

### D10: The Android tier is one job, two triggers, two selections

A `schedule:` entry runs the whole suite on the emulator. A pull request touching `src/net/`, `src/tls/`, `xmake.lua` or `tests/` runs it with `--not-tag=slow`. Each pins its own `--expect`, so the smaller selection is a stated number rather than a silent subtraction.

The job uses an API 35 emulator action, pushes the test binary and the fixtures to `/data/local/tmp`, and runs it there. `tests/` reads `CTTP_TEST_CERT` and `CTTP_TEST_KEY` from the environment first and falls back to the compile-time define, so the desktop tiers keep their paths and the device supplies its own.

Why a pull request drops the clock tests: the emulator's clock is the host's clock, and `slow` is the tag whose assertions are that clock. A red build that means "the machine was busy" is worse than a smaller claim, and the scheduled run keeps the claim whole.

Rejected: excluding the clock tests everywhere, because `idle_timeout` covers the poll and deadline path on bionic, which is the layer this row exists to watch.

### D11: Artifacts are built by the run that publishes them

The release gains one job per toolchain, each configuring shared and static, building, running the suite and staging the headers, the archive, the license and a line naming the toolchain — and, for Android, the exact static OpenSSL it linked. Each job checksums its own output; `publish` needs all of them and attaches them to the tag.

Rejected: a separate artifact workflow, because the row's promise is that the bytes published are the bytes that run's tests proved.

## Risks / Trade-offs

- **A binary compiled before this change is refused rather than misread** → it is 0.x with one consumer, the changelog says so, and the refusal is the safe outcome.
- **The compatibility test depends on a tag existing locally** → the tag lives in `tests/compat/tag` and CI fetches it explicitly; a fetch that fails turns the job red instead of skipping the test.
- **`--exclude-libs,ALL` changes what the Android archive exports** → nothing outside this project linked against those symbols, and the new check shows the resulting set.
- **The emulator is slow and occasionally wrong about time** → pull requests drop the clock tests, and the scheduled run owns the whole claim.
- **Four release jobs multiply the release's wall time** → they are independent, they share the xmake cache, and the archive job already dominates the run.
- **The export check reads only a shared build** → the CI job that configures `--cttp_shared=y` is the one place it is required, and it is already the Android job's shape.

## Migration Plan

Land in this order, because each step is a smaller blast radius than the next:

1. The version word and the reserved tail across three structs, the `CTTP_ABI_VERSION` macro, and the refusal path.
2. `omit_sni`, then `expect_continue` — the two fields the freeze waits for.
3. The client counters and the handshake reason.
4. The export check, then `tests_compat`, then the shared configure step in CI.
5. The emulator job, then the four release jobs.

Callers migrate by setting `abi_version` and nothing else. `docs/api.md` moves with each header change in the same commit; the changelog gains its section at the tag; roadmap rows R2, R4, R6, R7, R8 and R9 move in the commits that close them.

Rollback: steps 2 and 3 revert cleanly as long as they have not shipped. Step 1 cannot be reverted without another break, which is why it goes first and alone.

## Open Questions

- Whether the release that first carries this is `0.6.0` or `1.0.0`: a release decision, answerable at tag time without changing this design.
