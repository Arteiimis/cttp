#include <stdio.h>
#include <string.h>

#include "cttp/h2.h"

#include "bench.h"
#include "harness.h"

BENCH_IMPL("cttp")

static char TABLE[4096];
static char ARENA[8192];
static cttp_header FIELDS[32];

BENCH("hpack_decode 8 fields", "h2") {
  size_t len = 0;
  size_t count = 0;
  char const* raw = bench_hpack_block(&len, &count);
  size_t const iters = bench_iters();
  size_t decoded = 0;
  for (size_t i = 0; i < iters; i++) {
    cttp_h2_hpack hp;
    cttp_h2_hpack_init(&hp, TABLE, sizeof TABLE);
    cttp_h2_hpack_ctx ctx = {
      .hp = &hp,
      .block = {.data = raw, .len = len},
      .fields = FIELDS,
      .field_cap = 32,
      .arena = ARENA,
      .arena_cap = sizeof ARENA,
    };
    if (cttp_h2_hpack_get(&ctx) != CTTP_OK) {
      bench_fail("hpack_get rejected the block");
      return;
    }
    decoded += ctx.field_count;
  }
  if (decoded != iters * count) { bench_fail("hpack_get decoded a different number of fields"); }
  bench_count(iters, iters * len);
}

BENCH("h2_frame_next 8 frames", "h2") {
  size_t len = 0;
  size_t count = 0;
  char const* raw = bench_frames(&len, &count);
  size_t const iters = bench_iters();
  size_t decoded = 0;
  for (size_t i = 0; i < iters; i++) {
    size_t off = 0;
    while (off < len) {
      cttp_h2_frame frame;
      size_t used = 0;
      if (cttp_h2_frame_next(raw + off, len - off, 16384, &frame, &used) != CTTP_OK) {
        bench_fail("frame_next rejected the frames");
        return;
      }
      off += used;
      decoded++;
    }
  }
  if (decoded != iters * count) { bench_fail("frame_next read a different number of frames"); }
  bench_count(iters, iters * len);
}
