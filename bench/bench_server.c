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
static size_t const BODY_LEN = sizeof BODY - 1;

static void on_request(void* user, struct cttp_conn* c) {
  (void)user;
  (void)cttp_conn_respond(
    c,
    200,
    CTTP_SLIT("application/json"),
    (struct cttp_str){.data = BODY, .len = BODY_LEN}
  );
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
  struct cttp_socket sock;
  char in[32768];
  size_t in_len;
  size_t sent_bytes;
  size_t done;
};

static size_t count_responses(struct load* l) {
  size_t off = 0;
  size_t n = 0;
  for (;;) {
    size_t head_len = 0;
    if (cttp_head_scan(l->in + off, l->in_len - off, &head_len) != CTTP_OK) break;
    size_t total = head_len + BODY_LEN;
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
    if (l->in_len == sizeof l->in) return;
    size_t got = 0;
    enum cttp_result r = cttp_net_recv(l->sock, l->in + l->in_len, sizeof l->in - l->in_len, &got);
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
    struct cttp_slice part = {.data = PIPE + offset, .len = want * REQ_LEN - offset};
    size_t n = 0;
    if (cttp_net_sendv(l->sock, &part, 1, &n) != CTTP_OK) return;
    l->sent_bytes += n;
    if (n < part.len) return;
  }
}

static struct cttp_server* start_server(size_t max_conns) {
  struct cttp_server_config cfg = {
    .host = "127.0.0.1",
    .port = 0,
    .max_conns = max_conns,
    .idle_timeout_ms = 30000,
    .read_timeout_ms = 30000,
  };
  struct cttp_server_handler handler = {.on_request = on_request};
  return cttp_server_create(&cfg, &handler);
}

static size_t open_loads(struct cttp_server* srv, struct load* loads, size_t nconns) {
  unsigned short port = cttp_server_port(srv);
  size_t ok = 0;
  for (size_t i = 0; i < nconns; i++) {
    loads[i].sock.handle = -1;
    if (cttp_net_connect(&loads[i].sock, "127.0.0.1", port) != CTTP_OK) break;
    ok++;
  }
  return ok;
}

static void run_throughput(char const* name, size_t nconns, size_t depth, double seconds) {
  struct cttp_server* srv = start_server(nconns + 2);
  if (!srv) {
    printf("%s: cannot start the server\n", name);
    return;
  }
  struct load* loads = calloc(nconns, sizeof *loads);
  if (!loads) {
    cttp_server_destroy(srv);
    return;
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

  for (size_t i = 0; i < live; i++) cttp_net_close(loads[i].sock);
  free(loads);
  cttp_server_destroy(srv);
}

static int cmp_double(void const* a, void const* b) {
  double x = *(double const*)a;
  double y = *(double const*)b;
  return x < y ? -1 : (x > y ? 1 : 0);
}

static void run_latency(size_t samples) {
  struct cttp_server* srv = start_server(2);
  if (!srv) return;
  struct load load;
  memset(&load, 0, sizeof load);
  load.sock.handle = -1;
  if (open_loads(srv, &load, 1) != 1) {
    cttp_server_destroy(srv);
    return;
  }

  double* times = malloc(samples * sizeof *times);
  if (!times) {
    cttp_net_close(load.sock);
    cttp_server_destroy(srv);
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
  cttp_server_destroy(srv);
}

int main(void) {
#ifdef NDEBUG
  printf("build: release\n");
#else
  printf("build: DEBUG, unoptimized: run `xmake f -m release` first\n");
#endif
  build_request();
  printf("request: %zu B, response: %zu B body\n", REQ_LEN, BODY_LEN);

  run_throughput("throughput 1 conn  depth 1", 1, 1, 1.0);
  run_throughput("throughput 1 conn  depth 32", 1, 32, 1.0);
  run_throughput("throughput 4 conns depth 16", 4, 16, 1.0);
  run_throughput("throughput 16 conns depth 8", 16, 8, 1.0);
  run_latency(5000);
  return 0;
}
