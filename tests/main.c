#include "harness.h"

#include <signal.h>

int main(int argc, char* argv[]) {
#if defined(SIGPIPE)
  (void)signal(SIGPIPE, SIG_IGN);
#endif
  return harness_run(argc, argv);
}
