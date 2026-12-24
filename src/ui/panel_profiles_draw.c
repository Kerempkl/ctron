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

/* ---- field inspection & formatting -------------------------------------- */

static bool fan_csv_differs(int on, const char *t, const char *p,
                            const fan_curve_t *live)
{
    fan_curve_t fc, fc8, lv8;
    if (on == 0 || !t[0] || !p[0])
        return false;
    if (fan_from_csv(&fc, t, p) < 0)
        return true;
    fan_to_hw8(&fc, &fc8);
    fan_to_hw8(live, &lv8);
    return !fan_curves_equal(&fc8, &lv8);
}

bool pp_field_is_omitted(const profile_meta_t *m, int f)
{
    switch (f) {
    case SF_PROFILE:   return m->profile[0] == '\0';
    case SF_EPP:       return m->epp[0] == '\0';
    case SF_BOOST:     return m->cpu_boost < 0;
    case SF_FREQ:      return m->freq <= 0 && m->grp_n <= 0 && m->core_n <= 0;
    case SF_PL:        return m->pl_off != 1 && m->pl1 <= 0;
    case SF_CPU_TEMP:  return m->cpu_temp == 0;
    case SF_GPU_CLOCK: return m->gpu_clock < 0;
    case SF_HZ:        return m->hz <= 0;
    case SF_PANEL_OD:  return m->panel_od < 0;
    case SF_BAT:       return m->bat <= 0;
    case SF_KBD:       return m->kbd[0] == '\0';
    case SF_AURA:      return m->aura[0] == '\0';
    case SF_ASUSD_AC:  return m->asusd_ac < -1;
    case SF_ASUSD_BAT: return m->asusd_bat < -1;
    case SF_FAN_CPU:   return m->fan_cpu_on < 0 && m->fan_cpu_t[0] == '\0';
    case SF_FAN_GPU:   return m->fan_gpu_on < 0 && m->fan_gpu_t[0] == '\0';
    case SF_FAN_MID:   return m->fan_mid_on < 0 && m->fan_mid_t[0] == '\0';
    default:           return true;
    }
}

int pp_sf_visible_count(const hw_state_t *hw, const profile_meta_t *m)
{
    if ((hw && hw->has_fan_mid) || (m && !pp_field_is_omitted(m, SF_FAN_MID)))
        return SF_COUNT;
    return SF_FAN_MID;
}

int pp_fc_visible_count(const hw_state_t *hw, const fcurve_meta_t *fm)
{
    if ((hw && hw->has_fan_mid) || (fm && (fm->has_mid || fm->mid_on >= 0)))
        return FCF_COUNT;
    return FCF_COUNT_2;
}

const char *pp_asusd_opt(int v)
{
    return v == -1 ? "off"
                   : hw_profile_name((hw_profile_t)ut_clamp_i(v, 0, HW_PROF_COUNT - 1));
}

static void aura_val(const char *aura, char *out, size_t n)
{
    char eff[32], hex[8];
    if (profile_aura_split(aura, eff, sizeof(eff), hex, sizeof(hex)) != 0) {
        snprintf(out, n, "%s", aura);
        return;
    }
    snprintf(out, n, "%s #%s", eff, hex);
}

static void format_fan_val(int on, const char *t, const char *p, int side,
                           bool live_on, const fan_curve_t *live_fc,
                           char *sv, size_t svn, char *lv, size_t lvn,
                           bool *diff)
{
    fan_curve_t fc, fc8;
    bool has_c = t[0] && p[0] && fan_from_csv(&fc, t, p) > 0;
    if (on == 0) {
        snprintf(sv, svn, "off (factory auto)");
    } else if (has_c) {
        char tag[64];
        fan_to_hw8(&fc, &fc8);
        const char *st = on == 1 ? "on" : "curve";
        if (pp_identify_curve_source(&fc8, side, tag, sizeof(tag)) != -1)
            snprintf(sv, svn, "%s · %.32s (%d-%d°C)", st, tag,
                     fc8.temp_c[0], fc8.temp_c[fc8.n - 1]);
        else
            snprintf(sv, svn, "%s · %dpt (%d-%d°C)", st, fc.n,
                     fc.temp_c[0], fc.temp_c[fc.n - 1]);
    } else {
        snprintf(sv, svn, "%s", on == 1 ? "on" : "curve");
    }
    snprintf(lv, lvn, "%s", live_on ? "on" : "off");
    *diff = (on >= 0 && on != (int)live_on) ||
            fan_csv_differs(on, t, p, live_fc);
}

void pp_field_format(const profile_meta_t *m, const hw_state_t *hw, int f,
                         char *val, size_t vn, bool *omitted, bool *differs)
{
    *omitted = pp_field_is_omitted(m, f);
    *differs = false;
    if (*omitted) {
        snprintf(val, vn, "— (skip)");
        return;
    }

    char sv[64] = "", lv[40] = "";
    switch (f) {
    case SF_PROFILE:
        snprintf(sv, sizeof(sv), "%s", m->profile);
        snprintf(lv, sizeof(lv), "%s", hw_profile_name(hw->profile));
        *differs = !ut_ascii_ieq(sv, lv);
        break;
    case SF_EPP:
        snprintf(sv, sizeof(sv), "%s", m->epp);
        snprintf(lv, sizeof(lv), "%s", hw_epp_name(hw->epp));
        *differs = hw->epp != HW_EPP_UNKNOWN && !ut_ascii_ieq(sv, lv);
        break;
    case SF_BOOST:
        snprintf(sv, sizeof(sv), "%s", m->cpu_boost ? "on" : "off");
        snprintf(lv, sizeof(lv), "%s", hw->cpu_boost ? "on" : "off");
        *differs = m->cpu_boost != (int)hw->cpu_boost;
        break;
    case SF_FREQ: {
        char base[64] = "";
        const char *g1lab = NULL;
        if (m->grp_n == 1) {
            int g = hw_grp_resolve(hw, m->grp_tok[0]);
            g1lab = g >= 0 ? hw_grp_label(hw, g) : m->grp_tok[0];
        }
        if (m->freq > 0 && m->grp_n == 1 && m->core_n == 0)
            snprintf(base, sizeof(base), "%d MHz · %s %d",
                     m->freq, g1lab, m->grp_mhz[0]);
        else if (m->freq > 0 && m->grp_n > 0 && m->core_n > 0)
            snprintf(base, sizeof(base), "%d MHz (+%d grp, +%d core)",
                     m->freq, m->grp_n, m->core_n);
        else if (m->freq > 0 && m->grp_n > 0)
            snprintf(base, sizeof(base), "%d MHz (+%d grp)", m->freq, m->grp_n);
        else if (m->freq > 0 && m->core_n > 0)
            snprintf(base, sizeof(base), "%d MHz (+%d core)", m->freq, m->core_n);
        else if (m->freq > 0)
            snprintf(base, sizeof(base), "%d MHz", m->freq);
        else if (m->grp_n == 1 && m->core_n == 0)
            snprintf(base, sizeof(base), "%s %d MHz", g1lab, m->grp_mhz[0]);
        else if (m->grp_n > 0 && m->core_n > 0)
            snprintf(base, sizeof(base), "%d grp · %d core cap(s)",
                     m->grp_n, m->core_n);
        else if (m->grp_n > 0)
            snprintf(base, sizeof(base), "%d group cap(s)", m->grp_n);
        else
            snprintf(base, sizeof(base), "%d core cap(s)", m->core_n);

        char bad_why[48] = "";
        bool incompat = profile_freq_incompatible(hw, m, bad_why, sizeof(bad_why));
        if (incompat)
            snprintf(sv, sizeof(sv), "%.32s  ⚠ %.24s", base, bad_why);
        else
            snprintf(sv, sizeof(sv), "%s", base);

        if (hw->cpu_mhz_limit > 0)
            snprintf(lv, sizeof(lv), "%d MHz", hw->cpu_mhz_limit);
        *differs = incompat ||
                   (m->freq > 0 && hw->cpu_mhz_limit > 0 &&
                    abs(m->freq - hw->cpu_mhz_limit) > 2) ||
                   profile_cores_differ(hw, m);
        break;
    }
    case SF_PL: {
        int host_n = (hw->pl_n == 2) ? 2 : 3;
        if (m->pl_off == 1) {
            snprintf(sv, sizeof(sv), "off (unconstrained)");
            *differs = !hw->pl_off;
        } else if (m->pl_preset[0]) {
            if (host_n == 2)
                snprintf(sv, sizeof(sv), "%s (%d/%d W)", m->pl_preset,
                         m->pl1, m->pl2);
            else
                snprintf(sv, sizeof(sv), "%s (%d/%d/%d W)", m->pl_preset,
                         m->pl1, m->pl2, m->pl3);
            *differs = hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3) &&
                       (m->pl1 != hw->pl1 || m->pl2 != hw->pl2 ||
                        (host_n != 2 && m->pl3 != hw->pl3));
        } else if (m->pl_n == 2) {
            bool bad = (host_n != 2);
            if (bad)
                snprintf(sv, sizeof(sv), "%d / %d W  ⚠ %d-limit host",
                         m->pl1, m->pl2, host_n);
            else
                snprintf(sv, sizeof(sv), "%d / %d W", m->pl1, m->pl2);
            *differs = bad ||
                       (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3) &&
                        (m->pl1 != hw->pl1 || m->pl2 != hw->pl2));
        } else {
            bool bad = (m->pl_n == 3 && host_n == 2);
            if (bad)
                snprintf(sv, sizeof(sv), "%d / %d / %d W  ⚠ 2-limit host",
                         m->pl1, m->pl2, m->pl3);
            else
                snprintf(sv, sizeof(sv), "%d / %d / %d W",
                         m->pl1, m->pl2, m->pl3);
            *differs = bad ||
                       (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3) &&
                        (m->pl1 != hw->pl1 || m->pl2 != hw->pl2 ||
                         (host_n != 2 && m->pl3 != hw->pl3)));
        }
        if (hw->pl_off)
            snprintf(lv, sizeof(lv), "off");
        else if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3)) {
            if (hw->pl_n == 2)
                snprintf(lv, sizeof(lv), "%d/%dW", hw->pl1, hw->pl2);
            else
                snprintf(lv, sizeof(lv), "%d/%d/%dW", hw->pl1, hw->pl2, hw->pl3);
        }
        break;
    }
    case SF_CPU_TEMP: {
        int lo = CTRL_CPU_TEMP_MIN, hi = CTRL_CPU_TEMP_MAX;
        bool have_range = ctrl_cpu_temp_range(hw, &lo, &hi);
        if (m->cpu_temp == -1)
            snprintf(sv, sizeof(sv), "off (stock)");
        else
            snprintf(sv, sizeof(sv), "%d °C", m->cpu_temp);
        int lct = hw->cpu_temp_lim > 0 ? hw->cpu_temp_lim
                : (hw->cpu_temp_set_valid ? hw->cpu_temp_set_c : -1);
        if (lct > 0)
            snprintf(lv, sizeof(lv), "%d °C", lct);
        int want = (m->cpu_temp == -1) ? (have_range ? hi : -1) : m->cpu_temp;
        *differs = lct > 0 && want > 0 && want != lct;
        break;
    }
    case SF_GPU_CLOCK:
        if (m->gpu_clock == 0)
            snprintf(sv, sizeof(sv), "reset (unlocked)");
        else
            snprintf(sv, sizeof(sv), "%d MHz", m->gpu_clock);
        if (hw->gpu_clock_lock > 0)
            snprintf(lv, sizeof(lv), "%d MHz", hw->gpu_clock_lock);
        else
            snprintf(lv, sizeof(lv), "unlocked");
        *differs = m->gpu_clock != hw->gpu_clock_lock;
        break;
    case SF_HZ:
        snprintf(sv, sizeof(sv), "%d Hz", m->hz);
        if (hw->hz_cur > 0)
            snprintf(lv, sizeof(lv), "%d Hz", hw->hz_cur);
        *differs = hw->hz_cur > 0 && m->hz != hw->hz_cur;
        break;
    case SF_PANEL_OD:
        snprintf(sv, sizeof(sv), "%s", m->panel_od ? "on" : "off");
        snprintf(lv, sizeof(lv), "%s", hw->panel_od ? "on" : "off");
        *differs = m->panel_od != (int)hw->panel_od;
        break;
    case SF_BAT:
        snprintf(sv, sizeof(sv), "%d%%", m->bat);
        if (hw->bat_limit > 0)
            snprintf(lv, sizeof(lv), "%d%%", hw->bat_limit);
        *differs = hw->bat_limit > 0 && m->bat != hw->bat_limit;
        break;
    case SF_KBD:
        snprintf(sv, sizeof(sv), "%s", m->kbd);
        snprintf(lv, sizeof(lv), "%s", hw_kbd_name(hw->kbd));
        *differs = !ut_ascii_ieq(sv, lv);
        break;
    case SF_AURA:
        aura_val(m->aura, sv, sizeof(sv));
        if (hw->has_aura && hw->aura_rgb >= 0) {
            char lab[24];
            snprintf(lv, sizeof(lv), "%s #%06x",
                     hw_aura_mode_label(hw->aura_mode, lab, sizeof(lab)),
                     hw->aura_rgb);
        } else if (hw->has_aura) {
            char lab[24];
            snprintf(lv, sizeof(lv), "%s",
                     hw_aura_mode_label(hw->aura_mode, lab, sizeof(lab)));
        }
        *differs = profile_aura_differs(hw, m->aura);
        break;
    case SF_ASUSD_AC:
    case SF_ASUSD_BAT: {
        int v = f == SF_ASUSD_AC ? m->asusd_ac : m->asusd_bat;
        int lvv = f == SF_ASUSD_AC ? hw->asusd_ac : hw->asusd_bat;
        snprintf(sv, sizeof(sv), "%s", pp_asusd_opt(v));
        if (lvv >= -1)
            snprintf(lv, sizeof(lv), "%s", pp_asusd_opt(lvv));
        *differs = lvv >= -1 && v != lvv;
        break;
    }
    case SF_FAN_CPU:
        format_fan_val(m->fan_cpu_on, m->fan_cpu_t, m->fan_cpu_p, 0,
                       hw->fan_cpu_on, &hw->fan_cpu,
                       sv, sizeof(sv), lv, sizeof(lv), differs);
        break;
    case SF_FAN_GPU:
        format_fan_val(m->fan_gpu_on, m->fan_gpu_t, m->fan_gpu_p, 1,
                       hw->fan_gpu_on, &hw->fan_gpu,
                       sv, sizeof(sv), lv, sizeof(lv), differs);
        break;
    case SF_FAN_MID:
        format_fan_val(m->fan_mid_on, m->fan_mid_t, m->fan_mid_p, 2,
                       hw->fan_mid_on, &hw->fan_mid,
                       sv, sizeof(sv), lv, sizeof(lv), differs);
        if (!hw->has_fan_mid) {
            lv[0] = '\0';
            *differs = false;
        }
        break;
    default:
        break;
    }

    if (*differs && lv[0])
        snprintf(val, vn, "%.64s  (live: %.32s)", sv, lv);
    else
        snprintf(val, vn, "%.96s", sv);
}


/* ---- drawing ------------------------------------------------------------ */

static void draw_snap_row(struct ncplane *n, int x, int y, int w,
                          const char *name, const char *badge,
                          uint32_t badge_fg, bool sel, bool focused)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    uint32_t nfg = sel ? (focused ? pal->accent : pal->text) : pal->text;
    bool bg = sel && focused;

    ncplane_set_channels(n, ui_ch(nfg, bg));
    ncplane_set_styles(n, sel ? NCSTYLE_BOLD : NCSTYLE_NONE);
    ncplane_cursor_move_yx(n, y, x);
    for (int i = 0; i < w; i++)
        ncplane_putchar(n, ' ');

    int bw = badge && badge[0] ? ut_cells(badge) : 0;
    int max_l = bw > 0 ? (w - bw - 3) : (w - 2);
    if (max_l < 4)
        max_l = w - 2;

    char lbuf[96];
    snprintf(lbuf, sizeof(lbuf), "%s%s", sel ? "▸ " : "  ", name);
    ui_trunc(lbuf, max_l);
    ncplane_putstr_yx(n, y, x, lbuf);
    ncplane_set_styles(n, NCSTYLE_NONE);

    if (bw > 0 && w - bw - 1 > x + 4) {
        ncplane_set_channels(n, ui_ch(badge_fg, bg));
        ncplane_putstr_yx(n, y, x + w - bw - 1, badge);
    }
}

static void draw_field_row(struct ncplane *n, int x, int y, int w,
                           const char *label, const char *value,
                           uint32_t vfg, bool sel)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    ncplane_set_channels(n, ui_ch(sel ? pal->accent : pal->text, sel));
    ncplane_set_styles(n, sel ? NCSTYLE_BOLD : NCSTYLE_NONE);
    ncplane_cursor_move_yx(n, y, x);
    for (int i = 0; i < w; i++)
        ncplane_putchar(n, ' ');

    char lbuf[64];
    snprintf(lbuf, sizeof(lbuf), "%s%s", sel ? "▸ " : "  ", label);
    ui_trunc(lbuf, w / 2);
    ncplane_putstr_yx(n, y, x, lbuf);
    ncplane_set_styles(n, NCSTYLE_NONE);

    int lw = ut_cells(lbuf);
    int maxv = w - lw - 2;
    if (maxv > 2 && value && value[0]) {
        char vbuf[128];
        snprintf(vbuf, sizeof(vbuf), "%s", value);
        ui_trunc(vbuf, maxv);
        int vw = ut_cells(vbuf);
        int vx = x + w - vw - 1;
        if (vx < x + lw + 1)
            vx = x + lw + 1;
        ncplane_set_channels(n, ui_ch(sel ? pal->accent : vfg, sel));
        if (sel)
            ncplane_set_styles(n, NCSTYLE_BOLD);
        ncplane_putstr_yx(n, y, vx, vbuf);
        ncplane_set_styles(n, NCSTYLE_NONE);
    }
}

/* Split left column: top = SNAPSHOTS (.ctr), bottom = FAN CURVES (.fc). */
static void draw_list_pane(struct ncplane *n, const rect_t *r, bool show_foot)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x, y = r->y, w = r->w;
    if (w < 12 || r->h < 6)
        return;

    int foot_h = show_foot ? 3 : 0;
    int body_h = r->h - foot_h;
    if (body_h < 6)
        body_h = r->h;

    int top_h = (body_h + 1) / 2;
    if (top_h < 3)
        top_h = 3;

    /* ---- Top half: SNAPSHOTS ---- */
    bool snap_foc = !g_ui.prof_in_fcurves && !g_ui.prof_in_edit;
    char hdr[72];
    snprintf(hdr, sizeof(hdr), "%sSNAPSHOTS (%d)",
             !g_ui.prof_in_fcurves ? "▸ " : "  ", g_ui.prof_n);
    ui_putln(n, x, y, w, hdr, snap_foc ? pal->accent : pal->muted,
             !g_ui.prof_in_fcurves);
    tgt_register(x, y, w, 1, TGT(TGT_PANEL_PROFILES, ACT_PL_HDR_SNAP));
    ui_hline(n, x, y + 1, w, pal->border);

    int s_rows = top_h - 2;
    if (s_rows < 1)
        s_rows = 1;
    if (g_ui.prof_n <= s_rows) {
        g_ui.prof_top = 0;
    } else {
        if (g_ui.prof_top > g_ui.prof_sel)
            g_ui.prof_top = g_ui.prof_sel;
        if (g_ui.prof_sel >= g_ui.prof_top + s_rows)
            g_ui.prof_top = g_ui.prof_sel - s_rows + 1;
        if (g_ui.prof_top + s_rows > g_ui.prof_n)
            g_ui.prof_top = g_ui.prof_n - s_rows;
        if (g_ui.prof_top < 0)
            g_ui.prof_top = 0;
    }

    if (g_ui.prof_n == 0) {
        ui_putln(n, x, y + 2, w, "(none — press s to save snapshot)",
                 pal->muted, false);
    } else {
        for (int i = g_ui.prof_top, shown = 0;
             i < g_ui.prof_n && shown < s_rows; i++, shown++) {
            int ry = y + 2 + shown;
            bool sel = (i == g_ui.prof_sel);
            char badge[20] = "";
            uint32_t bfg = pal->muted;
            if (!g_ui.prof_in_fcurves && sel && g_ui.prof_del_arm == i) {
                snprintf(badge, sizeof(badge), "DELETE?");
                bfg = pal->err;
            } else if (!g_ui.prof_in_fcurves && sel && g_ui.prof_upd_arm == i) {
                snprintf(badge, sizeof(badge), "UPDATE?");
                bfg = pal->warn;
            } else if (pp_meta_ok[i]) {
                int nd = profile_meta_diff_count(g_ui.hw, &pp_meta[i]);
                if (nd == 0) {
                    snprintf(badge, sizeof(badge), "≡ live");
                    bfg = pal->ok;
                } else {
                    snprintf(badge, sizeof(badge), "Δ %d", nd);
                    bfg = pal->warn;
                }
            }
            draw_snap_row(n, x, ry, w, g_ui.profs[i], badge, bfg,
                          sel && !g_ui.prof_in_fcurves, snap_foc);
            tgt_register(x, ry, w, 1, TGT(TGT_PANEL_PROFILES, ACT_PL_ITEM + i));
        }
    }

    /* ---- Bottom half: SAVED FAN CURVES ---- */
    int by = y + top_h;
    if (by + 2 < r->y + r->h - foot_h) {
        bool fc_foc = g_ui.prof_in_fcurves && !g_ui.prof_in_edit;
        snprintf(hdr, sizeof(hdr), "%sFAN CURVES (%d)  [f]",
                 g_ui.prof_in_fcurves ? "▸ " : "  ", g_ui.fc_n);
        ui_putln(n, x, by, w, hdr, fc_foc ? pal->accent : pal->muted,
                 g_ui.prof_in_fcurves);
        tgt_register(x, by, w, 1, TGT(TGT_PANEL_PROFILES, ACT_PL_HDR_FC));
        ui_hline(n, x, by + 1, w, pal->border);

        int f_rows = (r->y + body_h) - (by + 2);
        if (f_rows < 1)
            f_rows = 1;
        if (g_ui.fc_n <= f_rows) {
            g_ui.fc_top = 0;
        } else {
            if (g_ui.fc_top > g_ui.fc_sel)
                g_ui.fc_top = g_ui.fc_sel;
            if (g_ui.fc_sel >= g_ui.fc_top + f_rows)
                g_ui.fc_top = g_ui.fc_sel - f_rows + 1;
            if (g_ui.fc_top + f_rows > g_ui.fc_n)
                g_ui.fc_top = g_ui.fc_n - f_rows;
            if (g_ui.fc_top < 0)
                g_ui.fc_top = 0;
        }

        if (g_ui.fc_n == 0) {
            ui_putln(n, x, by + 2, w,
                     g_ui.prof_in_fcurves
                         ? "(none — press s to save fan curve)"
                         : "(none — f then s, or s in 2 Fans)",
                     pal->muted, false);
        } else {
            for (int i = g_ui.fc_top, shown = 0;
                 i < g_ui.fc_n && shown < f_rows; i++, shown++) {
                int ry = by + 2 + shown;
                bool sel = (i == g_ui.fc_sel);
                char badge[20] = "";
                uint32_t bfg = pal->muted;
                if (g_ui.prof_in_fcurves && sel && g_ui.prof_del_arm == i) {
                    snprintf(badge, sizeof(badge), "DELETE?");
                    bfg = pal->err;
                } else if (g_ui.prof_in_fcurves && sel && g_ui.prof_upd_arm == i) {
                    snprintf(badge, sizeof(badge), "UPDATE?");
                    bfg = pal->warn;
                } else if (pp_fc_ok[i]) {
                    int nd = fcurve_diff_count(g_ui.hw, &pp_fc_meta[i]);
                    if (nd == 0) {
                        snprintf(badge, sizeof(badge), "≡ live");
                        bfg = pal->ok;
                    } else {
                        snprintf(badge, sizeof(badge), "Δ %d", nd);
                        bfg = pal->warn;
                    }
                }
                draw_snap_row(n, x, ry, w, g_ui.fcurves[i], badge, bfg,
                              sel && g_ui.prof_in_fcurves, fc_foc);
                tgt_register(x, ry, w, 1,
                             TGT(TGT_PANEL_PROFILES, ACT_PL_FC_ITEM + i));
            }
        }
    }

    /* Narrow-mode compact footer when right inspector pane is hidden */
    if (show_foot && foot_h > 0) {
        int fy = r->y + r->h - foot_h;
        char sum[160] = "", diff[128] = "";
        bool have = false;
        if (g_ui.prof_in_fcurves && g_ui.fc_sel < g_ui.fc_n &&
            pp_fc_ok[g_ui.fc_sel]) {
            fcurve_summary(&pp_fc_meta[g_ui.fc_sel], sum, sizeof(sum));
            fcurve_diff(g_ui.hw, &pp_fc_meta[g_ui.fc_sel], diff, sizeof(diff));
            have = true;
        } else if (!g_ui.prof_in_fcurves && g_ui.prof_sel < g_ui.prof_n &&
                   pp_meta_ok[g_ui.prof_sel]) {
            profile_meta_summary(&pp_meta[g_ui.prof_sel], sum, sizeof(sum));
            profile_meta_diff(g_ui.hw, &pp_meta[g_ui.prof_sel], diff, sizeof(diff));
            have = true;
        }
        if (have && fy > y) {
            ui_hline(n, x, fy, w, pal->border);
            bool synced = strncmp(diff, "≡", 3) == 0;
            ui_putln(n, x, fy + 1, w, sum, pal->text, false);
            ui_putln(n, x, fy + 2, w, diff, synced ? pal->ok : pal->warn, false);
        }
    }
}

static void draw_fcurve_editor_pane(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x, y = r->y, w = r->w;
    if (w < 16 || r->h < 5)
        return;

    if (g_ui.fc_n == 0 || g_ui.fc_sel >= g_ui.fc_n) {
        ui_putln(n, x, y++, w, "FAN CURVE INSPECTOR", pal->muted, true);
        ui_hline(n, x, y++, w, pal->border);
        ui_putln(n, x, y + 1, w,
                 "Save a fan curve with [s] (custom name), [n] (auto-name), or [s] in 2 Fans.",
                 pal->muted, false);
        ui_putln(n, x, y + 2, w,
                 "Saved fan curves can be edited here, renamed [r], or selected inside Snapshots!",
                 pal->muted, false);
        return;
    }

    const char *name = g_ui.fcurves[g_ui.fc_sel];
    const fcurve_meta_t *fm = g_ui.prof_in_edit ? &g_ui.fc_edit
                                                : &pp_fc_meta[g_ui.fc_sel];

    char hdr[96];
    if (g_ui.prof_in_edit) {
        snprintf(hdr, sizeof(hdr), "EDIT FAN CURVE · %.44s%s",
                 name, g_ui.fc_edit_dirty ? " ●" : "");
        ui_putln(n, x, y, w, hdr,
                 g_ui.fc_edit_dirty ? pal->warn : pal->accent, true);
        const ui_btndef_t btns[] = {
            { "Save (w)", g_ui.fc_edit_dirty, TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_SAVE) },
            { "Skip (x)", false,              TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_SKIP) },
            { "Live (f)", false,              TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_CURV) },
            { "Graph (o)", false,             TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_OPEN) },
            { "Back", false,                  TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_BACK) },
        };
        int bw = 47;
        if (w > bw + 24)
            ui_btn_row(n, y, x + w - bw, bw, btns, 5);
    } else {
        snprintf(hdr, sizeof(hdr), "FAN CURVE · %.48s", name);
        ui_putln(n, x, y, w, hdr, pal->muted, true);
        const ui_btndef_t btns[] = {
            { "Edit curve (e)", false, TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_EDIT) },
            { "Graph (o)", false,      TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_OPEN) },
        };
        int bw = 28;
        if (w > bw + 20)
            ui_btn_row(n, y, x + w - bw, bw, btns, 2);
    }
    y++;
    ui_hline(n, x, y++, w, pal->border);

    char meta_ln[160];
    snprintf(meta_ln, sizeof(meta_ln), "saved %s · note: %s",
             fm->saved[0] ? fm->saved : "-",
             fm->note[0] ? fm->note : "(none — press c)");
    ui_putln(n, x, y++, w, meta_ln, pal->muted, false);

    char diff_ln[160];
    fcurve_diff(g_ui.hw, fm, diff_ln, sizeof(diff_ln));
    bool synced = strncmp(diff_ln, "≡", 3) == 0;
    ui_putln(n, x, y++, w, diff_ln, synced ? pal->ok : pal->warn, false);
    y++;

    fan_curve_t lv_cpu, lv_gpu, lv_mid;
    fan_to_hw8(&g_ui.hw->fan_cpu, &lv_cpu);
    fan_to_hw8(&g_ui.hw->fan_gpu, &lv_gpu);
    fan_to_hw8(&g_ui.hw->fan_mid, &lv_mid);

    int fcf_n = pp_fc_visible_count(g_ui.hw, fm);
    if (g_ui.fc_edit_sel >= fcf_n)
        g_ui.fc_edit_sel = fcf_n - 1;

    int avail = (r->y + r->h) - y - 1;
    if (avail < 1)
        avail = 1;

    if (fcf_n <= avail) {
        g_ui.fc_edit_top = 0;
    } else {
        int cur = g_ui.prof_in_edit ? g_ui.fc_edit_sel : 0;
        if (g_ui.fc_edit_top > cur)
            g_ui.fc_edit_top = cur;
        if (cur >= g_ui.fc_edit_top + avail)
            g_ui.fc_edit_top = cur - avail + 1;
        if (g_ui.fc_edit_top + avail > fcf_n)
            g_ui.fc_edit_top = fcf_n - avail;
        if (g_ui.fc_edit_top < 0)
            g_ui.fc_edit_top = 0;
    }

    for (int row = g_ui.fc_edit_top, shown = 0;
         row < fcf_n && shown < avail; row++, shown++) {
        int ry = y + shown;
        bool sel = g_ui.prof_in_edit && (row == g_ui.fc_edit_sel);
        int side = pp_fc_row_side(row);
        int pt = pp_fc_row_pt(row);
        const char *sname = side == 2 ? "MID" : (side == 1 ? "GPU" : "CPU");
        int on = side == 2 ? fm->mid_on : (side == 1 ? fm->gpu_on : fm->cpu_on);
        bool has = side == 2 ? fm->has_mid : (side == 1 ? fm->has_gpu : fm->has_cpu);
        const fan_curve_t *fc = side == 2 ? &fm->mid : (side == 1 ? &fm->gpu : &fm->cpu);
        const fan_curve_t *lv = side == 2 ? &lv_mid : (side == 1 ? &lv_gpu : &lv_cpu);
        bool lv_on = side == 2 ? g_ui.hw->fan_mid_on
                   : side == 1 ? g_ui.hw->fan_gpu_on : g_ui.hw->fan_cpu_on;
        bool have_live = (side != 2) || g_ui.hw->has_fan_mid;

        char label[40], val[128];
        uint32_t vfg;

        if (pt < 0) {
            snprintf(label, sizeof(label), "%s custom mode", sname);
            if (on < 0 && !has) {
                snprintf(val, sizeof(val), "— (skip)");
                vfg = pal->muted;
            } else {
                int eff_on = (on == 0) ? 0 : 1;
                bool df = have_live && (eff_on != (int)lv_on);
                snprintf(val, sizeof(val), "%s%s",
                         eff_on ? "on (custom curve)" : "off (factory auto)",
                         df ? (lv_on ? "  (live: on)" : "  (live: off)") : "");
                vfg = df ? pal->warn : pal->text;
            }
        } else {
            snprintf(label, sizeof(label), "  %s point %d", sname, pt + 1);
            if (sel && g_ui.prof_val_typing) {
                char disp[72];
                tin_format(&g_ui.prof_val_in, disp, sizeof(disp), true);
                snprintf(val, sizeof(val), "[ %s ]", disp);
                draw_field_row(n, x, ry, w, label, val, pal->accent, true);
                tgt_register(x, ry, w, 1,
                             TGT(TGT_PANEL_PROFILES, ACT_PL_FC_FIELD + row));
                continue;
            }
            if ((on < 0 && !has) || !has) {
                snprintf(val, sizeof(val), "—");
                vfg = pal->muted;
            } else if (on == 0) {
                snprintf(val, sizeof(val), "%3d °C  ·  %3d%% (%d)  [inactive]",
                         fc->temp_c[pt], fan_pwm_to_pct(fc->pwm[pt]), fc->pwm[pt]);
                vfg = pal->muted;
            } else {
                bool df = have_live && (fc->temp_c[pt] != lv->temp_c[pt] ||
                                        fc->pwm[pt] != lv->pwm[pt]);
                if (df)
                    snprintf(val, sizeof(val),
                             "%3d °C  →  %3d%% (%3d)  (live: %d°:%d%%)",
                             fc->temp_c[pt], fan_pwm_to_pct(fc->pwm[pt]),
                             fc->pwm[pt], lv->temp_c[pt],
                             fan_pwm_to_pct(lv->pwm[pt]));
                else
                    snprintf(val, sizeof(val), "%3d °C  →  %3d%% (%3d)",
                             fc->temp_c[pt], fan_pwm_to_pct(fc->pwm[pt]),
                             fc->pwm[pt]);
                vfg = df ? pal->warn : pal->text;
            }
        }
        draw_field_row(n, x, ry, w, label, val, vfg, sel);
        tgt_register(x, ry, w, 1, TGT(TGT_PANEL_PROFILES, ACT_PL_FC_FIELD + row));
    }

    int hy = r->y + r->h - 1;
    if (hy > y) {
        if (g_ui.prof_in_edit && g_ui.prof_val_typing) {
            ui_putln(n, x, hy, w,
                     "Enter ok · Esc cancel · '<temp> <pwm|pct%>' (e.g. '65 50%' or '65 128') or '-' to skip",
                     pal->accent, false);
        } else if (g_ui.prof_in_edit) {
            ui_putln(n, x, hy, w,
                     "h/l PWM ±5 · </> Temp ±1°C · e exact · m factory ref · f live · o graph · w/Enter save",
                     pal->muted, false);
        } else {
            ui_putln(n, x, hy, w,
                     "Enter apply to EC · e edit points · o open in 2 Fans graph · r rename · f back to snapshots",
                     pal->muted, false);
        }
    }
}

static void draw_editor_pane(struct ncplane *n, const rect_t *r)
{
    if (g_ui.prof_in_fcurves) {
        draw_fcurve_editor_pane(n, r);
        return;
    }

    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x, y = r->y, w = r->w;
    if (w < 16 || r->h < 5)
        return;

    if (g_ui.prof_n == 0 || g_ui.prof_sel >= g_ui.prof_n) {
        ui_putln(n, x, y++, w, "INSPECTOR", pal->muted, true);
        ui_hline(n, x, y++, w, pal->border);
        ui_putln(n, x, y + 1, w,
                 "Save a snapshot with [s] (custom name) or [n] (auto-name).",
                 pal->muted, false);
        ui_putln(n, x, y + 2, w,
                 "Press [f] to switch to Saved Fan Curves on the bottom left.",
                 pal->muted, false);
        return;
    }

    if (g_ui.prof_meta_sel != g_ui.prof_sel && !g_ui.prof_in_edit)
        pp_sync_edit_from_sel();

    const char *name = g_ui.profs[g_ui.prof_sel];
    const profile_meta_t *m = g_ui.prof_in_edit ? &g_ui.prof_edit
                                                : &pp_meta[g_ui.prof_sel];

    char hdr[96];
    if (g_ui.prof_in_edit) {
        snprintf(hdr, sizeof(hdr), "EDIT SNAPSHOT · %.48s%s",
                 name, g_ui.prof_edit_dirty ? " ●" : "");
        ui_putln(n, x, y, w, hdr,
                 g_ui.prof_edit_dirty ? pal->warn : pal->accent, true);
        if (g_ui.prof_in_cores) {
            const ui_btndef_t btns[] = {
                { "Save (w)", g_ui.prof_edit_dirty, TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_SAVE) },
                { "Back", false,                    TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_BACK) },
            };
            int bw = 17;
            if (w > bw + 24)
                ui_btn_row(n, y, x + w - bw, bw, btns, 2);
        } else {
            const ui_btndef_t btns[] = {
                { "Save (w)", g_ui.prof_edit_dirty, TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_SAVE) },
                { "Skip (x)", false,                TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_SKIP) },
                { "Live (f)", false,                TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_CURV) },
                { "Back", false,                    TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_BACK) },
            };
            int bw = 37;
            if (w > bw + 24)
                ui_btn_row(n, y, x + w - bw, bw, btns, 4);
        }
    } else {
        snprintf(hdr, sizeof(hdr), "INSPECTOR · %.48s", name);
        ui_putln(n, x, y, w, hdr, pal->muted, true);
        const ui_btndef_t btns[] = {
            { "Edit fields (e)", false, TGT(TGT_PANEL_PROFILES, ACT_PL_BTN_EDIT) },
        };
        int bw = 18;
        if (w > bw + 20)
            ui_btn_row(n, y, x + w - bw, bw, btns, 1);
    }
    y++;
    ui_hline(n, x, y++, w, pal->border);

    if (g_ui.prof_in_cores) {
        rect_t cr = { x, y, w, (r->y + r->h) - y };
        editor_corefreq_draw(n, &cr);
        return;
    }

    char meta_ln[192];
    if (m->topo[0])
        snprintf(meta_ln, sizeof(meta_ln), "saved %s · topo %s · note: %s",
                 m->saved[0] ? m->saved : "-", m->topo,
                 m->note[0] ? m->note : "(none — press c)");
    else
        snprintf(meta_ln, sizeof(meta_ln), "saved %s · note: %s",
                 m->saved[0] ? m->saved : "-",
                 m->note[0] ? m->note : "(none — press c)");
    ui_putln(n, x, y++, w, meta_ln, pal->muted, false);

    char diff_ln[160];
    profile_meta_diff(g_ui.hw, m, diff_ln, sizeof(diff_ln));
    bool synced = strncmp(diff_ln, "≡", 3) == 0;
    ui_putln(n, x, y++, w, diff_ln, synced ? pal->ok : pal->warn, false);
    y++;

    int sf_n = pp_sf_visible_count(g_ui.hw, m);
    if (g_ui.prof_edit_sel >= sf_n)
        g_ui.prof_edit_sel = sf_n - 1;

    int bot_reserve = g_ui.prof_in_edit ? 2 : 1;
    int avail = (r->y + r->h) - y - bot_reserve;
    if (avail < 1)
        avail = 1;

    if (sf_n <= avail) {
        g_ui.prof_edit_top = 0;
    } else {
        int cur = g_ui.prof_in_edit ? g_ui.prof_edit_sel : 0;
        if (g_ui.prof_edit_top > cur)
            g_ui.prof_edit_top = cur;
        if (cur >= g_ui.prof_edit_top + avail)
            g_ui.prof_edit_top = cur - avail + 1;
        if (g_ui.prof_edit_top + avail > sf_n)
            g_ui.prof_edit_top = sf_n - avail;
        if (g_ui.prof_edit_top < 0)
            g_ui.prof_edit_top = 0;
    }

    for (int f = g_ui.prof_edit_top, shown = 0;
         f < sf_n && shown < avail; f++, shown++) {
        int ry = y + shown;
        bool sel = g_ui.prof_in_edit && (f == g_ui.prof_edit_sel);
        char val[128];
        bool omitted = false, differs = false;

        if (sel && g_ui.prof_val_typing) {
            char disp[72];
            tin_format(&g_ui.prof_val_in, disp, sizeof(disp), true);
            snprintf(val, sizeof(val), "[ %s ]", disp);
            draw_field_row(n, x, ry, w, PP_SF_LABELS[f], val, pal->accent, true);
        } else {
            pp_field_format(m, g_ui.hw, f, val, sizeof(val), &omitted, &differs);
            uint32_t vfg = omitted ? pal->muted
                         : differs ? pal->warn
                                   : pal->text;
            draw_field_row(n, x, ry, w, PP_SF_LABELS[f], val, vfg, sel);
        }
        tgt_register(x, ry, w, 1, TGT(TGT_PANEL_PROFILES, ACT_PL_FIELD + f));
    }

    int hy = r->y + r->h - 1;
    if (hy > y) {
        if (g_ui.prof_in_edit && g_ui.prof_val_typing) {
            const char *fmt_hint =
                g_ui.prof_edit_sel == SF_PL
                    ? "Enter ok · Esc cancel · watts PL1,PL2[,PL3] (e.g. 60,75,75 · one value = all) or off"
                : g_ui.prof_edit_sel == SF_GPU_CLOCK
                    ? "Enter ok · Esc cancel · MHz (180..3000) or 'reset' to unlock"
                : g_ui.prof_edit_sel == SF_FREQ
                    ? "Enter ok · Esc cancel · <mhz> | core <cpu-id> <mhz> | group <name|n> <mhz> | max | clear"
                : g_ui.prof_edit_sel == SF_AURA
                    ? "Enter ok · Esc cancel · <effect> <colour|hex>, e.g. static 1a2b3c"
                : g_ui.prof_edit_sel == SF_ASUSD_AC || g_ui.prof_edit_sel == SF_ASUSD_BAT
                    ? "Enter ok · Esc cancel · off|quiet|balanced|performance"
                : g_ui.prof_edit_sel == SF_FAN_CPU ||
                  g_ui.prof_edit_sel == SF_FAN_GPU ||
                  g_ui.prof_edit_sel == SF_FAN_MID
                    ? "Enter ok · Esc cancel · saved curve name, quiet|balanced|performance, off, or '-' skip"
                    : "Enter confirm · Esc cancel · '-' to skip field";
            ui_putln(n, x, hy, w, fmt_hint, pal->accent, false);
        } else if (g_ui.prof_in_edit &&
                   (g_ui.prof_edit_sel == SF_FAN_CPU ||
                    g_ui.prof_edit_sel == SF_FAN_GPU ||
                    g_ui.prof_edit_sel == SF_FAN_MID)) {
            ui_putln(n, x, hy, w,
                     g_ui.hw->has_fan_mid
                         ? "h/l pick saved fan curve / ref / off · a apply to all fans · e type name · x skip · w save"
                         : "h/l pick saved fan curve / ref / off · a apply to CPU+GPU · e type name · x skip · w save",
                     pal->accent, false);
        } else if (g_ui.prof_in_edit) {
            ui_putln(n, x, hy, w,
                     "h/l change · x skip (—) · e exact · f live · c cores · w/Enter save",
                     pal->muted, false);
        } else {
            ui_putln(n, x, hy, w,
                     "Press e to edit snapshot · f switches left list to Saved Fan Curves",
                     pal->muted, false);
        }
    }
}

void panel_profiles_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x, y = r->y, w = r->w;
    if (w < 12 || r->h < 6)
        return;

    int cur_n   = g_ui.prof_in_fcurves ? g_ui.fc_n : g_ui.prof_n;
    int cur_sel = g_ui.prof_in_fcurves ? g_ui.fc_sel : g_ui.prof_sel;
    const char *cur_name = (cur_n > 0 && cur_sel >= 0 && cur_sel < cur_n)
        ? (g_ui.prof_in_fcurves ? g_ui.fcurves[cur_sel] : g_ui.profs[cur_sel])
        : "";

    if (g_ui.prof_del_arm >= cur_n || g_ui.prof_del_arm != cur_sel)
        g_ui.prof_del_arm = -1;
    if (g_ui.prof_upd_arm >= cur_n || g_ui.prof_upd_arm != cur_sel)
        g_ui.prof_upd_arm = -1;

    /* Top action / confirmation banner (full workspace width) */
    if (g_ui.prof_input != PL_INPUT_NONE) {
        const char *kind = g_ui.prof_in_fcurves ? "fan curve " : "";
        const char *act = g_ui.prof_input == PL_INPUT_SAVE   ? "save"
                        : g_ui.prof_input == PL_INPUT_RENAME ? "rename"
                                                             : "note";
        const tinput_t *fld = g_ui.prof_input == PL_INPUT_NOTE
                                  ? &g_ui.prof_note : &g_ui.prof_name;
        char disp[96], line[160];
        tin_format(fld, disp, sizeof(disp), true);
        snprintf(line, sizeof(line), "%s%s: %s   (Enter ok · Esc cancel)",
                 kind, act, disp);
        ui_putln(n, x, y++, w, line, pal->accent, true);
        if (g_ui.prof_input == PL_INPUT_SAVE) {
            char prev[160], line2[192];
            if (g_ui.prof_in_fcurves) {
                fcurve_meta_t tmp;
                fcurve_meta_from_hw(g_ui.hw, &tmp);
                fcurve_summary(&tmp, prev, sizeof(prev));
            } else {
                profile_capture_line(g_ui.hw, prev, sizeof(prev));
            }
            snprintf(line2, sizeof(line2), "will save: %.140s", prev);
            ui_putln(n, x, y++, w, line2, pal->muted, false);
        }
        ui_hline(n, x, y++, w, pal->border);
    } else if (g_ui.prof_del_arm >= 0 && g_ui.prof_del_arm == cur_sel && cur_name[0]) {
        char warn[140];
        snprintf(warn, sizeof(warn),
                 "press d again to delete %s'%.48s' · any other key cancels",
                 g_ui.prof_in_fcurves ? "fan curve " : "", cur_name);
        ui_putln(n, x, y++, w, warn, pal->err, true);
        ui_hline(n, x, y++, w, pal->border);
    } else if (g_ui.prof_upd_arm >= 0 && g_ui.prof_upd_arm == cur_sel && cur_name[0]) {
        char warn[160];
        snprintf(warn, sizeof(warn),
                 "press u again to overwrite %s'%.48s' with live hardware · any other key cancels",
                 g_ui.prof_in_fcurves ? "fan curve " : "", cur_name);
        ui_putln(n, x, y++, w, warn, pal->warn, true);
        ui_hline(n, x, y++, w, pal->border);
    }

    int rem_h = (r->y + r->h) - y;
    if (rem_h < 4)
        return;

    if (w >= 82) {
        int lw = ut_clamp_i((w * 35) / 100, 26, 38);
        rect_t rl = { x, y, lw, rem_h };
        rect_t rr = { x + lw + 3, y, w - (lw + 3), rem_h };
        draw_list_pane(n, &rl, false);
        ui_vline(n, x + lw + 1, y, rem_h, pal->border);
        draw_editor_pane(n, &rr);
    } else if (g_ui.prof_in_edit) {
        rect_t rr = { x, y, w, rem_h };
        draw_editor_pane(n, &rr);
    } else {
        rect_t rl = { x, y, w, rem_h };
        draw_list_pane(n, &rl, true);
    }
}

