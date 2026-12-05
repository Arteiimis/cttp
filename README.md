# cttp

[![ci](https://github.com/Arteiimis/cttp/actions/workflows/ci.yml/badge.svg)](https://github.com/Arteiimis/cttp/actions/workflows/ci.yml)

Zero-copy HTTP/1.1 and HTTP/2 in C23: a parser that never allocates, a server that calls `poll` on one thread, five layers you can link one at a time.

| layer | header | what it does |
| --- | --- | --- |
| core | `core.h` | parses and writes HTTP/1.1 bytes; opens no socket, file, thread or clock, never allocates |
| h2 | `h2.h` | frames, HPACK, one connection carrying many streams; never touches a socket |
| platform | `net.h` | the only code that calls the OS: non-blocking sockets, poll, clock |
| tls | `tls.h` | OpenSSL behind a transport table; the layers above never mention it |
| server | `server.h` | h1 and h2 on one port, keep-alive, pipelining, flow control, timeouts, `400/413/431/501/505` |

The archives are named for their headers and pull the ones before them: `cttp_h2` needs `cttp`, `cttp_server` needs `cttp_net` and `cttp_h2`. A program that never creates a TLS context never links OpenSSL, and the core archive names no platform symbol at all.

`#include <cttp/cttp.h>` is the whole API in one include. The layer headers above are for a translation unit that should see less: each includes `cttp/core.h` and nothing else from the library, so including one never drags in another, and none of them reaches back to the entry.

Out of scope: HTTP/3, DNS, compression, URL decoding, trailers, server push, and an HTTP client, routing, cookies or multipart. The parser is symmetric (`cttp_res_parse`), so a client is a thin layer on `cttp_net`.

What each layer calls, what it costs and whose memory you are touching: [`docs/api.md`](docs/api.md).

## Benchmarks

`phr_parse_request` against `cttp_req_parse`: one process, one compiler (`clang -O3`), one set of input bytes, Ryzen 7 5800H / Windows 11.

| input | picohttpparser | cttp 0.2.0 |
| --- | ---: | ---: |
| request line only, 46 B | 32.4 ns | **25.2 ns** |
| 8 headers, 284 B | 136 ns | **185 ns** |
| 31 headers, 745 B | 399 ns | **481 ns** |

Read the two columns with one caveat: the picohttpparser run predates 0.2.0, whose `cttp_req_parse` now scans the head itself and returns `CTTP_NEED_MORE` until it is whole, and the old cttp numbers timed only the second half of that work, which is why the table no longer shows cttp ahead. The harness is not vendored: [`bench/BASELINE.md`](bench/BASELINE.md) has the like-for-like table, the download URLs, the compile line, the server-side numbers, and how to re-run it.

picohttpparser finds the method, target and header spans and rejects control bytes. cttp does that plus the framing decisions (TE/CL conflict, chunked, keep-alive, `expect_continue`) and the path/query split, in the same pass.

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

One handler, both protocols:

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

`cttp_stream_proto` and `cttp_stream_id` say which exchange it is, and `cttp_stream_reply` dispatches to whichever layer owns the stream. One thread owns one `cttp_server`, and nothing in the library locks.

A reply carries its body one of three ways: `body`, borrowed and valid until `on_finish`; `body` with `CTTP_R_COPY`, copied before the call returns and so bounded by `cttp_stream_space`; or `source`, pulled one output buffer at a time, so a 10 MB body costs the memory of a 1 KB one. Which ones fit where is in [`docs/api.md`](docs/api.md).

TLS is a context plugged under the socket layer, and ALPN then picks the protocol:

```c
cttp_tls_attach();                                  /* once per process */
cttp_tls* tls = nullptr;
if (cttp_tls_open(&tls, &(cttp_tls_config){
      .cert = "tests/cert.pem", .key = "tests/key.pem",
      .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
      .alpn_count = 2}) != CTTP_OK) { /* no TLS on this server */ }
```

Without a context, `http2` means h2c by prior knowledge.

## Build

```sh
xmake                     # clang, -std=c23: five libraries and the test binary
xmake --all               # add the examples and the benchmarks
xmake run tests           # every test, 100 of them, in about 2.5 s
xmake run tests --tag=tls # one tag out of the vocabulary, see docs/testing.md
xmake run tests --list    # what a selector would run, without running it
xmake audit               # comments, doxygen, layout, include graph, api doc, conditions, symbols
xmake audit --source      # the tree alone, for a checkout that is not built
xmake headers             # each public header compiled as a translation unit of its own
xmake coverage --check    # per-layer coverage of an instrumented build, see docs/testing.md
xmake run http_server 8099                        # h1 and h2c
xmake run http_server 8099 tests/cert.pem tests/key.pem   # h1 and h2 over TLS
xmake f -m release && xmake run bench_parse && xmake run bench_server
```

POSIX builds from the same commands through `src/net/net_posix.c`; on Windows the platform layer links `ws2_32`. TLS is the only dependency outside the C library: POSIX links the system `ssl` and `crypto`, and Windows has no built-in OpenSSL path, so `CTTP_OPENSSL` must name an install with `include/openssl` and `lib/VC/x64/MD/libssl.lib` and the build refuses to configure without it. On POSIX the same variable points at a non-system OpenSSL, which is how a macOS build reaches brew's keg-only `openssl@3`.

```sh
setx CTTP_OPENSSL C:/OpenSSL-Win64   # once; open a new shell afterwards
```

clang 19 or newer, gcc 14 or newer, or MSVC 19.5x: `xmake` takes clang by default and `xmake f --cttp_toolchain=gcc|msvc` switches. Apple clang is not enough, because C23 `constexpr` arrived in LLVM 19, so a macOS build uses `brew install llvm` and puts its `bin` first on `PATH`.

MSVC's C frontend still has no `constexpr`, no fixed enum underlying type and no `nullptr`, so `port.h` spells those three as macros there: write `CTTP_NULL` instead of `nullptr` in your own code, and expect `sizeof (cttp_method)` to be 4 rather than 1. The structs that hold those fields keep the same size and layout as everywhere else.

The test binary links every layer, so those DLLs must be on `PATH` even for a run that selects no TLS test; [`docs/testing.md`](docs/testing.md) explains what the `tests` target does about it. Each library is one directory under `src/` (`core`, `h2`, `net`, `tls`, `server`) plus its header in `include/cttp/`, so vendoring a layer means copying two directories.

## License

GPL-3.0-or-later, see `LICENSE`.
