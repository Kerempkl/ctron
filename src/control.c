#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "control.h"
#include "daeboard.h"
#include "util.h"
#include "settings.h"
#include "display/display.h"

#include <errno.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define NB_WMI "/sys/devices/platform/asus-nb-wmi"
#define ARMOURY_ATTR "/sys/class/firmware-attributes/asus-armoury/attributes"

/* ---- aura tables ------------------------------------------------------ */

const char *const AURA_EFFECTS[] = {
    "static", "breathe", "rainbow-cycle", "rainbow-wave",
    "pulse", "comet", "flash", "stars",
    "rain", "highlight", "laser", "ripple"
};
const int AURA_EFFECT_COUNT = (int)(sizeof(AURA_EFFECTS) / sizeof(AURA_EFFECTS[0]));

const char *const AURA_COLOR_NAMES[] = {
    "Ice", "Red", "Green", "Blue", "Yellow", "Purple", "Orange", "White"
};
const char *const AURA_COLOR_HEX[] = {
    "00ffff", "ff0000", "00ff00", "0055ff", "ffff00", "ff00ff", "ff7700", "ffffff"
};
const int AURA_COLOR_COUNT = (int)(sizeof(AURA_COLOR_NAMES) / sizeof(AURA_COLOR_NAMES[0]));

int ctrl_aura_effect_idx(const char *name)
{
    if (!name)
        return -1;
    for (int i = 0; i < AURA_EFFECT_COUNT; i++)
        if (!strcasecmp(name, AURA_EFFECTS[i]))
            return i;
    return -1;
}

/* ---- small helpers ---------------------------------------------------- */

static int nbwmi_write(const char *attr, int v)
{
    char path[300], val[24];
    snprintf(path, sizeof(path), NB_WMI "/%s", attr);
    snprintf(val, sizeof(val), "%d", v);
    return ut_priv_write(path, val);
}

static bool use_asusctl_first(void)
{
    return g_prefs.write_pref == 0;
}

/* amd-pstate gives every CPU its own cpufreq policy (related_cpus holds a
 * single member each), so a limit must be written to all of them. Writing
 * cpu0 alone left the remaining cores clamped at base on dual-CCD Ryzen.
 *
 * All policies take the SAME value here, so a single `sudo -n tee`
 * with every path as an argument replaces N sequential sudo
 * invocations — 32 popens cost ~4 s per write and a snapshot apply
 * writes several times (epp + freq rounds + the re-assert), which is
 * where a 20 s apply came from. Paths are built explicitly from
 * hw->cpu_ids (the real present list — numbering is not contiguous on
 * every machine), not from a cpu* glob, so every tee argument matches
 * the path-scoped sudoers rule exactly. The whole invocation is a pure
 * argv vector — the value rides the pipe, no shell parses anything
 * (the old printf|sudo pipeline was the last privileged write through
 * /bin/sh, and its 4 KB command string refused machines beyond a few
 * dozen cpus). */
cpu_write_err_t ctrl_classify_tee_err(int direct_errno, int sudo_allowed,
                                      int rc, const char *stderr_msg)
{
    if (rc == 0)
        return CPU_W_OK;
    if (direct_errno != EACCES && direct_errno != EPERM)
        return direct_errno == EBUSY ? CPU_W_KERNEL_BUSY : CPU_W_KERNEL_ERR;
    if (!sudo_allowed)
        return CPU_W_NO_SUDO;
    if (stderr_msg && (strncmp(stderr_msg, "tee:", 4) == 0 ||
                       strstr(stderr_msg, "\ntee:") != NULL)) {
        if (strcasestr(stderr_msg, "busy") != NULL)
            return CPU_W_KERNEL_BUSY;
        return CPU_W_KERNEL_ERR;
    }
    return CPU_W_PRIV_DENIED;
}

static bool word_eq_trimmed(const char *s, const char *want)
{
    if (!s || !want)
        return false;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    size_t wl = strlen(want);
    if (strncmp(s, want, wl) != 0)
        return false;
    s += wl;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    return *s == '\0';
}

bool ctrl_epp_needs_powersave_gov(const char *driver, const char *governor,
                                  hw_epp_t target)
{
    if (target == HW_EPP_PERF || target < 0 || target >= HW_EPP_COUNT)
        return false;
    if (!word_eq_trimmed(governor, "performance"))
        return false;
    return word_eq_trimmed(driver, "amd-pstate-epp") ||
           word_eq_trimmed(driver, "amd_pstate_epp") ||
           word_eq_trimmed(driver, "intel_pstate");
}

bool ctrl_thermal_qos_latched(int req_khz, int info_khz,
                              int scaling_max_khz, int cooling_cur_state)
{
    if (cooling_cur_state != 0 || info_khz <= 0 || scaling_max_khz <= 0)
        return false;
    int eff_req = (req_khz > 0 && req_khz < info_khz) ? req_khz : info_khz;
    return eff_req - scaling_max_khz > 2000;
}

static const char *cpu_write_err_reason(cpu_write_err_t e)
{
    switch (e) {
    case CPU_W_NO_SUDO:     return "disabled by write_pref=no sudo";
    case CPU_W_PRIV_DENIED: return "needs root; no passwordless sudo";
    case CPU_W_KERNEL_BUSY: return "kernel returned EBUSY (governor/policy lock)";
    case CPU_W_KERNEL_ERR:  return "kernel rejected value";
    default:                return "write failed";
    }
}

static int sysfs_write_paths(const char (*pathv)[112], int npaths,
                             const char *val, cpu_write_err_t *err_out)
{
    if (err_out)
        *err_out = CPU_W_KERNEL_ERR;
    if (!pathv || npaths <= 0 || !val)
        return -1;
    int n = npaths < HW_CPU_MAX ? npaths : HW_CPU_MAX;

    /* Direct sysfs first (zero forks when running as root or when
     * systemd-tmpfiles.d / udev grants group write access); stop on the
     * first failed node. */
    bool direct_ok = true;
    int first_err = 0;
    for (int c = 0; c < n; c++) {
        if (ut_write_file(pathv[c], val) != 0) {
            first_err = errno;
            direct_ok = false;
            break;
        }
    }
    if (direct_ok) {
        if (err_out)
            *err_out = CPU_W_OK;
        return 0;
    }

    /* Non-permission kernel error (EBUSY, EINVAL, ENOENT, ...): running
     * sudo -n tee hits the exact same kernel rejection, so stop cleanly
     * without spawning sudo or marking privilege denial. */
    if (first_err != EACCES && first_err != EPERM) {
        if (err_out)
            *err_out = ctrl_classify_tee_err(first_err, 1, -1, NULL);
        return -1;
    }

    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        if (err_out)
            *err_out = CPU_W_NO_SUDO;
        return -1;
    }

    /* "timeout -k1 3 sudo -n tee p1 p2 ... pn" — one invocation,
     * explicit paths as argv words, value fed through the pipe. */
    const char *av[HW_CPU_MAX + 7];
    int ac = 0;
    av[ac++] = "timeout";
    av[ac++] = "-k1";
    av[ac++] = "3";
    av[ac++] = "sudo";
    av[ac++] = "-n";
    av[ac++] = "tee";
    for (int c = 0; c < n; c++)
        av[ac++] = pathv[c];
    av[ac] = NULL;

    char errbuf[256];
    int rc = ut_write_via_argv_err(av, val, errbuf, sizeof errbuf);
    cpu_write_err_t cls = ctrl_classify_tee_err(first_err, 1, rc, errbuf);
    if (cls == CPU_W_OK) {
        if (err_out)
            *err_out = CPU_W_OK;
        return 0;
    }

    /* If stderr starts with "tee:", sudo succeeded and the kernel driver
     * itself rejected the write (e.g. -EBUSY / -EINVAL): never retry 32
     * times per CPU and never mark privilege-denied. */
    if (cls == CPU_W_KERNEL_BUSY || cls == CPU_W_KERNEL_ERR) {
        if (err_out)
            *err_out = cls;
        return -1;
    }

    /* cls == CPU_W_PRIV_DENIED: for n > 1, a single-arg-only sudoers rule
     * could reject multi-arg tee. Probe pathv[0] ONCE first; if pathv[0]
     * also fails, bail immediately instead of spawning N doomed sudo calls. */
    if (n > 1) {
        const char *av0[] = {
            "timeout", "-k1", "3", "sudo", "-n", "tee", pathv[0], NULL
        };
        int rc0 = ut_write_via_argv_err(av0, val, errbuf, sizeof errbuf);
        cpu_write_err_t cls0 = ctrl_classify_tee_err(first_err, 1, rc0, errbuf);
        if (cls0 != CPU_W_OK) {
            if (cls0 == CPU_W_PRIV_DENIED)
                ut_priv_denied_mark();
            if (err_out)
                *err_out = cls0;
            return -1;
        }
        for (int c = 1; c < n; c++) {
            const char *avc[] = {
                "timeout", "-k1", "3", "sudo", "-n", "tee", pathv[c], NULL
            };
            int rcc = ut_write_via_argv_err(avc, val, errbuf, sizeof errbuf);
            cpu_write_err_t clsc = ctrl_classify_tee_err(first_err, 1, rcc, errbuf);
            if (clsc != CPU_W_OK) {
                if (clsc == CPU_W_PRIV_DENIED)
                    ut_priv_denied_mark();
                if (err_out)
                    *err_out = clsc;
                return -1;
            }
        }
        if (err_out)
            *err_out = CPU_W_OK;
        return 0;
    }

    ut_priv_denied_mark();
    if (err_out)
        *err_out = cls;
    return -1;
}

static int cpufreq_write_ids_ex(const int *ids, int nids, const char *leaf,
                                const char *val, cpu_write_err_t *err_out)
{
    if (!ids || nids <= 0) {
        if (err_out)
            *err_out = CPU_W_KERNEL_ERR;
        return -1;
    }
    char pathv[HW_CPU_MAX][112];
    int ncpus = nids < HW_CPU_MAX ? nids : HW_CPU_MAX;
    for (int c = 0; c < ncpus; c++)
        snprintf(pathv[c], sizeof pathv[c],
                 "/sys/devices/system/cpu/cpu%d/cpufreq/%s",
                 ids[c], leaf);
    return sysfs_write_paths(pathv, ncpus, val, err_out);
}

static int cpufreq_write_all_ex(const hw_state_t *hw, const char *leaf,
                                const char *val, cpu_write_err_t *err_out)
{
    if (!hw || hw->cpu_n <= 0) {
        if (err_out)
            *err_out = CPU_W_KERNEL_ERR;
        return -1;
    }
    return cpufreq_write_ids_ex(hw->cpu_ids, hw->cpu_n, leaf, val, err_out);
}

static int read_cooling_cur_state_exact(int cpu_id)
{
    char p[112], buf[32];
    snprintf(p, sizeof p,
             "/sys/devices/system/cpu/cpu%d/firmware_node/thermal_cooling/cur_state",
             cpu_id);
    if (ut_read_file(p, buf, sizeof buf) != 0)
        return -1;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf || *end != '\0' || v < 0 || v > 1000)
        return -1;
    return (int)v;
}

/* Kernel 7.3.x `drivers/acpi/processor_thermal.c` (`cpufreq_set_cur_state`)
 * latches `&pr->thermal_req` (`FREQ_QOS_MAX`) to `(policy->cpuinfo.max_freq *
 * 100) / 100` when passive cooling returns to `cur_state = 0`. If that ran
 * while `cpuinfo.max_freq` was at base clock (`Quiet` / resume under
 * `power-saver`), `&pr->thermal_req` stays pinned at nominal (e.g. `2401 MHz`
 * on Dragon Range) even after `cpuinfo_max_freq` returns to boost max (`5386 MHz`).
 * Re-writing `"0"` to `thermal_cooling/cur_state` ONLY when `cur_state` is
 * ALREADY `0` (never overriding active passive throttling `cur_state > 0`)
 * refreshes `&pr->thermal_req` to the live `cpuinfo_max_freq`.
 * Returns >0 count of refreshed CPUs, 0 when none were latched, -1 on write error. */
static int refresh_thermal_qos_if_latched(const int *ids, int n,
                                          const int *mhz_vals)
{
    if (!ids || n <= 0)
        return 0;
    char pathv[HW_CPU_MAX][112];
    int k = 0;
    int lim = n < HW_CPU_MAX ? n : HW_CPU_MAX;
    for (int i = 0; i < lim; i++) {
        char ip[96], sp[96];
        snprintf(ip, sizeof ip,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",
                 ids[i]);
        snprintf(sp, sizeof sp,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq",
                 ids[i]);
        int info_khz = ut_read_int(ip);
        int smax_khz = ut_read_int(sp);
        int cstate = read_cooling_cur_state_exact(ids[i]);
        int req_khz = mhz_vals ? mhz_vals[i] * 1000 : 0;
        if (ctrl_thermal_qos_latched(req_khz, info_khz, smax_khz, cstate)) {
            snprintf(pathv[k], sizeof pathv[k],
                     "/sys/devices/system/cpu/cpu%d/firmware_node/thermal_cooling/cur_state",
                     ids[i]);
            k++;
        }
    }
    if (k == 0)
        return 0;
    if (sysfs_write_paths(pathv, k, "0", NULL) != 0)
        return -1;
    ut_log("cpu thermal QoS: cleared stale cur_state=0 clamp on %d cpu(s)", k);
    return k;
}

static bool any_cpu_boost_enabled(const int *ids, int n)
{
    int g = ut_read_int("/sys/devices/system/cpu/cpufreq/boost");
    if (g == 0)
        return false;
    int seen = 0, on = 0;
    for (int i = 0; i < n; i++) {
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/boost", ids[i]);
        int v = ut_read_int(p);
        if (v >= 0) {
            seen++;
            if (v != 0)
                on++;
        }
    }
    if (seen > 0)
        return on > 0;
    if (g > 0)
        return true;
    int nt = ut_read_int("/sys/devices/system/cpu/intel_pstate/no_turbo");
    if (nt >= 0)
        return nt == 0;
    return false;
}

static void recompute_cpu_mhz_limit(hw_state_t *hw)
{
    int lim = 0;
    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
        int id = hw->cpu_ids[c];
        if (id >= 0 && id < HW_CPU_MAX && hw->cpu_mhz_core[id] > lim)
            lim = hw->cpu_mhz_core[id];
    }
    if (lim > 0) {
        hw->cpu_mhz_limit = lim;
        if (lim > hw->cpu_mhz_max)
            hw->cpu_mhz_max = lim;
    }
}

/* ---- platform --------------------------------------------------------- */

int ctrl_set_profile(hw_state_t *hw, hw_profile_t p)
{
    if (p < 0 || p >= HW_PROF_COUNT)
        return -1;
    const char *name = hw_profile_name(p);
    int rc = -1;

    if (hw->has_asusctl && use_asusctl_first()) {
        const char *av[] = { "asusctl", "profile", "set", name, NULL };
        rc = ut_exec_argv(av, NULL, 0);
    }
    if (rc != 0) {
        const char *acpi = (p == HW_QUIET) ? "quiet"
                         : (p == HW_PERFORMANCE) ? "performance"
                         : "balanced";
        rc = ut_priv_write("/sys/firmware/acpi/platform_profile", acpi);
    }
    if (rc == 0) {
        hw->profile = p;
        ut_log("profile: %s", name);
    } else {
        ut_log("profile: FAILED (need asusctl or passwordless sudo)");
    }
    return rc;
}

int ctrl_set_epp(hw_state_t *hw, hw_epp_t e)
{
    if (!hw || hw->cpu_n <= 0 || e < 0 || e >= HW_EPP_COUNT)
        return -1;

    {
        char ep0[96];
        snprintf(ep0, sizeof ep0,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference",
                 hw->cpu_ids[0]);
        if (!ut_path_exists(ep0)) {
            ut_log("epp: energy_performance_preference unavailable on this CPU");
            return -1;
        }
    }

    int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
    const char *ename = hw_epp_name(e);
    bool unlocked_gov = false;

    /* On amd-pstate-epp / intel_pstate, power-profiles-daemon sets
     * scaling_governor = "performance" under the Performance profile, which
     * makes store_energy_performance_preference() reject every non-performance
     * hint with -EBUSY even as root. Switching scaling_governor back to
     * "powersave" first unlocks all four EPP hints while keeping full
     * hardware boost when EPP is "performance". */
    if (e != HW_EPP_PERF) {
        char dp[96], drv[48] = {0};
        snprintf(dp, sizeof dp,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_driver",
                 hw->cpu_ids[0]);
        (void)ut_read_file(dp, drv, sizeof drv);

        int gov_ids[HW_CPU_MAX], gov_n = 0;
        for (int c = 0; c < ncpus; c++) {
            char gp[96], gov[48] = {0};
            snprintf(gp, sizeof gp,
                     "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor",
                     hw->cpu_ids[c]);
            if (ut_read_file(gp, gov, sizeof gov) == 0 &&
                ctrl_epp_needs_powersave_gov(drv, gov, e)) {
                gov_ids[gov_n++] = hw->cpu_ids[c];
            }
        }
        if (gov_n > 0) {
            cpu_write_err_t gerr = CPU_W_OK;
            if (cpufreq_write_ids_ex(gov_ids, gov_n, "scaling_governor",
                                     "powersave", &gerr) != 0) {
                ut_log("epp: FAILED unlocking scaling_governor (%s)",
                       cpu_write_err_reason(gerr));
                return -1;
            }
            unlocked_gov = true;
        }
    }

    cpu_write_err_t werr = CPU_W_OK;
    int rc = cpufreq_write_all_ex(hw, "energy_performance_preference",
                                  ename, &werr);
    if (rc != 0) {
        ut_log("epp: FAILED (%s)", cpu_write_err_reason(werr));
        return -1;
    }

    /* Rule 4: verify every present CPU's energy_performance_preference. */
    for (int c = 0; c < ncpus; c++) {
        char ep[96], got[48] = {0};
        snprintf(ep, sizeof ep,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/energy_performance_preference",
                 hw->cpu_ids[c]);
        if (ut_read_file(ep, got, sizeof got) != 0 ||
            hw_epp_from_name(got) != (int)e) {
            ut_log("epp: %s (VERIFY FAILED: cpu%d reads %s)",
                   ename, hw->cpu_ids[c], got[0] ? got : "--");
            return -1;
        }
    }

    hw->epp = e;
    if (unlocked_gov)
        ut_log("epp: %s (verified; scaling_governor→powersave)", ename);
    else
        ut_log("epp: %s (verified)", ename);
    return 0;
}

static int write_ceiling_buckets(const int *ids, const int *mhz_vals, int n,
                                 cpu_write_err_t *err_out)
{
    if (err_out)
        *err_out = CPU_W_OK;
    bool done[HW_CPU_MAX] = {0};
    for (int i = 0; i < n; i++) {
        if (done[i])
            continue;
        int mhz = mhz_vals[i];
        int grp[HW_CPU_MAX];
        int gn = 0;
        for (int j = i; j < n; j++) {
            if (!done[j] && mhz_vals[j] == mhz) {
                grp[gn++] = ids[j];
                done[j] = true;
            }
        }
        char val[24];
        snprintf(val, sizeof(val), "%d", mhz * 1000);
        cpu_write_err_t werr = CPU_W_OK;
        if (cpufreq_write_ids_ex(grp, gn, "scaling_max_freq", val, &werr) != 0) {
            if (err_out)
                *err_out = werr;
            return -1;
        }
    }
    return 0;
}

static int verify_ceiling_map(const int *ids, const int *mhz_vals, int n,
                              int *back_khz_out)
{
    int bad = 0, back_khz = 0;
    for (int i = 0; i < n; i++) {
        char rp[96];
        snprintf(rp, sizeof(rp),
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq",
                 ids[i]);
        int rv = ut_read_int(rp);
        int req = mhz_vals[i];
        if (rv <= 0 || rv / 1000 - req > 2 || req - rv / 1000 > 2)
            bad++;
        if (rv > back_khz)
            back_khz = rv;
    }
    if (back_khz_out)
        *back_khz_out = back_khz;
    return bad;
}

int ctrl_apply_cpu_ceilings(hw_state_t *hw, const int *ids,
                            const int *mhz_vals, int n, bool profile_switched)
{
    if (!hw || !ids || !mhz_vals || n <= 0 || n > HW_CPU_MAX)
        return -1;

    int eff_vals[HW_CPU_MAX];
    int max_req = 0;
    bool uniform = true;
    for (int i = 0; i < n; i++) {
        if (ids[i] < 0 || ids[i] >= HW_CPU_MAX || !hw_cpu_present(hw, ids[i]))
            return -1;
        int req = mhz_vals[i];
        int cmax = hw->cpu_mhz_core_max[ids[i]];
        /* On hybrid / heterogeneous CPUs (e.g. P+E, Zen+Zen-c, X3D), a core
         * whose known hardware ceiling is below the package peak clamps to
         * its own ceiling so global requests (--freq 5000) verify honestly. */
        if (cmax > 0 && hw->cpu_mhz_max > 0 && cmax < hw->cpu_mhz_max &&
            req > cmax)
            req = cmax;
        eff_vals[i] = req;
        if (req > max_req)
            max_req = req;
        if (mhz_vals[i] != mhz_vals[0])
            uniform = false;
    }

    /* NO pre-clamp to hw->cpu_mhz_max: under Quiet that snapshot holds
     * the base clock (2401 here) and would silently rewrite the
     * requested 5386 as 2401 — "verified" at the wrong value.
     *
     * Quiet pins the cpuinfo ceiling at the base clock; after a
     * profile switch amd-pstate (a) re-opens cpuinfo over ~1-3 s and
     * (b) ASYNCHRONOUSLY re-pins scaling_max to the base clock ~2-4 s
     * after the switch, clobbering writes that landed earlier. So a
     * write is only accepted after surviving two consecutive rounds,
     * and when `profile_switched` is true we also verify after the
     * post-switch settle window before returning. */
    int wrote_at_ms = 0, waited_ms = 0;
    int bad = n, back_khz = 0;
    int ok_streak = 0;
    int writes_done = 0;
    int rc = 0;
    bool boost_off_clamp = false;
    bool thermal_refreshed = false;
    cpu_write_err_t werr = CPU_W_OK;

    for (int round = 0; round < 8; round++) {
        if (round > 0) {
            ut_progress("CPU ceiling: waiting for the %d MHz window "
                        "(round %d/8)", max_req, round + 1);
            ut_progress_pct(round * 100 / 8);
            usleep(900000);
            waited_ms += 900;
        }
        if (ok_streak == 0) {
            int info_khz = 0;
            int per_info[HW_CPU_MAX] = {0};
            for (int i = 0; i < n; i++) {
                char ip[96];
                snprintf(ip, sizeof(ip),
                         "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",
                         ids[i]);
                int iv = ut_read_int(ip);
                per_info[i] = iv;
                if (iv > info_khz)
                    info_khz = iv;
            }
            if (info_khz > 0 && max_req * 1000 - info_khz > 2000) {
                /* Only wait for cpuinfo_max_freq to open when a profile switch
                 * is settling or boost is actually enabled on the target CPUs.
                 * When boost is off and no profile switch occurred, sleeping
                 * 6.3 s will never raise cpuinfo_max_freq above nominal. */
                if (!profile_switched && !any_cpu_boost_enabled(ids, n)) {
                    rc = write_ceiling_buckets(ids, eff_vals, n, &werr);
                    if (rc == 0)
                        bad = verify_ceiling_map(ids, eff_vals, n, &back_khz);
                    boost_off_clamp = true;
                    break;
                }
                continue; /* ceiling not open yet: writing would clamp */
            }
            /* Refine per-CPU targets against live heterogeneous cpuinfo_max_freq
             * once the fastest core's window is open. */
            for (int i = 0; i < n; i++) {
                if (per_info[i] > 0 && per_info[i] < info_khz - 2000 &&
                    eff_vals[i] * 1000 > per_info[i] + 2000)
                    eff_vals[i] = per_info[i] / 1000;
            }
            if (writes_done >= 3)
                continue; /* storm cap: verify-only from here on */

            rc = write_ceiling_buckets(ids, eff_vals, n, &werr);
            if (rc != 0)
                break;
            writes_done++;
            ut_progress("CPU ceiling: wrote %d MHz, verifying", max_req);
            wrote_at_ms = waited_ms;
        }
        bad = verify_ceiling_map(ids, eff_vals, n, &back_khz);
        if (bad > 0 && !thermal_refreshed) {
            int trc = refresh_thermal_qos_if_latched(ids, n, eff_vals);
            if (trc > 0) {
                thermal_refreshed = true;
                rc = write_ceiling_buckets(ids, eff_vals, n, &werr);
                if (rc != 0)
                    break;
                bad = verify_ceiling_map(ids, eff_vals, n, &back_khz);
            }
        }
        if (bad == 0) {
            ok_streak++;
            if (ok_streak >= 2)
                break;
        } else {
            ok_streak = 0;
        }
    }

    /* Post-profile-switch async re-pin guard (~2.4 s total window): re-read
     * after the settle delay and re-write once only if amd-pstate clobbered. */
    if (rc == 0 && bad == 0 && profile_switched && waited_ms < 2400) {
        ut_progress("freq re-assert after the profile-switch window");
        usleep(1500000);
        waited_ms += 1500;
        bad = verify_ceiling_map(ids, eff_vals, n, &back_khz);
        if (bad != 0) {
            if (!thermal_refreshed)
                (void)refresh_thermal_qos_if_latched(ids, n, eff_vals);
            rc = write_ceiling_buckets(ids, eff_vals, n, &werr);
            if (rc == 0) {
                wrote_at_ms = waited_ms;
                usleep(250000);
                bad = verify_ceiling_map(ids, eff_vals, n, &back_khz);
            }
        }
    }

    if (rc == 0 && bad != 0 && back_khz == 0)
        bad = verify_ceiling_map(ids, eff_vals, n, &back_khz);

    if (rc == 0 && bad == 0) {
        for (int i = 0; i < n; i++)
            hw->cpu_mhz_core[ids[i]] = eff_vals[i];
        recompute_cpu_mhz_limit(hw);
        if (uniform && n == hw->cpu_n) {
            if (wrote_at_ms > 0)
                ut_log("cpu max: %d MHz (verified, after a %d.%d s profile-switch window)",
                       max_req, wrote_at_ms / 1000, (wrote_at_ms % 1000) / 100);
            else
                ut_log("cpu max: %d MHz (verified)", max_req);
        } else {
            ut_log("cpu ceilings: %d cpu(s) verified (peak %d MHz)", n, max_req);
        }
    } else if (rc == 0) {
        /* rule 4: the driver clamped the request without failing */
        ut_log("cpu max: %d MHz requested, kernel kept %d MHz on %d/%d cpus (%s)",
               max_req, back_khz / 1000, bad, n,
               boost_off_clamp ? "CPU boost is off" : "driver clamp");
        if (back_khz > 0 && n == hw->cpu_n)
            hw->cpu_mhz_limit = back_khz / 1000;
        return -1;
    } else {
        ut_log("cpu max: FAILED (%s)", cpu_write_err_reason(werr));
    }
    return rc;
}

int ctrl_set_cpu_max_mhz(hw_state_t *hw, int mhz)
{
    if (!hw || hw->cpu_n <= 0)
        return -1;
    int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
    int vals[HW_CPU_MAX];
    for (int i = 0; i < ncpus; i++)
        vals[i] = mhz;
    return ctrl_apply_cpu_ceilings(hw, hw->cpu_ids, vals, ncpus, false);
}

int ctrl_set_cpu_max_mhz_list(hw_state_t *hw, const int *ids, int nids, int mhz)
{
    if (!hw || !ids || nids <= 0 || nids > HW_CPU_MAX)
        return -1;
    int vals_arr[HW_CPU_MAX];
    int peak_eff = 0;
    for (int i = 0; i < nids; i++) {
        if (ids[i] < 0 || ids[i] >= HW_CPU_MAX || !hw_cpu_present(hw, ids[i]))
            return -1;
        int eff = mhz;
        int cmax = hw->cpu_mhz_core_max[ids[i]];
        if (cmax > 0 && hw->cpu_mhz_max > 0 && cmax < hw->cpu_mhz_max &&
            eff > cmax)
            eff = cmax;
        vals_arr[i] = eff;
        if (eff > peak_eff)
            peak_eff = eff;
    }

    cpu_write_err_t werr = CPU_W_OK;
    int rc = write_ceiling_buckets(ids, vals_arr, nids, &werr);
    if (rc != 0) {
        ut_log("cpu %d%s max: FAILED (%s)",
               ids[0], nids > 1 ? "+" : "", cpu_write_err_reason(werr));
        return rc;
    }

    int bad = 0, last_back = -1;
    for (int pass = 0; pass < 2; pass++) {
        bad = 0;
        last_back = -1;
        for (int i = 0; i < nids; i++) {
            char rp[96];
            snprintf(rp, sizeof(rp),
                     "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq",
                     ids[i]);
            int back_khz = ut_read_int(rp);
            int back = back_khz > 0 ? back_khz / 1000 : -1;
            int want = vals_arr[i];
            last_back = back;
            if (back > 0 && back - want <= 2 && want - back <= 2) {
                hw->cpu_mhz_core[ids[i]] = want;
            } else {
                if (back > 0)
                    hw->cpu_mhz_core[ids[i]] = back;
                bad++;
            }
        }
        if (bad == 0 || pass == 1)
            break;
        if (refresh_thermal_qos_if_latched(ids, nids, vals_arr) <= 0)
            break;
        if (write_ceiling_buckets(ids, vals_arr, nids, &werr) != 0)
            break;
    }
    recompute_cpu_mhz_limit(hw);

    if (bad == 0) {
        if (nids == 1)
            ut_log("cpu %d max: %d MHz (verified)", ids[0], vals_arr[0]);
        else if (nids == 2)
            ut_log("cpu %d·%d max: %d MHz (verified)", ids[0], ids[1], peak_eff);
        else
            ut_log("cpu batch (%d threads) max: %d MHz (verified)", nids, peak_eff);
    } else {
        if (nids == 1)
            ut_log("cpu %d max: %d MHz (VERIFY FAILED: reads %d)",
                   ids[0], vals_arr[0], last_back);
        else
            ut_log("cpu batch (%d/%d failed) max: %d MHz (VERIFY FAILED: reads %d)",
                   bad, nids, peak_eff, last_back);
        rc = -1;
    }
    return rc;
}

int ctrl_set_cpu_max_mhz_core(hw_state_t *hw, int cpu, int mhz)
{
    return ctrl_set_cpu_max_mhz_list(hw, &cpu, 1, mhz);
}

/* live active platform profile; -2 unreadable */
static int active_profile_read(void)
{
    char b[32];
    if (ut_read_file("/sys/firmware/acpi/platform_profile", b, sizeof(b)) != 0)
        return -2;
    return hw_profile_from_name(b);
}

/* asusd power-source profile takeover. ac/bat: -2 leave alone,
 * -1 stop auto-switching, 0..2 the hw_profile_t to enforce. Values
 * travel as NAMES (asusd's numeric enum differs from ours); the
 * change-flags go over D-Bus (busctl) because asusctl has no flag
 * for them. No daemon restart — property writes persist to asusd.ron.
 * Verification reads the daemon's live state: the ron file flushes
 * asynchronously and races an immediate re-read. */
int ctrl_set_asusd_auto(hw_state_t *hw, int ac, int bat)
{
    if (!hw->has_asusctl) {
        ut_log("asusd auto-profile: asusctl not available");
        return -1;
    }
    int rc = 0;
    /* asusctl profile set -a/-b also applies the target profile
     * immediately when running on that power source — the user asked
     * for a future-behavior change, so remember the current mode */
    int prev_active = active_profile_read();

    for (int side = 0; side < 2; side++) {
        int mode = side == 0 ? ac : bat;
        if (mode == -2)
            continue;
        const char *flag = side == 0 ? "ChangePlatformProfileOnAc"
                                     : "ChangePlatformProfileOnBattery";
        const char *opt = side == 0 ? "-a" : "-b";
        const char *which = side == 0 ? "AC" : "battery";

        const char *bav[] = {
            "busctl", "set-property", "xyz.ljones.Asusd", "/xyz/ljones",
            "xyz.ljones.Platform", flag, "b", mode >= 0 ? "true" : "false",
            NULL
        };
        if (ut_exec_argv(bav, NULL, 0) != 0) {
            ut_log("asusd %s auto-profile: busctl FAILED", which);
            rc = -1;
            continue;
        }
        if (mode >= 0) {
            const char *aav[] = {
                "asusctl", "profile", "set", opt,
                hw_profile_name((hw_profile_t)mode), NULL
            };
            if (ut_exec_argv(aav, NULL, 0) != 0) {
                ut_log("asusd %s auto-profile: asusctl FAILED", which);
                rc = -1;
            }
        }
    }

    /* asusctl's side-effect may have moved the active mode; prev_active
     * (read above, after any explicit profile write) is what the user
     * wants the mode to be — put it back if it moved */
    if (prev_active >= 0) {
        int now = active_profile_read();
        if (now >= 0 && now != prev_active) {
            const char *rav[] = {
                "asusctl", "profile", "set",
                hw_profile_name((hw_profile_t)prev_active), NULL
            };
            if (ut_exec_argv(rav, NULL, 0) == 0) {
                hw->profile = (hw_profile_t)prev_active;
                ut_log("asusd auto-profile: active mode restored to %s",
                       hw_profile_name((hw_profile_t)prev_active));
            } else {
                ut_log("asusd auto-profile: restore to %s FAILED",
                       hw_profile_name((hw_profile_t)prev_active));
            }
        }
    }

    /* rule 4: verify against the daemon's live state */
    for (int side = 0; side < 2; side++) {
        int mode = side == 0 ? ac : bat;
        if (mode == -2)
            continue;
        const char *which = side == 0 ? "AC" : "battery";
        int flag = hw_asusd_auto_flag(side == 0 ? "ChangePlatformProfileOnAc"
                                                : "ChangePlatformProfileOnBattery");
        int prof = flag == 1 ? hw_asusd_auto_profile(side == 0) : -2;
        int got = flag == 0 ? -1 : (flag == 1 && prof >= 0 ? prof : -2);
        if (got != mode) {
            ut_log("asusd %s auto-profile: VERIFY FAILED (daemon reads %d)",
                   which, got);
            rc = -1;
        } else if (side == 0) {
            hw->asusd_ac = got;
        } else {
            hw->asusd_bat = got;
        }
    }
    if (rc == 0)
        ut_log("asusd auto-profile: AC %s · battery %s (verified)",
               hw->asusd_ac == -1 ? "off" : hw_profile_name((hw_profile_t)hw->asusd_ac),
               hw->asusd_bat == -1 ? "off" : hw_profile_name((hw_profile_t)hw->asusd_bat));
    return rc;
}

int ctrl_set_cpu_boost(hw_state_t *hw, bool on)
{
    if (!hw)
        return -1;

    const char *vstr = on ? "1" : "0";
    bool has_global = ut_path_exists("/sys/devices/system/cpu/cpufreq/boost");
    int per_ids[HW_CPU_MAX];
    int per_n = 0;
    int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
    for (int c = 0; c < ncpus; c++) {
        char p[96];
        snprintf(p, sizeof p,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/boost",
                 hw->cpu_ids[c]);
        if (ut_path_exists(p))
            per_ids[per_n++] = hw->cpu_ids[c];
    }

    bool has_intel_no_turbo = (!has_global && per_n == 0 &&
        ut_path_exists("/sys/devices/system/cpu/intel_pstate/no_turbo"));

    if (!has_global && per_n == 0 && !has_intel_no_turbo) {
        ut_log("cpu boost: FAILED (sysfs boost node unavailable)");
        return -1;
    }

    cpu_write_err_t werr = CPU_W_OK;
    if (has_intel_no_turbo) {
        /* intel_pstate/no_turbo is inverted: "0" = turbo enabled, "1" = disabled */
        char ipath[1][112];
        snprintf(ipath[0], sizeof ipath[0],
                 "/sys/devices/system/cpu/intel_pstate/no_turbo");
        if (sysfs_write_paths(ipath, 1, on ? "0" : "1", &werr) != 0) {
            ut_log("cpu boost: FAILED (%s)", cpu_write_err_reason(werr));
            return -1;
        }
    } else {
        char gpath[1][112];
        snprintf(gpath[0], sizeof gpath[0], "/sys/devices/system/cpu/cpufreq/boost");

        if (on) {
            /* Global boost MUST be enabled before per-policy store_local_boost("1"),
             * otherwise drivers/cpufreq/cpufreq.c rejects per-CPU "1" with -EINVAL. */
            if (has_global && sysfs_write_paths(gpath, 1, vstr, &werr) != 0) {
                ut_log("cpu boost: FAILED (%s)", cpu_write_err_reason(werr));
                return -1;
            }
            if (per_n > 0 && cpufreq_write_ids_ex(per_ids, per_n, "boost",
                                                  vstr, &werr) != 0) {
                ut_log("cpu boost: FAILED (%s)", cpu_write_err_reason(werr));
                return -1;
            }
            if (per_n > 0)
                (void)refresh_thermal_qos_if_latched(per_ids, per_n, NULL);
        } else {
            if (per_n > 0 && cpufreq_write_ids_ex(per_ids, per_n, "boost",
                                                  vstr, &werr) != 0) {
                ut_log("cpu boost: FAILED (%s)", cpu_write_err_reason(werr));
                return -1;
            }
            if (has_global && sysfs_write_paths(gpath, 1, vstr, &werr) != 0) {
                ut_log("cpu boost: FAILED (%s)", cpu_write_err_reason(werr));
                return -1;
            }
        }
    }

    /* Rule 4: verify effective boost state across global + per-CPU nodes. */
    bool known = false;
    bool got = hw_cpu_boost_read_live(hw, &known);
    if (!known || got != on) {
        ut_log("cpu boost: %s (VERIFY FAILED)", on ? "on" : "off");
        return -1;
    }

    hw->cpu_boost = on;
    for (int c = 0; c < ncpus; c++) {
        int id = hw->cpu_ids[c];
        if (id < 0 || id >= HW_CPU_MAX)
            continue;
        char sp[96];
        snprintf(sp, sizeof sp,
                 "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", id);
        int skhz = ut_read_int(sp);
        if (skhz > 0)
            hw->cpu_mhz_core[id] = skhz / 1000;
    }
    recompute_cpu_mhz_limit(hw);
    ut_log("cpu boost: %s (verified)", on ? "on" : "off");
    return 0;
}

/* ---- power ------------------------------------------------------------ */

/* Pure argv builders (no shell): the three integer words point into
 * bufs, which the caller supplies; the NULL-terminated vectors are
 * exec'd verbatim by ut_exec_argv under its 3 s timeout. */
void ctrl_ppt_ryzen_argv(const char *path, int spl, int sppt, int fppt,
                         const char *av[10], char bufs[3][16])
{
    snprintf(bufs[0], sizeof bufs[0], "%d", spl * 1000);
    snprintf(bufs[1], sizeof bufs[1], "%d", sppt * 1000);
    snprintf(bufs[2], sizeof bufs[2], "%d", fppt * 1000);
    av[0] = "sudo";
    av[1] = "-n";
    av[2] = path && path[0] ? path : "ryzenadj";
    av[3] = "-a";
    av[4] = bufs[0];
    av[5] = "-c";
    av[6] = bufs[1];
    av[7] = "-b";
    av[8] = bufs[2];
    av[9] = NULL;
}

void ctrl_ppt_wrapper_argv(const char *path, int spl, int sppt, int fppt,
                           const char *av[7], char bufs[3][16])
{
    snprintf(bufs[0], sizeof bufs[0], "%d", spl * 1000);
    snprintf(bufs[1], sizeof bufs[1], "%d", sppt * 1000);
    snprintf(bufs[2], sizeof bufs[2], "%d", fppt * 1000);
    av[0] = "sudo";
    av[1] = "-n";
    av[2] = path && path[0] ? path : CTRON_PPT_WRAPPER;
    av[3] = bufs[0];
    av[4] = bufs[1];
    av[5] = bufs[2];
    av[6] = NULL;
}

void ctrl_smu_mp1_pack(unsigned op, unsigned arg0,
                       unsigned char args_out[24],
                       unsigned char cmd_out[4])
{
    uint32_t a0 = (uint32_t)arg0;
    uint32_t cmd = (uint32_t)op;
    memset(args_out, 0, 24);
    memcpy(args_out, &a0, sizeof a0);
    memcpy(cmd_out, &cmd, sizeof cmd);
}

void ctrl_tctl_ryzen_argv(const char *path, int celsius,
                          const char *av[6], char buf[16])
{
    snprintf(buf, 16, "%d", celsius);
    av[0] = "sudo";
    av[1] = "-n";
    av[2] = path && path[0] ? path : "ryzenadj";
    av[3] = "-f";
    av[4] = buf;
    av[5] = NULL;
}

void ctrl_tctl_wrapper_argv(const char *path, int celsius,
                            const char *av[6], char buf[16])
{
    snprintf(buf, 16, "%d", celsius);
    av[0] = "sudo";
    av[1] = "-n";
    av[2] = path && path[0] ? path : CTRON_PPT_WRAPPER;
    av[3] = "tctl";
    av[4] = buf;
    av[5] = NULL;
}

#define RYZEN_SMU_ARGS "/sys/kernel/ryzen_smu_drv/smu_args"
#define RYZEN_SMU_MP1  "/sys/kernel/ryzen_smu_drv/mp1_smu_cmd"

static bool s_smu_tee_dead;

static int smu_mp1_check_rsp(void)
{
    int rsp = hw_smu_mp1_rsp();
    /* rsp == 1 is SMU_Return_OK; < 0 means unreadable (defer to pm_table) */
    return (rsp < 0 || rsp == 1) ? 0 : -1;
}

static int smu_mp1_send_direct(unsigned op, unsigned arg0)
{
    unsigned char args_buf[24], cmd_buf[4];
    ctrl_smu_mp1_pack(op, arg0, args_buf, cmd_buf);
    if (ut_write_bin(RYZEN_SMU_ARGS, args_buf, sizeof args_buf) != 0)
        return -1;
    if (ut_write_bin(RYZEN_SMU_MP1, cmd_buf, sizeof cmd_buf) != 0)
        return -1;
    return smu_mp1_check_rsp();
}

static int smu_mp1_send_tee(unsigned op, unsigned arg0)
{
    if (s_smu_tee_dead)
        return -1;
    unsigned char args_buf[24], cmd_buf[4];
    ctrl_smu_mp1_pack(op, arg0, args_buf, cmd_buf);
    const char *av_args[] = {
        "timeout", "-k1", "3", "sudo", "-n", "tee", RYZEN_SMU_ARGS, NULL
    };
    const char *av_cmd[] = {
        "timeout", "-k1", "3", "sudo", "-n", "tee", RYZEN_SMU_MP1, NULL
    };
    if (ut_write_bytes_via_argv(av_args, args_buf, sizeof args_buf) != 0) {
        s_smu_tee_dead = true;
        return -1;
    }
    if (ut_write_bytes_via_argv(av_cmd, cmd_buf, sizeof cmd_buf) != 0) {
        s_smu_tee_dead = true;
        return -1;
    }
    return smu_mp1_check_rsp();
}

static int ppt_try_ryzenadj(int spl, int sppt, int fppt)
{
    static const char *const paths[] = {
        "/usr/bin/ryzenadj", "/usr/sbin/ryzenadj", "ryzenadj",
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (paths[i][0] == '/' && access(paths[i], X_OK) != 0)
            continue;
        if (paths[i][0] != '/' && !ut_have_cmd(paths[i]))
            continue;
        const char *av[10];
        char bufs[3][16];
        ctrl_ppt_ryzen_argv(paths[i], spl, sppt, fppt, av, bufs);
        if (ut_exec_argv(av, NULL, 0) == 0)
            return 0;
    }
    return -1;
}

static int tctl_try_ryzenadj(int celsius)
{
    static const char *const paths[] = {
        "/usr/bin/ryzenadj", "/usr/sbin/ryzenadj", "ryzenadj",
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (paths[i][0] == '/' && access(paths[i], X_OK) != 0)
            continue;
        if (paths[i][0] != '/' && !ut_have_cmd(paths[i]))
            continue;
        const char *av[6];
        char buf[16];
        ctrl_tctl_ryzen_argv(paths[i], celsius, av, buf);
        if (ut_exec_argv(av, NULL, 0) == 0)
            return 0;
    }
    return -1;
}

/* Verify SMU PPT limits via live pm_table read-back (Rule 4).
 * Returns 1 when verified, 0 when pm_table is absent/unverified version,
 * -1 when live pm_table disagrees after retries. */
static int smu_verify_ppt(int spl, int sppt, int fppt,
                          int *ls_out, int *lp_out, int *lf_out)
{
    int ls = -1, lp = -1, lf = -1;
    for (int attempt = 0; attempt < 3; attempt++) {
        /* Clear ryzen_smu's 1-jiffy pm_jiffies refresh gate before reading */
        usleep(attempt == 0 ? 20000 : 40000);
        if (hw_smu_limits_read_live(&ls, &lp, &lf, NULL) != 0) {
            if (ls_out) *ls_out = -1;
            if (lp_out) *lp_out = -1;
            if (lf_out) *lf_out = -1;
            return 0;
        }
        if (ls <= 0 || lp <= 0 || lf <= 0)
            return 0;
        if (abs(ls - spl) <= 1 && abs(lp - sppt) <= 1 && abs(lf - fppt) <= 1) {
            if (ls_out) *ls_out = ls;
            if (lp_out) *lp_out = lp;
            if (lf_out) *lf_out = lf;
            return 1;
        }
    }
    if (ls_out) *ls_out = ls;
    if (lp_out) *lp_out = lp;
    if (lf_out) *lf_out = lf;
    return -1;
}

static int smu_verify_tctl(int celsius, int *lt_out)
{
    int lt = -1;
    for (int attempt = 0; attempt < 3; attempt++) {
        usleep(attempt == 0 ? 20000 : 40000);
        if (hw_smu_limits_read_live(NULL, NULL, NULL, &lt) != 0) {
            if (lt_out) *lt_out = -1;
            return 0;
        }
        if (lt <= 0)
            return 0;
        if (abs(lt - celsius) <= 1) {
            if (lt_out) *lt_out = lt;
            return 1;
        }
    }
    if (lt_out) *lt_out = lt;
    return -1;
}

static int rapl_write_domain(const char *base, int idx1, int idx2,
                             int pl1, int pl2)
{
    if (!base || !base[0] || idx1 < 0 || idx2 < 0)
        return -1;
    char p[256], v[32];
    snprintf(p, sizeof p, "%s/enabled", base);
    if (ut_read_int(p) == 0 && ut_priv_write(p, "1") != 0)
        return -1;
    snprintf(p, sizeof p, "%s/constraint_%d_power_limit_uw", base, idx1);
    snprintf(v, sizeof v, "%llu", (unsigned long long)pl1 * 1000000ULL);
    int r1 = ut_priv_write(p, v);
    snprintf(p, sizeof p, "%s/constraint_%d_power_limit_uw", base, idx2);
    snprintf(v, sizeof v, "%llu", (unsigned long long)pl2 * 1000000ULL);
    int r2 = ut_priv_write(p, v);
    return (r1 == 0 && r2 == 0) ? 0 : -1;
}

static int rapl_read_w(const char *base, int idx)
{
    if (!base || !base[0] || idx < 0)
        return -1;
    char p[256];
    uint64_t uw = 0;
    snprintf(p, sizeof p, "%s/constraint_%d_power_limit_uw", base, idx);
    if (ut_read_u64(p, &uw) != 0)
        return -1;
    return hw_rapl_uw_to_w(uw);
}

static int rapl_read_max_w(const char *base, int idx)
{
    if (!base || !base[0] || idx < 0)
        return -1;
    char p[256];
    uint64_t uw = 0;
    snprintf(p, sizeof p, "%s/constraint_%d_max_power_uw", base, idx);
    if (ut_read_u64(p, &uw) != 0)
        return -1;
    uint64_t w = uw / 1000000ULL;
    if (w < 15 || w > 250)
        return -1;
    return (int)w;
}

/* Read-back verification for intel-rapl MSR (+ optional MMIO) writes (Rule 4):
 *  +1 = effective min(MSR, MMIO) matches within ±1 W
 *   0 = unreadable/stale — unverifiable
 *  -1 = effective limit disagrees; *msr_locked_out = true when MSR stayed
 *       below target (BIOS MSR lock bit) */
static int rapl_verify_pl(const hw_state_t *hw, int pl1, int pl2,
                          int *l1_out, int *l2_out, bool *msr_locked_out)
{
    int m1 = rapl_read_w(hw->paths.rapl_msr, hw->cache.rapl_msr_pl1);
    int m2 = rapl_read_w(hw->paths.rapl_msr, hw->cache.rapl_msr_pl2);
    int mm1 = rapl_read_w(hw->paths.rapl_mmio, hw->cache.rapl_mmio_pl1);
    int mm2 = rapl_read_w(hw->paths.rapl_mmio, hw->cache.rapl_mmio_pl2);
    int e1 = hw_rapl_effective_w(m1, mm1);
    int e2 = hw_rapl_effective_w(m2, mm2);
    if (l1_out) *l1_out = e1;
    if (l2_out) *l2_out = e2;
    if (msr_locked_out) *msr_locked_out = false;
    if (!hw_pl_vals_valid(2, e1, e2, -1))
        return 0;
    if (abs(e1 - pl1) <= 1 && abs(e2 - pl2) <= 1)
        return 1;
    if (msr_locked_out &&
        ((m1 > 0 && m1 < pl1 - 1) || (m2 > 0 && m2 < pl2 - 1)))
        *msr_locked_out = true;
    return -1;
}

/* one PL write through the resolved interface (hw->pl_mode). Values
 * arrive already clamped and ordered. */
static int pl_write(hw_state_t *hw, int pl1, int pl2, int pl3)
{
    int n = (hw->pl_n == 2) ? 2 : 3;
    switch (hw->pl_mode) {
    case HW_PL_ARMOURY: {
        const char *attrs[3] = { "ppt_pl1_spl", "ppt_pl2_sppt", "ppt_pl3_fppt" };
        int vals[3];
        int rc = 0;
        vals[0] = pl1; vals[1] = pl2; vals[2] = pl3;
        for (int i = 0; i < n; i++) {
            char path[384], val[16];
            snprintf(path, sizeof(path), "%s/%s/current_value",
                     ARMOURY_ATTR, attrs[i]);
            snprintf(val, sizeof(val), "%d", vals[i]);
            if (ut_priv_write(path, val) != 0)
                rc = -1;
        }
        return rc;
    }
    case HW_PL_RYZEN_SMU: {
        unsigned op_spl, op_sppt, op_fppt;
        if (hw_ryzen_smu_mp1_ops(hw->smu_codename, hw->smu_mp1_ver,
                                 &op_spl, &op_sppt, &op_fppt, NULL) != 0)
            return -1;
        /* 1. Direct group-writable sysfs (ctron.tmpfiles.conf: 0 forks) */
        if (smu_mp1_send_direct(op_spl,  (unsigned)(pl1 * 1000)) == 0 &&
            smu_mp1_send_direct(op_sppt, (unsigned)(pl2 * 1000)) == 0 &&
            smu_mp1_send_direct(op_fppt, (unsigned)(pl3 * 1000)) == 0)
            return 0;
        if (!ut_sudo_fallback_allowed()) {
            ut_priv_denied_mark();
            return -1;
        }
        /* 2. Root-owned ctron-ppt wrapper (SECURITY.md §4.3) */
        if (access(CTRON_PPT_WRAPPER, X_OK) == 0) {
            const char *av[7];
            char bufs[3][16];
            ctrl_ppt_wrapper_argv(CTRON_PPT_WRAPPER, pl1, pl2, pl3,
                                  av, bufs);
            if (ut_exec_argv(av, NULL, 0) == 0)
                return 0;
        }
        /* 3. Binary-safe sudo -n tee to ryzen_smu_drv/{smu_args,mp1_smu_cmd} */
        if (smu_mp1_send_tee(op_spl,  (unsigned)(pl1 * 1000)) == 0 &&
            smu_mp1_send_tee(op_sppt, (unsigned)(pl2 * 1000)) == 0 &&
            smu_mp1_send_tee(op_fppt, (unsigned)(pl3 * 1000)) == 0)
            return 0;
        /* 4. Legacy sudoers fallback to ryzenadj when installed */
        if (ppt_try_ryzenadj(pl1, pl2, pl3) == 0)
            return 0;
        ut_priv_denied_mark();
        return -1;
    }
    case HW_PL_RYZENADJ: {
        if (!ut_sudo_fallback_allowed()) {
            ut_priv_denied_mark();
            return -1;
        }
        if (access(CTRON_PPT_WRAPPER, X_OK) == 0) {
            const char *av[7];
            char bufs[3][16];
            ctrl_ppt_wrapper_argv(CTRON_PPT_WRAPPER, pl1, pl2, pl3,
                                  av, bufs);
            if (ut_exec_argv(av, NULL, 0) == 0)
                return 0;
        }
        if (ppt_try_ryzenadj(pl1, pl2, pl3) == 0)
            return 0;
        ut_priv_denied_mark();
        return -1;
    }
    case HW_PL_INTEL_RAPL: {
        bool prev_denied = ut_priv_denied();
        int rc_msr = rapl_write_domain(hw->paths.rapl_msr,
                                       hw->cache.rapl_msr_pl1,
                                       hw->cache.rapl_msr_pl2, pl1, pl2);
        bool has_mmio = (hw->paths.rapl_mmio[0] != '\0' &&
                         hw->cache.rapl_mmio_pl1 >= 0 &&
                         hw->cache.rapl_mmio_pl2 >= 0);
        if (!has_mmio)
            return rc_msr;
        int rc_mmio = rapl_write_domain(hw->paths.rapl_mmio,
                                        hw->cache.rapl_mmio_pl1,
                                        hw->cache.rapl_mmio_pl2, pl1, pl2);
        if (rc_msr != 0 && rc_mmio == 0 && !prev_denied)
            ut_priv_denied_clear();
        return (rc_msr == 0 || rc_mmio == 0) ? 0 : -1;
    }
    default: {
        int rc = 0;
        if (nbwmi_write("ppt_pl1_spl", pl1) != 0)  rc = -1;
        if (nbwmi_write("ppt_pl2_sppt", pl2) != 0) rc = -1;
        if (n >= 3 && nbwmi_write("ppt_fppt", pl3) != 0) rc = -1;
        return rc;
    }
    }
}

static int armoury_read_w(const char *attr)
{
    char buf[32] = {0};
    if (hw_armoury_read(attr, buf, sizeof buf) != 0)
        return -1;
    int v = atoi(buf);
    return v > 5 ? v : -1;
}

/* Read-back verification for asus-armoury writes (Rule 4):
 *  +1 = live current_value matches within ±1 W
 *   0 = unreadable or stale cache (<= 5 W) — unverifiable, not a hard fail
 *  -1 = firmware returned a different valid watt value (clamped/ignored) */
static int armoury_verify_pl(int n, int pl1, int pl2, int pl3,
                             int *l1_out, int *l2_out, int *l3_out)
{
    int l1 = armoury_read_w("ppt_pl1_spl");
    int l2 = armoury_read_w("ppt_pl2_sppt");
    int l3 = (n >= 3) ? armoury_read_w("ppt_pl3_fppt") : -1;
    if (l1_out) *l1_out = l1;
    if (l2_out) *l2_out = l2;
    if (l3_out) *l3_out = l3;
    if (!hw_pl_vals_valid(n, l1, l2, l3))
        return 0;
    if (abs(l1 - pl1) <= 1 && abs(l2 - pl2) <= 1 &&
        (n == 2 || abs(l3 - pl3) <= 1))
        return 1;
    return -1;
}

static void pl_log_ok(const hw_state_t *hw, int pl1, int pl2, int pl3,
                      bool verified)
{
    char wbuf[40];
    if (hw->pl_n == 2)
        snprintf(wbuf, sizeof wbuf, "%d/%d W", pl1, pl2);
    else
        snprintf(wbuf, sizeof wbuf, "%d/%d/%d W", pl1, pl2, pl3);

    switch (hw->pl_mode) {
    case HW_PL_ARMOURY:
        ut_log("pl: %s via armoury%s", wbuf, verified ? " (verified)" : "");
        break;
    case HW_PL_RYZEN_SMU:
        if (verified)
            ut_log("pl: %s via ryzen_smu (verified)", wbuf);
        else
            ut_log("pl: %s via ryzen_smu (re-apply after reboot/profile change)", wbuf);
        break;
    case HW_PL_RYZENADJ:
        if (verified)
            ut_log("pl: %s via ryzenadj (verified)", wbuf);
        else
            ut_log("pl: %s via ryzenadj (no read-back on this platform "
                   "— re-apply after reboot/profile change)", wbuf);
        break;
    case HW_PL_INTEL_RAPL:
        ut_log("pl: %s via intel-rapl%s", wbuf, verified ? " (verified)" : "");
        break;
    default:
        ut_log("pl: %s via legacy nb-wmi (unverifiable on this platform)", wbuf);
    }
}

bool ctrl_pl_limits(const hw_state_t *hw,
                    int *pl1_min, int *pl1_max,
                    int *pl2_min, int *pl2_max,
                    int *pl3_min, int *pl3_max)
{
    if (hw && hw->pl_mode == HW_PL_INTEL_RAPL) {
        int m1 = rapl_read_max_w(hw->paths.rapl_msr, hw->cache.rapl_msr_pl1);
        int m2 = rapl_read_max_w(hw->paths.rapl_msr, hw->cache.rapl_msr_pl2);
        int mm1 = rapl_read_max_w(hw->paths.rapl_mmio, hw->cache.rapl_mmio_pl1);
        int mm2 = rapl_read_max_w(hw->paths.rapl_mmio, hw->cache.rapl_mmio_pl2);
        int eff1 = hw_rapl_effective_w(m1, mm1);
        int eff2 = hw_rapl_effective_w(m2, mm2);
        bool both = (eff1 >= 15 && eff2 >= 15 && eff2 >= eff1);
        if (both && ((hw->pl1 > 0 && eff1 < hw->pl1) ||
                     (hw->pl2 > 0 && eff2 < hw->pl2)))
            both = false; /* max_power_uw reports nominal TDP below live stock PL */
        int pmin = (both && eff2 < 25) ? 15 : 25;
        if (pl1_min) *pl1_min = 15;
        if (pl1_max) *pl1_max = both ? eff1 : 115;
        if (pl2_min) *pl2_min = pmin;
        if (pl2_max) *pl2_max = both ? eff2 : 150;
        if (pl3_min) *pl3_min = pmin;
        if (pl3_max) *pl3_max = both ? eff2 : 150;
        return both;
    }

    /* Try firmware-attributes limits first; generic fallback maxima cover
     * Dragon Range stock Performance limits (100/115/135 W on ASUS TUF A-series). */
    struct { const char *attr; int *min, *max; int dmin, dmax; } req[] = {
        { "ppt_pl1_spl",  pl1_min, pl1_max, 15, 120 },
        { "ppt_pl2_sppt", pl2_min, pl2_max, 35, 135 },
        { "ppt_pl3_fppt", pl3_min, pl3_max, 35, 150 },
    };
    int need = (hw && hw->pl_n == 2) ? 2 : 3;
    int fw_max_n = 0;
    for (size_t i = 0; i < sizeof(req) / sizeof(req[0]); i++) {
        char path[384], buf[32];
        int vmin = req[i].dmin;
        int vmax = req[i].dmax;
        snprintf(path, sizeof(path), "%s/%s/min_value", ARMOURY_ATTR, req[i].attr);
        if (ut_read_file(path, buf, sizeof(buf)) == 0 && atoi(buf) > 0)
            vmin = atoi(buf);
        snprintf(path, sizeof(path), "%s/%s/max_value", ARMOURY_ATTR, req[i].attr);
        if (ut_read_file(path, buf, sizeof(buf)) == 0 && atoi(buf) > 0) {
            vmax = atoi(buf);
            if ((int)i < need)
                fw_max_n++;
        }
        if (req[i].min) *req[i].min = vmin;
        if (req[i].max) *req[i].max = vmax;
    }
    return fw_max_n == need;
}

void ctrl_pl_order(int pl_n, int *pl1, int *pl2, int *pl3,
                   int smin, int smax, int pmin, int pmax, int fmin, int fmax)
{
    *pl1 = ut_clamp_i(*pl1, smin, smax);
    *pl2 = ut_clamp_i(*pl2, pmin, pmax);
    if (*pl2 < *pl1)
        *pl2 = *pl1;
    if (pl_n == 2)
        return;
    if (pl3) {
        *pl3 = ut_clamp_i(*pl3, fmin, fmax);
        if (*pl3 < *pl2)
            *pl3 = *pl2;
    }
}

int ctrl_set_pl(hw_state_t *hw, int pl1, int pl2, int pl3)
{
    int n = (hw->pl_n == 2) ? 2 : 3;
    int smin, smax, pmin, pmax, fmin, fmax;
    ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax);
    ctrl_pl_order(n, &pl1, &pl2, &pl3, smin, smax, pmin, pmax, fmin, fmax);

    bool prev_denied = ut_priv_denied();
    int rc = pl_write(hw, pl1, pl2, pl3);
    if (rc == 0) {
        int ls = -1, lp = -1, lf = -1;
        int vrc = 0;
        bool msr_locked = false;
        if (hw->pl_mode == HW_PL_ARMOURY)
            vrc = armoury_verify_pl(n, pl1, pl2, pl3, &ls, &lp, &lf);
        else if (hw->pl_mode == HW_PL_INTEL_RAPL)
            vrc = rapl_verify_pl(hw, pl1, pl2, &ls, &lp, &msr_locked);
        else if (hw->cpu_vendor != HW_CPU_INTEL &&
                 (hw->pl_mode == HW_PL_RYZEN_SMU || hw->pl_mode == HW_PL_RYZENADJ))
            vrc = smu_verify_ppt(pl1, pl2, pl3, &ls, &lp, &lf);
        if (vrc < 0) {
            if (hw_pl_vals_valid(n, ls, lp, lf)) {
                hw->pl1 = ls;
                hw->pl2 = lp;
                hw->pl3 = (n == 2) ? -1 : lf;
                hw->pl_limits_live = true;
            }
            if (hw->pl_mode == HW_PL_INTEL_RAPL && msr_locked) {
                ut_log("pl: %d/%d W verify FAILED (MSR PL locked by firmware; live %d/%d W)",
                       pl1, pl2, ls, lp);
            } else {
                const char *src = (hw->pl_mode == HW_PL_ARMOURY) ? "armoury"
                                : (hw->pl_mode == HW_PL_INTEL_RAPL) ? "intel-rapl"
                                : "SMU";
                if (n == 2)
                    ut_log("pl: %d/%d W verify FAILED (%s live %d/%d W)",
                           pl1, pl2, src, ls, lp);
                else
                    ut_log("pl: %d/%d/%d W verify FAILED (%s live %d/%d/%d W)",
                           pl1, pl2, pl3, src, ls, lp, lf);
            }
            return -1;
        }
        hw->pl1 = (vrc > 0 && ls > 0) ? ls : pl1;
        hw->pl2 = (vrc > 0 && lp > 0) ? lp : pl2;
        hw->pl3 = (n == 2) ? -1 : ((vrc > 0 && lf > 0) ? lf : pl3);
        if (vrc > 0)
            hw->pl_limits_live = true;
        hw->pl_off = false;
        hw->pl_set_valid = true;
        hw->pl_set_1 = hw->pl1;
        hw->pl_set_2 = hw->pl2;
        hw->pl_set_3 = hw->pl3;
        hw->pl_set_off = false;
        if (!prev_denied)
            ut_priv_denied_clear();
        pl_log_ok(hw, hw->pl1, hw->pl2, hw->pl3, vrc > 0);
    } else if (hw->pl_mode == HW_PL_INTEL_RAPL && !prev_denied && !ut_priv_denied()) {
        ut_log("pl: FAILED (intel-rapl rejected write — MSR locked by firmware?)");
    } else if (!ut_sudo_fallback_allowed()) {
        ut_log("pl: FAILED (disabled by write_pref=no sudo)");
    } else {
        ut_log("pl: FAILED (needs the tmpfiles/sudoers rule for the write path — see --doctor)");
    }
    return rc;
}

bool ctrl_cpu_temp_range(const hw_state_t *hw, int *min_c, int *max_c)
{
    if (!hw)
        return false;
    if (hw->cpu_vendor == HW_CPU_INTEL) {
        if (hw->tcc_iface == HW_TCC_NONE || !hw->paths.tcc_cur[0] ||
            hw->cpu_tjmax_c <= 50 || hw->tcc_max_offset <= 0)
            return false;
        int lo = hw->cpu_tjmax_c - hw->tcc_max_offset;
        if (lo < 50)
            lo = 50;
        if (min_c) *min_c = lo;
        if (max_c) *max_c = hw->cpu_tjmax_c;
        return true;
    }
    if (min_c) *min_c = CTRL_CPU_TEMP_MIN;
    if (max_c) *max_c = CTRL_CPU_TEMP_MAX;
    return true;
}

bool ctrl_has_ryzen_smu_tctl(const hw_state_t *hw)
{
    unsigned op_tctl = 0;
    if (!hw || hw->cpu_vendor != HW_CPU_AMD)
        return false;
    return ut_path_exists(RYZEN_SMU_MP1) &&
           ut_path_exists(RYZEN_SMU_ARGS) &&
           hw_ryzen_smu_mp1_ops(hw->smu_codename, hw->smu_mp1_ver,
                                NULL, NULL, NULL, &op_tctl) == 0;
}

static int tctl_write(hw_state_t *hw, int celsius)
{
    if (hw->cpu_vendor == HW_CPU_INTEL)
        return -1;
    unsigned op_tctl = 0;
    bool have_smu = ctrl_has_ryzen_smu_tctl(hw) &&
                    hw_ryzen_smu_mp1_ops(hw->smu_codename, hw->smu_mp1_ver,
                                         NULL, NULL, NULL, &op_tctl) == 0;
    if (have_smu && smu_mp1_send_direct(op_tctl, (unsigned)celsius) == 0)
        return 0;

    if (!ut_sudo_fallback_allowed()) {
        if (have_smu || ut_have_cmd("ryzenadj") || access(CTRON_PPT_WRAPPER, X_OK) == 0)
            ut_priv_denied_mark();
        return -1;
    }

    if (access(CTRON_PPT_WRAPPER, X_OK) == 0) {
        const char *av[6];
        char buf[16];
        ctrl_tctl_wrapper_argv(CTRON_PPT_WRAPPER, celsius, av, buf);
        if (ut_exec_argv(av, NULL, 0) == 0)
            return 0;
    }
    if (have_smu && smu_mp1_send_tee(op_tctl, (unsigned)celsius) == 0)
        return 0;
    if (tctl_try_ryzenadj(celsius) == 0)
        return 0;

    if (have_smu || ut_have_cmd("ryzenadj") || access(CTRON_PPT_WRAPPER, X_OK) == 0)
        ut_priv_denied_mark();
    return -1;
}

int ctrl_set_cpu_temp(hw_state_t *hw, int celsius)
{
    if (!hw)
        return -1;
    if (hw->cpu_vendor == HW_CPU_INTEL) {
        int lo = 0, hi = 0;
        if (!ctrl_cpu_temp_range(hw, &lo, &hi)) {
            ut_log("cpu temp limit: FAILED (Intel TCC Offset unavailable or firmware-locked)");
            return -1;
        }
        celsius = ut_clamp_i(celsius, lo, hi);
        int off = hw_tcc_target_to_offset(celsius, hw->cpu_tjmax_c, hw->tcc_max_offset);
        if (off < 0) {
            ut_log("cpu temp limit: FAILED (target %d °C outside TCC range %d–%d °C)",
                   celsius, lo, hi);
            return -1;
        }
        char val[16];
        snprintf(val, sizeof val, "%d", off);
        bool prev_denied = ut_priv_denied();
        if (ut_priv_write(hw->paths.tcc_cur, val) != 0) {
            if (!prev_denied && !ut_priv_denied())
                ut_log("cpu temp limit: FAILED (BIOS locked TCC offset)");
            else if (!ut_sudo_fallback_allowed())
                ut_log("cpu temp limit: FAILED (disabled by write_pref=no sudo)");
            else
                ut_log("cpu temp limit: FAILED (needs 99-ctron.rules TCC Offset rule — see --doctor)");
            return -1;
        }
        /* Rule 4 dual read-back: verify cur_state == offset AND coretemp
         * temp<pkg>_max (when exposed) matches TjMax - offset (±1 °C). */
        uint64_t got_u = 0;
        int got_off = (ut_read_u64(hw->paths.tcc_cur, &got_u) == 0 && got_u <= 63)
                          ? (int)got_u : -1;
        int got_lim = hw_tcc_offset_to_target(got_off, hw->cpu_tjmax_c);
        hw_read_cpu_temp(hw);
        bool cur_ok = (got_off == off);
        bool max_ok = (hw->cpu_temp_max_c <= 0 ||
                       abs(hw->cpu_temp_max_c - celsius) <= 1);
        if (!cur_ok || !max_ok) {
            if (!cur_ok) {
                if (got_lim > 0)
                    hw->cpu_temp_lim = got_lim;
                ut_log("cpu temp limit: %d °C verify FAILED (BIOS locked TCC offset: live offset %d → %d °C)",
                       celsius, got_off, got_lim);
            } else {
                if (hw->cpu_temp_max_c > 0)
                    hw->cpu_temp_lim = hw->cpu_temp_max_c;
                ut_log("cpu temp limit: %d °C verify FAILED (coretemp temp_max live %d °C — BIOS locked TCC offset?)",
                       celsius, hw->cpu_temp_max_c);
            }
            return -1;
        }
        hw->cpu_temp_lim = got_lim > 0 ? got_lim : celsius;
        hw->cpu_temp_set_valid = true;
        hw->cpu_temp_set_c = hw->cpu_temp_lim;
        ut_log("cpu temp limit: %d °C (TCC offset %d via %s; verified)",
               hw->cpu_temp_lim, off,
               hw->tcc_iface == HW_TCC_COOLING ? "cooling_device" : "tcc_offset");
        return 0;
    }

    celsius = ut_clamp_i(celsius, CTRL_CPU_TEMP_MIN, CTRL_CPU_TEMP_MAX);
    int rc = tctl_write(hw, celsius);
    if (rc == 0) {
        int lt = -1;
        int vrc = smu_verify_tctl(celsius, &lt);
        if (vrc < 0) {
            if (lt > 0) {
                hw->cpu_temp_lim = lt;
                hw->pl_limits_live = true;
            }
            ut_log("cpu temp limit: %d°C verify FAILED (SMU live %d°C)",
                   celsius, lt);
            return -1;
        }
        hw->cpu_temp_lim = (vrc > 0 && lt > 0) ? lt : celsius;
        if (vrc > 0)
            hw->pl_limits_live = true;
        hw->cpu_temp_set_valid = true;
        hw->cpu_temp_set_c = hw->cpu_temp_lim;
        if (vrc > 0)
            ut_log("cpu temp limit: %d°C via ryzen_smu (verified)",
                   hw->cpu_temp_lim);
        else
            ut_log("cpu temp limit: %d°C (re-apply after reboot/profile change)",
                   celsius);
    } else if (!ut_sudo_fallback_allowed()) {
        ut_log("cpu temp limit: FAILED (disabled by write_pref=no sudo)");
    } else if (!ctrl_has_ryzen_smu_tctl(hw) && !ut_have_cmd("ryzenadj")) {
        ut_log("cpu temp limit: FAILED (needs ryzen_smu kernel module or ryzenadj)");
    } else {
        ut_log("cpu temp limit: FAILED (needs the sudoers rule — see --doctor)");
    }
    return rc;
}

int ctrl_pl_off(hw_state_t *hw)
{
    int n = (hw->pl_n == 2) ? 2 : 3;
    int smin, smax, pmin, pmax, fmin, fmax;
    if (!ctrl_pl_limits(hw, &smin, &smax, &pmin, &pmax, &fmin, &fmax)) {
        ut_log("pl: cannot remove limits — %s exposes no safe maxima "
               "(set %s manually)",
               hw->pl_mode == HW_PL_INTEL_RAPL ? "intel-rapl" : "BIOS",
               n == 2 ? "PL1/PL2" : "PL1/PL2/PL3");
        return -1;
    }

    if (!hw->pl_off) {
        hw->pl_saved_1 = hw->pl1 > 0 ? hw->pl1 : (hw->pl_set_valid ? hw->pl_set_1 : 0);
        hw->pl_saved_2 = hw->pl2 > 0 ? hw->pl2 : (hw->pl_set_valid ? hw->pl_set_2 : 0);
        hw->pl_saved_3 = n == 2 ? 0 : (hw->pl3 > 0 ? hw->pl3 : (hw->pl_set_valid ? hw->pl_set_3 : 0));
    }

    int f = (n == 2) ? 0 : fmax;
    bool prev_denied = ut_priv_denied();
    int rc = pl_write(hw, smax, pmax, f);

    if (rc == 0) {
        int ls = -1, lp = -1, lf = -1;
        int vrc = 0;
        bool msr_locked = false;
        if (hw->pl_mode == HW_PL_ARMOURY)
            vrc = armoury_verify_pl(n, smax, pmax, f, &ls, &lp, &lf);
        else if (hw->pl_mode == HW_PL_INTEL_RAPL)
            vrc = rapl_verify_pl(hw, smax, pmax, &ls, &lp, &msr_locked);
        if (vrc < 0) {
            if (hw_pl_vals_valid(n, ls, lp, lf)) {
                hw->pl1 = ls;
                hw->pl2 = lp;
                hw->pl3 = (n == 2) ? -1 : lf;
                hw->pl_limits_live = true;
            }
            if (hw->pl_mode == HW_PL_INTEL_RAPL && msr_locked) {
                ut_log("pl: removing limits %d/%d W verify FAILED (MSR PL locked by firmware; live %d/%d W)",
                       smax, pmax, ls, lp);
            } else {
                const char *src = (hw->pl_mode == HW_PL_INTEL_RAPL) ? "intel-rapl" : "armoury";
                if (n == 2)
                    ut_log("pl: removing limits %d/%d W verify FAILED (%s live %d/%d W)",
                           smax, pmax, src, ls, lp);
                else
                    ut_log("pl: removing limits %d/%d/%d W verify FAILED (%s live %d/%d/%d W)",
                           smax, pmax, fmax, src, ls, lp, lf);
            }
            return -1;
        }
        hw->pl1 = (vrc > 0 && ls > 0) ? ls : smax;
        hw->pl2 = (vrc > 0 && lp > 0) ? lp : pmax;
        hw->pl3 = (n == 2) ? -1 : ((vrc > 0 && lf > 0) ? lf : fmax);
        if (vrc > 0)
            hw->pl_limits_live = true;
        hw->pl_off = true;
        hw->pl_set_valid = true;
        hw->pl_set_1 = hw->pl1;
        hw->pl_set_2 = hw->pl2;
        hw->pl_set_3 = hw->pl3;
        hw->pl_set_off = true;
        if (!prev_denied)
            ut_priv_denied_clear();
        if (n == 2)
            ut_log("pl: limits removed (%d/%d W maxima%s)",
                   hw->pl1, hw->pl2, vrc > 0 ? "; verified" : "");
        else
            ut_log("pl: limits removed (%d/%d/%d W maxima%s)",
                   hw->pl1, hw->pl2, hw->pl3, vrc > 0 ? "; verified" : "");
    } else if (hw->pl_mode == HW_PL_INTEL_RAPL && !prev_denied && !ut_priv_denied()) {
        ut_log("pl: removing limits FAILED (intel-rapl rejected write — MSR locked by firmware?)");
    } else if (!ut_sudo_fallback_allowed()) {
        ut_log("pl: removing limits FAILED (disabled by write_pref=no sudo)");
    } else {
        ut_log("pl: removing limits FAILED (needs the tmpfiles/sudoers rule)");
    }
    return rc;
}

int ctrl_pl_restore(hw_state_t *hw)
{
    int n = (hw->pl_n == 2) ? 2 : 3;
    if (hw->pl_saved_1 <= 0 && hw->pl_saved_2 <= 0 &&
        (n == 2 || hw->pl_saved_3 <= 0)) {
        hw->pl_off = false;
        hw->pl_set_off = false;
        hw->pl_set_valid = false;
        ut_log("pl: no previous values — pick a preset (Q45/B60/P80)");
        return 0;
    }
    int rc = ctrl_set_pl(hw,
                         hw->pl_saved_1 > 0 ? hw->pl_saved_1 : 45,
                         hw->pl_saved_2 > 0 ? hw->pl_saved_2 : 55,
                         n == 2 ? 0 : (hw->pl_saved_3 > 0 ? hw->pl_saved_3 : 55));
    if (rc == 0)
        hw->pl_off = false;
    return rc;
}

int ctrl_set_nv_boost(hw_state_t *hw, int watts)
{
    watts = ut_clamp_i(watts, 5, 25);
    int rc = nbwmi_write("nv_dynamic_boost", watts);
    if (rc == 0) {
        /* rule 4: read the node back. The WMI layer may report stale
         * values right after a write, and on laptops the platform can
         * own the effective limit — a mismatch is reported, not faked. */
        int back = ut_read_int(NB_WMI "/nv_dynamic_boost");
        if (back == watts) {
            hw->nv_boost = watts;
            ut_log("nv dynamic boost: %d W (verified)", watts);
        } else {
            hw->nv_boost = watts;
            ut_log("nv dynamic boost: %d W written (read-back %s — may be "
                   "stale or platform-owned)",
                   watts, back >= 0 ? "mismatch" : "unreadable");
        }
    } else {
        ut_log("nv dynamic boost: FAILED");
    }
    return rc;
}

int ctrl_set_nv_temp(hw_state_t *hw, int celsius)
{
    celsius = ut_clamp_i(celsius, 75, 87);
    int rc = nbwmi_write("nv_temp_target", celsius);
    if (rc == 0) {
        int back = ut_read_int(NB_WMI "/nv_temp_target");
        if (back == celsius) {
            hw->nv_temp = celsius;
            ut_log("nv temp target: %d°C (verified)", celsius);
        } else {
            hw->nv_temp = celsius;
            ut_log("nv temp target: %d°C written (read-back %s — may be "
                   "stale or platform-owned)",
                   celsius, back >= 0 ? "mismatch" : "unreadable");
        }
    } else {
        ut_log("nv temp target: FAILED");
    }
    return rc;
}

int ctrl_set_panel_od(hw_state_t *hw, bool on)
{
    int rc = nbwmi_write("panel_od", on ? 1 : 0);
    if (rc == 0) {
        hw->panel_od = on;
        ut_log("panel overdrive: %s", on ? "on" : "off");
    } else {
        ut_log("panel overdrive: FAILED");
    }
    return rc;
}

int ctrl_set_battery_limit(hw_state_t *hw, int pct)
{
    pct = ut_clamp_i(pct, 20, 100);
    int rc = -1;

    if (hw->has_asusctl && use_asusctl_first()) {
        char val[16];
        snprintf(val, sizeof(val), "%d", pct);
        const char *av[] = { "asusctl", "battery", "limit", val, NULL };
        rc = ut_exec_argv(av, NULL, 0);
    }
    if (rc != 0) {
        char pat[640];
        const char *gp = ut_sys_path(
            "/sys/class/power_supply/BAT*/charge_control_end_threshold",
            pat, sizeof pat);
        glob_t g;
        if (gp && glob(gp, 0, NULL, &g) == 0) {
            for (size_t i = 0; i < g.gl_pathc && rc != 0; i++) {
                char val[8];
                snprintf(val, sizeof(val), "%d", pct);
                rc = ut_priv_write(ut_sys_unroot(g.gl_pathv[i]), val);
            }
            globfree(&g);
        }
    }
    if (rc == 0) {
        hw->bat_limit = pct;
        ut_log("battery charge limit: %d%%", pct);
    } else {
        ut_log("battery charge limit: FAILED");
    }
    return rc;
}

int ctrl_battery_oneshot(void)
{
    if (ut_sys_root()) {
        ut_log("battery oneshot: disabled under mock sysfs root");
        return -1;
    }
    const char *av[] = { "asusctl", "battery", "oneshot", NULL };
    int rc = ut_exec_argv(av, NULL, 0);
    ut_log("battery oneshot: %s", rc == 0 ? "ok" : "failed (asusctl only)");
    return rc;
}

/* ---- GPU clock lock ----------------------------------------------------- */

int ctrl_gpu_clock_ok(int mhz, const char *samples)
{
    int v[8];
    int n = ut_parse_ints(samples, v, 8);

    if (n < 1)
        return 0; /* nothing readable: cannot verify */
    for (int i = 0; i < n; i++)
        if (v[i] > mhz + 2) /* +2: the driver snaps to its clock grid */
            return 0;
    return 1;
}

/* the driver reports success ("GPU clocks set to ...") but exposes no
 * lock flag to read back (applications clocks are deprecated on 615+,
 * the event-reason mask ignores the lock) — so rule 4 here means
 * sampling the current clock: every sample must sit at or below the
 * lock. Two load-race guards: a settle delay first (the current clock
 * can still report the pre-lock boost right after the write), then up
 * to three rounds — one stale high sample under load must not fail an
 * applied lock; a consistent overshoot must. */
static int gpu_clock_verify(int mhz, char *samples, size_t n)
{
    usleep(250000);
    for (int round = 0; round < 3; round++) {
        size_t off = 0;
        samples[0] = '\0';
        for (int i = 0; i < 3; i++) {
            char one[32] = {0};
            const char *q[] = { "nvidia-smi",
                                "--query-gpu=clocks.current.graphics",
                                "--format=csv,noheader,nounits", NULL };
            if (ut_exec_argv(q, one, sizeof(one)) == 0 && one[0]) {
                int w = snprintf(samples + off, n - off, "%s%s",
                                 off ? "," : "", one);
                if (w < 0 || (size_t)w >= n - off)
                    break;
                off += (size_t)w;
            }
            usleep(120000);
        }
        if (ctrl_gpu_clock_ok(mhz, samples))
            return 1;
        usleep(250000);
    }
    return 0;
}

/* sudo resets PATH, so the binary has to be an absolute path. It is
 * not /usr/sbin/nvidia-smi on NixOS or Debian. */
static int nvidia_smi_bin(char *out, size_t n)
{
    if (ut_find_in_path("nvidia-smi", out, n) != 0)
        return -1;
    if (out[0] != '/' || strchr(out, '\'') || strchr(out, ' '))
        return -1;
    return 0;
}

int ctrl_gpu_clock_lock(hw_state_t *hw, int mhz)
{
    char bin[256];
    if (!hw->has_nvidia_smi || nvidia_smi_bin(bin, sizeof(bin)) != 0) {
        ut_log("gpu clock: nvidia-smi is not on PATH");
        return -1;
    }
    int cap = hw->gpu_mhz_max > 0 ? hw->gpu_mhz_max : 4096;
    mhz = ut_clamp_i(mhz, 200, cap);

    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        ut_log("gpu clock: lock %d FAILED (disabled by write_pref=no sudo)",
               mhz);
        return -1;
    }

    char out[256] = {0};
    char pair[24];
    snprintf(pair, sizeof(pair), "%d,%d", mhz, mhz);
    const char *av[] = { "sudo", "-n", bin, "-lgc", pair, NULL };
    int rc = ut_exec_argv_both(av, out, sizeof(out));
    if (rc != 0 || !strstr(out, "GPU clocks set to")) {
        if (rc != 0 && (strstr(out, "sudo:") || strstr(out, "password")))
            ut_priv_denied_mark();
        ut_log("gpu clock: lock %d FAILED (sudo -n %s) %s",
               mhz, bin, out[0] ? out : "no output");
        return -1;
    }
    char samples[128];
    if (!gpu_clock_verify(mhz, samples, sizeof(samples))) {
        ut_log("gpu clock: lock %d VERIFY FAILED (samples: %s)", mhz, samples);
        return -1;
    }
    hw->gpu_clock_lock = mhz;
    hw->gpu_clock_from_mem = false;
    ut_log("gpu clock: locked %d MHz (verified: %s)", mhz, samples);
    return 0;
}

int ctrl_gpu_clock_reset(hw_state_t *hw)
{
    char bin[256];
    if (!hw->has_nvidia_smi || nvidia_smi_bin(bin, sizeof(bin)) != 0) {
        ut_log("gpu clock: nvidia-smi is not on PATH");
        return -1;
    }
    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        ut_log("gpu clock: reset FAILED (disabled by write_pref=no sudo)");
        return -1;
    }
    char out[256] = {0};
    const char *av[] = { "sudo", "-n", bin, "-rgc", NULL };
    int rc = ut_exec_argv_both(av, out, sizeof(out));
    if (rc != 0) {
        if (strstr(out, "sudo:") || strstr(out, "password"))
            ut_priv_denied_mark();
        ut_log("gpu clock: reset FAILED (sudo -n %s) %s",
               bin, out[0] ? out : "no output");
        return -1;
    }
    hw->gpu_clock_lock = 0;
    hw->gpu_clock_from_mem = false;
    /* no driver flag marks "unlocked": rc + output is all we get */
    ut_log("gpu clock: lock reset (rc=0, not further verifiable)");
    return 0;
}

/* ---- display ---------------------------------------------------------- */

int ctrl_set_hz(hw_state_t *hw, int hz)
{
    const display_ops_t *d = display_get();
    if (!d) {
        ut_log("display: no backend for this session");
        return -1;
    }
    int want = display_nearest_hz(hz);
    if (d->set_hz(want) == 0) {
        hw->hz_cur = want;
        ut_log("display: %d Hz (%s)", want, d->name);
        return 0;
    }
    ut_log("display: set %d Hz FAILED", want);
    return -1;
}

/* ---- keyboard / aura --------------------------------------------------- */

int ctrl_set_kbd(hw_state_t *hw, hw_kbd_t lvl)
{
    if (lvl < 0 || lvl >= HW_KBD_COUNT)
        return -1;
    if (db_up()) {
        if (db_set_brightness((int)lvl) == 0) {
            hw->kbd = lvl;
            ut_log("kbd backlight: %s via daeboard", hw_kbd_name(lvl));
            return 0;
        }
        ut_log("kbd backlight: daeboard refused");
        return -1;
    }
    int rc = -1;

    if (hw->has_asusctl && use_asusctl_first()) {
        const char *av[] = { "asusctl", "leds", "set", hw_kbd_name(lvl), NULL };
        rc = ut_exec_argv(av, NULL, 0);
    }
    if (rc != 0) {
        /* the leds node takes an integer level, not the name — a
         * name write fails EINVAL and the fallback never worked */
        char val[8];
        snprintf(val, sizeof(val), "%d", (int)lvl);
        rc = ut_priv_write("/sys/class/leds/asus::kbd_backlight/brightness", val);
    }
    if (rc == 0) {
        hw->kbd = lvl;
        ut_log("kbd backlight: %s", hw_kbd_name(lvl));
    } else {
        ut_log("kbd backlight: FAILED");
    }
    return rc;
}

int ctrl_aura_supported(const hw_state_t *hw, int effect_idx)
{
    /* Only "static" has a proven mode number (see hw.h), so only a
     * static-only keyboard can be judged; anything else is left to the
     * write + read-back */
    if (hw_aura_static_only(hw) && effect_idx != ctrl_aura_effect_idx("static"))
        return 0;
    return 1;
}

static bool aura_hex_ok(const char *hex)
{
    return hex && strlen(hex) == 6 &&
           strspn(hex, "0123456789abcdefABCDEF") == 6;
}

int ctrl_set_aura_ex(hw_state_t *hw, int effect_idx, const char *hex)
{
    if (effect_idx < 0 || effect_idx >= AURA_EFFECT_COUNT || !aura_hex_ok(hex))
        return -1;

    const char *effect = AURA_EFFECTS[effect_idx];
    bool is_static = (effect_idx == ctrl_aura_effect_idx("static"));

    if (!ctrl_aura_supported(hw, effect_idx)) {
        ut_log("aura: FAILED — this keyboard only has the static effect");
        return -1;
    }

    if (db_up()) {
        if (!is_static) {
            ut_log("aura: %s stays with daeboard macros, not asusctl", effect);
            return -1;
        }
        if (db_set_color(hex) == 0) {
            ut_log("aura: static #%s via daeboard (unverified)", hex);
            return 0;
        }
        ut_log("aura: daeboard color failed");
        return -1;
    }

    if (!hw->has_asusctl) {
        ut_log("aura: asusctl not available");
        return -1;
    }
    const char *av[12];
    int n = 0;
    av[n++] = "asusctl";
    av[n++] = "aura";
    av[n++] = "effect";

    if (!strcmp(effect, "static") || !strcmp(effect, "pulse") ||
        !strcmp(effect, "comet") || !strcmp(effect, "flash")) {
        av[n++] = effect;
        av[n++] = "-c";
        av[n++] = hex;
    } else if (!strcmp(effect, "highlight") || !strcmp(effect, "laser") ||
               !strcmp(effect, "ripple")) {
        av[n++] = effect;
        av[n++] = "-c";
        av[n++] = hex;
        av[n++] = "--speed";
        av[n++] = "med";
    } else if (!strcmp(effect, "breathe") || !strcmp(effect, "stars")) {
        av[n++] = effect;
        av[n++] = "--colour";
        av[n++] = hex;
        av[n++] = "--colour2";
        av[n++] = "000000";
        av[n++] = "--speed";
        av[n++] = "med";
    } else if (!strcmp(effect, "rainbow-cycle") || !strcmp(effect, "rain")) {
        av[n++] = effect;
        av[n++] = "--speed";
        av[n++] = "med";
    } else if (!strcmp(effect, "rainbow-wave")) {
        av[n++] = "rainbow-wave";
        av[n++] = "--direction";
        av[n++] = "right";
        av[n++] = "--speed";
        av[n++] = "med";
    } else {
        av[n++] = effect;
        av[n++] = "-c";
        av[n++] = hex;
    }
    av[n] = NULL;

    int rc = ut_exec_argv(av, NULL, 0);
    if (rc != 0) {
        ut_log("aura: %s #%s FAILED", effect, hex);
        return -1;
    }
    if (!hw->has_aura) {
        ut_log("aura: %s #%s sent (asusd unreadable — unverified)", effect, hex);
        return 0;
    }

    int want = (int)strtol(hex, NULL, 16);
    /* rainbow-cycle / rain / rainbow-wave take no colour argument at all
     * (see the argv above), so the read-back cannot expect ours */
    bool uses_colour = strcmp(effect, "rainbow-cycle") != 0 &&
                       strcmp(effect, "rain") != 0 &&
                       strcmp(effect, "rainbow-wave") != 0;
    int mode = -1, rgb = -1;
    bool read_ok = false, applied = false;
    for (int try = 0; try < 3 && !applied; try++) {
        if (try)
            usleep(60 * 1000);
        read_ok = hw_aura_read_live(&mode, &rgb) == 0;
        applied = read_ok && (is_static ? mode == HW_AURA_MODE_STATIC : mode > 0) &&
                   (!uses_colour || rgb == want);
    }
    if (read_ok) {
        hw->aura_mode = mode;
        hw->aura_rgb = rgb;
    }
    if (applied) {
        ut_log("aura: %s #%s verified", effect, hex);
        return 0;
    }
    if (read_ok) {
        char lab[24];
        ut_log("aura: %s #%s FAILED — LEDs did not change (live: %s #%06x)",
               effect, hex, hw_aura_mode_label(mode, lab, sizeof(lab)), rgb);
    } else {
        ut_log("aura: %s #%s FAILED — asusd did not answer the read-back",
               effect, hex);
    }
    return -1;
}

int ctrl_set_aura(hw_state_t *hw, int effect_idx, int color_idx)
{
    if (color_idx < 0 || color_idx >= AURA_COLOR_COUNT)
        color_idx = 0;
    return ctrl_set_aura_ex(hw, effect_idx, AURA_COLOR_HEX[color_idx]);
}

int ctrl_set_aura_hex(hw_state_t *hw, const char *hex)
{
    return ctrl_set_aura_ex(hw, ctrl_aura_effect_idx("static"), hex);
}


/* ---- fans ------------------------------------------------------------- */

static int fan_curve_base(hw_state_t *hw, char *out, size_t n)
{
    /* same path cache the read layer uses, so reads and writes can
     * never disagree after a renumber */
    return hw_path_fan_curve(hw, out, n);
}

/* asusctl 6.x prints "[ERROR asusctl] ..." or D-Bus error strings while
 * STILL exiting 0 — inspect combined stdout+stderr before claiming ok. */
static int asusctl_exec_ok(const char *const argv[])
{
    char out[384] = {0};
    int rc = ut_exec_argv_both(argv, out, sizeof(out));
    if (rc != 0)
        return -1;
    if (strstr(out, "ERROR") || strstr(out, "Error:") ||
        strstr(out, "DBus.Error") || strstr(out, "Failed to connect"))
        return -1;
    return 0;
}

/* "30c:40,45c:90,..." for asusctl fan-curve --data (always 8 points). */
static void fan_curve_data_str(const fan_curve_t *fc8, char *out, size_t n)
{
    size_t off = 0;
    out[0] = '\0';
    int cnt = (fc8 && fc8->n > 0 && fc8->n <= FAN_POINTS) ? fc8->n : 0;
    for (int i = 0; i < cnt; i++) {
        int w = snprintf(out + off, n - off, "%s%dc:%d",
                         i ? "," : "", fc8->temp_c[i], fc8->pwm[i]);
        if (w < 0 || (size_t)w >= n - off)
            break;
        off += (size_t)w;
    }
}

/* pwmN_enable read-back. Points are not enough: the driver keeps them
 * while the curve is off (enable 2). */
static int fan_enable_ok(const char *base, const char *pwm, bool on)
{
    char p[300];
    snprintf(p, sizeof(p), "%s/%s_enable", base, pwm);
    return ut_read_int(p) == fan_enable_raw(on);
}

/* Rule 4 — verify the writes by reading back from asus_custom_fan_curve
 * hwmon (world-readable even when sysfs writes go through asusctl/asusd).
 * When a fan's custom curve is disabled (`on == false`), `pwmN_enable == 2`
 * is the effective hardware state; when enabled (`on == true`), all 8
 * temperature+PWM points AND `pwmN_enable == 1` must match. */
static void fan_verify_hw8(const char *base,
                           const fan_curve_t *cpu8, bool cpu_on,
                           const fan_curve_t *gpu8, bool gpu_on,
                           int *cpu_ok, int *gpu_ok,
                           int *en_cpu, int *en_gpu)
{
    *en_cpu = fan_enable_ok(base, "pwm1", cpu_on);
    *en_gpu = fan_enable_ok(base, "pwm2", gpu_on);
    *cpu_ok = cpu_on ? 0 : (*en_cpu ? FAN_POINTS : 0);
    *gpu_ok = gpu_on ? 0 : (*en_gpu ? FAN_POINTS : 0);

    char p[300];
    for (int i = 0; i < FAN_POINTS; i++) {
        int t, w;
        if (cpu_on) {
            snprintf(p, sizeof(p), "%s/pwm1_auto_point%d_temp", base, i + 1);
            t = ut_read_int(p);
            snprintf(p, sizeof(p), "%s/pwm1_auto_point%d_pwm", base, i + 1);
            w = ut_read_int(p);
            if (t == cpu8->temp_c[i] && w == cpu8->pwm[i])
                (*cpu_ok)++;
        }
        if (gpu_on) {
            snprintf(p, sizeof(p), "%s/pwm2_auto_point%d_temp", base, i + 1);
            t = ut_read_int(p);
            snprintf(p, sizeof(p), "%s/pwm2_auto_point%d_pwm", base, i + 1);
            w = ut_read_int(p);
            if (t == gpu8->temp_c[i] && w == gpu8->pwm[i])
                (*gpu_ok)++;
        }
    }
}

static int fan_write_asusctl(const hw_state_t *hw,
                             const fan_curve_t *cpu8,
                             const fan_curve_t *gpu8)
{
    const char *prof = hw_profile_name(hw->profile);
    char data[256];
    int ok = 1;

    if (hw->fan_cpu_on) {
        fan_curve_data_str(cpu8, data, sizeof(data));
        const char *av1[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "cpu", "--data", data, NULL
        };
        if (asusctl_exec_ok(av1) != 0)
            ok = 0;
    }
    {
        const char *av2[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", hw->fan_cpu_on ? "true" : "false",
            "--fan", "cpu", NULL
        };
        if (asusctl_exec_ok(av2) != 0)
            ok = 0;
    }

    if (hw->fan_gpu_on) {
        fan_curve_data_str(gpu8, data, sizeof(data));
        const char *av3[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "gpu", "--data", data, NULL
        };
        if (asusctl_exec_ok(av3) != 0)
            ok = 0;
    }
    {
        const char *av4[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", hw->fan_gpu_on ? "true" : "false",
            "--fan", "gpu", NULL
        };
        if (asusctl_exec_ok(av4) != 0)
            ok = 0;
    }
    return ok;
}

static int fan_write_sysfs(hw_state_t *hw, const char *base,
                           const fan_curve_t *cpu8,
                           const fan_curve_t *gpu8)
{
    static bool sysfs_dead_logged;
    char path[300], val[16];

    /* Probe the first writable node immediately: if permission is denied
     * (no udev/sudoers rule for hwmon*), bail in < 80 ms instead of
     * spawning 34 doomed sudo tee invocations (~3.5 s freeze). */
    for (int i = 0; i < FAN_POINTS; i++) {
        if (hw->fan_cpu_on) {
            snprintf(path, sizeof(path), "%s/pwm1_auto_point%d_temp", base, i + 1);
            snprintf(val, sizeof(val), "%d", cpu8->temp_c[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
            snprintf(path, sizeof(path), "%s/pwm1_auto_point%d_pwm", base, i + 1);
            snprintf(val, sizeof(val), "%d", cpu8->pwm[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
        }
        if (hw->fan_gpu_on) {
            snprintf(path, sizeof(path), "%s/pwm2_auto_point%d_temp", base, i + 1);
            snprintf(val, sizeof(val), "%d", gpu8->temp_c[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
            snprintf(path, sizeof(path), "%s/pwm2_auto_point%d_pwm", base, i + 1);
            snprintf(val, sizeof(val), "%d", gpu8->pwm[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
        }
    }

    /* Points clear pwmN_enable in the driver; write enable flags last. */
    snprintf(path, sizeof(path), "%s/pwm1_enable", base);
    snprintf(val, sizeof(val), "%d", fan_enable_raw(hw->fan_cpu_on));
    if (ut_priv_write(path, val) != 0)
        goto denied;
    snprintf(path, sizeof(path), "%s/pwm2_enable", base);
    snprintf(val, sizeof(val), "%d", fan_enable_raw(hw->fan_gpu_on));
    if (ut_priv_write(path, val) != 0)
        goto denied;
    return 0;

denied:
    hw->fan_sysfs_dead = true;
    if (!sysfs_dead_logged) {
        sysfs_dead_logged = true;
        ut_log("fan sysfs path unwritable this session — asusctl path only");
    }
    return -1;
}

fan_write_verdict_t fan_write_verdict(int rc, int vok_cpu, int vok_gpu, int a_ok)
{
    if (rc == 0) {
        if (vok_cpu == FAN_POINTS && vok_gpu == FAN_POINTS)
            return FAN_W_VERIFIED;
        if (vok_cpu >= 0)
            return FAN_W_VERIFY_FAIL;
        /* no fan hwmon: the sysfs block never ran — the asusctl
         * outcome is the ONLY thing that happened */
        return a_ok == 1 ? FAN_W_ASUSCTL : FAN_W_FAILED;
    }
    if (a_ok == 1)
        return FAN_W_ASUSCTL;
    return FAN_W_FAILED;
}

int ctrl_fan_write(hw_state_t *hw)
{
    char base[256];
    int rc = -1;
    int enable_bad = 0;
    int vok_cpu = -1, vok_gpu = -1; /* -1: no hwmon, not verified */
    int a_ok = -1;                  /* -1: not attempted */
    bool sysfs_ok = false;

    /* Always target the real live platform_profile so asusctl --mod-profile
     * modifies the active profile rather than a stale cached one. */
    int live_prof = active_profile_read();
    if (live_prof >= 0)
        hw->profile = (hw_profile_t)live_prof;

    fan_curve_t cpu8, gpu8;
    fan_to_hw8(&hw->fan_cpu, &cpu8);
    fan_to_hw8(&hw->fan_gpu, &gpu8);

    bool have_hwmon = (fan_curve_base(hw, base, sizeof(base)) == 0);

    ut_progress("fan curves: writing to the EC");

    /* Rule 2 chain: asusctl first (passwordless D-Bus + daemon persistence),
     * then direct/sudo sysfs fallback when asusctl is absent, disabled by
     * preference, or fails. */
    if (hw->has_asusctl && use_asusctl_first())
        a_ok = fan_write_asusctl(hw, &cpu8, &gpu8);

    if (have_hwmon && !hw->fan_sysfs_dead && a_ok != 1) {
        if (fan_write_sysfs(hw, base, &cpu8, &gpu8) == 0)
            sysfs_ok = true;
    }

    if (hw->has_asusctl && a_ok < 0)
        a_ok = fan_write_asusctl(hw, &cpu8, &gpu8);

    /* Rule 4: whenever asus_custom_fan_curve hwmon exists, read back both
     * enable flags and all 8+8 curve points — whether written via sysfs
     * OR via asusctl/asusd. Retry briefly in case asusd is still flushing. */
    if (have_hwmon) {
        int en_cpu = 0, en_gpu = 0;
        bool wrote_any = (a_ok == 1 || sysfs_ok);
        int tries = wrote_any ? 3 : 1;
        for (int t = 0; t < tries; t++) {
            if (t > 0)
                usleep(50 * 1000);
            fan_verify_hw8(base, &cpu8, hw->fan_cpu_on,
                           &gpu8, hw->fan_gpu_on,
                           &vok_cpu, &vok_gpu, &en_cpu, &en_gpu);
            if (en_cpu && en_gpu &&
                vok_cpu == FAN_POINTS && vok_gpu == FAN_POINTS)
                break;
        }
        if (wrote_any) {
            if (!en_cpu || !en_gpu) {
                rc = -1;
                a_ok = 0; /* asusd claimed ok, but EC enable did not land */
                enable_bad = 1;
                ut_log("fan enable read-back: cpu %s, gpu %s",
                       en_cpu ? "ok" : "FAILED", en_gpu ? "ok" : "FAILED");
            } else {
                rc = 0;
                if (vok_cpu != FAN_POINTS || vok_gpu != FAN_POINTS)
                    a_ok = 0; /* force FAN_W_VERIFY_FAIL instead of unverified ok */
            }
        }
    }

    switch (fan_write_verdict(rc, vok_cpu, vok_gpu, a_ok)) {
    case FAN_W_VERIFIED:
        if (hw->fan_cpu_on)
            hw->fan_cpu = cpu8;
        if (hw->fan_gpu_on)
            hw->fan_gpu = gpu8;
        hw->fan_staged = false;
        rc = 0;
        ut_log("fan curves written (cpu %s, gpu %s) · verified %d/%d + %d/%d pts, enable ok",
               hw->fan_cpu_on ? "on" : "off", hw->fan_gpu_on ? "on" : "off",
               vok_cpu, FAN_POINTS, vok_gpu, FAN_POINTS);
        break;
    case FAN_W_VERIFY_FAIL:
        /* read-back mismatch: keep staging so retry 'w' is not clobbered */
        ut_log("fan curves written (cpu %s, gpu %s) · VERIFY FAILED: cpu %d/%d, gpu %d/%d pts",
               hw->fan_cpu_on ? "on" : "off", hw->fan_gpu_on ? "on" : "off",
               vok_cpu, FAN_POINTS, vok_gpu, FAN_POINTS);
        rc = -1;
        break;
    case FAN_W_ASUSCTL:
        if (hw->fan_cpu_on)
            hw->fan_cpu = cpu8;
        if (hw->fan_gpu_on)
            hw->fan_gpu = gpu8;
        hw->fan_staged = false;
        ut_log("fan curves applied via asusctl/asusd (no fan hwmon; unverified)");
        rc = 0;
        break;
    case FAN_W_FAILED:
    default:
        if (vok_cpu >= 0) {
            if (enable_bad) {
                /* enable read-back already logged its failure */
            } else if (a_ok == 0) {
                ut_log("fan curves: FAILED (asusctl errored and sysfs unwritable)");
            } else {
                ut_log("fan curves: sysfs write FAILED (needs root; no passwordless sudo)");
            }
        } else if (a_ok == 0) {
            ut_log("fan curves: FAILED (no fan hwmon AND asusctl errored)");
        } else {
            ut_log("fan curves: no write path (no fan hwmon, no asusctl) — curve kept staged");
        }
        rc = -1;
        break;
    }
    return rc;
}

int ctrl_fan_set_enabled(hw_state_t *hw, bool cpu_on, bool gpu_on)
{
    hw->fan_cpu_on = cpu_on;
    hw->fan_gpu_on = gpu_on;
    return ctrl_fan_write(hw);
}

int ctrl_fan_preset(hw_state_t *hw, int preset)
{
    int live_prof = active_profile_read();
    if (live_prof >= 0)
        hw->profile = (hw_profile_t)live_prof;

    fan_preset_t bp = (hw->profile == HW_QUIET)       ? FAN_PRESET_QUIET
                    : (hw->profile == HW_PERFORMANCE) ? FAN_PRESET_PERF
                                                      : FAN_PRESET_BALANCED;
    fan_curve_t ref_cpu, ref_gpu;
    fan_preset_builtin(bp, &ref_cpu, &ref_gpu);

    switch (preset) {
    case 1: /* silent */
        fan_preset_builtin(FAN_PRESET_QUIET, &ref_cpu, &ref_gpu);
        fan_scale(&hw->fan_cpu, &ref_cpu, 85, 100);
        fan_scale(&hw->fan_gpu, &ref_gpu, 85, 100);
        hw->fan_cpu_on = true;
        hw->fan_gpu_on = true;
        break;
    case 2: /* cool */
        fan_scale(&hw->fan_cpu, &ref_cpu, 125, 100);
        fan_scale(&hw->fan_gpu, &ref_gpu, 125, 100);
        hw->fan_cpu.pwm[FAN_POINTS - 1] = 255;
        hw->fan_gpu.pwm[FAN_POINTS - 1] = 255;
        hw->fan_cpu_on = true;
        hw->fan_gpu_on = true;
        break;
    case 3: /* full */
        hw->fan_cpu = ref_cpu;
        hw->fan_gpu = ref_gpu;
        for (int i = 4; i < FAN_POINTS; i++) {
            hw->fan_cpu.pwm[i] = 255;
            hw->fan_gpu.pwm[i] = 255;
        }
        hw->fan_cpu_on = true;
        hw->fan_gpu_on = true;
        break;
    default: /* stock: genuine factory automatic EC control (Custom OFF) */
        hw->fan_cpu = ref_cpu;
        hw->fan_gpu = ref_gpu;
        hw->fan_cpu_on = false;
        hw->fan_gpu_on = false;
        break;
    }
    return ctrl_fan_write(hw);
}
