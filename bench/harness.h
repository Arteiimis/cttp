#ifndef CTTP_BENCH_HARNESS_H
#define CTTP_BENCH_HARNESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BENCH_NOTE_MAX 8
#define BENCH_ITEMS 128

typedef enum bench_kind {
  BENCH_ITER,
  BENCH_RATE,
} bench_kind;

typedef struct bench_item {
  char const* impl;
  char const* name;
  char const* tags;
  char const* file;
  int line;
  bench_kind kind;
  void (*fn)(void);
  struct bench_item* next;
} bench_item;

typedef struct bench_note {
  char const* name;
  double value;
  double expect;
  double epsilon;
  bool checked;
  bool failed;
} bench_note;

void bench_register(bench_item* item);
int bench_main(int argc, char* argv[]);

size_t bench_iters(void);
double bench_seconds(void);
void bench_count(size_t ops, size_t bytes);
void bench_unit(char const* unit);
void bench_extra(char const* name, double value);
void bench_expect(char const* name, double value, double expect, double epsilon);
void bench_fail(char const* message);
double bench_now_ns(void);
double bench_timer_ns(void);

#define BENCH_JOIN_(a, b) a##b
#define BENCH_JOIN(a, b) BENCH_JOIN_(a, b)

#if defined(_MSC_VER) && !defined(__clang__)
  #pragma section(".CRT$XCU", read)
  #define BENCH_LINK_(token, fn) __declspec(allocate(".CRT$XCU")) static void (*token)(void) = (fn);
#elif defined(__clang__) || defined(__GNUC__)
  #define BENCH_LINK_(token, fn)                                 \
    __attribute__((constructor, used)) static void token(void) { \
      (fn)();                                                    \
    }
#else
  #error "no pre-main registration hook: build with clang, gcc or msvc"
#endif

#define BENCH_IMPL(name) static char const* g_bench_impl = (name);

#define BENCH_ENTRY_(id_, text_, tags_, kind_)                              \
  static void BENCH_JOIN(bench_case_, id_)(void);                           \
  static struct bench_item BENCH_JOIN(bench_item_, id_) = {                 \
    .name = (text_),                                                        \
    .tags = (tags_),                                                        \
    .file = __FILE__,                                                       \
    .line = __LINE__,                                                       \
    .kind = (kind_),                                                        \
    .fn = BENCH_JOIN(bench_case_, id_),                                     \
  };                                                                        \
  static void BENCH_JOIN(bench_attach_, id_)(void) {                        \
    BENCH_JOIN(bench_item_, id_).impl = g_bench_impl;                       \
    bench_register(&BENCH_JOIN(bench_item_, id_));                          \
  }                                                                         \
  BENCH_LINK_(BENCH_JOIN(bench_link_, id_), BENCH_JOIN(bench_attach_, id_)) \
  static void BENCH_JOIN(bench_case_, id_)(void)

#define BENCH(text, tags) BENCH_ENTRY_(__LINE__, text, tags, BENCH_ITER)
#define BENCH_RATE(text, tags) BENCH_ENTRY_(__LINE__, text, tags, BENCH_RATE)

#endif
