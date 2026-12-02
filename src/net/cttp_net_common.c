#include "cttp/cttp_net.h"

/* Installed by the TLS layer at creation time. Kept in one place so both
   platform files, and the server, read the same table. */
static struct cttp_net_tls const* tls_ops;

void cttp_net_set_tls(struct cttp_net_tls const* ops) {
  tls_ops = ops;
}

struct cttp_net_tls const* cttp_net_tls_ops(void) {
  return tls_ops;
}
