# cttp

Zero-copy HTTP/1.1 message handling in C23. No platform API, no allocation, no typedefs.

## Scope

The library turns bytes into structure and structure back into bytes. It never opens a socket, a file, a thread or a clock, so the same code runs on a server, in a test harness, or on bare metal — the transport is your problem, by design.

It handles request and response heads, field parsing, body framing (`Content-Length`, chunked, connection-close), chunked decoding, and serialization of heads, chunks and HTTP-dates. TLS, DNS, compression, URL decoding and HTTP/2+ are out of scope.

## Build

```sh
xmake            # library + tests + example, clang, -std=c23
xmake run test_cttp
xmake nodeps     # prove the built library references no platform symbol
```

MSVC needs a C23 switch that xmake maps automatically; only clang is wired up in `xmake.lua`.

## Zero-copy contract

`struct cttp_str` is a borrowed view, never a copy. Parsing a head is one pass over the buffer you already read into, and every field value points back into it, so:

- keep the buffer alive and unmoved for as long as you use the parsed message;
- the body decoder hands you slices of whatever buffer you feed it, never a copy;
- `CTTP_NEED_MORE` tells you how many bytes it absorbed as framing, so you re-feed from `data + *consumed` instead of buffering a second time.

## Example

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

`examples/echo_server.c` is the full loop with real sockets on one side and cttp on the other.

## Deliberate strictness

- `Content-Length` together with `Transfer-Encoding` is rejected, not resolved: that pair is the request-smuggling pattern.
- Conflicting duplicate `Content-Length` values are rejected; identical duplicates collapse.
- Bare LF line endings, obsolete line folding and whitespace before the colon are rejected.
- Control bytes in field values, invalid chunk sizes and chunk-size overflow are rejected.
- Head size, field count and trailer size are all bounded, so a hostile peer cannot grow the parse.

## Layout

```
include/cttp/cttp.h   public API
src/cttp_parse.c      head scan, request/response parsing, framing decisions
src/cttp_body.c       incremental body decoder (length, chunked, close-delimited)
src/cttp_write.c      serializer
src/cttp_str.c        views, tokens, numbers, method table, HTTP-date
src/cttp_status.c     status code semantics: reason phrases, body presence
tests/test_cttp.c     unit, incremental and fuzz tests
examples/echo_server.c  sockets, on the caller's side
```
