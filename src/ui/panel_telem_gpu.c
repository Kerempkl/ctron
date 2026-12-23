#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_telem_internal.h"

#include <stdio.h>
#include <string.h>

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
    ui_putln(n, x + 24, y, 5, pctb, pt_zone_color(ZN_UTIL, pct, pal), true);
    int bar_x = x + 30;
    int bar_w = w - 31;
    if (bar_w > 28)
        bar_w = 28;
    if (bar_w >= 8) {
        pt_draw_util_bar(n, bar_x, y, bar_w, pct, pal);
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

void pt_detail_gpu(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

    bool suspended = pt_gpu_is_suspended(hw);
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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Thermals & Power */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "thermals & power");
        y++;
        used++;
    }
    for (int i = 0; i < (int)CD_COUNT(CD_GPU_TPWR) && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, &CD_GPU_TPWR[i], CD_GPU_TPWR[i].sidx,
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
        pt_dt_sep(n, x, y, w, "activity & clocks");
        y++;
        used++;
    }
    for (int i = 0; i < na && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, act[i], act[i]->sidx, act[i]->label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 3. Memory (VRAM stats + live capacity bar) */
    if (has_vram && used < avail) {
        if (show_seps && used < avail) {
            pt_dt_sep(n, x, y, w, "memory");
            y++;
            used++;
        }
        if (used < avail) {
            pt_stat_row(n, x, y, &CD_GPU_MEM[0], CD_GPU_MEM[0].sidx,
                     CD_GPU_MEM[0].label, ce);
            y++;
            used++;
        }
        if (has_vram_bar && used < avail) {
            pt_draw_mem_bar(n, x, y, w, "VRAM", hw->gpu_vram_used_mb,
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
            pt_dt_sep(n, x, y, w, "hardware & status");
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
            pt_info_line(n, x, y, w, idl);
            y++;
            used++;
        }

        if (suspended) {
            if (used < avail) {
                pt_info_line(n, x, y, w,
                          " state suspended (D3cold) — nvidia-smi paused to preserve sleep");
                y++;
                used++;
            }
        } else if (!g_prefs.gpu_temp) {
            if (used < avail) {
                pt_info_line(n, x, y, w,
                          " GPU telemetry polling off — enable \"GPU temp\" in Preferences (,)");
                y++;
                used++;
            }
        } else if (!hw->has_nvidia_smi && hw->gpu_temp < 0 &&
                   hw->gpu_vram_total_mb <= 0) {
            if (used < avail) {
                pt_info_line(n, x, y, w,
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
                pt_info_line(n, x, y, w, st);
                y++;
                used++;
            }
            /* Clock ceilings, clock lock, video clock */
            if (used < avail) {
                char cl[192], gm[24], mm[24], vm[24];
                pt_fmt_pos(gm, sizeof gm, " MHz", hw->gpu_mhz_max);
                pt_fmt_pos(mm, sizeof mm, " MHz", hw->gpu_mem_mhz_max);
                pt_fmt_pos(vm, sizeof vm, " MHz", hw->gpu_vid_mhz);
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
                pt_info_line(n, x, y, w, cl);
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
                pt_info_line(n, x, y, w, nv);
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
            pt_dt_sep(n, x, y, w, "notes");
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

void pt_detail_igpu(struct ncplane *n, const rect_t *r)
{
    const hw_state_t *hw = g_ui.hw;
    const palette_t *pal = ui_palette(g_prefs.theme);
    int x = r->x + 2, w = r->w - 4;
    int avail = r->h - 2;
    if (avail < 1 || w < 30)
        return;

    int ce[4];
    pt_dt_cols(x, w, ce);

    bool present = pt_igpu_present(hw);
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
        pt_info_line(n, x, y, w, mode);
        y++;
        used++;
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 1. Thermals & Power */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "thermals & power");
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
        pt_stat_row(n, x, y, tpwr[i], tpwr[i]->sidx, lab, ce);
    }
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 2. Activity & Clocks */
    if (show_seps && used < avail) {
        pt_dt_sep(n, x, y, w, "activity & clocks");
        y++;
        used++;
    }
    for (int i = 0; i < na && used < avail; i++, y++, used++)
        pt_stat_row(n, x, y, act[i], act[i]->sidx, act[i]->label, ce);
    if (spaced && used < avail) {
        y++;
        used++;
    }

    /* 3. Memory (VRAM + GTT time-series stats + live capacity bars) */
    if (has_mem && used < avail) {
        if (show_seps && used < avail) {
            pt_dt_sep(n, x, y, w, "memory");
            y++;
            used++;
        }
        for (int i = 0; i < nm && used < avail; i++, y++, used++)
            pt_stat_row(n, x, y, mem[i], mem[i]->sidx, mem[i]->label, ce);
        if (has_bars && avail - used >= 2) {
            if (hw->igpu_vram_total_mb > 0 && hw->igpu_vram_used_mb >= 0 &&
                used < avail) {
                pt_draw_mem_bar(n, x, y, w, "VRAM", hw->igpu_vram_used_mb,
                             hw->igpu_vram_total_mb, pal);
                y++;
                used++;
            }
            if (hw->igpu_gtt_total_mb > 0 && hw->igpu_gtt_used_mb >= 0 &&
                used < avail) {
                pt_draw_mem_bar(n, x, y, w, "GTT", hw->igpu_gtt_used_mb,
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
            pt_dt_sep(n, x, y, w, "hardware & clocks");
            y++;
            used++;
        }
        if (!present) {
            if (used < avail) {
                pt_info_line(n, x, y, w,
                          hw->cpu_vendor == HW_CPU_INTEL
                              ? " no Intel iGPU detected (i915/xe DRM absent)"
                              : " no AMD iGPU detected (amdgpu hwmon/DRM absent)");
                y++;
                used++;
            }
        } else if (hw->igpu_drv == HW_IGPU_I915 || hw->igpu_drv == HW_IGPU_XE) {
            char l0[192], l1[280], mhzb[24];
            pt_fmt_int(mhzb, sizeof mhzb, " MHz", hw->igpu_mhz);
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
                pt_info_line(n, x, y, w, l0);
                y++;
                used++;
            }
            if (hw->paths.igpu_card[0] && used < avail) {
                snprintf(l1, sizeof l1, " sysfs %s", hw->paths.igpu_card);
                pt_info_line(n, x, y, w, l1);
                y++;
                used++;
            }
        } else {
            char l0[192], l1[192], vg[24], vn[24];
            pt_fmt_int(vg, sizeof vg, " mV", hw->igpu_vddgfx_mv);
            pt_fmt_int(vn, sizeof vn, " mV", hw->igpu_vddnb_mv);
            snprintf(l0, sizeof l0,
                     " VBIOS %s · state %s · DPM %s · vddgfx %s · vddnb %s",
                     hw->igpu_vbios[0] ? hw->igpu_vbios : "--",
                     hw->igpu_pwr_state[0] ? hw->igpu_pwr_state : "--",
                     hw->igpu_dpm_level[0] ? hw->igpu_dpm_level : "--",
                     vg, vn);
            if (used < avail) {
                pt_info_line(n, x, y, w, l0);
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
            pt_fmt_pos(mc, sizeof mc, " MHz", hw->igpu_mclk_mhz);
            pt_fmt_pos(so, sizeof so, " MHz", hw->igpu_socclk_mhz);
            pt_fmt_pos(vc, sizeof vc, " MHz", hw->igpu_vclk_mhz);
            pt_fmt_pos(dc, sizeof dc, " MHz", hw->igpu_dclk_mhz);
            snprintf(l1, sizeof l1,
                     " %s · mclk %s · socclk %s · vclk %s · dclk %s",
                     sc, mc, so, vc, dc);
            if (used < avail) {
                pt_info_line(n, x, y, w, l1);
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
            pt_dt_sep(n, x, y, w, "notes");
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

