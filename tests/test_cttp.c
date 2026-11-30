#include "cttp/cttp.h"

#include <stdio.h>
#include <string.h>

static int g_checks;
static int g_failures;
static char const* g_case = "";

#define CHECK(cond)                                                          \
  do {                                                                       \
    g_checks++;                                                              \
    if (!(cond)) {                                                           \
      fprintf(stderr, "%s: %s:%d: %s\n", g_case, __FILE__, __LINE__, #cond); \
      g_failures++;                                                          \
    }                                                                        \
  } while (0)

#define CHECK_STR(actual, expected) CHECK(str_is((actual), (expected)))
#define CHECK_RESULT(actual, expected) CHECK((int)(actual) == (int)(expected))

static bool str_is(struct cttp_str s, char const* lit) {
  size_t n = strlen(lit);
  return s.len == n && (n == 0 || memcmp(s.data, lit, n) == 0);
}

static bool view_inside(struct cttp_str s, char const* base, size_t len) {
  if (s.len == 0) return true;
  uintptr_t b = (uintptr_t)base;
  uintptr_t p = (uintptr_t)s.data;
  return p >= b && p + s.len <= b + len;
}

static void test_views_alias_source(void) {
  g_case = "views_alias_source";
  char raw[] = "POST /p?q=1 HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\nX-A: b\r\n\r\nhello";
  size_t len = strlen(raw);

  struct cttp_header fields[8];
  struct cttp_request req;
  CHECK_RESULT(cttp_request_parse(raw, len, &req, fields, 8), CTTP_OK);

  CHECK(req.method_token.data == raw);
  CHECK(req.target.data == raw + strlen("POST "));
  CHECK(req.path.data == req.target.data);
  CHECK(fields[0].name.data == strstr(raw, "Host"));
  CHECK(fields[0].value.data == strstr(raw, "Host") + strlen("Host: "));

  CHECK(view_inside(req.method_token, raw, len));
  CHECK(view_inside(req.target, raw, len));
  CHECK(view_inside(req.path, raw, len));
  CHECK(view_inside(req.query, raw, len));
  for (size_t i = 0; i < req.header_count; i++) {
    CHECK(view_inside(fields[i].name, raw, len));
    CHECK(view_inside(fields[i].value, raw, len));
  }

  struct cttp_body_decoder dec;
  cttp_body_decoder_init(&dec, &req.body);
  struct cttp_str slice;
  size_t used = 0;
  CHECK_RESULT(
    cttp_body_next(&dec, raw + req.head_len, len - req.head_len, &used, &slice),
    CTTP_OK
  );
  CHECK(slice.data == raw + req.head_len);
  CHECK(view_inside(slice, raw, len));

  /* editing the source changes what the views read: they borrow, they were not copied */
  raw[0] = 'X';
  raw[req.head_len] = 'H';
  CHECK(req.method_token.data[0] == 'X');
  CHECK(slice.data[0] == 'H');
}

static void test_head_scan(void) {
  g_case = "head_scan";
  size_t n = 0;

  CHECK_RESULT(cttp_head_scan("", 0, &n), CTTP_NEED_MORE);
  CHECK_RESULT(cttp_head_scan("GET / HTTP/1.1\r\n", 16, &n), CTTP_NEED_MORE);

  char const* full = "GET / HTTP/1.1\r\nHost: a\r\n\r\nBODY";
  CHECK_RESULT(cttp_head_scan(full, strlen(full), &n), CTTP_OK);
  CHECK(n == strlen("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

  char big[CTTP_HEAD_BYTES_DEFAULT + 16];
  memset(big, 'a', sizeof big);
  CHECK_RESULT(cttp_head_scan(big, sizeof big, &n), CTTP_ELIMIT);
}

static void test_simple_request(void) {
  g_case = "simple_request";
  char const* raw = "GET /hello?x=1 HTTP/1.1\r\nHost: example.com\r\nUser-Agent: cttp\r\n\r\n";
  struct cttp_header fields[8];
  struct cttp_request req;

  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_GET);
  CHECK_STR(req.method_token, "GET");
  CHECK_STR(req.target, "/hello?x=1");
  CHECK_STR(req.path, "/hello");
  CHECK_STR(req.query, "x=1");
  CHECK(req.minor == 1);
  CHECK(req.header_count == 2);
  CHECK(req.body.kind == CTTP_BODY_NONE);
  CHECK(req.keep_alive);
  CHECK(!req.wants_upgrade);
  CHECK(!req.expect_continue);
  CHECK(req.head_len == strlen(raw));
  CHECK_STR(fields[0].name, "Host");
  CHECK_STR(fields[0].value, "example.com");
  CHECK_STR(cttp_header_get(fields, req.header_count, CTTP_SLIT("host")), "example.com");
  CHECK_STR(cttp_header_get(fields, req.header_count, CTTP_SLIT("USER-AGENT")), "cttp");
  CHECK(cttp_header_get(fields, req.header_count, CTTP_SLIT("missing")).len == 0);

  /* views alias the source buffer, nothing was copied */
  CHECK(req.target.data >= raw && req.target.data < raw + strlen(raw));
}

static void test_request_variants(void) {
  g_case = "request_variants";
  struct cttp_header fields[8];
  struct cttp_request req;
  char const* raw;

  raw = "GET http://example.com/a/b?q=1 HTTP/1.1\r\nHost: example.com\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK_STR(req.path, "/a/b");
  CHECK_STR(req.query, "q=1");

  raw = "OPTIONS * HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK_STR(req.path, "*");

  raw = "POST / HTTP/1.0\r\nHost: h\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.minor == 0);
  CHECK(!req.keep_alive);

  raw = "POST / HTTP/1.0\r\nHost: h\r\nConnection: keep-alive\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.keep_alive);

  raw = "POST / HTTP/1.1\r\nHost: h\r\nConnection: upgrade, close\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(!req.keep_alive);
  CHECK(req.wants_upgrade);

  raw = "PUT /x HTTP/1.1\r\nHost: h\r\nExpect: 100-continue\r\nContent-Length: 0\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.expect_continue);
  CHECK(req.body.kind == CTTP_BODY_LENGTH);
  CHECK(req.body.length == 0);

  raw = "CUSTOM /x HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_OTHER);
  CHECK_STR(req.method_token, "CUSTOM");
}

static void test_duplicate_headers(void) {
  g_case = "duplicate_headers";
  char const* raw = "GET / HTTP/1.1\r\nHost: h\r\nAccept: a\r\nAccept: b\r\n\r\n";
  struct cttp_header fields[8];
  struct cttp_request req;
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);

  size_t cursor = 0;
  struct cttp_str value;
  CHECK(cttp_header_next(fields, req.header_count, CTTP_SLIT("accept"), &cursor, &value));
  CHECK_STR(value, "a");
  CHECK(cttp_header_next(fields, req.header_count, CTTP_SLIT("accept"), &cursor, &value));
  CHECK_STR(value, "b");
  CHECK(!cttp_header_next(fields, req.header_count, CTTP_SLIT("accept"), &cursor, &value));
}

static size_t decode_all(
  struct cttp_body_decoder* dec,
  char const* body,
  size_t len,
  char* out,
  size_t out_cap,
  size_t* used
) {
  size_t pos = 0;
  *used = 0;
  size_t out_len = 0;

  for (size_t fed = 0; fed <= len; fed++) {
    for (;;) {
      struct cttp_str slice;
      size_t consumed = 0;
      enum cttp_result r = cttp_body_next(dec, body + pos, fed - pos, &consumed, &slice);
      pos += consumed;
      if (r == CTTP_OK) {
        if (out_len + slice.len > out_cap) return 1;
        memcpy(out + out_len, slice.data, slice.len);
        out_len += slice.len;
        continue;
      }
      if (r == CTTP_EDONE) {
        *used = pos;
        out[out_len < out_cap ? out_len : 0] = '\0';
        return 0;
      }
      if (r == CTTP_NEED_MORE) break;
      return 2;
    }
  }
  return 3;
}

static void test_body_length(void) {
  g_case = "body_length";
  char const* raw = "POST /e HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello";
  struct cttp_header fields[8];
  struct cttp_request req;
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.body.kind == CTTP_BODY_LENGTH);
  CHECK(req.body.length == 5);

  char const* body = raw + req.head_len;
  CHECK(strlen(body) == 5);

  struct cttp_body_decoder dec;
  cttp_body_decoder_init(&dec, &req.body);
  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, 5, out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "hello") == 0);
  CHECK(used == 5);
}

static void test_chunked(void) {
  g_case = "chunked";
  char const* raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "4;ext=1\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n";
  struct cttp_header fields[8];
  struct cttp_response res;
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 200);
  CHECK_STR(res.reason, "OK");
  CHECK(res.body.kind == CTTP_BODY_CHUNKED);
  CHECK(!res.body.has_other_coding);
  CHECK(res.keep_alive);

  char const* body = raw + res.head_len;
  struct cttp_body_decoder dec;
  cttp_body_decoder_init(&dec, &res.body);

  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, strlen(body), out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "Wikipedia") == 0);
  CHECK(used == strlen(body));
  CHECK(body[0] == '4');

  struct cttp_body_decoder again;
  cttp_body_decoder_init(&again, &res.body);
  struct cttp_str slice;
  size_t consumed = 0;
  CHECK_RESULT(cttp_body_next(&again, body, strlen(body), &consumed, &slice), CTTP_OK);
  CHECK(slice.data == body + strlen("4;ext=1\r\n"));
  CHECK(slice.len == 4);
  CHECK(memcmp(slice.data, "Wiki", 4) == 0);
  CHECK(slice.data[4] == '\r');
}

static void test_chunked_trailer(void) {
  g_case = "chunked_trailer";
  char const* raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "2\r\nhi\r\n0\r\nX-Sum: 1\r\n\r\n";
  struct cttp_header fields[8];
  struct cttp_response res;
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);

  char const* body = raw + res.head_len;
  struct cttp_body_decoder dec;
  cttp_body_decoder_init(&dec, &res.body);
  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, strlen(body), out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "hi") == 0);
  CHECK(used == strlen(body));
}

static void test_chunked_pipelined(void) {
  g_case = "chunked_pipelined";
  char const* raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "1\r\na\r\n0\r\n\r\nNEXT";
  struct cttp_header fields[8];
  struct cttp_response res;
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);

  char const* body = raw + res.head_len;
  struct cttp_body_decoder dec;
  cttp_body_decoder_init(&dec, &res.body);

  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, strlen(body), out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "a") == 0);
  CHECK(strncmp(body + used, "NEXT", 4) == 0);
}

static void test_response_rules(void) {
  g_case = "response_rules";
  struct cttp_header fields[8];
  struct cttp_response res;
  char const* raw;

  raw = "HTTP/1.1 204 No Content\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 204);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.1 304 Not Modified\r\nContent-Length: 100\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.1 100 Continue\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.is_informational);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.0 200 OK\r\n\r\nbody until close";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_EOF);
  CHECK(!res.keep_alive);

  raw = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  cttp_response_skip_body(&res);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.1 200\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.reason.len == 0);
}

static void test_errors(void) {
  g_case = "errors";
  struct cttp_header fields[8];
  struct cttp_request req;
  char const* raw;

  raw = "GET / HTTP/1.1\r\nBad Header: x\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nHost : h\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nX: a\r\n b\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\nHost: h\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/2.0\r\nHost: h\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EUNSUPPORTED);

  raw = "GET / HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nContent-Length: 1, 1\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.body.length == 1);

  raw = "GET / HTTP/1.1\r\nContent-Length: -1\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nContent-Length: 99999999999999999999999\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EOVERFLOW);

  raw = "GET / HTTP/1.1\r\nTransfer-Encoding: gzip\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_EUNSUPPORTED);

  raw = "GET / HTTP/1.1\r\nTransfer-Encoding: gzip, chunked\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.body.kind == CTTP_BODY_CHUNKED);
  CHECK(req.body.has_other_coding);

  raw = "GET / HTTP/1.1\r\nA: 1\r\nB: 2\r\n\r\n";
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 1), CTTP_ELIMIT);

  CHECK_RESULT(cttp_request_parse("", 0, &req, fields, 8), CTTP_NEED_MORE);
  CHECK_RESULT(cttp_request_parse("GET", 3, &req, fields, 8), CTTP_NEED_MORE);
}

static enum cttp_result chunk_drain(struct cttp_body_decoder* dec, char const* data, size_t len) {
  size_t pos = 0;
  for (int guard = 0; guard < 32; guard++) {
    struct cttp_str slice;
    size_t used = 0;
    enum cttp_result r = cttp_body_next(dec, data + pos, len - pos, &used, &slice);
    pos += used;
    if (r != CTTP_OK) return r;
  }
  return CTTP_EINVAL;
}

static void test_chunk_errors(void) {
  g_case = "chunk_errors";
  struct cttp_body_info info = {.kind = CTTP_BODY_CHUNKED, .length = 0};
  struct cttp_body_decoder dec;

  cttp_body_decoder_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "zz\r\n", 4), CTTP_EPROTO);

  cttp_body_decoder_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "1\r\naX\r\n", 7), CTTP_EPROTO);

  cttp_body_decoder_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "1\r\na\r\n1z\r\n", 10), CTTP_EPROTO);

  cttp_body_decoder_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "\r\n", 2), CTTP_EPROTO);

  cttp_body_decoder_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "fffffffffffffffff\r\n", 19), CTTP_EOVERFLOW);
}

static void test_writer(void) {
  g_case = "writer";
  char buf[256];
  struct cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);

  CHECK(cttp_write_request_line(&w, CTTP_M_GET, CTTP_SLIT("/a?b=2"), 1));
  CHECK(cttp_write_field_lit(&w, "Host", CTTP_SLIT("example.com")));
  CHECK(cttp_write_field_lit(&w, "Server", CTTP_SLIT("cttp")));
  CHECK(cttp_write_end_of_head(&w));
  CHECK(!cttp_writer_failed(&w));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(cttp_writer_len(&w) == strlen(buf));

  struct cttp_header fields[8];
  struct cttp_request req;
  CHECK_RESULT(cttp_request_parse(buf, cttp_writer_len(&w), &req, fields, 8), CTTP_OK);
  CHECK_STR(req.path, "/a");
  CHECK_STR(req.query, "b=2");
  CHECK_STR(cttp_header_get(fields, req.header_count, CTTP_SLIT("server")), "cttp");

  cttp_writer_reset(&w);
  CHECK(cttp_write_response(&w, 200, CTTP_SLIT("text/plain"), CTTP_SLIT("hi"), true));
  CHECK(!cttp_writer_failed(&w));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "HTTP/1.1 200 OK\r\n") == buf);
  CHECK(strstr(buf, "Content-Length: 2\r\n") != nullptr);
  CHECK(strstr(buf, "Connection: keep-alive\r\n") != nullptr);
  CHECK(strstr(buf, "\r\n\r\nhi") != nullptr);

  struct cttp_response res;
  CHECK_RESULT(cttp_response_parse(buf, cttp_writer_len(&w), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 200);
  CHECK(res.body.length == 2);

  cttp_writer_reset(&w);
  CHECK(cttp_write_response(&w, 204, CTTP_STR_EMPTY, CTTP_STR_EMPTY, false));
  CHECK(!cttp_writer_failed(&w));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "Content-Length") == nullptr);

  cttp_writer_reset(&w);
  CHECK(cttp_write_status_line(&w, 404));
  CHECK(cttp_write_end_of_head(&w));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "HTTP/1.1 404 Not Found\r\n\r\n") == 0);

  cttp_writer_reset(&w);
  CHECK(cttp_write_chunk(&w, CTTP_SLIT("hello")));
  CHECK(cttp_write_last_chunk(&w));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "5\r\nhello\r\n0\r\n\r\n") == 0);

  cttp_writer_reset(&w);
  CHECK(cttp_write_lit(&w, "abc"));
  CHECK(cttp_write_u64(&w, 0));
  CHECK(cttp_write_lit(&w, " "));
  CHECK(cttp_write_u64(&w, UINT64_MAX));
  CHECK(cttp_write_lit(&w, " "));
  CHECK(cttp_write_hex(&w, 0x1f));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "abc0 18446744073709551615 1f") == 0);

  char tiny[8];
  struct cttp_writer small;
  cttp_writer_init(&small, tiny, sizeof tiny);
  CHECK(!cttp_write_lit(&small, "way too long"));
  CHECK(cttp_writer_failed(&small));
  CHECK(!cttp_write_lit(&small, "x"));
}

static void test_date(void) {
  g_case = "date";
  char buf[CTTP_HTTP_DATE_LEN];

  CHECK(cttp_format_http_date(0, buf) == 29);
  CHECK(memcmp(buf, "Thu, 01 Jan 1970 00:00:00 GMT", 29) == 0);

  CHECK(cttp_format_http_date(784111777, buf) == 29);
  CHECK(memcmp(buf, "Sun, 06 Nov 1994 08:49:37 GMT", 29) == 0);

  CHECK(cttp_format_http_date(-1, buf) == 29);
  CHECK(memcmp(buf, "Wed, 31 Dec 1969 23:59:59 GMT", 29) == 0);

  CHECK(cttp_format_http_date(951782400, buf) == 29);
  CHECK(memcmp(buf, "Tue, 29 Feb 2000 00:00:00 GMT", 29) == 0);

  char out[128];
  struct cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  CHECK(cttp_write_date(&w, 0));
  out[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(out, "Date: Thu, 01 Jan 1970 00:00:00 GMT\r\n") == 0);
}

static void test_truncation(void) {
  g_case = "truncation";
  char const* raw = "POST /p?q=1 HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nX-A: b\r\n\r\nabc";
  size_t len = strlen(raw);
  size_t head_len = 0;
  CHECK_RESULT(cttp_head_scan(raw, len, &head_len), CTTP_OK);

  for (size_t n = 0; n < head_len; n++) {
    struct cttp_header fields[8];
    struct cttp_request req;
    enum cttp_result r = cttp_request_parse(raw, n, &req, fields, 8);
    CHECK(r == CTTP_NEED_MORE || r == CTTP_EPROTO || r == CTTP_ELIMIT);
  }

  struct cttp_header fields[8];
  struct cttp_request req;
  CHECK_RESULT(cttp_request_parse(raw, len, &req, fields, 8), CTTP_OK);
}

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;

static uint32_t rnd(void) {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 7;
  g_rng ^= g_rng << 17;
  return (uint32_t)(g_rng >> 32);
}

static void test_fuzz(void) {
  g_case = "fuzz";
  char const* seed = "POST /p?q=1 HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nTransfer-Encoding: "
                     "identity\r\n\r\nabc";
  char buf[256];

  for (int iter = 0; iter < 20000; iter++) {
    size_t len = strlen(seed);
    memcpy(buf, seed, len);

    uint32_t flips = rnd() % 6;
    for (uint32_t f = 0; f < flips; f++) {
      size_t idx = rnd() % len;
      switch (rnd() % 4) {
        case 0 : buf[idx] = (char)('\r'); break;
        case 1 : buf[idx] = (char)('\n'); break;
        case 2 : buf[idx] = (char)(':'); break;
        default: buf[idx] = (char)(rnd() & 0xFF); break;
      }
    }

    struct cttp_header fields[8];
    struct cttp_request req;
    enum cttp_result r = cttp_request_parse(buf, len, &req, fields, 8);
    CHECK(
      r == CTTP_OK
      || r == CTTP_NEED_MORE
      || r == CTTP_EPROTO
      || r == CTTP_EUNSUPPORTED
      || r == CTTP_ELIMIT
      || r == CTTP_EOVERFLOW
    );
    if (r != CTTP_OK) continue;

    struct cttp_body_decoder dec;
    cttp_body_decoder_init(&dec, &req.body);
    char const* body = buf + req.head_len;
    size_t left = len - req.head_len;
    for (int guard = 0; guard < 64; guard++) {
      struct cttp_str slice;
      size_t used = 0;
      enum cttp_result br = cttp_body_next(&dec, body, left, &used, &slice);
      if (br == CTTP_OK) {
        CHECK(slice.data >= body && slice.data + slice.len <= body + left);
        body += used;
        left -= used;
        continue;
      }
      if (br == CTTP_NEED_MORE || br == CTTP_EDONE) break;
      CHECK(br == CTTP_EPROTO || br == CTTP_EOVERFLOW || br == CTTP_ELIMIT);
      break;
    }
  }
}

static void test_protocol_fixes(void) {
  g_case = "protocol_fixes";
  struct cttp_header fields[8];
  struct cttp_response res;
  char const* raw;

  raw = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 101);
  CHECK(!res.is_informational);

  raw = "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_EPROTO);

  raw = "HTTP/1.1 204 No Content\r\nTransfer-Encoding: gzip, chunked\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_NONE);
  CHECK(!res.body.has_other_coding);

  raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n";
  CHECK_RESULT(cttp_response_parse(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.has_other_coding);
  cttp_response_skip_body(&res);
  CHECK(!res.body.has_other_coding);
}

static void test_body_decoder_init(void) {
  g_case = "body_decoder_init";
  struct cttp_body_info info = {.kind = CTTP_BODY_CHUNKED, .length = 3};
  struct cttp_body_decoder dec;
  struct cttp_str slice;
  size_t used = 0;

  cttp_body_decoder_init(&dec, &info);
  CHECK_RESULT(cttp_body_next(&dec, "2\r\nhi\r\n0\r\n\r\n", 12, &used, &slice), CTTP_OK);
  CHECK(slice.len == 2);
  CHECK(memcmp(slice.data, "hi", 2) == 0);

  struct cttp_body_info len_info = {.kind = CTTP_BODY_LENGTH, .length = 2};
  cttp_body_decoder_init(&dec, &len_info);
  CHECK_RESULT(cttp_body_next(&dec, "hi", 2, &used, &slice), CTTP_OK);
  CHECK_RESULT(cttp_body_next(&dec, "hi", 0, &used, &slice), CTTP_EDONE);
}

static void test_list_items(void) {
  g_case = "list_items";
  struct cttp_str item;
  size_t cursor = 0;

  struct cttp_str list = CTTP_SLIT("close, upgrade");
  CHECK(cttp_next_list_item(list, &cursor, &item));
  CHECK_STR(item, "close");
  CHECK(cttp_next_list_item(list, &cursor, &item));
  CHECK_STR(item, "upgrade");
  CHECK(!cttp_next_list_item(list, &cursor, &item));

  cursor = 0;
  struct cttp_str list2 = CTTP_SLIT(" close ,  upgrade ");
  CHECK(cttp_next_list_item(list2, &cursor, &item));
  CHECK_STR(item, "close");
  CHECK(cttp_next_list_item(list2, &cursor, &item));
  CHECK_STR(item, "upgrade");
  CHECK(!cttp_next_list_item(list2, &cursor, &item));

  /* a trailing comma leaves an empty item, so "3," cannot pass as one value */
  cursor = 0;
  struct cttp_str trailing = CTTP_SLIT("3,");
  CHECK(cttp_next_list_item(trailing, &cursor, &item));
  CHECK_STR(item, "3");
  CHECK(cttp_next_list_item(trailing, &cursor, &item));
  CHECK(item.len == 0);
  CHECK(!cttp_next_list_item(trailing, &cursor, &item));

  CHECK(cttp_token_list_has(CTTP_SLIT("a, b"), CTTP_SLIT("B")));
  CHECK(!cttp_token_list_has(CTTP_SLIT("a, b"), CTTP_SLIT("c")));
}

static void test_byte_rules(void) {
  g_case = "byte_rules";
  CHECK(cttp_str_is_field_content(CTTP_SLIT("plain text")));
  CHECK(cttp_str_is_field_content(CTTP_SLIT("tab\there")));
  CHECK(!cttp_str_is_field_content(CTTP_SLIT("cr\rhere")));
  CHECK(!cttp_str_is_field_content(CTTP_SLIT("del\177here")));

  CHECK(cttp_str_is_target(CTTP_SLIT("/a?b=c%20d#f")));
  CHECK(!cttp_str_is_target(CTTP_SLIT("/a b")));
  CHECK(!cttp_str_is_target(CTTP_SLIT("/a\tb")));
  CHECK(!cttp_str_is_target(CTTP_SLIT("/a\177")));
}

static void test_writer_validation(void) {
  g_case = "writer_validation";
  char buf[128];
  struct cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);

  CHECK(!cttp_write_field(&w, CTTP_SLIT("Bad Name"), CTTP_SLIT("x")));
  CHECK(!cttp_writer_failed(&w));
  CHECK(!cttp_write_field(&w, CTTP_SLIT("X"), CTTP_SLIT("a\r\nInjected: 1")));
  CHECK(!cttp_writer_failed(&w));
  CHECK(cttp_writer_len(&w) == 0);

  CHECK(!cttp_write_status_line_ex(&w, 200, CTTP_SLIT("OK\r\nInjected: 1")));
  CHECK(cttp_writer_len(&w) == 0);

  CHECK(!cttp_write_request_line(&w, CTTP_M_OTHER, CTTP_SLIT("/x"), 1));
  CHECK(!cttp_write_request_line_tok(&w, CTTP_SLIT("BAD METHOD"), CTTP_SLIT("/x"), 1));
  CHECK(!cttp_write_request_line_tok(&w, CTTP_SLIT("GET"), CTTP_SLIT("/a b"), 1));
  CHECK(cttp_writer_len(&w) == 0);

  CHECK(cttp_write_request_line_tok(&w, CTTP_SLIT("PURGE"), CTTP_SLIT("/x"), 1));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "PURGE /x HTTP/1.1\r\n") == 0);
}

static void test_custom_method_roundtrip(void) {
  g_case = "custom_method_roundtrip";
  char const* raw = "PURGE /cache HTTP/1.1\r\nHost: h\r\n\r\n";
  struct cttp_header fields[8];
  struct cttp_request req;
  CHECK_RESULT(cttp_request_parse(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_OTHER);
  CHECK_STR(req.method_token, "PURGE");

  char out[128];
  struct cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  CHECK(cttp_write_request_line_tok(&w, req.method_token, req.target, req.minor));
  CHECK(cttp_write_end_of_head(&w));
  out[cttp_writer_len(&w)] = '\0';

  struct cttp_request again;
  CHECK_RESULT(cttp_request_parse(out, cttp_writer_len(&w), &again, fields, 8), CTTP_OK);
  CHECK_STR(again.method_token, "PURGE");
  CHECK_STR(again.target, "/cache");
}

static void test_head_only(void) {
  g_case = "head_only";
  char buf[256];
  struct cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(cttp_write_head_only(&w, 200, CTTP_SLIT("text/plain"), 1234, true));

  struct cttp_header fields[8];
  struct cttp_response res;
  CHECK_RESULT(cttp_response_parse(buf, cttp_writer_len(&w), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_LENGTH);
  CHECK(res.body.length == 1234);
  cttp_response_skip_body(&res);
  CHECK(res.body.kind == CTTP_BODY_NONE);
}

static void test_method_queries(void) {
  g_case = "method_queries";
  CHECK(cttp_method_is_idempotent(CTTP_M_GET));
  CHECK(cttp_method_is_idempotent(CTTP_M_DELETE));
  CHECK(!cttp_method_is_idempotent(CTTP_M_POST));
  CHECK(cttp_method_allows_body(CTTP_M_PATCH));
  CHECK(!cttp_method_allows_body(CTTP_M_GET));
  CHECK_STR(cttp_method_name(CTTP_M_CONNECT), "CONNECT");
  CHECK(cttp_method_from_str(CTTP_SLIT("delete")) == CTTP_M_OTHER);
  CHECK(cttp_method_from_str(CTTP_SLIT("DELETE")) == CTTP_M_DELETE);
  CHECK_STR(cttp_result_name(CTTP_EPROTO), "CTTP_EPROTO");
}

int main(void) {
  test_head_scan();
  test_simple_request();
  test_request_variants();
  test_duplicate_headers();
  test_body_length();
  test_chunked();
  test_views_alias_source();
  test_chunked_trailer();
  test_chunked_pipelined();
  test_response_rules();
  test_errors();
  test_chunk_errors();
  test_writer();
  test_date();
  test_truncation();
  test_fuzz();
  test_protocol_fixes();
  test_body_decoder_init();
  test_list_items();
  test_byte_rules();
  test_writer_validation();
  test_custom_method_roundtrip();
  test_head_only();
  test_method_queries();

  if (g_failures == 0) printf("ok: %d checks\n", g_checks);
  else printf("FAILED: %d of %d checks\n", g_failures, g_checks);
  return g_failures == 0 ? 0 : 1;
}
