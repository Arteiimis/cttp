/* Demo server: the platform layer owns the sockets, cttp only sees bytes. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cttp/cttp.h"
#include "cttp/cttp_net.h"

#define ECHO_STATUS_BAD_REQUEST 400u

static bool send_all(cttp_socket sock, cttp_str const* parts, size_t count) {
  size_t i = 0;
  size_t off = 0;
  for (;;) {
    while (i < count && off >= parts[i].len) {
      i++;
      off = 0;
    }
    if (i >= count) return true;

    cttp_str batch[2] = {{parts[i].data + off, parts[i].len - off}, {CTTP_NULL, 0}};
    size_t n = 1;
    if (i + 1 < count) {
      batch[1] = parts[i + 1];
      n = 2;
    }

    size_t sent = 0;
    cttp_result r = cttp_net_send(sock, batch, n, &sent);
    if (r == CTTP_OK) {
      /* account for what left, possibly across both slices */
      for (;;) {
        size_t remain = parts[i].len - off;
        if (sent < remain) {
          off += sent;
          break;
        }
        sent -= remain;
        i++;
        off = 0;
        if (i >= count) return true;
      }
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    cttp_poll_fd fd = {.sock = sock, .events = CTTP_POLL_WRITE};
    if (cttp_net_poll(&fd, 1, 5000) <= 0) return false;
  }
}

static bool read_more(cttp_socket sock, char* buf, size_t* have, size_t cap) {
  while (*have < cap) {
    size_t got = 0;
    cttp_result r = cttp_net_recv(sock, buf + *have, cap - *have, &got);
    if (r == CTTP_OK) {
      *have += got;
      return true;
    }
    if (r != CTTP_NEED_MORE) return false;
    cttp_poll_fd fd = {.sock = sock, .events = CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 5000) <= 0) return false;
  }
  return false;
}

/* One reply head and one body, sent as two slices: the body never moves. */
static bool send_reply(cttp_socket sock, unsigned status, cttp_str body, bool keep_alive) {
  char head[512];
  cttp_writer w;
  cttp_writer_init(&w, head, sizeof head);
  cttp_head h = {
    .status = status,
    .content_type = CTTP_LIT("text/plain"),
    .len = body.len,
    .date = cttp_net_now(),
    .flags = keep_alive ? CTTP_H_KEEP_ALIVE : 0,
  };
  if (!cttp_head_put(&w, &h)) return false;
  cttp_str parts[2] = {{head, cttp_writer_len(&w)}, body};
  return send_all(sock, parts, body.len > 0 ? 2 : 1);
}

static void serve(cttp_socket sock) {
  /* head and body share one buffer so the views stay valid; no byte is ever moved */
  char in[CTTP_HEAD_BYTES_DEFAULT];
  size_t have = 0;

  for (;;) {
    cttp_req req;
    cttp_header fields[32];
    req.fields = fields;
    req.field_cap = 32;

    cttp_result r = cttp_req_parse(&req, in, have);
    while (r == CTTP_NEED_MORE && have < sizeof in) {
      if (!read_more(sock, in, &have, sizeof in)) return;
      r = cttp_req_parse(&req, in, have);
    }
    if (r != CTTP_OK) {
      (void)send_reply(sock, r == CTTP_ELIMIT ? 431u : ECHO_STATUS_BAD_REQUEST, CTTP_NIL, false);
      return;
    }

    if (req.flags & CTTP_F_CONTINUE) {
      static char const CONTINUE[] = "HTTP/1.1 100 Continue\r\n\r\n";
      cttp_str go = {CONTINUE, sizeof CONTINUE - 1};
      if (!send_all(sock, &go, 1)) return;
    }

    cttp_body_decoder dec;
    cttp_body_init(&dec, &req.body);

    size_t pos = req.head_len;
    uint64_t body_bytes = 0;
    r = CTTP_OK;
    while (r != CTTP_EDONE) {
      cttp_str span;
      size_t used = 0;
      r = cttp_body_next(&dec, in + pos, have - pos, &used, &span);
      pos += used;
      if (r == CTTP_OK) {
        body_bytes += span.len;
        continue;
      }
      if (r != CTTP_NEED_MORE) break;
      if (have == sizeof in) {
        (void)send_reply(sock, 413, CTTP_NIL, false);
        return;
      }
      if (!read_more(sock, in, &have, sizeof in)) return;
    }
    if (r != CTTP_EDONE) {
      (void)send_reply(sock, r == CTTP_ELIMIT ? 413u : ECHO_STATUS_BAD_REQUEST, CTTP_NIL, false);
      return;
    }

    char info[192];
    int n = snprintf(
      info,
      sizeof info,
      "%.*s %.*s (%llu body bytes)\n",
      (int)req.token.len,
      req.token.data,
      (int)req.path.len,
      req.path.data,
      (unsigned long long)body_bytes
    );
    if (n < 0 || (size_t)n >= sizeof info) {
      (void)send_reply(sock, 414, CTTP_NIL, false);
      return;
    }

    bool keep = (req.flags & CTTP_F_KEEP_ALIVE) != 0;
    if (!send_reply(sock, 200, (cttp_str){info, (size_t)n}, keep)) return;
    if (!keep) return;

    memmove(in, in + pos, have - pos);
    have -= pos;
  }
}

int main(int argc, char** argv) {
  unsigned short port = 8081;
  if (argc > 1) port = (unsigned short)atoi(argv[1]);

  if (!cttp_net_init()) {
    fprintf(stderr, "echo_server: cannot start the socket layer\n");
    return 1;
  }

  cttp_socket listener;
  cttp_addr addr = {.host = "127.0.0.1", .port = port};
  if (cttp_net_listen(&listener, addr, 16) != CTTP_OK) {
    fprintf(stderr, "echo_server: cannot listen on port %u\n", (unsigned)port);
    return 1;
  }
  printf("echo_server: http://127.0.0.1:%u\n", (unsigned)cttp_net_port(listener));

  for (;;) {
    cttp_poll_fd fd = {.sock = listener, .events = CTTP_POLL_READ};
    if (cttp_net_poll(&fd, 1, 1000) <= 0) continue;

    cttp_socket client;
    if (cttp_net_accept(listener, &client) != CTTP_OK) continue;
    serve(client);
    cttp_net_close(client);
  }
}
