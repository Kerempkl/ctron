#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hw_internal.h"
#include "settings.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <unistd.h>

/* ---- battery power --------------------------------------------------- */

/* Battery power. ASUS reports current_now as a positive magnitude and
 * puts the direction in `status`, so the sign is applied here.
 * power_now is µW; otherwise µA * µV. */
static void read_bat_power(hw_state_t *hw, const char *bat)
{
    char path[340];
    long long uw = 0;
    bool have = false;

    hw->bat_mw_known = false;
    hw->bat_mw = 0;

    if (ut_path_join(path, sizeof(path), bat, "power_now") == 0) {
        int v = ut_read_int(path);
        if (v >= 0) {
            uw = v;
            have = true;
        }
    }
    if (!have &&
        ut_path_join(path, sizeof(path), bat, "current_now") == 0) {
        int ua = ut_read_int(path);
        int uv = -1;
        if (ut_path_join(path, sizeof(path), bat, "voltage_now") == 0)
            uv = ut_read_int(path);
        if (ua >= 0 && uv > 0) {
            uw = (long long)ua * (long long)uv / 1000000LL; /* µW */
            have = true;
        }
    }
    if (!have)
        return;

    int mag = (int)(uw / 1000LL); /* mW */
    if (mag < 0)
        mag = 0;
    if (ut_ascii_ieq(hw->bat_status, "Charging"))
        hw->bat_mw = -mag;
    else if (ut_ascii_ieq(hw->bat_status, "Discharging"))
        hw->bat_mw = mag;
    else
        hw->bat_mw = 0;
    hw->bat_mw_known = true;
}

/* ---- GPU temperature & telemetry (cached) ---------------------------- */

/* PCI display function of vendor 0x10de. Cached on hw->paths; an empty
 * path means there is no runtime file and the query may proceed. */
static int gpu_runtime_status(hw_state_t *hw, char *out, size_t n)
{
    DIR *d;
    struct dirent *de;

    if (!hw->paths.gpu_rt_looked) {
        hw->paths.gpu_rt_looked = true;
        char dirp[640];
        const char *dp = ut_sys_path("/sys/bus/pci/devices", dirp, sizeof dirp);
        d = dp ? opendir(dp) : NULL;
        if (d) {
            while ((de = readdir(d)) != NULL) {
                char vp[360], cp[360], vb[16], cb[16];
                if (de->d_name[0] == '.')
                    continue;
                snprintf(vp, sizeof(vp),
                         "/sys/bus/pci/devices/%s/vendor", de->d_name);
                snprintf(cp, sizeof(cp),
                         "/sys/bus/pci/devices/%s/class", de->d_name);
                if (ut_read_file(vp, vb, sizeof(vb)) != 0)
                    continue;
                if (strcmp(vb, "0x10de") != 0)
                    continue;
                if (ut_read_file(cp, cb, sizeof(cb)) != 0)
                    continue;
                if (strncmp(cb, "0x03", 4) != 0)
                    continue;
                snprintf(hw->paths.gpu_rt, sizeof(hw->paths.gpu_rt),
                         "/sys/bus/pci/devices/%s/power/runtime_status",
                         de->d_name);
                break;
            }
            closedir(d);
        }
    }
    if (!hw->paths.gpu_rt[0])
        return -1;
    return ut_read_file(hw->paths.gpu_rt, out, n);
}

/* One extended nvidia-smi query per 2 s: temperature (with fractional °C),
 * power draw, clocks (gfx/mem/video), utilization (SM/mem/NVENC/NVDEC),
 * VRAM, enforced TGP cap, PCIe link gen/width, thermal headroom, pstate,
 * and clocks_event_reasons flags. Fields the driver reports as "[N/A]"
 * stay -1/empty; the whole query goes dark when the temp toggle is off or
 * the dGPU is suspended so nvidia-smi never wakes a sleeping GPU.
 * Drivers lacking newer fields reject the whole query, so a failure latches
 * down a 3-tier ladder (0 full 26-field -> 1 compat 23 -> 2 basic 6-field). */
static void gpu_cache_clear(hw_cache_t *c)
{
    c->gpu_temp = c->gpu_temp_mc = c->gpu_mw = c->gpu_mhz = c->gpu_util = -1;
    c->gpu_vu = c->gpu_vt = -1;
    c->gpu_mem_mhz = c->gpu_vid_mhz = -1;
    c->gpu_mem_util = c->gpu_enc_util = c->gpu_dec_util = -1;
    c->gpu_pwr_limit_mw = -1;
    c->gpu_pcie_gen = c->gpu_pcie_width = c->gpu_tlimit_c = -1;
    c->gpu_pstate[0] = '\0';
    c->gpu_reasons = 0;
}

static void gpu_query_cached(hw_state_t *hw)
{
    hw_cache_t *c = &hw->cache;
    long now = ut_mono_ms();
    char runtime[32];
    const char *st = NULL;

    hw->gpu_rt_state[0] = '\0';
    if (gpu_runtime_status(hw, runtime, sizeof(runtime)) == 0) {
        st = runtime;
        snprintf(hw->gpu_rt_state, sizeof hw->gpu_rt_state, "%.15s", runtime);
    }
    if (!hw_gpu_temp_allowed(g_prefs.gpu_temp, st)) {
        gpu_cache_clear(c);
        c->gpu_last_ms = now;
    } else if (c->gpu_last_ms == 0 || now - c->gpu_last_ms >= 2000) {
        char out[512] = {0};
        int rc = -1;
        if (c->gpu_query_tier == 0) {
            const char *q0[] = {
                "nvidia-smi",
                "--query-gpu=temperature.gpu,power.draw,"
                "clocks.current.graphics,utilization.gpu,memory.used,"
                "memory.total,pstate,"
                "clocks_event_reasons.gpu_idle,"
                "clocks_event_reasons.applications_clocks_setting,"
                "clocks_event_reasons.sw_power_cap,"
                "clocks_event_reasons.hw_slowdown,"
                "clocks_event_reasons.sync_boost,"
                "clocks_event_reasons.sw_thermal_slowdown,"
                "clocks_event_reasons.hw_thermal_slowdown,"
                "clocks_event_reasons.hw_power_brake_slowdown,"
                "clocks_event_reasons.board_limit,"
                "clocks_event_reasons.reliability,"
                "clocks.current.memory,clocks.current.video,"
                "utilization.memory,utilization.encoder,utilization.decoder,"
                "enforced.power.limit,pcie.link.gen.current,"
                "pcie.link.width.current,temperature.gpu.tlimit",
                "--format=csv,noheader,nounits", NULL
            };
            rc = ut_exec_argv(q0, out, sizeof(out));
            if (rc != 0)
                c->gpu_query_tier = 1;
        }
        if (c->gpu_query_tier == 1) {
            const char *q1[] = {
                "nvidia-smi",
                "--query-gpu=temperature.gpu,power.draw,"
                "clocks.current.graphics,utilization.gpu,memory.used,"
                "memory.total,pstate,"
                "clocks_event_reasons.gpu_idle,"
                "clocks_event_reasons.applications_clocks_setting,"
                "clocks_event_reasons.sw_power_cap,"
                "clocks_event_reasons.hw_slowdown,"
                "clocks_event_reasons.sync_boost,"
                "clocks_event_reasons.sw_thermal_slowdown,"
                "clocks_event_reasons.hw_thermal_slowdown,"
                "clocks_event_reasons.hw_power_brake_slowdown,"
                "clocks_event_reasons.board_limit,"
                "clocks_event_reasons.reliability,"
                "clocks.current.memory,clocks.current.video,"
                "utilization.memory,enforced.power.limit,"
                "pcie.link.gen.current,pcie.link.width.current",
                "--format=csv,noheader,nounits", NULL
            };
            rc = ut_exec_argv(q1, out, sizeof(out));
            if (rc != 0)
                c->gpu_query_tier = 2;
        }
        if (c->gpu_query_tier >= 2) {
            const char *q2[] = {
                "nvidia-smi",
                "--query-gpu=temperature.gpu,power.draw,"
                "clocks.current.graphics,utilization.gpu,"
                "memory.used,memory.total",
                "--format=csv,noheader,nounits", NULL
            };
            rc = ut_exec_argv(q2, out, sizeof(out));
        }
        if (rc == 0) {
            hw_gpu_sample_t gs;
            hw_parse_gpu_sample_csv(out, c->gpu_query_tier, &gs);
            c->gpu_temp = gs.temp;
            c->gpu_temp_mc = gs.temp_mc;
            c->gpu_mw = gs.mw;
            c->gpu_mhz = gs.mhz;
            c->gpu_util = gs.util;
            c->gpu_vu = gs.vram_used;
            c->gpu_vt = gs.vram_total;
            c->gpu_mem_mhz = gs.mem_mhz;
            c->gpu_vid_mhz = gs.vid_mhz;
            c->gpu_mem_util = gs.mem_util;
            c->gpu_enc_util = gs.enc_util;
            c->gpu_dec_util = gs.dec_util;
            c->gpu_pwr_limit_mw = gs.pwr_limit_mw;
            c->gpu_pcie_gen = gs.pcie_gen;
            c->gpu_pcie_width = gs.pcie_width;
            c->gpu_tlimit_c = gs.tlimit_c;
            snprintf(c->gpu_pstate, sizeof c->gpu_pstate, "%s", gs.pstate);
            c->gpu_reasons = c->gpu_pstate[0] ? gs.reasons : 0;
        } else {
            gpu_cache_clear(c);
        }
        c->gpu_last_ms = now;
    }
    hw->gpu_temp = c->gpu_temp;
    hw->gpu_temp_mc = c->gpu_temp_mc;
    hw->gpu_mw = c->gpu_mw;
    hw->gpu_mhz = c->gpu_mhz;
    hw->gpu_util = c->gpu_util;
    hw->gpu_vram_used_mb = c->gpu_vu;
    hw->gpu_vram_total_mb = c->gpu_vt;
    hw->gpu_mem_mhz = c->gpu_mem_mhz;
    hw->gpu_vid_mhz = c->gpu_vid_mhz;
    hw->gpu_mem_util = c->gpu_mem_util;
    hw->gpu_enc_util = c->gpu_enc_util;
    hw->gpu_dec_util = c->gpu_dec_util;
    hw->gpu_pwr_limit_mw = c->gpu_pwr_limit_mw;
    hw->gpu_pcie_gen = c->gpu_pcie_gen;
    hw->gpu_pcie_width = c->gpu_pcie_width;
    hw->gpu_tlimit_c = c->gpu_tlimit_c;
    snprintf(hw->gpu_pstate, sizeof hw->gpu_pstate, "%s", c->gpu_pstate);
    hw->gpu_throttle = c->gpu_reasons;
}

/* ---- telemetry extras: cheap procfs/sysfs reads, path-cached -------- */

static int hwmon_read_int(const char *base, const char *leaf, long *out)
{
    char p[320];
    if (!base || ut_path_join(p, sizeof(p), base, leaf) != 0)
        return -1;
    int v = ut_read_int(p);
    if (v < 0)
        return -1;
    if (out)
        *out = v;
    return 0;
}

/* USB-C PD source ports (ucsi power supplies, type "USB"): the
 * voltage/current contract each port reports — only online ports count
 * toward pd_in_mw so an unplugged port carrying a stale 5V/3A descriptor
 * (online=0) never shows phantom input watts. */
static void read_pd_ports(hw_state_t *hw)
{
    hw->pd_n = 0;
    hw->pd_in_mw = 0;
    for (int i = 0; i < 4; i++) {
        hw->pd_online[i] = false;
        hw->pd_mw[i] = hw->pd_mv[i] = hw->pd_ma[i] = -1;
        hw->pd_status[i][0] = '\0';
    }
    char pat[640];
    const char *gp = ut_sys_path("/sys/class/power_supply/*", pat, sizeof pat);
    glob_t g;
    if (!gp || glob(gp, GLOB_NOSORT, NULL, &g) != 0)
        return;
    char p[512], tbuf[32];
    for (size_t i = 0; i < g.gl_pathc && hw->pd_n < 4; i++) {
        const char *canon = ut_sys_unroot(g.gl_pathv[i]);
        if (ut_path_join(p, sizeof p, canon, "type") != 0)
            continue;
        if (ut_read_file(p, tbuf, sizeof tbuf) != 0 ||
            strncmp(tbuf, "USB", 3) != 0)
            continue;
        int idx = hw->pd_n++;
        int on = 1;
        if (ut_path_join(p, sizeof p, canon, "online") == 0) {
            int ov = ut_read_int(p);
            if (ov >= 0)
                on = ov;
        }
        hw->pd_online[idx] = (on != 0);
        if (ut_path_join(p, sizeof p, canon, "status") == 0)
            ut_read_file(p, hw->pd_status[idx], sizeof hw->pd_status[idx]);
        int v = -1, a = -1;
        if (ut_path_join(p, sizeof p, canon, "voltage_now") == 0)
            v = ut_read_int(p);
        if (ut_path_join(p, sizeof p, canon, "current_now") == 0)
            a = ut_read_int(p);
        if (v > 0)
            hw->pd_mv[idx] = v / 1000;
        if (a >= 0)
            hw->pd_ma[idx] = a / 1000;
        if (on && v > 0 && a > 0) { /* µV * µA = 1e-12 W -> mW */
            int mw = (int)((long long)v * a / 1000000000LL);
            hw->pd_mw[idx] = mw;
            hw->pd_in_mw += mw;
        }
    }
    globfree(&g);
}

/* amdgpu DRM device dir (the one exposing gpu_busy_percent) — found
 * once, then cached on hw->paths; card numbering can differ per boot */
static const char *amdgpu_dev_dir(hw_state_t *hw)
{
    if (hw->paths.amdgpu_dev[0])
        return hw->paths.amdgpu_dev;
    char pat[640];
    const char *gp = ut_sys_path("/sys/class/drm/card*/device/gpu_busy_percent",
                                 pat, sizeof pat);
    glob_t g;
    if (!gp || glob(gp, GLOB_NOSORT, NULL, &g) != 0)
        return NULL;
    if (g.gl_pathc > 0) {
        /* "<dir>/gpu_busy_percent" -> keep the canonical device dir */
        const char *canon = ut_sys_unroot(g.gl_pathv[0]);
        size_t len = strlen(canon) - strlen("gpu_busy_percent");
        if (len < sizeof hw->paths.amdgpu_dev) {
            memcpy(hw->paths.amdgpu_dev, canon, len);
            hw->paths.amdgpu_dev[len] = '\0';
        }
    }
    globfree(&g);
    return hw->paths.amdgpu_dev[0] ? hw->paths.amdgpu_dev : NULL;
}

/* Probe Intel DRM iGPU (/sys/class/drm/cardN) verified strictly by PCI
 * vendor == 0x8086 and PCI class == 0x03* (display controller), so NVIDIA
 * dGPUs (0x10de) or non-Intel cards are never touched. Prefers xe over i915. */
static void probe_intel_igpu(hw_state_t *hw)
{
    if (hw->paths.igpu_looked)
        return;
    hw->paths.igpu_looked = true;
    hw->paths.igpu_card[0] = '\0';
    hw->paths.igpu_hwmon[0] = '\0';
    hw->paths.igpu_hwmon_looked = false;
    hw->igpu_drv = HW_IGPU_NONE;
    if (hw->cpu_vendor != HW_CPU_INTEL)
        return;

    char pat[640];
    const char *gp = ut_sys_path("/sys/class/drm/card[0-9]*", pat, sizeof pat);
    glob_t g;
    if (!gp || glob(gp, 0, NULL, &g) != 0)
        return;

    for (size_t i = 0; i < g.gl_pathc; i++) {
        const char *canon = ut_sys_unroot(g.gl_pathv[i]);
        const char *bn = strrchr(canon, '/');
        bn = bn ? bn + 1 : canon;
        /* Skip connector entries like card0-eDP-1 */
        if (strchr(bn, '-') != NULL)
            continue;

        char p[360], buf[32] = {0};
        if (ut_path_join(p, sizeof p, canon, "device/vendor") != 0 ||
            ut_read_file(p, buf, sizeof buf) != 0 ||
            !ut_ascii_ieq(buf, "0x8086"))
            continue;
        buf[0] = '\0';
        if (ut_path_join(p, sizeof p, canon, "device/class") != 0 ||
            ut_read_file(p, buf, sizeof buf) != 0 ||
            !ut_ascii_ineq(buf, "0x03", 4))
            continue;

        /* xe driver (Meteor/Lunar/Arrow Lake & newer): device/tile0/gt0/freq0/act_freq */
        if (ut_path_join(p, sizeof p, canon, "device/tile0/gt0/freq0/act_freq") == 0 &&
            ut_path_exists(p)) {
            int w = snprintf(hw->paths.igpu_card, sizeof hw->paths.igpu_card, "%s", canon);
            if (w > 0 && (size_t)w < sizeof hw->paths.igpu_card) {
                hw->igpu_drv = HW_IGPU_XE;
                (void)hw_hwmon_path("xe", hw->paths.igpu_hwmon, sizeof hw->paths.igpu_hwmon);
                hw->paths.igpu_hwmon_looked = true;
                break;
            }
        }
        /* i915 driver: gt_act_freq_mhz or gt/gt0/rps_act_freq_mhz */
        char p2[360];
        bool is_i915 =
            (ut_path_join(p, sizeof p, canon, "gt_act_freq_mhz") == 0 && ut_path_exists(p)) ||
            (ut_path_join(p2, sizeof p2, canon, "gt/gt0/rps_act_freq_mhz") == 0 && ut_path_exists(p2));
        if (is_i915) {
            int w = snprintf(hw->paths.igpu_card, sizeof hw->paths.igpu_card, "%s", canon);
            if (w > 0 && (size_t)w < sizeof hw->paths.igpu_card) {
                hw->igpu_drv = HW_IGPU_I915;
                break;
            }
        }
    }
    globfree(&g);
}

static void read_intel_igpu(hw_state_t *hw)
{
    probe_intel_igpu(hw);
    if (!hw->paths.igpu_card[0] ||
        (hw->igpu_drv != HW_IGPU_I915 && hw->igpu_drv != HW_IGPU_XE))
        return;

    char leaf[360];
    if (hw->igpu_drv == HW_IGPU_XE) {
        if (ut_path_join(leaf, sizeof leaf, hw->paths.igpu_card,
                         "device/tile0/gt0/freq0/act_freq") == 0) {
            int f = ut_read_int(leaf);
            if (f >= 0 && f < 10000)
                hw->igpu_mhz = f;
        }
        if (hw->paths.igpu_hwmon[0] || !hw->paths.igpu_hwmon_looked) {
            hw->paths.igpu_hwmon_looked = true;
            char hbase[256];
            long v;
            if (hw_cached_hwmon(hw->paths.igpu_hwmon, "xe", hbase, sizeof hbase) == 0) {
                if (hwmon_read_int(hbase, "temp1_input", &v) == 0 && v > 0 && v < 150000)
                    hw->igpu_temp = (int)(v / 1000);
                if (hwmon_read_int(hbase, "power1_input", &v) == 0 && v >= 0)
                    hw->igpu_mw = (int)(v / 1000);
                if (hw->igpu_temp < 0 && hw->igpu_mw < 0) {
                    hw->paths.igpu_hwmon[0] = '\0';
                    if (!ut_path_exists(hbase))
                        hw->paths.igpu_hwmon_looked = false; /* renumbered: re-probe once */
                }
            }
        }
    } else {
        int f = -1;
        if (ut_path_join(leaf, sizeof leaf, hw->paths.igpu_card, "gt_act_freq_mhz") == 0)
            f = ut_read_int(leaf);
        if (f < 0 && ut_path_join(leaf, sizeof leaf, hw->paths.igpu_card,
                                  "gt/gt0/rps_act_freq_mhz") == 0)
            f = ut_read_int(leaf);
        if (f >= 0 && f < 10000)
            hw->igpu_mhz = f;
    }
    if (ut_path_join(leaf, sizeof leaf, hw->paths.igpu_card, "device/power_state") == 0)
        ut_read_file(leaf, hw->igpu_pwr_state, sizeof hw->igpu_pwr_state);
}

/* Counted network interfaces (hw_net_if_whole): cumulative byte
 * counters + operstate from sysfs. Rates are derived in the telemetry
 * sampler from the deltas — nothing is stored twice. */
static void read_net_ifs(hw_state_t *hw)
{
    hw->net_n = 0;
    hw->net_rx_tot = hw->net_tx_tot = -1;
    char pat[640];
    const char *gp = ut_sys_path("/sys/class/net/*", pat, sizeof pat);
    glob_t g;
    if (!gp || glob(gp, GLOB_NOSORT, NULL, &g) != 0)
        return;
    char p[512], buf[32];
    long long rx = 0, tx = 0;
    for (size_t i = 0; i < g.gl_pathc && hw->net_n < HW_NET_IF_MAX; i++) {
        const char *canon = ut_sys_unroot(g.gl_pathv[i]);
        const char *name = strrchr(canon, '/');
        name = name ? name + 1 : canon;
        if (!hw_net_if_whole(name))
            continue;
        long long r = -1, t = -1;
        if (ut_path_join(p, sizeof p, canon,
                         "statistics/rx_bytes") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            r = strtoll(buf, NULL, 10);
        if (ut_path_join(p, sizeof p, canon,
                         "statistics/tx_bytes") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            t = strtoll(buf, NULL, 10);
        if (r < 0 || t < 0)
            continue;
        int idx = hw->net_n;
        snprintf(hw->net_if[idx], sizeof hw->net_if[0], "%s", name);
        hw->net_up[idx] = false;
        if (ut_path_join(p, sizeof p, canon, "operstate") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            hw->net_up[idx] = !strncmp(buf, "up", 2);
        hw->net_is_wifi[idx] =
            (ut_path_join(p, sizeof p, canon, "wireless") == 0 &&
             ut_path_exists(p)) ||
            (ut_path_join(p, sizeof p, canon, "phy80211") == 0 &&
             ut_path_exists(p)) ||
            strncmp(name, "wl", 2) == 0;
        hw->net_mtu[idx] = -1;
        if (ut_path_join(p, sizeof p, canon, "mtu") == 0) {
            int mv = ut_read_int(p);
            if (mv > 0)
                hw->net_mtu[idx] = mv;
        }
        hw->net_speed[idx] = -1;
        if (hw->net_up[idx] && ut_path_join(p, sizeof p, canon, "speed") == 0) {
            int sv = ut_read_int(p);
            if (sv > 0)
                hw->net_speed[idx] = sv;
        }
        hw->net_rx_err[idx] = hw->net_tx_err[idx] = -1;
        hw->net_rx_drop[idx] = hw->net_tx_drop[idx] = -1;
        if (ut_path_join(p, sizeof p, canon, "statistics/rx_errors") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            hw->net_rx_err[idx] = strtoll(buf, NULL, 10);
        if (ut_path_join(p, sizeof p, canon, "statistics/tx_errors") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            hw->net_tx_err[idx] = strtoll(buf, NULL, 10);
        if (ut_path_join(p, sizeof p, canon, "statistics/rx_dropped") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            hw->net_rx_drop[idx] = strtoll(buf, NULL, 10);
        if (ut_path_join(p, sizeof p, canon, "statistics/tx_dropped") == 0 &&
            ut_read_file(p, buf, sizeof buf) == 0)
            hw->net_tx_drop[idx] = strtoll(buf, NULL, 10);
        hw->net_rx[idx] = r;
        hw->net_tx[idx] = t;
        rx += r;
        tx += t;
        hw->net_n++;
    }
    globfree(&g);
    if (hw->net_n > 0) {
        hw->net_rx_tot = rx;
        hw->net_tx_tot = tx;
    }

    /* wifi link quality for the first counted iface present in
     * /proc/net/wireless — one proc read, no per-iface opens */
    hw->wifi_if[0] = '\0';
    hw->wifi_link_pct = -1;
    hw->wifi_level_dbm = 0;
    if (hw->net_n > 0) {
        char w[2048];
        if (ut_read_file_all("/proc/net/wireless", w, sizeof(w)) == 0) {
            for (int i = 0; i < hw->net_n; i++) {
                int link = -1, dbm = 0;
                if (hw_parse_wireless(w, hw->net_if[i], &link, &dbm) == 0 &&
                    link >= 0) {
                    snprintf(hw->wifi_if, sizeof(hw->wifi_if), "%s",
                             hw->net_if[i]);
                    int pct = link * 100 / 70;
                    hw->wifi_link_pct = pct > 100 ? 100 : pct;
                    hw->wifi_level_dbm = dbm;
                    break;
                }
            }
        }
    }
}

/* Optional rootless per-core temperature reader via ryzen_smu DKMS driver
 * (/sys/kernel/ryzen_smu_drv/pm_table, mode 0444). When the module is absent,
 * re-probes at most once every 5 s so fast polls stay zero-overhead. */
static ssize_t read_bin_file(const char *path, unsigned char *buf, size_t cap)
{
    char rp[640];
    const char *p = ut_sys_path(path, rp, sizeof rp);
    if (!p)
        return -1;
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t got = 0;
    while (got < cap) {
        ssize_t n = read(fd, buf + got, cap - got);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        got += (size_t)n;
    }
    close(fd);
    return (ssize_t)got;
}

static int smu_read_rsp_file(const char *path)
{
    unsigned char rb[8];
    if (read_bin_file(path, rb, sizeof rb) < 4)
        return -1;
    uint32_t rsp = 0;
    memcpy(&rsp, rb, sizeof rsp);
    return (int)(rsp & 0x7fffffffu);
}

int hw_smu_mp1_rsp(void)
{
    return smu_read_rsp_file("/sys/kernel/ryzen_smu_drv/mp1_smu_cmd");
}

int hw_smu_rsmu_rsp(void)
{
    return smu_read_rsp_file("/sys/kernel/ryzen_smu_drv/rsmu_cmd");
}

#define SMU_PM_READ_CAP 8192u

int hw_smu_limits_read_live(int *spl_w, int *sppt_w, int *fppt_w,
                            int *tctl_c)
{
    if (spl_w)  *spl_w  = -1;
    if (sppt_w) *sppt_w = -1;
    if (fppt_w) *fppt_w = -1;
    if (tctl_c) *tctl_c = -1;

    unsigned char vb[8];
    if (read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table_version",
                      vb, sizeof vb) < 4)
        return -1;
    uint32_t ver = 0;
    memcpy(&ver, vb, sizeof ver);
    if (!hw_ryzen_smu_ver_supported((unsigned)ver))
        return -1;

    /* Heap-allocate 8 KiB (covers PM_TABLE_MAX_SIZE = 0x1AB0 = 6832 B) so
     * stack frames stay strictly under -Wframe-larger-than=8192. */
    unsigned char *pm = malloc(SMU_PM_READ_CAP);
    if (!pm)
        return -1;
    ssize_t n = read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table",
                              pm, SMU_PM_READ_CAP);
    hw_smu_pm_t parsed;
    int ok = (n > 0 && hw_parse_ryzen_smu_pm((unsigned)ver, pm, (size_t)n, &parsed) == 0);
    free(pm);
    if (!ok)
        return -1;

    if (spl_w)  *spl_w  = parsed.spl_w;
    if (sppt_w) *sppt_w = parsed.sppt_w;
    if (fppt_w) *fppt_w = parsed.fppt_w;
    if (tctl_c) *tctl_c = parsed.tctl_lim_c;
    return 0;
}

void hw_read_ryzen_smu_core_temps(hw_state_t *hw)
{
    if (hw->cpu_temp_src == HW_TEMP_CORETEMP || hw->cpu_vendor == HW_CPU_INTEL)
        return;

    hw_cache_t *c = &hw->cache;

    hw->has_core_temp = false;
    hw->has_core_pwr = false;
    hw->has_core_volt = false;
    hw->cpu_pkg_mw = hw->cpu_cores_mw = hw->cpu_core_sum_mw = -1;
    hw->cpu_soc_mw = hw->cpu_misc_mw = hw->cpu_iod_mw = -1;
    hw->cpu_vdd_mv = hw->cpu_soc_mv = -1;
    hw->ryzen_smu_pm_ver = c->smu_ver;
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        hw->core_temp_mc[i] = -1;
        hw->core_pwr_mw[i] = -1;
        hw->core_volt_mv[i] = -1;
    }

    if (c->smu_ver == 0) {
        long now = ut_mono_ms();
        if (c->smu_retry_ms > 0 && now - c->smu_retry_ms < 5000)
            return;
        c->smu_retry_ms = now;
        unsigned char vb[8];
        if (read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table_version",
                          vb, sizeof vb) < 4)
            return;
        uint32_t v = 0;
        memcpy(&v, vb, sizeof v);
        if (v == 0)
            return;
        c->smu_ver = (unsigned)v;
        hw->ryzen_smu_pm_ver = c->smu_ver;
    }

    /* Skip the SMU DRAM transfer completely on unknown PM table versions */
    if (!hw_ryzen_smu_ver_supported(c->smu_ver))
        return;

    /* Reuse hw->cache.proc_buf (16 KiB) for the 8 KiB PM table read:
     * zero poll-loop malloc, zero stack bloat, supports >4 KiB Zen 5 tables. */
    unsigned char *pm = (unsigned char *)c->proc_buf;
    ssize_t n = read_bin_file("/sys/kernel/ryzen_smu_drv/pm_table",
                              pm, SMU_PM_READ_CAP);
    if (n <= 0) {
        c->smu_ver = 0; /* module unloaded or gone: re-probe later */
        hw->ryzen_smu_pm_ver = 0;
        hw->pl_limits_live = false;
        c->smu_retry_ms = ut_mono_ms();
        return;
    }

    hw_smu_pm_t parsed;
    if (hw_parse_ryzen_smu_pm(c->smu_ver, pm, (size_t)n, &parsed) != 0)
        return;

    hw->cpu_pkg_mw = parsed.pkg_mw;
    hw->cpu_cores_mw = parsed.cores_mw;
    hw->cpu_soc_mw = parsed.soc_mw;
    hw->cpu_misc_mw = parsed.misc_mw;
    hw->cpu_iod_mw = parsed.iod_mw;
    hw->cpu_vdd_mv = parsed.vdd_mv;
    hw->cpu_soc_mv = parsed.soc_mv;

    if (parsed.spl_w > 0 && parsed.sppt_w > 0 && parsed.fppt_w > 0) {
        hw->pl1 = parsed.spl_w;
        hw->pl2 = parsed.sppt_w;
        hw->pl3 = parsed.fppt_w;
        hw->pl_limits_live = true;
    }
    if (parsed.tctl_lim_c > 0) {
        hw->cpu_temp_lim = parsed.tctl_lim_c;
        hw->pl_limits_live = true;
    }

    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        int cid = hw->core_phys[i];
        if (cid >= 0 && cid < 16) {
            if (parsed.core_temp_mc[cid] >= 0) {
                hw->core_temp_mc[i] = parsed.core_temp_mc[cid];
                hw->has_core_temp = true;
            }
            if (parsed.core_pwr_mw[cid] >= 0) {
                hw->core_pwr_mw[i] = parsed.core_pwr_mw[cid];
                hw->has_core_pwr = true;
            }
            if (parsed.core_volt_mv[cid] >= 0) {
                hw->core_volt_mv[i] = parsed.core_volt_mv[cid];
                hw->has_core_volt = true;
            }
        }
    }
    hw->cpu_core_sum_mw = hw_core_pwr_sum_mw(hw->core_pwr_mw, hw->core_n);
}

void hw_read_intel_rapl_energy(hw_state_t *hw)
{
    if (!hw || hw->cpu_vendor != HW_CPU_INTEL || !hw->paths.rapl_msr[0])
        return;
    hw_cache_t *c = &hw->cache;
    const char *bases[3] = {
        hw->paths.rapl_msr,
        hw->paths.rapl_core,
        hw->paths.rapl_uncore,
    };
    int *outs[3] = {
        &hw->cpu_pkg_mw,
        &hw->cpu_cores_mw,
        &hw->cpu_soc_mw,
    };

    long now_ms = ut_mono_ms();
    for (int d = 0; d < 3; d++) {
        if (!bases[d][0] || c->rapl_energy_denied[d]) {
            *outs[d] = -1;
            continue;
        }
        char ep[256];
        uint64_t uj = 0;
        snprintf(ep, sizeof ep, "%s/energy_uj", bases[d]);
        errno = 0;
        if (ut_read_u64(ep, &uj) != 0) {
            int err = errno;
            if (err == EACCES || err == EPERM)
                c->rapl_energy_denied[d] = true;
            *outs[d] = -1;
            c->rapl_primed[d] = false;
            continue;
        }
        if (c->rapl_max_uj[d] == 0) {
            char mp[256];
            uint64_t mx = 0;
            snprintf(mp, sizeof mp, "%s/max_energy_range_uj", bases[d]);
            if (ut_read_u64(mp, &mx) == 0 && mx > 0)
                c->rapl_max_uj[d] = mx;
        }
        if (!c->rapl_primed[d]) {
            c->rapl_prev_uj[d] = uj;
            c->rapl_prev_ms[d] = now_ms;
            c->rapl_primed[d] = true;
            *outs[d] = -1;
            continue;
        }
        long dt_ms = now_ms - c->rapl_prev_ms[d];
        if (dt_ms < 20)
            continue; /* <20 ms window too short for RAPL ~1 ms counter cadence */
        int mw = hw_rapl_delta_mw(c->rapl_prev_uj[d], uj, c->rapl_max_uj[d], dt_ms);
        c->rapl_prev_uj[d] = uj;
        c->rapl_prev_ms[d] = now_ms;
        *outs[d] = mw;
    }
}

/* Per-core NOW telemetry. Utilisation = /proc/stat jiffy deltas between
 * fast polls (the total delta is itself the elapsed time — no wall
 * clock), the SMT pair merged by max; the live clock is amd-pstate's
 * measured cpuinfo_avg_freq, falling back to scaling_cur_freq (both
 * nodes were observed to briefly vanish after policy transitions —
 * an unknown tick honestly reads "--"). The first pass only primes the
 * counters, so a fresh ctron shows "--" until the second poll. */
static __attribute__((noinline)) void
read_core_now(hw_state_t *hw, char *buf, size_t bufsize)
{
    hw_cache_t *c = &hw->cache;
    hw->busiest_util = -1;
    if (hw->core_n <= 0)
        return;
    if (!c->stat_primed) {
        for (int k = 0; k < HW_CPU_MAX; k++)
            c->stat_busy[k] = c->stat_total[k] = -1;
    }
    long long busy[HW_CPU_MAX], total[HW_CPU_MAX];
    for (int k = 0; k < HW_CPU_MAX; k++)
        busy[k] = total[k] = -1;
    int n = 0;
    if (ut_read_file_all("/proc/stat", buf, bufsize) == 0)
        n = hw_parse_cpu_stat(buf, busy, total, HW_CPU_MAX);
    for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
        hw->core_util[i] = -1;
        hw->core_mhz[i] = -1;
        int t1 = hw->core_cpu[i], t2 = hw->core_sib[i];
        if (c->stat_primed && t1 >= 0 && t1 < n && t1 < HW_CPU_MAX) {
            int u = -1;
            if (busy[t1] >= 0 && c->stat_busy[t1] >= 0) {
                long long db = busy[t1] - c->stat_busy[t1];
                long long dt = total[t1] - c->stat_total[t1];
                if (db >= 0 && dt > 0)
                    u = (int)(db * 100 / dt > 100 ? 100 : db * 100 / dt);
            }
            if (t2 >= 0 && t2 < n && t2 < HW_CPU_MAX &&
                busy[t2] >= 0 && c->stat_busy[t2] >= 0) {
                long long db2 = busy[t2] - c->stat_busy[t2];
                long long dt2 = total[t2] - c->stat_total[t2];
                if (db2 >= 0 && dt2 > 0) {
                    int u2 = (int)(db2 * 100 / dt2 > 100
                                       ? 100 : db2 * 100 / dt2);
                    if (u2 > u)
                        u = u2;
                }
            }
            hw->core_util[i] = u;
            if (u > hw->busiest_util)
                hw->busiest_util = u;
        }
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_avg_freq", t1);
        int khz = ut_read_int(p);
        if (khz <= 0) {
            snprintf(p, sizeof p,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq",
                     t1);
            khz = ut_read_int(p);
        }
        if (khz > 0)
            hw->core_mhz[i] = khz / 1000;
    }
    if (n > 0) {
        for (int k = 0; k < HW_CPU_MAX; k++) {
            c->stat_busy[k] = k < n ? busy[k] : -1;
            c->stat_total[k] = k < n ? total[k] : -1;
        }
        c->stat_primed = true;
    }
}

static __attribute__((noinline)) void read_telem_extras(hw_state_t *hw)
{
    char base[256];
    char *buf = hw->cache.proc_buf;
    size_t bufsz = sizeof(hw->cache.proc_buf);
    long v;

    hw->load1 = -1;
    hw->load5 = hw->load15 = -1;
    if (ut_read_file("/proc/loadavg", buf, 64) == 0) {
        double l1 = -1, l5 = -1, l15 = -1;
        if (hw_parse_loadavg(buf, &l1, &l5, &l15) == 0) {
            hw->load1 = l1;
            hw->load5 = l5;
            hw->load15 = l15;
        }
    }

    /* PSI stalls: rootless, kernel-computed — absent (kernel built
     * without CONFIG_PSI) reads honest -1, nothing is fabricated */
    hw->psi_cpu = hw->psi_mem = hw->psi_io = -1;
    const struct { const char *path; double *out; } psi_files[] = {
        { "/proc/pressure/cpu", &hw->psi_cpu },
        { "/proc/pressure/memory", &hw->psi_mem },
        { "/proc/pressure/io", &hw->psi_io },
    };
    for (size_t i = 0; i < sizeof psi_files / sizeof psi_files[0]; i++) {
        if (ut_read_file_all(psi_files[i].path, buf, 512) == 0)
            hw_parse_psi(buf, psi_files[i].out);
    }

    hw->mem_total_mb = hw->mem_avail_mb = hw->mem_used_mb = -1;
    hw->mem_cached_mb = hw->mem_buffers_mb = -1;
    hw->mem_slab_mb = hw->mem_shmem_mb = hw->mem_dirty_kb = -1;
    hw->swap_total_mb = hw->swap_used_mb = -1;
    if (ut_read_file_all("/proc/meminfo", buf, bufsz) == 0) {
        long kb;
        if (hw_parse_meminfo_kb(buf, "MemTotal", &kb) == 0)
            hw->mem_total_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "MemAvailable", &kb) == 0)
            hw->mem_avail_mb = (int)(kb / 1024);
        if (hw->mem_total_mb > 0 && hw->mem_avail_mb >= 0)
            hw->mem_used_mb = hw->mem_total_mb - hw->mem_avail_mb;
        if (hw_parse_meminfo_kb(buf, "Cached", &kb) == 0)
            hw->mem_cached_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "Buffers", &kb) == 0)
            hw->mem_buffers_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "Slab", &kb) == 0)
            hw->mem_slab_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "Shmem", &kb) == 0)
            hw->mem_shmem_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "Dirty", &kb) == 0 && kb >= 0)
            hw->mem_dirty_kb = (int)kb;
        if (hw_parse_meminfo_kb(buf, "SwapTotal", &kb) == 0)
            hw->swap_total_mb = (int)(kb / 1024);
        if (hw_parse_meminfo_kb(buf, "SwapFree", &kb) == 0 &&
            hw->swap_total_mb >= 0)
            hw->swap_used_mb = hw->swap_total_mb - (int)(kb / 1024);
    }

    hw->zram_orig_mb = hw->zram_compr_mb = hw->zram_total_mb = -1;
    hw->zram_algo[0] = '\0';
    {
        char zb[192];
        uint64_t zds = 0;
        if (ut_read_u64("/sys/block/zram0/disksize", &zds) == 0 && zds > 0) {
            hw->zram_total_mb = (int)(zds / (1024ULL * 1024ULL));
            if (ut_read_file("/sys/block/zram0/mm_stat", zb, sizeof zb) == 0) {
                unsigned long long ob = 0, cb = 0;
                if (hw_parse_zram_mm_stat(zb, &ob, &cb) == 0) {
                    hw->zram_orig_mb = (int)((ob + 524288ULL) / (1024ULL * 1024ULL));
                    hw->zram_compr_mb = (int)((cb + 524288ULL) / (1024ULL * 1024ULL));
                }
            }
            if (ut_read_file("/sys/block/zram0/comp_algorithm", zb, sizeof zb) == 0)
                hw_parse_bracket_token(zb, hw->zram_algo, sizeof hw->zram_algo);
        }
    }

    hw->igpu_temp = hw->igpu_mhz = hw->igpu_mw = -1;
    hw->igpu_vddgfx_mv = hw->igpu_vddnb_mv = -1;
    hw->igpu_busy = hw->igpu_vcn_busy = -1;
    hw->igpu_dpm = hw->igpu_dpm_mhz = -1;
    hw->igpu_dpm_n = 0;
    hw->igpu_mclk_mhz = hw->igpu_socclk_mhz = -1;
    hw->igpu_vclk_mhz = hw->igpu_dclk_mhz = -1;
    hw->igpu_vram_used_mb = hw->igpu_vram_total_mb = -1;
    hw->igpu_gtt_used_mb = hw->igpu_gtt_total_mb = -1;
    hw->igpu_dpm_level[0] = '\0';
    hw->igpu_pwr_state[0] = '\0';
    hw->igpu_vbios[0] = '\0';
    int ig_ok = 0;
    if (hw_cached_hwmon(hw->paths.amdgpu, "amdgpu", base, sizeof base) == 0) {
        if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000) {
            hw->igpu_temp = (int)(v / 1000);
            ig_ok = 1;
        }
        if (hwmon_read_int(base, "freq1_input", &v) == 0 && v > 0)
            hw->igpu_mhz = (int)(v / 1000000);
        if (hwmon_read_int(base, "power1_input", &v) == 0 && v >= 0)
            hw->igpu_mw = (int)(v / 1000);
        if (hwmon_read_int(base, "in0_input", &v) == 0 && v > 0)
            hw->igpu_vddgfx_mv = (int)v;
        if (hwmon_read_int(base, "in1_input", &v) == 0 && v > 0)
            hw->igpu_vddnb_mv = (int)v;
        if (!ig_ok && hw->igpu_mhz < 0 && hw->igpu_mw < 0)
            hw->paths.amdgpu[0] = '\0'; /* path gone: re-probe */
    }
    {
        const char *dev = amdgpu_dev_dir(hw);
        if (dev) {
            char leaf[340], dp[512];
            uint64_t bval = 0;
            if (ut_path_join(leaf, sizeof leaf, dev, "gpu_busy_percent") == 0) {
                int b = ut_read_int(leaf);
                if (b >= 0 && b <= 100)
                    hw->igpu_busy = b;
            }
            if (ut_path_join(leaf, sizeof leaf, dev, "vcn_busy_percent") == 0) {
                int b = ut_read_int(leaf);
                if (b >= 0 && b <= 100)
                    hw->igpu_vcn_busy = b;
            }
            if (ut_path_join(leaf, sizeof leaf, dev, "pp_dpm_sclk") == 0 &&
                ut_read_file_all(leaf, dp, sizeof dp) == 0)
                hw_parse_pp_dpm(dp, &hw->igpu_dpm_n, &hw->igpu_dpm,
                                &hw->igpu_dpm_mhz);
            if (ut_path_join(leaf, sizeof leaf, dev, "pp_dpm_mclk") == 0 &&
                ut_read_file_all(leaf, dp, sizeof dp) == 0)
                hw_parse_pp_dpm(dp, NULL, NULL, &hw->igpu_mclk_mhz);
            if (ut_path_join(leaf, sizeof leaf, dev, "pp_dpm_socclk") == 0 &&
                ut_read_file_all(leaf, dp, sizeof dp) == 0)
                hw_parse_pp_dpm(dp, NULL, NULL, &hw->igpu_socclk_mhz);
            if (ut_path_join(leaf, sizeof leaf, dev, "pp_dpm_vclk") == 0 &&
                ut_read_file_all(leaf, dp, sizeof dp) == 0)
                hw_parse_pp_dpm(dp, NULL, NULL, &hw->igpu_vclk_mhz);
            if (ut_path_join(leaf, sizeof leaf, dev, "pp_dpm_dclk") == 0 &&
                ut_read_file_all(leaf, dp, sizeof dp) == 0)
                hw_parse_pp_dpm(dp, NULL, NULL, &hw->igpu_dclk_mhz);
            if (ut_path_join(leaf, sizeof leaf, dev, "mem_info_vram_used") == 0 &&
                ut_read_u64(leaf, &bval) == 0)
                hw->igpu_vram_used_mb = (int)(bval / (1024ULL * 1024ULL));
            if (ut_path_join(leaf, sizeof leaf, dev, "mem_info_vram_total") == 0 &&
                ut_read_u64(leaf, &bval) == 0 && bval > 0)
                hw->igpu_vram_total_mb = (int)(bval / (1024ULL * 1024ULL));
            if (ut_path_join(leaf, sizeof leaf, dev, "mem_info_gtt_used") == 0 &&
                ut_read_u64(leaf, &bval) == 0)
                hw->igpu_gtt_used_mb = (int)(bval / (1024ULL * 1024ULL));
            if (ut_path_join(leaf, sizeof leaf, dev, "mem_info_gtt_total") == 0 &&
                ut_read_u64(leaf, &bval) == 0 && bval > 0)
                hw->igpu_gtt_total_mb = (int)(bval / (1024ULL * 1024ULL));
            if (ut_path_join(leaf, sizeof leaf, dev,
                             "power_dpm_force_performance_level") == 0)
                ut_read_file(leaf, hw->igpu_dpm_level, sizeof hw->igpu_dpm_level);
            if (ut_path_join(leaf, sizeof leaf, dev, "power_state") == 0)
                ut_read_file(leaf, hw->igpu_pwr_state, sizeof hw->igpu_pwr_state);
            if (ut_path_join(leaf, sizeof leaf, dev, "vbios_version") == 0)
                ut_read_file(leaf, hw->igpu_vbios, sizeof hw->igpu_vbios);
            /* gpu_metrics: deliberately NOT read. Its u32@28 was
             * believed to be the gfx-rail power and shipped as watts
             * for a day — disproved live 2026-10-29 evening: the field
             * tracks gpu_busy_percent in hundredths of a percent
             * (tight-pair proof: 18/22 samples equal, load phase 11/12
             * within 5 points, pinned at 10000 = 100% busy). On
             * Raphael / Dragon Range (1002:164E), amdgpu power1_input
             * also reads CurrentSocketPower from a uint16_t mW field
             * that wraps modulo 65,536 mW (> 65.535 W), so hw_apu_ppt_mw()
             * prefers ryzen_smu SOCKET_POWER (32-bit float W) whenever
             * available and uses power1_input only as the stock fallback. */
        }
    }
    if (hw->paths.amdgpu[0] || hw->paths.amdgpu_dev[0])
        hw->igpu_drv = HW_IGPU_AMDGPU;
    else if (hw->cpu_vendor == HW_CPU_INTEL)
        read_intel_igpu(hw);
    else
        hw->igpu_drv = HW_IGPU_NONE;

    /* Tccd sensors: k10temp temp2..temp10 verified against their labels
     * ("Tccd1".."Tccd8") so a different chip layout never mislabels a sensor,
     * re-probed automatically if hwmon renumbers after suspend/resume. */
    hw->cpu_temp_ccd1 = hw->cpu_temp_ccd2 = -1;
    hw->cpu_temp_ccd1_mc = hw->cpu_temp_ccd2_mc = -1;
    if (hw->cpu_temp_src == HW_TEMP_K10TEMP && hw->paths.cpu_temp[0]) {
        snprintf(base, sizeof base, "%s", hw->paths.cpu_temp);
        if (strcmp(hw->cache.k10_ccd_base, base) != 0) {
            hw->cache.k10_ccd_ch[0] = hw->cache.k10_ccd_ch[1] = -1;
            int found = 0;
            char leaf[340], lbl[32], lname[24];
            for (int ch = 2; ch <= 10 && found < 2; ch++) {
                snprintf(lname, sizeof lname, "temp%d_label", ch);
                if (ut_path_join(leaf, sizeof leaf, base, lname) == 0 &&
                    ut_read_file(leaf, lbl, sizeof lbl) == 0 &&
                    hw_parse_tccd_label(lbl) > 0)
                    hw->cache.k10_ccd_ch[found++] = ch;
            }
            snprintf(hw->cache.k10_ccd_base, sizeof hw->cache.k10_ccd_base,
                     "%s", base);
        }
        for (int i = 0; i < 2; i++) {
            if (hw->cache.k10_ccd_ch[i] > 0) {
                char name[24];
                snprintf(name, sizeof name, "temp%d_input",
                         hw->cache.k10_ccd_ch[i]);
                if (hwmon_read_int(base, name, &v) == 0 && v > 0 && v < 150000) {
                    if (i == 0) {
                        hw->cpu_temp_ccd1 = (int)(v / 1000);
                        hw->cpu_temp_ccd1_mc = (int)v;
                    } else {
                        hw->cpu_temp_ccd2 = (int)(v / 1000);
                        hw->cpu_temp_ccd2_mc = (int)v;
                    }
                }
            }
        }
    }

    hw->ram_temp_n = 0;
    hw->ram_temp_mc[0] = hw->ram_temp_mc[1] = -1;
    hw->ram_thresh_max = hw->ram_thresh_crit = -1;
    hw->ram_alarm = 0;
    for (int i = 0; i < 2; i++) {
        char *cache = i == 0 ? hw->paths.ram0 : hw->paths.ram1;
        if (hw_cached_hwmon_nth(cache, "spd5118", i, base, sizeof base) == 0) {
            if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000) {
                hw->ram_temp[hw->ram_temp_n] = (int)(v / 1000);
                hw->ram_temp_mc[hw->ram_temp_n] = (int)v;
                hw->ram_temp_n++;
            } else {
                cache[0] = '\0';
                continue;
            }
            long t;
            if (hwmon_read_int(base, "temp1_max", &t) == 0 && t > 0)
                hw->ram_thresh_max = (int)(t / 1000);
            if (hwmon_read_int(base, "temp1_crit", &t) == 0 && t > 0)
                hw->ram_thresh_crit = (int)(t / 1000);
            /* alarm flags are 0/1 in sysfs; a failed read is "off" */
            if (hwmon_read_int(base, "temp1_max_alarm", &t) == 0 && t == 1)
                hw->ram_alarm |= 1 << i;
        } else
            cache[0] = '\0';
    }

    hw->nvme_temp_n = 0;
    for (int i = 0; i < 2; i++) {
        hw->nvme_temp_mc[i] = hw->nvme_sensor_max[i] = -1;
        hw->nvme_s1[i] = hw->nvme_s2[i] = -1;
        hw->nvme_max_c[i] = hw->nvme_crit_c[i] = -1;
        hw->nvme_size_gb[i] = -1;
        hw->nvme_model[i][0] = '\0';
        hw->nvme_sched[i][0] = '\0';
    }
    for (int i = 0; i < 2; i++) {
        char *cache = i == 0 ? hw->paths.nvme0 : hw->paths.nvme1;
        if (hw_cached_hwmon_nth(cache, "nvme", i, base, sizeof base) == 0) {
            if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000) {
                int di = hw->nvme_temp_n++;
                hw->nvme_temp[di] = (int)(v / 1000);
                hw->nvme_temp_mc[di] = (int)v;
                int mx = -1;
                if (hwmon_read_int(base, "temp2_input", &v) == 0 && v > 0 && v < 150000) {
                    hw->nvme_s1[di] = (int)(v / 1000);
                    mx = hw->nvme_s1[di];
                }
                if (hwmon_read_int(base, "temp3_input", &v) == 0 && v > 0 && v < 150000) {
                    hw->nvme_s2[di] = (int)(v / 1000);
                    if (hw->nvme_s2[di] > mx)
                        mx = hw->nvme_s2[di];
                }
                hw->nvme_sensor_max[di] = mx;
                if (hwmon_read_int(base, "temp1_max", &v) == 0 && v > 0 && v < 150000)
                    hw->nvme_max_c[di] = (int)((v + 500) / 1000);
                if (hwmon_read_int(base, "temp1_crit", &v) == 0 && v > 0 && v < 150000)
                    hw->nvme_crit_c[di] = (int)((v + 500) / 1000);
                char mp[340], mb[64];
                if (ut_path_join(mp, sizeof mp, base, "device/model") == 0 &&
                    ut_read_file(mp, mb, sizeof mb) == 0 && mb[0]) {
                    size_t ml = strlen(mb);
                    while (ml > 0 && (mb[ml - 1] == ' ' || mb[ml - 1] == '\t'))
                        mb[--ml] = '\0';
                    snprintf(hw->nvme_model[di], sizeof hw->nvme_model[di],
                             "%.*s", (int)(sizeof hw->nvme_model[di] - 1), mb);
                }
                char npat[360], gpat[640];
                if (ut_path_join(npat, sizeof npat, base, "device/nvme*n*") == 0) {
                    const char *gp = ut_sys_path(npat, gpat, sizeof gpat);
                    glob_t ng;
                    if (gp && glob(gp, GLOB_NOSORT, NULL, &ng) == 0) {
                        if (ng.gl_pathc > 0) {
                            const char *ns = ut_sys_unroot(ng.gl_pathv[0]);
                            uint64_t secs = 0;
                            if (ut_path_join(mp, sizeof mp, ns, "size") == 0 &&
                                ut_read_u64(mp, &secs) == 0 && secs > 0)
                                hw->nvme_size_gb[di] = (int)(secs / 2097152ULL);
                            if (ut_path_join(mp, sizeof mp, ns, "queue/scheduler") == 0 &&
                                ut_read_file(mp, mb, sizeof mb) == 0)
                                hw_parse_bracket_token(mb, hw->nvme_sched[di],
                                                       sizeof hw->nvme_sched[di]);
                        }
                        globfree(&ng);
                    }
                }
            } else {
                cache[0] = '\0';
                continue;
            }
        } else
            cache[0] = '\0';
    }

    hw->acpi_temp_mc = -1;
    if (hw_cached_hwmon(hw->paths.acpitz, "acpitz", base, sizeof base) == 0) {
        if (hwmon_read_int(base, "temp1_input", &v) == 0 && v > 0 && v < 150000)
            hw->acpi_temp_mc = (int)v;
        else
            hw->paths.acpitz[0] = '\0';
    }

    hw->disk_rd_sectors = hw->disk_wr_sectors = -1;
    if (ut_read_file_all("/proc/diskstats", buf, bufsz) == 0) {
        long long rd, wr;
        hw_parse_diskstats(buf, &rd, &wr);
        hw->disk_rd_sectors = rd;
        hw->disk_wr_sectors = wr;
    }

    hw->fs_used_mb = hw->fs_total_mb = -1;
    hw->fs_avail_mb = -1;
    struct statvfs st;
    if (statvfs("/", &st) == 0 && st.f_frsize > 0 && st.f_blocks > 0) {
        hw->fs_total_mb =
            (int)((long long)st.f_blocks * st.f_frsize / (1024 * 1024));
        hw->fs_used_mb = (int)((long long)(st.f_blocks - st.f_bfree) *
                               st.f_frsize / (1024 * 1024));
        hw->fs_avail_mb =
            (int)((long long)st.f_bavail * st.f_frsize / (1024 * 1024));
    }

    /* whole-disk mounts from /proc/self/mounts (one row per device —
     * btrfs subvolumes deduped); statvfs per mount for live usage.
     * used = blocks-bfree (root reserve included), avail = bavail —
     * the df basis: pct = used / (used + avail) */
    hw->mnt_n = 0;
    hw->mnt_dupes = 0;
    if (ut_read_file_all("/proc/self/mounts", buf, bufsz) == 0) {
        hw_mount_t m[HW_MOUNT_MAX];
        int dup = 0;
        int n = hw_parse_mounts(buf, m, HW_MOUNT_MAX, &dup);
        for (int i = 0; i < n; i++) {
            struct statvfs ms;
            if (statvfs(m[i].point, &ms) != 0 || ms.f_frsize == 0 ||
                ms.f_blocks == 0)
                continue;
            hw->mnt[hw->mnt_n] = m[i];
            hw->mnt_total_mb[hw->mnt_n] =
                (int)((long long)ms.f_blocks * ms.f_frsize / (1024 * 1024));
            hw->mnt_used_mb[hw->mnt_n] =
                (int)((long long)(ms.f_blocks - ms.f_bfree) * ms.f_frsize /
                      (1024 * 1024));
            hw->mnt_avail_mb[hw->mnt_n] =
                (int)((long long)ms.f_bavail * ms.f_frsize / (1024 * 1024));
            hw->mnt_n++;
        }
        hw->mnt_dupes = dup;
    }

    read_pd_ports(hw);
    read_net_ifs(hw);
    read_core_now(hw, buf, bufsz);
    hw_read_ryzen_smu_core_temps(hw);
    hw_read_intel_rapl_energy(hw);
}

/* ---- CPU temperature reader (k10temp or coretemp) --------------------- */

static void coretemp_scan_labels(hw_state_t *hw, const char *base)
{
    hw_cache_t *c = &hw->cache;
    c->coretemp_pkg_ch = -1;
    c->coretemp_core_n = 0;
    snprintf(c->coretemp_base, sizeof c->coretemp_base, "%s", base);

    char pat[340], gpat[640];
    if (ut_path_join(pat, sizeof pat, base, "temp*_label") != 0)
        return;
    const char *gp = ut_sys_path(pat, gpat, sizeof gpat);
    glob_t g;
    if (!gp || glob(gp, GLOB_NOSORT, NULL, &g) != 0)
        return;

    int best_pkg_id = -1;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        const char *canon = ut_sys_unroot(g.gl_pathv[i]);
        const char *bn = strrchr(canon, '/');
        bn = bn ? bn + 1 : canon;
        int ch = -1;
        if (sscanf(bn, "temp%d_label", &ch) != 1 || ch <= 0)
            continue;
        char lbl[48] = {0};
        if (ut_read_file(canon, lbl, sizeof lbl) != 0)
            continue;
        int id = -1;
        int kind = hw_parse_coretemp_label(lbl, &id);
        if (kind == 0) {
            /* Prefer Package id 0; else first seen package */
            if (c->coretemp_pkg_ch < 0 || (id == 0 && best_pkg_id != 0)) {
                c->coretemp_pkg_ch = ch;
                best_pkg_id = id;
            }
        } else if (kind == 1 && id >= 0 && c->coretemp_core_n < HW_CPU_MAX) {
            c->coretemp_core_id[c->coretemp_core_n] = id;
            c->coretemp_core_ch[c->coretemp_core_n] = ch;
            c->coretemp_core_n++;
        }
    }
    globfree(&g);
}

void hw_read_cpu_temp(hw_state_t *hw)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        if (!hw->paths.cpu_temp[0]) {
            hw->cpu_temp_src = HW_TEMP_NONE;
            const char *first  = hw->cpu_vendor == HW_CPU_INTEL ? "coretemp" : "k10temp";
            const char *second = hw->cpu_vendor == HW_CPU_INTEL ? "k10temp"  : "coretemp";
            if (hw_hwmon_path(first, hw->paths.cpu_temp,
                              sizeof hw->paths.cpu_temp) == 0) {
                hw->cpu_temp_src = strcmp(first, "coretemp") == 0
                                       ? HW_TEMP_CORETEMP : HW_TEMP_K10TEMP;
            } else if (hw_hwmon_path(second, hw->paths.cpu_temp,
                                     sizeof hw->paths.cpu_temp) == 0) {
                hw->cpu_temp_src = strcmp(second, "coretemp") == 0
                                       ? HW_TEMP_CORETEMP : HW_TEMP_K10TEMP;
            }
        }

        if (hw->cpu_temp_src == HW_TEMP_NONE || !hw->paths.cpu_temp[0]) {
            hw->cpu_temp = -1;
            hw->cpu_temp_mc = -1;
            return;
        }

        if (hw->cpu_temp_src == HW_TEMP_K10TEMP) {
            char q[320];
            if (ut_path_join(q, sizeof q, hw->paths.cpu_temp, "temp1_input") == 0) {
                int t = ut_read_int(q);
                if (t > 0 && t < 150000) {
                    hw->cpu_temp = t / 1000;
                    hw->cpu_temp_mc = t;
                    return;
                }
            }
            hw->cpu_temp = -1;
            hw->cpu_temp_mc = -1;
            hw->paths.cpu_temp[0] = '\0';
            hw->cpu_temp_src = HW_TEMP_NONE;
            continue; /* stale hwmon after suspend/resume: re-probe once */
        }

        /* HW_TEMP_CORETEMP: cached temp*_label channel map + rootless per-core
         * temps strictly matched via raw hw->core_sysfs_id[i] (never core_phys[]). */
        const char *base = hw->paths.cpu_temp;
        if (strcmp(hw->cache.coretemp_base, base) != 0)
            coretemp_scan_labels(hw, base);

        hw->cpu_temp = -1;
        hw->cpu_temp_mc = -1;
        hw->cpu_tjmax_c = -1;
        hw->cpu_temp_max_c = -1;

        long v = -1;
        bool pkg_ok = false;
        if (hw->cache.coretemp_pkg_ch > 0) {
            char leaf[32];
            snprintf(leaf, sizeof leaf, "temp%d_input", hw->cache.coretemp_pkg_ch);
            if (hwmon_read_int(base, leaf, &v) == 0 && v > 0 && v < 150000) {
                hw->cpu_temp = (int)(v / 1000);
                hw->cpu_temp_mc = (int)v;
                pkg_ok = true;
            }
            snprintf(leaf, sizeof leaf, "temp%d_crit", hw->cache.coretemp_pkg_ch);
            if (hwmon_read_int(base, leaf, &v) == 0 && v > 0 && v < 150000)
                hw->cpu_tjmax_c = (int)((v + 500) / 1000);
            snprintf(leaf, sizeof leaf, "temp%d_max", hw->cache.coretemp_pkg_ch);
            if (hwmon_read_int(base, leaf, &v) == 0 && v > 0 && v < 150000)
                hw->cpu_temp_max_c = (int)((v + 500) / 1000);
        }

        hw->has_core_temp = false;
        for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++)
            hw->core_temp_mc[i] = -1;
        for (int j = 0; j < hw->cache.coretemp_core_n; j++) {
            int cid = hw->cache.coretemp_core_id[j];
            int ch  = hw->cache.coretemp_core_ch[j];
            int match = -1;
            for (int i = 0; i < hw->core_n && i < HW_CPU_MAX; i++) {
                if (hw->core_sysfs_id[i] == cid) {
                    match = i;
                    break;
                }
            }
            if (match < 0)
                continue;
            char leaf[32];
            snprintf(leaf, sizeof leaf, "temp%d_input", ch);
            if (hwmon_read_int(base, leaf, &v) == 0 && v > 0 && v < 150000) {
                hw->core_temp_mc[match] = (int)v;
                hw->has_core_temp = true;
            }
        }

        if (pkg_ok || hw->has_core_temp)
            return;
        hw->paths.cpu_temp[0] = '\0';
        hw->cache.coretemp_base[0] = '\0';
        hw->cpu_temp_src = HW_TEMP_NONE;
    }
}

/* ---- fast poll -------------------------------------------------------- */

void hw_refresh_fast(hw_state_t *hw)
{
    char p[320], q[320];

    /* dynamic-only pass between full sweeps (see HW_SWEEP_STATIC_MS) */
    hw_cpu_limits_sweep(hw, hw->cache.sweep_last_full_ms == 0 ||
                            ut_mono_ms() - hw->cache.sweep_last_full_ms >=
                                HW_SWEEP_STATIC_MS);

    hw_read_cpu_temp(hw);

    int cur = ut_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
    if (cur > 0)
        hw->cpu_mhz_cur = cur / 1000;

    if (hw->has_nvidia_smi)
        gpu_query_cached(hw);

    char bat[256];
    hw->bat_v_mv = hw->bat_a_ma = -1;
    if (hw_cached_supply(hw->paths.battery, "Battery", bat, sizeof(bat)) == 0) {
        if (ut_path_join(p, sizeof(p), bat, "capacity") == 0) {
            int pct = ut_read_int(p);
            if (pct >= 0)
                hw->bat_pct = pct;
            else
                hw->paths.battery[0] = '\0';
        }
        char st[16] = {0};
        if (ut_path_join(p, sizeof(p), bat, "status") == 0)
            ut_read_file(p, st, sizeof(st));
        if (st[0])
            snprintf(hw->bat_status, sizeof(hw->bat_status), "%s", st);
        if (ut_path_join(p, sizeof(p), bat, "voltage_now") == 0) {
            int uv = ut_read_int(p);
            if (uv > 0)
                hw->bat_v_mv = uv / 1000;
        }
        if (ut_path_join(p, sizeof(p), bat, "current_now") == 0) {
            int ua = ut_read_int(p);
            if (ua >= 0)
                hw->bat_a_ma = ua / 1000;
        }
        if (ut_path_join(p, sizeof(p), bat, "energy_now") == 0) {
            int en = ut_read_int(p);
            if (en >= 0)
                hw->bat_now_mwh = en / 1000;
        } else if (ut_path_join(p, sizeof(p), bat, "charge_now") == 0) {
            int cn = ut_read_int(p);
            if (cn >= 0) {
                int vn = -1;
                if (ut_path_join(q, sizeof(q), bat, "voltage_min_design") == 0)
                    vn = ut_read_int(q);
                if (vn <= 0 && hw->bat_v_mv > 0)
                    vn = hw->bat_v_mv * 1000;
                if (vn > 0)
                    hw->bat_now_mwh = (int)((long long)cn * (vn / 1000) / 1000000LL);
            }
        }
        read_bat_power(hw, bat);
    }

    char ac[256];
    if (hw_cached_supply(hw->paths.mains, "Mains", ac, sizeof(ac)) == 0 &&
        ut_path_join(p, sizeof(p), ac, "online") == 0) {
        int on = ut_read_int(p);
        if (on >= 0)
            hw->ac_online = (on == 1);
        else
            hw->paths.mains[0] = '\0';
    }
    if (hw->charge_mode >= 0 || hw->has_armoury)
        hw->charge_mode = hw_read_charge_mode();

    if (hw_cached_hwmon(hw->paths.fan_rpm, "asus", p, sizeof(p)) == 0) {
        hw->has_fan_rpm = true;
        int r1 = -1, r2 = -1, r3 = -1;
        if (ut_path_join(q, sizeof(q), p, "fan1_input") == 0)
            r1 = ut_read_int(q);
        if (ut_path_join(q, sizeof(q), p, "fan2_input") == 0)
            r2 = ut_read_int(q);
        if (ut_path_join(q, sizeof(q), p, "fan3_input") == 0) {
            if (ut_path_exists(q)) {
                hw->has_fan_mid_rpm = true;
                r3 = ut_read_int(q);
            } else {
                hw->has_fan_mid_rpm = false;
            }
        }
        hw->rpm_cpu = hw_sanitize_fan_rpm(r1);
        hw->rpm_gpu = hw_sanitize_fan_rpm(r2);
        hw->rpm_mid = hw->has_fan_mid_rpm ? hw_sanitize_fan_rpm(r3) : -1;
        if (r1 < 0 && r2 < 0 && r3 < 0)
            hw->paths.fan_rpm[0] = '\0';
    } else {
        hw->has_fan_rpm = false;
        hw->has_fan_mid_rpm = false;
        hw->rpm_cpu = -1;
        hw->rpm_gpu = -1;
        hw->rpm_mid = -1;
    }

    /* Keep platform_profile and custom-fan enable state current on fast
     * polls (pure sysfs reads, zero forks) so external Fn+F5 / asusd
     * transitions never leave hw->profile or Custom ON/OFF stale. */
    {
        hw_profile_t prev = hw->profile;
        int p = hw_read_platform_profile();
        if (p >= 0)
            hw->profile = (hw_profile_t)p;
        if (!hw->fan_staged && hw->paths.fan_curve[0]) {
            if (hw->profile != prev) {
                hw_fan_hwmon_read(hw);
            } else {
                if (ut_path_join(q, sizeof(q), hw->paths.fan_curve,
                                 "pwm1_enable") == 0)
                    hw->fan_cpu_on = fan_raw_is_on(ut_read_int(q));
                if (ut_path_join(q, sizeof(q), hw->paths.fan_curve,
                                 "pwm2_enable") == 0)
                    hw->fan_gpu_on = fan_raw_is_on(ut_read_int(q));
                if (hw->has_fan_mid &&
                    ut_path_join(q, sizeof(q), hw->paths.fan_curve,
                                 "pwm3_enable") == 0)
                    hw->fan_mid_on = fan_raw_is_on(ut_read_int(q));
            }
        }
    }

    read_telem_extras(hw);
}
