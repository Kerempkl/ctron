#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "control_internal.h"
#include "util.h"
#include "settings.h"

#include <errno.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
#define RYZEN_SMU_RSMU "/sys/kernel/ryzen_smu_drv/rsmu_cmd"

#define SMU_RSP_OK   0x01
#define SMU_RSP_BUSY 0xFC

static int smu_read_rsp(bool is_rsmu)
{
    return is_rsmu ? hw_smu_rsmu_rsp() : hw_smu_mp1_rsp();
}

/* Direct binary write to ryzen_smu_drv/{smu_args,mp1_smu_cmd|rsmu_cmd}.
 * Retries up to 3x on SMU_Return_Busy (0xFC) with a 10 ms pause.
 * Sets *rsp_out to the SMU response code (-1 when unreadable or write error). */
static int smu_cmd_send_direct(const char *cmd_path, bool is_rsmu,
                               unsigned op, unsigned arg0, int *rsp_out)
{
    if (rsp_out) *rsp_out = -1;
    unsigned char args_buf[24], cmd_buf[4];
    ctrl_smu_mp1_pack(op, arg0, args_buf, cmd_buf);
    for (int attempt = 0; attempt < 3; attempt++) {
        if (ut_write_bin(RYZEN_SMU_ARGS, args_buf, sizeof args_buf) != 0)
            return -1;
        if (ut_write_bin(cmd_path, cmd_buf, sizeof cmd_buf) != 0)
            return -1;
        int rsp = smu_read_rsp(is_rsmu);
        if (rsp_out) *rsp_out = rsp;
        if (rsp < 0 || rsp == SMU_RSP_OK)
            return 0;
        if (rsp == SMU_RSP_BUSY && attempt < 2) {
            if (!ut_sys_root())
                usleep(10 * 1000);
            continue;
        }
        ut_log("ryzen_smu: %s op 0x%02x returned 0x%02x (%s)",
               is_rsmu ? "rsmu" : "mp1", op, rsp, hw_smu_rsp_name(rsp));
        return -1;
    }
    return -1;
}

static int smu_mp1_send_direct(unsigned op, unsigned arg0)
{
    return smu_cmd_send_direct(RYZEN_SMU_MP1, false, op, arg0, NULL);
}

static int smu_cmd_send_tee(hw_state_t *hw, const char *cmd_path, bool is_rsmu,
                            unsigned op, unsigned arg0, int *rsp_out)
{
    if (rsp_out) *rsp_out = -1;
    if (hw && hw->cache.smu_tee_dead)
        return -1;
    unsigned char args_buf[24], cmd_buf[4];
    ctrl_smu_mp1_pack(op, arg0, args_buf, cmd_buf);
    const char *av_args[] = {
        "timeout", "-k1", "3", "sudo", "-n", "tee", RYZEN_SMU_ARGS, NULL
    };
    const char *av_cmd[] = {
        "timeout", "-k1", "3", "sudo", "-n", "tee", cmd_path, NULL
    };
    for (int attempt = 0; attempt < 3; attempt++) {
        if (ut_write_bytes_via_argv(av_args, args_buf, sizeof args_buf) != 0) {
            if (hw)
                hw->cache.smu_tee_dead = true;
            return -1;
        }
        if (ut_write_bytes_via_argv(av_cmd, cmd_buf, sizeof cmd_buf) != 0) {
            if (hw)
                hw->cache.smu_tee_dead = true;
            return -1;
        }
        int rsp = smu_read_rsp(is_rsmu);
        if (rsp_out) *rsp_out = rsp;
        if (rsp < 0 || rsp == SMU_RSP_OK)
            return 0;
        if (rsp == SMU_RSP_BUSY && attempt < 2) {
            if (!ut_sys_root())
                usleep(10 * 1000);
            continue;
        }
        ut_log("ryzen_smu: %s op 0x%02x returned 0x%02x (%s)",
               is_rsmu ? "rsmu" : "mp1", op, rsp, hw_smu_rsp_name(rsp));
        return -1;
    }
    return -1;
}

static int smu_mp1_send_tee(hw_state_t *hw, unsigned op, unsigned arg0)
{
    return smu_cmd_send_tee(hw, RYZEN_SMU_MP1, false, op, arg0, NULL);
}

static bool ppt_wrapper_available(void)
{
    if (ut_trusted_root_exec(CTRON_PPT_WRAPPER))
        return true;
    struct stat st;
    if (lstat(CTRON_PPT_WRAPPER, &st) == 0)
        ut_log("ctron-ppt: ignoring untrusted %s (must be root-owned, non-group/world-writable)",
               CTRON_PPT_WRAPPER);
    return false;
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
        const char *attrs[3] = {
            "ppt_pl1_spl", "ppt_pl2_sppt", hw_armoury_pl3_attr()
        };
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
        unsigned op_spl, op_sppt, op_fppt, rsmu_spl = 0;
        if (hw_ryzen_smu_ops(hw, &op_spl, &op_sppt, &op_fppt,
                             NULL, &rsmu_spl) != 0)
            return -1;
        /* 1. Direct group-writable sysfs (0 forks); if monolithic MP1 0x14 is
         * rejected by firmware, fall back to RSMU 0x31 for STAPM (SPL). */
        int rsp = -1;
        int spl_ok = smu_cmd_send_direct(RYZEN_SMU_MP1, false,
                                         op_spl, (unsigned)(pl1 * 1000), &rsp);
        if (spl_ok != 0 && rsp > 0 && rsmu_spl != 0 &&
            ut_path_exists(RYZEN_SMU_RSMU))
            spl_ok = smu_cmd_send_direct(RYZEN_SMU_RSMU, true,
                                         rsmu_spl, (unsigned)(pl1 * 1000), NULL);
        if (spl_ok == 0 &&
            smu_mp1_send_direct(op_sppt, (unsigned)(pl2 * 1000)) == 0 &&
            smu_mp1_send_direct(op_fppt, (unsigned)(pl3 * 1000)) == 0)
            return 0;
        if (!ut_sudo_fallback_allowed()) {
            ut_priv_denied_mark();
            return -1;
        }
        /* 2. Root-owned ctron-ppt wrapper (SECURITY.md §4.3) */
        if (ppt_wrapper_available()) {
            const char *av[7];
            char bufs[3][16];
            ctrl_ppt_wrapper_argv(CTRON_PPT_WRAPPER, pl1, pl2, pl3,
                                  av, bufs);
            if (ut_exec_argv(av, NULL, 0) == 0)
                return 0;
        }
        /* 3. Binary-safe sudo -n tee to ryzen_smu_drv/{smu_args,mp1_smu_cmd} */
        rsp = -1;
        spl_ok = smu_cmd_send_tee(hw, RYZEN_SMU_MP1, false,
                                  op_spl, (unsigned)(pl1 * 1000), &rsp);
        if (spl_ok != 0 && rsp > 0 && rsmu_spl != 0 &&
            ut_path_exists(RYZEN_SMU_RSMU))
            spl_ok = smu_cmd_send_tee(hw, RYZEN_SMU_RSMU, true,
                                      rsmu_spl, (unsigned)(pl1 * 1000), NULL);
        if (spl_ok == 0 &&
            smu_mp1_send_tee(hw, op_sppt, (unsigned)(pl2 * 1000)) == 0 &&
            smu_mp1_send_tee(hw, op_fppt, (unsigned)(pl3 * 1000)) == 0)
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
        if (ppt_wrapper_available()) {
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
        if (ctrl_nbwmi_write("ppt_pl1_spl", pl1) != 0)  rc = -1;
        if (ctrl_nbwmi_write("ppt_pl2_sppt", pl2) != 0) rc = -1;
        if (n >= 3 && ctrl_nbwmi_write("ppt_fppt", pl3) != 0) rc = -1;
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
    int l3 = (n >= 3) ? armoury_read_w(hw_armoury_pl3_attr()) : -1;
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

    /* Try firmware-attributes limits first (PL3 may be named ppt_pl3_fppt or
     * ppt_fppt depending on kernel version); generic fallback maxima cover
     * Dragon Range stock Performance limits (100/115/135 W on ASUS TUF A-series). */
    const char *pl3_attr = hw_armoury_pl3_attr();
    {
        char p3[384], b3[32];
        snprintf(p3, sizeof p3, "%s/%s/max_value", ARMOURY_ATTR, pl3_attr);
        if (ut_read_file(p3, b3, sizeof b3) != 0) {
            snprintf(p3, sizeof p3, "%s/ppt_fppt/max_value", ARMOURY_ATTR);
            if (ut_read_file(p3, b3, sizeof b3) == 0)
                pl3_attr = "ppt_fppt";
        }
    }
    struct { const char *attr; int *min, *max; int dmin, dmax; } req[] = {
        { "ppt_pl1_spl",  pl1_min, pl1_max, 15, 120 },
        { "ppt_pl2_sppt", pl2_min, pl2_max, 35, 135 },
        { pl3_attr,       pl3_min, pl3_max, 35, 150 },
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

void ctrl_pl_order_from(int pl_n, int anchor, int *pl1, int *pl2, int *pl3,
                        int smin, int smax, int pmin, int pmax,
                        int fmin, int fmax)
{
    bool has3 = (pl_n != 2 && pl3 != NULL);
    int v1 = ut_clamp_i(*pl1, smin, smax);
    int v2 = ut_clamp_i(*pl2, pmin, pmax);
    int v3 = has3 ? ut_clamp_i(*pl3, fmin, fmax) : 0;

    if (anchor == 2 && has3) {
        if (v2 > v3)
            v2 = ut_clamp_i(v3, pmin, pmax);
        if (v1 > v2)
            v1 = ut_clamp_i(v2, smin, smax);
    } else if (anchor == 1) {
        if (v1 > v2)
            v1 = ut_clamp_i(v2, smin, smax);
        if (has3 && v3 < v2)
            v3 = ut_clamp_i(v2, fmin, fmax);
    }

    /* Forward pass guarantees hardware minima and pl1 <= pl2 [<= pl3] */
    if (v2 < v1)
        v2 = ut_clamp_i(v1, pmin, pmax);
    if (v1 > v2)
        v1 = ut_clamp_i(v2, smin, smax);
    if (has3) {
        if (v3 < v2)
            v3 = ut_clamp_i(v2, fmin, fmax);
        if (v2 > v3)
            v2 = ut_clamp_i(v3, pmin, pmax);
        if (v1 > v2)
            v1 = ut_clamp_i(v2, smin, smax);
        *pl3 = v3;
    }
    *pl1 = v1;
    *pl2 = v2;
}

void ctrl_pl_order(int pl_n, int *pl1, int *pl2, int *pl3,
                   int smin, int smax, int pmin, int pmax, int fmin, int fmax)
{
    ctrl_pl_order_from(pl_n, 0, pl1, pl2, pl3, smin, smax, pmin, pmax, fmin, fmax);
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
           hw_ryzen_smu_ops(hw, NULL, NULL, NULL, &op_tctl, NULL) == 0;
}

static int tctl_write(hw_state_t *hw, int celsius)
{
    if (hw->cpu_vendor == HW_CPU_INTEL)
        return -1;
    unsigned op_tctl = 0;
    bool have_smu = ctrl_has_ryzen_smu_tctl(hw) &&
                    hw_ryzen_smu_ops(hw, NULL, NULL, NULL, &op_tctl, NULL) == 0;
    if (have_smu && smu_mp1_send_direct(op_tctl, (unsigned)celsius) == 0)
        return 0;

    bool have_wrapper = ut_trusted_root_exec(CTRON_PPT_WRAPPER);
    if (!ut_sudo_fallback_allowed()) {
        if (have_smu || ut_have_cmd("ryzenadj") || have_wrapper)
            ut_priv_denied_mark();
        return -1;
    }

    if (ppt_wrapper_available()) {
        const char *av[6];
        char buf[16];
        ctrl_tctl_wrapper_argv(CTRON_PPT_WRAPPER, celsius, av, buf);
        if (ut_exec_argv(av, NULL, 0) == 0)
            return 0;
    }
    if (have_smu && smu_mp1_send_tee(hw, op_tctl, (unsigned)celsius) == 0)
        return 0;
    if (tctl_try_ryzenadj(celsius) == 0)
        return 0;

    if (have_smu || ut_have_cmd("ryzenadj") || have_wrapper)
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

static void armoury_attr_bounds(const char *attr, int dmin, int dmax,
                                int *lo_out, int *hi_out)
{
    char path[384], buf[32];
    int lo = dmin, hi = dmax, v = 0;
    snprintf(path, sizeof path, "%s/%s/min_value", ARMOURY_ATTR, attr);
    if (ut_read_file(path, buf, sizeof buf) == 0 &&
        ut_parse_int_exact(buf, &v) == 0 && v >= 0)
        lo = v;
    snprintf(path, sizeof path, "%s/%s/max_value", ARMOURY_ATTR, attr);
    if (ut_read_file(path, buf, sizeof buf) == 0 &&
        ut_parse_int_exact(buf, &v) == 0 && v > lo)
        hi = v;
    if (hi < lo) {
        lo = dmin;
        hi = dmax;
    }
    if (lo_out) *lo_out = lo;
    if (hi_out) *hi_out = hi;
}

static int armoury_write_int(const char *attr, int val)
{
    char path[384], vbuf[16];
    snprintf(path, sizeof path, "%s/%s/current_value", ARMOURY_ATTR, attr);
    snprintf(vbuf, sizeof vbuf, "%d", val);
    return ut_priv_write(path, vbuf);
}

int ctrl_set_nv_boost(hw_state_t *hw, int watts)
{
    int cur = -1;
    bool use_armoury = (hw_armoury_read_int("nv_dynamic_boost", &cur) == 0);
    int lo = 5, hi = 25;
    if (use_armoury)
        armoury_attr_bounds("nv_dynamic_boost", 5, 25, &lo, &hi);
    watts = ut_clamp_i(watts, lo, hi);

    int rc = use_armoury ? armoury_write_int("nv_dynamic_boost", watts)
                         : ctrl_nbwmi_write("nv_dynamic_boost", watts);
    if (rc == 0) {
        /* rule 4: read the node back. The WMI layer may report stale
         * values right after a write, and on laptops the platform can
         * own the effective limit — a mismatch is reported, not faked. */
        int back = -1;
        if (use_armoury)
            (void)hw_armoury_read_int("nv_dynamic_boost", &back);
        else
            back = ut_read_int(NB_WMI "/nv_dynamic_boost");
        hw->nv_boost = watts;
        if (back == watts) {
            ut_log("nv dynamic boost: %d W%s (verified)",
                   watts, use_armoury ? " via armoury" : "");
        } else {
            ut_log("nv dynamic boost: %d W written%s (read-back %s — may be "
                   "stale or platform-owned)",
                   watts, use_armoury ? " via armoury" : "",
                   back >= 0 ? "mismatch" : "unreadable");
        }
    } else {
        ut_log("nv dynamic boost: FAILED");
    }
    return rc;
}

int ctrl_set_nv_temp(hw_state_t *hw, int celsius)
{
    int cur = -1;
    bool use_armoury = (hw_armoury_read_int("nv_temp_target", &cur) == 0);
    int lo = 75, hi = 87;
    if (use_armoury)
        armoury_attr_bounds("nv_temp_target", 75, 87, &lo, &hi);
    celsius = ut_clamp_i(celsius, lo, hi);

    int rc = use_armoury ? armoury_write_int("nv_temp_target", celsius)
                         : ctrl_nbwmi_write("nv_temp_target", celsius);
    if (rc == 0) {
        int back = -1;
        if (use_armoury)
            (void)hw_armoury_read_int("nv_temp_target", &back);
        else
            back = ut_read_int(NB_WMI "/nv_temp_target");
        hw->nv_temp = celsius;
        if (back == celsius) {
            ut_log("nv temp target: %d°C%s (verified)",
                   celsius, use_armoury ? " via armoury" : "");
        } else {
            ut_log("nv temp target: %d°C written%s (read-back %s — may be "
                   "stale or platform-owned)",
                   celsius, use_armoury ? " via armoury" : "",
                   back >= 0 ? "mismatch" : "unreadable");
        }
    } else {
        ut_log("nv temp target: FAILED");
    }
    return rc;
}

int ctrl_set_panel_od(hw_state_t *hw, bool on)
{
    const char *attr = hw_armoury_panel_od_attr();
    int want = on ? 1 : 0;
    int rc = attr ? armoury_write_int(attr, want)
                  : ctrl_nbwmi_write("panel_od", want);
    if (rc == 0) {
        int back = -1;
        if (attr)
            (void)hw_armoury_read_int(attr, &back);
        else
            back = ut_read_int(NB_WMI "/panel_od");
        hw->panel_od = on;
        if (back == want) {
            ut_log("panel overdrive: %s%s (verified)",
                   on ? "on" : "off", attr ? " via armoury" : "");
        } else {
            ut_log("panel overdrive: %s%s (read-back %s)",
                   on ? "on" : "off", attr ? " via armoury" : "",
                   back >= 0 ? "mismatch" : "unreadable");
        }
    } else {
        ut_log("panel overdrive: FAILED");
    }
    return rc;
}

int ctrl_set_battery_limit(hw_state_t *hw, int pct)
{
    pct = ut_clamp_i(pct, 20, 100);
    int rc = -1;
    char a_why[96] = "";

    if (hw->has_asusctl && ctrl_use_asusctl_first()) {
        char val[16];
        snprintf(val, sizeof(val), "%d", pct);
        const char *av[] = { "asusctl", "battery", "limit", val, NULL };
        rc = ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, a_why, sizeof(a_why));
    }
    if (rc != 0) {
        char val[8];
        snprintf(val, sizeof(val), "%d", pct);
        if (hw->paths.battery[0]) {
            char bp[340];
            if (ut_path_join(bp, sizeof(bp), hw->paths.battery,
                             "charge_control_end_threshold") == 0 &&
                ut_path_exists(bp))
                rc = ut_priv_write(bp, val);
        }
        if (rc != 0) {
            char pat[640];
            const char *gp = ut_sys_path(
                "/sys/class/power_supply/BAT*/charge_control_end_threshold",
                pat, sizeof pat);
            glob_t g;
            if (gp && glob(gp, 0, NULL, &g) == 0) {
                for (size_t i = 0; i < g.gl_pathc && rc != 0; i++)
                    rc = ut_priv_write(ut_sys_unroot(g.gl_pathv[i]), val);
                globfree(&g);
            }
        }
    }
    if (rc == 0) {
        hw->bat_limit = pct;
        ut_log("battery charge limit: %d%%", pct);
    } else if (a_why[0]) {
        ut_log("battery charge limit: FAILED (asusctl: %.56s; sysfs unwritable)", a_why);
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
    char a_why[96] = "";
    const char *av[] = { "asusctl", "battery", "oneshot", NULL };
    int rc = ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, a_why, sizeof(a_why));
    if (rc == 0)
        ut_log("battery oneshot: ok");
    else
        ut_log("battery oneshot: failed (%.64s)", a_why[0] ? a_why : "asusctl only");
    return rc;
}

