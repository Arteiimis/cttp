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
 * @c open wraps a socket and reports why it could not; @c handshake advances the
 * negotiation and asks for POLL_WRITE through @c want_write while it needs to;
 * @c proto reports what was negotiated ("h2", "http/1.1", or an empty view when
 * nothing was), @c recv and @c send replace the socket calls, and @c close
 * releases the wrapper.
 *
 * @c peer is the name the caller believes it is talking to: a transport that
 * authenticates names uses it, and a server passes an empty view. The TLS layer
 * installs one of these, so neither this header nor the socket code names
 * OpenSSL; a QUIC backend can reuse the same seam.
 *
 * The table carries the version word every other caller-filled struct carries,
 * and for a sharper reason: a table written against an older header is a
 * shorter table, so installing it unread would leave the socket layer calling
 * through a pointer past its end. The word is required, and a value this
 * library cannot honour is refused instead of installed.
 */
typedef struct cttp_transport {
  uint32_t abi_version; /**< The CTTP_ABI_VERSION of the header this table was written against. */
  cttp_result (*open)(void* ctx, cttp_socket sock, cttp_str peer, void** conn);
  cttp_result (*handshake)(void* conn, bool* want_write);
  cttp_str (*proto)(void* conn);
  cttp_result (*recv)(void* conn, char* buf, size_t cap, size_t* got);
  cttp_result (*send)(void* conn, cttp_str const* parts, size_t n, size_t* sent);
  void (*close)(void* conn);
  cttp_str (*reason)(void* conn); /**< Why the last handshake failed; empty when it has not. */
  void* reserved[4]; /**< Zero; a field added later lands below this without moving the ones above. */
} cttp_transport;

/**
 * @brief Installs the transport table, once per process; null removes it.
 *
 * A refused table is not installed, and the one already installed stays, so a
 * process that installs its backend at startup learns here that it cannot.
 * @return CTTP_OK, or CTTP_EINVAL when the version word is zero or newer than
 * this library knows.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_set_transport(cttp_transport const* t);

[[nodiscard]] CTTP_API cttp_transport const* cttp_net_transport(void);

/**
 * @brief Attaches the installed transport to a socket the caller owns.
 *
 * The wrapper belongs to the socket: cttp_net_unwrap releases it, and
 * cttp_net_close releases it before the socket.
 * @param peer  The name this connection believes it is talking to: a TLS client
 * hands over the authority, a server an empty view.
 * @return CTTP_OK, CTTP_EINVAL for a null or already wrapped or unconnected
 * socket, CTTP_EUNSUPPORTED when no transport is installed, or what the
 * transport reported.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_wrap(cttp_socket* sock, void* ctx, cttp_str peer);

/**
 * @brief Advances a wrapped socket's negotiation.
 * @param want_write  Set while the handshake needs the socket writable.
 * @return CTTP_OK on a plain socket, so callers run it unconditionally.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_handshake(cttp_socket sock, bool* want_write);

/**
 * @brief The protocol the transport negotiated, borrowed from it.
 * @return An empty view on a plain socket or when nothing was negotiated.
 */
[[nodiscard]] CTTP_API cttp_str cttp_net_proto(cttp_socket sock);

/**
 * @brief Why the transport's last handshake failed, borrowed from the wrapper.
 * @return An empty view on a plain socket, on success, or when the transport
 * keeps no reason.
 */
[[nodiscard]] CTTP_API cttp_str cttp_net_reason(cttp_socket sock);

/**
 * @brief Releases the wrapper without closing the socket.
 * @return True when there was one.
 */
[[nodiscard]] CTTP_API bool cttp_net_unwrap(cttp_socket* sock);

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
[[nodiscard]] CTTP_API bool cttp_net_init(void);

CTTP_API void cttp_net_fini(void);

/**
 * @brief Wall clock, seconds since the epoch: the only source of the Date header.
 */
[[nodiscard]] CTTP_API int64_t cttp_net_now(void);

/**
 * @brief Monotonic milliseconds, for deadlines only, never compared across
 * processes.
 */
[[nodiscard]] CTTP_API int64_t cttp_net_ms(void);

/**
 * @brief Opens a listening socket, IPv4 or IPv6 depending on the literal.
 * @param addr  Address to bind; @c addr.port 0 picks a free port, and a @c host
 * that contains a colon is read as an IPv6 literal.
 * @return CTTP_OK, CTTP_EINVAL for a host that is not a literal, or what the
 * platform reported.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog);

/**
 * @brief Parses a numeric address: one family, then the other.
 * @param text  An IPv4 or IPv6 literal, never a name.
 * @param port  Stored in @p out, in host order.
 * @return CTTP_OK, or CTTP_EINVAL for a name, an empty view or an embedded NUL,
 * which inet_pton would stop at and read as a prefix.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_ip(cttp_str text, unsigned short port, cttp_ip* out);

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
[[nodiscard]] CTTP_API cttp_result cttp_net_connect(cttp_socket* out, cttp_ip addr);

/**
 * @brief Reports whether a pending dial succeeded, by reading SO_ERROR.
 *
 * Meaningful only after a poll reported the socket writable: a socket whose
 * connect is still in flight reports no error either.
 * @return CTTP_OK, CTTP_NEED_MORE, or CTTP_EPROTO when the dial failed.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_connected(cttp_socket sock);

/**
 * @brief Accepts one pending connection.
 * @return CTTP_NEED_MORE when none is waiting.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out);

/**
 * @brief Reads what is available.
 * @return CTTP_OK with @c got > 0, CTTP_ECLOSED on an orderly close, CTTP_NEED_MORE
 * when nothing is available, CTTP_EPROTO on a hard error.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_recv(cttp_socket sock, char* buf, size_t cap, size_t* got);

/**
 * @brief Scatter/gather send.
 * @param parts  Borrowed views to send, up to CTTP_NET_SLICES of them.
 * @param sent   Receives the bytes accepted across the slices, so a response body
 * can go straight from the caller's memory to the kernel.
 * @return CTTP_OK, CTTP_NEED_MORE when the socket is full, CTTP_EINVAL for more
 * than CTTP_NET_SLICES parts.
 */
[[nodiscard]] CTTP_API cttp_result cttp_net_send(cttp_socket sock, cttp_str const* parts, size_t count, size_t* sent);

/**
 * @brief Releases the wrapper, if any, and then closes the socket; a socket that
 * is already invalid has nothing left to release.
 */
CTTP_API void cttp_net_close(cttp_socket sock);

/**
 * @brief Waits for the sockets to be ready.
 * @param timeout_ms  Milliseconds to wait; 0 returns at once.
 * @return The number of ready entries, their @c ready fields filled in; 0 on
 * timeout, -1 on error.
 */
[[nodiscard]] CTTP_API int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms);

/**
 * @brief The port a socket is bound to, which resolves a listen port of 0.
 * @return 0 when the socket names no port, as an unbound one does.
 */
[[nodiscard]] CTTP_API unsigned short cttp_net_port(cttp_socket sock);

#endif
