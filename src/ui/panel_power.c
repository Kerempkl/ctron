#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_workspace_internal.h"
#include "../control.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* =========================================================================
 *  VIEW 1: POWER
 * ========================================================================= */

#define PW_FW_TEMP_ON  90
#define PW_FW_TEMP_OFF 88

enum {
    PW_PROFILE = 0,
    PW_AC_AUTO,
    PW_BAT_AUTO,
    PW_EPP,
    PW_MODE,            /* shortcut bundle from modes.ini */
    PW_PRESET,          /* Q45 / B60 / P80 */
    PW_PL1,
    PW_PL2,
    PW_PL3,
    PW_PL_LIMITS,
    PW_GPUCLOCK,
    PW_CPUBOOST,
    PW_CPUFREQ,
    PW_CPUTEMP,
    PW_ROWS
};

static const int PW_PRESET_WATTS[3][3] = {
    { 45, 55, 55 },
    { 60, 75, 75 },
    { 80, 80, 80 },
};
static const char *const PW_PRESET_NAMES[3] = { " Q45 ", " B60 ", " P80 " };
static const int PW_GPU_STEPS[] = { 0, 800, 1000, 1200, 1400, 1600, 1800, 2100 };

static const struct { int first; const char *name; } PW_GROUPS[] = {
    { PW_PROFILE,  "PLATFORM" },
    { PW_PRESET,   "CPU POWER LIMITS" },
    { PW_GPUCLOCK, "CLOCKS & BOOST" },
};
#define PW_GROUPS_N ((int)(sizeof(PW_GROUPS) / sizeof(PW_GROUPS[0])))

static const char *const PW_DESCS[PW_ROWS] = {
    "firmware power profile — fan, clock and EPP defaults follow it",
    "asusd re-applies this profile on AC power events (off = no takeover)",
    "asusd re-applies this profile on battery events (off = no takeover)",
    "scheduler energy-vs-performance hint (pstate EPP)",
    "modes.ini shortcut bundle — h/l pick, Enter applies bundle",
    "one pick stages the power-limit set; custom = anything else",
    "PL1 sustained watt ceiling — main knob for thermals and battery",
    "PL2 short-term boost watt ceiling (seconds-scale)",
    "PL3 fast burst watt ceiling (sub-second; AMD only)",
    "off lifts CPU power limits to BIOS maxima (requires asus-armoury limits)",
    "dGPU clock lock; driver default = no lock (session-only)",
    "off disables turbo/boost frequencies entirely",
    "MHz ceiling for all cores; per-core / group ceilings via 'c' or Enter",
    "CPU thermal ceiling (AMD Tctl or Intel TCC Offset)",
};

static bool pw_cputemp_avail(const hw_state_t *hw)
{
    return ctrl_cpu_temp_range(hw, NULL, NULL);
}

static bool pw_row_hidden(int row)
{
    return row == PW_PL3 && g_ui.hw && g_ui.hw->pl_n == 2;
}

static int pw_step_sel(int cur, int dir)
{
    int r = cur;
    for (int i = 0; i < PW_ROWS; i++) {
        r = (r + (dir > 0 ? 1 : PW_ROWS - 1)) % PW_ROWS;
        if (!pw_row_hidden(r))
            return r;
    }
    return cur;
}

static const char *pw_group_name(int row)
{
    for (int g = 0; g < PW_GROUPS_N; g++)
        if (PW_GROUPS[g].first == row)
            return PW_GROUPS[g].name;
    return NULL;
}

static int pw_slot(int row)
{
    int s = 0;
    for (int i = 0; i < row; i++)
        if (!pw_row_hidden(i))
            s++;
    for (int g = 0; g < PW_GROUPS_N; g++)
        if (PW_GROUPS[g].first <= row)
            s++;
    return s;
}

static void pw_view_clamp(int budget)
{
    int vis_rows = PW_ROWS - (pw_row_hidden(PW_PL3) ? 1 : 0);
    int total = vis_rows + PW_GROUPS_N;
    if (budget >= total) {
        g_ui.pw_top = 0;
        return;
    }
    int top = (g_ui.pw_top >= 0 && g_ui.pw_top < PW_ROWS) ? g_ui.pw_top : 0;
    while (top < PW_ROWS - 1 && pw_row_hidden(top))
        top++;
    int sel = pw_slot(g_ui.pw_sel);
    for (int guard = 0; guard < PW_ROWS + 2; guard++) {
        int tl = pw_slot(top) - (pw_group_name(top) ? 1 : 0);
        if (sel < tl) {
            top = g_ui.pw_sel;
            while (top > 0 && pw_row_hidden(top))
                top--;
        } else if (sel > tl + budget - 1 && top < PW_ROWS - 1) {
            top++;
            while (top < PW_ROWS - 1 && pw_row_hidden(top))
                top++;
        } else {
            break;
        }
    }
    for (int t = PW_ROWS - 1; t >= 0; t--) {
        if (pw_row_hidden(t))
            continue;
        int tl = pw_slot(t) - (pw_group_name(t) ? 1 : 0);
        if (tl + budget - 1 >= total - 1 || t == 0) {
            if (top > t)
                top = t;
            break;
        }
    }
    g_ui.pw_top = top;
}

static int pw_preset_match(int pl_n, int pl1, int pl2, int pl3)
{
    for (int i = 0; i < 3; i++)
        if (pl1 == PW_PRESET_WATTS[i][0] && pl2 == PW_PRESET_WATTS[i][1] &&
            (pl_n == 2 || pl3 == PW_PRESET_WATTS[i][2]))
            return i;
    return -1;
}

enum {
    PW_W_PROFILE = 1 << 0,
    PW_W_AC      = 1 << 1,
    PW_W_BAT     = 1 << 2,
    PW_W_EPP     = 1 << 3,
    PW_W_PL_OFF  = 1 << 4,
    PW_W_PL      = 1 << 5,
    PW_W_GPU     = 1 << 6,
    PW_W_BOOST   = 1 << 8,
    PW_W_CPUFREQ = 1 << 9,
    PW_W_CORES   = 1 << 10,
    PW_W_CPUTEMP = 1 << 11,
};

static int pw_smin, pw_smax, pw_pmin, pw_pmax, pw_fmin, pw_fmax;
static bool pw_lim_known;
static long pw_lim_ms;

static void pw_pl_base(const hw_state_t *hw, int *pl1, int *pl2, int *pl3);
static int pw_cputemp_base(const hw_state_t *hw);

static void pw_sync_untouched(const hw_state_t *hw)
{
    if (!hw)
        return;
    if (!(g_ui.pw_touched & PW_T_PROFILE))
        g_ui.pwv_profile = (int)hw->profile;
    if (!(g_ui.pw_touched & (PW_T_PL | PW_T_PL_OFF))) {
        pw_pl_base(hw, &g_ui.pwv_pl1, &g_ui.pwv_pl2, &g_ui.pwv_pl3);
        int m = pw_preset_match(hw->pl_n, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3);
        g_ui.pw_preset_sel = m >= 0 ? m : -1;
    }
    if (!(g_ui.pw_touched & PW_T_CPUFREQ))
        g_ui.pwv_mhz = hw->cpu_mhz_limit > 0 ? hw->cpu_mhz_limit : hw->cpu_mhz_max;
    if (!(g_ui.pw_touched & PW_T_CPUTEMP))
        g_ui.pwv_cputemp = pw_cputemp_base(hw);
}

static void pw_refresh_limits(void)
{
    long t = ut_mono_ms();
    if (pw_lim_ms != 0 && t - pw_lim_ms <= 1000)
        return;
    pw_lim_known = ctrl_pl_limits(g_ui.hw, &pw_smin, &pw_smax,
                                  &pw_pmin, &pw_pmax, &pw_fmin, &pw_fmax);
    pw_lim_ms = t;
}

static unsigned pw_write_mask(const hw_state_t *hw)
{
    unsigned m = 0;
    if (g_ui.pwv_profile != (int)hw->profile)
        m |= PW_W_PROFILE;
    if (hw->asusd_ac != -2 && g_ui.pwv_asusd_ac != hw->asusd_ac)
        m |= PW_W_AC;
    if (hw->asusd_bat != -2 && g_ui.pwv_asusd_bat != hw->asusd_bat)
        m |= PW_W_BAT;
    if (g_ui.pwv_epp >= 0 && g_ui.pwv_epp != (int)hw->epp)
        m |= PW_W_EPP;
    if (pw_lim_known && g_ui.pwv_pl_off != hw->pl_off)
        m |= PW_W_PL_OFF;
    if (!g_ui.pwv_pl_off &&
        hw_pl_vals_valid(hw->pl_n, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3) &&
        ((g_ui.pw_touched & PW_T_PL) ||
         (hw->pl1 > 0 && g_ui.pwv_pl1 != hw->pl1) ||
         (hw->pl2 > 0 && g_ui.pwv_pl2 != hw->pl2) ||
         (hw->pl_n != 2 && hw->pl3 > 0 && g_ui.pwv_pl3 != hw->pl3)))
        m |= PW_W_PL;
    if (g_ui.pwv_gpuclock != hw->gpu_clock_lock)
        m |= PW_W_GPU;
    if (g_ui.pwv_cpuboost != hw->cpu_boost)
        m |= PW_W_BOOST;
    if ((g_ui.pw_touched & PW_T_CPUFREQ) &&
        g_ui.pwv_mhz > 0 && g_ui.pwv_mhz != hw->cpu_mhz_limit &&
        !(hw->cpu_mhz_limit <= 0 && g_ui.pwv_mhz >= hw->cpu_mhz_max))
        m |= PW_W_CPUFREQ;
    if (pw_cputemp_avail(hw) &&
        (g_ui.pw_touched & PW_T_CPUTEMP) && g_ui.pwv_cputemp > 0 &&
        (hw->cpu_temp_lim <= 0 || g_ui.pwv_cputemp != hw->cpu_temp_lim))
        m |= PW_W_CPUTEMP;
    if (cf_staged_n() > 0)
        m |= PW_W_CORES;
    return m;
}

void pw_recompute_dirty(void)
{
    pw_sync_untouched(g_ui.hw);
    g_ui.pw_dirty = pw_write_mask(g_ui.hw) != 0;
}

int pw_staged_count(void)
{
    return ws_popcount_u(pw_write_mask(g_ui.hw));
}

const char *pw_selected_desc(void)
{
    return PW_DESCS[ut_clamp_i(g_ui.pw_sel, 0, PW_ROWS - 1)];
}

static void pw_pl_base(const hw_state_t *hw, int *pl1, int *pl2, int *pl3)
{
    if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3)) {
        *pl1 = hw->pl1;
        *pl2 = hw->pl2;
        *pl3 = (hw->pl_n == 2) ? 0 : hw->pl3;
    } else if (hw->pl_set_valid &&
               hw_pl_vals_valid(hw->pl_n, hw->pl_set_1, hw->pl_set_2, hw->pl_set_3)) {
        *pl1 = hw->pl_set_1;
        *pl2 = hw->pl_set_2;
        *pl3 = (hw->pl_n == 2) ? 0 : hw->pl_set_3;
    } else {
        /* Never fabricate watt values when kernel read-back is unknown and
         * no power limit has been applied in this boot. */
        *pl1 = 0;
        *pl2 = 0;
        *pl3 = 0;
    }
}

static int pw_cputemp_base(const hw_state_t *hw)
{
    if (hw->cpu_temp_lim > 0)
        return hw->cpu_temp_lim;
    if (hw->cpu_temp_set_valid && hw->cpu_temp_set_c > 0)
        return hw->cpu_temp_set_c;
    return 0;
}

void pw_sync_from_hw(void)
{
    const hw_state_t *hw = g_ui.hw;
    pw_refresh_limits();
    g_ui.pwv_profile = (int)hw->profile;
    if (hw->asusd_ac != -2)
        g_ui.pwv_asusd_ac = hw->asusd_ac;
    if (hw->asusd_bat != -2)
        g_ui.pwv_asusd_bat = hw->asusd_bat;
    g_ui.pwv_epp = (int)hw->epp;
    pw_pl_base(hw, &g_ui.pwv_pl1, &g_ui.pwv_pl2, &g_ui.pwv_pl3);
    g_ui.pwv_gpuclock = hw->gpu_clock_lock;
    g_ui.pwv_mhz = hw->cpu_mhz_limit > 0 ? hw->cpu_mhz_limit : hw->cpu_mhz_max;
    g_ui.pwv_cputemp = pw_cputemp_base(hw);
    g_ui.pwv_cpuboost = hw->cpu_boost;
    g_ui.pwv_pl_off = pw_lim_known ? hw->pl_off : false;
    g_ui.ctl_mode_pick = false;
    g_ui.pw_quit_warned = false;
    g_ui.pw_touched = 0;
    {
        int m = pw_preset_match(hw->pl_n, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3);
        g_ui.pw_preset_sel = m >= 0 ? m : -1;
    }
    if (pw_row_hidden(g_ui.pw_sel))
        g_ui.pw_sel = PW_PL2;
    pw_recompute_dirty();
}

void pw_revert_all(void)
{
    hw_refresh_live(g_ui.hw);
    pw_sync_from_hw();
    cf_reset_staging();
    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
             "✓ power settings reverted to live values");
    g_ui.pw_msg_fail = false;
    g_ui.pw_msg_ms = ut_mono_ms();
    ut_log("power settings reverted");
}

static void pw_stage_preset(int pl1, int pl2, int pl3)
{
    int smin, smax, pmin, pmax, fmin, fmax;
    ctrl_pl_limits(g_ui.hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
    ctrl_pl_order(g_ui.hw->pl_n, &pl1, &pl2, &pl3, smin, smax, pmin, pmax, fmin, fmax);
    g_ui.pwv_pl1 = pl1;
    g_ui.pwv_pl2 = pl2;
    g_ui.pwv_pl3 = (g_ui.hw->pl_n == 2) ? 0 : pl3;
    g_ui.pwv_pl_off = false;
    g_ui.pw_touched |= PW_T_PL;
    pw_recompute_dirty();
}

static void pw_stage_preset_idx(int idx)
{
    g_ui.pw_preset_sel = idx;
    pw_stage_preset(PW_PRESET_WATTS[idx][0], PW_PRESET_WATTS[idx][1],
                    PW_PRESET_WATTS[idx][2]);
}

static void pw_nudge_row(int row, int dir)
{
    hw_state_t *hw = g_ui.hw;
    g_ui.pw_msg_ms = 0;
    switch (row) {
    case PW_PROFILE:
        g_ui.pwv_profile = (g_ui.pwv_profile +
                            (dir > 0 ? 1 : HW_PROF_COUNT - 1)) % HW_PROF_COUNT;
        g_ui.pw_touched |= PW_T_PROFILE;
        break;
    case PW_AC_AUTO:
    case PW_BAT_AUTO: {
        int live = row == PW_AC_AUTO ? hw->asusd_ac : hw->asusd_bat;
        if (live == -2) {
            ut_log("asusd auto-profile unavailable (asusd absent or unreadable)");
            return;
        }
        static const int cyc[4] = { -1, HW_QUIET, HW_BALANCED, HW_PERFORMANCE };
        int *v = row == PW_AC_AUTO ? &g_ui.pwv_asusd_ac : &g_ui.pwv_asusd_bat;
        int idx = 0;
        for (int c = 0; c < 4; c++)
            if (*v == cyc[c])
                idx = c;
        *v = cyc[(idx + (dir > 0 ? 1 : 3)) % 4];
        g_ui.pw_touched |= row == PW_AC_AUTO ? PW_T_AC_AUTO : PW_T_BAT_AUTO;
        break;
    }
    case PW_EPP:
        if (!hw->has_epp) {
            ut_log("epp: energy_performance_preference unavailable on this CPU");
            return;
        }
        if (g_ui.pwv_epp < 0)
            g_ui.pwv_epp = dir > 0 ? HW_EPP_POWER : HW_EPP_DEFAULT;
        else
            g_ui.pwv_epp = (g_ui.pwv_epp +
                            (dir > 0 ? 1 : HW_EPP_COUNT - 1)) % HW_EPP_COUNT;
        g_ui.pw_touched |= PW_T_EPP;
        break;
    case PW_MODE:
        if (g_ui.mode_n > 0) {
            g_ui.ctl_mode_idx = (g_ui.ctl_mode_idx +
                                 (dir > 0 ? 1 : g_ui.mode_n - 1)) % g_ui.mode_n;
            g_ui.ctl_mode_pick = true;
        }
        return;
    case PW_PL1: case PW_PL2: case PW_PL3: {
        int smin, smax, pmin, pmax, fmin, fmax;
        ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
        if (!hw_pl_vals_valid(hw->pl_n, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3)) {
            /* First step from unset ("--"): seed a conservative set */
            g_ui.pwv_pl1 = 45;
            g_ui.pwv_pl2 = 55;
            g_ui.pwv_pl3 = hw->pl_n == 2 ? 0 : 55;
        } else if (row == PW_PL1) {
            g_ui.pwv_pl1 += 5 * dir;
        } else if (row == PW_PL2) {
            g_ui.pwv_pl2 += 5 * dir;
        } else {
            g_ui.pwv_pl3 += 5 * dir;
        }
        g_ui.pwv_pl_off = false;
        ctrl_pl_order_from(hw->pl_n, row - PW_PL1,
                           &g_ui.pwv_pl1, &g_ui.pwv_pl2, &g_ui.pwv_pl3,
                           smin, smax, pmin, pmax, fmin, fmax);
        g_ui.pw_touched |= PW_T_PL;
        break;
    }
    case PW_PRESET:
        if (g_ui.pw_preset_sel < 0)
            g_ui.pw_preset_sel = dir > 0 ? 0 : 2;
        else
            g_ui.pw_preset_sel = (g_ui.pw_preset_sel + (dir > 0 ? 1 : 2)) % 3;
        pw_stage_preset_idx(g_ui.pw_preset_sel);
        return;
    case PW_PL_LIMITS:
        pw_refresh_limits();
        if (!pw_lim_known) {
            ut_log("pl limits: unavailable — %s exposes no safe maxima "
                   "(set %s manually)",
                   hw->pl_mode == HW_PL_INTEL_RAPL ? "intel-rapl" : "BIOS",
                   hw->pl_n == 2 ? "PL1/PL2" : "PL1/PL2/PL3");
            return;
        }
        if (!g_ui.pwv_pl_off) {
            int smin, smax, pmin, pmax, fmin, fmax;
            ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
            g_ui.pwv_pl1 = smax;
            g_ui.pwv_pl2 = pmax;
            g_ui.pwv_pl3 = hw->pl_n == 2 ? 0 : fmax;
            g_ui.pwv_pl_off = true;
        } else {
            g_ui.pwv_pl_off = false;
            if (!hw->pl_off) {
                pw_pl_base(hw, &g_ui.pwv_pl1, &g_ui.pwv_pl2, &g_ui.pwv_pl3);
            } else if (hw_pl_vals_valid(hw->pl_n, hw->pl_saved_1,
                                        hw->pl_saved_2, hw->pl_saved_3)) {
                g_ui.pwv_pl1 = hw->pl_saved_1;
                g_ui.pwv_pl2 = hw->pl_saved_2;
                g_ui.pwv_pl3 = hw->pl_n == 2 ? 0 : hw->pl_saved_3;
            }
        }
        g_ui.pw_touched |= PW_T_PL_OFF;
        break;
    case PW_GPUCLOCK: {
        int n = (int)(sizeof(PW_GPU_STEPS) / sizeof(PW_GPU_STEPS[0]));
        int idx = 0, best = 1 << 30;
        for (int i = 0; i < n; i++) {
            int d = abs(g_ui.pwv_gpuclock - PW_GPU_STEPS[i]);
            if (d < best) { best = d; idx = i; }
        }
        g_ui.pwv_gpuclock = PW_GPU_STEPS[(idx + (dir > 0 ? 1 : n - 1)) % n];
        g_ui.pw_touched |= PW_T_GPUCLOCK;
        break;
    }
    case PW_CPUBOOST:
        g_ui.pwv_cpuboost = !g_ui.pwv_cpuboost;
        g_ui.pw_touched |= PW_T_CPUBOOST;
        break;
    case PW_CPUFREQ: {
        int v = g_ui.pwv_mhz + 100 * dir;
        if (hw->cpu_mhz_max > 0)
            v = ut_clamp_i(v, hw->cpu_mhz_min, hw->cpu_mhz_max);
        g_ui.pwv_mhz = v;
        g_ui.pw_touched |= PW_T_CPUFREQ;
        break;
    }
    case PW_CPUTEMP: {
        int lo = 0, hi = 0;
        if (!ctrl_cpu_temp_range(hw, &lo, &hi)) {
            ut_log("cpu temp limit: unavailable (BIOS locked or unsupported)");
            return;
        }
        if (g_ui.pwv_cputemp <= 0)
            g_ui.pwv_cputemp = ut_clamp_i(dir < 0 ? hi - 10 : hi - 5, lo, hi);
        else
            g_ui.pwv_cputemp = ut_clamp_i(g_ui.pwv_cputemp + dir, lo, hi);
        g_ui.pw_touched |= PW_T_CPUTEMP;
        break;
    }
    default:
        break;
    }
    pw_recompute_dirty();
}

static const char *pw_asusd_name(int v)
{
    if (v == -1) return "off";
    if (v >= 0 && v < HW_PROF_COUNT) return hw_profile_name((hw_profile_t)v);
    return "--";
}

static void pw_diff_summary(char *out, size_t n)
{
    const hw_state_t *hw = g_ui.hw;
    unsigned wm = pw_write_mask(hw);
    char e[48];
    int off = 0;
    out[0] = '\0';

    if (wm & PW_W_PROFILE) {
        snprintf(e, sizeof(e), "profile %s", hw_profile_name((hw_profile_t)g_ui.pwv_profile));
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_AC) {
        snprintf(e, sizeof(e), "AC auto %s", pw_asusd_name(g_ui.pwv_asusd_ac));
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_BAT) {
        snprintf(e, sizeof(e), "bat auto %s", pw_asusd_name(g_ui.pwv_asusd_bat));
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_EPP) {
        snprintf(e, sizeof(e), "EPP %s", hw_epp_name((hw_epp_t)g_ui.pwv_epp));
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_PL_OFF) {
        ws_sum_app(out, n, &off, g_ui.pwv_pl_off ? "PL limits off" : "PL limits on");
    } else if (wm & PW_W_PL) {
        int watts = 0;
        int b1 = hw->pl1 > 0 ? hw->pl1 : (hw->pl_set_valid ? hw->pl_set_1 : 0);
        int b2 = hw->pl2 > 0 ? hw->pl2 : (hw->pl_set_valid ? hw->pl_set_2 : 0);
        int b3 = hw->pl_n == 2 ? 0 : (hw->pl3 > 0 ? hw->pl3 : (hw->pl_set_valid ? hw->pl_set_3 : 0));
        if (b1 > 0 && g_ui.pwv_pl1 != b1) {
            snprintf(e, sizeof(e), "PL1 %d→%d W", b1, g_ui.pwv_pl1);
            ws_sum_app(out, n, &off, e); watts++;
        } else if (b1 <= 0 && g_ui.pwv_pl1 > 0) {
            snprintf(e, sizeof(e), "PL1 →%d W", g_ui.pwv_pl1);
            ws_sum_app(out, n, &off, e); watts++;
        }
        if (b2 > 0 && g_ui.pwv_pl2 != b2) {
            snprintf(e, sizeof(e), "PL2 %d→%d W", b2, g_ui.pwv_pl2);
            ws_sum_app(out, n, &off, e); watts++;
        }
        if (hw->pl_n != 2 && b3 > 0 && g_ui.pwv_pl3 != b3) {
            snprintf(e, sizeof(e), "PL3 %d→%d W", b3, g_ui.pwv_pl3);
            ws_sum_app(out, n, &off, e); watts++;
        }
        if (!watts) {
            if (hw->pl_n == 2)
                snprintf(e, sizeof(e), "PL %d/%d W", g_ui.pwv_pl1, g_ui.pwv_pl2);
            else
                snprintf(e, sizeof(e), "PL %d/%d/%d W",
                         g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3);
            ws_sum_app(out, n, &off, e);
        }
    }
    if (wm & PW_W_GPU) {
        if (g_ui.pwv_gpuclock > 0 && hw->gpu_clock_lock > 0)
            snprintf(e, sizeof(e), "GPU %d→%d MHz", hw->gpu_clock_lock, g_ui.pwv_gpuclock);
        else if (g_ui.pwv_gpuclock > 0)
            snprintf(e, sizeof(e), "GPU lock %d MHz", g_ui.pwv_gpuclock);
        else
            snprintf(e, sizeof(e), "GPU lock reset");
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_BOOST)
        ws_sum_app(out, n, &off, g_ui.pwv_cpuboost ? "CPU boost on" : "CPU boost off");
    if (wm & PW_W_CPUFREQ) {
        if (hw->cpu_mhz_limit > 0)
            snprintf(e, sizeof(e), "CPU %d→%d MHz", hw->cpu_mhz_limit, g_ui.pwv_mhz);
        else
            snprintf(e, sizeof(e), "CPU →%d MHz", g_ui.pwv_mhz);
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_CPUTEMP) {
        int bct = pw_cputemp_base(hw);
        const char *ctag = (hw->cpu_vendor == HW_CPU_INTEL) ? "TCC" : "Tctl";
        if (bct > 0 && bct != g_ui.pwv_cputemp)
            snprintf(e, sizeof(e), "%s %d→%d °C", ctag, bct, g_ui.pwv_cputemp);
        else
            snprintf(e, sizeof(e), "%s →%d °C", ctag, g_ui.pwv_cputemp);
        ws_sum_app(out, n, &off, e);
    }
    if (wm & PW_W_CORES) {
        snprintf(e, sizeof(e), "cores: %d staged", cf_staged_n());
        ws_sum_app(out, n, &off, e);
    }
}

void pw_apply_writes(hw_state_t *hw, int *fails_out, char *sum, size_t sumn)
{
    int fails = 0;
    unsigned wm = pw_write_mask(hw);
    pw_diff_summary(sum, sumn);
    ut_progress("power: applying");

    /* 1. Platform profile & asusd auto-profiles MUST run BEFORE EPP / boost /
     * CPU ceilings / SMU PPT / Tctl writes: platform_profile transitions
     * trigger power-profiles-daemon (governor + per-CPU boost), asusd
     * (linked EPP), and ASUS EC (SMU limit reset) asynchronously. */
    bool prof_changed = (wm & (PW_W_PROFILE | PW_W_AC | PW_W_BAT)) != 0;
    long prof_ms = 0;
    if (wm & PW_W_PROFILE) {
        if (ctrl_set_profile(hw, (hw_profile_t)g_ui.pwv_profile) != 0)
            fails++;
    }
    if (wm & (PW_W_AC | PW_W_BAT)) {
        int ac = (wm & PW_W_AC) ? g_ui.pwv_asusd_ac : -2;
        int bat = (wm & PW_W_BAT) ? g_ui.pwv_asusd_bat : -2;
        if (ctrl_set_asusd_auto(hw, ac, bat) != 0)
            fails++;
    }
    if (prof_changed)
        prof_ms = ut_mono_ms();
    if (wm & PW_W_PROFILE) {
        int enf = hw_asusd_enforced(hw);
        if (enf >= 0 && g_ui.pwv_profile != enf)
            strncat(sum, " · asusd will revert (auto on)", sumn - strlen(sum) - 1);
    }

    /* 2. Let power-profiles-daemon / asusd / EC settle after a profile write */
    if (prof_changed && !ut_sys_root() &&
        (wm & (PW_W_EPP | PW_W_BOOST | PW_W_CPUFREQ | PW_W_CORES |
               PW_W_PL_OFF | PW_W_PL | PW_W_CPUTEMP)))
        usleep(300000);

    if (wm & PW_W_BOOST) {
        if (ctrl_set_cpu_boost(hw, g_ui.pwv_cpuboost) != 0)
            fails++;
    }
    if (wm & PW_W_EPP) {
        if (ctrl_set_epp(hw, (hw_epp_t)g_ui.pwv_epp) != 0)
            fails++;
    }
    if (wm & PW_W_GPU) {
        if (g_ui.pwv_gpuclock > 0) {
            if (ctrl_gpu_clock_lock(hw, g_ui.pwv_gpuclock) != 0)
                fails++;
        } else if (ctrl_gpu_clock_reset(hw) != 0) {
            fails++;
        }
    }
    int cf_ids[HW_CPU_MAX], cf_vals[HW_CPU_MAX], cf_n = 0;
    cf_capture_staged(hw, cf_ids, cf_vals, &cf_n);
    if (wm & PW_W_CPUFREQ) {
        int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
        int all_vals[HW_CPU_MAX];
        for (int i = 0; i < ncpus; i++)
            all_vals[i] = g_ui.pwv_mhz;
        if (ncpus <= 0 ||
            ctrl_apply_cpu_ceilings(hw, hw->cpu_ids, all_vals, ncpus,
                                    prof_changed) != 0)
            fails++;
    }
    if (cf_n > 0) {
        ut_progress("core limits: writing");
        int cfails = 0;
        cf_apply_list(hw, cf_ids, cf_vals, cf_n, &cfails);
        fails += cfails;
    }

    /* Wait after a profile write before writing PL/Tctl so EC profile
     * power-table flushes finish first (live-measured on Dragon Range:
     * second EC flush lands ~1.5 s post-switch; 3000 ms for ryzen_smu/ryzenadj,
     * 1000 ms for armoury/RAPL). */
    if (prof_changed && !ut_sys_root() &&
        (wm & (PW_W_PL_OFF | PW_W_PL | PW_W_CPUTEMP))) {
        long target = (hw->pl_mode == HW_PL_RYZEN_SMU ||
                       hw->pl_mode == HW_PL_RYZENADJ) ? 3000 : 1000;
        long rem = target - (ut_mono_ms() - prof_ms);
        if (rem > 0) {
            ut_progress("ec: settling after profile switch");
            usleep((useconds_t)rem * 1000u);
        }
    }

    if (wm & PW_W_PL_OFF) {
        if (g_ui.pwv_pl_off ? ctrl_pl_off(hw) != 0 : ctrl_pl_restore(hw) != 0)
            fails++;
    }
    if (wm & PW_W_PL) {
        int prc = ctrl_set_pl(hw, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3);
        if (prc != 0 && prof_changed) {
            usleep(200000);
            prc = ctrl_set_pl(hw, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3);
        }
        if (prc != 0)
            fails++;
    }
    if (wm & PW_W_CPUTEMP) {
        int trc = ctrl_set_cpu_temp(hw, g_ui.pwv_cputemp);
        if (trc != 0 && prof_changed) {
            usleep(200000);
            trc = ctrl_set_cpu_temp(hw, g_ui.pwv_cputemp);
        }
        if (trc != 0)
            fails++;
    }
    hw_refresh_live(hw);
    *fails_out = fails;
}

static void pw_row_range(int row, char *out, size_t n)
{
    switch (row) {
    case PW_PL1: snprintf(out, n, "%d–%d", pw_smin, pw_smax); break;
    case PW_PL2: snprintf(out, n, "%d–%d", pw_pmin, pw_pmax); break;
    case PW_PL3: snprintf(out, n, "%d–%d", pw_fmin, pw_fmax); break;
    case PW_GPUCLOCK:
        if (g_ui.hw->gpu_mhz_max > 0)
            snprintf(out, n, "0=reset | 800–%d", g_ui.hw->gpu_mhz_max);
        else
            snprintf(out, n, "0=reset | 800+");
        break;
    case PW_CPUFREQ:
        if (g_ui.hw->cpu_mhz_max > 0)
            snprintf(out, n, "%d–%d", g_ui.hw->cpu_mhz_min, g_ui.hw->cpu_mhz_max);
        else
            out[0] = '\0';
        break;
    case PW_CPUTEMP: {
        int lo = 0, hi = 0;
        if (ctrl_cpu_temp_range(g_ui.hw, &lo, &hi))
            snprintf(out, n, "%d–%d °C", lo, hi);
        else
            out[0] = '\0';
        break;
    }
    default:
        out[0] = '\0';
    }
}

static bool pw_row_numeric(int row)
{
    return row == PW_PL1 || row == PW_PL2 || row == PW_PL3 ||
           row == PW_GPUCLOCK || row == PW_CPUFREQ || row == PW_CPUTEMP;
}

static int pw_staged_value(int row)
{
    switch (row) {
    case PW_PL1:      return g_ui.pwv_pl1;
    case PW_PL2:      return g_ui.pwv_pl2;
    case PW_PL3:      return g_ui.pwv_pl3;
    case PW_GPUCLOCK: return g_ui.pwv_gpuclock;
    case PW_CPUFREQ:  return g_ui.pwv_mhz;
    case PW_CPUTEMP: {
        if (g_ui.pwv_cputemp > 0)
            return g_ui.pwv_cputemp;
        int lo = CTRL_CPU_TEMP_MIN, hi = CTRL_CPU_TEMP_MAX;
        (void)ctrl_cpu_temp_range(g_ui.hw, &lo, &hi);
        return ut_clamp_i(85, lo, hi);
    }
    default:          return 0;
    }
}

static void pw_commit_typed(void)
{
    hw_state_t *hw = g_ui.hw;
    for (const char *p = g_ui.pw_input.buf; *p; p++) {
        if (*p < '0' || *p > '9') {
            ut_log("edit: digits only — dropped");
            return;
        }
    }
    int v = atoi(g_ui.pw_input.buf);
    g_ui.pw_msg_ms = 0;
    switch (g_ui.pw_sel) {
    case PW_PL1: case PW_PL2: case PW_PL3: {
        int smin, smax, pmin, pmax, fmin, fmax;
        ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
        if (g_ui.pwv_pl1 <= 0) g_ui.pwv_pl1 = v;
        if (g_ui.pwv_pl2 <= 0) g_ui.pwv_pl2 = v;
        if (hw->pl_n != 2 && g_ui.pwv_pl3 <= 0) g_ui.pwv_pl3 = v;
        if (g_ui.pw_sel == PW_PL1) g_ui.pwv_pl1 = v;
        else if (g_ui.pw_sel == PW_PL2) g_ui.pwv_pl2 = v;
        else g_ui.pwv_pl3 = v;
        g_ui.pwv_pl_off = false;
        ctrl_pl_order_from(hw->pl_n, g_ui.pw_sel - PW_PL1,
                           &g_ui.pwv_pl1, &g_ui.pwv_pl2, &g_ui.pwv_pl3,
                           smin, smax, pmin, pmax, fmin, fmax);
        g_ui.pw_touched |= PW_T_PL;
        break;
    }
    case PW_GPUCLOCK:
        g_ui.pwv_gpuclock = v > 0 ? ut_clamp_i(v, 200,
                                               hw->gpu_mhz_max > 0 ? hw->gpu_mhz_max : 4096)
                                  : 0;
        g_ui.pw_touched |= PW_T_GPUCLOCK;
        break;
    case PW_CPUFREQ:
        if (hw->cpu_mhz_max > 0)
            v = ut_clamp_i(v, hw->cpu_mhz_min, hw->cpu_mhz_max);
        g_ui.pwv_mhz = v;
        g_ui.pw_touched |= PW_T_CPUFREQ;
        break;
    case PW_CPUTEMP: {
        int lo = 0, hi = 0;
        if (!ctrl_cpu_temp_range(hw, &lo, &hi)) {
            ut_log("cpu temp limit: unavailable (BIOS locked or unsupported)");
            return;
        }
        g_ui.pwv_cputemp = ut_clamp_i(v, lo, hi);
        g_ui.pw_touched |= PW_T_CPUTEMP;
        break;
    }
    default:
        return;
    }
    pw_recompute_dirty();
}

static void draw_power_list(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    const hw_state_t *hw = g_ui.hw;
    int x = r->x, w = r->w;
    if (w < 16 || r->h < 5)
        return;

    pw_sync_untouched(hw);

    char spl[64], sppt[64], fppt[64], gclk[56], cfq[56], ctmp[64];
    char cb[32], lim[48], modev[80];
    char rspl[24], rsppt[24], rfppt[24], rcfq[32], rctmp[24];
    pw_refresh_limits();
    if (pw_lim_known) {
        snprintf(rspl,  sizeof(rspl),  "%d–%d", pw_smin, pw_smax);
        snprintf(rsppt, sizeof(rsppt), "%d–%d", pw_pmin, pw_pmax);
        snprintf(rfppt, sizeof(rfppt), "%d–%d", pw_fmin, pw_fmax);
    } else {
        rspl[0] = rsppt[0] = rfppt[0] = '\0';
    }
    if (hw->cpu_mhz_max > 0)
        snprintf(rcfq, sizeof(rcfq), "%d–%d", hw->cpu_mhz_min, hw->cpu_mhz_max);
    else
        rcfq[0] = '\0';
    {
        int ct_lo = 0, ct_hi = 0;
        if (ctrl_cpu_temp_range(hw, &ct_lo, &ct_hi))
            snprintf(rctmp, sizeof(rctmp), "%d–%d", ct_lo, ct_hi);
        else
            rctmp[0] = '\0';
    }

    bool pl_touch = (g_ui.pw_touched & PW_T_PL) != 0;
    bool ct_touch = (g_ui.pw_touched & PW_T_CPUTEMP) != 0;
    bool pl_mem = hw->pl_set_valid && !hw->pl_set_off;
    ws_fmt_val_ppt(spl,  sizeof(spl),  hw->pl1, hw->pl_set_1,
                pl_mem, g_ui.pwv_pl1, pl_touch, rspl);
    ws_fmt_val_ppt(sppt, sizeof(sppt), hw->pl2, hw->pl_set_2,
                pl_mem, g_ui.pwv_pl2, pl_touch, rsppt);
    ws_fmt_val_ppt(fppt, sizeof(fppt), hw->pl3, hw->pl_set_3,
                pl_mem, g_ui.pwv_pl3, pl_touch, rfppt);
    if (!pw_cputemp_avail(hw))
        snprintf(ctmp, sizeof(ctmp), "-- (BIOS locked / unsupported)");
    else
        ws_fmt_val_mem_int(ctmp, sizeof(ctmp), hw->cpu_temp_lim, hw->cpu_temp_set_c,
                        hw->cpu_temp_set_valid, g_ui.pwv_cputemp, ct_touch,
                        " °C", rctmp);
    {
        char lg[24], sg[24];
        if (hw->gpu_clock_lock > 0) snprintf(lg, sizeof(lg), "%d MHz", hw->gpu_clock_lock);
        else snprintf(lg, sizeof(lg), "driver default");
        if (g_ui.pwv_gpuclock > 0) snprintf(sg, sizeof(sg), "%d MHz", g_ui.pwv_gpuclock);
        else snprintf(sg, sizeof(sg), "driver default");
        if (hw->gpu_clock_lock > 0 && hw->gpu_clock_from_mem &&
            g_ui.pwv_gpuclock == hw->gpu_clock_lock)
            snprintf(gclk, sizeof(gclk), "%d MHz (set)", hw->gpu_clock_lock);
        else
            ws_fmt_val_enum(gclk, sizeof(gclk), lg, sg);
    }
    ws_fmt_val_int(cfq, sizeof(cfq), hw->cpu_mhz_limit, g_ui.pwv_mhz, " MHz", rcfq);
    {
        static int fw_badge;
        if (!fw_badge && hw->cpu_temp >= PW_FW_TEMP_ON) {
            fw_badge = 1;
            ut_log("cpu ceiling: firmware-managed at %d °C — oscillation expected",
                   hw->cpu_temp);
        } else if (fw_badge && hw->cpu_temp > 0 && hw->cpu_temp <= PW_FW_TEMP_OFF) {
            fw_badge = 0;
        }
        if (fw_badge) {
            size_t cl = strlen(cfq);
            snprintf(cfq + cl, sizeof(cfq) - cl, " · firmware");
        }
    }
    ws_fmt_val_bool(cb, sizeof(cb), hw->cpu_boost, g_ui.pwv_cpuboost);
    if (!pw_lim_known)
        snprintf(lim, sizeof(lim),
                 hw->pl_mode == HW_PL_INTEL_RAPL
                     ? "-- (powercap max unavailable)"
                     : "-- (BIOS limits unavailable)");
    else if (g_ui.pwv_pl_off != hw->pl_off)
        snprintf(lim, sizeof(lim), "%s → %s ●",
                 hw->pl_off ? "removed (max)" : "on",
                 g_ui.pwv_pl_off ? "removed (max)" : "on");
    else if (hw->pl_off && hw->pl_set_valid && hw->pl_set_off)
        snprintf(lim, sizeof(lim), "removed (max) (set)");
    else
        snprintf(lim, sizeof(lim), "%s", hw->pl_off ? "removed (max)" : "on");

    char prof[80], epp[64];
    ws_fmt_val_enum(prof, sizeof(prof), hw_profile_name(hw->profile),
                 hw_profile_name((hw_profile_t)g_ui.pwv_profile));
    if (hw->charge_mode == 2) {
        size_t pl = strlen(prof);
        snprintf(prof + pl, sizeof(prof) - pl, " · USB-C PD");
    }
    {
        static int prev_conflict = 0, prev_enf = -1;
        int enf = hw_asusd_enforced(hw);
        bool conflict = enf >= 0 && enf != (int)hw->profile;
        if (conflict) {
            char mark[40];
            if (g_ui.pwv_profile == (int)hw->profile)
                snprintf(mark, sizeof(mark), " ⚠asusd: %s",
                         hw_profile_name((hw_profile_t)enf));
            else
                snprintf(mark, sizeof(mark), " ⚠asusd");
            size_t pl = strlen(prof);
            snprintf(prof + pl, sizeof(prof) - pl, "%s", mark);
            if (!prev_conflict || prev_enf != enf)
                ut_log("asusd %s takeover: %s will return on next power event",
                       hw->ac_online ? "AC" : "battery",
                       hw_profile_name((hw_profile_t)enf));
        }
        prev_conflict = conflict;
        prev_enf = conflict ? enf : -1;
    }

    char acv[48], bav[48];
    if (hw->asusd_ac == -2)
        snprintf(acv, sizeof(acv), "-- (asusd absent)");
    else
        ws_fmt_val_enum(acv, sizeof(acv), pw_asusd_name(hw->asusd_ac),
                     pw_asusd_name(g_ui.pwv_asusd_ac));
    if (hw->asusd_bat == -2)
        snprintf(bav, sizeof(bav), "-- (asusd absent)");
    else
        ws_fmt_val_enum(bav, sizeof(bav), pw_asusd_name(hw->asusd_bat),
                     pw_asusd_name(g_ui.pwv_asusd_bat));
    ws_fmt_val_enum(epp, sizeof(epp), hw_epp_name(hw->epp),
                 hw_epp_name((hw_epp_t)g_ui.pwv_epp));
    ws_mode_val(modev, sizeof(modev));

    int armed = pw_preset_match(hw->pl_n, g_ui.pwv_pl1, g_ui.pwv_pl2, g_ui.pwv_pl3);

    const char *vals[PW_ROWS] = {
        prof, acv, bav, epp, modev,
        "", spl, sppt, fppt, lim,
        gclk, cb, cfq, ctmp,
    };
    bool is_two = (hw->pl_n == 2);
    const char *labels[PW_ROWS] = {
        "Platform profile", "AC auto-profile", "Battery auto-profile",
        "EPP preference", "Quick mode",
        "Presets",
        is_two ? "PL1 (sustained)" : "PL1 (SPL)",
        is_two ? "PL2 (short boost)" : "PL2 (SPPT)",
        "PL3 (FPPT)",
        "Power limits",
        "GPU clock limit", "CPU boost", "CPU clock limit", "CPU temp limit",
    };

    char sum[160];
    pw_diff_summary(sum, sizeof(sum));
    int y0 = r->y;
    if (g_ui.pw_typing) {
        char disp[64], line[144], rng[32];
        tin_format(&g_ui.pw_input, disp, sizeof(disp), true);
        pw_row_range(g_ui.pw_sel, rng, sizeof(rng));
        if (rng[0])
            snprintf(line, sizeof(line), "edit %s (%s): %s   (Enter stage · Esc cancel)",
                     labels[g_ui.pw_sel], rng, disp);
        else
            snprintf(line, sizeof(line), "edit %s: %s   (Enter stage · Esc cancel)",
                     labels[g_ui.pw_sel], disp);
        ui_putln(n, x, y0, w, line, pal->accent, true);
        y0 += 2;
    }

    int foot_h = sum[0] ? 2 : 0;
    int budget = (r->y + r->h) - y0 - foot_h;
    if (budget < 1)
        budget = 1;
    pw_view_clamp(budget);
    int top_line = pw_slot(g_ui.pw_top) - (pw_group_name(g_ui.pw_top) ? 1 : 0);

    int ln = 0;
    for (int i = g_ui.pw_top; i < PW_ROWS && ln < budget; i++) {
        if (pw_row_hidden(i))
            continue;
        int y = y0 + ln;
        const char *gn = pw_group_name(i);
        if (gn) {
            ws_draw_group_hdr(n, x, y, w, gn);
            ln++;
            if (ln >= budget)
                break;
            y = y0 + ln;
        }
        bool sel = !g_ui.pw_in_cores && (i == g_ui.pw_sel);
        if (i == PW_PRESET) {
            int lw = w * 42 / 100;
            if (lw < 18) lw = 18;
            if (lw > 28) lw = 28;
            char plab[32];
            snprintf(plab, sizeof(plab), "%s%s", sel ? "▸ " : "  ", labels[i]);
            ui_putln(n, x, y, lw, plab, sel ? pal->accent : pal->text, sel);
            ui_btndef_t btns[3];
            for (int b = 0; b < 3; b++)
                btns[b] = (ui_btndef_t){ PW_PRESET_NAMES[b], b == armed,
                                         TGT(TGT_PANEL_WORKSPACE,
                                             ACT_WS_PW_PRESET_BASE + b) };
            int cx = ui_btn_row(n, y, x + lw, w - lw, btns, 3);
            if (armed < 0 && g_ui.pwv_pl1 > 0 && cx + 7 <= x + w)
                ui_putln(n, cx, y, 7, "custom", pal->muted, false);
            tgt_register(x, y, lw, 1, TGT(TGT_PANEL_WORKSPACE, ACT_WS_PW_BASE + i));
        } else {
            ui_row(n, x, y, w, labels[i], vals[i], sel);
            tgt_register(x, y, w, 1, TGT(TGT_PANEL_WORKSPACE, ACT_WS_PW_BASE + i));
        }
        ln++;
    }

    int vis_rows = PW_ROWS - (pw_row_hidden(PW_PL3) ? 1 : 0);
    bool more_below = top_line + budget - 1 < vis_rows + PW_GROUPS_N - 1;
    if (g_ui.pw_top > 0 || more_below) {
        char mk[8] = "";
        if (g_ui.pw_top > 0) strcat(mk, "▲");
        if (more_below) strcat(mk, "▼");
        ui_putln(n, x + w - 2, r->y, 3, mk, pal->muted, false);
    }

    if (sum[0] && r->h >= 5) {
        int py = r->y + r->h - 1;
        char prev[176];
        snprintf(prev, sizeof(prev), "will write: %s", sum);
        ui_putln(n, x, py, w, prev, pal->warn, false);
    }
}

void panel_power_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    const hw_state_t *hw = g_ui.hw;

    if (hw->cpu_n <= 0) {
        draw_power_list(n, r);
        return;
    }

    if (r->w >= 89) {
        /* wide terminal: Power list left + hairline + inline CORE LIMITS right */
        int lw = ut_clamp_i(r->w * 54 / 100, 50, 62);
        rect_t pr = { r->x, r->y, lw, r->h };
        rect_t cr = { r->x + lw + 3, r->y, r->w - lw - 3, r->h };
        draw_power_list(n, &pr);
        ui_vline(n, r->x + lw + 1, r->y, r->h, pal->border);
        editor_corefreq_draw(n, &cr);
    } else if (r->h >= 28) {
        /* narrower but tall: Power list top + inline CORE LIMITS below */
        int ph = 18;
        rect_t pr = { r->x, r->y, r->w, ph };
        rect_t cr = { r->x, r->y + ph + 1, r->w, r->h - ph - 1 };
        draw_power_list(n, &pr);
        ui_hline(n, r->x, r->y + ph, r->w, pal->border);
        editor_corefreq_draw(n, &cr);
    } else if (g_ui.pw_in_cores) {
        /* tiny terminal: focused pane fills the workspace cleanly */
        editor_corefreq_draw(n, r);
    } else {
        draw_power_list(n, r);
    }
}


void panel_power_key(uint32_t key)
{
    if (g_ui.pw_in_cores) {
        editor_corefreq_key(key);
        return;
    }
    if (g_ui.pw_typing) {
        if (key == NCKEY_ESC) {
            g_ui.pw_typing = false;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            g_ui.pw_typing = false;
            if (g_ui.pw_input.buf[0])
                pw_commit_typed();
            return;
        }
        tin_key(&g_ui.pw_input, key);
        return;
    }
    switch (key) {
    case 'j': case NCKEY_DOWN: g_ui.pw_sel = pw_step_sel(g_ui.pw_sel, +1); return;
    case 'k': case NCKEY_UP:   g_ui.pw_sel = pw_step_sel(g_ui.pw_sel, -1); return;
    case 'h': case NCKEY_LEFT: pw_nudge_row(g_ui.pw_sel, -1); return;
    case 'l': case NCKEY_RIGHT: pw_nudge_row(g_ui.pw_sel, +1); return;
    case 'w': case 'W':
        ui_spawn_apply(APPLY_POWER, "power settings", "");
        return;
    case NCKEY_ENTER: case '\r': case '\n': case ' ':
        if (g_ui.pw_sel == PW_MODE) {
            if (g_ui.mode_n > 0)
                ui_spawn_apply(APPLY_MODE, "mode",
                               g_ui.modes[ut_clamp_i(g_ui.ctl_mode_idx, 0,
                                                     g_ui.mode_n - 1)].name);
        } else if (g_ui.pw_sel == PW_CPUFREQ && !g_ui.pw_dirty) {
            editor_corefreq_open();
        } else if (g_ui.pw_sel == PW_CPUBOOST && key == ' ') {
            pw_nudge_row(PW_CPUBOOST, +1);
        } else {
            ui_spawn_apply(APPLY_POWER, "power settings", "");
        }
        return;
    case 'r': case 'R':
        pw_revert_all();
        return;
    case 'c': case 'C':
        editor_corefreq_open();
        return;
    case 'e': case 'E':
        if (g_ui.pw_sel == PW_CPUTEMP && !pw_cputemp_avail(g_ui.hw)) {
            ut_log("cpu temp limit: unavailable on Intel CPU (AMD Tctl only)");
            return;
        }
        if (pw_row_numeric(g_ui.pw_sel)) {
            int cur = pw_staged_value(g_ui.pw_sel);
            if (cur > 0) {
                char seed[16];
                snprintf(seed, sizeof(seed), "%d", cur);
                tin_set(&g_ui.pw_input, seed);
            } else {
                tin_clear(&g_ui.pw_input);
            }
            g_ui.pw_typing = true;
            g_ui.pw_msg_ms = 0;
        }
        return;
    default:
        return;
    }
}

bool panel_power_act(int id)
{
    if (id >= ACT_WS_PW_PRESET_BASE && id < ACT_WS_PW_PRESET_BASE + 3) {
        if (g_ui.view == VIEW_POWER) {
            g_ui.pw_in_cores = false;
            pw_stage_preset_idx(id - ACT_WS_PW_PRESET_BASE);
        }
        return true;
    }
    if (id >= ACT_WS_PW_BASE && id < ACT_WS_PW_BASE + PW_ROWS) {
        int row = id - ACT_WS_PW_BASE;
        bool was_cores = g_ui.pw_in_cores;
        g_ui.pw_in_cores = false;
        if (!was_cores && row == g_ui.pw_sel) {
            if (row == PW_MODE && g_ui.mode_n > 0)
                ui_spawn_apply(APPLY_MODE, "mode",
                               g_ui.modes[ut_clamp_i(g_ui.ctl_mode_idx, 0,
                                                     g_ui.mode_n - 1)].name);
            else
                pw_nudge_row(row, +1);
        } else {
            g_ui.pw_sel = row;
        }
        return true;
    }
    return false;
}
