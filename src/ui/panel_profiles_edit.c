#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_profiles_internal.h"
#include "../cmds.h"
#include "../control.h"
#include "../util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- saved fan curve matching & selection for snapshots ----------------- */

static const char *snap_side_name(int side)
{
    return side == 2 ? "MID" : (side == 1 ? "GPU" : "CPU");
}

/* Check if an 8-point curve matches a saved fan curve or OEM reference.
 * Returns >= 0 saved curve index, -2..-4 for Quiet/Balanced/Perf ref, -1 none. */
int pp_identify_curve_source(const fan_curve_t *fc8, int side,
                             char *tag, size_t tagn)
{
    if (tag && tagn)
        tag[0] = '\0';
    for (int i = 0; i < g_ui.fc_n; i++) {
        if (!pp_fc_ok[i])
            continue;
        bool has = side == 2 ? pp_fc_meta[i].has_mid
                 : side == 1 ? pp_fc_meta[i].has_gpu : pp_fc_meta[i].has_cpu;
        const fan_curve_t *cand = side == 2 ? &pp_fc_meta[i].mid
                                : side == 1 ? &pp_fc_meta[i].gpu
                                            : &pp_fc_meta[i].cpu;
        if (has && fan_curves_equal(fc8, cand)) {
            if (tag && tagn)
                snprintf(tag, tagn, "[%s]", g_ui.fcurves[i]);
            return i;
        }
    }
    for (int p = 0; p < 3; p++) {
        fan_curve_t ref_c, ref_g, ref_m;
        bool ok = (side == 2)
                      ? (fan_preset_builtin_mid((fan_preset_t)p, &ref_m) == 0)
                      : (fan_preset_builtin((fan_preset_t)p, &ref_c, &ref_g) == 0);
        const fan_curve_t *ref = side == 2 ? &ref_m : (side == 1 ? &ref_g : &ref_c);
        if (ok && fan_curves_equal(fc8, ref)) {
            if (tag && tagn)
                snprintf(tag, tagn, "[%s ref]", fan_preset_name((fan_preset_t)p));
            return -2 - p;
        }
    }
    return -1;
}

static int find_fcurve_by_name(const char *query)
{
    if (!query || !query[0])
        return -1;
    char safe[FCURVE_NAME_MAX];
    profile_sanitize_name(query, safe, sizeof(safe));
    for (int i = 0; i < g_ui.fc_n; i++) {
        if (ut_ascii_ieq(g_ui.fcurves[i], query) ||
            ut_ascii_ieq(g_ui.fcurves[i], safe))
            return i;
    }
    return -1;
}

static void apply_fcurve_to_snap_side(profile_meta_t *m, const fcurve_meta_t *fm,
                                      int side)
{
    if (side == 0) {
        if (fm->cpu_on == 0 && !fm->has_cpu) {
            m->fan_cpu_on = 0;
            m->fan_cpu_t[0] = m->fan_cpu_p[0] = '\0';
        } else if (fm->has_cpu) {
            m->fan_cpu_on = fm->cpu_on == 0 ? 0 : 1;
            fan_to_csv(&fm->cpu, m->fan_cpu_t, sizeof(m->fan_cpu_t),
                       m->fan_cpu_p, sizeof(m->fan_cpu_p));
        }
    } else if (side == 1) {
        if (fm->gpu_on == 0 && !fm->has_gpu) {
            m->fan_gpu_on = 0;
            m->fan_gpu_t[0] = m->fan_gpu_p[0] = '\0';
        } else if (fm->has_gpu) {
            m->fan_gpu_on = fm->gpu_on == 0 ? 0 : 1;
            fan_to_csv(&fm->gpu, m->fan_gpu_t, sizeof(m->fan_gpu_t),
                       m->fan_gpu_p, sizeof(m->fan_gpu_p));
        }
    } else {
        if (fm->mid_on == 0 && !fm->has_mid) {
            m->fan_mid_on = 0;
            m->fan_mid_t[0] = m->fan_mid_p[0] = '\0';
        } else if (fm->has_mid) {
            m->fan_mid_on = fm->mid_on == 0 ? 0 : 1;
            fan_to_csv(&fm->mid, m->fan_mid_t, sizeof(m->fan_mid_t),
                       m->fan_mid_p, sizeof(m->fan_mid_p));
        }
    }
}

/* Step SF_FAN_CPU / SF_FAN_GPU / SF_FAN_MID through:
 *   0: off (factory auto)
 *   1..K: every saved fan curve carrying this fan
 *   K+1..K+3: Quiet / Balanced / Performance factory reference
 *   last (optional): live EC curve when distinct from all above */
static void step_snap_fan_field(profile_meta_t *m, const hw_state_t *hw,
                                int side, int dir)
{
    enum { MAX_CHOICES = MAX_FCURVES + 6 };
    struct {
        int kind; /* 0 off, 1 saved idx, 2 builtin preset, 3 live */
        int arg;
        fan_curve_t fc8;
    } ch[MAX_CHOICES];
    int nch = 0;

    ch[nch].kind = 0;
    ch[nch].arg = 0;
    fan_default(&ch[nch].fc8);
    nch++;

    for (int i = 0; i < g_ui.fc_n && nch < MAX_CHOICES - 4; i++) {
        if (!pp_fc_ok[i])
            continue;
        bool has = side == 2 ? pp_fc_meta[i].has_mid
                 : side == 1 ? pp_fc_meta[i].has_gpu : pp_fc_meta[i].has_cpu;
        if (!has)
            continue;
        ch[nch].kind = 1;
        ch[nch].arg = i;
        ch[nch].fc8 = side == 2 ? pp_fc_meta[i].mid
                    : side == 1 ? pp_fc_meta[i].gpu : pp_fc_meta[i].cpu;
        nch++;
    }

    for (int p = 0; p < 3 && nch < MAX_CHOICES - 1; p++) {
        fan_curve_t rc, rg, rm;
        bool ok = (side == 2)
                      ? (fan_preset_builtin_mid((fan_preset_t)p, &rm) == 0)
                      : (fan_preset_builtin((fan_preset_t)p, &rc, &rg) == 0);
        if (ok) {
            ch[nch].kind = 2;
            ch[nch].arg = p;
            ch[nch].fc8 = side == 2 ? rm : (side == 1 ? rg : rc);
            nch++;
        }
    }

    fan_curve_t live8;
    fan_to_hw8(side == 2 ? &hw->fan_mid : (side == 1 ? &hw->fan_gpu : &hw->fan_cpu),
               &live8);
    bool live_dup = false;
    for (int i = 1; i < nch; i++) {
        if (fan_curves_equal(&ch[i].fc8, &live8)) {
            live_dup = true;
            break;
        }
    }
    if (!live_dup && nch < MAX_CHOICES) {
        ch[nch].kind = 3;
        ch[nch].arg = 0;
        ch[nch].fc8 = live8;
        nch++;
    }

    int cur_on = side == 2 ? m->fan_mid_on : (side == 1 ? m->fan_gpu_on : m->fan_cpu_on);
    const char *ct = side == 2 ? m->fan_mid_t : (side == 1 ? m->fan_gpu_t : m->fan_cpu_t);
    const char *cp = side == 2 ? m->fan_mid_p : (side == 1 ? m->fan_gpu_p : m->fan_cpu_p);
    fan_curve_t cur_fc, cur8;
    bool have_cur = ct[0] && cp[0] && fan_from_csv(&cur_fc, ct, cp) > 0;
    if (have_cur)
        fan_to_hw8(&cur_fc, &cur8);

    int cur_idx = -1;
    if (cur_on == 0) {
        cur_idx = 0;
    } else if (have_cur) {
        for (int i = 1; i < nch; i++) {
            if (fan_curves_equal(&ch[i].fc8, &cur8)) {
                cur_idx = i;
                break;
            }
        }
    }
    int next = cur_idx < 0 ? (dir > 0 ? 1 % nch : 0)
                           : (cur_idx + dir + nch) % nch;

    char *dst_t = side == 2 ? m->fan_mid_t : (side == 1 ? m->fan_gpu_t : m->fan_cpu_t);
    char *dst_p = side == 2 ? m->fan_mid_p : (side == 1 ? m->fan_gpu_p : m->fan_cpu_p);
    size_t cap_t = sizeof(m->fan_cpu_t);
    size_t cap_p = sizeof(m->fan_cpu_p);
    int *dst_on = side == 2 ? &m->fan_mid_on : (side == 1 ? &m->fan_gpu_on : &m->fan_cpu_on);

    if (ch[next].kind == 0) {
        *dst_on = 0;
        dst_t[0] = '\0';
        dst_p[0] = '\0';
        ut_log("snapshot %s fan: off (factory auto)", snap_side_name(side));
    } else {
        *dst_on = 1;
        fan_to_csv(&ch[next].fc8, dst_t, cap_t, dst_p, cap_p);
        if (ch[next].kind == 1)
            ut_log("snapshot %s fan: saved curve '%s' (press 'a' for all fans)",
                   snap_side_name(side), g_ui.fcurves[ch[next].arg]);
        else if (ch[next].kind == 2)
            ut_log("snapshot %s fan: %s factory ref",
                   snap_side_name(side),
                   fan_preset_name((fan_preset_t)ch[next].arg));
        else
            ut_log("snapshot %s fan: live EC curve", snap_side_name(side));
    }
}

void pp_apply_snap_fan_both(profile_meta_t *m, int from_side)
{
    bool do_mid = g_ui.hw->has_fan_mid || !pp_field_is_omitted(m, SF_FAN_MID);
    const char *ct = from_side == 2 ? m->fan_mid_t
                   : from_side == 1 ? m->fan_gpu_t : m->fan_cpu_t;
    const char *cp = from_side == 2 ? m->fan_mid_p
                   : from_side == 1 ? m->fan_gpu_p : m->fan_cpu_p;
    int on = from_side == 2 ? m->fan_mid_on
           : from_side == 1 ? m->fan_gpu_on : m->fan_cpu_on;
    if (on == 0) {
        m->fan_cpu_on = m->fan_gpu_on = 0;
        m->fan_cpu_t[0] = m->fan_cpu_p[0] = '\0';
        m->fan_gpu_t[0] = m->fan_gpu_p[0] = '\0';
        if (do_mid) {
            m->fan_mid_on = 0;
            m->fan_mid_t[0] = m->fan_mid_p[0] = '\0';
        }
        g_ui.prof_edit_dirty = true;
        ut_log("snapshot editor: set %s fans to factory auto (off)",
               do_mid ? "CPU, GPU & MID" : "both CPU & GPU");
        return;
    }
    fan_curve_t fc, fc8;
    if (!ct[0] || !cp[0] || fan_from_csv(&fc, ct, cp) < 0)
        return;
    fan_to_hw8(&fc, &fc8);
    int src = pp_identify_curve_source(&fc8, from_side, NULL, 0);
    if (src >= 0 && src < g_ui.fc_n && pp_fc_ok[src]) {
        apply_fcurve_to_snap_side(m, &pp_fc_meta[src], 0);
        apply_fcurve_to_snap_side(m, &pp_fc_meta[src], 1);
        if (do_mid && (pp_fc_meta[src].has_mid || pp_fc_meta[src].mid_on >= 0))
            apply_fcurve_to_snap_side(m, &pp_fc_meta[src], 2);
        g_ui.prof_edit_dirty = true;
        ut_log("snapshot editor: applied saved curve '%s' to %s",
               g_ui.fcurves[src], do_mid ? "CPU, GPU & MID" : "CPU & GPU");
        return;
    }
    if (src <= -2 && src >= -4) {
        fan_preset_t p = (fan_preset_t)(-2 - src);
        fan_curve_t rc, rg, rm;
        if (fan_preset_builtin(p, &rc, &rg) == 0) {
            m->fan_cpu_on = m->fan_gpu_on = 1;
            fan_to_csv(&rc, m->fan_cpu_t, sizeof(m->fan_cpu_t),
                       m->fan_cpu_p, sizeof(m->fan_cpu_p));
            fan_to_csv(&rg, m->fan_gpu_t, sizeof(m->fan_gpu_t),
                       m->fan_gpu_p, sizeof(m->fan_gpu_p));
            if (do_mid && fan_preset_builtin_mid(p, &rm) == 0) {
                m->fan_mid_on = 1;
                fan_to_csv(&rm, m->fan_mid_t, sizeof(m->fan_mid_t),
                           m->fan_mid_p, sizeof(m->fan_mid_p));
            }
            g_ui.prof_edit_dirty = true;
            ut_log("snapshot editor: applied %s ref to %s",
                   fan_preset_name(p), do_mid ? "CPU, GPU & MID" : "CPU & GPU");
            return;
        }
    }
    m->fan_cpu_on = m->fan_gpu_on = 1;
    fan_to_csv(&fc8, m->fan_cpu_t, sizeof(m->fan_cpu_t),
               m->fan_cpu_p, sizeof(m->fan_cpu_p));
    fan_to_csv(&fc8, m->fan_gpu_t, sizeof(m->fan_gpu_t),
               m->fan_gpu_p, sizeof(m->fan_gpu_p));
    if (do_mid) {
        m->fan_mid_on = 1;
        fan_to_csv(&fc8, m->fan_mid_t, sizeof(m->fan_mid_t),
                   m->fan_mid_p, sizeof(m->fan_mid_p));
    }
    g_ui.prof_edit_dirty = true;
    ut_log("snapshot editor: copied curve to %s",
           do_mid ? "CPU, GPU & MID" : "both CPU & GPU");
}


/* ---- snapshot interactive field editing --------------------------------- */

static void seed_field_from_live(profile_meta_t *m, const hw_state_t *hw, int f)
{
    profile_meta_t live;
    profile_meta_from_hw(hw, &live);
    switch (f) {
    case SF_PROFILE:
        snprintf(m->profile, sizeof(m->profile), "%s", live.profile);
        break;
    case SF_EPP:
        snprintf(m->epp, sizeof(m->epp), "%s",
                 live.epp[0] ? live.epp : "balance_performance");
        break;
    case SF_BOOST:
        m->cpu_boost = live.cpu_boost;
        break;
    case SF_FREQ:
        m->freq = live.freq > 0 ? live.freq
                : (hw->cpu_mhz_max > 0 ? hw->cpu_mhz_max : 4500);
        break;
    case SF_PL:
        m->pl_preset[0] = '\0';
        if (live.pl_off == 1) {
            m->pl_off = 1;
            m->pl_n = 0; m->pl1 = m->pl2 = m->pl3 = 0;
        } else if (live.pl1 > 0) {
            m->pl_off = -1;
            m->pl_n = live.pl_n;
            m->pl1 = live.pl1;
            m->pl2 = live.pl2;
            m->pl3 = live.pl3;
        } else {
            m->pl_off = -1;
            m->pl_n = (hw->pl_n == 2) ? 2 : 3;
            m->pl1 = 60; m->pl2 = 75; m->pl3 = (m->pl_n == 2) ? 0 : 75;
        }
        break;
    case SF_CPU_TEMP: {
        int lo = CTRL_CPU_TEMP_MIN, hi = CTRL_CPU_TEMP_MAX;
        (void)ctrl_cpu_temp_range(hw, &lo, &hi);
        m->cpu_temp = live.cpu_temp > 0 ? live.cpu_temp : ut_clamp_i(85, lo, hi);
        break;
    }
    case SF_GPU_CLOCK:
        m->gpu_clock = live.gpu_clock >= 0 ? live.gpu_clock : 0;
        break;
    case SF_HZ:
        m->hz = live.hz > 0 ? live.hz
              : (hw->hz_count > 0 ? hw->hz_modes[0] : 60);
        break;
    case SF_PANEL_OD:
        m->panel_od = live.panel_od;
        break;
    case SF_BAT:
        m->bat = live.bat > 0 ? live.bat : 80;
        break;
    case SF_KBD:
        snprintf(m->kbd, sizeof(m->kbd), "%s", live.kbd);
        break;
    case SF_AURA:
        snprintf(m->aura, sizeof(m->aura), "%s",
                 live.aura[0] ? live.aura : "static 00ffff");
        break;
    case SF_ASUSD_AC:
        m->asusd_ac = live.asusd_ac >= -1 ? live.asusd_ac : -1;
        break;
    case SF_ASUSD_BAT:
        m->asusd_bat = live.asusd_bat >= -1 ? live.asusd_bat : -1;
        break;
    case SF_FAN_CPU:
        m->fan_cpu_on = live.fan_cpu_on;
        snprintf(m->fan_cpu_t, sizeof(m->fan_cpu_t), "%s", live.fan_cpu_t);
        snprintf(m->fan_cpu_p, sizeof(m->fan_cpu_p), "%s", live.fan_cpu_p);
        break;
    case SF_FAN_GPU:
        m->fan_gpu_on = live.fan_gpu_on;
        snprintf(m->fan_gpu_t, sizeof(m->fan_gpu_t), "%s", live.fan_gpu_t);
        snprintf(m->fan_gpu_p, sizeof(m->fan_gpu_p), "%s", live.fan_gpu_p);
        break;
    case SF_FAN_MID:
        m->fan_mid_on = live.fan_mid_on >= 0 ? live.fan_mid_on : 0;
        if (live.fan_mid_t[0]) {
            snprintf(m->fan_mid_t, sizeof(m->fan_mid_t), "%s", live.fan_mid_t);
            snprintf(m->fan_mid_p, sizeof(m->fan_mid_p), "%s", live.fan_mid_p);
        } else {
            fan_to_csv(&hw->fan_mid, m->fan_mid_t, sizeof(m->fan_mid_t),
                       m->fan_mid_p, sizeof(m->fan_mid_p));
        }
        break;
    default:
        break;
    }
}

void pp_toggle_skip_field(profile_meta_t *m, const hw_state_t *hw, int f)
{
    if (pp_field_is_omitted(m, f)) {
        seed_field_from_live(m, hw, f);
    } else {
        switch (f) {
        case SF_PROFILE:   m->profile[0] = '\0'; break;
        case SF_EPP:       m->epp[0] = '\0'; break;
        case SF_BOOST:     m->cpu_boost = -1; break;
        case SF_FREQ:      m->freq = 0; m->grp_n = 0; m->core_n = 0; break;
        case SF_PL:        m->pl_off = -1; m->pl_preset[0] = '\0'; m->pl_n = 0; m->pl1 = m->pl2 = m->pl3 = 0; break;
        case SF_CPU_TEMP:  m->cpu_temp = 0; break;
        case SF_GPU_CLOCK: m->gpu_clock = -1; break;
        case SF_ASUSD_AC:  m->asusd_ac = -2; break;
        case SF_ASUSD_BAT: m->asusd_bat = -2; break;
        case SF_HZ:        m->hz = 0; break;
        case SF_PANEL_OD:  m->panel_od = -1; break;
        case SF_BAT:       m->bat = 0; break;
        case SF_KBD:       m->kbd[0] = '\0'; break;
        case SF_AURA:      m->aura[0] = '\0'; break;
        case SF_FAN_CPU:   m->fan_cpu_on = -1; m->fan_cpu_t[0] = m->fan_cpu_p[0] = '\0'; break;
        case SF_FAN_GPU:   m->fan_gpu_on = -1; m->fan_gpu_t[0] = m->fan_gpu_p[0] = '\0'; break;
        case SF_FAN_MID:   m->fan_mid_on = -1; m->fan_mid_t[0] = m->fan_mid_p[0] = '\0'; break;
        default: break;
        }
    }
    g_ui.prof_edit_dirty = true;
}

static int cycle_str_list(const char *cur, const char *const *opts, int n, int dir)
{
    int idx = 0;
    for (int i = 0; i < n; i++) {
        if (ut_ascii_ieq(cur, opts[i])) {
            idx = i;
            break;
        }
    }
    return (idx + dir + n) % n;
}

void pp_step_field(profile_meta_t *m, const hw_state_t *hw, int f, int dir)
{
    if (f != SF_FAN_CPU && f != SF_FAN_GPU && f != SF_FAN_MID &&
        pp_field_is_omitted(m, f)) {
        seed_field_from_live(m, hw, f);
        g_ui.prof_edit_dirty = true;
    }

    switch (f) {
    case SF_PROFILE: {
        static const char *const P[] = { "Quiet", "Balanced", "Performance" };
        int nx = cycle_str_list(m->profile, P, 3, dir);
        snprintf(m->profile, sizeof(m->profile), "%s", P[nx]);
        break;
    }
    case SF_EPP: {
        static const char *const E[] = {
            "default", "performance", "balance_performance",
            "balance_power", "power"
        };
        int nx = cycle_str_list(m->epp, E, 5, dir);
        snprintf(m->epp, sizeof(m->epp), "%s", E[nx]);
        break;
    }
    case SF_BOOST:
        m->cpu_boost = m->cpu_boost ? 0 : 1;
        break;
    case SF_FREQ: {
        int hi = hw->cpu_mhz_max > 400 ? hw->cpu_mhz_max : 6000;
        int lo = hw->cpu_mhz_min > 0 ? hw->cpu_mhz_min : 400;
        if (m->freq <= 0)
            m->freq = hw->cpu_mhz_limit > 0 ? hw->cpu_mhz_limit : hi;
        m->freq = ut_clamp_i(m->freq + dir * 100, lo, hi);
        break;
    }
    case SF_PL: {
        int smin, smax, pmin, pmax, fmin, fmax;
        int n = (hw->pl_n == 2) ? 2 : 3;
        ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
        m->pl_preset[0] = '\0';
        if (m->pl_off == 1 || m->pl1 <= 0) {
            m->pl_off = -1;
            m->pl_n = n;
            m->pl1 = 60;
            m->pl2 = 75;
            m->pl3 = (n == 2) ? 0 : 75;
        } else if (m->pl_n == 0) {
            m->pl_n = n;
            if (n == 2)
                m->pl3 = 0;
        }
        m->pl1 += 5 * dir;
        m->pl2 += 5 * dir;
        if (m->pl_n != 2)
            m->pl3 += 5 * dir;
        ctrl_pl_order(m->pl_n, &m->pl1, &m->pl2, &m->pl3,
                      smin, smax, pmin, pmax, fmin, fmax);
        break;
    }
    case SF_CPU_TEMP: {
        int lo = CTRL_CPU_TEMP_MIN, hi = CTRL_CPU_TEMP_MAX;
        (void)ctrl_cpu_temp_range(hw, &lo, &hi);
        if (m->cpu_temp == -1)
            m->cpu_temp = hi;
        else if (m->cpu_temp <= 0)
            m->cpu_temp = hw->cpu_temp_lim > 0 ? hw->cpu_temp_lim : ut_clamp_i(85, lo, hi);
        m->cpu_temp = ut_clamp_i(m->cpu_temp + dir, lo, hi);
        break;
    }
    case SF_GPU_CLOCK:
        if (m->gpu_clock <= 0) {
            m->gpu_clock = dir > 0 ? 1200 : 2100;
        } else {
            int nx = m->gpu_clock + dir * 75;
            if (nx < 600)
                m->gpu_clock = 0;
            else
                m->gpu_clock = ut_clamp_i(nx, 600, 3000);
        }
        break;
    case SF_HZ:
        if (hw->hz_count > 0) {
            int idx = 0;
            for (int i = 0; i < hw->hz_count; i++)
                if (hw->hz_modes[i] == m->hz)
                    idx = i;
            idx = (idx + dir + hw->hz_count) % hw->hz_count;
            m->hz = hw->hz_modes[idx];
        } else {
            static const int HZS[] = { 60, 120, 144, 165, 240 };
            int idx = 0;
            for (int i = 0; i < 5; i++)
                if (HZS[i] == m->hz)
                    idx = i;
            idx = (idx + dir + 5) % 5;
            m->hz = HZS[idx];
        }
        break;
    case SF_PANEL_OD:
        m->panel_od = m->panel_od ? 0 : 1;
        break;
    case SF_BAT:
        if (m->bat <= 0)
            m->bat = 80;
        m->bat = ut_clamp_i(m->bat + dir * 5, 20, 100);
        break;
    case SF_KBD: {
        static const char *const K[] = { "off", "low", "med", "high" };
        int nx = cycle_str_list(m->kbd, K, 4, dir);
        snprintf(m->kbd, sizeof(m->kbd), "%s", K[nx]);
        break;
    }
    case SF_ASUSD_AC: {
        int v = (m->asusd_ac < -1 ? -1 : m->asusd_ac) + 1;
        m->asusd_ac = (v + dir + 4) % 4 - 1;
        break;
    }
    case SF_ASUSD_BAT: {
        int v = (m->asusd_bat < -1 ? -1 : m->asusd_bat) + 1;
        m->asusd_bat = (v + dir + 4) % 4 - 1;
        break;
    }
    case SF_AURA: {
        char eff[32], hex[8];
        profile_aura_split(m->aura, eff, sizeof(eff), hex, sizeof(hex));
        int idx = AURA_COLOR_COUNT;
        for (int i = 0; i < AURA_COLOR_COUNT; i++)
            if (ut_ascii_ieq(AURA_COLOR_HEX[i], hex))
                idx = i;
        idx = idx == AURA_COLOR_COUNT ? (dir > 0 ? 0 : AURA_COLOR_COUNT - 1)
                                      : (idx + dir + AURA_COLOR_COUNT) % AURA_COLOR_COUNT;
        snprintf(m->aura, sizeof(m->aura), "%.16s %.6s",
                 eff[0] ? eff : "static", AURA_COLOR_HEX[idx]);
        break;
    }
    case SF_FAN_CPU:
        step_snap_fan_field(m, hw, 0, dir);
        break;
    case SF_FAN_GPU:
        step_snap_fan_field(m, hw, 1, dir);
        break;
    case SF_FAN_MID:
        step_snap_fan_field(m, hw, 2, dir);
        break;
    default:
        break;
    }
    g_ui.prof_edit_dirty = true;
}

void pp_capture_live_curve(profile_meta_t *m, const hw_state_t *hw, int f)
{
    if (f == SF_AURA || f == SF_ASUSD_AC || f == SF_ASUSD_BAT) {
        seed_field_from_live(m, hw, f);
        g_ui.prof_edit_dirty = true;
        ut_log("snapshot editor: captured live %s", PP_SF_LABELS[f]);
        return;
    }
    if (f == SF_FREQ) {
        profile_meta_t live;
        profile_meta_from_hw(hw, &live);
        m->freq = live.freq;
        m->grp_n = live.grp_n;
        memcpy(m->grp_tok, live.grp_tok, sizeof(m->grp_tok));
        memcpy(m->grp_mhz, live.grp_mhz, sizeof(m->grp_mhz));
        m->core_n = live.core_n;
        memcpy(m->core_ids, live.core_ids, sizeof(m->core_ids));
        memcpy(m->core_mhz, live.core_mhz, sizeof(m->core_mhz));
        snprintf(m->topo, sizeof(m->topo), "%s", live.topo);
        g_ui.prof_edit_dirty = true;
        ut_log("snapshot editor: captured live ceilings (%d group · %d core)",
               m->grp_n, m->core_n);
        return;
    }
    fan_curve_t c8, g8, m8;
    fan_to_hw8(&hw->fan_cpu, &c8);
    fan_to_hw8(&hw->fan_gpu, &g8);
    fan_to_hw8(&hw->fan_mid, &m8);
    bool is_fan = (f == SF_FAN_CPU || f == SF_FAN_GPU || f == SF_FAN_MID);
    if (f == SF_FAN_CPU || !is_fan) {
        fan_to_csv(&c8, m->fan_cpu_t, sizeof(m->fan_cpu_t),
                   m->fan_cpu_p, sizeof(m->fan_cpu_p));
        m->fan_cpu_on = hw->fan_cpu_on ? 1 : 0;
    }
    if (f == SF_FAN_GPU || !is_fan) {
        fan_to_csv(&g8, m->fan_gpu_t, sizeof(m->fan_gpu_t),
                   m->fan_gpu_p, sizeof(m->fan_gpu_p));
        m->fan_gpu_on = hw->fan_gpu_on ? 1 : 0;
    }
    if (f == SF_FAN_MID || (!is_fan && hw->has_fan_mid)) {
        fan_to_csv(&m8, m->fan_mid_t, sizeof(m->fan_mid_t),
                   m->fan_mid_p, sizeof(m->fan_mid_p));
        m->fan_mid_on = hw->fan_mid_on ? 1 : 0;
    }
    g_ui.prof_edit_dirty = true;
    ut_log("snapshot editor: captured live %s curve",
           f == SF_FAN_CPU ? "CPU fan"
         : f == SF_FAN_GPU ? "GPU fan"
         : f == SF_FAN_MID ? "MID fan"
         : hw->has_fan_mid ? "CPU, GPU & MID fan"
                           : "CPU & GPU fan");
}

void pp_start_exact_edit(profile_meta_t *m, const hw_state_t *hw, int f)
{
    char seed[64] = "";
    switch (f) {
    case SF_FREQ:
        snprintf(seed, sizeof(seed), "%d",
                 m->freq > 0 ? m->freq
               : (hw->cpu_mhz_limit > 0 ? hw->cpu_mhz_limit : 4500));
        break;
    case SF_PL:
        if (m->pl_off == 1)
            snprintf(seed, sizeof(seed), "off");
        else if (m->pl_preset[0])
            snprintf(seed, sizeof(seed), "%s", m->pl_preset);
        else if (m->pl_n == 2 && m->pl1 > 0 && m->pl2 > 0)
            snprintf(seed, sizeof(seed), "%d,%d", m->pl1, m->pl2);
        else if (m->pl1 > 0 && m->pl2 > 0 && m->pl3 > 0)
            snprintf(seed, sizeof(seed), "%d,%d,%d", m->pl1, m->pl2, m->pl3);
        else if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3)) {
            if (hw->pl_n == 2)
                snprintf(seed, sizeof(seed), "%d,%d", hw->pl1, hw->pl2);
            else
                snprintf(seed, sizeof(seed), "%d,%d,%d", hw->pl1, hw->pl2, hw->pl3);
        } else
            snprintf(seed, sizeof(seed), hw->pl_n == 2 ? "60,75" : "60,75,75");
        break;
    case SF_CPU_TEMP:
        if (m->cpu_temp == -1) {
            snprintf(seed, sizeof(seed), "off");
        } else {
            int lo = CTRL_CPU_TEMP_MIN, hi = CTRL_CPU_TEMP_MAX;
            (void)ctrl_cpu_temp_range(hw, &lo, &hi);
            snprintf(seed, sizeof(seed), "%d",
                     m->cpu_temp > 0 ? m->cpu_temp
                   : (hw->cpu_temp_lim > 0 ? hw->cpu_temp_lim
                                           : ut_clamp_i(85, lo, hi)));
        }
        break;
    case SF_GPU_CLOCK:
        if (m->gpu_clock == 0)
            snprintf(seed, sizeof(seed), "reset");
        else if (m->gpu_clock > 0)
            snprintf(seed, sizeof(seed), "%d", m->gpu_clock);
        else if (hw->gpu_clock_lock > 0)
            snprintf(seed, sizeof(seed), "%d", hw->gpu_clock_lock);
        else
            snprintf(seed, sizeof(seed), "1800");
        break;
    case SF_HZ:
        snprintf(seed, sizeof(seed), "%d",
                 m->hz > 0 ? m->hz : (hw->hz_cur > 0 ? hw->hz_cur : 60));
        break;
    case SF_BAT:
        snprintf(seed, sizeof(seed), "%d",
                 m->bat > 0 ? m->bat : (hw->bat_limit > 0 ? hw->bat_limit : 80));
        break;
    case SF_ASUSD_AC:
    case SF_ASUSD_BAT: {
        int v = f == SF_ASUSD_AC ? m->asusd_ac : m->asusd_bat;
        snprintf(seed, sizeof(seed), "%s", pp_asusd_opt(v < -1 ? -1 : v));
        break;
    }
    case SF_AURA:
        snprintf(seed, sizeof(seed), "%s",
                 m->aura[0] ? m->aura : "static 00ffff");
        break;
    case SF_FAN_CPU:
    case SF_FAN_GPU:
    case SF_FAN_MID: {
        int side = f == SF_FAN_MID ? 2 : (f == SF_FAN_GPU ? 1 : 0);
        int on = side == 2 ? m->fan_mid_on : (side == 1 ? m->fan_gpu_on : m->fan_cpu_on);
        const char *ct = side == 2 ? m->fan_mid_t : (side == 1 ? m->fan_gpu_t : m->fan_cpu_t);
        const char *cp = side == 2 ? m->fan_mid_p : (side == 1 ? m->fan_gpu_p : m->fan_cpu_p);
        fan_curve_t fc, fc8;
        if (on == 0) {
            snprintf(seed, sizeof(seed), "off");
        } else if (ct[0] && cp[0] && fan_from_csv(&fc, ct, cp) > 0) {
            fan_to_hw8(&fc, &fc8);
            int src = pp_identify_curve_source(&fc8, side, NULL, 0);
            if (src >= 0 && src < g_ui.fc_n)
                snprintf(seed, sizeof(seed), "%s", g_ui.fcurves[src]);
            else if (src <= -2 && src >= -4)
                snprintf(seed, sizeof(seed), "%s",
                         fan_preset_name((fan_preset_t)(-2 - src)));
            else if (g_ui.fc_n > 0)
                snprintf(seed, sizeof(seed), "%s", g_ui.fcurves[0]);
            else
                snprintf(seed, sizeof(seed), "balanced");
        } else if (g_ui.fc_n > 0) {
            snprintf(seed, sizeof(seed), "%s", g_ui.fcurves[0]);
        } else {
            snprintf(seed, sizeof(seed), "balanced");
        }
        break;
    }
    default:
        pp_step_field(m, hw, f, +1);
        return;
    }
    tin_set(&g_ui.prof_val_in, seed);
    g_ui.prof_val_typing = true;
}

void pp_commit_exact_edit(profile_meta_t *m, const hw_state_t *hw, int f)
{
    char buf[160];
    snprintf(buf, sizeof(buf), "%.159s", g_ui.prof_val_in.buf);
    char *s = ut_trim(buf);
    if (!*s || !strcmp(s, "-") || ut_ascii_ieq(s, "skip")) {
        if (!pp_field_is_omitted(m, f))
            pp_toggle_skip_field(m, hw, f);
        return;
    }

    switch (f) {
    case SF_FREQ: {
        char rerr[128];
        if (profile_core_rule(m, hw, s, rerr, sizeof(rerr)) != 0)
            ut_log("%s", rerr);
        else
            g_ui.prof_edit_dirty = true;
        break;
    }
    case SF_ASUSD_AC:
    case SF_ASUSD_BAT: {
        int v = -1;
        if (!ut_ascii_ieq(s, "off")) {
            v = hw_profile_from_name(s);
            if (v < 0) {
                ut_log("asusd profile expects off|quiet|balanced|performance");
                break;
            }
        }
        if (f == SF_ASUSD_AC)
            m->asusd_ac = v;
        else
            m->asusd_bat = v;
        g_ui.prof_edit_dirty = true;
        break;
    }
    case SF_AURA: {
        char norm[24], eff[32], hex[8];
        if (profile_aura_normalize(s, norm, sizeof(norm)) != 0) {
            ut_log("keyboard colour expects '<effect> <colour|hex>', e.g. static 1a2b3c");
            break;
        }
        snprintf(m->aura, sizeof(m->aura), "%s", norm);
        g_ui.prof_edit_dirty = true;
        if (profile_aura_split(norm, eff, sizeof(eff), hex, sizeof(hex)) == 0 &&
            !ctrl_aura_supported(hw, ctrl_aura_effect_idx(eff)))
            ut_log("note: '%s' is not supported by this keyboard", eff);
        break;
    }
    case SF_PL: {
        int a = 0, b = 0, c = 0;
        int n = (hw->pl_n == 2) ? 2 : 3;
        if (ut_ascii_ieq(s, "off")) {
            int smin, smax, pmin, pmax, fmin, fmax;
            m->pl_off = 1; m->pl_preset[0] = '\0'; m->pl_n = 0; m->pl1 = m->pl2 = m->pl3 = 0;
            g_ui.prof_edit_dirty = true;
            if (!ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax))
                ut_log("note: 'pl = off' needs BIOS max_value (unavailable on this machine)");
        } else if (ut_ascii_ieq(s, "Q45")) {
            m->pl_off = -1; snprintf(m->pl_preset, sizeof(m->pl_preset), "Q45");
            m->pl_n = 0; m->pl1 = 45; m->pl2 = 55; m->pl3 = 55;
            g_ui.prof_edit_dirty = true;
        } else if (ut_ascii_ieq(s, "B60")) {
            m->pl_off = -1; snprintf(m->pl_preset, sizeof(m->pl_preset), "B60");
            m->pl_n = 0; m->pl1 = 60; m->pl2 = 75; m->pl3 = 75;
            g_ui.prof_edit_dirty = true;
        } else if (ut_ascii_ieq(s, "P80")) {
            m->pl_off = -1; snprintf(m->pl_preset, sizeof(m->pl_preset), "P80");
            m->pl_n = 0; m->pl1 = 80; m->pl2 = 80; m->pl3 = 80;
            g_ui.prof_edit_dirty = true;
        } else if (sscanf(s, "%d,%d,%d", &a, &b, &c) == 3 &&
                   a >= 5 && b >= 5 && c >= 5) {
            m->pl_off = -1;
            m->pl_preset[0] = '\0';
            m->pl_n = 3;
            m->pl1 = ut_clamp_i(a, 5, 250);
            m->pl2 = ut_clamp_i(b, m->pl1, 250);
            m->pl3 = ut_clamp_i(c, m->pl2, 250);
            g_ui.prof_edit_dirty = true;
        } else if (sscanf(s, "%d,%d", &a, &b) == 2 && a >= 5 && b >= 5) {
            m->pl_off = -1;
            m->pl_preset[0] = '\0';
            m->pl_n = 2;
            m->pl1 = ut_clamp_i(a, 5, 250);
            m->pl2 = ut_clamp_i(b, m->pl1, 250);
            m->pl3 = 0;
            g_ui.prof_edit_dirty = true;
        } else if (sscanf(s, "%d", &a) == 1 && a >= 5) {
            m->pl_off = -1;
            m->pl_preset[0] = '\0';
            a = ut_clamp_i(a, 5, 250);
            m->pl_n = n;
            m->pl1 = m->pl2 = a;
            m->pl3 = (n == 2) ? 0 : a;
            g_ui.prof_edit_dirty = true;
        } else {
            ut_log("pl expects watts %s (e.g. %s; one value = all) or off",
                   n == 2 ? "PL1,PL2" : "PL1,PL2,PL3",
                   n == 2 ? "60,75" : "60,75,75");
        }
        break;
    }
    case SF_CPU_TEMP: {
        int lo = CTRL_CPU_TEMP_MIN, hi = CTRL_CPU_TEMP_MAX;
        (void)ctrl_cpu_temp_range(hw, &lo, &hi);
        if (ut_ascii_ieq(s, "off") || ut_ascii_ieq(s, "reset")) {
            m->cpu_temp = -1;
            g_ui.prof_edit_dirty = true;
        } else {
            int v = atoi(s);
            if (v >= lo && v <= hi) {
                m->cpu_temp = v;
                g_ui.prof_edit_dirty = true;
            } else {
                ut_log("cpu-temp expects %d..%d °C or 'off'", lo, hi);
            }
        }
        break;
    }
    case SF_GPU_CLOCK:
        if (ut_ascii_ieq(s, "reset") || ut_ascii_ieq(s, "off") || !strcmp(s, "0")) {
            m->gpu_clock = 0;
            g_ui.prof_edit_dirty = true;
        } else {
            int v = atoi(s);
            if (v >= 180 && v <= 3000) {
                m->gpu_clock = v;
                g_ui.prof_edit_dirty = true;
            } else {
                ut_log("gpu-clock expects 180..3000 MHz or 'reset'");
            }
        }
        break;
    case SF_HZ: {
        int v = atoi(s);
        if (v >= 30 && v <= 540) {
            m->hz = v;
            g_ui.prof_edit_dirty = true;
        }
        break;
    }
    case SF_BAT: {
        int v = atoi(s);
        if (v >= 20 && v <= 100) {
            m->bat = v;
            g_ui.prof_edit_dirty = true;
        }
        break;
    }
    case SF_FAN_CPU:
    case SF_FAN_GPU:
    case SF_FAN_MID: {
        int side = f == SF_FAN_MID ? 2 : (f == SF_FAN_GPU ? 1 : 0);
        char *dst_t = side == 2 ? m->fan_mid_t : (side == 1 ? m->fan_gpu_t : m->fan_cpu_t);
        char *dst_p = side == 2 ? m->fan_mid_p : (side == 1 ? m->fan_gpu_p : m->fan_cpu_p);
        int *dst_on = side == 2 ? &m->fan_mid_on : (side == 1 ? &m->fan_gpu_on : &m->fan_cpu_on);

        if (ut_ascii_ieq(s, "off") || ut_ascii_ieq(s, "auto") ||
            ut_ascii_ieq(s, "stock")) {
            *dst_on = 0;
            dst_t[0] = dst_p[0] = '\0';
            g_ui.prof_edit_dirty = true;
            break;
        }
        int fci = find_fcurve_by_name(s);
        if (fci >= 0 && pp_fc_ok[fci]) {
            apply_fcurve_to_snap_side(m, &pp_fc_meta[fci], side);
            g_ui.prof_edit_dirty = true;
            ut_log("snapshot %s fan: saved curve '%s'",
                   snap_side_name(side), g_ui.fcurves[fci]);
            break;
        }
        int pr = hw_profile_from_name(s);
        if (pr >= 0) {
            fan_curve_t rc, rg, rm;
            bool ok = (side == 2)
                          ? (fan_preset_builtin_mid((fan_preset_t)pr, &rm) == 0)
                          : (fan_preset_builtin((fan_preset_t)pr, &rc, &rg) == 0);
            if (ok) {
                *dst_on = 1;
                fan_to_csv(side == 2 ? &rm : (side == 1 ? &rg : &rc),
                           dst_t, 64, dst_p, 64);
                g_ui.prof_edit_dirty = true;
                break;
            }
        }
        char tcsv[64] = {0}, pcsv[64] = {0};
        fan_curve_t fc, fc8;
        if (sscanf(s, "%63s %63s", tcsv, pcsv) == 2 &&
            fan_from_csv(&fc, tcsv, pcsv) > 0) {
            fan_to_hw8(&fc, &fc8);
            *dst_on = 1;
            fan_to_csv(&fc8, dst_t, 64, dst_p, 64);
            g_ui.prof_edit_dirty = true;
            break;
        }
        ut_log("fan curve expects a saved curve name, quiet|balanced|performance, off, or '<temps> <pwms>'");
        break;
    }
    default:
        break;
    }
}

void pp_save_edited_snapshot(bool exit_to_list)
{
    if (g_ui.prof_n <= 0 || g_ui.prof_sel < 0 || g_ui.prof_sel >= g_ui.prof_n)
        return;
    char name[PROFILE_NAME_MAX];
    snprintf(name, sizeof(name), "%s", g_ui.profs[g_ui.prof_sel]);
    /* Compact compatible v1 per-thread lists into v2 CCD/core tiers and
     * stamp # topo:; leaves unmapped/foreign rules untouched. */
    profile_meta_compact(g_ui.hw, &g_ui.prof_edit);
    if (profile_save_meta(name, &g_ui.prof_edit) == 0) {
        panel_profiles_reload();
        if (exit_to_list)
            g_ui.prof_in_edit = false;
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "✓ snapshot '%s' saved", name);
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        ut_log("snapshot '%s' updated", name);
    } else {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "⚠ snapshot '%s': save FAILED", name);
        g_ui.pw_msg_fail = true;
        g_ui.pw_msg_ms = ut_mono_ms();
        ut_log("snapshot '%s': FAILED to save changes", name);
    }
}


/* ---- per-core grid (snapshot mode) -------------------------------------- */

static void absent_push_core(int id, int mhz)
{
    if (mhz <= 0)
        return;
    for (int i = 0; i < g_ui.prof_cf_absent_n; i++) {
        if (g_ui.prof_cf_absent_kind[i] == 0 &&
            g_ui.prof_cf_absent_id[i] == id) {
            g_ui.prof_cf_absent_mhz[i] = mhz;
            return;
        }
    }
    if (g_ui.prof_cf_absent_n < CF_ABSENT_MAX) {
        int p = g_ui.prof_cf_absent_n++;
        g_ui.prof_cf_absent_kind[p] = 0;
        g_ui.prof_cf_absent_id[p] = id;
        g_ui.prof_cf_absent_tok[p][0] = '\0';
        g_ui.prof_cf_absent_mhz[p] = mhz;
    }
}

static void absent_push_grp(const char *tok, int mhz)
{
    if (!tok || !tok[0] || mhz <= 0)
        return;
    for (int i = 0; i < g_ui.prof_cf_absent_n; i++) {
        if (g_ui.prof_cf_absent_kind[i] == 1 &&
            ut_ascii_ieq(g_ui.prof_cf_absent_tok[i], tok)) {
            g_ui.prof_cf_absent_mhz[i] = mhz;
            return;
        }
    }
    if (g_ui.prof_cf_absent_n < CF_ABSENT_MAX) {
        int p = g_ui.prof_cf_absent_n++;
        g_ui.prof_cf_absent_kind[p] = 1;
        g_ui.prof_cf_absent_id[p] = -1;
        size_t tl = strlen(tok);
        if (tl >= sizeof(g_ui.prof_cf_absent_tok[0]))
            tl = sizeof(g_ui.prof_cf_absent_tok[0]) - 1;
        memmove(g_ui.prof_cf_absent_tok[p], tok, tl);
        g_ui.prof_cf_absent_tok[p][tl] = '\0';
        g_ui.prof_cf_absent_mhz[p] = mhz;
    }
}

static bool grp_present_on_hw(const hw_state_t *hw, int g)
{
    if (!hw || hw->topo_odd || hw->core_n <= 0 || g < 0 || g >= hw->grp_n)
        return false;
    for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
        if (hw->core_grp[k] == g && hw_cpu_present(hw, hw->core_cpu[k]))
            return true;
    }
    return false;
}

static void prof_cores_load(void)
{
    const hw_state_t *hw = g_ui.hw;
    const profile_meta_t *m = &g_ui.prof_edit;
    memset(g_ui.prof_cf_staged, 0, sizeof(g_ui.prof_cf_staged));
    g_ui.prof_cf_absent_n = 0;

    char live_topo[64];
    hw_topology_fingerprint(hw, live_topo, sizeof(live_topo));
    bool core_topo_bad = (m->core_n > 0 && m->topo[0] != '\0' &&
                          live_topo[0] != '\0' &&
                          strcmp(m->topo, live_topo) != 0);

    /* 1. Per-group rules: expand onto present group cores, else keep symbolic token */
    for (int i = 0; i < m->grp_n && i < PROFILE_GRP_MAX; i++) {
        int v = m->grp_mhz[i];
        if (v <= 0 || !m->grp_tok[i][0])
            continue;
        int g = hw_grp_resolve(hw, m->grp_tok[i]);
        if (g >= 0 && grp_present_on_hw(hw, g)) {
            for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
                if (hw->core_grp[k] != g)
                    continue;
                int a = hw->core_cpu[k], b = hw->core_sib[k];
                if (a >= 0 && a < HW_CPU_MAX && hw_cpu_present(hw, a))
                    g_ui.prof_cf_staged[a] = v;
                if (b >= 0 && b < HW_CPU_MAX && hw_cpu_present(hw, b))
                    g_ui.prof_cf_staged[b] = v;
            }
        } else {
            absent_push_grp(m->grp_tok[i], v);
        }
    }

    /* 2. Per-core rules: stage onto both SMT threads when topology matches
     *    and cpu is present; otherwise preserve in unmapped list (never
     *    graft onto a shifted core, never drop silently). */
    for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
        int id = m->core_ids[i], v = m->core_mhz[i];
        if (v <= 0)
            continue;
        if (!core_topo_bad && id >= 0 && id < HW_CPU_MAX &&
            hw_cpu_present(hw, id)) {
            g_ui.prof_cf_staged[id] = v;
            int sib = hw_cpu_sibling(hw, id);
            if (sib >= 0 && sib < HW_CPU_MAX && hw_cpu_present(hw, sib))
                g_ui.prof_cf_staged[sib] = v;
        } else {
            absent_push_core(id, v);
        }
    }
}

void pp_prof_cores_open(void)
{
    g_ui.prof_core_undo = g_ui.prof_edit;
    prof_cores_load();
    g_ui.cf_sel = 0;
    g_ui.cf_input_active = 0;
    g_ui.prof_in_cores = true;
}

void panel_profiles_cores_reload(void)
{
    if (!g_ui.prof_in_cores)
        return;
    g_ui.prof_edit = g_ui.prof_core_undo;
    prof_cores_load();
    g_ui.cf_input_active = 0;
    ut_log("core grid: back to the saved per-core list");
}

void panel_profiles_cores_close(int keep)
{
    if (!g_ui.prof_in_cores)
        return;
    profile_meta_t res = g_ui.prof_core_undo;
    bool changed = false;
    if (keep) {
        const hw_state_t *hw = g_ui.hw;
        profile_meta_t live_part;
        profile_meta_init(&live_part);
        live_part.freq = res.freq;
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int id = hw->cpu_ids[c];
            int v = (id >= 0 && id < HW_CPU_MAX) ? g_ui.prof_cf_staged[id] : 0;
            if (v > 0 && live_part.core_n < HW_CPU_MAX) {
                live_part.core_ids[live_part.core_n] = id;
                live_part.core_mhz[live_part.core_n] = v;
                live_part.core_n++;
            }
        }
        profile_meta_compact(hw, &live_part);

        res.freq = live_part.freq;
        res.grp_n = live_part.grp_n;
        memcpy(res.grp_tok, live_part.grp_tok, sizeof(res.grp_tok));
        memcpy(res.grp_mhz, live_part.grp_mhz, sizeof(res.grp_mhz));

        res.core_n = live_part.core_n;
        memcpy(res.core_ids, live_part.core_ids, sizeof(res.core_ids));
        memcpy(res.core_mhz, live_part.core_mhz, sizeof(res.core_mhz));

        int absent_cores = 0;
        for (int i = 0; i < g_ui.prof_cf_absent_n && i < CF_ABSENT_MAX; i++) {
            if (g_ui.prof_cf_absent_kind[i] == 1) {
                if (res.grp_n < PROFILE_GRP_MAX) {
                    snprintf(res.grp_tok[res.grp_n], sizeof(res.grp_tok[0]),
                             "%s", g_ui.prof_cf_absent_tok[i]);
                    res.grp_mhz[res.grp_n] = g_ui.prof_cf_absent_mhz[i];
                    res.grp_n++;
                }
            } else {
                absent_cores++;
                if (res.core_n < HW_CPU_MAX) {
                    res.core_ids[res.core_n] = g_ui.prof_cf_absent_id[i];
                    res.core_mhz[res.core_n] = g_ui.prof_cf_absent_mhz[i];
                    res.core_n++;
                }
            }
        }

        /* Keep original # topo: while foreign unmapped core rules remain;
         * stamp the live fingerprint once only live-compatible rules exist. */
        if (absent_cores == 0)
            snprintf(res.topo, sizeof(res.topo), "%s", live_part.topo);

        changed = res.freq != g_ui.prof_core_undo.freq ||
                  res.grp_n != g_ui.prof_core_undo.grp_n ||
                  memcmp(res.grp_mhz, g_ui.prof_core_undo.grp_mhz,
                         (size_t)res.grp_n * sizeof(int)) != 0 ||
                  res.core_n != g_ui.prof_core_undo.core_n ||
                  memcmp(res.core_ids, g_ui.prof_core_undo.core_ids,
                         (size_t)res.core_n * sizeof(int)) != 0 ||
                  memcmp(res.core_mhz, g_ui.prof_core_undo.core_mhz,
                         (size_t)res.core_n * sizeof(int)) != 0 ||
                  strcmp(res.topo, g_ui.prof_core_undo.topo) != 0;
        for (int i = 0; !changed && i < res.grp_n; i++) {
            if (strcmp(res.grp_tok[i], g_ui.prof_core_undo.grp_tok[i]) != 0)
                changed = true;
        }
    }
    g_ui.prof_edit = res;
    if (changed) {
        g_ui.prof_edit_dirty = true;
        if (res.grp_n == 0 && res.core_n == 0 &&
            res.freq != g_ui.prof_core_undo.freq)
            ut_log("core grid: aggregate ceiling → %d MHz in snapshot", res.freq);
        else
            ut_log("core grid: %d group · %d core rule(s) in snapshot",
                   res.grp_n, res.core_n);
    }
    memset(g_ui.prof_cf_staged, 0, sizeof(g_ui.prof_cf_staged));
    g_ui.prof_cf_absent_n = 0;
    g_ui.cf_input_active = 0;
    g_ui.prof_in_cores = false;
}

