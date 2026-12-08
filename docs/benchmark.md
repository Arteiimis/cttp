# Benchmarks

Status: one binary, `bench`, built only when asked for; every row is a function registered at startup, the numbers leave as JSON, and `xmake bench` is what compares them with the record in the tree. This page is the contract: what a row may claim, what the tooling reads, and what a run is not allowed to hide.

## 1. One binary, two shapes

`bench/xmake.lua` builds one target from `bench/*.c`. `bench` is not a default target: `xmake` builds the libraries and nothing else, and `xmake -y bench` builds what the benchmark needs.

A benchmark is a file, not an entry in a list. Each translation unit opens with `BENCH_IMPL("name")` — the implementation it measures, `cttp` for this library — and then declares rows:

```c
BENCH_IMPL("cttp")

BENCH("request_parse 8 headers", "core") {
  size_t const iters = bench_iters();
  /* run the operation iters times */
  bench_count(iters, iters * len);
}
```

`BENCH` is the shape for work that costs nanoseconds: the harness runs the body once to size it, grows `bench_iters()` until one call takes `--min-time`, then calls it once per round and keeps the fastest round, with the median and the spread beside it. The body is called with one contract: it must call `bench_count` with the operations and bytes it processed, and either the count is non-zero or the run fails.

`BENCH_RATE` is the shape for work measured over time — a server, a connection. The body runs for `bench_seconds()` and calls `bench_count` with the requests it answered; the harness reports requests per second. Both shapes share selection, statistics and JSON, so a reader never has to learn two tables.

`--repeat` is rounds, not a repetition of one row: every round runs every selected row once. A machine that throttles a third of the way through then slows every row a little instead of the rows that happened to come last, which a reader would otherwise mistake for a difference between implementations. A row reports the median of its rounds and the spread around it; `xmake bench --check` compares the fastest round, because heat only ever makes a run slower, so the minimum is the sample with the least of it.

Registration order is link order, so the harness sorts by file and line before anything runs: a run executes and prints in source order, whatever the linker did.

## 2. What a row may claim

Three calls, in the order a reader will meet them.

`bench_expect(name, value, expected, epsilon)` records a claim and checks it on every repetition. It is for facts that hold on any machine: a counter that must be an exact integer, a ratio that must be one. A failed check prints a line, sets the exit code to 1, and stops the budget from being recorded — the numbers that follow a broken invariant are not a baseline, they are a distraction.

`bench_extra(name, value)` records a number next to the result without claiming anything: bytes mirrored per second, replies per request, the call count of a shape whose model does not hold. The JSON carries it, the table does not, and `xmake bench --check` ignores it.

`bench_fail(message)` is for a body that could not do its job — a parser that rejected the input, a socket that did not connect. It prints, it marks the run failed, and it never fabricates a sample.

The rule behind all three: a check that cannot fail on a correct tree is decoration. `calls/req` against the model is a check because an extra syscall per request would move it by 100%. `replies/req` is a note because a single dropped reply moves it by 0.02% and a run that fails on that is a flake, not a signal.

## 3. Command line

```sh
xmake run bench -- --list
xmake run bench -- --tag=core,h2 --repeat=7
xmake run bench -- --peers --json=build/bench.json
```

| flag | meaning |
| --- | --- |
| `--tag=`, `--not-tag=` | the closed vocabulary: `core`, `h2`, `server`, `net`. Union inside a list, then subtract |
| `--filter=text` | the rows whose name contains it |
| `--peers` | only the rows that more than one implementation provides |
| `--list`, `--list-tags` | what would run, with tags and implementation; the vocabulary with counts |
| `--repeat=N` | rounds; every row runs once per round, and its fastest round is the number |
| `--min-time=MS` | how long one call of an iteration row should take before its count is frozen |
| `--seconds=S` | how long one repetition of a rate row runs |
| `--json=path` | also write the results; this is what `xmake bench` reads |
| `--quiet` | the comparison block only |
| `--serve=cttp --port=N` | listen instead of measuring, print `port=NNNN` |
| `--connect=host:port --conns= --depth=` | load a server instead of measuring code in this process |

`--tag=core` and `--tag=core,h2` differ by what they cost, not by what they mean: the socket rows take a second each and the parser rows take a tenth. `--not-tag=net` is the fastest way to check parsers on a machine with no loopback.

## 4. What leaves the binary

The human table is for a person watching; the JSON is the record, and it is the only thing the tooling trusts:

```json
{"schema": 1,
 "build": {"mode": "release", "compiler": "clang 23.1.7"},
 "timer_ns": 100, "repeat": 5,
 "results": [{"impl": "cttp", "name": "request_parse 8 headers", "kind": "iter",
              "tags": "core", "unit": "ns/op", "median": 180.1, "min": 179.0,
              "max": 181.2, "ops": 553000, "bytes": 157052000, "failed": false,
              "notes": []}]}
```

One result per line, keys in a fixed order, numbers three decimals deep: the file diffs like a table, which is the point — a commit that moves a number shows exactly the numbers it moved. `timer_ns` is the measured granularity of the clock, so a 19 ns row carries its own error bar.

## 5. What gates, and what only reports

The deterministic half gates. `bench_expect` failures, a row that counted nothing, a body that reported an error: all of them exit non-zero, and `xmake bench --update` refuses to record a run that failed one.

The throughput half does not. `xmake bench --check` compares each row's fastest round with the fastest round in `bench/baseline.json` and fails when a row is more than `--tolerance` (15% by default) slower; that comparison is a laptop-or-workstation tool, because a shared CI runner moves 10–30% between runs of the same binary. `--ignore=text` leaves out the rows whose name contains it, which is what the large-reply shapes need: their time goes into the socket layer, and they move by a factor of two between runs of one binary. What CI runs is `--json`, for the report and the artifact.

There is a reason this is not a CI gate and a reason to keep it a local one. A benchmark that fails builds on noise gets deleted or widened until it means nothing; a benchmark nobody runs locally grows stale silently. A 15% local gate against a committed record is wide enough to survive a thermal state and tight enough to catch an extra syscall.

## 6. Comparing with another library

The peers are behind one option, off by default, so a normal build never reaches the network:

```sh
xmake f --cttp_bench_peers=y
xmake -y bench
xmake run bench -- --peers
```

Three of them come from xmake-repo (`llhttp v9.4.4`, `nghttp2 1.71.0`) and one is a package this directory declares inline (`picohttpparser`, a git URL pinned to a commit), because the upstream ships two files and no build system. Every version is pinned; a bump is a diff in `bench/xmake.lua` that a reviewer can see.

A peer joins a row by giving it the same name: the table pairs rows by name, not by position, so a peer that measures something slightly different must say so in its name. The row's contract then holds for both bodies, and the table's caveats live in `bench/BASELINE.md` where a reader meets them: what the peer does that cttp does not, and which of the two does more work.

Three rules keep the comparison honest. Same bytes: the shared inputs live in `bench/inputs.c` and both bodies read them from there. Same process, same compiler, same flags: a peer built at a different optimisation level measures the build system, not the library. And the peer keeps its own release configuration — llhttp and nghttp2 through their CMake release target, picohttpparser through the inline package's `set_optimize("fastest")` — because that is what a caller of that library gets.

`--serve` and `--connect` are the seam for a comparison that cannot share a process: `--serve=cttp` listens and prints its port, `--connect` is the load engine with no server attached. A server this repository does not build — nginx, h2o, a peer binary — plugs into the second half of that pair, and two shells are enough.

## 7. How the numbers reach the pages

```sh
xmake bench --update     # run, then lower bench/baseline.json where the run was faster
xmake bench --markdown   # print the two blocks the pages carry
```

`--update` merges instead of overwriting: a row keeps the faster of the recorded value and this run's, so the record is the best this machine has produced and a run on a throttled laptop cannot quietly loosen the gate. A run whose deterministic checks failed is never recorded.

`--markdown` prints `bench/BASELINE.md`'s whole table and the shorter one `README.md` carries, both rendered from `bench/baseline.json`, so a reader can paste them without retyping a number. Pasting them is a manual step on purpose: a number enters a commit because a person read it, not because a build wrote it.

Rendering lives in `plugins/bench/render.lua`, and nothing checks the pages afterwards: a table that was re-rendered without being pasted is a stale page, not a failed gate. The record in `bench/baseline.json` is the thing the tooling agrees with; a page is a transcription of it, and reading one against the other is a reader's job.

## 8. What this does not do

- **No CPU counters, no allocation counts.** `perf stat` and a heap profiler answer those, and the JSON is a stable enough shape for a script around the binary. The server's own counters (`calls/req`, `replies/req`, `copied/req`) are the deterministic part this project has, and they are in every row.
- **No latency percentiles.** `server 1 conn depth 1` is one request in flight, so its requests per second are the round trip: a p50 would be a second measurement of the same number with the same clock.
- **No process orchestration.** Nothing forks, spawns or stops a child. `--serve` and `--connect` are two commands and a port, which works the same on every platform this library builds for and leaves the failure modes to the shell.
- **No multi-threaded client.** One thread drives every connection, so a row measures the server rather than the load generator. The day a shape needs more than 400k req/s from the generator, that will have to change, and the change is visible in the numbers long before it is needed.
