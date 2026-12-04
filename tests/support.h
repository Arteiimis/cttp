#ifndef CTTP_TESTS_SUPPORT_H
#define CTTP_TESTS_SUPPORT_H

/* Helpers two or more test files need. Nothing here decides what a test should
   assert: the checks stay next to the behavior they describe. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../src/h2/cttp_h2_internal.h"
#include "cttp/cttp_h2.h"
#include "cttp/cttp_net.h"
#include "cttp/cttp_server.h"
#include "harness.h"

/* ------------------------------------------------------------------ bytes */

/* Hex text to bytes; SIZE_MAX when the text is not hex or does not fit. */
size_t sup_hex(char const* hex, char* out, size_t cap);

/* The writer holds exactly these bytes. */
void sup_expect_hex(cttp_writer const* w, char const* hex);

/* Deterministic xorshift. The seed starts at 0x12345678 and can be overridden
   once per process with CTTP_TEST_SEED; a test that wants a fixed stream calls
   sup_rng_seed() first. */
void sup_rng_seed(uint32_t seed);
uint32_t sup_rng(void);

/* ------------------------------------------------------------- h1 client */

/* One buffered client over a real socket. */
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

/* Bytes the peer accepted. Stops early, without failing, when the server closes
   the connection first: several tests send more than the server will read
   before it answers and hangs up. */
size_t sup_write(cttp_server* srv, struct sup_client* cl, char const* data, size_t len);

/* Strict: the whole buffer reached the socket. */
bool sup_send(cttp_server* srv, struct sup_client* cl, char const* data, size_t len);

/* Next complete h1 reply. `no_body` is for HEAD. */
bool sup_next(cttp_server* srv, struct sup_client* cl, struct sup_reply* out, bool no_body);
bool sup_next_reply(cttp_server* srv, struct sup_client* cl, struct sup_reply* out);

void sup_close(struct sup_client* cl);

/* ------------------------------------------------------------- h2 framing */

/* One reserved and committed frame. 0 when it does not fit. */
size_t sup_h2_frame(
  char* out,
  size_t cap,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
);

/* A request header block: :method, :scheme, :path and, when not null,
   :authority and content-length. */
size_t sup_h2_block(
  char* out,
  size_t cap,
  char const* method,
  char const* path,
  char const* authority,
  char const* content_length
);

/* The :status of a decoded header block, 0 when it has none. The decoder state
   is the caller's, because a connection keeps one table for its lifetime. */
unsigned sup_h2_status(cttp_h2_hpack* hp, char const* block, size_t len);

/* Payload bytes carried by DATA frames in a frame stream. */
size_t sup_data_bytes(char const* frames, size_t len);

#endif
