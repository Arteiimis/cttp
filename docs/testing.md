# Tests

Status: one binary, `tests`, with one macro per test and a tag selector on the command line. This document is the whole contract; the harness is `tests/harness.h` plus `tests/harness.c` and nothing else.

## 1. One binary for every suite

`tests/xmake.lua` builds `tests` from `tests/*.c`: the harness, `main.c` and one file per suite. `main.c` names no test and no file, so a new `tests/foo.c` adds a suite without touching the build or any list.

```
xmake run tests                      every test, about 2.4 s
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

`TEST(name, tags)` defines the function, a descriptor holding the name, the tags, the file, the line and the suite, and a hook that appends the descriptor to the registry. The hook runs before `main`: a constructor where the compiler has them, an entry in `.CRT$XCU` where it is MSVC. Both are what C++ static initialisation compiles to, so neither is exotic; `tests/harness.h` picks one in eight lines and `#error`s on a compiler with neither.

Registration order is link order, which is the compiler's choice, so `prepare()` sorts the registry by file and line before anything runs. A run therefore always executes, and prints, in source order.

Tags are mandatory: `TEST(name, "")` compiles, but the run refuses it at startup. Silence would be worse - a tag selector that matches nothing looks like a passing suite.

## 3. Tags

The vocabulary is closed, seven tags, one bit each in `TAG_NAMES` (`tests/harness.c`):

| tag | meaning | tests |
| --- | --- | ---: |
| `core` | the h1 parser, writers and body decoder: bytes in, bytes out | 24 |
| `h2` | frames, HPACK and the connection state machine, no socket | 22 |
| `server` | the h1/h2 server loop, keep-alive, pipelining, timeouts | 22 |
| `tls` | OpenSSL behind the transport table, ALPN | 2 |
| `net` | the test binds a socket, so it needs a network stack | 24 |
| `fuzz` | randomised input against an invariant, tens of thousands of rounds | 3 |
| `slow` | the clock advances the test, not the other way round | 3 |

A tag outside this list is a usage error, and adding one is a one-line change to `TAG_NAMES`. That is deliberate: free-form tags rot into `misc` and `other` within a release or two. A test carries as many tags as apply: `TEST(fuzz, "h2,fuzz")`, `TEST(slow_reader, "server,net,slow")`.

`--not-tag=net` is the useful one during development: no socket is opened and the run drops from about 2.4 s to 0.03 s, which is the fastest way to check the parsers.

## 4. Command line

```
usage: tests [--tag=list] [--not-tag=list] [--name=text] [--list] [--list-tags]

  --tag=a,b      run only the tests carrying one of these tags
  --not-tag=a,b  drop the tests carrying one of these tags
  --name=text    run only the tests whose suite/name contains text
  --list         print the selected tests and their tags, run nothing
  --list-tags    print the vocabulary and how many tests carry each tag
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

Exit codes: `0` every selected test passed, `1` at least one check failed, `2` the selection itself was wrong. `xmake run tests --tag=tpyo` therefore fails instead of reporting a green run of nothing.

## 5. Fixtures

`SETUP(fn)` and `TEARDOWN(fn)` install one hook per file. They run lazily: the setup runs before the first *selected* test of that file, the teardown after the last one, so a file whose tests were all filtered out never pays for its fixtures. `tests/test_tls.c` relies on this to open an OpenSSL context only when a TLS test is actually selected; `tests/test_server.c` uses it to fill the two large buffers its requests read.

Tests inside one file share that state, so they must not depend on each other's leftovers. Nothing else is shared: each test builds its own server or parses its own bytes.

`tests/cert.pem` and `tests/key.pem` are fixtures of the same kind: a self-signed certificate for `DNS:localhost` and `IP:127.0.0.1`, valid until November 2036, committed with its private key so the TLS suite runs without a setup step. The key protects nothing and is good for nothing but this directory. When the dates start to matter, regenerate the pair and commit the result:

```sh
openssl req -x509 -newkey rsa:2048 -nodes -days 3650 -subj "/CN=localhost" \
  -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" \
  -keyout tests/key.pem -out tests/cert.pem
```

## 6. Adding a test

```c
SUITE("foo")

TEST(bar, "core") {
  CHECK(something);
}
```

The file joins the build by existing. Three things to keep in mind: `SUITE` must come before the first `TEST` in the file (otherwise the compiler reports `g_suite` as undeclared); a `TEST` name may repeat across files because the printed and selected name is `suite/name`, but not inside one file, and a duplicate `suite/name` stops the run; and the tag string is mandatory.

## 7. What the harness does not do

No allocation: the registry is a static array of pointers, capped at `HARNESS_TESTS` (256), and exceeding it is a startup error, not a silent drop. No per-test isolation: a crash takes the run with it, which is what the old per-suite binaries did too, only wider - `--tag` narrows the blast radius. No parallelism, no reporter plugins, no config files: the exit code is the verdict and the printed lines are the report, as before.
