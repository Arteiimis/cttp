#include "support.h"

#include <stdio.h>
#include <string.h>

SUITE("core")

static cttp_result
parse_request(char const* raw, size_t len, cttp_req* req, cttp_header* fields, size_t cap) {
  req->fields = fields;
  req->field_cap = cap;
  return cttp_req_parse(req, raw, len);
}

static cttp_result
parse_response(char const* raw, size_t len, cttp_res* res, cttp_header* fields, size_t cap) {
  res->fields = fields;
  res->field_cap = cap;
  return cttp_res_parse(res, raw, len);
}

static bool view_inside(cttp_str s, char const* base, size_t len) {
  if (s.len == 0) return true;
  uintptr_t b = (uintptr_t)base;
  uintptr_t p = (uintptr_t)s.data;
  return p >= b && p + s.len <= b + len;
}

TEST(views_alias_source, "core") {
  char raw[] = "POST /p?q=1 HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\nX-A: b\r\n\r\nhello";
  size_t len = strlen(raw);

  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(raw, len, &req, fields, 8), CTTP_OK);

  CHECK(req.token.data == raw);
  CHECK(req.target.data == raw + strlen("POST "));
  CHECK(req.path.data == req.target.data);
  CHECK(fields[0].name.data == strstr(raw, "Host"));
  CHECK(fields[0].value.data == strstr(raw, "Host") + strlen("Host: "));

  CHECK(view_inside(req.token, raw, len));
  CHECK(view_inside(req.target, raw, len));
  CHECK(view_inside(req.path, raw, len));
  CHECK(view_inside(req.query, raw, len));
  for (size_t i = 0; i < req.field_count; i++) {
    CHECK(view_inside(fields[i].name, raw, len));
    CHECK(view_inside(fields[i].value, raw, len));
  }

  cttp_body_decoder dec;
  cttp_body_init(&dec, &req.body);
  cttp_str slice;
  size_t used = 0;
  CHECK_RESULT(
    cttp_body_next(&dec, raw + req.head_len, len - req.head_len, &used, &slice),
    CTTP_OK
  );
  CHECK(slice.data == raw + req.head_len);
  CHECK(view_inside(slice, raw, len));

  raw[0] = 'X';
  raw[req.head_len] = 'H';
  CHECK(req.token.data[0] == 'X');
  CHECK(slice.data[0] == 'H');
}

TEST(head_incomplete, "core") {
  cttp_header fields[4];
  cttp_req req;
  req.fields = fields;
  req.field_cap = 4;

  CHECK_RESULT(cttp_req_parse(&req, "", 0), CTTP_NEED_MORE);
  char const* partial = "GET / HTTP/1.1\r\nHost: a\r\n";
  CHECK_RESULT(cttp_req_parse(&req, partial, strlen(partial)), CTTP_NEED_MORE);

  char const* full = "GET / HTTP/1.1\r\nHost: a\r\n\r\nBODY";
  CHECK_RESULT(cttp_req_parse(&req, full, strlen(full)), CTTP_OK);
  CHECK(req.head_len == strlen("GET / HTTP/1.1\r\nHost: a\r\n\r\n"));

  char big[CTTP_HEAD_BYTES_DEFAULT + 16];
  memset(big, 'a', sizeof big);
  CHECK_RESULT(cttp_req_parse(&req, big, sizeof big), CTTP_ELIMIT);
}

TEST(simple_request, "core") {
  char const* raw = "GET /hello?x=1 HTTP/1.1\r\nHost: example.com\r\nUser-Agent: cttp\r\n\r\n";
  cttp_header fields[8];
  cttp_req req;

  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_GET);
  CHECK_STR(req.token, "GET");
  CHECK_STR(req.target, "/hello?x=1");
  CHECK_STR(req.path, "/hello");
  CHECK_STR(req.query, "x=1");
  CHECK(req.minor == 1);
  CHECK(req.field_count == 2);
  CHECK(req.body.kind == CTTP_BODY_NONE);
  CHECK((req.flags & CTTP_F_KEEP_ALIVE));
  CHECK(!(req.flags & CTTP_F_UPGRADE));
  CHECK(!(req.flags & CTTP_F_CONTINUE));
  CHECK(req.head_len == strlen(raw));
  CHECK_STR(fields[0].name, "Host");
  CHECK_STR(fields[0].value, "example.com");
  cttp_str host_value;
  CHECK(cttp_field_find(fields, req.field_count, CTTP_LIT("host"), &host_value));
  CHECK_STR(host_value, "example.com");
  CHECK(cttp_field_find(fields, req.field_count, CTTP_LIT("USER-AGENT"), &host_value));
  CHECK_STR(host_value, "cttp");
  CHECK(!cttp_field_find(fields, req.field_count, CTTP_LIT("missing"), &host_value));

  CHECK(req.target.data >= raw && req.target.data < raw + strlen(raw));
}

TEST(request_variants, "core") {
  cttp_header fields[8];
  cttp_req req;
  char const* raw;

  raw = "GET http://example.com/a/b?q=1 HTTP/1.1\r\nHost: example.com\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK_STR(req.path, "/a/b");
  CHECK_STR(req.query, "q=1");

  raw = "OPTIONS * HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK_STR(req.path, "*");

  raw = "POST / HTTP/1.0\r\nHost: h\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.minor == 0);
  CHECK(!(req.flags & CTTP_F_KEEP_ALIVE));

  raw = "POST / HTTP/1.0\r\nHost: h\r\nConnection: keep-alive\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK((req.flags & CTTP_F_KEEP_ALIVE));

  raw = "POST / HTTP/1.1\r\nHost: h\r\nConnection: upgrade, close\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(!(req.flags & CTTP_F_KEEP_ALIVE));
  CHECK((req.flags & CTTP_F_UPGRADE));

  raw = "PUT /x HTTP/1.1\r\nHost: h\r\nExpect: 100-continue\r\nContent-Length: 0\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK((req.flags & CTTP_F_CONTINUE));
  CHECK(req.body.kind == CTTP_BODY_LENGTH);
  CHECK(req.body.len == 0);

  raw = "CUSTOM /x HTTP/1.1\r\nHost: h\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_OTHER);
  CHECK_STR(req.token, "CUSTOM");
}

TEST(duplicate_headers, "core") {
  char const* raw = "GET / HTTP/1.1\r\nHost: h\r\nAccept: a\r\nAccept: b\r\n\r\n";
  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);

  size_t cursor = 0;
  cttp_str value;
  CHECK(cttp_field_next(fields, req.field_count, CTTP_LIT("accept"), &cursor, &value));
  CHECK_STR(value, "a");
  CHECK(cttp_field_next(fields, req.field_count, CTTP_LIT("accept"), &cursor, &value));
  CHECK_STR(value, "b");
  CHECK(!cttp_field_next(fields, req.field_count, CTTP_LIT("accept"), &cursor, &value));
}

TEST(header_find, "core") {
  char const* raw = "GET / HTTP/1.1\r\nHost: h\r\nX-Empty:\r\nX-Pad:   \r\n\r\n";
  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);

  cttp_str value;
  CHECK(cttp_field_find(fields, req.field_count, CTTP_LIT("x-empty"), &value));
  CHECK(value.len == 0);
  CHECK(cttp_field_find(fields, req.field_count, CTTP_LIT("x-pad"), &value));
  CHECK(value.len == 0);
  CHECK(!cttp_field_find(fields, req.field_count, CTTP_LIT("x-missing"), &value));
  CHECK(cttp_field_find(fields, req.field_count, CTTP_LIT("host"), CTTP_NULL));
  CHECK(!cttp_field_find(CTTP_NULL, 0, CTTP_LIT("host"), &value));
}

TEST(writers_survive_null, "core") {
  char buf[64];
  cttp_head head = {.status = 200, .content_type = CTTP_LIT("text/plain"), .len = 2};
  CHECK(!cttp_put(CTTP_NULL, "x", 1));
  CHECK(!cttp_head_put(CTTP_NULL, &head));
  CHECK(!cttp_put_field(CTTP_NULL, (cttp_header){CTTP_LIT("X"), CTTP_LIT("y")}));
  CHECK(!cttp_put_chunk(CTTP_NULL, CTTP_LIT("x")));
  CHECK(!cttp_put_last_chunk(CTTP_NULL));
  CHECK(cttp_writer_err(CTTP_NULL) == CTTP_EINVAL);
  CHECK(cttp_writer_len(CTTP_NULL) == 0);
  CHECK(cttp_writer_space(CTTP_NULL) == 0);
  cttp_writer_reset(CTTP_NULL);
  cttp_writer_init(CTTP_NULL, buf, sizeof buf);

  cttp_writer w;
  cttp_writer_init(&w, CTTP_NULL, 64);
  CHECK(!cttp_put(&w, "x", 1));
  CHECK(cttp_writer_err(&w) == CTTP_ENOSPC);

  cttp_writer_init(&w, buf, sizeof buf);
  CHECK(!cttp_put_str(&w, (cttp_str){.data = CTTP_NULL, .len = 3}));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  CHECK(cttp_date_format(0, CTTP_NULL) == 0);
}

static size_t decode_all(
  cttp_body_decoder* dec,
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
      cttp_str slice;
      size_t consumed = 0;
      cttp_result r = cttp_body_next(dec, body + pos, fed - pos, &consumed, &slice);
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

TEST(body_length, "core") {
  char const* raw = "POST /e HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello";
  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.body.kind == CTTP_BODY_LENGTH);
  CHECK(req.body.len == 5);

  char const* body = raw + req.head_len;
  CHECK(strlen(body) == 5);

  cttp_body_decoder dec;
  cttp_body_init(&dec, &req.body);
  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, 5, out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "hello") == 0);
  CHECK(used == 5);
}

TEST(chunked, "core") {
  char const* raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "4;ext=1\r\nWiki\r\n5\r\npedia\r\n0\r\n\r\n";
  cttp_header fields[8];
  cttp_res res;
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 200);
  CHECK_STR(res.reason, "OK");
  CHECK(res.body.kind == CTTP_BODY_CHUNKED);
  CHECK(!(res.flags & CTTP_F_OTHER_CODING));
  CHECK((res.flags & CTTP_F_KEEP_ALIVE));

  char const* body = raw + res.head_len;
  cttp_body_decoder dec;
  cttp_body_init(&dec, &res.body);

  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, strlen(body), out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "Wikipedia") == 0);
  CHECK(used == strlen(body));
  CHECK(body[0] == '4');

  cttp_body_decoder again;
  cttp_body_init(&again, &res.body);
  cttp_str slice;
  size_t consumed = 0;
  CHECK_RESULT(cttp_body_next(&again, body, strlen(body), &consumed, &slice), CTTP_OK);
  CHECK(slice.data == body + strlen("4;ext=1\r\n"));
  CHECK(slice.len == 4);
  CHECK(memcmp(slice.data, "Wiki", 4) == 0);
  CHECK(slice.data[4] == '\r');
}

TEST(chunked_trailer, "core") {
  char const* raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "2\r\nhi\r\n0\r\nX-Sum: 1\r\n\r\n";
  cttp_header fields[8];
  cttp_res res;
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);

  char const* body = raw + res.head_len;
  cttp_body_decoder dec;
  cttp_body_init(&dec, &res.body);
  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, strlen(body), out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "hi") == 0);
  CHECK(used == strlen(body));
}

TEST(chunked_pipelined, "core") {
  char const* raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "1\r\na\r\n0\r\n\r\nNEXT";
  cttp_header fields[8];
  cttp_res res;
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);

  char const* body = raw + res.head_len;
  cttp_body_decoder dec;
  cttp_body_init(&dec, &res.body);

  char out[32];
  size_t used = 0;
  CHECK(decode_all(&dec, body, strlen(body), out, sizeof out, &used) == 0);
  CHECK(strcmp(out, "a") == 0);
  CHECK(strncmp(body + used, "NEXT", 4) == 0);
}

TEST(response_rules, "core") {
  cttp_header fields[8];
  cttp_res res;
  char const* raw;

  raw = "HTTP/1.1 204 No Content\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 204);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.1 304 Not Modified\r\nContent-Length: 100\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.1 100 Continue\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK((res.flags & CTTP_F_INFORMATIONAL));
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.0 200 OK\r\n\r\nbody until close";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_EOF);
  CHECK(!(res.flags & CTTP_F_KEEP_ALIVE));

  raw = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  cttp_res_skip_body(&res);
  CHECK(res.body.kind == CTTP_BODY_NONE);

  raw = "HTTP/1.1 200\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.reason.len == 0);
}

TEST(errors, "core") {
  cttp_header fields[8];
  cttp_req req;
  char const* raw;

  raw = "GET / HTTP/1.1\r\nBad Header: x\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nHost : h\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nX: a\r\n b\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\nHost: h\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/2.0\r\nHost: h\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EUNSUPPORTED);

  raw = "GET / HTTP/1.1\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nContent-Length: 1, 1\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.body.len == 1);

  raw = "GET / HTTP/1.1\r\nContent-Length: -1\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EPROTO);

  raw = "GET / HTTP/1.1\r\nContent-Length: 99999999999999999999999\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EOVERFLOW);

  raw = "GET / HTTP/1.1\r\nTransfer-Encoding: gzip\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_EUNSUPPORTED);

  raw = "GET / HTTP/1.1\r\nTransfer-Encoding: gzip, chunked\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.body.kind == CTTP_BODY_CHUNKED);
  CHECK((req.flags & CTTP_F_OTHER_CODING));

  raw = "GET / HTTP/1.1\r\nA: 1\r\nB: 2\r\n\r\n";
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 1), CTTP_ELIMIT);

  CHECK_RESULT(parse_request("", 0, &req, fields, 8), CTTP_NEED_MORE);
  CHECK_RESULT(parse_request("GET", 3, &req, fields, 8), CTTP_NEED_MORE);
}

static cttp_result chunk_drain(cttp_body_decoder* dec, char const* data, size_t len) {
  size_t pos = 0;
  for (int guard = 0; guard < 32; guard++) {
    cttp_str slice;
    size_t used = 0;
    cttp_result r = cttp_body_next(dec, data + pos, len - pos, &used, &slice);
    pos += used;
    if (r != CTTP_OK) return r;
  }
  return CTTP_EINVAL;
}

TEST(chunk_errors, "core") {
  cttp_body info = {.kind = CTTP_BODY_CHUNKED, .len = 0};
  cttp_body_decoder dec;

  cttp_body_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "zz\r\n", 4), CTTP_EPROTO);

  cttp_body_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "1\r\naX\r\n", 7), CTTP_EPROTO);

  cttp_body_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "1\r\na\r\n1z\r\n", 10), CTTP_EPROTO);

  cttp_body_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "\r\n", 2), CTTP_EPROTO);

  cttp_body_init(&dec, &info);
  CHECK_RESULT(chunk_drain(&dec, "fffffffffffffffff\r\n", 19), CTTP_EOVERFLOW);
}

TEST(writer, "core") {
  char buf[256];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);

  cttp_header extra[2] = {
    {CTTP_LIT("Host"), CTTP_LIT("example.com")},
    {CTTP_LIT("Server"), CTTP_LIT("cttp")},
  };
  cttp_head request = {
    .method = CTTP_M_GET,
    .target = CTTP_LIT("/a?b=2"),
    .fields = extra,
    .field_count = 2,
  };
  CHECK(cttp_head_put(&w, &request));
  CHECK(cttp_writer_err(&w) == CTTP_OK);
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strncmp(buf, "GET /a?b=2 HTTP/1.1\r\n", 20) == 0);
  CHECK(strstr(buf, "Host: example.com\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Server: cttp\r\n") != CTTP_NULL);

  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(buf, cttp_writer_len(&w), &req, fields, 8), CTTP_OK);
  CHECK_STR(req.path, "/a");
  CHECK_STR(req.query, "b=2");
  cttp_str value;
  CHECK(cttp_field_find(fields, req.field_count, CTTP_LIT("server"), &value));
  CHECK_STR(value, "cttp");

  cttp_writer_reset(&w);
  cttp_head get = {.method = CTTP_M_GET, .target = CTTP_LIT("/"), .authority = CTTP_LIT("h")};
  CHECK(cttp_head_put(&w, &get));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "GET / HTTP/1.1\r\nHost: h\r\n\r\n") == 0);

  cttp_writer_reset(&w);
  cttp_head post = {
    .method = CTTP_M_POST,
    .target = CTTP_LIT("/x"),
    .authority = CTTP_LIT("example.com"),
    .content_type = CTTP_LIT("text/plain"),
  };
  CHECK(cttp_head_put(&w, &post));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "Host: example.com\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Content-Type: text/plain\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Content-Length: 0\r\n") != CTTP_NULL);
  CHECK_RESULT(parse_request(buf, cttp_writer_len(&w), &req, fields, 8), CTTP_OK);

  cttp_writer_reset(&w);
  cttp_head upload = {
    .method = CTTP_M_PUT,
    .target = CTTP_LIT("/u"),
    .authority = CTTP_LIT("[::1]:8080"),
    .len = CTTP_LEN_NONE,
  };
  CHECK(cttp_head_put(&w, &upload));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "Host: [::1]:8080\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Transfer-Encoding: chunked\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Content-Length") == CTTP_NULL);
  CHECK_RESULT(parse_request(buf, cttp_writer_len(&w), &req, fields, 8), CTTP_OK);
  CHECK(req.body.kind == CTTP_BODY_CHUNKED);

  cttp_writer_reset(&w);
  cttp_head body_known = {
    .method = CTTP_M_PATCH,
    .target = CTTP_LIT("/p"),
    .len = 7,
  };
  CHECK(cttp_head_put(&w, &body_known));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "Content-Length: 7\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Host") == CTTP_NULL);

  cttp_writer_reset(&w);
  cttp_head bad_host = {
    .method = CTTP_M_GET,
    .target = CTTP_LIT("/"),
    .authority = CTTP_LIT("a\r\nb"),
  };
  CHECK(!cttp_head_put(&w, &bad_host));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);

  cttp_writer_reset(&w);
  cttp_head ok =
    {.status = 200, .content_type = CTTP_LIT("text/plain"), .len = 2, .flags = CTTP_H_KEEP_ALIVE};
  CHECK(cttp_head_put(&w, &ok));
  CHECK(cttp_put_str(&w, CTTP_LIT("hi")));
  CHECK(cttp_writer_err(&w) == CTTP_OK);
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "HTTP/1.1 200 OK\r\n") == buf);
  CHECK(strstr(buf, "Content-Length: 2\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "Connection: keep-alive\r\n") != CTTP_NULL);
  CHECK(strstr(buf, "\r\n\r\nhi") != CTTP_NULL);

  cttp_res res;
  CHECK_RESULT(parse_response(buf, cttp_writer_len(&w), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 200);
  CHECK(res.body.len == 2);

  cttp_writer_reset(&w);
  cttp_head empty = {.status = 204};
  CHECK(cttp_head_put(&w, &empty));
  CHECK(cttp_writer_err(&w) == CTTP_OK);
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(buf, "Content-Length") == CTTP_NULL);

  cttp_writer_reset(&w);
  cttp_head not_found = {.status = 404};
  CHECK(cttp_head_put(&w, &not_found));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(
    strcmp(buf, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n") == 0
  );

  cttp_writer_reset(&w);
  CHECK(cttp_put_chunk(&w, CTTP_LIT("hello")));
  CHECK(cttp_put_last_chunk(&w));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "5\r\nhello\r\n0\r\n\r\n") == 0);

  cttp_writer_reset(&w);
  CHECK(cttp_put(&w, "abc", 3));
  CHECK(cttp_put_u64(&w, 0));
  CHECK(cttp_put(&w, " ", 1));
  CHECK(cttp_put_u64(&w, UINT64_MAX));
  CHECK(cttp_put(&w, " ", 1));
  CHECK(cttp_put_hex(&w, 0x1f));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "abc0 18446744073709551615 1f") == 0);

  char tiny[8];
  cttp_writer small;
  cttp_writer_init(&small, tiny, sizeof tiny);
  CHECK(!cttp_put(&small, "way too long", 12));
  CHECK(cttp_writer_err(&small) == CTTP_ENOSPC);
  CHECK(!cttp_put(&small, "x", 1));
}
TEST(date, "core") {
  char buf[CTTP_HTTP_DATE_LEN];

  CHECK(cttp_date_format(0, buf) == 29);
  CHECK(memcmp(buf, "Thu, 01 Jan 1970 00:00:00 GMT", 29) == 0);

  CHECK(cttp_date_format(784111777, buf) == 29);
  CHECK(memcmp(buf, "Sun, 06 Nov 1994 08:49:37 GMT", 29) == 0);

  CHECK(cttp_date_format(-1, buf) == 29);
  CHECK(memcmp(buf, "Wed, 31 Dec 1969 23:59:59 GMT", 29) == 0);

  CHECK(cttp_date_format(951782400, buf) == 29);
  CHECK(memcmp(buf, "Tue, 29 Feb 2000 00:00:00 GMT", 29) == 0);

  char out[128];
  cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  cttp_head head = {.status = 200, .date = 1};
  CHECK(cttp_head_put(&w, &head));
  out[cttp_writer_len(&w)] = '\0';
  CHECK(strstr(out, "Date: Thu, 01 Jan 1970 00:00:01 GMT\r\n") != CTTP_NULL);
}

TEST(truncation, "core") {
  char const* raw = "POST /p?q=1 HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nX-A: b\r\n\r\nabc";
  size_t len = strlen(raw);
  cttp_header probe_fields[8];
  cttp_req probe;
  CHECK_RESULT(parse_request(raw, len, &probe, probe_fields, 8), CTTP_OK);
  size_t head_len = probe.head_len;
  CHECK(head_len <= CTTP_HEAD_BYTES_DEFAULT);

  for (size_t n = 0; n < head_len; n++) {
    cttp_header fields[8];
    cttp_req req;
    CHECK_RESULT(parse_request(raw, n, &req, fields, 8), CTTP_NEED_MORE);
  }

  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(raw, head_len, &req, fields, 8), CTTP_OK);
}

TEST(fuzz, "core,fuzz") {
  char const* seed = "POST /p?q=1 HTTP/1.1\r\nHost: h\r\nContent-Length: 3\r\nTransfer-Encoding: "
                     "identity\r\n\r\nabc";
  size_t seed_len = strlen(seed);
  char buf[256];
  sup_rng_seed(0x9E3779B9U);

  for (int iter = 0; iter < 200000; iter++) {
    memcpy(buf, seed, seed_len + 1);
    size_t len = seed_len;

    uint32_t flips = sup_rng() % 6;
    for (uint32_t f = 0; f < flips; f++) {
      size_t idx = sup_rng() % len;
      switch (sup_rng() % 4) {
        case 0 : buf[idx] = (char)'\r'; break;
        case 1 : buf[idx] = (char)'\n'; break;
        case 2 : buf[idx] = (char)':'; break;
        default: buf[idx] = (char)(sup_rng() & 0xFF); break;
      }
    }

    cttp_header fields[8];
    cttp_req req;
    cttp_result r = parse_request(buf, len, &req, fields, 8);
    CHECK(
      r == CTTP_OK
      || r == CTTP_NEED_MORE
      || r == CTTP_EPROTO
      || r == CTTP_EUNSUPPORTED
      || r == CTTP_ELIMIT
      || r == CTTP_EOVERFLOW
    );
    if (r != CTTP_OK) continue;

    CHECK(req.head_len > 0 && req.head_len <= len);
    if (req.head_len == 0 || req.head_len > len) continue;
    cttp_str views[4] = {req.token, req.target, req.path, req.query};
    for (int k = 0; k < 4; k++) {
      bool synthesized = k == 2
        && req.path.len == 1
        && req.path.data[0] == '/'
        && !(req.path.data >= buf && req.path.data < buf + len);
      CHECK(view_inside(views[k], buf, len) || synthesized);
    }
    for (size_t i = 0; i < req.field_count; i++) {
      CHECK(view_inside(fields[i].name, buf, len));
      CHECK(view_inside(fields[i].value, buf, len));
    }

    cttp_header fields2[8];
    cttp_req again;
    CHECK_RESULT(parse_request(buf, len, &again, fields2, 8), CTTP_OK);
    CHECK(again.method == req.method);
    CHECK(again.head_len == req.head_len);
    CHECK(again.field_count == req.field_count);
    CHECK(again.body.kind == req.body.kind);
    CHECK(again.body.len == req.body.len);
    CHECK(again.path.len == req.path.len);
    if (again.path.len == req.path.len && again.path.len > 0) {
      CHECK(memcmp(again.path.data, req.path.data, req.path.len) == 0);
    }

    cttp_body_decoder dec;
    cttp_body_init(&dec, &req.body);
    char const* body = buf + req.head_len;
    size_t left = len - req.head_len;
    for (int guard = 0; guard < 64; guard++) {
      cttp_str slice;
      size_t used = 0;
      cttp_result br = cttp_body_next(&dec, body, left, &used, &slice);
      if (br == CTTP_OK) {
        CHECK(slice.data >= body && slice.data + slice.len <= body + left);
        CHECK(used > 0 && used <= left);
        CHECK(slice.len > 0);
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

TEST(protocol_fixes, "core") {
  cttp_header fields[8];
  cttp_res res;
  char const* raw;

  raw = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.status == 101);
  CHECK(!(res.flags & CTTP_F_INFORMATIONAL));

  raw = "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_EPROTO);

  raw = "HTTP/1.1 204 No Content\r\nTransfer-Encoding: gzip, chunked\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_NONE);
  CHECK(!(res.flags & CTTP_F_OTHER_CODING));

  raw = "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n";
  CHECK_RESULT(parse_response(raw, strlen(raw), &res, fields, 8), CTTP_OK);
  CHECK((res.flags & CTTP_F_OTHER_CODING));
  cttp_res_skip_body(&res);
  CHECK(!(res.flags & CTTP_F_OTHER_CODING));
}

TEST(body_decoder_init, "core") {
  cttp_body info = {.kind = CTTP_BODY_CHUNKED, .len = 3};
  cttp_body_decoder dec;
  cttp_str slice;
  size_t used = 0;

  cttp_body_init(&dec, &info);
  CHECK_RESULT(cttp_body_next(&dec, "2\r\nhi\r\n0\r\n\r\n", 12, &used, &slice), CTTP_OK);
  CHECK(slice.len == 2);
  CHECK(memcmp(slice.data, "hi", 2) == 0);

  cttp_body len_info = {.kind = CTTP_BODY_LENGTH, .len = 2};
  cttp_body_init(&dec, &len_info);
  CHECK_RESULT(cttp_body_next(&dec, "hi", 2, &used, &slice), CTTP_OK);
  CHECK_RESULT(cttp_body_next(&dec, "hi", 0, &used, &slice), CTTP_EDONE);
}

TEST(list_items, "core") {
  cttp_str item;
  size_t cursor = 0;

  cttp_str list = CTTP_LIT("close, upgrade");
  CHECK(cttp_list_next(list, &cursor, &item));
  CHECK_STR(item, "close");
  CHECK(cttp_list_next(list, &cursor, &item));
  CHECK_STR(item, "upgrade");
  CHECK(!cttp_list_next(list, &cursor, &item));

  cursor = 0;
  cttp_str list2 = CTTP_LIT(" close ,  upgrade ");
  CHECK(cttp_list_next(list2, &cursor, &item));
  CHECK_STR(item, "close");
  CHECK(cttp_list_next(list2, &cursor, &item));
  CHECK_STR(item, "upgrade");
  CHECK(!cttp_list_next(list2, &cursor, &item));

  cursor = 0;
  cttp_str trailing = CTTP_LIT("3,");
  CHECK(cttp_list_next(trailing, &cursor, &item));
  CHECK_STR(item, "3");
  CHECK(cttp_list_next(trailing, &cursor, &item));
  CHECK(item.len == 0);
  CHECK(!cttp_list_next(trailing, &cursor, &item));

  CHECK(cttp_list_has(CTTP_LIT("a, b"), CTTP_LIT("B")));
  CHECK(!cttp_list_has(CTTP_LIT("a, b"), CTTP_LIT("c")));
}

TEST(byte_rules, "core") {
  CHECK(cttp_is_field(CTTP_LIT("plain text")));
  CHECK(cttp_is_field(CTTP_LIT("tab\there")));
  CHECK(!cttp_is_field(CTTP_LIT("cr\rhere")));
  CHECK(!cttp_is_field(CTTP_LIT("del\177here")));

  CHECK(cttp_is_target(CTTP_LIT("/a?b=c%20d#f")));
  CHECK(!cttp_is_target(CTTP_LIT("/a b")));
  CHECK(!cttp_is_target(CTTP_LIT("/a\tb")));
  CHECK(!cttp_is_target(CTTP_LIT("/a\177")));
}

TEST(writer_validation, "core") {
  char buf[128];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);

  CHECK(!cttp_put_field(&w, (cttp_header){CTTP_LIT("Bad Name"), CTTP_LIT("x")}));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  CHECK(cttp_writer_len(&w) == 0);

  cttp_writer_reset(&w);
  CHECK(!cttp_put_field(&w, (cttp_header){CTTP_LIT("X"), CTTP_LIT("a\r\nInjected: 1")}));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  CHECK(cttp_writer_len(&w) == 0);

  cttp_writer_reset(&w);
  cttp_head bad_reason = {.status = 200, .reason = CTTP_LIT("OK\r\nInjected: 1")};
  CHECK(!cttp_head_put(&w, &bad_reason));
  CHECK(cttp_writer_len(&w) == 0);

  cttp_writer_reset(&w);
  cttp_head unknown = {.method = CTTP_M_OTHER, .target = CTTP_LIT("/x")};
  CHECK(!cttp_head_put(&w, &unknown));
  cttp_head bad_token =
    {.method = CTTP_M_OTHER, .token = CTTP_LIT("BAD METHOD"), .target = CTTP_LIT("/x")};
  CHECK(!cttp_head_put(&w, &bad_token));
  cttp_head bad_target = {.method = CTTP_M_GET, .target = CTTP_LIT("/a b")};
  CHECK(!cttp_head_put(&w, &bad_target));
  CHECK(cttp_writer_len(&w) == 0);

  cttp_writer_reset(&w);
  cttp_head purge = {.method = CTTP_M_OTHER, .token = CTTP_LIT("PURGE"), .target = CTTP_LIT("/x")};
  CHECK(cttp_head_put(&w, &purge));
  buf[cttp_writer_len(&w)] = '\0';
  CHECK(strcmp(buf, "PURGE /x HTTP/1.1\r\n\r\n") == 0);

  cttp_writer_reset(&w);
  CHECK(!cttp_put_chunk(&w, CTTP_LIT("")));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  CHECK(cttp_writer_len(&w) == 0);

  cttp_writer_reset(&w);
  CHECK(!cttp_head_put(&w, CTTP_NULL));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  cttp_head counted = {.status = 200, .field_count = 1};
  CHECK(!cttp_head_put(&w, &counted));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);

  cttp_writer_reset(&w);
  cttp_head low = {.status = 99};
  CHECK(!cttp_head_put(&w, &low));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  cttp_head high = {.status = 600};
  CHECK(!cttp_head_put(&w, &high));
  CHECK(cttp_writer_err(&w) == CTTP_EINVAL);
  CHECK(cttp_writer_len(&w) == 0);

  char small[48];
  cttp_writer tiny;
  cttp_writer_init(&tiny, small, sizeof small);
  cttp_head wide = {.status = 200, .content_type = CTTP_LIT("text/plain")};
  CHECK(!cttp_head_put(&tiny, &wide));
  CHECK(cttp_writer_err(&tiny) == CTTP_ENOSPC);
}
TEST(custom_method_roundtrip, "core") {
  char const* raw = "PURGE /cache HTTP/1.1\r\nHost: h\r\n\r\n";
  cttp_header fields[8];
  cttp_req req;
  CHECK_RESULT(parse_request(raw, strlen(raw), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_OTHER);
  CHECK_STR(req.token, "PURGE");

  char out[128];
  cttp_writer w;
  cttp_writer_init(&w, out, sizeof out);
  cttp_head head = {.method = CTTP_M_OTHER, .token = req.token, .target = req.target};
  CHECK(cttp_head_put(&w, &head));
  out[cttp_writer_len(&w)] = '\0';

  cttp_req again;
  CHECK_RESULT(parse_request(out, cttp_writer_len(&w), &again, fields, 8), CTTP_OK);
  CHECK_STR(again.token, "PURGE");
  CHECK_STR(again.target, "/cache");
}
TEST(head_only, "core") {
  char buf[256];
  cttp_writer w;
  cttp_writer_init(&w, buf, sizeof buf);
  cttp_head head =
    {.status = 200, .content_type = CTTP_LIT("text/plain"), .len = 1234, .flags = CTTP_H_HEAD};
  CHECK(cttp_head_put(&w, &head));

  cttp_header fields[8];
  cttp_res res;
  CHECK_RESULT(parse_response(buf, cttp_writer_len(&w), &res, fields, 8), CTTP_OK);
  CHECK(res.body.kind == CTTP_BODY_LENGTH);
  CHECK(res.body.len == 1234);
  cttp_res_skip_body(&res);
  CHECK(res.body.kind == CTTP_BODY_NONE);
}
TEST(method_queries, "core") {
  CHECK(cttp_method_is_idempotent(CTTP_M_GET));
  CHECK(cttp_method_is_idempotent(CTTP_M_DELETE));
  CHECK(!cttp_method_is_idempotent(CTTP_M_POST));
  CHECK(cttp_method_allows_body(CTTP_M_PATCH));
  CHECK(!cttp_method_allows_body(CTTP_M_GET));
  CHECK_STR(cttp_method_name(CTTP_M_CONNECT), "CONNECT");
  CHECK(cttp_method_of(CTTP_LIT("delete")) == CTTP_M_OTHER);
  CHECK(cttp_method_of(CTTP_LIT("DELETE")) == CTTP_M_DELETE);
  CHECK_STR(cttp_result_name(CTTP_EPROTO), "CTTP_EPROTO");
}

TEST(error_names, "core") {
  cttp_str names[11];
  for (unsigned r = 0; r <= 10; r++) {
    names[r] = cttp_result_name((cttp_result)r);
    CHECK(names[r].len > 5);
    CHECK(memcmp(names[r].data, "CTTP_", 5) == 0);
    for (unsigned k = 0; k < r; k++) CHECK(!cttp_eq(names[r], names[k]));
  }
  CHECK(cttp_result_name((cttp_result)42).len > 0);

  for (unsigned m = 1; m <= 9; m++) {
    cttp_str name = cttp_method_name((cttp_method)m);
    CHECK(name.len > 0);
    CHECK(cttp_method_of(name) == (cttp_method)m);
  }
  CHECK(cttp_method_name(CTTP_M_OTHER).len == 0);

  CHECK_STR(cttp_reason(100), "Continue");
  CHECK_STR(cttp_reason(200), "OK");
  CHECK_STR(cttp_reason(204), "No Content");
  CHECK_STR(cttp_reason(301), "Moved Permanently");
  CHECK_STR(cttp_reason(400), "Bad Request");
  CHECK_STR(cttp_reason(404), "Not Found");
  CHECK_STR(cttp_reason(500), "Internal Server Error");
  cttp_str unknown = cttp_reason(599);
  CHECK(unknown.len == 0 && unknown.data == CTTP_NULL);

  CHECK_STR(cttp_s("hello"), "hello");
  CHECK(cttp_eq(CTTP_LIT("a"), CTTP_LIT("a")));
  CHECK(!cttp_eq(CTTP_LIT("a"), CTTP_LIT("A")));
  CHECK(cttp_eq_ci(CTTP_LIT("Host"), CTTP_LIT("host")));
  CHECK(!cttp_eq_ci(CTTP_LIT("Host"), CTTP_LIT("hosu")));
  CHECK_STR(cttp_trim(CTTP_LIT("  x \t")), "x");
  CHECK(cttp_lower('A') == 'a');
  CHECK(cttp_lower('z') == 'z');
  CHECK(cttp_is_token(CTTP_LIT("X-Test")));
  CHECK(!cttp_is_token(CTTP_LIT("X Test")));
}

TEST(body_eof_none, "core") {
  cttp_body eof = {.kind = CTTP_BODY_EOF};
  cttp_body_decoder dec;
  cttp_str span;
  size_t used = 0;

  cttp_body_init(&dec, &eof);
  CHECK_RESULT(cttp_body_next(&dec, "abc", 3, &used, &span), CTTP_OK);
  CHECK(used == 3 && span.len == 3 && memcmp(span.data, "abc", 3) == 0);
  CHECK_RESULT(cttp_body_next(&dec, "de", 2, &used, &span), CTTP_OK);
  CHECK(used == 2 && span.len == 2 && memcmp(span.data, "de", 2) == 0);
  CHECK_RESULT(cttp_body_next(&dec, "", 0, &used, &span), CTTP_NEED_MORE);
  CHECK(used == 0);

  cttp_body none = {.kind = CTTP_BODY_NONE};
  cttp_body_init(&dec, &none);
  CHECK_RESULT(cttp_body_next(&dec, "x", 1, &used, &span), CTTP_EDONE);
  CHECK(used == 0 && span.len == 0);

  cttp_body chunked = {.kind = CTTP_BODY_CHUNKED};
  cttp_body_init(&dec, &chunked);
  char const* body = "1\r\na\r\n0\r\n\r\nNEXT";
  size_t at = 0;
  CHECK_RESULT(cttp_body_next(&dec, body, strlen(body), &used, &span), CTTP_OK);
  at += used;
  CHECK(span.len == 1 && span.data[0] == 'a');
  CHECK_RESULT(cttp_body_next(&dec, body + at, strlen(body) - at, &used, &span), CTTP_EDONE);
  at += used;
  CHECK(at == 11);
  CHECK(strncmp(body + at, "NEXT", 4) == 0);
  CHECK_RESULT(cttp_body_next(&dec, body + at, 4, &used, &span), CTTP_EDONE);
  CHECK(used == 0);
}

TEST(head_limits, "core") {
  cttp_header fields[8];
  cttp_req req;
  char raw[128];

  char const* tail = " / HTTP/1.1\r\n\r\n";
  memset(raw, 'M', 32);
  memcpy(raw + 32, tail, strlen(tail) + 1);
  CHECK_RESULT(parse_request(raw, 32 + strlen(tail), &req, fields, 8), CTTP_OK);
  CHECK(req.token.len == 32);
  memset(raw, 'M', 33);
  memcpy(raw + 33, tail, strlen(tail) + 1);
  CHECK_RESULT(parse_request(raw, 33 + strlen(tail), &req, fields, 8), CTTP_EPROTO);

  char const* one = "X / HTTP/1.1\r\n\r\n";
  CHECK_RESULT(parse_request(one, strlen(one), &req, fields, 8), CTTP_OK);
  CHECK(req.method == CTTP_M_OTHER);
  CHECK_STR(req.token, "X");

  char const* bad_minor = "GET / HTTP/1.x\r\n\r\n";
  CHECK_RESULT(parse_request(bad_minor, strlen(bad_minor), &req, fields, 8), CTTP_EPROTO);
  char const* short_version = "GET / HTTP/\r\n\r\n";
  CHECK_RESULT(parse_request(short_version, strlen(short_version), &req, fields, 8), CTTP_EPROTO);
  char const* http2 = "GET / HTTP/2.0\r\n\r\n";
  CHECK_RESULT(parse_request(http2, strlen(http2), &req, fields, 8), CTTP_EUNSUPPORTED);

  static char big[CTTP_HEAD_BYTES_DEFAULT];
  memset(big, 'a', sizeof big);
  req.fields = fields;
  req.field_cap = 8;
  CHECK_RESULT(cttp_req_parse(&req, big, CTTP_HEAD_BYTES_DEFAULT - 1), CTTP_NEED_MORE);
  CHECK_RESULT(cttp_req_parse(&req, big, CTTP_HEAD_BYTES_DEFAULT), CTTP_ELIMIT);
}

TEST(scan_edges, "core") {
  for (size_t pad = 0; pad < 24; pad++) {
    char raw[160];
    size_t at = (size_t)snprintf(raw, sizeof raw, "GET / HTTP/1.1\r\nX-");
    for (size_t i = 0; i < pad; i++) raw[at++] = 'p';
    int tail = snprintf(raw + at, sizeof raw - at, ": a\tb\tc\r\n\r\n");
    CHECK(tail > 0);
    at += (size_t)tail;

    cttp_header fields[8];
    cttp_req req;
    CHECK_RESULT(parse_request(raw, at, &req, fields, 8), CTTP_OK);
    CHECK(req.field_count == 1);
    CHECK(fields[0].value.len == 5);
    if (fields[0].value.len == 5) CHECK(memcmp(fields[0].value.data, "a\tb\tc", 5) == 0);
  }

  char const* heads[] = {
    "HTTP/1.1 200 OK\r\n\r\n",
    "HTTP/1.1 200 \r\n\r\n",
    "HTTP/1.1 204\r\n\r\n",
    "HTTP/1.1 200 OK\r\nA: b\r\n\r\n",
    "HTTP/1.0 200 OK\r\nA: b\r\n\r\n",
  };
  for (size_t i = 0; i < sizeof heads / sizeof heads[0]; i++) {
    cttp_header fields[8];
    cttp_res res;
    CHECK_RESULT(parse_response(heads[i], strlen(heads[i]), &res, fields, 8), CTTP_OK);
    CHECK(res.status == 200 || res.status == 204);
    CHECK(res.head_len == strlen(heads[i]));
  }
}

static void fields_case(cttp_header* fields, cttp_str value) {
  fields[0].name = CTTP_LIT(":method");
  fields[0].value = CTTP_LIT("GET");
  fields[1].name = CTTP_LIT(":scheme");
  fields[1].value = CTTP_LIT("http");
  fields[2].name = CTTP_LIT(":path");
  fields[2].value = CTTP_LIT("/x");
  fields[3].name = CTTP_LIT("x-test");
  fields[3].value = value;
}

TEST(field_values_reject_controls, "core") {
  cttp_header fields[4];
  cttp_req req;
  char split[8] = {'a', '\r', '\n', 'b', '\0', 'c', '\177', 'e'};

  fields_case(fields, CTTP_LIT("ok"));
  req = (cttp_req){.fields = fields, .field_count = 4, .field_cap = 4};
  CHECK_RESULT(cttp_req_from_fields(&req), CTTP_OK);
  CHECK_STR(req.path, "/x");
  CHECK(req.method == CTTP_M_GET);

  fields_case(fields, (cttp_str){.data = split, .len = 3});
  req = (cttp_req){.fields = fields, .field_count = 4, .field_cap = 4};
  CHECK_RESULT(cttp_req_from_fields(&req), CTTP_EPROTO);

  fields_case(fields, (cttp_str){.data = split + 3, .len = 3});
  req = (cttp_req){.fields = fields, .field_count = 4, .field_cap = 4};
  CHECK_RESULT(cttp_req_from_fields(&req), CTTP_EPROTO);

  fields_case(fields, (cttp_str){.data = split + 6, .len = 2});
  req = (cttp_req){.fields = fields, .field_count = 4, .field_cap = 4};
  CHECK_RESULT(cttp_req_from_fields(&req), CTTP_EPROTO);

  fields_case(fields, CTTP_LIT("a\tb"));
  req = (cttp_req){.fields = fields, .field_count = 4, .field_cap = 4};
  CHECK_RESULT(cttp_req_from_fields(&req), CTTP_OK);
}
