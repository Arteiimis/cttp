# Baseline

One machine, one record: Ryzen 7 5800H, Windows 11, clang 23.1.7, `xmake f -m release` (`-O3 -DNDEBUG`), 2026-12-08. `xmake bench --update` merges a run into the record row by row and keeps whichever is faster, so these are the best numbers this machine has produced rather than the last ones. The table below is the block `xmake bench --markdown` prints from [`baseline.json`](baseline.json); pasting it by hand is the only step between the two, and nothing fails when someone forgets.

```sh
xmake f -m release
xmake f --cttp_bench_peers=y     # llhttp, nghttp2 and picohttpparser, pinned
xmake -y bench
xmake bench                      # run, compare with baseline.json, print the tables
xmake bench --check              # fail when a row is 15% slower than the record
xmake bench --update             # lower the record to whatever was faster
```

Absolute numbers are machine-bound: a laptop on battery reports half of this, and a compiler build moves the parsers by 30%. Ratios between implementations measured in the same run, and bytes per operation, are the parts that travel. A cell is the median of five rounds, where each round runs every row once, so a machine that throttles partway through slows every row instead of the ones that came last. `xmake bench --check` compares the fastest round of each row rather than the median, because heat only ever makes a run slower.

## What each row compares

| layer | peers | what the peer does that cttp does not, so the pair is a superset against a subset |
| --- | --- | --- |
| `request_parse`, `res_parse` | picohttpparser, llhttp | the benchmark runs the same bytes through all three; cttp also decides framing (`TE`/`CL`, chunked, keep-alive) and splits the target into path and query in the same pass. It is ahead of picohttpparser on four of these six rows and behind on the two where that extra work has the least to do: `8 minimal headers` by 26 ns and `res_parse` by 29 ns |
| `field_next` | picohttpparser | cttp has a lookup that walks the parsed fields case-insensitively; picohttpparser has none, so its row is the loop a caller writes, comparing names with `memcmp`. Folding case as it compares is what the remaining gap buys: 1.6x over `memcmp` on names that are already lowercase |
| `body_next` | llhttp | cttp decodes the chunked body alone; llhttp parses the request head in front of the same body, which is 50 of 16 400 bytes |
| `hpack_decode` | nghttp2 | cttp implements the literal and static-table forms over caller-provided storage; nghttp2 implements RFC 7541 entire, dynamic table and Huffman included |
| `h2_frame_next`, `h2_put_*` | none | nghttp2 has no frame-level API to compare against, so these rows only track cttp against itself |
| `server`, `connect` | none | `server` drives the real server from the same process over loopback; `--serve` plus `--connect` measure the machine instead of the library |

## The 64 KiB rows

A reply larger than one send costs several `sendv` calls, so `calls/req` there is a note rather than a check: the small-body shapes hold the model exactly (`(1 + conns + conns·ceil(depth/16)) / (conns·depth)`), and the large ones say how far above it they had to go.

## What the numbers do not say

- `server` shares one thread between the client and the server, so it measures per-request cost, not the machine's ceiling. Two processes reach further: `xmake run bench -- --serve=cttp --port=8099` in one shell, `xmake run bench -- --connect=127.0.0.1:8099 --conns=4 --depth=8` in another.
- `MiB/s` rides on the response bytes the server wrote, not on what the client read.
- The recorded `calls/req`, `replies/req` and `copied/req` are the server's own counters. Only cttp exposes them; no peer does, so the comparison there is cttp against itself.
- The 2026-12-03 record this file used to carry measured `request_parse 8 headers` at 133 ns. The 0.2.0 API change gave that entry point a second pass over the head — it has to know whether the head is whole before it can parse one — which cost about a quarter of the row and put it at 184 ns here. That pass is gone again: parsing finds the end while validating, as it did in 0.1, so the row reads 146 ns and the ratio against picohttpparser, 1.02, is the one this file was written for. The peer's own row moved from 136 to 149 across the two records, which is the part that is machine and compiler build.
- The three `64 KiB` shapes are noise-dominated: the same binary on the same machine has measured `4 conns depth 2` at 2.9 and at 6.4 thousand requests per second within a minute, because a reply that takes several `sendv` calls per request spends its time in the socket layer rather than in this library. `xmake bench --check --ignore="64 KiB"` removes them from the comparison, and a reader should take those rows as a floor.

## Results

<!-- bench:baseline -->
| bench | cttp | picohttpparser | llhttp | nghttp2 |
| --- | ---: | ---: | ---: | ---: |
| request_parse request line (46 B) | 18.7 ns | 32.0 ns | 56.5 ns |  |
| request_parse 8 minimal headers (123 B) | 118.8 ns | 86.0 ns | 187.3 ns |  |
| request_parse 8 headers (284 B) | 134.4 ns | 135.3 ns | 254.1 ns |  |
| request_parse 8 headers 48-byte values (514 B) | 138.9 ns | 162.8 ns | 307.4 ns |  |
| request_parse 31 headers (745 B) | 334.7 ns | 395.6 ns | 671.1 ns |  |
| res_parse 8 headers (199 B) | 116.2 ns | 94.6 ns | 200.5 ns |  |
| field_next x-header-29 over 31 headers | 237.9 ns | 145.1 ns |  |  |
| head_put 200 application/json | 85.9 ns |  |  |  |
| date_format http_date | 21.1 ns |  |  |  |
| body_next chunked 16 KiB (16384 B) | 48.4 ns |  | 146.5 ns |  |
| hpack_decode 8 fields (248 B) | 103.5 ns |  |  | 770.8 ns |
| h2_frame_next 8 frames (1032 B) | 36.0 ns |  |  |  |
| server 1 conn depth 1 | 32 kreq/s |  |  |  |
| server 1 conn depth 8 | 232 kreq/s |  |  |  |
| server 1 conn depth 32 | 486 kreq/s |  |  |  |
| server 4 conns depth 16 | 376 kreq/s |  |  |  |
| server 16 conns depth 8 | 201 kreq/s |  |  |  |
| server 16 conns depth 32 | 340 kreq/s |  |  |  |
| server 64 KiB 1 conn depth 1 | 7663 req/s |  |  |  |
| server 64 KiB 4 conns depth 2 | 6189 req/s |  |  |  |
| server 64 KiB 4 conns depth 8 | 3222 req/s |  |  |  |
<!-- bench:end -->

## Why these peers and not others

- **picohttpparser** and **llhttp** are the two HTTP/1 parsers this layer is compared against everywhere: picohttpparser is the reference micro-parser, llhttp is what Node.js parses with.
- **nghttp2** is the HTTP/2 implementation curl, nginx and every gRPC stack link, so the h2 rows have one default answer rather than a menu.
- An embedded server (mongoose, civetweb, libmicrohttpd) would need its own process, its own handler and its own build, and mongoose and civetweb share the `mg_` symbol prefix, so they cannot share one binary. `--serve` and `--connect` are what that comparison would be built on when someone asks for it.
- h2o, nginx and drogon are products or frameworks: they own threads, allocators and configuration, so a number against them compares deployments, not libraries.
- libcurl is a whole transfer stack — redirects, cookies, DNS cache, its own buffer policy — so putting it in the same table as `cttp_client_send` would measure everything except the call.
