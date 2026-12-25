#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cli_status.h"
#include "control.h"
#include "profile.h"
#include "settings.h"
#include "util.h"
#include "display/display.h"

#define VERSION CTRON_VERSION

/* ---- minimal zero-dependency JSON helpers -------------------------------- */

static void json_str(const char *s)
{
    if (!s) {
        fputs("null", stdout);
        return;
    }
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  fputs("\\\"", stdout); break;
        case '\\': fputs("\\\\", stdout); break;
        case '\b': fputs("\\b", stdout);  break;
        case '\f': fputs("\\f", stdout);  break;
        case '\n': fputs("\\n", stdout);  break;
        case '\r': fputs("\\r", stdout);  break;
        case '\t': fputs("\\t", stdout);  break;
        default:
            if (*p < 0x20)
                printf("\\u%04x", *p);
            else
                putchar(*p);
        }
    }
    putchar('"');
}

static void json_int_min(int v, int min_valid)
{
    if (v < min_valid)
        fputs("null", stdout);
    else
        printf("%d", v);
}

static void json_ll(long long v)
{
    if (v < 0)
        fputs("null", stdout);
    else
        printf("%lld", v);
}

static void json_dbl(double v, const char *fmt)
{
    if (v < 0)
        fputs("null", stdout);
    else
        printf(fmt, v);
}

static void json_asusd_auto(int v)
{
    if (v == -1)
        json_str("off");
    else if (v >= 0 && v < HW_PROF_COUNT)
        json_str(hw_profile_name((hw_profile_t)v));
    else
        fputs("null", stdout);
}

/* ---- status / doctor / watch --------------------------------------------- */

/* "--" for unknown values, else the number — into the caller's buffer
 * (no static ring: a printf with several of these cannot collide). */
static const char *dash_if(char *buf, size_t n, int v)
{
    if (v < 0)
        return "--";
    snprintf(buf, n, "%d", v);
    return buf;
}

int cmd_status(hw_state_t *hw)
{
    char v1[16], v2[16], v3[16], v4[16], v5[16];
    printf("ctron — %s\n", hw->model);
    printf("  CPU            : %s\n", hw->cpu);
    {
        const char *tsrc = hw_temp_src_name(hw->cpu_temp_src);
        if (!tsrc)
            tsrc = "none";
        char tlim[64] = "";
        if (hw->cpu_temp_lim > 0 && hw->cpu_tjmax_c > 0)
            snprintf(tlim, sizeof(tlim), " · limit %d °C (TjMax %d °C)",
                     hw->cpu_temp_lim, hw->cpu_tjmax_c);
        else if (hw->cpu_temp_lim > 0)
            snprintf(tlim, sizeof(tlim), " · limit %d °C", hw->cpu_temp_lim);
        else if (hw->cpu_temp_set_valid && hw->cpu_temp_set_c > 0)
            snprintf(tlim, sizeof(tlim), " · limit %d °C (set)", hw->cpu_temp_set_c);
        else if (hw->cpu_tjmax_c > 0)
            snprintf(tlim, sizeof(tlim), " · TjMax %d °C", hw->cpu_tjmax_c);
        if (hw->cpu_temp_ccd1 > 0 && hw->cpu_temp_ccd2 > 0)
            printf("  CPU temp       : %s °C (%s) · Tccd %d/%d °C%s\n",
                   dash_if(v1, sizeof(v1), hw->cpu_temp), tsrc,
                   hw->cpu_temp_ccd1, hw->cpu_temp_ccd2, tlim);
        else if (hw->cpu_temp_ccd1 > 0)
            printf("  CPU temp       : %s °C (%s) · Tccd %d °C%s\n",
                   dash_if(v1, sizeof(v1), hw->cpu_temp), tsrc,
                   hw->cpu_temp_ccd1, tlim);
        else
            printf("  CPU temp       : %s °C (%s)%s\n",
                   dash_if(v1, sizeof(v1), hw->cpu_temp), tsrc, tlim);
    }
    if (hw->cpu_pkg_mw >= 0 || hw->cpu_vdd_mv > 0) {
        char sp[24] = "--", sc[24] = "--", cs[32] = "", ss[24] = "--", vc[24] = "", vs[24] = "";
        if (hw->cpu_pkg_mw >= 0)
            snprintf(sp, sizeof(sp), "%.1f W", hw->cpu_pkg_mw / 1000.0);
        if (hw->cpu_cores_mw >= 0)
            snprintf(sc, sizeof(sc), "%.1f W", hw->cpu_cores_mw / 1000.0);
        if (hw->cpu_core_sum_mw >= 0)
            snprintf(cs, sizeof(cs), " (cores %.1f W)", hw->cpu_core_sum_mw / 1000.0);
        if (hw->cpu_soc_mw >= 0)
            snprintf(ss, sizeof(ss), "%.1f W", hw->cpu_soc_mw / 1000.0);
        if (hw->cpu_vdd_mv > 0)
            snprintf(vc, sizeof(vc), " @ %.3f V", hw->cpu_vdd_mv / 1000.0);
        if (hw->cpu_soc_mv > 0)
            snprintf(vs, sizeof(vs), " @ %.3f V", hw->cpu_soc_mv / 1000.0);
        if (hw->cpu_vendor == HW_CPU_INTEL) {
            printf("  CPU power      : pkg %s", sp);
            if (hw->cpu_cores_mw >= 0)
                printf(" · core %s", sc);
            if (hw->cpu_soc_mw >= 0)
                printf(" · uncore %s", ss);
            printf(" (intel-rapl)\n");
        } else if (hw->cpu_iod_mw >= 0 && hw->cpu_misc_mw > 0)
            printf("  CPU power      : pkg %s · cpu %s%s%s · IOD %.1f W (SoC %s%s · Misc %.1f W)\n",
                   sp, sc, vc, cs, hw->cpu_iod_mw / 1000.0, ss, vs,
                   hw->cpu_misc_mw / 1000.0);
        else
            printf("  CPU power      : pkg %s · cpu %s%s%s · SoC %s%s\n",
                   sp, sc, vc, cs, ss, vs);
    }
    if (hw->gpu_name[0]) {
        printf("  GPU            : %s", hw->gpu_name);
        if (hw->gpu_driver[0] || hw->gpu_vbios[0]) {
            printf(" (");
            if (hw->gpu_driver[0])
                printf("driver %s", hw->gpu_driver);
            if (hw->gpu_driver[0] && hw->gpu_vbios[0])
                printf(" · ");
            if (hw->gpu_vbios[0])
                printf("VBIOS %s", hw->gpu_vbios);
            printf(")");
        }
        printf("\n");
    }
    if (hw->gpu_temp_mc > 0 && hw->gpu_tlimit_c >= 0)
        printf("  GPU temp       : %.1f °C (nvidia-smi · headroom %d °C)\n",
               hw->gpu_temp_mc / 1000.0, hw->gpu_tlimit_c);
    else if (hw->gpu_temp_mc > 0)
        printf("  GPU temp       : %.1f °C (nvidia-smi)\n",
               hw->gpu_temp_mc / 1000.0);
    else if (hw->gpu_rt_state[0] &&
             (!strcmp(hw->gpu_rt_state, "suspended") ||
              !strcmp(hw->gpu_rt_state, "suspending")))
        printf("  GPU temp       : -- °C (suspended)\n");
    else
        printf("  GPU temp       : %s °C (nvidia-smi)\n",
               dash_if(v2, sizeof(v2), hw->gpu_temp));
    printf("  CPU clock      : %d MHz (limit %d MHz)\n", hw->cpu_mhz_cur, hw->cpu_mhz_limit);
    if (hw->gpu_mhz > 0 || hw->gpu_mw >= 0 || hw->gpu_util >= 0) {
        if (hw->gpu_mw >= 0)
            snprintf(v3, sizeof(v3), "%d.%03d",
                     hw->gpu_mw / 1000, hw->gpu_mw % 1000);
        else
            snprintf(v3, sizeof(v3), "--");
        printf("  GPU live       : %s MHz · %s W",
               dash_if(v1, sizeof(v1), hw->gpu_mhz), v3);
        if (hw->gpu_pwr_limit_mw > 0)
            printf(" / %d W", (hw->gpu_pwr_limit_mw + 500) / 1000);
        printf(" · util %s %%", dash_if(v4, sizeof(v4), hw->gpu_util));
        if (hw->gpu_mem_util >= 0 || hw->gpu_enc_util >= 0 || hw->gpu_dec_util >= 0) {
            printf(" (");
            int s = 0;
            if (hw->gpu_mem_util >= 0) {
                printf("mem %d %%", hw->gpu_mem_util);
                s = 1;
            }
            if (hw->gpu_enc_util >= 0) {
                printf("%senc %d %%", s ? " · " : "", hw->gpu_enc_util);
                s = 1;
            }
            if (hw->gpu_dec_util >= 0)
                printf("%sdec %d %%", s ? " · " : "", hw->gpu_dec_util);
            printf(")");
        }
        printf(" · pstate %s\n", hw->gpu_pstate[0] ? hw->gpu_pstate : "--");
    }
    if (hw->gpu_vram_total_mb > 0 || hw->gpu_mem_mhz > 0 || hw->gpu_pcie_gen > 0) {
        printf("  GPU mem/bus    :");
        int s = 0;
        if (hw->gpu_vram_total_mb > 0) {
            printf(" VRAM %s/%d MB", dash_if(v1, sizeof(v1), hw->gpu_vram_used_mb),
                   hw->gpu_vram_total_mb);
            s = 1;
        }
        if (hw->gpu_mem_mhz > 0) {
            if (hw->gpu_mem_mhz_max > 0)
                printf("%s mem %d/%d MHz", s ? " ·" : "",
                       hw->gpu_mem_mhz, hw->gpu_mem_mhz_max);
            else
                printf("%s mem %d MHz", s ? " ·" : "", hw->gpu_mem_mhz);
            s = 1;
        }
        if (hw->gpu_vid_mhz > 0) {
            printf("%s video %d MHz", s ? " ·" : "", hw->gpu_vid_mhz);
            s = 1;
        }
        if (hw->gpu_pcie_gen > 0 && hw->gpu_pcie_width > 0) {
            if (hw->gpu_pcie_gen_max > 0)
                printf("%s PCIe Gen%d/%d x%d", s ? " ·" : "",
                       hw->gpu_pcie_gen, hw->gpu_pcie_gen_max, hw->gpu_pcie_width);
            else
                printf("%s PCIe Gen%d x%d", s ? " ·" : "",
                       hw->gpu_pcie_gen, hw->gpu_pcie_width);
        }
        printf("\n");
    }
    if (hw->gpu_pstate[0] && hw->gpu_throttle) {
        char th[128];
        hw_gpu_throttle_str(hw->gpu_throttle, th, sizeof th);
        printf("  GPU throttle   : %s\n", th);
    }
    if (hw->igpu_drv != HW_IGPU_NONE || hw->igpu_temp > 0 ||
        hw->igpu_mhz >= 0 || hw->igpu_busy >= 0) {
        const char *idrv = hw_igpu_drv_name(hw->igpu_drv);
        if (!idrv)
            idrv = "amdgpu";
        if (hw->igpu_temp >= 0)
            printf("  iGPU           : %d °C · %s MHz (%s",
                   hw->igpu_temp, dash_if(v3, sizeof(v3), hw->igpu_mhz), idrv);
        else
            printf("  iGPU           : %s MHz (%s",
                   dash_if(v3, sizeof(v3), hw->igpu_mhz), idrv);
        if (hw->igpu_pwr_state[0])
            printf(" · %s", hw->igpu_pwr_state);
        if (hw->igpu_dpm_level[0])
            printf(" · DPM %s", hw->igpu_dpm_level);
        printf(")\n");
        if (hw->igpu_busy >= 0 || hw->igpu_vram_total_mb > 0) {
            printf("  iGPU live      : busy %s %%", dash_if(v1, sizeof(v1), hw->igpu_busy));
            if (hw->igpu_vcn_busy >= 0)
                printf(" · VCN %d %%", hw->igpu_vcn_busy);
            if (hw->igpu_vram_total_mb > 0)
                printf(" · VRAM %s/%d MB", dash_if(v2, sizeof(v2), hw->igpu_vram_used_mb),
                       hw->igpu_vram_total_mb);
            if (hw->igpu_gtt_total_mb > 0)
                printf(" · GTT %s/%d MB", dash_if(v4, sizeof(v4), hw->igpu_gtt_used_mb),
                       hw->igpu_gtt_total_mb);
            printf("\n");
        }
        if (hw->igpu_dpm >= 0 || hw->igpu_mclk_mhz > 0 || hw->igpu_socclk_mhz > 0) {
            printf("  iGPU clocks    :");
            int sep = 0;
            if (hw->igpu_dpm >= 0) {
                printf(" sclk DPM %d/%d @ %d MHz", hw->igpu_dpm + 1,
                       hw->igpu_dpm_n, hw->igpu_dpm_mhz);
                sep = 1;
            }
            if (hw->igpu_mclk_mhz > 0) {
                printf("%s mclk %d MHz", sep ? " ·" : "", hw->igpu_mclk_mhz);
                sep = 1;
            }
            if (hw->igpu_socclk_mhz > 0) {
                printf("%s socclk %d MHz", sep ? " ·" : "", hw->igpu_socclk_mhz);
                sep = 1;
            }
            if (hw->igpu_vclk_mhz > 0) {
                printf("%s vclk %d MHz", sep ? " ·" : "", hw->igpu_vclk_mhz);
                sep = 1;
            }
            if (hw->igpu_dclk_mhz > 0)
                printf("%s dclk %d MHz", sep ? " ·" : "", hw->igpu_dclk_mhz);
            printf("\n");
        }
    }
    if (hw->mem_total_mb > 0) {
        printf("  RAM            : %s/%d MB used",
               dash_if(v2, sizeof(v2), hw->mem_used_mb), hw->mem_total_mb);
        if (hw->mem_cached_mb > 0)
            printf(" (cache %.1f GB)", hw->mem_cached_mb / 1024.0);
        if (hw->zram_total_mb > 0 && hw->zram_algo[0])
            printf(" · zram %s", hw->zram_algo);
        printf(" · modules %s%s °C%s\n",
               hw->ram_temp_n > 0 ? dash_if(v1, sizeof(v1), hw->ram_temp[0]) : "--",
               hw->ram_temp_n > 1 ? "/…" : "",
               hw->ram_alarm ? " !over max" : "");
    }
    if (hw->nvme_temp_n > 0 || hw->fs_total_mb > 0)
        printf("  Storage        : NVMe %s °C%s · / %s/%s MB\n",
               hw->nvme_temp_n > 0 ? dash_if(v2, sizeof(v2), hw->nvme_temp[0]) : "--",
               hw->nvme_temp_n > 1 ? "+1" : "",
               dash_if(v3, sizeof(v3), hw->fs_used_mb),
               hw->fs_total_mb > 0 ? dash_if(v4, sizeof(v4), hw->fs_total_mb) : "--");
    if (hw->net_n > 0) {
        char line[128];
        int len = snprintf(line, sizeof line, " ");
        for (int i = 0; i < hw->net_n; i++) {
            if (len < 0 || (size_t)len >= sizeof line)
                break;
            len += snprintf(line + len, sizeof line - len, "%s%s %s",
                            i ? " · " : "", hw->net_if[i],
                            hw->net_up[i] ? "up" : "down");
        }
        char rb[20], tb[20];
        hw_fmt_bytes(rb, sizeof rb, hw->net_rx_tot);
        hw_fmt_bytes(tb, sizeof tb, hw->net_tx_tot);
        if (len > 0 && (size_t)len < sizeof line)
            len += snprintf(line + len, sizeof line - len,
                            " · rx %s · tx %s total", rb, tb);
        if (hw->wifi_link_pct >= 0 && len > 0 && (size_t)len < sizeof line) {
            len += snprintf(line + len, sizeof line - len,
                            " · wifi %d%%", hw->wifi_link_pct);
            if (hw->wifi_level_dbm < 0 && len > 0 &&
                (size_t)len < sizeof line)
                snprintf(line + len, sizeof line - len,
                         " (%d dBm)", hw->wifi_level_dbm);
        }
        printf("  NET            : %s\n", line);
    }
    if (hw->load1 >= 0 && hw->load5 >= 0 && hw->load15 >= 0)
        printf("  Load           : %.2f / %.2f / %.2f (1/5/15 min)\n",
               hw->load1, hw->load5, hw->load15);
    else if (hw->load1 >= 0)
        printf("  Load           : %.2f\n", hw->load1);
    if (hw->has_fan_mid_rpm || hw->rpm_mid >= 0) {
        char vm[16];
        printf("  Fan RPM        : %s / %s / %s (cpu/gpu/mid)\n",
               dash_if(v3, sizeof(v3), hw->rpm_cpu),
               dash_if(v4, sizeof(v4), hw->rpm_gpu),
               dash_if(vm, sizeof(vm), hw->rpm_mid));
    } else {
        printf("  Fan RPM        : %s / %s (cpu/gpu)\n",
               dash_if(v3, sizeof(v3), hw->rpm_cpu), dash_if(v4, sizeof(v4), hw->rpm_gpu));
    }
    printf("  Profile        : %s\n", hw_profile_name(hw->profile));
    {
        int enf = hw_asusd_enforced(hw);
        if (enf >= 0 && enf != (int)hw->profile)
            printf("  asusd note     : %s takeover will revert this to %s "
                   "on the next power event\n",
                   hw->ac_online ? "AC" : "battery",
                   hw_profile_name((hw_profile_t)enf));
    }
    if (hw->asusd_ac != -2 || hw->asusd_bat != -2) {
        printf("  asusd auto     : AC %s · battery %s\n",
               hw->asusd_ac == -1 ? "off"
               : (hw->asusd_ac >= 0 ? hw_profile_name((hw_profile_t)hw->asusd_ac) : "--"),
               hw->asusd_bat == -1 ? "off"
               : (hw->asusd_bat >= 0 ? hw_profile_name((hw_profile_t)hw->asusd_bat) : "--"));
    }
    printf("  EPP            : %s\n", hw_epp_name(hw->epp));
    printf("  Display        : %s Hz (%s)\n",
           hw->hz_cur > 0 ? dash_if(v5, sizeof(v5), hw->hz_cur) : "--",
           display_get() ? display_get()->name : "no backend");
    if (hw->hz_count > 0) {
        printf("  Modes          : ");
        for (int i = 0; i < hw->hz_count; i++)
            printf("%s%d", i ? ", " : "", hw->hz_modes[i]);
        printf(" Hz\n");
    }
    char pwr[24];
    hw_fmt_power(pwr, sizeof(pwr), hw->bat_mw_known, hw->bat_mw);
    const char *ac_tag = hw->ac_online ? " (AC)" : "";
    if (hw->charge_mode == 1)
        ac_tag = " (AC barrel)";
    else if (hw->charge_mode == 2)
        ac_tag = " (USB-C PD)";
    else if (hw->charge_mode == 3)
        ac_tag = " (AC + USB-C)";
    printf("  Battery        : %s%% %s %s%s limit %s%%",
           dash_if(v1, sizeof(v1), hw->bat_pct),
           hw->bat_status[0] ? hw->bat_status : "--",
           pwr, ac_tag,
           hw->bat_limit > 0 ? dash_if(v2, sizeof(v2), hw->bat_limit) : "--");
    if (hw->bat_now_mwh >= 0 && hw->bat_full_mwh > 0)
        printf(" · %.1f/%.1f Wh", hw->bat_now_mwh / 1000.0,
               hw->bat_full_mwh / 1000.0);
    if (hw->bat_health >= 0)
        printf(" (%d%% health)", hw->bat_health);
    printf("\n");
    {
        const char *lsrc = hw->pl_mode == HW_PL_ARMOURY ? "; live armoury"
                         : hw->ryzen_smu_pm_ver != 0 ? "; live ryzen_smu"
                         : hw->pl_mode == HW_PL_INTEL_RAPL ? "; live intel_rapl"
                         : "; live";
        if (hw->pl_n == 2) {
            printf("  Power limits   : %s / %s W (PL1/PL2%s)\n",
                   dash_if(v1, sizeof(v1), hw->pl1),
                   dash_if(v2, sizeof(v2), hw->pl2),
                   hw->pl_limits_live ? lsrc : "; -- until written");
        } else {
            printf("  Power limits   : %s / %s / %s W (PL1/PL2/PL3%s)\n",
                   dash_if(v1, sizeof(v1), hw->pl1),
                   dash_if(v2, sizeof(v2), hw->pl2),
                   dash_if(v3, sizeof(v3), hw->pl3),
                   hw->pl_limits_live ? lsrc : "; -- until written");
        }
    }
    printf("  NV boost/temp  : %s W / %s °C\n",
           dash_if(v4, sizeof(v4), hw->nv_boost), dash_if(v5, sizeof(v5), hw->nv_temp));
    printf("  Panel OD       : %s   CPU boost: %s\n",
           hw->panel_od ? "on" : "off", hw->cpu_boost ? "on" : "off");
    printf("  Keyboard       : %s\n", hw_kbd_name(hw->kbd));
    if (hw->has_aura) {
        char lab[24], effs[32];
        printf("  Aura           : %s", hw_aura_mode_label(hw->aura_mode, lab, sizeof(lab)));
        if (hw->aura_rgb >= 0)
            printf(" #%06x", hw->aura_rgb);
        printf(" · effects: %s", hw_aura_effects_label(hw, effs, sizeof(effs)));
        if (hw->aura_pwr_boot >= 0 && hw->aura_pwr_awake >= 0 && hw->aura_pwr_sleep >= 0)
            printf(" · power: %d,%d,%d",
                   hw->aura_pwr_boot, hw->aura_pwr_awake, hw->aura_pwr_sleep);
        printf("\n");
    }
    {
        char ct[128], cp[128], gt[128], gp[128];
        fan_to_csv(&hw->fan_cpu, ct, sizeof(ct), cp, sizeof(cp));
        fan_to_csv(&hw->fan_gpu, gt, sizeof(gt), gp, sizeof(gp));
        printf("  Fan curve cpu  : %s %s (%s)\n", ct, cp, hw->fan_cpu_on ? "on" : "off");
        printf("  Fan curve gpu  : %s %s (%s)\n", gt, gp, hw->fan_gpu_on ? "on" : "off");
        if (hw->has_fan_mid) {
            char mt[128], mp[128];
            fan_to_csv(&hw->fan_mid, mt, sizeof(mt), mp, sizeof(mp));
            printf("  Fan curve mid  : %s %s (%s)\n", mt, mp, hw->fan_mid_on ? "on" : "off");
        }
    }
    if (hw->gpu_clock_lock > 0)
        printf("  GPU clock      : locked %d MHz\n", hw->gpu_clock_lock);
    else if (hw->gpu_mhz_max > 0)
        printf("  GPU clock      : driver default (max %d MHz)\n", hw->gpu_mhz_max);
    if (hw->cpu_n > 0 && hw->cpu_mhz_limit > 0) {
        int below = 0;
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int id = hw->cpu_ids[c];
            int lim = hw->cpu_mhz_core[id];
            int cmax = hw_cpu_max_mhz_for(hw, id);
            int exp = (cmax > 0 && hw->cpu_mhz_limit > cmax) ? cmax : hw->cpu_mhz_limit;
            if (lim > 0 && exp - lim > 2)
                below++;
        }
        if (below > 0)
            printf("  CPU cores      : %d of %d threads below ceiling "
                   "(--freq group NAME M | --freq core ID M)\n",
                   below, hw->cpu_n);
    }
    return 0;
}

int cmd_status_json(const hw_state_t *hw)
{
    const display_ops_t *d = display_get();
    printf("{\n  \"version\": "); json_str(VERSION);
    printf(",\n  \"model\": "); json_str(hw->model);
    printf(",\n  \"cpu\": "); json_str(hw->cpu);

    printf(",\n  \"temps\": {\"cpu_c\": "); json_int_min(hw->cpu_temp, 0);
    printf(", \"cpu_limit_c\": "); json_int_min(hw->cpu_temp_lim, 1);
    printf(", \"tjmax_c\": "); json_int_min(hw->cpu_tjmax_c, 1);
    printf(", \"die_c\": [");
    {
        int dn = 0;
        if (hw->cpu_temp_ccd1 > 0) {
            printf("%d", hw->cpu_temp_ccd1);
            dn++;
        }
        if (hw->cpu_temp_ccd2 > 0)
            printf("%s%d", dn ? ", " : "", hw->cpu_temp_ccd2);
    }
    printf("], \"gpu_c\": "); json_int_min(hw->gpu_temp, 0);
    printf(", \"igpu_c\": "); json_int_min(hw->igpu_temp, 0);
    printf(", \"ram_c\": [");
    for (int i = 0; i < hw->ram_temp_n; i++)
        printf("%s%d", i ? ", " : "", hw->ram_temp[i]);
    printf("], \"nvme_c\": [");
    for (int i = 0; i < hw->nvme_temp_n; i++)
        printf("%s%d", i ? ", " : "", hw->nvme_temp[i]);
    printf("]}");

    printf(",\n  \"clocks\": {\"cpu_cur_mhz\": "); json_int_min(hw->cpu_mhz_cur, 1);
    printf(", \"cpu_limit_mhz\": "); json_int_min(hw->cpu_mhz_limit, 1);
    printf(", \"cpu_max_mhz\": "); json_int_min(hw->cpu_mhz_max, 1);
    printf(", \"gpu_mhz\": "); json_int_min(hw->gpu_mhz, 0);
    printf(", \"gpu_lock_mhz\": "); json_int_min(hw->gpu_clock_lock, 1);
    printf(", \"gpu_max_mhz\": "); json_int_min(hw->gpu_mhz_max, 1);
    printf(", \"igpu_mhz\": "); json_int_min(hw->igpu_mhz, 0);
    printf(", \"igpu_dpm\": "); json_int_min(hw->igpu_dpm, 0);
    printf(", \"igpu_dpm_n\": "); json_int_min(hw->igpu_dpm_n, 1);
    printf(", \"igpu_dpm_mhz\": "); json_int_min(hw->igpu_dpm_mhz, 1);
    printf("}");

    {
        const char *pwr_src = (hw->ryzen_smu_pm_ver != 0 && hw->cpu_pkg_mw >= 0)
                                  ? "ryzen_smu"
                              : (hw->cpu_vendor == HW_CPU_INTEL && hw->cpu_pkg_mw >= 0)
                                  ? "intel_rapl"
                                  : NULL;
        printf(",\n  \"cpu_power\": {\"pkg_w\": ");
        if (hw->cpu_pkg_mw >= 0) printf("%.3f", hw->cpu_pkg_mw / 1000.0); else fputs("null", stdout);
        printf(", \"cores_w\": ");
        if (hw->cpu_cores_mw >= 0) printf("%.3f", hw->cpu_cores_mw / 1000.0); else fputs("null", stdout);
        printf(", \"soc_w\": ");
        if (hw->cpu_soc_mw >= 0) printf("%.3f", hw->cpu_soc_mw / 1000.0); else fputs("null", stdout);
        printf(", \"vdd_mv\": "); json_int_min(hw->cpu_vdd_mv, 1);
        printf(", \"soc_mv\": "); json_int_min(hw->cpu_soc_mv, 1);
        printf(", \"source\": "); json_str(pwr_src);
        printf("}");
    }

    printf(",\n  \"gpu\": {\"name\": "); json_str(hw->gpu_name[0] ? hw->gpu_name : NULL);
    printf(", \"driver\": "); json_str(hw->gpu_driver[0] ? hw->gpu_driver : NULL);
    printf(", \"vbios\": "); json_str(hw->gpu_vbios[0] ? hw->gpu_vbios : NULL);
    printf(", \"runtime_status\": "); json_str(hw->gpu_rt_state[0] ? hw->gpu_rt_state : NULL);
    printf(", \"temp_c\": ");
    if (hw->gpu_temp_mc > 0) printf("%.2f", hw->gpu_temp_mc / 1000.0);
    else if (hw->gpu_temp >= 0) printf("%d", hw->gpu_temp);
    else fputs("null", stdout);
    printf(", \"tlimit_headroom_c\": "); json_int_min(hw->gpu_tlimit_c, 0);
    printf(", \"power_w\": ");
    if (hw->gpu_mw >= 0) printf("%.3f", hw->gpu_mw / 1000.0); else fputs("null", stdout);
    printf(", \"power_limit_w\": ");
    if (hw->gpu_pwr_limit_mw > 0) printf("%.2f", hw->gpu_pwr_limit_mw / 1000.0); else fputs("null", stdout);
    printf(", \"power_default_w\": "); json_int_min(hw->gpu_pwr_default_w, 1);
    printf(", \"power_max_w\": "); json_int_min(hw->gpu_pwr_max_w, 1);
    printf(", \"util_pct\": "); json_int_min(hw->gpu_util, 0);
    printf(", \"mem_util_pct\": "); json_int_min(hw->gpu_mem_util, 0);
    printf(", \"enc_util_pct\": "); json_int_min(hw->gpu_enc_util, 0);
    printf(", \"dec_util_pct\": "); json_int_min(hw->gpu_dec_util, 0);
    printf(", \"mem_mhz\": "); json_int_min(hw->gpu_mem_mhz, 0);
    printf(", \"mem_max_mhz\": "); json_int_min(hw->gpu_mem_mhz_max, 1);
    printf(", \"video_mhz\": "); json_int_min(hw->gpu_vid_mhz, 0);
    printf(", \"vram_used_mb\": "); json_int_min(hw->gpu_vram_used_mb, 0);
    printf(", \"vram_total_mb\": "); json_int_min(hw->gpu_vram_total_mb, 1);
    printf(", \"pcie_gen\": "); json_int_min(hw->gpu_pcie_gen, 1);
    printf(", \"pcie_gen_max\": "); json_int_min(hw->gpu_pcie_gen_max, 1);
    printf(", \"pcie_width\": "); json_int_min(hw->gpu_pcie_width, 1);
    printf(", \"pcie_width_max\": "); json_int_min(hw->gpu_pcie_width_max, 1);
    printf(", \"pstate\": "); json_str(hw->gpu_pstate[0] ? hw->gpu_pstate : NULL);
    printf(", \"throttle\": ");
    if (hw->gpu_pstate[0]) {
        char th[128];
        hw_gpu_throttle_str(hw->gpu_throttle, th, sizeof th);
        json_str(th);
    } else {
        fputs("null", stdout);
    }
    printf("}");

    printf(",\n  \"igpu\": {\"driver\": ");
    json_str(hw_igpu_drv_name(hw->igpu_drv));
    printf(", \"busy_pct\": "); json_int_min(hw->igpu_busy, 0);
    printf(", \"vcn_pct\": "); json_int_min(hw->igpu_vcn_busy, 0);
    printf(", \"power_w\": ");
    if (hw->igpu_mw >= 0) printf("%.3f", hw->igpu_mw / 1000.0); else fputs("null", stdout);
    printf(", \"vddgfx_mv\": "); json_int_min(hw->igpu_vddgfx_mv, 1);
    printf(", \"vddnb_mv\": "); json_int_min(hw->igpu_vddnb_mv, 1);
    printf(", \"vram_used_mb\": "); json_int_min(hw->igpu_vram_used_mb, 0);
    printf(", \"vram_total_mb\": "); json_int_min(hw->igpu_vram_total_mb, 1);
    printf(", \"gtt_used_mb\": "); json_int_min(hw->igpu_gtt_used_mb, 0);
    printf(", \"gtt_total_mb\": "); json_int_min(hw->igpu_gtt_total_mb, 1);
    printf(", \"mclk_mhz\": "); json_int_min(hw->igpu_mclk_mhz, 1);
    printf(", \"socclk_mhz\": "); json_int_min(hw->igpu_socclk_mhz, 1);
    printf(", \"vclk_mhz\": "); json_int_min(hw->igpu_vclk_mhz, 1);
    printf(", \"dclk_mhz\": "); json_int_min(hw->igpu_dclk_mhz, 1);
    printf(", \"dpm_level\": "); json_str(hw->igpu_dpm_level[0] ? hw->igpu_dpm_level : NULL);
    printf(", \"power_state\": "); json_str(hw->igpu_pwr_state[0] ? hw->igpu_pwr_state : NULL);
    printf(", \"vbios\": "); json_str(hw->igpu_vbios[0] ? hw->igpu_vbios : NULL);
    printf("}");

    printf(",\n  \"fans\": {\"cpu_rpm\": "); json_int_min(hw->rpm_cpu, 0);
    printf(", \"gpu_rpm\": "); json_int_min(hw->rpm_gpu, 0);
    printf(", \"mid_rpm\": "); json_int_min(hw->rpm_mid, 0);
    printf(", \"has_mid\": %s", (hw->has_fan_mid || hw->has_fan_mid_rpm) ? "true" : "false");
    printf(", \"cpu_custom\": %s, \"gpu_custom\": %s, \"mid_custom\": %s",
           hw->fan_cpu_on ? "true" : "false", hw->fan_gpu_on ? "true" : "false",
           hw->fan_mid_on ? "true" : "false");
    printf(", \"acpi_temp_c\": ");
    if (hw->acpi_temp_mc > 0) printf("%.1f", hw->acpi_temp_mc / 1000.0);
    else fputs("null", stdout);
    printf("}");

    printf(",\n  \"memory\": {\"used_mb\": "); json_int_min(hw->mem_used_mb, 0);
    printf(", \"total_mb\": "); json_int_min(hw->mem_total_mb, 1);
    printf(", \"cached_mb\": "); json_int_min(hw->mem_cached_mb, 0);
    printf(", \"buffers_mb\": "); json_int_min(hw->mem_buffers_mb, 0);
    printf(", \"slab_mb\": "); json_int_min(hw->mem_slab_mb, 0);
    printf(", \"shmem_mb\": "); json_int_min(hw->mem_shmem_mb, 0);
    printf(", \"dirty_kb\": "); json_int_min(hw->mem_dirty_kb, 0);
    printf(", \"swap_used_mb\": "); json_int_min(hw->swap_used_mb, 0);
    printf(", \"swap_total_mb\": "); json_int_min(hw->swap_total_mb, 0);
    printf(", \"zram_algo\": "); json_str(hw->zram_algo[0] ? hw->zram_algo : NULL);
    printf(", \"zram_orig_mb\": "); json_int_min(hw->zram_orig_mb, 0);
    printf(", \"zram_compr_mb\": "); json_int_min(hw->zram_compr_mb, 0);
    printf(", \"ram_alarm\": %s}", hw->ram_alarm ? "true" : "false");

    printf(",\n  \"storage\": {\"root_used_mb\": "); json_int_min(hw->fs_used_mb, 0);
    printf(", \"root_total_mb\": "); json_int_min(hw->fs_total_mb, 1);
    printf(", \"nvme\": [");
    for (int i = 0; i < hw->nvme_temp_n; i++) {
        printf("%s{\"model\": ", i ? ", " : "");
        json_str(hw->nvme_model[i][0] ? hw->nvme_model[i] : NULL);
        printf(", \"size_gb\": "); json_int_min(hw->nvme_size_gb[i], 1);
        printf(", \"scheduler\": "); json_str(hw->nvme_sched[i][0] ? hw->nvme_sched[i] : NULL);
        printf(", \"temp_c\": ");
        if (hw->nvme_temp_mc[i] > 0) printf("%.1f", hw->nvme_temp_mc[i] / 1000.0);
        else printf("%d", hw->nvme_temp[i]);
        printf(", \"sensor_max_c\": "); json_int_min(hw->nvme_sensor_max[i], 1);
        printf("}");
    }
    printf("]}");

    printf(",\n  \"network\": {\"interfaces\": [");
    for (int i = 0; i < hw->net_n; i++) {
        printf("%s{\"name\": ", i ? ", " : "");
        json_str(hw->net_if[i]);
        printf(", \"up\": %s, \"wifi\": %s, \"mtu\": ",
               hw->net_up[i] ? "true" : "false",
               hw->net_is_wifi[i] ? "true" : "false");
        json_int_min(hw->net_mtu[i], 1);
        printf(", \"speed_mbps\": "); json_int_min(hw->net_speed[i], 1);
        printf(", \"rx_bytes\": %lld, \"tx_bytes\": %lld, \"rx_err\": ",
               hw->net_rx[i], hw->net_tx[i]);
        json_ll(hw->net_rx_err[i]);
        printf(", \"tx_err\": "); json_ll(hw->net_tx_err[i]);
        printf(", \"rx_drop\": "); json_ll(hw->net_rx_drop[i]);
        printf(", \"tx_drop\": "); json_ll(hw->net_tx_drop[i]);
        printf("}");
    }
    printf("], \"rx_total_bytes\": "); json_ll(hw->net_rx_tot);
    printf(", \"tx_total_bytes\": "); json_ll(hw->net_tx_tot);
    printf(", \"wifi_if\": "); json_str(hw->wifi_if[0] ? hw->wifi_if : NULL);
    printf(", \"wifi_link_pct\": "); json_int_min(hw->wifi_link_pct, 0);
    printf(", \"wifi_dbm\": ");
    if (hw->wifi_level_dbm < 0) printf("%d", hw->wifi_level_dbm); else fputs("null", stdout);
    printf("}");

    printf(",\n  \"load\": {\"m1\": "); json_dbl(hw->load1, "%.2f");
    printf(", \"m5\": "); json_dbl(hw->load5, "%.2f");
    printf(", \"m15\": "); json_dbl(hw->load15, "%.2f");
    printf("}");

    printf(",\n  \"psi\": {\"cpu\": "); json_dbl(hw->psi_cpu, "%.2f");
    printf(", \"mem\": "); json_dbl(hw->psi_mem, "%.2f");
    printf(", \"io\": "); json_dbl(hw->psi_io, "%.2f");
    printf("}");

    printf(",\n  \"power\": {\"profile\": "); json_str(hw_profile_name(hw->profile));
    printf(", \"asusd_ac\": "); json_asusd_auto(hw->asusd_ac);
    printf(", \"asusd_bat\": "); json_asusd_auto(hw->asusd_bat);
    printf(", \"epp\": "); json_str(hw->epp != HW_EPP_UNKNOWN ? hw_epp_name(hw->epp) : NULL);
    printf(", \"pl1_w\": "); json_int_min(hw->pl1, 1);
    printf(", \"pl2_w\": "); json_int_min(hw->pl2, 1);
    printf(", \"pl3_w\": ");
    if (hw->pl_n == 2) fputs("null", stdout); else json_int_min(hw->pl3, 1);
    printf(", \"pl_count\": %d", hw->pl_n);
    printf(", \"pl_off\": %s", hw->pl_off ? "true" : "false");
    printf(", \"nv_boost_w\": "); json_int_min(hw->nv_boost, 1);
    printf(", \"nv_temp_c\": "); json_int_min(hw->nv_temp, 1);
    printf(", \"cpu_boost\": %s}", hw->cpu_boost ? "true" : "false");

    printf(",\n  \"battery\": {\"pct\": "); json_int_min(hw->bat_pct, 0);
    printf(", \"status\": "); json_str(hw->bat_status[0] ? hw->bat_status : NULL);
    printf(", \"ac_online\": %s", hw->ac_online ? "true" : "false");
    printf(", \"charge_mode\": "); json_str(hw_charge_mode_json(hw->charge_mode));
    printf(", \"power_mw\": ");
    if (hw->bat_mw_known) printf("%d", hw->bat_mw); else fputs("null", stdout);
    printf(", \"now_mwh\": "); json_int_min(hw->bat_now_mwh, 0);
    printf(", \"full_mwh\": "); json_int_min(hw->bat_full_mwh, 1);
    printf(", \"design_mwh\": "); json_int_min(hw->bat_design_mwh, 1);
    printf(", \"cycles\": "); json_int_min(hw->bat_cycles, 0);
    printf(", \"technology\": "); json_str(hw->bat_tech[0] ? hw->bat_tech : NULL);
    printf(", \"model\": "); json_str(hw->bat_model[0] ? hw->bat_model : NULL);
    printf(", \"limit_pct\": "); json_int_min(hw->bat_limit, 1);
    printf(", \"health_pct\": "); json_int_min(hw->bat_health, 0);
    printf(", \"pd_in_mw\": ");
    if (hw->pd_n > 0) printf("%d", hw->pd_in_mw); else fputs("null", stdout);
    printf("}");

    printf(",\n  \"display\": {\"hz\": "); json_int_min(hw->hz_cur, 1);
    printf(", \"backend\": "); json_str(d ? d->name : NULL);
    printf(", \"modes\": [");
    for (int i = 0; i < hw->hz_count; i++)
        printf("%s%d", i ? ", " : "", hw->hz_modes[i]);
    printf("], \"panel_od\": %s}", hw->panel_od ? "true" : "false");

    printf(",\n  \"keyboard\": {\"brightness\": "); json_str(hw_kbd_name(hw->kbd));
    printf(", \"aura\": {\"supported\": %s, \"mode\": ", hw->has_aura ? "true" : "false");
    if (hw->has_aura) {
        char lab[24];
        json_str(hw_aura_mode_label(hw->aura_mode, lab, sizeof(lab)));
    } else {
        fputs("null", stdout);
    }
    printf(", \"rgb\": ");
    if (hw->has_aura && hw->aura_rgb >= 0) printf("\"%06x\"", hw->aura_rgb);
    else fputs("null", stdout);
    printf(", \"effects\": ");
    if (hw->has_aura) {
        char effs[32];
        json_str(hw_aura_effects_label(hw, effs, sizeof(effs)));
    } else {
        fputs("null", stdout);
    }
    printf("}}\n}\n");
    return 0;
}

static volatile sig_atomic_t s_watch_run = 1;
static void watch_stop(int sig) { (void)sig; s_watch_run = 0; }

int cmd_watch(hw_state_t *hw)
{
    struct sigaction sa = {0};
    sa.sa_handler = watch_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    setvbuf(stdout, NULL, _IONBF, 0);
    printf("ctron watch — Ctrl-C stops\n");
    while (s_watch_run) {
        char tc[16], tg[16], hz[16], rc[16], rg[16], bp[16], pwr[24];
        hw_refresh_fast(hw);
        hw_fmt_power(pwr, sizeof(pwr), hw->bat_mw_known, hw->bat_mw);
        if (hw->has_fan_mid_rpm || hw->rpm_mid >= 0) {
            char rm[16];
            printf("\r %3s°C  GPU %3s°C  %4s MHz  fan %4s/%4s/%4s rpm  BAT %3s%% %-11s %s  %s   ",
                   dash_if(tc, sizeof(tc), hw->cpu_temp),
                   dash_if(tg, sizeof(tg), hw->gpu_temp),
                   hw->cpu_mhz_cur > 0 ? dash_if(hz, sizeof(hz), hw->cpu_mhz_cur) : "--",
                   dash_if(rc, sizeof(rc), hw->rpm_cpu),
                   dash_if(rg, sizeof(rg), hw->rpm_gpu),
                   dash_if(rm, sizeof(rm), hw->rpm_mid),
                   dash_if(bp, sizeof(bp), hw->bat_pct),
                   hw->bat_status[0] ? hw->bat_status : "--",
                   pwr, hw_profile_name(hw->profile));
        } else {
            printf("\r %3s°C  GPU %3s°C  %4s MHz  fan %4s/%4s rpm  BAT %3s%% %-11s %s  %s   ",
                   dash_if(tc, sizeof(tc), hw->cpu_temp),
                   dash_if(tg, sizeof(tg), hw->gpu_temp),
                   hw->cpu_mhz_cur > 0 ? dash_if(hz, sizeof(hz), hw->cpu_mhz_cur) : "--",
                   dash_if(rc, sizeof(rc), hw->rpm_cpu),
                   dash_if(rg, sizeof(rg), hw->rpm_gpu),
                   dash_if(bp, sizeof(bp), hw->bat_pct),
                   hw->bat_status[0] ? hw->bat_status : "--",
                   pwr, hw_profile_name(hw->profile));
        }
        usleep((useconds_t)g_prefs.poll_ms * 1000);
    }
    printf("\n");
    return 0;
}

/* --csv: append one row per poll tick for external graphing. Unknown
 * sensors are EMPTY fields (--), never fabricated values — the same
 * honest-reads rule as the TUI. Header written once per new file, so
 * consecutive runs append cleanly. */
static void csv_val(char *out, size_t n, int v)
{
    if (v < 0)
        out[0] = '\0';
    else
        snprintf(out, n, "%d", v);
}

static void csv_dval(char *out, size_t n, double v)
{
    if (v < 0)
        out[0] = '\0';
    else
        snprintf(out, n, "%.0f", v);
}

int cmd_csv(hw_state_t *hw, const char *path)
{
    /* columns this build writes — the header and the row must agree */
    enum { CSV_COLS = 22 };
    /* Open once with O_NOFOLLOW|O_CLOEXEC (mode 0600) so a planted symlink
     * in a shared dir (e.g. /tmp) is never followed and header verification
     * has no TOCTOU gap against the append stream. */
    int fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errno == ELOOP)
            fprintf(stderr, "ctron: refusing to write symlink %s\n", path);
        else
            fprintf(stderr, "ctron: cannot write %s\n", path);
        return 1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "ctron: %s is not a regular file\n", path);
        close(fd);
        return 1;
    }
    bool new = (st.st_size == 0);
    if (!new) {
        /* appending to an old file: verify its header matches the
         * current column count, or rows would silently misalign */
        char hl[512];
        ssize_t n = pread(fd, hl, sizeof hl - 1, 0);
        if (n <= 0) {
            new = true;
        } else {
            hl[n] = '\0';
            hl[strcspn(hl, "\r\n")] = '\0';
            int hdr_cols = 1;
            for (const char *p = hl; *p; p++)
                if (*p == ',')
                    hdr_cols++;
            if (hdr_cols != CSV_COLS) {
                fprintf(stderr,
                        "ctron: %s has a %d-column header, this build "
                        "writes %d — start a new file\n",
                        path, hdr_cols, CSV_COLS);
                close(fd);
                return 1;
            }
        }
    }
    FILE *f = fdopen(fd, "a");
    if (!f) {
        close(fd);
        fprintf(stderr, "ctron: cannot write %s\n", path);
        return 1;
    }
    setvbuf(f, NULL, _IOLBF, 0);
    if (new)
        fprintf(f, "epoch,cpu_temp_c,igpu_temp_c,gpu_temp_c,cpu_mhz,gpu_mhz,"
                   "gpu_util_pct,gpu_mw,fan_cpu_rpm,fan_gpu_rpm,bat_pct,bat_mw,"
                   "load1,wifi_signal_pct,busiest_util_pct,cpu_pkg_mw,"
                   "mem_used_mb,swap_used_mb,disk_rd_bs,disk_wr_bs,"
                   "net_rx_bs,net_tx_bs\n");

    struct sigaction sa = {0};
    sa.sa_handler = watch_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    fprintf(stderr, "ctron csv — %s (%s) — Ctrl-C stops\n", path,
            new ? "new file" : "appending");
    /* rate counters: the same delta rule as the TUI sampler — first
     * tick has no baseline and stays empty, never a spike */
    long long prev_rd = -1, prev_wr = -1, prev_rx = -1, prev_tx = -1;
    long prev_ms = -1;
    while (s_watch_run) {
        char t[16], ti[16], tg[16], mc[16], mg[16], gu[16], gw[16],
             fc[16], fg[16], bp[16], bm[16], l1[16], wl[16], bu[16],
             ap[16], mu[16], su[16], rd[20], wr[20], rx[20], tx[20];
        hw_refresh_fast(hw);
        long now_ms = ut_mono_ms();
        double rd_bs = -1, wr_bs = -1, rx_bs = -1, tx_bs = -1;
        if (prev_ms > 0 && now_ms > prev_ms) {
            double dt = (double)(now_ms - prev_ms) / 1000.0;
            long long d;
            if (hw->disk_rd_sectors >= 0 && prev_rd >= 0) {
                d = hw->disk_rd_sectors - prev_rd;
                if (d >= 0)
                    rd_bs = (double)d * 512.0 / dt;
            }
            if (hw->disk_wr_sectors >= 0 && prev_wr >= 0) {
                d = hw->disk_wr_sectors - prev_wr;
                if (d >= 0)
                    wr_bs = (double)d * 512.0 / dt;
            }
            if (hw->net_rx_tot >= 0 && prev_rx >= 0) {
                d = hw->net_rx_tot - prev_rx;
                if (d >= 0)
                    rx_bs = (double)d / dt;
            }
            if (hw->net_tx_tot >= 0 && prev_tx >= 0) {
                d = hw->net_tx_tot - prev_tx;
                if (d >= 0)
                    tx_bs = (double)d / dt;
            }
        }
        prev_rd = hw->disk_rd_sectors;
        prev_wr = hw->disk_wr_sectors;
        prev_rx = hw->net_rx_tot;
        prev_tx = hw->net_tx_tot;
        prev_ms = now_ms;

        csv_val(t, sizeof t, hw->cpu_temp);
        csv_val(ti, sizeof ti, hw->igpu_temp);
        csv_val(tg, sizeof tg, hw->gpu_temp);
        csv_val(mc, sizeof mc, hw->cpu_mhz_cur);
        csv_val(mg, sizeof mg, hw->gpu_mhz);
        csv_val(gu, sizeof gu, hw->gpu_util);
        csv_val(gw, sizeof gw, hw->gpu_mw);
        csv_val(fc, sizeof fc, hw->rpm_cpu);
        csv_val(fg, sizeof fg, hw->rpm_gpu);
        csv_val(bp, sizeof bp, hw->bat_pct);
        csv_val(bm, sizeof bm, hw->bat_mw_known ? hw->bat_mw : -1);
        if (hw->load1 >= 0)
            snprintf(l1, sizeof l1, "%.2f", hw->load1);
        else
            l1[0] = '\0';
        csv_val(wl, sizeof wl, hw->wifi_link_pct);
        csv_val(bu, sizeof bu, hw->busiest_util);
        csv_val(ap, sizeof ap, hw_apu_ppt_mw(hw));
        csv_val(mu, sizeof mu, hw->mem_used_mb);
        csv_val(su, sizeof su, hw->swap_used_mb);
        csv_dval(rd, sizeof rd, rd_bs);
        csv_dval(wr, sizeof wr, wr_bs);
        csv_dval(rx, sizeof rx, rx_bs);
        csv_dval(tx, sizeof tx, tx_bs);
        fprintf(f, "%ld,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,"
                   "%s,%s,%s,%s,%s,%s,%s\n",
                time(NULL), t, ti, tg, mc, mg, gu, gw, fc, fg, bp, bm, l1, wl,
                bu, ap, mu, su, rd, wr, rx, tx);
        usleep((useconds_t)g_prefs.poll_ms * 1000);
    }
    fclose(f);
    fprintf(stderr, "ctron csv — stopped\n");
    return 0;
}

static bool doctor_sysfs_writable(const char *path)
{
    if (!path || !path[0])
        return false;
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof(rp));
    return p != NULL && access(p, W_OK) == 0;
}

static void doctor_append_tok(char *buf, size_t n, const char *tok)
{
    size_t len = strlen(buf);
    snprintf(buf + len, n - len, "%s%s", len ? " · " : "", tok);
}

int cmd_doctor(hw_state_t *hw, bool as_json)
{
    char os[128] = "?", dir[400];
    ut_read_file("/etc/os-release", os, sizeof(os)); /* first line; fine */
    {
        FILE *f = fopen("/etc/os-release", "r");
        if (f) {
            char line[256];
            os[0] = '\0';
            while (fgets(line, sizeof(line), f)) {
                if (!strncmp(line, "PRETTY_NAME=", 12)) {
                    char *v = line + 12;
                    v += (*v == '"');
                    v[strcspn(v, "\"\n")] = '\0';
                    snprintf(os, sizeof(os), "%s", v);
                    break;
                }
            }
            fclose(f);
        }
    }
    settings_dir(dir, sizeof(dir));
    const display_ops_t *d = display_get();
    bool pl_sysfs = ut_path_exists("/sys/devices/platform/asus-nb-wmi/ppt_pl1_spl") ||
                    ut_path_exists("/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value") ||
                    hw->paths.rapl_msr[0] != '\0';
    bool thermald = hw_thermald_active();
    int smin, smax, pmin, pmax, fmin, fmax;
    bool pl_bios_lim = ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
    const char *pl_iface = hw->pl_mode == HW_PL_ARMOURY ? "armoury"
                         : hw->pl_mode == HW_PL_RYZEN_SMU ? "ryzen_smu"
                         : hw->pl_mode == HW_PL_RYZENADJ ? "ryzenadj"
                         : hw->pl_mode == HW_PL_INTEL_RAPL ? "intel_rapl"
                         : "legacy";
    const char *temp_sensor = hw->cpu_temp_src != HW_TEMP_NONE
                                  ? hw_temp_src_name(hw->cpu_temp_src)
                                  : NULL;
    const char *per_core_src = hw->has_core_temp
                                   ? (hw->cpu_temp_src == HW_TEMP_CORETEMP
                                          ? "coretemp" : "ryzen_smu")
                                   : NULL;
    const char *cputemp_iface = (hw->cpu_vendor == HW_CPU_AMD)
                                    ? (ctrl_has_ryzen_smu_tctl(hw)
                                           ? "ryzen_smu"
                                           : ((!ut_sys_root() && ut_have_cmd("ryzenadj"))
                                                  ? "ryzenadj" : NULL))
                                : (hw->cpu_vendor == HW_CPU_INTEL &&
                                   hw->tcc_iface != HW_TCC_NONE)
                                    ? "tcc_offset"
                                    : NULL;
    const char *igpu_drv = hw_igpu_drv_name(hw->igpu_drv);
    char topo[64] = "";
    hw_topology_fingerprint(hw, topo, sizeof topo);
    bool sudo_ok = !ut_sys_root() &&
                   ut_exec_argv((const char *[]){ "sudo", "-n", "true", NULL },
                                NULL, 0) == 0;

    /* Read-only W_OK checks for the 5 key rootless sysfs write domains
     * (contrib/99-ctron.rules + ctron.tmpfiles.conf). Zero writes. */
    bool w_fan_ex = false, w_fan = false;
    {
        char fbase[256], fp[300];
        if (hw->has_fan_curve && hw_path_fan_curve(hw, fbase, sizeof(fbase)) == 0 &&
            snprintf(fp, sizeof(fp), "%s/pwm1_enable", fbase) < (int)sizeof(fp) &&
            ut_path_exists(fp)) {
            w_fan_ex = true;
            w_fan = doctor_sysfs_writable(fp);
        }
    }
    const char *ppath = hw_platform_profile_path();
    bool w_prof_ex = ut_path_exists(ppath);
    bool w_prof = w_prof_ex && doctor_sysfs_writable(ppath);
    bool w_cpu_ex = false, w_cpu = false;
    if (hw->cpu_n > 0) {
        char cp[112];
        snprintf(cp, sizeof(cp),
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq",
                 hw->cpu_ids[0]);
        if (ut_path_exists(cp)) {
            w_cpu_ex = true;
            w_cpu = doctor_sysfs_writable(cp);
        }
    }
    bool w_bat_ex = false, w_bat = false;
    if (hw->paths.battery[0]) {
        char bp[340];
        if (ut_path_join(bp, sizeof(bp), hw->paths.battery,
                         "charge_control_end_threshold") == 0 &&
            ut_path_exists(bp)) {
            w_bat_ex = true;
            w_bat = doctor_sysfs_writable(bp);
        }
    }
    bool w_od_ex = false, w_od = false;
    {
        const char *od_attr = hw_armoury_panel_od_attr();
        char op[384] = "";
        if (od_attr)
            snprintf(op, sizeof(op),
                     "/sys/class/firmware-attributes/asus-armoury/attributes/%s/current_value",
                     od_attr);
        else if (ut_path_exists("/sys/devices/platform/asus-nb-wmi/panel_od"))
            snprintf(op, sizeof(op), "/sys/devices/platform/asus-nb-wmi/panel_od");
        if (op[0] && ut_path_exists(op)) {
            w_od_ex = true;
            w_od = doctor_sysfs_writable(op);
        }
    }

    if (as_json) {
        printf("{\n  \"version\": "); json_str(VERSION);
        printf(",\n  \"os\": "); json_str(os[0] ? os : NULL);
        printf(",\n  \"model\": "); json_str(hw->model);
        printf(",\n  \"is_asus\": %s", hw->is_asus ? "true" : "false");
        printf(",\n  \"cpu\": "); json_str(hw->cpu);
        printf(",\n  \"cpu_vendor\": "); json_str(hw_cpu_vendor_name(hw->cpu_vendor));
        printf(",\n  \"cpu_topology\": "); json_str(topo[0] ? topo : NULL);
        printf(",\n  \"capabilities\": {");
        printf("\"asusctl\": %s", hw->has_asusctl ? "true" : "false");
        printf(", \"armoury\": %s", hw->has_armoury ? "true" : "false");
        printf(", \"fan_curve\": %s", hw->has_fan_curve ? "true" : "false");
        printf(", \"fan_rpm\": %s", hw->has_fan_rpm ? "true" : "false");
        printf(", \"fan_mid\": %s", (hw->has_fan_mid || hw->has_fan_mid_rpm) ? "true" : "false");
        printf(", \"cpu_temp_c\": "); json_int_min(hw->cpu_temp, 0);
        printf(", \"cpu_temp_sensor\": "); json_str(temp_sensor);
        printf(", \"per_core_temp\": %s", hw->has_core_temp ? "true" : "false");
        printf(", \"per_core_source\": "); json_str(per_core_src);
        printf(", \"per_core_volt\": %s", hw->has_core_volt ? "true" : "false");
        printf(", \"power_limits_live\": %s", hw->pl_limits_live ? "true" : "false");
        printf(", \"nvidia_smi\": %s", hw->has_nvidia_smi ? "true" : "false");
        printf(", \"gpu_temp_c\": "); json_int_min(hw->gpu_temp, 0);
        printf(", \"gpu_clock_lock\": "); json_int_min(hw->gpu_clock_lock, 1);
        printf(", \"gpu_mhz_max\": "); json_int_min(hw->gpu_mhz_max, 1);
        printf(", \"igpu_driver\": "); json_str(igpu_drv);
        printf(", \"kbd_led\": %s", hw->has_kbd_led ? "true" : "false");
        printf(", \"kbd_rgb_mode\": %s", hw->has_kbd_rgb_mode ? "true" : "false");
        printf(", \"kbd_rgb_state\": %s", hw->has_kbd_rgb_state ? "true" : "false");
        printf(", \"aura\": %s", hw->has_aura ? "true" : "false");
        printf(", \"charge_mode\": "); json_str(hw_charge_mode_json(hw->charge_mode));
        printf(", \"asusd_linked_epp\": %s", hw->asusd_linked_epp ? "true" : "false");
        printf(", \"asusd_ppt_group\": %s", hw->asusd_ppt_group ? "true" : "false");
        printf(", \"pl_sysfs\": %s", pl_sysfs ? "true" : "false");
        printf(", \"pl_iface\": "); json_str(pl_iface);
        printf(", \"pl_count\": %d", hw->pl_n);
        printf(", \"pl_limits_bios\": %s", pl_bios_lim ? "true" : "false");
        printf(", \"thermald_active\": %s", thermald ? "true" : "false");
        printf(", \"cpu_temp_limit_iface\": "); json_str(cputemp_iface);
        printf(", \"display_backend\": "); json_str(d ? d->name : NULL);
        printf(", \"sysfs_write\": {\"fan\": %s, \"profile\": %s, \"cpufreq\": %s, \"battery\": %s, \"panel_od\": %s}",
               w_fan ? "true" : "false", w_prof ? "true" : "false",
               w_cpu ? "true" : "false", w_bat ? "true" : "false",
               w_od ? "true" : "false");
        printf(", \"sudo_nopass\": %s}", sudo_ok ? "true" : "false");
        printf(",\n  \"startup_snapshot\": ");
        json_str(g_prefs.startup_snapshot[0] ? g_prefs.startup_snapshot : NULL);
        printf(",\n  \"config_dir\": "); json_str(dir);
        printf("\n}\n");
        return 0;
    }

    printf("ctron doctor\n");
    printf("  os            : %s\n", os[0] ? os : "?");
    printf("  machine       : %s (%s)\n", hw->model, hw->is_asus ? "ASUS" : "not ASUS");
    printf("  cpu           : %s (%s)\n", hw->cpu, hw_cpu_vendor_name(hw->cpu_vendor));
    if (topo[0])
        printf("  cpu topology  : %s\n", topo);
    printf("  asusctl       : %s\n", hw->has_asusctl ? "yes" : "no");
    if (hw->asusd_linked_epp || hw->asusd_ppt_group) {
        printf("  asusd hooks   : WARNING:");
        if (hw->asusd_linked_epp)
            printf(" platform_profile_linked_epp=true (resets EPP on profile change)");
        if (hw->asusd_linked_epp && hw->asusd_ppt_group)
            printf(" ·");
        if (hw->asusd_ppt_group)
            printf(" PPT profile tunings enabled (overwrites PPT on profile/AC change)");
        printf("\n");
    } else if (hw->has_asusctl) {
        printf("  asusd hooks   : clean (no linked EPP / PPT takeover in asusd.ron)\n");
    }
    if (hw->charge_mode >= 0) {
        const char *cm = hw_charge_mode_name(hw->charge_mode);
        printf("  charger       : %s%s\n", cm ? cm : "unknown",
               hw->charge_mode == 2
                   ? " (NOTE: ASUS EC may cap Turbo/PPT on USB-C PD)" : "");
    }
    printf("  asus-armoury  : %s\n", hw->has_armoury ? "yes" : "no");
    printf("  fan curve     : %s\n",
           hw->has_fan_curve
               ? (hw->has_fan_mid ? "hwmon asus_custom_fan_curve (3 fans: CPU/GPU/MID)"
                                  : "hwmon asus_custom_fan_curve")
               : "missing");
    printf("  fan rpm       : %s\n",
           hw->has_fan_rpm
               ? (hw->has_fan_mid_rpm ? "hwmon asus (3 fans)" : "hwmon asus")
               : "missing");
    {
        char t1[16], t2[16];
        printf("  cpu temp      : %s °C (%s", dash_if(t1, sizeof(t1), hw->cpu_temp),
               temp_sensor ? temp_sensor : "none");
        if (hw->cpu_tjmax_c > 0)
            printf(" · TjMax %d °C", hw->cpu_tjmax_c);
        printf(")\n");
        if (hw->cpu_vendor == HW_CPU_INTEL) {
            int tlo = 0, thi = 0;
            printf("  per-core temp : %s\n",
                   hw->has_core_temp ? "yes (coretemp)" : "unavailable");
            if (ctrl_cpu_temp_range(hw, &tlo, &thi)) {
                char tl[16];
                printf("  TCC offset    : yes (%s; range %d–%d °C, live %s °C)\n",
                       hw->tcc_iface == HW_TCC_COOLING ? "cooling_device" : "tcc_offset",
                       tlo, thi, dash_if(tl, sizeof(tl), hw->cpu_temp_lim));
            } else
                printf("  TCC offset    : unavailable (unsupported model or firmware-locked)\n");
        } else if (hw->has_core_temp) {
            printf("  ryzen_smu     : yes (pm_table 0x%06x; per-core temp, power, voltage & SMU limits)\n",
                   hw->ryzen_smu_pm_ver);
        } else if (hw->ryzen_smu_pm_ver != 0 &&
                   hw_ryzen_smu_ver_supported(hw->ryzen_smu_pm_ver)) {
            printf("  ryzen_smu     : yes (pm_table 0x%06x; live SMU limits & Tctl)\n",
                   hw->ryzen_smu_pm_ver);
        } else if (hw->ryzen_smu_pm_ver != 0) {
            printf("  ryzen_smu     : loaded (pm_table 0x%06x unsupported)\n",
                   hw->ryzen_smu_pm_ver);
        } else {
            printf("  ryzen_smu     : not loaded (optional; per-core temp, voltage & native SMU writes)\n");
        }
        printf("  nvidia-smi    : %s (%s °C)\n", hw->has_nvidia_smi ? "yes" : "no",
               dash_if(t2, sizeof(t2), hw->gpu_temp));
        printf("  iGPU driver   : %s\n", igpu_drv ? igpu_drv : "none");
        printf("  gpu clock lock: %s%s\n",
               hw->gpu_clock_lock > 0 ? "locked (this session)" : "driver default",
               hw->gpu_mhz_max > 0 ? "" : " (max unknown)");
        if (hw->gpu_mhz_max > 0)
            printf("  gpu clock max : %d MHz (lock: --gpu-clock <mhz>|reset)\n",
                   hw->gpu_mhz_max);
    }
    printf("  kbd led       : %s\n", hw->has_kbd_led ? "asus::kbd_backlight" : "missing");
    if (hw->has_aura) {
        char lab[24], effs[32];
        const char *asrc = (hw->has_kbd_rgb_mode && hw->has_asusctl)
                               ? "kbd_rgb_mode + asusd"
                           : hw->has_kbd_rgb_mode ? "kbd_rgb_mode sysfs"
                           : "asusd";
        printf("  aura          : single-zone TUF keyboard (%s) · %s",
               asrc, hw_aura_mode_label(hw->aura_mode, lab, sizeof(lab)));
        if (hw->aura_rgb >= 0)
            printf(" #%06x", hw->aura_rgb);
        printf("\n  aura effects  : %s\n", hw_aura_effects_label(hw, effs, sizeof(effs)));
    } else {
        printf("  aura          : no TUF kbd_rgb_mode or asusd aura interface\n");
    }
    if (hw->has_kbd_rgb_state) {
        if (hw->aura_pwr_boot >= 0 && hw->aura_pwr_awake >= 0 && hw->aura_pwr_sleep >= 0)
            printf("  kbd rgb power : boot=%s awake=%s sleep=%s (kbd_rgb_state)\n",
                   hw->aura_pwr_boot ? "on" : "off",
                   hw->aura_pwr_awake ? "on" : "off",
                   hw->aura_pwr_sleep ? "on" : "off");
        else
            printf("  kbd rgb power : kbd_rgb_state (write-only; --aura-power boot,awake,sleep)\n");
    }
    printf("  pl sysfs      : %s\n", pl_sysfs ? "yes" : "no");
    printf("  pl iface      : %s (%d limits)\n",
           hw->pl_mode == HW_PL_ARMOURY
             ? (hw->pl_limits_live
                    ? "armoury firmware-attributes (live read-back)"
                    : "armoury firmware-attributes")
           : hw->pl_mode == HW_PL_RYZEN_SMU
             ? (hw->pl_limits_live
                    ? "ryzen_smu MP1 mailbox (live pm_table read-back)"
                    : "ryzen_smu MP1 mailbox")
           : hw->pl_mode == HW_PL_RYZENADJ ? "ryzenadj (sudo -n; fallback)"
           : hw->pl_mode == HW_PL_INTEL_RAPL
             ? (hw->paths.rapl_mmio[0]
                    ? "intel-rapl powercap (MSR+MMIO, live read-back)"
                    : "intel-rapl powercap (MSR, live read-back)")
           : "legacy nb-wmi (unverifiable)",
           hw->pl_n);
    if (pl_bios_lim) {
        const char *lsrc = (hw->pl_mode == HW_PL_INTEL_RAPL)
                               ? "intel-rapl max_power_uw" : "armoury BIOS";
        if (hw->pl_n == 2)
            printf("  pl limits     : %s (%d–%d / %d–%d W)\n",
                   lsrc, smin, smax, pmin, pmax);
        else
            printf("  pl limits     : %s (%d–%d / %d–%d / %d–%d W)\n",
                   lsrc, smin, smax, pmin, pmax, fmin, fmax);
    } else if (hw->pl_mode == HW_PL_INTEL_RAPL) {
        printf("  pl limits     : unavailable from powercap (max_power_uw absent; pl off disabled)\n");
    } else {
        printf("  pl limits     : unavailable from BIOS (asus-armoury ENODEV; pl off disabled)\n");
    }
    if (thermald)
        printf("  thermald      : active (WARNING: may override ctron PL1/PL2 limits)\n");
    else if (hw->cpu_vendor == HW_CPU_INTEL)
        printf("  thermald      : not running\n");
    if (hw->cpu_vendor == HW_CPU_INTEL && hw->paths.rapl_msr[0]) {
        if (hw->cache.rapl_energy_denied[0])
            printf("  rapl energy   : root-only (0400, CVE-2020-8694; see SECURITY.md)\n");
        else if (hw->cache.rapl_primed[0])
            printf("  rapl energy   : readable (intel-rapl energy_uj)\n");
        else
            printf("  rapl energy   : unavailable\n");
    }
    printf("  display       : %s\n", d ? d->name : "no backend detected");
    {
        char wr_ok[96] = "", wr_ro[96] = "";
        if (w_fan_ex)  doctor_append_tok(w_fan  ? wr_ok : wr_ro, 96, "fan");
        if (w_prof_ex) doctor_append_tok(w_prof ? wr_ok : wr_ro, 96, "profile");
        if (w_cpu_ex)  doctor_append_tok(w_cpu  ? wr_ok : wr_ro, 96, "cpufreq");
        if (w_bat_ex)  doctor_append_tok(w_bat  ? wr_ok : wr_ro, 96, "battery");
        if (w_od_ex)   doctor_append_tok(w_od   ? wr_ok : wr_ro, 96, "panel_od");
        if (wr_ok[0] && !wr_ro[0])
            printf("  sysfs write   : %s (direct rootless)\n", wr_ok);
        else if (wr_ok[0] && wr_ro[0])
            printf("  sysfs write   : direct [%s] · read-only [%s]\n", wr_ok, wr_ro);
        else if (wr_ro[0])
            printf("  sysfs write   : read-only [%s] (install contrib/99-ctron.rules + ctron group)\n", wr_ro);
    }
    printf("  sudo -n       : %s\n", sudo_ok ? "passwordless" : "unavailable");
    if (!g_prefs.startup_snapshot[0])
        printf("  boot snapshot : off\n");
    else
        printf("  boot snapshot : %s%s\n", g_prefs.startup_snapshot,
               profile_exists(g_prefs.startup_snapshot) ? "" : " (missing!)");
    printf("  config        : %s\n", dir);
    return 0;
}

