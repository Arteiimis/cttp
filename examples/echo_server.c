/* Demo server: sockets live here, cttp only ever sees bytes. */
#include "cttp/cttp.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #define CT_FD(fd) ((SOCKET)(fd))
  #define CT_SOCKLEN(n) ((int)(n))
  #define CT_READ(fd, buf, n) ((int)recv((SOCKET)(fd), (buf), (int)(n), 0))
  #define CT_WRITE(fd, buf, n) ((int)send((SOCKET)(fd), (buf), (int)(n), 0))
  #define CT_CLOSE(fd) closesocket((SOCKET)(fd))
  #define CT_ACCEPT(fd) ((intptr_t)accept((SOCKET)(fd), nullptr, nullptr))
#else
  #include <arpa/inet.h>
  #include <netinet/in.h>
  #include <sys/socket.h>
  #include <unistd.h>
  #define CT_FD(fd) ((int)(fd))
  #define CT_SOCKLEN(n) ((socklen_t)(n))
  #define CT_READ(fd, buf, n) ((int)read((int)(fd), (buf), (n)))
  #define CT_WRITE(fd, buf, n) ((int)send((int)(fd), (buf), (n), 0))
  #define CT_CLOSE(fd) close((int)(fd))
  #define CT_ACCEPT(fd) ((intptr_t)accept((int)(fd), nullptr, nullptr))
#endif

#define CT_INVALID ((intptr_t)-1)

static intptr_t listen_on(unsigned short port) {
#if defined(_WIN32)
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return CT_INVALID;
#endif
  intptr_t fd = (intptr_t)socket(AF_INET, SOCK_STREAM, 0);
  if (fd == CT_INVALID) return CT_INVALID;

  int one = 1;
  setsockopt(CT_FD(fd), SOL_SOCKET, SO_REUSEADDR, (char const*)&one, CT_SOCKLEN(sizeof one));

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (bind(CT_FD(fd), (const struct sockaddr*)&addr, CT_SOCKLEN(sizeof addr)) != 0)
    return CT_INVALID;
  if (listen(CT_FD(fd), 16) != 0) return CT_INVALID;
  return fd;
}

static bool send_all(intptr_t fd, char const* data, size_t len) {
  while (len > 0) {
    int n = CT_WRITE(fd, data, len);
    if (n <= 0) return false;
    data += n;
    len -= (size_t)n;
  }
  return true;
}

static bool send_response(intptr_t fd, unsigned status, struct cttp_str body, bool keep_alive) {
  char out[512];
  struct cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  if (!cttp_write_response(&w, status, CTTP_SLIT("text/plain"), body, keep_alive)) return false;
  return send_all(fd, out, cttp_writer_len(&w));
}

static void send_status(intptr_t fd, unsigned status) {
  send_response(fd, status, cttp_status_reason(status), false);
}

static void send_continue(intptr_t fd) {
  char out[64];
  struct cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  if (cttp_write_status_line(&w, 100) && cttp_write_end_of_head(&w)) {
    send_all(fd, out, cttp_writer_len(&w));
  }
}

static bool read_more(intptr_t fd, char* buf, size_t* have, size_t cap) {
  if (*have == cap) return false;
  int n = CT_READ(fd, buf + *have, cap - *have);
  if (n <= 0) return false;
  *have += (size_t)n;
  return true;
}

static void serve(intptr_t fd) {
  /* head and body share one buffer so the views stay valid; no byte is ever moved */
  char in[CTTP_HEAD_BYTES_DEFAULT];
  size_t have = 0;

  for (;;) {
    size_t head_len = 0;
    enum cttp_result r = cttp_head_scan(in, have, &head_len);
    while (r == CTTP_NEED_MORE) {
      if (!read_more(fd, in, &have, sizeof in)) return;
      r = cttp_head_scan(in, have, &head_len);
    }
    if (r != CTTP_OK) {
      send_status(fd, r == CTTP_ELIMIT ? 431u : 400u);
      return;
    }

    struct cttp_header fields[32];
    struct cttp_request req;
    if (cttp_request_parse(in, head_len, &req, fields, 32) != CTTP_OK) {
      send_status(fd, 400);
      return;
    }

    if (req.expect_continue) send_continue(fd);

    struct cttp_body_decoder dec;
    cttp_body_decoder_init(&dec, &req.body);

    size_t pos = head_len;
    uint64_t body_bytes = 0;
    r = CTTP_OK;
    while (r != CTTP_EDONE) {
      struct cttp_str slice;
      size_t used = 0;
      r = cttp_body_next(&dec, in + pos, have - pos, &used, &slice);
      pos += used;
      if (r == CTTP_OK) {
        body_bytes += slice.len;
        continue;
      }
      if (r != CTTP_NEED_MORE) break;
      if (have == sizeof in) {
        send_status(fd, 413);
        return;
      }
      int got = CT_READ(fd, in + have, sizeof in - have);
      if (got <= 0) return;
      have += (size_t)got;
    }
    if (r != CTTP_EDONE) {
      send_status(fd, r == CTTP_ELIMIT ? 413u : 400u);
      return;
    }

    char info[192];
    int n = snprintf(
      info,
      sizeof info,
      "%.*s %.*s (%llu body bytes)\n",
      (int)req.method_token.len,
      req.method_token.data,
      (int)req.path.len,
      req.path.data,
      (unsigned long long)body_bytes
    );
    if (n < 0 || (size_t)n >= sizeof info) {
      send_status(fd, 414);
      return;
    }

    struct cttp_str body = {.data = info, .len = (size_t)n};
    if (!send_response(fd, 200, body, req.keep_alive)) return;

    memmove(in, in + pos, have - pos);
    have -= pos;
    if (!req.keep_alive) return;
  }
}

int main(int argc, char** argv) {
  unsigned short port = argc > 1 ? (unsigned short)atoi(argv[1]) : 8080;

  intptr_t listener = listen_on(port);
  if (listener == CT_INVALID) {
    fprintf(stderr, "cannot listen on 127.0.0.1:%u\n", (unsigned)port);
    return 1;
  }
  printf("cttp echo on http://127.0.0.1:%u/\n", (unsigned)port);
  fflush(stdout);

  for (;;) {
    intptr_t fd = CT_ACCEPT(listener);
    if (fd == CT_INVALID) continue;
    serve(fd);
    CT_CLOSE(fd);
  }
}
