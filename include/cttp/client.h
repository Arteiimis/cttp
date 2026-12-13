/**
 * @file client.h
 * @brief An HTTP/1.1 client: one pool, many authorities, callbacks per call.
 *
 * The parser and the writer already work in both directions, so this layer is a
 * connection state machine and nothing else: it dials, negotiates, writes a
 * message, reads the answer and hands it back as spans. What a caller owns is
 * policy: redirects, cookies, URL parsing, decompression and the resolver, each
 * of which needs something this library deliberately does not have.
 *
 * One client is one scheme and any number of authorities. An authority travels
 * on every request, and it is three facts at once: the Host field, the key that
 * finds an idle connection, and the name TLS verifies.
 */
#ifndef CTTP_CLIENT_H
#define CTTP_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/core.h"

typedef struct cttp_client cttp_client;

typedef struct cttp_call cttp_call;

/**
 * @brief A TLS context from tls.h, named here to keep that header optional.
 */
typedef struct cttp_tls cttp_tls;

/**
 * @brief The three callbacks, run inside cttp_client_poll on the polling thread.
 *
 * @c on_response fires once, when the final head is parsed; @c on_body fires for
 * every body span and once more with an empty span and @p last set when the body
 * ends; @c on_finish fires exactly once per call, after the last of those and
 * also when the call failed or was cancelled.
 *
 * A span borrows the receive buffer and is valid only until the callback
 * returns; the parsed head borrows it until @c on_finish returns. Copy anything
 * you keep.
 */
typedef struct cttp_client_handler {
  void* user;
  void (*on_response)(void* user, cttp_call* c);
  void (*on_body)(void* user, cttp_call* c, cttp_str span, bool last);
  void (*on_finish)(void* user, cttp_call* c);
} cttp_client_handler;

/**
 * @brief Turns a name into addresses, on the caller's terms.
 *
 * Called once per fresh connection, so a changed answer reaches the next dial
 * and no live connection is re-pointed. A resolver with a cache, a hosts file
 * or a platform thread pool behind it answers @c CTTP_NEED_MORE until it has
 * one: the call stays queued, the poll sleeps no longer than
 * CTTP_POLL_TICK_MS, and @c connect_ms bounds the wait.
 */
typedef struct cttp_resolver {
  void* ctx;
  cttp_result (*lookup)(void* ctx, cttp_str host, unsigned short port, cttp_ip* out, size_t cap, size_t* count);
} cttp_resolver;

/**
 * @brief Client configuration, every field optional but a handler.
 *
 * A zero field means the default stated here, the rule cttp_server_config
 * already follows.
 */
typedef struct cttp_client_config {
  uint32_t abi_version;        /**< CTTP_ABI_VERSION: the layout this caller was compiled against. */
  cttp_client_handler handler; /**< Required, by value: a client has exactly one. */
  cttp_resolver resolve;       /**< Required in practice: without it nothing can be dialled. */
  cttp_tls* tls;               /**< A client context, or null for plain TCP. One client, one scheme. */
  cttp_ip proxy;               /**< A CONNECT proxy; family 0 dials direct. */
  cttp_str proxy_auth;         /**< Value of Proxy-Authorization on the CONNECT line; empty writes none. */
  size_t max_conns;            /**< 0 -> 4. */
  size_t max_queue;            /**< 0 -> 16 calls waiting for a connection. */
  size_t max_header;           /**< 0 -> 8192 bytes of response head. */
  size_t max_fields;           /**< 0 -> 32 header slots; a slot count, not bytes. */
  size_t out_cap;              /**< 0 -> 8192 bytes of request head and body in flight. */
  int connect_ms;              /**< 0 -> 15000, per dialled address. */
  int idle_ms;                 /**< 0 -> 60000, a pooled connection with no work. */
  int read_ms;                 /**< 0 -> 60000, between response bytes of a call. */
  int write_ms;                /**< 0 -> 10000, while a request source has nothing. */
  bool expect_continue;        /**< Send Expect: 100-continue and hold the body until the 1xx. */
  void* reserved[4];           /**< Zero: where a later version puts a field without moving one. */
} cttp_client_config;

/**
 * @brief Starts a client.
 * @return CTTP_EINVAL for an unknown @c abi_version, a null handler or a null
 * resolver, or what the platform reported while setting up.
 */
[[nodiscard]] CTTP_API cttp_result cttp_client_open(cttp_client** out, cttp_client_config const* cfg);

/**
 * @brief One poll iteration: dial, handshake, write, read, expire.
 *
 * It resets every waiting source and resolver, so a caller runs it in a loop
 * with its own timeout. While any source or resolver is waiting, the sleep is
 * capped at CTTP_POLL_TICK_MS.
 * @param timeout_ms  An upper bound: the call may return earlier.
 * @return False when polling itself failed.
 */
[[nodiscard]] CTTP_API bool cttp_client_poll(cttp_client* cli, int timeout_ms);

/**
 * @brief Queues a request, which may complete before this returns when a pooled
 * connection is idle and its head fits the buffer.
 *
 * The head's @c status must be 0 and its @c authority is required. The message
 * and every view in it are borrowed until @c on_finish: what a call writes is
 * one or more polls later than the send. CTTP_M_COPY copies the body only.
 * @param out  Receives the call, valid until @c on_finish.
 * @return CTTP_OK, CTTP_EINVAL for a message the client cannot shape (a status,
 * an empty authority, a missing resolver), or CTTP_ELIMIT when the queue is full.
 */
[[nodiscard]] CTTP_API cttp_result cttp_client_send(cttp_client* cli, cttp_message const* msg, cttp_call** out);

/**
 * @brief Ends a call early, cancelling its connection when one is open.
 * @return False when the call already finished.
 */
[[nodiscard]] CTTP_API bool cttp_call_cancel(cttp_call* c);

/**
 * @brief Why the call ended: CTTP_OK for a complete exchange, another code for
 * a refusal or a deadline.
 */
[[nodiscard]] CTTP_API cttp_result cttp_call_result(cttp_call const* c);

/**
 * @brief Why a call failed, when the layer that failed it kept a reason - the
 * transport's handshake today: an expired certificate, a name that did not
 * match, an authority that is not trusted.
 *
 * Borrowed from the call, valid until @c on_finish returns, like the head.
 * @return An empty view when the result code says everything there is to say.
 */
[[nodiscard]] CTTP_API cttp_str cttp_call_reason(cttp_call const* c);

/**
 * @brief The parsed response head, or null before @c on_response.
 *
 * Borrowed from the connection, and valid until @c on_finish returns: the
 * connection may be reused for the next request afterwards.
 */
[[nodiscard]] CTTP_API cttp_res const* cttp_call_res(cttp_call const* c);

[[nodiscard]] CTTP_API void* cttp_call_user(cttp_call const* c);

CTTP_API void cttp_call_set_user(cttp_call* c, void* user);

/**
 * @brief Overrides the client's read and write deadlines for one call; 0 keeps
 * the client's value.
 *
 * Called after cttp_client_send and before the head reaches the socket; a later
 * call does nothing, so a deadline never moves under a transfer.
 */
CTTP_API void cttp_call_set_timeout(cttp_call* c, int read_ms, int write_ms);

/**
 * @brief Changes the proxy for connections opened after it.
 *
 * A live tunnel keeps its path, because a TCP connection cannot be re-pointed:
 * the next request takes the new one and a running stream is not interrupted.
 */
CTTP_API void cttp_client_set_proxy(cttp_client* cli, cttp_ip proxy);

/**
 * @brief How many connections the pool currently holds, dialling ones included.
 */
/**
 * @brief What a client has done with its connections since it was opened.
 *
 * Every counter only rises, and they belong to one client: two clients opened
 * over the same authorities keep separate accounts.
 */
typedef struct cttp_client_counters {
  unsigned long long dials;    /**< Addresses dialled, a retry of the same one included. */
  unsigned long long reuses;   /**< Calls bound to a connection that was already open. */
  unsigned long long expiries; /**< Calls that ended at a read or a write deadline. */
  unsigned long long calls;    /**< Calls that finished, however they ended. */
} cttp_client_counters;

/**
 * @brief The client's own counters, at the moment of the call.
 */
[[nodiscard]] CTTP_API cttp_client_counters cttp_client_stats(cttp_client const* cli);

[[nodiscard]] CTTP_API size_t cttp_client_conns(cttp_client const* cli);

/**
 * @brief Ends every call with CTTP_ECLOSED, firing @c on_finish for each, then
 * releases the client. Not callable from a callback.
 */
CTTP_API void cttp_client_close(cttp_client* cli);

#endif
