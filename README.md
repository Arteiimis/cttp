# cttp

Zero-copy HTTP/1.1 and HTTP/2 in C23, in five layers:

| layer | header | what it does |
| --- | --- | --- |
| core | `cttp.h` | parses and writes HTTP/1.1 bytes; opens no socket, file, thread or clock, never allocates |
| h2 | `cttp_h2.h` | frames, HPACK, one connection carrying many streams; never touches a socket |
| platform | `cttp_net.h` | the only code that calls the OS: non-blocking sockets, poll, clock |
| tls | `cttp_tls.h` | OpenSSL behind a transport table; the layers above never mention it |
| server | `cttp_server.h` | h1 and h2 on one port, keep-alive, pipelining, flow control, timeouts, `400/413/431/501/505` |

Each layer is one archive built from one directory: `cttp` from `src/core`, `cttp_h2` from `src/h2`, `cttp_net` from `src/net`, `cttp_tls` from `src/tls`, `cttp_server` from `src/server`, depending on each other in that order. A program that does not create a TLS context never links OpenSSL.

Out of scope: HTTP/3, DNS, compression, URL decoding, trailers, server push, and an HTTP client, routing, cookies or multipart. The parser is symmetric (`cttp_response_parse`), so a client is a thin layer on `cttp_net`.

## Benchmarks

Against picohttpparser, both in one process, one compiler (`clang -O3`), one set of input bytes: `phr_parse_request` against `cttp_request_parse`, median of three runs, Ryzen 7 5800H / Windows 11.

| input | picohttpparser | cttp |
| --- | ---: | ---: |
| request line only, 46 B | 32.4 ns | **18.7 ns** |
| 8 headers, 284 B | 136 ns | **133 ns** |
| 8 headers with 48-byte values, 486 B | 166 ns | **92 ns** |
| 31 headers, 745 B | 399 ns | **329 ns** |

picohttpparser locates the method, target and header spans and rejects control bytes. cttp does the same plus framing decisions (TE/CL conflict, chunked, keep-alive, `expect_continue`) and the path/query split, in the same pass. The harness is not vendored: `bench/BASELINE.md` has the download URLs, the compile line, the server-side numbers and the full tables.

## Usage

Core, on a buffer you already read into:

```c
struct cttp_header fields[32];
struct cttp_request req;
if (cttp_request_parse(buf, head_len, &req, fields, 32) != CTTP_OK) { /* 400 */ }

size_t cursor = 0;
struct cttp_str host;
if (cttp_header_next(fields, req.header_count, CTTP_SLIT("host"), &cursor, &host)) { /* ... */ }

struct cttp_body_decoder dec;
cttp_body_decoder_init(&dec, &req.body);
size_t consumed = 0;
struct cttp_str slice;
while (cttp_body_next(&dec, data, len, &consumed, &slice) == CTTP_OK) {
  /* slice borrows data; re-feed from data + consumed */
}
```

Server:

```c
static void on_request(void* user, struct cttp_stream* s) {
  (void)user;
  (void)cttp_stream_respond(s, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("hi\n"));
}

int main(void) {
  struct cttp_server_handler handler = {.on_request = on_request};
  struct cttp_server_config cfg = {.host = "127.0.0.1", .port = 8080, .http2 = true};
  struct cttp_server* srv = cttp_server_create(&cfg, &handler);
  if (!srv) return 1;
  for (;;) {
    if (!cttp_server_poll(srv, 200)) break;
  }
  cttp_server_destroy(srv);
}
```

The same handler serves h1 and h2: `cttp_stream_protocol` and `cttp_stream_id` say which exchange it is, and `cttp_stream_respond` dispatches to whichever layer owns the stream. Add `.tls = cttp_tls_create("cert.pem", "key.pem", true)` and ALPN decides h2 versus h1 on the same port; without it, `http2` means h2c by prior knowledge.

Config fields, all optional (zero means the default):

| field | default | meaning |
| --- | --- | --- |
| `host` | all interfaces | bind address |
| `port` | free port | `cttp_server_port` reports the one in use |
| `max_conns` | 64 | capped at 511, the size of one poll batch |
| `max_body` | 64 KiB | bounds the accepted body and the receive buffer |
| `out_cap` | 4 KiB | per-connection response head buffer |
| `backlog` | 128 | listen backlog |
| `idle_timeout_ms` | 60000 | close a silent connection |
| `read_timeout_ms` | 10000 | answer `408` to a stalled request or reader |
| `tls` | null | a `struct cttp_tls*`; every connection handshakes first |
| `http2` | false | accept h2c by sniffing the client preface |
| `max_streams` | 16 | concurrent h2 streams per connection |
| `max_header` | 8 KiB | header list per h2 stream, and the block reassembly buffer |

Rules that matter:

- Every view is borrowed. Keep the input buffer alive and unmoved while you use the message; nothing is copied and nothing is allocated.
- Answer each request once: from `on_request` when it has no body, from `on_end` after `on_body` delivered the body. `on_body` spans are valid only inside the callback.
- `cttp_stream_respond` sends the body straight from its own memory with scatter/gather, so hand over static, arena or mapped memory and keep it valid until the enclosing `cttp_server_poll` returns. Use `cttp_stream_writer` plus `cttp_stream_send` for generated h1 bodies.
- `on_finish` fires when the response is fully written, or when the exchange was aborted: free per-exchange state there, not in `on_end`.
- Replies are written in batches of up to 16 per `sendv`; replies on one connection are serialized, so a slow reader delays only its own pipeline.

## Build

```sh
xmake                     # clang, -std=c23: five libraries and the test binary
xmake --all               # add the examples and the benchmarks
xmake run tests           # every test, in about 2.4 s
xmake run tests --tag=tls # one tag out of the vocabulary, see docs/testing.md
xmake run tests --list    # what a selector would run, without running it
xmake nodeps              # the core archive names no platform symbol
xmake run http_server 8099                        # h1 and h2c
xmake run http_server 8099 tests/cert.pem tests/key.pem   # h1 and h2 over TLS
xmake f -m release && xmake run bench_parse && xmake run bench_server
```

POSIX builds from the same commands through `src/net/cttp_net_posix.c`; on Windows the platform layer links `ws2_32`. TLS is the only dependency outside the C library: set `CTTP_OPENSSL` to an OpenSSL prefix (`include/openssl`, `lib/VC/x64/MD/libssl.lib`); the default is `D:/scoop/apps/openssl/current`. The test binary links every layer, so it needs those DLLs on `PATH` even for a run that selects no TLS test.

## License

GPL-3.0-or-later, see `LICENSE`.
