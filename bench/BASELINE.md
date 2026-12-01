# Baseline

Ryzen 7 5800H, Windows 11, clang 23.1.6, `-O3` (`xmake f -m release`). Medians of three runs. Absolute `req/s` is machine-bound; ratios and per-request cost are the parts that travel.

```sh
xmake f -m release
xmake
xmake run bench_parse
xmake run bench_server
```

`bench_server` drives the real server over loopback from the same thread and prints, per shape, `req/s`, `us/req`, and the server's counters: `poll`/`recv`/`sendv` calls per request, replies per request, bytes compacted per request. The counters are deterministic; throughput moves 10-30% between runs.

## Socket calls per request

One loopback send costs 14.3 us on this machine (16.2 us for a send+recv pair, 1.5 us for `WSAPoll`), while parsing a request costs about 0.13 us. Throughput is set by the call count:

```
calls/request = (1 poll + conns * recv + conns * ceil(depth / 16) * sendv) / (conns * depth)
```

| shape | model | counters |
| --- | ---: | ---: |
| 1 conn, depth 1 | 3.000 | 3.000 |
| 1 conn, depth 8 | 0.375 | 0.375 |
| 1 conn, depth 32 | 0.125 | 0.125 |
| 4 conns, depth 16 | 0.141 | 0.141 |
| 16 conns, depth 8 | 0.258 | 0.258 |
| 16 conns, depth 32 | 0.096 | 0.096 |

## Core parser

| benchmark | ns/op |
| --- | ---: |
| `request_parse` request line only (46 B) | 19 |
| `request_parse` 8 headers (284 B) | 133 |
| `request_parse` 8 headers, 48-byte values (486 B) | 92 |
| `request_parse` 31 headers (745 B) | 326 |
| `header_next` for `host` over 31 headers | 11.6 |
| `head_scan` 8 headers / 32 headers | 45 / 141 |
| `write_response` 4 headers | 58 |
| `format_http_date` | 21 |
| chunked decode, 16 KiB | 300-330 GB/s (it copies nothing) |

## Server

| benchmark | req/s | note |
| --- | ---: | --- |
| 1 conn, depth 1 | 25-32k | three syscalls per request, nothing to batch |
| 1 conn, depth 8 | 169-213k | |
| 1 conn, depth 32 | 371-474k | two sends per 32 requests |
| 4 conns, depth 16 | 278-357k | |
| 16 conns, depth 8 | 169-213k | depth 8 per socket, so no batching gain |
| 16 conns, depth 32 | 371-425k | |
| round trip, 1 conn | p50 30-36 us | |

64 KiB response body, static buffer, one scatter/gather send, no copy:

| shape | throughput |
| --- | ---: |
| 1 conn, depth 1 | 362 MiB/s |
| 4 conns, depth 2 | 355 MiB/s |
| 4 conns, depth 8 | 296 MiB/s |

## Against picohttpparser

Not vendored: fetched into a scratch directory, compiled with the same compiler and flags, run in the same process as cttp so both see the same bytes and the same code generation.

```sh
dir="$TEMP/cttp-parser-compare" && mkdir -p "$dir"
curl -sL -o "$dir/picohttpparser.c" https://raw.githubusercontent.com/h2o/picohttpparser/master/picohttpparser.c
curl -sL -o "$dir/picohttpparser.h" https://raw.githubusercontent.com/h2o/picohttpparser/master/picohttpparser.h
clang -std=c23 -O3 -DNDEBUG -Iinclude -I"$dir" -o "$dir/cmp.exe" "$dir/cmp.c" "$dir/picohttpparser.c" src/cttp_*.c
"$dir/cmp.exe"
```

`cmp.c` is a throwaway harness outside the repo: warm-up, 500k/300k/2M iterations, three rounds, `timespec_get`.

| input | picohttpparser | cttp |
| --- | ---: | ---: |
| request line only (46 B) | 32.4 ns | **18.7 ns** |
| 8 minimal headers (110 B) | 84.4 ns | **81.3 ns** |
| 8 headers with 48-byte values (486 B) | 165.5 ns | **91.7 ns** |
| 8 headers (284 B) | 136.1 ns | **133.0 ns** |
| 31 headers (745 B) | 398.8 ns | **328.9 ns** |

picohttpparser finds structure and rejects control bytes; cttp does the same plus framing decisions and the target split, so the numbers compare a superset against a subset. llhttp is not measured: its releases carry no pre-generated C, the sources are produced from `llhttp.ts` at build time.

## Notes

- The single-connection 64 KiB row is the noisiest number here, moving between 34 and 362 MiB/s across runs; the multi-connection rows hold within 10%.
- `bench_server` shares one thread between client and server, so it measures per-request cost, not the machine's ceiling. A separate-process client reached 472 MiB/s on the 4x8 shape where the in-process one reaches 296.
- Non-SSE2 builds are checked by compiling the suite with `-mno-sse2`; the word-at-a-time path must stay green.
