# cttp

[![ci](https://github.com/Arteiimis/cttp/actions/workflows/ci.yml/badge.svg)](https://github.com/Arteiimis/cttp/actions/workflows/ci.yml) [![release](https://img.shields.io/github/v/release/Arteiimis/cttp?label=release)](https://github.com/Arteiimis/cttp/releases) [![license](https://img.shields.io/badge/license-GPL--3.0--or--later-blue)](LICENSE)

Zero-copy HTTP/1.1 and HTTP/2 in C23: an allocation-free parser and writer, a single-threaded `poll` server, a pooled HTTP/1.1 client, and TLS as the only external dependency.

Start with `#include <cttp/cttp.h>` to pull in the whole API. For tighter translation units, include only the layer header you need: each includes `cttp/core.h` and nothing else from this library.

| layer | header | what it does |
| --- | --- | --- |
| core | `cttp/core.h` | zero-allocation HTTP/1.1 parser and writer; no sockets, threads, or clocks |
| h2 | `cttp/h2.h` | HTTP/2 frames, HPACK, and multiplexed stream state; no socket I/O |
| platform | `cttp/net.h` | non-blocking sockets, `poll`, and clock |
| tls | `cttp/tls.h` | OpenSSL behind a transport table |
| server | `cttp/server.h` | single-threaded h1 and h2 server on one port |
| client | `cttp/client.h` | pooled HTTP/1.1 client with dial, TLS, deadlines, and per-call callbacks |

Archive `cttp` holds every layer except `cttp_tls` (OpenSSL), so binaries without TLS never link OpenSSL.

Out of scope: HTTP/3, DNS, compression, URL parsing/decoding, redirects, cookies, trailers, server push, routing, and multipart. See [`docs/api.md`](docs/api.md) for signatures, costs, and ownership rules.

## Usage

### Run a minimal HTTP/1.1 and HTTP/2 server

Include `cttp/cttp.h` (or `cttp/server.h` alone) and drive the server with a single-threaded `poll` loop:

```c
#include <cttp/cttp.h>

static void on_request(void* user, cttp_stream* s) {
  (void)user;
  cttp_message r = {
    .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
    .body = CTTP_LIT("hi\n"),
  };
  (void)cttp_stream_reply(s, &r);
}

int main(void) {
  cttp_server_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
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

One `cttp_server` belongs to one thread with no internal locks; replies can borrow `body`, copy via `CTTP_M_COPY`, or stream via `source` (see [`docs/api.md`](docs/api.md)).

### Enable TLS and ALPN from in-memory PEMs

Create a `cttp_tls` context from caller-owned PEM bytes (no disk files opened) and attach it to `cfg.tls`; without one, `http2 = true` serves h2c by prior knowledge:

```c
cttp_tls_attach();  /* once per process */
cttp_tls_config tls_cfg = {
  .abi_version = CTTP_ABI_VERSION,
  .cert = pem_cert, .key = pem_key,
  .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
  .alpn_count = 2,
};
cttp_tls* tls = nullptr;
if (cttp_tls_open(&tls, &tls_cfg) != CTTP_OK) { /* TLS disabled */ }
```

For clients, use the same struct with `role = CTTP_TLS_CLIENT`; the peer authority is verified per connection so one context serves every origin.

### Parse an HTTP/1.1 request and stream its body

If you only need zero-copy parsing on your own buffer, `#include <cttp/core.h>` is enough:

```c
cttp_header fields[32];
cttp_req req = {.fields = fields, .field_cap = 32};
if (cttp_req_parse(&req, buf, len) != CTTP_OK) { /* 400 or NEED_MORE */ }

cttp_str host;
if (cttp_field_find(req.fields, req.field_count, CTTP_LIT("host"), &host)) {
  /* present; an empty header value still returns true */
}

cttp_body_decoder dec;
cttp_body_init(&dec, &req.body);
size_t used = 0;
cttp_str span;
while (cttp_body_next(&dec, data, len, &used, &span) == CTTP_OK) {
  /* span borrows data; advance with data + used */
}
```

### Format an HTTP head into a stack buffer

Write a response head (or a request head with `status = 0`) into a caller-provided buffer with `cttp_writer`:

```c
char head[512];
cttp_writer w;
cttp_writer_init(&w, head, sizeof head);
cttp_head h = {
  .status = 200,
  .content_type = CTTP_LIT("text/plain"),
  .len = body.len,           /* CTTP_LEN_NONE -> chunked */
  .date = cttp_net_now(),    /* 0 -> omit Date */
  .flags = CTTP_H_KEEP_ALIVE,
};
if (!cttp_head_put(&w, &h)) { /* w.err: CTTP_ENOSPC or CTTP_EINVAL */ }
```

## Benchmarks

One binary, `xmake run bench`, runs cttp and the parsers it is compared against over the same bytes in the same process: `--tag=core,h2,server`, `--peers` for the paired rows, `--list` for what is there. `xmake bench` compares the run against [`bench/baseline.json`](bench/baseline.json) and prints the tables; `xmake f --cttp_bench_peers=y` fetches llhttp, nghttp2 and picohttpparser at pinned versions.

`--tag=core --peers` on a Ryzen 7 5800H / Windows 11, clang 23.1.7, `-O3`:

<!-- bench:readme -->
| bench | cttp | picohttpparser | llhttp |
| --- | ---: | ---: | ---: |
| request_parse request line (46 B) | 18.7 ns | 32.0 ns | 56.5 ns |
| request_parse 8 headers (284 B) | 129.1 ns | 135.3 ns | 254.1 ns |
| request_parse 31 headers (745 B) | 334.7 ns | 393.8 ns | 671.1 ns |
<!-- bench:end -->

Every number above comes from [`bench/BASELINE.md`](bench/BASELINE.md), which carries the whole set and the run that produced it. cttp finds structure and rejects control bytes as picohttpparser does, and also decides framing, keep-alive and the target split in the same pass, so the comparison runs a superset against a subset. [`docs/benchmark.md`](docs/benchmark.md) says what each row measures and why the other candidates are not there.

## Build

```sh
xmake                        # build cttp and cttp_tls archives
xmake run tests              # build and run every test
xmake run http_server 8099   # h1 and h2c; pass tests/cert.pem tests/key.pem for TLS
xmake audit                  # every mechanical rule, in one pass
xmake fmt --check            # the tree is the shape the pinned clang-format writes
```

Use `xmake --all` for examples and benchmarks; see [`docs/testing.md`](docs/testing.md) for `--tag`, `--list`, and `xmake coverage --check`.

- **Toolchains**: C23 (`clang >= 19`, `gcc >= 14`, or `MSVC >= 19.5x`). Default is `clang`; switch with `xmake f --cttp_toolchain=gcc|msvc`. On macOS, install `brew install llvm` (Apple Clang lacks C23 `constexpr`). On MSVC C mode, use `CTTP_NULL` instead of `nullptr`.
- **OpenSSL**: POSIX links system `ssl`/`crypto`, while Windows (and Homebrew `openssl@3` on macOS) uses `CTTP_OPENSSL` pointing to an OpenSSL install (`include/openssl` and `lib/VC/x64/MD/libssl.lib` on Windows, e.g. `setx CTTP_OPENSSL C:/OpenSSL-Win64`). The `tests` binary links every layer, so OpenSSL DLLs must be on `PATH`.
- **Formatting**: `xmake fmt` rewrites the C sources with the clang-format build the `format` job of `.github/workflows/ci.yml` pins, and `--check` reports what it would move; `CTTP_CLANG_FORMAT` names that build on a machine whose `clang-format` is another version, `xmake fmt` refuses a build whose braced lists come out in another shape, and `xmake audit` proves the one the variable names.
- **Vendoring**: each layer lives in `src/<layer>/` plus its header in `include/cttp/`.

## License

GPL-3.0-or-later, see [`LICENSE`](LICENSE).
