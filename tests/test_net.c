#include "support.h"

#include <string.h>

SUITE("net")

/* The platform layer's public API, called directly. The server tests prove it
   works behind a server; they do not prove each function keeps its own
   contract, and eight of these were never named in a test at all. */
TEST(api, "net") {
  CHECK(cttp_net_init());
  cttp_net_close((cttp_socket){.handle = -1}); /* a closed socket is a no-op */

  cttp_socket listener = {.handle = -1};
  CHECK_RESULT(cttp_net_listen(&listener, (cttp_addr){"127.0.0.1", 0}, 8), CTTP_OK);
  if (listener.handle < 0) return;
  unsigned short port = cttp_net_port(listener);
  CHECK(port != 0);

  cttp_socket client = {.handle = -1};
  CHECK_RESULT(cttp_net_connect(&client, (cttp_addr){"127.0.0.1", port}), CTTP_OK);
  if (client.handle < 0) {
    cttp_net_close(listener);
    return;
  }

  /* the listener becomes readable, then accept hands back the peer */
  cttp_poll_fd fds[1] = {{.sock = listener, .events = CTTP_POLL_READ}};
  int ready = 0;
  for (int i = 0; i < 200 && ready == 0; i++) ready = cttp_net_poll(fds, 1, 5);
  CHECK(ready == 1);
  CHECK((fds[0].ready & CTTP_POLL_READ) != 0);

  cttp_socket server = {.handle = -1};
  CHECK_RESULT(cttp_net_accept(listener, &server), CTTP_OK);
  if (server.handle >= 0) {
    char const* hello = "hello";
    size_t sent = 0;
    CHECK_RESULT(cttp_net_send(client, &(cttp_str){.data = hello, .len = 5}, 1, &sent), CTTP_OK);
    CHECK(sent == 5);

    /* more slices than a send accepts is refused before any I/O */
    cttp_str many[CTTP_NET_SLICES + 1];
    for (size_t i = 0; i <= (size_t)CTTP_NET_SLICES; i++) many[i] = CTTP_LIT("");
    size_t junk = 0;
    CHECK_RESULT(cttp_net_send(client, many, CTTP_NET_SLICES + 1, &junk), CTTP_EINVAL);

    char buf[16];
    size_t got = 0;
    cttp_result r = CTTP_NEED_MORE;
    for (int i = 0; i < 200 && r == CTTP_NEED_MORE; i++) {
      r = cttp_net_recv(server, buf, sizeof buf, &got);
      if (r != CTTP_NEED_MORE) break;
      cttp_poll_fd wait[1] = {{.sock = server, .events = CTTP_POLL_READ}};
      CHECK(cttp_net_poll(wait, 1, 5) >= 0);
    }
    CHECK_RESULT(r, CTTP_OK);
    CHECK(got == 5 && memcmp(buf, "hello", 5) == 0);

    /* and the accepted side answers the connector */
    cttp_str part = {.data = "world", .len = 5};
    sent = 0;
    CHECK_RESULT(cttp_net_send(server, &part, 1, &sent), CTTP_OK);
    CHECK(sent == 5);

    char reply[16];
    size_t back = 0;
    cttp_result rr = CTTP_NEED_MORE;
    for (int i = 0; i < 200 && rr == CTTP_NEED_MORE; i++) {
      rr = cttp_net_recv(client, reply, sizeof reply, &back);
      if (rr != CTTP_NEED_MORE) break;
      cttp_poll_fd wait[1] = {{.sock = client, .events = CTTP_POLL_READ}};
      CHECK(cttp_net_poll(wait, 1, 5) >= 0);
    }
    CHECK_RESULT(rr, CTTP_OK);
    CHECK(back == 5 && memcmp(reply, "world", 5) == 0);
  }

  /* nothing left to read means NEED_MORE, not an error */
  char idle[8];
  size_t got = 0;
  CHECK_RESULT(cttp_net_recv(client, idle, sizeof idle, &got), CTTP_NEED_MORE);
  CHECK(got == 0);

  /* the Date header needs a wall clock, deadlines need a monotonic one */
  CHECK(cttp_net_now() > 0);
  int64_t before = cttp_net_ms();
  CHECK(cttp_net_ms() >= before);

  cttp_net_close(server);
  cttp_net_close(client);
  cttp_net_close(listener);
  cttp_net_fini();
}
