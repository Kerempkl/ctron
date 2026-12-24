#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "settings.h"
#include "util.h"
#include "modes.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

int ut_sudo_fallback_allowed(void)
{
    if (ut_sys_root())
        return 0;
    return g_prefs.write_pref != PREF_NO_SUDO;
}

prefs_t g_prefs = {
    .poll_ms          = 250,
    .write_pref       = PREF_ASUSCTL_FIRST,
    .theme            = 0,
    .gpu_temp         = true,
    .fan_safety_floor = true,
    .startup_view     = 0,
    .startup_snapshot = "",
    .swap_left        = false,
    .telem_top        = false,
    .left_pct         = 33,
    .split_pct        = 55,
    .telem_h          = 5,
};

/* ---- boot_id & startup_snapshot helpers ------------------------------- */

int settings_boot_id(char *out, size_t n)
{
    if (!out || n < 2)
        return -1;
    out[0] = '\0';
    if (ut_read_file("/proc/sys/kernel/random/boot_id", out, n) != 0)
        return -1;
    char *t = ut_trim(out);
    if (!t[0]) {
        out[0] = '\0';
        return -1;
    }
    if (t != out)
        memmove(out, t, strlen(t) + 1);
    return 0;
}

static bool snap_name_valid(const char *s)
{
    if (!s || !s[0])
        return false;
    size_t len = strlen(s);
    if (len >= SETTINGS_SNAP_MAX)
        return false;
    if (s[0] == '/' || s[len - 1] == '/')
        return false;
    const char *seg = s;
    for (size_t i = 0; i <= len; i++) {
        char c = s[i];
        if (c == '/' || c == '\0') {
            size_t slen = (size_t)(&s[i] - seg);
            if (slen == 0)
                return false;
            if ((slen == 1 && seg[0] == '.') ||
                (slen == 2 && seg[0] == '.' && seg[1] == '.'))
                return false;
            seg = &s[i + 1];
            continue;
        }
        if (!(isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-'))
            return false;
    }
    return true;
}

void settings_set_startup_snapshot(const char *name)
{
    if (!name || !name[0] || !snap_name_valid(name)) {
        g_prefs.startup_snapshot[0] = '\0';
        return;
    }
    snprintf(g_prefs.startup_snapshot, sizeof(g_prefs.startup_snapshot),
             "%s", name);
}

static void settings_patch_startup_snapshot(void)
{
    char path[500], tmp[520];
    settings_file(path, sizeof(path));
    FILE *in = fopen(path, "r");
    if (!in)
        return;

    FILE *out = ut_atomic_begin(path, tmp, sizeof(tmp));
    if (!out) {
        fclose(in);
        return;
    }

    char line[256];
    bool replaced = false;
    int r;
    while ((r = ut_fgets_full(line, sizeof(line), in)) != 0) {
        if (r < 0) {
            /* refuse non-round-trip rewrite (A5 contract) */
            fclose(in);
            fclose(out);
            unlink(tmp);
            return;
        }
        char copy[256];
        snprintf(copy, sizeof(copy), "%s", line);
        char *eq = strchr(copy, '=');
        if (eq) {
            *eq = '\0';
            if (!strcmp(ut_trim(copy), "startup_snapshot")) {
                if (!replaced) {
                    fprintf(out, "startup_snapshot = %s\n",
                            g_prefs.startup_snapshot);
                    replaced = true;
                }
                continue;
            }
        }
        size_t l = strlen(line);
        fputs(line, out);
        if (l == 0 || line[l - 1] != '\n')
            fputc('\n', out);
    }
    fclose(in);

    if (!replaced)
        fprintf(out, "startup_snapshot = %s\n", g_prefs.startup_snapshot);
    if (ut_atomic_commit(out, tmp, path) != 0)
        ut_log("settings: cannot update startup_snapshot in %s", path);
}

void settings_on_snapshot_renamed(const char *old_name, const char *new_name)
{
    if (!g_prefs.startup_snapshot[0] || !old_name || !new_name)
        return;
    if (strcmp(g_prefs.startup_snapshot, old_name) != 0)
        return;
    settings_set_startup_snapshot(new_name);
    settings_patch_startup_snapshot();
    ut_log("startup snapshot updated: %s -> %s",
           old_name, g_prefs.startup_snapshot[0] ? g_prefs.startup_snapshot : "off");
}

void settings_on_snapshot_deleted(const char *name)
{
    if (!g_prefs.startup_snapshot[0] || !name)
        return;
    if (strcmp(g_prefs.startup_snapshot, name) != 0)
        return;
    g_prefs.startup_snapshot[0] = '\0';
    settings_patch_startup_snapshot();
    ut_log("startup snapshot cleared (deleted '%s')", name);
}

/* ---- paths ------------------------------------------------------------ */

void settings_dir(char *out, size_t n)
{
    const char *env = getenv("CTRON_CONFIG");
    if (env && env[0]) {
        snprintf(out, n, "%s", env);
        return;
    }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        snprintf(out, n, "%s/ctron", xdg);
        return;
    }
    const char *home = getenv("HOME");
    if (!home)
        home = "/tmp";
    snprintf(out, n, "%s/.config/ctron", home);
}

const char *settings_file(char *out, size_t n)
{
    char dir[400];
    settings_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/settings.ini", dir);
    return out;
}

const char *settings_profiles_dir(char *out, size_t n)
{
    char dir[400];
    settings_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/profiles", dir);
    return out;
}

const char *settings_fancurves_dir(char *out, size_t n)
{
    char dir[400];
    settings_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/fan_curves", dir);
    return out;
}

const char *settings_modes_file(char *out, size_t n)
{
    char dir[400];
    settings_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/modes.ini", dir);
    return out;
}

static void ensure_dirs(void)
{
    char dir[400], prof[420], fcdir[420];
    settings_dir(dir, sizeof(dir));
    ut_mkdir_p(dir);
    snprintf(prof, sizeof(prof), "%s/profiles", dir);
    ut_mkdir_p(prof);
    snprintf(fcdir, sizeof(fcdir), "%s/fan_curves", dir);
    ut_mkdir_p(fcdir);
    modes_write_defaults(); /* seeds modes.ini on first run */
}

/* ---- load / save ------------------------------------------------------ */

static const char *const S_FAC_PROF[HW_PROF_COUNT] = {
    "quiet", "balanced", "performance"
};

static bool parse_fac_key(const char *key, int *prof_out, int *side_out,
                          int *is_pwm_out)
{
    if (strncmp(key, "fan_fac_", 8) != 0)
        return false;
    const char *p = key + 8;
    int prof = -1;
    for (int i = 0; i < HW_PROF_COUNT; i++) {
        size_t len = strlen(S_FAC_PROF[i]);
        if (strncmp(p, S_FAC_PROF[i], len) == 0 && p[len] == '_') {
            prof = i;
            p += len + 1;
            break;
        }
    }
    if (prof < 0)
        return false;
    int side = -1;
    if (strncmp(p, "cpu_", 4) == 0)      { side = 0; p += 4; }
    else if (strncmp(p, "gpu_", 4) == 0) { side = 1; p += 4; }
    else if (strncmp(p, "mid_", 4) == 0) { side = 2; p += 4; }
    else return false;

    if (p[0] == 't' && p[1] == '\0')      *is_pwm_out = 0;
    else if (p[0] == 'p' && p[1] == '\0') *is_pwm_out = 1;
    else return false;

    *prof_out = prof;
    *side_out = side;
    return true;
}

int settings_load(hw_state_t *hw)
{
    g_prefs.startup_snapshot[0] = '\0';
    char path[500];
    settings_file(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    char ct[128] = {0}, cp[128] = {0}, gt[128] = {0}, gp[128] = {0};
    char mt[128] = {0}, mp[128] = {0};
    char fac_model[64] = {0};
    char fac_t[HW_PROF_COUNT][3][48];
    char fac_p[HW_PROF_COUNT][3][48];
    memset(fac_t, 0, sizeof(fac_t));
    memset(fac_p, 0, sizeof(fac_p));
    char saved_boot[SETTINGS_BOOT_ID_MAX] = {0};
    int last_pl1 = -1, last_pl2 = -1, last_pl3 = -1;
    int last_pl_off = -1, last_gpu = -1, last_cputemp = -1;
    char line[256];
    int r;
    while ((r = ut_fgets_full(line, sizeof(line), f)) != 0) {
        if (r < 0) {
            ut_log("settings: overlong line skipped in %s", path);
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = ut_trim(line);
        char *val = ut_trim(eq + 1);

        int fprof = -1, fside = -1, fis_p = 0;
        if (!strcmp(key, "poll_ms")) {
            g_prefs.poll_ms = ut_clamp_i(atoi(val), 100, 2000);
        } else if (!strcmp(key, "write_pref")) {
            g_prefs.write_pref = ut_clamp_i(atoi(val), 0, 2);
        } else if (!strcmp(key, "theme")) {
            g_prefs.theme = ut_clamp_i(atoi(val), 0, 4);
        } else if (!strcmp(key, "gpu_temp")) {
            g_prefs.gpu_temp = (atoi(val) != 0);
        } else if (!strcmp(key, "fan_safety_floor")) {
            g_prefs.fan_safety_floor = (atoi(val) != 0);
        } else if (!strcmp(key, "startup_view")) {
            g_prefs.startup_view = ut_clamp_i(atoi(val), 0, 4);
        } else if (!strcmp(key, "startup_snapshot")) {
            settings_set_startup_snapshot(val);
        } else if (!strcmp(key, "swap_left")) {
            g_prefs.swap_left = (atoi(val) != 0);
        } else if (!strcmp(key, "telem_top")) {
            g_prefs.telem_top = (atoi(val) != 0);
        } else if (!strcmp(key, "left_pct")) {
            g_prefs.left_pct = ut_clamp_i(atoi(val), 25, 50);
        } else if (!strcmp(key, "split_pct")) {
            g_prefs.split_pct = ut_clamp_i(atoi(val), 25, 75);
        } else if (!strcmp(key, "telem_h")) {
            g_prefs.telem_h = ut_clamp_i(atoi(val), 3, 10);
        } else if (!strcmp(key, "cpu_mhz_limit")) {
            /* Live cpufreq read from hw_init is authoritative; only load
             * from settings.ini when no live limit was read (e.g. tests). */
            if (hw && hw->cpu_mhz_limit <= 0) {
                int v = atoi(val);
                if (v >= 100 && v <= 10000)
                    hw->cpu_mhz_limit = v;
            }
        } else if (!strcmp(key, "last_boot_id")) {
            snprintf(saved_boot, sizeof(saved_boot), "%s", val);
        } else if (!strcmp(key, "last_pl1")) {
            int v = atoi(val);
            if (v >= 1 && v <= 500)
                last_pl1 = v;
        } else if (!strcmp(key, "last_pl2")) {
            int v = atoi(val);
            if (v >= 1 && v <= 500)
                last_pl2 = v;
        } else if (!strcmp(key, "last_pl3")) {
            int v = atoi(val);
            if (v >= 1 && v <= 500)
                last_pl3 = v;
        } else if (!strcmp(key, "last_pl_off")) {
            last_pl_off = (atoi(val) != 0) ? 1 : 0;
        } else if (!strcmp(key, "last_gpu_clock")) {
            int v = atoi(val);
            if (v == 0 || (v >= 200 && v <= 8192))
                last_gpu = v;
        } else if (!strcmp(key, "last_cpu_temp")) {
            int v = atoi(val);
            if (v >= 40 && v <= 115)
                last_cputemp = v;
        } else if (!strcmp(key, "fan_cpu_on")) {
            if (hw && !hw->has_fan_curve)
                hw->fan_cpu_on = (atoi(val) != 0);
        } else if (!strcmp(key, "fan_gpu_on")) {
            if (hw && !hw->has_fan_curve)
                hw->fan_gpu_on = (atoi(val) != 0);
        } else if (!strcmp(key, "fan_mid_on")) {
            if (hw && !hw->has_fan_curve)
                hw->fan_mid_on = (atoi(val) != 0);
        } else if (!strcmp(key, "fan_cpu_t")) {
            snprintf(ct, sizeof(ct), "%s", val);
        } else if (!strcmp(key, "fan_cpu_p")) {
            snprintf(cp, sizeof(cp), "%s", val);
        } else if (!strcmp(key, "fan_gpu_t")) {
            snprintf(gt, sizeof(gt), "%s", val);
        } else if (!strcmp(key, "fan_gpu_p")) {
            snprintf(gp, sizeof(gp), "%s", val);
        } else if (!strcmp(key, "fan_mid_t")) {
            snprintf(mt, sizeof(mt), "%s", val);
        } else if (!strcmp(key, "fan_mid_p")) {
            snprintf(mp, sizeof(mp), "%s", val);
        } else if (!strcmp(key, "fan_fac_model")) {
            snprintf(fac_model, sizeof(fac_model), "%s", val);
        } else if (parse_fac_key(key, &fprof, &fside, &fis_p)) {
            if (fis_p)
                snprintf(fac_p[fprof][fside], sizeof(fac_p[fprof][fside]), "%s", val);
            else
                snprintf(fac_t[fprof][fside], sizeof(fac_t[fprof][fside]), "%s", val);
        }
    }
    fclose(f);
    if (!hw)
        return 0;

    /* Load cached per-profile BIOS/EC factory curves ONLY when model matches
     * the current machine (Rule 3: never show another laptop's BIOS curves). */
    if (fac_model[0] && hw->model[0] && !strcmp(fac_model, hw->model)) {
        for (int p = 0; p < HW_PROF_COUNT; p++) {
            fan_curve_t fc = {0}, fg = {0}, fm = {0};
            if (fac_t[p][0][0] && fac_p[p][0][0] &&
                fac_t[p][1][0] && fac_p[p][1][0] &&
                fan_from_csv(&fc, fac_t[p][0], fac_p[p][0]) >= 2 &&
                fan_from_csv(&fg, fac_t[p][1], fac_p[p][1]) >= 2) {
                hw->fan_cpu_factory[p] = fc;
                hw->fan_gpu_factory[p] = fg;
                hw->fan_factory_valid[p] = true;
                hw->fan_factory_has_mid[p] = false;
                if (fac_t[p][2][0] && fac_p[p][2][0] &&
                    fan_from_csv(&fm, fac_t[p][2], fac_p[p][2]) >= 2) {
                    hw->fan_mid_factory[p] = fm;
                    hw->fan_factory_has_mid[p] = true;
                }
            }
        }
    }

    /* hwmon fan curves read during hw_init are authoritative at startup.
     * Only populate from settings.ini when no hwmon curve device exists
     * (e.g. unit tests or non-ASUS hardware), OR when all fans are currently
     * in factory auto (Custom OFF) and hwmon still holds our cached BIOS
     * factory table from an earlier pwmN_enable=3 fetch — in that case,
     * restore the user's preserved custom curve in memory (unstaged) so
     * re-enabling Custom ON brings it back cleanly. */
    if (!hw->has_fan_curve) {
        if (ct[0] && cp[0])
            fan_from_csv(&hw->fan_cpu, ct, cp);
        if (gt[0] && gp[0])
            fan_from_csv(&hw->fan_gpu, gt, gp);
        if (mt[0] && mp[0])
            fan_from_csv(&hw->fan_mid, mt, mp);
    } else if (!hw->fan_cpu_on && !hw->fan_gpu_on &&
               (!hw->has_fan_mid || !hw->fan_mid_on)) {
        int ap = (int)hw->profile;
        if (ap >= 0 && ap < HW_PROF_COUNT && hw->fan_factory_valid[ap] &&
            fan_curves_equal(&hw->fan_cpu, &hw->fan_cpu_factory[ap]) &&
            fan_curves_equal(&hw->fan_gpu, &hw->fan_gpu_factory[ap]) &&
            (!hw->has_fan_mid || !hw->fan_factory_has_mid[ap] ||
             fan_curves_equal(&hw->fan_mid, &hw->fan_mid_factory[ap]))) {
            fan_curve_t sc = {0}, sg = {0}, sm = {0};
            bool ok_c = ct[0] && cp[0] && fan_from_csv(&sc, ct, cp) >= 2;
            bool ok_g = gt[0] && gp[0] && fan_from_csv(&sg, gt, gp) >= 2;
            bool ok_m = !hw->has_fan_mid ||
                        (mt[0] && mp[0] && fan_from_csv(&sm, mt, mp) >= 2);
            if (ok_c && ok_g && ok_m &&
                (!fan_curves_equal(&sc, &hw->fan_cpu_factory[ap]) ||
                 !fan_curves_equal(&sg, &hw->fan_gpu_factory[ap]) ||
                 (hw->has_fan_mid && hw->fan_factory_has_mid[ap] &&
                  !fan_curves_equal(&sm, &hw->fan_mid_factory[ap])))) {
                hw->fan_cpu = sc;
                hw->fan_gpu = sg;
                if (hw->has_fan_mid)
                    hw->fan_mid = sm;
                hw->fan_custom_preserved = true;
            }
        }
    }

    /* Restore same-boot memory for write-only power limits and NVIDIA GPU clock
     * lock ONLY when the kernel boot_id matches. After a reboot the SMU/driver
     * resets both, so mismatched boot_id entries are silently ignored. */
    char cur_boot[SETTINGS_BOOT_ID_MAX] = {0};
    if (saved_boot[0] && settings_boot_id(cur_boot, sizeof(cur_boot)) == 0 &&
        !strcmp(saved_boot, cur_boot)) {
        bool pl_ok = hw_pl_vals_valid(hw->pl_n, last_pl1, last_pl2, last_pl3);
        if (last_pl_off == 1) {
            hw->pl_off = true;
            hw->pl_set_valid = true;
            hw->pl_set_off = true;
            if (pl_ok) {
                hw->pl_set_1 = last_pl1;
                hw->pl_set_2 = last_pl2;
                hw->pl_set_3 = (hw->pl_n == 2) ? -1 : last_pl3;
            }
        } else if (pl_ok) {
            hw->pl_set_valid = true;
            hw->pl_set_off = false;
            hw->pl_set_1 = last_pl1;
            hw->pl_set_2 = last_pl2;
            hw->pl_set_3 = (hw->pl_n == 2) ? -1 : last_pl3;
        }
        if (last_gpu >= 200 && hw->gpu_clock_lock <= 0) {
            hw->gpu_clock_lock = last_gpu;
            hw->gpu_clock_from_mem = true;
        }
        if (last_cputemp > 0) {
            hw->cpu_temp_set_valid = true;
            hw->cpu_temp_set_c = last_cputemp;
        }
    }
    return 0;
}

int settings_save(const hw_state_t *hw)
{
    ensure_dirs();
    char path[500], tmp[520];
    settings_file(path, sizeof(path));
    FILE *f = ut_atomic_begin(path, tmp, sizeof(tmp));
    if (!f)
        return -1;

    fprintf(f, "# ctron settings\n");
    fprintf(f, "poll_ms = %d\n", g_prefs.poll_ms);
    fprintf(f, "write_pref = %d\n", g_prefs.write_pref);
    fprintf(f, "theme = %d\n", g_prefs.theme);
    fprintf(f, "gpu_temp = %d\n", g_prefs.gpu_temp ? 1 : 0);
    fprintf(f, "fan_safety_floor = %d\n", g_prefs.fan_safety_floor ? 1 : 0);
    fprintf(f, "startup_view = %d\n", ut_clamp_i(g_prefs.startup_view, 0, 4));
    fprintf(f, "startup_snapshot = %s\n", g_prefs.startup_snapshot);
    fprintf(f, "cpu_mhz_limit = %d\n", hw->cpu_mhz_limit);
    {
        char cur_boot[SETTINGS_BOOT_ID_MAX] = {0};
        if (settings_boot_id(cur_boot, sizeof(cur_boot)) == 0 && cur_boot[0]) {
            fprintf(f, "last_boot_id = %s\n", cur_boot);
            if (hw->pl_set_valid) {
                fprintf(f, "last_pl1 = %d\n", hw->pl_set_1);
                fprintf(f, "last_pl2 = %d\n", hw->pl_set_2);
                if (hw->pl_n != 2 && hw->pl_set_3 > 0)
                    fprintf(f, "last_pl3 = %d\n", hw->pl_set_3);
                fprintf(f, "last_pl_off = %d\n", hw->pl_set_off ? 1 : 0);
            } else if (hw->pl_off) {
                fprintf(f, "last_pl_off = 1\n");
            }
            if (hw->gpu_clock_lock > 0)
                fprintf(f, "last_gpu_clock = %d\n", hw->gpu_clock_lock);
            if (hw->cpu_temp_set_valid && hw->cpu_temp_set_c > 0)
                fprintf(f, "last_cpu_temp = %d\n", hw->cpu_temp_set_c);
        }
    }
    fprintf(f, "fan_cpu_on = %d\n", hw->fan_cpu_on ? 1 : 0);
    fprintf(f, "fan_gpu_on = %d\n", hw->fan_gpu_on ? 1 : 0);
    if (hw->has_fan_mid)
        fprintf(f, "fan_mid_on = %d\n", hw->fan_mid_on ? 1 : 0);
    {
        char t[128], p[128];
        fan_to_csv(&hw->fan_cpu, t, sizeof(t), p, sizeof(p));
        fprintf(f, "fan_cpu_t = %s\n", t);
        fprintf(f, "fan_cpu_p = %s\n", p);
        fan_to_csv(&hw->fan_gpu, t, sizeof(t), p, sizeof(p));
        fprintf(f, "fan_gpu_t = %s\n", t);
        fprintf(f, "fan_gpu_p = %s\n", p);
        if (hw->has_fan_mid) {
            fan_to_csv(&hw->fan_mid, t, sizeof(t), p, sizeof(p));
            fprintf(f, "fan_mid_t = %s\n", t);
            fprintf(f, "fan_mid_p = %s\n", p);
        }
        bool any_fac = false;
        for (int pr = 0; pr < HW_PROF_COUNT; pr++) {
            if (hw->fan_factory_valid[pr]) {
                any_fac = true;
                break;
            }
        }
        if (any_fac && hw->model[0]) {
            fprintf(f, "fan_fac_model = %s\n", hw->model);
            for (int pr = 0; pr < HW_PROF_COUNT; pr++) {
                if (!hw->fan_factory_valid[pr])
                    continue;
                fan_to_csv(&hw->fan_cpu_factory[pr], t, sizeof(t), p, sizeof(p));
                fprintf(f, "fan_fac_%s_cpu_t = %s\n", S_FAC_PROF[pr], t);
                fprintf(f, "fan_fac_%s_cpu_p = %s\n", S_FAC_PROF[pr], p);
                fan_to_csv(&hw->fan_gpu_factory[pr], t, sizeof(t), p, sizeof(p));
                fprintf(f, "fan_fac_%s_gpu_t = %s\n", S_FAC_PROF[pr], t);
                fprintf(f, "fan_fac_%s_gpu_p = %s\n", S_FAC_PROF[pr], p);
                if (hw->fan_factory_has_mid[pr]) {
                    fan_to_csv(&hw->fan_mid_factory[pr], t, sizeof(t), p, sizeof(p));
                    fprintf(f, "fan_fac_%s_mid_t = %s\n", S_FAC_PROF[pr], t);
                    fprintf(f, "fan_fac_%s_mid_p = %s\n", S_FAC_PROF[pr], p);
                }
            }
        }
    }
    if (ut_atomic_commit(f, tmp, path) != 0) {
        ut_log("settings: cannot save %s", path);
        return -1;
    }
    return 0;
}
