#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hw.h"
#include "daeboard.h"
#include "util.h"
#include "settings.h"
#include "display/display.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#define NB_WMI "/sys/devices/platform/asus-nb-wmi"
#define ARMOURY_ATTR "/sys/class/firmware-attributes/asus-armoury/attributes"

/* ---- name tables ----------------------------------------------------- */

const char *hw_profile_name(hw_profile_t p)
{
    switch (p) {
    case HW_QUIET:       return "Quiet";
    case HW_BALANCED:    return "Balanced";
    case HW_PERFORMANCE: return "Performance";
    default:             return "Unknown";
    }
}

int hw_profile_from_name(const char *s)
{
    if (!s) return -1;
    if (!strcasecmp(s, "quiet"))    return HW_QUIET;
    if (!strcasecmp(s, "balanced")) return HW_BALANCED;
    if (!strcasecmp(s, "performance") || !strcasecmp(s, "perf"))
        return HW_PERFORMANCE;
    return -1;
}

const char *hw_epp_name(hw_epp_t e)
{
    switch (e) {
    case HW_EPP_POWER:     return "power";
    case HW_EPP_BAL_POWER: return "balance_power";
    case HW_EPP_BAL_PERF:  return "balance_performance";
    case HW_EPP_PERF:      return "performance";
    default:               return "balance_performance";
    }
}

int hw_epp_from_name(const char *s)
{
    if (!s) return -1;
    if (!strcasecmp(s, "power"))                return HW_EPP_POWER;
    if (!strcasecmp(s, "balance_power"))        return HW_EPP_BAL_POWER;
    if (!strcasecmp(s, "balance_performance"))  return HW_EPP_BAL_PERF;
    if (!strcasecmp(s, "performance"))          return HW_EPP_PERF;
    return -1;
}

const char *hw_kbd_name(hw_kbd_t k)
{
    switch (k) {
    case HW_KBD_OFF:  return "off";
    case HW_KBD_LOW:  return "low";
    case HW_KBD_MED:  return "med";
    case HW_KBD_HIGH: return "high";
    default:          return "unknown";
    }
}

int hw_kbd_from_name(const char *s)
{
    if (!s) return -1;
    if (!strcasecmp(s, "off"))  return HW_KBD_OFF;
    if (!strcasecmp(s, "low"))  return HW_KBD_LOW;
    if (!strcasecmp(s, "med"))  return HW_KBD_MED;
    if (!strcasecmp(s, "high")) return HW_KBD_HIGH;
    return -1;
}

/* ---- helpers ---------------------------------------------------------- */

int hw_hwmon_path(const char *want, char *out, size_t n)
{
    return hw_hwmon_path_nth(want, 0, out, n);
}

int hw_hwmon_path_nth(const char *want, int nth, char *out, size_t n)
{
    glob_t g;
    if (glob("/sys/class/hwmon/hwmon*", 0, NULL, &g) != 0)
        return -1;
    int rc = -1, seen = 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char np[300], name[64] = {0};
        snprintf(np, sizeof(np), "%s/name", g.gl_pathv[i]);
        if (ut_read_file(np, name, sizeof(name)) != 0)
            continue;
        if (!strcmp(name, want)) {
            if (seen++ == nth) {
                snprintf(out, n, "%s", g.gl_pathv[i]);
                rc = 0;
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

/* Find the first battery/adapter of a type. */
static int power_supply_find(const char *type, char *out, size_t n)
{
    glob_t g;
    if (glob("/sys/class/power_supply/*", 0, NULL, &g) != 0)
        return -1;
    int rc = -1;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        char tp[300], t[32] = {0};
        snprintf(tp, sizeof(tp), "%s/type", g.gl_pathv[i]);
        if (ut_read_file(tp, t, sizeof(t)) != 0)
            continue;
        if (!strcmp(t, type)) {
            snprintf(out, n, "%s", g.gl_pathv[i]);
            rc = 0;
            break;
        }
    }
    globfree(&g);
    return rc;
}

/* ---- cached device paths --------------------------------------------------
 * sysfs device paths are stable while running, except across
 * suspend/resume when hwmon / power-supply indices renumber. An empty
 * cache entry triggers a probe; a failed read on a cached path drops
 * it so the next poll re-probes. This keeps the 250 ms hot path free
 * of the four discovery globs it used to run per tick. */
static int cached_hwmon(char *cache, const char *want, char *out, size_t n)
{
    if (!cache[0] && hw_hwmon_path(want, cache, 256) != 0)
        return -1;
    snprintf(out, n, "%s", cache);
    return 0;
}

/* same, for the nth device of a name (two RAM modules, two NVMe) */
static int cached_hwmon_nth(char *cache, const char *want, int nth,
                            char *out, size_t n)
{
    if (!cache[0] && hw_hwmon_path_nth(want, nth, cache, 256) != 0)
        return -1;
    snprintf(out, n, "%s", cache);
    return 0;
}

static int cached_supply(char *cache, const char *type, char *out, size_t n)
{
    if (!cache[0] && power_supply_find(type, cache, 256) != 0)
        return -1;
    snprintf(out, n, "%s", cache);
    return 0;
}

int hw_path_fan_curve(hw_state_t *hw, char *out, size_t n)
{
    return cached_hwmon(hw->paths.fan_curve, "asus_custom_fan_curve",
                        out, n);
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

/* Battery power. ASUS reports current_now as a positive magnitude and
 * puts the direction in `status`, so the sign is applied here.
 * power_now is µW; otherwise µA * µV. */
static void read_bat_power(hw_state_t *hw, const char *bat)
{
    char path[340];
    long long uw = 0;
    bool have = false;

    hw->bat_mw_known = false;
    hw->bat_mw = 0;

    if (ut_path_join(path, sizeof(path), bat, "power_now") == 0) {
        int v = ut_read_int(path);
        if (v >= 0) {
            uw = v;
            have = true;
        }
    }
    if (!have &&
        ut_path_join(path, sizeof(path), bat, "current_now") == 0) {
        int ua = ut_read_int(path);
        int uv = -1;
        if (ut_path_join(path, sizeof(path), bat, "voltage_now") == 0)
            uv = ut_read_int(path);
        if (ua >= 0 && uv > 0) {
            uw = (long long)ua * (long long)uv / 1000000LL; /* µW */
            have = true;
        }
    }
    if (!have)
        return;

    int mag = (int)(uw / 1000LL); /* mW */
    if (mag < 0)
        mag = 0;
    if (!strcasecmp(hw->bat_status, "Charging"))
        hw->bat_mw = -mag;
    else if (!strcasecmp(hw->bat_status, "Discharging"))
        hw->bat_mw = mag;
    else
        hw->bat_mw = 0;
    hw->bat_mw_known = true;
}

/* cumulative byte total for --status / telemetry: GB with one
 * decimal, MB below, "--" when unknown */
void hw_fmt_bytes(char *out, size_t n, long long bytes)
{
    if (!out || n == 0)
        return;
    if (bytes < 0)
        snprintf(out, n, "--");
    else if (bytes >= (1LL << 30))
        snprintf(out, n, "%.1f GB", (double)bytes / (1LL << 30));
    else
        snprintf(out, n, "%.0f MB", (double)bytes / (1LL << 20));
}

void hw_fmt_power(char *out, size_t n, bool known, int mw)
{
    if (!out || n == 0)
        return;
    if (!known) {
        snprintf(out, n, "--");
        return;
    }
    const char *tag;
    int mag;
    if (mw >= 100) {
        tag = "dis";
        mag = mw;
    } else if (mw <= -100) {
        tag = "chg";
        mag = -mw;
    } else {
        snprintf(out, n, "0.0W");
        return;
    }
    int tenths = (mag + 50) / 100;
    if (tenths < 1)
        tenths = 1;
    snprintf(out, n, "%s %d.%dW", tag, tenths / 10, tenths % 10);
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

int hw_fan_hwmon_read_live(hw_state_t *hw, fan_curve_t *cpu, fan_curve_t *gpu)
{
    char base[256];
    if (hw_path_fan_curve(hw, base, sizeof(base)) != 0)
        return -1;
    if (cpu)
        fan_read_one(base, "pwm1", cpu);
    if (gpu)
        fan_read_one(base, "pwm2", gpu);
    return 0;
}

static void fan_hwmon_read(hw_state_t *hw)
{
    char base[256];
    if (hw_path_fan_curve(hw, base, sizeof(base)) != 0) {
        hw->has_fan_curve = false;
        if (hw->fan_cpu.n == 0) {
            fan_default(&hw->fan_cpu);
            fan_default(&hw->fan_gpu);
        }
        return;
    }
    hw->has_fan_curve = true;
    /* staged edits are the user's intent: a live refresh must not
     * clobber staged curve points OR staged enable flags */
    if (!hw->fan_staged) {
        hw_fan_hwmon_read_live(hw, &hw->fan_cpu, &hw->fan_gpu);
        char p[300];
        snprintf(p, sizeof(p), "%s/pwm1_enable", base);
        hw->fan_cpu_on = fan_raw_is_on(ut_read_int(p));
        snprintf(p, sizeof(p), "%s/pwm2_enable", base);
        hw->fan_gpu_on = fan_raw_is_on(ut_read_int(p));
    }
}


/* ---- GPU temperature (cached) ---------------------------------------- */

int hw_gpu_temp_allowed(int pref_on, const char *runtime_status)
{
    if (!pref_on)
        return 0;
    if (runtime_status &&
        (!strcmp(runtime_status, "suspended") ||
         !strcmp(runtime_status, "suspending")))
        return 0;
    return 1;
}

/* PCI display function of vendor 0x10de. Cached; an empty path means
 * there is no runtime file and the query may proceed. */
static int gpu_runtime_status(char *out, size_t n)
{
    static char path[320];
    static int looked = 0;
    DIR *d;
    struct dirent *de;

    if (!looked) {
        looked = 1;
        d = opendir("/sys/bus/pci/devices");
        if (d) {
            while ((de = readdir(d)) != NULL) {
                char vp[360], cp[360], vb[16], cb[16];
                if (de->d_name[0] == '.')
                    continue;
                snprintf(vp, sizeof(vp),
                         "/sys/bus/pci/devices/%s/vendor", de->d_name);
                snprintf(cp, sizeof(cp),
                         "/sys/bus/pci/devices/%s/class", de->d_name);
                if (ut_read_file(vp, vb, sizeof(vb)) != 0)
                    continue;
                if (strcmp(vb, "0x10de") != 0)
                    continue;
                if (ut_read_file(cp, cb, sizeof(cb)) != 0)
                    continue;
                if (strncmp(cb, "0x03", 4) != 0)
                    continue;
                snprintf(path, sizeof(path),
                         "/sys/bus/pci/devices/%s/power/runtime_status",
                         de->d_name);
                break;
            }
            closedir(d);
        }
    }
    if (!path[0])
        return -1;
    return ut_read_file(path, out, n);
}

/* One extended nvidia-smi query per 2 s: temperature, power draw,
 * graphics clock, utilization, VRAM, plus pstate and the named
 * clocks_event_reasons flags (underscore spelling — the dashed names
 * in --help are not valid query fields). Fields the driver reports as
 * "[N/A]" stay -1/empty; the whole thing goes dark when the temp
 * toggle is off or the dGPU is suspended (same rule as the old
 * temp-only cache, so nvidia-smi never wakes a sleeping GPU).
 * A driver without the event-reason fields rejects the WHOLE query,
 * so one failure latches a fallback to the six-field form. */
static void gpu_query_cached(hw_state_t *hw)
{
    static int s_temp = -1, s_mw = -1, s_mhz = -1, s_util = -1;
    static int s_vu = -1, s_vt = -1;
    static char s_pstate[8];
    static unsigned s_reasons;
    static bool s_ext_bad; /* this driver lacks an ext field: plain 6 */
    static long last_ms = 0;
    long now = ut_mono_ms();
    char runtime[32];
    const char *st = NULL;

    if (gpu_runtime_status(runtime, sizeof(runtime)) == 0)
        st = runtime;
    if (!hw_gpu_temp_allowed(g_prefs.gpu_temp, st)) {
        s_temp = s_mw = s_mhz = s_util = s_vu = s_vt = -1;
        s_pstate[0] = '\0';
        s_reasons = 0;
        last_ms = now;
    } else if (last_ms == 0 || now - last_ms >= 2000) {
        char out[384] = {0};
        int rc = -1;
        if (!s_ext_bad) {
            const char *q[] = {
                "nvidia-smi",
                "--query-gpu=temperature.gpu,power.draw,"
                "clocks.current.graphics,utilization.gpu,memory.used,"
                "memory.total,pstate,"
                "clocks_event_reasons.gpu_idle,"
                "clocks_event_reasons.applications_clocks_setting,"
                "clocks_event_reasons.sw_power_cap,"
                "clocks_event_reasons.hw_slowdown,"
                "clocks_event_reasons.sync_boost,"
                "clocks_event_reasons.sw_thermal_slowdown,"
                "clocks_event_reasons.hw_thermal_slowdown,"
                "clocks_event_reasons.hw_power_brake_slowdown,"
                "clocks_event_reasons.board_limit,"
                "clocks_event_reasons.reliability",
                "--format=csv,noheader,nounits", NULL
            };
            rc = ut_exec_argv(q, out, sizeof(out));
            if (rc != 0)
                s_ext_bad = true;
        }
        if (s_ext_bad) {
            const char *q[] = {
                "nvidia-smi",
                "--query-gpu=temperature.gpu,power.draw,"
                "clocks.current.graphics,utilization.gpu,"
                "memory.used,memory.total",
                "--format=csv,noheader,nounits", NULL
            };
            rc = ut_exec_argv(q, out, sizeof(out));
        }
        if (rc == 0) {
            int t, mw, mhz, util, vu, vt;
            unsigned rs = 0;
            char ps[8] = {0};
            hw_parse_gpu_csv(out, &t, &mw, &mhz, &util, &vu, &vt,
                             ps, sizeof ps, &rs);
            s_temp = t; s_mw = mw; s_mhz = mhz;
            s_util = util; s_vu = vu; s_vt = vt;
            snprintf(s_pstate, sizeof s_pstate, "%s", ps);
            s_reasons = s_pstate[0] ? rs : 0;
        } else {
            s_temp = s_mw = s_mhz = s_util = s_vu = s_vt = -1;
            s_pstate[0] = '\0';
            s_reasons = 0;
        }
        last_ms = now;
    }
    hw->gpu_temp = s_temp;
    hw->gpu_mw = s_mw;
    hw->gpu_mhz = s_mhz;
    hw->gpu_util = s_util;
    hw->gpu_vram_used_mb = s_vu;
    hw->gpu_vram_total_mb = s_vt;
    snprintf(hw->gpu_pstate, sizeof hw->gpu_pstate, "%s", s_pstate);
    hw->gpu_throttle = s_reasons;
}

/* ---- telemetry source parsers (pure, unit-tested) -------------------- */

int hw_parse_meminfo_kb(const char *text, const char *key, long *out_kb)
{
    if (!text || !key || !out_kb)
        return -1;
    size_t klen = strlen(key);
    const char *p = text;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == ':') {
            *out_kb = strtol(p + klen + 1, NULL, 10);
            return 0;
        }
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return -1;
}

int hw_parse_gpu_csv(const char *line, int *temp, int *mw, int *mhz,
                     int *util, int *vram_used, int *vram_total,
                     char *pstate, size_t pstate_n, unsigned *reasons)
{
    if (temp) *temp = -1;
    if (mw) *mw = -1;
    if (mhz) *mhz = -1;
    if (util) *util = -1;
    if (vram_used) *vram_used = -1;
    if (vram_total) *vram_total = -1;
    if (pstate && pstate_n)
        pstate[0] = '\0';
    if (reasons)
        *reasons = 0;
    if (!line)
        return -1;
    double f[6] = {0};
    int got[6] = {0};
    const char *p = line;
    for (int i = 0; i < 6; i++) {
        char *end = NULL;
        double v = strtod(p, &end);
        if (end != p) {
            f[i] = v;
            got[i] = 1;
        }
        const char *c = strchr(p, ',');
        if (!c)
            break;
        p = c + 1;
    }
    /* upper bounds are UB guards, not range opinions: casting a double
     * no int can represent is undefined (C11 6.3.1.4), so an absurd
     * driver value leaves the field honestly at -1 */
    if (got[0] && f[0] > 0 && f[0] < 130)
        *temp = (int)f[0];
    if (got[1] && f[1] >= 0 && f[1] < 1e9)
        *mw = (int)(f[1] * 1000.0 + 0.5);
    if (got[2] && f[2] >= 0 && f[2] < 1e7)
        *mhz = (int)f[2];
    if (got[3] && f[3] >= 0 && f[3] < 1e6)
        *util = (int)f[3];
    if (got[4] && f[4] >= 0 && f[4] < 1e9)
        *vram_used = (int)f[4];
    if (got[5] && f[5] >= 0 && f[5] < 1e9)
        *vram_total = (int)f[5];

    /* fields 7+: "P2, Not Active, Active, ..." — pstate is a Pn token,
     * each later field an "Active"/"Not Active" (anything else, e.g.
     * "[N/A]", simply does not set the bit) */
    if (pstate && pstate_n && p && *p) {
        size_t w = 0;
        while (*p == ' ')
            p++;
        while (p[w] && p[w] != ',' && w + 1 < pstate_n)
            w++;
        if (p[0] == 'P' && p[1] >= '0' && p[1] <= '9') {
            memcpy(pstate, p, w);
            pstate[w] = '\0';
        }
        const char *c = strchr(p, ',');
        p = c ? c + 1 : NULL;
    }
    if (reasons && p) {
        for (int r = 0; p && r < HW_GPU_REASON_N; r++) {
            while (*p == ' ')
                p++;
            const char *c = strchr(p, ',');
            size_t len = c ? (size_t)(c - p) : strlen(p);
            while (len > 0 && p[len - 1] == ' ')
                len--;
            if (len == 6 && strncmp(p, "Active", 6) == 0)
                *reasons |= 1u << r;
            p = c ? c + 1 : NULL;
        }
    }
    return 0;
}

int hw_parse_pp_dpm(const char *text, int *count, int *active,
                    int *active_mhz)
{
    if (count) *count = 0;
    if (active) *active = -1;
    if (active_mhz) *active_mhz = -1;
    if (!text)
        return -1;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[96];
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            int lvl, mhz;
            char unit[8] = {0};
            if (sscanf(line, "%d: %d %7[A-Za-z]", &lvl, &mhz, unit) == 3 &&
                strcasecmp(unit, "mhz") == 0 && lvl >= 0 && mhz > 0) {
                if (count)
                    (*count)++;
                if (active && strchr(line, '*')) {
                    *active = lvl;
                    if (active_mhz)
                        *active_mhz = mhz;
                }
            }
        }
        p = e ? e + 1 : NULL;
    }
    return 0;
}

/* Dragon Range gpu_metrics: the blob (signature 78 00 02 01) was read
 * here for its u32@28, shipped as "gfx rail watts" — WRONG, see the
 * read_telem_extras note. The field is gfx ACTIVITY in centi-percent;
 * the parser is retired. No live per-rail power exists in this blob. */

const char *const hw_gpu_reason_names[HW_GPU_REASON_N] = {
    "idle", "app clocks", "sw power cap", "hw slowdown", "sync boost",
    "sw thermal", "hw thermal", "hw brake", "board limit", "reliability",
};

void hw_gpu_throttle_str(unsigned reasons, char *out, size_t n)
{
    if (!out || n == 0)
        return;
    size_t w = 0;
    if (!reasons) {
        snprintf(out, n, "none");
        return;
    }
    for (int i = 0; i < HW_GPU_REASON_N; i++) {
        if (!(reasons & (1u << i)))
            continue;
        int k = snprintf(out + w, n - w, "%s%s", w ? ", " : "",
                         hw_gpu_reason_names[i]);
        if (k < 0 || (size_t)k >= n - w)
            break;
        w += (size_t)k;
    }
}

/* Whole-disk lines only: partitions (nvme0n1p2, mmcblk0p1, sda1) and
 * loop/ram/dm/zram devices are excluded so bytes are not counted
 * twice (partition totals roll up into their disk). */
static bool diskstats_whole(const char *name)
{
    if (!strncmp(name, "loop", 4) || !strncmp(name, "ram", 3) ||
        !strncmp(name, "dm-", 3) || !strncmp(name, "zram", 4))
        return false;
    if (!strncmp(name, "nvme", 4) || !strncmp(name, "mmcblk", 6))
        return strchr(name, 'p') == NULL;
    if (name[0] == 's' && name[1] == 'd') {
        for (const char *p = name + 2; *p; p++)
            if (!isalpha((unsigned char)*p))
                return false; /* sda1 & friends are partitions */
        return true;
    }
    return false;
}

int hw_parse_diskstats(const char *text, long long *rd_sectors,
                       long long *wr_sectors)
{
    if (rd_sectors)
        *rd_sectors = 0;
    if (wr_sectors)
        *wr_sectors = 0;
    if (!text || !rd_sectors || !wr_sectors)
        return -1;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[512];
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            long long maj, min;
            char name[64];
            unsigned long long d1, d2, rds, d3, d4, d5, wrs, d6;
            /* fields: major minor name reads rd_merged rd_sectors rd_ms
             *         writes wr_merged wr_sectors wr_ms ... */
            if (sscanf(line, "%lld %lld %63s %llu %llu %llu %llu %llu %llu %llu %llu",
                       &maj, &min, name, &d1, &d2, &rds, &d3,
                       &d4, &d5, &wrs, &d6) == 11 &&
                diskstats_whole(name)) {
                *rd_sectors += (long long)rds;
                *wr_sectors += (long long)wrs;
            }
        }
        p = e ? e + 1 : NULL;
    }
    return 0;
}

/* ---- telemetry extras: cheap procfs/sysfs reads, path-cached -------- */

static int hwmon_read_int(const char *base, const char *leaf, long *out)
{
    char p[320];
    if (!base || ut_path_join(p, sizeof(p), base, leaf) != 0)
        return -1;
    int v = ut_read_int(p);
    if (v < 0)
        return -1;
    if (out)
        *out = v;
    return 0;
}

/* USB-C PD source ports (ucsi power supplies, type "USB"): the
 * voltage/current contract each port reports — the input watts when
 * a PD adapter feeds the machine, 0 when nothing is attached. */
static void read_pd_ports(hw_state_t *hw)
{
    hw->pd_n = 0;
    hw->pd_in_mw = 0;
    glob_t g;
    if (glob("/sys/class/power_supply/*", GLOB_NOSORT, NULL, &g) != 0)
        return;
    char p[340], tbuf[32];
    for (size_t i = 0; i < g.gl_pathc && hw->pd_n < 4; i++) {
        if (ut_path_join(p, sizeof p, g.gl_pathv[i], "type") != 0)
            continue;
        if (ut_read_file(p, tbuf, sizeof tbuf) != 0 ||
            strncmp(tbuf, "USB", 3) != 0)
            continue;
        hw->pd_n++;
        int v = -1, a = -1;
        if (ut_path_join(p, sizeof p, g.gl_pathv[i], "voltage_now") == 0)
            v = ut_read_int(p);
        if (ut_path_join(p, sizeof p, g.gl_pathv[i], "current_now") == 0)
            a = ut_read_int(p);
        if (v > 0 && a > 0) /* µV * µA = 1e-12 W -> mW */
            hw->pd_in_mw += (int)((long long)v * a / 1000000000LL);
    }
    globfree(&g);
}

bool hw_net_if_whole(const char *name)
{
    if (!name || !name[0])
        return false;
    static const char *const skip[] = {
        "lo", "veth", "docker", "br-", "virbr", "tap", "tun", "wg",
        "tailscale", NULL
    };
    for (int i = 0; skip[i]; i++) {
        if (!strncmp(name, skip[i], strlen(skip[i])))
            return false;
    }
    return true;
}

/* /proc/net/wireless (mac80211): rows look like
 *   "wlan0: 0000   53.  -57.  -256        0      0 ..."
 * — status is hex, link/level/noise carry a trailing '.'. Link is raw
 * quality (0-70 on this driver family); level is dBm only when
 * negative, other scales are reported as unknown. */
int hw_parse_wireless(const char *text, const char *ifname,
                      int *link, int *level_dbm)
{
    if (link)
        *link = -1;
    if (level_dbm)
        *level_dbm = 0;
    if (!text || !ifname || !ifname[0])
        return -1;
    size_t nlen = strlen(ifname);
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        const char *ln = p; /* data rows carry one leading space */
        while (*ln == ' ' || *ln == '\t')
            ln++;
        if (strncmp(ln, ifname, nlen) == 0 && ln[nlen] == ':') {
            unsigned status;
            double lk = -1, lv = 0;
            /* %lf consumes the fields' trailing '.', so no literal
             * dots in the format (a literal would have to match the
             * NEXT char, which is a space) */
            if (sscanf(ln + nlen + 1, " %x %lf %lf", &status, &lk, &lv) == 3 &&
                lk >= 0 && lk <= 1000) {
                if (link)
                    *link = (int)lk;
                if (level_dbm && (int)lv < 0)
                    *level_dbm = (int)lv;
                return 0;
            }
            return -1;
        }
        p = e ? e + 1 : NULL;
    }
    return -1;
}

/* /proc/loadavg: "0.52 0.58 0.59 1/123 456" — the first three fields */
int hw_parse_loadavg(const char *s, double *l1, double *l5, double *l15)
{
    if (l1)
        *l1 = -1;
    if (l5)
        *l5 = -1;
    if (l15)
        *l15 = -1;
    if (!s)
        return -1;
    double a = -1, b = -1, c = -1;
    int n = sscanf(s, "%lf %lf %lf", &a, &b, &c);
    if (n < 1 || a < 0)
        return -1;
    if (l1)
        *l1 = a;
    if (n >= 2 && b >= 0 && l5)
        *l5 = b;
    if (n >= 3 && c >= 0 && l15)
        *l15 = c;
    return 0;
}

/* /proc/stat per-cpu jiffies: "cpuN user nice system idle iowait irq
 * softirq steal ...". busy = user+nice+system+irq+softirq+steal (guest
 * is already folded into user on the host), total = busy+idle+iowait —
 * the delta of total IS the elapsed time, so per-core utilisation needs
 * no wall clock. The aggregate "cpu " line does not match cpu%d and is
 * skipped. Returns the highest cpu id seen + 1, 0 when nothing parsed.
 * Pure — tested. */
int hw_parse_cpu_stat(const char *s, long long *busy, long long *total,
                      int max_cpu)
{
    if (!s || !busy || !total || max_cpu <= 0)
        return 0;
    int top = 0;
    const char *p = s;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[256];
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            int id;
            long long u, n, sy, idl, io = 0, irq = 0, sirq = 0, st = 0;
            if (sscanf(line, "cpu%d %lld %lld %lld %lld %lld %lld %lld %lld",
                       &id, &u, &n, &sy, &idl, &io, &irq, &sirq, &st) >= 4 &&
                id >= 0 && id < max_cpu) {
                busy[id] = u + n + sy + irq + sirq + st;
                total[id] = busy[id] + idl + io;
                if (id + 1 > top)
                    top = id + 1;
            }
        }
        p = e ? e + 1 : NULL;
    }
    return top;
}

/* /proc/pressure/<res>: two lines, "full avg10=.. avg60=.. avg300=.. total=.."
 * then the same with "some". We chart the "some" avg10 — the share of the
 * last 10 s in which at least one task was stalled on the resource (the
 * utilisation counters cannot see this: a runqueue full of IO-waiters
 * reads 0% CPU busy). Pure — tested. */
int hw_parse_psi(const char *s, double *some_avg10)
{
    if (some_avg10)
        *some_avg10 = -1;
    if (!s)
        return -1;
    const char *p = s;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len > 5 && strncmp(p, "some ", 5) == 0) {
            double v = -1;
            if (sscanf(p + 5, "avg10=%lf", &v) == 1 && v >= 0) {
                if (some_avg10)
                    *some_avg10 = v;
                return 0;
            }
            return -1;
        }
        p = e ? e + 1 : NULL;
    }
    return -1;
}

/* mean of the valid (>= 0) utilisation entries, rounded to nearest %;
 * -1 when nothing is valid (priming poll, sensors gone). Pure — tested. */
int hw_core_avg_util(const int *util, int n)
{
    if (!util || n <= 0)
        return -1;
    long sum = 0;
    int cnt = 0;
    for (int i = 0; i < n; i++) {
        if (util[i] >= 0) {
            sum += util[i];
            cnt++;
        }
    }
    if (cnt == 0)
        return -1;
    return (int)((sum * 2 + cnt) / (2 * cnt));
}

int hw_ccd_stats(const int *core_ccd, const int *core_util,
                 const int *core_mhz, int core_n, int ccd_idx,
                 int *avg_util_out, int *peak_mhz_out)
{
    if (avg_util_out)
        *avg_util_out = -1;
    if (peak_mhz_out)
        *peak_mhz_out = -1;
    if (!core_ccd || core_n <= 0 || ccd_idx < 0)
        return 0;
    long usum = 0;
    int cnt = 0, ucnt = 0, peak = -1;
    for (int i = 0; i < core_n; i++) {
        if (core_ccd[i] != ccd_idx)
            continue;
        cnt++;
        if (core_util && core_util[i] >= 0) {
            usum += core_util[i];
            ucnt++;
        }
        if (core_mhz && core_mhz[i] > peak)
            peak = core_mhz[i];
    }
    if (avg_util_out && ucnt > 0)
        *avg_util_out = (int)((usum * 2 + ucnt) / (2 * ucnt));
    if (peak_mhz_out)
        *peak_mhz_out = peak;
    return cnt;
}

int hw_parse_tccd_label(const char *label)
{
    if (!label || strncmp(label, "Tccd", 4) != 0)
        return -1;
    const char *p = label + 4;
    if (*p < '1' || *p > '8')
        return -1;
    int idx = *p - '0';
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    return *p == '\0' ? idx : -1;
}

bool hw_ryzen_smu_ver_supported(unsigned ver)
{
    return ver == 0x00540208u;
}

int hw_ryzen_smu_mp1_ops(int codename, int mp1_if_ver,
                         unsigned *op_spl, unsigned *op_sppt,
                         unsigned *op_fppt, unsigned *op_tctl)
{
    if (op_spl)  *op_spl  = 0;
    if (op_sppt) *op_sppt = 0;
    if (op_fppt) *op_fppt = 0;
    if (op_tctl) *op_tctl = 0;

    /* CODENAME_RAPHAEL (20) + IF_VERSION_11 (2): Zen 4 Dragon Range / Raphael
     * (e.g. Ryzen 9 8940HX on FA608PP). MP1 opcodes verified against
     * ryzenadj v0.19.0 FAM_RAPHAEL + ryzen_smu smu.c MP1_DETECT. */
    if (codename == 20 && mp1_if_ver == 2) {
        if (op_spl)  *op_spl  = 0x4fu;
        if (op_sppt) *op_sppt = 0x5fu;
        if (op_fppt) *op_fppt = 0x3eu;
        if (op_tctl) *op_tctl = 0x3fu;
        return 0;
    }

    /* Cezanne (14, IF_VERSION_12 = 3) and Rembrandt (11, e.g. Ryzen 7 7435HS
     * on FA507NVR), Phoenix (21), HawkPoint (24) (IF_VERSION_13 = 4). */
    if ((codename == 14 && mp1_if_ver == 3) ||
        ((codename == 11 || codename == 21 || codename == 24) &&
         mp1_if_ver == 4)) {
        if (op_spl)  *op_spl  = 0x14u;
        if (op_sppt) *op_sppt = 0x16u;
        if (op_fppt) *op_fppt = 0x15u;
        if (op_tctl) *op_tctl = 0x19u;
        return 0;
    }

    return -1;
}

static int pm_read_w_mw(const unsigned char *pm, size_t off, float max_w)
{
    float f = 0.0f;
    memcpy(&f, pm + off, sizeof f);
    /* >= 0.0f also rejects NaN (IEEE 754) */
    if (f >= 0.0f && f < max_w)
        return (int)(f * 1000.0f + 0.5f);
    return -1;
}

static int pm_read_v_mv(const unsigned char *pm, size_t off)
{
    float f = 0.0f;
    memcpy(&f, pm + off, sizeof f);
    /* Sleeping / disabled CCD cores read 0.000 V in pm_table — reject < 0.2 V
     * so unpowered cores stay honest -1 ("--") instead of fake 0.00 V. */
    if (f >= 0.2f && f <= 2.2f)
        return (int)(f * 1000.0f + 0.5f);
    return -1;
}

static int pm_read_lim_int(const unsigned char *pm, size_t off,
                           float lo, float hi)
{
    float f = 0.0f;
    memcpy(&f, pm + off, sizeof f);
    if (f >= lo && f <= hi)
        return (int)(f + 0.5f);
    return -1;
}

/* ryzen_smu PM table parser (SMU limits + power/voltage rails + per-core).
 * Version-gated so an unknown AGESA layout never decodes garbage:
 *   0x00540208 (Raphael / Dragon Range / Dragon Range Refresh, 16-core):
 *     0x000 = STAPM_LIMIT (SPL W), 0x008 = PPT_LIMIT_FAST (FPPT W),
 *     0x010 = PPT_LIMIT_SLOW (SPPT W), 0x028 = THM_LIMIT_CORE (Tctl °C),
 *     0x050 = VDDCR_VDD (CPU cores W), 0x054 = VDDCR_SOC (SoC/iGPU W),
 *     0x068 = SOCKET_POWER (package W), 0x0bc = VDDCR_VDD (V),
 *     0x0d0 = VDDCR_SOC (V), 0x4a8 = CORE_POWER[16] (W),
 *     0x4e8 = CORE_VOLTAGE[16] (V), 0x528 = CORE_TEMP[16] (°C) —
 *     all live-verified on FA608PP Ryzen 9 8940HX. */
int hw_parse_ryzen_smu_pm(unsigned ver, const unsigned char *pm,
                          size_t pm_len, hw_smu_pm_t *out)
{
    if (!out)
        return -1;
    out->pkg_mw = out->cores_mw = out->soc_mw = -1;
    out->vdd_mv = out->soc_mv = -1;
    out->spl_w = out->sppt_w = out->fppt_w = out->tctl_lim_c = -1;
    out->valid_temps = out->valid_pwrs = out->valid_volts = 0;
    for (int i = 0; i < 16; i++) {
        out->core_temp_mc[i] = -1;
        out->core_pwr_mw[i] = -1;
        out->core_volt_mv[i] = -1;
    }
    if (!pm || ver != 0x00540208u)
        return -1;
    if (pm_len < 0x528u + 16u * sizeof(float))
        return -1;

    out->spl_w      = pm_read_lim_int(pm, 0x000u, 5.0f, 300.0f);
    out->fppt_w     = pm_read_lim_int(pm, 0x008u, 5.0f, 350.0f);
    out->sppt_w     = pm_read_lim_int(pm, 0x010u, 5.0f, 350.0f);
    out->tctl_lim_c = pm_read_lim_int(pm, 0x028u, 40.0f, 115.0f);

    out->cores_mw = pm_read_w_mw(pm, 0x050u, 500.0f);
    out->soc_mw   = pm_read_w_mw(pm, 0x054u, 200.0f);
    out->pkg_mw   = pm_read_w_mw(pm, 0x068u, 500.0f);
    out->vdd_mv   = pm_read_v_mv(pm, 0x0bcu);
    out->soc_mv   = pm_read_v_mv(pm, 0x0d0u);

    for (int i = 0; i < 16; i++) {
        int pw = pm_read_w_mw(pm, 0x4a8u + (size_t)i * sizeof(float), 100.0f);
        if (pw >= 0) {
            out->core_pwr_mw[i] = pw;
            out->valid_pwrs++;
        }
        int mv = pm_read_v_mv(pm, 0x4e8u + (size_t)i * sizeof(float));
        if (mv >= 0) {
            out->core_volt_mv[i] = mv;
            out->valid_volts++;
        }
        float f = 0.0f;
        memcpy(&f, pm + 0x528u + (size_t)i * sizeof(float), sizeof f);
        if (f > 0.0f && f < 150.0f) {
            out->core_temp_mc[i] = (int)(f * 1000.0f + 0.5f);
            out->valid_temps++;
        }
    }
    return 0;
}

int hw_parse_ryzen_smu_core_temps(unsigned ver, const unsigned char *pm,
                                  size_t pm_len, int *out_mc, int max_cores)
{
    if (!out_mc || max_cores <= 0)
        return 0;
    for (int i = 0; i < max_cores; i++)
        out_mc[i] = -1;
    hw_smu_pm_t parsed;
    if (hw_parse_ryzen_smu_pm(ver, pm, pm_len, &parsed) != 0)
        return 0;
    int n = max_cores < 16 ? max_cores : 16;
    int valid = 0;
    for (int i = 0; i < n; i++) {
        out_mc[i] = parsed.core_temp_mc[i];
        if (out_mc[i] >= 0)
            valid++;
    }
    return valid;
}

bool hw_mount_whole(const char *dev, const char *fs)
{
    if (!dev || !fs || !dev[0] || !fs[0])
        return false;
    if (strncmp(dev, "/dev/", 5) != 0)
        return false;
    if (!strncmp(dev, "/dev/loop", 9) || !strncmp(dev, "/dev/zram", 9))
        return false;
    if (!strcmp(fs, "squashfs"))
        return false;
    return true;
}

/* \040-style octal escapes of /proc/mounts field text, decoded in
 * place (\040 space, \011 tab, \012 newline, \134 backslash) */
static void mounts_unescape(char *s)
{
    char *w = s;
    for (const char *r = s; *r;) {
        if (r[0] == '\\' && r[1] >= '0' && r[1] <= '7' &&
            r[2] >= '0' && r[2] <= '7' && r[3] >= '0' && r[3] <= '7') {
            int v = (r[1] - '0') * 64 + (r[2] - '0') * 8 + (r[3] - '0');
            if (v > 0 && v < 256) {
                *w++ = (char)v;
                r += 4;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

int hw_parse_mounts(const char *text, hw_mount_t *out, int max, int *dupes)
{
    if (dupes)
        *dupes = 0;
    if (!text || !out || max <= 0)
        return 0;
    int n = 0, dup = 0;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        char dev[64], point[160], fs[16];
        if (sscanf(p, "%63s %159s %15s", dev, point, fs) == 3 &&
            hw_mount_whole(dev, fs)) {
            int seen = -1;
            for (int i = 0; i < n; i++) {
                if (!strcmp(out[i].dev, dev)) {
                    seen = i;
                    break;
                }
            }
            if (seen >= 0) {
                dup++;
            } else {
                mounts_unescape(point);
                snprintf(out[n].dev, sizeof out[n].dev, "%.23s", dev);
                snprintf(out[n].point, sizeof out[n].point, "%.71s", point);
                snprintf(out[n].fs, sizeof out[n].fs, "%.7s", fs);
                n++;
                if (n == max)
                    break;
            }
        }
        p = e ? e + 1 : NULL;
    }
    if (dupes)
        *dupes = dup;
    return n;
}

/* Counted network interfaces (hw_net_if_whole): cumulative byte
 * counters + operstate from sysfs. Rates are derived in the telemetry
 * sampler from the deltas — nothing is stored twice. */
/* amdgpu DRM device dir (the one exposing gpu_busy_percent) — found
 * once, then cached; card numbering can differ per boot */
static const char *amdgpu_dev_dir(void)
{
    static char s_dev[256];
    if (s_dev[0])
        return s_dev;
    glob_t g;
    if (glob("/sys/class/drm/card*/device/gpu_busy_percent",
             GLOB_NOSORT, NULL, &g) != 0)
        return NULL;
    if (g.gl_pathc > 0) {
        /* "<dir>/gpu_busy_percent" -> keep the device dir */
        size_t len = strlen(g.gl_pathv[0]) - strlen("gpu_busy_percent");
        if (len < sizeof s_dev) {
            memcpy(s_dev, g.gl_pathv[0], len);
            s_dev[len] = '\0';
        }
    }
    globfree(&g);
    return s_dev[0] ? s_dev : NULL;
}

static void read_net_ifs(hw_state_t *hw)
{
    hw->net_n = 0;
    hw->net_rx_tot = hw->net_tx_tot = -1;
    glob_t g;
    if (glob("/sys/class/net/*", GLOB_NOSORT, NULL, &g) != 0)
        return;
    char p[340], buf[32];
    long long rx = 0, tx = 0;
    for (size_t i = 0; i < g.gl_pathc && hw->net_n < HW_NET_IF_MAX; i++) {
        const char *name = strrchr(g.gl_pathv[i], '/');
        name = name ? name + 1 : g.gl_pathv[i];
        if (!hw_net_if_whole(name))
            continue;
        long long r = -1, t = -1;
        if (ut_path_join(p, sizeof p, g.gl_pathv[i],
                         "statistics/rx_bytes") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            r = strtoll(buf, NULL, 10);
        if (ut_path_join(p, sizeof p, g.gl_pathv[i],
                         "statistics/tx_bytes") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            t = strtoll(buf, NULL, 10);
        if (r < 0 || t < 0)
            continue;
        snprintf(hw->net_if[hw->net_n], sizeof hw->net_if[0], "%s", name);
        hw->net_up[hw->net_n] = false;
        if (ut_path_join(p, sizeof p, g.gl_pathv[i], "operstate") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            hw->net_up[hw->net_n] = !strncmp(buf, "up", 2);
        hw->net_rx[hw->net_n] = r;
        hw->net_tx[hw->net_n] = t;
        rx += r;
        tx += t;
        hw->net_n++;
    }
    globfree(&g);
    if (hw->net_n > 0) {
        hw->net_rx_tot = rx;
        hw->net_tx_tot = tx;
    }

    /* wifi link quality for the first counted iface present in
     * /proc/net/wireless — one proc read, no per-iface opens */
    hw->wifi_if[0] = '\0';
    hw->wifi_link_pct = -1;
    hw->wifi_level_dbm = 0;
    if (hw->net_n > 0) {
        char w[2048];
        if (ut_read_file_all("/proc/net/wireless", w, sizeof(w)) == 0) {
            for (int i = 0; i < hw->net_n; i++) {
                int link = -1, dbm = 0;
                if (hw_parse_wireless(w, hw->net_if[i], &link, &dbm) == 0 &&
                    link >= 0) {
                    snprintf(hw->wifi_if, sizeof(hw->wifi_if), "%s",
                             hw->net_if[i]);
                    int pct = link * 100 / 70;
                    hw->wifi_link_pct = pct > 100 ? 100 : pct;
                    hw->wifi_level_dbm = dbm;
                    break;
                }
            }
        }
    }
}

static void read_core_now(hw_state_t *hw, char *buf, size_t bufsize);
static void read_ryzen_smu_core_temps(hw_state_t *hw);

static void read_telem_extras(hw_state_t *hw)
{
    char base[256], buf[16384];
    long v;

    hw->load1 = -1;
    hw->load5 = hw->load15 = -1;
    if (ut_read_file("/proc/loadavg", buf, 64) == 0) {
        double l1 = -1, l5 = -1, l15 = -1;
        if (hw_parse_loadavg(buf, &l1, &l5, &l15) == 0) {
            hw->load1 = l1;
            hw->load5 = l5;
            hw->load15 = l15;
        }
    }

    /* PSI stalls: rootless, kernel-computed — absent (kernel built
     * without CONFIG_PSI) reads honest -1, nothing is fabricated */
    hw->psi_cpu = hw->psi_mem = hw->psi_io = -1;
    const struct { const char *path; double *out; } psi_files[] = {
        { "/proc/pressure/cpu", &hw->psi_cpu },
        { "/proc/pressure/memory", &hw->psi_mem },
        { "/proc/pressure/io", &hw->psi_io },
    };
    for (size_t i = 0; i < sizeof psi_files / sizeof psi_files[0]; i++) {
        if (ut_read_file_all(psi_files[i].path, buf, 512) == 0)
            hw_parse_psi(buf, psi_files[i].out);
    }

    hw->mem_total_mb = hw->mem_avail_mb = hw->mem_used_mb = -1;
    hw->swap_total_mb = hw->swap_used_mb = -1;
    if (ut_read_file_all("/proc/meminfo", buf, sizeof buf) == 0) {
        long kb;
        if (hw_parse_meminfo_kb(buf, "MemTotal", &kb) == 0)
            hw->mem_total_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "MemAvailable", &kb) == 0)
            hw->mem_avail_mb = (int)(kb / 1024);
        if (hw->mem_total_mb > 0 && hw->mem_avail_mb >= 0)
            hw->mem_used_mb = hw->mem_total_mb - hw->mem_avail_mb;
        if (hw_parse_meminfo_kb(buf, "SwapTotal", &kb) == 0)
            hw->swap_total_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "SwapFree", &kb) == 0 &&
            hw->swap_total_mb >= 0)
            hw->swap_used_mb = hw->swap_total_mb - (int)(kb / 1024);
    }

    hw->igpu_temp = hw->igpu_mhz = hw->igpu_mw = -1;
    hw->igpu_vddgfx_mv = hw->igpu_vddnb_mv = -1;
    hw->igpu_busy = -1;
    hw->igpu_dpm = hw->igpu_dpm_mhz = -1;
    hw->igpu_dpm_n = 0;
    int ig_ok = 0;
    if (cached_hwmon(hw->paths.amdgpu, "amdgpu", base, sizeof base) == 0) {
        if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000) {
            hw->igpu_temp = (int)(v / 1000);
            ig_ok = 1;
        }
        if (hwmon_read_int(base, "freq1_input", &v) == 0 && v > 0)
            hw->igpu_mhz = (int)(v / 1000000);
        if (hwmon_read_int(base, "power1_input", &v) == 0 && v >= 0)
            hw->igpu_mw = (int)(v / 1000);
        if (hwmon_read_int(base, "in0_input", &v) == 0 && v > 0)
            hw->igpu_vddgfx_mv = (int)v;
        if (hwmon_read_int(base, "in1_input", &v) == 0 && v > 0)
            hw->igpu_vddnb_mv = (int)v;
        if (!ig_ok && hw->igpu_mhz < 0 && hw->igpu_mw < 0)
            hw->paths.amdgpu[0] = '\0'; /* path gone: re-probe */
    }
    {
        const char *dev = amdgpu_dev_dir();
        if (dev) {
            char leaf[340];
            if (ut_path_join(leaf, sizeof leaf, dev, "gpu_busy_percent") == 0)
                hw->igpu_busy = ut_read_int(leaf);
            if (ut_path_join(leaf, sizeof leaf, dev, "pp_dpm_sclk") == 0) {
                char dp[512];
                if (ut_read_file_all(leaf, dp, sizeof dp) == 0)
                    hw_parse_pp_dpm(dp, &hw->igpu_dpm_n, &hw->igpu_dpm,
                                    &hw->igpu_dpm_mhz);
            }
            /* gpu_metrics: deliberately NOT read. Its u32@28 was
             * believed to be the gfx-rail power and shipped as watts
             * for a day — disproved live 2026-10-29 evening: the field
             * tracks gpu_busy_percent in hundredths of a percent
             * (tight-pair proof: 18/22 samples equal, load phase 11/12
             * within 5 points, pinned at 10000 = 100% busy). Dragon
             * Range reports NO live per-rail power in this blob —
             * amdgpu power1_input stays the only honest APU watts. */
        }
    }

    /* Tccd sensors: k10temp temp2..temp10 verified against their labels
     * ("Tccd1".."Tccd8") so a different chip layout never mislabels a sensor,
     * re-probed automatically if hwmon renumbers after suspend/resume. */
    hw->cpu_temp_ccd1 = hw->cpu_temp_ccd2 = -1;
    hw->cpu_temp_ccd1_mc = hw->cpu_temp_ccd2_mc = -1;
    static int s_ccd[2] = { -1, -1 };
    static char s_ccd_base[256];
    if (cached_hwmon(hw->paths.k10temp, "k10temp", base, sizeof base) == 0) {
        if (strcmp(s_ccd_base, base) != 0) {
            s_ccd[0] = s_ccd[1] = -1;
            int found = 0;
            char leaf[340], lbl[32], lname[24];
            for (int ch = 2; ch <= 10 && found < 2; ch++) {
                snprintf(lname, sizeof lname, "temp%d_label", ch);
                if (ut_path_join(leaf, sizeof leaf, base, lname) == 0 &&
                    ut_read_file(leaf, lbl, sizeof lbl) == 0 &&
                    hw_parse_tccd_label(lbl) > 0)
                    s_ccd[found++] = ch;
            }
            snprintf(s_ccd_base, sizeof s_ccd_base, "%s", base);
        }
        for (int i = 0; i < 2; i++) {
            if (s_ccd[i] > 0) {
                char name[24];
                snprintf(name, sizeof name, "temp%d_input", s_ccd[i]);
                if (hwmon_read_int(base, name, &v) == 0 && v > 0 && v < 150000) {
                    if (i == 0) {
                        hw->cpu_temp_ccd1 = (int)(v / 1000);
                        hw->cpu_temp_ccd1_mc = (int)v;
                    } else {
                        hw->cpu_temp_ccd2 = (int)(v / 1000);
                        hw->cpu_temp_ccd2_mc = (int)v;
                    }
                }
            }
        }
    }

    hw->ram_temp_n = 0;
    hw->ram_thresh_max = hw->ram_thresh_crit = -1;
    hw->ram_alarm = 0;
    for (int i = 0; i < 2; i++) {
        char *cache = i == 0 ? hw->paths.ram0 : hw->paths.ram1;
        if (cached_hwmon_nth(cache, "spd5118", i, base, sizeof base) == 0) {
            if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000)
                hw->ram_temp[hw->ram_temp_n++] = (int)(v / 1000);
            else {
                cache[0] = '\0';
                continue;
            }
            long t;
            if (hwmon_read_int(base, "temp1_max", &t) == 0 && t > 0)
                hw->ram_thresh_max = (int)(t / 1000);
            if (hwmon_read_int(base, "temp1_crit", &t) == 0 && t > 0)
                hw->ram_thresh_crit = (int)(t / 1000);
            /* alarm flags are 0/1 in sysfs; a failed read is "off" */
            if (hwmon_read_int(base, "temp1_max_alarm", &t) == 0 && t == 1)
                hw->ram_alarm |= 1 << i;
        } else
            cache[0] = '\0';
    }

    hw->nvme_temp_n = 0;
    hw->nvme_sensor_max[0] = hw->nvme_sensor_max[1] = -1;
    for (int i = 0; i < 2; i++) {
        char *cache = i == 0 ? hw->paths.nvme0 : hw->paths.nvme1;
        if (cached_hwmon_nth(cache, "nvme", i, base, sizeof base) == 0) {
            if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000)
                hw->nvme_temp[hw->nvme_temp_n++] = (int)(v / 1000);
            else {
                cache[0] = '\0';
                continue;
            }
            /* Sensor 1/2 (temp2/temp3): the components can run hotter
             * than the composite — keep the hottest for the detail */
            int mx = -1;
            if (hwmon_read_int(base, "temp2_input", &v) == 0 && v > 0 && v < 150000)
                mx = (int)(v / 1000);
            if (hwmon_read_int(base, "temp3_input", &v) == 0 && v > 0 && v < 150000) {
                int t3 = (int)(v / 1000);
                if (t3 > mx)
                    mx = t3;
            }
            hw->nvme_sensor_max[hw->nvme_temp_n - 1] = mx;
        } else
            cache[0] = '\0';
    }

    hw->disk_rd_sectors = hw->disk_wr_sectors = -1;
    if (ut_read_file_all("/proc/diskstats", buf, sizeof buf) == 0) {
        long long rd, wr;
        hw_parse_diskstats(buf, &rd, &wr);
        hw->disk_rd_sectors = rd;
        hw->disk_wr_sectors = wr;
    }

    hw->fs_used_mb = hw->fs_total_mb = -1;
    hw->fs_avail_mb = -1;
    struct statvfs st;
    if (statvfs("/", &st) == 0 && st.f_frsize > 0 && st.f_blocks > 0) {
        hw->fs_total_mb =
            (int)((long long)st.f_blocks * st.f_frsize / (1024 * 1024));
        hw->fs_used_mb = (int)((long long)(st.f_blocks - st.f_bfree) *
                               st.f_frsize / (1024 * 1024));
        hw->fs_avail_mb =
            (int)((long long)st.f_bavail * st.f_frsize / (1024 * 1024));
    }

    /* whole-disk mounts from /proc/self/mounts (one row per device —
     * btrfs subvolumes deduped); statvfs per mount for live usage.
     * used = blocks-bfree (root reserve included), avail = bavail —
     * the df basis: pct = used / (used + avail) */
    hw->mnt_n = 0;
    hw->mnt_dupes = 0;
    if (ut_read_file_all("/proc/self/mounts", buf, sizeof(buf)) == 0) {
        hw_mount_t m[HW_MOUNT_MAX];
        int dup = 0;
        int n = hw_parse_mounts(buf, m, HW_MOUNT_MAX, &dup);
        for (int i = 0; i < n; i++) {
            struct statvfs ms;
            if (statvfs(m[i].point, &ms) != 0 || ms.f_frsize == 0 ||
                ms.f_blocks == 0)
                continue;
            hw->mnt[hw->mnt_n] = m[i];
            hw->mnt_total_mb[hw->mnt_n] =
                (int)((long long)ms.f_blocks * ms.f_frsize / (1024 * 1024));
            hw->mnt_used_mb[hw->mnt_n] =
                (int)((long long)(ms.f_blocks - ms.f_bfree) * ms.f_frsize /
                      (1024 * 1024));
            hw->mnt_avail_mb[hw->mnt_n] =
                (int)((long long)ms.f_bavail * ms.f_frsize / (1024 * 1024));
            hw->mnt_n++;
        }
        hw->mnt_dupes = dup;
    }

    read_pd_ports(hw);
    read_net_ifs(hw);
    read_core_now(hw, buf, sizeof buf);
    read_ryzen_smu_core_temps(hw);
}

/* Optional rootless per-core temperature reader via ryzen_smu DKMS driver
 * (/sys/kernel/ryzen_smu_drv/pm_table, mode 0444). When the module is absent,
 * re-probes at most once every 5 s so fast polls stay zero-overhead. */
static ssize_t read_bin_file(const char *path, unsigned char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t got = 0;
    while (got < cap) {
        ssize_t n = read(fd, buf + got, cap - got);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        got += (size_t)n;
    }
    close(fd);
    return (ssize_t)got;
}

int hw_smu_mp1_rsp(void)
{
    unsigned char rb[8];
    if (read_bin_file("/sys/kernel/ryzen_smu_drv/mp1_smu_cmd", rb, sizeof rb) < 4)
        return -1;
    uint32_t rsp = 0;
    memcpy(&rsp, rb, sizeof rsp);
    return (int)(rsp & 0x7fffffffu);
}

int hw_smu_limits_read_live(int *spl_w, int *sppt_w, int *fppt_w,
                            int *tctl_c)
{
    if (spl_w)  *spl_w  = -1;
    if (sppt_w) *sppt_w = -1;
    if (fppt_w) *fppt_w = -1;
    if (tctl_c) *tctl_c = -1;

    unsigned char vb[8];
    if (read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table_version",
                      vb, sizeof vb) < 4)
        return -1;
    uint32_t ver = 0;
    memcpy(&ver, vb, sizeof ver);
    if (!hw_ryzen_smu_ver_supported((unsigned)ver))
        return -1;

    unsigned char pm[4096];
    ssize_t n = read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table",
                              pm, sizeof pm);
    if (n <= 0)
        return -1;

    hw_smu_pm_t parsed;
    if (hw_parse_ryzen_smu_pm((unsigned)ver, pm, (size_t)n, &parsed) != 0)
        return -1;

    if (spl_w)  *spl_w  = parsed.spl_w;
    if (sppt_w) *sppt_w = parsed.sppt_w;
    if (fppt_w) *fppt_w = parsed.fppt_w;
    if (tctl_c) *tctl_c = parsed.tctl_lim_c;
    return 0;
}

static void read_ryzen_smu_core_temps(hw_state_t *hw)
{
    static unsigned s_ver;
    static long s_retry_ms;

    hw->has_core_temp = false;
    hw->has_core_pwr = false;
    hw->has_core_volt = false;
    hw->cpu_pkg_mw = hw->cpu_cores_mw = hw->cpu_soc_mw = -1;
    hw->cpu_vdd_mv = hw->cpu_soc_mv = -1;
    hw->ryzen_smu_pm_ver = s_ver;
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        hw->core_temp_mc[i] = -1;
        hw->core_pwr_mw[i] = -1;
        hw->core_volt_mv[i] = -1;
    }
    if (hw->core_n <= 0)
        return;

    if (s_ver == 0) {
        long now = ut_mono_ms();
        if (s_retry_ms > 0 && now - s_retry_ms < 5000)
            return;
        s_retry_ms = now;
        unsigned char vb[8];
        if (read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table_version",
                          vb, sizeof vb) < 4)
            return;
        uint32_t v = 0;
        memcpy(&v, vb, sizeof v);
        if (v == 0)
            return;
        s_ver = (unsigned)v;
        hw->ryzen_smu_pm_ver = s_ver;
    }

    /* Skip the SMU DRAM transfer completely on unknown PM table versions */
    if (!hw_ryzen_smu_ver_supported(s_ver))
        return;

    unsigned char pm[4096];
    ssize_t n = read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table",
                              pm, sizeof pm);
    if (n <= 0) {
        s_ver = 0; /* module unloaded or gone: re-probe later */
        hw->ryzen_smu_pm_ver = 0;
        hw->smu_limits_live = false;
        s_retry_ms = ut_mono_ms();
        return;
    }

    hw_smu_pm_t parsed;
    if (hw_parse_ryzen_smu_pm(s_ver, pm, (size_t)n, &parsed) != 0)
        return;

    hw->cpu_pkg_mw = parsed.pkg_mw;
    hw->cpu_cores_mw = parsed.cores_mw;
    hw->cpu_soc_mw = parsed.soc_mw;
    hw->cpu_vdd_mv = parsed.vdd_mv;
    hw->cpu_soc_mv = parsed.soc_mv;

    if (parsed.spl_w > 0 && parsed.sppt_w > 0 && parsed.fppt_w > 0) {
        hw->ppt_spl = parsed.spl_w;
        hw->ppt_sppt = parsed.sppt_w;
        hw->ppt_fppt = parsed.fppt_w;
        hw->smu_limits_live = true;
    }
    if (parsed.tctl_lim_c > 0) {
        hw->cpu_temp_lim = parsed.tctl_lim_c;
        hw->smu_limits_live = true;
    }

    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        int cid = hw->core_phys[i];
        if (cid >= 0 && cid < 16) {
            if (parsed.core_temp_mc[cid] >= 0) {
                hw->core_temp_mc[i] = parsed.core_temp_mc[cid];
                hw->has_core_temp = true;
            }
            if (parsed.core_pwr_mw[cid] >= 0) {
                hw->core_pwr_mw[i] = parsed.core_pwr_mw[cid];
                hw->has_core_pwr = true;
            }
            if (parsed.core_volt_mv[cid] >= 0) {
                hw->core_volt_mv[i] = parsed.core_volt_mv[cid];
                hw->has_core_volt = true;
            }
        }
    }
}

/* Per-core NOW telemetry. Utilisation = /proc/stat jiffy deltas between
 * fast polls (the total delta is itself the elapsed time — no wall
 * clock), the SMT pair merged by max; the live clock is amd-pstate's
 * measured cpuinfo_avg_freq, falling back to scaling_cur_freq (both
 * nodes were observed to briefly vanish after policy transitions —
 * an unknown tick honestly reads "--"). The first pass only primes the
 * counters, so a fresh ctron shows "--" until the second poll. */
static void read_core_now(hw_state_t *hw, char *buf, size_t bufsize)
{
    static long long s_busy[HW_CPU_MAX], s_total[HW_CPU_MAX];
    static bool s_primed;
    hw->busiest_util = -1;
    if (hw->core_n <= 0)
        return;
    if (!s_primed) {
        for (int k = 0; k < HW_CPU_MAX; k++)
            s_busy[k] = s_total[k] = -1;
    }
    long long busy[HW_CPU_MAX], total[HW_CPU_MAX];
    for (int k = 0; k < HW_CPU_MAX; k++)
        busy[k] = total[k] = -1;
    int n = 0;
    if (ut_read_file_all("/proc/stat", buf, bufsize) == 0)
        n = hw_parse_cpu_stat(buf, busy, total, HW_CPU_MAX);
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        hw->core_util[i] = -1;
        hw->core_mhz[i] = -1;
        int t1 = hw->core_cpu[i], t2 = hw->core_sib[i];
        if (s_primed && t1 >= 0 && t1 < n && t1 < HW_CPU_MAX) {
            int u = -1;
            if (busy[t1] >= 0 && s_busy[t1] >= 0) {
                long long db = busy[t1] - s_busy[t1];
                long long dt = total[t1] - s_total[t1];
                if (db >= 0 && dt > 0)
                    u = (int)(db * 100 / dt > 100 ? 100 : db * 100 / dt);
            }
            if (t2 >= 0 && t2 < n && t2 < HW_CPU_MAX &&
                busy[t2] >= 0 && s_busy[t2] >= 0) {
                long long db2 = busy[t2] - s_busy[t2];
                long long dt2 = total[t2] - s_total[t2];
                if (db2 >= 0 && dt2 > 0) {
                    int u2 = (int)(db2 * 100 / dt2 > 100
                                       ? 100 : db2 * 100 / dt2);
                    if (u2 > u)
                        u = u2;
                }
            }
            hw->core_util[i] = u;
            if (u > hw->busiest_util)
                hw->busiest_util = u;
        }
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_avg_freq", t1);
        int khz = ut_read_int(p);
        if (khz <= 0) {
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq",
                     t1);
            khz = ut_read_int(p);
        }
        if (khz > 0)
            hw->core_mhz[i] = khz / 1000;
    }
    if (n > 0) {
        for (int k = 0; k < HW_CPU_MAX; k++) {
            s_busy[k] = k < n ? busy[k] : -1;
            s_total[k] = k < n ? total[k] : -1;
        }
        s_primed = true;
    }
}

/* ---- profile / epp / kbd reads --------------------------------------- */

static void read_profile(hw_state_t *hw)
{
    char buf[128] = {0};
    if (ut_read_file("/sys/firmware/acpi/platform_profile", buf, sizeof(buf)) == 0) {
        if (strstr(buf, "quiet"))          { hw->profile = HW_QUIET; return; }
        if (strstr(buf, "balanced"))       { hw->profile = HW_BALANCED; return; }
        if (strstr(buf, "performance"))    { hw->profile = HW_PERFORMANCE; return; }
    }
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
                     buf, sizeof(buf)) != 0)
        return;
    int e = hw_epp_from_name(buf);
    if (e >= 0)
        hw->epp = (hw_epp_t)e;
}

static void read_kbd(hw_state_t *hw)
{
    int v = ut_read_int("/sys/class/leds/asus::kbd_backlight/brightness");
    if (v >= 0 && v < HW_KBD_COUNT)
        hw->kbd = (hw_kbd_t)v;
}

/* ---- TUF AURA keyboard (asusd) ---------------------------------------- */

#define AURA_BUS   "xyz.ljones.Asusd"
#define AURA_OBJ   "/xyz/ljones/aura/tuf"
#define AURA_IFACE "xyz.ljones.Aura"
#define AURA_RON   "/etc/asusd/aura_tuf.ron"

/* ASCII-only helper: mode names in asusd's file are always ASCII, while
 * isalnum() follows the TUI's locale */
static bool asc_word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

int hw_aura_dbus_parse(const char *out, int *mode, int *zone, int *rgb)
{
    if (mode) *mode = -1;
    if (zone) *zone = -1;
    if (rgb)  *rgb = -1;
    if (!out)
        return -1;
    int m, z, r, g, b;
    /* signature word, then: mode zone r g b r g b "speed" "direction" */
    if (sscanf(out, "%*s %d %d %d %d %d", &m, &z, &r, &g, &b) != 5)
        return -1;
    if (m < 0 || m > 255 || z < 0 || z > 255 ||
        r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255)
        return -1;
    if (mode) *mode = m;
    if (zone) *zone = z;
    if (rgb)  *rgb = (r << 16) | (g << 8) | b;
    return 0;
}

int hw_aura_modes_parse(const char *out, int *ids, int max)
{
    if (!out || !ids || max <= 0)
        return -1;
    const char *p = out;
    while (*p == ' ' || *p == '\t') p++;
    while (*p && *p != ' ' && *p != '\t') p++;          /* signature */
    while (*p == ' ' || *p == '\t') p++;
    if (!*p)
        return -1;
    long n = strtol(p, (char **)&p, 10);                /* element count */
    if (n < 0 || n > max)
        return -1;
    int got = 0;
    for (long i = 0; i < n; i++) {
        while (*p == ' ' || *p == '\t') p++;
        char *end;
        long v = strtol(p, &end, 10);
        if (end == p || v < 0 || v > 255)
            return -1;
        ids[got++] = (int)v;
        p = end;
    }
    return got;
}

/* r/g/b inside "( r: 0, g: 255, b: 255, )" */
static int ron_component(const char *p, const char *end, char label)
{
    for (; p + 1 < end; p++) {
        if (p[0] != label || p[1] != ':')
            continue;
        p += 2;
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
        if (p >= end || *p < '0' || *p > '9')
            return -1;
        int v = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            if (v > 9999)
                return -1;
            p++;
        }
        return v <= 255 ? v : -1;
    }
    return -1;
}

int hw_aura_ron_parse(const char *text, int *mode, int *rgb)
{
    if (mode) *mode = -1;
    if (rgb)  *rgb = -1;
    if (!text)
        return -1;

    const char *p = strstr(text, "current_mode");
    if (!p)
        return -1;
    p = strchr(p, ':');
    if (!p)
        return -1;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '"' || *p == '\'')
        p++;
    size_t n = 0;
    while (p[n] && asc_word(p[n]) && n < 31)
        n++;
    if (n == 0)
        return -1;
    char name[32];
    memcpy(name, p, n);
    name[n] = '\0';

    static const char *const KNOWN[] = {
        "Static", "Breathe", "RainbowCycle", "RainbowWave", "Pulse",
        "Stars", "Rain", "Highlight", "Laser", "Ripple", "Comet", "Flash"
    };
    int kind = -1;
    for (size_t i = 0; i < sizeof(KNOWN) / sizeof(KNOWN[0]); i++) {
        if (ut_ascii_ieq(name, KNOWN[i])) {
            kind = (i == 0) ? HW_AURA_MODE_STATIC : 1;
            break;
        }
    }
    if (kind < 0)
        return -1;
    if (mode)
        *mode = kind;

    /* the colour lives in that mode's builtin block: "<Name>: ( ... )" */
    const char *from = strstr(text, "builtins");
    if (!from)
        return 0;
    char key[40];
    snprintf(key, sizeof(key), "%s: (", name);
    const char *b = strstr(from, key);
    if (!b) {
        snprintf(key, sizeof(key), "\"%s\": (", name);
        b = strstr(from, key);
    }
    if (!b)
        return 0;
    b = strchr(b, '(');
    int depth = 0;
    const char *e = b;
    for (; *e; e++) {
        if (*e == '(') {
            depth++;
        } else if (*e == ')' && --depth == 0) {
            break;
        }
    }
    if (!*e)
        return 0;
    const char *c1 = b;
    while (c1 + 7 < e && strncmp(c1, "colour1", 7) != 0)
        c1++;
    if (c1 + 7 >= e)
        return 0;
    int r = ron_component(c1, e, 'r');
    int g = ron_component(c1, e, 'g');
    int bl = ron_component(c1, e, 'b');
    if (r >= 0 && g >= 0 && bl >= 0 && rgb)
        *rgb = (r << 16) | (g << 8) | bl;
    return 0;
}

const char *hw_aura_mode_label(int mode, char *out, size_t n)
{
    if (mode == HW_AURA_MODE_STATIC)
        snprintf(out, n, "static");
    else if (mode == HW_AURA_MODE_NONSTATIC)
        snprintf(out, n, "non-static");
    else if (mode >= 0)
        snprintf(out, n, "mode %d", mode);
    else
        snprintf(out, n, "--");
    return out;
}

bool hw_aura_static_only(const hw_state_t *hw)
{
    return hw && hw->has_aura && hw->aura_mode_n == 1 &&
           hw->aura_modes[0] == HW_AURA_MODE_STATIC;
}

const char *hw_aura_effects_label(const hw_state_t *hw, char *out, size_t n)
{
    if (!hw || hw->aura_mode_n <= 0) {
        snprintf(out, n, "--");
    } else if (hw_aura_static_only(hw)) {
        snprintf(out, n, "static only");
    } else {
        int others = hw->aura_mode_n;
        for (int i = 0; i < hw->aura_mode_n; i++)
            if (hw->aura_modes[i] == HW_AURA_MODE_STATIC)
                others--;
        snprintf(out, n, "static + %d", others);
    }
    return out;
}

int hw_aura_read_live(int *mode, int *rgb)
{
    if (mode) *mode = -1;
    if (rgb)  *rgb = -1;
    char out[192] = {0};
    const char *av[] = {
        "busctl", "get-property", AURA_BUS, AURA_OBJ, AURA_IFACE,
        "LedModeData", NULL
    };
    if (ut_exec_argv_raw(av, out, sizeof(out)) != 0)
        return -1;
    return hw_aura_dbus_parse(out, mode, NULL, rgb);
}

void hw_aura_read(hw_state_t *hw)
{
    int mode = -1, rgb = -1;
    if (db_up()) {
        /* the daemon is the keyboard's only writer while it is up: what
         * asusd remembers is not what the LEDs show */
        hw->aura_mode = -1;
        hw->aura_rgb = -1;
        return;
    }
    if (hw_aura_read_live(&mode, &rgb) == 0) {
        hw->has_aura = true;
    } else {
        char buf[8192];
        if (ut_read_file_all(AURA_RON, buf, sizeof(buf)) == 0) {
            hw->has_aura = true;
            hw_aura_ron_parse(buf, &mode, &rgb);
            if (mode == 1)
                mode = HW_AURA_MODE_NONSTATIC;
        }
    }
    hw->aura_mode = mode;
    hw->aura_rgb = rgb;
}

/* ---- init ------------------------------------------------------------- */

static void cpu_limits_sweep(hw_state_t *hw, bool full);

/* Some ASUS firmware repeats the board name in DMI product_name
 * ("ASUS TUF Gaming A16 FA608PP_FA608PP"); collapse the duplicated
 * trailing token. Pure, unit-tested. */
void hw_sanitize_model(const char *in, char *out, size_t n)
{
    snprintf(out, n, "%s", in);
    char *last = strrchr(out, '_');
    if (!last || !last[1])
        return;
    size_t rem = (size_t)(last - out);
    size_t tl = strlen(last + 1);
    if (rem < tl)
        return;
    const char *prev = out + rem - tl;
    if (memcmp(prev, last + 1, tl) != 0)
        return;
    /* the earlier copy must be a whole word, not mid-token */
    if (prev > out && prev[-1] != ' ' && prev[-1] != '_')
        return;
    *last = '\0';
}

void hw_init(hw_state_t *hw)
{
    memset(hw, 0, sizeof(*hw));
    hw->cpu_temp = -1;
    hw->cpu_temp_mc = -1;
    hw->gpu_temp = -1;
    hw->rpm_cpu = -1;
    hw->rpm_gpu = -1;
    hw->bat_pct = -1;
    hw->bat_health = -1;
    hw->bat_v_mv = -1;
    hw->bat_a_ma = -1;
    hw->nv_boost = -1;
    hw->nv_temp = -1;
    hw->cpu_temp_lim = -1;
    hw->smu_codename = -1;
    hw->smu_mp1_ver = -1;
    hw->asusd_ac = -2;   /* unknown until asusd.ron is parsed */
    hw->asusd_bat = -2;
    hw->load1 = hw->load5 = hw->load15 = -1;
    hw->psi_cpu = hw->psi_mem = hw->psi_io = -1;
    hw->mem_total_mb = hw->mem_avail_mb = hw->mem_used_mb = -1;
    hw->swap_total_mb = hw->swap_used_mb = -1;
    hw->wifi_link_pct = -1;
    hw->wifi_level_dbm = 0; /* 0 = unknown; valid dBm values are negative */
    hw->igpu_temp = hw->igpu_mhz = hw->igpu_mw = -1;
    hw->igpu_vddgfx_mv = hw->igpu_vddnb_mv = -1;
    hw->igpu_busy = -1;
    hw->igpu_dpm = hw->igpu_dpm_mhz = -1;
    hw->cpu_temp_ccd1 = hw->cpu_temp_ccd2 = -1;
    hw->cpu_temp_ccd1_mc = hw->cpu_temp_ccd2_mc = -1;
    hw->ram_thresh_max = hw->ram_thresh_crit = -1;
    hw->nvme_sensor_max[0] = hw->nvme_sensor_max[1] = -1;
    hw->gpu_mw = hw->gpu_mhz = hw->gpu_util = -1;
    hw->gpu_vram_used_mb = hw->gpu_vram_total_mb = -1;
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

    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "model name", 10) == 0) {
                char *colon = strchr(line, ':');
                if (colon) {
                    colon++;
                    while (*colon == ' ' || *colon == '\t')
                        colon++;
                    colon[strcspn(colon, "\r\n")] = '\0';
                    snprintf(hw->cpu, sizeof(hw->cpu), "%s", colon);
                }
                break;
            }
        }
        fclose(f);
    }
    if (!hw->cpu[0])
        snprintf(hw->cpu, sizeof(hw->cpu), "Unknown CPU");

    hw->has_asusctl    = ut_have_cmd("asusctl");
    hw->has_armoury    = ut_path_exists("/sys/class/firmware-attributes/asus-armoury");
    hw->has_nvidia_smi = ut_have_cmd("nvidia-smi");
    hw->has_kbd_led    = ut_path_exists("/sys/class/leds/asus::kbd_backlight/brightness");

    /* PPT write interface (probe, no sudo): official armoury attribute
     * first; next native ryzen_smu MP1 mailbox when loaded on supported
     * silicon (kernel amd_smu_mutex + live pm_table read-back, no external
     * binary needed); then ryzenadj fallback; else legacy nb-wmi. */
    hw->ppt_mode = HW_PPT_LEGACY;
    hw->smu_codename = ut_read_int("/sys/kernel/ryzen_smu_drv/codename");
    hw->smu_mp1_ver  = ut_read_int("/sys/kernel/ryzen_smu_drv/mp1_if_version");
    {
        char probe[32];
        unsigned op_spl, op_sppt, op_fppt, op_tctl;
        if (hw_armoury_read("ppt_pl1_spl", probe, sizeof(probe)) == 0 &&
            probe[0])
            hw->ppt_mode = HW_PPT_ARMOURY;
        else if (ut_path_exists("/sys/kernel/ryzen_smu_drv/mp1_smu_cmd") &&
                 ut_path_exists("/sys/kernel/ryzen_smu_drv/smu_args") &&
                 hw_ryzen_smu_mp1_ops(hw->smu_codename, hw->smu_mp1_ver,
                                      &op_spl, &op_sppt, &op_fppt,
                                      &op_tctl) == 0)
            hw->ppt_mode = HW_PPT_RYZEN_SMU;
        else if (ut_have_cmd("ryzenadj"))
            hw->ppt_mode = HW_PPT_RYZENADJ;
    }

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
    cpu_limits_sweep(hw, true);
    for (int i = 0; i < HW_CPU_MAX; i++) {
        hw->core_util[i] = hw->core_mhz[i] = -1;
        hw->core_temp_mc[i] = hw->core_pwr_mw[i] = hw->core_volt_mv[i] = -1;
    }
    hw->has_core_temp = false;
    hw->has_core_pwr = false;
    hw->has_core_volt = false;
    hw->cpu_pkg_mw = hw->cpu_cores_mw = hw->cpu_soc_mw = -1;
    hw->cpu_vdd_mv = hw->cpu_soc_mv = -1;
    hw->busiest_util = -1;
    hw_topology_build(hw);
    read_ryzen_smu_core_temps(hw);

    fan_hwmon_read(hw);
    hw->fan_cpu_stock = hw->fan_cpu;
    hw->fan_gpu_stock = hw->fan_gpu;

    if (!hw->smu_limits_live) {
        hw->ppt_spl  = ppt_from_node("ppt_pl1_spl");
        hw->ppt_sppt = ppt_from_node("ppt_pl2_sppt");
        hw->ppt_fppt = ppt_from_node("ppt_fppt");
    }
    /* rule 3: without the armoury attribute the nb-wmi node is the
     * driver's cache (defaults 5 W / 75 °C until written), not a read */
    {
        char nvp[32];
        /* legacy = no armoury attribute AND the nb-wmi node exists; with
         * neither there is nothing to write, so no "until written" note */
        hw->nv_boost_legacy =
            hw_armoury_read("nv_dynamic_boost", nvp, sizeof nvp) != 0 &&
            ut_path_exists("/sys/devices/platform/asus-nb-wmi/nv_dynamic_boost");
        hw->nv_temp_legacy =
            hw_armoury_read("nv_temp_target", nvp, sizeof nvp) != 0 &&
            ut_path_exists("/sys/devices/platform/asus-nb-wmi/nv_temp_target");
    }
    int v = hw->nv_boost_legacy ? -1 : nbwmi_read("nv_dynamic_boost");
    hw->nv_boost = (v >= 5 && v <= 90) ? v : -1;
    v = hw->nv_temp_legacy ? -1 : nbwmi_read("nv_temp_target");
    hw->nv_temp = (v >= 70 && v <= 95) ? v : -1;
    hw->panel_od = (nbwmi_read("panel_od") == 1);
    hw->cpu_boost = hw_cpu_boost_read_live(hw, NULL);

    /* GPU hardware clock ceiling — read once, it is a fixed property */
    if (hw->has_nvidia_smi) {
        char out[64] = {0};
        const char *q[] = { "nvidia-smi", "--query-gpu=clocks.max.graphics",
                            "--format=csv,noheader,nounits", NULL };
        if (ut_exec_argv(q, out, sizeof(out)) == 0) {
            int m = atoi(out);
            if (m > 0 && m < 8192)
                hw->gpu_mhz_max = m;
        }
    }

    read_profile(hw);
    read_epp(hw);
    read_kbd(hw);

    /* TUF aura: the supported effects are a fixed property of the
     * keyboard, read once; the live mode/colour follow in hw_refresh_live */
    hw->aura_mode = -1;
    hw->aura_rgb = -1;
    if (hw->has_asusctl) {
        char out[256] = {0};
        const char *av[] = {
            "busctl", "get-property", AURA_BUS, AURA_OBJ, AURA_IFACE,
            "SupportedBasicModes", NULL
        };
        if (ut_exec_argv_raw(av, out, sizeof(out)) == 0) {
            int n = hw_aura_modes_parse(out, hw->aura_modes, AURA_MODES_MAX);
            hw->aura_mode_n = n > 0 ? n : 0;
        }
    }
    hw_aura_read(hw);

    /* display */
    const display_ops_t *d = display_get();
    if (d) {
        hw->hz_cur = d->current_hz();
        hw->hz_count = d->modes_hz(hw->hz_modes, HZ_MAX_MODES);
    }

    fan_preset_set_board(hw->model);
    ut_log("hw init: %s", hw->model);
}

/* ---- fast poll -------------------------------------------------------- */

/* amd-pstate re-negotiates per-core ceilings with the firmware and they
 * move on their own (battery, thermals, CPPC re-evaluation — observed
 * 2401↔5386 MHz within seconds, per core). Take the widest window
 * across policies so one clamped core (often cpu0, the only one we
 * used to read) does not cap the display and the staging clamps. */
/* Parse a CPU list like "0-31" or "0-15,32-47" into ids (capped at
 * max). Returns the count, or 0 when nothing parsed. Pure — tested. */
int hw_cpu_list_parse(const char *s, int *ids, int max)
{
    if (!s || !ids || max <= 0)
        return 0;
    int n = 0;
    while (*s && n < max) {
        int lo, hi;
        if (sscanf(s, "%d-%d", &lo, &hi) == 2 && lo <= hi) {
            for (int i = lo; i <= hi && n < max; i++)
                ids[n++] = i;
        } else if (sscanf(s, "%d", &lo) == 1) {
            ids[n++] = lo;
        } else {
            break;
        }
        while (*s && *s != ',')
            s++;
        if (*s == ',')
            s++;
    }
    return n;
}

static int cpu_present_ids(int *ids, int max)
{
    char buf[128];
    if (ut_read_file("/sys/devices/system/cpu/present", buf, sizeof(buf)) != 0)
        return 0;
    return hw_cpu_list_parse(buf, ids, max);
}

/* The static column of the sweep (`present` + cpuinfo_min/max_freq)
 * is effectively constant while running — cpuinfo_max moves only on
 * profile transitions — and re-reading all of it every 250 ms poll
 * was the bulk of the fast path (48 of ~69 reads). full=true re-reads
 * it (init, hw_refresh_live, and every >=5 s in the fast poll); the
 * per-tick dynamic pass touches only scaling_max_freq. */
#define SWEEP_STATIC_MS 5000
static long s_sweep_last_full_ms;

static void cpu_limits_sweep(hw_state_t *hw, bool full)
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
        s_sweep_last_full_ms = ut_mono_ms();
    }
    int min_khz = 0, max_khz = 0, lim_khz = 0;
    for (int c = 0; c < hw->cpu_n; c++) {
        char p[96];
        int v;
        int i = hw->cpu_ids[c];
        if (full) {
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", i);
            v = ut_read_int(p);
            if (v > 0 && (min_khz == 0 || v < min_khz))
                min_khz = v;
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
            v = ut_read_int(p);
            if (v > max_khz)
                max_khz = v;
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/amd_pstate_max_freq", i);
            v = ut_read_int(p);
            if (v > max_khz)
                max_khz = v;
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

bool hw_eval_cpu_boost(int global_boost, int per_cpu_seen, int per_cpu_on)
{
    if (global_boost == 0)
        return false;
    if (per_cpu_seen > 0)
        return per_cpu_on == per_cpu_seen;
    return global_boost > 0;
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
    if (known_out)
        *known_out = (g >= 0 || seen > 0);
    return hw_eval_cpu_boost(g, seen, on);
}

bool hw_cpu_present(const hw_state_t *hw, int id)
{
    if (!hw || id < 0)
        return false;
    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++)
        if (hw->cpu_ids[c] == id)
            return true;
    return false;
}

int hw_cpu_to_core(const hw_state_t *hw, int cpu_id)
{
    if (!hw || hw->topo_odd || hw->core_n <= 0 || cpu_id < 0)
        return -1;
    for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
        if (hw->core_cpu[k] == cpu_id ||
            (hw->core_sib[k] >= 0 && hw->core_sib[k] == cpu_id))
            return k;
    }
    return -1;
}

int hw_cpu_canonical(const hw_state_t *hw, int cpu_id)
{
    int k = hw_cpu_to_core(hw, cpu_id);
    return k >= 0 ? hw->core_cpu[k] : cpu_id;
}

int hw_cpu_sibling(const hw_state_t *hw, int cpu_id)
{
    int k = hw_cpu_to_core(hw, cpu_id);
    if (k < 0)
        return -1;
    return cpu_id == hw->core_cpu[k] ? hw->core_sib[k] : hw->core_cpu[k];
}

static void fp_append(char *out, size_t n, size_t *off, const char *fmt, ...)
{
    if (!out || n == 0 || *off + 1 >= n)
        return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *off, n - *off, fmt, ap);
    va_end(ap);
    if (w > 0) {
        size_t adv = (size_t)w;
        *off = (*off + adv < n) ? (*off + adv) : (n - 1);
    }
}

void hw_topology_fingerprint(const hw_state_t *hw, char *out, size_t n)
{
    if (!out || n == 0)
        return;
    out[0] = '\0';
    if (!hw || hw->cpu_n <= 0)
        return;

    int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
    int ids[HW_CPU_MAX];
    for (int i = 0; i < ncpus; i++)
        ids[i] = hw->cpu_ids[i];
    /* insertion sort so non-sorted synthetic test arrays stay canonical */
    for (int i = 1; i < ncpus; i++) {
        int v = ids[i], j = i - 1;
        while (j >= 0 && ids[j] > v) {
            ids[j + 1] = ids[j];
            j--;
        }
        ids[j + 1] = v;
    }
    bool non_contig = false;
    for (int i = 0; i < ncpus; i++) {
        if (ids[i] != i) {
            non_contig = true;
            break;
        }
    }

    size_t off = 0;
    if (!hw->topo_odd && hw->core_n > 0 && hw->ccd_n > 0) {
        int ncores = hw->core_n < HW_CPU_MAX ? hw->core_n : HW_CPU_MAX;
        fp_append(out, n, &off, "%dt/%dc/", ncpus, ncores);
        for (int g = 0; g < hw->ccd_n && g < HW_CPU_MAX; g++) {
            int cnt = 0;
            for (int k = 0; k < ncores; k++) {
                if (hw->core_ccd[k] == g)
                    cnt++;
            }
            fp_append(out, n, &off, "%s%d", g ? "+" : "", cnt);
        }
        if (ncores > 1 && hw->core_sib[0] >= 0 &&
            hw->core_sib[0] == hw->core_cpu[0] + 1)
            fp_append(out, n, &off, "/adj");
    } else {
        fp_append(out, n, &off, "%dt/odd", ncpus);
    }

    if (non_contig) {
        fp_append(out, n, &off, "@");
        int i = 0;
        while (i < ncpus) {
            int lo = ids[i], hi = lo;
            while (i + 1 < ncpus && ids[i + 1] <= hi + 1) {
                i++;
                hi = ids[i];
            }
            if (lo == hi)
                fp_append(out, n, &off, "%s%d", lo == ids[0] ? "" : ",", lo);
            else
                fp_append(out, n, &off, "%s%d-%d",
                          lo == ids[0] ? "" : ",", lo, hi);
            i++;
        }
    }
}

/* ---- physical topology (cores from SMT siblings, CCDs from L3) ----- */

int hw_topology_group(const int *ids, const char *const *sib,
                      const char *const *l3, int n,
                      int *core_cpu, int *core_sib, int *core_ccd,
                      int *ccd_n_out, bool *odd_out)
{
    *odd_out = false;
    *ccd_n_out = 1;
    if (n <= 0) {
        *odd_out = true;
        return 0;
    }

    /* L3 groups: identical shared_cpu_list strings = same domain; NULL
     * and "" read the same (unknown L3 -> one cluster of its own) */
    int grp[HW_CPU_MAX];
    int ccd_n = 0;
    for (int i = 0; i < n; i++) {
        grp[i] = -1;
        const char *li = l3[i] ? l3[i] : "";
        for (int j = 0; j < i; j++) {
            const char *lj = l3[j] ? l3[j] : "";
            if (strcmp(li, lj) == 0) {
                grp[i] = grp[j];
                break;
            }
        }
        if (grp[i] < 0)
            grp[i] = ccd_n++;
    }
    *ccd_n_out = ccd_n > 0 ? ccd_n : 1;

    /* cores: the present members of each thread_siblings_list; keyed by
     * the lowest present id (canonical rep), >2 present threads = odd */
    int core_n = 0;
    for (int i = 0; i < n; i++) {
        int pair[2];
        int m = 0;
        bool over = false;

        int tmp[8];
        int t = 0;
        const char *s = sib[i] ? sib[i] : "";
        if (s[0])
            t = hw_cpu_list_parse(s, tmp, 8);
        for (int k = 0; k < t && !over; k++) {
            bool present = false;
            for (int j = 0; j < n; j++) {
                if (ids[j] == tmp[k]) {
                    present = true;
                    break;
                }
            }
            if (!present)
                continue; /* sibling offline / not in the list */
            if (m >= 2) {
                over = true;
                break;
            }
            pair[m++] = tmp[k];
        }
        if (!over) {
            bool self = false;
            for (int k = 0; k < m; k++)
                if (pair[k] == ids[i])
                    self = true;
            if (!self) {
                if (m >= 2)
                    over = true;
                else
                    pair[m++] = ids[i];
            }
        }
        if (over) {
            *odd_out = true;
            return 0;
        }

        if (m == 2 && pair[0] > pair[1]) {
            int sw = pair[0];
            pair[0] = pair[1];
            pair[1] = sw;
        }

        /* canonical rep already recorded? then this position rides it */
        int found = -1;
        for (int k = 0; k < core_n; k++)
            if (core_cpu[k] == pair[0]) {
                found = k;
                break;
            }
        if (found < 0) {
            core_cpu[core_n] = pair[0];
            core_sib[core_n] = m > 1 ? pair[1] : -1;
            core_ccd[core_n] = grp[i];
            core_n++;
        }
    }
    return core_n;
}

void hw_topology_build(hw_state_t *hw)
{
    static char sib_buf[HW_CPU_MAX][48];
    static char l3_buf[HW_CPU_MAX][48];
    const char *sibp[HW_CPU_MAX];
    const char *l3p[HW_CPU_MAX];

    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
        int id = hw->cpu_ids[c];
        char p[96];
        bool have_sib = false;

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
            hw->topo_odd = true;
            hw->core_n = 0;
            hw->ccd_n = 1;
            return;
        }
    }

    hw->core_n = hw_topology_group(hw->cpu_ids, sibp, l3p, hw->cpu_n,
                                   hw->core_cpu, hw->core_sib, hw->core_ccd,
                                   &hw->ccd_n, &hw->topo_odd);

    /* Physical core index for ryzen_smu PM-table lookup: use sysfs core_id
     * when unique across all physical cores (handles offlined cores and
     * adjacent-SMT numbering); fall back to 0..core_n-1 if core_id repeats
     * per CCD on some kernels. */
    bool uniq = (hw->core_n > 0);
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/topology/core_id",
                 hw->core_cpu[i]);
        int cid = ut_read_int(p);
        if (cid < 0 || cid >= HW_CPU_MAX) {
            uniq = false;
            break;
        }
        for (int j = 0; j < i; j++) {
            if (hw->core_phys[j] == cid) {
                uniq = false;
                break;
            }
        }
        if (!uniq)
            break;
        hw->core_phys[i] = cid;
    }
    if (!uniq) {
        for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++)
            hw->core_phys[i] = i;
    }
}

void hw_refresh_fast(hw_state_t *hw)
{
    char p[320], q[320];

    /* dynamic-only pass between full sweeps (see SWEEP_STATIC_MS) */
    cpu_limits_sweep(hw, ut_mono_ms() - s_sweep_last_full_ms >=
                            SWEEP_STATIC_MS);

    if (cached_hwmon(hw->paths.k10temp, "k10temp", p, sizeof(p)) == 0 &&
        ut_path_join(q, sizeof(q), p, "temp1_input") == 0) {
        int t = ut_read_int(q);
        if (t > 0 && t < 150000) {
            hw->cpu_temp = t / 1000;
            hw->cpu_temp_mc = t;
        } else {
            hw->cpu_temp = -1;
            hw->cpu_temp_mc = -1;
            hw->paths.k10temp[0] = '\0';   /* path gone: re-probe */
        }
    }

    int cur = ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
    if (cur > 0)
        hw->cpu_mhz_cur = cur / 1000;

    if (hw->has_nvidia_smi)
        gpu_query_cached(hw);

    char bat[256];
    hw->bat_v_mv = hw->bat_a_ma = -1;
    if (cached_supply(hw->paths.battery, "Battery", bat, sizeof(bat)) == 0) {
        if (ut_path_join(p, sizeof(p), bat, "capacity") == 0) {
            int pct = ut_read_int(p);
            if (pct >= 0)
                hw->bat_pct = pct;
            else
                hw->paths.battery[0] = '\0';
        }
        char st[16] = {0};
        if (ut_path_join(p, sizeof(p), bat, "status") == 0)
            ut_read_file(p, st, sizeof(st));
        if (st[0])
            snprintf(hw->bat_status, sizeof(hw->bat_status), "%s", st);
        if (ut_path_join(p, sizeof(p), bat, "voltage_now") == 0) {
            int uv = ut_read_int(p);
            if (uv > 0)
                hw->bat_v_mv = uv / 1000;
        }
        if (ut_path_join(p, sizeof(p), bat, "current_now") == 0) {
            int ua = ut_read_int(p);
            if (ua > 0)
                hw->bat_a_ma = ua / 1000;
        }
        read_bat_power(hw, bat);
    }

    char ac[256];
    if (cached_supply(hw->paths.mains, "Mains", ac, sizeof(ac)) == 0 &&
        ut_path_join(p, sizeof(p), ac, "online") == 0) {
        int on = ut_read_int(p);
        if (on >= 0)
            hw->ac_online = (on == 1);
        else
            hw->paths.mains[0] = '\0';
    }

    if (cached_hwmon(hw->paths.fan_rpm, "asus", p, sizeof(p)) == 0) {
        hw->has_fan_rpm = true;
        int r1 = -1, r2 = -1;
        if (ut_path_join(q, sizeof(q), p, "fan1_input") == 0)
            r1 = ut_read_int(q);
        if (ut_path_join(q, sizeof(q), p, "fan2_input") == 0)
            r2 = ut_read_int(q);
        hw->rpm_cpu = r1 >= 0 ? r1 : -1;
        hw->rpm_gpu = r2 >= 0 ? r2 : -1;
        if (r1 < 0 && r2 < 0)
            hw->paths.fan_rpm[0] = '\0';
    } else {
        hw->has_fan_rpm = false;
        hw->rpm_cpu = -1;
        hw->rpm_gpu = -1;
    }

    /* Keep platform_profile and custom-fan enable state current on fast
     * polls (pure sysfs reads, zero forks) so external Fn+F5 / asusd
     * transitions never leave hw->profile or Custom ON/OFF stale. */
    {
        char pbuf[32] = {0};
        hw_profile_t prev = hw->profile;
        if (ut_read_file("/sys/firmware/acpi/platform_profile",
                         pbuf, sizeof(pbuf)) == 0) {
            if (strstr(pbuf, "quiet"))            hw->profile = HW_QUIET;
            else if (strstr(pbuf, "balanced"))    hw->profile = HW_BALANCED;
            else if (strstr(pbuf, "performance")) hw->profile = HW_PERFORMANCE;
        }
        if (!hw->fan_staged && hw->paths.fan_curve[0]) {
            if (hw->profile != prev) {
                fan_hwmon_read(hw);
            } else {
                if (ut_path_join(q, sizeof(q), hw->paths.fan_curve,
                                 "pwm1_enable") == 0)
                    hw->fan_cpu_on = fan_raw_is_on(ut_read_int(q));
                if (ut_path_join(q, sizeof(q), hw->paths.fan_curve,
                                 "pwm2_enable") == 0)
                    hw->fan_gpu_on = fan_raw_is_on(ut_read_int(q));
            }
        }
    }

    read_telem_extras(hw);
}

/* ---- full snapshot ---------------------------------------------------- */

/* ---- asusd power-source profile takeover ---------------------------------
 * On every AC/battery event the daemon re-applies its chosen profile
 * (observed fighting the KDE shortcut on USB-C PD renegotiations).
 * Live daemon state is the authoritative source: asusd.ron flushes
 * asynchronously, so a file read races an immediate re-read after a
 * write (that stale file value is what kept the TUI row showing the
 * old setting right after an apply). Names only — asusd's numeric
 * enum differs from ours, never map by value. */

int hw_asusd_auto_flag(const char *prop)
{
    char out[64] = {0};
    const char *av[] = {
        "busctl", "get-property", "xyz.ljones.Asusd", "/xyz/ljones",
        "xyz.ljones.Platform", prop, NULL
    };
    if (ut_exec_argv_raw(av, out, sizeof(out)) != 0)
        return -2;
    if (strstr(out, "true"))
        return 1;
    if (strstr(out, "false"))
        return 0;
    return -2;
}

static int asusd_profile_from_get_out(const char *out, int ac)
{
    const char *key = ac ? "AC profile" : "Battery profile";
    const char *p = strstr(out, key);
    if (!p)
        return -2;
    p += strlen(key);
    while (*p == ' ')
        p++;
    const char *end = p;
    while (*end && *end != '\n' && *end != '\r')
        end++;
    char name[24];
    size_t n = (size_t)(end - p);
    if (n >= sizeof(name))
        n = sizeof(name) - 1;
    memcpy(name, p, n);
    name[n] = '\0';
    return hw_profile_from_name(name);
}

int hw_asusd_auto_profile(int ac)
{
    char out[512] = {0};
    const char *av[] = { "asusctl", "profile", "get", NULL };
    /* raw: the default exec capture truncates at the first newline,
     * and the AC/Battery lines are on later lines */
    if (ut_exec_argv_raw(av, out, sizeof(out)) != 0)
        return -2;
    return asusd_profile_from_get_out(out, ac);
}

/* Pure: parse the asusd.ron body for the power-source profile takeover.
 * *ac and *bat: -1 auto-switching off, 0..2 the hw_profile_t, -2 unknown.
 * Order matters: the change_ keys contain the profile keys as
 * substrings, so they must match first. */
void hw_asusd_ron_parse(const char *text, int *ac, int *bat)
{
    *ac = -1;
    *bat = -1;
    if (!text)
        return;
    char buf[4096];
    snprintf(buf, sizeof(buf), "%s", text);

    bool ac_change = false, bat_change = false;
    int ac_prof = -2, bat_prof = -2;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        /* order matters: the change_ keys contain the profile keys */
        if (strstr(line, "change_platform_profile_on_ac:"))
            ac_change = strstr(line, "true") != NULL;
        else if (strstr(line, "change_platform_profile_on_battery:"))
            bat_change = strstr(line, "true") != NULL;
        else if (strstr(line, "platform_profile_on_ac:")) {
            char *v = strstr(line, "platform_profile_on_ac:");
            v += strlen("platform_profile_on_ac:");
            while (*v == ' ' || *v == '\t')
                v++;
            char *comma = strchr(v, ',');
            if (comma)
                *comma = '\0';
            ac_prof = hw_profile_from_name(v);
        }
        else if (strstr(line, "platform_profile_on_battery:")) {
            char *v = strstr(line, "platform_profile_on_battery:");
            v += strlen("platform_profile_on_battery:");
            while (*v == ' ' || *v == '\t')
                v++;
            char *comma = strchr(v, ',');
            if (comma)
                *comma = '\0';
            bat_prof = hw_profile_from_name(v);
        }
        line = nl ? nl + 1 : NULL;
    }
    *ac = ac_change ? (ac_prof >= 0 ? ac_prof : -2) : -1;
    *bat = bat_change ? (bat_prof >= 0 ? bat_prof : -2) : -1;
}

void hw_asusd_auto_read(hw_state_t *hw)
{
    hw->asusd_ac = -2;
    hw->asusd_bat = -2;

    int fac = hw_asusd_auto_flag("ChangePlatformProfileOnAc");
    int fbat = hw_asusd_auto_flag("ChangePlatformProfileOnBattery");
    int pac = -2, pbat = -2;
    if (fac == 1 || fbat == 1) {
        char out[512] = {0};
        const char *av[] = { "asusctl", "profile", "get", NULL };
        if (ut_exec_argv_raw(av, out, sizeof(out)) == 0) {
            if (fac == 1)
                pac = asusd_profile_from_get_out(out, 1);
            if (fbat == 1)
                pbat = asusd_profile_from_get_out(out, 0);
        }
    }
    if ((fac == 0 || pac >= 0) && (fbat == 0 || pbat >= 0)) {
        hw->asusd_ac = fac == 0 ? -1 : pac;
        hw->asusd_bat = fbat == 0 ? -1 : pbat;
        return;                     /* daemon answered: authoritative */
    }
    if (fac != -2 || fbat != -2)
        return;                     /* partial answer: stay unknown */

    /* no daemon: fall back to the config file (values may be stale
     * right after a write — asusd flushes asynchronously). The file is
     * multi-line: read it whole, a first-line read saw only "(" and
     * reported every takeover as off. */
    char buf[4096];
    if (ut_read_file_all("/etc/asusd/asusd.ron", buf, sizeof(buf)) != 0)
        return;
    hw_asusd_ron_parse(buf, &hw->asusd_ac, &hw->asusd_bat);
}

int hw_nv_shown(int live, bool set_valid, int set_v, bool *from_mem)
{
    if (from_mem)
        *from_mem = false;
    if (live > 0)
        return live;
    if (set_valid && set_v > 0) {
        if (from_mem)
            *from_mem = true;
        return set_v;
    }
    return -1;
}

int hw_asusd_enforced(const hw_state_t *hw)
{
    int v = hw->ac_online ? hw->asusd_ac : hw->asusd_bat;
    return v >= 0 ? v : -1;
}

void hw_refresh_live(hw_state_t *hw)
{
    /* live snapshots follow user actions / view switches: always a
     * full sweep, never the throttled dynamic-only pass */
    s_sweep_last_full_ms = 0;
    hw_refresh_fast(hw);

    fan_hwmon_read(hw);
    hw_asusd_auto_read(hw);

    if (!hw->smu_limits_live) {
        hw->ppt_spl  = ppt_from_node("ppt_pl1_spl");
        hw->ppt_sppt = ppt_from_node("ppt_pl2_sppt");
        hw->ppt_fppt = ppt_from_node("ppt_fppt");
    }
    int v = hw->nv_boost_legacy ? -1 : nbwmi_read("nv_dynamic_boost");
    if (v >= 5 && v <= 90)
        hw->nv_boost = v;
    v = hw->nv_temp_legacy ? -1 : nbwmi_read("nv_temp_target");
    if (v >= 70 && v <= 95)
        hw->nv_temp = v;
    v = nbwmi_read("panel_od");
    if (v >= 0)
        hw->panel_od = (v == 1);
    {
        bool bknown = false;
        bool bon = hw_cpu_boost_read_live(hw, &bknown);
        if (bknown)
            hw->cpu_boost = bon;
    }

    char bat[256];
    hw->bat_health = -1;
    if (cached_supply(hw->paths.battery, "Battery", bat, sizeof(bat)) == 0) {
        char p[340];
        if (ut_path_join(p, sizeof(p), bat, "charge_control_end_threshold") == 0) {
            int lim = ut_read_int(p);
            if (lim >= 20 && lim <= 100)
                hw->bat_limit = lim;
        }
        /* wear: full charge as a share of design (charge_* for this
         * battery; energy_* is the same idea for watt-hour packs) */
        int full = -1, design = -1;
        if (ut_path_join(p, sizeof(p), bat, "charge_full") == 0)
            full = ut_read_int(p);
        if (ut_path_join(p, sizeof(p), bat, "charge_full_design") == 0)
            design = ut_read_int(p);
        if (full <= 0 || design <= 0) {
            if (ut_path_join(p, sizeof(p), bat, "energy_full") == 0)
                full = ut_read_int(p);
            if (ut_path_join(p, sizeof(p), bat, "energy_full_design") == 0)
                design = ut_read_int(p);
        }
        if (full > 0 && design > 0)
            hw->bat_health = (int)((long long)full * 100 / design);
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
