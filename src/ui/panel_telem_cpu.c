#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_telem_internal.h"

#include <stdio.h>
#include <string.h>

/* Expanded CPU detail page series: split cleanly into Thermals, Power
 * (whole APU -> direct CPU rail -> pure core sum -> SoC+iGPU -> Vcore)
 * and Performance so related metrics read together at a glance. */
static const chartdef_t CD_CPU_THERM[] = {
    { "Tctl", U_TEMP, TS_CPU_TEMP,
      "package control temperature (k10temp hottest sensor)", ZN_TEMP, -1, NULL },
    { "Tccd1", U_TEMP, TS_CPU_CCD1,
      "CCD1 die temperature (k10temp)", ZN_TEMP, -1, NULL },
    { "Tccd2", U_TEMP, TS_CPU_CCD2,
      "CCD2 die temperature (k10temp)", ZN_TEMP, -1, NULL },
};
static const chartdef_t CD_CPU_PWR[] = {
    { "APU PPT", U_W, TS_IGPU_MW,
      "whole-APU package power: CPU + I/O die (SoC + iGPU + misc)",
      ZN_NONE, -1, NULL },
    { "CPU power", U_W, TS_CPU_PWR_MW,
      "direct CPU power rail (ryzen_smu VDDCR_VDD: cores + L3/uncore)",
      ZN_NONE, -1, NULL },
    { "CPU cores", U_W, TS_CPU_CORES_MW,
      "CPU cores only (sum of per-core CORE_POWER = CCD1 + CCD2)",
      ZN_NONE, -1, NULL },
    { "IOD / SoC", U_W, TS_CPU_IOD_MW,
      "I/O die total power (VDDCR_SOC + VDDCR_MISC + VDDIO/PHY)",
      ZN_NONE, -1, NULL },
    { "Vcore", U_VOLT, TS_CPU_VOLT_MV,
      "CPU rail voltage (ryzen_smu VDDCR_VDD)", ZN_VOLT, -1, NULL },
};
static const chartdef_t CD_CPU_PERF[] = {
    { "clock", U_MHZ, TS_CPU_MHZ,
      "thread-0 live frequency (sampled cpu)", ZN_NONE, -1, NULL },
    { "avg util", U_PCT, TS_CPU_AVG_UTIL,
      "mean core utilisation (physical cores, SMT merged)", ZN_UTIL, -1, NULL },
    { "busiest", U_PCT, TS_BUSIEST_UTIL,
      "highest single-core utilisation (busiest thread)", ZN_UTIL, -1, NULL },
    { "load 1m", U_LOAD, TS_CPU_LOAD,
      "1-min load average (runnable tasks)", ZN_NONE, -1, NULL },
    { "psi cpu", U_PSI, TS_PSI_CPU,
      "% of the last 10 s some task stalled on CPU (psi some)", ZN_NONE, -1, NULL },
};

/* ---- expanded CPU detail: grouped by CCD with live temp & bars ------- */

static double hw_ccd_temp_c(const hw_state_t *hw, int g)
{
    if (g == 0)
        return hw->cpu_temp_ccd1_mc > 0 ? hw->cpu_temp_ccd1_mc / 1000.0
                                        : (double)hw->cpu_temp_ccd1;
    if (g == 1)
        return hw->cpu_temp_ccd2_mc > 0 ? hw->cpu_temp_ccd2_mc / 1000.0
                                        : (double)hw->cpu_temp_ccd2;
    return -1;
}

/* "── CCD1  94.5 °C · avg 18% · peak 5120 MHz ────..." with bold zone-
 * coloured CCD temperature right in the group header. */
static void dt_grp_hdr(struct ncplane *n, int x, int y, int w, int g,
                       const hw_state_t *hw)
{
    if (w < 12)
        return;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int end = x + w;
    int cx = x;

    ui_putln(n, cx, y, end - cx, "── ", pal->muted, false);
    cx += 3;

    const char *tag = hw_grp_label(hw, g);
    int tc = ut_cells(tag);
    if (cx + tc <= end) {
        ui_putln(n, cx, y, end - cx, tag, pal->text, true);
        cx += tc;
    }

    bool k10_ccd = (hw->cpu_temp_src == HW_TEMP_K10TEMP &&
                    hw->grp_kind[g] == HW_CORE_STD);
    double temp_c = k10_ccd ? hw_ccd_temp_c(hw, g) : -1;
    if (temp_c >= 0) {
        char tb[24];
        snprintf(tb, sizeof tb, " %.1f °C", temp_c);
        int tbc = ut_cells(tb);
        if (cx + tbc <= end) {
            ui_putln(n, cx, y, end - cx, tb,
                     pt_zone_color(ZN_TEMP, temp_c, pal), true);
            cx += tbc;
        }
    } else if (k10_ccd && hw->grp_n >= 2 && g < 2) {
        static const char na[] = " -- °C";
        int nac = ut_cells(na);
        if (cx + nac <= end) {
            ui_putln(n, cx, y, end - cx, na, pal->muted, false);
            cx += nac;
        }
    }

    int avg_u = -1, peak_m = -1;
    hw_grp_stats(hw->core_grp, hw->core_util, hw->core_mhz, hw->core_n,
                 g, &avg_u, &peak_m);
    long grp_mw = 0;
    bool have_grp_mw = false;
    if (hw->has_core_pwr) {
        for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
            int cg = hw->core_grp[i];
            if (cg < 0)
                cg = 0;
            if (cg == g && hw->core_pwr_mw[i] >= 0) {
                grp_mw += hw->core_pwr_mw[i];
                have_grp_mw = true;
            }
        }
    }
    char au[16], pm[20], full_p[80], mid_p[64], full[64], shrt[40];
    if (avg_u >= 0)
        snprintf(au, sizeof au, "%d%%", avg_u);
    else
        snprintf(au, sizeof au, "--");
    if (peak_m > 0)
        snprintf(pm, sizeof pm, "%d MHz", peak_m);
    else
        snprintf(pm, sizeof pm, "--");
    if (have_grp_mw) {
        snprintf(full_p, sizeof full_p, " · %.1f W · avg %s · peak %s",
                 grp_mw / 1000.0, au, pm);
        snprintf(mid_p, sizeof mid_p, " · %.1fW · %s · %s",
                 grp_mw / 1000.0, au, pm);
    } else {
        full_p[0] = '\0';
        mid_p[0] = '\0';
    }
    snprintf(full, sizeof full, " · avg %s · peak %s", au, pm);
    if (have_grp_mw)
        snprintf(shrt, sizeof shrt, " · %.1fW · %s", grp_mw / 1000.0, au);
    else
        snprintf(shrt, sizeof shrt, " · %s", au);

    int fpc = ut_cells(full_p), mpc = ut_cells(mid_p);
    int fc = ut_cells(full), sc = ut_cells(shrt);
    if (full_p[0] && cx + fpc + 3 <= end) {
        ui_putln(n, cx, y, end - cx, full_p, pal->muted, false);
        cx += fpc;
    } else if (mid_p[0] && cx + mpc + 3 <= end) {
        ui_putln(n, cx, y, end - cx, mid_p, pal->muted, false);
        cx += mpc;
    } else if (cx + fc + 3 <= end) {
        ui_putln(n, cx, y, end - cx, full, pal->muted, false);
        cx += fc;
    } else if (cx + sc + 3 <= end) {
        ui_putln(n, cx, y, end - cx, shrt, pal->muted, false);
        cx += sc;
    }

    if (cx + 2 < end) {
        cx++;
        ui_hline(n, cx, y, end - cx, pal->muted);
    }
}

typedef struct {
    int x_core;
    int x_temp_r;
    int x_pwr_r;
    int x_volt_r;
    int x_util_r;
    int x_bar;
    int bar_w;
    int x_clk_r;
    int x_cap_r;
    bool show_temp;
    bool show_pwr;
    bool show_volt;
    bool volt_3dec;
    bool show_mhz;
    bool show_cap;
} core_cols_t;

static void core_rich_layout(core_cols_t *cl, int cx, int col_w,
                             bool has_temp, bool has_pwr, bool has_volt)
{
    cl->show_temp = has_temp;
    cl->show_pwr = has_pwr && col_w >= (has_temp ? 41 : 34);
    cl->show_volt = has_volt && col_w >= 44;
    cl->volt_3dec = cl->show_volt && col_w >= 54;
    cl->show_cap = (col_w >= 42);
    cl->show_mhz = (col_w >= (cl->show_volt ? 54 : (has_temp ? 36 : 32)));
    cl->x_core = cx;
    int pos = cx + 4;
    bool tight = cl->show_volt && col_w < 50;
    cl->x_temp_r = pos + (tight ? 7 : 8);
    if (cl->show_temp)
        pos = cl->x_temp_r;
    cl->x_pwr_r = pos + (tight ? 6 : 7);
    if (cl->show_pwr)
        pos = cl->x_pwr_r;
    cl->x_volt_r = pos + (cl->volt_3dec ? 7 : 6);
    if (cl->show_volt)
        pos = cl->x_volt_r;
    cl->x_util_r = pos + 5;
    int left_end = cl->x_util_r + (tight ? 1 : 2);
    int clk_w = cl->show_mhz ? 8 : 5;
    int bar_gap = col_w >= 52 ? 3 : 2;
    int cap_gap = col_w >= 52 ? 3 : 2;
    int cap_w = cl->show_cap ? (cap_gap + 5) : 0;
    int rem = col_w - (left_end - cx) - bar_gap - clk_w - cap_w - 1;
    int max_bar = cl->show_pwr ? 16 : (has_temp ? 20 : 24);
    cl->bar_w = rem >= 6 ? (rem > max_bar ? max_bar : rem) : 0;
    cl->x_bar = left_end;
    cl->x_clk_r = (cl->bar_w > 0 ? cl->x_bar + cl->bar_w + bar_gap
                                 : cl->x_util_r + 2) + clk_w;
    cl->x_cap_r = cl->x_clk_r + cap_gap + 5;
}

static void draw_core_rich_hdr(struct ncplane *n, int y,
                               const core_cols_t *cl, const palette_t *pal)
{
    ui_putln(n, cl->x_core, y, 5, "CORE", pal->muted, false);
    if (cl->show_temp)
        ui_putln(n, cl->x_temp_r - 4, y, 5, "TEMP", pal->muted, false);
    if (cl->show_pwr)
        ui_putln(n, cl->x_pwr_r - 3, y, 4, "PWR", pal->muted, false);
    if (cl->show_volt)
        ui_putln(n, cl->x_volt_r - 4, y, 5, "VOLT", pal->muted, false);
    ui_putln(n, cl->x_util_r - 4, y, 5, "UTIL", pal->muted, false);
    if (cl->bar_w > 0)
        ui_putln(n, cl->x_bar, y, 5, "LOAD", pal->muted, false);
    ui_putln(n, cl->x_clk_r - 5, y, 6, "CLOCK", pal->muted, false);
    if (cl->show_cap)
        ui_putln(n, cl->x_cap_r - 3, y, 4, "CAP", pal->muted, false);
}

static void draw_core_rich_row(struct ncplane *n, int y,
                               const core_cols_t *cl, const hw_state_t *hw,
                               int ci, const palette_t *pal)
{
    int cpu_id = hw->core_cpu[ci];
    int u = hw->core_util[ci], m = hw->core_mhz[ci];
    int tmc = hw->core_temp_mc[ci];
    int pmw = hw->core_pwr_mw[ci];
    int vmv = hw->core_volt_mv[ci];
    int cap = (cpu_id >= 0 && cpu_id < HW_CPU_MAX) ? hw->cpu_mhz_core[cpu_id] : 0;
    int cmax = hw_cpu_max_mhz_for(hw, cpu_id);
    bool clamped = (cap > 0 && cmax > 0 && cmax - cap > 50);

    char id[16], tv[20], pv[16], vv[16], uv[16], mv[24], cv[16];
    snprintf(id, sizeof id, "c%d", cpu_id);
    if (tmc > 0)
        snprintf(tv, sizeof tv, "%.1f°C", tmc / 1000.0);
    else
        snprintf(tv, sizeof tv, "--");
    if (pmw >= 0)
        snprintf(pv, sizeof pv, "%.1fW", pmw / 1000.0);
    else
        snprintf(pv, sizeof pv, "--");
    if (vmv > 0)
        snprintf(vv, sizeof vv, cl->volt_3dec ? "%.3fV" : "%.2fV",
                 vmv / 1000.0);
    else
        snprintf(vv, sizeof vv, "--");
    if (u >= 0)
        snprintf(uv, sizeof uv, "%d%%", u);
    else
        snprintf(uv, sizeof uv, "--");
    if (m >= 0) {
        if (cl->show_mhz)
            snprintf(mv, sizeof mv, "%d MHz", m);
        else
            snprintf(mv, sizeof mv, "%d", m);
    } else {
        snprintf(mv, sizeof mv, "--");
    }
    if (cap > 0)
        snprintf(cv, sizeof cv, "%d", cap);
    else
        snprintf(cv, sizeof cv, "--");

    ui_putln(n, cl->x_core, y, 5, id, pal->muted, false);
    if (cl->show_temp) {
        int tc = ut_cells(tv);
        ui_putln(n, cl->x_temp_r - tc, y, tc, tv,
                 tmc > 0 ? pt_zone_color(ZN_TEMP, tmc / 1000.0, pal) : pal->muted,
                 tmc > 0);
    }
    if (cl->show_pwr) {
        int pc = ut_cells(pv);
        ui_putln(n, cl->x_pwr_r - pc, y, pc, pv,
                 pmw >= 0 ? pal->text : pal->muted, false);
    }
    if (cl->show_volt) {
        int vc = ut_cells(vv);
        ui_putln(n, cl->x_volt_r - vc, y, vc, vv,
                 vmv > 0 ? pt_zone_color(ZN_VOLT, vmv, pal) : pal->muted, false);
    }
    int uc = ut_cells(uv);
    ui_putln(n, cl->x_util_r - uc, y, uc, uv,
             u >= 0 ? pt_zone_color(ZN_UTIL, u, pal) : pal->muted, u >= 0);
    if (cl->bar_w > 0)
        pt_draw_util_bar(n, cl->x_bar, y, cl->bar_w, u, pal);
    int mc = ut_cells(mv);
    ui_putln(n, cl->x_clk_r - mc, y, mc, mv, pal->text, false);
    if (cl->show_cap) {
        int cc = ut_cells(cv);
        ui_putln(n, cl->x_cap_r - cc, y, cc, cv,
                 clamped ? pal->warn : pal->muted, clamped);
    }
}

static void draw_core_compact_hdr(struct ncplane *n, int cx, int y,
                                  bool show_temp, const palette_t *pal)
{
    ui_putln(n, cx, y, 5, "CORE", pal->muted, false);
    if (show_temp) {
        ui_putln(n, cx + 5, y, 3, "T°", pal->muted, false);
        ui_putln(n, cx + 9, y, 3, "U%", pal->muted, false);
        ui_putln(n, cx + 13, y, 4, "MHz", pal->muted, false);
    } else {
        ui_putln(n, cx + 5, y, 5, "UTIL", pal->muted, false);
        ui_putln(n, cx + 10, y, 6, "CLOCK", pal->muted, false);
    }
}

static void draw_core_compact_cell(struct ncplane *n, int cx, int y,
                                   const hw_state_t *hw, int ci,
                                   bool show_temp, const palette_t *pal)
{
    int u = hw->core_util[ci], m = hw->core_mhz[ci];
    int tmc = hw->core_temp_mc[ci];
    char id[16], tv[16], uv[16], mv[16];
    snprintf(id, sizeof id, "c%d", hw->core_cpu[ci]);
    if (tmc > 0)
        snprintf(tv, sizeof tv, "%d°", (tmc + 500) / 1000);
    else
        snprintf(tv, sizeof tv, "--");
    if (u >= 0)
        snprintf(uv, sizeof uv, "%d%%", u);
    else
        snprintf(uv, sizeof uv, "--");
    if (m >= 0)
        snprintf(mv, sizeof mv, "%d", m);
    else
        snprintf(mv, sizeof mv, "--");
    ui_putln(n, cx, y, 5, id, pal->muted, false);
    if (show_temp) {
        int tc = ut_cells(tv);
        ui_putln(n, cx + 7 - tc, y, tc, tv,
                 tmc > 0 ? pt_zone_color(ZN_TEMP, tmc / 1000.0, pal) : pal->muted,
                 tmc > 0);
        int uc = ut_cells(uv);
        ui_putln(n, cx + 11 - uc, y, uc, uv,
                 u >= 0 ? pt_zone_color(ZN_UTIL, u, pal) : pal->muted, u >= 0);
        int mc = ut_cells(mv);
        ui_putln(n, cx + 16 - mc, y, mc, mv, pal->text, false);
    } else {
        int uc = ut_cells(uv);
        ui_putln(n, cx + 9 - uc, y, uc, uv,
                 u >= 0 ? pt_zone_color(ZN_UTIL, u, pal) : pal->muted, u >= 0);
        int mc = ut_cells(mv);
        ui_putln(n, cx + 15 - mc, y, mc, mv, pal->text, false);
    }
}

/* Per-group live core grid (CPU detail): physical cores grouped under
 * their (core_kind, L3) domain (CCD1/CCD2, P-CORES/E-CORES/LP-E, ZEN/ZEN-C),
 * with live util % + bar + live clock + scaling_max cap per core. */
static int core_grp_table(struct ncplane *n, int x, int y, int w, int rows)
{
    const hw_state_t *hw = g_ui.hw;
    if (hw->core_n <= 0 || rows < 3 || w < 30)
        return 0;
    const palette_t *pal = ui_palette(g_prefs.theme);

    int ngrp = hw->grp_n > 0 ? hw->grp_n : 1;
    if (ngrp > HW_GRP_MAX)
        ngrp = HW_GRP_MAX;
    int grp_cnt[HW_GRP_MAX] = {0}, grp_off[HW_GRP_MAX] = {0}, grp_pos[HW_GRP_MAX] = {0};
    int order[HW_CPU_MAX] = {0};
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        int g = hw->core_grp[i];
        if (g < 0 || g >= ngrp)
            g = 0;
        grp_cnt[g]++;
    }
    int tot = 0;
    for (int g = 0; g < ngrp; g++) {
        grp_off[g] = tot;
        grp_pos[g] = tot;
        tot += grp_cnt[g];
    }
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        int g = hw->core_grp[i];
        if (g < 0 || g >= ngrp)
            g = 0;
        order[grp_pos[g]++] = i;
    }

    /* 2-group side-by-side (Dual-CCD, P+E, Zen+Zen-c) */
    if (ngrp == 2 && w >= 72) {
        int gap = w >= 100 ? 4 : 3;
        int col_w = (w - gap) / 2;
        int lx = x, rx = x + col_w + gap;
        int rw = w - col_w - gap;
        int max_c = grp_cnt[0] > grp_cnt[1] ? grp_cnt[0] : grp_cnt[1];

        if (rows >= 2 + max_c) {
            core_cols_t cl_l, cl_r;
            core_rich_layout(&cl_l, lx, col_w, hw->has_core_temp,
                             hw->has_core_pwr, hw->has_core_volt);
            core_rich_layout(&cl_r, rx, rw, hw->has_core_temp,
                             hw->has_core_pwr, hw->has_core_volt);
            dt_grp_hdr(n, lx, y, col_w, 0, hw);
            dt_grp_hdr(n, rx, y, rw, 1, hw);
            draw_core_rich_hdr(n, y + 1, &cl_l, pal);
            draw_core_rich_hdr(n, y + 1, &cl_r, pal);
            for (int r = 0; r < max_c; r++) {
                if (r < grp_cnt[0])
                    draw_core_rich_row(n, y + 2 + r, &cl_l, hw,
                                       order[grp_off[0] + r], pal);
                if (r < grp_cnt[1])
                    draw_core_rich_row(n, y + 2 + r, &cl_r, hw,
                                       order[grp_off[1] + r], pal);
            }
            return 2 + max_c;
        }
        /* short terminal: 2 compact sub-columns inside each half */
        int half_rows = (max_c + 1) / 2;
        if (rows >= 2 + half_rows && col_w >= 32) {
            int sub_l = col_w / 2, sub_r = rw / 2;
            bool ct_l = hw->has_core_temp && sub_l >= 17;
            bool ct_r = hw->has_core_temp && sub_r >= 17;
            dt_grp_hdr(n, lx, y, col_w, 0, hw);
            dt_grp_hdr(n, rx, y, rw, 1, hw);
            for (int s = 0; s < 2; s++) {
                draw_core_compact_hdr(n, lx + s * sub_l, y + 1, ct_l, pal);
                draw_core_compact_hdr(n, rx + s * sub_r, y + 1, ct_r, pal);
            }
            for (int r = 0; r < half_rows; r++) {
                for (int s = 0; s < 2; s++) {
                    int idx = r * 2 + s;
                    if (idx < grp_cnt[0])
                        draw_core_compact_cell(n, lx + s * sub_l, y + 2 + r,
                                               hw, order[grp_off[0] + idx],
                                               ct_l, pal);
                    if (idx < grp_cnt[1])
                        draw_core_compact_cell(n, rx + s * sub_r, y + 2 + r,
                                               hw, order[grp_off[1] + idx],
                                               ct_r, pal);
                }
            }
            return 2 + half_rows;
        }
    }

    /* 3-group (Core Ultra P-CORES / E-CORES / LP-E): P-CORES left, E-CORES + LP-E right */
    if (ngrp == 3 && w >= 72) {
        int gap = w >= 100 ? 4 : 3;
        int col_w = (w - gap) / 2;
        int lx = x, rx = x + col_w + gap;
        int rw = w - col_w - gap;
        int left_h = 2 + grp_cnt[0];
        int right_h = 2 + grp_cnt[1] + 2 + grp_cnt[2];
        int need_h = left_h > right_h ? left_h : right_h;
        if (rows >= need_h) {
            core_cols_t cl_l, cl_r;
            core_rich_layout(&cl_l, lx, col_w, hw->has_core_temp,
                             hw->has_core_pwr, hw->has_core_volt);
            core_rich_layout(&cl_r, rx, rw, hw->has_core_temp,
                             hw->has_core_pwr, hw->has_core_volt);
            dt_grp_hdr(n, lx, y, col_w, 0, hw);
            draw_core_rich_hdr(n, y + 1, &cl_l, pal);
            for (int r = 0; r < grp_cnt[0]; r++)
                draw_core_rich_row(n, y + 2 + r, &cl_l, hw,
                                   order[grp_off[0] + r], pal);
            dt_grp_hdr(n, rx, y, rw, 1, hw);
            draw_core_rich_hdr(n, y + 1, &cl_r, pal);
            for (int r = 0; r < grp_cnt[1]; r++)
                draw_core_rich_row(n, y + 2 + r, &cl_r, hw,
                                   order[grp_off[1] + r], pal);
            int y2 = y + 2 + grp_cnt[1];
            dt_grp_hdr(n, rx, y2, rw, 2, hw);
            draw_core_rich_hdr(n, y2 + 1, &cl_r, pal);
            for (int r = 0; r < grp_cnt[2]; r++)
                draw_core_rich_row(n, y2 + 2 + r, &cl_r, hw,
                                   order[grp_off[2] + r], pal);
            return need_h;
        }
    }

    /* Single-group (e.g. 8-core single-CCD: 8 cores in 2 rich columns when wide) */
    if (ngrp == 1) {
        dt_grp_hdr(n, x, y, w, 0, hw);
        int used = 1;
        if (grp_cnt[0] >= 6 && w >= 72 && rows >= 2 + (grp_cnt[0] + 1) / 2) {
            int gap = w >= 100 ? 4 : 3;
            int col_w = (w - gap) / 2;
            int half = (grp_cnt[0] + 1) / 2;
            core_cols_t cl_l, cl_r;
            core_rich_layout(&cl_l, x, col_w, hw->has_core_temp,
                             hw->has_core_pwr, hw->has_core_volt);
            core_rich_layout(&cl_r, x + col_w + gap, w - col_w - gap,
                             hw->has_core_temp, hw->has_core_pwr,
                             hw->has_core_volt);
            draw_core_rich_hdr(n, y + used, &cl_l, pal);
            draw_core_rich_hdr(n, y + used, &cl_r, pal);
            used++;
            for (int r = 0; r < half && used < rows; r++, used++) {
                draw_core_rich_row(n, y + used, &cl_l, hw,
                                   order[grp_off[0] + r], pal);
                if (half + r < grp_cnt[0])
                    draw_core_rich_row(n, y + used, &cl_r, hw,
                                       order[grp_off[0] + half + r], pal);
            }
            return used;
        }
        if (w >= 36 && rows >= 2 + grp_cnt[0]) {
            core_cols_t cl;
            core_rich_layout(&cl, x, w > 68 ? 68 : w, hw->has_core_temp,
                             hw->has_core_pwr, hw->has_core_volt);
            draw_core_rich_hdr(n, y + used, &cl, pal);
            used++;
            for (int r = 0; r < grp_cnt[0] && used < rows; r++, used++)
                draw_core_rich_row(n, y + used, &cl, hw,
                                   order[grp_off[0] + r], pal);
            return used;
        }
    }

    /* Stacked compact fallback (narrow terminals or >3 groups) */
    int used = 0;
    int cell_min = hw->has_core_temp ? 17 : 16;
    int cols = w >= cell_min * 4 ? 4 : (w >= cell_min * 2 ? 2 : 1);
    int stride = w / cols;
    bool ctemp = hw->has_core_temp && stride >= 17;
    for (int g = 0; g < ngrp && rows - used >= 3; g++) {
        if (grp_cnt[g] <= 0)
            continue;
        dt_grp_hdr(n, x, y + used, w, g, hw);
        used++;
        for (int c = 0; c < cols; c++) {
            int cx = x + c * stride;
            if (cx + (ctemp ? 16 : 15) >= x + w)
                break;
            draw_core_compact_hdr(n, cx, y + used, ctemp, pal);
        }
        used++;
        for (int i = 0; i < grp_cnt[g] && used < rows; i += cols, used++) {
            for (int c = 0; c < cols && i + c < grp_cnt[g]; c++) {
                int cx = x + c * stride;
                if (cx + (ctemp ? 16 : 15) >= x + w)
                    break;
                draw_core_compact_cell(n, cx, y + used, hw,
                                       order[grp_off[g] + i + c], ctemp, pal);
            }
        }
    }
    return used;
}

void pt_detail_cpu(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

    /* Thermal rows: always Package/Tctl; Tccd1/Tccd2 shown only on k10temp
     * when the sensor exists or the CPU has >= 2 standard CCDs. */
    const chartdef_t *therm[3];
    int nt = 0;
    therm[nt++] = &CD_CPU_THERM[0];
    bool is_k10 = (hw->cpu_temp_src == HW_TEMP_K10TEMP);
    bool std_multi_ccd = is_k10 && hw->grp_n >= 2 && hw->grp_kind[0] == HW_CORE_STD;
    if (is_k10 && (hw->cpu_temp_ccd1 >= 0 || hw->cpu_temp_ccd1_mc > 0 ||
                   telem_count(TS_CPU_CCD1) > 0 || std_multi_ccd))
        therm[nt++] = &CD_CPU_THERM[1];
    if (is_k10 && (hw->cpu_temp_ccd2 >= 0 || hw->cpu_temp_ccd2_mc > 0 ||
                   telem_count(TS_CPU_CCD2) > 0 || std_multi_ccd))
        therm[nt++] = &CD_CPU_THERM[2];

    bool has_smu_vdd = (hw->cpu_cores_mw >= 0 || telem_count(TS_CPU_PWR_MW) > 0);
    bool has_smu_cores = (hw->cpu_core_sum_mw >= 0 ||
                          telem_count(TS_CPU_CORES_MW) > 0);
    bool has_smu_iod = (hw->cpu_iod_mw >= 0 || hw->cpu_soc_mw >= 0 ||
                        telem_count(TS_CPU_IOD_MW) > 0);
    bool has_smu_pwr = (has_smu_vdd || has_smu_cores || has_smu_iod);
    bool has_smu_volt = (hw->cpu_vdd_mv > 0 || telem_count(TS_CPU_VOLT_MV) > 0);
    /* Build the Power block (top-down: whole APU -> direct CPU rail -> pure
     * core sum -> total I/O die -> Vcore). On shorter terminals drop secondary
     * rows in priority order so the per-CCD core table always fits cleanly. */
    const chartdef_t *pwr[6];
    int npwr = 0;
    bool shown_apu_ppt = false;
    for (int i = 0; i < CD_COUNT(CD_CPU_PWR); i++) {
        int sidx = CD_CPU_PWR[i].sidx;
        if (sidx == TS_IGPU_MW) {
            if (has_smu_vdd && avail < 26)
                continue;
            shown_apu_ppt = true;
        } else if (sidx == TS_CPU_PWR_MW) {
            if (!has_smu_vdd)
                continue;
        } else if (sidx == TS_CPU_CORES_MW) {
            if (!has_smu_cores || avail < 28)
                continue;
        } else if (sidx == TS_CPU_IOD_MW) {
            if (!has_smu_iod || avail < 30)
                continue;
        } else if (sidx == TS_CPU_VOLT_MV) {
            if (!has_smu_volt || avail < 22)
                continue;
        }
        pwr[npwr++] = &CD_CPU_PWR[i];
    }

    const chartdef_t *perf[6];
    int np = 0;
    for (int i = 0; i < CD_COUNT(CD_CPU_PERF); i++)
        perf[np++] = &CD_CPU_PERF[i];

    bool show_stats = (avail >= 20);
    bool show_hw = (avail >= 23);
    bool show_seps = (avail >= 25);
    bool spaced = (avail >= 40);

    int y = r->y + 1;
    int used = 0;

    static const char *const hn[4] = { "NOW", "MIN", "AVG", "MAX" };
    ui_putln(n, x, y, 12, "METRIC", pal->muted, false);
    for (int i = 0; i < 4; i++)
        ui_putln(n, ce[i] - (int)strlen(hn[i]), y, 8, hn[i],
                 pal->muted, false);
    y++;
    used++;

    if (show_stats && used < avail) {
        char mode[128];
        if (g_ui.telem_since)
            snprintf(mode, sizeof mode,
                     " stats: since reset — 's' back to the 60 s window");
        else
            snprintf(mode, sizeof mode,
                     " stats: 60 s window — 's' switches to since reset");
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Thermals (Tctl/Package + optional Tccd1/Tccd2) */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "thermals");
        y++;
        used++;
    }
    for (int i = 0; i < nt && used < avail; i++, y++, used++) {
        const char *tlab = (i == 0 && hw->cpu_temp_src == HW_TEMP_CORETEMP)
                               ? "Package" : therm[i]->label;
        pt_stat_row(n, x, y, therm[i], therm[i]->sidx, tlab, ce);
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Power & Voltage */
    if (npwr > 0) {
        if (show_seps && used < avail) {
            pt_dt_sep(n, x, y, w, "power");
            y++;
            used++;
        }
        for (int i = 0; i < npwr && used < avail; i++, y++, used++) {
            const char *plab = pwr[i]->label;
            if (hw->cpu_vendor == HW_CPU_INTEL) {
                if (pwr[i]->sidx == TS_IGPU_MW)
                    plab = "PKG PWR";
                else if (pwr[i]->sidx == TS_CPU_PWR_MW)
                    plab = "CORE PWR";
                else if (pwr[i]->sidx == TS_CPU_IOD_MW)
                    plab = "UNCORE";
            }
            pt_stat_row(n, x, y, pwr[i], pwr[i]->sidx, plab, ce);
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Performance */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "performance");
        y++;
        used++;
    }
    for (int i = 0; i < np && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, perf[i], perf[i]->sidx, perf[i]->label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 4. Hardware & Limits (trimmed so full per-group core table always fits) */
    int want_cores = hw->core_n > 0 ? (hw->grp_n >= 2 ? 10 : 6) : 0;
    int hw_budget = avail - used - want_cores;
    if (show_hw && hw_budget >= 2 && used < avail) {
        char topo[32], grp_desc[40] = "", fc[16], fg[16], l0[224], l1[320], l2[192];
        if (hw->core_n > 0 && hw->cpu_n > hw->core_n)
            snprintf(topo, sizeof topo, "%dc/%dt", hw->core_n, hw->cpu_n);
        else if (hw->core_n > 0)
            snprintf(topo, sizeof topo, "%dc", hw->core_n);
        else
            snprintf(topo, sizeof topo, "%dt", hw->cpu_n);

        bool hybrid = (hw->grp_n > 0 && hw->grp_kind[0] != HW_CORE_STD);
        if (hybrid) {
            size_t off = 0;
            for (int g = 0; g < hw->grp_n && g < HW_GRP_MAX; g++) {
                int cnt = 0;
                for (int k = 0; k < hw->core_n; k++)
                    if (hw->core_grp[k] == g)
                        cnt++;
                const char *ks = hw->grp_kind[g] == HW_CORE_P    ? "P"
                               : hw->grp_kind[g] == HW_CORE_E    ? "E"
                               : hw->grp_kind[g] == HW_CORE_LPE  ? "L"
                               : hw->grp_kind[g] == HW_CORE_ZEN  ? "Z"
                               : hw->grp_kind[g] == HW_CORE_ZENC ? "Zc" : "";
                int nw = snprintf(grp_desc + off, sizeof grp_desc - off,
                                  "%s%d%s", g ? "+" : "", cnt, ks);
                if (nw > 0 && off + (size_t)nw < sizeof grp_desc)
                    off += (size_t)nw;
            }
        } else if (hw->grp_n > 1 || hw->cpu_temp_ccd1 >= 0 ||
                   hw->cpu_temp_ccd1_mc > 0) {
            snprintf(grp_desc, sizeof grp_desc, "%d CCD", hw->grp_n);
        }

        if (grp_desc[0])
            snprintf(l0, sizeof l0, " %.64s · %s · %s · EPP %s · boost %s",
                     hw->cpu[0] ? hw->cpu : "CPU", topo, grp_desc,
                     hw_epp_name(hw->epp), hw->cpu_boost ? "on" : "off");
        else
            snprintf(l0, sizeof l0, " %.64s · %s · EPP %s · boost %s",
                     hw->cpu[0] ? hw->cpu : "CPU", topo,
                     hw_epp_name(hw->epp), hw->cpu_boost ? "on" : "off");

        pt_fmt_int(fc, sizeof fc, "", hw->rpm_cpu);
        pt_fmt_int(fg, sizeof fg, "", hw->rpm_gpu);
        char plbuf[64];
        if (hw->pl1 > 0 || hw->pl2 > 0 || (hw->pl_n != 2 && hw->pl3 > 0)) {
            char ps[16], pp[16], pf[16];
            pt_fmt_pos(ps, sizeof ps, "", hw->pl1);
            pt_fmt_pos(pp, sizeof pp, "", hw->pl2);
            if (hw->pl_n == 2) {
                snprintf(plbuf, sizeof plbuf, "PL %s/%s W", ps, pp);
            } else {
                pt_fmt_pos(pf, sizeof pf, "", hw->pl3);
                snprintf(plbuf, sizeof plbuf, "PL %s/%s/%s W", ps, pp, pf);
            }
        } else if (hw->pl_set_valid && hw->pl_set_off) {
            snprintf(plbuf, sizeof plbuf, "PL off (set)");
        } else if (hw->pl_set_valid) {
            if (hw->pl_n == 2)
                snprintf(plbuf, sizeof plbuf, "PL %d/%d W (set)",
                         hw->pl_set_1, hw->pl_set_2);
            else
                snprintf(plbuf, sizeof plbuf, "PL %d/%d/%d W (set)",
                         hw->pl_set_1, hw->pl_set_2, hw->pl_set_3);
        } else {
            snprintf(plbuf, sizeof plbuf, "PL --");
        }
        char ld[64];
        if (hw->load1 >= 0 && hw->load5 >= 0 && hw->load15 >= 0)
            snprintf(ld, sizeof ld, "load %.2f/%.2f/%.2f",
                     hw->load1, hw->load5, hw->load15);
        else if (hw->load1 >= 0)
            snprintf(ld, sizeof ld, "load %.2f", hw->load1);
        else
            snprintf(ld, sizeof ld, "load --");
        char tlim[40] = "";
        if (hw->cpu_temp_lim > 0)
            snprintf(tlim, sizeof tlim, " · lim %d°C", hw->cpu_temp_lim);
        else if (hw->cpu_temp_set_valid && hw->cpu_temp_set_c > 0)
            snprintf(tlim, sizeof tlim, " · lim %d°C (set)", hw->cpu_temp_set_c);
        else if (hw->cpu_tjmax_c > 0)
            snprintf(tlim, sizeof tlim, " · TjMax %d°C", hw->cpu_tjmax_c);
        char socv[64] = "";
        if (hw->cpu_soc_mw >= 0 && hw->cpu_soc_mv > 0 && hw->cpu_misc_mw >= 0)
            snprintf(socv, sizeof socv, " · SoC %.1fW/%.3fV · Misc %.1fW",
                     hw->cpu_soc_mw / 1000.0, hw->cpu_soc_mv / 1000.0,
                     hw->cpu_misc_mw / 1000.0);
        else if (hw->cpu_soc_mw >= 0 && hw->cpu_soc_mv > 0)
            snprintf(socv, sizeof socv, " · SoC %.1fW/%.3fV",
                     hw->cpu_soc_mw / 1000.0, hw->cpu_soc_mv / 1000.0);
        else if (hw->cpu_soc_mv > 0)
            snprintf(socv, sizeof socv, " · SoC %.3fV", hw->cpu_soc_mv / 1000.0);
        if (!shown_apu_ppt && hw->cpu_pkg_mw >= 0)
            snprintf(l1, sizeof l1, " %s%s · pkg %.1fW%s · fans %s/%s · %s",
                     plbuf, tlim, hw->cpu_pkg_mw / 1000.0, socv, fc, fg, ld);
        else
            snprintf(l1, sizeof l1, " %s%s%s · fans %s/%s · %s",
                     plbuf, tlim, socv, fc, fg, ld);

        int clo = 0, chi = 0, at_max = 0, seen = 0;
        for (int i = 0; i < hw->cpu_n; i++) {
            int id = hw->cpu_ids[i];
            int mhz = hw->cpu_mhz_core[id];
            if (mhz <= 0)
                continue;
            seen++;
            if (clo == 0 || mhz < clo)
                clo = mhz;
            if (mhz > chi)
                chi = mhz;
            int cmax = hw_cpu_max_mhz_for(hw, id);
            if (cmax > 0 && mhz + 2 >= cmax)
                at_max++;
        }
        if (seen == 0)
            snprintf(l2, sizeof l2, " per-core ceilings: --");
        else if (clo == chi && (hw->cpu_mhz_max <= 0 || clo == hw->cpu_mhz_max))
            snprintf(l2, sizeof l2, " per-core ceilings: all %d threads @ %d MHz",
                     seen, clo);
        else if (clo == chi)
            snprintf(l2, sizeof l2,
                     " per-core ceilings: all %d threads @ %d MHz (hw max %d)",
                     seen, clo, hw->cpu_mhz_max);
        else if (at_max == seen && hw->cpu_mhz_max > 0)
            snprintf(l2, sizeof l2,
                     " per-core ceilings: %d-%d MHz · all %d @ hw max",
                     clo, chi, seen);
        else if (hw->cpu_mhz_max > 0)
            snprintf(l2, sizeof l2,
                     " per-core ceilings: %d-%d MHz · %d/%d @ hw max",
                     clo, chi, at_max, seen);
        else
            snprintf(l2, sizeof l2, " per-core ceilings: %d-%d MHz", clo, chi);

        int left_hw = hw_budget;
        if (show_seps && left_hw >= 3 && used < avail) {
            pt_dt_sep(n, x, y, w, "hardware");
            y++;
            used++;
            left_hw--;
        }
        const char *hlines[3] = { l0, l1, l2 };
        int nh = left_hw >= 3 ? 3 : left_hw;
        if (nh > 3)
            nh = 3;
        for (int i = 0; i < nh && used < avail; i++, y++, used++)
            pt_info_line(n, x, y, w, hlines[i]);
        if (spaced && avail - used > want_cores && used < avail) {
            y++;
            used++;
        }
    }

    /* 4. Per-group live core table */
    if (hw->core_n > 0 && avail - used >= 3) {
        int u = core_grp_table(n, x, y, w, avail - used);
        y += u;
        used += u;
    }

    /* 5. Concise sensor notes (only when vertical room remains) */
    int rem = avail - used;
    if (rem >= 2) {
        if (spaced && rem >= 4) {
            y++;
            used++;
            rem--;
        }
        if (rem >= 3) {
            pt_dt_sep(n, x, y, w, "notes");
            y++;
            used++;
            rem--;
        }
        if (rem >= 1) {
            char n0[144];
            if (hw->cpu_temp_src == HW_TEMP_CORETEMP) {
                if (hw->cpu_tjmax_c > 0)
                    snprintf(n0, sizeof n0,
                             " Package & per-core TEMP = coretemp (TjMax %d °C) · CAP = scaling_max",
                             hw->cpu_tjmax_c);
                else
                    snprintf(n0, sizeof n0,
                             " Package & per-core TEMP = coretemp · CAP = scaling_max");
            } else if (hw->has_core_temp && hw->has_core_pwr) {
                snprintf(n0, sizeof n0,
                         " Tctl/Tccd = k10temp · per-core TEMP/PWR/VOLT + rails = ryzen_smu (0x%06x)",
                         hw->ryzen_smu_pm_ver);
            } else if (hw->has_core_temp) {
                snprintf(n0, sizeof n0,
                         " Tctl/Tccd = k10temp · per-core TEMP = ryzen_smu pm_table (0x%06x)",
                         hw->ryzen_smu_pm_ver);
            } else {
                snprintf(n0, sizeof n0,
                         " Tctl = package · Tccd1/2 = per-CCD die (k10temp; load ryzen_smu for core temp/W)");
            }
            ui_putln(n, x, y, w, n0, pal->muted, false);
            y++;
            rem--;
        }
        if (rem >= 1) {
            const char *n1;
            if (hw->cpu_vendor == HW_CPU_INTEL) {
                if (hw->cache.rapl_energy_denied[0])
                    n1 = " PKG PWR = intel-rapl energy_uj (0400 root-only, CVE-2020-8694; see SECURITY.md)";
                else if (hw->paths.rapl_msr[0])
                    n1 = " PKG PWR / CORE / UNCORE = intel-rapl energy_uj · PSI = 10 s CPU stall %";
                else
                    n1 = " PKG PWR = unavailable (intel-rapl absent) · PSI = 10 s CPU stall %";
            } else if (has_smu_pwr)
                n1 = hw->cpu_pkg_mw >= 0
                         ? " APU PPT = SMU pkg · CPU POWER = VDDCR_VDD · CPU CORES = Σ cores · IOD/SOC = SOC+MISC+VDDIO"
                         : " APU PPT = amdgpu pkg · CPU POWER = VDDCR_VDD · CPU CORES = Σ cores · IOD/SOC = SOC+MISC+VDDIO";
            else
                n1 = " APU PPT = CPU+iGPU package · PSI = 10 s CPU stall % · CAP = scaling_max";
            ui_putln(n, x, y, w, n1, pal->muted, false);
        }
    }
}

