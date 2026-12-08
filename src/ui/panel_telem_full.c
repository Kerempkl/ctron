#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ui_internal.h"
#include "../hw.h"
#include "../telem.h"
#include "../util.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* Fullscreen TELEMETRY ('t'): read-only rolling view over the telem
 * rings. Sections are a REGISTRY — adding, removing or moving one is
 * an edit to SECTIONS[] below; nothing else in the tree changes. The
 * screen never writes hardware; sampling happens in telem_poll(),
 * which ui.c calls after every fast refresh.
 *
 * Two modes: the section grid (j/k cursor, enter/1-8 opens) and one
 * section's detail page — a spaced numeric report (now/min/avg/max,
 * bold zone-coloured "now", separators around the live + legend
 * blocks; packed layout on short terminals) over the same rings. */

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

static void fmt_int(char *out, size_t n, const char *unit, int v)
{
    if (v < 0)
        snprintf(out, n, "--");
    else
        snprintf(out, n, "%d%s", v, unit);
}

static void fmt_pos(char *out, size_t n, const char *unit, int v)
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
static void info_line(struct ncplane *n, int x, int y, int w, const char *s)
{
    ui_putln(n, x, y, w, s, ui_palette(g_prefs.theme)->text, false);
}

/* filled/empty block bar (█/░), cell-safe */
static void bar(char *out, size_t n, int used, int total, int cells)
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

typedef enum { U_TEMP, U_MHZ, U_W, U_VOLT, U_PCT, U_LOAD, U_MBPS, U_MB, U_RPM,
               U_PSI } unit_t;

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
 * the value AND the curve take the zone colour, so the screen shouts
 * when something is wrong. Fixed palette-independent warning colours. */
enum { ZN_NONE, ZN_TEMP, ZN_UTIL, ZN_CHARGE, ZN_VOLT };
static uint32_t zone_color(int zn, double v, const palette_t *pal)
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

typedef struct {
    const char *label;
    unit_t u;
    int sidx;
    const char *desc;    /* what the series measures, drawn under the
                            chart (detail) / over the mini (grid) */
    int zone;            /* ZN_*: threshold colouring of value+curve */
    int sidx2;           /* optional 2nd series in the SAME chart
                            (btop NET convention: rx/tx, read/write) */
    const char *label2;  /* its label (label row, stats, grid rows) */
} chartdef_t;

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
static const chartdef_t CD_GPU[] = {
    { "temp", U_TEMP, TS_GPU_TEMP, "dGPU temperature", ZN_TEMP, -1, NULL },
    { "power", U_W, TS_GPU_MW, "dGPU board power draw", ZN_NONE, -1, NULL },
    { "clock", U_MHZ, TS_GPU_MHZ, "graphics clock (current)",
      ZN_NONE, -1, NULL },
    { "util", U_PCT, TS_GPU_UTIL, "GPU utilisation (sm activity)",
      ZN_UTIL, -1, NULL },
};
/* Expanded dGPU detail page series: grouped into Thermals & Power,
 * Activity & Clocks, and Memory so CPU / GPU / iGPU share one layout. */
static const chartdef_t CD_GPU_TPWR[] = {
    { "temp", U_TEMP, TS_GPU_TEMP,
      "dGPU core temperature (nvidia-smi)", ZN_TEMP, -1, NULL },
    { "power", U_W, TS_GPU_MW,
      "dGPU board power draw (nvidia-smi power.draw)", ZN_NONE, -1, NULL },
};
static const chartdef_t CD_GPU_ACT[] = {
    { "GPU util", U_PCT, TS_GPU_UTIL,
      "SM / 3D compute engine utilisation (utilization.gpu)",
      ZN_UTIL, -1, NULL },
    { "MEM util", U_PCT, TS_GPU_MEM_UTIL,
      "VRAM memory controller bandwidth utilisation (utilization.memory)",
      ZN_UTIL, -1, NULL },
    { "NVENC", U_PCT, TS_GPU_ENC,
      "hardware video encoder utilisation (utilization.encoder)",
      ZN_UTIL, -1, NULL },
    { "NVDEC", U_PCT, TS_GPU_DEC,
      "hardware video decoder utilisation (utilization.decoder)",
      ZN_UTIL, -1, NULL },
    { "GFX clock", U_MHZ, TS_GPU_MHZ,
      "live graphics clock (clocks.current.graphics)", ZN_NONE, -1, NULL },
    { "MEM clock", U_MHZ, TS_GPU_MEM_MHZ,
      "live VRAM memory clock (clocks.current.memory)", ZN_NONE, -1, NULL },
};
static const chartdef_t CD_GPU_MEM[] = {
    { "VRAM", U_MB, TS_GPU_VRAM,
      "dedicated dGPU video memory in use (memory.used)",
      ZN_NONE, -1, NULL },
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
/* Expanded iGPU detail page series: grouped into Thermals & Power,
 * Activity & Clocks, and Memory so the page matches TELEMETRY · CPU. */
static const chartdef_t CD_IGPU_TPWR[] = {
    { "temp", U_TEMP, TS_IGPU_TEMP,
      "iGPU edge temperature (amdgpu temp1_input)", ZN_TEMP, -1, NULL },
    { "APU PPT", U_W, TS_IGPU_MW,
      "whole-APU package power: CPU + iGPU + SoC", ZN_NONE, -1, NULL },
    { "SoC+iGPU", U_W, TS_CPU_SOC_MW,
      "SoC / I/O die + iGPU power rail (ryzen_smu VDDCR_SOC)",
      ZN_NONE, -1, NULL },
};
static const chartdef_t CD_IGPU_ACT[] = {
    { "GFX util", U_PCT, TS_IGPU_UTIL,
      "3D/compute graphics engine activity (gpu_busy_percent)",
      ZN_UTIL, -1, NULL },
    { "VCN util", U_PCT, TS_IGPU_VCN,
      "hardware video decode/encode engine activity (vcn_busy_percent)",
      ZN_UTIL, -1, NULL },
    { "GFX clock", U_MHZ, TS_IGPU_MHZ,
      "live iGPU graphics clock (amdgpu freq1_input)", ZN_NONE, -1, NULL },
};
static const chartdef_t CD_IGPU_MEM[] = {
    { "VRAM", U_MB, TS_IGPU_VRAM,
      "dedicated UMA carve-out memory in use (mem_info_vram_used)",
      ZN_NONE, -1, NULL },
    { "GTT", U_MB, TS_IGPU_GTT,
      "shared system RAM mapped to iGPU (mem_info_gtt_used)",
      ZN_NONE, -1, NULL },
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
static const chartdef_t CD_RAM_CAP[] = {
    { "used", U_MB, TS_MEM_USED,
      "active memory in use (MemTotal - MemAvailable)", ZN_NONE, -1, NULL },
    { "swap", U_MB, TS_SWAP_USED,
      "swap / zram space currently in use", ZN_NONE, -1, NULL },
    { "psi mem", U_PSI, TS_PSI_MEM,
      "% of the last 10 s some task stalled on memory (psi some)",
      ZN_NONE, -1, NULL },
};
static const chartdef_t CD_RAM_THERM[] = {
    { "DIMM temp", U_TEMP, TS_RAM_TEMP,
      "hottest RAM module temperature (spd5118)", ZN_TEMP, -1, NULL },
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
static const chartdef_t CD_DISK_IO[] = {
    { "read", U_MBPS, TS_DISK_RD,
      "aggregate whole-disk read throughput (/proc/diskstats)",
      ZN_NONE, -1, NULL },
    { "write", U_MBPS, TS_DISK_WR,
      "aggregate whole-disk write throughput (/proc/diskstats)",
      ZN_NONE, -1, NULL },
    { "psi io", U_PSI, TS_PSI_IO,
      "% of the last 10 s some task stalled on IO (psi some)",
      ZN_NONE, -1, NULL },
};
static const chartdef_t CD_DISK_THERM[] = {
    { "NVMe temp", U_TEMP, TS_NVME_TEMP,
      "hottest NVMe sensor across drives (composite + S1/S2)",
      ZN_TEMP, -1, NULL },
};
static const chartdef_t CD_NET[] = {
    { "rx", U_MBPS, TS_NET_RX, "network rx/tx throughput (counted ifaces)",
      ZN_NONE, TS_NET_TX, "tx" },
    { "signal", U_PCT, TS_WIFI_LINK,
      "wifi link quality (percent of the driver's 0-70 scale)",
      ZN_CHARGE, -1, NULL },
};
static const chartdef_t CD_NET_DET[] = {
    { "rx rate", U_MBPS, TS_NET_RX,
      "receive throughput across counted interfaces", ZN_NONE, -1, NULL },
    { "tx rate", U_MBPS, TS_NET_TX,
      "transmit throughput across counted interfaces", ZN_NONE, -1, NULL },
    { "wifi link", U_PCT, TS_WIFI_LINK,
      "wifi link quality (/proc/net/wireless)", ZN_CHARGE, -1, NULL },
};
static const chartdef_t CD_THERMAL[] = {
    { "cpu fan", U_RPM, TS_FAN_CPU, "CPU / GPU fan speeds (rpm)",
      ZN_NONE, TS_FAN_GPU, "gpu fan" },
    { "acpi tz", U_TEMP, TS_ACPI_TEMP, "platform ACPI thermal zone (acpitz)",
      ZN_TEMP, -1, NULL },
};
static const chartdef_t CD_THERM_FANS[] = {
    { "CPU fan", U_RPM, TS_FAN_CPU, "CPU cooling fan speed (asus hwmon)",
      ZN_NONE, -1, NULL },
    { "GPU fan", U_RPM, TS_FAN_GPU, "GPU cooling fan speed (asus hwmon)",
      ZN_NONE, -1, NULL },
};
static const chartdef_t CD_POWER[] = {
    { "draw", U_W, TS_BAT_MW, "battery power flow (discharge watts)",
      ZN_NONE, -1, NULL },
    { "charge", U_PCT, TS_BAT_PCT, "battery charge level",
      ZN_CHARGE, -1, NULL },
    { "usb-c", U_W, TS_PD_MW,
      "USB-C PD input power (-- when unplugged)", ZN_NONE, -1, NULL },
};
static const chartdef_t CD_POWER_DET[] = {
    { "battery", U_W, TS_BAT_MW,
      "battery charge/discharge power flow", ZN_NONE, -1, NULL },
    { "charge", U_PCT, TS_BAT_PCT,
      "battery state of charge (%)", ZN_CHARGE, -1, NULL },
    { "USB-C in", U_W, TS_PD_MW,
      "online USB-C PD adapter input power", ZN_NONE, -1, NULL },
};
#define CD_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* multi-row wash chart (btop-style) with a WASH fill: the area
 * under the curve is a solid background color wash (no glyphs — the
 * fill has zero texture), and the curve itself is an eighth-block
 * edge (▁▂▃▄▅▆▇█) painted bright over the same wash so it rises
 * smoothly out of the area. rows*8 vertical levels; each column
 * keeps its window slice's PEAK so a spike between columns still
 * shows; the newest sample carries a bright dot marker. */
static int utf_cells(const char *s)
{
    int c = 0;
    for (const char *p = s; *p; p++)
        if ((*p & 0xC0) != 0x80)
            c++;
    return c;
}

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
static void dt_cols(int x, int w, int ce[4])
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
static void stat_row(struct ncplane *n, int x, int y,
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
        int vc = utf_cells(cols[i]);
        int cx = ce[i] - vc;
        if (cx < x + 12)
            cx = x + 12;
        ui_putln(n, cx, y, vc + 1, cols[i],
                 i == 0 ? zone_color(cd->zone, last, pal) : pal->text,
                 i == 0);
    }
}

/* "── tag ────..." across the content width: groups blocks cleanly.
 * Draws the trailing rule with ui_hline so wide terminals (> 85 cols)
 * never hit ui_putln's 256-byte UTF-8 buffer cap. */
static void dt_sep(struct ncplane *n, int x, int y, int w, const char *tag)
{
    if (w < 4)
        return;
    const palette_t *pal = ui_palette(g_prefs.theme);
    char hdr[96];
    snprintf(hdr, sizeof hdr, "── %s ", tag);
    int hc = utf_cells(hdr);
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
            int vc = utf_cells(cur);
            snprintf(labn, sizeof labn, " %-9s", lab);
            ui_putln(n, x, y, 11, labn, pal->text, false);
            double mn, mx;
            telem_minmax(sidx, &mn, &mx);
            if (telem_count(sidx) > 1 && mx > mn) {
                char r0[20], r1[20], rng[44];
                fmt_num(r0, sizeof r0, cd[i].u, mn);
                fmt_num(r1, sizeof r1, cd[i].u, mx);
                snprintf(rng, sizeof rng, "%s-%s", r0, r1);
                int rc = utf_cells(rng);
                int rx = x + w - vc - 2 - rc;
                if (rx > x + 11)
                    ui_putln(n, rx, y, rc + 1, rng, pal->muted, false);
            }
            ui_putln(n, x + w - vc, y, vc + 1, cur,
                     zone_color(cd[i].zone, last, pal), true);
        }
    }
    for (int i = 0; i < ninfo && i < avail - used; i++, y++)
        info_line(n, x, y, w, info[i]);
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
    fmt_int(fc, sizeof fc, "", hw->rpm_cpu);
    fmt_int(fg, sizeof fg, "", hw->rpm_gpu);
    if (hw->cpu_vdd_mv > 0)
        snprintf(vc, sizeof vc, " · %.3f V", hw->cpu_vdd_mv / 1000.0);
    snprintf(line, sizeof line,
             " fan %s/%s rpm · %s · EPP %s%s%s",
             fc, fg, topo, hw_epp_name(hw->epp), vc, cc);
    const char *info[1] = { line };
    grid_rows(n, r, CD_CPU, CD_COUNT(CD_CPU), info, 1);
}

static bool gpu_is_suspended(const hw_state_t *hw)
{
    return hw->gpu_rt_state[0] &&
           (!strcmp(hw->gpu_rt_state, "suspended") ||
            !strcmp(hw->gpu_rt_state, "suspending"));
}

static void sec_gpu(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[160], vu[16];
    if (gpu_is_suspended(hw)) {
        snprintf(line, sizeof line, " suspended (sleep preserved)");
    } else if (!g_prefs.gpu_temp) {
        snprintf(line, sizeof line, " polling off in Preferences (,)");
    } else if (!hw->has_nvidia_smi && hw->gpu_temp < 0 &&
               hw->gpu_vram_total_mb <= 0) {
        snprintf(line, sizeof line, " no NVIDIA dGPU detected");
    } else if (hw->gpu_vram_total_mb > 0) {
        fmt_int(vu, sizeof vu, "", hw->gpu_vram_used_mb);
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
        fmt_int(u, sizeof u, "%", hw->gpu_util);
        snprintf(line, sizeof line, " util %s · pstate %s", u,
                 hw->gpu_pstate[0] ? hw->gpu_pstate : "--");
    }
    const char *info[1] = { line };
    grid_rows(n, r, CD_GPU, CD_COUNT(CD_GPU), info, 1);
}

static bool igpu_present(const hw_state_t *hw)
{
    return hw->igpu_drv != HW_IGPU_NONE || hw->igpu_temp >= 0 ||
           hw->igpu_mhz >= 0 || hw->igpu_busy >= 0 ||
           hw->igpu_vram_total_mb > 0 || hw->igpu_vddgfx_mv > 0;
}

static void sec_igpu(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char vg[24], vn[24], line[160];
    if (!igpu_present(hw)) {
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
        fmt_int(vu, sizeof vu, "", hw->igpu_vram_used_mb);
        fmt_int(vg, sizeof vg, " mV", hw->igpu_vddgfx_mv);
        if (hw->igpu_gtt_used_mb >= 0)
            snprintf(line, sizeof line,
                     " VRAM %s/%d MB · GTT %d MB · vddgfx %s",
                     vu, hw->igpu_vram_total_mb, hw->igpu_gtt_used_mb, vg);
        else
            snprintf(line, sizeof line, " VRAM %s/%d MB · vddgfx %s",
                     vu, hw->igpu_vram_total_mb, vg);
    } else {
        fmt_int(vg, sizeof vg, " mV", hw->igpu_vddgfx_mv);
        fmt_int(vn, sizeof vn, " mV", hw->igpu_vddnb_mv);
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
        bar(b, sizeof b, hw->fs_used_mb, basis > 0 ? basis : 1, cells);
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

static void fmt_eta_short(char *out, size_t n, int mins)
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
    int ncd = (hw->acpi_temp_mc > 0 || telem_count(TS_ACPI_TEMP) > 0)
                  ? CD_COUNT(CD_THERMAL) : 1;
    grid_rows(n, r, CD_THERMAL, ncd, info, 1);
}

static void sec_power(struct ncplane *n, const rect_t *r)
{
    hw_state_t *hw = g_ui.hw;
    char line[176], bl[16];
    fmt_pos(bl, sizeof bl, "%", hw->bat_limit);
    int len = snprintf(line, sizeof line, " %s · %s · lim %s",
                       hw->bat_status[0] ? hw->bat_status : "--",
                       hw->ac_online ? "AC" : "bat", bl);
    int eta = hw->bat_mw_known
                  ? hw_bat_eta_min(hw->bat_now_mwh, hw->bat_full_mwh,
                                   hw->bat_mw, hw->bat_limit)
                  : -1;
    if (eta > 0 && len > 0 && (size_t)len < sizeof line) {
        char eb[24];
        fmt_eta_short(eb, sizeof eb, eta);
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

/* ---- section detail pages (full page inside the overlay) ------------- */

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
    int tc = utf_cells(tag);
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
        int tbc = utf_cells(tb);
        if (cx + tbc <= end) {
            ui_putln(n, cx, y, end - cx, tb,
                     zone_color(ZN_TEMP, temp_c, pal), true);
            cx += tbc;
        }
    } else if (k10_ccd && hw->grp_n >= 2 && g < 2) {
        static const char na[] = " -- °C";
        int nac = utf_cells(na);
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

    int fpc = utf_cells(full_p), mpc = utf_cells(mid_p);
    int fc = utf_cells(full), sc = utf_cells(shrt);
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

/* horizontal per-core util bar: filled blocks in zone colour, empty
 * remainder in muted grey so busy cores stand out without visual noise */
static void draw_util_bar(struct ncplane *n, int x, int y, int cells,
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
        ui_putln(n, x, y, fill, fb, zone_color(ZN_UTIL, pct, pal), false);
    if (cells - fill > 0)
        ui_putln(n, x + fill, y, cells - fill, eb, pal->muted, false);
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
        int tc = utf_cells(tv);
        ui_putln(n, cl->x_temp_r - tc, y, tc, tv,
                 tmc > 0 ? zone_color(ZN_TEMP, tmc / 1000.0, pal) : pal->muted,
                 tmc > 0);
    }
    if (cl->show_pwr) {
        int pc = utf_cells(pv);
        ui_putln(n, cl->x_pwr_r - pc, y, pc, pv,
                 pmw >= 0 ? pal->text : pal->muted, false);
    }
    if (cl->show_volt) {
        int vc = utf_cells(vv);
        ui_putln(n, cl->x_volt_r - vc, y, vc, vv,
                 vmv > 0 ? zone_color(ZN_VOLT, vmv, pal) : pal->muted, false);
    }
    int uc = utf_cells(uv);
    ui_putln(n, cl->x_util_r - uc, y, uc, uv,
             u >= 0 ? zone_color(ZN_UTIL, u, pal) : pal->muted, u >= 0);
    if (cl->bar_w > 0)
        draw_util_bar(n, cl->x_bar, y, cl->bar_w, u, pal);
    int mc = utf_cells(mv);
    ui_putln(n, cl->x_clk_r - mc, y, mc, mv, pal->text, false);
    if (cl->show_cap) {
        int cc = utf_cells(cv);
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
        int tc = utf_cells(tv);
        ui_putln(n, cx + 7 - tc, y, tc, tv,
                 tmc > 0 ? zone_color(ZN_TEMP, tmc / 1000.0, pal) : pal->muted,
                 tmc > 0);
        int uc = utf_cells(uv);
        ui_putln(n, cx + 11 - uc, y, uc, uv,
                 u >= 0 ? zone_color(ZN_UTIL, u, pal) : pal->muted, u >= 0);
        int mc = utf_cells(mv);
        ui_putln(n, cx + 16 - mc, y, mc, mv, pal->text, false);
    } else {
        int uc = utf_cells(uv);
        ui_putln(n, cx + 9 - uc, y, uc, uv,
                 u >= 0 ? zone_color(ZN_UTIL, u, pal) : pal->muted, u >= 0);
        int mc = utf_cells(mv);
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

static void detail_cpu(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Thermals (Tctl/Package + optional Tccd1/Tccd2) */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "thermals");
        y++;
        used++;
    }
    for (int i = 0; i < nt && used < avail; i++, y++, used++) {
        const char *tlab = (i == 0 && hw->cpu_temp_src == HW_TEMP_CORETEMP)
                               ? "Package" : therm[i]->label;
        stat_row(n, x, y, therm[i], therm[i]->sidx, tlab, ce);
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Power & Voltage */
    if (npwr > 0) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "power");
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
            stat_row(n, x, y, pwr[i], pwr[i]->sidx, plab, ce);
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Performance */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "performance");
        y++;
        used++;
    }
    for (int i = 0; i < np && used < avail; i++, y++, used++)
        stat_row(n, x, y, perf[i], perf[i]->sidx, perf[i]->label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 4. Hardware & Limits (trimmed so full per-group core table always fits) */
    int want_cores = hw->core_n > 0 ? (hw->grp_n >= 2 ? 10 : 6) : 0;
    int hw_budget = avail - used - want_cores;
    if (show_hw && hw_budget >= 2 && used < avail) {
        char topo[32], grp_desc[40] = "", fc[16], fg[16], l0[224], l1[224], l2[192];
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

        fmt_int(fc, sizeof fc, "", hw->rpm_cpu);
        fmt_int(fg, sizeof fg, "", hw->rpm_gpu);
        char plbuf[64];
        if (hw->pl1 > 0 || hw->pl2 > 0 || (hw->pl_n != 2 && hw->pl3 > 0)) {
            char ps[16], pp[16], pf[16];
            fmt_pos(ps, sizeof ps, "", hw->pl1);
            fmt_pos(pp, sizeof pp, "", hw->pl2);
            if (hw->pl_n == 2) {
                snprintf(plbuf, sizeof plbuf, "PL %s/%s W", ps, pp);
            } else {
                fmt_pos(pf, sizeof pf, "", hw->pl3);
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
            dt_sep(n, x, y, w, "hardware");
            y++;
            used++;
            left_hw--;
        }
        const char *hlines[3] = { l0, l1, l2 };
        int nh = left_hw >= 3 ? 3 : left_hw;
        if (nh > 3)
            nh = 3;
        for (int i = 0; i < nh && used < avail; i++, y++, used++)
            info_line(n, x, y, w, hlines[i]);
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
            dt_sep(n, x, y, w, "notes");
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

static void draw_mem_bar_suf(struct ncplane *n, int x, int y, int w,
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
    ui_putln(n, x + 24, y, 5, pctb, zone_color(ZN_UTIL, pct, pal), true);
    int bar_x = x + 30;
    int bar_w = w - 31;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8) {
        draw_util_bar(n, bar_x, y, bar_w, pct, pal);
        if (suf && suf[0]) {
            int sx = bar_x + bar_w + 2;
            int sw = x + w - sx;
            if (sw >= 18)
                ui_putln(n, sx, y, sw, suf, pal->muted, false);
        }
    }
}

static void draw_mem_bar(struct ncplane *n, int x, int y, int w,
                         const char *tag, int used_mb, int total_mb,
                         const palette_t *pal)
{
    draw_mem_bar_suf(n, x, y, w, tag, used_mb, total_mb, NULL, pal);
}

static bool draw_gpu_tgp_bar(struct ncplane *n, int x, int y, int w,
                             const hw_state_t *hw, const palette_t *pal,
                             bool *suffix_shown)
{
    if (suffix_shown)
        *suffix_shown = false;
    if (hw->gpu_mw < 0 || hw->gpu_pwr_limit_mw <= 0 || w < 26)
        return false;
    int pct = (int)(((long long)hw->gpu_mw * 100LL + hw->gpu_pwr_limit_mw / 2) /
                    hw->gpu_pwr_limit_mw);
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    char left[40], pctb[12];
    snprintf(left, sizeof left, " %-4s %5.1f / %5.1f W", "TGP",
             hw->gpu_mw / 1000.0, hw->gpu_pwr_limit_mw / 1000.0);
    snprintf(pctb, sizeof pctb, "%3d%%", pct);
    ui_putln(n, x, y, 23, left, pal->text, false);
    ui_putln(n, x + 24, y, 5, pctb, zone_color(ZN_UTIL, pct, pal), true);
    int bar_x = x + 30;
    int bar_w = w - 31;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8) {
        draw_util_bar(n, bar_x, y, bar_w, pct, pal);
        int sx = bar_x + bar_w + 2;
        int sw = x + w - sx;
        if (sw >= 24) {
            char suf[96];
            int len = 0;
            if (hw->gpu_pwr_default_w > 0)
                len += snprintf(suf + len, sizeof suf - (size_t)len,
                                "base %d W", hw->gpu_pwr_default_w);
            if (hw->nv_boost > 0 && len < (int)sizeof suf - 1)
                len += snprintf(suf + len, sizeof suf - (size_t)len,
                                "%sNV boost %d W", len ? " · " : "",
                                hw->nv_boost);
            if (hw->nv_temp >= 70 && len < (int)sizeof suf - 1)
                len += snprintf(suf + len, sizeof suf - (size_t)len,
                                "%starget %d °C", len ? " · " : "",
                                hw->nv_temp);
            if (len > 0) {
                ui_putln(n, sx, y, sw, suf, pal->muted, false);
                if (suffix_shown)
                    *suffix_shown = true;
            }
        }
    }
    return true;
}

static void detail_gpu(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool suspended = gpu_is_suspended(hw);
    bool has_mem_util = (hw->gpu_mem_util >= 0 || telem_count(TS_GPU_MEM_UTIL) > 0);
    bool has_enc = (hw->gpu_enc_util >= 0 || telem_count(TS_GPU_ENC) > 0);
    bool has_dec = (hw->gpu_dec_util >= 0 || telem_count(TS_GPU_DEC) > 0);
    bool has_mem_clk = (hw->gpu_mem_mhz >= 0 || telem_count(TS_GPU_MEM_MHZ) > 0);
    bool has_vram = (hw->gpu_vram_used_mb >= 0 || telem_count(TS_GPU_VRAM) > 0);
    bool has_vram_bar = (hw->gpu_vram_total_mb > 0 && hw->gpu_vram_used_mb >= 0);

    const chartdef_t *act[6];
    int na = 0;
    act[na++] = &CD_GPU_ACT[0]; /* GPU util */
    if (has_mem_util)
        act[na++] = &CD_GPU_ACT[1]; /* MEM util */
    if (has_enc)
        act[na++] = &CD_GPU_ACT[2]; /* NVENC */
    if (has_dec)
        act[na++] = &CD_GPU_ACT[3]; /* NVDEC */
    act[na++] = &CD_GPU_ACT[4]; /* GFX clock */
    if (has_mem_clk)
        act[na++] = &CD_GPU_ACT[5]; /* MEM clock */

    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 22);
    bool spaced = (avail >= 32);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Thermals & Power */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "thermals & power");
        y++;
        used++;
    }
    for (int i = 0; i < (int)CD_COUNT(CD_GPU_TPWR) && used < avail; i++, y++, used++)
        stat_row(n, x, y, &CD_GPU_TPWR[i], CD_GPU_TPWR[i].sidx,
                 CD_GPU_TPWR[i].label, ce);
    bool tgp_suf_shown = false;
    if (hw->gpu_mw >= 0 && hw->gpu_pwr_limit_mw > 0 && used < avail) {
        if (draw_gpu_tgp_bar(n, x, y, w, hw, pal, &tgp_suf_shown)) {
            y++;
            used++;
        }
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Activity & Clocks */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "activity & clocks");
        y++;
        used++;
    }
    for (int i = 0; i < na && used < avail; i++, y++, used++)
        stat_row(n, x, y, act[i], act[i]->sidx, act[i]->label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 3. Memory (VRAM stats + live capacity bar) */
    if (has_vram && used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "memory");
            y++;
            used++;
        }
        if (used < avail) {
            stat_row(n, x, y, &CD_GPU_MEM[0], CD_GPU_MEM[0].sidx,
                     CD_GPU_MEM[0].label, ce);
            y++;
            used++;
        }
        if (has_vram_bar && used < avail) {
            draw_mem_bar(n, x, y, w, "VRAM", hw->gpu_vram_used_mb,
                         hw->gpu_vram_total_mb, pal);
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 4. Hardware & Status */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "hardware & status");
            y++;
            used++;
        }
        if ((hw->gpu_name[0] || hw->gpu_driver[0] || hw->gpu_vbios[0]) &&
            used < avail) {
            char idl[192];
            int len = snprintf(idl, sizeof idl, " %s",
                               hw->gpu_name[0] ? hw->gpu_name : "NVIDIA dGPU");
            if (hw->gpu_driver[0] && len > 0 && (size_t)len < sizeof idl)
                len += snprintf(idl + len, sizeof idl - (size_t)len,
                                " · driver %s", hw->gpu_driver);
            if (hw->gpu_vbios[0] && len > 0 && (size_t)len < sizeof idl)
                snprintf(idl + len, sizeof idl - (size_t)len,
                         " · VBIOS %s", hw->gpu_vbios);
            info_line(n, x, y, w, idl);
            y++;
            used++;
        }

        if (suspended) {
            if (used < avail) {
                info_line(n, x, y, w,
                          " state suspended (D3cold) — nvidia-smi paused to preserve sleep");
                y++;
                used++;
            }
        } else if (!g_prefs.gpu_temp) {
            if (used < avail) {
                info_line(n, x, y, w,
                          " GPU telemetry polling off — enable \"GPU temp\" in Preferences (,)");
                y++;
                used++;
            }
        } else if (!hw->has_nvidia_smi && hw->gpu_temp < 0 &&
                   hw->gpu_vram_total_mb <= 0) {
            if (used < avail) {
                info_line(n, x, y, w,
                          " no NVIDIA dGPU detected (nvidia-smi unavailable)");
                y++;
                used++;
            }
        } else {
            /* Live pstate, PCIe link, thermal headroom, throttle reasons */
            if (used < avail) {
                char st[192], th[96];
                int len = snprintf(st, sizeof st, " pstate %s",
                                   hw->gpu_pstate[0] ? hw->gpu_pstate : "--");
                if (hw->gpu_pcie_gen > 0 && hw->gpu_pcie_width > 0 &&
                    len > 0 && (size_t)len < sizeof st) {
                    if (hw->gpu_pcie_gen_max > 0)
                        len += snprintf(st + len, sizeof st - (size_t)len,
                                        " · PCIe Gen%d/%d x%d",
                                        hw->gpu_pcie_gen, hw->gpu_pcie_gen_max,
                                        hw->gpu_pcie_width);
                    else
                        len += snprintf(st + len, sizeof st - (size_t)len,
                                        " · PCIe Gen%d x%d",
                                        hw->gpu_pcie_gen, hw->gpu_pcie_width);
                }
                if (hw->gpu_tlimit_c >= 0 && len > 0 && (size_t)len < sizeof st)
                    len += snprintf(st + len, sizeof st - (size_t)len,
                                    " · headroom %d °C", hw->gpu_tlimit_c);
                if (hw->gpu_pstate[0] && len > 0 && (size_t)len < sizeof st) {
                    hw_gpu_throttle_str(hw->gpu_throttle, th, sizeof th);
                    snprintf(st + len, sizeof st - (size_t)len,
                             " · throttle: %s", th);
                }
                info_line(n, x, y, w, st);
                y++;
                used++;
            }
            /* Clock ceilings, clock lock, video clock */
            if (used < avail) {
                char cl[192], gm[24], mm[24], vm[24];
                fmt_pos(gm, sizeof gm, " MHz", hw->gpu_mhz_max);
                fmt_pos(mm, sizeof mm, " MHz", hw->gpu_mem_mhz_max);
                fmt_pos(vm, sizeof vm, " MHz", hw->gpu_vid_mhz);
                int len;
                if (hw->gpu_clock_lock > 0)
                    len = snprintf(cl, sizeof cl,
                                   " clocks: gfx max %s (locked %d MHz)",
                                   gm, hw->gpu_clock_lock);
                else
                    len = snprintf(cl, sizeof cl,
                                   " clocks: gfx max %s (driver default)", gm);
                if (hw->gpu_mem_mhz_max > 0 && len > 0 &&
                    (size_t)len < sizeof cl)
                    len += snprintf(cl + len, sizeof cl - (size_t)len,
                                    " · mem max %s", mm);
                if (hw->gpu_vid_mhz > 0 && len > 0 && (size_t)len < sizeof cl)
                    snprintf(cl + len, sizeof cl - (size_t)len,
                             " · video %s", vm);
                info_line(n, x, y, w, cl);
                y++;
                used++;
            }
            /* ASUS WMI NV dynamic boost + temp target (always visible if not on TGP bar) */
            if (!tgp_suf_shown && used < avail) {
                char nv[160], nb[24], nt[24];
                if (hw->nv_boost > 0)
                    snprintf(nb, sizeof nb, "%d W", hw->nv_boost);
                else
                    snprintf(nb, sizeof nb, "--");
                if (hw->nv_temp >= 70)
                    snprintf(nt, sizeof nt, "%d °C", hw->nv_temp);
                else
                    snprintf(nt, sizeof nt, "--");
                int len = snprintf(nv, sizeof nv,
                                   " NV dynamic boost %s · temp target %s",
                                   nb, nt);
                if (hw->gpu_pwr_default_w > 0 && hw->gpu_pwr_max_w > 0 &&
                    len > 0 && (size_t)len < sizeof nv)
                    snprintf(nv + len, sizeof nv - (size_t)len,
                             " · TGP base %d W / max %d W",
                             hw->gpu_pwr_default_w, hw->gpu_pwr_max_w);
                info_line(n, x, y, w, nv);
                y++;
                used++;
            }
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 5. Compact legend when space remains */
    int rem = avail - used;
    if (rem >= 2) {
        if (show_seps) {
            dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1) {
            ui_putln(n, x, y, w,
                     " GPU/MEM = SM & VRAM bus util · NVENC/NVDEC = video enc/dec · TGP = enforced.power.limit",
                     pal->muted, false);
            y++;
            rem--;
        }
        if (rem >= 1) {
            ui_putln(n, x, y, w,
                     " headroom = °C below thermal target · polling pauses automatically while dGPU is suspended",
                     pal->muted, false);
        }
    }
}

static void detail_igpu(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool present = igpu_present(hw);
    bool has_soc = (hw->cpu_soc_mw >= 0 || telem_count(TS_CPU_SOC_MW) > 0);
    bool has_vcn = (hw->igpu_vcn_busy >= 0 || telem_count(TS_IGPU_VCN) > 0);
    bool has_vram = (hw->igpu_vram_used_mb >= 0 || telem_count(TS_IGPU_VRAM) > 0);
    bool has_gtt = (hw->igpu_gtt_used_mb >= 0 || telem_count(TS_IGPU_GTT) > 0);
    bool has_mem = (has_vram || has_gtt);
    bool has_bars = (hw->igpu_vram_total_mb > 0 && hw->igpu_vram_used_mb >= 0) ||
                    (hw->igpu_gtt_total_mb > 0 && hw->igpu_gtt_used_mb >= 0);

    const chartdef_t *tpwr[3];
    int ntp = 0;
    tpwr[ntp++] = &CD_IGPU_TPWR[0];
    tpwr[ntp++] = &CD_IGPU_TPWR[1];
    if (has_soc)
        tpwr[ntp++] = &CD_IGPU_TPWR[2];

    const chartdef_t *act[3];
    int na = 0;
    act[na++] = &CD_IGPU_ACT[0];
    if (has_vcn)
        act[na++] = &CD_IGPU_ACT[1];
    act[na++] = &CD_IGPU_ACT[2];

    const chartdef_t *mem[2];
    int nm = 0;
    if (has_vram)
        mem[nm++] = &CD_IGPU_MEM[0];
    if (has_gtt)
        mem[nm++] = &CD_IGPU_MEM[1];

    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 20);
    bool spaced = (avail >= 30);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Thermals & Power */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "thermals & power");
        y++;
        used++;
    }
    for (int i = 0; i < ntp && used < avail; i++, y++, used++) {
        const char *lab = tpwr[i]->label;
        if (hw->cpu_vendor == HW_CPU_INTEL) {
            if (tpwr[i]->sidx == TS_IGPU_MW)
                lab = "PKG PWR";
            else if (tpwr[i]->sidx == TS_CPU_SOC_MW)
                lab = "UNCORE";
        }
        stat_row(n, x, y, tpwr[i], tpwr[i]->sidx, lab, ce);
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Activity & Clocks */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "activity & clocks");
        y++;
        used++;
    }
    for (int i = 0; i < na && used < avail; i++, y++, used++)
        stat_row(n, x, y, act[i], act[i]->sidx, act[i]->label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 3. Memory (VRAM + GTT time-series stats + live capacity bars) */
    if (has_mem && used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "memory");
            y++;
            used++;
        }
        for (int i = 0; i < nm && used < avail; i++, y++, used++)
            stat_row(n, x, y, mem[i], mem[i]->sidx, mem[i]->label, ce);
        if (has_bars && avail - used >= 2) {
            if (hw->igpu_vram_total_mb > 0 && hw->igpu_vram_used_mb >= 0 &&
                used < avail) {
                draw_mem_bar(n, x, y, w, "VRAM", hw->igpu_vram_used_mb,
                             hw->igpu_vram_total_mb, pal);
                y++;
                used++;
            }
            if (hw->igpu_gtt_total_mb > 0 && hw->igpu_gtt_used_mb >= 0 &&
                used < avail) {
                draw_mem_bar(n, x, y, w, "GTT", hw->igpu_gtt_used_mb,
                             hw->igpu_gtt_total_mb, pal);
                y++;
                used++;
            }
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 4. Hardware & Clocks */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "hardware & clocks");
            y++;
            used++;
        }
        if (!present) {
            if (used < avail) {
                info_line(n, x, y, w,
                          hw->cpu_vendor == HW_CPU_INTEL
                              ? " no Intel iGPU detected (i915/xe DRM absent)"
                              : " no AMD iGPU detected (amdgpu hwmon/DRM absent)");
                y++;
                used++;
            }
        } else if (hw->igpu_drv == HW_IGPU_I915 || hw->igpu_drv == HW_IGPU_XE) {
            char l0[192], l1[280], mhzb[24];
            fmt_int(mhzb, sizeof mhzb, " MHz", hw->igpu_mhz);
            const char *drv = hw_igpu_drv_name(hw->igpu_drv);
            if (hw->igpu_mw >= 0)
                snprintf(l0, sizeof l0,
                         " driver %s · state %s · GT %s · power %.2f W",
                         drv, hw->igpu_pwr_state[0] ? hw->igpu_pwr_state : "--",
                         mhzb, hw->igpu_mw / 1000.0);
            else
                snprintf(l0, sizeof l0, " driver %s · state %s · GT %s",
                         drv, hw->igpu_pwr_state[0] ? hw->igpu_pwr_state : "--",
                         mhzb);
            if (used < avail) {
                info_line(n, x, y, w, l0);
                y++;
                used++;
            }
            if (hw->paths.igpu_card[0] && used < avail) {
                snprintf(l1, sizeof l1, " sysfs %s", hw->paths.igpu_card);
                info_line(n, x, y, w, l1);
                y++;
                used++;
            }
        } else {
            char l0[192], l1[192], vg[24], vn[24];
            fmt_int(vg, sizeof vg, " mV", hw->igpu_vddgfx_mv);
            fmt_int(vn, sizeof vn, " mV", hw->igpu_vddnb_mv);
            snprintf(l0, sizeof l0,
                     " VBIOS %s · state %s · DPM %s · vddgfx %s · vddnb %s",
                     hw->igpu_vbios[0] ? hw->igpu_vbios : "--",
                     hw->igpu_pwr_state[0] ? hw->igpu_pwr_state : "--",
                     hw->igpu_dpm_level[0] ? hw->igpu_dpm_level : "--",
                     vg, vn);
            if (used < avail) {
                info_line(n, x, y, w, l0);
                y++;
                used++;
            }

            char sc[40], mc[24], so[24], vc[24], dc[24];
            if (hw->igpu_dpm >= 0 && hw->igpu_dpm_n > 0)
                snprintf(sc, sizeof sc, "sclk DPM %d/%d @ %d MHz",
                         hw->igpu_dpm + 1, hw->igpu_dpm_n, hw->igpu_dpm_mhz);
            else if (hw->igpu_mhz > 0)
                snprintf(sc, sizeof sc, "sclk %d MHz", hw->igpu_mhz);
            else
                snprintf(sc, sizeof sc, "sclk --");
            fmt_pos(mc, sizeof mc, " MHz", hw->igpu_mclk_mhz);
            fmt_pos(so, sizeof so, " MHz", hw->igpu_socclk_mhz);
            fmt_pos(vc, sizeof vc, " MHz", hw->igpu_vclk_mhz);
            fmt_pos(dc, sizeof dc, " MHz", hw->igpu_dclk_mhz);
            snprintf(l1, sizeof l1,
                     " %s · mclk %s · socclk %s · vclk %s · dclk %s",
                     sc, mc, so, vc, dc);
            if (used < avail) {
                info_line(n, x, y, w, l1);
                y++;
                used++;
            }
        }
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
            dt_sep(n, x, y, w, "notes");
            y++;
            used++;
            rem--;
        }
        if (rem >= 1) {
            const char *n0;
            if (hw->cpu_vendor == HW_CPU_INTEL) {
                if (hw->igpu_drv == HW_IGPU_XE)
                    n0 = " Intel xe iGPU = DRM tile0/gt0/freq0/act_freq · PKG PWR = intel-rapl energy_uj";
                else if (hw->igpu_drv == HW_IGPU_I915)
                    n0 = " Intel i915 iGPU = DRM gt_act_freq_mhz · PKG PWR = intel-rapl energy_uj";
                else
                    n0 = " Intel iGPU absent (i915/xe DRM not found) · PKG PWR = intel-rapl energy_uj";
            } else if (hw->cpu_pkg_mw >= 0) {
                n0 = " APU PPT = ryzen_smu SOCKET_POWER (CPU+iGPU+SoC) · SOC+IGPU = VDDCR_SOC rail";
            } else {
                n0 = " APU PPT = amdgpu power1_input (whole APU: CPU + iGPU; no iGPU-only watt rail)";
            }
            ui_putln(n, x, y, w, n0, pal->muted, false);
            y++;
            rem--;
        }
        if (rem >= 1) {
            ui_putln(n, x, y, w,
                     hw->cpu_vendor == HW_CPU_INTEL
                         ? " i915/xe sysfs omits busy % and UMA VRAM without root PMU; unavailable fields stay --"
                         : " VRAM = dedicated UMA carve-out · GTT = shared system RAM · VCN = video decode/encode",
                     pal->muted, false);
        }
    }
}

static void fmt_mb_smart(char *out, size_t n, int mb)
{
    if (mb < 0)
        snprintf(out, n, "--");
    else if (mb >= 1024)
        snprintf(out, n, "%.1f GB", mb / 1024.0);
    else
        snprintf(out, n, "%d MB", mb);
}

static void detail_ram(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool has_swap = (hw->swap_total_mb > 0 || telem_count(TS_SWAP_USED) > 0);
    bool has_therm = (hw->ram_temp_n > 0 || telem_count(TS_RAM_TEMP) > 0);
    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 20);
    bool spaced = (avail >= 28);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Capacity & Pressure */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "capacity & pressure");
        y++;
        used++;
    }
    if (used < avail) {
        stat_row(n, x, y, &CD_RAM_CAP[0], CD_RAM_CAP[0].sidx,
                 CD_RAM_CAP[0].label, ce);
        y++;
        used++;
    }
    if (has_swap && used < avail) {
        stat_row(n, x, y, &CD_RAM_CAP[1], CD_RAM_CAP[1].sidx,
                 CD_RAM_CAP[1].label, ce);
        y++;
        used++;
    }
    if (used < avail) {
        stat_row(n, x, y, &CD_RAM_CAP[2], CD_RAM_CAP[2].sidx,
                 CD_RAM_CAP[2].label, ce);
        y++;
        used++;
    }
    if (hw->mem_total_mb > 0 && hw->mem_used_mb >= 0 && used < avail) {
        char suf[96] = "";
        int len = 0;
        if (hw->mem_avail_mb >= 0)
            len += snprintf(suf + len, sizeof suf - (size_t)len,
                            "avail %d MB", hw->mem_avail_mb);
        if (hw->mem_cached_mb >= 0 && len < (int)sizeof suf - 1)
            snprintf(suf + len, sizeof suf - (size_t)len,
                     "%scache %d MB", len ? " · " : "", hw->mem_cached_mb);
        draw_mem_bar_suf(n, x, y, w, "RAM", hw->mem_used_mb,
                         hw->mem_total_mb, suf, pal);
        y++;
        used++;
    }
    if (hw->swap_total_mb > 0 && hw->swap_used_mb >= 0 && used < avail) {
        char suf[96] = "";
        if (hw->zram_total_mb > 0) {
            if (hw->zram_orig_mb > 0 && hw->zram_compr_mb > 0)
                snprintf(suf, sizeof suf, "zram %s %d -> %d MB (%.1fx)",
                         hw->zram_algo[0] ? hw->zram_algo : "on",
                         hw->zram_orig_mb, hw->zram_compr_mb,
                         (double)hw->zram_orig_mb / (double)hw->zram_compr_mb);
            else
                snprintf(suf, sizeof suf, "zram %s (%d MB cap)",
                         hw->zram_algo[0] ? hw->zram_algo : "on",
                         hw->zram_total_mb);
        }
        draw_mem_bar_suf(n, x, y, w, "SWAP", hw->swap_used_mb,
                         hw->swap_total_mb, suf[0] ? suf : NULL, pal);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Memory Breakdown */
    if ((hw->mem_cached_mb >= 0 || hw->mem_slab_mb >= 0 || hw->mem_shmem_mb >= 0) &&
        used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "breakdown");
            y++;
            used++;
        }
        if (used < avail) {
            char us[20], ca[20], sl[20], sh[20], bf[20], di[24], bl[192];
            fmt_mb_smart(us, sizeof us, hw->mem_used_mb);
            fmt_mb_smart(ca, sizeof ca, hw->mem_cached_mb);
            fmt_mb_smart(sl, sizeof sl, hw->mem_slab_mb);
            fmt_mb_smart(sh, sizeof sh, hw->mem_shmem_mb);
            fmt_mb_smart(bf, sizeof bf, hw->mem_buffers_mb);
            if (hw->mem_dirty_kb >= 1024)
                snprintf(di, sizeof di, "%.1f MB", hw->mem_dirty_kb / 1024.0);
            else if (hw->mem_dirty_kb >= 0)
                snprintf(di, sizeof di, "%d kB", hw->mem_dirty_kb);
            else
                snprintf(di, sizeof di, "--");
            snprintf(bl, sizeof bl,
                     " used %s · page cache %s · slab %s · shmem %s · buffers %s · dirty %s",
                     us, ca, sl, sh, bf, di);
            info_line(n, x, y, w, bl);
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Module Thermals (spd5118) */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "module thermals");
            y++;
            used++;
        }
        if (has_therm && used < avail) {
            stat_row(n, x, y, &CD_RAM_THERM[0], CD_RAM_THERM[0].sidx,
                     CD_RAM_THERM[0].label, ce);
            y++;
            used++;
        }
        if (used < avail) {
            if (hw->ram_temp_n > 0) {
                char ml[192];
                int len = 0;
                for (int i = 0; i < hw->ram_temp_n && len < (int)sizeof ml - 1; i++) {
                    double tc = hw->ram_temp_mc[i] > 0
                                    ? hw->ram_temp_mc[i] / 1000.0
                                    : (double)hw->ram_temp[i];
                    len += snprintf(ml + len, sizeof ml - (size_t)len,
                                    "%sDIMM%d %.1f °C%s",
                                    i ? " · " : " ", i + 1, tc,
                                    (hw->ram_alarm & (1 << i)) ? " (!)" : "");
                }
                if (hw->ram_thresh_max > 0 && hw->ram_thresh_crit > 0 &&
                    len < (int)sizeof ml - 1)
                    len += snprintf(ml + len, sizeof ml - (size_t)len,
                                    " · limits max %d °C / crit %d °C",
                                    hw->ram_thresh_max, hw->ram_thresh_crit);
                if (len < (int)sizeof ml - 1)
                    snprintf(ml + len, sizeof ml - (size_t)len,
                             " · %s", hw->ram_alarm ? "ALARM over max" : "status OK");
                ui_putln(n, x, y, w, ml,
                         hw->ram_alarm ? pal->err : pal->text,
                         hw->ram_alarm != 0);
            } else {
                info_line(n, x, y, w,
                          " no spd5118 module temperature sensors detected");
            }
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 4. Notes */
    int rem = avail - used;
    if (rem >= 2) {
        if (show_seps) {
            dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1)
            ui_putln(n, x, y, w,
                     " used = MemTotal - MemAvailable · swap = swap/zram · PSI = 10 s memory stall % · DIMMs = spd5118",
                     pal->muted, false);
    }
}

static void draw_mount_row(struct ncplane *n, int x, int y, int w,
                           const hw_state_t *hw, int i, const palette_t *pal)
{
    long tot = hw->mnt_total_mb[i], used = hw->mnt_used_mb[i];
    long avail = hw->mnt_avail_mb[i];
    long basis = (used + avail) > 0 ? used + avail : tot;
    int pct = basis > 0 ? (int)((used * 100 + basis - 1) / basis) : 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    char sz[28];
    if (tot >= 1024)
        snprintf(sz, sizeof sz, "%4.0f/%4.0f GB", used / 1024.0, tot / 1024.0);
    else
        snprintf(sz, sizeof sz, "%4ld/%4ld MB", used, tot);

    const char *dev = hw->mnt[i].dev;
    if (strncmp(dev, "/dev/", 5) == 0)
        dev += 5;
    char left[64], pctb[12];
    snprintf(left, sizeof left, " %-14.14s %-6.6s %-12.12s %s",
             hw->mnt[i].point, hw->mnt[i].fs, dev, sz);
    snprintf(pctb, sizeof pctb, "%3d%%", pct);
    ui_putln(n, x, y, 50, left, pal->text, false);
    if (w >= 56)
        ui_putln(n, x + 51, y, 5, pctb, zone_color(ZN_UTIL, pct, pal), true);
    int bar_x = x + 57;
    int bar_w = w - 58;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8)
        draw_util_bar(n, bar_x, y, bar_w, pct, pal);
}

static void detail_disk(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool has_nvme = (hw->nvme_temp_n > 0 || telem_count(TS_NVME_TEMP) > 0);
    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 20);
    bool spaced = (avail >= 30);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Throughput & IO Pressure */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "throughput & pressure");
        y++;
        used++;
    }
    for (int i = 0; i < (int)CD_COUNT(CD_DISK_IO) && used < avail; i++, y++, used++)
        stat_row(n, x, y, &CD_DISK_IO[i], CD_DISK_IO[i].sidx,
                 CD_DISK_IO[i].label, ce);
    if (hw->disk_rd_sectors >= 0 && hw->disk_wr_sectors >= 0 && used < avail) {
        char rb[24], wb[24], tot[128];
        hw_fmt_bytes(rb, sizeof rb, hw->disk_rd_sectors * 512LL);
        hw_fmt_bytes(wb, sizeof wb, hw->disk_wr_sectors * 512LL);
        snprintf(tot, sizeof tot, " since boot: read %s · write %s", rb, wb);
        ui_putln(n, x, y, w, tot, pal->muted, false);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Drives & Thermals */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "drives & thermals");
            y++;
            used++;
        }
        if (has_nvme && used < avail) {
            stat_row(n, x, y, &CD_DISK_THERM[0], CD_DISK_THERM[0].sidx,
                     CD_DISK_THERM[0].label, ce);
            y++;
            used++;
        }
        if (hw->nvme_temp_n > 0) {
            for (int i = 0; i < hw->nvme_temp_n && used < avail; i++, y++, used++) {
                char dl[192], meta[80] = "", sbuf[80] = "";
                double tc = hw->nvme_temp_mc[i] > 0
                                ? hw->nvme_temp_mc[i] / 1000.0
                                : (double)hw->nvme_temp[i];
                if (hw->nvme_size_gb[i] > 0 && hw->nvme_sched[i][0])
                    snprintf(meta, sizeof meta, " (%d GB · %s)",
                             hw->nvme_size_gb[i], hw->nvme_sched[i]);
                else if (hw->nvme_size_gb[i] > 0)
                    snprintf(meta, sizeof meta, " (%d GB)", hw->nvme_size_gb[i]);
                else if (hw->nvme_sched[i][0])
                    snprintf(meta, sizeof meta, " (%s)", hw->nvme_sched[i]);

                int sl = snprintf(sbuf, sizeof sbuf, "comp %.1f °C", tc);
                if (hw->nvme_s1[i] > 0 && sl < (int)sizeof sbuf - 1)
                    sl += snprintf(sbuf + sl, sizeof sbuf - (size_t)sl,
                                   " · S1 %d °C", hw->nvme_s1[i]);
                if (hw->nvme_s2[i] > 0 && sl < (int)sizeof sbuf - 1)
                    sl += snprintf(sbuf + sl, sizeof sbuf - (size_t)sl,
                                   " · S2 %d °C", hw->nvme_s2[i]);
                if (hw->nvme_max_c[i] > 0 && sl < (int)sizeof sbuf - 1)
                    snprintf(sbuf + sl, sizeof sbuf - (size_t)sl,
                             " (max %d °C)", hw->nvme_max_c[i]);

                snprintf(dl, sizeof dl, " nvme%d  %s%s  ·  %s",
                         i, hw->nvme_model[i][0] ? hw->nvme_model[i] : "NVMe drive",
                         meta, sbuf);
                info_line(n, x, y, w, dl);
            }
        } else if (used < avail) {
            info_line(n, x, y, w, " no NVMe thermal sensors detected");
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Filesystems */
    if (hw->mnt_n > 0 && used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "filesystems");
            y++;
            used++;
        }
        for (int i = 0; i < hw->mnt_n && used < avail; i++, y++, used++)
            draw_mount_row(n, x, y, w, hw, i, pal);
        if (hw->mnt_dupes > 0 && used < avail) {
            char dl[128];
            snprintf(dl, sizeof dl,
                     " %d more mount%s of an already-listed device share its space",
                     hw->mnt_dupes, hw->mnt_dupes == 1 ? "" : "s");
            ui_putln(n, x, y, w, dl, pal->muted, false);
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 4. Notes */
    int rem = avail - used;
    if (rem >= 2) {
        if (show_seps) {
            dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1)
            ui_putln(n, x, y, w,
                     " throughput = whole-disk /proc/diskstats · NVMe = composite + S1/S2 sensors · df-basis Use%",
                     pal->muted, false);
    }
}

static void detail_net(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool has_wifi = (hw->wifi_link_pct >= 0 || telem_count(TS_WIFI_LINK) > 0);
    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 20);
    bool spaced = (avail >= 28);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Throughput & Link */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "throughput & link");
        y++;
        used++;
    }
    for (int i = 0; i < (has_wifi ? 3 : 2) && used < avail; i++, y++, used++)
        stat_row(n, x, y, &CD_NET_DET[i], CD_NET_DET[i].sidx,
                 CD_NET_DET[i].label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Interfaces Table */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "interfaces");
            y++;
            used++;
        }
        if (hw->net_n == 0) {
            if (used < avail) {
                info_line(n, x, y, w,
                          " no counted interfaces (lo/veth/docker/vpn excluded)");
                y++;
                used++;
            }
        } else {
            if (used < avail) {
                ui_putln(n, x, y, w,
                         " IFACE      STATE  TYPE   LINK              MTU    RX TOTAL    TX TOTAL   ERR / DROP",
                         pal->muted, false);
                y++;
                used++;
            }
            for (int i = 0; i < hw->net_n && used < avail; i++, y++, used++) {
                char rb[16], tb[16], lnk[36], mtu[16], ed[72];
                hw_fmt_bytes(rb, sizeof rb, hw->net_rx[i]);
                hw_fmt_bytes(tb, sizeof tb, hw->net_tx[i]);
                if (hw->net_is_wifi[i] && hw->wifi_link_pct >= 0 &&
                    strcmp(hw->net_if[i], hw->wifi_if) == 0) {
                    if (hw->wifi_level_dbm < 0)
                        snprintf(lnk, sizeof lnk, "%d%% (%d dBm)",
                                 hw->wifi_link_pct, hw->wifi_level_dbm);
                    else
                        snprintf(lnk, sizeof lnk, "%d%%", hw->wifi_link_pct);
                } else if (hw->net_speed[i] > 0) {
                    snprintf(lnk, sizeof lnk, "%d Mb/s", hw->net_speed[i]);
                } else {
                    snprintf(lnk, sizeof lnk, "--");
                }
                if (hw->net_mtu[i] > 0)
                    snprintf(mtu, sizeof mtu, "%d", hw->net_mtu[i]);
                else
                    snprintf(mtu, sizeof mtu, "--");
                long long errs = (hw->net_rx_err[i] > 0 ? hw->net_rx_err[i] : 0) +
                                 (hw->net_tx_err[i] > 0 ? hw->net_tx_err[i] : 0);
                if (hw->net_rx_drop[i] >= 0 && hw->net_tx_drop[i] >= 0)
                    snprintf(ed, sizeof ed, "%lld err · %lld/%lld",
                             errs, hw->net_rx_drop[i], hw->net_tx_drop[i]);
                else
                    snprintf(ed, sizeof ed, "--");

                char pre[16], mid[160];
                snprintf(pre, sizeof pre, " %-10.10s ", hw->net_if[i]);
                ui_putln(n, x, y, 12, pre, pal->text, hw->net_up[i]);
                ui_putln(n, x + 12, y, 6, hw->net_up[i] ? "up  " : "down",
                         hw->net_up[i] ? pal->ok : pal->muted, hw->net_up[i]);
                snprintf(mid, sizeof mid, " %-6s %-15.15s %5s  %10s  %10s   %.71s",
                         hw->net_is_wifi[i] ? "wifi" : "eth",
                         lnk, mtu, rb, tb, ed);
                ui_putln(n, x + 18, y, w - 18, mid, pal->text, false);
            }
            if (hw->net_rx_tot >= 0 && hw->net_tx_tot >= 0 && used < avail) {
                char rb[20], tb[20], tot[128];
                hw_fmt_bytes(rb, sizeof rb, hw->net_rx_tot);
                hw_fmt_bytes(tb, sizeof tb, hw->net_tx_tot);
                snprintf(tot, sizeof tot,
                         " total across counted interfaces: rx %s · tx %s", rb, tb);
                ui_putln(n, x, y, w, tot, pal->muted, false);
                y++;
                used++;
            }
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Notes */
    int rem = avail - used;
    if (rem >= 2) {
        if (show_seps) {
            dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1)
            ui_putln(n, x, y, w,
                     " counted physical interfaces only (lo/veth/docker/bridge/vpn excluded) · drop = rx/tx dropped",
                     pal->muted, false);
    }
}

static void draw_zone_bar(struct ncplane *n, int x, int y, int bw,
                          int pct, uint32_t fg, const palette_t *pal)
{
    if (bw < 2)
        return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int fill = (pct * bw + 50) / 100;
    if (pct > 0 && fill == 0)
        fill = 1;
    if (fill > bw)
        fill = bw;
    char fb[128], eb[128];
    size_t fw = 0, ew = 0;
    for (int i = 0; i < fill && fw + 4 < sizeof fb; i++) {
        fb[fw++] = (char)0xE2;
        fb[fw++] = (char)0x96;
        fb[fw++] = (char)0x88;
    }
    fb[fw] = '\0';
    for (int i = fill; i < bw && ew + 4 < sizeof eb; i++) {
        eb[ew++] = (char)0xE2;
        eb[ew++] = (char)0x96;
        eb[ew++] = (char)0x91;
    }
    eb[ew] = '\0';
    if (fill > 0)
        ui_putln(n, x, y, fill, fb, fg, false);
    if (fill < bw)
        ui_putln(n, x + fill, y, bw - fill, eb, pal->border, false);
}

static void draw_therm_row(struct ncplane *n, int x, int y, int w,
                           const char *label, double temp_c, const char *note,
                           const palette_t *pal)
{
    char lb[16], tb[16];
    snprintf(lb, sizeof lb, " %-10.10s", label);
    ui_putln(n, x, y, 11, lb, pal->text, false);
    if (temp_c > 0) {
        snprintf(tb, sizeof tb, "%5.1f °C", temp_c);
        uint32_t col = zone_color(ZN_TEMP, temp_c, pal);
        ui_putln(n, x + 12, y, 10, tb, col, true);
        int bar_x = x + 22;
        int bar_w = w >= 60 ? 20 : (w - 24 > 8 ? w - 24 : 0);
        if (bar_w >= 8) {
            int pct = (int)(temp_c + 0.5);
            draw_zone_bar(n, bar_x, y, bar_w, pct, col, pal);
            int nx = bar_x + bar_w + 2;
            int nw = x + w - nx;
            if (note && note[0] && nw >= 12)
                ui_putln(n, nx, y, nw, note, pal->muted, false);
        }
    } else {
        ui_putln(n, x + 12, y, 10, "   -- °C", pal->muted, false);
        if (note && note[0] && w > 24)
            ui_putln(n, x + 22, y, w - 22, note, pal->muted, false);
    }
}

static void draw_curve_row(struct ncplane *n, int x, int y, int w,
                           const char *tag, bool on, const fan_curve_t *fc,
                           int cur_temp_c, const palette_t *pal)
{
    char hdr[24];
    snprintf(hdr, sizeof hdr, " %-3s [%s] ", tag, on ? "on " : "off");
    ui_putln(n, x, y, 11, hdr, on ? pal->ok : pal->muted, on);
    int cx = x + 11;
    int end = x + w;
    int active = -1;
    int npts = fc->n < FAN_POINTS ? fc->n : FAN_POINTS;
    if (cur_temp_c > 0) {
        for (int i = 0; i < npts; i++) {
            if (cur_temp_c >= fc->temp_c[i])
                active = i;
        }
    }
    for (int i = 0; i < npts && cx + 8 <= end; i++) {
        int pct = fan_pwm_to_pct(fc->pwm[i]);
        char cell[16];
        snprintf(cell, sizeof cell, "%3d°:%3d%%", fc->temp_c[i], pct);
        int cw = utf_cells(cell);
        bool hi = (i == active);
        ui_putln(n, cx, y, cw + 1, cell,
                 hi ? pal->accent : (on ? pal->text : pal->muted), hi);
        cx += cw + 2;
    }
}

static void detail_thermal(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 20);
    bool spaced = (avail >= 30);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Fans */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "fans");
        y++;
        used++;
    }
    for (int i = 0; i < (int)CD_COUNT(CD_THERM_FANS) && used < avail; i++, y++, used++)
        stat_row(n, x, y, &CD_THERM_FANS[i], CD_THERM_FANS[i].sidx,
                 CD_THERM_FANS[i].label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Whole-Machine Thermal Overview */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "thermal overview");
            y++;
            used++;
        }
        /* CPU Package / Tctl */
        if (used < avail) {
            double ct = hw->cpu_temp_mc > 0 ? hw->cpu_temp_mc / 1000.0
                                            : (double)hw->cpu_temp;
            char cn[96] = "";
            int len = 0;
            if (hw->cpu_temp_lim > 0)
                len += snprintf(cn + len, sizeof cn - (size_t)len,
                                "limit %d °C", hw->cpu_temp_lim);
            else if (hw->cpu_tjmax_c > 0)
                len += snprintf(cn + len, sizeof cn - (size_t)len,
                                "TjMax %d °C", hw->cpu_tjmax_c);
            if (hw->cpu_temp_ccd1 > 0 && len < (int)sizeof cn - 1) {
                double c1 = hw->cpu_temp_ccd1_mc > 0
                                ? hw->cpu_temp_ccd1_mc / 1000.0
                                : (double)hw->cpu_temp_ccd1;
                len += snprintf(cn + len, sizeof cn - (size_t)len,
                                "%sCCD1 %.1f°", len ? " · " : "", c1);
            }
            if (hw->cpu_temp_ccd2 > 0 && len < (int)sizeof cn - 1) {
                double c2 = hw->cpu_temp_ccd2_mc > 0
                                ? hw->cpu_temp_ccd2_mc / 1000.0
                                : (double)hw->cpu_temp_ccd2;
                snprintf(cn + len, sizeof cn - (size_t)len,
                         "%sCCD2 %.1f°", len ? " · " : "", c2);
            }
            draw_therm_row(n, x, y, w,
                           hw->cpu_temp_src == HW_TEMP_CORETEMP ? "CPU Package" : "CPU Tctl",
                           ct, cn, pal);
            y++;
            used++;
        }
        /* dGPU core */
        if (used < avail) {
            double gt = hw->gpu_temp_mc > 0 ? hw->gpu_temp_mc / 1000.0
                                            : (double)hw->gpu_temp;
            char gn[96] = "";
            if (gpu_is_suspended(hw)) {
                snprintf(gn, sizeof gn, "suspended (D3cold)");
            } else if (!g_prefs.gpu_temp) {
                snprintf(gn, sizeof gn, "polling off");
            } else if (!hw->has_nvidia_smi && gt <= 0) {
                snprintf(gn, sizeof gn, "no NVIDIA dGPU");
            } else {
                int len = 0;
                if (hw->gpu_tlimit_c >= 0)
                    len += snprintf(gn + len, sizeof gn - (size_t)len,
                                    "headroom %d °C", hw->gpu_tlimit_c);
                if (hw->nv_temp >= 70 && len < (int)sizeof gn - 1)
                    snprintf(gn + len, sizeof gn - (size_t)len,
                             "%starget %d °C", len ? " · " : "", hw->nv_temp);
            }
            draw_therm_row(n, x, y, w, "GPU core", gt, gn, pal);
            y++;
            used++;
        }
        /* iGPU edge */
        if (igpu_present(hw) && used < avail) {
            char in[64] = "";
            int len = 0;
            if (hw->igpu_pwr_state[0])
                len += snprintf(in + len, sizeof in - (size_t)len, "%s",
                                hw->igpu_pwr_state);
            if (hw->igpu_dpm_level[0] && len < (int)sizeof in - 1)
                snprintf(in + len, sizeof in - (size_t)len, "%sDPM %s",
                         len ? " · " : "", hw->igpu_dpm_level);
            draw_therm_row(n, x, y, w, "iGPU edge", (double)hw->igpu_temp,
                           in, pal);
            y++;
            used++;
        }
        /* RAM DIMMs */
        if (hw->ram_temp_n > 0 && used < avail) {
            double rhot = -1;
            char rn[96] = "";
            int len = 0;
            for (int i = 0; i < hw->ram_temp_n; i++) {
                double tc = hw->ram_temp_mc[i] > 0 ? hw->ram_temp_mc[i] / 1000.0
                                                   : (double)hw->ram_temp[i];
                if (tc > rhot)
                    rhot = tc;
                if (len < (int)sizeof rn - 1)
                    len += snprintf(rn + len, sizeof rn - (size_t)len,
                                    "%s%.1f°", i ? " / " : "", tc);
            }
            if (hw->ram_thresh_max > 0 && len < (int)sizeof rn - 1)
                snprintf(rn + len, sizeof rn - (size_t)len, " · max %d °C%s",
                         hw->ram_thresh_max, hw->ram_alarm ? " (!)" : "");
            draw_therm_row(n, x, y, w, "RAM DIMMs", rhot, rn, pal);
            y++;
            used++;
        }
        /* NVMe drives */
        if (hw->nvme_temp_n > 0 && used < avail) {
            double nhot = -1;
            char nn[96] = "";
            int len = 0;
            for (int i = 0; i < hw->nvme_temp_n; i++) {
                double tc = hw->nvme_temp_mc[i] > 0
                                ? hw->nvme_temp_mc[i] / 1000.0
                                : (double)hw->nvme_temp[i];
                if (tc > nhot)
                    nhot = tc;
                if (hw->nvme_sensor_max[i] > nhot)
                    nhot = hw->nvme_sensor_max[i];
                if (len < (int)sizeof nn - 1)
                    len += snprintf(nn + len, sizeof nn - (size_t)len,
                                    "%snvme%d %.1f°", i ? " · " : "", i, tc);
            }
            draw_therm_row(n, x, y, w, "NVMe", nhot, nn, pal);
            y++;
            used++;
        }
        /* ACPI thermal zone */
        if (hw->acpi_temp_mc > 0 && used < avail) {
            draw_therm_row(n, x, y, w, "ACPI TZ", hw->acpi_temp_mc / 1000.0,
                           "chassis / platform sensor", pal);
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Active Fan Curves (read-only) */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "active fan curves (read-only — edit in 2 Fans)");
            y++;
            used++;
        }
        if (hw->has_fan_curve) {
            if (used < avail) {
                draw_curve_row(n, x, y, w, "CPU", hw->fan_cpu_on, &hw->fan_cpu,
                               hw->cpu_temp, pal);
                y++;
                used++;
            }
            if (used < avail) {
                draw_curve_row(n, x, y, w, "GPU", hw->fan_gpu_on, &hw->fan_gpu,
                               hw->gpu_temp, pal);
                y++;
                used++;
            }
        }
        if (used < avail) {
            char st[144];
            int len = snprintf(st, sizeof st,
                               " profile %s · custom curves: cpu %s · gpu %s",
                               hw_profile_name(hw->profile),
                               hw->fan_cpu_on ? "on" : "off",
                               hw->fan_gpu_on ? "on" : "off");
            if (hw->fan_staged && len > 0 && (size_t)len < sizeof st)
                snprintf(st + len, sizeof st - (size_t)len,
                         " · edits staged (Write pending)");
            ui_putln(n, x, y, w, st, pal->muted, false);
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 4. Notes */
    int rem = avail - used;
    if (rem >= 2) {
        if (show_seps) {
            dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1)
            ui_putln(n, x, y, w,
                     " thermal bars scale 0-100 °C · highlighted point = active temp bracket · edit curves in 2 Fans",
                     pal->muted, false);
    }
}

static void draw_wh_bar(struct ncplane *n, int x, int y, int w,
                        const char *tag, int now_mwh, int full_mwh,
                        const char *suf, const palette_t *pal)
{
    if (full_mwh <= 0 || now_mwh < 0 || w < 26)
        return;
    int pct = (int)(((long long)now_mwh * 100LL + full_mwh / 2) / full_mwh);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    char left[40], pctb[12];
    snprintf(left, sizeof left, " %-4s %5.1f / %5.1f Wh", tag,
             now_mwh / 1000.0, full_mwh / 1000.0);
    snprintf(pctb, sizeof pctb, "%3d%%", pct);
    uint32_t col = zone_color(ZN_CHARGE, pct, pal);
    ui_putln(n, x, y, 23, left, pal->text, false);
    ui_putln(n, x + 24, y, 5, pctb, col, true);
    int bar_x = x + 30;
    int bar_w = w - 31;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8) {
        draw_zone_bar(n, bar_x, y, bar_w, pct, col, pal);
        if (suf && suf[0]) {
            int sx = bar_x + bar_w + 2;
            int sw = x + w - sx;
            if (sw >= 18)
                ui_putln(n, sx, y, sw, suf, pal->muted, false);
        }
    }
}

static void detail_power(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    dt_cols(x, w, ce);

    bool show_pd = (hw->pd_n > 0);
    bool show_stats = (avail >= 16);
    bool show_seps = (avail >= 20);
    bool spaced = (avail >= 28);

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
        info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Battery & Adapters */
    if (show_seps && used < avail) {
        dt_sep(n, x, y, w, "battery & adapters");
        y++;
        used++;
    }
    for (int i = 0; i < (show_pd ? 3 : 2) && used < avail; i++, y++, used++)
        stat_row(n, x, y, &CD_POWER_DET[i], CD_POWER_DET[i].sidx,
                 CD_POWER_DET[i].label, ce);

    if (hw->bat_full_mwh > 0 && hw->bat_now_mwh >= 0 && used < avail) {
        char suf[96], bl[16], eb[24];
        fmt_pos(bl, sizeof bl, "%", hw->bat_limit);
        int eta = hw->bat_mw_known
                      ? hw_bat_eta_min(hw->bat_now_mwh, hw->bat_full_mwh,
                                       hw->bat_mw, hw->bat_limit)
                      : -1;
        int len = snprintf(suf, sizeof suf, "%s · %s · limit %s",
                           hw->bat_status[0] ? hw->bat_status : "--",
                           hw->ac_online ? "on AC" : "on battery", bl);
        if (eta > 0 && len > 0 && (size_t)len < sizeof suf) {
            fmt_eta_short(eb, sizeof eb, eta);
            snprintf(suf + len, sizeof suf - (size_t)len, " · %s %s",
                     eb, hw->bat_mw > 0 ? "to empty" : "to limit");
        }
        draw_wh_bar(n, x, y, w, "BAT", hw->bat_now_mwh, hw->bat_full_mwh,
                    suf, pal);
        y++;
        used++;
    }
    if (hw->bat_design_mwh > 0 && hw->bat_full_mwh > 0 && used < avail) {
        char suf[96];
        int len = snprintf(suf, sizeof suf, "design %.1f Wh",
                           hw->bat_design_mwh / 1000.0);
        if (hw->bat_tech[0] && len > 0 && (size_t)len < sizeof suf)
            len += snprintf(suf + len, sizeof suf - (size_t)len, " · %s",
                            hw->bat_tech);
        if (hw->bat_model[0] && len > 0 && (size_t)len < sizeof suf)
            len += snprintf(suf + len, sizeof suf - (size_t)len, " (%s)",
                            hw->bat_model);
        if (hw->bat_cycles > 0 && len > 0 && (size_t)len < sizeof suf)
            snprintf(suf + len, sizeof suf - (size_t)len, " · %d cycles",
                     hw->bat_cycles);
        draw_wh_bar(n, x, y, w, "HLTH", hw->bat_full_mwh, hw->bat_design_mwh,
                    suf, pal);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Electrical & System Rails */
    if (used < avail) {
        if (show_seps && used < avail) {
            dt_sep(n, x, y, w, "electrical & rails");
            y++;
            used++;
        }
        /* Electrical voltage / current / health */
        if (used < avail) {
            char el[176], bl[16], hp[32];
            fmt_pos(bl, sizeof bl, "%", hw->bat_limit);
            if (hw->bat_health >= 0)
                snprintf(hp, sizeof hp, "%d%%", hw->bat_health);
            else
                snprintf(hp, sizeof hp, "--");
            if (hw->bat_v_mv > 0 && hw->bat_a_ma >= 0)
                snprintf(el, sizeof el,
                         " battery: %.2f V · %.2f A · %s · health %s · limit %s",
                         hw->bat_v_mv / 1000.0, hw->bat_a_ma / 1000.0,
                         hw->bat_status[0] ? hw->bat_status : "--", hp, bl);
            else
                snprintf(el, sizeof el,
                         " battery: %s · %s · health %s · limit %s",
                         hw->bat_status[0] ? hw->bat_status : "--",
                         hw->ac_online ? "on AC" : "on battery", hp, bl);
            info_line(n, x, y, w, el);
            y++;
            used++;
        }
        /* Whole-system silicon draw (APU PPT + dGPU) + active PPT limits */
        if (used < avail) {
            int apu = hw_apu_ppt_mw(hw);
            int dgpu = hw->gpu_mw;
            char sl[192];
            int len = snprintf(sl, sizeof sl, " silicon draw: ");
            const char *ptag = hw->cpu_vendor == HW_CPU_INTEL ? "PKG" : "APU";
            if (apu >= 0 && dgpu >= 0)
                len += snprintf(sl + len, sizeof sl - (size_t)len,
                                "%s %.1f W + dGPU %.1f W = %.1f W",
                                ptag, apu / 1000.0, dgpu / 1000.0,
                                (apu + dgpu) / 1000.0);
            else if (apu >= 0)
                len += snprintf(sl + len, sizeof sl - (size_t)len,
                                "%s %.1f W%s", ptag, apu / 1000.0,
                                gpu_is_suspended(hw) ? " (dGPU sleeping)" : "");
            else if (dgpu >= 0)
                len += snprintf(sl + len, sizeof sl - (size_t)len,
                                "dGPU %.1f W", dgpu / 1000.0);
            else
                len += snprintf(sl + len, sizeof sl - (size_t)len, "--");

            if (len < (int)sizeof sl - 1)
                len += snprintf(sl + len, sizeof sl - (size_t)len,
                                " · profile %s", hw_profile_name(hw->profile));
            if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3) &&
                len < (int)sizeof sl - 1) {
                if (hw->pl_n == 2)
                    snprintf(sl + len, sizeof sl - (size_t)len,
                             " · PL %d/%d W", hw->pl1, hw->pl2);
                else
                    snprintf(sl + len, sizeof sl - (size_t)len,
                             " · PL %d/%d/%d W", hw->pl1, hw->pl2, hw->pl3);
            }
            info_line(n, x, y, w, sl);
            y++;
            used++;
        }
        /* USB-C PD ports */
        if (hw->pd_n > 0 && used < avail) {
            char pl[192];
            int len = snprintf(pl, sizeof pl, " USB-C PD (%d port%s):",
                               hw->pd_n, hw->pd_n == 1 ? "" : "s");
            for (int i = 0; i < hw->pd_n && len < (int)sizeof pl - 1; i++) {
                if (hw->pd_online[i] && hw->pd_mw[i] > 0)
                    len += snprintf(pl + len, sizeof pl - (size_t)len,
                                    "%sp%d %.1fV/%.2fA = %.1f W",
                                    i ? " · " : " ", i + 1,
                                    hw->pd_mv[i] / 1000.0,
                                    hw->pd_ma[i] / 1000.0,
                                    hw->pd_mw[i] / 1000.0);
                else if (hw->pd_online[i])
                    len += snprintf(pl + len, sizeof pl - (size_t)len,
                                    "%sp%d online", i ? " · " : " ", i + 1);
                else
                    len += snprintf(pl + len, sizeof pl - (size_t)len,
                                    "%sp%d offline", i ? " · " : " ", i + 1);
            }
            info_line(n, x, y, w, pl);
            y++;
            used++;
        }
        if (spaced && used < avail) {
            y++;
            used++;
        }
    }

    /* 3. Notes */
    int rem = avail - used;
    if (rem >= 2) {
        if (show_seps) {
            dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1)
            ui_putln(n, x, y, w,
                     " BAT = live Wh vs full-charge · HLTH = full vs design Wh · USB-C PD counts online ports only",
                     pal->muted, false);
    }
}

/* 'r' key / footer button: clear every series ring AND the lifetime
 * "since" accumulators. min/avg/max then rebuild from a clean state —
 * old samples cannot colour a fresh measurement run (workflow: reset,
 * run the test — however long — read the stats, 's' switches the
 * table to "since reset"). "now" values refill on the next poll tick
 * (<= 250 ms). */
static void telem_stats_reset(void)
{
    telem_reset();
    g_ui.telem_ack_ms = ut_mono_ms();
}

/* ---- the registry: order here is order on screen -------------------- */

static const telem_section_t SECTIONS[] = {
    { "CPU", sec_cpu, detail_cpu },
    { "GPU", sec_gpu, detail_gpu },
    { "iGPU", sec_igpu, detail_igpu },
    { "RAM", sec_ram, detail_ram },
    { "STORAGE", sec_disk, detail_disk },
    { "NET", sec_net, detail_net },
    { "THERMAL", sec_thermal, detail_thermal },
    { "POWER", sec_power, detail_power },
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
    static long prev_ms = -1;
    static long long prev_rd = -1, prev_wr = -1;
    static long long prev_rx = -1, prev_tx = -1;

    if (!telem_tick(now_ms))
        return;

    double rd_bs = -1, wr_bs = -1;
    if (hw->disk_rd_sectors >= 0 && prev_rd >= 0 && prev_ms > 0 &&
        now_ms > prev_ms) {
        double dt = (double)(now_ms - prev_ms) / 1000.0;
        long long d = hw->disk_rd_sectors - prev_rd;
        if (d >= 0)
            rd_bs = (double)d * 512.0 / dt;
        d = hw->disk_wr_sectors - prev_wr;
        if (d >= 0)
            wr_bs = (double)d * 512.0 / dt;
    }
    prev_rd = hw->disk_rd_sectors;
    prev_wr = hw->disk_wr_sectors;

    /* same delta rule over the summed interface counters; a counter
     * reset (interface gone) reads as one unknown tick, not a spike */
    double rx_bs = -1, tx_bs = -1;
    if (hw->net_rx_tot >= 0 && prev_rx >= 0 && prev_ms > 0 &&
        now_ms > prev_ms) {
        double dt = (double)(now_ms - prev_ms) / 1000.0;
        long long d = hw->net_rx_tot - prev_rx;
        if (d >= 0)
            rx_bs = (double)d / dt;
        d = hw->net_tx_tot - prev_tx;
        if (d >= 0)
            tx_bs = (double)d / dt;
    }
    prev_rx = hw->net_rx_tot;
    prev_tx = hw->net_tx_tot;
    prev_ms = now_ms;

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
