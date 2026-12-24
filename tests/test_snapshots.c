#include "test_harness.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cmds.h"
#include "control.h"
#include "daeboard.h"
#include "fan.h"
#include "hw.h"
#include "modes.h"
#include "profile.h"
#include "settings.h"
#include "telem.h"
#include "tinput.h"
#include "util.h"
#include "display/display.h"

static void check_profiles(void)
{
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    snprintf(hw.model, sizeof(hw.model), "test");
    hw.profile = HW_PERFORMANCE;
    hw.bat_limit = 80;
    fan_from_csv(&hw.fan_cpu, "40,70", "90,200");

    CHECK(profile_export("test-round", &hw) == 0, "export");

    char list[MAX_PROFILES][PROFILE_NAME_MAX];
    int n = profile_list(list, MAX_PROFILES);
    bool seen = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], "test-round"))
            seen = true;
    CHECK(seen, "exported file listed");

    char sum[128];
    CHECK(profile_summary("test-round", sum, sizeof(sum)) == 0, "summary");
    CHECK(strstr(sum, "Performance") != NULL, "summary has profile");

    CHECK(profile_delete("test-round") == 0, "delete");
    CHECK(profile_delete("test-round") != 0, "double delete fails");

    /* import roundtrip from a hand-written file (harmless keys only —
     * curves + flags are handled specially, cmd_run is never called):
     * the '=' split leaves the fan side in the KEY, the old parser
     * never matched it and snapshot curves silently never applied */
    {
        char tmp2[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmp2) != NULL, "roundtrip mkdtemp");
        setenv("CTRON_CONFIG", tmp2, 1);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmp2);
        CHECK(ut_mkdir_p(pdir) == 0, "roundtrip mkdir");
        char pth[460];
        snprintf(pth, sizeof(pth), "%s/rt.ctr", pdir);
        FILE *g = fopen(pth, "w");
        CHECK(g != NULL, "roundtrip open");
        if (g) {
            fputs("# ctron snapshot\n"
                  "[perf]\n"
                  "[power]\n"
                  "fan_cpu = 1\n"
                  "fan_gpu = 1\n"
                  "fan-curve cpu = 40,70 90,200\n"
                  "fan-curve gpu = 45,75 60,220\n"
                  "[light]\n", g);
            fclose(g);
        }
        fan_curve_t keep = hw.fan_cpu;
        fan_default(&hw.fan_cpu);
        fan_default(&hw.fan_gpu);
        hw.fan_cpu_on = hw.fan_gpu_on = false;
        char err2[128];
        CHECK(profile_import("rt", &hw, err2, sizeof(err2)) == 0, "import");
        CHECK(hw.fan_cpu.n == 2 && hw.fan_cpu.temp_c[0] == 40 &&
                  hw.fan_cpu.pwm[1] == 200, "cpu curve restored from file");
        CHECK(hw.fan_gpu.n == 2 && hw.fan_gpu.temp_c[1] == 75 &&
                  hw.fan_gpu.pwm[1] == 220, "gpu curve restored");
        CHECK(hw.fan_cpu_on && hw.fan_gpu_on, "fan flags restored");
        CHECK(hw.fan_staged, "import stages curves for the write");
        hw.fan_cpu = keep;
        unlink(pth);
        rmdir(pdir);
        rmdir(tmp2);
    }

    /* per-core freq limits: export writes "freq = core <id> <mhz>",
     * profile_meta_parse must keep the aggregate m.freq intact (not
     * overwrite it with atoi("core ...") == 0), and profile_import must
     * actually dispatch both new "freq = core ..." and legacy
     * "freq core ..." lines instead of silently dropping them */
    {
        char tmpc[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmpc) != NULL, "percore mkdtemp");
        setenv("CTRON_CONFIG", tmpc, 1);

        hw_state_t phw;
        memset(&phw, 0, sizeof(phw));
        snprintf(phw.model, sizeof(phw.model), "test");
        phw.profile = HW_PERFORMANCE;
        phw.cpu_n = 2;
        phw.cpu_ids[0] = 0;
        phw.cpu_ids[1] = 4;
        phw.cpu_mhz_limit = 5386;
        phw.cpu_mhz_core[0] = 5386;
        phw.cpu_mhz_core[4] = 2400;
        fan_default(&phw.fan_cpu);
        fan_default(&phw.fan_gpu);

        CHECK(profile_export("percore", &phw) == 0, "percore export");
        char pth[460], body[2048] = {0};
        snprintf(pth, sizeof(pth), "%s/profiles/percore.ctr", tmpc);
        CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0, "percore read");
        CHECK(strstr(body, "freq = 5386\n") != NULL, "percore has aggregate");
        CHECK(strstr(body, "freq = core 4 2400\n") != NULL,
              "percore exports '=' syntax");

        profile_meta_t pm;
        CHECK(profile_meta_parse("percore", &pm) == 0 && pm.freq == 5386,
              "percore meta preserves aggregate freq (not 0)");
        char msum[128], fsum[128];
        profile_meta_summary(&pm, msum, sizeof(msum));
        CHECK(profile_summary("percore", fsum, sizeof(fsum)) == 0 &&
                  strcmp(msum, fsum) == 0,
              "profile_meta_summary matches profile_summary");

        /* import dispatch check: cpu 999 is not present in phw, so cmd_run
         * rejects it before touching sysfs — proving both formats dispatch
         * rather than being silently skipped */
        char pnew[460], pleg[460], ierr[128];
        snprintf(pnew, sizeof(pnew), "%s/profiles/pc-new.ctr", tmpc);
        snprintf(pleg, sizeof(pleg), "%s/profiles/pc-leg.ctr", tmpc);
        CHECK(ut_write_file(pnew, "[perf]\nfreq = core 999 2400\n") == 0,
              "write new percore ctr");
        CHECK(ut_write_file(pleg, "[perf]\nfreq core 999 2400\n") == 0,
              "write legacy percore ctr");
        CHECK(profile_import("pc-new", &phw, ierr, sizeof(ierr)) != 0,
              "import dispatches freq = core");
        CHECK(profile_import("pc-leg", &phw, ierr, sizeof(ierr)) != 0,
              "import dispatches legacy freq core");

        unlink(pth);
        unlink(pnew);
        unlink(pleg);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmpc);
        rmdir(pdir);
        rmdir(tmpc);
    }

    /* oversized .ctr must not smash the stack through set_note's
     * offset arithmetic (ASan-proven 2026-10-28); since 2026-11-17 the
     * rewrite REFUSES instead of shortening: the file stays
     * byte-identical and the note is simply not set */
    {
        char tmp3[] = "/tmp/ctron2-test-XXXXXX";
        CHECK(mkdtemp(tmp3) != NULL, "note mkdtemp");
        setenv("CTRON_CONFIG", tmp3, 1);
        char pdir[400];
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmp3);
        CHECK(ut_mkdir_p(pdir) == 0, "note mkdir");
        char pth[460];
        snprintf(pth, sizeof(pth), "%s/notebig.ctr", pdir);
        FILE *g = fopen(pth, "w");
        CHECK(g != NULL, "note open");
        if (g) {
            fputs("# ctron snapshot\n[perf]\n", g);
            for (int i = 0; i < 24; i++)
                fprintf(g, "# pad %04d %0500d\n", i, i); /* ~12 KB */
            fputs("profile = performance\n", g);
            fclose(g);
        }
        long orig_sz = -1;
        struct stat st;
        CHECK(stat(pth, &st) == 0, "note stat");
        orig_sz = st.st_size;
        CHECK(profile_set_note("notebig", "regression") == -1,
              "set_note refuses oversized profile");
        CHECK(stat(pth, &st) == 0 && st.st_size == orig_sz,
              "refused rewrite leaves file byte-identical");
        profile_meta_t m;
        CHECK(profile_meta_parse("notebig", &m) == 0,
              "oversized profile still parseable");
        CHECK(m.note[0] == '\0', "note not set on refuse");

        /* a >511-byte line cannot round-trip either: same refusal */
        g = fopen(pth, "w");
        CHECK(g != NULL, "note reopen");
        if (g) {
            fputs("# ctron snapshot\nprofile = performance\n", g);
            fprintf(g, "pad = %0600d\n", 7);
            fclose(g);
        }
        CHECK(profile_set_note("notebig", "x") == -1,
              "set_note refuses overlong line");

        /* a small profile round-trips normally */
        g = fopen(pth, "w");
        CHECK(g != NULL, "note reopen 2");
        if (g) {
            fputs("# ctron snapshot\n# saved: 2026-11-17 10:00\n"
                  "profile = performance\n", g);
            fclose(g);
        }
        CHECK(profile_set_note("notebig", "hello") == 0, "set_note small ok");
        CHECK(profile_meta_parse("notebig", &m) == 0, "small parse");
        CHECK(!strcmp(m.note, "hello"), "small note round-trip");
        CHECK(profile_set_note("notebig", "") == 0, "note cleared ok");
        CHECK(profile_meta_parse("notebig", &m) == 0, "small parse 2");
        CHECK(m.note[0] == '\0', "note cleared");
        unlink(pth);
        rmdir(pdir);
        rmdir(tmp3);
    }
}

static void check_snapshots(void)
{
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "snap mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);

    char safe[PROFILE_NAME_MAX];
    profile_sanitize_name("oyun/turbo 2", safe, sizeof(safe));
    CHECK(!strcmp(safe, "oyun/turbo-2"), "sanitize group slash");
    profile_sanitize_name("a/../b", safe, sizeof(safe));
    CHECK(!strcmp(safe, "a/--/b"), "sanitize dotdot rejected");
    profile_sanitize_name("//x//y//", safe, sizeof(safe));
    CHECK(!strcmp(safe, "x/y"), "sanitize collapse+trim");
    profile_sanitize_name("..", safe, sizeof(safe));
    CHECK(!strcmp(safe, "p"), "sanitize only dotdot");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    snprintf(hw.model, sizeof(hw.model), "test");
    hw.profile = HW_PERFORMANCE;
    hw.epp = HW_EPP_PERF;
    hw.bat_limit = 80;
    hw.hz_cur = 165;
    hw.cpu_mhz_limit = 5386;
    hw.kbd = HW_KBD_MED;
    hw.fan_cpu_on = hw.fan_gpu_on = true;
    fan_from_csv(&hw.fan_cpu, "40,70", "90,200");
    fan_default(&hw.fan_gpu);

    CHECK(profile_export("grup/t1", &hw) == 0, "export with group");

    char list[MAX_PROFILES][PROFILE_NAME_MAX];
    int n = profile_list(list, MAX_PROFILES);
    bool seen = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i], "grup/t1"))
            seen = true;
    CHECK(seen, "grouped export listed");

    profile_meta_t m;
    CHECK(profile_meta_parse("grup/t1", &m) == 0, "meta parse");
    CHECK(!strcmp(m.profile, "Performance"), "meta profile");
    CHECK(m.hz == 165 && m.bat == 80, "meta hz/bat");
    CHECK(m.fan_cpu_on == 1 && m.fan_gpu_on == 1, "meta fan flags");
    CHECK(m.saved[0] != '\0', "meta saved header");

    char diff[96];
    profile_meta_diff(&hw, &m, diff, sizeof(diff));
    CHECK(!strcmp(diff, "\xe2\x89\xa1 live"), "diff none when equal");
    hw.profile = HW_QUIET;
    profile_meta_diff(&hw, &m, diff, sizeof(diff));
    CHECK(strstr(diff, "profile") != NULL, "diff profile change");
    hw.profile = HW_PERFORMANCE;
    hw.fan_cpu.pwm[0] += 1;
    profile_meta_diff(&hw, &m, diff, sizeof(diff));
    CHECK(strstr(diff, "curve-cpu") != NULL, "diff curve change");
    hw.fan_cpu.pwm[0] -= 1;

    CHECK(profile_set_note("grup/t1", "oyun ayarlari") == 0, "set note");
    CHECK(profile_meta_parse("grup/t1", &m) == 0 &&
              !strcmp(m.note, "oyun ayarlari"), "note roundtrip");
    char sum[128];
    CHECK(profile_summary("grup/t1", sum, sizeof(sum)) == 0 &&
              strstr(sum, "oyun ayarlari") && strstr(sum, "Performance"),
          "summary carries note + fields");

    /* overwriting an existing snapshot preserves its # note: header */
    hw.bat_limit = 60;
    CHECK(profile_export("grup/t1", &hw) == 0, "overwrite export ok");
    CHECK(profile_meta_parse("grup/t1", &m) == 0 &&
              !strcmp(m.note, "oyun ayarlari") && m.bat == 60,
          "overwrite export preserves existing note");
    hw.bat_limit = 80;

    /* selective snapshot via profile_save_meta: omitted fields stay omitted,
     * pl=off, gpu-clock=reset, and per-core caps round-trip + diff cleanly */
    {
        profile_meta_t sel;
        profile_meta_init(&sel);
        snprintf(sel.note, sizeof(sel.note), "selective");
        sel.pl_off = 1;
        sel.gpu_clock = 0; /* reset */
        sel.core_n = 1;
        sel.core_ids[0] = 4;
        sel.core_mhz[0] = 2800;
        CHECK(profile_save_meta("partial", &sel) == 0, "save_meta selective");

        profile_meta_t pm;
        CHECK(profile_meta_parse("partial", &pm) == 0, "parse selective");
        CHECK(pm.profile[0] == '\0' && pm.epp[0] == '\0' &&
                  pm.cpu_boost == -1 && pm.panel_od == -1 &&
                  pm.hz == 0 && pm.bat == 0 &&
                  pm.fan_cpu_on == -1 && pm.fan_gpu_on == -1 &&
                  pm.fan_cpu_t[0] == '\0',
              "omitted fields remain sentinel (-1/0/empty)");
        CHECK(pm.pl_off == 1 && pm.gpu_clock == 0 &&
                  pm.core_n == 1 && pm.core_ids[0] == 4 &&
                  pm.core_mhz[0] == 2800,
              "pl=off, gpu-clock=reset, and core_mhz round-trip");

        hw.cpu_n = 1;
        hw.cpu_ids[0] = 4;
        hw.cpu_mhz_core[4] = 5000;
        hw.pl_off = false;
        profile_meta_diff(&hw, &pm, diff, sizeof(diff));
        CHECK(strstr(diff, "cores") != NULL && strstr(diff, "pl") != NULL &&
                  profile_meta_diff_count(&hw, &pm) == 2,
              "diff detects per-core MHz and pl=off");
        hw.cpu_mhz_core[4] = 2800;
        hw.pl_off = true;
        CHECK(profile_meta_diff_count(&hw, &pm) == 0,
              "selective snapshot matches live when active fields match");
        hw.pl_off = false;
        hw.cpu_n = 0;

        /* selective import without fan lines must NOT clobber fan flags or
         * stage fan curves, and gpu-clock=reset is skipped when unlocked */
        profile_meta_t fanless;
        profile_meta_init(&fanless);
        fanless.gpu_clock = 0;
        CHECK(profile_save_meta("fanless", &fanless) == 0, "save fanless");
        hw.gpu_clock_lock = 0;
        hw.fan_cpu_on = false;
        hw.fan_gpu_on = false;
        hw.fan_staged = false;
        char ferr[128] = "";
        CHECK(profile_import("fanless", &hw, ferr, sizeof(ferr)) == 0,
              "import fanless selective snapshot");
        CHECK(!hw.fan_cpu_on && !hw.fan_gpu_on && !hw.fan_staged,
              "selective import leaves fan flags and fan_staged untouched");
        CHECK(profile_delete("partial") == 0 && profile_delete("fanless") == 0,
              "cleanup selective test files");
    }

    CHECK(profile_rename("grup/t1", "grup/t2") == 0, "rename");
    n = profile_list(list, MAX_PROFILES);
    bool old_gone = true, new_seen = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(list[i], "grup/t1"))
            old_gone = false;
        if (!strcmp(list[i], "grup/t2"))
            new_seen = true;
    }
    CHECK(old_gone && new_seen, "rename reflected in list");
    CHECK(profile_rename("grup/t2", "grup/t2") != 0, "rename onto existing fails");

    CHECK(profile_delete("grup/t2") == 0, "delete");
    char pdir[512];
    snprintf(pdir, sizeof(pdir), "%s/profiles/grup", tmp);
    CHECK(!ut_path_exists(pdir), "empty group subdir cleaned up on last delete");
    snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
    rmdir(pdir);
    rmdir(tmp);
}

/* Snapshot scope: keyboard colour (asusd's TUF aura interface), asusd
 * AC/battery profiles and CPU-ceiling rules. The parser inputs are the
 * exact shapes asusctl 6.5.0 produced on ASUS TUF A-series. Nothing here
 * writes hardware: ctrl_set_aura_ex() is never called (it would reach a
 * running daeboard), only its pure verdict ctrl_aura_supported(). */
static void check_snapshot_scope(void)
{
    /* --- busctl LedModeData --- */
    int mode = 9, zone = 9, rgb = 9;
    CHECK(hw_aura_dbus_parse(
              "(uu(yyy)(yyy)ss) 0 0 0 255 255 0 0 0 \"Med\" \"Right\"",
              &mode, &zone, &rgb) == 0 &&
              mode == 0 && zone == 0 && rgb == 0x00ffff,
          "aura dbus parse: static cyan");
    CHECK(hw_aura_dbus_parse("(uu(yyy)(yyy)ss) 3 0 255 0 128 0 0 0 \"Low\" \"Left\"",
              &mode, &zone, &rgb) == 0 && mode == 3 && rgb == 0xff0080,
          "aura dbus parse: other mode + colour");
    mode = 5;
    CHECK(hw_aura_dbus_parse("u 0", &mode, NULL, &rgb) != 0 && mode == -1,
          "aura dbus parse rejects short output");
    CHECK(hw_aura_dbus_parse("(uu(yyy)(yyy)ss) 0 0 0 256 0 0 0 0 \"Med\" \"Right\"",
              NULL, NULL, &rgb) != 0 && rgb == -1,
          "aura dbus parse rejects out-of-range colour");
    CHECK(hw_aura_dbus_parse(NULL, &mode, NULL, NULL) != 0, "aura dbus parse NULL");

    /* --- busctl SupportedBasicModes --- */
    int ids[AURA_MODES_MAX];
    CHECK(hw_aura_modes_parse("au 1 0", ids, AURA_MODES_MAX) == 1 && ids[0] == 0,
          "aura modes: static-only keyboard");
    CHECK(hw_aura_modes_parse("au 5 0 1 2 3 4", ids, AURA_MODES_MAX) == 5 &&
              ids[4] == 4,
          "aura modes: five-effect keyboard");
    CHECK(hw_aura_modes_parse("au 3 0 1", ids, AURA_MODES_MAX) == -1,
          "aura modes: missing element rejected");
    CHECK(hw_aura_modes_parse("au 13 0 1 2 3 4 5 6 7 8 9 10 11 12",
                              ids, AURA_MODES_MAX) == -1,
          "aura modes: over capacity rejected");
    CHECK(hw_aura_modes_parse("au 2 0 x", ids, AURA_MODES_MAX) == -1,
          "aura modes: garbage element rejected");
    CHECK(hw_aura_modes_parse("au 0", ids, AURA_MODES_MAX) == 0,
          "aura modes: empty list parses");
    CHECK(hw_aura_modes_parse(NULL, ids, AURA_MODES_MAX) == -1 &&
              hw_aura_modes_parse("au 1 0", NULL, AURA_MODES_MAX) == -1,
          "aura modes: NULL arguments");

    /* --- /etc/asusd/aura_tuf.ron --- */
    static const char RON[] =
        "(\n    config_name: \"aura_tuf.ron\",\n    brightness: High,\n"
        "    current_mode: Static,\n    builtins: {\n        Static: (\n"
        "            mode: Static,\n            zone: r#None,\n"
        "            colour1: (\n                r: 0,\n                g: 255,\n"
        "                b: 255,\n            ),\n"
        "            colour2: (\n                r: 10,\n                g: 20,\n"
        "                b: 30,\n            ),\n"
        "            speed: Med,\n            direction: Right,\n        ),\n"
        "    },\n    multizone_on: false,\n)\n";
    mode = rgb = 9;
    CHECK(hw_aura_ron_parse(RON, &mode, &rgb) == 0 && mode == 0 &&
              rgb == 0x00ffff,
          "aura ron: static colour1 (not colour2)");
    static const char RON2[] =
        "(\n    current_mode: Breathe,\n    builtins: {\n"
        "        Static: ( mode: Static, colour1: ( r: 1, g: 2, b: 3, ), ),\n"
        "        Breathe: ( mode: Breathe, colour1: ( r: 250, g: 100, b: 5, ), ),\n"
        "    },\n)\n";
    CHECK(hw_aura_ron_parse(RON2, &mode, &rgb) == 0 && mode == 1 &&
              rgb == 0xfa6405,
          "aura ron: colour comes from the live mode's block");
    CHECK(hw_aura_ron_parse("( current_mode: Disco, builtins: { }, )\n",
                            &mode, &rgb) == -1 && mode == -1 && rgb == -1,
          "aura ron: unknown mode name rejected");
    CHECK(hw_aura_ron_parse(
              "( current_mode: \"Static\", builtins: { \"Static\": ( colour1: "
              "( r: 9, g: 8, b: 7, ) ), }, )\n", &mode, &rgb) == 0 &&
              mode == 0 && rgb == 0x090807,
          "aura ron: quoted keys parse");
    CHECK(hw_aura_ron_parse("( current_mode: Static, )\n", &mode, &rgb) == 0 &&
              mode == 0 && rgb == -1,
          "aura ron: no builtins block leaves the colour unknown");
    CHECK(hw_aura_ron_parse("( brightness: High, )\n", &mode, &rgb) == -1,
          "aura ron: missing current_mode rejected");
    CHECK(hw_aura_ron_parse(NULL, &mode, &rgb) == -1, "aura ron: NULL rejected");

    char lab[24];
    CHECK(!strcmp(hw_aura_mode_label(HW_AURA_MODE_STATIC, lab, sizeof(lab)),
                  "static") &&
              !strcmp(hw_aura_mode_label(HW_AURA_MODE_NONSTATIC, lab, sizeof(lab)),
                      "non-static") &&
              !strcmp(hw_aura_mode_label(1, lab, sizeof(lab)), "breathe") &&
              !strcmp(hw_aura_mode_label(2, lab, sizeof(lab)), "rainbow-cycle") &&
              !strcmp(hw_aura_mode_label(3, lab, sizeof(lab)), "rainbow-wave") &&
              !strcmp(hw_aura_mode_label(10, lab, sizeof(lab)), "pulse") &&
              !strcmp(hw_aura_mode_label(12, lab, sizeof(lab)), "flash") &&
              !strcmp(hw_aura_mode_label(9, lab, sizeof(lab)), "mode 9") &&
              !strcmp(hw_aura_mode_label(99, lab, sizeof(lab)), "mode 99") &&
              !strcmp(hw_aura_mode_label(-1, lab, sizeof(lab)), "--"),
          "aura mode labels (full AuraModeNum incl. gap at 9)");

    /* --- exact AuraModeNum lookup (index 9 is unused) & TUF sysfs fmt --- */
    CHECK(hw_aura_mode_num("static") == 0 &&
          hw_aura_mode_num("Breathe") == 1 &&
          hw_aura_mode_num("rainbow-cycle") == 2 &&
          hw_aura_mode_num("RainbowWave") == 3 &&
          hw_aura_mode_num("Star") == 4 &&
          hw_aura_mode_num("stars") == 4 &&
          hw_aura_mode_num("rain") == 5 &&
          hw_aura_mode_num("highlight") == 6 &&
          hw_aura_mode_num("laser") == 7 &&
          hw_aura_mode_num("ripple") == 8 &&
          hw_aura_mode_num("pulse") == 10 &&
          hw_aura_mode_num("comet") == 11 &&
          hw_aura_mode_num("Flash") == 12 &&
          hw_aura_mode_num("disco") == -1 &&
          hw_aura_mode_name(9) == NULL &&
          hw_aura_tuf_direct_mode(0) && hw_aura_tuf_direct_mode(1) &&
          hw_aura_tuf_direct_mode(2) && hw_aura_tuf_direct_mode(10) &&
          !hw_aura_tuf_direct_mode(3) && !hw_aura_tuf_direct_mode(9),
          "aura exact AuraModeNum table and TUF direct mode set");
    CHECK(hw_aura_ron_parse(
              "( current_mode: Pulse, builtins: { Pulse: ( colour1: "
              "( r: 10, g: 20, b: 30, ) ), }, )\n", &mode, &rgb) == 0 &&
              mode == 10 && rgb == 0x0a141e,
          "aura ron: Pulse maps to exact AuraModeNum 10");
    {
        char pay[48] = {0};
        CHECK(ctrl_aura_tuf_sysfs_fmt(1, 0, "ff00aa", 0, pay, sizeof pay) == 0 &&
                  !strcmp(pay, "1 0 255 0 170 235"),
              "aura tuf sysfs fmt: default speed 235 (Med)");
        CHECK(ctrl_aura_tuf_sysfs_fmt(0, 10, "001122", 245, pay, sizeof pay) == 0 &&
                  !strcmp(pay, "0 10 0 17 34 245"),
              "aura tuf sysfs fmt: cmd=0 pulse fast");
        CHECK(ctrl_aura_tuf_sysfs_fmt(2, 0, "ff0000", 235, pay, sizeof pay) != 0 &&
                  ctrl_aura_tuf_sysfs_fmt(1, 4, "ff0000", 235, pay, sizeof pay) != 0 &&
                  ctrl_aura_tuf_sysfs_fmt(1, 9, "ff0000", 235, pay, sizeof pay) != 0 &&
                  ctrl_aura_tuf_sysfs_fmt(1, 0, "ff0000", 200, pay, sizeof pay) != 0 &&
                  ctrl_aura_tuf_sysfs_fmt(1, 0, "zzzzzz", 235, pay, sizeof pay) != 0,
              "aura tuf sysfs fmt: rejects bad cmd/mode/speed/hex");
    }

    /* --- which effects a keyboard offers --- */
    hw_state_t ahw;
    memset(&ahw, 0, sizeof(ahw));
    int breathe = ctrl_aura_effect_idx("breathe");
    int stat = ctrl_aura_effect_idx("static");
    int pulse = ctrl_aura_effect_idx("pulse");
    int stars = ctrl_aura_effect_idx("stars");
    CHECK(breathe > 0 && stat == 0 && pulse > 0 && stars > 0,
          "aura effect table order");
    CHECK(ctrl_aura_supported(&ahw, breathe) == 1,
          "aura support: unknown keyboard is not judged");
    ahw.has_aura = true;
    ahw.aura_mode_n = 1;
    ahw.aura_modes[0] = 0;
    CHECK(ctrl_aura_supported(&ahw, stat) == 1 &&
              ctrl_aura_supported(&ahw, breathe) == 0,
          "aura support: static-only keyboard (no kbd_rgb_mode)");
    ahw.aura_mode_n = 5;
    for (int i = 0; i < 5; i++)
        ahw.aura_modes[i] = i;
    CHECK(ctrl_aura_supported(&ahw, breathe) == 1 &&
              ctrl_aura_supported(&ahw, stars) == 1 &&
              ctrl_aura_supported(&ahw, pulse) == 0,
          "aura support: exact AuraModeNum membership check");
    /* TUF kbd_rgb_mode unlocks {0,1,2,10} even if asusd claims static-only */
    ahw.has_kbd_rgb_mode = true;
    ahw.aura_mode_n = 1;
    ahw.aura_modes[0] = 0;
    CHECK(!hw_aura_static_only(&ahw) &&
              ctrl_aura_supported(&ahw, stat) == 1 &&
              ctrl_aura_supported(&ahw, breathe) == 1 &&
              ctrl_aura_supported(&ahw, pulse) == 1 &&
              ctrl_aura_supported(&ahw, stars) == 0,
          "aura support: TUF kbd_rgb_mode bypasses unlisted-board static-only");
    ahw.has_kbd_rgb_mode = false;

    char err[128] = "";
    ahw.aura_mode_n = 1;
    ahw.aura_modes[0] = 0;
    CHECK(cmd_validate(&ahw, "aura", "breathe red", err, sizeof(err)) != 0 &&
              strstr(err, "not supported") != NULL,
          "aura dry-run rejects an unsupported effect");
    CHECK(cmd_validate(&ahw, "aura", "static red", err, sizeof(err)) == 0,
          "aura dry-run accepts static");
    CHECK(cmd_validate(&ahw, "aura", "breathe ff0000", err, sizeof(err)) != 0,
          "aura dry-run: effect+hex takes the same verdict");
    CHECK(cmd_validate(&ahw, "aura", "static 1234567", err, sizeof(err)) != 0,
          "aura dry-run: 7 digits is not a colour");
    CHECK(cmd_validate(&ahw, "aura", "static nope", err, sizeof(err)) != 0,
          "aura dry-run: unknown colour name");

    /* --- snapshot form of an aura value --- */
    char a[24];
    CHECK(profile_aura_normalize("static red", a, sizeof(a)) == 0 &&
              !strcmp(a, "static ff0000"),
          "aura normalise: preset name -> hex");
    CHECK(profile_aura_normalize("STATIC FF00FF", a, sizeof(a)) == 0 &&
              !strcmp(a, "static FF00FF"),
          "aura normalise: effect lowercased, hex kept");
    CHECK(ut_ascii_ieq("ice", "Ice") && ut_ascii_ieq("ICE", "Ice") &&
              !ut_ascii_ieq("ice", "Icy") && !ut_ascii_ieq("ice", "icee") &&
              !ut_ascii_ieq(NULL, "x") && ut_ascii_ieq(NULL, NULL),
          "ASCII case-insensitive equality");
    CHECK(profile_aura_normalize("static ice", a, sizeof(a)) == 0 &&
              !strcmp(a, "static 00ffff"),
          "aura normalise: 'ice' matches regardless of the tr_TR I/i fold");
    CHECK(profile_aura_normalize("breathe", a, sizeof(a)) == 0 &&
              !strcmp(a, "breathe 00ffff"),
          "aura normalise: colour-less keeps the command default");
    CHECK(profile_aura_normalize("breathe ff0000", a, sizeof(a)) == 0 &&
              !strcmp(a, "breathe ff0000"),
          "aura normalise: effect + hex");
    CHECK(profile_aura_normalize("static red extra", a, sizeof(a)) != 0,
          "aura normalise: trailing junk rejected");
    CHECK(profile_aura_normalize("disco red", a, sizeof(a)) != 0 && a[0] == '\0',
          "aura normalise: unknown effect clears the output");
    CHECK(profile_aura_normalize("static nope", a, sizeof(a)) != 0,
          "aura normalise: unknown colour");
    char e[32] = "x", h[8] = "x";
    CHECK(profile_aura_split("static 00ffff", e, sizeof(e), h, sizeof(h)) == 0 &&
              !strcmp(e, "static") && !strcmp(h, "00ffff"),
          "aura split");
    CHECK(profile_aura_split("static", e, sizeof(e), h, sizeof(h)) != 0 &&
              e[0] == '\0' && h[0] == '\0',
          "aura split needs a colour");
    CHECK(profile_aura_split("disco 00ffff", e, sizeof(e), h, sizeof(h)) != 0,
          "aura split rejects an unknown effect");

    /* --- round-trip through a .ctr --- */
    char tmp[] = "/tmp/ctron2-test-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "scope mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);
    char pth[460], body[2048] = {0};
    snprintf(pth, sizeof(pth), "%s/profiles/scope.ctr", tmp);

    profile_meta_t m, p;
    profile_meta_init(&m);
    snprintf(m.aura, sizeof(m.aura), "static 1a2b3c");
    m.asusd_ac = HW_PERFORMANCE;
    m.asusd_bat = -1;
    CHECK(profile_save_meta("scope", &m) == 0, "save_meta aura + asusd");
    /* ut_read_file_all trims the trailing newline: aura is the last line */
    CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0 &&
              strstr(body, "\nac-profile = Performance\n") != NULL &&
              strstr(body, "\nbattery-profile = off\n") != NULL &&
              strstr(body, "\n[light]\naura = static 1a2b3c") != NULL,
          ".ctr carries the three new lines");
    CHECK(profile_meta_parse("scope", &p) == 0 &&
              !strcmp(p.aura, "static 1a2b3c") &&
              p.asusd_ac == HW_PERFORMANCE && p.asusd_bat == -1,
          "parse round-trips aura + asusd");
    {
        char sum[160];
        CHECK(profile_summary("scope", sum, sizeof(sum)) == 0 &&
                  strstr(sum, "#1a2b3c") != NULL,
              "list summary shows the keyboard colour");
    }

    m.asusd_ac = -2;
    m.asusd_bat = -2;
    m.aura[0] = '\0';
    CHECK(profile_save_meta("scope", &m) == 0, "save_meta omitted fields");
    CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0 &&
              strstr(body, "ac-profile") == NULL &&
              strstr(body, "battery-profile") == NULL &&
              strstr(body, "aura =") == NULL,
          "omitted fields write no line at all");
    CHECK(profile_meta_parse("scope", &p) == 0 && p.aura[0] == '\0' &&
              p.asusd_ac == -2 && p.asusd_bat == -2,
          "parse keeps the omitted sentinels");

    CHECK(ut_write_file(pth,
                        "[light]\naura = Breathe Ice\n"
                        "[perf]\nac-profile = quiet\nbattery-profile = bogus\n") == 0,
          "write hand-edited ctr");
    CHECK(profile_meta_parse("scope", &p) == 0 &&
              !strcmp(p.aura, "breathe 00ffff") && p.asusd_ac == HW_QUIET &&
              p.asusd_bat == -2,
          "hand-written values normalise; a bad one is skipped");
    CHECK(ut_write_file(pth, "[light]\naura = disco ff0000\n") == 0,
          "write malformed ctr");
    CHECK(profile_meta_parse("scope", &p) == 0 && p.aura[0] == '\0',
          "malformed aura line is dropped, not applied");

    /* --- live capture: only the static effect has a writable number --- */
    hw_state_t lhw;
    memset(&lhw, 0, sizeof(lhw));
    lhw.has_aura = true;
    lhw.aura_mode = HW_AURA_MODE_STATIC;
    lhw.aura_rgb = 0x00ffff;
    lhw.asusd_ac = -1;
    lhw.asusd_bat = HW_QUIET;
    profile_meta_t lm;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(!strcmp(lm.aura, "static 00ffff") && lm.asusd_ac == -1 &&
              lm.asusd_bat == HW_QUIET,
          "live capture: static colour + asusd profiles");
    lhw.aura_mode = 4;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(!strcmp(lm.aura, "stars 00ffff"),
          "live capture: known non-static AuraModeNum captured by name");
    lhw.aura_mode = 10;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(!strcmp(lm.aura, "pulse 00ffff"),
          "live capture: AuraModeNum 10 captured as pulse");
    lhw.aura_mode = 9;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(lm.aura[0] == '\0', "live capture: unmapped mode 9 omitted");
    lhw.aura_mode = HW_AURA_MODE_NONSTATIC;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(lm.aura[0] == '\0', "live capture: nameless non-static mode omitted");
    lhw.has_aura = false;
    lhw.aura_mode = HW_AURA_MODE_STATIC;
    profile_meta_from_hw(&lhw, &lm);
    CHECK(lm.aura[0] == '\0', "live capture: no aura interface omitted");

    lhw.has_aura = true;
    lhw.aura_mode = HW_AURA_MODE_STATIC;
    lhw.aura_rgb = 0x00ffff;
    profile_meta_from_hw(&lhw, &lm);
    char d[192];
    profile_meta_diff(&lhw, &lm, d, sizeof(d));
    CHECK(profile_meta_diff_count(&lhw, &lm) == 0,
          "diff: matching aura + asusd is live");
    snprintf(lm.aura, sizeof(lm.aura), "static ff0000");
    lm.asusd_ac = HW_PERFORMANCE;
    profile_meta_diff(&lhw, &lm, d, sizeof(d));
    CHECK(strstr(d, "aura") != NULL && strstr(d, "asusd-ac") != NULL &&
              strstr(d, "asusd-bat") == NULL &&
              profile_meta_diff_count(&lhw, &lm) == 2,
          "diff: colour and AC profile changes");
    lhw.aura_mode = HW_AURA_MODE_NONSTATIC;
    CHECK(profile_meta_diff_count(&lhw, &lm) == 2,
          "diff: proven static/non-static mismatch counts once per field");
    lhw.aura_mode = 3; /* rainbow-wave */
    lhw.aura_rgb = 0xff0000;
    profile_meta_from_hw(&lhw, &lm);
    snprintf(lm.aura, sizeof(lm.aura), "breathe ff0000");
    CHECK(profile_meta_diff_count(&lhw, &lm) == 1,
          "diff: exact AuraModeNum distinguishes rainbow-wave (3) from breathe (1)");
    snprintf(lm.aura, sizeof(lm.aura), "rainbow-wave 00ff00");
    CHECK(profile_meta_diff_count(&lhw, &lm) == 0,
          "diff: colour-less rainbow-wave ignores colour1");
    lhw.aura_mode = 1; /* breathe */
    lhw.aura_rgb = 0x00ff00;
    profile_meta_from_hw(&lhw, &lm);
    snprintf(lm.aura, sizeof(lm.aura), "breathe ff0000");
    CHECK(profile_meta_diff_count(&lhw, &lm) == 1, "diff: breathe colour mismatch");
    lhw.aura_mode = -1;
    lhw.aura_rgb = -1;
    CHECK(profile_meta_diff_count(&lhw, &lm) == 0,
          "diff: unknown write-only aura state does not fabricate diff");

    /* --- CPU-ceiling rules --- */
    hw_state_t chw;
    memset(&chw, 0, sizeof(chw));
    chw.cpu_vendor = HW_CPU_AMD;
    chw.cpu_n = 4;
    chw.cpu_ids[0] = 0; chw.cpu_ids[1] = 1; chw.cpu_ids[2] = 8; chw.cpu_ids[3] = 9;
    chw.cpu_mhz_min = 400;
    chw.cpu_mhz_max = 5386;
    for (int i = 0; i < 4; i++) {
        chw.cpu_mhz_core_min[chw.cpu_ids[i]] = 400;
        chw.cpu_mhz_core_max[chw.cpu_ids[i]] = 5386;
    }
    chw.core_n = 2;
    chw.core_cpu[0] = 0; chw.core_cpu[1] = 8;
    chw.core_sib[0] = 1;  chw.core_sib[1] = 9;
    chw.core_grp[0] = 0;  chw.core_grp[1] = 1;
    chw.grp_n = 2;
    hw_grp_assign_names(HW_CPU_AMD, chw.grp_kind, chw.grp_n,
                        chw.grp_tok, chw.grp_label);

    profile_meta_t cm;
    profile_meta_init(&cm);
    char cerr[128] = "";
    CHECK(profile_core_rule(&cm, &chw, "4000", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 4000 && cm.core_n == 0,
          "core rule: aggregate");
    CHECK(profile_core_rule(&cm, &chw, "core 8 3000", cerr, sizeof(cerr)) == 0 &&
              cm.grp_n == 0 && cm.core_n == 1 &&
              cm.core_ids[0] == 8 && cm.core_mhz[0] == 3000,
          "core rule: stores one canonical physical core entry");
    /* naming the SMT sibling (9) updates the same canonical core (8) */
    CHECK(profile_core_rule(&cm, &chw, "core 9 3100", cerr, sizeof(cerr)) == 0 &&
              cm.core_n == 1 && cm.core_ids[0] == 8 && cm.core_mhz[0] == 3100,
          "core rule: sibling id canonicalises to primary thread");
    CHECK(profile_core_rule(&cm, &chw, "group ccd1 2800", cerr, sizeof(cerr)) == 0 &&
              cm.grp_n == 1 && !strcmp(cm.grp_tok[0], "ccd1") &&
              cm.grp_mhz[0] == 2800 && cm.core_n == 0,
          "core rule: group stores in group tier and clears prior core exceptions");
    CHECK(profile_core_rule(&cm, &chw, "core 0 3500, core 8 2600",
                            cerr, sizeof(cerr)) == 0 &&
              cm.grp_n == 0 && cm.core_n == 2 &&
              cm.core_ids[0] == 0 && cm.core_mhz[0] == 3500 &&
              cm.core_ids[1] == 8 && cm.core_mhz[1] == 2600,
          "core rule: joined rules");
    profile_meta_t before = cm;
    CHECK(profile_core_rule(&cm, &chw, "5000, core 7 3000", cerr, sizeof(cerr)) != 0 &&
              cm.freq == before.freq && cm.core_n == before.core_n &&
              cerr[0] != '\0',
          "core rule: a bad rule leaves the model untouched");
    CHECK(profile_core_rule(&cm, &chw, "group 5 3000", cerr, sizeof(cerr)) != 0,
          "core rule: group out of range");
    CHECK(profile_core_rule(&cm, &chw, "core 8", cerr, sizeof(cerr)) != 0,
          "core rule: core without a value");
    CHECK(profile_core_rule(&cm, &chw, "abc", cerr, sizeof(cerr)) != 0,
          "core rule: garbage");
    CHECK(profile_core_rule(&cm, &chw, "", cerr, sizeof(cerr)) != 0,
          "core rule: empty");
    CHECK(profile_core_rule(&cm, &chw, "99999", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 5386,
          "core rule: clamped to cpuinfo max");
    CHECK(profile_core_rule(&cm, &chw, "10", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 400,
          "core rule: clamped to cpuinfo min");
    /* core 0 clamped to 400 == cm.freq (400), so compact strips it leaving core 8 */
    CHECK(profile_core_rule(&cm, &chw, "5000, core 0 1", cerr, sizeof(cerr)) == 0 &&
              cm.core_n == 2 && cm.core_ids[0] == 0 && cm.core_mhz[0] == 400 &&
              cm.core_ids[1] == 8 && cm.core_mhz[1] == 2600,
          "core rule: per-core clamp");
    CHECK(profile_core_rule(&cm, &chw, "max", cerr, sizeof(cerr)) == 0 &&
              cm.freq == 5386,
          "core rule: max");
    CHECK(profile_save_meta("cores", &cm) == 0 &&
              profile_meta_parse("cores", &p) == 0 && p.core_n == cm.core_n &&
              p.core_ids[1] == cm.core_ids[1] &&
              p.core_mhz[1] == cm.core_mhz[1] && p.freq == cm.freq &&
              !strcmp(p.topo, cm.topo),
          "core rule: result + # topo: round-trip through .ctr");
    CHECK(profile_core_rule(&cm, &chw, "group ccd1 2800, clear", cerr, sizeof(cerr)) == 0 &&
              cm.grp_n == 0 && cm.core_n == 0 && cm.freq == 5386,
          "core rule: clear drops both group and per-core lists");
    chw.core_n = 0; /* topology unknown: thread ids still work */
    CHECK(profile_core_rule(&cm, &chw, "core 9 2000", cerr, sizeof(cerr)) == 0 &&
              cm.core_n == 1 && cm.core_ids[0] == 9 && cm.core_mhz[0] == 2000,
          "core rule: works without topology");
    CHECK(profile_core_rule(&cm, &chw, "group 0 2000", cerr, sizeof(cerr)) != 0,
          "core rule: group needs topology");
    CHECK(profile_core_rule(NULL, &chw, "4000", cerr, sizeof(cerr)) != 0 &&
              profile_core_rule(&cm, NULL, "4000", cerr, sizeof(cerr)) != 0,
          "core rule: NULL arguments");

    CHECK(profile_delete("scope") == 0 && profile_delete("cores") == 0,
          "scope cleanup");
    char pdir[400];
    snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
    rmdir(pdir);
    rmdir(tmp);
}

/* Build a synthetic Zen topology with `c0` cores on CCD0 and `c1` cores on
 * CCD1 (`c1 == 0` -> 1-CCD), SMT on (`smt == true`) or off, split-SMT
 * (`0..N-1` + `N..2N-1`) or adjacent-SMT (`2k, 2k+1`). */
static void make_synth_topo(hw_state_t *hw, int c0, int c1,
                            bool smt, bool adj_smt)
{
    memset(hw, 0, sizeof(*hw));
    snprintf(hw->model, sizeof(hw->model), "ASUS TUF Gaming A-series");
    hw->cpu_vendor = HW_CPU_AMD;
    hw->cpu_mhz_min = 400;
    hw->cpu_mhz_max = 5386;
    hw->cpu_mhz_limit = 5386;
    hw->bat_limit = 80;
    fan_default(&hw->fan_cpu);
    fan_default(&hw->fan_gpu);

    int cores = c0 + c1;
    hw->core_n = cores;
    hw->grp_n = (c1 > 0) ? 2 : 1;
    hw->cpu_n = smt ? (cores * 2) : cores;
    for (int i = 0; i < hw->cpu_n; i++) {
        hw->cpu_ids[i] = i;
        hw->cpu_mhz_core[i] = 5386;
        hw->cpu_mhz_core_min[i] = 400;
        hw->cpu_mhz_core_max[i] = 5386;
    }
    for (int k = 0; k < cores; k++) {
        if (!smt) {
            hw->core_cpu[k] = k;
            hw->core_sib[k] = -1;
        } else if (adj_smt) {
            hw->core_cpu[k] = 2 * k;
            hw->core_sib[k] = 2 * k + 1;
        } else {
            hw->core_cpu[k] = k;
            hw->core_sib[k] = k + cores;
        }
        hw->core_grp[k] = (k < c0) ? 0 : 1;
    }
    hw_grp_assign_names(HW_CPU_AMD, hw->grp_kind, hw->grp_n,
                        hw->grp_tok, hw->grp_label);
}

static void check_snapshot_topology_v2(void)
{
    char tmp[] = "/tmp/ctron2-topo-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "topo v2 mkdtemp");
    setenv("CTRON_CONFIG", tmp, 1);

    hw_state_t hw88, hw66, hw64, hw55, hw80, hw88_nosmt, hw88_adj;
    make_synth_topo(&hw88, 8, 8, true, false);
    make_synth_topo(&hw66, 6, 6, true, false);
    make_synth_topo(&hw64, 6, 4, true, false);
    make_synth_topo(&hw55, 5, 5, true, false);
    make_synth_topo(&hw80, 8, 0, true, false);
    make_synth_topo(&hw88_nosmt, 8, 8, false, false);
    make_synth_topo(&hw88_adj, 8, 8, true, true);

    /* 1. Topology fingerprints distinguish all BIOS downcore & SMT shapes */
    char fp88[64], fp66[64], fp64[64], fp55[64], fp80[64], fp_ns[64], fp_adj[64];
    hw_topology_fingerprint(&hw88, fp88, sizeof(fp88));
    hw_topology_fingerprint(&hw66, fp66, sizeof(fp66));
    hw_topology_fingerprint(&hw64, fp64, sizeof(fp64));
    hw_topology_fingerprint(&hw55, fp55, sizeof(fp55));
    hw_topology_fingerprint(&hw80, fp80, sizeof(fp80));
    hw_topology_fingerprint(&hw88_nosmt, fp_ns, sizeof(fp_ns));
    hw_topology_fingerprint(&hw88_adj, fp_adj, sizeof(fp_adj));

    CHECK(!strcmp(fp88, "32t/16c/8+8"), "fp: 8+8 split-SMT");
    CHECK(!strcmp(fp66, "24t/12c/6+6"), "fp: 6+6 split-SMT");
    CHECK(!strcmp(fp64, "20t/10c/6+4") && !strcmp(fp55, "20t/10c/5+5") &&
              strcmp(fp64, fp55) != 0,
          "fp: asymmetric 6+4 vs 5+5 never collide");
    CHECK(!strcmp(fp80, "16t/8c/8") && !strcmp(fp_ns, "16t/16c/8+8") &&
              strcmp(fp80, fp_ns) != 0,
          "fp: 1-CCD 8+0 vs 2-CCD SMT-off 8+8 never collide");
    CHECK(!strcmp(fp_adj, "32t/16c/8+8/adj") && strcmp(fp88, fp_adj) != 0,
          "fp: adjacent SMT distinguished from split SMT");

    /* Sparse runtime offline hole & empty/small buffer safety */
    {
        hw_state_t sp1 = hw88, sp2 = hw88, zhw;
        memset(&zhw, 0, sizeof(zhw));
        /* drop cpu4 in sp1 vs cpu12 in sp2 */
        sp1.cpu_n = 31;
        for (int i = 0, w = 0; i < 32; i++)
            if (i != 4) sp1.cpu_ids[w++] = i;
        sp2.cpu_n = 31;
        for (int i = 0, w = 0; i < 32; i++)
            if (i != 12) sp2.cpu_ids[w++] = i;
        char s1[64], s2[64], tiny[6], z[16];
        hw_topology_fingerprint(&sp1, s1, sizeof(s1));
        hw_topology_fingerprint(&sp2, s2, sizeof(s2));
        hw_topology_fingerprint(&hw88, tiny, sizeof(tiny));
        hw_topology_fingerprint(&zhw, z, sizeof(z));
        CHECK(!strcmp(s1, "31t/16c/8+8@0-3,5-31") &&
                  !strcmp(s2, "31t/16c/8+8@0-11,13-31") &&
                  strcmp(s1, s2) != 0,
              "fp: sparse runtime CPU holes distinguished");
        CHECK(strlen(tiny) == 5 && z[0] == '\0',
              "fp: bounded truncation and empty on cpu_n=0");
    }

    /* Pure core lookup helpers */
    CHECK(hw_cpu_to_core(&hw88, 24) == 8 &&
              hw_cpu_canonical(&hw88, 24) == 8 &&
              hw_cpu_sibling(&hw88, 8) == 24 &&
              hw_cpu_sibling(&hw88, 24) == 8 &&
              hw_cpu_sibling(&hw88_nosmt, 5) == -1 &&
              hw_cpu_to_core(&hw88, 99) == -1 &&
              hw_cpu_to_core(NULL, 0) == -1,
          "hw_cpu_to_core / canonical / sibling helpers");

    /* 2. 30w-silent bloat collapse: 32 equal core lines -> 1 aggregate line */
    {
        char pdir[460], pth[500], body[2048] = {0};
        snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
        CHECK(ut_mkdir_p(pdir) == 0, "v2 profiles dir");
        snprintf(pth, sizeof(pth), "%s/silent30.ctr", pdir);
        FILE *f = fopen(pth, "w");
        CHECK(f != NULL, "silent30 write");
        if (f) {
            fputs("[perf]\nfreq = 2401\n", f);
            for (int c = 0; c < 32; c++)
                fprintf(f, "freq = core %d 2401\n", c);
            fclose(f);
        }
        profile_meta_t m;
        CHECK(profile_meta_parse("silent30", &m) == 0 && m.core_n == 32,
              "parse keeps raw legacy lines without hw");
        profile_meta_compact(&hw88, &m);
        CHECK(m.freq == 2401 && m.grp_n == 0 && m.core_n == 0 &&
                  !strcmp(m.topo, "32t/16c/8+8"),
              "30w-silent compacts to aggregate-only + topo");
        CHECK(profile_save_meta("silent30", &m) == 0 &&
                  ut_read_file_all(pth, body, sizeof(body)) == 0 &&
                  strstr(body, "\nfreq = 2401\n") != NULL &&
                  strstr(body, "freq = core") == NULL &&
                  strstr(body, "freq = group") == NULL,
              "saved 30w-silent has zero core/group bloat");
    }

    /* 3. 45w-turbo collapse & cross-topology behavior (8+8 -> 6+6 / 5+5 / 8+0) */
    {
        hw_state_t live = hw88;
        for (int k = 8; k < 16; k++) {
            live.cpu_mhz_core[live.core_cpu[k]] = 3686;
            live.cpu_mhz_core[live.core_sib[k]] = 3686;
        }
        CHECK(profile_export("turbo45", &live) == 0, "export turbo45");
        char pth[500], body[2048] = {0}, err[256] = "";
        snprintf(pth, sizeof(pth), "%s/profiles/turbo45.ctr", tmp);
        CHECK(ut_read_file_all(pth, body, sizeof(body)) == 0 &&
                  strstr(body, "# topo: 32t/16c/8+8\n") != NULL &&
                  strstr(body, "\nfreq = 5386\nfreq = group ccd1 3686\n") != NULL &&
                  strstr(body, "freq = core") == NULL,
              "turbo45 exports 1 aggregate + 1 group line (not 16 thread lines)");

        /* Works seamlessly across 8+8, 6+6, 6+4, and 5+5! */
        CHECK(profile_dry_run("turbo45", &hw88, NULL, err, sizeof(err)) == 0 &&
                  profile_dry_run("turbo45", &hw66, NULL, err, sizeof(err)) == 0 &&
                  profile_dry_run("turbo45", &hw64, NULL, err, sizeof(err)) == 0 &&
                  profile_dry_run("turbo45", &hw55, NULL, err, sizeof(err)) == 0,
              "group-tier turbo45 applies cleanly across 8+8, 6+6, 6+4, 5+5");

        /* Refused cleanly on 8+0 (1-CCD: ccd1 absent)! */
        CHECK(profile_dry_run("turbo45", &hw80, NULL, err, sizeof(err)) != 0 &&
                  strstr(err, "ccd1") != NULL,
              "turbo45 refused on 8+0 with explicit ccd1 error");
    }

    /* 4. Exception inside a group (`freq=5000, group ccd1=3600, core 8=5000`) is
     *    NEVER stripped just because core 8 == aggregate freq! */
    {
        profile_meta_t m, p;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw88, "5000, group ccd1 3600, core 8 5000",
                                err, sizeof(err)) == 0,
              "group + same-as-agg core exception rule parses");
        CHECK(m.freq == 5000 && m.grp_n == 1 && !strcmp(m.grp_tok[0], "ccd1") &&
                  m.grp_mhz[0] == 3600 && m.core_n == 1 &&
                  m.core_ids[0] == 8 && m.core_mhz[0] == 5000,
              "compact keeps core 8 = 5000 override over group ccd1 = 3600");
        CHECK(profile_save_meta("exc", &m) == 0 &&
                  profile_meta_parse("exc", &p) == 0 &&
                  p.freq == 5000 && p.grp_n == 1 && p.core_n == 1 &&
                  p.core_ids[0] == 8 && p.core_mhz[0] == 5000,
              "group + core exception round-trips losslessly");

        /* Later group rule clears earlier core exception in that same group */
        CHECK(profile_core_rule(&m, &hw88, "group ccd1 3400", err, sizeof(err)) == 0 &&
                  m.grp_n == 1 && m.grp_mhz[0] == 3400 && m.core_n == 0,
              "later group rule overrides earlier core exception in same group");
    }

    /* 5. Selective snapshot with freq=0 + equal per-core caps NEVER promotes
     *    to aggregate freq; full-group selective snapshot folds to group only */
    {
        profile_meta_t m;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw88, "core 0 3500, core 1 3500",
                                err, sizeof(err)) == 0 &&
              m.freq == 0 && m.grp_n == 0 && m.core_n == 2,
              "selective freq=0 + 2 equal cores stays 2 core lines (not agg)");

        profile_meta_init(&m);
        for (int k = 8; k < 16; k++) {
            m.core_ids[m.core_n] = hw88.core_cpu[k];
            m.core_mhz[m.core_n] = 3600;
            m.core_n++;
        }
        profile_meta_compact(&hw88, &m);
        CHECK(m.freq == 0 && m.grp_n == 1 && !strcmp(m.grp_tok[0], "ccd1") &&
                  m.grp_mhz[0] == 3600 && m.core_n == 0,
              "selective freq=0 + all 8 cores of CCD1 folds to group ccd1");

        /* Setting both groups with freq=0 keeps 2 group rules (no agg promotion),
         * while setting both groups when freq > 0 collapses into aggregate! */
        CHECK(profile_core_rule(&m, &hw88, "group ccd0 3600", err, sizeof(err)) == 0 &&
                  m.freq == 0 && m.grp_n == 2 && m.core_n == 0,
              "selective freq=0 + both groups equal stays 2 group lines");
        CHECK(profile_core_rule(&m, &hw88, "5386, group ccd0 3200, group ccd1 3200",
                                err, sizeof(err)) == 0 &&
                  m.freq == 3200 && m.grp_n == 0 && m.core_n == 0,
              "owned freq>0 + all cores/groups equal collapses to aggregate");
    }

    /* 6. 1-CCD 6-core non-uniform patterns (5/5/5/5/4/4 and 5/4/5/4/5/4) */
    {
        hw_state_t hw60;
        make_synth_topo(&hw60, 6, 0, true, false);
        profile_meta_t m;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw60, "5000, core 4 4000, core 5 4000",
                                err, sizeof(err)) == 0 &&
                  m.freq == 5000 && m.grp_n == 0 && m.core_n == 2,
              "6-core 5/5/5/5/4/4 stays freq + 2 core lines");
        CHECK(profile_core_rule(&m, &hw60,
                                "clear, 5000, core 1 4000, core 3 4000, core 5 4000",
                                err, sizeof(err)) == 0 &&
                  m.freq == 5000 && m.grp_n == 0 && m.core_n == 3,
              "6-core 5/4/5/4/5/4 stays freq + 3 core lines");
    }

    /* 7. # topo: mismatch guard catches shifted core IDs even when present! */
    {
        profile_meta_t m;
        profile_meta_init(&m);
        char err[256] = "";
        CHECK(profile_core_rule(&m, &hw88, "5386, core 12 3686",
                                err, sizeof(err)) == 0 &&
                  !strcmp(m.topo, "32t/16c/8+8"),
              "8+8 per-core snapshot stamps 32t/16c/8+8");
        CHECK(profile_save_meta("pc12", &m) == 0, "save pc12");

        /* On 6+6 (0..23), cpu 12 IS present (now SMT sibling of c0 on CCD0!),
         * so presence alone would pass — # topo: guard MUST reject it! */
        CHECK(hw_cpu_present(&hw66, 12), "cpu 12 is present on 6+6");
        CHECK(profile_dry_run("pc12", &hw66, NULL, err, sizeof(err)) != 0 &&
                  strstr(err, "topology mismatch") != NULL,
              "# topo: guard rejects shifted present cpu 12 on 6+6");
        CHECK(profile_import("pc12", &hw66, err, sizeof(err)) != 0 &&
                  strstr(err, "topology mismatch") != NULL,
              "profile_import rejects shifted core before any write");

        /* Compacting pc12 while on 6+6 must preserve core 12 AND 32t/16c/8+8 */
        profile_meta_t p;
        CHECK(profile_meta_parse("pc12", &p) == 0, "parse pc12");
        profile_meta_compact(&hw66, &p);
        CHECK(p.core_n == 1 && p.core_ids[0] == 12 &&
                  !strcmp(p.topo, "32t/16c/8+8"),
              "compact on mismatched topology never drops core or forges # topo:");
    }

    /* 8. Pre-apply atomic validation: zero partial writes on bad later line */
    {
        char pth[500], err[256] = "";
        snprintf(pth, sizeof(pth), "%s/profiles/badmid.ctr", tmp);
        /* First step would stage a fan curve if executed; later lines fail */
        CHECK(ut_write_file(pth,
                            "[power]\n"
                            "fan_cpu = 1\n"
                            "fan-curve cpu = 40,70 90,200\n"
                            "profle = quiet\n"
                            "freq = core 999 3000\n") == 0,
              "write multi-error ctr");
        hw_state_t t_hw = hw88;
        t_hw.fan_cpu_on = false;
        t_hw.fan_staged = false;
        CHECK(profile_import("badmid", &t_hw, err, sizeof(err)) != 0 &&
                  strstr(err, "2 errors") != NULL &&
                  strstr(err, "profle") != NULL &&
                  strstr(err, "999") != NULL &&
                  !t_hw.fan_cpu_on && !t_hw.fan_staged,
              "profile_import rejects multi-error ctr with zero partial state");

        /* mode_apply pre-check rejects before running step 1 */
        CHECK(mode_apply(&t_hw, "fan-curve cpu 40,70 90,200, freq core 999 3000",
                         err, sizeof(err)) != 0 &&
                  !t_hw.fan_staged,
              "mode_apply pre-validates all steps before running step 1");
    }

    /* 9. 3-tier profile_cores_differ accuracy */
    {
        hw_state_t lhw = hw88;
        for (int k = 8; k < 16; k++) {
            lhw.cpu_mhz_core[lhw.core_cpu[k]] = 3600;
            lhw.cpu_mhz_core[lhw.core_sib[k]] = 3600;
        }
        lhw.cpu_mhz_core[8] = 5000;
        lhw.cpu_mhz_core[24] = 5000;

        profile_meta_t m;
        profile_meta_init(&m);
        char err[128] = "";
        CHECK(profile_core_rule(&m, &hw88, "5386, group ccd1 3600, core 8 5000",
                                err, sizeof(err)) == 0,
              "build 3-tier meta for diff");
        CHECK(!profile_cores_differ(&lhw, &m),
              "3-tier diff: exact match on agg + group + core exception is live");
        lhw.cpu_mhz_core[8] = 3600;
        lhw.cpu_mhz_core[24] = 3600;
        CHECK(profile_cores_differ(&lhw, &m),
              "3-tier diff: detects missing core 8 exception inside CCD1");
        CHECK(profile_cores_differ(&hw66, &m),
              "3-tier diff: flags incompatible topology as differing");
    }

    /* 10. Hybrid Intel Raptor Lake snapshot export, E-core cap, 2-limit PL,
     *     and symbolic group preservation across vendor mismatch */
    {
        hw_state_t rhw;
        memset(&rhw, 0, sizeof rhw);
        snprintf(rhw.model, sizeof rhw.model, "ASUS TUF Gaming F16");
        rhw.cpu_vendor = HW_CPU_INTEL;
        rhw.cpu_mhz_min = 400;
        rhw.cpu_mhz_max = 5000;
        rhw.cpu_mhz_limit = 5000;
        rhw.pl_n = 2;
        rhw.pl1 = 45;
        rhw.pl2 = 55;
        rhw.pl3 = -1;
        rhw.bat_limit = 80;
        fan_default(&rhw.fan_cpu);
        fan_default(&rhw.fan_gpu);
        rhw.cpu_n = 20;
        rhw.core_n = 14;
        rhw.grp_n = 2;
        rhw.grp_kind[0] = HW_CORE_P;
        rhw.grp_kind[1] = HW_CORE_E;
        hw_grp_assign_names(HW_CPU_INTEL, rhw.grp_kind, rhw.grp_n,
                            rhw.grp_tok, rhw.grp_label);
        for (int i = 0; i < 20; i++) {
            rhw.cpu_ids[i] = i;
            rhw.cpu_mhz_core_min[i] = 400;
            rhw.cpu_mhz_core_max[i] = (i < 12) ? 5000 : 3700;
            rhw.cpu_mhz_core[i] = rhw.cpu_mhz_core_max[i];
        }
        for (int k = 0; k < 6; k++) {
            rhw.core_cpu[k] = 2 * k;
            rhw.core_sib[k] = 2 * k + 1;
            rhw.core_grp[k] = 0;
            rhw.core_kind[k] = HW_CORE_P;
        }
        for (int k = 0; k < 8; k++) {
            rhw.core_cpu[6 + k] = 12 + k;
            rhw.core_sib[6 + k] = -1;
            rhw.core_grp[6 + k] = 1;
            rhw.core_kind[6 + k] = HW_CORE_E;
        }

        /* Stock uncapped hybrid CPU: export emits ONLY freq = 5000 + pl = 45,55
         * (zero spurious E-core overrides!), and diff is 0 */
        CHECK(profile_export("raptor-stock", &rhw) == 0, "export raptor-stock");
        char rpth[500], rbody[2048] = {0}, rerr[256] = "";
        snprintf(rpth, sizeof rpth, "%s/profiles/raptor-stock.ctr", tmp);
        CHECK(ut_read_file_all(rpth, rbody, sizeof rbody) == 0 &&
                  strstr(rbody, "# topo: 20t/14c/6P+8E/adj\n") != NULL &&
                  strstr(rbody, "\nfreq = 5000\n") != NULL &&
                  strstr(rbody, "freq = group") == NULL &&
                  strstr(rbody, "freq = core") == NULL &&
                  strstr(rbody, "\npl = 45,55\n") != NULL,
              "raptor-stock: zero redundant E-core overrides + 2-limit pl = 45,55");
        profile_meta_t rm;
        CHECK(profile_meta_parse("raptor-stock", &rm) == 0 &&
                  rm.pl_n == 2 && rm.pl1 == 45 && rm.pl2 == 55 && rm.pl3 == 0 &&
                  !profile_cores_differ(&rhw, &rm) &&
                  profile_meta_diff_count(&rhw, &rm) == 0,
              "raptor-stock: round-trips 2-limit PL and zero diff on stock hybrid");

        /* Cap all E-cores to 3000 -> compacts to freq = group e 3000 */
        for (int i = 12; i < 20; i++)
            rhw.cpu_mhz_core[i] = 3000;
        CHECK(profile_export("raptor-ecap", &rhw) == 0, "export raptor-ecap");
        snprintf(rpth, sizeof rpth, "%s/profiles/raptor-ecap.ctr", tmp);
        rbody[0] = '\0';
        CHECK(ut_read_file_all(rpth, rbody, sizeof rbody) == 0 &&
                  strstr(rbody, "\nfreq = 5000\nfreq = group e 3000\n") != NULL &&
                  strstr(rbody, "freq = core") == NULL,
              "raptor-ecap: compacts E-core cap to freq = group e 3000");

        /* Refused cleanly on AMD Dual-CCD (group 'e' absent), and compact
         * on AMD preserves symbolic grp_tok = "e" untouched! */
        CHECK(profile_dry_run("raptor-ecap", &hw88, NULL, rerr, sizeof rerr) != 0 &&
                  strstr(rerr, "'e'") != NULL,
              "raptor-ecap refused on AMD Dual-CCD (group 'e' absent)");
        profile_meta_t em;
        CHECK(profile_meta_parse("raptor-ecap", &em) == 0, "parse raptor-ecap");
        profile_meta_compact(&hw88, &em);
        CHECK(em.grp_n == 1 && !strcmp(em.grp_tok[0], "e") &&
                  em.grp_mhz[0] == 3000,
              "compact on mismatched vendor preserves symbolic group 'e' intact");

        /* Single E-core cap on hybrid CPU must NOT emit redundant group e 3700! */
        for (int i = 12; i < 20; i++)
            rhw.cpu_mhz_core[i] = 3700;
        rhw.cpu_mhz_core[19] = 3000;
        CHECK(profile_export("raptor-one-e", &rhw) == 0, "export raptor-one-e");
        snprintf(rpth, sizeof rpth, "%s/profiles/raptor-one-e.ctr", tmp);
        rbody[0] = '\0';
        CHECK(ut_read_file_all(rpth, rbody, sizeof rbody) == 0 &&
                  strstr(rbody, "\nfreq = 5000\n") != NULL &&
                  strstr(rbody, "freq = group") == NULL &&
                  strstr(rbody, "\nfreq = core 19 3000\n") != NULL,
              "raptor-one-e: single E-core cap emits core 19 only (no redundant group e 3700)");

        /* Portable preset pl = B60 round-trips as B60 on 2-limit host & diffs cleanly */
        rhw.pl1 = 60; rhw.pl2 = 75;
        snprintf(rpth, sizeof rpth, "%s/profiles/b60-snap.ctr", tmp);
        CHECK(ut_write_file(rpth, "[power]\npl = B60\n") == 0, "write b60-snap");
        profile_meta_t bm;
        CHECK(profile_meta_parse("b60-snap", &bm) == 0 &&
                  !strcmp(bm.pl_preset, "B60") && bm.pl_n == 0 &&
                  bm.pl1 == 60 && bm.pl2 == 75 && bm.pl3 == 75 &&
                  profile_meta_diff_count(&rhw, &bm) == 0,
              "pl = B60 parses as portable preset and matches 2-limit 60/75W live");
        CHECK(profile_save_meta("b60-snap", &bm) == 0 &&
                  ut_read_file_all(rpth, rbody, sizeof rbody) == 0 &&
                  strstr(rbody, "\npl = B60\n") != NULL,
              "pl = B60 round-trips back to 'pl = B60' (never expands to 3-limit)");
        CHECK(profile_dry_run("b60-snap", &rhw, NULL, rerr, sizeof rerr) == 0 &&
                  profile_dry_run("b60-snap", &hw88, NULL, rerr, sizeof rerr) == 0,
              "pl = B60 validates cleanly on both 2-limit Intel and 3-limit AMD");

        /* Explicit 3-limit numeric PL on 2-limit host MUST show diff (never == live) */
        rhw.pl1 = 45; rhw.pl2 = 55;
        snprintf(rpth, sizeof rpth, "%s/profiles/pl3-on-2.ctr", tmp);
        CHECK(ut_write_file(rpth, "[power]\npl = 45,55,55\n") == 0, "write pl3-on-2");
        profile_meta_t m3;
        char d3[128] = "";
        CHECK(profile_meta_parse("pl3-on-2", &m3) == 0 &&
                  m3.pl_preset[0] == '\0' && m3.pl_n == 3,
              "explicit 3-limit pl parses with pl_n=3");
        profile_meta_diff(&rhw, &m3, d3, sizeof d3);
        CHECK(profile_meta_diff_count(&rhw, &m3) == 1 &&
                  strstr(d3, "pl") != NULL &&
                  profile_dry_run("pl3-on-2", &rhw, NULL, rerr, sizeof rerr) != 0,
              "3-limit numeric pl on 2-limit host reports pl diff and fails dry-run");

        /* Explicit 2-limit numeric PL on 3-limit host also reports pl diff */
        hw88.pl_n = 3; hw88.pl1 = 45; hw88.pl2 = 55; hw88.pl3 = 55;
        snprintf(rpth, sizeof rpth, "%s/profiles/pl2-on-3.ctr", tmp);
        CHECK(ut_write_file(rpth, "[power]\npl = 45,55\n") == 0, "write pl2-on-3");
        profile_meta_t m2;
        CHECK(profile_meta_parse("pl2-on-3", &m2) == 0 &&
                  profile_meta_diff_count(&hw88, &m2) == 1 &&
                  profile_dry_run("pl2-on-3", &hw88, NULL, rerr, sizeof rerr) != 0,
              "2-limit numeric pl on 3-limit host reports pl diff and fails dry-run");

        /* Portable cpu-temp = off round-trips as 'off' (never collapses to 95 C on Intel!) */
        snprintf(rpth, sizeof rpth, "%s/profiles/ct-off.ctr", tmp);
        CHECK(ut_write_file(rpth, "[power]\ncpu-temp = off\n") == 0, "write ct-off");
        profile_meta_t mct;
        char csum[160] = "";
        CHECK(profile_meta_parse("ct-off", &mct) == 0 && mct.cpu_temp == -1,
              "cpu-temp = off parses as portable -1 sentinel (not 95 C)");
        profile_meta_summary(&mct, csum, sizeof csum);
        CHECK(strstr(csum, "temp off") != NULL,
              "cpu-temp = off summary prints 'temp off'");
        CHECK(profile_save_meta("ct-off", &mct) == 0 &&
                  ut_read_file_all(rpth, rbody, sizeof rbody) == 0 &&
                  strstr(rbody, "\ncpu-temp = off") != NULL &&
                  strstr(rbody, "cpu-temp = 95") == NULL,
              "cpu-temp = off round-trips to 'cpu-temp = off' on save");
        rhw.tcc_iface = HW_TCC_COOLING;
        rhw.cpu_tjmax_c = 110;
        rhw.tcc_max_offset = 15;
        snprintf(rhw.paths.tcc_cur, sizeof rhw.paths.tcc_cur, "/sys/class/thermal/cooling_device2/cur_state");
        rhw.cpu_temp_lim = 110;
        CHECK(profile_meta_diff_count(&rhw, &mct) == 0 &&
                  profile_dry_run("ct-off", &rhw, NULL, rerr, sizeof rerr) == 0,
              "cpu-temp = off matches live Intel TjMax 110 C (0 diff, dry-run ok)");
        rhw.cpu_temp_lim = 100;
        CHECK(profile_meta_diff_count(&rhw, &mct) == 1,
              "cpu-temp = off reports diff when Intel TCC live is throttled to 100 C");
        hw88.cpu_temp_lim = 95;
        CHECK(profile_meta_diff_count(&hw88, &mct) == 0,
              "cpu-temp = off matches live AMD 95 C stock ceiling");
        hw88.cpu_temp_lim = 85;
        CHECK(profile_meta_diff_count(&hw88, &mct) == 1,
              "cpu-temp = off reports diff when AMD Tctl live is 85 C");
        {
            char cap[256] = "";
            profile_capture_line(&rhw, cap, sizeof cap);
            CHECK(strstr(cap, "tcc 100°C") != NULL && strstr(cap, "tctl") == NULL,
                  "profile_capture_line labels Intel TCC as 'tcc' (not 'tctl')");
        }

        (void)profile_delete("raptor-stock");
        (void)profile_delete("raptor-ecap");
        (void)profile_delete("raptor-one-e");
        (void)profile_delete("b60-snap");
        (void)profile_delete("pl3-on-2");
        (void)profile_delete("pl2-on-3");
        (void)profile_delete("ct-off");
    }

    /* cleanup */
    (void)profile_delete("silent30");
    (void)profile_delete("turbo45");
    (void)profile_delete("exc");
    (void)profile_delete("pc12");
    (void)profile_delete("badmid");
    char pdir[460];
    snprintf(pdir, sizeof(pdir), "%s/profiles", tmp);
    rmdir(pdir);
    rmdir(tmp);
}

void test_snapshots_run(void)
{
    check_profiles();
    check_snapshots();
    check_snapshot_scope();
    check_snapshot_topology_v2();
}
