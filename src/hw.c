#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hw_internal.h"
#include "util.h"
#include "display/display.h"

#include <ctype.h>
#include <dirent.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NB_WMI "/sys/devices/platform/asus-nb-wmi"
#define ARMOURY_ATTR "/sys/class/firmware-attributes/asus-armoury/attributes"

/* ---- helpers & cached device paths ----------------------------------- */

int hw_hwmon_path(const char *want, char *out, size_t n)
{
    return hw_hwmon_path_nth(want, 0, out, n);
}

int hw_hwmon_path_nth(const char *want, int nth, char *out, size_t n)
{
    if (!want || !out || n == 0)
        return -1;
    char pat[640];
    const char *p = ut_sys_path("/sys/class/hwmon/hwmon*", pat, sizeof pat);
    glob_t g;
    if (!p || glob(p, 0, NULL, &g) != 0)
        return -1;
    int rc = -1, seen = 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        const char *canon = ut_sys_unroot(g.gl_pathv[i]);
        char np[640], name[64] = {0};
        int nw = snprintf(np, sizeof(np), "%s/name", canon);
        if (nw < 0 || (size_t)nw >= sizeof(np))
            continue;
        if (ut_read_file(np, name, sizeof(name)) != 0)
            continue;
        if (!strcmp(name, want)) {
            if (seen++ == nth) {
                int ow = snprintf(out, n, "%s", canon);
                if (ow < 0 || (size_t)ow >= n) {
                    out[0] = '\0';
                    rc = -1;
                } else {
                    rc = 0;
                }
                break;
            }
        }
    }
    globfree(&g);
    return rc;
}

int hw_armoury_read(const char *attr, char *out, size_t n)
{
    char path[384];
    snprintf(path, sizeof(path), "%s/%s/current_value", ARMOURY_ATTR, attr);
    if (ut_read_file(path, out, n) == 0 && out[0])
        return 0;
    return -1;
}

int hw_armoury_read_int(const char *attr, int *out)
{
    char buf[32] = {0};
    int v = 0;
    if (hw_armoury_read(attr, buf, sizeof buf) != 0)
        return -1;
    if (ut_parse_int_exact(buf, &v) != 0)
        return -1;
    if (out)
        *out = v;
    return 0;
}

const char *hw_armoury_pl3_attr(void)
{
    char buf[32];
    if (hw_armoury_read("ppt_pl3_fppt", buf, sizeof buf) == 0)
        return "ppt_pl3_fppt";
    if (hw_armoury_read("ppt_fppt", buf, sizeof buf) == 0)
        return "ppt_fppt";
    return "ppt_pl3_fppt";
}

const char *hw_armoury_panel_od_attr(void)
{
    int v = -1;
    if (hw_armoury_read_int("panel_overdrive", &v) == 0 && (v == 0 || v == 1))
        return "panel_overdrive";
    if (hw_armoury_read_int("panel_od", &v) == 0 && (v == 0 || v == 1))
        return "panel_od";
    return NULL;
}

/* Find the best power_supply of a type. For "Battery", skip peripheral
 * device batteries (scope == "Device", e.g. Bluetooth mice/headsets) and
 * prefer laptop batteries exposing charge_control_end_threshold, then BAT*. */
static int power_supply_find(const char *type, char *out, size_t n)
{
    if (!type || !out || n == 0)
        return -1;
    char pat[640];
    const char *p = ut_sys_path("/sys/class/power_supply/*", pat, sizeof pat);
    glob_t g;
    if (!p || glob(p, 0, NULL, &g) != 0)
        return -1;
    bool is_bat = (strcmp(type, "Battery") == 0);
    int rc = -1;
    int best_score = -1;
    const char *best_canon = NULL;

    for (size_t i = 0; i < g.gl_pathc; i++) {
        const char *canon = ut_sys_unroot(g.gl_pathv[i]);
        char tp[640], t[32] = {0};
        int tw = snprintf(tp, sizeof(tp), "%s/type", canon);
        if (tw < 0 || (size_t)tw >= sizeof(tp))
            continue;
        if (ut_read_file(tp, t, sizeof(t)) != 0)
            continue;
        if (strcmp(t, type) != 0)
            continue;
        if (!is_bat) {
            best_canon = canon;
            break;
        }

        char sp[640], scope[32] = {0};
        int sw = snprintf(sp, sizeof(sp), "%s/scope", canon);
        if (sw > 0 && (size_t)sw < sizeof(sp) &&
            ut_read_file(sp, scope, sizeof(scope)) == 0 &&
            ut_ascii_ieq(scope, "Device"))
            continue; /* peripheral battery (mouse/headset/controller) */

        int score = 1;
        const char *base = strrchr(canon, '/');
        base = base ? base + 1 : canon;
        if (strncmp(base, "BAT", 3) == 0)
            score += 2;
        char lp[640];
        int lw = snprintf(lp, sizeof(lp), "%s/charge_control_end_threshold", canon);
        if (lw > 0 && (size_t)lw < sizeof(lp) && ut_path_exists(lp))
            score += 4;
        if (score > best_score) {
            best_score = score;
            best_canon = canon;
        }
    }
    if (best_canon) {
        int ow = snprintf(out, n, "%s", best_canon);
        if (ow < 0 || (size_t)ow >= n) {
            out[0] = '\0';
            rc = -1;
        } else {
            rc = 0;
        }
    }
    globfree(&g);
    return rc;
}

/* sysfs device paths are stable while running, except across
 * suspend/resume when hwmon / power-supply indices renumber. An empty
 * cache entry triggers a probe; a failed read on a cached path drops
 * it so the next poll re-probes. This keeps the 250 ms hot path free
 * of the four discovery globs it used to run per tick. */
static int copy_cached_path(const char *cache, char *out, size_t n)
{
    if (!out || n == 0)
        return -1;
    int w = snprintf(out, n, "%s", cache);
    if (w < 0 || (size_t)w >= n) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

int hw_cached_hwmon(char *cache, const char *want, char *out, size_t n)
{
    if (!cache[0] && hw_hwmon_path(want, cache, 256) != 0)
        return -1;
    return copy_cached_path(cache, out, n);
}

/* same, for the nth device of a name (two RAM modules, two NVMe) */
int hw_cached_hwmon_nth(char *cache, const char *want, int nth,
                        char *out, size_t n)
{
    if (!cache[0] && hw_hwmon_path_nth(want, nth, cache, 256) != 0)
        return -1;
    return copy_cached_path(cache, out, n);
}

int hw_cached_supply(char *cache, const char *type, char *out, size_t n)
{
    if (!cache[0] && power_supply_find(type, cache, 256) != 0)
        return -1;
    return copy_cached_path(cache, out, n);
}

int hw_path_fan_curve(hw_state_t *hw, char *out, size_t n)
{
    return hw_cached_hwmon(hw->paths.fan_curve, "asus_custom_fan_curve",
                           out, n);
}

void hw_cache_reset(hw_state_t *hw)
{
    if (!hw)
        return;
    memset(&hw->paths, 0, sizeof(hw->paths));
    memset(&hw->cache, 0, sizeof(hw->cache));
    hw->cache.gpu_temp = -1;
    hw->cache.gpu_temp_mc = -1;
    hw->cache.gpu_mw = -1;
    hw->cache.gpu_mhz = -1;
    hw->cache.gpu_util = -1;
    hw->cache.gpu_vu = -1;
    hw->cache.gpu_vt = -1;
    hw->cache.gpu_mem_mhz = -1;
    hw->cache.gpu_vid_mhz = -1;
    hw->cache.gpu_mem_util = -1;
    hw->cache.gpu_enc_util = -1;
    hw->cache.gpu_dec_util = -1;
    hw->cache.gpu_pwr_limit_mw = -1;
    hw->cache.gpu_pcie_gen = -1;
    hw->cache.gpu_pcie_width = -1;
    hw->cache.gpu_tlimit_c = -1;
    hw->cache.k10_ccd_ch[0] = -1;
    hw->cache.k10_ccd_ch[1] = -1;
    hw->cache.coretemp_pkg_ch = -1;
    hw->cache.rapl_msr_pl1 = -1;
    hw->cache.rapl_msr_pl2 = -1;
    hw->cache.rapl_mmio_pl1 = -1;
    hw->cache.rapl_mmio_pl2 = -1;
    for (int i = 0; i < HW_CPU_MAX; i++) {
        hw->cache.stat_busy[i] = -1;
        hw->cache.stat_total[i] = -1;
    }
}

/* nb-wmi node read; 0/5 are the well-known stale cache values. */
static int nbwmi_read(const char *attr)
{
    char path[300];
    snprintf(path, sizeof(path), NB_WMI "/%s", attr);
    return ut_read_int(path);
}

static int ppt_from_node(const char *attr)
{
    int v = nbwmi_read(attr);
    if (v <= 5)
        return -1; /* unknown or stale kernel cache */
    return v;
}

static int pl_from_armoury(const char *attr)
{
    int v = -1;
    if (hw_armoury_read_int(attr, &v) != 0)
        return -1;
    return v > 5 ? v : -1;
}

static int read_nv_boost(void)
{
    int v = -1;
    if (hw_armoury_read_int("nv_dynamic_boost", &v) == 0 && v >= 5 && v <= 90)
        return v;
    v = nbwmi_read("nv_dynamic_boost");
    return (v >= 5 && v <= 90) ? v : -1;
}

static int read_nv_temp(void)
{
    int v = -1;
    if (hw_armoury_read_int("nv_temp_target", &v) == 0 && v >= 70 && v <= 95)
        return v;
    v = nbwmi_read("nv_temp_target");
    return (v >= 70 && v <= 95) ? v : -1;
}

static int read_panel_od(void)
{
    int v = -1;
    const char *attr = hw_armoury_panel_od_attr();
    if (attr && hw_armoury_read_int(attr, &v) == 0 && (v == 0 || v == 1))
        return v;
    v = nbwmi_read("panel_od");
    return (v == 0 || v == 1) ? v : -1;
}

int hw_read_charge_mode(void)
{
    int v = -1;
    if (hw_armoury_read_int("charge_mode", &v) == 0 && v >= 0 && v <= 3)
        return v;
    v = nbwmi_read("charge_mode");
    return (v >= 0 && v <= 3) ? v : -1;
}

const char *hw_charge_mode_name(int mode)
{
    switch (mode) {
    case 0: return "none";
    case 1: return "AC barrel";
    case 2: return "USB-C PD";
    case 3: return "AC + USB-C";
    default: return NULL;
    }
}

const char *hw_charge_mode_json(int mode)
{
    switch (mode) {
    case 0: return "none";
    case 1: return "ac_barrel";
    case 2: return "usb_c_pd";
    case 3: return "both";
    default: return NULL;
    }
}

static int rapl_scan_pkg(const char *base, int *pl1_idx, int *pl2_idx)
{
    char p[256], name[64] = {0};
    snprintf(p, sizeof p, "%s/name", base);
    if (ut_read_file(p, name, sizeof name) != 0 || strcmp(name, "package-0") != 0)
        return -1;
    *pl1_idx = -1;
    *pl2_idx = -1;
    for (int i = 0; i < 4; i++) {
        char cn[64] = {0};
        snprintf(p, sizeof p, "%s/constraint_%d_name", base, i);
        if (ut_read_file(p, cn, sizeof cn) != 0)
            continue;
        if (strcmp(cn, "long_term") == 0 && *pl1_idx < 0)
            *pl1_idx = i;
        else if (strcmp(cn, "short_term") == 0 && *pl2_idx < 0)
            *pl2_idx = i;
    }
    return 0;
}

static void rapl_probe(hw_state_t *hw)
{
    if (hw->cpu_vendor != HW_CPU_INTEL)
        return;

    const char *msr = "/sys/class/powercap/intel-rapl:0";
    if (rapl_scan_pkg(msr, &hw->cache.rapl_msr_pl1, &hw->cache.rapl_msr_pl2) == 0) {
        snprintf(hw->paths.rapl_msr, sizeof hw->paths.rapl_msr, "%s", msr);
        for (int d = 0; d < 4; d++) {
            char sub[128], np[160], nm[64] = {0};
            snprintf(sub, sizeof sub, "%s:%d", msr, d);
            snprintf(np, sizeof np, "%s/name", sub);
            if (ut_read_file(np, nm, sizeof nm) != 0)
                continue;
            if (strcmp(nm, "core") == 0 && !hw->paths.rapl_core[0])
                snprintf(hw->paths.rapl_core, sizeof hw->paths.rapl_core, "%s", sub);
            else if (strcmp(nm, "uncore") == 0 && !hw->paths.rapl_uncore[0])
                snprintf(hw->paths.rapl_uncore, sizeof hw->paths.rapl_uncore, "%s", sub);
        }
    }

    const char *mmio = "/sys/class/powercap/intel-rapl-mmio:0";
    if (rapl_scan_pkg(mmio, &hw->cache.rapl_mmio_pl1, &hw->cache.rapl_mmio_pl2) == 0)
        snprintf(hw->paths.rapl_mmio, sizeof hw->paths.rapl_mmio, "%s", mmio);

    if (hw->pl_mode == HW_PL_LEGACY && hw->paths.rapl_msr[0] &&
        hw->cache.rapl_msr_pl1 >= 0 && hw->cache.rapl_msr_pl2 >= 0) {
        hw->pl_mode = HW_PL_INTEL_RAPL;
        hw->pl_n = 2;
    }
}

static int rapl_read_constraint_w(const char *base, int idx)
{
    if (!base || !base[0] || idx < 0)
        return -1;
    char p[256];
    uint64_t uw = 0;
    snprintf(p, sizeof p, "%s/constraint_%d_power_limit_uw", base, idx);
    if (ut_read_u64(p, &uw) != 0)
        return -1;
    return hw_rapl_uw_to_w(uw);
}

bool hw_thermald_active(void)
{
    char pidbuf[32] = {0};
    if (ut_read_file("/run/thermald/thermald.pid", pidbuf, sizeof pidbuf) == 0) {
        char *end = NULL;
        long pid = strtol(pidbuf, &end, 10);
        if (end != pidbuf && pid > 0) {
            char cp[64], comm[64] = {0};
            snprintf(cp, sizeof cp, "/proc/%ld/comm", pid);
            if (ut_read_file(cp, comm, sizeof comm) == 0 &&
                strcmp(comm, "thermald") == 0)
                return true;
        }
    }

    char procp[640];
    const char *pp = ut_sys_path("/proc/", procp, sizeof procp);
    DIR *dir = pp ? opendir(pp) : NULL;
    if (!dir)
        return false;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] < '1' || de->d_name[0] > '9')
            continue;
        bool numeric = true;
        for (const char *s = de->d_name; *s; s++) {
            if (!isdigit((unsigned char)*s)) {
                numeric = false;
                break;
            }
        }
        if (!numeric)
            continue;
        char cp[128], comm[64] = {0};
        int cw = snprintf(cp, sizeof cp, "/proc/%s/comm", de->d_name);
        if (cw < 0 || (size_t)cw >= sizeof cp)
            continue;
        if (ut_read_file(cp, comm, sizeof comm) == 0 &&
            strcmp(comm, "thermald") == 0) {
            found = true;
            break;
        }
    }
    closedir(dir);
    return found;
}

static void tcc_probe(hw_state_t *hw)
{
    hw->tcc_iface = HW_TCC_NONE;
    hw->tcc_max_offset = 0;
    hw->paths.tcc_cur[0] = '\0';
    if (hw->cpu_vendor != HW_CPU_INTEL || hw->cpu_tjmax_c <= 50)
        return;

    char pat[640];
    const char *p = ut_sys_path("/sys/class/thermal/cooling_device*", pat, sizeof pat);
    glob_t g;
    if (p && glob(p, 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            const char *canon = ut_sys_unroot(g.gl_pathv[i]);
            char tp[360], type[64] = {0};
            if (ut_path_join(tp, sizeof tp, canon, "type") != 0 ||
                ut_read_file(tp, type, sizeof type) != 0 ||
                strcmp(type, "TCC Offset") != 0)
                continue;
            char mp[360], cp[360];
            if (ut_path_join(mp, sizeof mp, canon, "max_state") != 0 ||
                ut_path_join(cp, sizeof cp, canon, "cur_state") != 0)
                continue;
            uint64_t ms_u = 0, cur_u = 0;
            if (ut_read_u64(mp, &ms_u) == 0 && ms_u > 0 && ms_u <= 63 &&
                ut_read_u64(cp, &cur_u) == 0 && cur_u <= 63) {
                int w = snprintf(hw->paths.tcc_cur, sizeof hw->paths.tcc_cur, "%s", cp);
                if (w > 0 && (size_t)w < sizeof hw->paths.tcc_cur) {
                    hw->tcc_iface = HW_TCC_COOLING;
                    hw->tcc_max_offset = (int)ms_u;
                    break;
                }
            }
        }
        globfree(&g);
    }
    if (hw->tcc_iface != HW_TCC_NONE)
        return;

    p = ut_sys_path("/sys/bus/pci/devices/*/tcc_offset_degree_celsius", pat, sizeof pat);
    if (p && glob(p, 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            const char *canon = ut_sys_unroot(g.gl_pathv[i]);
            uint64_t cur_u = 0;
            if (ut_read_u64(canon, &cur_u) == 0 && cur_u <= 63) {
                int w = snprintf(hw->paths.tcc_cur, sizeof hw->paths.tcc_cur, "%s", canon);
                if (w > 0 && (size_t)w < sizeof hw->paths.tcc_cur) {
                    hw->tcc_iface = HW_TCC_PCI;
                    hw->tcc_max_offset = 63;
                    break;
                }
            }
        }
        globfree(&g);
    }
}

static void hw_read_tcc_live(hw_state_t *hw)
{
    if (hw->cpu_vendor != HW_CPU_INTEL || hw->tcc_iface == HW_TCC_NONE ||
        !hw->paths.tcc_cur[0] || hw->cpu_tjmax_c <= 50)
        return;
    uint64_t off_u = 0;
    if (ut_read_u64(hw->paths.tcc_cur, &off_u) != 0 || off_u > 63) {
        hw->cpu_temp_lim = -1;
        return;
    }
    hw->cpu_temp_lim = hw_tcc_offset_to_target((int)off_u, hw->cpu_tjmax_c);
}

static void hw_read_sysfs_pl(hw_state_t *hw)
{
    if (hw->pl_mode == HW_PL_ARMOURY) {
        int a1 = pl_from_armoury("ppt_pl1_spl");
        int a2 = pl_from_armoury("ppt_pl2_sppt");
        int a3 = hw->pl_n >= 3 ? pl_from_armoury(hw_armoury_pl3_attr()) : -1;
        if (hw_pl_vals_valid(hw->pl_n, a1, a2, a3)) {
            hw->pl1 = a1;
            hw->pl2 = a2;
            hw->pl3 = a3;
            hw->pl_limits_live = true;
        } else if (hw->ryzen_smu_pm_ver == 0) {
            hw->pl1 = a1;
            hw->pl2 = a2;
            hw->pl3 = a3;
            hw->pl_limits_live = false;
        }
        return;
    }
    if (hw->pl_mode == HW_PL_INTEL_RAPL) {
        int m1 = rapl_read_constraint_w(hw->paths.rapl_msr, hw->cache.rapl_msr_pl1);
        int m2 = rapl_read_constraint_w(hw->paths.rapl_msr, hw->cache.rapl_msr_pl2);
        int mm1 = rapl_read_constraint_w(hw->paths.rapl_mmio, hw->cache.rapl_mmio_pl1);
        int mm2 = rapl_read_constraint_w(hw->paths.rapl_mmio, hw->cache.rapl_mmio_pl2);
        int e1 = hw_rapl_effective_w(m1, mm1);
        int e2 = hw_rapl_effective_w(m2, mm2);
        hw->pl1 = e1;
        hw->pl2 = e2;
        hw->pl3 = -1;
        hw->pl_limits_live = hw_pl_vals_valid(2, e1, e2, -1);
        return;
    }
    if (!hw->pl_limits_live) {
        hw->pl1 = ppt_from_node("ppt_pl1_spl");
        hw->pl2 = ppt_from_node("ppt_pl2_sppt");
        hw->pl3 = hw->pl_n >= 3 ? ppt_from_node("ppt_fppt") : -1;
    }
}

/* ---- fan curve hwmon -------------------------------------------------- */

static void fan_read_one(const char *base, const char *pwm, fan_curve_t *fc)
{
    char p[300];
    fc->n = FAN_POINTS;
    bool any = false;
    for (int i = 0; i < FAN_POINTS; i++) {
        int t = -1, w = -1;
        snprintf(p, sizeof(p), "%s/%s_auto_point%d_temp", base, pwm, i + 1);
        t = ut_read_int(p);
        snprintf(p, sizeof(p), "%s/%s_auto_point%d_pwm", base, pwm, i + 1);
        w = ut_read_int(p);
        if (t > 0 && w >= 0)
            any = true;
        fc->temp_c[i] = t > 0 ? t : FAN_TMIN;
        fc->pwm[i] = w >= 0 ? w : 0;
    }
    if (!any)
        fan_default(fc); /* empty table (never written): editor seed */
}

int hw_fan_hwmon_read_live_ex(hw_state_t *hw, fan_curve_t *cpu,
                              fan_curve_t *gpu, fan_curve_t *mid)
{
    char base[256];
    if (hw_path_fan_curve(hw, base, sizeof(base)) != 0)
        return -1;
    if (cpu)
        fan_read_one(base, "pwm1", cpu);
    if (gpu)
        fan_read_one(base, "pwm2", gpu);
    if (mid) {
        char p[300];
        snprintf(p, sizeof(p), "%s/pwm3_enable", base);
        if (ut_path_exists(p))
            fan_read_one(base, "pwm3", mid);
        else
            fan_default(mid);
    }
    return 0;
}

int hw_fan_hwmon_read_live(hw_state_t *hw, fan_curve_t *cpu, fan_curve_t *gpu)
{
    return hw_fan_hwmon_read_live_ex(hw, cpu, gpu, NULL);
}

void hw_fan_hwmon_read(hw_state_t *hw)
{
    char base[256];
    if (hw_path_fan_curve(hw, base, sizeof(base)) != 0) {
        hw->has_fan_curve = false;
        hw->has_fan_mid = false;
        if (hw->fan_cpu.n == 0) {
            fan_default(&hw->fan_cpu);
            fan_default(&hw->fan_gpu);
            fan_default(&hw->fan_mid);
        }
        return;
    }
    hw->has_fan_curve = true;
    char p3[300];
    snprintf(p3, sizeof(p3), "%s/pwm3_enable", base);
    hw->has_fan_mid = ut_path_exists(p3);
    /* staged edits are the user's intent: a live refresh must not
     * clobber staged curve points OR staged enable flags */
    if (!hw->fan_staged) {
        fan_curve_t sys_cpu = {0}, sys_gpu = {0}, sys_mid = {0};
        hw_fan_hwmon_read_live_ex(hw, &sys_cpu, &sys_gpu,
                                  hw->has_fan_mid ? &sys_mid : NULL);
        char p[300];
        snprintf(p, sizeof(p), "%s/pwm1_enable", base);
        bool cpu_on = fan_raw_is_on(ut_read_int(p));
        snprintf(p, sizeof(p), "%s/pwm2_enable", base);
        bool gpu_on = fan_raw_is_on(ut_read_int(p));
        bool mid_on = hw->has_fan_mid ? fan_raw_is_on(ut_read_int(p3)) : false;
        hw->fan_cpu_on = cpu_on;
        hw->fan_gpu_on = gpu_on;
        hw->fan_mid_on = mid_on;

        bool any_on = cpu_on || gpu_on || mid_on;
        bool keep_custom = hw->fan_custom_preserved && !any_on &&
                           hw->fan_cpu.n > 0 && hw->fan_gpu.n > 0 &&
                           (!hw->has_fan_mid || hw->fan_mid.n > 0);
        if (any_on)
            hw->fan_custom_preserved = false;
        if (!keep_custom) {
            hw->fan_cpu = sys_cpu;
            hw->fan_gpu = sys_gpu;
            if (hw->has_fan_mid)
                hw->fan_mid = sys_mid;
        }
    }
}

/* ---- profile / epp / kbd reads --------------------------------------- */

const char *hw_platform_profile_path(void)
{
    if (ut_path_exists("/sys/firmware/acpi/platform_profile"))
        return "/sys/firmware/acpi/platform_profile";
    if (ut_path_exists("/sys/class/platform-profile/platform-profile-0/profile"))
        return "/sys/class/platform-profile/platform-profile-0/profile";
    return "/sys/firmware/acpi/platform_profile";
}

int hw_read_platform_profile(void)
{
    char buf[64] = {0};
    if (ut_read_file("/sys/firmware/acpi/platform_profile",
                     buf, sizeof(buf)) == 0) {
        int p = hw_profile_from_acpi(buf);
        if (p >= 0)
            return p;
    }
    buf[0] = '\0';
    if (ut_read_file("/sys/class/platform-profile/platform-profile-0/profile",
                     buf, sizeof(buf)) == 0) {
        int p = hw_profile_from_acpi(buf);
        if (p >= 0)
            return p;
    }
    return -1;
}

int hw_read_platform_profile_choices(char *out, size_t n)
{
    if (!out || n == 0)
        return -1;
    out[0] = '\0';
    if (ut_read_file("/sys/firmware/acpi/platform_profile_choices",
                     out, n) == 0 && out[0])
        return 0;
    if (ut_read_file("/sys/class/platform-profile/platform-profile-0/choices",
                     out, n) == 0 && out[0])
        return 0;
    return -1;
}

static void read_profile(hw_state_t *hw)
{
    int p = hw_read_platform_profile();
    if (p >= 0) {
        hw->profile = (hw_profile_t)p;
        return;
    }
    char buf[128] = {0};
    if (hw->has_asusctl) {
        const char *av[] = { "asusctl", "profile", "get", NULL };
        if (ut_exec_argv(av, buf, sizeof(buf)) == 0) {
            if (strstr(buf, "Quiet"))          { hw->profile = HW_QUIET; return; }
            if (strstr(buf, "Balanced"))       { hw->profile = HW_BALANCED; return; }
            if (strstr(buf, "Performance"))    { hw->profile = HW_PERFORMANCE; return; }
        }
    }
}

static void read_epp(hw_state_t *hw)
{
    char buf[64] = {0};
    if (ut_read_file("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference",
                     buf, sizeof(buf)) != 0) {
        hw->has_epp = false;
        hw->epp = HW_EPP_UNKNOWN;
        return;
    }
    hw->has_epp = true;
    hw->epp = (hw_epp_t)hw_epp_from_name(buf);
}

static void read_kbd(hw_state_t *hw)
{
    int v = ut_read_int("/sys/class/leds/asus::kbd_backlight/brightness");
    if (v >= 0 && v < HW_KBD_COUNT)
        hw->kbd = (hw_kbd_t)v;
}

/* ---- cpufreq limits sweep, boost & topology sysfs -------------------- */

static int cpu_present_ids(int *ids, int max)
{
    char buf[128];
    if (ut_read_file("/sys/devices/system/cpu/present", buf, sizeof(buf)) != 0)
        return 0;
    return hw_cpu_list_parse(buf, ids, max);
}

/* amd-pstate re-negotiates per-core ceilings with the firmware and they
 * move on their own (battery, thermals, CPPC re-evaluation — observed
 * 2401↔5386 MHz within seconds, per core). Take the widest window
 * across policies so one clamped core (often cpu0, the only one we
 * used to read) does not cap the display and the staging clamps.
 *
 * The static column of the sweep (`present` + cpuinfo_min/max_freq)
 * is effectively constant while running — cpuinfo_max moves only on
 * profile transitions — and re-reading all of it every 250 ms poll
 * was the bulk of the fast path (48 of ~69 reads). full=true re-reads
 * it (init, hw_refresh_live, and every >=5 s in the fast poll); the
 * per-tick dynamic pass touches only scaling_max_freq. */
void hw_cpu_limits_sweep(hw_state_t *hw, bool full)
{
    if (full) {
        int ids[HW_CPU_MAX];
        int n = cpu_present_ids(ids, HW_CPU_MAX);
        /* publish the id list for the write layer and the CORE LIMITS
         * editor; ids beyond the array are dropped (bounded kernels
         * only) */
        int kept = 0;
        for (int c = 0; c < n; c++) {
            if (ids[c] >= 0 && ids[c] < HW_CPU_MAX)
                hw->cpu_ids[kept++] = ids[c];
        }
        hw->cpu_n = kept > 0 ? kept : 1;
        hw->cache.sweep_last_full_ms = ut_mono_ms();
    }
    int min_khz = 0, max_khz = 0, lim_khz = 0;
    for (int c = 0; c < hw->cpu_n; c++) {
        char p[96];
        int v;
        int i = hw->cpu_ids[c];
        if (full) {
            int cmin = 0, cmax = 0;
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", i);
            v = ut_read_int(p);
            if (v > 0) {
                cmin = v / 1000;
                if (min_khz == 0 || v < min_khz)
                    min_khz = v;
            }
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
            v = ut_read_int(p);
            if (v > 0) {
                if (v / 1000 > cmax)
                    cmax = v / 1000;
                if (v > max_khz)
                    max_khz = v;
            }
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/amd_pstate_max_freq", i);
            v = ut_read_int(p);
            if (v > 0) {
                if (v / 1000 > cmax)
                    cmax = v / 1000;
                if (v > max_khz)
                    max_khz = v;
            }
            if (i >= 0 && i < HW_CPU_MAX) {
                if (cmin > 0)
                    hw->cpu_mhz_core_min[i] = cmin;
                if (cmax > hw->cpu_mhz_core_max[i])
                    hw->cpu_mhz_core_max[i] = cmax; /* raise-only per CPU */
            }
        }
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", i);
        v = ut_read_int(p);
        if (i >= 0 && i < HW_CPU_MAX && v > 0)
            hw->cpu_mhz_core[i] = v / 1000;
        if (v > lim_khz)
            lim_khz = v;
    }
    if (min_khz > 0)
        hw->cpu_mhz_min = min_khz / 1000;
    if (max_khz > 0 && max_khz / 1000 > hw->cpu_mhz_max)
        hw->cpu_mhz_max = max_khz / 1000; /* raise-only: quiet pins the
            cpuinfo ceiling at the base clock, and a snapshot taken
            there must never clamp later writes (snapshot apply under
            quiet silently rewrote 5386 as 2401) */
    if (lim_khz > 0)
        hw->cpu_mhz_limit = lim_khz / 1000;
    if (full) {
        bool bknown = false;
        bool bon = hw_cpu_boost_read_live(hw, &bknown);
        if (bknown)
            hw->cpu_boost = bon;
    }
}

bool hw_cpu_boost_read_live(const hw_state_t *hw, bool *known_out)
{
    int g = ut_read_int("/sys/devices/system/cpu/cpufreq/boost");
    int seen = 0, on = 0;
    if (hw && hw->cpu_n > 0) {
        int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
        for (int c = 0; c < ncpus; c++) {
            char p[96];
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/boost",
                     hw->cpu_ids[c]);
            int v = ut_read_int(p);
            if (v >= 0) {
                seen++;
                if (v != 0)
                    on++;
            }
        }
    }
    int nt = (g >= 0 || seen > 0)
                 ? -1
                 : ut_read_int("/sys/devices/system/cpu/intel_pstate/no_turbo");
    if (known_out)
        *known_out = (g >= 0 || seen > 0 || nt >= 0);
    return hw_eval_cpu_boost_ex(g, seen, on, nt);
}

void hw_topology_build(hw_state_t *hw)
{
    for (int i = 0; i < HW_CPU_MAX; i++)
        hw->core_sysfs_id[i] = -1;

    char (*sib_buf)[48] = calloc(HW_CPU_MAX, sizeof(*sib_buf));
    char (*l3_buf)[48] = calloc(HW_CPU_MAX, sizeof(*l3_buf));
    if (!sib_buf || !l3_buf) {
        free(sib_buf);
        free(l3_buf);
        hw->topo_odd = true;
        hw->core_n = 0;
        hw->grp_n = 1;
        return;
    }
    const char *sibp[HW_CPU_MAX];
    const char *l3p[HW_CPU_MAX];

    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
        int id = hw->cpu_ids[c];
        char p[96];
        bool have_sib = false;

        if (id < 0 || id >= HW_CPU_MAX) {
            free(sib_buf);
            free(l3_buf);
            hw->topo_odd = true;
            hw->core_n = 0;
            hw->grp_n = 1;
            return;
        }

        sib_buf[id][0] = '\0';
        l3_buf[id][0] = '\0';

        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list",
                 id);
        if (ut_read_file(p, sib_buf[id], sizeof sib_buf[id]) == 0)
            have_sib = true;

        /* L3 = the cache index whose level is 3 (indexes are not
         * guaranteed contiguous; probe a window) */
        for (int idx = 0; idx < 16; idx++) {
            char lb[8];
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cache/index%d/level",
                     id, idx);
            if (ut_read_file(p, lb, sizeof lb) != 0)
                continue;
            if (atoi(lb) == 3) {
                snprintf(p, sizeof p,
                         "/sys/devices/system/cpu/cpu%d/cache/index%d/"
                         "shared_cpu_list", id, idx);
                ut_read_file(p, l3_buf[id], sizeof l3_buf[id]);
                break;
            }
        }
        sibp[c] = sib_buf[id];
        l3p[c] = l3_buf[id];
        if (!have_sib) {
            /* no topology sysfs: honest fallback to the per-cpu grid */
            free(sib_buf);
            free(l3_buf);
            hw->topo_odd = true;
            hw->core_n = 0;
            hw->grp_n = 1;
            return;
        }
    }

    char p_cpus[128] = {0}, e_cpus[128] = {0};
    (void)ut_read_file("/sys/devices/cpu_core/cpus", p_cpus, sizeof p_cpus);
    (void)ut_read_file("/sys/devices/cpu_atom/cpus", e_cpus, sizeof e_cpus);

    hw->core_n = hw_topology_group_ex(
        hw->cpu_vendor, hw->cpu_ids, sibp, l3p, hw->cpu_mhz_core_max,
        hw->cpu_n, p_cpus, e_cpus, hw->core_cpu, hw->core_sib, hw->core_grp,
        hw->core_kind, hw->grp_kind, hw->grp_tok, hw->grp_label,
        &hw->grp_n, &hw->topo_odd);
    free(sib_buf);
    free(l3_buf);

    /* Raw sysfs topology/core_id (for coretemp Core <N> matching — never
     * replaced by a 0..core_n-1 fallback!) AND ryzen_smu PM-table core_phys[]. */
    bool uniq = (hw->core_n > 0);
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/topology/core_id",
                 hw->core_cpu[i]);
        int cid = ut_read_int(p);
        hw->core_sysfs_id[i] = cid >= 0 ? cid : -1;
        if (cid < 0 || cid >= HW_CPU_MAX) {
            uniq = false;
            continue;
        }
        if (uniq) {
            for (int j = 0; j < i; j++) {
                if (hw->core_phys[j] == cid) {
                    uniq = false;
                    break;
                }
            }
            if (uniq)
                hw->core_phys[i] = cid;
        }
    }
    if (!uniq) {
        for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++)
            hw->core_phys[i] = i;
    }
}

/* ---- init & full live snapshot --------------------------------------- */

void hw_init(hw_state_t *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw_cache_reset(hw);
    hw->epp = HW_EPP_UNKNOWN;
    hw->cpu_temp = -1;
    hw->cpu_temp_mc = -1;
    hw->cpu_tjmax_c = -1;
    hw->cpu_temp_max_c = -1;
    hw->pl1 = hw->pl2 = hw->pl3 = -1;
    hw->gpu_temp = -1;
    hw->gpu_temp_mc = -1;
    hw->rpm_cpu = -1;
    hw->rpm_gpu = -1;
    hw->rpm_mid = -1;
    hw->bat_pct = -1;
    hw->charge_mode = -1;
    hw->aura_pwr_boot = hw->aura_pwr_awake = hw->aura_pwr_sleep = -1;
    hw->bat_health = -1;
    hw->bat_now_mwh = hw->bat_full_mwh = hw->bat_design_mwh = -1;
    hw->bat_cycles = -1;
    hw->bat_v_mv = -1;
    hw->bat_a_ma = -1;
    for (int i = 0; i < 4; i++)
        hw->pd_mw[i] = hw->pd_mv[i] = hw->pd_ma[i] = -1;
    hw->nv_boost = -1;
    hw->nv_temp = -1;
    hw->cpu_temp_lim = -1;
    hw->smu_codename = -1;
    hw->smu_mp1_ver = -1;
    hw->cpu_family = -1;
    hw->cpu_model = -1;
    hw->asusd_ac = -2;   /* unknown until asusd.ron is parsed */
    hw->asusd_bat = -2;
    hw->load1 = hw->load5 = hw->load15 = -1;
    hw->psi_cpu = hw->psi_mem = hw->psi_io = -1;
    hw->mem_total_mb = hw->mem_avail_mb = hw->mem_used_mb = -1;
    hw->mem_cached_mb = hw->mem_buffers_mb = -1;
    hw->mem_slab_mb = hw->mem_shmem_mb = hw->mem_dirty_kb = -1;
    hw->swap_total_mb = hw->swap_used_mb = -1;
    hw->zram_orig_mb = hw->zram_compr_mb = hw->zram_total_mb = -1;
    hw->wifi_link_pct = -1;
    hw->wifi_level_dbm = 0; /* 0 = unknown; valid dBm values are negative */
    hw->igpu_temp = hw->igpu_mhz = hw->igpu_mw = -1;
    hw->igpu_vddgfx_mv = hw->igpu_vddnb_mv = -1;
    hw->igpu_busy = hw->igpu_vcn_busy = -1;
    hw->igpu_dpm = hw->igpu_dpm_mhz = -1;
    hw->igpu_mclk_mhz = hw->igpu_socclk_mhz = -1;
    hw->igpu_vclk_mhz = hw->igpu_dclk_mhz = -1;
    hw->igpu_vram_used_mb = hw->igpu_vram_total_mb = -1;
    hw->igpu_gtt_used_mb = hw->igpu_gtt_total_mb = -1;
    hw->cpu_temp_ccd1 = hw->cpu_temp_ccd2 = -1;
    hw->cpu_temp_ccd1_mc = hw->cpu_temp_ccd2_mc = -1;
    hw->ram_temp_mc[0] = hw->ram_temp_mc[1] = -1;
    hw->ram_thresh_max = hw->ram_thresh_crit = -1;
    hw->nvme_temp_mc[0] = hw->nvme_temp_mc[1] = -1;
    hw->nvme_sensor_max[0] = hw->nvme_sensor_max[1] = -1;
    hw->nvme_s1[0] = hw->nvme_s1[1] = -1;
    hw->nvme_s2[0] = hw->nvme_s2[1] = -1;
    hw->nvme_max_c[0] = hw->nvme_max_c[1] = -1;
    hw->nvme_crit_c[0] = hw->nvme_crit_c[1] = -1;
    hw->nvme_size_gb[0] = hw->nvme_size_gb[1] = -1;
    hw->acpi_temp_mc = -1;
    for (int i = 0; i < HW_NET_IF_MAX; i++) {
        hw->net_mtu[i] = hw->net_speed[i] = -1;
        hw->net_rx_err[i] = hw->net_tx_err[i] = -1;
        hw->net_rx_drop[i] = hw->net_tx_drop[i] = -1;
    }
    hw->gpu_mw = hw->gpu_mhz = hw->gpu_util = -1;
    hw->gpu_vram_used_mb = hw->gpu_vram_total_mb = -1;
    hw->gpu_mem_mhz = hw->gpu_vid_mhz = -1;
    hw->gpu_mem_util = hw->gpu_enc_util = hw->gpu_dec_util = -1;
    hw->gpu_pwr_limit_mw = -1;
    hw->gpu_pcie_gen = hw->gpu_pcie_width = hw->gpu_tlimit_c = -1;
    hw->gpu_mem_mhz_max = -1;
    hw->gpu_pwr_default_w = hw->gpu_pwr_max_w = -1;
    hw->gpu_pcie_gen_max = hw->gpu_pcie_width_max = -1;
    hw->disk_rd_sectors = hw->disk_wr_sectors = -1;
    hw->fs_used_mb = hw->fs_total_mb = hw->fs_avail_mb = -1;
    hw->net_rx_tot = hw->net_tx_tot = -1;

    char vendor[64] = {0}, prod[64] = {0};
    ut_read_file("/sys/devices/virtual/dmi/id/sys_vendor", vendor, sizeof(vendor));
    ut_read_file("/sys/devices/virtual/dmi/id/product_name", prod, sizeof(prod));
    hw->is_asus = (strstr(vendor, "ASUS") != NULL);
    if (prod[0])
        hw_sanitize_model(prod, hw->model, sizeof(hw->model));
    else
        snprintf(hw->model, sizeof(hw->model), "Unknown laptop");

    char cpup[640];
    const char *cp = ut_sys_path("/proc/cpuinfo", cpup, sizeof cpup);
    FILE *f = cp ? fopen(cp, "r") : NULL;
    if (f) {
        char line[256];
        bool got_v = false, got_m = false, got_fam = false, got_mod = false;
        while (fgets(line, sizeof(line), f)) {
            if (!got_v && strncmp(line, "vendor_id", 9) == 0) {
                hw->cpu_vendor = hw_parse_cpu_vendor(line);
                got_v = true;
            } else if (!got_m && strncmp(line, "model name", 10) == 0) {
                char *colon = strchr(line, ':');
                if (colon) {
                    colon++;
                    while (*colon == ' ' || *colon == '\t')
                        colon++;
                    colon[strcspn(colon, "\r\n")] = '\0';
                    snprintf(hw->cpu, sizeof(hw->cpu), "%s", colon);
                }
                got_m = true;
            } else if (!got_fam && strncmp(line, "cpu family", 10) == 0) {
                char *colon = strchr(line, ':');
                int v = -1;
                if (colon && sscanf(colon + 1, " %d", &v) == 1 && v >= 0) {
                    hw->cpu_family = v;
                    got_fam = true;
                }
            } else if (!got_mod && strncmp(line, "model", 5) == 0 &&
                       (line[5] == ' ' || line[5] == '\t' || line[5] == ':')) {
                char *colon = strchr(line + 5, ':');
                if (colon) {
                    bool only_ws = true;
                    for (const char *q = line + 5; q < colon; q++) {
                        if (*q != ' ' && *q != '\t') {
                            only_ws = false;
                            break;
                        }
                    }
                    int v = -1;
                    if (only_ws && sscanf(colon + 1, " %d", &v) == 1 && v >= 0) {
                        hw->cpu_model = v;
                        got_mod = true;
                    }
                }
            }
            if (got_v && got_m && got_fam && got_mod)
                break;
        }
        fclose(f);
    }
    if (!hw->cpu[0])
        snprintf(hw->cpu, sizeof(hw->cpu), "Unknown CPU");

    bool mock_sys = (ut_sys_root() != NULL);
    hw->has_asusctl    = !mock_sys && ut_have_cmd("asusctl");
    hw->has_armoury    = ut_path_exists("/sys/class/firmware-attributes/asus-armoury");
    hw->has_nvidia_smi = !mock_sys && ut_have_cmd("nvidia-smi");
    hw->has_kbd_led      = ut_path_exists("/sys/class/leds/asus::kbd_backlight/brightness");
    hw->has_kbd_rgb_mode  = ut_path_exists("/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode");
    hw->has_kbd_rgb_state = ut_path_exists("/sys/class/leds/asus::kbd_backlight/kbd_rgb_state");

    /* Power-limit write interface (probe, no sudo): official armoury attribute
     * first; next native ryzen_smu MP1 mailbox on supported AMD silicon;
     * then ryzenadj fallback; on Intel, intel-rapl powercap (MSR + optional
     * MMIO); else legacy nb-wmi. Always probe intel-rapl paths on Intel so
     * opt-in energy_uj telemetry coexists with asus-armoury. */
    hw->pl_mode = HW_PL_LEGACY;
    hw->pl_n = (hw->cpu_vendor == HW_CPU_INTEL) ? 2 : 3;
    hw->smu_codename = ut_read_int("/sys/kernel/ryzen_smu_drv/codename");
    hw->smu_mp1_ver  = ut_read_int("/sys/kernel/ryzen_smu_drv/mp1_if_version");
    {
        char probe[32], probe2[32], probe3[32];
        unsigned op_spl, op_sppt, op_fppt, op_tctl;
        if (hw_armoury_read("ppt_pl1_spl", probe, sizeof(probe)) == 0 &&
            probe[0] &&
            hw_armoury_read("ppt_pl2_sppt", probe2, sizeof(probe2)) == 0 &&
            probe2[0]) {
            hw->pl_mode = HW_PL_ARMOURY;
            hw->pl_n = (hw_armoury_read(hw_armoury_pl3_attr(), probe3, sizeof(probe3)) == 0 &&
                        probe3[0]) ? 3 : 2;
        } else if (hw->cpu_vendor != HW_CPU_INTEL &&
                   ut_path_exists("/sys/kernel/ryzen_smu_drv/mp1_smu_cmd") &&
                   ut_path_exists("/sys/kernel/ryzen_smu_drv/smu_args") &&
                   hw_ryzen_smu_ops(hw, &op_spl, &op_sppt, &op_fppt,
                                    &op_tctl, NULL) == 0) {
            hw->pl_mode = HW_PL_RYZEN_SMU;
            hw->pl_n = 3;
        } else if (hw->cpu_vendor != HW_CPU_INTEL &&
                   !mock_sys && ut_have_cmd("ryzenadj")) {
            hw->pl_mode = HW_PL_RYZENADJ;
            hw->pl_n = 3;
        }
    }
    rapl_probe(hw);

    int min_khz = ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq");
    int max_khz = ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq");
    int pmax_khz = ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/amd_pstate_max_freq");
    if (pmax_khz > max_khz)
        max_khz = pmax_khz;
    hw->cpu_mhz_min = min_khz > 0 ? min_khz / 1000 : 400;
    hw->cpu_mhz_max = max_khz > 0 ? max_khz / 1000 : 5500;
    hw->cpu_mhz_limit = hw->cpu_mhz_max;
    /* all-cores sweep also fills cpu_n / cpu_mhz_core, which the CLI
     * flag path needs before any hw_refresh_* call */
    hw_cpu_limits_sweep(hw, true);
    for (int i = 0; i < HW_CPU_MAX; i++) {
        hw->core_util[i] = hw->core_mhz[i] = -1;
        hw->core_temp_mc[i] = hw->core_pwr_mw[i] = hw->core_volt_mv[i] = -1;
    }
    hw->has_core_temp = false;
    hw->has_core_pwr = false;
    hw->has_core_volt = false;
    hw->cpu_pkg_mw = hw->cpu_cores_mw = hw->cpu_core_sum_mw = -1;
    hw->cpu_soc_mw = hw->cpu_misc_mw = hw->cpu_iod_mw = -1;
    hw->cpu_vdd_mv = hw->cpu_soc_mv = -1;
    hw->busiest_util = -1;
    hw_topology_build(hw);
    hw_read_cpu_temp(hw);
    tcc_probe(hw);
    hw_read_ryzen_smu_core_temps(hw);
    hw_read_intel_rapl_energy(hw);

    hw_fan_hwmon_read(hw);
    hw->fan_cpu_stock = hw->fan_cpu;
    hw->fan_gpu_stock = hw->fan_gpu;
    hw->fan_mid_stock = hw->fan_mid;

    hw_read_sysfs_pl(hw);
    hw_read_tcc_live(hw);
    hw->nv_boost = read_nv_boost();
    hw->nv_temp = read_nv_temp();
    hw->panel_od = (read_panel_od() == 1);
    hw->charge_mode = hw_read_charge_mode();
    hw->cpu_boost = hw_cpu_boost_read_live(hw, NULL);

    /* Fixed GPU properties (clock ceilings, TGP limits, PCIe max, driver,
     * VBIOS, name) — one single nvidia-smi call at init, with 1-field fallback
     * for older drivers that reject one of the extended static fields. */
    if (hw->has_nvidia_smi) {
        char out[256] = {0};
        const char *q[] = {
            "nvidia-smi",
            "--query-gpu=clocks.max.graphics,clocks.max.memory,"
            "power.default_limit,power.max_limit,"
            "pcie.link.gen.max,pcie.link.width.max,"
            "driver_version,vbios_version,name",
            "--format=csv,noheader,nounits", NULL
        };
        hw_gpu_info_t gi;
        if (ut_exec_argv(q, out, sizeof(out)) == 0 &&
            hw_parse_gpu_info_csv(out, &gi) == 0) {
            if (gi.mhz_max > 0)
                hw->gpu_mhz_max = gi.mhz_max;
            hw->gpu_mem_mhz_max = gi.mem_mhz_max;
            hw->gpu_pwr_default_w = gi.pwr_default_w;
            hw->gpu_pwr_max_w = gi.pwr_max_w;
            hw->gpu_pcie_gen_max = gi.pcie_gen_max;
            hw->gpu_pcie_width_max = gi.pcie_width_max;
            snprintf(hw->gpu_driver, sizeof hw->gpu_driver, "%s", gi.driver);
            snprintf(hw->gpu_vbios, sizeof hw->gpu_vbios, "%s", gi.vbios);
            snprintf(hw->gpu_name, sizeof hw->gpu_name, "%s", gi.name);
        } else {
            const char *q1[] = { "nvidia-smi", "--query-gpu=clocks.max.graphics",
                                 "--format=csv,noheader,nounits", NULL };
            out[0] = '\0';
            if (ut_exec_argv(q1, out, sizeof(out)) == 0) {
                int m = atoi(out);
                if (m > 0 && m < 8192)
                    hw->gpu_mhz_max = m;
            }
        }
    }

    read_profile(hw);
    read_epp(hw);
    read_kbd(hw);

    hw_aura_probe_modes(hw);
    hw_aura_read(hw);

    /* display */
    const display_ops_t *d = display_get();
    if (d) {
        hw->hz_cur = d->current_hz();
        hw->hz_count = d->modes_hz(hw->hz_modes, HZ_MAX_MODES);
    }

    ut_log("hw init: %s", hw->model);
}

void hw_refresh_live(hw_state_t *hw)
{
    /* live snapshots follow user actions / view switches: always a
     * full sweep, never the throttled dynamic-only pass */
    hw->cache.sweep_last_full_ms = 0;
    hw_refresh_fast(hw);

    hw_fan_hwmon_read(hw);
    hw_asusd_auto_read(hw);

    hw_read_sysfs_pl(hw);
    hw_read_tcc_live(hw);
    int v = read_nv_boost();
    if (v >= 5 && v <= 90)
        hw->nv_boost = v;
    v = read_nv_temp();
    if (v >= 70 && v <= 95)
        hw->nv_temp = v;
    v = read_panel_od();
    if (v >= 0)
        hw->panel_od = (v == 1);
    hw->charge_mode = hw_read_charge_mode();
    {
        bool bknown = false;
        bool bon = hw_cpu_boost_read_live(hw, &bknown);
        if (bknown)
            hw->cpu_boost = bon;
    }

    char bat[256];
    hw->bat_health = -1;
    hw->bat_now_mwh = hw->bat_full_mwh = hw->bat_design_mwh = -1;
    hw->bat_cycles = -1;
    hw->bat_tech[0] = '\0';
    hw->bat_model[0] = '\0';
    if (hw_cached_supply(hw->paths.battery, "Battery", bat, sizeof(bat)) == 0) {
        char p[340];
        if (ut_path_join(p, sizeof(p), bat, "charge_control_end_threshold") == 0) {
            int lim = ut_read_int(p);
            if (lim >= 20 && lim <= 100)
                hw->bat_limit = lim;
        }
        if (ut_path_join(p, sizeof(p), bat, "cycle_count") == 0) {
            int cyc = ut_read_int(p);
            if (cyc >= 0)
                hw->bat_cycles = cyc;
        }
        if (ut_path_join(p, sizeof(p), bat, "technology") == 0)
            ut_read_file(p, hw->bat_tech, sizeof(hw->bat_tech));
        if (ut_path_join(p, sizeof(p), bat, "model_name") == 0)
            ut_read_file(p, hw->bat_model, sizeof(hw->bat_model));

        /* Energy capacity in mWh + wear %: prefer native energy_* (µWh),
         * else convert charge_* (µAh) using voltage_min_design (or voltage_now). */
        int e_now = -1, e_full = -1, e_des = -1;
        if (ut_path_join(p, sizeof(p), bat, "energy_now") == 0)
            e_now = ut_read_int(p);
        if (ut_path_join(p, sizeof(p), bat, "energy_full") == 0)
            e_full = ut_read_int(p);
        if (ut_path_join(p, sizeof(p), bat, "energy_full_design") == 0)
            e_des = ut_read_int(p);
        if (e_full > 0 && e_des > 0) {
            hw->bat_full_mwh = e_full / 1000;
            hw->bat_design_mwh = e_des / 1000;
            if (e_now >= 0)
                hw->bat_now_mwh = e_now / 1000;
            hw->bat_health = (int)(((long long)e_full * 100LL + e_des / 2) / e_des);
        } else {
            int c_now = -1, c_full = -1, c_des = -1, v_nom = -1;
            if (ut_path_join(p, sizeof(p), bat, "charge_now") == 0)
                c_now = ut_read_int(p);
            if (ut_path_join(p, sizeof(p), bat, "charge_full") == 0)
                c_full = ut_read_int(p);
            if (ut_path_join(p, sizeof(p), bat, "charge_full_design") == 0)
                c_des = ut_read_int(p);
            if (ut_path_join(p, sizeof(p), bat, "voltage_min_design") == 0)
                v_nom = ut_read_int(p);
            if (v_nom <= 0 && hw->bat_v_mv > 0)
                v_nom = hw->bat_v_mv * 1000;
            if (c_full > 0 && c_des > 0)
                hw->bat_health = (int)(((long long)c_full * 100LL + c_des / 2) / c_des);
            if (v_nom > 0) {
                long long vmv = v_nom / 1000; /* mV */
                if (c_now >= 0)
                    hw->bat_now_mwh = (int)((long long)c_now * vmv / 1000000LL);
                if (c_full > 0)
                    hw->bat_full_mwh = (int)((long long)c_full * vmv / 1000000LL);
                if (c_des > 0)
                    hw->bat_design_mwh = (int)((long long)c_des * vmv / 1000000LL);
            }
        }
    }

    read_profile(hw);
    read_epp(hw);
    read_kbd(hw);
    hw_aura_read(hw);

    const display_ops_t *d = display_get();
    if (d) {
        hw->hz_cur = d->current_hz();
        hw->hz_count = d->modes_hz(hw->hz_modes, HZ_MAX_MODES);
    }
}
