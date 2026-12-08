#include <nghttp2/nghttp2.h>

#include "bench.h"
#include "harness.h"

BENCH_IMPL("nghttp2")

static size_t inflate_block(nghttp2_hd_inflater* inflater, char const* raw, size_t len) {
  size_t off = 0;
  size_t fields = 0;
  while (off < len) {
    nghttp2_nv nv;
    int flags = 0;
    ssize_t const used = nghttp2_hd_inflate_hd2(
      inflater,
      &nv,
      &flags,
      (uint8_t const*)raw + off,
      len - off,
      off + (len - off) == len ? 1 : 0
    );
    if (used < 0) { return 0; }
    off += (size_t)used;
    if ((flags & NGHTTP2_HD_INFLATE_EMIT) != 0) { fields++; }
    if ((flags & NGHTTP2_HD_INFLATE_FINAL) != 0 && off == len) { break; }
    if (used == 0 && (flags & NGHTTP2_HD_INFLATE_FINAL) == 0) { return 0; }
  }
  nghttp2_hd_inflate_end_headers(inflater);
  return fields;
}

BENCH("hpack_decode 8 fields", "h2") {
  size_t len = 0;
  size_t count = 0;
  char const* raw = bench_hpack_block(&len, &count);
  nghttp2_hd_inflater* inflater = 0;
  if (nghttp2_hd_inflate_new(&inflater) != 0) {
    bench_fail("nghttp2 could not start an inflater");
    return;
  }
  size_t const iters = bench_iters();
  size_t decoded = 0;
  for (size_t i = 0; i < iters; i++) {
    size_t const got = inflate_block(inflater, raw, len);
    if (got == 0) {
      bench_fail("nghttp2 rejected the block");
      nghttp2_hd_inflate_del(inflater);
      return;
    }
    decoded += got;
  }
  nghttp2_hd_inflate_del(inflater);
  if (decoded != iters * count) { bench_fail("nghttp2 decoded a different number of fields"); }
  bench_count(iters, iters * len);
}
