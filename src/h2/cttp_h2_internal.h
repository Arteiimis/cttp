#ifndef CTTP_H2_INTERNAL_H
#define CTTP_H2_INTERNAL_H

#include "cttp/cttp_h2.h"

[[nodiscard]] bool h2_encode_status(cttp_writer* w, unsigned status);
[[nodiscard]] bool h2_encode_field(cttp_writer* w, cttp_str name, cttp_str value);

[[nodiscard]] bool
cttp_h2_put_data(cttp_writer* w, uint32_t stream_id, size_t len, bool end_stream);

#endif
