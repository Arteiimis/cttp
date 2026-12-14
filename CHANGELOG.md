# Changelog

All notable changes to this project are documented here, in the format of [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.6.0] - 2026-12-15

### Added

- `CTTP_ABI_VERSION`: every struct a caller fills in now opens with a version word and closes with four reserved pointer slots, so a field added later takes a new word rather than a new offset, and a library never reads past the end of the header that compiled the caller.
- `cttp_tls_config.omit_sni`: verify the peer's name without announcing it in the handshake.
- `cttp_client_config.expect_continue`: send `Expect: 100-continue` and hold the body until the response arrives, waiting no longer than `read_ms`.
- `cttp_client_stats` and `cttp_client_counters`: how many addresses one client dialled, how many connections it reused, how many calls ended at a deadline, and how many finished.
- `cttp_call_reason`: what a failed call saw when the layer that failed it kept a reason — an expired certificate, a name that did not match, an authority that is not trusted.
- `cttp_net_reason`, and the `reason` hook on `cttp_transport`, so a transport of the caller's own can answer the same question.

### Changed

- `cttp_client_config`, `cttp_server_config`, `cttp_tls_config` and `cttp_transport` must now carry `.abi_version = CTTP_ABI_VERSION`, which is a change to every initializer of those four; a zero, or a word newer than the library knows, is refused before any other field is read.
- `cttp_net_set_transport` answers with `cttp_result` and leaves the installed transport alone when it refuses a table.
- `cttp_stats.polls` counts the polls that found work; an iteration that timed out waiting no longer counts.
- Building a shared library on Windows exports the API; before, the DLL exported nothing and the import library resolved nothing, so only static builds worked there.

## [0.5.2] - 2026-12-09

### Changed

- Parsing a request or response head is materially faster: the entry point no longer walks the head twice, and field names are compared case-insensitively eight bytes at a time.
- `cttp_req_parse` and `cttp_res_parse` answer `CTTP_EPROTO` for a head that is not yet whole when the bytes already in it cannot become a legal start line; before, they waited for more bytes.

## [0.5.1] - 2026-12-08

### Security

- A handler no longer reads a borrowed reply body after `on_finish` released it: a peer could reset the stream while the reply was still queued, and the bytes then went out from freed memory.
- The request a handler reads in `on_body` and `on_finish` stays valid for the whole exchange; before, HTTP/2 handed out views into the receive buffer that the next read overwrote, so a handler routing on the path read whatever bytes arrived next.
- A field value carrying CR, LF, NUL or DEL is rejected on the decoded-field path as the HTTP/1 parser already rejected it, which closes log injection on the way in and a response split on the way out.
- A reply whose declared length disagrees with the body it carries is refused instead of desynchronizing the connection that carries it.

### Fixed

- An HTTP/2 header list is bounded by `max_header` whatever its encoding; a single HEADERS frame could carry twice the budget.
- An HTTP/2 request that declares a content length and ends without it is rejected instead of reaching the handler as a complete request.
- END_STREAM on a CONTINUATION frame is ignored, as RFC 9113 requires, so two hops agree about where a request ends.
- `cttp_h2_mem_size` saturates instead of wrapping on an extreme config, and `cttp_h2_init` refuses a block that would have been sliced past its end.
- A server that fails to bind releases the platform layer it started.
- Closing a server whose connection array never allocated no longer walks it.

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
[0.5.1]: https://github.com/Arteiimis/cttp/compare/v0.5.0...v0.5.1
[0.5.2]: https://github.com/Arteiimis/cttp/compare/v0.5.1...v0.5.2
[0.6.0]: https://github.com/Arteiimis/cttp/compare/v0.5.2...v0.6.0
