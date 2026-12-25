#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "control_internal.h"
#include "util.h"
#include "settings.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* ---- small helpers ---------------------------------------------------- */

int ctrl_nbwmi_write(const char *attr, int v)
{
    char path[300], val[24];
    snprintf(path, sizeof(path), NB_WMI "/%s", attr);
    snprintf(val, sizeof(val), "%d", v);
    return ut_priv_write(path, val);
}

bool ctrl_use_asusctl_first(void)
{
    return g_prefs.write_pref == 0;
}

int ctrl_asusctl_out_ok(int rc, const char *out)
{
    if (rc != 0)
        return -1;
    if (out && out[0] &&
        (strstr(out, "ERROR") || strstr(out, "Error:") ||
         strstr(out, "DBus.Error") || strstr(out, "Failed to connect") ||
         strstr(out, "NotSupported") || strstr(out, "Not supported") ||
         strstr(out, "MethodError")))
        return -1;
    return 0;
}

void ctrl_asusctl_err_fmt(int rc, int timeout_s, const char *out,
                          char *why, size_t why_n)
{
    if (!why || why_n == 0)
        return;
    why[0] = '\0';
    int tmo = timeout_s > 0 ? timeout_s : 3;
    if (rc == 124 || rc == 137) {
        snprintf(why, why_n, "timed out (>%ds)", tmo);
        return;
    }
    if (out && out[0]) {
        const char *p = out;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            p++;
        /* Strip leading "[ERROR asusctl] " style prefix for concise log lines */
        if (*p == '[') {
            const char *rb = strchr(p, ']');
            if (rb && (size_t)(rb - p) < 28) {
                p = rb + 1;
                while (*p == ' ' || *p == '\t')
                    p++;
            }
        }
        size_t w = 0;
        bool sp = false;
        for (; *p && w + 1 < why_n; p++) {
            unsigned char c = (unsigned char)*p;
            if (c == '\r' || c == '\n') {
                if (w > 0)
                    break; /* keep first meaningful line */
                continue;
            }
            if (c < 0x20 || c == 0x7f)
                c = ' ';
            if (c == ' ' || c == '\t') {
                if (w > 0 && !sp) {
                    why[w++] = ' ';
                    sp = true;
                }
            } else {
                why[w++] = (char)c;
                sp = false;
            }
        }
        while (w > 0 && why[w - 1] == ' ')
            w--;
        why[w] = '\0';
        if (w > 0)
            return;
    }
    snprintf(why, why_n, "exit %d", rc);
}

/* asusctl 6.x prints "[ERROR asusctl] ..." or D-Bus error strings while
 * STILL exiting 0 — inspect combined stdout+stderr before claiming ok. */
int ctrl_asusctl_exec_ex(const char *const argv[], int timeout_s,
                         char *why, size_t why_n)
{
    if (why && why_n > 0)
        why[0] = '\0';
    char out[384] = {0};
    int rc = ut_exec_argv_both_timeout(argv, out, sizeof(out), timeout_s);
    if (ctrl_asusctl_out_ok(rc, out) == 0)
        return 0;
    ctrl_asusctl_err_fmt(rc, timeout_s, out, why, why_n);
    return -1;
}

int ctrl_asusctl_exec_ok(const char *const argv[])
{
    return ctrl_asusctl_exec_ex(argv, CTRL_ASUSCTL_TIMEOUT_S, NULL, 0);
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
        if (ut_ascii_icontains(stderr_msg, "busy"))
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
    for (int c = 0; c < n; c++) {
        if (!ut_sysfs_path_safe(pathv[c])) {
            if (err_out)
                *err_out = CPU_W_KERNEL_ERR;
            return -1;
        }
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
    int ncpus = nids < HW_CPU_MAX ? nids : HW_CPU_MAX;
    char (*pathv)[112] = malloc((size_t)ncpus * sizeof(*pathv));
    if (!pathv) {
        if (err_out)
            *err_out = CPU_W_KERNEL_ERR;
        return -1;
    }
    for (int c = 0; c < ncpus; c++)
        snprintf(pathv[c], sizeof pathv[c],
                 "/sys/devices/system/cpu/cpu%d/cpufreq/%s",
                 ids[c], leaf);
    int rc = sysfs_write_paths(pathv, ncpus, val, err_out);
    free(pathv);
    return rc;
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
    int k = 0;
    int lim = n < HW_CPU_MAX ? n : HW_CPU_MAX;
    char (*pathv)[112] = malloc((size_t)lim * sizeof(*pathv));
    if (!pathv)
        return -1;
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
    if (k == 0) {
        free(pathv);
        return 0;
    }
    int rc = sysfs_write_paths(pathv, k, "0", NULL);
    free(pathv);
    if (rc != 0)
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
    char a_why[96] = "";

    if (hw->has_asusctl && ctrl_use_asusctl_first()) {
        const char *av[] = { "asusctl", "profile", "set", name, NULL };
        rc = ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, a_why, sizeof(a_why));
    }
    if (rc != 0) {
        char choices[128] = {0};
        (void)hw_read_platform_profile_choices(choices, sizeof(choices));
        const char *acpi = hw_acpi_profile_token(p, choices);
        rc = ut_priv_write(hw_platform_profile_path(), acpi);
    }
    if (rc == 0) {
        hw->profile = p;
        /* Profile switches intentionally load the new profile's EC power/temp
         * table; clear prior session targets so no stale drift badge fires
         * unless the user re-applies custom limits afterwards. */
        hw->pl_set_valid = false;
        hw->cpu_temp_set_valid = false;
        ut_log("profile: %s", name);
    } else if (a_why[0]) {
        ut_log("profile: FAILED (asusctl: %.60s; sysfs unwritable)", a_why);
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
    int vals_arr[HW_CPU_MAX] = {0};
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
int ctrl_active_profile_read(void)
{
    int p = hw_read_platform_profile();
    return p >= 0 ? p : -2;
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
    int prev_active = ctrl_active_profile_read();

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
            char a_why[96] = "";
            const char *aav[] = {
                "asusctl", "profile", "set", opt,
                hw_profile_name((hw_profile_t)mode), NULL
            };
            if (ctrl_asusctl_exec_ex(aav, CTRL_ASUSCTL_TIMEOUT_S,
                                     a_why, sizeof(a_why)) != 0) {
                ut_log("asusd %s auto-profile: asusctl FAILED%s%.56s%s",
                       which, a_why[0] ? " (" : "", a_why, a_why[0] ? ")" : "");
                rc = -1;
            }
        }
    }

    /* asusctl's side-effect may have moved the active mode; prev_active
     * (read above, after any explicit profile write) is what the user
     * wants the mode to be — put it back if it moved */
    if (prev_active >= 0) {
        int now = ctrl_active_profile_read();
        if (now >= 0 && now != prev_active) {
            char a_why[96] = "";
            const char *rav[] = {
                "asusctl", "profile", "set",
                hw_profile_name((hw_profile_t)prev_active), NULL
            };
            if (ctrl_asusctl_exec_ex(rav, CTRL_ASUSCTL_TIMEOUT_S,
                                     a_why, sizeof(a_why)) == 0) {
                hw->profile = (hw_profile_t)prev_active;
                ut_log("asusd auto-profile: active mode restored to %s",
                       hw_profile_name((hw_profile_t)prev_active));
            } else {
                ut_log("asusd auto-profile: restore to %s FAILED%s%.52s%s",
                       hw_profile_name((hw_profile_t)prev_active),
                       a_why[0] ? " (" : "", a_why, a_why[0] ? ")" : "");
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

