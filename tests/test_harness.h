#ifndef CTRON_TEST_HARNESS_H
#define CTRON_TEST_HARNESS_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>

extern int g_test_failures;
extern int g_test_checks;

#define CHECK(cond, name)                                                     \
    do {                                                                      \
        g_test_checks++;                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s (%s:%d)\n", name, __FILE__, __LINE__);   \
            g_test_failures++;                                                \
        }                                                                     \
    } while (0)

void test_fan_run(void);
void test_util_config_run(void);
void test_hw_parse_run(void);
void test_snapshots_run(void);
void test_sysfs_mock_run(void);

#endif /* CTRON_TEST_HARNESS_H */
