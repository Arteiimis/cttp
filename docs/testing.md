# Tests

Status: one binary, `tests`, with one macro per test and a tag selector on the command line. This document is the whole contract; the harness is `tests/harness.h` plus `tests/harness.c` and nothing else.

## 1. One binary for every suite

`tests/xmake.lua` builds `tests` from `tests/*.c`: the harness, `main.c` and one file per suite. `main.c` names no test and no file, so a new `tests/foo.c` adds a suite without touching the build or any list.

`tests` is not a default target: `xmake` builds the libraries and nothing else, and `xmake run tests` builds what it runs. The same target also compiles `tests/headers/*.c`, one translation unit per public header that includes that header and nothing else, so a header that cannot stand on its own fails here rather than in a user's build. Those files declare no test; they exist to be compiled.

```sh
xmake run tests                      every test
xmake run tests --tag=tls            what the tag names
xmake run tests --list-tags          the vocabulary, with counts
```

The binary links every layer, TLS included, so the OpenSSL runtime DLLs must be reachable when *any* test runs, not just the TLS ones. `cttp_tls` supplies the link flags; the DLL directory comes from `CTTP_OPENSSL`, which has no default and must be set on Windows, and is added to `PATH` through `add_runenvs` on the `tests` target, because runenvs do not inherit from a dependency.

## 2. Registration

A test is one macro, and it is the only place the test is named:

```c
SUITE("h2_frame")

TEST(parse, "h2") {
  /* ... */
}
```

`TEST(name, tags)` defines the function, a descriptor holding the name, the tags, the file, the line and the suite, and a hook that appends the descriptor to the registry. The hook runs before `main`: a constructor where the compiler has them, an entry in `.CRT$XCU` where it is MSVC. Both are what C++ static initialisation compiles to, so neither is exotic; `tests/harness.h` picks one and `#error`s on a compiler with neither.

Registration order is link order, which is the compiler's choice, so `prepare()` sorts the registry by file and line before anything runs. A run therefore always executes, and prints, in source order.

Tags are mandatory: `TEST(name, "")` compiles, but the run refuses it at startup. Silence would be worse - a tag selector that matches nothing looks like a passing suite.

## 3. Tags

The vocabulary is closed, one bit each in `TAG_NAMES` (`tests/harness.c`):

| tag | meaning |
| --- | --- |
| `core` | the h1 parser, writers and body decoder: bytes in, bytes out |
| `h2` | frames, HPACK and the connection state machine, no socket |
| `server` | the h1/h2 server loop, keep-alive, pipelining, timeouts |
| `client` | the pooled client: dial, TLS, deadlines, per-call callbacks |
| `tls` | OpenSSL behind the transport table, ALPN |
| `net` | the test binds a socket, so it needs a network stack |
| `fuzz` | randomised input against an invariant, tens of thousands of rounds |
| `slow` | the clock advances the test, not the other way round |

A tag outside this list is a usage error, and adding one is a one-line change to `TAG_NAMES`. That is deliberate: free-form tags rot into `misc` and `other` within a release or two. A test carries as many tags as apply: `TEST(fuzz, "h2,fuzz")`, `TEST(slow_reader, "server,net,slow")`.

The table above explains what each bit means. `TAG_NAMES` in `tests/harness.c` is the vocabulary itself, and `xmake run tests --list-tags` prints the current count for every tag, so the two cannot drift into disagreeing about what exists.

`--not-tag=net` is the useful one during development: no socket is opened, so the parsers answer in the time it takes the binary to start, which is the fastest way to check them.

`slow` is the one a tier can drop, and the emulator tier does: a scheduled run on an API 35 device carries every case, while a pull request that reaches the device runs `--not-tag=slow` and pins the smaller count. The clock on an emulator is the host's clock, so a red build there would say the machine was busy rather than that the change is wrong, and the scheduled run is what keeps the whole claim.

## 4. Command line

```
usage: tests [--tag=list] [--not-tag=list] [--name=text] [--list] [--list-tags]
             [--quiet] [--expect=N] [--repeat=N]

  --tag=a,b      run only the tests carrying one of these tags
  --not-tag=a,b  drop the tests carrying one of these tags
  --name=text    run only the tests whose suite/name contains text
  --list         print the selected tests and their tags, run nothing
  --list-tags    print the vocabulary and how many tests carry each tag
  --quiet        print failures and the final line only
  --expect=N     exit 2 unless exactly N tests were selected
  --repeat=N     run the selection N times
```

| rule | behaviour |
| --- | --- |
| `--tag` inside a list | union, so `--tag=core,h2` runs both layers |
| `--tag` and `--not-tag` | union first, then subtract |
| `--name` | intersects with the rest; matches `suite/name` |
| no selection | every test runs |
| `--flag=value` or `--flag value` | both, since xmake forwards `argv` untouched |
| a bare `--` | ignored |
| unknown tag, empty tag, no match, unknown flag | exit 2 with a message |
| `--expect=N` and a different count | exit 2, so a suite that silently lost a file is never green |
| `--quiet` | the per-check ok lines are suppressed; failures still go to stderr |

Exit codes: `0` every selected test passed, `1` at least one check failed, `2` the selection itself was wrong. `xmake run tests --tag=tpyo` therefore fails instead of reporting a green run of nothing.

## 5. Fixtures

`SETUP(fn)` and `TEARDOWN(fn)` install one hook per file. They run lazily: the setup runs before the first *selected* test of that file, the teardown after the last one, so a file whose tests were all filtered out never pays for its fixtures. `tests/test_tls.c` relies on this to open an OpenSSL context only when a TLS test is actually selected; `tests/test_server.c` uses it to fill the two large buffers its requests read.

Tests inside one file share that state, so they must not depend on each other's leftovers. Nothing else is shared: each test builds its own server or parses its own bytes.

`tests/cert.pem` and `tests/key.pem` are fixtures of the same kind: a self-signed certificate for `DNS:localhost` and `IP:127.0.0.1`, committed with its private key so the TLS suite runs without a setup step. The key protects nothing and is good for nothing but this directory. `tests/other.pem` is the same shape for another name, and `tests/expired.pem` carries `localhost` with a validity that ended in 2020, so a verification failure has a name of its own rather than whatever the chain happened to say.

A run finds all six through `sup_file_env`: the environment variable wins, and the compile-time define from `tests/xmake.lua` is the fallback. That is what lets the emulator push the files to `/data/local/tmp` and hand the binary paths that exist on the device, while a desktop run keeps the paths it was built with.

To regenerate a pair, run this and commit the result:

```sh
openssl req -x509 -newkey rsa:2048 -nodes -days 3650 -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" \
  -keyout tests/key.pem -out tests/cert.pem
```

The expired pair is the same call with `-not_before` and `-not_after` naming a window that has passed; `-days` says nothing about when the window starts.

## 6. Adding a test

```c
SUITE("foo")

TEST(bar, "core") {
  CHECK(something);
}
```

The file joins the build by existing. Three things to keep in mind: `SUITE` must come before the first `TEST` in the file (otherwise the compiler reports `g_suite` as undeclared); a `TEST` name may repeat across files because the printed and selected name is `suite/name`, but not inside one file, and a duplicate `suite/name` stops the run; and the tag string is mandatory.

## 7. Coverage, flake hunting, blast radius

`xmake coverage` prints line, branch, region and function coverage per layer from an instrumented build, and `--check` turns the numbers into a gate. The build has to be instrumented by hand, because the flags are not something the default build should carry:

```sh
xmake f -c -y -m debug --policies=build.ccache:n \
  --cflags="-fprofile-instr-generate -fcoverage-mapping" \
  --ldflags="-fprofile-instr-generate"
rm -rf build          # objects built without the flags are not rebuilt in place
mkdir -p build/coverage
LLVM_PROFILE_FILE=$PWD/build/coverage/%p.profraw xmake run tests
xmake coverage --check        # add --html for build/coverage/html
```

`--policies=build.ccache:n` is not optional. With the build cache on, xmake compiles a preprocessed translation unit whose name is not the source file, and llvm-cov then attributes the OpenSSL headers' inline bodies to `tls.c`: that file reports 16% and 670 "functions" instead of 90% and 12. Same code, wrong attribution.

An instrumented build and a normal one do not share objects: `xmake f -c` clears the configuration and keeps the compiled files, so a `cttp.lib` built with `-fprofile-instr-generate` still references `__llvm_profile_runtime` after the next configure and `xmake audit` reports it as a platform symbol. Remove `build/` before going back.

The gate has three parts. Every layer's lines and branches are above a floor stored in `plugins/coverage/xmake.lua`; the floors only go up, in the same commit that raises coverage. Every function defined in `src/**/*.c` ran at least once. And a layer that matched no source file at all is a failure rather than a quiet 100%, because that is what a mistyped path or an uninstrumented binary looks like. There is no allowlist: the function rule holds with nothing in it, so a name in it would only mean a function that nothing calls.

The profile is measured on one configuration (clang, debug, SSE2 available). Merging a `-mno-sse2` profile into it changes CFG hashes, so that row keeps testing without reporting coverage.

Two limits are deliberate. There is no per-test isolation: a crash takes the run with it, so CI runs the suite in two steps, `--not-tag=net` and then `--tag=net`, and a crash in the socket layer still reports the parser result. And nothing is parallel or forked for a timeout, because Windows has no fork and the binary returns quickly; `--tag` is the blast-radius tool when a test hangs.

The clock is the one source of flake: `idle_timeout`, `slow_reader` and `stream_source` wait for real milliseconds. What they wait for is named (`TEST_IDLE_MS`, `TEST_READ_MS`) and the derived bounds come from those, though the socket helpers still carry one fixed deadline, which is a limit on a hang rather than a timing assumption. `--repeat=20` on the slow tags is how a test that only fails under load is found by hand: `xmake run tests --tag=slow --repeat=20` runs the same selection twenty times and reports the accumulated checks.

## 8. What the harness does not do

No allocation: the registry is a static array of pointers, capped at `HARNESS_TESTS`, and exceeding it is a startup error, not a silent drop. No per-test isolation: a crash takes the run with it, which is what the old per-suite binaries did too, only wider - `--tag` narrows the blast radius, and section 7 says why that stands. No parallelism, no reporter plugins, no config files: the exit code is the verdict and the printed lines are the report, as before.

A line that exists only so a pull request can touch this page.

