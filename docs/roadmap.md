# Roadmap

What cttp intends to do and does not do yet, what the absence costs, and what would close it. Permanent exclusions are not here: they live in the "Out of scope" line of the [README](../README.md) and in the "Not there" table of [api.md](api.md), and they are not waiting on anyone.

| id | item | status | done when |
| --- | --- | --- | --- |
| R1 | HTTP/2 from the client | not started | the client can offer `h2` in ALPN, and a call against an h2-only server completes without dropping the connection |
| R2 | `Expect: 100-continue` | not started | a client with the knob on waits for the 1xx, and a server that ignores the expectation still completes the exchange |
| R3 | Parallel dialing | not started | the first two addresses of a resolution are attempted without waiting for the first to fail, and a black-holed leader costs neither `connect_ms` nor the request |
| R4 | Android device tier in CI | not started | the suite runs on an API 35 emulator from CI on a schedule and on a change under `src/net/`, `src/tls/`, `xmake.lua` or `tests/` |
| R5 | Release pipeline | in progress | a tag publishes the artifacts this project promises, with checksums, and `main` still requires the `ci` check |
| R6 | Binary release artifacts | not started | a tag publishes one archive per toolchain it names, with checksums, each built and tested in the run that publishes it |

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

Adding it needs one more connection state between the head and the body and one config field, off by default: a server that ignores the header would otherwise stall the exchange until `read_ms`.

The exchange only counts as done when both halves of the row's sentence hold, because the interesting case is a server that never answers the expectation: the request must still go out, late but whole.

## R3: Parallel dialing

A connect walks the addresses a resolver returns, one at a time, so a host whose first address is a black hole costs the full `connect_ms` before the second is tried.

Racing the first two attempts belongs here rather than in the socket layer, because it is a policy about an address list; the pieces it needs, a non-blocking dial and a per-attempt deadline, arrive with the client layer.

When it lands, the loser of the race has its socket closed and its address remembered for the next dial, which is why this is a scheduler change inside `client.c` and not a second dial path.

## R4: Android device tier in CI

The build is proven on every pull request: `libcttp.so` links for arm64 against a pinned static OpenSSL, the test binary links for x86_64, and CI asserts that every LOAD segment of the shared library is aligned to sixteen kilobytes. Nothing runs.

Running is the missing half, and it needs a device or an emulator: the dynamic loader and bionic's socket behaviour are both invisible to a link step.

Before the row can close, `tests/xmake.lua` must resolve its certificate paths on the device rather than at build time (they move to `/data/local/tmp`), and the slow tags need a decision: run them on an emulator and accept the flake, or exclude them there and say so, because the timing tests are the only ones that measure a real clock.

Triggering is part of the row: a nightly run plus a pull request that touches `src/net/`, `src/tls/`, `xmake.lua` or `tests/`, so a platform change is verified where it matters and an everyday pull request pays nothing.

## R5: Release pipeline

A tag publishes, and nothing else does: the version in `core.h`, the section the changelog names, and the commit `main` carries and `ci` proved have to be one and the same. What ships is the source archive, checksummed and rebuilt from the tag before it is posted.

There is no "Unreleased" section: a section appears when its tag does, so a version bump without its prose is a red build instead of a quiet release.

What a version promises is source compatibility and what ships is source, so this row closes without a binary artifact; artifacts per toolchain are [R6](#r6-binary-release-artifacts).

The row closes on the first published release, not on the workflow that would publish one: until a tag has produced its archives and its body, the pipeline is a claim, and the run that releases 0.5.0 is the evidence.

## R6: Binary release artifacts

A release publishes source, and that is the promise: this library is vendored by copying two directories, so an archive built somewhere else buys a caller little that its own compiler cannot produce from the same bytes.

The cost is a caller who wants a prebuilt archive and has to build one. When such a caller appears, the row closes with one artifact per toolchain, named for it — `windows-x64-msvc`, `linux-x64-gcc14`, `macos-arm64-clang`, `android-arm64-v8a` — each built and tested in the run that publishes it and each checksummed. The Android one has to name the exact static OpenSSL it linked, because the artifact carries that build and the source archive does not.
