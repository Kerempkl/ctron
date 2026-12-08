#include "test_harness.h"

#include <string.h>

int g_test_failures = 0;
int g_test_checks = 0;

typedef struct {
    const char *name;
    void (*run)(void);
} test_suite_t;

static int suite_selected(const char *name, int argc, char **argv)
{
    if (argc <= 1)
        return 1;
    for (int i = 1; i < argc; i++) {
        if (strstr(name, argv[i]) != NULL)
            return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const test_suite_t suites[] = {
        { "fan",         test_fan_run },
        { "util_config", test_util_config_run },
        { "hw_parse",    test_hw_parse_run },
        { "snapshots",   test_snapshots_run },
        { "sysfs_mock",  test_sysfs_mock_run },
    };

    int ran = 0;
    for (size_t i = 0; i < sizeof(suites) / sizeof(suites[0]); i++) {
        if (!suite_selected(suites[i].name, argc, argv))
            continue;
        int c0 = g_test_checks;
        int f0 = g_test_failures;
        suites[i].run();
        int dc = g_test_checks - c0;
        int df = g_test_failures - f0;
        printf("  %-12s : %3d checks (%s)\n",
               suites[i].name, dc, df ? "FAIL" : "ok");
        ran++;
    }

    if (ran == 0) {
        fprintf(stderr, "test_core: no suite matched filter\n");
        return 2;
    }
    if (g_test_failures) {
        fprintf(stderr, "%d failure(s) in %d checks\n",
                g_test_failures, g_test_checks);
        return 1;
    }
    printf("core tests ok (%d checks)\n", g_test_checks);
    return 0;
}
