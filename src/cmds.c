#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cmds.h"
#include "control.h"
#include "profile.h"
#include "util.h"
#include "display/display.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int cmd_is_key(const char *key)
{
    static const char *const keys[] = {
        "profile", "ac-profile", "battery-profile", "epp", "freq", "hz",
        "battery", "battery-oneshot", "pl", "cpu-temp", "nv-boost", "nv-temp",
        "gpu-clock", "panel-od", "cpu-boost", "kbd", "aura", "aura-power",
        "fan", "fan-curve", "fan-write", NULL
    };
    if (!key || !key[0])
        return 0;
    for (int i = 0; keys[i]; i++)
        if (ut_ascii_ieq(key, keys[i]))
            return 1;
    return 0;
}

int cmd_parse_bool(const char *s)
{
    if (!s)
        return -1;
    if (ut_ascii_ieq(s, "on") || ut_ascii_ieq(s, "1") || ut_ascii_ieq(s, "true"))
        return 1;
    if (ut_ascii_ieq(s, "off") || ut_ascii_ieq(s, "0") || ut_ascii_ieq(s, "false"))
        return 0;
    return -1;
}

static void errf(char *err, size_t errn, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static void errf(char *err, size_t errn, const char *fmt, ...)
{
    if (!err || errn == 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errn, fmt, ap);
    va_end(ap);
}

/* Power limit token: Q45 | B60 | P80 | off | on | pl1,pl2[,pl3] */
static int cmd_pl(hw_state_t *hw, const char *val, bool dry,
                  char *err, size_t errn)
{
    int n = (hw->pl_n == 2) ? 2 : 3;
    if (ut_ascii_ieq(val, "Q45"))
        return dry ? 0 : ctrl_set_pl(hw, 45, 55, n == 2 ? 0 : 55);
    if (ut_ascii_ieq(val, "B60"))
        return dry ? 0 : ctrl_set_pl(hw, 60, 75, n == 2 ? 0 : 75);
    if (ut_ascii_ieq(val, "P80"))
        return dry ? 0 : ctrl_set_pl(hw, 80, 80, n == 2 ? 0 : 80);
    if (ut_ascii_ieq(val, "off")) {
        int smin, smax, pmin, pmax, fmin, fmax;
        if (!ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax)) {
            errf(err, errn, "pl off: %s exposes no safe maxima (set explicit %s)",
                 hw->pl_mode == HW_PL_INTEL_RAPL ? "intel-rapl" : "BIOS",
                 n == 2 ? "PL1,PL2" : "PL1,PL2,PL3");
            return -1;
        }
        return dry ? 0 : ctrl_pl_off(hw);
    }
    if (ut_ascii_ieq(val, "on")) {
        /* same verdict for --dry-run and the real write: "on" can only
         * restore limits ctron itself applied earlier this boot */
        if (hw->pl_saved_1 <= 0 && hw->pl_saved_2 <= 0 &&
            (n == 2 || hw->pl_saved_3 <= 0)) {
            errf(err, errn, "pl on: nothing to restore (no limits applied "
                            "this boot — set Q45/B60/P80 or %s)",
                 n == 2 ? "pl1,pl2" : "pl1,pl2,pl3");
            return -1;
        }
        return dry ? 0 : ctrl_pl_restore(hw);
    }
    int a = 0, b = 0, c = 0;
    char extra[8] = {0};
    int got3 = sscanf(val, " %d , %d , %d %7s", &a, &b, &c, extra);
    if (got3 == 3) {
        if (n == 2) {
            errf(err, errn, "pl: this platform uses 2 limits (PL1,PL2), got 3");
            return -1;
        }
        if (a <= 0 || b <= 0 || c <= 0) {
            errf(err, errn, "pl: watt values must be positive");
            return -1;
        }
        return dry ? 0 : ctrl_set_pl(hw, a, b, c);
    }
    if (got3 == 2 && strchr(val, ',') && !strchr(strchr(val, ',') + 1, ',')) {
        if (sscanf(val, " %d , %d %7s", &a, &b, extra) == 2) {
            if (n != 2) {
                errf(err, errn, "pl: this platform uses 3 limits (PL1,PL2,PL3), got 2");
                return -1;
            }
            if (a <= 0 || b <= 0) {
                errf(err, errn, "pl: watt values must be positive");
                return -1;
            }
            return dry ? 0 : ctrl_set_pl(hw, a, b, 0);
        }
    }
    errf(err, errn, "pl: expected Q45|B60|P80|off|on or %s",
         n == 2 ? "pl1,pl2" : "pl1,pl2,pl3");
    return -1;
}

/* "cpu 40,60 80,120", "gpu 40,60 80,120", or "mid 40,60 80,120" */
static int cmd_fan_curve(hw_state_t *hw, const char *val, bool dry,
                         char *err, size_t errn)
{
    char which[8] = {0}, temps[128] = {0}, pwms[128] = {0}, extra[8] = {0};
    int n = sscanf(val, "%7s %127s %127s %7s", which, temps, pwms, extra);
    if (n != 3 || (!ut_ascii_ieq(which, "cpu") && !ut_ascii_ieq(which, "gpu") &&
                   !ut_ascii_ieq(which, "mid"))) {
        errf(err, errn, "fan-curve: expected 'cpu|gpu|mid <temps> <pwms>'");
        return -1;
    }
    if (ut_ascii_ieq(which, "mid") && (!dry || hw->has_fan_curve) &&
        !hw->has_fan_mid) {
        errf(err, errn, "fan-curve: no 3rd (mid) fan on this laptop");
        return -1;
    }
    fan_curve_t tmp;
    fan_curve_t *fc = dry ? &tmp
                    : ut_ascii_ieq(which, "cpu") ? &hw->fan_cpu
                    : ut_ascii_ieq(which, "gpu") ? &hw->fan_gpu
                                                 : &hw->fan_mid;
    if (fan_from_csv(fc, temps, pwms) < 0) {
        errf(err, errn, "fan-curve: bad csv");
        return -1;
    }
    if (!dry)
        hw->fan_staged = true; /* staged intent: a live refresh must not clobber */
    return 0;
}

/* "static", "static red", "static ffaabb", "breathe ff0000" */
static int cmd_aura(hw_state_t *hw, const char *val, bool dry,
                    char *err, size_t errn)
{
    char eff[32] = {0}, col[32] = {0}, extra[8] = {0};
    int got = sscanf(val, "%31s %31s %7s", eff, col, extra);
    if (got < 1 || got > 2) {
        errf(err, errn, "aura: expected effect [color|hex]");
        return -1;
    }
    int e = ctrl_aura_effect_idx(eff);
    if (e < 0) {
        errf(err, errn, "aura: unknown effect '%s'", eff);
        return -1;
    }
    /* same verdict for --dry-run and the real write */
    if (!ctrl_aura_supported(hw, e)) {
        errf(err, errn, "aura: '%s' is not supported by this keyboard", eff);
        return -1;
    }
    if (!col[0])
        return dry ? 0 : ctrl_set_aura(hw, e, 0);
    /* hex? */
    if (strspn(col, "0123456789abcdefABCDEF") == strlen(col) && strlen(col) == 6)
        return dry ? 0 : ctrl_set_aura_ex(hw, e, col);
    for (int i = 0; i < AURA_COLOR_COUNT; i++) {
        if (ut_ascii_ieq(col, AURA_COLOR_NAMES[i]))
            return dry ? 0 : ctrl_set_aura(hw, e, i);
    }
    errf(err, errn, "aura: unknown color '%s'", col);
    return -1;
}

static int cmd_hz(hw_state_t *hw, const char *val, bool dry,
                  char *err, size_t errn)
{
    int hz;
    if (ut_ascii_ieq(val, "max")) {
        hz = 0;
        for (int i = 0; i < hw->hz_count; i++)
            if (hw->hz_modes[i] > hz)
                hz = hw->hz_modes[i];
        if (hz == 0)
            hz = hw->hz_cur > 0 ? hw->hz_cur : 60;
    } else {
        if (ut_parse_int_exact(val, &hz) != 0)
            hz = -1;
    }
    /* garbage guard only — the upper side must stay above any real
     * panel (540 Hz exists today): ctrl_set_hz snaps to the nearest
     * supported mode anyway, so overshooting is harmless */
    if (hz < 30 || hz > 2000) {
        errf(err, errn, "hz: bad value '%s'", val);
        return -1;
    }
    return dry ? 0 : ctrl_set_hz(hw, hz);
}

static int cmd_exec_impl(hw_state_t *hw, const char *key, const char *val,
                         bool dry, char *err, size_t errn)
{
    if (!key)
        return -1;
    if (err && errn)
        err[0] = '\0';
    if (!val)
        val = "";

    if (ut_ascii_ieq(key, "profile")) {
        int p = hw_profile_from_name(val);
        if (p < 0) {
            errf(err, errn, "profile: quiet|balanced|performance");
            return -1;
        }
        return dry ? 0 : ctrl_set_profile(hw, (hw_profile_t)p);
    }
    if (ut_ascii_ieq(key, "ac-profile") || ut_ascii_ieq(key, "battery-profile")) {
        int v;
        if (ut_ascii_ieq(val, "off"))
            v = -1;
        else {
            v = hw_profile_from_name(val);
            if (v < 0) {
                errf(err, errn, "%s: off|quiet|balanced|performance", key);
                return -1;
            }
        }
        if (dry)
            return 0;
        bool is_ac = ut_ascii_ieq(key, "ac-profile");
        return ctrl_set_asusd_auto(hw, is_ac ? v : -2, is_ac ? -2 : v);
    }
    if (ut_ascii_ieq(key, "epp")) {
        int e = hw_epp_from_name(val);
        if (e < 0) {
            errf(err, errn, "epp: power|balance_power|balance_performance|performance|default");
            return -1;
        }
        return dry ? 0 : ctrl_set_epp(hw, (hw_epp_t)e);
    }
    if (ut_ascii_ieq(key, "freq")) {
        int cpu, mhz;
        char extra[8] = {0};
        if (ut_ascii_ineq(val, "core", 4) &&
            (val[4] == ' ' || val[4] == '\t' || val[4] == '\0')) {
            if (sscanf(val + 4, " %d %d %7s", &cpu, &mhz, extra) != 2 ||
                mhz < 100 || mhz > 10000) {
                errf(err, errn, "freq: core <cpu-id> <100..10000 MHz>");
                return -1;
            }
            if (!hw_cpu_present(hw, cpu)) {
                errf(err, errn, "freq: core %d not present", cpu);
                return -1;
            }
            if (dry)
                return 0;
            int ids[2] = { cpu, -1 };
            int nids = 1;
            int sib = hw_cpu_sibling(hw, cpu);
            if (sib >= 0 && sib != cpu && hw_cpu_present(hw, sib))
                ids[nids++] = sib;
            return ctrl_set_cpu_max_mhz_list(hw, ids, nids, mhz);
        }
        if (ut_ascii_ineq(val, "group", 5) &&
            (val[5] == ' ' || val[5] == '\t' || val[5] == '\0')) {
            char gtok[32] = {0};
            if (sscanf(val + 5, " %31s %d %7s", gtok, &mhz, extra) != 2 ||
                mhz < 100 || mhz > 10000) {
                errf(err, errn, "freq: group <name|0..%d> <100..10000 MHz>",
                     hw->grp_n > 0 ? hw->grp_n - 1 : 0);
                return -1;
            }
            if (hw->topo_odd || hw->grp_n <= 0) {
                errf(err, errn, "freq: group '%s' unavailable (topology unknown)",
                     gtok);
                return -1;
            }
            int g = hw_grp_resolve(hw, gtok);
            if (g < 0 || g >= hw->grp_n) {
                errf(err, errn, "freq: group '%s' not present on this CPU",
                     gtok);
                return -1;
            }
            int ids[HW_CPU_MAX];
            int nids = 0;
            for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
                if (hw->core_grp[k] != g)
                    continue;
                int a = hw->core_cpu[k], b = hw->core_sib[k];
                if (hw_cpu_present(hw, a) && nids < HW_CPU_MAX)
                    ids[nids++] = a;
                if (b >= 0 && hw_cpu_present(hw, b) && nids < HW_CPU_MAX)
                    ids[nids++] = b;
            }
            if (nids == 0) {
                errf(err, errn, "freq: group '%s' has no present cores", gtok);
                return -1;
            }
            return dry ? 0 : ctrl_set_cpu_max_mhz_list(hw, ids, nids, mhz);
        }
        if (sscanf(val, " %d %7s", &mhz, extra) != 1 ||
            mhz < 100 || mhz > 10000) {
            errf(err, errn, "freq: <MHz> | core <id> <MHz> | group <name|n> <MHz>");
            return -1;
        }
        return dry ? 0 : ctrl_set_cpu_max_mhz(hw, mhz);
    }
    if (ut_ascii_ieq(key, "hz"))
        return cmd_hz(hw, val, dry, err, errn);
    if (ut_ascii_ieq(key, "battery")) {
        int pct = -1;
        if (ut_parse_int_exact(val, &pct) != 0 || pct < 20 || pct > 100) {
            errf(err, errn, "battery: 20..100");
            return -1;
        }
        return dry ? 0 : ctrl_set_battery_limit(hw, pct);
    }
    if (ut_ascii_ieq(key, "battery-oneshot"))
        return dry ? 0 : ctrl_battery_oneshot();
    if (ut_ascii_ieq(key, "pl"))
        return cmd_pl(hw, val, dry, err, errn);
    if (ut_ascii_ieq(key, "cpu-temp")) {
        int lo = 0, hi = 0;
        if (!ctrl_cpu_temp_range(hw, &lo, &hi)) {
            errf(err, errn, "cpu-temp: unavailable on this CPU (no TCC Offset / Tctl interface)");
            return -1;
        }
        int target = hi;
        if (!ut_ascii_ieq(val, "off") && !ut_ascii_ieq(val, "reset")) {
            if (ut_parse_int_exact(val, &target) != 0 ||
                target < lo || target > hi) {
                errf(err, errn, "cpu-temp: %d..%d °C | off", lo, hi);
                return -1;
            }
        }
        return dry ? 0 : ctrl_set_cpu_temp(hw, target);
    }
    if (ut_ascii_ieq(key, "nv-boost")) {
        int w = -1;
        if (ut_parse_int_exact(val, &w) != 0 || w < 5 || w > 25) {
            errf(err, errn, "nv-boost: 5..25 W");
            return -1;
        }
        return dry ? 0 : ctrl_set_nv_boost(hw, w);
    }
    if (ut_ascii_ieq(key, "nv-temp")) {
        int t = -1;
        if (ut_parse_int_exact(val, &t) != 0 || t < 75 || t > 87) {
            errf(err, errn, "nv-temp: 75..87 °C");
            return -1;
        }
        return dry ? 0 : ctrl_set_nv_temp(hw, t);
    }
    if (ut_ascii_ieq(key, "gpu-clock")) {
        int rc;
        if (ut_ascii_ieq(val, "reset") || ut_ascii_ieq(val, "off")) {
            if (dry)
                return 0;
            rc = ctrl_gpu_clock_reset(hw);
            if (rc != 0)
                errf(err, errn, "gpu-clock: reset FAILED (see the log)");
            return rc;
        }
        int mhz = -1;
        if (ut_parse_int_exact(val, &mhz) != 0 || mhz < 200 || mhz > 4096) {
            errf(err, errn, "gpu-clock: 200..4096 MHz | reset");
            return -1;
        }
        if (dry)
            return 0;
        rc = ctrl_gpu_clock_lock(hw, mhz);
        if (rc != 0)
            errf(err, errn, "gpu-clock: lock FAILED (see the log)");
        return rc;
    }
    if (ut_ascii_ieq(key, "panel-od")) {
        int on = cmd_parse_bool(val);
        if (on < 0) {
            errf(err, errn, "panel-od: on|off");
            return -1;
        }
        return dry ? 0 : ctrl_set_panel_od(hw, on != 0);
    }
    if (ut_ascii_ieq(key, "cpu-boost")) {
        int on = cmd_parse_bool(val);
        if (on < 0) {
            errf(err, errn, "cpu-boost: on|off");
            return -1;
        }
        return dry ? 0 : ctrl_set_cpu_boost(hw, on != 0);
    }
    if (ut_ascii_ieq(key, "kbd")) {
        int k = hw_kbd_from_name(val);
        if (k < 0) {
            errf(err, errn, "kbd: off|low|med|high");
            return -1;
        }
        return dry ? 0 : ctrl_set_kbd(hw, (hw_kbd_t)k);
    }
    if (ut_ascii_ieq(key, "aura"))
        return cmd_aura(hw, val, dry, err, errn);
    if (ut_ascii_ieq(key, "aura-power")) {
        int b = 0, a = 0, s = 0;
        if (ctrl_aura_power_parse(val, &b, &a, &s) != 0) {
            errf(err, errn, "aura-power: on|off|awake|<b,a,s>");
            return -1;
        }
        return dry ? 0 : ctrl_set_aura_power(hw, b != 0, a != 0, s != 0);
    }
    if (ut_ascii_ieq(key, "fan")) {
        if (ut_ascii_ieq(val, "stock"))
            return dry ? 0 : ctrl_fan_preset(hw, 0);
        if (ut_ascii_ieq(val, "silent"))
            return dry ? 0 : ctrl_fan_preset(hw, 1);
        if (ut_ascii_ieq(val, "cool"))
            return dry ? 0 : ctrl_fan_preset(hw, 2);
        if (ut_ascii_ieq(val, "full"))
            return dry ? 0 : ctrl_fan_preset(hw, 3);
        if (ut_ascii_ieq(val, "on"))
            return dry ? 0 : ctrl_fan_set_enabled(hw, true, true);
        if (ut_ascii_ieq(val, "off"))
            return dry ? 0 : ctrl_fan_set_enabled(hw, false, false);
        {
            char side[8] = {0}, sw[8] = {0}, extra[8] = {0};
            int on;
            if (sscanf(val, "%7s %7s %7s", side, sw, extra) == 2 &&
                (ut_ascii_ieq(side, "cpu") || ut_ascii_ieq(side, "gpu") ||
                 ut_ascii_ieq(side, "mid"))) {
                on = cmd_parse_bool(sw);
                if (on < 0) {
                    errf(err, errn, "fan: cpu|gpu|mid on|off");
                    return -1;
                }
                if (ut_ascii_ieq(side, "mid") && (!dry || hw->has_fan_curve) &&
                    !hw->has_fan_mid) {
                    errf(err, errn, "fan: no 3rd (mid) fan on this laptop");
                    return -1;
                }
                if (dry)
                    return 0;
                /* the other sides must be the live switches, not stale
                 * saved flags, or this write turns them the wrong way */
                hw_refresh_live(hw);
                if (ut_ascii_ieq(side, "cpu"))
                    return ctrl_fan_set_enabled_ex(hw, on != 0, hw->fan_gpu_on,
                                                   hw->fan_mid_on);
                if (ut_ascii_ieq(side, "gpu"))
                    return ctrl_fan_set_enabled_ex(hw, hw->fan_cpu_on, on != 0,
                                                   hw->fan_mid_on);
                return ctrl_fan_set_enabled_ex(hw, hw->fan_cpu_on,
                                               hw->fan_gpu_on, on != 0);
            }
        }
        /* Saved fan curve in ~/.config/ctron/fan_curves/<name>.fc */
        if (val[0]) {
            fcurve_meta_t fcm;
            if (fcurve_parse(val, &fcm) == 0)
                return dry ? 0 : fcurve_apply(val, hw, err, errn);
        }
        errf(err, errn, "fan: stock|silent|cool|full|on|off|cpu|gpu|mid on|off|<saved-curve>");
        return -1;
    }
    if (ut_ascii_ieq(key, "fan-curve"))
        return cmd_fan_curve(hw, val, dry, err, errn);
    if (ut_ascii_ieq(key, "fan-write"))
        return dry ? 0 : ctrl_fan_write(hw);

    errf(err, errn, "unknown key '%s'", key);
    return -1;
}

int cmd_run(hw_state_t *hw, const char *key, const char *val,
            char *err, size_t errn)
{
    return cmd_exec_impl(hw, key, val, false, err, errn);
}

int cmd_validate(const hw_state_t *hw, const char *key, const char *val,
                 char *err, size_t errn)
{
    return cmd_exec_impl((hw_state_t *)hw, key, val, true, err, errn);
}
