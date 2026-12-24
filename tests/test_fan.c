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

static void check_fan_csv(void)
{
    fan_curve_t fc = {0};
    CHECK(fan_from_csv(&fc, "70,40,40", "180,80,90") == 3, "csv count");
    CHECK(fc.temp_c[0] == 40, "csv sorted[0]");
    CHECK(fc.temp_c[1] == 41, "csv unique[1]");
    CHECK(fc.temp_c[2] == 70, "csv sorted[2]");

    char t[64], p[64];
    fan_to_csv(&fc, t, sizeof(t), p, sizeof(p));
    CHECK(!strcmp(t, "40,41,70"), "csv roundtrip temps");
    CHECK(!strcmp(p, "80,90,180"), "csv roundtrip pwms");
}

static void check_fan_edit(void)
{
    fan_curve_t fc = {0};
    fan_default(&fc);
    CHECK(fc.n == FAN_POINTS, "default n");

    CHECK(fan_add_point(&fc, -1, -1) == -1, "add rejected on full curve");
    CHECK(fc.n == FAN_POINTS, "full curve stays at max");

    fan_del_point(&fc, fc.n - 1);
    int idx = fan_add_point(&fc, -1, -1);
    CHECK(idx >= 0, "add after delete");
    CHECK(fc.temp_c[idx] > 20 && fc.temp_c[idx] < 105, "auto temp in range");

    idx = fan_set_point(&fc, 0, 95, 250);
    CHECK(fc.temp_c[idx] == 95 || fc.n == 1, "set abs");
    for (int i = 1; i < fc.n; i++)
        CHECK(fc.temp_c[i] > fc.temp_c[i - 1], "strictly increasing");
}

static void check_fan_enable(void)
{
    CHECK(fan_enable_raw(1) == 1, "curve on writes 1");
    CHECK(fan_enable_raw(0) == 2, "curve off writes 2");
    CHECK(fan_raw_is_on(1) == 1, "read 1 is on");
    CHECK(fan_raw_is_on(2) == 0, "read 2 is automatic");
    CHECK(fan_raw_is_on(0) == 0, "read 0 is not on");
    CHECK(fan_raw_is_on(3) == 0, "read 3 is not on");
}

static void check_fan_write_verdict(void)
{
    /* hwmon present, everything verified (asusctl attempted or not) */
    CHECK(fan_write_verdict(0, 8, 8, -1) == FAN_W_VERIFIED, "verdict verified");
    CHECK(fan_write_verdict(0, 8, 8, 1) == FAN_W_VERIFIED, "verdict verified+asusctl");
    /* read-back mismatch keeps staging */
    CHECK(fan_write_verdict(0, 6, 8, 1) == FAN_W_VERIFY_FAIL, "verdict mismatch");
    CHECK(fan_write_verdict(0, 6, 8, -1) == FAN_W_VERIFY_FAIL, "verdict mismatch no-asusctl");
    /* no fan hwmon: the asusctl outcome is everything (the old code
     * claimed plain success here for all three) */
    CHECK(fan_write_verdict(0, -1, -1, 1) == FAN_W_ASUSCTL, "verdict no-hwmon asusctl ok");
    CHECK(fan_write_verdict(0, -1, -1, 0) == FAN_W_FAILED, "verdict no-hwmon asusctl errored");
    CHECK(fan_write_verdict(0, -1, -1, -1) == FAN_W_FAILED, "verdict no-hwmon no-asusctl");
    /* sysfs failed: asusctl rescues or not */
    CHECK(fan_write_verdict(-1, -1, -1, 1) == FAN_W_ASUSCTL, "verdict sysfs-dead asusctl ok");
    CHECK(fan_write_verdict(-1, 6, 8, 0) == FAN_W_FAILED, "verdict sysfs-dead asusctl errored");
    CHECK(fan_write_verdict(-1, 6, 8, -1) == FAN_W_FAILED, "verdict sysfs-dead no-asusctl");
}

static void check_fan_presets(void)
{
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_QUIET), "Quiet"), "preset quiet name");
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_BALANCED), "Balanced"), "preset bal name");
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_PERF), "Performance"), "preset perf name");
    CHECK(!strcmp(fan_preset_name(FAN_PRESET_ACTIVE), "Active (Live)"), "preset active name");

    /* RON parse test with sample RON text */
    static const char *SAMPLE_RON =
        "(\n"
        "    profiles: (\n"
        "        balanced: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (20, 40, 60, 80, 100, 120, 140, 160),\n"
        "                temp: (30, 40, 50, 60, 70, 80, 90, 100),\n"
        "                enabled: true,\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (15, 30, 45, 60, 75, 90, 105, 120),\n"
        "                temp: (35, 45, 55, 65, 75, 85, 95, 105),\n"
        "                enabled: true,\n"
        "            ),\n"
        "        ],\n"
        "        quiet: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (10, 20, 30, 40, 50, 60, 70, 80),\n"
        "                temp: (35, 45, 55, 65, 75, 85, 95, 105),\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (12, 22, 32, 42, 52, 62, 72, 82),\n"
        "                temp: (36, 46, 56, 66, 76, 86, 96, 105),\n"
        "            ),\n"
        "        ],\n"
        "    ),\n"
        ")\n";

    fan_curve_t cpu = {0}, gpu = {0};
    bool c_en = true, g_en = true;
    CHECK(fan_ron_parse(SAMPLE_RON, FAN_PRESET_BALANCED, &cpu, &gpu, &c_en, &g_en) == 0,
          "ron parse balanced");
    CHECK(cpu.n == 8 && cpu.temp_c[0] == 30 && cpu.pwm[0] == 20, "ron bal cpu pt 0");
    CHECK(cpu.temp_c[7] == 100 && cpu.pwm[7] == 160, "ron bal cpu pt 7");
    CHECK(gpu.n == 8 && gpu.temp_c[0] == 35 && gpu.pwm[0] == 15, "ron bal gpu pt 0");
    CHECK(gpu.temp_c[7] == 105 && gpu.pwm[7] == 120, "ron bal gpu pt 7");
    CHECK(c_en && g_en, "ron bal both enabled");

    memset(&cpu, 0, sizeof(cpu));
    memset(&gpu, 0, sizeof(gpu));
    CHECK(fan_ron_parse(SAMPLE_RON, FAN_PRESET_QUIET, &cpu, &gpu, &c_en, &g_en) == 0,
          "ron parse quiet");
    CHECK(cpu.n == 8 && cpu.pwm[0] == 10, "ron quiet cpu");
    CHECK(gpu.n == 8 && gpu.pwm[0] == 12, "ron quiet gpu");
    CHECK(c_en && g_en, "ron quiet enabled defaults true (field absent)");

    /* perf not in sample text -> returns -1 */
    CHECK(fan_ron_parse(SAMPLE_RON, FAN_PRESET_PERF, &cpu, &gpu, NULL, NULL) == -1,
          "ron parse missing perf");

    /* enabled:false parsing + per-fan attribution (GPU off, CPU on) */
    static const char *DISABLED_RON =
        "(\n"
        "    profiles: (\n"
        "        performance: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (10, 20, 30, 40, 50, 60, 70, 80),\n"
        "                temp: (40, 50, 60, 70, 80, 90, 100, 105),\n"
        "                enabled: true,\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (12, 22, 32, 42, 52, 62, 72, 82),\n"
        "                temp: (45, 55, 65, 75, 85, 95, 100, 105),\n"
        "                enabled: false,\n"
        "            ),\n"
        "        ],\n"
        "    ),\n"
        ")\n";
    c_en = g_en = true;
    CHECK(fan_ron_parse(DISABLED_RON, FAN_PRESET_PERF, &cpu, &gpu, &c_en, &g_en) == 0,
          "ron parse disabled perf");
    CHECK(c_en && !g_en, "ron disabled gpu only");

    /* built-in snapshot: Balanced was synced to the live ron on
     * 2026-10-17 (the old GPU table was a different machine's step
     * curve) — pin every point so drift is caught */
    fan_curve_t b_cpu = {0}, b_gpu = {0};
    CHECK(fan_preset_builtin(FAN_PRESET_BALANCED, &b_cpu, &b_gpu) == 0, "builtin balanced");
    static const int bal_ct[8] = { 40, 54, 61, 67, 71, 75, 80, 90 };
    static const int bal_cp[8] = { 22, 75, 80, 98, 125, 160, 190, 210 };
    static const int bal_gt[8] = { 51, 53, 59, 64, 66, 70, 74, 83 };
    static const int bal_gp[8] = { 33, 53, 73, 93, 140, 180, 215, 245 };
    bool bal_ok = b_cpu.n == 8 && b_gpu.n == 8;
    for (int i = 0; i < 8 && bal_ok; i++)
        bal_ok = b_cpu.temp_c[i] == bal_ct[i] && b_cpu.pwm[i] == bal_cp[i] &&
                 b_gpu.temp_c[i] == bal_gt[i] && b_gpu.pwm[i] == bal_gp[i];
    CHECK(bal_ok, "builtin balanced pinned (synced 2026-10-17)");
    fan_curve_t q_cpu = {0}, pfc = {0};
    CHECK(fan_preset_builtin(FAN_PRESET_QUIET, &q_cpu, NULL) == 0 &&
              q_cpu.n == 8 && q_cpu.temp_c[0] == 38 && q_cpu.pwm[7] == 100,
          "builtin quiet spot pins");
    CHECK(fan_preset_builtin(FAN_PRESET_PERF, NULL, &pfc) == 0 &&
              pfc.n == 8 && pfc.temp_c[7] == 105 && pfc.pwm[0] == 78,
          "builtin perf spot pins");
    CHECK(fan_preset_builtin(FAN_PRESET_ACTIVE, &q_cpu, &pfc) == -1,
          "builtin rejects active");

    /* fan_preset_get for Quiet, Balanced, Performance (source is the
     * real /etc/asusd file when present, else the pinned snapshot) */
    fan_curve_t p_cpu = {0}, p_gpu = {0};
    fan_preset_info_t info = {0};
    CHECK(fan_preset_get(NULL, FAN_PRESET_QUIET, &p_cpu, &p_gpu, &info) == 0, "preset get quiet");
    CHECK(p_cpu.n == 8 && p_gpu.n == 8, "quiet 8 points");
    CHECK(p_cpu.temp_c[0] < p_cpu.temp_c[7], "quiet cpu sorted");
    CHECK(p_gpu.temp_c[0] < p_gpu.temp_c[7], "quiet gpu sorted");
    CHECK(info.src == FAN_PSRC_RON || info.src == FAN_PSRC_BUILTIN, "quiet src ron|builtin");

    CHECK(fan_preset_get(NULL, FAN_PRESET_BALANCED, &p_cpu, &p_gpu, &info) == 0, "preset get balanced");
    CHECK(p_cpu.n == 8 && p_gpu.n == 8, "balanced 8 points");
    CHECK(info.src == FAN_PSRC_RON || info.src == FAN_PSRC_BUILTIN, "balanced src ron|builtin");

    CHECK(fan_preset_get(NULL, FAN_PRESET_PERF, &p_cpu, &p_gpu, NULL) == 0, "preset get perf");
    CHECK(p_cpu.n == 8 && p_gpu.n == 8, "perf 8 points");

    /* Active preset with hw: live hwmon when the machine has it, else
     * the seeded init snapshot (machine-dependent, both valid) */
    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    fan_from_csv(&hw.fan_cpu_stock, "30,50,70", "40,80,120");
    fan_from_csv(&hw.fan_gpu_stock, "35,55,75", "50,90,130");
    CHECK(fan_preset_get(&hw, FAN_PRESET_ACTIVE, &p_cpu, &p_gpu, &info) == 0, "preset get active");
    CHECK(p_cpu.n >= 3 && p_cpu.temp_c[0] >= FAN_TMIN && p_cpu.temp_c[p_cpu.n - 1] <= FAN_TMAX,
          "active cpu returns valid curve points");
    CHECK(p_gpu.n >= 3 && p_gpu.temp_c[0] >= FAN_TMIN && p_gpu.temp_c[p_gpu.n - 1] <= FAN_TMAX,
          "active gpu returns valid curve points");
    CHECK(info.src == FAN_PSRC_HWMON || info.src == FAN_PSRC_STOCK, "active src hwmon|stock");

    /* Active preset with hw == NULL falls back to default curve */
    fan_curve_t d_cpu = {0}, d_gpu = {0};
    CHECK(fan_preset_get(NULL, FAN_PRESET_ACTIVE, &d_cpu, &d_gpu, &info) == 0, "active NULL hw");
    CHECK(d_cpu.n == 8 && d_cpu.temp_c[0] == 30, "active NULL falls back to default");
    CHECK(info.src == FAN_PSRC_DEFAULT, "active NULL src default");


    /* Verify startup honesty: settings_load does not overwrite live hwmon curves or set fan_staged */
    char tmp[] = "/tmp/ctron-test-staged-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp staged");
    setenv("CTRON_CONFIG", tmp, 1);

    memset(&hw, 0, sizeof(hw));
    fan_from_csv(&hw.fan_cpu, "40,60,80", "80,140,220");
    fan_from_csv(&hw.fan_gpu, "45,75", "60,200");
    CHECK(settings_save(&hw) == 0, "settings save staged test");

    /* Simulate hw_init with live hwmon curves present */
    hw_state_t live_hw;
    memset(&live_hw, 0, sizeof(live_hw));
    live_hw.has_fan_curve = true;
    fan_from_csv(&live_hw.fan_cpu, "35,65", "50,150");
    fan_from_csv(&live_hw.fan_gpu, "40,70", "60,160");
    live_hw.fan_staged = false;

    CHECK(settings_load(&live_hw) == 0, "settings load on live hw");
    CHECK(!live_hw.fan_staged, "live hw startup does not set fan_staged");
    CHECK(live_hw.fan_cpu.n == 2 && live_hw.fan_cpu.temp_c[0] == 35, "live cpu curve preserved");
    CHECK(live_hw.fan_gpu.n == 2 && live_hw.fan_gpu.temp_c[0] == 40, "live gpu curve preserved");
}

static void check_fcurves_and_fan_fixes(void)
{
    /* 1. Left-nudge cascade on tightly packed curve (no freeze) */
    fan_curve_t fc = {0};
    CHECK(fan_from_csv(&fc, "61,62,63,64,65,66,67,68",
                       "53,53,53,53,53,53,53,53") == 8,
          "packed curve parse");
    int idx = fan_nudge_point(&fc, 4, -1, 0);
    CHECK(idx == 4 && fc.temp_c[4] == 64 && fc.temp_c[3] == 63 &&
              fc.temp_c[0] == 60,
          "left nudge cascades packed neighbours left instead of freezing");
    idx = fan_nudge_point(&fc, 2, +2, 0);
    CHECK(fc.temp_c[idx] == 64 && fc.temp_c[3] == 65 && fc.temp_c[4] == 66,
          "right nudge cascades packed neighbours right");

    /* 2. Monotonic non-decreasing PWM enforcement */
    CHECK(fan_from_csv(&fc, "40,60,80", "50,100,150") == 3, "mono setup");
    idx = fan_nudge_point(&fc, 1, 0, +80); /* 100 -> 180 > 150 */
    CHECK(idx == 1 && fc.pwm[1] == 180 && fc.pwm[2] == 180 && fc.pwm[0] == 50,
          "raising middle PWM lifts higher-temp neighbours");
    idx = fan_nudge_point(&fc, 1, 0, -150); /* 180 -> 30 < 50 */
    CHECK(idx == 1 && fc.pwm[1] == 30 && fc.pwm[0] == 30 && fc.pwm[2] == 180,
          "lowering middle PWM lowers lower-temp neighbours");

    /* 3. 2-point minimum floor on delete + 8-point hardware expansion */
    CHECK(fan_del_point(&fc, 2) >= 0 && fc.n == 2, "del down to 2 points");
    CHECK(fan_del_point(&fc, 1) >= 0 && fc.n == 2, "del floor keeps 2 points");
    fan_curve_t hw8 = {0};
    fan_to_hw8(&fc, &hw8);
    CHECK(hw8.n == FAN_POINTS, "fan_to_hw8 expands 2pt to 8pt");
    for (int i = 1; i < hw8.n; i++) {
        CHECK(hw8.temp_c[i] > hw8.temp_c[i - 1], "hw8 temps strictly inc");
        CHECK(hw8.pwm[i] >= hw8.pwm[i - 1], "hw8 pwms monotonic");
    }

    /* 4. Pure helpers: pct <-> pwm, eval, equal, uncorrupted factory presets */
    CHECK(fan_pwm_to_pct(0) == 0 && fan_pwm_to_pct(255) == 100 &&
              fan_pct_to_pwm(0) == 0 && fan_pct_to_pwm(50) == 128 &&
              fan_pct_to_pwm(100) == 255,
          "fan pct<->pwm helpers");
    fan_curve_t lin = {0};
    fan_from_csv(&lin, "40,80", "50,250");
    CHECK(fan_eval_pwm(&lin, 30) == 50 && fan_eval_pwm(&lin, 60) == 150 &&
              fan_eval_pwm(&lin, 95) == 250,
          "fan_eval_pwm linear interpolation + clamp");
    fan_curve_t lin2 = lin;
    CHECK(fan_curves_equal(&lin, &lin2), "fan_curves_equal identical");
    lin2.pwm[1] = 240;
    CHECK(!fan_curves_equal(&lin, &lin2), "fan_curves_equal detects diff");

    fan_preset_info_t pinfo = {0};
    fan_curve_t p_cpu = {0}, p_gpu = {0}, b_cpu = {0}, b_gpu = {0};
    CHECK(fan_preset_get(NULL, FAN_PRESET_PERF, &p_cpu, &p_gpu, &pinfo) == 0 &&
              pinfo.src == FAN_PSRC_BUILTIN &&
              fan_preset_builtin(FAN_PRESET_PERF, &b_cpu, &b_gpu) == 0 &&
              fan_curves_equal(&p_cpu, &b_cpu) &&
              fan_curves_equal(&p_gpu, &b_gpu),
          "fan_preset_get returns uncorrupted builtin factory curves");

    /* 5. Saved Fan Curves (.fc) CRUD, diff, dry-run, and --fan validation */
    char tmp[] = "/tmp/ctron-test-fc-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp fcurves");
    setenv("CTRON_CONFIG", tmp, 1);

    char gen[FCURVE_NAME_MAX] = "";
    fcurve_gen_name(gen, sizeof(gen));
    CHECK(gen[0] != '\0' && strstr(gen, "-fan-") != NULL,
          "fcurve_gen_name generates valid fan name");

    hw_state_t hw;
    memset(&hw, 0, sizeof(hw));
    hw.has_fan_curve = true;
    hw.fan_cpu_on = true;
    hw.fan_gpu_on = true;
    fan_from_csv(&hw.fan_cpu, "35,50,60,70,78,85,92,100",
                 "30,60,90,120,160,195,225,255");
    fan_from_csv(&hw.fan_gpu, "40,55,65,72,80,88,95,102",
                 "35,70,105,140,175,210,235,255");

    CHECK(fcurve_export("curve-1", &hw) == 0, "fcurve_export");
    CHECK(fcurve_set_note("curve-1", "test note") == 0, "fcurve_set_note init");

    /* Save a GPU-only curve inside a group folder */
    fcurve_meta_t gm;
    fcurve_meta_init(&gm);
    snprintf(gm.note, sizeof(gm.note), "gpu only");
    gm.cpu_on = -1;
    gm.has_cpu = false;
    gm.gpu_on = 1;
    gm.has_gpu = true;
    fan_from_csv(&gm.gpu, "45,75", "64,200");
    CHECK(fcurve_save("oyun/sessiz", &gm) == 0, "fcurve_save grouped");

    char names[16][FCURVE_NAME_MAX];
    int n = fcurve_list(names, 16);
    CHECK(n == 2 && !strcmp(names[0], "curve-1") &&
              !strcmp(names[1], "oyun/sessiz"),
          "fcurve_list sorted including group");

    fcurve_meta_t parsed;
    CHECK(fcurve_parse("curve-1", &parsed) == 0 &&
              !strcmp(parsed.note, "test note") && parsed.saved[0] != '\0' &&
              parsed.cpu_on == 1 && parsed.gpu_on == 1 &&
              fan_curves_equal(&parsed.cpu, &hw.fan_cpu) &&
              fan_curves_equal(&parsed.gpu, &hw.fan_gpu),
          "fcurve_parse roundtrip");

    fcurve_meta_t gparsed;
    CHECK(fcurve_parse("oyun/sessiz", &gparsed) == 0 &&
              gparsed.cpu_on == -1 && !gparsed.has_cpu &&
              gparsed.gpu_on == 1 && gparsed.has_gpu &&
              gparsed.gpu.n == FAN_POINTS,
          "fcurve_parse selective skip + 8pt expansion");

    /* Diff against live hw */
    char diff[128] = "";
    fcurve_diff(&hw, &parsed, diff, sizeof(diff));
    CHECK(fcurve_diff_count(&hw, &parsed) == 0 && !strcmp(diff, "≡ live"),
          "fcurve_diff matches live");
    hw.fan_gpu.pwm[3] = 155;
    fcurve_diff(&hw, &parsed, diff, sizeof(diff));
    CHECK(fcurve_diff_count(&hw, &parsed) == 1 &&
              strstr(diff, "curve-gpu") != NULL,
          "fcurve_diff detects gpu curve change");

    /* Note update + rename with empty group folder cleanup */
    CHECK(fcurve_set_note("oyun/sessiz", "updated") == 0, "fcurve_set_note");
    CHECK(fcurve_rename("oyun/sessiz", "sessiz-v2") == 0, "fcurve_rename");
    char gdir[PATH_MAX];
    snprintf(gdir, sizeof(gdir), "%s/fan_curves/oyun", tmp);
    CHECK(!ut_path_exists(gdir), "empty fan_curves group dir removed");
    CHECK(fcurve_parse("sessiz-v2", &gparsed) == 0 &&
              !strcmp(gparsed.note, "updated"),
          "renamed fcurve preserves note");

    /* Dry-run and CLI cmd_validate("fan", "<saved-curve>") */
    char err[128] = "", dry_buf[256] = "";
    FILE *dryf = tmpfile();
    CHECK(dryf != NULL, "dryf tmpfile");
    if (dryf) {
        CHECK(fcurve_dry_run("sessiz-v2", dryf, err, sizeof(err)) == 0,
              "fcurve_dry_run succeeds");
        rewind(dryf);
        size_t nr = fread(dry_buf, 1, sizeof(dry_buf) - 1, dryf);
        dry_buf[nr] = '\0';
        CHECK(strstr(dry_buf, "fan-gpu") != NULL || strstr(dry_buf, "gpu") != NULL,
              "fcurve_dry_run outputs steps");
        fclose(dryf);
    }
    CHECK(cmd_validate(&hw, "fan", "sessiz-v2", err, sizeof(err)) == 0,
          "cmd_validate accepts saved fan curve name");
    CHECK(cmd_validate(&hw, "fan", "no-such-curve", err, sizeof(err)) != 0,
          "cmd_validate rejects unknown fan curve name");

    CHECK(fcurve_delete("curve-1") == 0 && fcurve_delete("sessiz-v2") == 0,
          "fcurve_delete cleans up");
    snprintf(gdir, sizeof(gdir), "%s/fan_curves", tmp);
    rmdir(gdir);
    rmdir(tmp);
}

static void check_fan_shift(void)
{
    fan_curve_t base, cur;
    fan_from_csv(&base, "40,54,61,67,71,75,80,90", "22,75,80,98,125,160,190,210");

    /* Uniform +20 PWM shift inside bounds */
    cur = base;
    CHECK(fan_shift_all(&cur, 0, 20) &&
              cur.pwm[0] == 42 && cur.pwm[7] == 230 &&
              cur.temp_c[0] == 40 && cur.temp_c[7] == 90,
          "fan_shift_all: uniform +20 PWM preserves temps");

    /* Ceiling clamp at 255: lower points still rise, high points cap at 255 */
    CHECK(fan_shift_from(&cur, &base, 0, 60) &&
              cur.pwm[0] == 82 && cur.pwm[6] == 250 && cur.pwm[7] == 255,
          "fan_shift_from: +60 PWM caps at 255 ceiling");

    /* Drag-back from ceiling restores exact base curve (no flattening) */
    CHECK(fan_shift_from(&cur, &base, 0, 0) == false &&
              fan_curves_equal(&cur, &base),
          "fan_shift_from: returning to delta 0 restores exact base curve");

    /* Floor clamp at 0: low points cap at 0, upper points still drop */
    CHECK(fan_shift_from(&cur, &base, 0, -50) &&
              cur.pwm[0] == 0 && cur.pwm[1] == 25 && cur.pwm[7] == 160,
          "fan_shift_from: -50 PWM caps at 0 floor");

    /* Already pinned at all-255 or all-0 -> returns false (no-op) */
    fan_from_csv(&cur, "30,50,70", "255,255,255");
    CHECK(!fan_shift_all(&cur, 0, 5) && cur.pwm[0] == 255 && cur.pwm[2] == 255,
          "fan_shift_all: all-255 ceiling returns false");
    fan_from_csv(&cur, "30,50,70", "0,0,0");
    CHECK(!fan_shift_all(&cur, 0, -5) && cur.pwm[0] == 0 && cur.pwm[2] == 0,
          "fan_shift_all: all-0 floor returns false");

    /* Performance curve (top already 255): +10 still raises points below 255 */
    fan_from_csv(&cur, "38,62,71,79,83,89,96,105", "47,105,135,163,205,230,255,255");
    CHECK(fan_shift_all(&cur, 0, 10) &&
              cur.pwm[0] == 57 && cur.pwm[5] == 240 &&
              cur.pwm[6] == 255 && cur.pwm[7] == 255,
          "fan_shift_all: raises sub-ceiling points while keeping 255 capped");

    /* Temperature translation stays strictly inside [FAN_TMIN, FAN_TMAX],
     * strictly increasing, and still moves sub-limit points even when an
     * endpoint sits at 20°C or 105°C */
    CHECK(fan_shift_from(&cur, &base, 10, 0) &&
              cur.temp_c[0] == 50 && cur.temp_c[7] == 100 &&
              cur.temp_c[1] - cur.temp_c[0] == 14,
          "fan_shift_from: uniform +10°C shift preserves spacing");
    CHECK(fan_shift_from(&cur, &base, 50, 0) &&
              cur.temp_c[7] == FAN_TMAX && cur.temp_c[6] == FAN_TMAX - 1 &&
              cur.temp_c[0] == 90,
          "fan_shift_from: +50°C clamps cleanly at upper temp ceiling");
    CHECK(fan_shift_from(&cur, &base, 0, 0) == false &&
              fan_curves_equal(&cur, &base),
          "fan_shift_from: drag-back from upper temp wall restores exact base");
    CHECK(fan_shift_from(&cur, &base, -50, 0) &&
              cur.temp_c[0] == FAN_TMIN && cur.temp_c[1] == FAN_TMIN + 1 &&
              cur.temp_c[7] == 40,
          "fan_shift_from: -50°C clamps cleanly at lower temp floor");
    /* Real ASUS curve with endpoints pinned at 20°C and 105°C still shifts middle points */
    fan_from_csv(&cur, "20,53,59,64,66,70,74,105", "0,0,0,0,0,0,0,0");
    CHECK(fan_shift_all(&cur, 2, 0) &&
              cur.temp_c[0] == 22 && cur.temp_c[1] == 55 &&
              cur.temp_c[6] == 76 && cur.temp_c[7] == 105,
          "fan_shift_all: +2°C moves sub-ceiling points when last point is 105°C");
    fan_from_csv(&cur, "20,53,59,64,66,70,74,105", "0,0,0,0,0,0,0,0");
    CHECK(fan_shift_all(&cur, -2, 0) &&
              cur.temp_c[0] == 20 && cur.temp_c[1] == 51 &&
              cur.temp_c[6] == 72 && cur.temp_c[7] == 103,
          "fan_shift_all: -2°C moves above-floor points when first point is 20°C");
    /* Already packed at upper/lower temp limits -> returns false */
    fan_from_csv(&cur, "98,99,100,101,102,103,104,105", "10,20,30,40,50,60,70,80");
    CHECK(!fan_shift_all(&cur, 1, 0) && cur.temp_c[0] == 98 && cur.temp_c[7] == 105,
          "fan_shift_all: upper packed temp limit returns false");
    fan_from_csv(&cur, "20,21,22,23,24,25,26,27", "10,20,30,40,50,60,70,80");
    CHECK(!fan_shift_all(&cur, -1, 0) && cur.temp_c[0] == 20 && cur.temp_c[7] == 27,
          "fan_shift_all: lower packed temp limit returns false");
}

static void check_fan_safety_floor(void)
{
    /* <= 70 C has zero floor; > 70 C follows (T - 70) * 1.2% */
    CHECK(fan_safe_min_pwm(30) == 0 && fan_safe_min_pwm(70) == 0,
          "safety floor is 0 at or below 70 C");
    CHECK(fan_safe_min_pwm(75) == fan_pct_to_pwm(6),  "safety floor at 75 C = 6%");
    CHECK(fan_safe_min_pwm(80) == fan_pct_to_pwm(12), "safety floor at 80 C = 12%");
    CHECK(fan_safe_min_pwm(90) == fan_pct_to_pwm(24), "safety floor at 90 C = 24%");
    CHECK(fan_safe_min_pwm(100) == fan_pct_to_pwm(36), "safety floor at 100 C = 36%");
    CHECK(fan_safe_min_pwm(105) == fan_pct_to_pwm(42), "safety floor at 105 C = 42%");

    /* Curve already above floor -> no-op */
    fan_curve_t safe = {0};
    fan_from_csv(&safe, "40,54,61,67,71,75,80,90", "22,75,80,98,125,160,190,210");
    fan_curve_t before = safe;
    CHECK(!fan_apply_safety_floor(&safe) && fan_curves_equal(&safe, &before),
          "safety floor is no-op on already safe curve");

    /* Dangerous 0%-at-high-temp curve gets lifted above 70 C only */
    fan_curve_t danger = {0};
    fan_from_csv(&danger, "40,60,70,75,85,95", "0,0,0,0,0,10");
    CHECK(fan_apply_safety_floor(&danger), "safety floor lifts unsafe high-temp points");
    CHECK(danger.pwm[0] == 0 && danger.pwm[1] == 0 && danger.pwm[2] == 0,
          "safety floor preserves 0% at <= 70 C");
    CHECK(danger.pwm[3] == fan_safe_min_pwm(75) &&
          danger.pwm[4] == fan_safe_min_pwm(85) &&
          danger.pwm[5] == fan_safe_min_pwm(95),
          "safety floor lifts 75/85/95 C points to exact thermal floor");
    for (int i = 1; i < danger.n; i++)
        CHECK(danger.pwm[i] >= danger.pwm[i - 1], "safety floor keeps PWM monotonic");
}

static void check_fan_mid_unit(void)
{
    /* Builtin MID curves for Quiet / Balanced / Performance */
    fan_curve_t mq = {0}, mb = {0}, mp = {0};
    CHECK(fan_preset_builtin_mid(FAN_PRESET_QUIET, &mq) == 0 && mq.n == 8 &&
              mq.temp_c[0] < mq.temp_c[7] && mq.pwm[0] <= mq.pwm[7],
          "mid builtin quiet valid 8pt");
    CHECK(fan_preset_builtin_mid(FAN_PRESET_BALANCED, &mb) == 0 && mb.n == 8 &&
              mb.temp_c[0] < mb.temp_c[7] && mb.pwm[0] <= mb.pwm[7],
          "mid builtin balanced valid 8pt");
    CHECK(fan_preset_builtin_mid(FAN_PRESET_PERF, &mp) == 0 && mp.n == 8 &&
              mp.temp_c[0] < mp.temp_c[7] && mp.pwm[7] == 255,
          "mid builtin performance valid 8pt");
    CHECK(fan_preset_builtin_mid(FAN_PRESET_ACTIVE, &mq) == -1,
          "mid builtin rejects active");

    /* 3-fan RON parsing (fan: CPU, fan: GPU, fan: MID) */
    static const char *RON_3FAN =
        "(\n"
        "    profiles: (\n"
        "        balanced: [\n"
        "            (\n"
        "                fan: CPU,\n"
        "                pwm: (20, 40, 60, 80, 100, 120, 140, 160),\n"
        "                temp: (30, 40, 50, 60, 70, 80, 90, 100),\n"
        "                enabled: true,\n"
        "            ),\n"
        "            (\n"
        "                fan: GPU,\n"
        "                pwm: (15, 30, 45, 60, 75, 90, 105, 120),\n"
        "                temp: (35, 45, 55, 65, 75, 85, 95, 105),\n"
        "                enabled: true,\n"
        "            ),\n"
        "            (\n"
        "                fan: MID,\n"
        "                pwm: (10, 25, 40, 55, 70, 85, 100, 115),\n"
        "                temp: (32, 42, 52, 62, 72, 82, 92, 102),\n"
        "                enabled: false,\n"
        "            ),\n"
        "        ],\n"
        "    ),\n"
        ")\n";
    fan_curve_t rc = {0}, rg = {0}, rm = {0};
    bool cen = false, gen = false, men = true;
    CHECK(fan_ron_parse_ex(RON_3FAN, FAN_PRESET_BALANCED,
                           &rc, &rg, &rm, &cen, &gen, &men) == 0,
          "fan_ron_parse_ex parses 3-fan RON");
    CHECK(rm.n == 8 && rm.temp_c[0] == 32 && rm.pwm[0] == 10 &&
              rm.temp_c[7] == 102 && rm.pwm[7] == 115 &&
              cen && gen && !men,
          "fan_ron_parse_ex extracts MID curve and enabled:false");

    /* fan_write_verdict_ex: 3-fan vs 2-fan verification */
    CHECK(fan_write_verdict_ex(0, 8, 8, 8, true, -1) == FAN_W_VERIFIED,
          "verdict_ex: 3-fan all 8/8 verified");
    CHECK(fan_write_verdict_ex(0, 8, 8, 5, true, -1) == FAN_W_VERIFY_FAIL,
          "verdict_ex: 3-fan MID mismatch fails verify");
    CHECK(fan_write_verdict_ex(0, 8, 8, -1, false, -1) == FAN_W_VERIFIED,
          "verdict_ex: 2-fan ignores mid=-1");

    /* 3-fan .fc saved fan curve round-trip, summary, diff & 2-fan tolerance */
    char tmp[] = "/tmp/ctron-test-fc3-XXXXXX";
    CHECK(mkdtemp(tmp) != NULL, "mkdtemp 3fan fc");
    setenv("CTRON_CONFIG", tmp, 1);

    hw_state_t hw3;
    memset(&hw3, 0, sizeof(hw3));
    hw3.has_fan_curve = true;
    hw3.has_fan_mid = true;
    hw3.fan_cpu_on = true;
    hw3.fan_gpu_on = true;
    hw3.fan_mid_on = true;
    fan_from_csv(&hw3.fan_cpu, "35,50,60,70,78,85,92,100",
                 "30,60,90,120,160,195,225,255");
    fan_from_csv(&hw3.fan_gpu, "40,55,65,72,80,88,95,102",
                 "35,70,105,140,175,210,235,255");
    fan_from_csv(&hw3.fan_mid, "38,48,58,68,76,84,92,100",
                 "25,50,80,110,145,180,215,255");

    CHECK(fcurve_export("tri-fan", &hw3) == 0, "fcurve_export 3-fan");
    fcurve_meta_t fm;
    CHECK(fcurve_parse("tri-fan", &fm) == 0 && fm.has_mid && fm.mid_on == 1 &&
              fan_curves_equal(&fm.mid, &hw3.fan_mid),
          "fcurve_parse round-trips MID curve");
    char sum[160] = "", diff[128] = "";
    fcurve_summary(&fm, sum, sizeof(sum));
    CHECK(strstr(sum, "mid 38-100°") != NULL, "fcurve_summary includes mid");
    CHECK(fcurve_diff_count(&hw3, &fm) == 0, "3-fan fcurve matches live");
    hw3.fan_mid.pwm[2] = 95;
    fcurve_diff(&hw3, &fm, diff, sizeof(diff));
    CHECK(fcurve_diff_count(&hw3, &fm) == 1 && strstr(diff, "curve-mid") != NULL,
          "3-fan fcurve_diff detects curve-mid");
    /* On a 2-fan host, a 3-fan .fc reports 0 diff for the absent MID fan */
    hw3.has_fan_mid = false;
    CHECK(fcurve_diff_count(&hw3, &fm) == 0,
          "2-fan host ignores MID in 3-fan .fc diff");

    CHECK(fcurve_delete("tri-fan") == 0, "fcurve_delete tri-fan");
    char fdir[PATH_MAX];
    snprintf(fdir, sizeof(fdir), "%s/fan_curves", tmp);
    rmdir(fdir);
    rmdir(tmp);
}

void test_fan_run(void)
{
    check_fan_csv();
    check_fan_edit();
    check_fan_enable();
    check_fan_write_verdict();
    check_fan_presets();
    check_fcurves_and_fan_fixes();
    check_fan_shift();
    check_fan_safety_floor();
    check_fan_mid_unit();
}
