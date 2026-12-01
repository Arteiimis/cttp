# Baseline

Numbers from one machine (Ryzen 7 5800H, Windows 11, clang 23.1.6, `-O3` via `xmake f -m release`). They exist to measure deltas, not to rank cttp against other libraries. Absolute req/s is machine-bound: only ratios and per-request cost travel.

```sh
xmake f -m release
xmake
xmake run bench_parse
xmake run bench_server
```

`bench_server` drives the real server over loopback from the same thread, so it measures per-request cost rather than the machine's ceiling. It prints `req/s` and `us/req`, then the server's own counters: `poll`/`recv`/`sendv` calls per request, replies per request, bytes compacted per request. The counters are the deterministic part of every table below. Throughput on this box moves by 10-30% between runs, so treat req/s as indicative and trust the call counts.

## The floor: one loopback send

A standalone probe (150-byte sends, 32 per burst, then drain) measured **14.3 us per send**, 16.2 us for a send+recv pair, unchanged by `TCP_NODELAY` or by a two-buffer `WSASend`. `WSAPoll` on one socket costs 1.5 us. Parsing a request costs about 0.4 us. Server throughput is therefore set by the number of socket calls, not by parser speed.

## Socket calls per request

For `conns` connections carrying `depth` requests each, with a reply batch of at most 16:

```
calls/request = (1 poll + conns * recv + conns * ceil(depth / 16) * sendv) / (conns * depth)
```

Measured against the counters it is exact:

| shape | model | counters |
| --- | ---: | ---: |
| 1 conn, depth 1 | 3.000 | 3.000 |
| 1 conn, depth 8 | 0.375 | 0.375 |
| 1 conn, depth 32 | 0.125 | 0.125 |
| 4 conns, depth 16 | 0.141 | 0.141 |
| 16 conns, depth 8 | 0.258 | 0.258 |
| 16 conns, depth 32 | 0.096 | 0.096 |

Everything else about the server is small next to this. Sixteen connections at depth 8 spend 2.7x the calls per request of one connection at depth 32, so no loop arrangement makes them equal: the difference is how many requests are in flight per socket.

## Core parser

| benchmark | start of round 1 | one-pass fields | single-pass head, wide scan |
| --- | ---: | ---: | ---: |
| `request_parse` 8 headers (284 B) | 562.9 ns | 380-396 ns | **132-133 ns** |
| `request_parse` 31 headers (745 B) | 1566.4 ns | 787-828 ns | **326-331 ns** |
| `request_parse` bare request line (46 B) | — | — | **18.7 ns** |
| `head_scan` 8 headers | 129.0 ns | 46.3 ns | 46.3 ns |
| `head_scan` 32 headers | 370.0 ns | 143.0 ns | 143.0 ns |
| `header_next` for `host` (32 headers) | 12.0 ns | 11.8 ns | 11.8 ns |
| chunked decode, 16 KiB | 326 GB/s | 324 GB/s | 322 GB/s |
| `write_response` 4 headers | 60.8 ns | 59.7 ns | 60.3 ns |
| `format_http_date` | 21.1 ns | 21.3 ns | 21.0 ns |

Three changes, each measured on its own:

1. A field line used to be walked five times (terminator, colon, token check, trim, value check). It became one pass that finds the terminator, splits at the colon, validates both halves and trims the value as it goes, with the byte rules shared through `src/cttp_chars.h` instead of restated per file. 495 -> 380 ns.
2. `cttp_request_parse` no longer calls `cttp_head_scan` first: the head ends where the empty line is, so parsing finds it while validating. The request line and the version are checked in the same pass, framing classification happens on each field while it is still in cache, and only the body struct is zeroed instead of the whole result. 380 -> 176 ns.
3. The scan of a field value or a request target is now sixteen bytes at a time (SSE2 where the target has it, the word-at-a-time path otherwise) with a single mask that covers both "the stop byte" and "a byte the rule forbids", and the name scan uses a 256-byte token table. 176 -> 133 ns.

Chunked decode reports hundreds of GB/s because it copies nothing: it walks the chunk framing and hands back slices of the input.

Chunked decode reports hundreds of GB/s because it copies nothing: it walks the chunk framing and hands back slices of the input.

## External comparison: picohttpparser

cttp is ahead on every input in this section, including the two the bench measures. picohttpparser is not vendored. It is fetched into a scratch directory, compiled with the same compiler and flags, and run in the same process as cttp, so both see identical input and identical code generation:

```sh
dir="$TEMP/cttp-parser-compare" && mkdir -p "$dir"
curl -sL -o "$dir/picohttpparser.c" https://raw.githubusercontent.com/h2o/picohttpparser/master/picohttpparser.c
curl -sL -o "$dir/picohttpparser.h" https://raw.githubusercontent.com/h2o/picohttpparser/master/picohttpparser.h
clang -std=c23 -O3 -DNDEBUG -Iinclude -I"$dir" -o "$dir/cmp.exe" "$dir/cmp.c" "$dir/picohttpparser.c" src/cttp_*.c
"$dir/cmp.exe"
```

`cmp.c` is a throwaway harness (it lives outside the repo) that builds the same two requests as `bench_parse.c` and times `phr_parse_request` against `cttp_request_parse`: warm-up, 500k and 300k iterations, three rounds, same `timespec_get` clock. Inputs are 284 B with 8 headers and 745 B with 31 headers — the bench labels call the second one "32 headers" because it counts the request line's Host plus thirty X-Header lines, and both parsers report the same 31, so neither is skipping traversal.

| parser | 8 headers (284 B) | ns/byte | 31 headers (745 B) | ns/byte |
| --- | ---: | ---: | ---: | ---: |
| picohttpparser | 136-138 ns | 0.48 | 396-419 ns | 0.53 |
| cttp | **132-133 ns** | 0.47 | **326-331 ns** | 0.44 |
| ratio | cttp 1.03x faster | | cttp 1.2x faster | |

Before this round the same table read 382 ns against 125 and 818 ns against 391, so cttp was 3.1x and 2.1x behind. Isolating the parts shows where that went, and the answer was not one thing: a bare request line cost cttp 146 ns of prologue against roughly none, and header bytes cost 0.95 ns each against 0.58.

Three more inputs separate the costs that the two request shapes above confuse:

| input | picohttpparser | cttp | |
| --- | ---: | ---: | --- |
| bare request line (46 B) | 32.4 ns | **18.7 ns** | prologue |
| 8 minimal header lines (110 B) | 84.4 ns | **81.3 ns** | per line |
| 8 headers with 48-byte values (486 B) | 165.5 ns | **91.7 ns** | per byte |

### What the gap is made of

Fitting both sizes separates a fixed prologue from the per-byte cost over the 461 extra header bytes:

| | fixed prologue | per header byte |
| --- | ---: | ---: |
| picohttpparser | ~0 ns | 0.58 ns |
| cttp | ~146 ns | 0.95 ns |

At that point the larger half of the gap was the fixed cost: about 146 ns before the first header byte was examined, of which `cttp_head_scan` was 46 ns.

The per-byte side is 1.6x pico's. The byte rules cost what a byte-at-a-time compare chain costs, and a word-at-a-time scan costs an order of magnitude less per byte:

| rule | cost |
| --- | ---: |
| `cttp_str_is_field_content`, 11 B | 9.0 ns (0.82 ns/byte) |
| `cttp_str_is_target`, 28 B | 19.5 ns (0.67 ns/byte) |
| `cttp_str_is_token`, 11 B | 7.6 ns (0.70 ns/byte) |
| `cttp_head_scan`, 284 B (word at a time) | 46.1 ns (0.16 ns/byte) |

pico reaches 0.58 ns/byte with the same trick: four-byte unrolled scans plus a `memchr` fast path, and a single ranged compare for the printable-ASCII test.

### What the comparison does and does not say

picohttpparser finds structure: method, target and header spans, with CTL bytes rejected. It does no framing (no `Transfer-Encoding`/`Content-Length` conflict, no chunked decision), no keep-alive decision, no target split, and it accepts obsolete line folding. cttp does all of that inside the same call. So the ratio is not "cttp is 3x worse at the same job"; it is "cttp pays 3x for a superset that includes what the server needs".

What it does say is where to look: the fixed prologue (146 ns, of which only 46 ns is the head scan) is worth more than the entire per-byte difference on an 8-header request.

llhttp was the other candidate and is not measured: its releases carry no pre-generated C (the sources are produced from `llhttp.ts` at build time), so one data point would cost a TypeScript toolchain on the machine. Deferred, not forgotten.

## Server, loopback

| benchmark | before batching | batch of 8 | batch of 16 |
| --- | ---: | ---: | ---: |
| 1 conn, depth 1 | 25.9k | 26-33k | 25-32k |
| 1 conn, depth 8 | — | 240k | 190-230k |
| 1 conn, depth 32 | 57.4k | 376k | **404-474k** |
| 4 conns, depth 16 | 58.1k | 321k | 278-357k |
| 16 conns, depth 8 | 53.5k | 253k | 169-213k |
| 16 conns, depth 32 | — | 283k | **371-425k** |
| round trip p50 | 35.3 us | 30.2 us | 30-36 us |

Ranges are across runs, not across configurations: the two shapes whose call count halved (1 conn depth 32 and 16 conns depth 32) win clearly even inside that noise, while the shapes whose call count did not change stay put or move only with the machine. Depth 1 is three syscalls per request and cannot benefit from batching at all, which is why it sits at 30 us per request no matter what the library does.

## Large responses

64 KiB response body, static buffer, still one scatter/gather send with no copy:

| shape | throughput (median of three runs) |
| --- | ---: |
| 1 conn, depth 1 | 362 MiB/s |
| 4 conns, depth 2 | 355 MiB/s |
| 4 conns, depth 8 | 296 MiB/s |

The single-connection shape is the noisiest row in this document, moving between 34 and 362 MiB/s across runs; the two multi-connection shapes hold within 10%. The same generator against the same server measured 472 MiB/s at 4x8 when the client ran in its own process, so the in-process client is a co-bottleneck at this size. The library path is not: 64 KiB in roughly 130 us of server CPU is a few hundred MiB/s of payload, which is what this loopback charges for the copy into the kernel in the first place.

## Bugs the benchmarks found

- A connection could park on write interest forever: `want_write` was set when a flush went partial and was cleared only on a later flush attempt, while a batch that is not full is flushed only when input runs out. A slow reader on a 64 KiB body reproduced it as four dead connections and 400k empty polls. Fixed in `conn_after_flush`; `tests/test_server.c::test_slow_reader` covers the resume-without-duplication behaviour, though it cannot reproduce the park itself because Windows loopback accepts a 1 MiB send in one call.
- A benchmark client that stops reading when its buffer fills looks exactly like a server stall. Size the client buffer for a whole response plus the head, and never treat "no progress" as a server bug before checking that.

## What changed

1. `cttp_head_scan` walks a machine word at a time and jumps to the next CR with `__builtin_ctzll`, instead of testing one byte per iteration.
2. `scan_framing` dispatches on the header name length first, so a header that does not matter costs one compare instead of four case-insensitive ones.
3. Field parsing is one pass per line instead of five.
6. `cttp_request_parse` does not call `cttp_head_scan` at all any more: the head ends at the empty line, which the field loop finds anyway, so the scan was a second pass over bytes that were about to be walked again. A bare request line costs 18.7 ns where picohttpparser charges 32.4, because the prologue is now one pass with no separate terminator search.
7. Field values, request targets and the status line are scanned sixteen bytes at a time with SSE2 (a machine word at a time where the target has no SSE2), using **one** mask that covers both the stop byte and every byte the rule forbids. The token set is a 256-byte table. Field-content went from 0.8 ns/byte to about 0.19.
8. Framing classification happens while each field is parsed, so the header records are read once instead of twice, and only the body struct is zeroed instead of the whole result.
4. Replies are queued and written up to 16 per `sendv`. Order is preserved because a batch is a list of (head, body) pairs and the iovecs follow it; a response that closes the connection flushes the batch and stops.
5. The receive buffer is no longer compacted per message: a cursor advances over it and it slides back only between messages, after the batch is on the wire. That is what keeps a borrowed response body valid until it is sent, so batching costs no copy.

## Next

- Depth-1 traffic is three syscalls per request and cannot improve without batching across requests the client has not sent yet. Nothing in the library can fix that; it is the shape of the loopback.
- cttp now leads picohttpparser on every shape measured, so the next gain has to come from somewhere picohttpparser never goes: the name scan is the last per-byte loop that is not word-at-a-time (a 256-byte table lookup per byte, about 0.3 ns/byte over roughly a third of the header bytes). A token check that works on a machine word would need a different encoding of the token set.
- The status line still goes through `find_cr` plus `parse_status_line`; only the request path is tuned, which is the right order but worth remembering if a client ever matters.
- llhttp remains unmeasured; it needs a TypeScript build step to produce its C.
