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
/* Pure: asusctl 6.x prints "[ERROR ...]" / D-Bus error strings while still
 * exiting 0; returns 0 only when rc == 0 and output carries no error markers. */
int ctrl_asusctl_out_ok(int rc, const char *out);
/* Pure: format a concise single-line failure reason for an asusctl call
 * (distinguishes timeout rc=124/137 from D-Bus/CLI errors). Unit-tested. */
void ctrl_asusctl_err_fmt(int rc, int timeout_s, const char *out,
                          char *why, size_t why_n);

/* ---- power ------------------------------------------------------------ */

/* Watts. Values are clamped to the resolved limits; invariant
 * pl3 >= pl2 >= pl1 (or pl2 >= pl1 when hw->pl_n == 2) is enforced.
 * Returns true ONLY when BIOS (asus-armoury) explicitly exposed all
 * active max_value attributes (safe for ctrl_pl_off); false means
 * generic clamp ceilings were used. */
bool ctrl_pl_limits(const hw_state_t *hw,
                    int *pl1_min, int *pl1_max,
                    int *pl2_min, int *pl2_max,
                    int *pl3_min, int *pl3_max);
/* Clamp each value into its window, then enforce pl1 <= pl2 [<= pl3] —
 * exactly what the write path will do. Shared with the POWER staging
 * so what is staged is what gets written.
 * ctrl_pl_order_from() anchors the edited rail (anchor: 0=PL1, 1=PL2, 2=PL3),
 * pushing higher rails up or pulling lower rails down cleanly. */
void ctrl_pl_order_from(int pl_n, int anchor, int *pl1, int *pl2, int *pl3,
                        int smin, int smax, int pmin, int pmax,
                        int fmin, int fmax);
void ctrl_pl_order(int pl_n, int *pl1, int *pl2, int *pl3,
                   int smin, int smax, int pmin, int pmax,
                   int fmin, int fmax);
int ctrl_set_pl(hw_state_t *hw, int pl1, int pl2, int pl3);
/* Remove the watt limits (write the platform maxima, remembering the
 * current values) and put them back afterwards. */
int ctrl_pl_off(hw_state_t *hw);
int ctrl_pl_restore(hw_state_t *hw);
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
#define CTRON_PPT_WRAPPER "/usr/local/bin/ctron-ppt"
void ctrl_ppt_wrapper_argv(const char *path, int spl, int sppt, int fppt,
                           const char *av[7], char bufs[3][16]);

/* Build the 24-byte smu_args (arg0 = LE uint32, arg1..5 = 0) and 4-byte
 * mp1_smu_cmd payload expected by /sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}.
 * Pure, unit-tested. */
void ctrl_smu_mp1_pack(unsigned op, unsigned arg0,
                       unsigned char args_out[24],
                       unsigned char cmd_out[4]);

/* CPU temperature ceiling: AMD SMU THM_LIMIT_CORE / Tctl (60..95 °C; stock 95 °C),
 * or Intel mainline TCC Offset ([max(50, TjMax - max_offset)..TjMax]; stock TjMax).
 * Pure argv helpers are unit-tested. */
#define CTRL_CPU_TEMP_MIN 60
#define CTRL_CPU_TEMP_MAX 95
bool ctrl_cpu_temp_range(const hw_state_t *hw, int *min_c, int *max_c);
bool ctrl_has_ryzen_smu_tctl(const hw_state_t *hw);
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
/* 0 when the keyboard is KNOWN not to offer `effect_idx`, 1 when it does
 * (via asusd SupportedBasicModes or direct TUF kbd_rgb_mode sysfs) or
 * ctron cannot tell. Pure. */
int ctrl_aura_supported(const hw_state_t *hw, int effect_idx);
/* Pure: format the 6-integer payload for TUF kbd_rgb_mode sysfs:
 *   "<cmd> <mode_num> <r> <g> <b> <speed>"
 * where cmd is 0 (apply) or 1 (apply+save), mode_num is a valid TUF ACPI
 * mode (0,1,2,10), hex is 6 hex digits, speed is 225/235/245 (<=0 -> 235).
 * Returns 0 on success, -1 on invalid input. Unit-tested. */
int ctrl_aura_tuf_sysfs_fmt(int cmd, int mode_num, const char *hex,
                            int speed, char *out, size_t n);
/* Pure: parse TUF keyboard RGB power state string:
 *   "on"|"all" -> 1,1,1; "off"|"none" -> 0,0,0; "awake"|"nosleep" -> 0,1,0;
 *   or three comma-separated bools ("1,1,0", "on,on,off", "true,true,false").
 * Returns 0 on success, -1 on invalid input. Unit-tested. */
int ctrl_aura_power_parse(const char *s, int *boot, int *awake, int *sleep);
/* Pure: format the 5-integer payload for TUF kbd_rgb_state sysfs:
 *   "<cmd> <boot> <awake> <sleep> <shutdown>" (shutdown follows boot).
 * Returns 0 on success, -1 on invalid input. Unit-tested. */
int ctrl_aura_tuf_state_fmt(int cmd, int boot, int awake, int sleep,
                            char *out, size_t n);
/* Set TUF keyboard RGB boot/awake/sleep power states via asusctl or direct
 * kbd_rgb_state sysfs. Explicit user action only. */
int ctrl_set_aura_power(hw_state_t *hw, bool boot, bool awake, bool sleep);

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

fan_write_verdict_t fan_write_verdict_ex(int rc, int vok_cpu, int vok_gpu,
                                         int vok_mid, bool has_mid, int a_ok);
fan_write_verdict_t fan_write_verdict(int rc, int vok_cpu, int vok_gpu, int a_ok);

/* Write in-memory curves to the EC (sysfs) and to asusctl (persistence). */
int ctrl_fan_write(hw_state_t *hw);
int ctrl_fan_set_enabled_ex(hw_state_t *hw, bool cpu_on, bool gpu_on, bool mid_on);
int ctrl_fan_set_enabled(hw_state_t *hw, bool cpu_on, bool gpu_on);
/* preset: 0 stock, 1 silent, 2 cool, 3 full (writes immediately) */
int ctrl_fan_preset(hw_state_t *hw, int preset);
/* Reset active profile's hwmon fan curves to real BIOS/EC factory tables
 * via pwm1_enable=3 / pwm2_enable=3 [/ pwm3_enable=3] (leaves EC in factory
 * auto), cache them in hw->fan_*_factory[hw->profile], and read them back into
 * cpu_out/gpu_out/mid_out (any may be NULL). Preserves hw->fan_cpu/gpu/mid.
 * Explicit user action only; never called from poll loops. Returns 0 on success. */
int ctrl_fan_read_factory_ex(hw_state_t *hw, fan_curve_t *cpu_out,
                             fan_curve_t *gpu_out, fan_curve_t *mid_out);
int ctrl_fan_read_factory(hw_state_t *hw, fan_curve_t *cpu_out, fan_curve_t *gpu_out);
/* Turn all custom fan curves OFF (factory auto) and read the active profile's
 * real BIOS/EC factory curve into hw->fan_*_factory[hw->profile] while keeping
 * hw->fan_cpu/gpu/mid preserved. Sets *factory_ok (optional) when BIOS tables
 * were fetched via pwmN_enable=3. Returns 0 when Custom OFF succeeded. */
int ctrl_fan_disable_with_factory(hw_state_t *hw, bool *factory_ok);

#endif /* CTRON_CONTROL_H */
