/* Tiny shared test helpers: count checks, print one line per failure, and let each
   test program return a nonzero exit code if anything failed. (test_math.c predates
   this file and carries its own copy.) */
#ifndef SPIRIT_TEST_CHECK_H
#define SPIRIT_TEST_CHECK_H

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

static inline void check_true(int condition, const char* expr, int line) {
    g_checks++;
    if (!condition) { g_failures++; printf("  FAIL line %d: %s\n", line, expr); }
}

static inline void check_near(float actual, float expected, float eps, const char* expr, int line) {
    g_checks++;
    if (!(fabsf(actual - expected) <= eps)) {
        g_failures++;
        printf("  FAIL line %d: %s\n         got %.7f, expected %.7f\n", line, expr, (double)actual, (double)expected);
    }
}

static inline void check_str(const char* actual, const char* expected, int line) {
    g_checks++;
    if (strcmp(actual, expected) != 0) {
        g_failures++;
        printf("  FAIL line %d: text differs\n    got:      %s\n    expected: %s\n", line, actual, expected);
    }
}

#define CHECK(cond)         check_true((cond) ? 1 : 0, #cond, __LINE__)
#define CHECK_NEAR(a, b)    check_near((a), (b), 1e-5f, #a " == " #b, __LINE__)
#define CHECK_STR(a, b)     check_str((a), (b), __LINE__)

typedef void (*TestFn)(void);
static inline void run_test(const char* name, TestFn fn) {
    int failures_before = g_failures, checks_before = g_checks;
    fn();
    printf("%-34s %s (%d checks)\n", name, g_failures == failures_before ? "ok  " : "FAIL", g_checks - checks_before);
}

#endif