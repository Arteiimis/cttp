/**
 * @file cttp_net.h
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

#include "cttp/cttp.h"

/**
 * @brief An open socket. @c transport is installed by cttp_net_set_transport.
 */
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
/**
 * @brief The transport table in force, or null.
 */
[[nodiscard]] cttp_transport const* cttp_net_transport(void);

/**
 * @brief Most slices one cttp_net_send call accepts.
 */
enum CTTP_ENUM_SIZE {
  CTTP_NET_SLICES = 32
};

/**
 * @brief What a caller waits for, as bits in cttp_poll_fd.events.
 */
typedef enum cttp_poll_events CTTP_ENUM_UINT {
  CTTP_POLL_READ = 1 << 0, /**< Readable, or closed: the next recv reports which. */
  CTTP_POLL_WRITE = 1 << 1 /**< Writable. */
} cttp_poll_events;

/**
 * @brief One socket in a poll set.
 */
typedef struct cttp_poll_fd {
  cttp_socket sock; /**< The socket to watch. */
  unsigned events;  /**< Requested, CTTP_POLL_* bits. */
  unsigned ready;   /**< Reported; a hangup also sets READ so the next recv sees EOF. */
} cttp_poll_fd;

/**
 * @brief Most sockets a single cttp_net_poll call accepts.
 */
enum CTTP_ENUM_SIZE {
  CTTP_POLL_MAX = 512
};

/**
 * @brief Starts the platform layer: Winsock on Windows, nothing elsewhere.
 * @return False when the platform refused to initialise.
 */
[[nodiscard]] bool cttp_net_init(void);
/**
 * @brief Releases what cttp_net_init took; call once, after every socket closed.
 */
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
 * @brief Opens a listening socket.
 * @param out      Receives the socket.
 * @param addr     Address to bind; @c addr.port 0 picks a free port.
 * @param backlog  Listen backlog.
 * @return CTTP_OK, or what the platform reported.
 */
[[nodiscard]] cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog);
/**
 * @brief Opens a non-blocking client socket and starts connecting to @p addr.
 *
 * The connection is not complete on return: the socket is writable once it is, and
 * a transport's handshake then takes over.
 */
[[nodiscard]] cttp_result cttp_net_connect(cttp_socket* out, cttp_addr addr);
/**
 * @brief Accepts one pending connection.
 * @return CTTP_NEED_MORE when none is waiting.
 */
[[nodiscard]] cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out);

/**
 * @brief Reads what is available.
 * @param got  Receives the byte count.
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
[[nodiscard]] cttp_result
cttp_net_send(cttp_socket sock, cttp_str const* parts, size_t count, size_t* sent);

/**
 * @brief Closes a socket; a socket that is already invalid is left alone.
 */
void cttp_net_close(cttp_socket sock);

/**
 * @brief Waits for the sockets to be ready.
 * @param fds         Entries to watch, their @c ready fields filled in.
 * @param timeout_ms  Milliseconds to wait; 0 returns at once.
 * @return The number of ready entries, 0 on timeout, -1 on error.
 */
[[nodiscard]] int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms);

/**
 * @brief The port a socket is bound to, which resolves a listen port of 0.
 */
[[nodiscard]] unsigned short cttp_net_port(cttp_socket sock);

#endif
