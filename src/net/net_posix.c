#if !defined(_WIN32)
  #if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
    #define _POSIX_C_SOURCE 200809L
  #endif

  #include <arpa/inet.h>
  #include <errno.h>
  #include <fcntl.h>
  #include <netinet/in.h>
  #include <poll.h>
  #include <string.h>
  #include <sys/socket.h>
  #include <sys/uio.h>
  #include <time.h>
  #include <unistd.h>

  #include "cttp/net.h"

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

  #if defined(SO_NOSIGPIPE)
static cttp_result guard_sigpipe(int fd) {
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, (socklen_t)sizeof one) != 0)
    return CTTP_EPROTO;
  return CTTP_OK;
}
  #else
static cttp_result guard_sigpipe(int) {
  return CTTP_OK;
}
  #endif

static cttp_result set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return CTTP_EPROTO;
  unsigned const mode = (unsigned)flags | (unsigned)O_NONBLOCK;
  return fcntl(fd, F_SETFL, (int)mode) == 0 ? CTTP_OK : CTTP_EPROTO;
}

static cttp_result
listen_addr(char const* host, unsigned short port, struct sockaddr_storage* ss, socklen_t* len) {
  *ss = (struct sockaddr_storage){};
  bool v6 = host != nullptr && strchr(host, ':') != nullptr;
  if (v6) {
    struct sockaddr_in6* a = (struct sockaddr_in6*)ss;
    a->sin6_family = AF_INET6;
    a->sin6_port = htons(port);
    if (inet_pton(AF_INET6, host, &a->sin6_addr) != 1) return CTTP_EINVAL;
    *len = (socklen_t)sizeof *a;
    return CTTP_OK;
  }
  struct sockaddr_in* a = (struct sockaddr_in*)ss;
  a->sin_family = AF_INET;
  a->sin_port = htons(port);
  a->sin_addr.s_addr = htonl(INADDR_ANY);
  bool named = host != nullptr && host[0] != '\0';
  if (named && inet_pton(AF_INET, host, &a->sin_addr) != 1) return CTTP_EINVAL;
  *len = (socklen_t)sizeof *a;
  return CTTP_OK;
}

static cttp_result dial_addr(cttp_ip ip, struct sockaddr_storage* ss, socklen_t* len) {
  *ss = (struct sockaddr_storage){};
  if (ip.family == 4) {
    struct sockaddr_in* a = (struct sockaddr_in*)ss;
    a->sin_family = AF_INET;
    a->sin_port = htons(ip.port);
    memcpy(&a->sin_addr, ip.bytes, 4);
    *len = (socklen_t)sizeof *a;
    return CTTP_OK;
  }
  if (ip.family == 6) {
    struct sockaddr_in6* a = (struct sockaddr_in6*)ss;
    a->sin6_family = AF_INET6;
    a->sin6_port = htons(ip.port);
    memcpy(&a->sin6_addr, ip.bytes, 16);
    *len = (socklen_t)sizeof *a;
    return CTTP_OK;
  }
  return CTTP_EINVAL;
}

bool cttp_net_init(void) {
  return true;
}

void cttp_net_fini(void) { }

int64_t cttp_net_now(void) {
  return (int64_t)time(nullptr);
}

int64_t cttp_net_ms(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
  return ((int64_t)ts.tv_sec * 1000) + (int64_t)(ts.tv_nsec / 1000000);
}

static cttp_result
listen_on(int fd, struct sockaddr_storage const* ss, socklen_t len, int backlog) {
  if (guard_sigpipe(fd) != CTTP_OK) return CTTP_EPROTO;
  if (bind(fd, (struct sockaddr const*)ss, len) != 0) return CTTP_EPROTO;
  if (listen(fd, backlog) != 0) return CTTP_EPROTO;
  return set_nonblocking(fd);
}

static cttp_result connect_to(int fd, struct sockaddr_storage const* ss, socklen_t len) {
  if (guard_sigpipe(fd) != CTTP_OK) return CTTP_EPROTO;
  if (set_nonblocking(fd) != CTTP_OK) return CTTP_EPROTO;
  if (connect(fd, (struct sockaddr const*)ss, len) == 0) return CTTP_OK;
  int err = errno;
  bool pending = err == EINPROGRESS || err == EALREADY || err == EINTR || err == EWOULDBLOCK;
  return pending ? CTTP_NEED_MORE : CTTP_EPROTO;
}

cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_storage ss;
  socklen_t len = 0;
  cttp_result r = listen_addr(addr.host, addr.port, &ss, &len);
  if (r != CTTP_OK) return r;

  int fd = socket(ss.ss_family, SOCK_STREAM, 0);
  if (fd < 0) return CTTP_EPROTO;

  int one = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof one);
  if (listen_on(fd, &ss, len, backlog) != CTTP_OK) {
    (void)close(fd);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)fd;
  return CTTP_OK;
}

cttp_result cttp_net_connect(cttp_socket* out, cttp_ip addr) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_storage ss;
  socklen_t len = 0;
  cttp_result r = dial_addr(addr, &ss, &len);
  if (r != CTTP_OK) return r;

  int fd = socket(ss.ss_family, SOCK_STREAM, 0);
  if (fd < 0) return CTTP_EPROTO;
  r = connect_to(fd, &ss, len);
  if (r == CTTP_EPROTO) {
    (void)close(fd);
    return r;
  }
  out->handle = (intptr_t)fd;
  return r;
}

cttp_result cttp_net_connected(cttp_socket sock) {
  if (sock.handle < 0) return CTTP_EINVAL;
  int err = 0;
  socklen_t len = (socklen_t)sizeof err;
  if (getsockopt((int)sock.handle, SOL_SOCKET, SO_ERROR, &err, &len) != 0) return CTTP_EPROTO;
  if (err == 0) return CTTP_OK;
  bool pending = err == EINPROGRESS || err == EALREADY || err == EINTR || err == EWOULDBLOCK;
  return pending ? CTTP_NEED_MORE : CTTP_EPROTO;
}

cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  int fd = accept((int)listener.handle, nullptr, nullptr);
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
  // NOLINTNEXTLINE(readability-redundant-parentheses): typeof takes a parenthesised expression
  struct msghdr msg = {.msg_iov = iov, .msg_iovlen = (typeof(msg.msg_iovlen))count};
  ssize_t n = sendmsg((int)sock.handle, &msg, CT_SEND_FLAGS);
  if (n >= 0) {
    *sent = (size_t)n;
    return CTTP_OK;
  }
  return from_errno();
}

void cttp_net_close(cttp_socket sock) {
  (void)cttp_net_unwrap(&sock);
  if (sock.handle < 0) return;
  (void)close((int)sock.handle);
}

int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms) {
  if (!fds || count == 0 || count > (size_t)CTTP_POLL_MAX) return -1;

  struct pollfd native[CTTP_POLL_MAX];
  for (size_t i = 0; i < count; i++) {
    native[i].fd = (int)fds[i].sock.handle;
    native[i].revents = 0;
    unsigned events = 0;
    if ((fds[i].events & (unsigned)CTTP_POLL_READ) != 0) events |= (unsigned)POLLIN;
    if ((fds[i].events & (unsigned)CTTP_POLL_WRITE) != 0) events |= (unsigned)POLLOUT;
    native[i].events = (short)events;
    fds[i].ready = 0;
  }

  int ready = poll(native, (nfds_t)count, timeout_ms);
  if (ready <= 0) return ready;

  for (size_t i = 0; i < count; i++) {
    unsigned const revents = (unsigned)native[i].revents;
    if (revents == 0) continue;
    if ((revents & (unsigned)POLLIN) != 0) fds[i].ready |= CTTP_POLL_READ;
    if ((revents & (unsigned)POLLOUT) != 0) fds[i].ready |= CTTP_POLL_WRITE;
    if ((revents & (unsigned)(POLLERR | POLLHUP | POLLNVAL)) != 0) {
      fds[i].ready |= CTTP_POLL_READ | CTTP_POLL_WRITE;
    }
  }
  return ready;
}

unsigned short cttp_net_port(cttp_socket sock) {
  struct sockaddr_storage ss;
  socklen_t len = (socklen_t)sizeof ss;
  if (getsockname((int)sock.handle, (struct sockaddr*)&ss, &len) != 0) return 0;
  if (ss.ss_family == AF_INET6) return ntohs(((struct sockaddr_in6 const*)&ss)->sin6_port);
  if (ss.ss_family == AF_INET) return ntohs(((struct sockaddr_in const*)&ss)->sin_port);
  return 0;
}
#else
typedef int cttp_net_posix_is_not_built_on_windows;
#endif
