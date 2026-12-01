# Baseline

Numbers from one machine (Windows 11, clang 23.1.6, `-O3` via `xmake f -m release`), taken with `xmake run bench_parse` and `xmake run bench_server`. They exist to measure deltas, not to rank cttp against other libraries.

```sh
xmake f -m release
xmake
xmake run bench_parse
xmake run bench_server
```

## The floor: one loopback send

A standalone probe (150-byte sends, 32 per burst, then drain) measured **14.3 us per send**, 16.2 us for a send+recv pair, unchanged by `TCP_NODELAY` and by using `WSASend` with two buffers. `WSAPoll` on one socket costs 1.5 us. On this machine the socket call, not the parser, decides server throughput: every avoided syscall is worth about 14 us.

## Core parser

| benchmark | before | after | delta |
| --- | --- | --- | --- |
| `head_scan`, 8 headers (284 B) | 129.0 ns | 46.3 ns | 2.8x |
| `head_scan`, 32 headers (745 B) | 370.0 ns | 143.7 ns | 2.6x |
| `request_parse`, 8 headers | 562.9 ns | 498.7 ns | 1.13x |
| `request_parse`, 32 headers | 1566.4 ns | 1292.3 ns | 1.21x |
| `header_next` for `host` (32 headers) | 12.0 ns | 11.8 ns | 1.02x |
| chunked decode, 16 KiB | 326 GB/s | 324 GB/s | unchanged |
| `write_response`, 4 headers | 60.8 ns | 59.7 ns | 1.02x |
| `format_http_date` | 21.1 ns | 21.3 ns | unchanged |

Chunked decode reports hundreds of GB/s because it copies nothing: it walks the chunk framing and hands back slices of the input.

## Server, loopback, one thread driving both ends

| benchmark | before | after | delta |
| --- | --- | --- | --- |
| 1 conn, depth 1 | 25.9k req/s (38.7 us) | 24.5k req/s (40.8 us) | unchanged |
| 1 conn, depth 32 | 57.4k req/s (17.4 us) | **287.0k req/s (3.5 us)** | 5.0x |
| 4 conns, depth 16 | 58.1k req/s (17.2 us) | 243.4k req/s (4.1 us) | 4.2x |
| 16 conns, depth 8 | 53.5k req/s (18.7 us) | 211.4k req/s (4.7 us) | 3.9x |
| round trip p50 | 35.3 us | 34.8 us | unchanged |

Depth 1 and round-trip latency are unchanged by design: one request in flight still needs one send and one recv, and that pair costs 35 us on this loopback.

## What changed

1. `cttp_head_scan` walks a machine word at a time and jumps straight to the next CR with `__builtin_ctzll`, instead of testing one byte per iteration.
2. `scan_framing` dispatches on the header name length first, so a header that does not matter costs one compare instead of four case-insensitive ones.
3. The server queues replies and writes up to eight of them with a single scatter/gather send, instead of one send per response. Order is preserved because the batch is a list of (head, body) pairs and the iovecs follow that list.
4. Input is no longer compacted per message: the parse cursor advances over the buffer and the buffer is slid back only between messages, once the batch is on the wire. That is also what keeps a borrowed response body valid until it is sent, so batching costs no copy.

## Next

- `request_parse` still spends about 500 ns on eight headers, spread over five passes per field (line end, colon, token check, trim, value check). Fusing them into two passes is the next 1.5-2x.
- 16 connections at depth 8 are slower than one at depth 32: each connection pays its own batch and its own poll slot. Batching across connections inside one poll iteration is the next server step.
