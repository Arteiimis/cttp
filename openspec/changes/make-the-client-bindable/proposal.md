# Proposal

## Why

The first consumer of the client is not a C program: it binds once and ships binaries, so it holds every struct layout and every symbol address this repository can still change under it. Four gaps block that caller — no ABI contract, a TLS knob it cannot express, an Android target proven only to link, and releases that carry source alone — and two of the rows that close the remaining gaps add fields, so those rows have to land before any layout can be called stable.

## What Changes

- A version word as the first field of `cttp_client_config`, `cttp_server_config` and `cttp_tls_config`, with a reserved tail, and a rule for the structs a caller allocates whole. A zero or unknown version is refused instead of read past. **BREAKING**: a caller that leaves the field at zero stops working.
- A declared list of exported symbols, and an `xmake audit` check that compares it with the dynamic symbol table, so a symbol that became public by accident fails the build.
- A compatibility test: a program built against the previous tag's headers links and runs against the archive this tree produces.
- `cttp_tls_config.sni`: the client stops announcing the peer name while still verifying the certificate against it.
- `expect_continue` on the client: the head goes out alone and the body follows the `1xx`, and a server that never answers the expectation still receives the whole request.
- `cttp_client_stats`, reporting what `cttp_server_stats` already reports for a server, and the reason the TLS layer gave when a handshake fails, instead of `CTTP_EPROTO` alone.
- The Android tier: the suite runs on an API 35 emulator from CI, on a schedule and on a pull request that touches the platform, TLS, build or test paths, with certificate paths resolved on the device.
- A tag publishes one archive per toolchain — `windows-x64-msvc`, `linux-x64-gcc14`, `macos-arm64-clang`, `android-arm64-v8a` — each built and tested in the run that publishes it, each checksummed, and the Android one naming the static OpenSSL it linked.

Not in this change: HTTP/2 from the client, parallel dialing, a binding, an owned copy of a response body, and a logging hook. The first two are their own rows and change no public API; the rest are decisions this change records rather than implements.

## Capabilities

### New Capabilities

- `client-abi`: what a version of this library promises a binary that already linked — which layouts may grow and how, which symbols are public, and the test that proves both.
- `tls-policy`: how a client names the peer it verifies, and the arrangement where the name is checked but not announced.
- `client-requests`: how a request reaches the wire — head and body together, or head, verdict, body.
- `diagnostics`: the counters and the failure reasons a caller reads to tell one problem from another.
- `android-support`: what the Android target is proven to do, and where that proof runs.
- `release-artifacts`: what a tag publishes beyond source.

### Modified Capabilities

None. These are the first specs in this repository, so every capability is new.

## Impact

- `include/cttp/client.h`, `server.h`, `tls.h`: three configuration structs grow, and the surface gains functions for the counters and for a handshake's reason. `include/cttp/net.h`: `cttp_transport` gains the same version word and reserved tail, because it is the one caller-filled struct the socket layer calls through, and installing it starts answering with a result. `docs/api.md` is checked mechanically against all of it and moves in the same commit.
- `src/client/client.c`: a connection state between head and body, and the counters. `src/tls/tls.c`: `set_peer_name` splits into naming and verifying, and a failing handshake keeps the reason OpenSSL gave.
- `xmake.lua` and a version script: the export list. `plugins/audit`: the check that reads it. `tests/`: cases for each new field and the cross-version link test.
- `.github/workflows/ci.yml`: an emulator job and its trigger. `.github/workflows/release.yml`: one artifact job per toolchain.
- `docs/roadmap.md` rows R2, R4, R6, R7, R8 and R9 move in the commits that close them; `CHANGELOG.md` gains its section when the tag does.
- Outside this repository: the consumer's binding, which owns the copies, the queue and the poll thread.
