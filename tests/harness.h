#ifndef CTTP_TESTS_HARNESS_H
#define CTTP_TESTS_HARNESS_H

#include <stdbool.h>
#include <stddef.h>

#include "cttp/cttp.h"

/* Every check prints a line, so a passing run states what it proved and a
   failing one adds file:line. Separate streams: the pass log on stdout, the
   failures on stderr, so "test_cttp 2>&1 >/dev/null" still shows what broke. */
void harness_case(char const* name);
void harness_check(bool ok, char const* file, int line, char const* expr);
int harness_report(void);

/* A view against a literal, which is what both suites compare most. */
bool harness_str_is(struct cttp_str s, char const* lit);

#define CHECK(cond) harness_check(!!(cond), __FILE__, __LINE__, #cond)
#define CHECK_STR(actual, expected) CHECK(harness_str_is((actual), (expected)))
#define CHECK_RESULT(actual, expected) CHECK((int)(actual) == (int)(expected))

#endif
