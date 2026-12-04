#include "harness.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
  HARNESS_ROWS = 64,
  HARNESS_TESTS = 320,
  HARNESS_NAME = 128
};

struct row {
  char const* expr;
  int line;
  int count;
};

static int g_checks;
static int g_failures;
static int g_cases;
static bool g_quiet;
static char g_case[HARNESS_NAME] = "";
static struct row g_rows[HARNESS_ROWS];
static int g_row_count;

/* The tag vocabulary, one bit each. docs/testing.md explains the bits; this
   table is the vocabulary itself. */
static char const* const TAG_NAMES[] = {"core", "h2", "net", "tls", "server", "fuzz", "slow"};
enum {
  TAG_COUNT = sizeof TAG_NAMES / sizeof TAG_NAMES[0]
};

/* Registration order is link order; prepare() sorts by file and line. */
static struct cttp_test* g_head;
static struct cttp_test const* g_order[HARNESS_TESTS];
static unsigned g_masks[HARNESS_TESTS];
static size_t g_count;

static void rows_flush(void) {
  if (!g_quiet) {
    for (int i = 0; i < g_row_count; i++) {
      if (g_rows[i].count == 1) printf("ok   %s: %s\n", g_case, g_rows[i].expr);
      else printf("ok   %s: %s x%d\n", g_case, g_rows[i].expr, g_rows[i].count);
    }
  }
  g_row_count = 0;
}

void harness_case(char const* name) {
  rows_flush();
  /* g_case outlives the caller's buffer. */
  snprintf(g_case, sizeof g_case, "%s", name);
  g_cases++;
}

void harness_check(bool ok, char const* file, int line, char const* expr) {
  g_checks++;
  if (!ok) {
    g_failures++;
    fprintf(stderr, "FAIL %s: %s:%d: %s\n", g_case, file, line, expr);
    return;
  }
  if (g_quiet) return;
  for (int i = 0; i < g_row_count; i++) {
    if (g_rows[i].expr == expr && g_rows[i].line == line) {
      g_rows[i].count++;
      return;
    }
  }
  if (g_row_count == HARNESS_ROWS) rows_flush();
  g_rows[g_row_count++] = (struct row){.expr = expr, .line = line, .count = 1};
}

void harness_check_u64(
  uint64_t actual,
  uint64_t expected,
  char const* file,
  int line,
  char const* expr
) {
  g_checks++;
  if (actual == expected) {
    if (g_quiet) return;
    /* The values are not part of the row key, so a passing wide check prints
       once per site like every other passing check. */
    for (int i = 0; i < g_row_count; i++) {
      if (g_rows[i].expr == expr && g_rows[i].line == line) {
        g_rows[i].count++;
        return;
      }
    }
    if (g_row_count == HARNESS_ROWS) rows_flush();
    g_rows[g_row_count++] = (struct row){.expr = expr, .line = line, .count = 1};
    return;
  }
  g_failures++;
  fprintf(
    stderr,
    "FAIL %s: %s:%d: %s (got %llu, want %llu)\n",
    g_case,
    file,
    line,
    expr,
    (unsigned long long)actual,
    (unsigned long long)expected
  );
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

bool harness_str_is(cttp_str s, char const* lit) {
  size_t n = strlen(lit);
  return s.len == n && (n == 0 || (s.data != CTTP_NULL && memcmp(s.data, lit, n) == 0));
}

void harness_register(struct cttp_test* t) {
  t->next = g_head;
  g_head = t;
}

/* "h2,fuzz" -> the two bits. */
static bool tag_mask(char const* list, unsigned* out) {
  unsigned mask = 0;
  char const* at = list;
  for (;;) {
    char const* comma = strchr(at, ',');
    size_t len = comma != CTTP_NULL ? (size_t)(comma - at) : strlen(at);
    size_t tag = 0;
    while (
      tag < TAG_COUNT && !(strlen(TAG_NAMES[tag]) == len && memcmp(TAG_NAMES[tag], at, len) == 0)
    )
      tag++;
    if (tag == TAG_COUNT) {
      fprintf(stderr, "tests: unknown tag '%.*s' (known:", (int)len, at);
      for (size_t i = 0; i < TAG_COUNT; i++) fprintf(stderr, " %s", TAG_NAMES[i]);
      fprintf(stderr, ")\n");
      return false;
    }
    mask |= (unsigned)1 << tag;
    if (comma == CTTP_NULL) break;
    at = comma + 1;
  }
  *out = mask;
  return true;
}

static void usage(FILE* out) {
  fprintf(
    out,
    "usage: tests [--tag=list] [--not-tag=list] [--name=text] [--list] [--list-tags]\n"
    "             [--quiet] [--expect=N] [--repeat=N]\n"
    "\n"
    "  --tag=a,b      run only the tests carrying one of these tags\n"
    "  --not-tag=a,b  drop the tests carrying one of these tags\n"
    "  --name=text    run only the tests whose suite/name contains text\n"
    "  --list         print the selected tests and their tags, run nothing\n"
    "  --list-tags    print the vocabulary and how many tests carry each tag\n"
    "  --quiet        print failures and the final line only\n"
    "  --expect=N     exit 2 unless exactly N tests were selected, so a suite\n"
    "                 that silently loses tests is never green\n"
    "  --repeat=N     run the selection N times, for hunting a flaky test\n"
    "\n"
    "With no selection every test runs. An unknown tag, or a selection that\n"
    "matches nothing, exits 2 rather than reporting a green run.\n"
  );
}

static void list_tags(void) {
  for (size_t tag = 0; tag < TAG_COUNT; tag++) {
    int count = 0;
    for (size_t i = 0; i < g_count; i++)
      if ((g_masks[i] & ((unsigned)1 << tag)) != 0) count++;
    printf("%-8s %d\n", TAG_NAMES[tag], count);
  }
}

static int prepare(void) {
  for (struct cttp_test* t = g_head; t != CTTP_NULL; t = t->next) {
    if (g_count == HARNESS_TESTS) {
      fprintf(stderr, "tests: more than %d tests registered\n", HARNESS_TESTS);
      return 2;
    }
    g_order[g_count++] = t;
  }

  for (size_t i = 1; i < g_count; i++) {
    struct cttp_test const* key = g_order[i];
    size_t j = i;
    while (j > 0) {
      struct cttp_test const* prev = g_order[j - 1];
      int by_file = strcmp(prev->file, key->file);
      if (by_file < 0 || (by_file == 0 && prev->line < key->line)) break;
      g_order[j] = prev;
      j--;
    }
    g_order[j] = key;
  }

  for (size_t i = 0; i < g_count; i++) {
    char const* tags = g_order[i]->tags;
    if (*tags == '\0') {
      fprintf(stderr, "tests: %s/%s has no tags\n", g_order[i]->suite->name, g_order[i]->name);
      return 2;
    }
    if (!tag_mask(tags, &g_masks[i])) return 2;
    for (size_t j = 0; j < i; j++) {
      if (g_order[j]->suite != g_order[i]->suite) continue;
      if (strcmp(g_order[j]->name, g_order[i]->name) != 0) continue;
      fprintf(
        stderr,
        "tests: %s/%s is declared twice\n",
        g_order[i]->suite->name,
        g_order[i]->name
      );
      return 2;
    }
  }
  return 0;
}

struct selection {
  unsigned want;
  unsigned not_want;
  bool want_given;
  bool not_given;
  char const* name;
  long expect;
  int repeat;
  bool expect_given;
  bool list;
  bool list_tags;
  bool help;
  bool quiet;
};

/* --flag=value and --flag value both work. */
static bool flag_value(char const* arg, char const* flag, char const** value) {
  size_t len = strlen(flag);
  if (strncmp(arg, flag, len) != 0) return false;
  if (arg[len] == '=') {
    *value = arg + len + 1;
    return true;
  }
  if (arg[len] == '\0') {
    *value = CTTP_NULL;
    return true;
  }
  return false;
}

/* One value, either glued to the flag or in the next argument. */
static bool take_value(int* i, int argc, char* argv[], char const* value, char const** out) {
  char const* v = value;
  if (v == CTTP_NULL) {
    if (*i + 1 >= argc) return false;
    *i += 1;
    v = argv[*i];
  }
  if (v == CTTP_NULL || *v == '\0') return false;
  *out = v;
  return true;
}

static bool number(char const* text, long* out) {
  char* end = CTTP_NULL;
  errno = 0;
  long value = strtol(text, &end, 10);
  /* ERANGE is how a number too large for a long arrives here, and pretending it
     is LONG_MAX would silently accept a count nobody typed. */
  if (errno == ERANGE) return false;
  if (end == text || *end != '\0' || value < 0) return false;
  *out = value;
  return true;
}

static int parse(int argc, char* argv[], struct selection* sel) {
  sel->repeat = 1;
  for (int i = 1; i < argc; i++) {
    char const* value = CTTP_NULL;
    char const* taken = CTTP_NULL;
    if (flag_value(argv[i], "--tag", &value)) {
      if (!take_value(&i, argc, argv, value, &taken)) {
        usage(stderr);
        return 2;
      }
      if (!tag_mask(taken, &sel->want)) return 2;
      sel->want_given = true;
      continue;
    }
    if (flag_value(argv[i], "--not-tag", &value)) {
      if (!take_value(&i, argc, argv, value, &taken)) {
        usage(stderr);
        return 2;
      }
      if (!tag_mask(taken, &sel->not_want)) return 2;
      sel->not_given = true;
      continue;
    }
    if (flag_value(argv[i], "--name", &value)) {
      if (!take_value(&i, argc, argv, value, &taken)) {
        usage(stderr);
        return 2;
      }
      sel->name = taken;
      continue;
    }
    if (flag_value(argv[i], "--expect", &value)) {
      if (!take_value(&i, argc, argv, value, &taken)) {
        usage(stderr);
        return 2;
      }
      if (!number(taken, &sel->expect)) {
        fprintf(stderr, "tests: --expect wants a count, got '%s'\n", taken);
        return 2;
      }
      sel->expect_given = true;
      continue;
    }
    if (flag_value(argv[i], "--repeat", &value)) {
      long repeat = 0;
      if (
        !take_value(&i, argc, argv, value, &taken)
        || !number(taken, &repeat)
        || repeat < 1
        || repeat > 1000
      ) {
        fprintf(stderr, "tests: --repeat wants a count between 1 and 1000\n");
        return 2;
      }
      sel->repeat = (int)repeat;
      continue;
    }
    if (strcmp(argv[i], "--quiet") == 0) {
      sel->quiet = true;
      continue;
    }
    if (strcmp(argv[i], "--list") == 0) {
      sel->list = true;
      continue;
    }
    if (strcmp(argv[i], "--list-tags") == 0) {
      sel->list_tags = true;
      continue;
    }
    if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
      sel->help = true;
      continue;
    }
    if (strcmp(argv[i], "--") == 0) continue; /* tolerate a bare -- */
    fprintf(stderr, "tests: unknown argument %s\n", argv[i]);
    usage(stderr);
    return 2;
  }
  return 0;
}

static bool selects(struct selection const* sel, size_t at, char const* full) {
  if (sel->want_given && (g_masks[at] & sel->want) == 0) return false;
  if (sel->not_given && (g_masks[at] & sel->not_want) != 0) return false;
  if (sel->name != CTTP_NULL && strstr(full, sel->name) == CTTP_NULL) return false;
  return true;
}

int harness_run(int argc, char* argv[]) {
  if (prepare() != 0) return 2;

  struct selection sel = {0};
  if (parse(argc, argv, &sel) != 0) return 2;
  if (sel.help) {
    usage(stdout);
    return 0;
  }
  if (sel.list_tags) {
    list_tags();
    return 0;
  }

  g_quiet = sel.quiet;
  char full[HARNESS_NAME];
  int selected = 0;
  for (int pass = 0; pass < sel.repeat; pass++) {
    struct cttp_suite const* open = CTTP_NULL;
    for (size_t i = 0; i < g_count; i++) {
      struct cttp_test const* t = g_order[i];
      /* A name that does not fit would be truncated silently, and the printed
         name is what --name matches against, so fail loudly instead. */
      int n = snprintf(full, sizeof full, "%s/%s", t->suite->name, t->name);
      if (n < 0 || (size_t)n >= sizeof full) {
        fprintf(
          stderr,
          "tests: name longer than %d bytes: %s/%s\n",
          HARNESS_NAME,
          t->suite->name,
          t->name
        );
        return 2;
      }
      if (!selects(&sel, i, full)) continue;
      if (pass == 0) selected++;
      if (sel.list) {
        printf("%-40s %s\n", full, t->tags);
        continue;
      }
      /* Fixtures follow the selection. */
      if (open != t->suite) {
        if (open != CTTP_NULL && open->teardown != CTTP_NULL) open->teardown();
        open = t->suite;
        if (open->setup != CTTP_NULL) open->setup();
      }
      harness_case(full);
      t->fn();
    }
    if (open != CTTP_NULL && open->teardown != CTTP_NULL) open->teardown();
  }

  if (selected == 0) {
    fprintf(stderr, "tests: no test matched\n");
    return 2;
  }
  if (sel.expect_given && selected != sel.expect) {
    fprintf(stderr, "tests: --expect=%ld but %d tests were selected\n", sel.expect, selected);
    return 2;
  }
  /* --list answers the same question -- what would run -- so it is checked the
     same way: a selector that matches nothing is a mistake, not an empty list. */
  if (sel.list) return 0;
  return harness_report();
}
