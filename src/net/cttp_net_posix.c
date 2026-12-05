#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
  #define _POSIX_C_SOURCE 200809L
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "cttp/cttp_net.h"

static void* mut(char const* p) {
  return (void*)(uintptr_t)p;
}

#if defined(MSG_NOSIGNAL)
enum {
  CT_SEND_FLAGS = MSG_NOSIGNAL
};
#else
enum {
  CT_SEND_FLAGS = 0
};
#endif

static cttp_result from_errno(void) {
  switch (errno) {
    case EAGAIN:
#if EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
    case EINTR     : return CTTP_NEED_MORE;
    case ECONNRESET:
    case EPIPE     :
    case ENOTCONN  : return CTTP_ECLOSED;
    default        : return CTTP_EPROTO;
  }
}

static cttp_result guard_sigpipe(int fd) {
#if defined(SO_NOSIGPIPE)
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof one) != 0)
    return CTTP_EPROTO;
#else
  (void)fd;
#endif
  return CTTP_OK;
}

static cttp_result set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return CTTP_EPROTO;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 ? CTTP_OK : CTTP_EPROTO;
}

static cttp_result fill_addr(struct sockaddr_in* addr, char const* host, unsigned short port) {
  *addr = (struct sockaddr_in){};
  addr->sin_family = AF_INET;
  addr->sin_port = htons(port);
  addr->sin_addr.s_addr = htonl(INADDR_ANY);
  if (!host || host[0] == '\0') return CTTP_OK;
  if (inet_pton(AF_INET, host, &addr->sin_addr) != 1) return CTTP_EINVAL;
  return CTTP_OK;
}

bool cttp_net_init(void) {
  return true;
}

void cttp_net_fini(void) { }

int64_t cttp_net_now(void) {
  return (int64_t)time(CTTP_NULL);
}

int64_t cttp_net_ms(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static cttp_result listen_on(int fd, struct sockaddr_in const* addr, int backlog) {
  if (guard_sigpipe(fd) != CTTP_OK) return CTTP_EPROTO;
  if (bind(fd, (struct sockaddr const*)addr, sizeof *addr) != 0) return CTTP_EPROTO;
  if (listen(fd, backlog) != 0) return CTTP_EPROTO;
  return set_nonblocking(fd);
}

static cttp_result connect_to(int fd, struct sockaddr_in const* addr) {
  if (guard_sigpipe(fd) != CTTP_OK) return CTTP_EPROTO;
  if (connect(fd, (struct sockaddr const*)addr, sizeof *addr) != 0) return CTTP_EPROTO;
  return set_nonblocking(fd);
}

cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_in sa;
  cttp_result r = fill_addr(&sa, addr.host, addr.port);
  if (r != CTTP_OK) return r;

  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return CTTP_EPROTO;

  int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof one);
  if (listen_on(fd, &sa, backlog) != CTTP_OK) {
    (void)close(fd);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)fd;
  return CTTP_OK;
}

cttp_result cttp_net_connect(cttp_socket* out, cttp_addr addr) {
  if (!out || !addr.host || addr.host[0] == '\0') return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_in sa;
  cttp_result r = fill_addr(&sa, addr.host, addr.port);
  if (r != CTTP_OK) return r;

  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return CTTP_EPROTO;
  if (connect_to(fd, &sa) != CTTP_OK) {
    (void)close(fd);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)fd;
  return CTTP_OK;
}

cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  int fd = accept((int)listener.handle, CTTP_NULL, CTTP_NULL);
  if (fd < 0) return from_errno();
  if (guard_sigpipe(fd) != CTTP_OK || set_nonblocking(fd) != CTTP_OK) {
    (void)close(fd);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)fd;
  return CTTP_OK;
}

cttp_result cttp_net_recv(cttp_socket sock, char* buf, size_t cap, size_t* got) {
  if (!buf || !got || cap == 0) return CTTP_EINVAL;
  *got = 0;
  cttp_transport const* t = cttp_net_transport();
  if (sock.transport && t) return t->recv(sock.transport, buf, cap, got);

  ssize_t n = recv((int)sock.handle, buf, cap, 0);
  if (n > 0) {
    *got = (size_t)n;
    return CTTP_OK;
  }
  if (n == 0) return CTTP_ECLOSED;
  return from_errno();
}

cttp_result cttp_net_send(cttp_socket sock, cttp_str const* parts, size_t count, size_t* sent) {
  if (!parts || !sent || count == 0 || count > CTTP_NET_SLICES) return CTTP_EINVAL;
  *sent = 0;
  cttp_transport const* t = cttp_net_transport();
  if (sock.transport && t) return t->send(sock.transport, parts, count, sent);
  *sent = 0;

  struct iovec iov[CTTP_NET_SLICES];
  for (size_t i = 0; i < count; i++) {
    iov[i].iov_base = mut(parts[i].data);
    iov[i].iov_len = parts[i].len;
  }
  struct msghdr msg = {.msg_iov = iov, .msg_iovlen = (typeof(msg.msg_iovlen))count};
  ssize_t n = sendmsg((int)sock.handle, &msg, CT_SEND_FLAGS);
  if (n >= 0) {
    *sent = (size_t)n;
    return CTTP_OK;
  }
  return from_errno();
}

void cttp_net_close(cttp_socket sock) {
  if (sock.handle < 0) return;
  (void)close((int)sock.handle);
}

int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms) {
  if (!fds || count == 0 || count > (size_t)CTTP_POLL_MAX) return -1;

  struct pollfd native[CTTP_POLL_MAX];
  for (size_t i = 0; i < count; i++) {
    native[i].fd = (int)fds[i].sock.handle;
    native[i].events = 0;
    native[i].revents = 0;
    if (fds[i].events & CTTP_POLL_READ) native[i].events |= POLLIN;
    if (fds[i].events & CTTP_POLL_WRITE) native[i].events |= POLLOUT;
    fds[i].ready = 0;
  }

  int ready = poll(native, (nfds_t)count, timeout_ms);
  if (ready <= 0) return ready;

  for (size_t i = 0; i < count; i++) {
    short revents = native[i].revents;
    if (revents == 0) continue;
    if (revents & POLLIN) fds[i].ready |= CTTP_POLL_READ;
    if (revents & POLLOUT) fds[i].ready |= CTTP_POLL_WRITE;
    if (revents & (POLLERR | POLLHUP | POLLNVAL)) fds[i].ready |= CTTP_POLL_READ | CTTP_POLL_WRITE;
  }
  return ready;
}

unsigned short cttp_net_port(cttp_socket sock) {
  struct sockaddr_in addr;
  socklen_t len = (socklen_t)sizeof addr;
  if (getsockname((int)sock.handle, (struct sockaddr*)&addr, &len) != 0) return 0;
  return ntohs(addr.sin_port);
}
