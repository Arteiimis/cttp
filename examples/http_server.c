#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"

static volatile sig_atomic_t g_stop;

static void on_signal(int sig) {
  (void)sig;
  g_stop = 1;
}

static char const INDEX[] = "<!doctype html>\n"
                            "<meta charset=\"utf-8\">\n"
                            "<title>cttp</title>\n"
                            "<h1>cttp</h1>\n"
                            "<p>An HTTP/1.1 server on a zero-copy parser.</p>\n"
                            "<ul>\n"
                            "<li><a href=\"/big\">/big</a>: 8 KiB sent without a copy</li>\n"
                            "<li>POST /upload: counted as it arrives</li>\n"
                            "</ul>\n";

static char g_big[8192];

struct upload_state {
  size_t bytes;
};

static void fill_big(void) {
  for (size_t i = 0; i < sizeof g_big; i++) g_big[i] = (char)('a' + (int)(i % 26));
}

/* A response built in the connection buffer, for text formatted at runtime. */
static void send_text(struct cttp_conn* c, unsigned status, char const* text, size_t len) {
  struct cttp_writer* w = cttp_conn_writer(c);
  bool keep = cttp_conn_request(c)->keep_alive;
  if (
    !cttp_write_status_line(w, status)
    || !cttp_write_date(w, cttp_net_unix_seconds())
    || !cttp_write_connection(w, keep)
    || !cttp_write_field_lit(w, "Content-Type", CTTP_SLIT("text/plain"))
    || !cttp_write_content_length(w, len)
    || !cttp_write_end_of_head(w)
    || !cttp_write(w, text, len)
  ) {
    return;
  }
  (void)cttp_conn_send(c, keep);
}

static void on_open(void* user, struct cttp_conn* c) {
  (void)user;
  struct upload_state* st = calloc(1, sizeof *st);
  cttp_conn_set_user(c, st);
}

static void on_close(void* user, struct cttp_conn* c) {
  (void)user;
  free(cttp_conn_user(c));
}

static void on_request(void* user, struct cttp_conn* c) {
  (void)user;
  struct cttp_request const* req = cttp_conn_request(c);
  struct upload_state* st = cttp_conn_user(c);
  if (st) st->bytes = 0;

  if (req->method == CTTP_M_GET || req->method == CTTP_M_HEAD) {
    if (cttp_str_eq_cstr(req->path, "/")) {
      (void)cttp_conn_respond(
        c,
        200,
        CTTP_SLIT("text/html; charset=utf-8"),
        (struct cttp_str){.data = INDEX, .len = sizeof INDEX - 1}
      );
      return;
    }
    if (cttp_str_eq_cstr(req->path, "/big")) {
      (void)cttp_conn_respond(
        c,
        200,
        CTTP_SLIT("text/plain"),
        (struct cttp_str){.data = g_big, .len = sizeof g_big}
      );
      return;
    }
  }
  if (req->method == CTTP_M_POST && cttp_str_eq_cstr(req->path, "/upload")) {
    return; /* answered in on_end, once the body has arrived */
  }
  (void)cttp_conn_respond(c, 404, CTTP_SLIT("text/plain"), CTTP_SLIT("not found\n"));
}

static void on_body(void* user, struct cttp_conn* c, struct cttp_str chunk) {
  (void)user;
  struct upload_state* st = cttp_conn_user(c);
  if (st) st->bytes += chunk.len;
}

static void on_end(void* user, struct cttp_conn* c) {
  (void)user;
  struct upload_state* st = cttp_conn_user(c);
  char msg[64];
  int n = snprintf(msg, sizeof msg, "received %zu bytes\n", st ? st->bytes : 0);
  if (n < 0 || (size_t)n >= sizeof msg) {
    (void)cttp_conn_respond(c, 500, CTTP_STR_EMPTY, CTTP_STR_EMPTY);
    return;
  }
  send_text(c, 200, msg, (size_t)n);
}

int main(int argc, char** argv) {
  unsigned short port = 8080;
  if (argc > 1) port = (unsigned short)atoi(argv[1]);

  fill_big();
  (void)signal(SIGINT, on_signal);
  (void)signal(SIGTERM, on_signal);

  struct cttp_server_handler handler = {
    .on_open = on_open,
    .on_request = on_request,
    .on_body = on_body,
    .on_end = on_end,
    .on_close = on_close,
  };
  struct cttp_server_config cfg = {.host = "127.0.0.1", .port = port};
  struct cttp_server* srv = cttp_server_create(&cfg, &handler);
  if (!srv) {
    fprintf(stderr, "cttp: cannot listen on port %u\n", (unsigned)port);
    return 1;
  }
  printf("cttp: listening on http://127.0.0.1:%d/\n", (int)cttp_server_port(srv));
  (void)fflush(stdout);

  while (!g_stop) {
    if (!cttp_server_poll(srv, 200)) break;
  }
  cttp_server_destroy(srv);
  return 0;
}
