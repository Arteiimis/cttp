# cttp

Zero-copy HTTP/1.1 and HTTP/2 in C23, in five layers:

| layer | header | what it does |
| --- | --- | --- |
| core | `cttp.h` | parses and writes HTTP/1.1 bytes; opens no socket, file, thread or clock, never allocates |
| h2 | `cttp_h2.h` | frames, HPACK, one connection carrying many streams; never touches a socket |
| platform | `cttp_net.h` | the only code that calls the OS: non-blocking sockets, poll, clock |
| tls | `cttp_tls.h` | OpenSSL behind a transport table; the layers above never mention it |
| server | `cttp_server.h` | h1 and h2 on one port, keep-alive, pipelining, flow control, timeouts, `400/413/431/501/505` |

Each layer is one archive built from one directory: `cttp` from `src/core`, `cttp_h2` from `src/h2`, `cttp_net` from `src/net`, `cttp_tls` from `src/tls`, `cttp_server` from `src/server`, depending on each other in that order. A program that does not create a TLS context never links OpenSSL. `docs/api.md` is one page per layer: what to call, and whose memory you are touching.

Out of scope: HTTP/3, DNS, compression, URL decoding, trailers, server push, and an HTTP client, routing, cookies or multipart. The parser is symmetric (`cttp_res_parse`), so a client is a thin layer on `cttp_net`.

## Benchmarks

Against picohttpparser, both in one process, one compiler (`clang -O3`), one set of input bytes: `phr_parse_request` against `cttp_req_parse`, Ryzen 7 5800H / Windows 11.

| input | picohttpparser | cttp 0.2.0 |
| --- | ---: | ---: |
| request line only, 46 B | 32.4 ns | **25.2 ns** |
| 8 headers, 284 B | 136 ns | **185 ns** |
| 31 headers, 745 B | 399 ns | **481 ns** |

Read the two columns with one caveat: the picohttpparser run predates 0.2.0, whose `cttp_req_parse` now does the head scan itself (it returns `CTTP_NEED_MORE` until the head is whole, where the old entry point expected the caller to have scanned first). The old cttp numbers timed only the second half of that work, which is why this table no longer shows cttp ahead. Re-run `bench/BASELINE.md`'s harness for a like-for-like comparison.

picohttpparser locates the method, target and header spans and rejects control bytes. cttp does the same plus framing decisions (TE/CL conflict, chunked, keep-alive, `expect_continue`) and the path/query split, in the same pass. The harness is not vendored: `bench/BASELINE.md` has the download URLs, the compile line, the server-side numbers and the full tables.

## Usage

Core, on a buffer you already read into:

```c
cttp_header fields[32];
cttp_req req = {.fields = fields, .field_cap = 32};
if (cttp_req_parse(&req, buf, len) != CTTP_OK) { /* 400 */ }

cttp_str host;
if (cttp_field_find(req.fields, req.field_count, CTTP_LIT("host"), &host)) {
  /* present, and a present-but-empty value is a hit */
}

cttp_body_decoder dec;
cttp_body_init(&dec, &req.body);
size_t used = 0;
cttp_str span;
while (cttp_body_next(&dec, data, len, &used, &span) == CTTP_OK) {
  /* span borrows data; re-feed from data + used */
}
```

Composing a head is one value, in both directions:

```c
char head[512];
cttp_writer w;
cttp_writer_init(&w, head, sizeof head);
cttp_head h = {
  .status = 200,
  .content_type = CTTP_LIT("text/plain"),
  .len = body.len,           /* CTTP_LEN_NONE -> chunked */
  .date = cttp_net_now(),    /* 0 -> no Date field */
  .flags = CTTP_H_KEEP_ALIVE,
};
if (!cttp_head_put(&w, &h)) { /* w.err says ENOSPC or EINVAL */ }
```

Server:

```c
static void on_request(void* user, cttp_stream* s) {
  (void)user;
  cttp_reply r = {
    .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
    .body = CTTP_LIT("hi\n"),
  };
  (void)cttp_stream_reply(s, &r);
}

int main(void) {
  cttp_server_config cfg = {
    .handler = {.on_request = on_request},
    .addr = {.host = "127.0.0.1", .port = 8080},
    .http2 = true,
  };
  cttp_server* srv = nullptr;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) return 1;
  while (cttp_server_poll(srv, 200)) { }
  cttp_server_close(srv);
}
```

The same handler serves h1 and h2: `cttp_stream_proto` and `cttp_stream_id` say
which exchange it is, and `cttp_stream_reply` dispatches to whichever layer owns
the stream. Add a TLS context and ALPN decides h2 versus h1 on the same port:
`cttp_tls_attach(); cttp_tls_open(&tls, &(cttp_tls_config){.cert = ..., .key = ...,
.alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")}, .alpn_count = 2});`
Without it, `http2` means h2c by prior knowledge.

One reply value, three body shapes, all working on both protocols:

| shape | when the bytes go away | use for |
| --- | --- | --- |
| `body` borrowed (default) | after `on_finish` | static, arena or mapped memory |
| `body` + `CTTP_R_COPY` | when `cttp_stream_reply` returns | formatted text, stack buffers |
| `source` | read as the connection drains | generated or huge bodies, constant memory; `len` must be `CTTP_LEN_NONE` on h1 (chunked) and may be exact on h2 |

```c
/* a generated body: the handler does not know how much is in flight */
static size_t read_body(void* ctx, char* dst, size_t cap) { /* 0 ends the body */ }

static void on_body(void* user, cttp_stream* s, cttp_str span, bool last) {
  (void)user;
  struct upload* up = cttp_stream_user(s); /* set in on_request */
  up->bytes += span.len;
  if (!last) return;
  char line[64];
  int n = snprintf(line, sizeof line, "received %zu bytes\n", up->bytes);
  cttp_reply r = {
    .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
    .body = {line, (size_t)n},
    .flags = CTTP_R_COPY,
  };
  (void)cttp_stream_reply(s, &r);
}

static void on_request_streaming(void* user, cttp_stream* s) {
  cttp_reply r = {
    .head = {.status = 200, .content_type = CTTP_LIT("application/octet-stream"),
             .len = CTTP_LEN_NONE},          /* chunked on h1, no length on h2 */
    .source = {.ctx = nullptr, .read = read_body},
  };
  (void)cttp_stream_reply(s, &r);
}
```

A copied body has to fit the space `cttp_stream_space` reports; when it does not,
the call returns false, queues nothing, and the handler may answer again smaller.
A body of any size belongs on the `source` path: it is pulled one output buffer
at a time, so a 10 MB body costs the same memory as a 1 KB one.

Config fields, all optional (zero means the default):

| field | default | meaning |
| --- | --- | --- |
| `handler` | required | the five callbacks and their `user` pointer |
| `addr` | all interfaces, free port | bind address; `cttp_server_port` reports the one in use |
| `max_conns` | 64 | capped at 511, the size of one poll batch |
| `max_body` | 64 KiB | bounds the accepted body and the receive buffer |
| `out_cap` | 4 KiB | per-connection response buffer: heads, copied bodies, one chunk of a stream |
| `backlog` | 128 | listen backlog |
| `idle_ms` | 60000 | close a silent connection |
| `read_ms` | 10000 | answer `408` to a stalled request or reader |
| `tls` | null | a `cttp_tls*`; every connection handshakes first |
| `http2` | false | accept h2c by sniffing the client preface |
| `max_streams` | 16 | concurrent h2 streams per connection |
| `max_header` | 8 KiB | header list per h2 stream, and the block reassembly buffer |

Rules that matter:

- Every view is borrowed. Keep the input buffer alive and unmoved while you use
  the message; nothing is copied and nothing is allocated.
- Answer each request once: from `on_request` when it has no body, or from the
  `on_body` call whose `last` is true. A body span is valid only inside the
  callback.
- `on_finish` fires when the response is fully written, or when the exchange was
  aborted: free per-exchange state there, not in `on_body`.
- Replies are written in batches of up to 16 per `send`; replies on one
  connection are serialized, so a slow reader delays only its own pipeline.
- A streamed reply owns that connection until its last chunk is queued, so
  pipelining pauses behind a source; it resumes with the next request.

What this API does not do, so you do not look for it:

| Not there | Why, and what to do instead |
| --- | --- |
| a request body larger than `max_body` | The h1 receive buffer holds the message until the body ends, so `max_body` also sizes memory per connection: 64 connections at 1 MiB is 64 MiB. |
| trailers on a response, server push, HTTP/3 | Out of scope; `reply.head.fields` is the seam a trailer flag would use. |
| routing, cookies, multipart, compression, URL decoding | A handler is a function over a request; all of this is yours to add. |
| an event loop of your own | `cttp_server_poll` owns `poll`; there is no "give me the fd and the per-connection step" entry point yet. |
| threads | One thread owns one `cttp_server`. Nothing here locks, and nothing is safe to call from a second thread. |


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

POSIX builds from the same commands through `src/net/cttp_net_posix.c`; on Windows the platform layer links `ws2_32`. TLS is the only dependency outside the C library. On POSIX it links the system `ssl` and `crypto`. On Windows there is no built-in OpenSSL path: `CTTP_OPENSSL` must name an install with `include/openssl` and `lib/VC/x64/MD/libssl.lib`, and the build refuses to configure without it, so run `setx CTTP_OPENSSL C:/OpenSSL-Win64` once and open a new shell. The test binary links every layer, so it needs those DLLs on `PATH` even for a run that selects no TLS test.

## License

GPL-3.0-or-later, see `LICENSE`.
