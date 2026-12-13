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
  static_assert(sizeof(cttp_res) == 80, "cttp_res size");
  static_assert(sizeof(cttp_message) == 176, "cttp_message size");
  static_assert(sizeof(cttp_source) == 16, "cttp_source size");
#endif
