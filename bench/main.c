#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "harness.h"

static bool value_of(int argc, char* argv[], char const* key, char const** out) {
  for (int i = 1; i < argc; i++) {
    char const* arg = argv[i];
    if (strncmp(arg, key, strlen(key)) == 0) {
      *out = arg + strlen(key);
      return true;
    }
  }
  return false;
}

int main(int argc, char* argv[]) {
  bench_inputs_init();
  bench_server_init();

  char const* serve = 0;
  if (value_of(argc, argv, "--serve=", &serve)) {
    char const* text = 0;
    unsigned long const port = value_of(argc, argv, "--port=", &text) ? strtoul(text, 0, 10) : 0;
    int const seconds = value_of(argc, argv, "--seconds=", &text) ? (int)strtol(text, 0, 10) : 0;
    if (strcmp(serve, "cttp") != 0) {
      fprintf(stderr, "bench: --serve=%s is not an implementation this binary carries\n", serve);
      return 2;
    }
    return bench_serve((unsigned short)port, seconds);
  }

  char const* connect_to = 0;
  if (value_of(argc, argv, "--connect=", &connect_to)) {
    char const* text = 0;
    size_t const conns = value_of(argc, argv, "--conns=", &text) ? strtoul(text, 0, 10) : 1;
    size_t const depth = value_of(argc, argv, "--depth=", &text) ? strtoul(text, 0, 10) : 1;
    double const seconds = value_of(argc, argv, "--seconds=", &text) ? strtod(text, 0) : 1.0;
    if (conns == 0 || depth == 0) {
      fprintf(stderr, "bench: --conns and --depth start at 1\n");
      return 2;
    }
    return bench_connect(connect_to, conns, depth, seconds);
  }

  return bench_main(argc, argv);
}
