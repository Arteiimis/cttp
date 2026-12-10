#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cttp/net.h"

#include "bench.h"
#include "harness.h"

static char REQUEST[] = "GET /items?page=1 HTTP/1.1\r\n"
                        "Host: bench.local\r\n"
                        "Accept: application/json\r\n"
                        "Connection: keep-alive\r\n"
                        "\r\n";

static size_t REQUEST_LEN;
static char PIPE[8192];
static size_t PIPE_LEN;
static bool g_built;

static void build(void) {
  if (g_built) { return; }
  REQUEST_LEN = sizeof REQUEST - 1;
  PIPE_LEN = 0;
  while (PIPE_LEN + REQUEST_LEN <= sizeof PIPE) {
    memcpy(PIPE + PIPE_LEN, REQUEST, REQUEST_LEN);
    PIPE_LEN += REQUEST_LEN;
  }
  g_built = true;
}

char const* bench_request(size_t* len) {
  build();
  if (len != 0) { *len = REQUEST_LEN; }
  return REQUEST;
}

static size_t response_size(cttp_res const* res) {
  if (res->body.kind == CTTP_BODY_LENGTH) { return res->head_len + (size_t)res->body.len; }
  if (res->body.kind == CTTP_BODY_NONE) { return res->head_len; }
  return 0;
}

static size_t count_responses(bench_link* l) {
  size_t off = 0;
  size_t n = 0;
  for (;;) {
    cttp_header fields[16];
    cttp_res res = {.fields = fields, .field_cap = 16};
    if (cttp_res_parse(&res, l->in + off, l->in_len - off) != CTTP_OK) { break; }
    size_t const total = response_size(&res);
    if (total == 0) {
      bench_fail("a response is neither length-delimited nor bodyless");
      break;
    }
    if (l->in_len - off < total) { break; }
    off += total;
    l->bytes += total;
    n++;
  }
  if (off > 0) {
    memmove(l->in, l->in + off, l->in_len - off);
    l->in_len -= off;
  }
  return n;
}

void bench_link_read(bench_link* l) {
  for (;;) {
    if (l->in_len == l->in_cap) { return; }
    size_t got = 0;
    cttp_result const r = cttp_net_recv(l->sock, l->in + l->in_len, l->in_cap - l->in_len, &got);
    if (r != CTTP_OK || got == 0) { return; }
    l->in_len += got;
    l->done += count_responses(l);
  }
}

void bench_link_fill(bench_link* l, size_t depth) {
  size_t request_len = 0;
  (void)bench_request(&request_len);
  for (;;) {
    size_t const outstanding = (l->sent_bytes / request_len) - l->done;
    if (outstanding >= depth) { return; }
    size_t want = depth - outstanding;
    if (want * request_len > PIPE_LEN) { want = PIPE_LEN / request_len; }
    size_t const offset = l->sent_bytes % request_len;
    cttp_str const part = {.data = PIPE + offset, .len = (want * request_len) - offset};
    size_t sent = 0;
    if (cttp_net_send(l->sock, &part, 1, &sent) != CTTP_OK || sent == 0) { return; }
    l->sent_bytes += sent;
    if (sent < part.len) { return; }
  }
}

size_t bench_link_open(cttp_ip ip, bench_link* links, size_t count, size_t cap) {
  size_t ok = 0;
  for (size_t i = 0; i < count; i++) {
    links[i].sock.handle = -1;
    links[i].in = malloc(cap);
    links[i].in_cap = cap;
    if (links[i].in == 0) { break; }
    cttp_result r = cttp_net_connect(&links[i].sock, ip);
    while (r == CTTP_NEED_MORE) {
      cttp_poll_fd fd = {.sock = links[i].sock, .events = CTTP_POLL_WRITE};
      if (cttp_net_poll(&fd, 1, 1000) <= 0) { break; }
      r = cttp_net_connected(links[i].sock);
    }
    if (r != CTTP_OK) { break; }
    ok++;
  }
  return ok;
}

void bench_link_close(bench_link* links, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (links[i].sock.handle >= 0) {
      cttp_net_close(links[i].sock);
      links[i].sock.handle = -1;
    }
    free(links[i].in);
    links[i].in = 0;
  }
}

static bool split_address(char const* text, char host[64], unsigned short* port) {
  char const* colon = strrchr(text, ':');
  if (colon == 0) { return false; }
  size_t const span = (size_t)(colon - text);
  if (span == 0 || span >= 64) { return false; }
  memcpy(host, text, span);
  host[span] = '\0';
  unsigned long const value = strtoul(colon + 1, 0, 10);
  if (value == 0 || value > 65535) { return false; }
  *port = (unsigned short)value;
  return true;
}

struct load {
  bench_link* links;
  size_t conns;
  size_t live;
};

static void load_close(struct load* ld) {
  bench_link_close(ld->links, ld->conns);
  free(ld->links);
  cttp_net_fini();
}

static bool load_open(struct load* ld, char const* addr, cttp_ip ip, size_t conns) {
  ld->conns = conns;
  ld->links = calloc(conns, sizeof *ld->links);
  if (ld->links == 0) {
    fprintf(stderr, "bench: out of memory\n");
    cttp_net_fini();
    return false;
  }
  for (size_t i = 0; i < conns; i++) { ld->links[i].sock.handle = -1; }
  ld->live = bench_link_open(ip, ld->links, conns, 65536);
  if (ld->live == 0) {
    fprintf(stderr, "bench: no connection to %s\n", addr);
    load_close(ld);
    return false;
  }
  return true;
}

static void load_turn(struct load const* ld, size_t depth) {
  for (size_t i = 0; i < ld->live; i++) {
    bench_link_read(&ld->links[i]);
    bench_link_fill(&ld->links[i], depth);
  }
}

static void load_totals(struct load const* ld, size_t* requests, size_t* bytes) {
  *requests = 0;
  *bytes = 0;
  for (size_t i = 0; i < ld->live; i++) {
    *requests += ld->links[i].done;
    *bytes += ld->links[i].bytes;
  }
}

static void load_idle(struct load const* ld) {
  cttp_poll_fd fds[CTTP_POLL_MAX];
  size_t const n = ld->live < CTTP_POLL_MAX ? ld->live : CTTP_POLL_MAX;
  for (size_t i = 0; i < n; i++) {
    fds[i] = (cttp_poll_fd){.sock = ld->links[i].sock, .events = CTTP_POLL_READ};
  }
  (void)cttp_net_poll(fds, n, 1);
}

static bool load_progress(struct load const* ld, size_t depth) {
  bool progress = false;
  for (size_t i = 0; i < ld->live; i++) {
    size_t const before = ld->links[i].done;
    bench_link_read(&ld->links[i]);
    bench_link_fill(&ld->links[i], depth);
    if (ld->links[i].done != before) { progress = true; }
  }
  return progress;
}

static double load_measure(struct load const* ld, size_t depth, double seconds) {
  double const start = bench_now_ns();
  double const deadline = start + (seconds * 1e9);
  for (;;) {
    if (bench_now_ns() >= deadline) { break; }
    if (!load_progress(ld, depth)) { load_idle(ld); }
  }
  return bench_now_ns() - start;
}

static void
load_report(struct load const* ld, double elapsed, size_t requests, size_t bytes, size_t depth) {
  double const per_sec = (double)requests * 1e9 / elapsed;
  double const per_request = requests > 0 ? (double)bytes / (double)requests : 0.0;
  printf(
    "%-14s %-36s %10.0f ops/s  %.2f us/req  %.0f MiB/s  (%zu conns x %zu)\n",
    "client",
    "connect",
    per_sec,
    per_sec > 0.0 ? 1e6 / per_sec : 0.0,
    per_sec * per_request / (1024.0 * 1024.0),
    ld->live,
    depth
  );
  printf("  %zu requests, %zu bytes\n", requests, bytes);
}

int bench_connect(char const* addr, size_t conns, size_t depth, double seconds) {
  if (!cttp_net_init()) {
    fprintf(stderr, "bench: the platform layer did not start\n");
    return 2;
  }
  char host[64];
  unsigned short port = 0;
  if (!split_address(addr, host, &port)) {
    fprintf(stderr, "bench: --connect wants host:port, not %s\n", addr);
    cttp_net_fini();
    return 2;
  }
  cttp_ip ip;
  cttp_str const name = {.data = host, .len = strlen(host)};
  if (cttp_net_ip(name, port, &ip) != CTTP_OK) {
    fprintf(stderr, "bench: %s is not an address this machine dials\n", host);
    cttp_net_fini();
    return 2;
  }

  struct load ld = {};
  if (!load_open(&ld, addr, ip, conns)) { return 2; }

  for (size_t i = 0; i < ld.live; i++) { bench_link_fill(&ld.links[i], depth); }
  for (int warm = 0; warm < 200; warm++) { load_turn(&ld, depth); }

  size_t base_requests = 0;
  size_t base_bytes = 0;
  load_totals(&ld, &base_requests, &base_bytes);

  double const elapsed = load_measure(&ld, depth, seconds);

  size_t requests = 0;
  size_t bytes = 0;
  load_totals(&ld, &requests, &bytes);
  requests = requests > base_requests ? requests - base_requests : 0;
  bytes = bytes > base_bytes ? bytes - base_bytes : 0;

  load_report(&ld, elapsed, requests, bytes, depth);
  load_close(&ld);
  return 0;
}
