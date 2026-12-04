#ifndef CTTP_NET_H
#define CTTP_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* The platform layer: the only part of cttp that calls into the OS. Sockets are
   non-blocking and report "not now" as CTTP_NEED_MORE, so one thread can serve
   many connections without ever blocking on a single one. */

typedef struct cttp_socket {
  intptr_t handle; /* -1 when invalid */
  void* transport; /* set by a transport table; recv and send then go through it */
} cttp_socket;

/* A transport under the socket layer. The TLS layer installs one of these so
   this header and the socket code never mention OpenSSL; a QUIC backend can
   reuse the same seam. */
typedef struct cttp_transport {
  void* (*open)(void* ctx, cttp_socket sock);
  cttp_result (*handshake)(void* conn, bool* want_write);
  bool (*is_h2)(void* conn);
  cttp_result (*recv)(void* conn, char* buf, size_t cap, size_t* got);
  cttp_result (*send)(void* conn, cttp_str const* parts, size_t n, size_t* sent);
  void (*close)(void* conn);
} cttp_transport;

void cttp_net_set_transport(cttp_transport const* t);
[[nodiscard]] cttp_transport const* cttp_net_transport(void);

/* Upper bound on the slices one cttp_net_send call accepts. */
enum CTTP_ENUM_SIZE {
  CTTP_NET_SLICES = 32
};

typedef enum cttp_poll_events CTTP_ENUM_UINT {
  CTTP_POLL_READ = 1 << 0,
  CTTP_POLL_WRITE = 1 << 1
} cttp_poll_events;

typedef struct cttp_poll_fd {
  cttp_socket sock;
  unsigned events; /* requested */
  unsigned ready;  /* reported; a hangup also sets READ so the next recv sees EOF */
} cttp_poll_fd;

/* Most sockets a single cttp_net_poll call accepts. */
enum CTTP_ENUM_SIZE {
  CTTP_POLL_MAX = 512
};

[[nodiscard]] bool cttp_net_init(void);
void cttp_net_fini(void);

/* Wall clock, seconds since the epoch: the only source of the Date header. */
[[nodiscard]] int64_t cttp_net_now(void);

/* Monotonic milliseconds, for deadlines only; never compared across processes. */
[[nodiscard]] int64_t cttp_net_ms(void);

[[nodiscard]] cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog);
[[nodiscard]] cttp_result cttp_net_connect(cttp_socket* out, cttp_addr addr);
[[nodiscard]] cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out);

/* CTTP_OK with *got > 0, CTTP_ECLOSED on an orderly close, CTTP_NEED_MORE when
   nothing is available, CTTP_EPROTO on a hard error. */
[[nodiscard]] cttp_result cttp_net_recv(cttp_socket sock, char* buf, size_t cap, size_t* got);

/* Scatter/gather send: *sent counts bytes accepted across the slices, so a
   response body can go straight from the caller's memory to the kernel. More
   than CTTP_NET_SLICES parts is CTTP_EINVAL. */
[[nodiscard]] cttp_result
cttp_net_send(cttp_socket sock, cttp_str const* parts, size_t count, size_t* sent);

void cttp_net_close(cttp_socket sock);

/* Fills ready for each entry; returns the number of ready entries, 0 on
   timeout, -1 on error. */
[[nodiscard]] int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms);

/* The port the socket is bound to, which resolves a listen port of 0. */
[[nodiscard]] unsigned short cttp_net_port(cttp_socket sock);

#endif
