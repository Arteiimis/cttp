#ifndef CTTP_TESTS_SUPPORT_H
#define CTTP_TESTS_SUPPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../src/h2/h2_internal.h"
#include "cttp/h2.h"
#include "cttp/net.h"
#include "cttp/server.h"
#include "harness.h"

size_t sup_hex(char const* hex, char* out, size_t cap);

void sup_expect_hex(cttp_writer const* w, char const* hex);

void sup_rng_seed(uint32_t seed);
uint32_t sup_rng(void);

typedef struct sup_client sup_client;
typedef struct sup_reply sup_reply;

struct sup_client {
  cttp_socket sock;
  char buf[16384];
  size_t len;
};

struct sup_reply {
  unsigned status;
  bool has_date;
  bool has_cookie;
  bool has_xtest;
  bool keep_alive;
  size_t content_length;
  size_t body_len;
  char body[4096];
};

bool sup_connect(cttp_server* srv, struct sup_client* cl);

bool sup_dial(cttp_socket* sock, char const* host, unsigned short port);

cttp_str sup_file(char const* path);

cttp_str sup_file_env(char const* name, char const* fallback);

char const* sup_env(char const* name, char const* fallback);

bool sup_holds(char const* hay, size_t len, char const* needle);

size_t sup_write(cttp_server* srv, struct sup_client* cl, char const* data, size_t len);

bool sup_send(cttp_server* srv, struct sup_client* cl, char const* data, size_t len);

bool sup_next(cttp_server* srv, struct sup_client* cl, struct sup_reply* out, bool no_body);
bool sup_next_reply(cttp_server* srv, struct sup_client* cl, struct sup_reply* out);

void sup_close(struct sup_client* cl);

size_t sup_h2_frame(
  char* out,
  size_t cap,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
);

size_t sup_h2_block(
  char* out,
  size_t cap,
  char const* method,
  char const* path,
  char const* authority,
  char const* content_length
);

unsigned sup_h2_status(cttp_h2_hpack* hp, char const* block, size_t len);

size_t sup_data_bytes(char const* frames, size_t len);

#endif
