# Changelog

All notable changes to this project are documented here, in the format of [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.5.0] - 2026-12-06

### Added

- Parsing and composing HTTP/1.1 over bytes the caller has already read, without allocating and without copying.
- HTTP/2 on the server side: frames, HPACK, flow control, and one connection carrying many streams.
- Non-blocking sockets, `poll` and a monotonic clock, behind the one layer that talks to the OS.
- TLS 1.2 and newer through OpenSSL: one context for both roles, and ALPN to choose HTTP/1.1 or HTTP/2.
- One handler for both protocols on one port, with keep-alive, pipelining, timeouts, and `400`, `413`, `431`, `501` and `505` for the requests it will not serve.
- A client that pools connections per authority — dial, TLS and deadlines per call — and leaves redirects, cookies and name resolution to the caller.
- `cttp.h`, the whole API in one include, with every layer header also compiling on its own.

[0.5.0]: https://github.com/Arteiimis/cttp/releases/tag/v0.5.0
