#include "cttp/core.h"

static int hex_value(unsigned char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

void cttp_body_init(cttp_body_decoder* d, cttp_body const* body) {
  *d = (cttp_body_decoder){
    .kind = body->kind,
    .chunk_state = CTTP_CH_SIZE_FIRST,
    .remaining = body->kind == CTTP_BODY_LENGTH ? body->len : 0,
  };
  if (body->kind == CTTP_BODY_NONE) {
    d->done = true;
  } else if (body->kind == CTTP_BODY_EOF) {
    d->remaining = UINT64_MAX;
  }
}

static cttp_result need_more(size_t* consumed, size_t produced) {
  *consumed = produced;
  return CTTP_NEED_MORE;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity, readability-function-size)
static cttp_result chunked_next(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* consumed,
  cttp_str* slice
) {
  size_t i = 0;

  for (;;) {
    switch (dec->chunk_state) {
      case CTTP_CH_SIZE_FIRST:
      case CTTP_CH_SIZE_HEX  : {
        if (i >= len) return need_more(consumed, i);
        int digit = hex_value((unsigned char)data[i]);
        if (digit >= 0) {
          if (dec->remaining > (UINT64_MAX >> 4)) return CTTP_EOVERFLOW;
          dec->remaining = (dec->remaining * 16) + (unsigned)digit;
          dec->chunk_state = CTTP_CH_SIZE_HEX;
          i++;
          continue;
        }
        if (dec->chunk_state == CTTP_CH_SIZE_FIRST) return CTTP_EPROTO;
        dec->chunk_state = CTTP_CH_SIZE_OWS;
        continue;
      }

      case CTTP_CH_SIZE_OWS: {
        if (i >= len) return need_more(consumed, i);
        unsigned char c = (unsigned char)data[i];
        if (c == ' ' || c == '\t') {
          i++;
          continue;
        }
        if (c == ';') {
          dec->chunk_state = CTTP_CH_SIZE_EXT;
          i++;
          continue;
        }
        if (c != '\r') return CTTP_EPROTO;
        dec->chunk_state = CTTP_CH_SIZE_LF;
        i++;
        continue;
      }

      case CTTP_CH_SIZE_EXT: {
        if (i >= len) return need_more(consumed, i);
        unsigned char c = (unsigned char)data[i];
        if (c == '\r') {
          dec->chunk_state = CTTP_CH_SIZE_LF;
          i++;
          continue;
        }
        if (c < 0x20 && c != '\t') return CTTP_EPROTO;
        i++;
        continue;
      }

      case CTTP_CH_SIZE_LF: {
        if (i >= len) return need_more(consumed, i);
        if (data[i] != '\n') return CTTP_EPROTO;
        i++;
        if (dec->remaining == 0) {
          dec->chunk_state = CTTP_CH_TRAILER;
          dec->at_line_start = true;
        } else {
          dec->chunk_state = CTTP_CH_DATA;
        }
        continue;
      }

      case CTTP_CH_DATA: {
        if (dec->remaining == 0) {
          dec->chunk_state = CTTP_CH_DATA_CR;
          continue;
        }
        if (i >= len) return need_more(consumed, i);
        size_t avail = len - i;
        size_t take = avail < dec->remaining ? avail : (size_t)dec->remaining;
        dec->remaining -= take;
        *slice = (cttp_str){.data = data + i, .len = take};
        *consumed = i + take;
        return CTTP_OK;
      }

      case CTTP_CH_DATA_CR: {
        if (i >= len) return need_more(consumed, i);
        if (data[i] != '\r') return CTTP_EPROTO;
        i++;
        dec->chunk_state = CTTP_CH_DATA_LF;
        continue;
      }

      case CTTP_CH_DATA_LF: {
        if (i >= len) return need_more(consumed, i);
        if (data[i] != '\n') return CTTP_EPROTO;
        i++;
        dec->chunk_state = CTTP_CH_SIZE_FIRST;
        dec->remaining = 0;
        continue;
      }

      case CTTP_CH_TRAILER: {
        while (i < len) {
          if (dec->at_line_start) {
            if (data[i] == '\r') {
              if (i + 1 >= len) return need_more(consumed, i);
              if (data[i + 1] != '\n') return CTTP_EPROTO;
              dec->chunk_state = CTTP_CH_DONE;
              dec->done = true;
              *consumed = i + 2;
              return CTTP_EDONE;
            }
            dec->at_line_start = false;
          }
          if (data[i] == '\r') {
            if (i + 1 >= len) return need_more(consumed, i);
            if (data[i + 1] != '\n') return CTTP_EPROTO;
            i += 2;
            dec->at_line_start = true;
            continue;
          }
          if (data[i] == '\n') return CTTP_EPROTO;
          if (++dec->trailer_bytes > CTTP_HEAD_BYTES_DEFAULT) return CTTP_ELIMIT;
          i++;
        }
        return need_more(consumed, i);
      }

      case CTTP_CH_DONE: {
        *consumed = i;
        return CTTP_EDONE;
      }
    }
  }
}

cttp_result
cttp_body_next(cttp_body_decoder* d, char const* data, size_t len, size_t* used, cttp_str* span) {
  if (!d || !used || !span || (!data && len > 0)) return CTTP_EINVAL;

  *used = 0;
  *span = CTTP_NIL;
  if (d->done) return CTTP_EDONE;

  switch (d->kind) {
    case CTTP_BODY_NONE: {
      d->done = true;
      return CTTP_EDONE;
    }

    case CTTP_BODY_EOF: {
      if (len == 0) return CTTP_NEED_MORE;
      *span = (cttp_str){.data = data, .len = len};
      *used = len;
      return CTTP_OK;
    }

    case CTTP_BODY_LENGTH: {
      if (d->remaining == 0) {
        d->done = true;
        return CTTP_EDONE;
      }
      if (len == 0) return CTTP_NEED_MORE;
      size_t take = len < d->remaining ? len : (size_t)d->remaining;
      d->remaining -= take;
      *span = (cttp_str){.data = data, .len = take};
      *used = take;
      return CTTP_OK;
    }

    case CTTP_BODY_CHUNKED: return chunked_next(d, data, len, used, span);
  }
  return CTTP_EPROTO;
}
