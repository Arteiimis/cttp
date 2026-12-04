#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

/* End-to-end benchmarks: a load generator and the server share one thread, so
   these numbers track per-request cost, not the machine's ceiling. */

static double now_ns(void) {
  struct timespec ts;
  (void)timespec_get(&ts, TIME_UTC);
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static char const BODY[] = "{\"ok\":true,\"items\":[],\"total\":0}";
static char BIG_BODY[64 * 1024];
// Per-run body length, so a client never counts the previous run's shape.

static void on_request(void* user, cttp_stream* s) {
  (void)user;
  cttp_reply r = {
    .head = {.status = 200, .content_type = CTTP_LIT("application/json")},
    .body = {.data = BODY, .len = sizeof BODY - 1},
  };
  (void)cttp_stream_reply(s, &r);
}

static void on_request_big(void* user, cttp_stream* s) {
  (void)user;
  cttp_reply r = {
    .head = {.status = 200, .content_type = CTTP_LIT("application/octet-stream")},
    .body = {.data = BIG_BODY, .len = sizeof BIG_BODY},
  };
  (void)cttp_stream_reply(s, &r);
}

static char REQ[256];
static size_t REQ_LEN;
static char PIPE[8192];
static size_t PIPE_LEN;

static void build_request(void) {
  int w = snprintf(
    REQ,
    sizeof REQ,
    "GET /items?page=1 HTTP/1.1\r\nHost: bench.local\r\nAccept: application/json\r\n"
    "Connection: keep-alive\r\n\r\n"
  );
  REQ_LEN = w > 0 ? (size_t)w : 0;
  PIPE_LEN = 0;
  while (PIPE_LEN + REQ_LEN <= sizeof PIPE) {
    memcpy(PIPE + PIPE_LEN, REQ, REQ_LEN);
    PIPE_LEN += REQ_LEN;
  }
}

struct load {
  cttp_socket sock;
  char* in;
  size_t in_cap;
  size_t body_len;
  size_t in_len;
  size_t sent_bytes;
  size_t done;
};

static size_t count_responses(struct load* l) {
  size_t off = 0;
  size_t n = 0;
  for (;;) {
    cttp_header fields[16];
    cttp_res res;
    res.fields = fields;
    res.field_cap = 16;
    if (cttp_res_parse(&res, l->in + off, l->in_len - off) != CTTP_OK) break;
    size_t total = res.head_len + l->body_len;
    if (l->in_len - off < total) break;
    off += total;
    n++;
  }
  if (off > 0) {
    memmove(l->in, l->in + off, l->in_len - off);
    l->in_len -= off;
  }
  return n;
}

static void read_some(struct load* l) {
  for (;;) {
    if (l->in_len == l->in_cap) return;
    size_t got = 0;
    cttp_result r = cttp_net_recv(l->sock, l->in + l->in_len, l->in_cap - l->in_len, &got);
    if (r != CTTP_OK) return;
    l->in_len += got;
    l->done += count_responses(l);
  }
}

static void fill_window(struct load* l, size_t depth) {
  for (;;) {
    size_t outstanding = l->sent_bytes / REQ_LEN - l->done;
    if (outstanding >= depth) return;
    size_t want = depth - outstanding;
    if (want * REQ_LEN > PIPE_LEN) want = PIPE_LEN / REQ_LEN;
    size_t offset = l->sent_bytes % REQ_LEN;
    cttp_str part = {.data = PIPE + offset, .len = want * REQ_LEN - offset};
    size_t n = 0;
    if (cttp_net_send(l->sock, &part, 1, &n) != CTTP_OK) return;
    l->sent_bytes += n;
    if (n < part.len) return;
  }
}

static cttp_server* start_server(size_t max_conns, bool big) {
  cttp_server_config cfg = {
    .addr = {.host = "127.0.0.1", .port = 0},
    .max_conns = max_conns,
    .idle_ms = 30000,
    .read_ms = 30000,
  };
  cfg.handler = (cttp_handler){.on_request = big ? on_request_big : on_request};
  cttp_server* srv = CTTP_NULL;
  if (cttp_server_open(&srv, &cfg) != CTTP_OK) return CTTP_NULL;
  return srv;
}

static size_t open_loads(cttp_server* srv, struct load* loads, size_t nconns) {
  unsigned short port = cttp_server_port(srv);
  size_t ok = 0;
  for (size_t i = 0; i < nconns; i++) {
    loads[i].sock.handle = -1;
    if (cttp_net_connect(&loads[i].sock, (cttp_addr){"127.0.0.1", port}) != CTTP_OK) break;
    ok++;
  }
  return ok;
}

static void print_counters(cttp_stats const* before, cttp_stats const* after, size_t reqs) {
  unsigned long long polls = after->polls - before->polls;
  unsigned long long recvs = after->recvs - before->recvs;
  unsigned long long sends = after->sends - before->sends;
  unsigned long long replies = after->replies - before->replies;
  unsigned long long copied = after->copied - before->copied;
  double per = reqs > 0 ? (double)reqs : 1.0;
  printf(
    "  calls: poll %llu, recv %llu, send %llu -> %.3f per request; replies %.2f/req, "
    "copied %.0f/req\n",
    polls,
    recvs,
    sends,
    (double)(polls + recvs + sends) / per,
    (double)replies / per,
    (double)copied / per
  );
}

static void
run_throughput(char const* name, size_t nconns, size_t depth, double seconds, bool big) {
  cttp_server* srv = start_server(nconns + 2, big);
  if (!srv) {
    printf("%s: cannot start the server\n", name);
    return;
  }
  struct load* loads = calloc(nconns, sizeof *loads);
  if (!loads) {
    cttp_server_close(srv);
    return;
  }
  /* Room for a whole response, head included: a short buffer would break
     framing and look like a server stall. */
  size_t cap = big ? 72 * 1024 : 32768;
  size_t body_len = big ? sizeof BIG_BODY : sizeof BODY - 1;
  for (size_t i = 0; i < nconns; i++) {
    loads[i].sock.handle = -1;
    loads[i].in = malloc(cap);
    loads[i].in_cap = cap;
    loads[i].body_len = body_len;
    if (!loads[i].in) {
      for (size_t k = 0; k < nconns; k++) free(loads[k].in);
      free(loads);
      cttp_server_close(srv);
      return;
    }
  }
  size_t live = open_loads(srv, loads, nconns);

  for (size_t i = 0; i < live; i++) fill_window(&loads[i], depth);
  for (int warm = 0; warm < 200; warm++) {
    (void)cttp_server_poll(srv, 0);
    for (size_t i = 0; i < live; i++) {
      read_some(&loads[i]);
      fill_window(&loads[i], depth);
    }
  }

  size_t base = 0;
  for (size_t i = 0; i < live; i++) base += loads[i].done;
  cttp_stats before = cttp_server_stats(srv);

  double t0 = now_ns();
  double deadline = t0 + seconds * 1e9;
  double poll_ns = 0.0;
  double client_ns = 0.0;
  size_t iters = 0;
  for (;;) {
    double t = now_ns();
    if (t >= deadline) break;
    (void)cttp_server_poll(srv, 0);
    double t1 = now_ns();
    for (size_t i = 0; i < live; i++) {
      read_some(&loads[i]);
      fill_window(&loads[i], depth);
    }
    double t2 = now_ns();
    poll_ns += t1 - t;
    client_ns += t2 - t1;
    iters++;
  }
  double elapsed = now_ns() - t0;
  if (iters > 0) {
    printf(
      "  iter %.2f us: server %.2f us, client %.2f us\n",
      elapsed / (double)iters / 1000.0,
      poll_ns / (double)iters / 1000.0,
      client_ns / (double)iters / 1000.0
    );
  }

  size_t total = 0;
  for (size_t i = 0; i < live; i++) total += loads[i].done;
  total = total > base ? total - base : 0;

  double per_sec = (double)total * 1e9 / elapsed;
  printf(
    "%-34s %11.0f req/s %10.2f us/req (%zu conns x %zu)\n",
    name,
    per_sec,
    per_sec > 0.0 ? 1e6 / per_sec : 0.0,
    live,
    depth
  );
  cttp_stats after = cttp_server_stats(srv);
  print_counters(&before, &after, total);
  if (body_len >= 4096) {
    printf("  %.0f MiB/s of response body\n", per_sec * (double)body_len / (1024.0 * 1024.0));
  }

  for (size_t i = 0; i < nconns; i++) {
    if (live > i) cttp_net_close(loads[i].sock);
    free(loads[i].in);
  }
  free(loads);
  cttp_server_close(srv);
}

static int cmp_double(void const* a, void const* b) {
  double x = *(double const*)a;
  double y = *(double const*)b;
  return x < y ? -1 : (x > y ? 1 : 0);
}

static void run_latency(size_t samples) {
  cttp_server* srv = start_server(2, false);
  if (!srv) return;
  static char in[32768];
  struct load load;
  memset(&load, 0, sizeof load);
  load.sock.handle = -1;
  load.in = in;
  load.in_cap = sizeof in;
  load.body_len = sizeof BODY - 1;
  if (open_loads(srv, &load, 1) != 1) {
    cttp_server_close(srv);
    return;
  }

  double* times = malloc(samples * sizeof *times);
  if (!times) {
    cttp_net_close(load.sock);
    cttp_server_close(srv);
    return;
  }

  size_t target = load.done;
  for (size_t warm = 0; warm < 200; warm++) {
    target++;
    fill_window(&load, 1);
    while (load.done < target) {
      (void)cttp_server_poll(srv, 0);
      read_some(&load);
    }
  }

  size_t got = 0;
  for (size_t i = 0; i < samples; i++) {
    target++;
    double t0 = now_ns();
    fill_window(&load, 1);
    while (load.done < target) {
      (void)cttp_server_poll(srv, 0);
      read_some(&load);
    }
    times[got++] = now_ns() - t0;
  }

  qsort(times, got, sizeof *times, cmp_double);
  double sum = 0.0;
  for (size_t i = 0; i < got; i++) sum += times[i];
  if (got > 0) {
    printf(
      "%-20s p50 %6.2f us  p99 %6.2f us  max %6.2f us  mean %6.2f us  (%zu samples)\n",
      "round trip 1 conn",
      times[got / 2] / 1000.0,
      times[(got * 99) / 100] / 1000.0,
      times[got - 1] / 1000.0,
      sum / (double)got / 1000.0,
      got
    );
  }

  free(times);
  cttp_net_close(load.sock);
  cttp_server_close(srv);
}

int main(void) {
#ifdef NDEBUG
  printf("build: release\n");
#else
  printf("build: DEBUG, unoptimized: run `xmake f -m release` first\n");
#endif
  build_request();
  printf("request: %zu B, response: %zu B body\n", REQ_LEN, sizeof BODY - 1);

  memset(BIG_BODY, 'z', sizeof BIG_BODY);
  run_throughput("throughput 1 conn  depth 1", 1, 1, 1.0, false);
  run_throughput("throughput 1 conn  depth 8", 1, 8, 1.0, false);
  run_throughput("throughput 1 conn  depth 32", 1, 32, 1.0, false);
  run_throughput("throughput 4 conns depth 16", 4, 16, 1.0, false);
  run_throughput("throughput 16 conns depth 8", 16, 8, 1.0, false);
  run_throughput("throughput 16 conns depth 32", 16, 32, 1.0, false);
  run_throughput("64 KiB body 1 conn  depth 1", 1, 1, 2.0, true);
  run_throughput("64 KiB body 4 conns depth 2", 4, 2, 2.0, true);
  run_throughput("64 KiB body 4 conns depth 8", 4, 8, 2.0, true);
  run_latency(5000);
  return 0;
}
