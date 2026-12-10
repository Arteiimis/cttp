#if defined(_WIN32)
  #include <limits.h>
  #include <string.h>
  #include <time.h>
  #include <winsock2.h>
  #include <ws2tcpip.h>

  #include "cttp/net.h"

static SOCKET sock_of(cttp_socket s) {
  return (SOCKET)(uintptr_t)s.handle;
}

static char* mut(char const* p) {
  return (char*)(uintptr_t)p;
}

static int clamp_int(size_t n) {
  return n > (size_t)INT_MAX ? INT_MAX : (int)n;
}

static cttp_result from_wsa(void) {
  switch (WSAGetLastError()) {
    case WSAEWOULDBLOCK :
    case WSAEINTR       : return CTTP_NEED_MORE;
    case WSAECONNRESET  :
    case WSAECONNABORTED:
    case WSAENOTCONN    : return CTTP_ECLOSED;
    default             : return CTTP_EPROTO;
  }
}

static cttp_result set_nonblocking(SOCKET s) {
  u_long mode = 1U;
  return ioctlsocket(s, (long)FIONBIO, &mode) == 0 ? CTTP_OK : CTTP_EPROTO;
}

static cttp_result
listen_addr(char const* host, unsigned short port, struct sockaddr_storage* ss, int* len) {
  *ss = (struct sockaddr_storage){};
  bool v6 = host != CTTP_NULL && strchr(host, ':') != CTTP_NULL;
  if (v6) {
    struct sockaddr_in6* a = (struct sockaddr_in6*)ss;
    a->sin6_family = AF_INET6;
    a->sin6_port = htons(port);
    if (InetPtonA(AF_INET6, host, &a->sin6_addr) != 1) return CTTP_EINVAL;
    *len = (int)sizeof *a;
    return CTTP_OK;
  }
  struct sockaddr_in* a = (struct sockaddr_in*)ss;
  a->sin_family = AF_INET;
  a->sin_port = htons(port);
  a->sin_addr.s_addr = htonl(INADDR_ANY);
  bool named = host != CTTP_NULL && host[0] != '\0';
  if (named && InetPtonA(AF_INET, host, &a->sin_addr) != 1) return CTTP_EINVAL;
  *len = (int)sizeof *a;
  return CTTP_OK;
}

static cttp_result dial_addr(cttp_ip ip, struct sockaddr_storage* ss, int* len) {
  *ss = (struct sockaddr_storage){};
  if (ip.family == 4) {
    struct sockaddr_in* a = (struct sockaddr_in*)ss;
    a->sin_family = AF_INET;
    a->sin_port = htons(ip.port);
    memcpy(&a->sin_addr, ip.bytes, 4);
    *len = (int)sizeof *a;
    return CTTP_OK;
  }
  if (ip.family == 6) {
    struct sockaddr_in6* a = (struct sockaddr_in6*)ss;
    a->sin6_family = AF_INET6;
    a->sin6_port = htons(ip.port);
    memcpy(&a->sin6_addr, ip.bytes, 16);
    *len = (int)sizeof *a;
    return CTTP_OK;
  }
  return CTTP_EINVAL;
}

bool cttp_net_init(void) {
  WSADATA wsa;
  return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
}

void cttp_net_fini(void) {
  (void)WSACleanup();
}

int64_t cttp_net_now(void) {
  return (int64_t)time(CTTP_NULL);
}

int64_t cttp_net_ms(void) {
  static LARGE_INTEGER freq;
  LARGE_INTEGER now;
  if (freq.QuadPart == 0) (void)QueryPerformanceFrequency(&freq);
  (void)QueryPerformanceCounter(&now);
  return now.QuadPart * 1000 / freq.QuadPart;
}

static cttp_result listen_on(SOCKET s, struct sockaddr_storage const* ss, int len, int backlog) {
  if (bind(s, (struct sockaddr const*)ss, len) != 0) return CTTP_EPROTO;
  if (listen(s, backlog) != 0) return CTTP_EPROTO;
  return set_nonblocking(s);
}

static cttp_result connect_to(SOCKET s, struct sockaddr_storage const* ss, int len) {
  if (set_nonblocking(s) != CTTP_OK) return CTTP_EPROTO;
  if (connect(s, (struct sockaddr const*)ss, len) == 0) return CTTP_OK;
  int err = WSAGetLastError();
  bool pending =
    err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY || err == WSAEINTR;
  return pending ? CTTP_NEED_MORE : CTTP_EPROTO;
}

cttp_result cttp_net_listen(cttp_socket* out, cttp_addr addr, int backlog) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_storage ss;
  int len = 0;
  cttp_result r = listen_addr(addr.host, addr.port, &ss, &len);
  if (r != CTTP_OK) return r;

  SOCKET s = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return CTTP_EPROTO;

  BOOL one = 1;
  (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char const*)&one, (int)sizeof one);
  if (listen_on(s, &ss, len, backlog) != CTTP_OK) {
    closesocket(s);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)(uintptr_t)s;
  return CTTP_OK;
}

cttp_result cttp_net_connect(cttp_socket* out, cttp_ip addr) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  struct sockaddr_storage ss;
  int len = 0;
  cttp_result r = dial_addr(addr, &ss, &len);
  if (r != CTTP_OK) return r;

  SOCKET s = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return CTTP_EPROTO;
  r = connect_to(s, &ss, len);
  if (r == CTTP_EPROTO) {
    closesocket(s);
    return r;
  }
  out->handle = (intptr_t)(uintptr_t)s;
  return r;
}

cttp_result cttp_net_connected(cttp_socket sock) {
  if (sock.handle < 0) return CTTP_EINVAL;
  int err = 0;
  int len = (int)sizeof err;
  if (getsockopt(sock_of(sock), SOL_SOCKET, SO_ERROR, (char*)&err, &len) != 0) return CTTP_EPROTO;
  if (err == 0) return CTTP_OK;
  bool pending =
    err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY || err == WSAEINTR;
  return pending ? CTTP_NEED_MORE : CTTP_EPROTO;
}

cttp_result cttp_net_accept(cttp_socket listener, cttp_socket* out) {
  if (!out) return CTTP_EINVAL;
  out->handle = -1;

  SOCKET s = accept(sock_of(listener), CTTP_NULL, CTTP_NULL);
  if (s == INVALID_SOCKET) return from_wsa();
  if (set_nonblocking(s) != CTTP_OK) {
    closesocket(s);
    return CTTP_EPROTO;
  }
  out->handle = (intptr_t)(uintptr_t)s;
  return CTTP_OK;
}

cttp_result cttp_net_recv(cttp_socket sock, char* buf, size_t cap, size_t* got) {
  if (!buf || !got || cap == 0) return CTTP_EINVAL;
  *got = 0;
  cttp_transport const* t = cttp_net_transport();
  if (sock.transport && t) return t->recv(sock.transport, buf, cap, got);

  int n = recv(sock_of(sock), buf, clamp_int(cap), 0);
  if (n > 0) {
    *got = (size_t)n;
    return CTTP_OK;
  }
  if (n == 0) return CTTP_ECLOSED;
  return from_wsa();
}

cttp_result cttp_net_send(cttp_socket sock, cttp_str const* parts, size_t count, size_t* sent) {
  if (!parts || !sent || count == 0 || count > CTTP_NET_SLICES) return CTTP_EINVAL;
  *sent = 0;
  cttp_transport const* t = cttp_net_transport();
  if (sock.transport && t) return t->send(sock.transport, parts, count, sent);
  *sent = 0;

  WSABUF bufs[CTTP_NET_SLICES];
  for (size_t i = 0; i < count; i++) {
    bufs[i].buf = mut(parts[i].data);
    bufs[i].len = (ULONG)parts[i].len;
  }
  DWORD n = 0;
  if (WSASend(sock_of(sock), bufs, (DWORD)count, &n, 0, CTTP_NULL, CTTP_NULL) == 0) {
    *sent = (size_t)n;
    return CTTP_OK;
  }
  return from_wsa();
}

void cttp_net_close(cttp_socket sock) {
  (void)cttp_net_unwrap(&sock);
  if (sock.handle < 0) return;
  (void)closesocket(sock_of(sock));
}

int cttp_net_poll(cttp_poll_fd* fds, size_t count, int timeout_ms) {
  if (!fds || count == 0 || count > (size_t)CTTP_POLL_MAX) return -1;

  WSAPOLLFD native[CTTP_POLL_MAX];
  for (size_t i = 0; i < count; i++) {
    unsigned events = 0;
    if (fds[i].events & (unsigned)CTTP_POLL_READ) events |= POLLRDNORM;
    if (fds[i].events & (unsigned)CTTP_POLL_WRITE) events |= POLLWRNORM;
    native[i].fd = sock_of(fds[i].sock);
    native[i].events = (SHORT)events;
    native[i].revents = 0;
    fds[i].ready = 0;
  }

  int ready = WSAPoll(native, (ULONG)count, timeout_ms);
  if (ready <= 0) return ready;

  for (size_t i = 0; i < count; i++) {
    unsigned const revents = (unsigned)native[i].revents;
    if (revents == 0) continue;
    if (revents & POLLIN) fds[i].ready |= (unsigned)CTTP_POLL_READ;
    if (revents & POLLOUT) fds[i].ready |= (unsigned)CTTP_POLL_WRITE;
    if (revents & (unsigned)(POLLERR | POLLHUP | POLLNVAL)) {
      fds[i].ready |= (unsigned)CTTP_POLL_READ | (unsigned)CTTP_POLL_WRITE;
    }
  }
  return ready;
}

unsigned short cttp_net_port(cttp_socket sock) {
  struct sockaddr_storage ss;
  int len = (int)sizeof ss;
  if (getsockname(sock_of(sock), (struct sockaddr*)&ss, &len) != 0) return 0;
  if (ss.ss_family == AF_INET6) return ntohs(((struct sockaddr_in6 const*)&ss)->sin6_port);
  if (ss.ss_family == AF_INET) return ntohs(((struct sockaddr_in const*)&ss)->sin_port);
  return 0;
}
#else
typedef int cttp_net_winsock_is_not_built_on_posix;
#endif
