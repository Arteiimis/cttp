#include <string.h>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
#else
  #include <arpa/inet.h>
#endif

#include "cttp/net.h"

static cttp_transport const* transport;

void cttp_net_set_transport(cttp_transport const* ops) {
  transport = ops;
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
