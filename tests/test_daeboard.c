#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "daeboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static int checks;

#define CHECK(cond, name)                                                   \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s (%s:%d)\n", name, __FILE__, __LINE__); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

int main(void)
{
    char buf[32];
    char cmd[32], val[64];
    const char *text =
        "[enter]\n"
        "down = color 000000 120\n"
        "[f6]\n"
        "ctron = profile performance\n";

    /* brightness formatting boundaries */
    CHECK(db_fmt_brightness(0, buf, (int)sizeof buf) == 0 &&
          strcmp(buf, "brightness 0") == 0, "bri 0 ok");
    CHECK(db_fmt_brightness(3, buf, (int)sizeof buf) == 0 &&
          strcmp(buf, "brightness 3") == 0, "bri 3 ok");
    CHECK(db_fmt_brightness(-1, buf, (int)sizeof buf) != 0, "bri negative rejected");
    CHECK(db_fmt_brightness(4, buf, (int)sizeof buf) != 0, "bri 4 rejected");
    CHECK(db_fmt_brightness(9, buf, (int)sizeof buf) != 0, "bri 9 rejected");
    CHECK(db_fmt_brightness(1, NULL, 32) != 0 &&
          db_fmt_brightness(1, buf, 13) != 0, "bri null/small buffer rejected");

    /* color formatting boundaries */
    CHECK(db_fmt_color("ccfffe", buf, (int)sizeof buf) == 0 &&
          strcmp(buf, "color ccfffe") == 0, "color lowercase ok");
    CHECK(db_fmt_color("00FFAB", buf, (int)sizeof buf) == 0 &&
          strcmp(buf, "color 00FFAB") == 0, "color uppercase ok");
    CHECK(db_fmt_color("zzfffe", buf, (int)sizeof buf) != 0, "color non-hex rejected");
    CHECK(db_fmt_color("fffff", buf, (int)sizeof buf) != 0 &&
          db_fmt_color("fffffff", buf, (int)sizeof buf) != 0 &&
          db_fmt_color("", buf, (int)sizeof buf) != 0 &&
          db_fmt_color(NULL, buf, (int)sizeof buf) != 0 &&
          db_fmt_color("ccfffe", buf, 13) != 0,
          "color length/null/small buffer rejected");

    /* binds parsing */
    CHECK(db_action_in(text, "f6", cmd, (int)sizeof cmd, val, (int)sizeof val) == 0,
          "action found");
    CHECK(strcmp(cmd, "profile") == 0 && strcmp(val, "performance") == 0, "action pair");
    CHECK(db_action_in(text, "enter", cmd, (int)sizeof cmd, val, (int)sizeof val) != 0,
          "light row has no ctron action");

    const char *skip =
        "[f6]\n"
        "ctron note without equals\n"
        "ctrone = profile quiet\n"
        "ctron = hz 60\n";
    CHECK(db_action_in(skip, "f6", cmd, (int)sizeof cmd, val, (int)sizeof val) == 0,
          "bad ctron lines do not hide a later action");
    CHECK(strcmp(cmd, "hz") == 0 && strcmp(val, "60") == 0,
          "later ctron assignment is the one kept");

    /* CTRON_SYSFS_ROOT offline shield must hard-block daemon IPC */
    {
        char err[16];
        memset(err, 'x', sizeof err);
        setenv("CTRON_SYSFS_ROOT", "/tmp/ctron-db-offline-shield", 1);
        CHECK(db_up() == 0 && db_up_cached(1) == 0,
              "offline shield disables daeboard ping");
        CHECK(db_set_brightness(2) != 0 && db_set_color("00ffff") != 0 &&
              db_quit() != 0,
              "offline shield blocks daeboard writes and quit");
        CHECK(db_reload(err, (int)sizeof err) != 0 && err[0] == '\0',
              "offline shield blocks reload and initializes err cleanly");
        unsetenv("CTRON_SYSFS_ROOT");
    }

    /* reload failure must still leave a defined err string: callers
     * branch on err[0], which would read uninitialized memory when the
     * daemon is simply absent (guard skips when one is running) */
    {
        char err[8];
        memset(err, 'x', sizeof err);
        if (db_reload(err, (int)sizeof err) != 0)
            CHECK(err[0] == '\0', "reload failure initializes err");
    }

    if (failures) {
        fprintf(stderr, "%d failed in %d checks\n", failures, checks);
        return 1;
    }
    printf("daeboard tests ok (%d checks)\n", checks);
    return 0;
}
