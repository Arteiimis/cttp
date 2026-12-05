# Roadmap

What cttp intends to do and does not do yet, what the absence costs, and what would close it. Permanent exclusions are not here: they live in the "Out of scope" line of the [README](../README.md) and in the "Not there" table of [api.md](api.md), and they are not waiting on anyone.

| id | item | status | done when |
| --- | --- | --- | --- |
| R1 | HTTP/2 from the client | not started | the client can offer `h2` in ALPN, and a call against an h2-only server completes without dropping the connection |
| R2 | `Expect: 100-continue` | not started | a client with the knob on waits for the 1xx, and a server that ignores the expectation still completes the exchange |
| R3 | Parallel dialing | not started | the first two addresses of a resolution are attempted without waiting for the first to fail, and a black-holed leader costs neither `connect_ms` nor the request |
| R4 | Android device tier in CI | not started | the suite runs on an API 35 emulator from CI on a schedule and on a change under `src/net/`, `src/tls/`, `xmake.lua` or `tests/` |
| R5 | Release pipeline | not started | a tag publishes the artifacts this project promises, with checksums, and `main` still requires the `ci` check |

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

Today a release is a tag and a source archive. What the project promises beyond that is undecided, and this row exists so the decision has a home.

The shape it will take: a tag runs the full matrix, publishes the source archive and the binary artifacts a release promises, and records a checksum per artifact. The Android artifact is the one with moving parts, because it links a third-party OpenSSL: the release notes have to name the exact build used, and the pipeline has to re-derive the prefix it was tested with rather than trusting a cache.

The device tier (R4) rides here when it arrives: a release is the moment a device run is worth its minutes, and the pipeline is where those minutes belong.

Closing the row means the artifacts and their checksums exist for one tag, and `main` still requires the `ci` check, because a push that skips it is how a broken parser shipped once.
