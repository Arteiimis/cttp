#ifndef CTTP_H2_INTERNAL_H
#define CTTP_H2_INTERNAL_H

/* Inside cttp_h2.lib: the two HPACK encoders the head encoder is built from.
   They are not public because nothing outside this archive should compose a
   header block by hand; a caller uses cttp_h2_reply(). */

#include "cttp/cttp_h2.h"

[[nodiscard]] bool h2_encode_status(cttp_writer* w, unsigned status);
[[nodiscard]] bool h2_encode_field(cttp_writer* w, cttp_str name, cttp_str value);

/* A DATA frame head: the payload is written straight behind it, which is what
   keeps a response body zero copy. */
[[nodiscard]] bool
cttp_h2_put_data(cttp_writer* w, uint32_t stream_id, size_t len, bool end_stream);

#endif
