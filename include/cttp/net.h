/**
 * @file net.h
 * @brief The platform layer: sockets and clocks, the only part of cttp that calls
 * into the OS.
 *
 * Sockets are non-blocking and report "not now" as CTTP_NEED_MORE, so one thread
 * can serve many connections without ever blocking on one of them.
 */
#ifndef CTTP_NET_H
#define CTTP_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/core.h"

typedef struct cttp_socket {
  intptr_t handle; /**< Platform handle, -1 when invalid. */
  void* transport; /**< Set by a transport table; recv and send then go through it. */
} cttp_socket;

/**
 * @brief A protocol under the socket layer.
 *
 * @c open wraps a socket, @c handshake advances the negotiation and asks for
 * POLL_WRITE through @c want_write while it needs to, @c is_h2 reports what ALPN
 * chose, @c recv and @c send replace the socket calls, and @c close releases the
 * wrapper. The TLS layer installs one of these, so neither this header nor the
 * socket code names OpenSSL; a QUIC backend can reuse the same seam.
 */
typedef struct cttp_transport {
  void* (*open)(void* ctx, cttp_socket sock);
  cttp_result (*handshake)(void* conn, bool* want_write);
  bool (*is_h2)(void* conn);
  cttp_result (*recv)(void* conn, char* buf, size_t cap, size_t* got);
  cttp_result (*send)(void* conn, cttp_str const* parts, size_t n, size_t* sent);
  void (*close)(void* conn);
} cttp_transport;

/**
 * @brief Installs the transport table, once per process; null removes it.
 */
void cttp_net_set_transport(cttp_transport const* t);

[[nodiscard]] cttp_transport const* cttp_net_transport(void);

enum CTTP_ENUM_SIZE {
  CTTP_NET_SLICES = 32
};

typedef enum cttp_poll_events CTTP_ENUM_UINT {
  CTTP_POLL_READ = 1 << 0, /**< Readable, or closed: the next recv reports which. */
  CTTP_POLL_WRITE = 1 << 1
} cttp_poll_events;

typedef struct cttp_poll_fd {
  cttp_socket sock;
  unsigned events;
  unsigned ready; /**< Reported; a hangup also sets READ so the next recv sees EOF. */
} cttp_poll_fd;

/**
 * @brief Most sockets a single cttp_net_poll call accepts.
 */
enum CTTP_ENUM_SIZE {
  CTTP_POLL_MAX = 512
};

/**
 * @brief Longest a poll sleeps while a body source is waiting: the source
 * resumes on its own thread, so no socket readiness would wake the loop.
 */
enum CTTP_ENUM_INT {
  CTTP_POLL_TICK_MS = 8
};

/**
 * @brief Starts the platform layer: Winsock on Windows, nothing elsewhere.
 * @return False when the platform refused to initialise.
 */
[[nodiscard]] bool cttp_net_init(void);

void cttp_net_fini(void);

/**
 * @brief Wall clock, seconds since the epoch: the only source of the Date header.
 */
[[nodiscard]] int64_t cttp_net_now(void);

/**
 * @brief Monotonic milliseconds, for deadlines only, never compared across
 * processes.
 */
[[nodiscard]] int64_t cttp_net_ms(void);

/**
 * @brief Opens a listening socket, IPv4 or IPv6 depending on the literal.
 * @param addr  Address to bind; @c addr.port 0 picks a free port, and a @c host
 * that contains a colon is read as an IPv6 literal.
 * @return CTTP_OK, CTTP_EINVAL for a host that is not a literal, or what the
 * platform reported.
 */
[[nodiscard]] cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog);

/**
 * @brief Parses a numeric address: one family, then the other.
 * @param text  An IPv4 or IPv6 literal, never a name.
 * @param port  Stored in @p out, in host order.
 * @return CTTP_OK, or CTTP_EINVAL for a name, an empty view or an embedded NUL,
 * which inet_pton would stop at and read as a prefix.
 */
[[nodiscard]] cttp_result cttp_net_ip(cttp_str text, unsigned short port, cttp_ip* out);

/**
 * @brief Opens a non-blocking client socket and starts connecting to @p addr.
 *
 * The connection may complete at once or later: the socket is handed out either
 * way, poll reports it writable once the dial settles, and cttp_net_connected
 * says which way it went.
 * @return CTTP_OK when the connection is already up, CTTP_NEED_MORE while it is
 * pending, CTTP_EPROTO when it failed at once (the socket is closed), CTTP_EINVAL
 * for a family other than 4 or 6.
 */
[[nodiscard]] cttp_result cttp_net_connect(cttp_socket* out, cttp_ip addr);

/**
 * @brief Reports whether a pending dial succeeded, by reading SO_ERROR.
 *
 * Meaningful only after a poll reported the socket writable: a socket whose
 * connect is still in flight reports no error either.
 * @return CTTP_OK, CTTP_NEED_MORE, or CTTP_EPROTO when the dial failed.
 */
[[nodiscard]] cttp_result cttp_net_connected(cttp_socket sock);

/**
 * @brief Accepts one pending connection.
 * @return CTTP_NEED_MORE when none is waiting.
 */
[[nodiscard]] cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out);

/**
 * @brief Reads what is available.
 * @return CTTP_OK with @c got > 0, CTTP_ECLOSED on an orderly close, CTTP_NEED_MORE
 * when nothing is available, CTTP_EPROTO on a hard error.
 */
[[nodiscard]] cttp_result cttp_net_recv(cttp_socket sock, char* buf, size_t cap, size_t* got);

/**
 * @brief Scatter/gather send.
 * @param parts  Borrowed views to send, up to CTTP_NET_SLICES of them.
 * @param sent   Receives the bytes accepted across the slices, so a response body
 * can go straight from the caller's memory to the kernel.
 * @return CTTP_OK, CTTP_NEED_MORE when the socket is full, CTTP_EINVAL for more
 * than CTTP_NET_SLICES parts.
 */
[[nodiscard]] cttp_result cttp_net_send(cttp_socket sock, cttp_str const* parts, size_t count, size_t* sent);

/**
 * @brief Closes a socket; a socket that is already invalid is left alone.
 */
void cttp_net_close(cttp_socket sock);

/**
 * @brief Waits for the sockets to be ready.
 * @param timeout_ms  Milliseconds to wait; 0 returns at once.
 * @return The number of ready entries, their @c ready fields filled in; 0 on
 * timeout, -1 on error.
 */
[[nodiscard]] int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms);

/**
 * @brief The port a socket is bound to, which resolves a listen port of 0.
 * @return 0 when the socket names no port, as an unbound one does.
 */
[[nodiscard]] unsigned short cttp_net_port(cttp_socket sock);

#endif
