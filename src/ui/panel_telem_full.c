#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_telem_internal.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* Fullscreen TELEMETRY ('t'): read-only rolling view over the telem
 * rings. Sections are a REGISTRY — adding, removing or moving one is
 * an edit to SECTIONS[] below; nothing else in the tree changes. The
 * screen never writes hardware; sampling happens in telem_poll(),
 * which ui.c calls after every fast refresh.
 *
 * Expanded detail pages live in sibling units:
 *   panel_telem_cpu.c  — CPU thermals, power, perf & per-CCD/hybrid core table
 *   panel_telem_gpu.c  — NVIDIA dGPU & AMD/Intel iGPU detail pages
 *   panel_telem_sys.c  — RAM, Storage, Net, Thermal hub & Power detail pages */

typedef void (*telem_sec_fn)(struct ncplane *n, const rect_t *r);

typedef struct {
    const char *title;
    telem_sec_fn draw;    /* grid box */
    telem_sec_fn detail;  /* full page inside the overlay */
} telem_section_t;

#define TELEM_SEC_N ((int)(sizeof SECTIONS / sizeof SECTIONS[0]))

/* mouse-target id of the footer reset button (section boxes use 0..7) */
#define TELEM_TGT_RESET 0x100

/* ---- small format helpers ------------------------------------------- */

void pt_fmt_int(char *out, size_t n, const char *unit, int v)
{
    if (v < 0)
        snprintf(out, n, "--");
    else
        snprintf(out, n, "%d%s", v, unit);
}

void pt_fmt_pos(char *out, size_t n, const char *unit, int v)
{
    if (v <= 0)
        snprintf(out, n, "--");
    else
        snprintf(out, n, "%d%s", v, unit);
}

static void fmt_bs(char *out, size_t n, double bs)
{
    if (bs < 0) {
        snprintf(out, n, "--");
    } else if (bs >= 1024.0 * 1024.0) {
        snprintf(out, n, "%.1f MB/s", bs / (1024.0 * 1024.0));
    } else if (bs >= 1024.0) {
        snprintf(out, n, "%.0f kB/s", bs / 1024.0);
    } else {
        snprintf(out, n, "%.0f B/s", bs);
    }
}

/* plain text, not muted: stats/info lines carry real numbers and the
 * muted grey was unreadable on dark themes (user report) */
void pt_info_line(struct ncplane *n, int x, int y, int w, const char *s)
{
    ui_putln(n, x, y, w, s, ui_palette(g_prefs.theme)->text, false);
}

/* filled/empty block bar (█/░), cell-safe */
void pt_bar(char *out, size_t n, int used, int total, int cells)
{
    double f = total > 0 ? (double)used / (double)total : 0;
    int fill = (int)(f * cells + 0.5);
    if (fill > cells)
        fill = cells;
    size_t w = 0;
    for (int i = 0; i < cells && w + 4 <= n - 1; i++) {
        out[w++] = (char)0xE2;
        out[w++] = (char)0x96;
        out[w++] = (char)(i < fill ? 0x88 : 0x91);
    }
    out[w] = '\0';
}

/* ---- detail-page charts ------------------------------------------------ */

static void fmt_val(char *out, size_t n, unit_t u, double v)
{
    if (v < 0) {
        snprintf(out, n, "--");
    } else {
        switch (u) {
        case U_TEMP: snprintf(out, n, "%.1f °C", v); break;
        case U_MHZ:  snprintf(out, n, "%.0f MHz", v); break;
        case U_W:    snprintf(out, n, "%.2f W", v / 1000.0); break;
        case U_VOLT: snprintf(out, n, "%.3f V", v / 1000.0); break;
        case U_PCT:  snprintf(out, n, "%.0f %%", v); break;
        case U_LOAD: snprintf(out, n, "%.2f", v); break;
        case U_MBPS: fmt_bs(out, n, v); break;
        case U_MB:   snprintf(out, n, "%.0f MB", v); break;
        case U_RPM:  snprintf(out, n, "%.0f rpm", v); break;
        /* pressure sits below 1 % most of the time — the decimals
         * ARE the signal */
        case U_PSI:  snprintf(out, n, "%.2f %%", v); break;
        }
    }
}

/* glances-style threshold zones (OK → CAREFUL → WARNING → CRITICAL):
 * the value takes the zone colour, so the screen shouts when something
 * is wrong. Fixed palette-independent warning colours. */

uint32_t pt_zone_color(int zn, double v, const palette_t *pal)
{
    switch (zn) {
    case ZN_TEMP: /* °C: 70/85/95 steps */
        return v >= 95 ? 0xe14b4bu : v >= 85 ? 0xd9704au
               : v >= 70 ? 0xd8b04cu : pal->accent;
    case ZN_UTIL: /* %: 70/90/98 */
        return v >= 98 ? 0xe14b4bu : v >= 90 ? 0xd9704au
               : v >= 70 ? 0xd8b04cu : pal->accent;
    case ZN_CHARGE: /* inverted: low battery is the alarm */
        return v < 20 ? 0xe14b4bu : v < 40 ? 0xd8b04cu : pal->accent;
    case ZN_VOLT: /* mV: sustained high VID >= 1.35 V amber, >= 1.45 V red */
        return v >= 1450 ? 0xe14b4bu : v >= 1350 ? 0xd8b04cu : pal->accent;
    default:
        return pal->accent;
    }
}

/* the series each section charts — one list per section, shared by
 * its grid box and its detail page so the two never drift apart.
 * Every entry fully initialised (-Wextra): ZN_NONE, 0, NULL. */
static const chartdef_t CD_CPU[] = {
    { "temp", U_TEMP, TS_CPU_TEMP,
      "Tctl — CPU die temperature (hottest sensor)", ZN_TEMP, -1, NULL },
    { "clock", U_MHZ, TS_CPU_MHZ,
      "thread-0 live frequency (sampled cpu)", ZN_NONE, -1, NULL },
    /* mirrored from the iGPU section: the same ring, no second
     * storage — watching a CPU test wants the package power beside */
    { "APU PPT", U_W, TS_IGPU_MW,
     "whole-APU package power: CPU + iGPU", ZN_NONE, -1, NULL },
    /* mean beside the max: overall fill vs the hottest core; unknown
     * cores are skipped, so the priming poll reads -- not 0 */
    { "avg", U_PCT, TS_CPU_AVG_UTIL,
     "mean core utilisation (physical cores, SMT merged)", ZN_UTIL, -1, NULL },
    /* the per-core table below is a NOW snapshot with no stats by
     * design (16 cores x min/avg/max x 2 modes would bury the page);
     * the time dimension of "how busy do the cores get" lives here,
     * in one ordinary series with the usual window/since stats */
    { "busiest", U_PCT, TS_BUSIEST_UTIL,
     "highest single-core utilisation (busiest thread)", ZN_UTIL, -1, NULL },
    { "load", U_LOAD, TS_CPU_LOAD,
      "1-min load average (runnable tasks)", ZN_NONE, -1, NULL },
    /* PSI: the stall signal utilisation cannot show — a runqueue full
     * of IO-waiters reads 0% busy. No invented alarm thresholds: the
     * number itself is the signal, colour would cry wolf at 1 % */
    { "psi", U_PSI, TS_PSI_CPU,
     "% of the last 10 s some task stalled on CPU (psi some)",
     ZN_NONE, -1, NULL },
};
static const chartdef_t CD_GPU[] = {
    { "temp", U_TEMP, TS_GPU_TEMP, "dGPU temperature", ZN_TEMP, -1, NULL },
    { "power", U_W, TS_GPU_MW, "dGPU board power draw", ZN_NONE, -1, NULL },
    { "clock", U_MHZ, TS_GPU_MHZ, "graphics clock (current)",
      ZN_NONE, -1, NULL },
    { "util", U_PCT, TS_GPU_UTIL, "GPU utilisation (sm activity)",
      ZN_UTIL, -1, NULL },
};
static const chartdef_t CD_IGPU[] = {
    { "temp", U_TEMP, TS_IGPU_TEMP, "iGPU edge temperature",
      ZN_TEMP, -1, NULL },
    /* Whole-APU package power (CPU cores + iGPU + SoC/fabric), not an
     * iGPU-only rail. Prefers ryzen_smu SOCKET_POWER (32-bit float W)
     * when loaded so Raphael/Dragon Range does not hit amdgpu
     * power1_input's uint16_t mW wraparound at 65.535 W. */
    { "APU PPT", U_W, TS_IGPU_MW,
     "whole-APU package power: CPU + iGPU", ZN_NONE, -1, NULL },
    { "clock", U_MHZ, TS_IGPU_MHZ, "iGPU graphics clock",
      ZN_NONE, -1, NULL },
    /* gfx ACTIVITY, not watts — the u32@28 confusion lesson of
     * 2026-10-29 stays spelled out where the value is shown */
    { "util", U_PCT, TS_IGPU_UTIL,
     "iGPU activity (gpu_busy_percent) — utilisation, NOT power",
     ZN_UTIL, -1, NULL },
};
static const chartdef_t CD_RAM[] = {
    { "used", U_MB, TS_MEM_USED,
     "memory in use (total minus available)", ZN_NONE, -1, NULL },
    /* hottest module: the detail page lists both, a series needs one
     * number — the hot side is the one worth watching */
    { "temp", U_TEMP, TS_RAM_TEMP,
     "hottest RAM module temperature (spd5118)", ZN_TEMP, -1, NULL },
    { "psi", U_PSI, TS_PSI_MEM,
     "% of the last 10 s some task stalled on memory (psi some)",
     ZN_NONE, -1, NULL },
};
static const chartdef_t CD_DISK[] = {
    { "read", U_MBPS, TS_DISK_RD, "NVMe read/write throughput (whole disks)",
      ZN_NONE, TS_DISK_WR, "write" },
    { "temp", U_TEMP, TS_NVME_TEMP,
     "hottest NVMe sensor across drives (composite + sensors 1/2)",
     ZN_TEMP, -1, NULL },
    { "psi", U_PSI, TS_PSI_IO,
     "% of the last 10 s some task stalled on IO (psi some)",
     ZN_NONE, -1, NULL },
};
static const chartdef_t CD_NET[] = {
    { "rx", U_MBPS, TS_NET_RX, "network rx/tx throughput (counted ifaces)",
      ZN_NONE, TS_NET_TX, "tx" },
    { "signal", U_PCT, TS_WIFI_LINK,
      "wifi link quality (percent of the driver's 0-70 scale)",
      ZN_CHARGE, -1, NULL },
};
static const chartdef_t CD_THERMAL[] = {
    { "cpu fan", U_RPM, TS_FAN_CPU, "CPU / GPU fan speeds (rpm)",
      ZN_NONE, TS_FAN_GPU, "gpu fan" },
    { "acpi tz", U_TEMP, TS_ACPI_TEMP, "platform ACPI thermal zone (acpitz)",
      ZN_TEMP, -1, NULL },
};
static const chartdef_t CD_THERMAL_3FAN[] = {
    { "cpu fan", U_RPM, TS_FAN_CPU, "CPU / GPU fan speeds (rpm)",
      ZN_NONE, TS_FAN_GPU, "gpu fan" },
    { "mid fan", U_RPM, TS_FAN_MID, "Middle / chassis fan speed (rpm)",
      ZN_NONE, -1, NULL },
    { "acpi tz", U_TEMP, TS_ACPI_TEMP, "platform ACPI thermal zone (acpitz)",
      ZN_TEMP, -1, NULL },
};
static const chartdef_t CD_POWER[] = {
    { "draw", U_W, TS_BAT_MW, "battery power flow (discharge watts)",
      ZN_NONE, -1, NULL },
    { "charge", U_PCT, TS_BAT_PCT, "battery charge level",
      ZN_CHARGE, -1, NULL },
    { "usb-c", U_W, TS_PD_MW,
      "USB-C PD input power (-- when unplugged)", ZN_NONE, -1, NULL },
};

/* unit-less number for the min/avg/max columns (the unit rides on
 * the "now" value); MBPS rows rescale per-row in stat_row */
static void fmt_num(char *out, size_t n, unit_t u, double v)
{
    if (v < 0) {
        snprintf(out, n, "--");
        return;
    }
    switch (u) {
    case U_TEMP: snprintf(out, n, "%.1f", v); break;
    case U_MHZ:  snprintf(out, n, "%.0f", v); break;
    /* watts, not the stored mW — "8.11" beside "8.11 W" reads, raw
     * milliwatts next to a watt value did not */
    case U_W:    snprintf(out, n, "%.2f", v / 1000.0); break;
    case U_VOLT: snprintf(out, n, "%.3f", v / 1000.0); break;
    case U_PCT:  snprintf(out, n, "%.0f", v); break;
    case U_LOAD: snprintf(out, n, "%.2f", v); break;
    case U_MBPS: snprintf(out, n, "%.0f", v / 1024.0); break; /* kB/s */
    case U_MB:   snprintf(out, n, "%.0f", v); break;
    case U_RPM:  snprintf(out, n, "%.0f", v); break;
    case U_PSI:  snprintf(out, n, "%.2f", v); break;
    }
}

/* column right-edges for the detail table: label zone left, then
 * now/min/avg/max spread evenly across the content width (the detail
 * page is nearly fullscreen — use it, a packed left table reads
 * "grid-sized"). Capped so ultrawide terminals do not detach the
 * columns from the label. */
void pt_dt_cols(int x, int w, int ce[4])
{
    int col = (w - 14) / 4;
    if (col > 40)
        col = 40;
    if (col < 12)
        col = 12;
    if (12 + 4 * col > w)
        col = (w - 12) / 4;
    if (col < 8)
        col = 8;
    for (int i = 0; i < 4; i++)
        ce[i] = x + 12 + (i + 1) * col;
}

/* one numeric row: upper-case label left, the unit-carrying "now"
 * BOLD in its zone colour, min/avg/max spread to the right */
void pt_stat_row(struct ncplane *n, int x, int y,
                     const chartdef_t *cd, int sidx, const char *lab,
                     const int ce[4])
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    double last = telem_last(sidx), mn = -1, mx = -1, av = -1;
    if (g_ui.telem_since)
        telem_since(sidx, &mn, &mx, &av);
    else {
        telem_minmax(sidx, &mn, &mx);
        av = telem_avg(sidx);
    }
    char now[40], a[24], b[24], c2[24], labn[16];
    fmt_val(now, sizeof now, cd->u, last);
    if (cd->u == U_MBPS && mx >= 1024.0 * 1024.0) { /* row scale MB/s */
        snprintf(a, sizeof a, "%.1f", mn / 1048576.0);
        snprintf(b, sizeof b, "%.1f", av / 1048576.0);
        snprintf(c2, sizeof c2, "%.1f", mx / 1048576.0);
    } else {
        fmt_num(a, sizeof a, cd->u, mn);
        fmt_num(b, sizeof b, cd->u, av);
        fmt_num(c2, sizeof c2, cd->u, mx);
    }
    int li = 0;
    for (const char *p = lab; p && *p && li < 10; p++)
        labn[li++] = (*p >= 'a' && *p <= 'z')
                         ? (char)(*p - 'a' + 'A') : *p; /* ASCII-only:
                         toupper() is locale-aware (tr_TR: i->İ) */
    labn[li] = '\0';
    ui_putln(n, x, y, 12, labn, pal->text, false);
    char *cols[4] = { now, a, b, c2 };
    for (int i = 0; i < 4; i++) {
        int vc = ut_cells(cols[i]);
        int cx = ce[i] - vc;
        if (cx < x + 12)
            cx = x + 12;
        ui_putln(n, cx, y, vc + 1, cols[i],
                 i == 0 ? pt_zone_color(cd->zone, last, pal) : pal->text,
                 i == 0);
    }
}

/* "── tag ────..." across the content width: groups blocks cleanly.
 * Draws the trailing rule with ui_hline so wide terminals (> 85 cols)
 * never hit ui_putln's 256-byte UTF-8 buffer cap. */
void pt_dt_sep(struct ncplane *n, int x, int y, int w, const char *tag)
{
    if (w < 4)
        return;
    const palette_t *pal = ui_palette(g_prefs.theme);
    char hdr[96];
    snprintf(hdr, sizeof hdr, "── %s ", tag);
    int hc = ut_cells(hdr);
    ui_putln(n, x, y, w, hdr, pal->muted, false);
    if (hc < w)
        ui_hline(n, x + hc, y, w - hc, pal->muted);
}

/* grid-box content: NUMBERS ONLY (user request) — label left, value
 * RIGHT-ALIGNED and BOLD in its zone colour, the window's min–max
 * range in muted beside it (now + spread at a glance), one row per
 * series (pairs get two), then the info line. */
static void grid_rows(struct ncplane *n, const rect_t *r,
                      const chartdef_t *cd, int ncd,
                      const char *const *info, int ninfo)
{
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1)
        return;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int y = r->y + 1;
    int used = 0;
    for (int i = 0; i < ncd; i++) {
        int halves = cd[i].sidx2 >= 0 ? 2 : 1;
        for (int h = 0; h < halves && used < avail; h++, used++, y++) {
            const char *lab = h ? cd[i].label2 : cd[i].label;
            int sidx = h ? cd[i].sidx2 : cd[i].sidx;
            if (sidx == TS_IGPU_MW && g_ui.hw &&
                g_ui.hw->cpu_vendor == HW_CPU_INTEL)
                lab = "PKG PWR";
            double last = telem_last(sidx);
            char cur[40], labn[24];
            fmt_val(cur, sizeof cur, cd[i].u, last);
            int vc = ut_cells(cur);
            snprintf(labn, sizeof labn, " %-9s", lab);
            ui_putln(n, x, y, 11, labn, pal->text, false);
            double mn, mx;
            telem_minmax(sidx, &mn, &mx);
            if (telem_count(sidx) > 1 && mx > mn) {
                char r0[20], r1[20], rng[44];
                fmt_num(r0, sizeof r0, cd[i].u, mn);
                fmt_num(r1, sizeof r1, cd[i].u, mx);
                snprintf(rng, sizeof rng, "%s-%s", r0, r1);
                int rc = ut_cells(rng);
                int rx = x + w - vc - 2 - rc;
                if (rx > x + 11)
                    ui_putln(n, rx, y, rc + 1, rng, pal->muted, false);
            }
            ui_putln(n, x + w - vc, y, vc + 1, cur,
                     pt_zone_color(cd[i].zone, last, pal), true);
        }
    }
    for (int i = 0; i < ninfo && i < avail - used; i++, y++)
        pt_info_line(n, x, y, w, info[i]);
}


/* ---- sections (each draws inside its own boxed rect) ------------------
 * Grid boxes chart the SAME series as their detail pages (shared
 * CD_* lists), compact: label + chart, no stats row. On short boxes
 * charts shrink to 1 row and then drop; the info line stays. */

/* " · Tccd 85/88 °C" / " · Tccd 85 °C" / "" — both unknown says
 * nothing (Tctl is already on screen) */
static void fmt_tccd(char *out, size_t n, const hw_state_t *hw)
{
    if (hw->cpu_temp_ccd1 > 0 && hw->cpu_temp_ccd2 > 0)
        snprintf(out, n, " · Tccd %d/%d °C",
                 hw->cpu_temp_ccd1, hw->cpu_temp_ccd2);
    else if (hw->cpu_temp_ccd1 > 0)
        snprintf(out, n, " · Tccd %d °C", hw->cpu_temp_ccd1);
    else
        out[0] = '\0';
}

static void sec_cpu(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[192];
    char cc[40];
    fmt_tccd(cc, sizeof cc, hw);
    /* compact topology, same facts as the detail page: physical
     * cores / threads. cpu_n alone would relabel threads as cores
     * (16 "cores" on an 8-core SMT part — user report) */
    char topo[32];
    if (hw->core_n > 0 && hw->cpu_n > hw->core_n)
        snprintf(topo, sizeof topo, "%dc/%dt", hw->core_n, hw->cpu_n);
    else if (hw->core_n > 0)
        snprintf(topo, sizeof topo, "%dc", hw->core_n);
    else
        snprintf(topo, sizeof topo, "%dt", hw->cpu_n);
    char fc[16], fg[16], vc[20] = "";
    pt_fmt_int(fc, sizeof fc, "", hw->rpm_cpu);
    pt_fmt_int(fg, sizeof fg, "", hw->rpm_gpu);
    if (hw->cpu_vdd_mv > 0)
        snprintf(vc, sizeof vc, " · %.3f V", hw->cpu_vdd_mv / 1000.0);
    if (hw->has_fan_mid_rpm || hw->rpm_mid >= 0) {
        char fm[16];
        pt_fmt_int(fm, sizeof fm, "", hw->rpm_mid);
        snprintf(line, sizeof line,
                 " fan %s/%s/%s rpm · %s · EPP %s%s%s",
                 fc, fg, fm, topo, hw_epp_name(hw->epp), vc, cc);
    } else {
        snprintf(line, sizeof line,
                 " fan %s/%s rpm · %s · EPP %s%s%s",
                 fc, fg, topo, hw_epp_name(hw->epp), vc, cc);
    }
    const char *info[1] = { line };
    grid_rows(n, r, CD_CPU, CD_COUNT(CD_CPU), info, 1);
}

bool pt_gpu_is_suspended(const hw_state_t *hw)
{
    return hw->gpu_rt_state[0] &&
           (!strcmp(hw->gpu_rt_state, "suspended") ||
            !strcmp(hw->gpu_rt_state, "suspending"));
}

static void sec_gpu(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[160], vu[16];
    if (pt_gpu_is_suspended(hw)) {
        snprintf(line, sizeof line, " suspended (sleep preserved)");
    } else if (!g_prefs.gpu_temp) {
        snprintf(line, sizeof line, " polling off in Preferences (,)");
    } else if (!hw->has_nvidia_smi && hw->gpu_temp < 0 &&
               hw->gpu_vram_total_mb <= 0) {
        snprintf(line, sizeof line, " no NVIDIA dGPU detected");
    } else if (hw->gpu_vram_total_mb > 0) {
        pt_fmt_int(vu, sizeof vu, "", hw->gpu_vram_used_mb);
        int len = snprintf(line, sizeof line, " VRAM %s/%d MB · %s",
                           vu, hw->gpu_vram_total_mb,
                           hw->gpu_pstate[0] ? hw->gpu_pstate : "--");
        if (hw->gpu_pwr_limit_mw > 0 && len > 0 && (size_t)len < sizeof line)
            len += snprintf(line + len, sizeof line - (size_t)len,
                            " · %dW cap", (hw->gpu_pwr_limit_mw + 500) / 1000);
        if (hw->gpu_pcie_gen > 0 && hw->gpu_pcie_width > 0 &&
            len > 0 && (size_t)len < sizeof line)
            snprintf(line + len, sizeof line - (size_t)len,
                     " · Gen%dx%d", hw->gpu_pcie_gen, hw->gpu_pcie_width);
    } else {
        char u[16];
        pt_fmt_int(u, sizeof u, "%", hw->gpu_util);
        snprintf(line, sizeof line, " util %s · pstate %s", u,
                 hw->gpu_pstate[0] ? hw->gpu_pstate : "--");
    }
    const char *info[1] = { line };
    grid_rows(n, r, CD_GPU, CD_COUNT(CD_GPU), info, 1);
}

bool pt_igpu_present(const hw_state_t *hw)
{
    return hw->igpu_drv != HW_IGPU_NONE || hw->igpu_temp >= 0 ||
           hw->igpu_mhz >= 0 || hw->igpu_busy >= 0 ||
           hw->igpu_vram_total_mb > 0 || hw->igpu_vddgfx_mv > 0;
}

static void sec_igpu(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char vg[24], vn[24], line[160];
    if (!pt_igpu_present(hw)) {
        snprintf(line, sizeof line,
                 hw->cpu_vendor == HW_CPU_INTEL
                     ? " no Intel iGPU detected (i915/xe absent)"
                     : " no AMD iGPU detected");
    } else if (hw->igpu_drv == HW_IGPU_I915 || hw->igpu_drv == HW_IGPU_XE) {
        const char *drv = hw_igpu_drv_name(hw->igpu_drv);
        if (hw->igpu_mw >= 0 && hw->igpu_pwr_state[0])
            snprintf(line, sizeof line, " driver %s · %.1f W · %s",
                     drv, hw->igpu_mw / 1000.0, hw->igpu_pwr_state);
        else if (hw->igpu_mw >= 0)
            snprintf(line, sizeof line, " driver %s · %.1f W",
                     drv, hw->igpu_mw / 1000.0);
        else if (hw->igpu_pwr_state[0])
            snprintf(line, sizeof line, " driver %s · %s",
                     drv, hw->igpu_pwr_state);
        else
            snprintf(line, sizeof line, " driver %s (live GT clock)", drv);
    } else if (hw->igpu_vram_total_mb > 0) {
        char vu[16];
        pt_fmt_int(vu, sizeof vu, "", hw->igpu_vram_used_mb);
        pt_fmt_int(vg, sizeof vg, " mV", hw->igpu_vddgfx_mv);
        if (hw->igpu_gtt_used_mb >= 0)
            snprintf(line, sizeof line,
                     " VRAM %s/%d MB · GTT %d MB · vddgfx %s",
                     vu, hw->igpu_vram_total_mb, hw->igpu_gtt_used_mb, vg);
        else
            snprintf(line, sizeof line, " VRAM %s/%d MB · vddgfx %s",
                     vu, hw->igpu_vram_total_mb, vg);
    } else {
        pt_fmt_int(vg, sizeof vg, " mV", hw->igpu_vddgfx_mv);
        pt_fmt_int(vn, sizeof vn, " mV", hw->igpu_vddnb_mv);
        snprintf(line, sizeof line, " vddgfx %s · vddnb %s", vg, vn);
    }
    const char *info[1] = { line };
    grid_rows(n, r, CD_IGPU, CD_COUNT(CD_IGPU), info, 1);
}

static void sec_ram(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[192];
    char al[24] = "";
    if (hw->ram_alarm) {
        if (hw->ram_thresh_max > 0)
            snprintf(al, sizeof al, " !>%d", hw->ram_thresh_max);
        else
            snprintf(al, sizeof al, " !");
    }
    int len = 0;
    if (hw->mem_total_mb > 0 && hw->mem_used_mb >= 0) {
        int pct = (int)(((long long)hw->mem_used_mb * 100LL +
                         hw->mem_total_mb / 2) / hw->mem_total_mb);
        len += snprintf(line + len, sizeof line - (size_t)len, " %d%%", pct);
    }
    if (hw->mem_cached_mb > 0 && len < (int)sizeof line - 1)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        "%scache %.1fG", len ? " · " : " ",
                        hw->mem_cached_mb / 1024.0);
    if (hw->ram_temp_n == 2 && len < (int)sizeof line - 1)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        "%sDIMM %d/%d °C%s", len ? " · " : " ",
                        hw->ram_temp[0], hw->ram_temp[1], al);
    else if (hw->ram_temp_n == 1 && len < (int)sizeof line - 1)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        "%sDIMM %d °C%s", len ? " · " : " ",
                        hw->ram_temp[0], al);
    if (hw->swap_total_mb > 0 && len < (int)sizeof line - 1)
        snprintf(line + len, sizeof line - (size_t)len,
                 "%sswap %d MB", len ? " · " : " ",
                 hw->swap_used_mb >= 0 ? hw->swap_used_mb : 0);
    if (len == 0)
        snprintf(line, sizeof line, " --");
    const char *info[1] = { line };
    grid_rows(n, r, CD_RAM, CD_COUNT(CD_RAM), info, 1);
}

static void sec_disk(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[200];
    if (hw->fs_total_mb > 0) {
        char b[120];
        int cells = r->w - 40;
        if (cells < 8)
            cells = 8;
        if ((size_t)cells * 3 + 1 > sizeof b)
            cells = (int)(sizeof b - 1) / 3;
        /* df basis (matches the STORAGE detail rows): denominator is
         * used + available, rounding up — the bar and % agree with
         * `df`'s Use% */
        int basis = hw->fs_avail_mb > 0
                        ? hw->fs_used_mb + hw->fs_avail_mb
                        : hw->fs_total_mb;
        pt_bar(b, sizeof b, hw->fs_used_mb, basis > 0 ? basis : 1, cells);
        int pct = basis > 0
                      ? (hw->fs_used_mb * 100 + basis - 1) / basis : 0;
        if (hw->nvme_temp_n == 2)
            snprintf(line, sizeof line, " / %d%% %s · NVMe %d/%d °C",
                     pct, b, hw->nvme_temp[0], hw->nvme_temp[1]);
        else if (hw->nvme_temp_n == 1)
            snprintf(line, sizeof line, " / %d%% %s · NVMe %d °C",
                     pct, b, hw->nvme_temp[0]);
        else
            snprintf(line, sizeof line, " / %d%% %s", pct, b);
    } else {
        snprintf(line, sizeof line, " / --");
    }
    const char *info[1] = { line };
    grid_rows(n, r, CD_DISK, CD_COUNT(CD_DISK), info, 1);
}

static void sec_net(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[176];
    size_t w = 0;
    int len = snprintf(line, sizeof line, " ");
    if (len > 0)
        w = (size_t)len;
    for (int i = 0; i < hw->net_n && w < sizeof line; i++) {
        len = snprintf(line + w, sizeof line - w, "%s%s %s",
                       i ? " · " : "", hw->net_if[i],
                       hw->net_up[i] ? "up" : "down");
        if (len < 0 || (size_t)len >= sizeof line - w)
            break;
        w += (size_t)len;
    }
    if (hw->wifi_link_pct >= 0 && w < sizeof line) {
        len = snprintf(line + w, sizeof line - w, " · wifi %d%%",
                       hw->wifi_link_pct);
        if (len > 0 && (size_t)len < sizeof line - w) {
            w += (size_t)len;
            if (hw->wifi_level_dbm < 0 && w < sizeof line)
                snprintf(line + w, sizeof line - w, " (%d dBm)",
                         hw->wifi_level_dbm);
        }
    } else if (hw->net_rx_tot >= 0 && hw->net_tx_tot >= 0 && w < sizeof line) {
        char rb[20], tb[20];
        hw_fmt_bytes(rb, sizeof rb, hw->net_rx_tot);
        hw_fmt_bytes(tb, sizeof tb, hw->net_tx_tot);
        snprintf(line + w, sizeof line - w, " · %s / %s", rb, tb);
    }
    if (hw->net_n == 0)
        snprintf(line, sizeof line, " no counted interfaces");
    const char *info[1] = { line };
    grid_rows(n, r, CD_NET, CD_COUNT(CD_NET), info, 1);
}

void pt_fmt_eta_short(char *out, size_t n, int mins)
{
    if (mins <= 0) {
        out[0] = '\0';
        return;
    }
    int h = mins / 60, m = mins % 60;
    if (h > 0)
        snprintf(out, n, "~%dh %02dm", h, m);
    else
        snprintf(out, n, "~%dm", m);
}

static void sec_thermal(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[176];
    int len = snprintf(line, sizeof line, " curves cpu %s · gpu %s",
                       hw->fan_cpu_on ? "on" : "off",
                       hw->fan_gpu_on ? "on" : "off");
    if (hw->has_fan_mid && len > 0 && (size_t)len < sizeof line)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        " · mid %s", hw->fan_mid_on ? "on" : "off");
    if (hw->cpu_temp > 0 && len > 0 && (size_t)len < sizeof line)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        " · CPU %d°", hw->cpu_temp);
    if (hw->gpu_temp > 0 && len > 0 && (size_t)len < sizeof line)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        " · GPU %d°", hw->gpu_temp);
    if (hw->nvme_temp_n > 0 && len > 0 && (size_t)len < sizeof line)
        len += snprintf(line + len, sizeof line - (size_t)len,
                        " · NVMe %d°", hw->nvme_temp[0]);
    if (hw->fan_staged && len > 0 && (size_t)len < sizeof line)
        snprintf(line + len, sizeof line - (size_t)len, " · staged");
    const char *info[1] = { line };
    bool has_acpi = (hw->acpi_temp_mc > 0 || telem_count(TS_ACPI_TEMP) > 0);
    if (hw->has_fan_mid_rpm || telem_count(TS_FAN_MID) > 0) {
        int ncd = has_acpi ? CD_COUNT(CD_THERMAL_3FAN) : 2;
        grid_rows(n, r, CD_THERMAL_3FAN, ncd, info, 1);
    } else {
        int ncd = has_acpi ? CD_COUNT(CD_THERMAL) : 1;
        grid_rows(n, r, CD_THERMAL, ncd, info, 1);
    }
}

static void sec_power(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[176], bl[16];
    pt_fmt_pos(bl, sizeof bl, "%", hw->bat_limit);
    int len = snprintf(line, sizeof line, " %s · %s · lim %s",
                       hw->bat_status[0] ? hw->bat_status : "--",
                       hw->ac_online ? "AC" : "bat", bl);
    int eta = hw->bat_mw_known
                  ? hw_bat_eta_min(hw->bat_now_mwh, hw->bat_full_mwh,
                                   hw->bat_mw, hw->bat_limit)
                  : -1;
    if (eta > 0 && len > 0 && (size_t)len < sizeof line) {
        char eb[24];
        pt_fmt_eta_short(eb, sizeof eb, eta);
        len += snprintf(line + len, sizeof line - (size_t)len,
                        " · %s %s", eb, hw->bat_mw > 0 ? "left" : "to lim");
    } else if (hw->bat_full_mwh > 0 && hw->bat_design_mwh > 0 &&
               len > 0 && (size_t)len < sizeof line) {
        len += snprintf(line + len, sizeof line - (size_t)len,
                        " · %.0f/%.0f Wh",
                        hw->bat_full_mwh / 1000.0,
                        hw->bat_design_mwh / 1000.0);
    }
    if (hw->pd_in_mw > 0 && len > 0 && (size_t)len < sizeof line)
        snprintf(line + len, sizeof line - (size_t)len, " · PD %.1f W",
                 hw->pd_in_mw / 1000.0);
    const char *info[1] = { line };
    grid_rows(n, r, CD_POWER, hw->pd_n > 0 ? CD_COUNT(CD_POWER) : 2, info, 1);
}


/* horizontal per-core util bar: filled blocks in zone colour, empty
 * remainder in muted grey so busy cores stand out without visual noise */
void pt_draw_util_bar(struct ncplane *n, int x, int y, int cells,
                          int pct, const palette_t *pal)
{
    if (cells <= 0)
        return;
    int fill = 0;
    if (pct >= 0) {
        fill = (pct * cells + 50) / 100;
        if (fill > cells)
            fill = cells;
    }
    char fb[96], eb[96];
    int fw = 0, ew = 0;
    for (int i = 0; i < fill && (size_t)fw + 4 <= sizeof fb; i++) {
        fb[fw++] = (char)0xE2;
        fb[fw++] = (char)0x96;
        fb[fw++] = (char)0x88; /* █ */
    }
    fb[fw] = '\0';
    for (int i = 0; i < cells - fill && (size_t)ew + 4 <= sizeof eb; i++) {
        eb[ew++] = (char)0xE2;
        eb[ew++] = (char)0x96;
        eb[ew++] = (char)0x91; /* ░ */
    }
    eb[ew] = '\0';
    if (fill > 0)
        ui_putln(n, x, y, fill, fb, pt_zone_color(ZN_UTIL, pct, pal), false);
    if (cells - fill > 0)
        ui_putln(n, x + fill, y, cells - fill, eb, pal->muted, false);
}


void pt_draw_mem_bar_suf(struct ncplane *n, int x, int y, int w,
                             const char *tag, int used_mb, int total_mb,
                             const char *suf, const palette_t *pal)
{
    if (total_mb <= 0 || used_mb < 0 || w < 26)
        return;
    int pct = (int)(((long long)used_mb * 100LL + total_mb / 2) / total_mb);
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    char left[40], pctb[12];
    snprintf(left, sizeof left, " %-4s %5d / %5d MB", tag, used_mb, total_mb);
    snprintf(pctb, sizeof pctb, "%3d%%", pct);
    ui_putln(n, x, y, 23, left, pal->text, false);
    ui_putln(n, x + 24, y, 5, pctb, pt_zone_color(ZN_UTIL, pct, pal), true);
    int bar_x = x + 30;
    int bar_w = w - 31;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8) {
        pt_draw_util_bar(n, bar_x, y, bar_w, pct, pal);
        if (suf && suf[0]) {
            int sx = bar_x + bar_w + 2;
            int sw = x + w - sx;
            if (sw >= 18)
                ui_putln(n, sx, y, sw, suf, pal->muted, false);
        }
    }
}

void pt_draw_mem_bar(struct ncplane *n, int x, int y, int w,
                         const char *tag, int used_mb, int total_mb,
                         const palette_t *pal)
{
    pt_draw_mem_bar_suf(n, x, y, w, tag, used_mb, total_mb, NULL, pal);
}


static void telem_stats_reset(void)
{
    telem_reset();
    g_ui.telem_ack_ms = ut_mono_ms();
}

/* ---- the registry: order here is order on screen -------------------- */

static const telem_section_t SECTIONS[] = {
    { "CPU", sec_cpu, pt_detail_cpu },
    { "GPU", sec_gpu, pt_detail_gpu },
    { "iGPU", sec_igpu, pt_detail_igpu },
    { "RAM", sec_ram, pt_detail_ram },
    { "STORAGE", sec_disk, pt_detail_disk },
    { "NET", sec_net, pt_detail_net },
    { "THERMAL", sec_thermal, pt_detail_thermal },
    { "POWER", sec_power, pt_detail_power },
};

void panel_telem_full_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    int nsec = TELEM_SEC_N;
    int det = g_ui.telem_detail;
    if (det < 0 || det >= nsec)
        det = -1;
    if (r->w < 14 || r->h < 5)
        return;

    /* clean Konsept C view header + clickable [r] reset stats right-aligned */
    char title[64];
    if (det < 0)
        snprintf(title, sizeof title, "TELEMETRY");
    else
        snprintf(title, sizeof title, "TELEMETRY · %s", SECTIONS[det].title);
    if (g_ui.telem_ack_ms > 0 &&
        ut_mono_ms() - g_ui.telem_ack_ms < 3000)
        snprintf(title + strlen(title), sizeof(title) - strlen(title),
                 " · cleared");
    ui_putln(n, r->x, r->y, r->w - 18, title, pal->accent, true);
    {
        static const char btn[] = "[r] reset stats";
        int bw = (int)strlen(btn);
        int bx = r->x + r->w - bw;
        if (bx > r->x + ut_cells(title) + 2) {
            ui_putln(n, bx, r->y, bw + 1, btn, pal->muted, false);
            tgt_register(bx, r->y, bw, 1, TGT(TGT_PANEL_TELEM, TELEM_TGT_RESET));
        }
    }

    if (det >= 0) {
        rect_t ir = { r->x, r->y + 1, r->w, r->h - 1 };
        if (ir.w > 4 && ir.h > 2)
            SECTIONS[det].detail(n, &ir);
        return;
    }

    int sel = g_ui.telem_sel;
    if (sel < 0 || sel >= nsec)
        sel = 0;
    int ix = r->x, iy = r->y + 1;
    int iw = r->w, ih = r->h - 1;
    int cols = iw >= 76 ? 2 : 1;
    int rows = (nsec + cols - 1) / cols;

    for (int i = 0; i < nsec; i++) {
        int col = i % cols, row = i / cols;
        int cw = iw / cols;
        int sx = ix + col * cw;
        int sw = (col == cols - 1) ? iw - (cols - 1) * cw : cw;
        int sy = iy + row * (ih / rows);
        int sh = (row == rows - 1) ? ih - (rows - 1) * (ih / rows)
                                   : ih / rows;
        if (sw < 14 || sh < 2)
            continue;
        rect_t sr = { sx, sy, sw, sh };
        char t[40];
        snprintf(t, sizeof t, "%s %d", SECTIONS[i].title, i + 1);
        ui_box(n, &sr, t, i == sel);
        tgt_register(sr.x, sr.y, sr.w, sr.h, TGT(TGT_PANEL_TELEM, i));
        SECTIONS[i].draw(n, &sr);
    }
}

/* ---- input: grid navigation + detail pages ---------------------------- */

/* open (or switch to) a section's detail page. A fresh live snapshot
 * keeps the info lines honest: PPT/EPP/boost/health are live-only
 * reads that the 250 ms poll never touches. */
static void telem_detail_open(int idx)
{
    int n = TELEM_SEC_N;
    if (n == 0)
        return;
    idx = ((idx % n) + n) % n;
    if (g_ui.telem_detail != idx)
        hw_refresh_live(g_ui.hw);
    g_ui.telem_detail = idx;
    g_ui.telem_sel = idx;
}

void panel_telem_full_key(uint32_t key)
{
    int n = TELEM_SEC_N;
    if (n == 0)
        return;

    /* works on the grid AND every detail page */
    if (key == 'r' || key == 'R') {
        telem_stats_reset();
        return;
    }
    if (key == 's' || key == 'S') {
        g_ui.telem_since = !g_ui.telem_since;
        return;
    }

    if (g_ui.telem_detail >= 0) {
        if (key >= '1' && (int)key < '1' + n) {
            telem_detail_open((int)(key - '1'));
            return;
        }
        switch (key) {
        case 'h':
        case NCKEY_LEFT:
            telem_detail_open(g_ui.telem_detail - 1);
            return;
        case 'l':
        case NCKEY_RIGHT:
            telem_detail_open(g_ui.telem_detail + 1);
            return;
        case NCKEY_ESC:
        case NCKEY_BACKSPACE:
        case 127:
        case 8:
            g_ui.telem_detail = -1;
            return;
        default:
            return;
        }
    }

    if (g_ui.telem_sel < 0 || g_ui.telem_sel >= n)
        g_ui.telem_sel = 0;
    int cols = g_ui.rc_ws.w >= 76 ? 2 : 1;
    int sel = g_ui.telem_sel;
    int rows_n = (n + cols - 1) / cols;
    int col = sel % cols, row = sel / cols;

    switch (key) {
    case 'j':
    case NCKEY_DOWN:
        if (row + 1 < rows_n && sel + cols < n)
            g_ui.telem_sel = sel + cols;
        return;
    case 'k':
    case NCKEY_UP:
        if (row > 0)
            g_ui.telem_sel = sel - cols;
        return;
    case 'l':
    case NCKEY_RIGHT:
        if (col + 1 < cols && sel + 1 < n)
            g_ui.telem_sel = sel + 1;
        return;
    case 'h':
    case NCKEY_LEFT:
        if (col > 0)
            g_ui.telem_sel = sel - 1;
        return;
    case NCKEY_ENTER:
    case '\r':
    case '\n':
    case ' ':
        telem_detail_open(g_ui.telem_sel);
        return;
    default:
        return;
    }
}

/* click a section box: first click selects, second opens the detail
 * (the presets-modal convention); the footer button resets the stats
 * on both the grid and the detail pages */
void panel_telem_full_act(int id)
{
    if (id == TELEM_TGT_RESET) {
        telem_stats_reset();
        return;
    }
    if (g_ui.telem_detail >= 0 || id < 0 || id >= TELEM_SEC_N)
        return;
    if (g_ui.telem_sel == id)
        telem_detail_open(id);
    else
        g_ui.telem_sel = id;
}

/* ---- sampling -------------------------------------------------------- */

/* Called from the poll loop after each fast refresh (never a write).
 * Disk and network throughput are deltas between accepted ticks, so
 * the rates stay honest even when the tick gap stretches past 250 ms. */
void telem_poll(hw_state_t *hw, long now_ms)
{
    if (!telem_tick(now_ms))
        return;

    double rd_bs = -1, wr_bs = -1;
    if (hw->disk_rd_sectors >= 0 && g_ui.telem_prev_rd >= 0 &&
        g_ui.telem_prev_ms > 0 && now_ms > g_ui.telem_prev_ms) {
        double dt = (double)(now_ms - g_ui.telem_prev_ms) / 1000.0;
        long long d = hw->disk_rd_sectors - g_ui.telem_prev_rd;
        if (d >= 0)
            rd_bs = (double)d * 512.0 / dt;
        d = hw->disk_wr_sectors - g_ui.telem_prev_wr;
        if (d >= 0)
            wr_bs = (double)d * 512.0 / dt;
    }
    g_ui.telem_prev_rd = hw->disk_rd_sectors;
    g_ui.telem_prev_wr = hw->disk_wr_sectors;

    /* same delta rule over the summed interface counters; a counter
     * reset (interface gone) reads as one unknown tick, not a spike */
    double rx_bs = -1, tx_bs = -1;
    if (hw->net_rx_tot >= 0 && g_ui.telem_prev_rx >= 0 &&
        g_ui.telem_prev_ms > 0 && now_ms > g_ui.telem_prev_ms) {
        double dt = (double)(now_ms - g_ui.telem_prev_ms) / 1000.0;
        long long d = hw->net_rx_tot - g_ui.telem_prev_rx;
        if (d >= 0)
            rx_bs = (double)d / dt;
        d = hw->net_tx_tot - g_ui.telem_prev_tx;
        if (d >= 0)
            tx_bs = (double)d / dt;
    }
    g_ui.telem_prev_rx = hw->net_rx_tot;
    g_ui.telem_prev_tx = hw->net_tx_tot;
    g_ui.telem_prev_ms = now_ms;

    telem_push(TS_CPU_TEMP, hw->cpu_temp_mc > 0 ? hw->cpu_temp_mc / 1000.0
                                                : (double)hw->cpu_temp);
    telem_push(TS_CPU_CCD1, hw->cpu_temp_ccd1_mc > 0 ? hw->cpu_temp_ccd1_mc / 1000.0
                                                     : (double)hw->cpu_temp_ccd1);
    telem_push(TS_CPU_CCD2, hw->cpu_temp_ccd2_mc > 0 ? hw->cpu_temp_ccd2_mc / 1000.0
                                                     : (double)hw->cpu_temp_ccd2);
    telem_push(TS_CPU_PWR_MW, hw->cpu_cores_mw);
    telem_push(TS_CPU_CORES_MW, hw->cpu_core_sum_mw);
    telem_push(TS_CPU_IOD_MW,
               hw->cpu_iod_mw >= 0 ? hw->cpu_iod_mw : hw->cpu_soc_mw);
    telem_push(TS_CPU_SOC_MW, hw->cpu_soc_mw);
    telem_push(TS_CPU_VOLT_MV, hw->cpu_vdd_mv > 0 ? hw->cpu_vdd_mv : -1);
    telem_push(TS_CPU_MHZ, hw->cpu_mhz_cur);
    telem_push(TS_CPU_LOAD, hw->load1);
    telem_push(TS_BUSIEST_UTIL, hw->busiest_util);
    telem_push(TS_GPU_TEMP, hw->gpu_temp_mc > 0 ? hw->gpu_temp_mc / 1000.0
                                                : (double)hw->gpu_temp);
    telem_push(TS_GPU_MHZ, hw->gpu_mhz);
    telem_push(TS_GPU_MEM_MHZ, hw->gpu_mem_mhz);
    telem_push(TS_GPU_MW, hw->gpu_mw);
    telem_push(TS_GPU_UTIL, hw->gpu_util);
    telem_push(TS_GPU_MEM_UTIL, hw->gpu_mem_util);
    telem_push(TS_GPU_ENC, hw->gpu_enc_util);
    telem_push(TS_GPU_DEC, hw->gpu_dec_util);
    telem_push(TS_GPU_VRAM, hw->gpu_vram_used_mb);
    telem_push(TS_IGPU_TEMP, hw->igpu_temp);
    telem_push(TS_IGPU_MHZ, hw->igpu_mhz);
    telem_push(TS_IGPU_MW, hw_apu_ppt_mw(hw));
    telem_push(TS_FAN_CPU, hw->rpm_cpu);
    telem_push(TS_FAN_GPU, hw->rpm_gpu);
    telem_push(TS_FAN_MID, hw->rpm_mid);
    telem_push(TS_ACPI_TEMP, hw->acpi_temp_mc > 0 ? hw->acpi_temp_mc / 1000.0 : -1);
    telem_push(TS_MEM_USED, hw->mem_used_mb);
    telem_push(TS_DISK_RD, rd_bs);
    telem_push(TS_DISK_WR, wr_bs);
    telem_push(TS_BAT_MW, hw->bat_mw_known ? (hw->bat_mw < 0 ? -hw->bat_mw
                                                             : hw->bat_mw)
                                           : -1);
    telem_push(TS_BAT_PCT, hw->bat_pct);
    telem_push(TS_PD_MW, hw->pd_in_mw > 0 ? hw->pd_in_mw : -1);
    telem_push(TS_NET_RX, rx_bs);
    telem_push(TS_NET_TX, tx_bs);
    telem_push(TS_WIFI_LINK, hw->wifi_link_pct);

    /* hottest-of readings: a series needs one number, the detail pages
     * list every module/drive beside it */
    double hot = -1;
    for (int i = 0; i < hw->ram_temp_n; i++) {
        double tc = hw->ram_temp_mc[i] > 0 ? hw->ram_temp_mc[i] / 1000.0
                                           : (double)hw->ram_temp[i];
        if (tc > hot)
            hot = tc;
    }
    telem_push(TS_RAM_TEMP, hot);
    hot = -1;
    for (int i = 0; i < hw->nvme_temp_n; i++) {
        double tc = hw->nvme_temp_mc[i] > 0 ? hw->nvme_temp_mc[i] / 1000.0
                                            : (double)hw->nvme_temp[i];
        if (tc > hot)
            hot = tc;
        if (hw->nvme_sensor_max[i] > hot)
            hot = hw->nvme_sensor_max[i];
    }
    telem_push(TS_NVME_TEMP, hot);

    telem_push(TS_CPU_AVG_UTIL, hw_core_avg_util(hw->core_util, hw->core_n));
    telem_push(TS_IGPU_UTIL, hw->igpu_busy);
    telem_push(TS_IGPU_VCN, hw->igpu_vcn_busy);
    telem_push(TS_IGPU_VRAM, hw->igpu_vram_used_mb);
    telem_push(TS_IGPU_GTT, hw->igpu_gtt_used_mb);
    telem_push(TS_SWAP_USED, hw->swap_used_mb);
    telem_push(TS_PSI_CPU, hw->psi_cpu);
    telem_push(TS_PSI_MEM, hw->psi_mem);
    telem_push(TS_PSI_IO, hw->psi_io);
}
