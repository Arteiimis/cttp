#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
  #define _POSIX_C_SOURCE 200809L
#endif

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
  #include <windows.h>
#else
  #include <time.h>
#endif

#define STR_(x) #x
#define STR(x) STR_(x)

typedef struct bench_result {
  bench_item const* item;
  double* samples;
  size_t sample_count;
  size_t sample_cap;
  size_t ops;
  size_t bytes;
  size_t iters;
  char const* unit;
  bench_note notes[BENCH_NOTE_MAX];
  size_t note_count;
  bool failed;
} bench_result;

typedef struct bench_job {
  size_t iters;
  double seconds;
} bench_job;

typedef struct bench_stats {
  double median;
  double min;
  double max;
} bench_stats;

static char const* const TAG_NAMES[] = {"core", "h2", "server", "net"};

static bench_item* g_head;
static bench_item* g_items[BENCH_ITEMS];
static size_t g_item_count;
static bench_job g_job;
static size_t g_run_ops;
static size_t g_run_bytes;
static char const* g_run_unit;
static bench_note g_run_notes[BENCH_NOTE_MAX];
static size_t g_run_note_count;
static bool g_failed;
static double g_timer_ns;
static size_t g_repeat = 5;
static double g_min_time_ns = 100e6;
static double g_seconds = 0.5;
static bool g_quiet;

#if defined(_WIN32)
static double qpc_frequency(void) {
  static LARGE_INTEGER cached;
  if (cached.QuadPart == 0) { QueryPerformanceFrequency(&cached); }
  return (double)cached.QuadPart;
}
#endif

double bench_now_ns(void) {
#if defined(_WIN32)
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  return (double)now.QuadPart * 1e9 / qpc_frequency();
#else
  struct timespec ts;
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((double)ts.tv_sec * 1e9) + (double)ts.tv_nsec;
#endif
}

double bench_timer_ns(void) {
  if (g_timer_ns > 0.0) { return g_timer_ns; }
  double best = 0.0;
  double previous = bench_now_ns();
  for (int i = 0; i < 2000; i++) {
    double now = bench_now_ns();
    double delta = now - previous;
    previous = now;
    if (delta > 0.0 && (best == 0.0 || delta < best)) { best = delta; }
  }
  g_timer_ns = best;
  return g_timer_ns;
}

size_t bench_iters(void) {
  return g_job.iters;
}

double bench_seconds(void) {
  return g_job.seconds;
}

void bench_count(size_t ops, size_t bytes) {
  g_run_ops = ops;
  g_run_bytes = bytes;
}

void bench_unit(char const* unit) {
  g_run_unit = unit;
}

void bench_extra(char const* name, double value) {
  if (g_run_note_count == BENCH_NOTE_MAX) { return; }
  g_run_notes[g_run_note_count++] = (bench_note){.name = name, .value = value};
}

void bench_expect(char const* name, double value, double expect, double epsilon) {
  if (g_run_note_count == BENCH_NOTE_MAX) { return; }
  g_run_notes[g_run_note_count++] = (bench_note){
    .name = name,
    .value = value,
    .expect = expect,
    .epsilon = epsilon,
    .checked = true,
  };
}

void bench_fail(char const* message) {
  fprintf(stderr, "bench: %s\n", message);
  g_failed = true;
}

void bench_register(bench_item* item) {
  if (g_item_count == BENCH_ITEMS) {
    fprintf(stderr, "bench: more than %d benchmarks registered\n", BENCH_ITEMS);
    exit(2);
  }
  if (g_head == 0) {
    g_head = item;
  } else {
    bench_item* tail = g_head;
    while (tail->next != 0) { tail = tail->next; }
    tail->next = item;
  }
  g_items[g_item_count++] = item;
}

static int compare_items(void const* a, void const* b) {
  bench_item const* x = *(bench_item* const*)a;
  bench_item const* y = *(bench_item* const*)b;
  int by_file = strcmp(x->file, y->file);
  if (by_file != 0) { return by_file; }
  if (x->line < y->line) { return -1; }
  if (x->line > y->line) { return 1; }
  return 0;
}

static int compare_double(void const* a, void const* b) {
  double x = *(double const*)a;
  double y = *(double const*)b;
  if (x < y) { return -1; }
  if (x > y) { return 1; }
  return 0;
}

static bool tags_hold(char const* tags, char const* wanted) {
  size_t const len = strlen(wanted);
  char const* at = tags;
  while (*at != '\0') {
    char const* comma = strchr(at, ',');
    size_t span = comma != 0 ? (size_t)(comma - at) : strlen(at);
    if (span == len && strncmp(at, wanted, len) == 0) { return true; }
    if (comma == 0) { break; }
    at = comma + 1;
  }
  return false;
}

static bool tag_known(char const* name) {
  for (size_t i = 0; i < sizeof TAG_NAMES / sizeof TAG_NAMES[0]; i++) {
    if (strcmp(TAG_NAMES[i], name) == 0) { return true; }
  }
  return false;
}

static bool split_tag(char const* at, size_t span, char name[16]) {
  if (span == 0 || span >= 16) { return false; }
  memcpy(name, at, span);
  name[span] = '\0';
  return true;
}

static bool tag_list_valid(char const* list) {
  char const* at = list;
  for (;;) {
    char const* comma = strchr(at, ',');
    size_t span = comma != 0 ? (size_t)(comma - at) : strlen(at);
    char name[16];
    if (!split_tag(at, span, name) || !tag_known(name)) { return false; }
    if (comma == 0) { return true; }
    at = comma + 1;
  }
}

static bool tag_list_holds(char const* list, char const* tags) {
  char const* at = list;
  for (;;) {
    char const* comma = strchr(at, ',');
    size_t span = comma != 0 ? (size_t)(comma - at) : strlen(at);
    char name[16];
    if (split_tag(at, span, name) && tags_hold(tags, name)) { return true; }
    if (comma == 0) { return false; }
    at = comma + 1;
  }
}

static bool is_star(char const* flag) {
  return strcmp(flag, "*") == 0;
}

static double distance(double a, double b) {
  return a > b ? a - b : b - a;
}

static bench_note* note_slot(bench_result* r, char const* name) {
  for (size_t i = 0; i < r->note_count; i++) {
    if (strcmp(r->notes[i].name, name) == 0) { return &r->notes[i]; }
  }
  if (r->note_count == BENCH_NOTE_MAX) { return 0; }
  bench_note* slot = &r->notes[r->note_count++];
  *slot = (bench_note){.name = name};
  return slot;
}

static void merge_notes(bench_result* r) {
  for (size_t i = 0; i < g_run_note_count; i++) {
    bench_note const* run = &g_run_notes[i];
    bench_note* slot = note_slot(r, run->name);
    if (slot == 0) { continue; }
    bool const failed = run->checked && distance(run->value, run->expect) > run->epsilon;
    if (failed && !slot->failed && !g_quiet) {
      printf(
        "  FAIL %s/%s: %s is %.4f, expected %.4f\n",
        r->item->impl,
        r->item->name,
        run->name,
        run->value,
        run->expect
      );
    }
    *slot = (bench_note){
      .name = run->name,
      .value = run->value,
      .expect = run->expect,
      .epsilon = run->epsilon,
      .checked = run->checked,
      .failed = failed || slot->failed,
    };
    if (failed) {
      r->failed = true;
      g_failed = true;
    }
  }
}

static void push_sample(bench_result* r, double value) {
  if (r->sample_count == r->sample_cap) {
    size_t cap = r->sample_cap == 0 ? 8 : r->sample_cap * 2;
    double* grown = realloc(r->samples, cap * sizeof *grown);
    if (grown == 0) {
      bench_fail("out of memory while keeping samples");
      exit(2);
    }
    r->samples = grown;
    r->sample_cap = cap;
  }
  r->samples[r->sample_count++] = value;
}

static bench_stats stats_of(bench_result const* r) {
  bench_stats out = {0};
  if (r->sample_count == 0) { return out; }
  double* sorted = malloc(r->sample_count * sizeof *sorted);
  if (sorted == 0) { return out; }
  memcpy(sorted, r->samples, r->sample_count * sizeof *sorted);
  qsort(sorted, r->sample_count, sizeof *sorted, compare_double);
  if (r->sample_count % 2 == 1) {
    out.median = sorted[r->sample_count / 2];
  } else {
    out.median = (sorted[(r->sample_count / 2) - 1] + sorted[r->sample_count / 2]) / 2.0;
  }
  out.min = sorted[0];
  out.max = sorted[r->sample_count - 1];
  free(sorted);
  return out;
}

static void begin_run(double seconds) {
  g_job.iters = 1;
  g_job.seconds = seconds;
  g_run_note_count = 0;
  g_run_ops = 0;
  g_run_bytes = 0;
  g_run_unit = 0;
}

static size_t scale_iters(bench_result* r) {
  size_t iters = 1;
  for (int round = 0; round < 8; round++) {
    begin_run(g_seconds);
    g_job.iters = iters;
    double const start = bench_now_ns();
    r->item->fn();
    double const elapsed = bench_now_ns() - start;
    if (elapsed >= g_min_time_ns || g_run_ops == 0) { return iters; }
    if (elapsed <= 0.0) {
      iters *= 64;
      continue;
    }
    double const scale = g_min_time_ns / elapsed * 1.2;
    size_t next = (size_t)((double)iters * scale) + 1;
    if (next <= iters) { next = iters + 1; }
    if (next > 1000000000U) { next = 1000000000U; }
    iters = next;
  }
  return iters;
}

static void run_iter(bench_result* r) {
  begin_run(g_seconds);
  g_job.iters = r->iters;
  double const start = bench_now_ns();
  r->item->fn();
  double const elapsed = bench_now_ns() - start;
  r->ops = g_run_ops;
  r->bytes = g_run_bytes;
  r->unit = g_run_unit != 0 ? g_run_unit : "ns/op";
  merge_notes(r);
  if (r->ops == 0) {
    bench_fail("a benchmark counted no operation");
    return;
  }
  push_sample(r, elapsed / (double)r->ops);
}

static void run_rate(bench_result* r) {
  begin_run(g_seconds);
  double const start = bench_now_ns();
  r->item->fn();
  double const elapsed = bench_now_ns() - start;
  r->ops = g_run_ops;
  r->bytes = g_run_bytes;
  r->unit = g_run_unit != 0 ? g_run_unit : "ops/s";
  merge_notes(r);
  if (r->ops == 0 || elapsed <= 0.0) {
    bench_fail("a rate benchmark measured nothing");
    return;
  }
  push_sample(r, (double)r->ops * 1e9 / elapsed);
}

static void print_result(bench_result const* r) {
  bench_stats const stats = stats_of(r);
  double const spread = stats.median > 0.0 ? (stats.max - stats.min) / stats.median * 100.0 : 0.0;
  printf(
    "%-14s %-36s %10.2f %-5s min %9.2f  max %9.2f  spread %5.1f%%\n",
    r->item->impl,
    r->item->name,
    stats.median,
    r->unit,
    stats.min,
    stats.max,
    spread
  );
  for (size_t i = 0; i < r->note_count; i++) {
    bench_note const* note = &r->notes[i];
    if (note->checked) {
      printf(
        "  %s %s %.4f %s %.4f\n",
        note->failed ? "FAIL" : "ok  ",
        note->name,
        note->value,
        note->failed ? "!=" : "==",
        note->expect
      );
    } else {
      printf("  %s %.3f\n", note->name, note->value);
    }
  }
}

static size_t peers_of(bench_result const* results, size_t count, size_t index) {
  size_t peers = 1;
  for (size_t k = 0; k < count; k++) {
    if (k != index && strcmp(results[k].item->name, results[index].item->name) == 0) { peers++; }
  }
  return peers;
}

static bool name_first(bench_result const* results, size_t i) {
  for (size_t k = 0; k < i; k++) {
    if (strcmp(results[i].item->name, results[k].item->name) == 0) { return false; }
  }
  return true;
}

static double base_median(bench_result const* results, size_t count, size_t i) {
  double base = 0.0;
  for (size_t k = 0; k < count; k++) {
    bool const same_name = strcmp(results[i].item->name, results[k].item->name) == 0;
    if (same_name && strcmp(results[k].item->impl, "cttp") == 0) {
      base = stats_of(&results[k]).median;
    }
  }
  return base;
}

static void print_impl(bench_result const* r, double base) {
  bench_stats const stats = stats_of(r);
  if (base > 0.0) {
    printf("  %-14s %10.2f  %.2fx\n", r->item->impl, stats.median, stats.median / base);
    return;
  }
  printf("  %-14s %10.2f\n", r->item->impl, stats.median);
}

static void print_compare(bench_result const* results, size_t count) {
  bool any = false;
  for (size_t i = 0; i < count; i++) {
    if (peers_of(results, count, i) > 1) { any = true; }
  }
  if (!any) { return; }
  printf("\n");
  for (size_t i = 0; i < count; i++) {
    if (!name_first(results, i)) { continue; }
    printf("%s (%s)\n", results[i].item->name, results[i].unit);
    double const base = base_median(results, count, i);
    for (size_t k = 0; k < count; k++) {
      if (strcmp(results[i].item->name, results[k].item->name) != 0) { continue; }
      print_impl(&results[k], base);
    }
  }
}

static void escape_json(FILE* out, char const* text) {
  fputc('"', out);
  for (char const* at = text; *at != '\0'; at++) {
    unsigned char const c = (unsigned char)*at;
    if (c == '"' || c == '\\') {
      fputc('\\', out);
      fputc((int)c, out);
    } else if (c < 0x20) {
      fprintf(out, "\\u%04x", (unsigned)c);
    } else {
      fputc((int)c, out);
    }
  }
  fputc('"', out);
}

static char const* build_mode(void) {
#ifdef NDEBUG
  return "release";
#else
  return "debug";
#endif
}

static char const* build_compiler(void) {
#if defined(_MSC_VER) && !defined(__clang__)
  return "msvc " STR(_MSC_VER);
#elif defined(__clang__)
  return "clang " STR(__clang_major__) "." STR(__clang_minor__) "." STR(__clang_patchlevel__);
#elif defined(__GNUC__)
  return "gcc " STR(__GNUC__) "." STR(__GNUC_MINOR__);
#else
  return "unknown";
#endif
}

static void write_json(char const* path, bench_result const* results, size_t count) {
  FILE* out = fopen(path, "wb");
  if (out == 0) {
    fprintf(stderr, "bench: cannot write %s\n", path);
    g_failed = true;
    return;
  }
  fprintf(out, "{\n  \"schema\": 1,\n  \"build\": {\"mode\": ");
  escape_json(out, build_mode());
  fprintf(out, ", \"compiler\": ");
  escape_json(out, build_compiler());
  fprintf(
    out,
    "},\n  \"timer_ns\": %.0f,\n  \"repeat\": %zu,\n  \"results\": [\n",
    bench_timer_ns(),
    g_repeat
  );
  for (size_t i = 0; i < count; i++) {
    bench_result const* r = &results[i];
    bench_stats const stats = stats_of(r);
    fprintf(out, "    {\"impl\": ");
    escape_json(out, r->item->impl);
    fprintf(out, ", \"name\": ");
    escape_json(out, r->item->name);
    fprintf(out, ", \"kind\": ");
    escape_json(out, r->item->kind == BENCH_ITER ? "iter" : "rate");
    fprintf(out, ", \"tags\": ");
    escape_json(out, r->item->tags);
    fprintf(out, ", \"unit\": ");
    escape_json(out, r->unit != 0 ? r->unit : "ns/op");
    fprintf(
      out,
      ", \"median\": %.3f, \"min\": %.3f, \"max\": %.3f, \"ops\": %zu, \"bytes\": %zu, "
      "\"failed\": %s, \"notes\": [",
      stats.median,
      stats.min,
      stats.max,
      r->ops,
      r->bytes,
      r->failed ? "true" : "false"
    );
    for (size_t k = 0; k < r->note_count; k++) {
      bench_note const* note = &r->notes[k];
      if (k != 0) { fprintf(out, ", "); }
      fprintf(out, "{\"name\": ");
      escape_json(out, note->name);
      fprintf(
        out,
        ", \"value\": %.4f, \"checked\": %s, \"expect\": %.4f, \"failed\": %s}",
        note->value,
        note->checked ? "true" : "false",
        note->expect,
        note->failed ? "true" : "false"
      );
    }
    fprintf(out, "]}%s\n", i + 1 == count ? "" : ",");
  }
  fprintf(out, "  ]\n}\n");
  fclose(out);
}

static bool name_selected(char const* name, char const* filter) {
  if (filter == 0 || is_star(filter)) { return true; }
  return strstr(name, filter) != 0;
}

static void list_tags(void) {
  for (size_t i = 0; i < sizeof TAG_NAMES / sizeof TAG_NAMES[0]; i++) {
    size_t count = 0;
    for (size_t k = 0; k < g_item_count; k++) {
      if (tags_hold(g_items[k]->tags, TAG_NAMES[i])) { count++; }
    }
    printf("%-8s %zu\n", TAG_NAMES[i], count);
  }
}

static void usage(void) {
  printf(
    "usage: bench [--tag=list] [--not-tag=list] [--filter=text] [--list] [--list-tags]\n"
    "             [--repeat=N] [--min-time=MS] [--seconds=S] [--json=path] [--quiet]\n"
    "             [--peers] [--serve=cttp] [--port=N] [--connect=host:port]\n"
    "             [--conns=N] [--depth=N]\n\n"
    "  --tag=a,b      run only the benchmarks carrying one of these tags\n"
    "  --not-tag=a,b  drop the benchmarks carrying one of these tags\n"
    "  --filter=text  run only the benchmarks whose name contains text\n"
    "  --list         print the selected benchmarks and their tags, run nothing\n"
    "  --list-tags    print the vocabulary and how many benchmarks carry each tag\n"
    "  --repeat=N     keep the median of N runs per benchmark\n"
    "  --min-time=MS  grow the iteration count until one run takes this long\n"
    "  --seconds=S    how long a rate benchmark runs per repetition\n"
    "  --json=path    also write the results as JSON\n"
    "  --quiet        print the comparison table only\n"
    "  --peers        run only what more than one implementation provides\n"
    "  --serve=cttp   listen instead of measuring, and print the port\n"
    "  --connect=a:p  load a server instead of measuring code in this process\n"
  );
}

struct cli_args {
  char const* tags;
  char const* not_tags;
  char const* filter;
  char const* json;
  bool list;
  bool list_tags;
  bool peers;
};

enum arg_read {
  ARG_CONTINUE,
  ARG_DONE
};

static enum arg_read read_arg(struct cli_args* a, char const* arg, int* code) {
  if (strcmp(arg, "--") == 0) { return ARG_CONTINUE; }
  if (strncmp(arg, "--tag=", 6) == 0) {
    a->tags = arg + 6;
    return ARG_CONTINUE;
  }
  if (strncmp(arg, "--not-tag=", 10) == 0) {
    a->not_tags = arg + 10;
    return ARG_CONTINUE;
  }
  if (strncmp(arg, "--filter=", 9) == 0) {
    a->filter = arg + 9;
    return ARG_CONTINUE;
  }
  if (strncmp(arg, "--json=", 7) == 0) {
    a->json = arg + 7;
    return ARG_CONTINUE;
  }
  if (strncmp(arg, "--repeat=", 9) == 0) {
    g_repeat = strtoul(arg + 9, 0, 10);
    return ARG_CONTINUE;
  }
  if (strncmp(arg, "--min-time=", 11) == 0) {
    g_min_time_ns = strtod(arg + 11, 0) * 1e6;
    return ARG_CONTINUE;
  }
  if (strncmp(arg, "--seconds=", 10) == 0) {
    g_seconds = strtod(arg + 10, 0);
    return ARG_CONTINUE;
  }
  if (strcmp(arg, "--list") == 0) {
    a->list = true;
    return ARG_CONTINUE;
  }
  if (strcmp(arg, "--list-tags") == 0) {
    a->list_tags = true;
    return ARG_CONTINUE;
  }
  if (strcmp(arg, "--quiet") == 0) {
    g_quiet = true;
    return ARG_CONTINUE;
  }
  if (strcmp(arg, "--peers") == 0) {
    a->peers = true;
    return ARG_CONTINUE;
  }
  if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
    usage();
    *code = 0;
    return ARG_DONE;
  }
  fprintf(stderr, "bench: unknown flag %s\n", arg);
  usage();
  *code = 2;
  return ARG_DONE;
}

static int validate_args(struct cli_args const* a) {
  if (g_repeat == 0 || g_repeat > 1000) {
    fprintf(stderr, "bench: --repeat=%zu runs nothing or runs forever\n", g_repeat);
    return 2;
  }
  if (a->tags != 0 && !tag_list_valid(a->tags)) {
    fprintf(stderr, "bench: unknown tag in %s\n", a->tags);
    return 2;
  }
  if (a->not_tags != 0 && !tag_list_valid(a->not_tags)) {
    fprintf(stderr, "bench: unknown tag in %s\n", a->not_tags);
    return 2;
  }
  return -1;
}

static size_t peers_filter(bench_item** selected, size_t count) {
  static bench_item* paired[BENCH_ITEMS];
  size_t kept = 0;
  for (size_t i = 0; i < count; i++) {
    size_t peers = 0;
    for (size_t k = 0; k < count; k++) {
      if (strcmp(selected[k]->name, selected[i]->name) == 0) { peers++; }
    }
    if (peers > 1) { paired[kept++] = selected[i]; }
  }
  memcpy(selected, paired, kept * sizeof selected[0]);
  return kept;
}

static size_t select_items(struct cli_args const* a, bench_item** selected) {
  size_t count = 0;
  for (size_t i = 0; i < g_item_count; i++) {
    bench_item* item = g_items[i];
    if (a->tags != 0 && !is_star(a->tags) && !tag_list_holds(a->tags, item->tags)) { continue; }
    if (a->not_tags != 0 && tag_list_holds(a->not_tags, item->tags)) { continue; }
    if (!name_selected(item->name, a->filter)) { continue; }
    selected[count++] = item;
  }
  return a->peers ? peers_filter(selected, count) : count;
}

static int list_selected(bench_item* const* selected, size_t count) {
  for (size_t i = 0; i < count; i++) {
    printf("%-14s %-12s %s\n", selected[i]->impl, selected[i]->tags, selected[i]->name);
  }
  if (count == 0) {
    fprintf(stderr, "bench: no benchmark matched\n");
    return 2;
  }
  return 0;
}

static void run_all(bench_result* results, bench_item* const* selected, size_t count) {
  for (size_t i = 0; i < count; i++) {
    results[i].item = selected[i];
    if (selected[i]->kind == BENCH_ITER) { results[i].iters = scale_iters(&results[i]); }
  }
  for (size_t rep = 0; rep < g_repeat; rep++) {
    for (size_t i = 0; i < count; i++) {
      if (selected[i]->kind == BENCH_ITER) {
        run_iter(&results[i]);
      } else {
        run_rate(&results[i]);
      }
    }
  }
  for (size_t i = 0; i < count; i++) {
    if (g_quiet) { continue; }
    print_result(&results[i]);
    fflush(stdout);
  }
}

int bench_main(int argc, char* argv[]) {
  struct cli_args a = {};
  for (int i = 1; i < argc; i++) {
    int code = 0;
    if (read_arg(&a, argv[i], &code) == ARG_DONE) { return code; }
  }

  int const checked = validate_args(&a);
  if (checked >= 0) { return checked; }
  if (a.list_tags) {
    list_tags();
    return 0;
  }

  qsort(g_items, g_item_count, sizeof g_items[0], compare_items);

  static bench_item* selected[BENCH_ITEMS];
  size_t const count = select_items(&a, selected);
  if (a.list) { return list_selected(selected, count); }
  if (count == 0) {
    fprintf(stderr, "bench: no benchmark matched\n");
    return 2;
  }

  printf(
    "bench: %s, %s, %zu benchmarks, %zu runs each, timer %.0f ns\n",
    build_mode(),
    build_compiler(),
    count,
    g_repeat,
    bench_timer_ns()
  );

  bench_result* results = calloc(count, sizeof *results);
  if (results == 0) {
    fprintf(stderr, "bench: out of memory\n");
    return 2;
  }
  run_all(results, selected, count);

  print_compare(results, count);
  if (a.json != 0) { write_json(a.json, results, count); }
  for (size_t i = 0; i < count; i++) { free(results[i].samples); }
  free(results);

  if (g_failed) {
    printf("bench: a check failed\n");
    return 1;
  }
  return 0;
}
