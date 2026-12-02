#include <limits.h>
#include <time.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "cttp/cttp_net.h"

/* Winsock takes mutable buffers and unsigned handles; these two helpers keep
   the const and sign conversions in one place instead of at every call. */
static SOCKET sock_of(struct cttp_socket s) {
  return (SOCKET)(uintptr_t)s.handle;
}

static char* mut(char const* p) {
  return (char*)(uintptr_t)p;
}

static int clamp_int(size_t n) {
  return n > (size_t)INT_MAX ? INT_MAX : (int)n;
}

static enum cttp_result from_wsa(void) {
  switch (WSAGetLastError()) {
    case WSAEWOULDBLOCK :
    case WSAEINTR       : return CTTP_NEED_MORE;
    case WSAECONNRESET  :
    case WSAECONNABORTED:
    case WSAENOTCONN    : return CTTP_EDONE;
    default             : return CTTP_EPROTO;
  }
}

static enum cttp_result set_nonblocking(SOCKET s) {
  u_long mode = 1u;
  /* FIONBIO expands to an unsigned long; ioctlsocket wants a long command. */
  return ioctlsocket(s, (long)FIONBIO, &mode) == 0 ? CTTP_OK : CTTP_EPROTO;
}

static enum cttp_result fill_addr(struct sockaddr_in* addr, char const* host, unsigned short port) {
  *addr = (struct sockaddr_in){};
  addr->sin_family = AF_INET;
  addr->sin_port = htons(port);
  addr->sin_addr.s_addr = htonl(INADDR_ANY);
  if (!host || host[0] == '\0') return CTTP_OK;
  if (InetPtonA(AF_INET, host, &addr->sin_addr) != 1) return CTTP_EINVAL;
  return CTTP_OK;
}

bool cttp_net_init(void) {
  WSADATA wsa;
  return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

void cttp_net_shutdown(void) {
  (void)WSACleanup();
}

int64_t cttp_net_unix_seconds(void) {
  return (int64_t)time(nullptr);
}

int64_t cttp_net_monotonic_ms(void) {
  static LARGE_INTEGER freq;
  LARGE_INTEGER now;
  if (freq.QuadPart == 0) (void)QueryPerformanceFrequency(&freq);
  (void)QueryPerformanceCounter(&now);
  return now.QuadPart * 1000 / freq.QuadPart;
}

enum cttp_result
cttp_net_listen(struct cttp_socket* out, char const* host, unsigned short port, int backlog) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_in addr;
  enum cttp_result r = fill_addr(&addr, host, port);
  if (r != CTTP_OK) return r;

  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return CTTP_EPROTO;

  BOOL one = 1;
  (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char const*)&one, (int)sizeof one);
  if (
    bind(s, (struct sockaddr const*)&addr, (int)sizeof addr) != 0
    || listen(s, backlog) != 0
    || set_nonblocking(s) != CTTP_OK
  ) {
    closesocket(s);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)(uintptr_t)s;
  return CTTP_OK;
}

enum cttp_result cttp_net_connect(struct cttp_socket* out, char const* host, unsigned short port) {
  if (!out || !host || host[0] == '\0') return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_in addr;
  enum cttp_result r = fill_addr(&addr, host, port);
  if (r != CTTP_OK) return r;

  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return CTTP_EPROTO;
  if (
    connect(s, (struct sockaddr const*)&addr, (int)sizeof addr) != 0
    || set_nonblocking(s) != CTTP_OK
  ) {
    closesocket(s);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)(uintptr_t)s;
  return CTTP_OK;
}

enum cttp_result cttp_net_accept(struct cttp_socket listener, struct cttp_socket* out) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  SOCKET s = accept(sock_of(listener), nullptr, nullptr);
  if (s == INVALID_SOCKET) return from_wsa();
  if (set_nonblocking(s) != CTTP_OK) {
    closesocket(s);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)(uintptr_t)s;
  return CTTP_OK;
}

enum cttp_result cttp_net_recv(struct cttp_socket sock, char* buf, size_t cap, size_t* got) {
  if (!buf || !got || cap == 0) return CTTP_EINVAL;
  *got = 0;
  struct cttp_net_tls const* tls = cttp_net_tls_ops();
  if (sock.tls && tls) return tls->recv(sock.tls, buf, cap, got);

  int n = recv(sock_of(sock), buf, clamp_int(cap), 0);
  if (n > 0) {
    *got = (size_t)n;
    return CTTP_OK;
  }
  if (n == 0) return CTTP_EDONE;
  return from_wsa();
}

enum cttp_result cttp_net_sendv(
  struct cttp_socket sock,
  struct cttp_slice const* parts,
  size_t count,
  size_t* sent
) {
  if (!parts || !sent || count == 0 || count > CTTP_NET_SLICES) return CTTP_EINVAL;
  *sent = 0;
  struct cttp_net_tls const* tls = cttp_net_tls_ops();
  if (sock.tls && tls) return tls->sendv(sock.tls, parts, count, sent);
  *sent = 0;

  WSABUF bufs[CTTP_NET_SLICES];
  for (size_t i = 0; i < count; i++) {
    bufs[i].buf = mut(parts[i].data);
    bufs[i].len = (ULONG)parts[i].len;
  }
  DWORD n = 0;
  if (WSASend(sock_of(sock), bufs, (DWORD)count, &n, 0, nullptr, nullptr) == 0) {
    *sent = (size_t)n;
    return CTTP_OK;
  }
  return from_wsa();
}

void cttp_net_close(struct cttp_socket sock) {
  if (sock.handle < 0) return;
  (void)closesocket(sock_of(sock));
}

int cttp_net_poll(struct cttp_poll_fd* fds, size_t count, int timeout_ms) {
  if (!fds || count == 0 || count > (size_t)CTTP_POLL_MAX) return -1;

  WSAPOLLFD native[CTTP_POLL_MAX];
  for (size_t i = 0; i < count; i++) {
    native[i].fd = sock_of(fds[i].sock);
    native[i].events = 0;
    native[i].revents = 0;
    if (fds[i].events & CTTP_POLL_READ) native[i].events |= POLLRDNORM;
    if (fds[i].events & CTTP_POLL_WRITE) native[i].events |= POLLWRNORM;
    fds[i].ready = 0;
  }

  int ready = WSAPoll(native, (ULONG)count, timeout_ms);
  if (ready <= 0) return ready;

  for (size_t i = 0; i < count; i++) {
    SHORT revents = native[i].revents;
    if (revents == 0) continue;
    if (revents & (POLLRDNORM | POLLIN)) fds[i].ready |= CTTP_POLL_READ;
    if (revents & (POLLWRNORM | POLLOUT)) fds[i].ready |= CTTP_POLL_WRITE;
    if (revents & (POLLERR | POLLHUP | POLLNVAL)) fds[i].ready |= CTTP_POLL_READ | CTTP_POLL_WRITE;
  }
  return ready;
}

unsigned short cttp_net_local_port(struct cttp_socket sock) {
  struct sockaddr_in addr;
  int len = (int)sizeof addr;
  if (getsockname(sock_of(sock), (struct sockaddr*)&addr, &len) != 0) return 0;
  return ntohs(addr.sin_port);
}
