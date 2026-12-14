# Roadmap

What cttp intends to do and does not do yet, what the absence costs, and what would close it. Permanent exclusions are not here: they live in the "Out of scope" line of the [README](../README.md) and in the "Not there" table of [api.md](api.md), and they are not waiting on anyone.

| id | item | status | done when |
| --- | --- | --- | --- |
| R1 | HTTP/2 from the client | not started | the client can offer `h2` in ALPN, and a call against an h2-only server completes without dropping the connection |
| R2 | `Expect: 100-continue` | done | a client with the knob on waits for the 1xx, and a server that ignores the expectation still completes the exchange |
| R3 | Parallel dialing | not started | the first two addresses of a resolution are attempted without waiting for the first to fail, and a black-holed leader costs neither `connect_ms` nor the request |
| R4 | Android device tier in CI | done | the suite runs on an API 35 emulator from CI on a schedule and on a change under `src/net/`, `src/tls/`, `xmake.lua` or `tests/` |
| R5 | Release pipeline | done | a tag publishes the artifacts this project promises, with checksums, and `main` still requires the `ci` check |
| R6 | Binary release artifacts | done | a tag publishes one archive per toolchain it names, with checksums, each built and tested in the run that publishes it |
| R7 | A stable ABI for a foreign caller | done | a program built against the previous tag's headers links and runs against a new library, and `xmake audit` fails when the object exports a symbol the declared list does not name |
| R8 | SNI off with verification on | done | a client whose context turns the extension off completes against a server whose default certificate carries the verified name, and the handshake carries no `server_name` |
| R9 | Client visibility | done | a caller reads dials, reuses and deadline expiries from a client the way `cttp_server_stats` reports a server, and a failed handshake answers with the reason the TLS layer gave instead of the code alone |

The status column holds `not started`, `in progress` or `done`, and nothing else. The row moves in the same commit as the work it describes; a row that is dropped leaves the table and the reason goes into that commit's message. The sections below carry the reasoning the table cannot hold.

## R1: HTTP/2 from the client

A client built on this library speaks HTTP/1.1, and its TLS context offers `http/1.1` and nothing else in ALPN.

ALPN is a binding choice rather than a menu: once the server selects a protocol, both sides must speak it, and a client that offered one it cannot speak has to drop the connection. `cttp/h2.h` implements the server half of HTTP/2, meaning it reads request headers and writes response ones; the client half, writing requests and reading responses, has never existed.

The client enforces the binding from the other side: a negotiated protocol that is neither absent nor `http/1.1` fails the connection with `CTTP_EUNSUPPORTED` instead of writing an HTTP/1.1 head into an HTTP/2 stream, which is what would happen if a caller passed an `h2`-offering context to it.

The cost is efficiency and never correctness: one TCP connection and one handshake per concurrent request, no HPACK, and no keepalive ping. Against an ordinary server the exchange is HTTP/1.1 over TLS and is complete.

The work is the peer half of the h2 layer: an HPACK encoder (the literal-only form is legal, and the dynamic table is an optimisation), `cttp_res_from_fields` as the twin of `cttp_req_from_fields`, the client side of stream states and flow control, and GOAWAY and RST handling. Two to four weeks is the honest range.

Nothing in the public client API has to change for it: a call is already the unit, so `cttp_client_send` and its callbacks survive a connection that carries several calls, and the change stays inside `client.c` and `h2.c`.

## R2: `Expect: 100-continue`

The client writes the head and the body back to back, so a server that would reject an upload before the bytes arrive cannot save the round trip.

It is one connection state between the head and the body, one config field off by default, and the read deadline as the bound on the wait: a server that ignores the head would otherwise stall the exchange until `read_ms`, and an expiry writes the body rather than failing the call.

The exchange only counts as done when both halves of the row's sentence hold, because the interesting case is a server that never answers the expectation: the request must still go out, late but whole.

## R3: Parallel dialing

A connect walks the addresses a resolver returns, one at a time, so a host whose first address is a black hole costs the full `connect_ms` before the second is tried.

Racing the first two attempts belongs here rather than in the socket layer, because it is a policy about an address list; the pieces it needs, a non-blocking dial and a per-attempt deadline, arrive with the client layer.

When it lands, the loser of the race has its socket closed and its address remembered for the next dial, which is why this is a scheduler change inside `client.c` and not a second dial path.

## R4: Android device tier in CI

The build is proven on every pull request: `libcttp.so` links for arm64 against a pinned static OpenSSL, the test binary links for x86_64, and CI asserts the page alignment the loader demands. Nothing runs.

Running is the missing half, and it needs a device or an emulator: the dynamic loader and bionic's socket behaviour are both invisible to a link step. The client raised the stake: a caller now dials, pools, streams and verifies through the archive, so a link that passes proves less than it did when this row was written.

Before the row can close, `tests/xmake.lua` must resolve its certificate paths on the device rather than at build time (they move to `/data/local/tmp`), and the slow tags need a decision: run them on an emulator and accept the flake, or exclude them there and say so, because the timing tests are the only ones that measure a real clock.

Triggering is part of the row: a nightly run plus a pull request that touches `src/net/`, `src/tls/`, `xmake.lua` or `tests/`, so a platform change is verified where it matters and an everyday pull request pays nothing.

## R5: Release pipeline

A tag publishes, and nothing else does: the version in `core.h`, the section the changelog names, and the commit `main` carries and `ci` proved have to be one and the same. What ships is the source archive, checksummed and rebuilt from the tag before it is posted.

There is no "Unreleased" section: a section appears when its tag does, so a version bump without its prose is a red build instead of a quiet release.

What a version promises is source compatibility and what ships is source, so this row closes without a binary artifact; artifacts per toolchain are [R6](#r6-binary-release-artifacts).

The row closes on the first published release, not on the workflow that would publish one: until a tag has produced its archives and its body, the pipeline is a claim, and the release that closes this row is the evidence.

## R6: Binary release artifacts

Source stays the promise: this library is vendored by copying two directories, so an archive built somewhere else buys a caller little that its own compiler cannot produce from the same bytes.

What it does buy is the caller who wants a prebuilt archive and not a checkout. That caller appeared in December 2026 — a Flutter application replacing a Rust HTTP client, shipping one Windows binary and three Android ABIs, each of which would otherwise compile the same static OpenSSL. Every tag now publishes one archive per named toolchain beside the source archive — `windows-x64-clang`, `linux-x64-gcc14`, `macos-arm64-clang`, `android-arm64-v8a` — each built and tested in the run that publishes it and each carrying its own checksum. The Android archive names the exact static OpenSSL it linked, because that artifact carries the build and the source archive does not.

The publishing job needs every artifact job, so a run whose tests fail publishes nothing: the archives that reach a release are the bytes the run's own tests passed on.

## R7: A stable ABI for a foreign caller

Every promise this library makes today is a promise to a C program compiled against this tree. A caller that binds once and ships binaries makes a larger one: it holds the layout of every struct and the address of every symbol, and it cannot be recompiled by the change that moves one.

That is what this row is for, and it is not a claim that the API is finished. It is a claim that a version's layout and symbol set do not move under a caller that already linked, so replacing a library file is not replacing a program.

What it adds: a version word as the first field of each struct a caller fills in, so a library reads only the prefix a caller declared and never past it; a reserved tail, so a field added later fits without a new size; a declared list of exported symbols, compared with the dynamic table on every run, so a symbol that became public by accident is caught rather than shipped; and a test that links the previous tag's headers and calls through the new archive. The word is a version and not a size, because a size follows from the architecture the caller compiled for, and one source then declares as many sizes as it has targets.

The structs a caller allocates whole — a head, a message, a parsed request — are the harder half, because a field there moves a layout nothing declared. Their rule is settled where the code changes rather than here.

What it does not add: a binding, and a table of function pointers. A binding owns what only it can own — copying a borrowed span before the callback returns, a queue with a ceiling, a thread that polls — and none of that belongs in a layer that also runs on a bare socket. A table of function pointers buys a caller that never relinks and charges every call an indirection and every function an entry in a table someone must remember to edit; that trade is worth making when a binding exists that cannot be rebuilt alongside this tree, and not before.

The order matters: [R2](#r2-expect-100-continue) and [R8](#r8-sni-off-with-verification-on) each add a field, and a layout that is still growing cannot be declared stable. They land first, and the freeze follows in the release that first names a version.

## R8: SNI off with verification on

A client names the host it wants in the first flight of a handshake, in the clear, because one address may answer for many names and the server picks a certificate by that name. That is the `server_name` extension, and it is the only thing a hostname is used for on the wire.

Verification uses the same name for another purpose: the certificate that arrives must carry it. The two are independent — what a client says and what it accepts — and this library sets both from one string in adjacent lines, so a caller has both or neither and cannot have one without the other.

Separating them is a field and a branch, and the branch is the row: a caller that reaches a dedicated address by name has reasons to stop announcing it, some servers refusing a name they do not serve and some paths watching for the names that cross them, while still refusing a certificate that does not carry it.

The cost, and the reason this is a knob and not a default: without the extension the server answers with the certificate of its default site. When that name is not the verified one the handshake fails, and that failure is the correct result rather than a bug to route around. A caller that turns the extension off on shared hosting has chosen an unreachable handshake, and the API page has to say so.

It ends with ECH, RFC 9849, which encrypts the whole first flight instead of hiding one field and which OpenSSL carries upstream from 4.0. Until a platform ships it this switch is the only way to stop the announcement, because most language runtimes choose the name below the layer their HTTP stack exposes.

## R9: Client visibility

A server reports what it did — polls, reads, writes, replies, copies — and a client reports one number: how many connections it holds. A caller diagnosing a pool that never reuses a connection, a deadline that expires under a load it thought it had sized for, or a handshake that failed for a reason this layer flattened to one code has nothing to read.

What it adds: the counters the server already keeps, for the client; and the reason the TLS layer gave, not only `CTTP_EPROTO`, when a handshake fails. A certificate that expired, a name that did not match and a protocol version the peer refused are three different problems with three different fixes, and a code that cannot separate them is a log message the caller has to re-derive.

What it does not add: a logging hook. A callback that prints is a policy a caller already owns, and a library that grows one has grown a format, a level and a destination.
