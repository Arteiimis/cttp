#include <stdio.h>
#include <string.h>

#include "cttp/client.h"
#include "cttp/net.h"

#if defined(CTTP_ABI_VERSION)
  #define COMPAT_WORD CTTP_ABI_VERSION
#else
  #define COMPAT_WORD 0
#endif

static int finished;
static int failures;

static void on_finish(void* user, cttp_call* c) {
  (void)user;
  (void)c;
  finished++;
}

static cttp_result resolve(
  void* ctx,
  cttp_str host,
  unsigned short port,
  cttp_ip* out,
  size_t cap,
  size_t* count
) {
  (void)ctx;
  (void)host;
  if (cap == 0) return CTTP_ELIMIT;
  if (cttp_net_ip(CTTP_LIT("127.0.0.1"), port, &out[0]) != CTTP_OK) return CTTP_EINVAL;
  *count = 1;
  return CTTP_OK;
}

static void check(int ok, char const* what) {
  if (ok) return;
  (void)fprintf(stderr, "compat: %s\n", what);
  failures++;
}

int main(void) {
  if (!cttp_net_init()) {
    (void)fprintf(stderr, "compat: the platform layer did not start\n");
    return 1;
  }
  cttp_socket peer = {.handle = -1};
  cttp_addr const addr = {.host = "127.0.0.1", .port = 0};
  check(cttp_net_listen(&peer, addr, 1) == CTTP_OK, "no listener");
  if (peer.handle < 0) return 1;

  cttp_client_config cfg = {0};
  cfg.handler = (cttp_client_handler){.on_finish = on_finish};
  cfg.resolve = (cttp_resolver){.lookup = resolve};
#if COMPAT_WORD > 0
  cfg.abi_version = COMPAT_WORD;
#endif

  cttp_client* cli = CTTP_NULL;
  cttp_result const opened = cttp_client_open(&cli, &cfg);
#if COMPAT_WORD == 0
  check(opened == CTTP_EINVAL, "a caller with no version word was not refused");
  check(cli == CTTP_NULL, "a refused caller received a client");
  check(finished == 0, "a call finished without a client");
  (void)printf("compat: the pinned tag declares no version word, so the refusal is the promise\n");
  cttp_net_close(peer);
  return failures == 0 ? 0 : 1;
#else
  check(opened == CTTP_OK, "the previous release's configuration did not open");
  if (opened != CTTP_OK) {
    cttp_net_close(peer);
    return 1;
  }

  char authority[32];
  (void)snprintf(authority, sizeof authority, "localhost:%u", (unsigned)cttp_net_port(peer));
  cttp_message msg = {0};
  msg.head.method = CTTP_M_GET;
  msg.head.target = CTTP_LIT("/");
  msg.head.authority = (cttp_str){authority, strlen(authority)};

  cttp_call* call = CTTP_NULL;
  check(cttp_client_send(cli, &msg, &call) == CTTP_OK, "the call was not queued");
  for (int i = 0; i < 200 && finished == 0; i++) {
    (void)cttp_client_poll(cli, 5);
  }
  if (call) (void)cttp_call_cancel(call);
  for (int i = 0; i < 200 && finished == 0; i++) {
    (void)cttp_client_poll(cli, 5);
  }
  check(finished == 1, "the call did not finish exactly once");

  cttp_client_close(cli);
  cttp_net_close(peer);
  (void)printf("compat: %d check(s) failed\n", failures);
  return failures == 0 ? 0 : 1;
#endif
}
