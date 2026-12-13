#include <string.h>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
#else
  #include <arpa/inet.h>
  #include <sys/socket.h>
#endif

#include "cttp/net.h"

static cttp_transport const* transport;

cttp_result cttp_net_set_transport(cttp_transport const* t) {
  if (t && (t->abi_version == 0 || t->abi_version > CTTP_ABI_VERSION)) return CTTP_EINVAL;
  transport = t;
  return CTTP_OK;
}

cttp_transport const* cttp_net_transport(void) {
  return transport;
}

static int parse_family(int family, char const* text, unsigned char* bytes) {
#if defined(_WIN32)
  return InetPtonA(family, text, bytes) == 1;
#else
  return inet_pton(family, text, bytes) == 1;
#endif
}

cttp_result cttp_net_ip(cttp_str text, unsigned short port, cttp_ip* out) {
  if (!out || text.len == 0 || text.len >= 64) return CTTP_EINVAL;
  if (memchr(text.data, '\0', text.len) != CTTP_NULL) return CTTP_EINVAL;

  char buf[64];
  memcpy(buf, text.data, text.len);
  buf[text.len] = '\0';

  *out = (cttp_ip){.port = port};
  if (parse_family(AF_INET, buf, out->bytes)) {
    out->family = 4;
    return CTTP_OK;
  }
  if (parse_family(AF_INET6, buf, out->bytes)) {
    out->family = 6;
    return CTTP_OK;
  }
  *out = (cttp_ip){};
  return CTTP_EINVAL;
}

static bool is_connected(cttp_socket sock) {
  struct sockaddr_storage ss;
#if defined(_WIN32)
  int len = (int)sizeof ss;
  return getpeername((SOCKET)(uintptr_t)sock.handle, (struct sockaddr*)&ss, &len) == 0;
#else
  socklen_t len = (socklen_t)sizeof ss;
  return getpeername((int)sock.handle, (struct sockaddr*)&ss, &len) == 0;
#endif
}

cttp_result cttp_net_wrap(cttp_socket* sock, void* ctx, cttp_str peer) {
  if (!sock || sock->handle < 0 || sock->transport) return CTTP_EINVAL;
  cttp_transport const* t = transport;
  if (!t) return CTTP_EUNSUPPORTED;
  if (!is_connected(*sock)) return CTTP_EINVAL;

  void* conn = CTTP_NULL;
  cttp_result r = t->open(ctx, *sock, peer, &conn);
  if (r != CTTP_OK) return r;
  sock->transport = conn;
  return CTTP_OK;
}

bool cttp_net_unwrap(cttp_socket* sock) {
  if (!sock || !sock->transport) return false;
  cttp_transport const* t = transport;
  if (t) t->close(sock->transport);
  sock->transport = CTTP_NULL;
  return true;
}

cttp_result cttp_net_handshake(cttp_socket sock, bool* want_write) {
  cttp_transport const* t = transport;
  if (!sock.transport || !t) return CTTP_OK;
  if (!want_write) return CTTP_EINVAL;
  return t->handshake(sock.transport, want_write);
}

cttp_str cttp_net_proto(cttp_socket sock) {
  cttp_transport const* t = transport;
  if (!sock.transport || !t) return CTTP_NIL;
  return t->proto(sock.transport);
}

cttp_str cttp_net_reason(cttp_socket sock) {
  cttp_transport const* t = transport;
  if (!sock.transport || !t || !t->reason) return CTTP_NIL;
  return t->reason(sock.transport);
}
