#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cttp/server.h"
#include "cttp/tls.h"

static volatile sig_atomic_t g_stop;

static void on_signal(int sig) {
  (void)sig;
  g_stop = 1;
}

static char const INDEX[] = "<!doctype html>\n"
                            "<meta charset=\"utf-8\">\n"
                            "<title>cttp</title>\n"
                            "<h1>cttp</h1>\n"
                            "<p>An HTTP/1.1 and HTTP/2 server on a zero-copy parser.</p>\n"
                            "<ul>\n"
                            "<li><a href=\"/big\">/big</a>: 8 KiB sent without a copy</li>\n"
                            "<li><a href=\"/stream\">/stream</a>: 1 MiB generated, streamed</li>\n"
                            "<li>POST /upload: counted as it arrives</li>\n"
                            "</ul>\n";

static char g_big[8192];

struct upload_state {
  size_t bytes;
};

static size_t g_stream_left;

static void fill_big(void) {
  for (size_t i = 0; i < sizeof g_big; i++) g_big[i] = (char)('a' + (int)(i % 26));
}

static cttp_result stream_read(void* ctx, char* dst, size_t cap, size_t* written) {
  (void)ctx;
  size_t n = g_stream_left < cap ? g_stream_left : cap;
  for (size_t i = 0; i < n; i++) dst[i] = (char)('a' + (int)(i % 26));
  g_stream_left -= n;
  *written = n;
  return n == 0 ? CTTP_EDONE : CTTP_OK;
}

static bool reply(cttp_stream* s, unsigned status, cttp_str type, cttp_str body) {
  cttp_message r = {
    .head = {.status = status, .content_type = type},
    .body = body,
  };
  return cttp_stream_reply(s, &r);
}

static void send_text(cttp_stream* s, unsigned status, char const* text, size_t len) {
  cttp_message r = {
    .head = {.status = status, .content_type = CTTP_LIT("text/plain")},
    .body = {text, len},
    .flags = CTTP_M_COPY,
  };
  (void)cttp_stream_reply(s, &r);
}

static void on_request(void* user, cttp_stream* s) {
  (void)user;
  cttp_req const* req = cttp_stream_req(s);

  bool get = req->method == CTTP_M_GET || req->method == CTTP_M_HEAD;
  if (get && cttp_eq(req->path, CTTP_LIT("/"))) {
    (void)reply(s, 200, CTTP_LIT("text/html; charset=utf-8"), (cttp_str){INDEX, sizeof INDEX - 1});
    return;
  }
  if (get && cttp_eq(req->path, CTTP_LIT("/big"))) {
    (void)reply(s, 200, CTTP_LIT("text/plain"), (cttp_str){g_big, sizeof g_big});
    return;
  }
  if (get && cttp_eq(req->path, CTTP_LIT("/stream"))) {
    g_stream_left = 1U << 20;
    cttp_message r = {
      .head = {.status = 200, .content_type = CTTP_LIT("text/plain"), .len = CTTP_LEN_NONE},
      .source = {.ctx = CTTP_NULL, .read = stream_read},
    };
    (void)cttp_stream_reply(s, &r);
    return;
  }
  if (req->method == CTTP_M_POST && cttp_eq(req->path, CTTP_LIT("/upload"))) {
    struct upload_state* st = cttp_stream_user(s);
    if (!st) {
      st = calloc(1, sizeof *st);
      cttp_stream_set_user(s, st);
    }
    if (st) st->bytes = 0;
    return;
  }
  (void)reply(s, 404, CTTP_LIT("text/plain"), CTTP_LIT("not found\n"));
}

static void on_body(void* user, cttp_stream* s, cttp_str span, bool last) {
  (void)user;
  struct upload_state* st = cttp_stream_user(s);
  if (st) st->bytes += span.len;
  if (!last) return;
  if (!cttp_eq(cttp_stream_req(s)->path, CTTP_LIT("/upload"))) return;

  char msg[64];
  int n = snprintf(msg, sizeof msg, "received %zu bytes\n", st ? st->bytes : 0);
  if (n < 0 || (size_t)n >= sizeof msg) {
    send_text(s, 500, "too many\n", 9);
    return;
  }
  send_text(s, 200, msg, (size_t)n);
}

static void on_finish(void* user, cttp_stream* s) {
  (void)user;
  free(cttp_stream_user(s));
  cttp_stream_set_user(s, CTTP_NULL);
}

static char* read_pem(char const* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return CTTP_NULL;
  (void)fseek(f, 0, SEEK_END);
  long size = ftell(f);
  (void)fseek(f, 0, SEEK_SET);
  if (size <= 0) {
    fclose(f);
    return CTTP_NULL;
  }
  char* data = malloc((size_t)size + 1);
  if (!data) {
    fclose(f);
    return CTTP_NULL;
  }
  size_t got = fread(data, 1, (size_t)size, f);
  fclose(f);
  data[got] = '\0';
  return data;
}

int main(int argc, char** argv) {
  unsigned short port = 8080;
  if (argc > 1) port = (unsigned short)strtol(argv[1], CTTP_NULL, 10);

  cttp_tls* tls = CTTP_NULL;
  if (argc > 3) {
    cttp_tls_attach();
    char* cert = read_pem(argv[2]);
    char* key = read_pem(argv[3]);
    cttp_tls_config tcfg = {
      .cert = {.data = cert, .len = cert ? strlen(cert) : 0},
      .key = {.data = key, .len = key ? strlen(key) : 0},
      .alpn = (cttp_str[]){CTTP_LIT("h2"), CTTP_LIT("http/1.1")},
      .alpn_count = 2,
    };
    if (tcfg.cert.len == 0 || tcfg.key.len == 0 || cttp_tls_open(&tls, &tcfg) != CTTP_OK) {
      fprintf(stderr, "cttp: cannot load %s and %s\n", argv[2], argv[3]);
      free(cert);
      free(key);
      return 1;
    }
  }

  fill_big();
  (void)signal(SIGINT, on_signal);
  (void)signal(SIGTERM, on_signal);

  cttp_server_config cfg = {
    .handler = {.on_request = on_request, .on_body = on_body, .on_finish = on_finish},
    .addr = {.host = "127.0.0.1", .port = port},
    .http2 = true,
    .tls = tls,
  };
  cttp_server* srv = CTTP_NULL;
  cttp_result opened = cttp_server_open(&srv, &cfg);
  if (opened != CTTP_OK) {
    fprintf(
      stderr,
      "cttp: cannot listen on port %u (%s)\n",
      (unsigned)port,
      cttp_result_name(opened).data
    );
    return 1;
  }
  printf("http_server: http://127.0.0.1:%u\n", (unsigned)cttp_server_port(srv));

  while (!g_stop) {
    if (!cttp_server_poll(srv, 200)) break;
  }
  cttp_server_close(srv);
  cttp_tls_close(tls);
  return 0;
}
