#include "cttp/cttp.h"

static int hex_value(unsigned char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

void cttp_body_decoder_init(struct cttp_body_decoder* dec, const struct cttp_body_info* info) {
  *dec = (struct cttp_body_decoder){
    .kind = info->kind,
    .chunk_state = CTTP_CH_SIZE_FIRST,
    .remaining = info->kind == CTTP_BODY_LENGTH ? info->length : 0,
  };
  if (info->kind == CTTP_BODY_NONE) {
    dec->done = true;
  } else if (info->kind == CTTP_BODY_EOF) {
    dec->remaining = UINT64_MAX;
  }
}

static enum cttp_result need_more(size_t* consumed, size_t produced) {
  *consumed = produced;
  return CTTP_NEED_MORE;
}

static enum cttp_result chunked_next(
  struct cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* consumed,
  struct cttp_str* slice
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
          dec->remaining = dec->remaining * 16 + (unsigned)digit;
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
        *slice = (struct cttp_str){.data = data + i, .len = take};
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

enum cttp_result cttp_body_next(
  struct cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* consumed,
  struct cttp_str* slice
) {
  if (!dec || !consumed || !slice || (!data && len > 0)) return CTTP_EINVAL;

  *consumed = 0;
  *slice = CTTP_STR_EMPTY;
  if (dec->done) return CTTP_EDONE;

  switch (dec->kind) {
    case CTTP_BODY_NONE: {
      dec->done = true;
      return CTTP_EDONE;
    }

    case CTTP_BODY_EOF: {
      if (len == 0) return CTTP_NEED_MORE;
      *slice = (struct cttp_str){.data = data, .len = len};
      *consumed = len;
      return CTTP_OK;
    }

    case CTTP_BODY_LENGTH: {
      if (dec->remaining == 0) {
        dec->done = true;
        return CTTP_EDONE;
      }
      if (len == 0) return CTTP_NEED_MORE;
      size_t take = len < dec->remaining ? len : (size_t)dec->remaining;
      dec->remaining -= take;
      *slice = (struct cttp_str){.data = data, .len = take};
      *consumed = take;
      return CTTP_OK;
    }

    case CTTP_BODY_CHUNKED: return chunked_next(dec, data, len, consumed, slice);
  }
  return CTTP_EPROTO;
}
