#include "harness.h"

#include <stdio.h>
#include <string.h>

/* Repeats inside one case collapse onto one line with the count, so a loop
   that asserts the same thing a thousand times prints once. */
enum {
  HARNESS_ROWS = 64
};

struct row {
  char const* expr;
  int line;
  int count;
};

static int g_checks;
static int g_failures;
static int g_cases;
static char const* g_case = "";
static struct row g_rows[HARNESS_ROWS];
static int g_row_count;

static void rows_flush(void) {
  for (int i = 0; i < g_row_count; i++) {
    if (g_rows[i].count == 1) printf("ok   %s: %s\n", g_case, g_rows[i].expr);
    else printf("ok   %s: %s x%d\n", g_case, g_rows[i].expr, g_rows[i].count);
  }
  g_row_count = 0;
}

void harness_case(char const* name) {
  rows_flush();
  g_case = name;
  g_cases++;
}

void harness_check(bool ok, char const* file, int line, char const* expr) {
  g_checks++;
  if (!ok) {
    g_failures++;
    fprintf(stderr, "FAIL %s: %s:%d: %s\n", g_case, file, line, expr);
    return;
  }
  for (int i = 0; i < g_row_count; i++) {
    if (g_rows[i].expr == expr && g_rows[i].line == line) {
      g_rows[i].count++;
      return;
    }
  }
  if (g_row_count == HARNESS_ROWS) rows_flush();
  g_rows[g_row_count++] = (struct row){.expr = expr, .line = line, .count = 1};
}

int harness_report(void) {
  rows_flush();
  if (g_failures != 0) {
    printf("FAILED: %d of %d checks in %d cases\n", g_failures, g_checks, g_cases);
    return 1;
  }
  printf("ok: %d checks in %d cases\n", g_checks, g_cases);
  return 0;
}

bool harness_str_is(struct cttp_str s, char const* lit) {
  size_t n = strlen(lit);
  return s.len == n && (n == 0 || memcmp(s.data, lit, n) == 0);
}
