# API cheat sheet

One page per layer: what to include, what to call, and whose memory you are
touching. The rule that runs through all five layers is the same one: a `cttp_str`
is borrowed bytes, valid until the owner says otherwise, and nothing is copied
unless a call name says `COPY`.

| layer | archive | header | include when |
| --- | --- | --- | --- |
| core | `cttp` | `cttp/cttp.h` | parsing or composing HTTP/1.1 bytes |
| platform | `cttp_net` | `cttp/cttp_net.h` | you want sockets and a clock |
| h2 | `cttp_h2` | `cttp/cttp_h2.h` | h2 frames above your own transport |
| tls | `cttp_tls` | `cttp/cttp_tls.h` | TLS under the socket layer |
| server | `cttp_server` | `cttp/cttp_server.h` | you want a server, not a layer |

Each header includes `cttp/cttp.h` and nothing else from the library, so
including two headers never pulls in a third.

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
| `cttp_body_next` span | the input buffer moves or dies |
| `cttp_head.fields` | the head is encoded |

Storage lives in the message: fill `req.fields` and `req.field_cap` before
parsing, and read `req.field_count` after. `cttp_writer.err` says why a write
failed: `CTTP_ENOSPC` for a full buffer, `CTTP_EINVAL` for a rejected argument.
A length of `CTTP_LEN_NONE` means "not known": chunked on h1, no `Content-Length`
on h2.

## platform

```c
bool      cttp_net_init(void);  void cttp_net_fini(void);
cttp_result cttp_net_listen(cttp_socket*, cttp_addr, int backlog);
cttp_result cttp_net_connect(cttp_socket*, cttp_addr);
cttp_result cttp_net_accept(cttp_socket, cttp_socket*);
cttp_result cttp_net_recv(cttp_socket, char*, size_t, size_t*);
cttp_result cttp_net_send(cttp_socket, cttp_str const*, size_t, size_t*);
int       cttp_net_poll(cttp_poll_fd*, size_t, int timeout_ms);
int64_t   cttp_net_now(void);   int64_t cttp_net_ms(void);
void      cttp_net_set_transport(cttp_transport const*);
```

Sockets are non-blocking: `CTTP_NEED_MORE` means "ask poll", `CTTP_ECLOSED` means
the peer closed in order. `cttp_net_send` takes up to `CTTP_NET_SLICES` borrowed
views. The transport table is the seam a TLS context plugs into; `cttp_transport`
is the only global state in the library, installed once per process.

## h2

```c
size_t     cttp_h2_mem_size(cttp_h2_config const*);  /* one block for all state */
cttp_result cttp_h2_init(cttp_h2_conn*, cttp_h2_config const*);
cttp_result cttp_h2_feed(cttp_h2_conn*, char const*, size_t, size_t*);
void       cttp_h2_pump(cttp_h2_conn*);
size_t     cttp_h2_pending(cttp_h2_conn*, cttp_str*, size_t);
void       cttp_h2_sent(cttp_h2_conn*, size_t);
bool       cttp_h2_reply(cttp_h2_conn*, cttp_h2_stream*, cttp_reply const*);
bool       cttp_h2_put_ctl(cttp_writer*, cttp_h2_ctl const*);
bool       cttp_h2_hpack_get(cttp_h2_hpack_ctx*);
cttp_req const* cttp_h2_stream_req(cttp_h2_stream const*);
```

`cttp_h2_conn` and `cttp_h2_stream` are opaque: `cttp_h2_size()` and
`cttp_h2_mem_size()` place them, the accessors are what you may read. `feed`
consumes whole frames and leaves a partial one for the next call. A reply's
`source` is read as the output buffer drains, one DATA frame per read.

## tls

```c
cttp_result cttp_tls_open(cttp_tls**, cttp_tls_config const*);
void        cttp_tls_close(cttp_tls*);
void        cttp_tls_attach(void);
```

`cttp_tls_attach` installs the transport table once per process; `cttp_tls_open`
loads certificates and builds the ALPN list from `cttp_tls_config.alpn`. A
context is a value plus hidden state: certificate reload, SNI and ticket policy
arrive as new fields, never as new functions.

## server

```c
cttp_result cttp_server_open(cttp_server**, cttp_server_config const*);
bool        cttp_server_poll(cttp_server*, int timeout_ms);   /* timeout is an upper bound */
bool        cttp_stream_reply(cttp_stream*, cttp_reply const*);
size_t      cttp_stream_space(cttp_stream const*);
cttp_req const* cttp_stream_req(cttp_stream const*);
void        cttp_stream_set_user(cttp_stream*, void*);
void        cttp_conn_set_user(cttp_conn*, void*);
void        cttp_server_close(cttp_server*);
```

| body shape | set | bytes valid until |
| --- | --- | --- |
| borrowed | `reply.body` | `on_finish` |
| copied | `reply.body` + `CTTP_R_COPY` | the call returns |
| streamed | `reply.source.read` | it returns 0, or the exchange dies |

A streamed body declares no length on h1 (`head.len` must be `CTTP_LEN_NONE`,
which means chunked); h2 takes an exact total and resets the stream when the
source produces a different number of bytes.

Answer once: from `on_request` when there is no body, otherwise from the
`on_body` call whose `last` is true. `on_finish` is the only place that releases
per-exchange state, because it also fires for aborted exchanges.
