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

> [!NOTE]
> Archive `cttp` holds every layer except `cttp_tls` (OpenSSL), so binaries without TLS never link OpenSSL.

> [!IMPORTANT]
> Out of scope: HTTP/3, DNS, compression, URL parsing/decoding, redirects, cookies, trailers, server push, routing, and multipart. See [`docs/api.md`](docs/api.md) for signatures, costs, and ownership rules.

## Usage

`xmake --all` builds the example programs under `examples/`; `xmake run http_server 8099` serves h1 and h2c, and `xmake run http_server 8099 tests/cert.pem tests/key.pem` adds TLS.

### Run a minimal HTTP/1.1 and HTTP/2 server

Include `cttp/cttp.h` (or `cttp/server.h` alone) and drive the server with a single-threaded `poll` loop:

```c
#include <cttp/cttp.h>

static void on_request(void*, cttp_stream* s) {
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

> [!WARNING]
> One `cttp_server` belongs to one thread with no internal locks; the poll loop and every callback run on that thread.

Replies can borrow `body`, copy via `CTTP_M_COPY`, or stream via `source` (see [`docs/api.md`](docs/api.md)).

### Enable TLS and ALPN from in-memory PEMs

Create a `cttp_tls` context from caller-owned PEM bytes (no disk files opened) and attach it to `cfg.tls`; without one, `http2 = true` serves h2c by prior knowledge:

> [!CAUTION]
> Without `cttp_tls_attach()`, a socket with a transport attached is a handshake that can never proceed.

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
xmake --all                  # also the examples and the benchmark binary
```

`xmake` builds the two libraries and nothing else. The build needs a C23 compiler, `clang >= 19` by default or `gcc >= 14` through `xmake f --cttp_toolchain=gcc`; each layer lives in `src/<layer>/` plus its header in `include/cttp/`.

### Linux

Beyond the C23 compiler, Linux needs OpenSSL's development package (`libssl-dev` on Debian and Ubuntu): `cttp_tls` links the system `ssl`/`crypto`, and the `tests` binary links every layer, so those libraries must be present before any test runs.

### macOS

Apple Clang lacks C23 `constexpr`, so install LLVM (`brew install llvm`) and put its `clang` first on `PATH`. TLS uses Homebrew's `openssl@3` rather than the system libraries: `brew install openssl@3` and point `CTTP_OPENSSL` at its prefix, `$(brew --prefix openssl@3)`, so the build finds its headers and libraries.

### Windows

> [!IMPORTANT]
> MSVC is not supported; the toolchain is Clang 19 or newer. The `tests` binary links every layer, so the OpenSSL DLLs must be reachable when any test runs.

OpenSSL has no default: install a Win64 OpenSSL and point `CTTP_OPENSSL` at its prefix, for example `setx CTTP_OPENSSL C:/OpenSSL-Win64` followed by a new shell; the prefix must carry `include/openssl` and `lib/VC/x64/MD/libssl.lib`. `xmake run tests` adds the prefix and its `bin` directory to `PATH`.

### Android

Cross-compiling needs the NDK (`--ndk="$ANDROID_NDK_HOME"`). The static OpenSSL libraries come from the project-local xmake package `cttp_openssl` under `packages/c/cttp_openssl/`, which `xmake f` installs at the pinned version into the xmake package cache; `--cttp_openssl_source=y` builds that package from the official tarball instead of the pinned prebuilt archive, and setting `CTTP_OPENSSL` keeps using a prefix of your own:

```sh
xmake f -y -p android -a arm64-v8a --ndk="$ANDROID_NDK_HOME" --cttp_shared=y -o build/android-arm64
xmake -y
```

`--cttp_shared=y` builds `libcttp*.so` with the soname links and page alignment the Android loader requires; the default static build is what links the `tests` binary. The Android suite runs on a device or emulator with the certificate fixtures pushed to `/data/local/tmp`, and `.github/workflows/ci.yml` carries the working recipe.

## Development

```sh
xmake run tests              # build and run every test
xmake audit                  # every mechanical rule, in one pass
xmake fmt --check            # the tree is the shape the pinned clang-format writes
xmake tidy --expect=0        # clang-tidy over every translation unit
xmake coverage --check       # per-layer coverage floors, from an instrumented run
xmake mutate                 # break one rule at a time; the suite must kill each row
```

`xmake run tests` builds the test binary and runs it; [`docs/testing.md`](docs/testing.md) covers `--tag`, `--list-tags`, and the rest of the test contract.

`xmake audit` runs the checks codified under `plugins/audit/`: the source constraints plus the two that read the built archives (`nodeps`, `exports`). Build first, or pass `--source` to check the tree alone; `--require=NAME` turns a skipped build check into a failure.

`xmake fmt` rewrites the tracked C sources with the clang-format build the `format` job of `.github/workflows/ci.yml` pins, and `--check` reports what it would move instead. `CTTP_CLANG_FORMAT` names that build on a machine whose `clang-format` is another version: fmt refuses a build whose braced lists come out in another shape, and `xmake audit` proves the one the variable names.

`xmake tidy` runs clang-tidy over every translation unit in the compile database (writing one if the tree has none); `CTTP_CLANG_TIDY` names the binary, `--fix` applies the fix-its and then formats, and `--expect=N` pins the finding count, which CI holds at zero.

`xmake coverage` reports line, branch, region and function coverage per layer from an instrumented build, and `--check` gates it against the floors in `plugins/coverage/xmake.lua`; `--html` also writes `build/coverage/html`. The build is instrumented by hand because those flags do not belong in a default build: [`docs/testing.md`](docs/testing.md) carries the configure line and the reasons behind it.

`xmake mutate` applies one source mutation at a time, runs the suite and reports which rows it fails to kill; it needs a clean working tree because git is what restores it, and `--only=a,b` selects rows by name.

## License

GPL-3.0-or-later, see [`LICENSE`](LICENSE).
