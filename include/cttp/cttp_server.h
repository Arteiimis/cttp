#ifndef CTTP_SERVER_H
#define CTTP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* A server for HTTP/1.1 and HTTP/2 on one port: persistent connections,
   pipelining, chunked request bodies, 100-continue, timeouts and a Date header,
   on top of the core parser and the platform layer. The handler speaks streams
   rather than connections, so h1 (one stream per connection) and h2 (many
   exchanges per connection) arrive behind the same five callbacks. */

typedef struct cttp_conn cttp_conn;
typedef struct cttp_stream cttp_stream;
typedef struct cttp_server cttp_server;
typedef struct cttp_tls cttp_tls;

typedef enum cttp_proto CTTP_ENUM_UCHAR {
  CTTP_PROTO_H1 = 0,
  CTTP_PROTO_H2 = 1
} cttp_proto;

/* Callbacks run inside cttp_server_poll, on the polling thread. Answer each
   request exactly once: from on_request when it has no body, otherwise from the
   on_body call whose `last` is true. A request left unanswered becomes a 500. */
typedef struct cttp_handler {
  void* user;
  void (*on_open)(void* user, cttp_conn* c);
  /* Head parsed, cttp_stream_req() is valid. */
  void (*on_request)(void* user, cttp_stream* s);
  /* Zero-copy body span: it points into the receive buffer and is only valid
     until this callback returns. `last` is true after the final span. */
  void (*on_body)(void* user, cttp_stream* s, cttp_str span, bool last);
  /* The exchange is over: its response is on the wire, or it was aborted. A
     borrowed payload and per-stream state may be freed here. With h1 pipelining
     one edge can cover several requests, because their replies were batched into
     one write; otherwise it is one per request. */
  void (*on_finish)(void* user, cttp_stream* s);
  void (*on_close)(void* user, cttp_conn* c);
} cttp_handler;

typedef struct cttp_stats {
  unsigned long long polls, recvs, sends, replies, copied;
} cttp_stats;

typedef struct cttp_server_config {
  cttp_handler handler; /* by value: a server has exactly one */
  cttp_addr addr;       /* port 0 picks a free one, see cttp_server_port */
  size_t max_conns;     /* 0 -> 64, capped at CTTP_POLL_MAX - 1 */
  size_t max_body;      /* 0 -> 64 KiB of body per request */
  size_t out_cap;       /* 0 -> 4096 bytes of response head per connection */
  size_t max_streams;   /* 0 -> 16 concurrent streams per h2 connection */
  size_t max_header;    /* 0 -> 8 KiB of header list per stream */
  int backlog;          /* 0 -> 128 */
  int idle_ms;          /* 0 -> 60000, between requests */
  int read_ms;          /* 0 -> 10000, while a request or a response is in flight */
  /* A context from the TLS layer, or null for plain TCP. When it is set every
     connection handshakes first, and ALPN decides h2 versus h1. */
  cttp_tls* tls;
  /* HTTP/2 on the same port: h2c by prior knowledge, decided by sniffing the
     client preface before the first request. With TLS, ALPN makes the call. */
  bool http2;
} cttp_server_config;

/* Returns the first reason the server could not start: a null handler is
   CTTP_EINVAL, a port already in use is whatever the platform layer reported. */
[[nodiscard]] cttp_result cttp_server_open(cttp_server** out, cttp_server_config const* cfg);
void cttp_server_close(cttp_server* srv);

/* One poll iteration: accept, read, dispatch, write, expire. The timeout is an
   upper bound: it may return earlier, which is what lets a caller run its own
   timers. Returns false when polling itself fails. */
[[nodiscard]] bool cttp_server_poll(cttp_server* srv, int timeout_ms);

[[nodiscard]] unsigned short cttp_server_port(cttp_server const* srv);
[[nodiscard]] size_t cttp_server_conns(cttp_server const* srv);
[[nodiscard]] cttp_stats cttp_server_stats(cttp_server const* srv);

/* Per-connection state for the handler, owned by the caller and freed in
   on_close; it starts as CTTP_NULL for every connection. */
void cttp_conn_set_user(cttp_conn* c, void* user);
[[nodiscard]] void* cttp_conn_user(cttp_conn const* c);
[[nodiscard]] cttp_proto cttp_conn_proto(cttp_conn const* c);

/* Valid only inside a handler callback. */
[[nodiscard]] cttp_req const* cttp_stream_req(cttp_stream const* s);
/* h1 reports 0 and CTTP_PROTO_H1; h2 reports its 31-bit stream id. */
[[nodiscard]] uint64_t cttp_stream_id(cttp_stream const* s);
[[nodiscard]] cttp_proto cttp_stream_proto(cttp_stream const* s);

/* Per-stream state for the handler, owned by the caller and freed in on_finish;
   it starts as CTTP_NULL for every exchange. */
void cttp_stream_set_user(cttp_stream* s, void* user);
[[nodiscard]] void* cttp_stream_user(cttp_stream const* s);

/* Answers one request with the shared reply value. The same call works on h1 and
   h2 with no protocol branch:
     - a borrowed body stays valid until on_finish;
     - CTTP_R_COPY copies it into the connection buffer, so it may be freed on
       return, bounded by cttp_stream_space();
     - a source is pulled as the connection drains, so any body size works in
       constant memory (chunked on h1, a DATA stream on h2).
   A HEAD request or a status without a body declares the length and sends no
   body. On failure nothing is queued and the handler may answer again. */
[[nodiscard]] bool cttp_stream_reply(cttp_stream* s, cttp_reply const* r);

/* Bytes a copied reply may use for head and body together. Zero means nothing
   fits right now: the batch is full, or the h2 flow-control window is shut, so
   use a borrowed body or a source and let the connection drain. */
[[nodiscard]] size_t cttp_stream_space(cttp_stream const* s);

#endif
