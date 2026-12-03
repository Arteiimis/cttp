#ifndef CTTP_SERVER_H
#define CTTP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* An HTTP/1.1 server: persistent connections, pipelining, chunked request
   bodies, 100-continue, timeouts and a Date header, on top of the core parser
   and the platform layer. The handler speaks streams rather than connections,
   so HTTP/2 arrives behind the same callbacks; h1 keeps one stream per
   connection. */

struct cttp_conn;
struct cttp_stream;

enum cttp_proto : unsigned char {
  CTTP_PROTO_H1 = 0,
  CTTP_PROTO_H2 = 1
};

/* Callbacks run inside cttp_server_poll, on the polling thread. Answer each
   request exactly once: from on_request when it has no body, or from on_end
   once the body has arrived. A request left unanswered becomes a 500. */
struct cttp_server_handler {
  void* user;
  void (*on_open)(void* user, struct cttp_conn* conn);
  /* Head parsed, cttp_stream_request() is valid. */
  void (*on_request)(void* user, struct cttp_stream* s);
  /* Zero-copy body span: it points into the receive buffer and is only valid
     until this callback returns. */
  void (*on_body)(void* user, struct cttp_stream* s, struct cttp_str chunk);
  /* Body complete; called only when no response has been sent yet. */
  void (*on_end)(void* user, struct cttp_stream* s);
  /* The exchange is over: its response is on the wire, or it was aborted. A
     borrowed payload and per-stream state may be freed here. With h1 pipelining
     one edge can cover several requests, because their replies were batched into
     one write; otherwise it is one per request. */
  void (*on_finish)(void* user, struct cttp_stream* s);
  void (*on_close)(void* user, struct cttp_conn* conn);
};

struct cttp_server_config {
  char const* host;    /* nullptr or "" binds every interface */
  unsigned short port; /* 0 picks a free port, see cttp_server_port */
  size_t max_conns;    /* 0 -> 64, capped at CTTP_POLL_MAX - 1 */
  size_t max_body;     /* 0 -> 64 KiB of body per request; the receive buffer is this plus a head */
  size_t out_cap;      /* 0 -> 4096 bytes of response head a handler may write */
  int backlog;         /* 0 -> 128 */
  int idle_timeout_ms; /* 0 -> 60000, between requests */
  int read_timeout_ms; /* 0 -> 10000, while a request or a response is in flight */
  /* TLS: a struct cttp_tls* from the TLS layer, or null for plain TCP. When it
     is set every connection handshakes first, and ALPN decides h2 versus h1. */
  void* tls;
  /* HTTP/2 on the same port: h2c by prior knowledge, decided by sniffing the
     client preface before the first request. With TLS, ALPN makes the call. */
  bool http2;
  size_t max_streams; /* 0 -> 16 concurrent streams per h2 connection */
  size_t max_header;  /* 0 -> 8 KiB of header list per stream */
};

struct cttp_server;

[[nodiscard]] struct cttp_server*
cttp_server_create(struct cttp_server_config const* cfg, struct cttp_server_handler const* handler);
void cttp_server_destroy(struct cttp_server* srv);

/* One poll iteration: accept, read, dispatch, write, expire. Returns false
   when polling itself fails. */
[[nodiscard]] bool cttp_server_poll(struct cttp_server* srv, int timeout_ms);

[[nodiscard]] unsigned short cttp_server_port(struct cttp_server const* srv);
[[nodiscard]] size_t cttp_server_conn_count(struct cttp_server const* srv);
[[nodiscard]] enum cttp_proto cttp_conn_protocol(struct cttp_conn const* conn);

/* Valid only inside a handler callback. */
[[nodiscard]] struct cttp_request const* cttp_stream_request(struct cttp_stream const* s);

/* h1 reports 0 and CTTP_PROTO_H1; h2 reports its stream id. Under h2 a stream
   is one exchange out of many on the same connection. */
[[nodiscard]] unsigned cttp_stream_id(struct cttp_stream const* s);
[[nodiscard]] enum cttp_proto cttp_stream_protocol(struct cttp_stream const* s);
[[nodiscard]] bool cttp_stream_is_head(struct cttp_stream const* s);

/* Per-stream state for the handler, owned by the caller and freed in on_finish;
   it starts as nullptr for every exchange. */
void cttp_stream_set_user(struct cttp_stream* s, void* user);
[[nodiscard]] void* cttp_stream_user(struct cttp_stream const* s);

/* Composes status line, Date, Connection, Content-Type, Content-Length and
   queues the response, sending payload straight from its own memory: keep it
   alive until the exchange finishes, so static, arena or file-backed memory.
   Responses are queued and written in batches, so nothing below "until
   on_finish" can be assumed about when the bytes leave. A HEAD request keeps the
   Content-Length and sends no body. */
[[nodiscard]] bool cttp_stream_respond(
  struct cttp_stream* s,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload
);

/* Same, plus response fields of your own (Set-Cookie, CORS, ...). Under h1 they
   are written as given, after validation; under h2 a name must already be
   lowercase per RFC 9113. */
[[nodiscard]] bool cttp_stream_respond_fields(
  struct cttp_stream* s,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload,
  struct cttp_header const* extra,
  size_t extra_count
);

/* The answer for a body that only exists during the call: a formatted message, a
   stack buffer, a scratch arena. Bytes are copied behind the head in the
   connection buffer, so `data` may be reused the moment this returns, and the
   same call works on h1 and h2. Space is bounded by cttp_stream_out_space(); a
   body that does not fit returns false and queues nothing, leaving the handler
   free to answer again with something smaller. */
[[nodiscard]] bool cttp_stream_respond_copy(
  struct cttp_stream* s,
  unsigned status,
  struct cttp_str content_type,
  void const* data,
  size_t len
);

/* How many bytes a copied reply may use for head and body together. Zero means
   nothing fits right now: the batch is full, or the h2 flow-control window is
   shut, so use a borrowed payload and let the connection drain. */
[[nodiscard]] size_t cttp_stream_out_space(struct cttp_stream const* s);

/* Full manual control, for trailers or chunked output: write the whole
   response into this writer, then call cttp_stream_send. Bytes written here are
   copied into the connection buffer, so they may be stack temporaries. h1 only:
   an h2 response has no textual head to hand-write. */
[[nodiscard]] struct cttp_writer* cttp_stream_writer(struct cttp_stream* s);

/* keep_alive must be false while the request body is still incomplete. */
[[nodiscard]] bool cttp_stream_send(struct cttp_stream* s, bool keep_alive);

/* Cheap monotonic counters over the events that cost syscalls, for tuning a
   deployment: each is incremented next to the call it describes. */
struct cttp_server_counters {
  unsigned long long polls;
  unsigned long long recvs;
  unsigned long long sendvs;
  unsigned long long replies;
  unsigned long long compact_bytes;
};

[[nodiscard]] struct cttp_server_counters cttp_server_counters(struct cttp_server const* srv);

#endif
