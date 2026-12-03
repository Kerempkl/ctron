#ifndef CTRON_CONTROL_H
#define CTRON_CONTROL_H

#include <stdbool.h>

#include "hw.h"

/* Write layer. Every function applies a user-requested change through the
 * privilege chain (asusctl -> direct sysfs -> sudo -n) and updates the
 * in-memory state on success. Nothing here is called from poll loops. */

/* ---- platform -------------------------------------------------------- */

int ctrl_set_profile(hw_state_t *hw, hw_profile_t p);
/* asusd power-source takeover: -2 leave alone, -1 off, 0..2 enforce
 * that profile on that power source; verified by read-back */
int ctrl_set_asusd_auto(hw_state_t *hw, int ac, int bat);
int ctrl_set_epp(hw_state_t *hw, hw_epp_t e);
int ctrl_set_cpu_max_mhz(hw_state_t *hw, int mhz);
/* per-core scaling_max_freq; read-back verified, -1 on bad cpu id */
int ctrl_set_cpu_max_mhz_core(hw_state_t *hw, int cpu, int mhz);
/* batched scaling_max_freq write + read-back verification over `ids[0..nids)` */
int ctrl_set_cpu_max_mhz_list(hw_state_t *hw, const int *ids, int nids, int mhz);
/* consolidated per-CPU ceiling map (`ids[i] -> mhz_vals[i]`) with profile-switch
 * window wait, batched per-MHz writes, and consecutive read-back verification */
int ctrl_apply_cpu_ceilings(hw_state_t *hw, const int *ids,
                            const int *mhz_vals, int n, bool profile_switched);
int ctrl_set_cpu_boost(hw_state_t *hw, bool on);

/* Pure classification & policy helpers for cpufreq/EPP/thermal QoS writes
 * (unit-tested in tests/test_core.c): */
typedef enum {
    CPU_W_OK = 0,
    CPU_W_NO_SUDO,      /* blocked by write_pref=no sudo */
    CPU_W_PRIV_DENIED,  /* EACCES/EPERM and sudo -n refused */
    CPU_W_KERNEL_BUSY,  /* kernel returned EBUSY (governor/policy lock) */
    CPU_W_KERNEL_ERR,   /* kernel rejected value (EINVAL/EIO/ENOENT) */
} cpu_write_err_t;

cpu_write_err_t ctrl_classify_tee_err(int direct_errno, int sudo_allowed,
                                      int rc, const char *stderr_msg);
bool ctrl_epp_needs_powersave_gov(const char *driver, const char *governor,
                                  hw_epp_t target);
bool ctrl_thermal_qos_latched(int req_khz, int info_khz,
                              int scaling_max_khz, int cooling_cur_state);

/* ---- power ------------------------------------------------------------ */

/* Where the PPT range came from, best first. */
typedef enum {
    PPT_LIM_GENERIC = 0,  /* nothing known: wide clamp ceilings only */
    PPT_LIM_BOARD,        /* kernel asus-armoury row for this DMI board */
    PPT_LIM_FIRMWARE      /* asus-armoury min_value/max_value attributes */
} ppt_lim_src_t;

/* Watts. Values are clamped to the resolved limits; invariant
 * fppt >= sppt >= spl is enforced. The range is the firmware's
 * (asus-armoury max_value attributes) when all three exist, else the
 * kernel's row for this board, else generic clamp ceilings. */
ppt_lim_src_t ctrl_ppt_limits_src(const hw_state_t *hw,
                                  int *spl_min, int *spl_max,
                                  int *sppt_min, int *sppt_max,
                                  int *fppt_min, int *fppt_max);
/* Same, as a yes/no: true when the maxima are known for this machine
 * (firmware or board row — safe for ctrl_ppt_off); false means the
 * generic ceilings were used. */
bool ctrl_ppt_limits(const hw_state_t *hw,
                     int *spl_min, int *spl_max,
                     int *sppt_min, int *sppt_max,
                     int *fppt_min, int *fppt_max);
/* Pure board-row lookup (unit-tested). lim = spl min,max · sppt min,max ·
 * fppt min,max; false and lim untouched when the board has no row. */
bool ctrl_ppt_board_limits(const char *board, bool on_ac, int lim[6]);
/* Clamp each value into its window, then enforce fppt >= sppt >= spl —
 * exactly what the write path will do. Shared with the POWER staging
 * so what is staged is what gets written. */
void ctrl_ppt_order(int *spl, int *sppt, int *fppt,
                    int smin, int smax, int pmin, int pmax,
                    int fmin, int fmax);
int ctrl_set_ppt(hw_state_t *hw, int spl, int sppt, int fppt);
/* Remove the watt limits (write the platform maxima, remembering the
 * current values) and put them back afterwards. */
int ctrl_ppt_off(hw_state_t *hw);
int ctrl_ppt_restore(hw_state_t *hw);
/* Pure: the ryzenadj invocation for a watt triple (W in, mW out) as an
 * argv vector — no shell string anywhere. SECURITY INVARIANT: fixed
 * flag order, integers only — SPL→STAPM (-a), SPPT→SLOW (-c),
 * FPPT→FAST (-b); ctron never passes any other ryzenadj flag. The
 * three integer words live in bufs; av comes back NULL-terminated.
 * Unit-tested. */
void ctrl_ppt_ryzen_argv(const char *path, int spl, int sppt, int fppt,
                         const char *av[10], char bufs[3][16]);
/* The stricter sudoers path (SECURITY.md §4.3): a root-owned wrapper
 * that only ever takes three mW integers. Probed FIRST when present
 * and executable, so an installed wrapper hides ryzenadj from ctron
 * entirely. Same argv contract. Unit-tested. */
#ifndef CTRON_PPT_WRAPPER   /* packaging override: make PPT_WRAPPER=<path> */
#define CTRON_PPT_WRAPPER "/usr/local/bin/ctron-ppt"
#endif
void ctrl_ppt_wrapper_argv(const char *path, int spl, int sppt, int fppt,
                           const char *av[7], char bufs[3][16]);

/* Build the 24-byte smu_args (arg0 = LE uint32, arg1..5 = 0) and 4-byte
 * mp1_smu_cmd payload expected by /sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}.
 * Pure, unit-tested. */
void ctrl_smu_mp1_pack(unsigned op, unsigned arg0,
                       unsigned char args_out[24],
                       unsigned char cmd_out[4]);

/* CPU temperature ceiling (SMU THM_LIMIT_CORE / Tctl, clamped to 60..95 °C;
 * stock AMD Zen 3+/4 ceiling is 95 °C). Pure argv helpers are unit-tested. */
#define CTRL_CPU_TEMP_MIN 60
#define CTRL_CPU_TEMP_MAX 95
int ctrl_set_cpu_temp(hw_state_t *hw, int celsius);
void ctrl_tctl_ryzen_argv(const char *path, int celsius,
                          const char *av[6], char buf[16]);
void ctrl_tctl_wrapper_argv(const char *path, int celsius,
                            const char *av[6], char buf[16]);
int ctrl_set_nv_boost(hw_state_t *hw, int watts);
int ctrl_set_nv_temp(hw_state_t *hw, int celsius);
int ctrl_set_panel_od(hw_state_t *hw, bool on);
int ctrl_set_battery_limit(hw_state_t *hw, int pct);
int ctrl_battery_oneshot(void);

/* GPU core-clock lock (nvidia-smi -lgc): an indirect watt lever —
 * laptop power limits are locked, so capping the core clock caps the
 * draw. Lock verified by current-clock sampling (the driver exposes
 * no lock flag); reset is rc-verified only. */
int ctrl_gpu_clock_lock(hw_state_t *hw, int mhz);
int ctrl_gpu_clock_reset(hw_state_t *hw);
/* Pure: 1 when every sample (csv) stays at or below the lock (+2 MHz
 * grid-rounding slack). Unit-tested. */
int ctrl_gpu_clock_ok(int mhz, const char *samples);

/* ---- display ---------------------------------------------------------- */

int ctrl_set_hz(hw_state_t *hw, int hz);   /* nearest supported mode */

/* ---- keyboard / aura --------------------------------------------------- */

int ctrl_set_kbd(hw_state_t *hw, hw_kbd_t lvl);
/* Apply `effect_idx` (AURA_EFFECTS) with a 6-digit RGB hex and verify it
 * by reading the LEDs back through asusd — asusctl exits 0 even when the
 * daemon rejects an effect as unsupported, so its status alone proves
 * nothing. -1 on failure or when the keyboard did not change. */
int ctrl_set_aura_ex(hw_state_t *hw, int effect_idx, const char *hex);
int ctrl_set_aura(hw_state_t *hw, int effect_idx, int color_idx);
int ctrl_set_aura_hex(hw_state_t *hw, const char *hex);
/* 0 when the keyboard is KNOWN not to offer `effect_idx` (asusd publishes
 * the effect list), 1 when it does or ctron cannot tell. Pure. */
int ctrl_aura_supported(const hw_state_t *hw, int effect_idx);

extern const char *const AURA_EFFECTS[];
extern const int AURA_EFFECT_COUNT;
extern const char *const AURA_COLOR_NAMES[];
extern const char *const AURA_COLOR_HEX[];
extern const int AURA_COLOR_COUNT;
int ctrl_aura_effect_idx(const char *name);

/* ---- fans --------------------------------------------------------------- */

/* Pure outcome classification for ctrl_fan_write, unit-tested:
 *   rc     sysfs-side result (-1 = write or enable read-back failed)
 *   vok_*  verified point counts, -1 = no fan hwmon
 *   a_ok   asusctl outcome: -1 not attempted, 1 ok, 0 errored */
typedef enum {
    FAN_W_VERIFIED,    /* written + verified: clear staging, success */
    FAN_W_VERIFY_FAIL, /* written, read-back mismatch: keep staging */
    FAN_W_ASUSCTL,     /* applied via asusd only (no read-back) */
    FAN_W_FAILED,      /* nothing landed anywhere: keep staging, fail */
} fan_write_verdict_t;

fan_write_verdict_t fan_write_verdict(int rc, int vok_cpu, int vok_gpu, int a_ok);

/* Write in-memory curves to the EC (sysfs) and to asusctl (persistence). */
int ctrl_fan_write(hw_state_t *hw);
int ctrl_fan_set_enabled(hw_state_t *hw, bool cpu_on, bool gpu_on);
/* preset: 0 stock, 1 silent, 2 cool, 3 full (writes immediately) */
int ctrl_fan_preset(hw_state_t *hw, int preset);

#endif /* CTRON_CONTROL_H */
