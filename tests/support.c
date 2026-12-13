#include "support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  SUP_FILE_ENTRIES = 8
};

static struct {
  char const* path;
  cttp_str text;
} sup_files[SUP_FILE_ENTRIES];

char const* sup_env(char const* name, char const* fallback) {
  char const* set = getenv(name);
  return set && set[0] != '\0' ? set : fallback;
}

cttp_str sup_file_env(char const* name, char const* fallback) {
  return sup_file(sup_env(name, fallback));
}

cttp_str sup_file(char const* path) {
  if (!path) return CTTP_NIL;
  for (size_t i = 0; i < SUP_FILE_ENTRIES; i++) {
    if (sup_files[i].path == CTTP_NULL) break;
    if (strcmp(sup_files[i].path, path) == 0) return sup_files[i].text;
  }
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
  cttp_str text = {.data = data, .len = got};
  for (size_t i = 0; i < SUP_FILE_ENTRIES; i++) {
    if (sup_files[i].path != CTTP_NULL) continue;
    sup_files[i].path = path;
    sup_files[i].text = text;
    break;
  }
  return text;
}

static int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

size_t sup_hex(char const* hex, char* out, size_t cap) {
  size_t n = 0;
  for (size_t i = 0; hex[i] != '\0' && hex[i + 1] != '\0'; i += 2) {
    int hi = hex_digit(hex[i]);
    int lo = hex_digit(hex[i + 1]);
    if (hi < 0 || lo < 0 || n == cap) return SIZE_MAX;
    out[n++] = (char)((hi << 4) | lo);
  }
  return n;
}

void sup_expect_hex(cttp_writer const* w, char const* hex) {
  char want[512];
  size_t want_len = sup_hex(hex, want, sizeof want);
  CHECK(want_len != SIZE_MAX);
  if (want_len == SIZE_MAX) return;
  CHECK_U64(cttp_writer_len(w), want_len);
  if (cttp_writer_len(w) == want_len) CHECK(memcmp(w->data, want, want_len) == 0);
}

static uint32_t g_seed = 0x12345678U;
static bool g_seeded;

void sup_rng_seed(uint32_t seed) {
  g_seed = seed;
  g_seeded = true;
}

uint32_t sup_rng(void) {
  if (!g_seeded) {
    g_seeded = true;
#if defined(_MSC_VER)
    char* copy = CTTP_NULL;
    size_t size = 0;
    if (_dupenv_s(&copy, &size, "CTTP_TEST_SEED") == 0 && copy != CTTP_NULL) {
      if (*copy != '\0') g_seed = (uint32_t)strtoul(copy, CTTP_NULL, 0);
      free(copy);
    }
#else
    // NOLINTNEXTLINE(concurrency-mt-unsafe): the seed is read once, before any thread exists
    char const* env = getenv("CTTP_TEST_SEED");
    if (env != CTTP_NULL && *env != '\0') g_seed = (uint32_t)strtoul(env, CTTP_NULL, 0);
#endif
  }
  uint32_t x = g_seed;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  g_seed = x;
  return x;
}

bool sup_connect(cttp_server* srv, struct sup_client* cl) {
  memset(cl, 0, sizeof *cl);
  cl->sock.handle = -1;
  return sup_dial(&cl->sock, "127.0.0.1", cttp_server_port(srv));
}

bool sup_dial(cttp_socket* sock, char const* host, unsigned short port) {
  cttp_ip ip;
  if (cttp_net_ip(cttp_s(host), port, &ip) != CTTP_OK) return false;
  cttp_result r = cttp_net_connect(sock, ip);
  int64_t deadline = cttp_net_ms() + 5000;
  while (r == CTTP_NEED_MORE && cttp_net_ms() < deadline) {
    cttp_poll_fd fd = {.sock = *sock, .events = CTTP_POLL_WRITE};
    int ready = cttp_net_poll(&fd, 1, 5);
    if (ready < 0) return false;
    if (ready > 0) r = cttp_net_connected(*sock);
  }
  return r == CTTP_OK;
}

size_t sup_write(cttp_server* srv, struct sup_client* cl, char const* data, size_t len) {
  int64_t deadline = cttp_net_ms() + 5000;
  size_t sent = 0;
  while (sent < len) {
    cttp_str part = {.data = data + sent, .len = len - sent};
    size_t n = 0;
    cttp_result r = cttp_net_send(cl->sock, &part, 1, &n);
    if (r == CTTP_OK) {
      sent += n;
      continue;
    }
    if (r != CTTP_NEED_MORE) break;
    if (cttp_net_ms() > deadline) break;
    (void)cttp_server_poll(srv, 5);
  }
  return sent;
}

bool sup_send(cttp_server* srv, struct sup_client* cl, char const* data, size_t len) {
  return sup_write(srv, cl, data, len) == len;
}

bool sup_next(cttp_server* srv, struct sup_client* cl, struct sup_reply* out, bool no_body) {
  int64_t deadline = cttp_net_ms() + 5000;
  char body[4096];
  for (;;) {
    if (cl->len > 0) {
      cttp_header fields[32];
      cttp_res res = {.fields = fields, .field_cap = 32};
      if (cttp_res_parse(&res, cl->buf, cl->len) == CTTP_OK) {
        bool framed = cttp_status_body(res.status) && !no_body;
        size_t end = 0;
        size_t body_len = 0;
        bool complete = false;

        if (!framed) {
          end = res.head_len;
          complete = true;
        } else if (res.body.kind == CTTP_BODY_LENGTH) {
          body_len = (size_t)res.body.len;
          if (cl->len >= res.head_len + body_len) {
            size_t take = body_len < sizeof body ? body_len : sizeof body;
            memcpy(body, cl->buf + res.head_len, take);
            end = res.head_len + body_len;
            complete = true;
          }
        } else if (res.body.kind == CTTP_BODY_CHUNKED) {
          cttp_body_decoder dec;
          cttp_body_init(&dec, &res.body);
          size_t at = res.head_len;
          for (;;) {
            cttp_str span;
            size_t used = 0;
            cttp_result r = cttp_body_next(&dec, cl->buf + at, cl->len - at, &used, &span);
            at += used;
            if (r == CTTP_OK) {
              size_t room = sizeof body - (body_len < sizeof body ? body_len : sizeof body);
              size_t take = span.len < room ? span.len : room;
              if (take > 0) memcpy(body + body_len, span.data, take);
              body_len += span.len;
              continue;
            }
            if (r == CTTP_EDONE) {
              end = at;
              complete = true;
            }
            break;
          }
        }

        if (complete) {
          out->status = res.status;
          out->keep_alive = (res.flags & CTTP_F_KEEP_ALIVE) != 0;
          out->content_length = 0;
          out->has_date = false;
          out->has_cookie = false;
          out->has_xtest = false;
          size_t cursor = 0;
          cttp_str value;
          out->has_date =
            cttp_field_next(fields, res.field_count, CTTP_LIT("date"), &cursor, &value);
          bool const has_length =
            cttp_field_next(fields, res.field_count, CTTP_LIT("content-length"), &cursor, &value);
          if (has_length) {
            uint64_t n = 0;
            if (cttp_u64(value, &n) == CTTP_OK) out->content_length = (size_t)n;
          }
          cursor = 0;
          out->has_cookie =
            cttp_field_next(fields, res.field_count, CTTP_LIT("set-cookie"), &cursor, &value);
          cursor = 0;
          out->has_xtest =
            cttp_field_next(fields, res.field_count, CTTP_LIT("x-test"), &cursor, &value);

          out->body_len = body_len < sizeof out->body ? body_len : sizeof out->body;
          if (out->body_len > 0) memcpy(out->body, body, out->body_len);

          size_t left = cl->len - end;
          if (left > 0) memmove(cl->buf, cl->buf + end, left);
          cl->len = left;
          return true;
        }
      }
    }
    if (cttp_net_ms() > deadline) return false;
    size_t got = 0;
    cttp_result r = cttp_net_recv(cl->sock, cl->buf + cl->len, sizeof cl->buf - cl->len, &got);
    if (r == CTTP_OK) {
      cl->len += got;
      continue;
    }
    if (r != CTTP_NEED_MORE) return false;
    if (!cttp_server_poll(srv, 5)) return false;
  }
}

bool sup_next_reply(cttp_server* srv, struct sup_client* cl, struct sup_reply* out) {
  return sup_next(srv, cl, out, false);
}

void sup_close(struct sup_client* cl) {
  if (cl->sock.handle >= 0) cttp_net_close(cl->sock);
  cl->sock.handle = -1;
}

size_t sup_h2_frame(
  char* out,
  size_t cap,
  unsigned char type,
  unsigned char flags,
  uint32_t stream_id,
  char const* payload,
  size_t len
) {
  cttp_writer w;
  cttp_writer_init(&w, out, cap);
  cttp_h2_frame f = {.type = type, .flags = flags, .stream_id = stream_id};
  if (!cttp_h2_frame_reserve(&w, &f)) return 0;
  if (len > 0 && !cttp_put(&w, payload, len)) return 0;
  if (!cttp_h2_frame_commit(&w, &f)) return 0;
  return cttp_writer_len(&w);
}

size_t sup_h2_block(
  char* out,
  size_t cap,
  char const* method,
  char const* path,
  char const* authority,
  char const* content_length
) {
  cttp_writer w;
  cttp_writer_init(&w, out, cap);
  if (!h2_encode_field(&w, CTTP_LIT(":method"), (cttp_str){method, strlen(method)})) return 0;
  if (!h2_encode_field(&w, CTTP_LIT(":scheme"), CTTP_LIT("http"))) return 0;
  if (!h2_encode_field(&w, CTTP_LIT(":path"), (cttp_str){path, strlen(path)})) return 0;
  if (authority != CTTP_NULL) {
    cttp_str const field = {authority, strlen(authority)};
    if (!h2_encode_field(&w, CTTP_LIT(":authority"), field)) return 0;
  }
  if (content_length != CTTP_NULL) {
    cttp_str const field = {content_length, strlen(content_length)};
    if (!h2_encode_field(&w, CTTP_LIT("content-length"), field)) return 0;
  }
  return cttp_writer_len(&w);
}

unsigned sup_h2_status(cttp_h2_hpack* hp, char const* block, size_t len) {
  static char arena[4096];
  cttp_header fields[16];
  cttp_h2_hpack_ctx ctx = {
    .hp = hp,
    .block = {.data = block, .len = len},
    .fields = fields,
    .field_cap = 16,
    .arena = arena,
    .arena_cap = sizeof arena,
  };
  if (cttp_h2_hpack_get(&ctx) != CTTP_OK) return 0;
  for (size_t i = 0; i < ctx.field_count; i++) {
    if (!cttp_eq(fields[i].name, CTTP_LIT(":status"))) continue;
    uint64_t status = 0;
    if (cttp_u64(fields[i].value, &status) == CTTP_OK) return (unsigned)status;
  }
  return 0;
}

size_t sup_data_bytes(char const* frames, size_t len) {
  size_t at = 0;
  size_t sum = 0;
  while (at + CTTP_H2_FRAME_HEAD <= len) {
    cttp_h2_frame f;
    size_t used = 0;
    if (cttp_h2_frame_next(frames + at, len - at, 0xFFFFFFU, &f, &used) != CTTP_OK) break;
    if (f.type == CTTP_H2_DATA) sum += f.length;
    at += used;
  }
  return sum;
}

bool sup_holds(char const* hay, size_t len, char const* needle) {
  size_t const n = strlen(needle);
  if (n == 0) return true;
  for (size_t i = 0; i + n <= len; i++) {
    if (memcmp(hay + i, needle, n) == 0) return true;
  }
  return false;
}
