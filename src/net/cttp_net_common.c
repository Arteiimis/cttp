#include "cttp/cttp_net.h"

static cttp_transport const* transport;

void cttp_net_set_transport(cttp_transport const* ops) {
  transport = ops;
}

cttp_transport const* cttp_net_transport(void) {
  return transport;
}
