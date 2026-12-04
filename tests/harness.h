#ifndef CTTP_TESTS_HARNESS_H
#define CTTP_TESTS_HARNESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cttp/cttp.h"

/* Tests register before main: a constructor, or .CRT$XCU on MSVC. */
struct cttp_suite {
  char const* name;
  void (*setup)(void);
  void (*teardown)(void);
};

struct cttp_test {
  struct cttp_suite* suite;
  char const* name;
  char const* tags;
  char const* file;
  int line;
  void (*fn)(void);
  struct cttp_test* next;
};

void harness_register(struct cttp_test* t);
int harness_run(int argc, char* argv[]);

void harness_case(char const* name);
void harness_check(bool ok, char const* file, int line, char const* expr);
/* Wide comparison: a size_t result never passes through int on the way in. */
void harness_check_u64(
  uint64_t actual,
  uint64_t expected,
  char const* file,
  int line,
  char const* expr
);
int harness_report(void);

bool harness_str_is(cttp_str s, char const* lit);

#define CHECK(cond) harness_check(!!(cond), __FILE__, __LINE__, #cond)
#define CHECK_STR(actual, expected) CHECK(harness_str_is((actual), (expected)))
#define CHECK_U64(actual, expected) \
  harness_check_u64(                \
    (uint64_t)(actual),             \
    (uint64_t)(expected),           \
    __FILE__,                       \
    __LINE__,                       \
    #actual " == " #expected        \
  )
#define CHECK_RESULT(actual, expected) CHECK_U64((actual), (expected))

#if defined(_MSC_VER) && !defined(__clang__)
  #pragma section(".CRT$XCU", read)
  #define HARNESS_CTOR(fn)                                              \
    static void fn(void);                                               \
    __declspec(allocate(".CRT$XCU")) static void (*ct_##fn)(void) = fn; \
    static void fn(void)
#elif defined(__clang__) || defined(__GNUC__)
  #define HARNESS_CTOR(fn) __attribute__((constructor)) static void fn(void)
#else
  #error "no pre-main registration hook: build with clang, gcc or msvc"
#endif

/* One per file, above the first TEST. */
#define SUITE(name_) static struct cttp_suite g_suite = {.name = name_};

#define SETUP(fn)                    \
  static void fn(void);              \
  HARNESS_CTOR(harness_setup_##fn) { \
    g_suite.setup = fn;              \
  }

#define TEARDOWN(fn)                    \
  static void fn(void);                 \
  HARNESS_CTOR(harness_teardown_##fn) { \
    g_suite.teardown = fn;              \
  }

#define TEST(name_, tags_)              \
  static void cttp_case_##name_(void);  \
  static struct cttp_test c_##name_ = { \
    .suite = &g_suite,                  \
    .name = #name_,                     \
    .tags = tags_,                      \
    .file = __FILE__,                   \
    .line = __LINE__,                   \
    .fn = cttp_case_##name_,            \
  };                                    \
  HARNESS_CTOR(harness_reg_##name_) {   \
    harness_register(&c_##name_);       \
  }                                     \
  static void cttp_case_##name_(void)

#endif
