#ifndef CTTP_SERVER_H
#define CTTP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* An HTTP/1.1 server: persistent connections, pipelining, chunked request
   bodies, 100-continue, timeouts and a Date header, on top of the core parser
   and the platform layer. */

struct cttp_conn;

/* Callbacks run inside cttp_server_poll, on the polling thread. Answer each
   request exactly once: from on_request when the request has no body, or from
   on_end once the body has arrived. A request left unanswered becomes a 500. */
struct cttp_server_handler {
  void* user;
  void (*on_open)(void* user, struct cttp_conn* conn);
  /* Head parsed, cttp_conn_request() is valid. */
  void (*on_request)(void* user, struct cttp_conn* conn);
  /* Zero-copy body span: it points into the receive buffer and is only valid
     until this callback returns. */
  void (*on_body)(void* user, struct cttp_conn* conn, struct cttp_str chunk);
  /* Body complete; called only when no response has been sent yet. */
  void (*on_end)(void* user, struct cttp_conn* conn);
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

/* Valid only inside a handler callback. */
[[nodiscard]] struct cttp_request const* cttp_conn_request(struct cttp_conn const* conn);

/* Per-connection state for the handler, owned by the caller and freed in
   on_close; it starts as nullptr for every connection. */
void cttp_conn_set_user(struct cttp_conn* conn, void* user);
[[nodiscard]] void* cttp_conn_user(struct cttp_conn const* conn);
[[nodiscard]] bool cttp_conn_is_head(struct cttp_conn const* conn);

/* Composes status line, Date, Connection, Content-Type, Content-Length and
   queues the response, sending payload straight from its own memory: keep it
   alive until the bytes are out, so static, arena or file-backed memory.
   Responses are queued and written in batches, so the payload must stay valid
   until the enclosing poll call returns. A HEAD request keeps the Content-Length
   and sends no body. */
[[nodiscard]] bool cttp_conn_respond(
  struct cttp_conn* conn,
  unsigned status,
  struct cttp_str content_type,
  struct cttp_str payload
);

/* Full manual control, for trailers or chunked output: write the whole
   response into this writer, then call cttp_conn_send. Bytes written here are
   copied into the connection buffer, so they may be stack temporaries. */
[[nodiscard]] struct cttp_writer* cttp_conn_writer(struct cttp_conn* conn);

/* keep_alive must be false while the request body is still incomplete. */
[[nodiscard]] bool cttp_conn_send(struct cttp_conn* conn, bool keep_alive);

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
