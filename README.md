# cttp

Zero-copy HTTP/1.1 in C23, in three layers: a parser that touches nothing, a platform layer that owns the sockets, and a server that ties them together.

## Scope

- **core** (`cttp.h`) turns bytes into structure and structure back into bytes. It opens no socket, file, thread or clock and never allocates, so the same code runs in a server, a test harness or on bare metal.
- **platform** (`cttp_net.h`) is the only part that calls the OS: non-blocking sockets, poll, a monotonic clock and the wall clock behind the `Date` header. One file for Winsock, one for POSIX.
- **server** (`cttp_server.h`) is HTTP/1.1 as a peer sees it: persistent connections, pipelining, chunked request bodies, `Expect: 100-continue`, `Host` enforcement, `Date`, read and idle timeouts, and 400/413/431/501/505 answers.

TLS, DNS, compression, URL decoding, HTTP/2+ and delivering trailers to the application are out of scope. So are an HTTP client, routing or middleware, cookies and multipart: the parser is symmetric (`cttp_response_parse`), so a client is a thin layer on top of `cttp_net`, not a change to the library.

## Build

```sh
xmake                     # libraries, tests and examples, clang, -std=c23
xmake run test_cttp       # parser: unit, incremental, fuzz
xmake run test_server     # server: real loopback sockets
xmake nodeps              # the core library references no platform symbol
xmake run http_server 8099
xmake f -m release && xmake run bench_parse && xmake run bench_server  # numbers: bench/BASELINE.md
```

`xmake nodeps` checks the core archive only, which is what keeps "no platform API" honest now that the tree has a platform layer.

## Zero-copy contract

`struct cttp_str` is a borrowed view, never a copy. Parsing a head is one pass over the buffer you already read into, and every field value points back into it, so:

- keep the buffer alive and unmoved for as long as you use the parsed message;
- the body decoder hands you slices of whatever buffer you feed it, never a copy;
- `CTTP_NEED_MORE` tells you how many bytes it absorbed as framing, so you re-feed from `data + *consumed` instead of buffering a second time.

The server keeps that contract end to end:

- a head is parsed in place at the front of the receive buffer and the body accumulates right behind it, so no view is invalidated by a move;
- `on_body` receives spans of the receive buffer, and a test pins the exact offset between the request-target view and the first body span to prove they share one buffer;
- a response head is built in a small per-connection buffer while the body is sent with scatter/gather (`WSASend`, `writev`) straight from the handler's memory, so `cttp_conn_respond` copies neither;
- the only moves in the server are the kernel-to-buffer read and pipelined leftovers sliding to the front after a message is answered and its views are dead.

Evidence, not assertion: at `-O2` `cttp_server.c.obj` references `memmove` and `memset` and no `memcpy` at all, and `llvm-objdump` finds no `rep movs`.

## Example: the parser alone

```c
char in[8192];
size_t have = 0, head_len = 0;

/* read into `in` until the head is complete ... */

struct cttp_header fields[32];
struct cttp_request req;
if (cttp_request_parse(in, head_len, &req, fields, 32) != CTTP_OK) { /* 400 */ }

struct cttp_body_decoder dec;
cttp_body_decoder_init(&dec, &req.body);

size_t consumed = 0;
struct cttp_str chunk;
while (cttp_body_next(&dec, in + head_len, have - head_len, &consumed, &chunk) == CTTP_OK) {
  /* chunk.data points into `in`; hand it to your application as is */
}

char out[512];
struct cttp_writer w;
cttp_writer_init(&w, out, sizeof out);
if (cttp_write_response(&w, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("ok\n"), req.keep_alive)) {
  /* send(out, cttp_writer_len(&w)) */
}
```

`examples/echo_server.c` is that loop with its own sockets, and `examples/http_server.c` is the same job done by the server layer.

## Example: the server

```c
static void on_request(void* user, struct cttp_conn* c) {
  struct cttp_request const* req = cttp_conn_request(c);
  if (cttp_str_eq_cstr(req->path, "/hello")) {
    (void)cttp_conn_respond(c, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("hi\n"));
    return;
  }
  (void)cttp_conn_respond(c, 404, CTTP_SLIT("text/plain"), CTTP_SLIT("not found\n"));
}

int main(void) {
  struct cttp_server_handler handler = {.on_request = on_request};
  struct cttp_server_config cfg = {.host = "127.0.0.1", .port = 8080};
  struct cttp_server* srv = cttp_server_create(&cfg, &handler);
  if (!srv) return 1;
  for (;;) {
    if (!cttp_server_poll(srv, 200)) break;
  }
  cttp_server_destroy(srv);
}
```

Answer a request exactly once: from `on_request` when it has no body, from `on_end` once `on_body` has delivered the body. `cttp_conn_respond` composes the status line, `Date`, `Connection`, `Content-Type` and `Content-Length` and strips the body of a `HEAD` response while keeping its length. `cttp_conn_writer` plus `cttp_conn_send` is the escape hatch for chunked output, trailers or a head the helpers cannot express.

## Deliberate strictness

- `Content-Length` together with `Transfer-Encoding` is rejected, not resolved: that pair is the request-smuggling pattern.
- Conflicting duplicate `Content-Length` values are rejected; identical duplicates collapse.
- Bare LF line endings, obsolete line folding and whitespace before the colon are rejected.
- Control bytes in field values, invalid chunk sizes and chunk-size overflow are rejected.
- Head size, field count and trailer size are all bounded, so a hostile peer cannot grow the parse.
- HTTP/1.1 requires exactly one `Host`; a missing, empty or duplicated one is a 400.
- A `Content-Length` above `max_body` is a 413 before the body is read, and a transfer coding the server cannot decode is a 501.
- A handler that answers nothing becomes a 500, so a connection never hangs on a silent application.

## Limits worth knowing

- `max_body` bounds both the accepted body and the receive buffer, so memory per connection is a head budget plus `max_body` plus `out_cap`.
- `max_conns` is capped at 511 by the size of one `cttp_net_poll` batch.
- Responses on one connection are serialized: a slow reader delays its own pipeline and nobody else's.
- Replies are queued and written in batches of up to 16 per `sendv`, which is what makes pipelined traffic cheap (see `bench/BASELINE.md`). A borrowed body therefore has to stay valid until the enclosing `cttp_server_poll` returns, so hand over static, arena or mapped memory, not a stack temporary; `cttp_conn_writer` is the copying path for those.
- The server is single-threaded on purpose: one poll loop, one core. Throughput is per-core, and scaling out means several processes in front of a shared port, which is a deployment decision rather than a library one.

## Layout

```
include/cttp/cttp.h        core API: views, parsing, framing, writing
include/cttp/cttp_net.h    platform API: sockets, poll, clock
include/cttp/cttp_server.h server API: config, handler, per-connection calls
src/cttp_parse.c           head scan, request/response parsing, framing decisions
src/cttp_body.c            incremental body decoder (length, chunked, close-delimited)
src/cttp_write.c           serializer
src/cttp_str.c             views, tokens, numbers, method table, HTTP-date
src/cttp_chars.h           byte classes shared by parser, writer and string helpers
src/cttp_status.c          status code semantics: reason phrases, body presence
src/net/cttp_net_winsock.c Winsock: WSAPoll, WSASend, QueryPerformanceCounter
src/net/cttp_net_posix.c   POSIX: poll, sendmsg, clock_gettime
src/server/cttp_server.c   connection state machine and event loop
tests/test_cttp.c          parser: unit, incremental and fuzz tests
tests/test_server.c        server: loopback tests through the core parser
bench/bench_parse.c        parser and writer micro benchmarks
bench/bench_server.c       loopback server benchmark with syscall counters
bench/BASELINE.md          recorded numbers and what they imply
examples/echo_server.c     the core with your own sockets
examples/http_server.c     routes, an upload counter and an 8 KiB zero-copy body
```
