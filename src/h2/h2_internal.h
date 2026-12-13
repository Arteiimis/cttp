#ifndef CTTP_H2_INTERNAL_H
#define CTTP_H2_INTERNAL_H

#include "cttp/h2.h"

#if defined(__GNUC__) || defined(__clang__)
  #define H2_LOCAL __attribute__((visibility("hidden")))
#else
  #define H2_LOCAL
#endif

[[nodiscard]] H2_LOCAL bool h2_encode_status(cttp_writer* w, unsigned status);
[[nodiscard]] H2_LOCAL bool h2_encode_field(cttp_writer* w, cttp_str name, cttp_str value);

[[nodiscard]] H2_LOCAL bool
cttp_h2_put_data(cttp_writer* w, uint32_t stream_id, size_t len, bool end_stream);

#endif
