#ifndef CTTP_NET_H
#define CTTP_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* The platform layer: the only part of cttp that calls into the OS. Sockets are
   non-blocking and report "not now" as CTTP_NEED_MORE, so one thread can serve
   many connections without ever blocking on a single one. */

struct cttp_socket {
  intptr_t handle; /* -1 when invalid */
  void* tls;       /* set by the TLS layer; recv and sendv then go through it */
};

struct cttp_slice {
  char const* data;
  size_t len;
};

/* A transport under the socket layer. The TLS layer installs one of these so
   this header and the socket code never mention OpenSSL. */
struct cttp_net_tls {
  void* (*open)(void* ctx, struct cttp_socket sock);
  enum cttp_result (*handshake)(void* conn, bool* want_write);
  bool (*is_h2)(void* conn);
  enum cttp_result (*recv)(void* conn, char* buf, size_t cap, size_t* got);
  enum cttp_result (*sendv)(void* conn, struct cttp_slice const* parts, size_t count, size_t* sent);
  void (*close)(void* conn);
};

void cttp_net_set_tls(struct cttp_net_tls const* ops);
[[nodiscard]] struct cttp_net_tls const* cttp_net_tls_ops(void);

/* Upper bound on the slices one cttp_net_sendv call accepts. */
enum {
  CTTP_NET_SLICES = 32
};

enum cttp_poll_event {
  CTTP_POLL_READ = 1 << 0,
  CTTP_POLL_WRITE = 1 << 1,
};

struct cttp_poll_fd {
  struct cttp_socket sock;
  unsigned events; /* requested */
  unsigned ready;  /* reported; a hangup also sets READ so the next recv sees EOF */
};

/* Most sockets a single cttp_net_poll call accepts. */
enum {
  CTTP_POLL_MAX = 512
};

[[nodiscard]] bool cttp_net_init(void);
void cttp_net_shutdown(void);

/* Wall clock, seconds since the epoch: the only source of the Date header. */
[[nodiscard]] int64_t cttp_net_unix_seconds(void);

/* Monotonic milliseconds, for deadlines only; never compared across processes. */
[[nodiscard]] int64_t cttp_net_monotonic_ms(void);

[[nodiscard]] enum cttp_result
cttp_net_listen(struct cttp_socket* out, char const* host, unsigned short port, int backlog);
[[nodiscard]] enum cttp_result
cttp_net_connect(struct cttp_socket* out, char const* host, unsigned short port);
[[nodiscard]] enum cttp_result
cttp_net_accept(struct cttp_socket listener, struct cttp_socket* out);

/* CTTP_OK with *got > 0, CTTP_EDONE on an orderly close, CTTP_NEED_MORE when
   nothing is available, CTTP_EPROTO on a hard error. */
[[nodiscard]] enum cttp_result
cttp_net_recv(struct cttp_socket sock, char* buf, size_t cap, size_t* got);

/* Scatter/gather send: *sent counts bytes accepted across the slices, so a
   response body can go straight from the caller's memory to the kernel. More
   than CTTP_NET_SLICES parts is CTTP_EINVAL. */
[[nodiscard]] enum cttp_result
cttp_net_sendv(struct cttp_socket sock, struct cttp_slice const* parts, size_t count, size_t* sent);

void cttp_net_close(struct cttp_socket sock);

/* Fills ready for each entry; returns the number of ready entries, 0 on
   timeout, -1 on error. */
[[nodiscard]] int cttp_net_poll(struct cttp_poll_fd* fds, size_t count, int timeout_ms);

/* The port the socket is bound to, which resolves a listen port of 0. */
[[nodiscard]] unsigned short cttp_net_local_port(struct cttp_socket sock);

#endif
