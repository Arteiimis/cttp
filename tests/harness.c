#include "harness.h"

#include <stdio.h>
#include <string.h>

enum {
  HARNESS_ROWS = 64,
  HARNESS_TESTS = 256,
  HARNESS_NAME = 96
};

struct row {
  char const* expr;
  int line;
  int count;
};

static int g_checks;
static int g_failures;
static int g_cases;
static char g_case[HARNESS_NAME] = "";
static struct row g_rows[HARNESS_ROWS];
static int g_row_count;

/* The tag vocabulary, one bit each. */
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
  for (int i = 0; i < g_row_count; i++) {
    if (g_rows[i].count == 1) printf("ok   %s: %s\n", g_case, g_rows[i].expr);
    else printf("ok   %s: %s x%d\n", g_case, g_rows[i].expr, g_rows[i].count);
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

bool harness_str_is(cttp_str s, char const* lit) {
  size_t n = strlen(lit);
  return s.len == n && (n == 0 || memcmp(s.data, lit, n) == 0);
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
    "\n"
    "  --tag=a,b      run only the tests carrying one of these tags\n"
    "  --not-tag=a,b  drop the tests carrying one of these tags\n"
    "  --name=text    run only the tests whose suite/name contains text\n"
    "  --list         print the selected tests and their tags, run nothing\n"
    "  --list-tags    print the vocabulary and how many tests carry each tag\n"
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
  bool list;
  bool list_tags;
  bool help;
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

static int parse(int argc, char* argv[], struct selection* sel) {
  for (int i = 1; i < argc; i++) {
    char const* value = CTTP_NULL;
    if (flag_value(argv[i], "--tag", &value)) {
      if (value == CTTP_NULL) {
        if (i + 1 >= argc) {
          usage(stderr);
          return 2;
        }
        value = argv[++i];
      }
      if (*value == '\0') {
        usage(stderr);
        return 2;
      }
      if (!tag_mask(value, &sel->want)) return 2;
      sel->want_given = true;
      continue;
    }
    if (flag_value(argv[i], "--not-tag", &value)) {
      if (value == CTTP_NULL) {
        if (i + 1 >= argc) {
          usage(stderr);
          return 2;
        }
        value = argv[++i];
      }
      if (*value == '\0') {
        usage(stderr);
        return 2;
      }
      if (!tag_mask(value, &sel->not_want)) return 2;
      sel->not_given = true;
      continue;
    }
    if (flag_value(argv[i], "--name", &value)) {
      if (value == CTTP_NULL) {
        if (i + 1 >= argc) {
          usage(stderr);
          return 2;
        }
        value = argv[++i];
      }
      if (*value == '\0') {
        usage(stderr);
        return 2;
      }
      sel->name = value;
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

  char full[HARNESS_NAME];
  struct cttp_suite const* open = CTTP_NULL;
  int selected = 0;
  for (size_t i = 0; i < g_count; i++) {
    struct cttp_test const* t = g_order[i];
    snprintf(full, sizeof full, "%s/%s", t->suite->name, t->name);
    if (!selects(&sel, i, full)) continue;
    selected++;
    if (sel.list) {
      printf("%-32s %s\n", full, t->tags);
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

  if (sel.list) return 0;
  if (selected == 0) {
    fprintf(stderr, "tests: no test matched\n");
    return 2;
  }
  return harness_report();
}
