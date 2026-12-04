#include "test_harness.h"

int g_test_failures = 0;

int main(void)
{
    test_fan_run();
    test_util_config_run();
    test_hw_parse_run();
    test_snapshots_run();
    test_sysfs_mock_run();

    if (g_test_failures) {
        fprintf(stderr, "%d failure(s)\n", g_test_failures);
        return 1;
    }
    printf("core tests ok\n");
    return 0;
}
