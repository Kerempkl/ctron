#ifndef CTRON_HW_H
#define CTRON_HW_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

/* hard cap for per-core arrays (largest realistic online CPU count) */
#define HW_CPU_MAX 256
/* maximum core topology groups (CCDs / P-E-LPE / Zen-Zenc domains) */
#define HW_GRP_MAX 16
/* counted network interfaces (physical + wifi; a laptop has 2-3) */
#define HW_NET_IF_MAX 4

typedef enum {
    HW_CPU_UNKNOWN = 0,
    HW_CPU_AMD,
    HW_CPU_INTEL,
} hw_cpu_vendor_t;
const char *hw_cpu_vendor_name(hw_cpu_vendor_t v); /* "amd" | "intel" | "unknown" */
hw_cpu_vendor_t hw_parse_cpu_vendor(const char *cpuinfo);
/* Parse "cpu family : <N>" and "model : <N>" from /proc/cpuinfo (ignoring
 * "model name"). Returns 0 when both parsed, -1 otherwise. Pure, unit-tested. */
int hw_parse_cpu_fam_model(const char *cpuinfo, int *family, int *model);

typedef enum {
    HW_TEMP_NONE = 0,
    HW_TEMP_K10TEMP,
    HW_TEMP_CORETEMP,
} hw_temp_src_t;
const char *hw_temp_src_name(hw_temp_src_t s); /* "k10temp" | "coretemp" | NULL */

typedef enum {
    HW_TCC_NONE = 0,
    HW_TCC_COOLING, /* thermal cooling_device<N>/cur_state ("TCC Offset") */
    HW_TCC_PCI,     /* PCI device tcc_offset_degree_celsius */
} hw_tcc_iface_t;

typedef enum {
    HW_IGPU_NONE = 0,
    HW_IGPU_AMDGPU,
    HW_IGPU_I915,
    HW_IGPU_XE,
} hw_igpu_drv_t;
const char *hw_igpu_drv_name(hw_igpu_drv_t d); /* "amdgpu" | "i915" | "xe" | NULL */

typedef enum {
    HW_CORE_STD = 0, /* homogeneous / standard core */
    HW_CORE_P,       /* Intel Performance core */
    HW_CORE_E,       /* Intel Efficiency core */
    HW_CORE_LPE,     /* Intel Low-Power Efficiency core (SoC tile) */
    HW_CORE_ZEN,     /* AMD hybrid full Zen core (Zen 4 / Zen 5) */
    HW_CORE_ZENC,    /* AMD hybrid compact core (Zen 4c / Zen 5c) */
} hw_core_kind_t;

/* parse "0-31" / "0-15,32-47" style cpu lists; pure, unit-tested */
int hw_cpu_list_parse(const char *s, int *ids, int max);

/* collapse the board name some ASUS firmware repeats in DMI
 * product_name ("… MODEL_MODEL"); pure, unit-tested */
void hw_sanitize_model(const char *in, char *out, size_t n);

/* telemetry source parsers — pure, unit-tested. */
int hw_parse_meminfo_kb(const char *text, const char *key, long *out_kb);
int hw_parse_gpu_csv(const char *line, int *temp, int *mw, int *mhz,
                     int *util, int *vram_used, int *vram_total,
                     char *pstate, size_t pstate_n, unsigned *reasons);
/* Static NVIDIA GPU properties (one-shot nvidia-smi query at hw_init). */
typedef struct {
    int mhz_max;        /* clocks.max.graphics, MHz (-1 unknown) */
    int mem_mhz_max;    /* clocks.max.memory, MHz (-1 unknown) */
    int pwr_default_w;  /* power.default_limit, W (-1 unknown) */
    int pwr_max_w;      /* power.max_limit, W (-1 unknown) */
    int pcie_gen_max;   /* pcie.link.gen.max (-1 unknown) */
    int pcie_width_max; /* pcie.link.width.max (-1 unknown) */
    char driver[32];    /* driver_version */
    char vbios[32];     /* vbios_version */
    char name[64];      /* GPU product name */
} hw_gpu_info_t;
int hw_parse_gpu_info_csv(const char *line, hw_gpu_info_t *out);

/* Live extended NVIDIA GPU telemetry sample (2 s cached nvidia-smi query).
 * tier 0 = full 26-field (incl. enc/dec/tlimit),
 * tier 1 = compat 23-field (without enc/dec/tlimit),
 * tier 2 = basic 6-field fallback. Pure, unit-tested. */
typedef struct {
    int temp;           /* temperature.gpu rounded °C (-1 unknown) */
    int temp_mc;        /* temperature.gpu millidegrees °C (-1 unknown) */
    int mw;             /* power.draw, mW (-1 unknown) */
    int mhz;            /* clocks.current.graphics, MHz (-1 unknown) */
    int util;           /* utilization.gpu, % (-1 unknown) */
    int vram_used;      /* memory.used, MiB (-1 unknown) */
    int vram_total;     /* memory.total, MiB (-1 unknown) */
    char pstate[8];     /* "P0".."P12", "" unknown */
    unsigned reasons;   /* clocks_event_reasons bitmask */
    int mem_mhz;        /* clocks.current.memory, MHz (-1 unknown) */
    int vid_mhz;        /* clocks.current.video, MHz (-1 unknown) */
    int mem_util;       /* utilization.memory, % (-1 unknown) */
    int enc_util;       /* utilization.encoder, % (-1 unknown) */
    int dec_util;       /* utilization.decoder, % (-1 unknown) */
    int pwr_limit_mw;   /* enforced.power.limit, mW (-1 unknown) */
    int pcie_gen;       /* pcie.link.gen.current (-1 unknown) */
    int pcie_width;     /* pcie.link.width.current (-1 unknown) */
    int tlimit_c;       /* temperature.gpu.tlimit headroom °C (-1 unknown) */
} hw_gpu_sample_t;
int hw_parse_gpu_sample_csv(const char *line, int tier, hw_gpu_sample_t *out);
int hw_parse_diskstats(const char *text, long long *rd_sectors,
                       long long *wr_sectors);
/* amdgpu pp_dpm_sclk lines ("0: 400Mhz\n1: 2000Mhz *\n..."): level
 * count, the "*" active level (-1 when none is marked) and its MHz */
int hw_parse_pp_dpm(const char *text, int *count, int *active,
                    int *active_mhz);
/* gpu_metrics blob (Dragon Range layout, signature-gated): the gfx
 * power field in mW, -1 when the blob is a different format. The CPU
 * blocks of this table are permanently 0xFF on this silicon — there
 * is no CPU power to read here (verified live 2026-10-27). */

/* which /sys/class/net interfaces count as the machine's own network:
 * loopback and container/VM/VPN plumbing are excluded so traffic is
 * never double-counted (same spirit as the diskstats whole-disk rule) */
bool hw_net_if_whole(const char *name);

/* /proc/net/wireless row for `ifname`: link quality (raw units, the
 * mac80211 scale is 0-70) and the level in dBm when the driver reports
 * dBm (negative; drivers with a positive raw scale leave it 0 — we
 * cannot interpret those honestly). 0 when the link parsed, -1 when
 * the interface has no row. */
int hw_parse_wireless(const char *text, const char *ifname,
                      int *link, int *level_dbm);

/* /proc/<pid>/mounts row classifier: real disk mounts only (source
 * under /dev/, loop/zram devices and squashfs excluded). */
bool hw_mount_whole(const char *dev, const char *fs);

/* one whole-disk mount row */
typedef struct {
    char dev[24];
    char point[72];
    char fs[8];
} hw_mount_t;
#define HW_MOUNT_MAX 6

/* Parse whole /proc/<pid>/mounts text into whole-disk mounts. One row
 * per device: btrfs subvolumes of the same device share its space, so
 * later mounts of a known device are skipped and counted in *dupes
 * (NULL = ignore). Octal escapes (\040 space) are decoded. Returns the
 * stored mount count. */
int hw_parse_mounts(const char *text, hw_mount_t *out, int max, int *dupes);

/* /proc/loadavg: the 1/5/15-minute averages; missing fields stay -1. */
int hw_parse_loadavg(const char *s, double *l1, double *l5, double *l15);
/* Extract active "[token]" from kernel sysfs selector lists (e.g. zram
 * comp_algorithm "lzo [zstd] lz4" or block scheduler "none [kyber] bfq").
 * Falls back to sole trimmed token when no brackets exist. Pure, tested. */
int hw_parse_bracket_token(const char *s, char *out, size_t n);
/* First two byte counters of /sys/block/zram0/mm_stat: orig_data_size and
 * compr_data_size. Returns 0 on success, -1 on failure. Pure, tested. */
int hw_parse_zram_mm_stat(const char *s, unsigned long long *orig_b,
                          unsigned long long *compr_b);
/* Estimated battery runtime (discharging) or time to charge limit (charging)
 * in minutes; returns -1 when idle (|bat_mw| < 200 mW) or energy unknown. */
int hw_bat_eta_min(int bat_now_mwh, int bat_full_mwh, int bat_mw,
                   int bat_limit_pct);
/* /proc/stat per-cpu jiffies (busy = user+nice+system+irq+softirq+steal,
 * total = busy+idle+iowait). Returns highest cpu id seen + 1. Pure. */
int hw_parse_cpu_stat(const char *s, long long *busy, long long *total,
                      int max_cpu);
/* /proc/pressure/{cpu,memory,io}: the "some" line's avg10 — the % of
 * the last 10 s in which at least one task was stalled on that
 * resource. -1 out on any parse failure. Pure. */
int hw_parse_psi(const char *s, double *some_avg10);
/* mean utilisation over the valid (>= 0) entries, rounded to nearest
 * %; -1 when none are valid. Pure. */
int hw_core_avg_util(const int *util, int n);
/* per-group mean utilisation (%, -1 unknown) and peak clock (MHz, -1 unknown)
 * over physical cores belonging to `grp_idx`. Returns matching core count. Pure. */
int hw_grp_stats(const int *core_grp, const int *core_util,
                 const int *core_mhz, int core_n, int grp_idx,
                 int *avg_util_out, int *peak_mhz_out);
/* parse k10temp Tccd label ("Tccd1".."Tccd8") -> 1..8, else -1. Pure. */
int hw_parse_tccd_label(const char *label);
/* parse Intel coretemp hwmon label:
 *   "Package id <N>" -> returns 0 (*id_out = N >= 0)
 *   "Core <N>"       -> returns 1 (*id_out = N >= 0)
 *   anything else    -> returns -1. Pure, unit-tested. */
int hw_parse_coretemp_label(const char *label, int *id_out);
/* Parsed subset of ryzen_smu PM table (version-gated, honest -1 when unknown). */
typedef struct {
    int pkg_mw;             /* SOCKET_POWER, mW (-1 unknown) */
    int cores_mw;           /* VDDCR_VDD (CPU cores rail), mW (-1 unknown) */
    int soc_mw;             /* VDDCR_SOC (SoC / I/O die / iGPU rail), mW (-1) */
    int misc_mw;            /* VDDCR_MISC (I/O die misc rail), mW (-1) */
    int iod_mw;             /* total I/O die (SOC + MISC + VDDIO/PHY), mW (-1) */
    int vdd_mv;             /* VDDCR_VDD rail voltage, mV (-1 unknown) */
    int soc_mv;             /* VDDCR_SOC rail voltage, mV (-1 unknown) */
    int spl_w;              /* STAPM_LIMIT / SPL, W (-1 unknown) */
    int sppt_w;             /* PPT_LIMIT_SLOW / SPPT, W (-1 unknown) */
    int fppt_w;             /* PPT_LIMIT_FAST / FPPT, W (-1 unknown) */
    int tctl_lim_c;         /* THM_LIMIT_CORE / Tctl ceiling, °C (-1 unknown) */
    int core_temp_mc[16];   /* per-core temperature, millidegrees °C (-1) */
    int core_pwr_mw[16];    /* per-core power, mW (-1) */
    int core_volt_mv[16];   /* per-core voltage, mV (-1 unknown/sleeping) */
    int valid_temps;
    int valid_pwrs;
    int valid_volts;
} hw_smu_pm_t;

/* parse ryzen_smu PM table blob (0x00540208 = Zen 4 Dragon Range 16-core:
 * SPL/FPPT/SPPT @ 0x000/0x008/0x010, THM_LIMIT_CORE @ 0x028,
 * VDDCR_VDD/SOC W @ 0x050/0x054, SOCKET_POWER @ 0x068,
 * VDDCR_VDD/SOC V @ 0x0bc/0x0d0, CORE_POWER[16] @ 0x4a8,
 * CORE_VOLTAGE[16] @ 0x4e8, CORE_TEMP[16] @ 0x528). Returns 0 on supported
 * table, -1 when unsupported/truncated. Pure. */
int hw_parse_ryzen_smu_pm(unsigned ver, const unsigned char *pm,
                          size_t pm_len, hw_smu_pm_t *out);
/* convenience wrapper for per-core temperatures only; returns valid count. Pure. */
int hw_parse_ryzen_smu_core_temps(unsigned ver, const unsigned char *pm,
                                  size_t pm_len, int *out_mc, int max_cores);
/* true when `ver` is a PM table version with verified offsets */
bool hw_ryzen_smu_ver_supported(unsigned ver);
/* Resolve MP1 SMU mailbox command IDs for ryzen_smu_drv codename +
 * mp1_if_version. Returns 0 when supported, -1 when unknown so unsupported
 * silicon never guesses SMU mailbox opcodes. Pure, unit-tested. */
int hw_ryzen_smu_mp1_ops(int codename, int mp1_if_ver,
                         unsigned *op_spl, unsigned *op_sppt,
                         unsigned *op_fppt, unsigned *op_tctl);
/* Resolve AMD mobile SMU mailbox command IDs directly from hardware-fixed
 * CPUID (cpu family + model from /proc/cpuinfo), immune to ryzen_smu fork
 * codename enum drift. *rsmu_spl (optional) receives 0x31 for monolithic
 * families that accept PSMU/RSMU STAPM fallback when MP1 0x14 is rejected.
 * Returns 0 on verified silicon, -1 when unknown. Pure, unit-tested. */
int hw_ryzen_smu_cpuid_ops(int family, int model,
                           unsigned *op_spl, unsigned *op_sppt,
                           unsigned *op_fppt, unsigned *op_tctl,
                           unsigned *rsmu_spl);
/* Human-readable name for ryzen_smu 32-bit response code (0x01=OK,
 * 0xFC=Busy, 0xFD=RejectedPrereq, 0xFE=UnknownCmd, ...). Pure. */
const char *hw_smu_rsp_name(int rsp);
/* Read /sys/kernel/ryzen_smu_drv/{mp1_smu_cmd,rsmu_cmd} 4-byte response
 * (0x01 == OK), or -1 on read error. */
int hw_smu_mp1_rsp(void);
int hw_smu_rsmu_rsp(void);
/* Unconditional live read of SMU limits from /sys/kernel/ryzen_smu_drv/pm_table
 * (any output pointer may be NULL). Returns 0 on supported PM table read. */
int hw_smu_limits_read_live(int *spl_w, int *sppt_w, int *fppt_w,
                            int *tctl_c);

/* pstate/throttle-reason labels, bit i = 1u<<i in hw->gpu_throttle,
 * in the same order as the nvidia-smi query field list */
#define HW_GPU_REASON_N 10
extern const char *const hw_gpu_reason_names[HW_GPU_REASON_N];
/* join the labels of every set bit; "none" when reasons == 0 */
void hw_gpu_throttle_str(unsigned reasons, char *out, size_t n);

/* cached sysfs device paths: probed once, an empty entry means probe
 * on next use, a failed read drops the entry (suspend/resume can
 * renumber hwmon/power-supply indices) */
typedef struct {
    char fan_curve[256];   /* asus_custom_fan_curve hwmon base */
    char cpu_temp[256];    /* k10temp or coretemp hwmon base */
    char fan_rpm[256];     /* asus hwmon base (fan1/2_input) */
    char battery[256];
    char mains[256];
    char amdgpu[256];      /* iGPU hwmon base (temp1/freq1/power1) */
    char amdgpu_dev[256];  /* iGPU DRM device dir (gpu_busy_percent/pp_dpm) */
    char igpu_card[256];   /* Intel DRM card dir (/sys/class/drm/cardN) */
    char igpu_hwmon[256];  /* Intel xe hwmon base (optional) */
    bool igpu_looked;      /* true once Intel DRM card scan ran */
    bool igpu_hwmon_looked; /* true once Intel xe hwmon scan ran */
    char ram0[256], ram1[256];   /* spd5118 RAM module hwmon bases */
    char nvme0[256], nvme1[256]; /* nvme hwmon bases */
    char acpitz[256];            /* acpitz platform thermal hwmon base */
    char gpu_rt[320];      /* NVIDIA PCI power/runtime_status path */
    bool gpu_rt_looked;    /* true once PCI scan for gpu_rt ran */
    char rapl_msr[128];    /* /sys/class/powercap/intel-rapl:0 (package-0) */
    char rapl_mmio[128];   /* /sys/class/powercap/intel-rapl-mmio:0 */
    char rapl_core[128];   /* /sys/class/powercap/intel-rapl:0:N (core) */
    char rapl_uncore[128]; /* /sys/class/powercap/intel-rapl:0:N (uncore) */
    char tcc_cur[320];     /* Intel TCC Offset writable sysfs path */
} hw_paths_t;

/* Per-instance poll & probe caches (formerly function-local statics).
 * Reset cleanly by hw_init() / hw_cache_reset() so suspend/resume or
 * repeated in-process test runs never leak stale state across instances. */
typedef struct {
    /* nvidia-smi 2 s cache (gpu_query_cached) */
    int gpu_temp, gpu_temp_mc, gpu_mw, gpu_mhz, gpu_util;
    int gpu_vu, gpu_vt;
    int gpu_mem_mhz, gpu_vid_mhz;
    int gpu_mem_util, gpu_enc_util, gpu_dec_util;
    int gpu_pwr_limit_mw;
    int gpu_pcie_gen, gpu_pcie_width;
    int gpu_tlimit_c;
    char gpu_pstate[8];
    unsigned gpu_reasons;
    int gpu_query_tier;    /* 0 full 26-field -> 1 compat 23 -> 2 basic 6 */
    long gpu_last_ms;

    /* k10temp Tccd1/Tccd2 channel indices matched to the current hwmon base */
    int k10_ccd_ch[2];
    char k10_ccd_base[256];

    /* coretemp Package + Core <core_id> channel map matched to current base */
    char coretemp_base[256];
    int coretemp_pkg_ch;
    int coretemp_core_n;
    int coretemp_core_id[HW_CPU_MAX];
    int coretemp_core_ch[HW_CPU_MAX];

    /* ryzen_smu PM table version + 5 s absence retry throttle */
    unsigned smu_ver;
    long smu_retry_ms;

    /* /proc/stat previous per-CPU jiffies for delta utilisation */
    long long stat_busy[HW_CPU_MAX];
    long long stat_total[HW_CPU_MAX];
    bool stat_primed;

    /* cpu_limits_sweep full-sweep monotonic timestamp */
    long sweep_last_full_ms;

    /* intel-rapl powercap constraint indices (-1 = absent) */
    int rapl_msr_pl1, rapl_msr_pl2;
    int rapl_mmio_pl1, rapl_mmio_pl2;

    /* intel-rapl energy_uj delta state: [0]=package-0, [1]=core, [2]=uncore */
    uint64_t rapl_prev_uj[3];
    uint64_t rapl_max_uj[3];
    long rapl_prev_ms[3];
    bool rapl_primed[3];
    bool rapl_energy_denied[3]; /* per-domain EACCES/EPERM latch (0400, CVE-2020-8694) */

    /* One-shot control write-path session latches (reset by hw_cache_reset) */
    bool smu_tee_dead;
    bool fan_sysfs_dead_logged;

    /* Reusable scratch buffer for /proc & RON reads (zero poll-loop malloc,
     * keeps hw_sensors/hw_asusd stack frames well under 8 KiB). */
    char proc_buf[16384];
} hw_cache_t;

/* nth (0-based) hwmon whose name matches; 0 = first */
int hw_hwmon_path_nth(const char *want, int nth, char *out, size_t n);

/* 1 when a GPU temperature query is allowed. pref_on is the Settings
 * toggle. runtime_status NULL means no runtime file (always-on GPU).
 * "suspended" and "suspending" are skipped so nvidia-smi does not
 * wake a sleeping dGPU. */
int hw_gpu_temp_allowed(int pref_on, const char *runtime_status);

#include "fan.h"

/* Power limit write interface, resolved once at init (probe order):
 *   ARMOURY     asus-armoury firmware-attributes current_value (2- or 3-limit)
 *   RYZEN_SMU   native /sys/kernel/ryzen_smu_drv MP1 mailbox + pm_table read-back
 *   RYZENADJ    sudo -n ryzenadj SMU mailbox fallback
 *   INTEL_RAPL  Intel /sys/class/powercap/intel-rapl:0 (+ mmio)
 *   LEGACY      asus-nb-wmi sysfs fallback */
typedef enum {
    HW_PL_LEGACY = 0,
    HW_PL_ARMOURY,
    HW_PL_RYZEN_SMU,
    HW_PL_RYZENADJ,
    HW_PL_INTEL_RAPL,
} hw_pl_mode_t;

/* ---- enums with canonical names ------------------------------------- */

typedef enum { HW_QUIET = 0, HW_BALANCED, HW_PERFORMANCE, HW_PROF_COUNT } hw_profile_t;
const char *hw_profile_name(hw_profile_t p);        /* Quiet/Balanced/Performance */
int hw_profile_from_name(const char *s);            /* -1 when unknown */
/* Pure ACPI platform_profile helpers (unit-tested):
 *   hw_profile_from_acpi  : maps "quiet"/"low-power", "balanced", "performance"
 *   hw_acpi_profile_token : resolves HW_QUIET to "quiet" or "low-power" using
 *                           platform_profile_choices (defaults to "quiet") */
int hw_profile_from_acpi(const char *s);
const char *hw_acpi_profile_token(hw_profile_t p, const char *choices);
/* Live ACPI platform_profile sysfs helpers (supports both legacy
 * /sys/firmware/acpi/platform_profile and kernel 6.14+/7.x
 * /sys/class/platform-profile/platform-profile-0/profile). */
const char *hw_platform_profile_path(void);
int hw_read_platform_profile(void);
int hw_read_platform_profile_choices(char *out, size_t n);

/* Upper bound for sane laptop fan RPM reads; ASUS EC glitch spikes (>10400)
 * are rejected as -1 (Rule 3: honest reads). Pure, unit-tested. */
#define HW_FAN_RPM_MAX 10400
int hw_sanitize_fan_rpm(int raw);

typedef enum {
    HW_EPP_UNKNOWN = -1,
    HW_EPP_POWER = 0,
    HW_EPP_BAL_POWER,
    HW_EPP_BAL_PERF,
    HW_EPP_PERF,
    HW_EPP_DEFAULT,
    HW_EPP_COUNT
} hw_epp_t;
const char *hw_epp_name(hw_epp_t e);                /* sysfs string, "--" unknown */
int hw_epp_from_name(const char *s);                /* HW_EPP_UNKNOWN on bad/numeric */

typedef enum { HW_KBD_OFF = 0, HW_KBD_LOW, HW_KBD_MED, HW_KBD_HIGH, HW_KBD_COUNT } hw_kbd_t;
const char *hw_kbd_name(hw_kbd_t k);                /* off/low/med/high */
int hw_kbd_from_name(const char *s);

/* ---- TUF single-zone AURA keyboard (kbd_rgb_mode sysfs + asusd) -------- */

#define AURA_MODES_MAX 12
/* Exact ASUS AuraModeNum values (note: index 9 is unused in the protocol):
 *   0=static, 1=breathe, 2=rainbow-cycle, 3=rainbow-wave, 4=stars, 5=rain,
 *   6=highlight, 7=laser, 8=ripple, 10=pulse, 11=comet, 12=flash. */
#define HW_AURA_MODE_STATIC 0
/* Legacy sentinel for an unnumbered non-static mode */
#define HW_AURA_MODE_NONSTATIC -2

/* Pure AuraModeNum lookup & TUF direct-sysfs helpers (unit-tested):
 *   hw_aura_mode_name       : AuraModeNum -> ctron effect name (NULL unknown)
 *   hw_aura_mode_num        : ctron or asusd RON name -> AuraModeNum (-1)
 *   hw_aura_tuf_direct_mode : true for universal TUF kbd_rgb_mode IDs (0,1,2,10) */
const char *hw_aura_mode_name(int mode);
int hw_aura_mode_num(const char *name);
bool hw_aura_tuf_direct_mode(int mode);

/* Pure parsers for asusd's TUF aura interface, unit-tested. */
/* `busctl get-property` LedModeData output, e.g.
 *   (uu(yyy)(yyy)ss) 0 0 0 255 255 0 0 0 "Med" "Right"
 * -> mode, zone and colour1 (0xRRGGBB). 0 on success. */
int hw_aura_dbus_parse(const char *out, int *mode, int *zone, int *rgb);
/* SupportedBasicModes output ("au 2 0 1"): the mode indices into
 * ids[0..max). Returns the count, -1 when unparseable. */
int hw_aura_modes_parse(const char *out, int *ids, int max);
/* /etc/asusd/aura_tuf.ron body: the configured AuraModeNum and its colour.
 * Returns 0 on success, -1 when unreadable or unknown mode name. */
int hw_aura_ron_parse(const char *text, int *mode, int *rgb);
/* Canonical mode label: effect name when known, "non-static" for legacy
 * sentinel, "mode N" for unmapped >=0 IDs (e.g. 9), "--" when unknown. */
const char *hw_aura_mode_label(int mode, char *out, size_t n);

/* ---- state ----------------------------------------------------------- */

#define HZ_MAX_MODES 16

typedef struct hw_state {
    /* identity */
    char model[64];
    char cpu[128];
    hw_cpu_vendor_t cpu_vendor;
    int cpu_family;        /* /proc/cpuinfo "cpu family", -1 unknown */
    int cpu_model;         /* /proc/cpuinfo "model", -1 unknown */
    bool is_asus;

    /* capability probes (resolved once at init) */
    bool has_asusctl;
    bool has_armoury;      /* /sys/class/firmware-attributes/asus-armoury */
    bool has_fan_curve;    /* hwmon asus_custom_fan_curve */
    bool has_fan_rpm;      /* hwmon asus (fan*_input) */
    bool has_fan_mid;      /* 3rd fan curve (pwm3_enable on asus_custom_fan_curve) */
    bool has_fan_mid_rpm;  /* 3rd fan tachometer (fan3_input on hwmon asus) */
    bool has_nvidia_smi;
    bool has_kbd_led;
    bool has_kbd_rgb_mode;  /* /sys/class/leds/asus::kbd_backlight/kbd_rgb_mode */
    bool has_kbd_rgb_state; /* /sys/class/leds/asus::kbd_backlight/kbd_rgb_state */
    bool has_epp;           /* cpufreq/energy_performance_preference present */

    /* live values */
    hw_profile_t profile;
    hw_epp_t epp;
    hw_temp_src_t cpu_temp_src;
    int cpu_temp;          /* k10temp Tctl or coretemp Package, °C (-1 unknown) */
    int cpu_temp_mc;       /* millidegrees °C (-1 unknown) */
    int cpu_tjmax_c;       /* coretemp temp<pkg>_crit, °C (-1 unknown) */
    int cpu_temp_max_c;    /* coretemp temp<pkg>_max (TjMax - TCC), °C (-1) */
    int gpu_temp;          /* nvidia-smi, °C (-1 unknown) */
    int gpu_temp_mc;       /* nvidia-smi, millidegrees °C (-1 unknown) */
    int cpu_mhz_cur;
    int cpu_mhz_min;
    int cpu_mhz_max;       /* peak cpuinfo_max_freq / amd_pstate_max_freq */
    int cpu_mhz_limit;     /* aggregate scaling_max (max across cores) */
    int cpu_n;                                /* present cpu count */
    int cpu_ids[HW_CPU_MAX];                  /* present cpu ids, kernel numbering */
    int cpu_mhz_core[HW_CPU_MAX];             /* per-cpu scaling_max, MHz,
                                                 indexed by real cpu id */
    int cpu_mhz_core_min[HW_CPU_MAX];         /* per-cpu cpuinfo_min_freq, MHz */
    int cpu_mhz_core_max[HW_CPU_MAX];         /* per-cpu max(cpuinfo_max, amd_pstate_max), raise-only */
    /* physical topology, built once at init (never changes at runtime):
     * cores from thread_siblings_list, groups from (core_kind, L3 domain) */
    int core_n;                /* physical cores */
    int core_cpu[HW_CPU_MAX];  /* first thread of each core */
    int core_sib[HW_CPU_MAX];  /* second thread, -1 = SMT off/none */
    int core_grp[HW_CPU_MAX];  /* group index 0..grp_n-1 of each core */
    hw_core_kind_t core_kind[HW_CPU_MAX]; /* core class (STD/P/E/LPE/ZEN/ZENC) */
    int core_phys[HW_CPU_MAX]; /* ryzen_smu PM-table core index (unique core_id or 0..core_n-1) */
    int core_sysfs_id[HW_CPU_MAX]; /* raw topology/core_id for coretemp (-1 unknown) */
    int grp_n;                 /* topology group count (>=1) */
    hw_core_kind_t grp_kind[HW_GRP_MAX];
    char grp_tok[HW_GRP_MAX][16];   /* CLI token: ccd0/ccd1, 0, p/e/lpe, zen/zenc */
    char grp_label[HW_GRP_MAX][16]; /* UI header: CCD1/CCD2, CORES, P-CORES/E-CORES/LP-E, ZEN/ZEN-C */
    bool topo_odd;             /* weird topology -> per-cpu grid fallback */
    /* per-core NOW telemetry (fast-poll deltas, indexed like core_cpu):
     * util from /proc/stat jiffies (max of the SMT pair), live clock
     * from amd-pstate — the ceilings array above is the CAP, this is
     * what the core runs at right now. -1 = unknown (first poll, or
     * the source briefly vanished — both honest "--") */
    int core_util[HW_CPU_MAX];
    int core_mhz[HW_CPU_MAX];
    int core_temp_mc[HW_CPU_MAX]; /* per-core temp, millidegrees °C (-1 unknown),
                                     from ryzen_smu pm_table when loaded */
    int core_pwr_mw[HW_CPU_MAX];  /* per-core power, mW (-1 unknown) */
    int core_volt_mv[HW_CPU_MAX]; /* per-core voltage, mV (-1 unknown/sleeping) */
    bool has_core_temp;           /* true when at least one core_temp_mc >= 0 */
    bool has_core_pwr;            /* true when at least one core_pwr_mw >= 0 */
    bool has_core_volt;           /* true when at least one core_volt_mv >= 0 */
    int cpu_pkg_mw;               /* ryzen_smu SOCKET_POWER, mW (-1 unknown) */
    int cpu_cores_mw;             /* ryzen_smu VDDCR_VDD (CPU rail), mW (-1) */
    int cpu_core_sum_mw;          /* sum of present core_pwr_mw[], mW (-1) */
    int cpu_soc_mw;               /* ryzen_smu VDDCR_SOC (SoC/iGPU), mW (-1) */
    int cpu_misc_mw;              /* ryzen_smu VDDCR_MISC (IOD misc), mW (-1) */
    int cpu_iod_mw;               /* ryzen_smu total IOD (SOC+MISC+VDDIO), mW (-1) */
    int cpu_vdd_mv;               /* ryzen_smu VDDCR_VDD rail voltage, mV (-1) */
    int cpu_soc_mv;               /* ryzen_smu VDDCR_SOC rail voltage, mV (-1) */
    unsigned ryzen_smu_pm_ver;    /* ryzen_smu pm_table_version, 0 when absent */
    int smu_codename;             /* ryzen_smu codename, -1 when absent */
    int smu_mp1_ver;              /* ryzen_smu mp1_if_version, -1 when absent */
    bool pl_limits_live;          /* pl1..pl3 / cpu_temp_lim backed by live read-back */
    int busiest_util;          /* highest thread utilisation, % (-1) */
    hw_paths_t paths;                         /* cached device paths */
    hw_cache_t cache;                         /* per-instance poll/probe caches */
    int rpm_cpu, rpm_gpu, rpm_mid; /* -1 unknown (0 = fan stopped, honest) */
    int bat_pct;           /* -1 unknown */
    char bat_status[16];
    bool ac_online;
    int charge_mode;       /* ASUS charger mode: -1 unknown, 0 none, 1 AC barrel, 2 USB-C PD, 3 both */
    bool bat_mw_known;     /* bat_mw valid */
    int bat_mw;            /* mW, >0 discharging, <0 charging */
    int bat_limit;         /* charge_control_end_threshold, 0 unknown */
    int bat_health;        /* charge_full / design, % (-1 unknown, live-only) */
    int bat_now_mwh;       /* live remaining energy, mWh (-1 unknown) */
    int bat_full_mwh;      /* full-charge energy, mWh (-1 unknown) */
    int bat_design_mwh;    /* design capacity energy, mWh (-1 unknown) */
    int bat_cycles;        /* cycle_count (-1 unknown) */
    char bat_tech[16];     /* battery chemistry ("Li-ion", "" unknown) */
    char bat_model[32];    /* battery model_name ("" unknown) */
    int bat_v_mv;          /* voltage_now, mV (-1 unknown, fast poll) */
    int bat_a_ma;          /* current_now magnitude, mA (-1 unknown) */
    int pd_n;              /* USB-C PD source ports found (0..4) */
    int pd_in_mw;          /* total online PD input power, mW (0 = none attached) */
    bool pd_online[4];     /* per-port online state */
    int pd_mw[4], pd_mv[4], pd_ma[4]; /* per-port contract mW/mV/mA (-1 unknown) */
    char pd_status[4][16]; /* per-port power_supply status */
    int pl_n;                          /* 2 (Intel PL1/PL2) or 3 (AMD PL1/PL2/PL3) */
    int pl1, pl2, pl3;                 /* W, -1 unknown/stale (pl3=-1 when pl_n==2) */
    int pl_mode;                       /* hw_pl_mode_t */
    bool pl_off;                       /* limits removed (platform maxima) */
    int pl_saved_1, pl_saved_2, pl_saved_3; /* to restore */
    /* Same-boot memory for write-only power limits (e.g. ryzenadj exposes no
     * read-back, and hw_refresh_live resets pl1..pl3 to -1).
     * Persisted in settings.ini tagged with Linux boot_id so reopening ctron
     * in the same boot honestly shows what was applied as "(set)" without
     * fabricating live kernel reads in --status/--json. */
    bool pl_set_valid;
    int pl_set_1, pl_set_2, pl_set_3;
    bool pl_set_off;
    int cpu_temp_lim;      /* AMD SMU Tctl or Intel TCC target ceiling, °C (-1) */
    hw_tcc_iface_t tcc_iface;
    int tcc_max_offset;    /* Intel TCC max offset °C (e.g. 15 or 63; 0 = none) */
    bool cpu_temp_set_valid;
    int cpu_temp_set_c;
    int nv_boost;          /* W, -1 unknown */
    int nv_temp;           /* °C, -1 unknown */

    /* telemetry extras (refresh_fast reads; -1/0 = unknown) */
    double load1;                              /* /proc/loadavg 1-min */
    double load5, load15;                      /* 5/15-min, -1 unknown */
    double psi_cpu, psi_mem, psi_io;           /* /proc/pressure "some"
                                                  avg10 stall %, -1 unknown */
    int mem_total_mb, mem_avail_mb, mem_used_mb;   /* /proc/meminfo */
    int mem_cached_mb, mem_buffers_mb;             /* Cached / Buffers, MiB */
    int mem_slab_mb, mem_shmem_mb, mem_dirty_kb;   /* Slab / Shmem MiB, Dirty KiB */
    int swap_total_mb, swap_used_mb;
    int zram_orig_mb, zram_compr_mb, zram_total_mb; /* /sys/block/zram0 */
    char zram_algo[16];                             /* active [algo], e.g. "zstd" */
    char wifi_if[16];                          /* counted wifi iface, "" none */
    int wifi_link_pct;                         /* 0-100, -1 unknown */
    int wifi_level_dbm;                        /* driver level, dBm (0 unknown; valid < 0) */
    int mnt_n;                                 /* statvfs'd whole-disk mounts */
    hw_mount_t mnt[HW_MOUNT_MAX];
    int mnt_used_mb[HW_MOUNT_MAX], mnt_total_mb[HW_MOUNT_MAX];
    int mnt_avail_mb[HW_MOUNT_MAX];            /* f_bavail (df-style pct) */
    int mnt_dupes;                             /* same-device mounts skipped */
    hw_igpu_drv_t igpu_drv;                    /* detected iGPU driver */
    int igpu_temp, igpu_mhz, igpu_mw;          /* amdgpu or xe/i915 telemetry */
    int igpu_vddgfx_mv, igpu_vddnb_mv;         /* amdgpu in0/in1_input */
    int igpu_busy;                             /* drm gpu_busy_percent */
    int igpu_vcn_busy;                         /* drm vcn_busy_percent (-1) */
    int igpu_dpm, igpu_dpm_n, igpu_dpm_mhz;    /* active pp_dpm_sclk level */
    int igpu_mclk_mhz, igpu_socclk_mhz;        /* active pp_dpm_mclk/socclk */
    int igpu_vclk_mhz, igpu_dclk_mhz;          /* active pp_dpm_vclk/dclk (-1 idle) */
    int igpu_vram_used_mb, igpu_vram_total_mb; /* drm mem_info_vram_* (MiB) */
    int igpu_gtt_used_mb, igpu_gtt_total_mb;   /* drm mem_info_gtt_* (MiB) */
    char igpu_dpm_level[16];                   /* power_dpm_force_performance_level */
    char igpu_pwr_state[16];                   /* power_state ("D0", "D3cold") */
    char igpu_vbios[32];                       /* vbios_version */
    int cpu_temp_ccd1, cpu_temp_ccd2;          /* k10temp Tccd1/2, °C */
    int cpu_temp_ccd1_mc, cpu_temp_ccd2_mc;    /* k10temp Tccd1/2, millidegrees °C */
    int ram_temp_n, ram_temp[2];               /* spd5118 modules, °C */
    int ram_temp_mc[2];                        /* spd5118 modules, millidegrees °C */
    int ram_thresh_max, ram_thresh_crit;       /* spd5118 limits, °C */
    int ram_alarm;                             /* bit i = module i over max */
    int nvme_temp_n, nvme_temp[2];             /* nvme drives, °C */
    int nvme_temp_mc[2];                       /* nvme composite, millidegrees °C */
    int nvme_sensor_max[2];                    /* hottest Sensor 1/2 per drive */
    int nvme_s1[2], nvme_s2[2];                /* Sensor 1 / Sensor 2 °C (-1) */
    int nvme_max_c[2], nvme_crit_c[2];         /* temp1_max / temp1_crit °C (-1) */
    int nvme_size_gb[2];                       /* drive capacity GiB (-1) */
    char nvme_model[2][48];                    /* drive model string */
    char nvme_sched[2][16];                    /* active block I/O scheduler */
    int acpi_temp_mc;                          /* acpitz platform thermal zone, m°C */
    long long disk_rd_sectors, disk_wr_sectors; /* raw /proc/diskstats */
    int fs_used_mb, fs_total_mb;               /* statvfs of / */
    int fs_avail_mb;                            /* f_bavail of / (df pct) */
    int gpu_mw, gpu_mhz, gpu_util;             /* extended nvidia-smi */
    int gpu_vram_used_mb, gpu_vram_total_mb;
    int gpu_mem_mhz, gpu_vid_mhz;              /* live VRAM / video clocks */
    int gpu_mem_util, gpu_enc_util, gpu_dec_util; /* mem/NVENC/NVDEC util % */
    int gpu_pwr_limit_mw;                      /* enforced.power.limit, mW */
    int gpu_pcie_gen, gpu_pcie_width;          /* current PCIe gen / width */
    int gpu_tlimit_c;                          /* thermal headroom to target, °C */
    char gpu_pstate[8];        /* "P0".."P12", "" unknown (ext query) */
    unsigned gpu_throttle;     /* clocks_event_reasons bits, 0 = none */
    char gpu_rt_state[16];     /* PCI power/runtime_status ("active"/"suspended") */

    /* network (fast poll, hw_net_if_whole-counted interfaces only);
     * counters are cumulative bytes, rates live in the telem sampler */
    int net_n;                                  /* 0 = none counted */
    char net_if[HW_NET_IF_MAX][16];
    bool net_up[HW_NET_IF_MAX];                 /* operstate == "up" */
    bool net_is_wifi[HW_NET_IF_MAX];            /* wireless/phy80211 present */
    int net_mtu[HW_NET_IF_MAX];                 /* MTU bytes (-1 unknown) */
    int net_speed[HW_NET_IF_MAX];               /* link speed Mbps (-1 unknown) */
    long long net_rx[HW_NET_IF_MAX], net_tx[HW_NET_IF_MAX];
    long long net_rx_err[HW_NET_IF_MAX], net_tx_err[HW_NET_IF_MAX];
    long long net_rx_drop[HW_NET_IF_MAX], net_tx_drop[HW_NET_IF_MAX];
    long long net_rx_tot, net_tx_tot;           /* sums, -1 unknown */

    bool panel_od;
    bool cpu_boost;
    hw_kbd_t kbd;

    /* TUF single-zone AURA keyboard via direct kbd_rgb_mode sysfs and/or
     * asusd (xyz.ljones.Aura on /xyz/ljones/aura/tuf), read by hw_refresh_live.
     * While daeboard is up it owns the keyboard and nothing here is read. */
    bool has_aura;                     /* kbd_rgb_mode sysfs or asusd TUF iface */
    bool aura_direct_active;           /* last write went straight to kbd_rgb_mode */
    bool aura_pwr_direct_active;       /* last power write went to kbd_rgb_state */
    int aura_mode;                     /* live AuraModeNum, -1 unknown */
    int aura_rgb;                      /* live colour 0xRRGGBB, -1 unknown */
    int aura_modes[AURA_MODES_MAX];    /* asusd SupportedBasicModes indices */
    int aura_mode_n;                   /* 0 = unknown */
    int aura_pwr_boot;                 /* TUF kbd_rgb_state: -1 unknown, 0 off, 1 on */
    int aura_pwr_awake;
    int aura_pwr_sleep;

    /* GPU core-clock lock (nvidia-smi -lgc), session-tracked: the
     * driver exposes no way to read the lock back, so this is what
     * ctron itself set. 0 = driver default. gpu_clock_from_mem is true
     * when restored from settings.ini via a matching boot_id.
     * gpu_mhz_max = hardware maximum, read once at init. */
    int gpu_clock_lock;
    bool gpu_clock_from_mem;
    int gpu_mhz_max;
    int gpu_mem_mhz_max;       /* clocks.max.memory, MHz (-1 unknown) */
    int gpu_pwr_default_w;     /* power.default_limit, W (-1 unknown) */
    int gpu_pwr_max_w;         /* power.max_limit, W (-1 unknown) */
    int gpu_pcie_gen_max;      /* pcie.link.gen.max (-1 unknown) */
    int gpu_pcie_width_max;    /* pcie.link.width.max (-1 unknown) */
    char gpu_driver[32];       /* driver_version */
    char gpu_vbios[32];        /* vbios_version */
    char gpu_name[64];         /* GPU product name */

    /* asusd power-source profile takeover (from /etc/asusd/asusd.ron):
     * -2 unknown (asusd absent), -1 auto-switching off, else the
     * hw_profile_t asusd enforces on that power source */
    int asusd_ac;
    int asusd_bat;
    bool asusd_linked_epp;     /* asusd.ron platform_profile_linked_epp: true */
    bool asusd_ppt_group;      /* asusd.ron PPT profile tuning enabled */

    /* fan curves (editor copies; hwmon stock snapshot kept; real BIOS/EC
     * factory tables cached per platform profile via pwmN_enable=3) */
    fan_curve_t fan_cpu, fan_gpu, fan_mid;
    fan_curve_t fan_cpu_stock, fan_gpu_stock, fan_mid_stock;
    fan_curve_t fan_cpu_factory[HW_PROF_COUNT];
    fan_curve_t fan_gpu_factory[HW_PROF_COUNT];
    fan_curve_t fan_mid_factory[HW_PROF_COUNT];
    bool fan_factory_valid[HW_PROF_COUNT];
    bool fan_factory_has_mid[HW_PROF_COUNT];
    bool fan_cpu_on, fan_gpu_on, fan_mid_on;
    /* true when hw->fan_cpu/gpu/mid hold the user's preserved custom curves
     * while sysfs currently holds a BIOS factory table from pwmN_enable=3
     * (Custom OFF), so live hwmon refreshes do not overwrite them. */
    bool fan_custom_preserved;
    /* session latch: the hwmon sysfs path proved unwritable (no
     * sudoers rule) — ctrl_fan_write skips its doomed tee attempts */
    bool fan_sysfs_dead;
    /* true while the in-memory curves hold edits newer than the hwmon
     * table (fan editor, mode/profile steps, ini load): a live refresh
     * must not overwrite them. Cleared by ctrl_fan_write on success. */
    bool fan_staged;

    /* display */
    int hz_cur;            /* 0 unknown */
    int hz_modes[HZ_MAX_MODES];
    int hz_count;
} hw_state_t;

/* Probe capabilities and prefill state. Cheap-ish; called once. */
void hw_init(hw_state_t *hw);

/* Reset all cached device paths and poll/probe caches to clean sentinels. */
void hw_cache_reset(hw_state_t *hw);

/* Hot-path refresh (TUI poll / --watch): temp, freq, battery, RPM.
 * GPU temp is cached and only re-queried every 2 s. */
void hw_refresh_fast(hw_state_t *hw);

/* Full snapshot for --status / --doctor / TUI entry. */
void hw_refresh_live(hw_state_t *hw);

/* asusd power-source takeover, daemon-live readers (name-based):
 * flag 1/0/-2 unreadable; profile hw_profile_t or -2 */
int hw_asusd_auto_flag(const char *prop);
int hw_asusd_auto_profile(int ac);

/* Refresh asusd_ac/asusd_bat: daemon state first (asusd.ron flushes
 * asynchronously), file only as a fallback. */
void hw_asusd_auto_read(hw_state_t *hw);

/* Pure: the profile asusd enforces on the CURRENT power source, or -1
 * when its takeover is off/unknown there. A conflict (enforced >= 0
 * and != hw->profile) means a manual profile choice gets reverted on
 * the next power event. */
int hw_asusd_enforced(const hw_state_t *hw);

/* Pure: parse the asusd.ron body for the power-source profile takeover.
 * *ac and *bat: -1 auto-switching off, 0..2 the hw_profile_t, -2 unknown
 * (change flag on but the profile name unreadable). */
void hw_asusd_ron_parse(const char *buf, int *ac, int *bat);
/* Pure: detect active asusd EPP/PPT takeover hooks in asusd.ron body. */
void hw_asusd_ron_conflicts(const char *text, bool *linked_epp, bool *ppt_group);
/* Pure: parse TUF keyboard boot/awake/sleep flags from aura_tuf.ron. 0 on ok. */
int hw_aura_power_ron_parse(const char *text, int *boot, int *awake, int *sleep);
/* Pure: human-readable / JSON token for ASUS charge_mode (0..3), or NULL. */
const char *hw_charge_mode_name(int mode);
const char *hw_charge_mode_json(int mode);

/* fan-curve hwmon base through the path cache (the write layer uses
 * it so reads and writes can never disagree) */
int hw_path_fan_curve(hw_state_t *hw, char *out, size_t n);

/* Unconditional live read of the fan curve hwmon into cpu/gpu/mid (any may be NULL).
 * Returns 0 on success, -1 if no fan curve hwmon path exists. */
int hw_fan_hwmon_read_live_ex(hw_state_t *hw, fan_curve_t *cpu,
                              fan_curve_t *gpu, fan_curve_t *mid);
int hw_fan_hwmon_read_live(hw_state_t *hw, fan_curve_t *cpu, fan_curve_t *gpu);

/* Read the keyboard LED mode + colour straight from asusd (no daeboard
 * check, no hw update): the write layer's read-back. 0 on success. */
int hw_aura_read_live(int *mode, int *rgb);
/* Refresh hw->aura_*: asusd first, /etc/asusd/aura_tuf.ron as the
 * fallback when the daemon is down (that file may lag a fresh write). */
void hw_aura_read(hw_state_t *hw);
/* True when asusd reports exactly one effect and it is static. */
bool hw_aura_static_only(const hw_state_t *hw);
/* "static only" | "static + N" | "--" for status/doctor/the TUI. */
const char *hw_aura_effects_label(const hw_state_t *hw, char *out, size_t n);

/* true when `id` is a present cpu (kernel numbering, hw->cpu_ids) */
bool hw_cpu_present(const hw_state_t *hw, int id);

/* Pure: combine global /sys/devices/system/cpu/cpufreq/boost (-1 absent,
 * 0/1 state), per-policy /sys/devices/system/cpu/cpuN/cpufreq/boost counts,
 * and Intel /sys/devices/system/cpu/intel_pstate/no_turbo (-1 absent,
 * 0 = turbo ON, 1 = turbo OFF). Unit-tested. */
bool hw_eval_cpu_boost_ex(int global_boost, int per_cpu_seen, int per_cpu_on,
                          int intel_no_turbo);
bool hw_eval_cpu_boost(int global_boost, int per_cpu_seen, int per_cpu_on);

/* Live read of effective CPU boost across global + per-policy + intel no_turbo.
 * Sets *known_out (when non-NULL) to true if at least one boost node exists. */
bool hw_cpu_boost_read_live(const hw_state_t *hw, bool *known_out);

/* True when a power-limit triple/pair is complete for `pl_n` (2 or 3). */
static inline bool hw_pl_vals_valid(int pl_n, int p1, int p2, int p3)
{
    return p1 > 0 && p2 > 0 && (pl_n < 3 || p3 > 0);
}

/* Pure Intel RAPL helpers (unit-tested):
 *   hw_rapl_uw_to_w     : convert µW limit to whole watts (<=5 W or >500 W -> -1)
 *   hw_rapl_effective_w : tighter (min) of valid MSR and MMIO limits (-1 if neither)
 *   hw_rapl_delta_mw    : average mW from two energy_uj readings over dt_ms
 *                         with wrap-around handling at max_range_uj (-1 invalid) */
int hw_rapl_uw_to_w(uint64_t uw);
int hw_rapl_effective_w(int msr_w, int mmio_w);
int hw_rapl_delta_mw(uint64_t prev_uj, uint64_t now_uj,
                     uint64_t max_range_uj, long dt_ms);

/* Read-only, zero-fork check for an active thermald process (for --doctor only;
 * never called from poll loops). Honors CTRON_SYSFS_ROOT via ut_sys_path(). */
bool hw_thermald_active(void);

/* Pure Intel TCC Offset conversions (unit-tested):
 *   hw_tcc_target_to_offset : target °C -> offset (TjMax - target), -1 invalid
 *   hw_tcc_offset_to_target : offset -> target °C (TjMax - offset), -1 invalid */
int hw_tcc_target_to_offset(int target_c, int tjmax_c, int max_offset);
int hw_tcc_offset_to_target(int offset_c, int tjmax_c);

/* Rootless CPU temperature reader (k10temp or coretemp; updates cpu_temp_max_c). */
void hw_read_cpu_temp(hw_state_t *hw);

/* Effective hardware ceiling (MHz) for `cpu_id`, falling back to hw->cpu_mhz_max. */
int hw_cpu_max_mhz_for(const hw_state_t *hw, int cpu_id);
/* Effective hardware floor (MHz) for `cpu_id`, falling back to hw->cpu_mhz_min. */
int hw_cpu_min_mhz_for(const hw_state_t *hw, int cpu_id);

/* Pure: resolve a group token ("0".."15", "ccd0", "p", "e", "lpe", "zen", "zenc")
 * to its 0..hw->grp_n-1 index, or -1 if absent. Unit-tested. */
int hw_grp_resolve(const hw_state_t *hw, const char *tok);
/* Canonical short token for group g (e.g. "ccd0", "p", "e", "zen", "0"). */
const char *hw_grp_token(const hw_state_t *hw, int g);
/* Human-readable UI header label for group g (e.g. "CCD1", "P-CORES", "ZEN-C"). */
const char *hw_grp_label(const hw_state_t *hw, int g);

/* Pure physical-core lookups over hw->core_* (returns -1 / `cpu_id` when
 * hw->topo_odd or `core_n <= 0` or `cpu_id` is not part of a known core):
 *   hw_cpu_to_core   : physical core index 0..core_n-1, or -1
 *   hw_cpu_canonical : primary thread id core_cpu[k] (else cpu_id)
 *   hw_cpu_sibling   : the other SMT thread of cpu_id's core, or -1 */
int hw_cpu_to_core(const hw_state_t *hw, int cpu_id);
int hw_cpu_canonical(const hw_state_t *hw, int cpu_id);
int hw_cpu_sibling(const hw_state_t *hw, int cpu_id);

/* Pure topology fingerprint for snapshot `# topo:` headers and per-core
 * mismatch guards: e.g. "32t/16c/8+8", "24t/12c/4Z+8Zc", "20t/14c/6P+8E/adj",
 * "22t/16c/6P+8E+2L/adj", "24t/24c/8P+16E", "31t/16c/8+8@0-3,5-31", or "2t/odd@0,4".
 * Empty ("") when hw->cpu_n <= 0. Unit-tested. */
void hw_topology_fingerprint(const hw_state_t *hw, char *out, size_t n);

/* Pure hybrid core classifier over physical cores. Unit-tested.
 *   vendor      : HW_CPU_AMD / HW_CPU_INTEL / HW_CPU_UNKNOWN
 *   core_cpu    : canonical primary thread id per physical core
 *   core_max    : per-core max MHz (0 if unknown)
 *   core_has_l3 : true if core exposes an L3 shared_cpu_list
 *   p_cpus      : /sys/devices/cpu_core/cpus string (NULL/"" if absent)
 *   e_cpus      : /sys/devices/cpu_atom/cpus string (NULL/"" if absent)
 * Fills core_kind[0..core_n). */
void hw_classify_cores(hw_cpu_vendor_t vendor, const int *core_cpu,
                       const int *core_max, const bool *core_has_l3,
                       int core_n, const char *p_cpus, const char *e_cpus,
                       hw_core_kind_t *core_kind);

/* Pure: assign canonical CLI tokens & UI labels to groups 0..grp_n-1. */
void hw_grp_assign_names(hw_cpu_vendor_t vendor, const hw_core_kind_t *grp_kind,
                         int grp_n, char grp_tok[][16], char grp_label[][16]);

/* Pure physical-topology grouping over sysfs-style list strings.
 * ids[0..n) are present cpus; sib[i]/l3[i] are thread_siblings_list / L3
 * shared_cpu_list; cpu_max_mhz (optional, indexed by real cpu id) + p_cpus/e_cpus
 * feed hybrid classification; groups are formed by (core_kind, l3_domain).
 * Returns core_n (0 with *odd_out on failure). */
int hw_topology_group_ex(hw_cpu_vendor_t vendor,
                         const int *ids, const char *const *sib,
                         const char *const *l3, const int *cpu_max_mhz,
                         int n, const char *p_cpus, const char *e_cpus,
                         int *core_cpu, int *core_sib, int *core_grp,
                         hw_core_kind_t *core_kind,
                         hw_core_kind_t *grp_kind,
                         char grp_tok[][16], char grp_label[][16],
                         int *grp_n_out, bool *odd_out);

/* Homogeneous convenience wrapper (legacy unit-test signature). */
int hw_topology_group(const int *ids, const char *const *sib,
                      const char *const *l3, int n,
                      int *core_cpu, int *core_sib, int *core_grp,
                      int *grp_n_out, bool *odd_out);

/* Read topology sysfs (once, at init) into the hw->core_* fields. */
void hw_topology_build(hw_state_t *hw);

/* asus-armoury firmware attribute raw read ("attr/current_value") and
 * strict integer read / attribute name resolvers (ENODEV-safe). */
int hw_armoury_read(const char *attr, char *out, size_t n);
int hw_armoury_read_int(const char *attr, int *out);
const char *hw_armoury_pl3_attr(void);      /* "ppt_pl3_fppt" or "ppt_fppt" */
const char *hw_armoury_panel_od_attr(void); /* "panel_overdrive"|"panel_od"|NULL */

/* hwmon path lookup by name (e.g. "k10temp"). 0 on success. */
int hw_hwmon_path(const char *name, char *out, size_t n);

/* Sum of valid (>= 0) per-core power readings across present physical cores
 * in mW, or -1 when no core reports valid power. Pure, unit-tested. */
int hw_core_pwr_sum_mw(const int *core_pwr_mw, int core_n);

/* Effective whole-APU package power (CPU + iGPU + SoC + misc) in mW, or -1
 * when unknown. Prefers ryzen_smu SOCKET_POWER (hw->cpu_pkg_mw, 32-bit float
 * watts) over amdgpu hwmon power1_input (hw->igpu_mw), because amdgpu's
 * yellow_carp/Raphael SMU reports CurrentSocketPower in a uint16_t mW field
 * that wraps modulo 65,536 mW (hard-capping at 65.535 W). Pure, unit-tested. */
int hw_apu_ppt_mw(const hw_state_t *hw);

/* Resolve AMD SMU mailbox opcodes from hw (CPUID family/model first, then
 * ryzen_smu codename + mp1_if_version fallback). Returns 0 when supported. */
int hw_ryzen_smu_ops(const hw_state_t *hw,
                     unsigned *op_spl, unsigned *op_sppt,
                     unsigned *op_fppt, unsigned *op_tctl,
                     unsigned *rsmu_spl);

/* "dis 31.6W", "chg 12.0W", "0.0W", or "--" when unknown. */
void hw_fmt_power(char *out, size_t n, bool known, int mw);
/* cumulative bytes: "30.2 GB" / "512 MB" / "--" unknown. */
void hw_fmt_bytes(char *out, size_t n, long long bytes);

#endif /* CTRON_HW_H */
