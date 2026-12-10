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

static bool stop(size_t* consumed, size_t at, cttp_result result, cttp_result* out) {
  *consumed = at;
  *out = result;
  return false;
}

static bool chunk_size(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  int digit = hex_value((unsigned char)data[*at]);
  if (digit >= 0) {
    if (dec->remaining > (UINT64_MAX >> 4)) return stop(consumed, *at, CTTP_EOVERFLOW, out);
    dec->remaining = (dec->remaining * 16) + (unsigned)digit;
    dec->chunk_state = CTTP_CH_SIZE_HEX;
    (*at)++;
    return true;
  }
  if (dec->chunk_state == CTTP_CH_SIZE_FIRST) return stop(consumed, *at, CTTP_EPROTO, out);
  dec->chunk_state = CTTP_CH_SIZE_OWS;
  return true;
}

static bool chunk_ows(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  unsigned char c = (unsigned char)data[*at];
  if (c == ' ' || c == '\t') {
    (*at)++;
    return true;
  }
  if (c == ';') {
    dec->chunk_state = CTTP_CH_SIZE_EXT;
    (*at)++;
    return true;
  }
  if (c != '\r') return stop(consumed, *at, CTTP_EPROTO, out);
  dec->chunk_state = CTTP_CH_SIZE_LF;
  (*at)++;
  return true;
}

static bool chunk_ext(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  unsigned char c = (unsigned char)data[*at];
  if (c == '\r') {
    dec->chunk_state = CTTP_CH_SIZE_LF;
    (*at)++;
    return true;
  }
  if (c < 0x20 && c != '\t') return stop(consumed, *at, CTTP_EPROTO, out);
  (*at)++;
  return true;
}

static bool chunk_size_lf(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  if (data[*at] != '\n') return stop(consumed, *at, CTTP_EPROTO, out);
  (*at)++;
  if (dec->remaining == 0) {
    dec->chunk_state = CTTP_CH_TRAILER;
    dec->at_line_start = true;
  } else {
    dec->chunk_state = CTTP_CH_DATA;
  }
  return true;
}

static bool chunk_data(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_str* slice,
  cttp_result* out
) {
  if (dec->remaining == 0) {
    dec->chunk_state = CTTP_CH_DATA_CR;
    return true;
  }
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  size_t avail = len - *at;
  size_t take = avail < dec->remaining ? avail : (size_t)dec->remaining;
  dec->remaining -= take;
  *slice = (cttp_str){.data = data + *at, .len = take};
  *consumed = *at + take;
  *out = CTTP_OK;
  return false;
}

static bool chunk_data_cr(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  if (data[*at] != '\r') return stop(consumed, *at, CTTP_EPROTO, out);
  (*at)++;
  dec->chunk_state = CTTP_CH_DATA_LF;
  return true;
}

static bool chunk_data_lf(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  if (data[*at] != '\n') return stop(consumed, *at, CTTP_EPROTO, out);
  (*at)++;
  dec->chunk_state = CTTP_CH_SIZE_FIRST;
  dec->remaining = 0;
  return true;
}

static bool trailer_end(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  if (*at + 1 >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
  if (data[*at + 1] != '\n') return stop(consumed, *at, CTTP_EPROTO, out);
  dec->chunk_state = CTTP_CH_DONE;
  dec->done = true;
  *consumed = *at + 2;
  *out = CTTP_EDONE;
  return false;
}

static bool chunk_trailer(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* at,
  size_t* consumed,
  cttp_result* out
) {
  while (*at < len) {
    if (dec->at_line_start) {
      if (data[*at] == '\r') return trailer_end(dec, data, len, at, consumed, out);
      dec->at_line_start = false;
    }
    if (data[*at] == '\r') {
      if (*at + 1 >= len) return stop(consumed, *at, CTTP_NEED_MORE, out);
      if (data[*at + 1] != '\n') return stop(consumed, *at, CTTP_EPROTO, out);
      *at += 2;
      dec->at_line_start = true;
      continue;
    }
    if (data[*at] == '\n') return stop(consumed, *at, CTTP_EPROTO, out);
    if (++dec->trailer_bytes > CTTP_HEAD_BYTES_DEFAULT) {
      return stop(consumed, *at, CTTP_ELIMIT, out);
    }
    (*at)++;
  }
  return stop(consumed, *at, CTTP_NEED_MORE, out);
}

static cttp_result chunked_next(
  cttp_body_decoder* dec,
  char const* data,
  size_t len,
  size_t* consumed,
  cttp_str* slice
) {
  size_t at = 0;
  for (;;) {
    cttp_result out = CTTP_EPROTO;
    bool again = false;
    switch (dec->chunk_state) {
      case CTTP_CH_SIZE_FIRST:
      case CTTP_CH_SIZE_HEX  : again = chunk_size(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_SIZE_OWS  : again = chunk_ows(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_SIZE_EXT  : again = chunk_ext(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_SIZE_LF   : again = chunk_size_lf(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_DATA   : again = chunk_data(dec, data, len, &at, consumed, slice, &out); break;
      case CTTP_CH_DATA_CR: again = chunk_data_cr(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_DATA_LF: again = chunk_data_lf(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_TRAILER: again = chunk_trailer(dec, data, len, &at, consumed, &out); break;
      case CTTP_CH_DONE   : {
        *consumed = at;
        return CTTP_EDONE;
      }
    }
    if (!again) return out;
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
