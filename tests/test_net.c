#include "support.h"

#include <stdlib.h>
#include <string.h>

SUITE("net")

struct fake_conn {
  cttp_str peer;
  bool open;
};

static unsigned g_fake_closes;

static cttp_result fake_open(void* ctx, cttp_socket sock, cttp_str peer, void** out) {
  (void)ctx;
  if (sock.handle < 0) return CTTP_EINVAL;
  struct fake_conn* c = calloc(1, sizeof *c);
  if (!c) return CTTP_ENOSPC;
  c->peer = peer;
  c->open = true;
  *out = c;
  return CTTP_OK;
}

static cttp_result fake_handshake(void* conn, bool* want_write) {
  if (!conn || !want_write) return CTTP_EINVAL;
  *want_write = false;
  return CTTP_OK;
}

static cttp_str fake_proto(void* conn) {
  return conn ? CTTP_LIT("fake/1") : CTTP_NIL;
}

static cttp_result fake_recv(void* conn, char* buf, size_t cap, size_t* got) {
  (void)conn;
  (void)buf;
  (void)cap;
  *got = 0;
  return CTTP_NEED_MORE;
}

static cttp_result fake_send(void* conn, cttp_str const* parts, size_t count, size_t* sent) {
  (void)conn;
  (void)parts;
  (void)count;
  *sent = 0;
  return CTTP_NEED_MORE;
}

static void fake_close(void* conn) {
  struct fake_conn* c = conn;
  if (!c) return;
  c->open = false;
  g_fake_closes++;
  free(c);
}

static cttp_ip loopback(unsigned short port) {
  cttp_ip ip;
  (void)cttp_net_ip(CTTP_LIT("127.0.0.1"), port, &ip);
  return ip;
}

static bool settle(cttp_socket sock, cttp_result dial) {
  if (dial != CTTP_NEED_MORE) return dial == CTTP_OK;
  int64_t deadline = cttp_net_ms() + 5000;
  cttp_result r = CTTP_NEED_MORE;
  while (r == CTTP_NEED_MORE && cttp_net_ms() < deadline) {
    cttp_poll_fd fd = {.sock = sock, .events = CTTP_POLL_WRITE | CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 5) <= 0) continue;
    r = cttp_net_connected(sock);
  }
  return r == CTTP_OK;
}

static bool pair(cttp_socket* a, cttp_socket* b) {
  cttp_socket listener = {.handle = -1};
  if (cttp_net_listen(&listener, (cttp_addr){"127.0.0.1", 0}, 8) != CTTP_OK) return false;
  cttp_socket client = {.handle = -1};
  cttp_result dial = cttp_net_connect(&client, loopback(cttp_net_port(listener)));
  bool ok = settle(client, dial);
  cttp_poll_fd fd = {.sock = listener, .events = CTTP_POLL_READ};
  for (int i = 0; ok && i < 200 && cttp_net_poll(&fd, 1, 5) == 0; i++) { }
  cttp_socket server = {.handle = -1};
  ok = ok && cttp_net_accept(listener, &server) == CTTP_OK;
  cttp_net_close(listener);
  if (!ok) {
    cttp_net_close(client);
    return false;
  }
  *a = client;
  *b = server;
  return true;
}

static cttp_transport const FAKE = {
  .abi_version = CTTP_ABI_VERSION,
  .open = fake_open,
  .handshake = fake_handshake,
  .proto = fake_proto,
  .recv = fake_recv,
  .send = fake_send,
  .close = fake_close,
};

TEST(api, "net") {
  CHECK(cttp_net_init());
  cttp_net_close((cttp_socket){.handle = -1});

  cttp_ip v4;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), 80, &v4), CTTP_OK);
  CHECK(v4.family == 4);
  CHECK(v4.port == 80);
  CHECK(v4.bytes[0] == 127 && v4.bytes[3] == 1);

  cttp_ip v6;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("::1"), 443, &v6), CTTP_OK);
  CHECK(v6.family == 6);
  CHECK(v6.port == 443);
  CHECK(v6.bytes[15] == 1);

  cttp_ip none;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("example.com"), 80, &none), CTTP_EINVAL);
  CHECK_RESULT(cttp_net_ip(CTTP_LIT(""), 80, &none), CTTP_EINVAL);
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1\x00x"), 80, &none), CTTP_EINVAL);
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("127.0.0.1"), 80, CTTP_NULL), CTTP_EINVAL);
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("300.1.1.1"), 80, &none), CTTP_EINVAL);
  CHECK(none.family == 0);

  cttp_socket listener = {.handle = -1};
  CHECK_RESULT(cttp_net_listen(&listener, (cttp_addr){"nope", 0}, 8), CTTP_EINVAL);
  CHECK_RESULT(cttp_net_listen(&listener, (cttp_addr){"127.0.0.1", 0}, 8), CTTP_OK);
  if (listener.handle < 0) return;
  unsigned short port = cttp_net_port(listener);
  CHECK(port != 0);

  cttp_socket client = {.handle = -1};
  cttp_result link = cttp_net_connect(&client, loopback(port));
  CHECK(settle(client, link));
  if (client.handle < 0) {
    cttp_net_close(listener);
    return;
  }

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

  char idle[8];
  size_t got = 0;
  CHECK_RESULT(cttp_net_recv(client, idle, sizeof idle, &got), CTTP_NEED_MORE);
  CHECK(got == 0);

  cttp_socket dead = {.handle = -1};
  CHECK_RESULT(cttp_net_listen(&dead, (cttp_addr){"127.0.0.1", 0}, 1), CTTP_OK);
  unsigned short dead_port = cttp_net_port(dead);
  cttp_net_close(dead);

  cttp_socket refused = {.handle = -1};
  cttp_result dial = cttp_net_connect(&refused, loopback(dead_port));
  if (dial == CTTP_NEED_MORE) {
    cttp_poll_fd wait[1] = {{.sock = refused, .events = CTTP_POLL_WRITE | CTTP_POLL_READ}};
    int writable = cttp_net_poll(wait, 1, 5000);
    dial = writable > 0 ? cttp_net_connected(refused) : CTTP_NEED_MORE;
    cttp_net_close(refused);
  }
  CHECK(dial != CTTP_OK);
  CHECK(dial != CTTP_NEED_MORE);

  CHECK(cttp_net_connected((cttp_socket){.handle = -1}) == CTTP_EINVAL);
  CHECK(cttp_net_connect(CTTP_NULL, loopback(port)) == CTTP_EINVAL);
  cttp_ip no_family = loopback(port);
  no_family.family = 0;
  CHECK_RESULT(cttp_net_connect(&client, no_family), CTTP_EINVAL);

  CHECK(cttp_net_now() > 0);
  int64_t before = cttp_net_ms();
  CHECK(cttp_net_ms() >= before);

  cttp_net_close(server);
  cttp_net_close(client);
  cttp_net_close(listener);
  cttp_net_fini();
}

TEST(transport, "net") {
  CHECK(cttp_net_init());

  cttp_socket a = {.handle = -1};
  cttp_socket b = {.handle = -1};
  CHECK(pair(&a, &b));
  if (a.handle < 0 || b.handle < 0) return;

  cttp_transport const* saved = cttp_net_transport();
  CHECK_RESULT(cttp_net_set_transport(CTTP_NULL), CTTP_OK);
  CHECK_RESULT(cttp_net_wrap(&a, CTTP_NULL, CTTP_NIL), CTTP_EUNSUPPORTED);
  bool want = true;
  CHECK_RESULT(cttp_net_handshake(a, &want), CTTP_OK);
  CHECK(cttp_net_proto(a).len == 0);
  CHECK(!cttp_net_unwrap(&a));

  cttp_transport const zeroed = {0};
  CHECK_RESULT(cttp_net_set_transport(&zeroed), CTTP_EINVAL);
  CHECK(cttp_net_transport() == CTTP_NULL);
  CHECK_RESULT(cttp_net_set_transport(&FAKE), CTTP_OK);
  cttp_transport const future = {.abi_version = CTTP_ABI_VERSION + 1};
  CHECK_RESULT(cttp_net_set_transport(&future), CTTP_EINVAL);
  CHECK(cttp_net_transport() == &FAKE);
  g_fake_closes = 0;
  CHECK_RESULT(cttp_net_wrap(&a, CTTP_NULL, CTTP_LIT("peer.example")), CTTP_OK);
  CHECK(a.transport != CTTP_NULL);
  CHECK_RESULT(cttp_net_wrap(&a, CTTP_NULL, CTTP_NIL), CTTP_EINVAL);
  want = true;
  CHECK_RESULT(cttp_net_handshake(a, &want), CTTP_OK);
  CHECK(!want);
  CHECK_STR(cttp_net_proto(a), "fake/1");
  CHECK_RESULT(cttp_net_handshake(a, CTTP_NULL), CTTP_EINVAL);

  cttp_socket fresh = {.handle = -1};
  CHECK_RESULT(cttp_net_wrap(&fresh, CTTP_NULL, CTTP_NIL), CTTP_EINVAL);

  CHECK(cttp_net_unwrap(&a));
  CHECK(g_fake_closes == 1);
  CHECK(a.transport == CTTP_NULL);
  CHECK(!cttp_net_unwrap(&a));
  CHECK(g_fake_closes == 1);

  CHECK_RESULT(cttp_net_wrap(&a, CTTP_NULL, CTTP_LIT("peer.example")), CTTP_OK);
  cttp_net_close(a);
  CHECK(g_fake_closes == 2);

  CHECK_RESULT(cttp_net_set_transport(saved), CTTP_OK);
  cttp_net_close(b);
  cttp_net_fini();
}

TEST(ipv6, "net") {
  CHECK(cttp_net_init());

  cttp_socket listener = {.handle = -1};
  cttp_result r = cttp_net_listen(&listener, (cttp_addr){"::1", 0}, 8);
  if (r != CTTP_OK) {
    CHECK(r == CTTP_EPROTO);
    cttp_net_fini();
    return;
  }
  unsigned short port = cttp_net_port(listener);
  CHECK(port != 0);

  cttp_ip ip;
  CHECK_RESULT(cttp_net_ip(CTTP_LIT("::1"), port, &ip), CTTP_OK);
  cttp_socket client = {.handle = -1};
  cttp_result dial = cttp_net_connect(&client, ip);
  CHECK(settle(client, dial));
  if (client.handle < 0) {
    cttp_net_close(listener);
    cttp_net_fini();
    return;
  }

  cttp_poll_fd fds[1] = {{.sock = listener, .events = CTTP_POLL_READ}};
  int ready = 0;
  for (int i = 0; i < 200 && ready == 0; i++) ready = cttp_net_poll(fds, 1, 5);
  CHECK(ready == 1);

  cttp_socket server = {.handle = -1};
  CHECK_RESULT(cttp_net_accept(listener, &server), CTTP_OK);
  if (server.handle >= 0) {
    cttp_str part = {.data = "v6", .len = 2};
    size_t sent = 0;
    CHECK_RESULT(cttp_net_send(client, &part, 1, &sent), CTTP_OK);
    CHECK(sent == 2);

    char buf[8];
    size_t got = 0;
    cttp_result rr = CTTP_NEED_MORE;
    for (int i = 0; i < 200 && rr == CTTP_NEED_MORE; i++) {
      rr = cttp_net_recv(server, buf, sizeof buf, &got);
      if (rr != CTTP_NEED_MORE) break;
      cttp_poll_fd wait[1] = {{.sock = server, .events = CTTP_POLL_READ}};
      CHECK(cttp_net_poll(wait, 1, 5) >= 0);
    }
    CHECK_RESULT(rr, CTTP_OK);
    CHECK(got == 2 && memcmp(buf, "v6", 2) == 0);
  }

  cttp_net_close(server);
  cttp_net_close(client);
  cttp_net_close(listener);
  cttp_net_fini();
}
