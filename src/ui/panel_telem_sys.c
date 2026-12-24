#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_telem_internal.h"

#include <stdio.h>
#include <string.h>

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
static const chartdef_t CD_NET_DET[] = {
    { "rx rate", U_MBPS, TS_NET_RX,
      "receive throughput across counted interfaces", ZN_NONE, -1, NULL },
    { "tx rate", U_MBPS, TS_NET_TX,
      "transmit throughput across counted interfaces", ZN_NONE, -1, NULL },
    { "wifi link", U_PCT, TS_WIFI_LINK,
      "wifi link quality (/proc/net/wireless)", ZN_CHARGE, -1, NULL },
};
static const chartdef_t CD_THERM_FANS[] = {
    { "CPU fan", U_RPM, TS_FAN_CPU, "CPU cooling fan speed (asus hwmon)",
      ZN_NONE, -1, NULL },
    { "GPU fan", U_RPM, TS_FAN_GPU, "GPU cooling fan speed (asus hwmon)",
      ZN_NONE, -1, NULL },
    { "MID fan", U_RPM, TS_FAN_MID, "Middle / chassis cooling fan speed (asus hwmon)",
      ZN_NONE, -1, NULL },
};
static const chartdef_t CD_POWER_DET[] = {
    { "battery", U_W, TS_BAT_MW,
      "battery charge/discharge power flow", ZN_NONE, -1, NULL },
    { "charge", U_PCT, TS_BAT_PCT,
      "battery state of charge (%)", ZN_CHARGE, -1, NULL },
    { "USB-C in", U_W, TS_PD_MW,
      "online USB-C PD adapter input power", ZN_NONE, -1, NULL },
};

static void fmt_mb_smart(char *out, size_t n, int mb)
{
    if (mb < 0)
        snprintf(out, n, "--");
    else if (mb >= 1024)
        snprintf(out, n, "%.1f GB", mb / 1024.0);
    else
        snprintf(out, n, "%d MB", mb);
}

void pt_detail_ram(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Capacity & Pressure */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "capacity & pressure");
        y++;
        used++;
    }
    if (used < avail) {
        pt_stat_row(n, x, y, &CD_RAM_CAP[0], CD_RAM_CAP[0].sidx,
                 CD_RAM_CAP[0].label, ce);
        y++;
        used++;
    }
    if (has_swap && used < avail) {
        pt_stat_row(n, x, y, &CD_RAM_CAP[1], CD_RAM_CAP[1].sidx,
                 CD_RAM_CAP[1].label, ce);
        y++;
        used++;
    }
    if (used < avail) {
        pt_stat_row(n, x, y, &CD_RAM_CAP[2], CD_RAM_CAP[2].sidx,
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
        pt_draw_mem_bar_suf(n, x, y, w, "RAM", hw->mem_used_mb,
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
        pt_draw_mem_bar_suf(n, x, y, w, "SWAP", hw->swap_used_mb,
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
            pt_dt_sep(n, x, y, w, "breakdown");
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
            pt_info_line(n, x, y, w, bl);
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
            pt_dt_sep(n, x, y, w, "module thermals");
            y++;
            used++;
        }
        if (has_therm && used < avail) {
            pt_stat_row(n, x, y, &CD_RAM_THERM[0], CD_RAM_THERM[0].sidx,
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
                pt_info_line(n, x, y, w,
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
            pt_dt_sep(n, x, y, w, "notes");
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
        ui_putln(n, x + 51, y, 5, pctb, pt_zone_color(ZN_UTIL, pct, pal), true);
    int bar_x = x + 57;
    int bar_w = w - 58;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8)
        pt_draw_util_bar(n, bar_x, y, bar_w, pct, pal);
}

void pt_detail_disk(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Throughput & IO Pressure */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "throughput & pressure");
        y++;
        used++;
    }
    for (int i = 0; i < (int)CD_COUNT(CD_DISK_IO) && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, &CD_DISK_IO[i], CD_DISK_IO[i].sidx,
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
            pt_dt_sep(n, x, y, w, "drives & thermals");
            y++;
            used++;
        }
        if (has_nvme && used < avail) {
            pt_stat_row(n, x, y, &CD_DISK_THERM[0], CD_DISK_THERM[0].sidx,
                     CD_DISK_THERM[0].label, ce);
            y++;
            used++;
        }
        if (hw->nvme_temp_n > 0) {
            for (int i = 0; i < hw->nvme_temp_n && used < avail; i++, y++, used++) {
                char dl[256], meta[80] = "", sbuf[80] = "";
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
                pt_info_line(n, x, y, w, dl);
            }
        } else if (used < avail) {
            pt_info_line(n, x, y, w, " no NVMe thermal sensors detected");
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
            pt_dt_sep(n, x, y, w, "filesystems");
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
            pt_dt_sep(n, x, y, w, "notes");
            y++;
            rem--;
        }
        if (rem >= 1)
            ui_putln(n, x, y, w,
                     " throughput = whole-disk /proc/diskstats · NVMe = composite + S1/S2 sensors · df-basis Use%",
                     pal->muted, false);
    }
}

void pt_detail_net(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Throughput & Link */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "throughput & link");
        y++;
        used++;
    }
    for (int i = 0; i < (has_wifi ? 3 : 2) && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, &CD_NET_DET[i], CD_NET_DET[i].sidx,
                 CD_NET_DET[i].label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Interfaces Table */
    if (used < avail) {
        if (show_seps && used < avail) {
            pt_dt_sep(n, x, y, w, "interfaces");
            y++;
            used++;
        }
        if (hw->net_n == 0) {
            if (used < avail) {
                pt_info_line(n, x, y, w,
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
            pt_dt_sep(n, x, y, w, "notes");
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
        uint32_t col = pt_zone_color(ZN_TEMP, temp_c, pal);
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
                           const char *tag, bool on, bool ec_fac,
                           const fan_curve_t *fc,
                           int cur_temp_c, const palette_t *pal)
{
    char hdr[24];
    const char *st = on ? "on " : (ec_fac ? "ec " : "off");
    bool active_src = on || ec_fac;
    snprintf(hdr, sizeof hdr, " %-3s [%s] ", tag, st);
    ui_putln(n, x, y, 11, hdr, active_src ? pal->ok : pal->muted, active_src);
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
        int cw = ut_cells(cell);
        bool hi = (i == active);
        ui_putln(n, cx, y, cw + 1, cell,
                 hi ? pal->accent : (active_src ? pal->text : pal->muted), hi);
        cx += cw + 2;
    }
}

void pt_detail_thermal(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Fans */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "fans");
        y++;
        used++;
    }
    int nfans = (hw->has_fan_mid_rpm || telem_count(TS_FAN_MID) > 0) ? 3 : 2;
    for (int i = 0; i < nfans && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, &CD_THERM_FANS[i], CD_THERM_FANS[i].sidx,
                 CD_THERM_FANS[i].label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Whole-Machine Thermal Overview */
    if (used < avail) {
        if (show_seps && used < avail) {
            pt_dt_sep(n, x, y, w, "thermal overview");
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
            if (pt_gpu_is_suspended(hw)) {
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
        if (pt_igpu_present(hw) && used < avail) {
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
            pt_dt_sep(n, x, y, w, "active fan curves (read-only — edit in 2 Fans)");
            y++;
            used++;
        }
        if (hw->has_fan_curve) {
            int pr = (int)hw->profile;
            bool has_fac = (pr >= 0 && pr < HW_PROF_COUNT && hw->fan_factory_valid[pr]);
            if (used < avail) {
                bool ec_c = !hw->fan_cpu_on && !hw->fan_staged && has_fac;
                draw_curve_row(n, x, y, w, "CPU", hw->fan_cpu_on, ec_c,
                               ec_c ? &hw->fan_cpu_factory[pr] : &hw->fan_cpu,
                               hw->cpu_temp, pal);
                y++;
                used++;
            }
            if (used < avail) {
                bool ec_g = !hw->fan_gpu_on && !hw->fan_staged && has_fac;
                draw_curve_row(n, x, y, w, "GPU", hw->fan_gpu_on, ec_g,
                               ec_g ? &hw->fan_gpu_factory[pr] : &hw->fan_gpu,
                               hw->gpu_temp, pal);
                y++;
                used++;
            }
            if (hw->has_fan_mid && used < avail) {
                int mt = hw->cpu_temp > hw->gpu_temp ? hw->cpu_temp : hw->gpu_temp;
                bool ec_m = !hw->fan_mid_on && !hw->fan_staged && has_fac &&
                            hw->fan_factory_has_mid[pr];
                draw_curve_row(n, x, y, w, "MID", hw->fan_mid_on, ec_m,
                               ec_m ? &hw->fan_mid_factory[pr] : &hw->fan_mid,
                               mt, pal);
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
            if (hw->has_fan_mid && len > 0 && (size_t)len < sizeof st)
                len += snprintf(st + len, sizeof st - (size_t)len,
                                " · mid %s", hw->fan_mid_on ? "on" : "off");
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
            pt_dt_sep(n, x, y, w, "notes");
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
    uint32_t col = pt_zone_color(ZN_CHARGE, pct, pal);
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

void pt_detail_power(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Battery & Adapters */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "battery & adapters");
        y++;
        used++;
    }
    for (int i = 0; i < (show_pd ? 3 : 2) && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, &CD_POWER_DET[i], CD_POWER_DET[i].sidx,
                 CD_POWER_DET[i].label, ce);

    if (hw->bat_full_mwh > 0 && hw->bat_now_mwh >= 0 && used < avail) {
        char suf[96], bl[16], eb[24];
        pt_fmt_pos(bl, sizeof bl, "%", hw->bat_limit);
        int eta = hw->bat_mw_known
                      ? hw_bat_eta_min(hw->bat_now_mwh, hw->bat_full_mwh,
                                       hw->bat_mw, hw->bat_limit)
                      : -1;
        int len = snprintf(suf, sizeof suf, "%s · %s · limit %s",
                           hw->bat_status[0] ? hw->bat_status : "--",
                           hw->ac_online ? "on AC" : "on battery", bl);
        if (eta > 0 && len > 0 && (size_t)len < sizeof suf) {
            pt_fmt_eta_short(eb, sizeof eb, eta);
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
            pt_dt_sep(n, x, y, w, "electrical & rails");
            y++;
            used++;
        }
        /* Electrical voltage / current / health */
        if (used < avail) {
            char el[176], bl[16], hp[32];
            pt_fmt_pos(bl, sizeof bl, "%", hw->bat_limit);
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
            pt_info_line(n, x, y, w, el);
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
                                pt_gpu_is_suspended(hw) ? " (dGPU sleeping)" : "");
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
            pt_info_line(n, x, y, w, sl);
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
            pt_info_line(n, x, y, w, pl);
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
            pt_dt_sep(n, x, y, w, "notes");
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
