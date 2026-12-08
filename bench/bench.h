#ifndef CTTP_BENCH_BENCH_H
#define CTTP_BENCH_BENCH_H

#include <stdbool.h>
#include <stddef.h>

#include "cttp/net.h"

typedef struct bench_link {
  cttp_socket sock;
  char* in;
  size_t in_cap;
  size_t in_len;
  size_t sent_bytes;
  size_t done;
  size_t bytes;
} bench_link;

char const* bench_request(size_t* len);
size_t bench_link_open(cttp_ip ip, bench_link* links, size_t count, size_t cap);
void bench_link_close(bench_link* links, size_t count);
void bench_link_fill(bench_link* link, size_t depth);
void bench_link_read(bench_link* link);

void bench_inputs_init(void);
char const* bench_request_line(size_t* len);
char const* bench_request_min(size_t* len);
char const* bench_request_8(size_t* len);
char const* bench_request_wide(size_t* len);
char const* bench_request_31(size_t* len);
char const* bench_response_8(size_t* len);
char const* bench_chunked(size_t* len, size_t* payload);
char const* bench_request_chunked(size_t* len, size_t* payload);
char const* bench_hpack_block(size_t* len, size_t* fields);
char const* bench_frames(size_t* len, size_t* count);

void bench_server_init(void);
int bench_serve(unsigned short port, int seconds);
int bench_connect(char const* addr, size_t conns, size_t depth, double seconds);

#endif
