# API cheat sheet

One page per layer: what to include, what to call, and whose memory you are touching. The rule that runs through every layer is the same one: a `cttp_str` is borrowed bytes, valid until the owner says otherwise, and nothing is copied unless a call name says `COPY`.

Every signature on this page is compared against the headers, and every number against the source, by `xmake audit`, so a drifted line fails the build rather than the reader. The prose is not, and the page is a selection: the headers document every function.

| layer | header | include when |
| --- | --- | --- |
| core | `cttp/core.h` | parsing or composing HTTP/1.1 bytes |
| platform | `cttp/net.h` | you want sockets and a clock |
| h2 | `cttp/h2.h` | h2 frames above your own transport |
| tls | `cttp/tls.h` | TLS under the socket layer |
| server | `cttp/server.h` | you want a server, not a layer |
| client | `cttp/client.h` | you want to fetch rather than serve |

One archive, `cttp`, holds every layer but TLS; `cttp_tls` is separate because OpenSSL is the only dependency outside the C library.

A configuration struct begins with `abi_version`, which a caller sets to `CTTP_ABI_VERSION`. A call reads only the fields that word covers: a zero, or a word a newer header declared, is refused before anything else is read, so an older library refuses a newer caller instead of reading a tail that caller never allocated. Adding a field to a struct that has shipped is a new value of that word, never a silent change under the old one. The structs a caller allocates whole - a head, a message, a request, a response - carry no word and never grow, because by the time a word there could be read the space is already reserved: a field on one of those is a new major version, and the cross-version test that links the previous release's headers against this archive is what catches it.

Each layer header includes `cttp/core.h` and nothing else from the library, so including two of them never pulls in a third and none of them reaches back to an entry point. `cttp/cttp.h` is that entry: one include for the whole API, while those headers stay available to a translation unit that should see less than everything.

## core

```c
cttp_result cttp_req_parse(cttp_req*, char const*, size_t);   /* NEED_MORE until the head is whole */
cttp_result cttp_res_parse(cttp_res*, char const*, size_t);
cttp_result cttp_req_from_fields(cttp_req*);                  /* decoded field list -> request */
cttp_result cttp_body_next(cttp_body_decoder*, char const*, size_t, size_t*, cttp_str*);
void       cttp_body_init(cttp_body_decoder*, cttp_body const*);
bool       cttp_head_put(cttp_writer*, cttp_head const*);     /* request or response */
bool       cttp_put(cttp_writer*, void const*, size_t);
bool       cttp_put_str(cttp_writer*, cttp_str);
bool       cttp_field_find(cttp_header const*, size_t, cttp_str, cttp_str*);
bool       cttp_field_next(cttp_header const*, size_t, cttp_str, size_t*, cttp_str*);
```

| you get | it lives until |
| --- | --- |
| `cttp_str` inside `cttp_req` / `cttp_res` | the input buffer moves or dies |
| `cttp_body_next` span | the input buffer moves or dies, and the callback returns |
| `cttp_head.fields` | the head is encoded |

Storage lives in the message: fill `req.fields` and `req.field_cap` before parsing, and read `req.field_count` after. `cttp_writer.err` says why a write failed: `CTTP_ENOSPC` for a full buffer, `CTTP_EINVAL` for a rejected argument. A length of `CTTP_LEN_NONE` means "not known": chunked on h1, no `Content-Length` on h2.

A request is the same call with `status` at 0: `authority` writes `Host`, `len` writes `Content-Length` (or `Transfer-Encoding: chunked`), a method that cannot carry a body writes neither, and a non-empty `content_type` writes that field. Nothing outside `cttp_head_put` shapes a head, so no caller assembles framing fields of its own.

A table of constants wants `CTTP_LIT_INIT` / `CTTP_NIL_INIT` instead of the two above: a compound literal is not a constant expression, so `CTTP_LIT` in a file-scope initializer is a gcc `-Wpedantic` warning and an MSVC error. `CTTP_NULL` is `nullptr` on every compiler but MSVC's C mode, which has none.

## platform

```c
bool      cttp_net_init(void);  void cttp_net_fini(void);
cttp_result cttp_net_listen(cttp_socket*, cttp_addr, int backlog);
cttp_result cttp_net_ip(cttp_str, unsigned short, cttp_ip*);
cttp_result cttp_net_connect(cttp_socket*, cttp_ip);
cttp_result cttp_net_connected(cttp_socket);
cttp_result cttp_net_accept(cttp_socket, cttp_socket*);
cttp_result cttp_net_wrap(cttp_socket*, void*, cttp_str);
cttp_result cttp_net_handshake(cttp_socket, bool*);
cttp_str  cttp_net_proto(cttp_socket);
cttp_str  cttp_net_reason(cttp_socket);
bool      cttp_net_unwrap(cttp_socket*);
cttp_result cttp_net_recv(cttp_socket, char*, size_t, size_t*);
cttp_result cttp_net_send(cttp_socket, cttp_str const*, size_t, size_t*);
int       cttp_net_poll(cttp_poll_fd*, size_t, int timeout_ms);
int64_t   cttp_net_now(void);   int64_t cttp_net_ms(void);
cttp_result cttp_net_set_transport(cttp_transport const*);
```

Sockets are non-blocking: `CTTP_NEED_MORE` means "ask poll", `CTTP_ECLOSED` means the peer closed in order. A dial is two steps: `cttp_net_connect` hands over the socket while the connection is still pending, poll reports it writable, and `cttp_net_connected` says which way it went. Addresses are numeric (`cttp_ip`, parsed by `cttp_net_ip`), because resolving a name is the caller's business. `cttp_net_send` takes up to `CTTP_NET_SLICES` borrowed views. The transport table is the seam a TLS context plugs into; `cttp_transport` is the only global state in the library, installed once per process. The table opens with the same version word a configuration struct opens with, and for a sharper reason than the structs have: a table written against an older header is a shorter table, so a word this library cannot honour is refused and the table already installed stays.

## h2

```c
size_t     cttp_h2_mem_size(cttp_h2_config const*);  /* one block for all state */
cttp_result cttp_h2_init(cttp_h2_conn*, cttp_h2_config const*);
cttp_result cttp_h2_feed(cttp_h2_conn*, char const*, size_t, size_t*);
void       cttp_h2_pump(cttp_h2_conn*);
size_t     cttp_h2_pending(cttp_h2_conn*, cttp_str*, size_t);
void       cttp_h2_sent(cttp_h2_conn*, size_t);
bool       cttp_h2_reply(cttp_h2_conn*, cttp_h2_stream*, cttp_message const*);
bool       cttp_h2_put_ctl(cttp_writer*, cttp_h2_ctl const*);
cttp_result cttp_h2_hpack_get(cttp_h2_hpack_ctx*);
cttp_req const* cttp_h2_stream_req(cttp_h2_stream const*);
```

`cttp_h2_conn` and `cttp_h2_stream` are opaque: `cttp_h2_size()` and `cttp_h2_mem_size()` place them, the accessors are what you may read. `feed` consumes whole frames and leaves a partial one for the next call. A reply's `source` is read as the output buffer drains, one DATA frame per read. Every name and value `cttp_h2_hpack_get` decodes that is not in the static table lands in the caller's arena, so a decoded field list never borrows the block it was decoded from.

## tls

```c
cttp_result cttp_tls_open(cttp_tls**, cttp_tls_config const*);
void        cttp_tls_close(cttp_tls*);
void        cttp_tls_attach(void);
```

`cttp_tls_attach` installs the transport table once per process; `cttp_tls_open` reads the PEM bytes the config borrows: a certificate and key for a server, roots and an optional client certificate for a client. A context is policy - verification mode, ALPN list, certificate reload and ticket policy arrive as new fields - and the peer name is per connection, because that is what TLS certifies.

`omit_sni` splits the two jobs that name does: the client stops announcing it in the handshake and keeps verifying the certificate against it. What it serves is a host that answers for one name on every address it has. On shared hosting the server cannot tell which name was asked for, so it presents its default certificate, and a name that certificate does not carry ends in a verification failure - the honest answer, not a workaround.

## client

```c
cttp_result     cttp_client_open(cttp_client**, cttp_client_config const*);
bool            cttp_client_poll(cttp_client*, int timeout_ms);
cttp_result     cttp_client_send(cttp_client*, cttp_message const*, cttp_call**);
bool            cttp_call_cancel(cttp_call*);
cttp_result     cttp_call_result(cttp_call const*);
cttp_str        cttp_call_reason(cttp_call const*);
cttp_client_counters cttp_client_stats(cttp_client const*);
cttp_res const* cttp_call_res(cttp_call const*);
void*           cttp_call_user(cttp_call const*);
void            cttp_call_set_user(cttp_call*, void*);
void            cttp_call_set_timeout(cttp_call*, int read_ms, int write_ms);
void            cttp_client_set_proxy(cttp_client*, cttp_ip);
size_t          cttp_client_conns(cttp_client const*);
void            cttp_client_close(cttp_client*);
```

| you get | it lives until |
| --- | --- |
| the head parsed from `cttp_call_res` | `on_finish` returns |
| a body span passed to `on_body` | that callback returns |
| the `cttp_call*` itself | `on_finish` returns |

A call is a request in flight: `cttp_client_send` queues it, `cttp_client_poll` moves it, and `on_finish` fires exactly once, whether it completed, failed or was cancelled. The message and every view in it are borrowed until that moment, because the head reaches the socket one or more polls after the send; `CTTP_M_COPY` copies the body only.

A request that carries a body goes out whole, head and body in one exchange, unless the client was opened with `expect_continue`: then the head goes alone, the library adds `Expect: 100-continue`, and the body follows a `1xx`. A final status instead of the interim ends the call with the body unwritten, which is what a server that refused the head is waiting for. The wait is bounded by `read_ms`, and its expiry writes the body rather than failing the call, so a server that ignores the expectation still receives the whole request.

`cttp_client_stats` answers what the pool has done - dials, reuses, deadline expiries, finished calls - and the numbers belong to that one client, rising and never reset. A failed call also carries the reason the layer behind it gave, when it gave one: `cttp_call_reason` reads the transport's account of a handshake (an expired certificate, a name that did not match, an authority that is not trusted), it borrows the call, and it is valid until `on_finish` returns, so a caller that keeps it copies it.

One client is one scheme and any number of authorities. `head.authority` is the `Host` field, the pool key and the name TLS verifies, so a single client serves several hosts and a caller never maps origins to clients of its own. A client with a `cttp_tls*` speaks https to every authority; a client without one speaks http, so a caller mixing them owns two clients.

Not here: redirects, cookies, URL parsing, decompression and DNS. Each needs something this library deliberately lacks - a URL type, a cookie jar, a name resolver - and the resolver is the seam for the last one: `cttp_resolver.lookup` is asked once per fresh connection, so a changed answer reaches the next dial and a live connection is never re-pointed.

## server

```c
cttp_result cttp_server_open(cttp_server**, cttp_server_config const*);
bool        cttp_server_poll(cttp_server*, int timeout_ms);   /* timeout is an upper bound */
bool        cttp_stream_reply(cttp_stream*, cttp_message const*);
size_t      cttp_stream_space(cttp_stream const*);
cttp_req const* cttp_stream_req(cttp_stream const*);
void        cttp_stream_set_user(cttp_stream*, void*);
void        cttp_conn_set_user(cttp_conn*, void*);
void        cttp_server_close(cttp_server*);
```

| body shape | set | bytes valid until |
| --- | --- | --- |
| borrowed | `reply.body` | `on_finish` |
| copied | `reply.body` + `CTTP_M_COPY` | the call returns |
| streamed | `reply.source.read` | it returns `CTTP_EDONE`, or the exchange dies |

A streamed body declares no length on h1 (`head.len` must be `CTTP_LEN_NONE`, which means chunked); h2 takes an exact total and resets the stream when the source produces a different number of bytes. A source with nothing ready answers `CTTP_NEED_MORE` and the exchange waits for the next poll, so a producer on another thread never has to block the loop or end a body it has not finished.

A copied body has to fit the space `cttp_stream_space` reports: when it does not, the call returns false, queues nothing, and the handler may answer again smaller. A body of any size belongs on the `source` path, which is pulled one output buffer at a time. A reply that declares a `len` its one-shot body does not carry is refused the same way, so the head and the bytes that follow it cannot disagree about where the body ends.

```c
/* copied: the bytes may go away when the call returns */
  cttp_message r = {
    .head = {.status = 200, .content_type = CTTP_LIT("text/plain")},
    .body = {line, (size_t)n},
    .flags = CTTP_M_COPY,
  };
  (void)cttp_stream_reply(s, &r);

/* streamed: the handler keeps its state in cttp_stream_user(s) */
static cttp_result read_body(void* ctx, char* dst, size_t cap, size_t* written) { /* CTTP_EDONE ends it */ }

static void on_request_streaming(void* user, cttp_stream* s) {
  cttp_message r = {
    .head = {.status = 200, .content_type = CTTP_LIT("application/octet-stream"),
             .len = CTTP_LEN_NONE},          /* chunked on h1, no length on h2 */
    .source = {.ctx = nullptr, .read = read_body},
  };
  (void)cttp_stream_reply(s, &r);
}
```

Answer once: from `on_request` when there is no body, otherwise from the `on_body` call whose `last` is true. `on_finish` is the only place that releases per-exchange state, because it also fires for aborted exchanges.

A request the server will not serve is answered before the handler sees it: a head it cannot parse, a body over `max_body`, more headers than `max_header`, an unknown transfer coding or an unsupported version leave as `400`, `413`, `431`, `501` and `505`, and a stalled request or reader as `408`.

Replies are written in batches of up to 16 per `send`, and replies on one connection are serialized, so a slow reader delays only its own pipeline. A streamed reply owns the connection until its last chunk is queued: pipelining pauses behind a source and resumes with the next request.

### cttp_server_config

Every field is optional; zero means the default.

| field | default | meaning |
| --- | --- | --- |
| `abi_version` | `CTTP_ABI_VERSION` | the layout this caller was compiled against; zero, or a newer word, is refused unread |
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

### Not there

| absent | why, and what to do instead |
| --- | --- |
| a request body larger than `max_body` | the h1 receive buffer holds the message until the body ends, so `max_body` also sizes memory per connection: 64 connections at 1 MiB is 64 MiB |
| trailers on a response, server push, HTTP/3 | out of scope; `reply.head.fields` is the seam a trailer flag would use |
| routing, cookies, multipart, compression, URL decoding | a handler is a function over a request; all of this is yours to add |
| an event loop of your own | `cttp_server_poll` owns `poll`; there is no "give me the fd and the per-connection step" entry point yet |
| threads | one thread owns one `cttp_server`; nothing here locks, and nothing is safe to call from a second thread |
