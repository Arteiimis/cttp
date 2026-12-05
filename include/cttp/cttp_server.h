/**
 * @file cttp_server.h
 * @brief A server for HTTP/1.1 and HTTP/2 on one port: persistent connections,
 * pipelining, chunked request bodies, 100-continue, timeouts and a Date header.
 *
 * The handler speaks streams rather than connections, so h1 (one stream per
 * connection) and h2 (many exchanges per connection) arrive behind the same five
 * callbacks.
 */
#ifndef CTTP_SERVER_H
#define CTTP_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/**
 * @brief One connection; the handler keeps its own state here.
 */
typedef struct cttp_conn cttp_conn;
/**
 * @brief One request/response exchange.
 */
typedef struct cttp_stream cttp_stream;
/**
 * @brief The server itself.
 */
typedef struct cttp_server cttp_server;
/**
 * @brief A TLS context from cttp_tls.h, named here to keep that header optional.
 */
typedef struct cttp_tls cttp_tls;

/**
 * @brief Which HTTP version a connection or a stream speaks.
 */
typedef enum cttp_proto CTTP_ENUM_UCHAR {
  CTTP_PROTO_H1 = 0, /**< HTTP/1.1. */
  CTTP_PROTO_H2 = 1  /**< HTTP/2. */
} cttp_proto;

/**
 * @brief The five callbacks, run inside cttp_server_poll on the polling thread.
 *
 * @c on_open fires once per accepted connection, @c on_request when the head is
 * parsed, @c on_body for every body span (the last one with @p last set),
 * @c on_finish once the response is on the wire or the exchange was aborted, and
 * @c on_close when the connection goes. A body span points into the receive buffer
 * and is valid only until the callback returns.
 *
 * Answer each request exactly once: from @c on_request when it has no body,
 * otherwise from the @c on_body call whose @p last is true. A request left
 * unanswered becomes a 500.
 */
typedef struct cttp_handler {
  void* user;
  void (*on_open)(void* user, cttp_conn* c);
  void (*on_request)(void* user, cttp_stream* s);
  void (*on_body)(void* user, cttp_stream* s, cttp_str span, bool last);
  void (*on_finish)(void* user, cttp_stream* s);
  void (*on_close)(void* user, cttp_conn* c);
} cttp_handler;

/**
 * @brief Counters, read with cttp_server_stats.
 */
typedef struct cttp_stats {
  unsigned long long polls;   /**< Poll iterations. */
  unsigned long long recvs;   /**< Reads from sockets. */
  unsigned long long sends;   /**< Writes to sockets. */
  unsigned long long replies; /**< Replies accepted. */
  unsigned long long copied;  /**< Bodies copied for CTTP_R_COPY. */
} cttp_stats;

/**
 * @brief Server configuration. Every field is optional except @c handler; zero
 * means the default stated here.
 */
typedef struct cttp_server_config {
  cttp_handler handler; /**< Required, by value: a server has exactly one. */
  cttp_addr addr;       /**< Bound address; port 0 picks a free one, see cttp_server_port. */
  size_t max_conns;     /**< 0 -> 64, capped at CTTP_POLL_MAX - 1. */
  size_t max_body;      /**< 0 -> 64 KiB of body per request. */
  size_t out_cap;       /**< 0 -> 4096 bytes of response head per connection. */
  size_t max_streams;   /**< 0 -> 16 concurrent streams per h2 connection. */
  size_t max_header;    /**< 0 -> 8 KiB of header list per stream. */
  int backlog;          /**< 0 -> 128. */
  int idle_ms;          /**< 0 -> 60000, between requests. */
  int read_ms;          /**< 0 -> 10000, while a request or a response is in flight. */
  cttp_tls* tls;        /**< A cttp_tls context, or null for plain TCP; ALPN picks the protocol. */
  bool http2;           /**< Accept h2c by sniffing the client preface; with TLS, ALPN decides. */
} cttp_server_config;

/**
 * @brief Starts a server.
 * @param out  Receives the server, to be released with cttp_server_close.
 * @return The first reason the server could not start: CTTP_EINVAL for a null
 * handler, or whatever the platform layer reported for the address.
 */
[[nodiscard]] cttp_result cttp_server_open(cttp_server** out, cttp_server_config const* cfg);
/**
 * @brief Stops the server, closing every connection.
 */
void cttp_server_close(cttp_server* srv);

/**
 * @brief One poll iteration: accept, read, dispatch, write, expire.
 * @param timeout_ms  An upper bound: the call may return earlier, which is what
 * lets a caller run its own timers.
 * @return False when polling itself fails.
 */
[[nodiscard]] bool cttp_server_poll(cttp_server* srv, int timeout_ms);

/**
 * @brief The port the server is listening on.
 */
[[nodiscard]] unsigned short cttp_server_port(cttp_server const* srv);
/**
 * @brief How many connections are open.
 */
[[nodiscard]] size_t cttp_server_conns(cttp_server const* srv);
/**
 * @brief A snapshot of the counters.
 */
[[nodiscard]] cttp_stats cttp_server_stats(cttp_server const* srv);

/**
 * @brief Per-connection state for the handler, owned by the caller and freed in
 * on_close; it starts as CTTP_NULL for every connection.
 */
void cttp_conn_set_user(cttp_conn* c, void* user);
/**
 * @brief The state cttp_conn_set_user stored.
 */
[[nodiscard]] void* cttp_conn_user(cttp_conn const* c);
/**
 * @brief The protocol the connection ended up speaking.
 */
[[nodiscard]] cttp_proto cttp_conn_proto(cttp_conn const* c);

/**
 * @brief The parsed request of the stream; valid only inside a handler callback.
 */
[[nodiscard]] cttp_req const* cttp_stream_req(cttp_stream const* s);
/**
 * @brief The stream identifier: h1 reports 0, h2 its 31-bit id.
 */
[[nodiscard]] uint64_t cttp_stream_id(cttp_stream const* s);
/**
 * @brief The protocol of the connection the stream belongs to.
 */
[[nodiscard]] cttp_proto cttp_stream_proto(cttp_stream const* s);

/**
 * @brief Per-stream state for the handler, owned by the caller and freed in
 * on_finish; it starts as CTTP_NULL for every exchange.
 */
void cttp_stream_set_user(cttp_stream* s, void* user);
/**
 * @brief The state cttp_stream_set_user stored.
 */
[[nodiscard]] void* cttp_stream_user(cttp_stream const* s);

/**
 * @brief Answers one request with the shared reply value, the same call on h1 and
 * h2 with no protocol branch.
 *
 * A borrowed body stays valid until on_finish. CTTP_R_COPY copies it into the
 * connection buffer, so it may be freed on return, bounded by cttp_stream_space.
 * A source is pulled as the connection drains, so any body size works in constant
 * memory: chunked on h1, a DATA stream on h2. A HEAD request or a status without a
 * body declares the length and sends no body.
 * @return False when nothing was queued, in which case the handler may answer again.
 */
[[nodiscard]] bool cttp_stream_reply(cttp_stream* s, cttp_reply const* r);

/**
 * @brief Bytes a copied reply may use for head and body together.
 *
 * Zero means nothing fits right now: the batch is full, or the h2 flow-control
 * window is shut, so use a borrowed body or a source and let the connection drain.
 */
[[nodiscard]] size_t cttp_stream_space(cttp_stream const* s);

#endif
