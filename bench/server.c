#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cttp/net.h"
#include "cttp/server.h"

#include "bench.h"
#include "harness.h"

BENCH_IMPL("cttp")

static char const BODY[] = "{\"ok\":true,\"items\":[],\"total\":0}";
static char BIG_BODY[64 * 1024];

static void on_request(void* user, cttp_stream* s) {
  (void)user;
  cttp_message r = {
    .head = {.status = 200, .content_type = CTTP_LIT("application/json")},
    .body = {.data = BODY, .len = sizeof BODY - 1},
  };
  (void)cttp_stream_reply(s, &r);
}

static void on_request_big(void* user, cttp_stream* s) {
  (void)user;
  cttp_message r = {
    .head = {.status = 200, .content_type = CTTP_LIT("application/octet-stream")},
    .body = {.data = BIG_BODY, .len = sizeof BIG_BODY},
  };
  (void)cttp_stream_reply(s, &r);
}

static cttp_server* open_server(unsigned short port, size_t max_conns, bool big) {
  cttp_server_config cfg = {
    .addr = {.host = "127.0.0.1", .port = port},
    .max_conns = max_conns,
    .idle_ms = 30000,
    .read_ms = 30000,
  };
  cfg.handler = (cttp_handler){.on_request = big ? on_request_big : on_request};
  cttp_server* srv = CTTP_NULL;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) { return CTTP_NULL; }
  return srv;
}

int bench_serve(unsigned short port, int seconds) {
  if (!cttp_net_init()) {
    fprintf(stderr, "bench: the platform layer did not start\n");
    return 2;
  }
  cttp_server* srv = open_server(port, 128, false);
  if (srv == 0) {
    fprintf(stderr, "bench: cannot listen on port %u\n", (unsigned)port);
    cttp_net_fini();
    return 2;
  }
  fflush(stdout);
  printf("port=%u\n", (unsigned)cttp_server_port(srv));
  fflush(stdout);
  if (seconds > 0) {
    int64_t const deadline = cttp_net_ms() + (int64_t)seconds * 1000;
    while (cttp_net_ms() < deadline) { (void)cttp_server_poll(srv, 50); }
  } else {
    for (;;) { (void)cttp_server_poll(srv, 50); }
  }
  cttp_server_close(srv);
  cttp_net_fini();
  return 0;
}

static void run_shape(size_t conns, size_t depth, bool big) {
  double const seconds = bench_seconds();
  cttp_server* srv = open_server(0, conns + 2, big);
  if (srv == 0) {
    bench_fail("cannot start the server");
    return;
  }
  bench_link* links = calloc(conns, sizeof *links);
  if (links == 0) {
    bench_fail("out of memory");
    cttp_server_close(srv);
    return;
  }
  for (size_t i = 0; i < conns; i++) { links[i].sock.handle = -1; }
  unsigned short const port = cttp_server_port(srv);
  cttp_ip ip;
  if (cttp_net_ip(CTTP_LIT("127.0.0.1"), port, &ip) != CTTP_OK) {
    bench_fail("the server port is not an address");
    free(links);
    cttp_server_close(srv);
    return;
  }
  size_t const cap = big ? 80 * 1024 : 32768;
  size_t const live = bench_link_open(ip, links, conns, cap);
  if (live == 0) {
    bench_fail("no connection to the server");
    bench_link_close(links, conns);
    free(links);
    cttp_server_close(srv);
    return;
  }

  for (size_t i = 0; i < live; i++) { bench_link_fill(&links[i], depth); }
  for (int warm = 0; warm < 200; warm++) {
    (void)cttp_server_poll(srv, 0);
    for (size_t i = 0; i < live; i++) {
      bench_link_read(&links[i]);
      bench_link_fill(&links[i], depth);
    }
  }

  size_t base_requests = 0;
  size_t base_bytes = 0;
  for (size_t i = 0; i < live; i++) {
    base_requests += links[i].done;
    base_bytes += links[i].bytes;
  }
  cttp_stats const before = cttp_server_stats(srv);

  double const start = bench_now_ns();
  double const deadline = start + seconds * 1e9;
  for (;;) {
    if (bench_now_ns() >= deadline) { break; }
    (void)cttp_server_poll(srv, 0);
    for (size_t i = 0; i < live; i++) {
      bench_link_read(&links[i]);
      bench_link_fill(&links[i], depth);
    }
  }
  double const elapsed = bench_now_ns() - start;
  cttp_stats const after = cttp_server_stats(srv);

  size_t requests = 0;
  size_t bytes = 0;
  for (size_t i = 0; i < live; i++) {
    requests += links[i].done;
    bytes += links[i].bytes;
  }
  requests = requests > base_requests ? requests - base_requests : 0;
  bytes = bytes > base_bytes ? bytes - base_bytes : 0;

  unsigned long long const polls = after.polls - before.polls;
  unsigned long long const recvs = after.recvs - before.recvs;
  unsigned long long const sends = after.sends - before.sends;
  unsigned long long const replies = after.replies - before.replies;
  unsigned long long const copied = after.copied - before.copied;

  double const per_request = requests > 0 ? (double)requests : 1.0;
  double const batches = (double)((depth + 15) / 16);
  double const model =
    (1.0 + (double)live + (double)live * batches) / ((double)live * (double)depth);
  double const per_sec = (double)requests * 1e9 / elapsed;

  double const calls = (double)(polls + recvs + sends) / per_request;

  bench_unit("ops/s");
  bench_count(requests, bytes);
  if (big) {
    bench_extra("calls/req", calls);
    bench_extra("calls/req one send per batch", model);
  } else {
    bench_expect("calls/req", calls, model, model * 0.15);
  }
  bench_extra("replies/req", (double)replies / per_request);
  bench_expect("copied/req", (double)copied / per_request, 0.0, 0.0);
  bench_extra("MiB/s", per_sec * (double)bytes / per_request / (1024.0 * 1024.0));

  bench_link_close(links, conns);
  free(links);
  cttp_server_close(srv);
}

BENCH_RATE("server 1 conn depth 1", "server,net") {
  run_shape(1, 1, false);
}

BENCH_RATE("server 1 conn depth 8", "server,net") {
  run_shape(1, 8, false);
}

BENCH_RATE("server 1 conn depth 32", "server,net") {
  run_shape(1, 32, false);
}

BENCH_RATE("server 4 conns depth 16", "server,net") {
  run_shape(4, 16, false);
}

BENCH_RATE("server 16 conns depth 8", "server,net") {
  run_shape(16, 8, false);
}

BENCH_RATE("server 16 conns depth 32", "server,net") {
  run_shape(16, 32, false);
}

BENCH_RATE("server 64 KiB 1 conn depth 1", "server,net") {
  run_shape(1, 1, true);
}

BENCH_RATE("server 64 KiB 4 conns depth 2", "server,net") {
  run_shape(4, 2, true);
}

BENCH_RATE("server 64 KiB 4 conns depth 8", "server,net") {
  run_shape(4, 8, true);
}

void bench_server_init(void) {
  memset(BIG_BODY, 'z', sizeof BIG_BODY);
}
