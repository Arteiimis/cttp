#include <stddef.h>

#include "cttp/cttp.h"

#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFu
static_assert(sizeof(cttp_str) == 16, "cttp_str size");
static_assert(offsetof(cttp_str, data) == 0, "cttp_str.data");
static_assert(offsetof(cttp_str, len) == 8, "cttp_str.len");
static_assert(sizeof(cttp_header) == 32, "cttp_header size");
static_assert(offsetof(cttp_header, name) == 0, "cttp_header.name");
static_assert(offsetof(cttp_header, value) == 16, "cttp_header.value");
static_assert(sizeof(cttp_body) == 16, "cttp_body size");
static_assert(offsetof(cttp_body, kind) == 0, "cttp_body.kind");
static_assert(offsetof(cttp_body, len) == 8, "cttp_body.len");
static_assert(sizeof(cttp_head) == 136, "cttp_head size");
static_assert(offsetof(cttp_head, status) == 0, "cttp_head.status");
static_assert(offsetof(cttp_head, reason) == 8, "cttp_head.reason");
static_assert(offsetof(cttp_head, method) == 24, "cttp_head.method");
static_assert(offsetof(cttp_head, token) == 32, "cttp_head.token");
static_assert(offsetof(cttp_head, target) == 48, "cttp_head.target");
static_assert(offsetof(cttp_head, authority) == 64, "cttp_head.authority");
static_assert(offsetof(cttp_head, content_type) == 80, "cttp_head.content_type");
static_assert(offsetof(cttp_head, len) == 96, "cttp_head.len");
static_assert(offsetof(cttp_head, fields) == 104, "cttp_head.fields");
static_assert(offsetof(cttp_head, field_count) == 112, "cttp_head.field_count");
static_assert(offsetof(cttp_head, date) == 120, "cttp_head.date");
static_assert(offsetof(cttp_head, flags) == 128, "cttp_head.flags");
static_assert(sizeof(cttp_req) == 128, "cttp_req size");
static_assert(offsetof(cttp_req, fields) == 0, "cttp_req.fields");
static_assert(offsetof(cttp_req, field_cap) == 8, "cttp_req.field_cap");
static_assert(offsetof(cttp_req, field_count) == 16, "cttp_req.field_count");
static_assert(offsetof(cttp_req, method) == 24, "cttp_req.method");
static_assert(offsetof(cttp_req, token) == 32, "cttp_req.token");
static_assert(offsetof(cttp_req, target) == 48, "cttp_req.target");
static_assert(offsetof(cttp_req, path) == 64, "cttp_req.path");
static_assert(offsetof(cttp_req, query) == 80, "cttp_req.query");
static_assert(offsetof(cttp_req, body) == 96, "cttp_req.body");
static_assert(offsetof(cttp_req, minor) == 112, "cttp_req.minor");
static_assert(offsetof(cttp_req, flags) == 116, "cttp_req.flags");
static_assert(offsetof(cttp_req, head_len) == 120, "cttp_req.head_len");
static_assert(sizeof(cttp_res) == 80, "cttp_res size");
static_assert(offsetof(cttp_res, fields) == 0, "cttp_res.fields");
static_assert(offsetof(cttp_res, field_cap) == 8, "cttp_res.field_cap");
static_assert(offsetof(cttp_res, field_count) == 16, "cttp_res.field_count");
static_assert(offsetof(cttp_res, status) == 24, "cttp_res.status");
static_assert(offsetof(cttp_res, reason) == 32, "cttp_res.reason");
static_assert(offsetof(cttp_res, body) == 48, "cttp_res.body");
static_assert(offsetof(cttp_res, minor) == 64, "cttp_res.minor");
static_assert(offsetof(cttp_res, flags) == 68, "cttp_res.flags");
static_assert(offsetof(cttp_res, head_len) == 72, "cttp_res.head_len");
static_assert(sizeof(cttp_message) == 176, "cttp_message size");
static_assert(offsetof(cttp_message, head) == 0, "cttp_message.head");
static_assert(offsetof(cttp_message, body) == 136, "cttp_message.body");
static_assert(offsetof(cttp_message, source) == 152, "cttp_message.source");
static_assert(offsetof(cttp_message, flags) == 168, "cttp_message.flags");
static_assert(sizeof(cttp_source) == 16, "cttp_source size");
static_assert(offsetof(cttp_source, ctx) == 0, "cttp_source.ctx");
static_assert(offsetof(cttp_source, read) == 8, "cttp_source.read");
#endif
