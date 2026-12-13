#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
  #define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
#else
  #include <netdb.h>
  #include <sys/socket.h>
#endif

#include "cttp/client.h"
#include "cttp/net.h"
#include "cttp/tls.h"

static cttp_str read_file(char const* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return CTTP_NIL;
  (void)fseek(f, 0, SEEK_END);
  long size = ftell(f);
  (void)fseek(f, 0, SEEK_SET);
  if (size <= 0) {
    fclose(f);
    return CTTP_NIL;
  }
  char* data = malloc((size_t)size + 1);
  if (!data) {
    fclose(f);
    return CTTP_NIL;
  }
  size_t got = fread(data, 1, (size_t)size, f);
  fclose(f);
  data[got] = '\0';
  return (cttp_str){.data = data, .len = got};
}

static cttp_result
resolve(void* ctx, cttp_str host, unsigned short port, cttp_ip* out, size_t cap, size_t* count) {
  (void)ctx;
  char name[256];
  char service[8];
  if (host.len == 0 || host.len >= sizeof name) return CTTP_EINVAL;
  memcpy(name, host.data, host.len);
  name[host.len] = '\0';
  (void)snprintf(service, sizeof service, "%u", (unsigned)port);

  struct addrinfo hints;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* found = CTTP_NULL;
  if (getaddrinfo(name, service, &hints, &found) != 0) return CTTP_EINVAL;

  size_t n = 0;
  for (struct addrinfo* it = found; it != CTTP_NULL && n < cap; it = it->ai_next) {
    if (it->ai_family == AF_INET) {
      struct sockaddr_in const* a = (struct sockaddr_in const*)it->ai_addr;
      out[n].port = port;
      out[n].family = 4;
      memcpy(out[n].bytes, &a->sin_addr, 4);
      n++;
    } else if (it->ai_family == AF_INET6) {
      struct sockaddr_in6 const* a = (struct sockaddr_in6 const*)it->ai_addr;
      out[n].port = port;
      out[n].family = 6;
      memcpy(out[n].bytes, &a->sin6_addr, 16);
      n++;
    }
  }
  freeaddrinfo(found);
  *count = n;
  return n > 0 ? CTTP_OK : CTTP_EINVAL;
}

struct fetch {
  unsigned status;
  size_t body_len;
  char location[256];
  size_t location_len;
  cttp_result result;
  bool done;
};

static void on_response(void* user, cttp_call* c) {
  (void)user;
  struct fetch* f = cttp_call_user(c);
  cttp_res const* res = cttp_call_res(c);
  if (!f || !res) return;
  f->status = res->status;
  cttp_str value;
  if (!cttp_field_find(res->fields, res->field_count, CTTP_LIT("location"), &value)) return;
  f->location_len = value.len < sizeof f->location ? value.len : sizeof f->location;
  memcpy(f->location, value.data, f->location_len);
}

static void on_body(void* user, cttp_call* c, cttp_str span, bool last) {
  (void)user;
  (void)last;
  struct fetch* f = cttp_call_user(c);
  if (f) f->body_len += span.len;
}

static void on_finish(void* user, cttp_call* c) {
  (void)user;
  struct fetch* f = cttp_call_user(c);
  if (!f) return;
  f->result = cttp_call_result(c);
  f->done = true;
}

struct upload {
  size_t left;
};

static cttp_result upload_read(void* ctx, char* dst, size_t cap, size_t* written) {
  struct upload* u = ctx;
  *written = 0;
  if (u->left == 0) return CTTP_EDONE;
  size_t n = u->left < cap ? u->left : cap;
  memset(dst, 'u', n);
  u->left -= n;
  *written = n;
  return CTTP_OK;
}

static bool run_call(cttp_client* cli, cttp_message const* msg, struct fetch* f) {
  cttp_call* call = CTTP_NULL;
  if (cttp_client_send(cli, msg, &call) != CTTP_OK) return false;
  cttp_call_set_user(call, f);
  for (int i = 0; i < 4000 && !f->done; i++) {
    if (!cttp_client_poll(cli, 50)) return false;
  }
  return f->done;
}

static bool parse_url(
  char const* url,
  bool* secure,
  char* host,
  size_t host_cap,
  unsigned short* port,
  char* path,
  size_t path_cap
) {
  char const* at = strstr(url, "://");
  if (!at) return false;
  size_t scheme = (size_t)(at - url);
  *secure = scheme == 5 && memcmp(url, "https", 5) == 0;
  bool plain = scheme == 4 && memcmp(url, "http", 4) == 0;
  if (!*secure && !plain) return false;

  at += 3;
  char const* slash = strchr(at, '/');
  size_t authority = slash ? (size_t)(slash - at) : strlen(at);
  char const* colon = memchr(at, ':', authority);
  size_t host_len = colon ? (size_t)(colon - at) : authority;
  if (host_len == 0 || host_len >= host_cap) return false;
  memcpy(host, at, host_len);
  host[host_len] = '\0';

  *port = *secure ? 443 : 80;
  if (colon) {
    unsigned value = 0;
    for (char const* p = colon + 1; p < at + authority; p++) {
      if (*p < '0' || *p > '9') return false;
      value = (value * 10U) + (unsigned)(*p - '0');
    }
    *port = (unsigned short)value;
  }

  char const* rest = slash ? slash : "/";
  size_t rest_len = strlen(rest);
  if (rest_len >= path_cap) return false;
  memcpy(path, rest, rest_len);
  path[rest_len] = '\0';
  return true;
}

struct options {
  char const* url;
  char const* ca_path;
  char const* proxy_text;
  bool insecure;
};

static bool read_options(struct options* o, int argc, char** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--ca") == 0 && i + 1 < argc) {
      o->ca_path = argv[++i];
    } else if (strcmp(argv[i], "--insecure") == 0) {
      o->insecure = true;
    } else if (strcmp(argv[i], "--proxy") == 0 && i + 1 < argc) {
      o->proxy_text = argv[++i];
    } else {
      o->url = argv[i];
    }
  }
  if (!o->url) {
    fprintf(stderr, "usage: http_client <url> [--ca <pem>] [--insecure] [--proxy <host:port>]\n");
    return false;
  }
  return true;
}

static bool open_tls(bool secure, bool insecure, char const* ca_path, cttp_tls** out) {
  *out = CTTP_NULL;
  if (!secure) return true;
  cttp_tls_attach();
  cttp_tls_config tcfg = {
    .abi_version = CTTP_ABI_VERSION,
    .role = CTTP_TLS_CLIENT,
    .insecure = insecure,
    .ca = ca_path ? read_file(ca_path) : CTTP_NIL,
    .alpn = (cttp_str[]){CTTP_LIT("http/1.1")},
    .alpn_count = 1,
  };
  if (cttp_tls_open(out, &tcfg) != CTTP_OK) {
    fprintf(stderr, "cttp: cannot build a TLS context\n");
    return false;
  }
  return true;
}

static bool open_client(cttp_tls* tls, cttp_ip proxy, cttp_client** out) {
  cttp_client_config cfg = {
    .abi_version = CTTP_ABI_VERSION,
    .handler = {.on_response = on_response, .on_body = on_body, .on_finish = on_finish},
    .resolve = {.ctx = CTTP_NULL, .lookup = resolve},
    .tls = tls,
    .proxy = proxy,
    .max_conns = 2,
  };
  if (cttp_client_open(out, &cfg) != CTTP_OK) {
    fprintf(stderr, "cttp: cannot start a client\n");
    return false;
  }
  return true;
}

static bool parse_proxy(char const* text, cttp_ip* proxy) {
  if (!text) return true;
  cttp_ip parsed;
  if (cttp_net_ip(cttp_s(text), 3128, &parsed) != CTTP_OK || parsed.port != 3128) {
    fprintf(stderr, "cttp: --proxy takes an address, for example 127.0.0.1:3128\n");
    return false;
  }
  *proxy = parsed;
  return true;
}

static cttp_message get_message(char const* target, size_t target_len, char const* authority) {
  cttp_message msg = {
    .head = {
      .method = CTTP_M_GET,
      .target = {.data = target, .len = target_len},
      .authority = {.data = authority, .len = strlen(authority)}
    },
  };
  return msg;
}

static bool fetch_first(
  cttp_client* cli,
  char const* url,
  char const* path,
  char const* authority,
  struct fetch* first
) {
  cttp_message get = get_message(path, strlen(path), authority);
  if (!run_call(cli, &get, first)) {
    fprintf(stderr, "cttp: %s did not answer\n", url);
    return false;
  }
  cttp_str how = cttp_result_name(first->result);
  printf(
    "GET %s -> %u, %zu body bytes, %.*s\n",
    url,
    first->status,
    first->body_len,
    (int)how.len,
    how.data
  );
  return true;
}

static void follow_redirect(cttp_client* cli, char const* authority, struct fetch const* first) {
  bool const moved_on = first->status / 100 == 3 && first->location_len > 0;
  if (!moved_on || first->location[0] != '/') return;
  char target[256];
  size_t const len =
    first->location_len < sizeof target - 1 ? first->location_len : sizeof target - 1;
  memcpy(target, first->location, len);
  target[len] = '\0';
  struct fetch moved = {};
  cttp_message follow = get_message(target, len, authority);
  if (run_call(cli, &follow, &moved)) {
    printf("GET %s -> %u, %zu body bytes\n", target, moved.status, moved.body_len);
  }
}

static void post_upload(cttp_client* cli, char const* authority) {
  struct upload up = {.left = (size_t)64U * 1024U};
  struct fetch sent = {};
  cttp_message put = {
    .head = {
      .method = CTTP_M_POST,
      .target = CTTP_LIT("/upload"),
      .authority = {.data = authority, .len = strlen(authority)},
      .content_type = CTTP_LIT("application/octet-stream")
    },
    .source = {.ctx = &up, .read = upload_read},
  };
  if (!run_call(cli, &put, &sent)) return;
  cttp_str state = cttp_result_name(sent.result);
  printf(
    "POST /upload -> %u, %zu body bytes, %.*s\n",
    sent.status,
    sent.body_len,
    (int)state.len,
    state.data
  );
}

int main(int argc, char** argv) {
  struct options o = {};
  if (!read_options(&o, argc, argv)) return 2;

  bool secure = false;
  char host[256];
  char path[1024];
  unsigned short port = 0;
  if (!parse_url(o.url, &secure, host, sizeof host, &port, path, sizeof path)) {
    fprintf(stderr, "cttp: %s is not an http or https URL\n", o.url);
    return 2;
  }

  cttp_ip proxy = {};
  if (!parse_proxy(o.proxy_text, &proxy)) return 2;

  cttp_tls* tls = CTTP_NULL;
  if (!open_tls(secure, o.insecure, o.ca_path, &tls)) return 1;

  cttp_client* cli = CTTP_NULL;
  if (!open_client(tls, proxy, &cli)) {
    cttp_tls_close(tls);
    return 1;
  }

  char authority[300];
  (void)snprintf(authority, sizeof authority, "%s:%u", host, (unsigned)port);
  struct fetch first = {};
  if (!fetch_first(cli, o.url, path, authority, &first)) {
    cttp_client_close(cli);
    cttp_tls_close(tls);
    return 1;
  }
  follow_redirect(cli, authority, &first);
  post_upload(cli, authority);

  printf("connections still open: %zu\n", cttp_client_conns(cli));
  cttp_client_close(cli);
  cttp_tls_close(tls);
  return first.result == CTTP_OK ? 0 : 1;
}
