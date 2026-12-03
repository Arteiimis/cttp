#include "cttp/cttp_net.h"

/* Installed by the TLS layer at creation time. Kept in one place so both
   platform files, and the server, read the same table. */
static cttp_transport const* transport;

void cttp_net_set_transport(cttp_transport const* ops) {
  transport = ops;
}

cttp_transport const* cttp_net_transport(void) {
  return transport;
}
