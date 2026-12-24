# Hardware support matrix / Donanım destek matrisi

*This file is bilingual: **English first**, the Turkish version follows
below under **Türkçe**. — Bu dosya iki dillidir: önce İngilizce, Türkçe
sürümü aşağıdadır.*

ctron depends on four separate layers, so hardware support is
**row-by-row, not all-or-nothing**:

1. **ASUS WMI stack** (`asus-nb-wmi` / `asus-armoury`) — fan curves,
   PPT, NV boost/temp, panel overdrive, keyboard: the heart of ctron,
   ASUS-only.
2. **CPU side** (`k10temp` + `amd-pstate` on AMD; `coretemp` + `intel_pstate` + `intel-rapl` + `TCC Offset` on Intel).
3. **NVIDIA driver** (`nvidia-smi`) — dGPU telemetry and clock lock.
4. **Desktop stack** — KDE Wayland / Hyprland for refresh rate,
   passwordless `sudo -n` for privileged writes.

## English

| Device class | Expected | Why |
|---|---|---|
| ASUS TUF A-series (dual-CCD Ryzen + NVIDIA, Arch-based) | ✅ Full — verified on kernels **7.2**, **7.3** and **6.18-lts** | Everything present: armoury limits, fan curves, EPP, k10temp, nvidia-smi, `sudo -n`. On 6.18.52-cachyos-lts (2026-09-28) re-verified end to end: build 0 warnings, `make test` + `make tuitest` green, live status full (amd-pstate ceiling 5353/5386 MHz, custom-curve hwmon, fan write verify, KDE Hz). On 7.3.1-cachyos (2026-11-19) re-verified: build 0 warnings, `make test` + `make tuitest` green, live status + doctor full. One quirk: the Quiet platform profile pins the cpuinfo ceiling to 2401 MHz (kernel behaviour, not a ctron bug). |
| ASUS TUF A-series (single-CCD Ryzen + NVIDIA, NixOS, Hyprland 0.55) | ✅ Full, two exceptions — verified | No `asus-armoury` → PPT limits fall back to the generic 120/135/150 W ceiling and PPT reads go stale (`--` often); the rest behaves identically. |
| ASUS ROG / Zephyrus (AMD + NVIDIA, current kernel) | 🟡 Expected to work — untested | Same ASUS WMI stack; scope is TUF, but the software layer is identical. |
| ASUS + Intel CPU (TUF F15, F16, Dash F15, Core & Core Ultra) | 🟡 Full feature set implemented — hermetic mock-verified; live Intel laptop field check pending | Fan curves, platform profile, panel OD, keyboard and 2-limit `asus-armoury` come from ASUS WMI. CPU side uses mainline `coretemp` (Package + per-core via `core_id` + `TjMax`), `intel_pstate/no_turbo` boost, EPP (`default` + governor unlock), unified hybrid `P`/`E`/`LP-E` ceilings, `intel-rapl` powercap PL1/PL2 (MSR + MMIO dual-domain read-back & `thermald` detection), opt-in `energy_uj` watts (`0400` CVE-2020-8694 compliant), mainline `TCC Offset` `--cpu-temp` (no raw `/dev/cpu/*/msr`), and `i915`/`xe` iGPU GT clock. Verified across Raptor Lake (`6P+8E`) and Core Ultra (`6P+8E+2L`) `CTRON_SYSFS_ROOT` mocks; awaiting §12 real-machine field confirmation. |
| ASUS iGPU-only (Vivobook / Zenbook, no dGPU) | 🟡 Narrowed | NV boost/temp `--`, GPU temp `--`, panel OD missing on most models; custom fan-curve WMI absent on many Vivobooks. What remains: EPP, frequency limit, battery limit, platform profile (if present). |
| ASUS on an older kernel (≲ 6.1) | 🟡 Feature loss | `fan_curve_cpu/gpu`, `nv_dynamic_boost`, `nv_temp_target` and EPP (`amd-pstate-epp`) attributes depend on kernel version; ctron reports them honestly as `--` / FAILED, never fakes them. |
| Non-ASUS laptops (Lenovo / HP / Dell…) | 🔴 Out of scope, mostly dead | The ASUS WMI stack is entirely absent: no fan curves, PPT, aura, keyboard. What remains: EPP, cpufreq limit, k10temp (if AMD), battery limit (`charge_control_end_threshold` is generic). Platform-profile writes usually fail — `quiet` does not exist on most OEMs. |
| No NVIDIA dGPU (any brand, incl. AMD dGPU) | 🔴 GPU rows dead | `nvidia-smi` and the ASUS NV WMI attributes need an NVIDIA dGPU. |
| GNOME Wayland / X11 (any hardware) | 🔴 Refresh-rate control unavailable | Hz needs KDE Wayland (kscreen-doctor) or Hyprland; no GNOME Wayland or X11 backend. Everything else is display-independent. |

Notes:

- **It fails honestly, not silently.** A missing interface shows `--`
  (reads) or logs `FAILED (needs root; no passwordless sudo)` (writes).
  Fabricated data does not exist in ctron.
- **The most common breakage is sudo.** Without asusctl, every write
  falls through to `sudo -n`; on stock Ubuntu / Fedora / NixOS setups
  the write side fails wholesale while reads keep working.
- **The two verified machines are deliberately different**: ASUS TUF A-series
  shows "everything + armoury limits", ASUS TUF A-series (Hyprland) shows "everything but
  the generic PPT ceiling + stale reads". The gap is exactly the
  kernel / asus-armoury difference.
- **`amd-pstate-epp` + `power-profiles-daemon` + kernel `7.3.6` `processor_thermal`
  interactions (ASUS TUF A-series, kernel `7.3.6-3-cachyos`, `power-profiles-daemon 0.30`,
  diagnosed & fixed 2026-12-02/03)**: when `power-profiles-daemon` runs alongside
  `asusd` (`CpuDriver: amd_pstate`, `amd_pstate/status = active`), two
  distinct mechanisms can block EPP writes and CPU frequency ceilings:
  1. **EPP locked to `performance` (`-EBUSY`):** switching to the
     `performance` (`Turbo`) profile makes `power-profiles-daemon` write
     `"performance"` to `/sys/devices/system/cpu/cpufreq/policyN/scaling_governor`.
     In `drivers/cpufreq/amd-pstate.c` (`store_energy_performance_preference`),
     `CPUFREQ_POLICY_PERFORMANCE` shrinks `energy_performance_available_preferences`
     to `performance` only and rejects any other EPP value with `-EBUSY` even
     as root. `ctrl_set_epp()` now automatically switches `scaling_governor` to
     `"powersave"` first on `amd-pstate-epp` / `intel_pstate` when applying a
     non-`performance` EPP hint and verifies read-back across all CPUs.
  2. **CPU ceiling latched at `2401 MHz` (`nominal_freq`):** on `power-saver`
     (`Quiet`), `power-profiles-daemon` writes `0` to per-policy
     `/sys/devices/system/cpu/cpufreq/policyN/boost` (`store_local_boost`),
     leaving global `/sys/devices/system/cpu/cpufreq/boost` at `1` while
     lowering `policy->cpuinfo.max_freq` to CPPC `nominal_freq` (`2401000` kHz
     on AMD Ryzen (Dragon Range)). Additionally, in kernel `7.3.6`
     `drivers/acpi/processor_thermal.c` (`cpufreq_set_cur_state`), updating
     passive cooling back to `cur_state = 0` (including on suspend/resume while
     `power-saver` is active) writes `(policy->cpuinfo.max_freq * 100) / 100`
     to `&pr->thermal_req` (`FREQ_QOS_MAX`) instead of
     `FREQ_QOS_MAX_DEFAULT_VALUE` (`0x7fffffff`), leaving `pr->thermal_req`
     latched at `2401000` kHz even after `Performance` restores
     `cpuinfo_max_freq = 5386028` and `boost = 1`. `ctron` now reconciles
     global + per-policy `boost` (`hw_cpu_boost_read_live()` /
     `ctrl_set_cpu_boost()`), reads `amd_pstate_max_freq` so `cpu_mhz_max` is
     known even when launched under `Quiet`, and automatically refreshes
     `/sys/devices/system/cpu/cpuN/firmware_node/thermal_cooling/cur_state`
     with `"0"` whenever `cur_state` is already `0` and `scaling_max_freq` is
     clamped below `min(requested, cpuinfo_max_freq)` (never overriding active
     passive throttling `cur_state > 0`).
  - **Quick diagnosis:**
    `head -n 1 /sys/devices/system/cpu/cpufreq/boost /sys/devices/system/cpu/cpu0/cpufreq/{boost,cpuinfo_max_freq,scaling_max_freq,scaling_governor,energy_performance_available_preferences} /sys/class/thermal/cooling_device1/cur_state`
  - **Manual recovery** (equivalent to `ctron --freq 5386`):
    `echo 0 | sudo tee /sys/devices/system/cpu/cpu*/firmware_node/thermal_cooling/cur_state`
- **`asusctl fan-curve --default` is a footgun (probed 2026-10-18)**:
  it installs asusd's GENERIC fallback curves — every profile comes
  back `enabled: false` and quiet gains a 255 °C sentinel point — not
  the OEM factory curve. The pre-existing `fan_curves.ron` (seeded
  from the EC at asusd's first init) is the better factory reference;
  do not reset it expecting factory behaviour.
- **ASUS EC couples CPU + GPU custom fan mode globally (ASUS TUF A16
  `FA608PP`, kernel `7.3.8`, live-probed 2026-12-24)**: Linux `asus-wmi`
  exposes `pwm1_enable` and `pwm2_enable` separately, but the ASUS EC has
  only one global custom-fan mode switch. Writing `pwm1_enable = 2` (CPU
  auto) re-writes `throttle_thermal_policy` and puts **both** fans back on
  factory auto — even if `pwm2_enable` still reads `1` (verified live:
  with `pwm1_enable=2, pwm2_enable=1` and GPU at `78%` or `0%`, `fan2`
  stayed at `2400–2500 RPM` factory auto). Conversely, `pwm1_enable = 1,
  pwm2_enable = 2` still runs the EC's custom table on `fan2` (`0 RPM` at
  `0%`, `5100 RPM` at `78%`). The `2 Fans` TUI therefore toggles CPU + GPU
  custom mode together (`o` / `Custom ON/OFF`) and flags any externally
  created mixed state honestly; to keep CPU on a stock curve while running
  a custom GPU curve, keep Custom ON for both and load the profile's
  Factory Ref onto CPU only via `m` Presets.
- **KDE M4 / Armoury Crate key (ASUS TUF A-series, verified 2026-10-03)**: the key
  emits scancode `0x26` → `KEY_PROG3` → XKB keysym `XF86Launch3`, so the
  KDE shortcut picker shows it as **"Launch (3)"**. Bind it to ctron via
  System Settings → Keyboard → Shortcuts → Add New → Command or Script
  (e.g. `konsole -e ctron`), then press the key. If the picker refuses,
  read the real code with `sudo evtest /dev/input/event11` ("Asus WMI
  hotkeys"); note that XKB keycodes are the Linux input code **+ 8**
  (`KEY_PROG3` = 202 → `<I210>`). Bound keys are consumed by kwin —
  `kitty +kitten show_key` and friends never see them, which is normal.
  Verified live 2026-10-11 after re-login. Use `ctron-toggle`
  (`make install` puts it in `~/.local/bin`) as the command: a desktop
  shortcut only spawns, so a bare `konsole -e ctron` opened a new
  window per key press; the toggle closes the running ctron instead.
- **CPU PPT watt & Tctl limits (ASUS TUF A-series, updated 2026-12-24)**: the legacy nb-wmi
  `ppt_*` nodes accept writes (readback echoes them) but the SMU
  ignores them under load, and `asus-armoury` reports `ENODEV`. When the
  `ryzen_smu` DKMS module is loaded (`/sys/kernel/ryzen_smu_drv/`), ctron
  writes SPL, SPPT, FPPT and `--cpu-temp` (`THM_LIMIT_CORE`, 60–95 °C)
  **natively** through the kernel's `amd_smu_mutex`-protected MP1 mailbox
  (`smu_args` + `mp1_smu_cmd`, plus `rsmu_cmd 0x31` STAPM fallback on
  monolithic Zen 2–5 and `0xFC` busy retry), resolved by hardware-fixed
  CPUID `family`/`model` (with `codename`/`mp1_if_version` fallback), and
  verifies every write by reading back `/sys/kernel/ryzen_smu_drv/pm_table`
  (8 KiB buffer covering Dragon Range `0x00540208`, Fire Range `0x0062xxxx`,
  Rembrandt, Phoenix/Hawk Point, Krackan, Renoir, Cezanne, Strix Point, and
  Strix Halo) — no `ryzenadj` binary or `/dev/mem` access required. `ryzenadj`
  is kept only as an optional fallback when `ryzen_smu` is not loaded. SMU
  limits are still volatile across reboot, suspend and platform-profile
  transitions (`1 Power` and `.ctr` applies write platform profiles → fan
  curves first and wait ≥ 3000 ms on `ryzen_smu`/`ryzenadj` [1000 ms on
  armoury/RAPL] after a profile transition — measured live on Dragon Range
  where the EC flushes its stock profile power table at ~0.6 s and again
  around ~1.5 s after a `platform_profile` write — before writing PL/SMU
  limits). Optional least-privilege hardening: install `contrib/ctron-ppt` at
  `/usr/local/bin/ctron-ppt` + sudoers `NOPASSWD: /usr/local/bin/ctron-ppt`
  (see `SECURITY.md §4.3`).
- **Direct TUF keyboard RGB & `asus-armoury` `panel_overdrive` (ASUS TUF A16 FA608PP, live-verified 2026-12-24)**:
  on newer TUF boards unlisted in `asusd`'s `aura_support.ron`, `asusd`
  artificially clamps `SupportedBasicModes` to `static only`; ctron writes
  universal TUF modes (`static`, `breathe`, `rainbow-cycle`, `pulse`)
  directly to `/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode` (kernel
  default mode `0222`, zero sudo, zero `asusd`). Panel overdrive also
  migrated from `asus-nb-wmi/panel_od` to
  `asus-armoury/attributes/panel_overdrive/current_value` on kernel 7.x;
  ctron probes armoury first (`panel_overdrive` / `panel_od`,
  `nv_dynamic_boost`, `nv_temp_target`, `ppt_pl3_fppt` / `ppt_fppt`) and
  falls back to `asus-nb-wmi` on `ENODEV`.
- **GPU clock lock (ASUS TUF A-series, updated 2026-12-24)**: laptop GPU power
  limits are locked (`power.limit` reads `[N/A]`) and the nb-wmi
  `nv_dynamic_boost` / `nv_temp_target` rows apply without any
  observable effect on this machine. The working lever is the core
  clock cap: `nvidia-smi -lgc 0,<mhz>` (reset `-rgc`), which caps boost
  at `<mhz>` under load while letting the GPU drop back to idle P8
  (e.g. 180 MHz on RTX 5070 / driver `620.85.02`, vs `<mhz>,<mhz>` pinning
  idle at P5/1492 MHz). On modern drivers the applications-clocks queries
  are deprecated and no event-reason bit marks the lock, so ctron verifies
  by sampling `clocks.current.graphics` (every sample must stay at or below
  the cap). Needs a sudoers rule for the real path
  (`/usr/sbin/nvidia-smi`); the persistence-mode warning is cosmetic.
- **CCD disable vs CPU boost ceilings (ASUS TUF A-series, measured 2026-10-06)**:
  under full GPU load (114 W) the CPU boost ceiling oscillates on its
  own — firmware CPPC management (Dynamic Boost power shift + shared
  heatsink; sawtooth ~4.3-5.4 GHz with the package temp pinned at the
  ~95 °C soft limit). Runtime CPU offlining does NOT change that
  policy: with CCD2 offlined via /sys the machine clamped to the
  nominal 2500 MHz at 95 °C — worse than 16 cores. Disabling the CCD
  in BIOS does: with the true 8-core topology the SMU re-budgets
  power (CPU package power observed dropping ~80 -> 45-60 W) and the
  ceiling holds 5386 MHz ~80-85 % of the time, dips shallow and
  recovering within seconds. Practical: 8C/16T single-CCD (no
  cross-CCD latency) is a sensible gaming configuration, but
  scripting runtime offlining is NOT a substitute — a BIOS change +
  reboot is required. Snapshots (`.ctr`) store CPU ceilings in three
  tiers (`freq`, `freq = group <tok>`, physical-core `freq = core <cpu-id>`)
  with a `# topo: <t>/<c>/<groups>` header: aggregate and `group` rules
  carry across symmetric/asymmetric BIOS core trims (`8+8` → `6+6`,
  `6+4`, `5+5`), while `8+0` rejects an absent `ccd1` and `# topo:`
  rejects shifted per-core IDs before any write begins.

- **Telemetry sensor map (the 't' screen)** — every source is
  read-only sysfs/procfs except nvidia-smi (one query, 2 s cache);
  absent sensors print `--`, never a guess:
  - **CPU**: on AMD, k10temp `temp1` (Tctl) + `Tccd` sensors (`temp2..temp10`,
    accepted only when their label files match `Tccd1`–`Tccd8`, 0.1 °C
    precision); on Intel, `coretemp` `Package id 0` + `temp*_crit` (`TjMax`)
    + `temp*_max` and rootless per-core temps matched strictly against raw
    `topology/core_id` (`core_sysfs_id[]`), plus optional opt-in `intel-rapl`
    `energy_uj` package/core/uncore watts (`0400` root-only by default per
    CVE-2020-8694 — latched honestly to `--` without ever calling `sudo`);
    optional rootless **per-core temperatures, per-core power, and separated
    CPU/SoC rails** on AMD when the out-of-tree `ryzen_smu` DKMS module is
    loaded
    (`/sys/kernel/ryzen_smu_drv/pm_table`, mode 0444, strictly
    version-gated — `0x00540208`: `0x000`/`0x008`/`0x010` live `SPL`/`FPPT`/`SPPT`
    limits, `0x028` `THM_LIMIT_CORE` Tctl ceiling, `0x050` `VDDCR_VDD` direct
    CPU rail W (cores + L3/uncore), `0x054` `VDDCR_SOC` SoC/iGPU W, `0x058`
    `VDDCR_MISC` I/O-die misc W (`0x054..0x064` total `IOD / SOC` = `SOCKET_POWER
    - VDDCR_VDD`), `0x068` `SOCKET_POWER` package W, `0x0bc`/`0x0d0`
    `VDDCR_VDD`/`VDDCR_SOC` rail voltages, `0x4a8` `CORE_POWER[16]` (sum = `CPU CORES`), `0x4e8` `CORE_VOLTAGE[16]`, `0x528` `CORE_TEMP[16]`,
    all live-verified on ASUS TUF A-series (Dragon Range) via
    core-pinned load tests; unsupported versions or absent module omit
    the `TEMP`/`PWR`/`VOLT` columns and rail rows honestly); per-core ceilings from
    cpufreq `scaling_max_freq`; per-core NOW utilisation from
    `/proc/stat` jiffy deltas (busy = user+nice+system+irq+softirq+
    steal, the SMT pair merged by max — the total delta is itself
    the clock, no wall time involved) and the live per-core clock
    from amd-pstate `cpuinfo_avg_freq` with a `scaling_cur_freq`
    fallback (both nodes were observed to briefly vanish after
    policy transitions — an unknown tick reads `--`). The `avg`
    series is the mean of the same per-core utilisations (unknown
    cores skipped), `busiest` the max — one number each, the
    per-core table stays a now-snapshot.
  - **Thermal & Cooling (`THERMAL 7`)**: asus hwmon `fan1/2_input` RPM
    (0 is honest — the EC stops the GPU fan at idle on many machines),
    `acpitz` platform thermal zone (`temp1_input`), whole-machine thermal
    bars across CPU/CCD/GPU/iGPU/RAM/NVMe/ACPI, and a read-only preview of
    the active 8-point CPU/GPU fan curves highlighting the current
    temperature bracket.
  - **dGPU** (nvidia-smi, one 2 s cached query + one-shot init query):
    fractional core temperature (`0.1 °C`), thermal headroom to target
    (`temperature.gpu.tlimit`), board power draw & enforced TGP cap
    (`enforced.power.limit`, plus base/max TGP limits at init), graphics /
    VRAM / video clocks (`clocks.current.{graphics,memory,video}` + max
    clocks), SM / VRAM bus / NVENC / NVDEC utilisations, VRAM used/total,
    PCIe link gen & width (current/max), pstate, driver/VBIOS/model identity,
    and the ten named `clocks_event_reasons.*` flags — pausing automatically
    with an explicit `suspended (D3cold)` notice whenever PCI
    `runtime_status` is suspended so a sleeping dGPU is never woken. Traps:
    the dashed names printed by `--help` are NOT valid query fields
    (underscores only); `clocks_event_reasons.active` returns a hex bitmask
    on current drivers, so the self-labeled Active/Not Active fields are
    parsed instead; one unknown field rejects the WHOLE query — ctron
    latches down a 3-tier ladder (26-field full → 23-field compat without
    NVENC/NVDEC/tlimit → 6-field basic) so older drivers never go dark.
  - **iGPU**: on Intel, PCI-`0x8086`-verified DRM `i915` (`gt_act_freq_mhz`
    / `gt/gt0/rps_act_freq_mhz`) and `xe` (`device/tile0/gt0/freq0/act_freq`
    plus optional `xe` hwmon temp/power) read live GT clock without touching
    NVIDIA `0x10de` cards (unavailable busy % / UMA VRAM stay `--`). On AMD
    (`amdgpu` hwmon): temperature, clock, `power1_input` =
    **SoC PPT — the whole-APU package (CPU + iGPU)**, not an
    iGPU-only rail; vddgfx/vddnb millivolts. DRM device adds
    `gpu_busy_percent` (`GFX util`), `vcn_busy_percent` (`VCN util`,
    hardware video decode/encode), 64-bit `mem_info_vram_{used,total}`
    (dedicated UMA carve-out) and `mem_info_gtt_{used,total}` (shared
    system RAM), active `pp_dpm_{sclk,mclk,socclk,vclk,dclk}` clocks,
    `power_dpm_force_performance_level`, `power_state`, and
    `vbios_version` (all omitted cleanly with `no AMD iGPU detected`
    on iGPU-less CPUs).
    `gpu_metrics`: **no live per-rail power exists in this blob on Dragon
    Range** — the CPU blocks are permanently 0xFF and the u32@28
    field once shipped as "gfx rail watts" is actually gfx
    **ACTIVITY in hundredths of a percent** (disproved live
    2026-10-29: tight-pair sampling against `gpu_busy_percent`
    matched 18/22 exactly, 11/12 within 5 points under load, and
    the "10.00 W ceiling" was 100% utilisation — user caught the
    0 W-while-working contradiction). In addition, `amdgpu`
    `power1_input` reads `CurrentSocketPower` (`gpu_metrics` u16@40)
    as a **16-bit unsigned milliwatt integer** (`0..65535 mW`), so on
    Raphael / Dragon Range (`1002:164E`) it wraps modulo `65.536 W`
    whenever package power exceeds `65.535 W` (verified live
    2026-12-07: at `75 W` sustained `SOCKET_POWER`, `power1_input`
    wrapped to `0.28–65.44 W` and capped at `65.53 W` while `VDDCR_VDD`
    exceeded `65 W`). So without out-of-tree `ryzen_smu`, `power1_input`
    is the only stock rootless APU watt (accurate below `65.5 W`; RAPL
    `energy_uj` is 0400 root-only and the kernel 6.14+ per-core
    `power_core` perf PMU sits behind `perf_event_paranoid`); when
    `ryzen_smu` is loaded on a verified PM table (`0x00540208`), ctron
    uses its 32-bit float `SOCKET_POWER` (`0x068`) for `APU PPT`
    (telemetry + `--csv`) alongside `VDDCR_VDD` (CPU cores),
    `VDDCR_SOC` (SoC + iGPU) and per-core `CORE_POWER` in the expanded
    CPU view.
  - **RAM**: `/proc/meminfo` capacity & breakdown (active used, page
    cache, slab, shmem, buffers, dirty), optional `/sys/block/zram0`
    compression ratio & active `[algo]` (`mm_stat`, `comp_algorithm`,
    `disksize`), plus `spd5118` module temperatures (`0.1 °C`),
    `temp1_max`/`temp1_crit` limits, and kernel `max_alarm` flag (modules
    over limit mark `!>55`; the temp series tracks the hottest module, the
    detail page lists both). Swap used comes from `SwapTotal`-`SwapFree`.
  - **Storage**: NVMe composite (`temp1`, `0.1 °C`), Sensor 1/2 (`temp2/3`),
    thermal limits (`temp1_max`/`temp1_crit`), drive model, capacity, and
    active block I/O scheduler (`device/model`, `nvme*n*/size`,
    `queue/scheduler`); `/` usage via statvfs, aligned per-mount usage
    bars from `/proc/self/mounts` (whole-disk mounts only, btrfs
    subvolumes deduped with a note, `df`-basis Use%), and whole-disk
    throughput + cumulative read/write totals from `/proc/diskstats`.
  - **NET**: `/sys/class/net/*/statistics` for physical + wifi
    interfaces only (lo, veth*, docker*, br-*, virbr*, tap*, tun*,
    wg*, tailscale* excluded) with MTU, ethernet link speed (`speed` Mbps),
    rx/tx errors & dropped packets, and byte-counter delta rates. Wifi
    link quality comes from `/proc/net/wireless` (mac80211 0-70 scale,
    shown as %; negative dBm only).
  - **PSI** (pressure stall info): `/proc/pressure/{cpu,memory,io}`
    — rootless, kernel-computed (needs CONFIG_PSI; absent kernel
    support reads honest `--`). ctron charts the **`some` avg10** of
    each: the share of the last 10 s in which at least one task was
    stalled on that resource. This is the signal utilisation cannot
    show — a runqueue full of IO-waiters reads 0 % CPU busy while
    tasks starve. Values live below a few % on a healthy machine
    (idle desktop here: CPU/memory 0.00, IO ~3 %); there are no
    invented alarm thresholds — the number itself is the signal.
  - **Power**: battery %/status/voltage/current, Wh energy capacity &
    health from `energy_*` (or `charge_* × voltage_min_design`), ETA when
    charging/discharging (`|draw| >= 0.2 W`), whole-system silicon draw
    (`APU PPT + dGPU`), and per-port USB-C PD from ucsi `type=USB`
    sources — checking `online` so unplugged ports carrying a stale
    5 V/3 A descriptor (`online=0`) never report phantom watts.

## Türkçe

ctron dört ayrı katmana dayanır; bu yüzden donanım desteği **hepten
değil, satır satır** belirlenir:

1. **ASUS WMI yığını** (`asus-nb-wmi` / `asus-armoury`) — fan
   eğrileri, PPT, NV boost/sıcaklık, panel overdrive, klavye:
   ctron'un kalbi, yalnızca ASUS'ta var.
2. **CPU tarafı** (AMD'de `k10temp` + `amd-pstate`; Intel'de `coretemp` + `intel_pstate` + `intel-rapl` + `TCC Offset`).
3. **NVIDIA sürücüsü** (`nvidia-smi`) — dGPU telemetrisi ve saat kilidi.
4. **Masaüstü yığını** — yenileme hızı için KDE Wayland / Hyprland,
   yetkili yazımlar için şifresiz `sudo -n`.

| Cihaz sınıfı | Beklenen durum | Neden |
|---|---|---|
| ASUS TUF A-series (dual-CCD Ryzen + NVIDIA, Arch-based) | ✅ Tam — **7.2**, **7.3** ve **6.18-lts** kernel'lerde doğrulandı | Her şey var: armoury limitleri, fan eğrileri, EPP, k10temp, nvidia-smi, `sudo -n`. 6.18.52-cachyos-lts üzerinde (2026-09-28) uçtan uca yeniden doğrulandı: derleme 0 uyarı, `make test` + `make tuitest` yeşil, canlı durum tam (amd-pstate tavanı 5353/5386 MHz, custom-curve hwmon, fan yazma doğrulaması, KDE Hz). 7.3.1-cachyos üzerinde (2026-11-19) yeniden doğrulandı: derleme 0 uyarı, `make test` + `make tuitest` yeşil, canlı durum + doctor tam. Tek tuhaflık: Quiet platform profili cpuinfo tavanını 2401 MHz'e kilitliyor (kernel davranışı, ctron hatası değil). |
| ASUS TUF A-series (single-CCD Ryzen + NVIDIA, NixOS, Hyprland 0.55) | ✅ Tam, iki istisna — doğrulandı | `asus-armoury` yok → PPT limitleri jenerik 120/135/150 W tavana düşer, PPT okuması sık bayatlar (`--`); geri kalanı birebir aynı çalışır. |
| ASUS ROG / Zephyrus (AMD + NVIDIA, güncel kernel) | 🟡 Çalışması beklenir — test edilmedi | Aynı ASUS WMI yığını; kapsam TUF ama yazılım katmanı birebir aynı. |
| ASUS + Intel CPU (TUF F15, F16, Dash F15, Core & Core Ultra) | 🟡 Tam özellik seti uygulandı — hermetik mock doğrulamalı; gerçek Intel laptop saha kontrolü bekliyor | Fan eğrileri, platform profili, panel OD, klavye ve 2-limit `asus-armoury` ASUS WMI'den gelir. CPU tarafında mainline `coretemp` (Paket + `core_id` per-core + `TjMax`), `intel_pstate/no_turbo` boost, EPP (`default` + governor kilidi açma), birleşik hibrit `P`/`E`/`LP-E` tavanları, `intel-rapl` powercap PL1/PL2 (MSR + MMIO ikili geri okuma & `thermald` uyarısı), opt-in `energy_uj` watt telemetrisi (`0400` CVE-2020-8694 uyumlu), mainline `TCC Offset` `--cpu-temp` (ham `/dev/cpu/*/msr` yok) ve `i915`/`xe` iGPU GT saati çalışır. Raptor Lake (`6P+8E`) ve Core Ultra (`6P+8E+2L`) `CTRON_SYSFS_ROOT` mock'larında doğrulandı; §12 gerçek makine saha doğrulaması bekleniyor. |
| ASUS iGPU-only (Vivobook / Zenbook, dGPU'suz) | 🟡 Daraltılmış | NV boost/sıcaklık `--`, GPU sıcaklığı `--`, panel OD çoğu modelde yok; çok sayıda Vivobook'ta fan eğrisi WMI'sı hiç yok. Kalan: EPP, frekans limiti, batarya limiti, (varsa) platform profili. |
| ASUS + eski kernel (≲ 6.1) | 🟡 Özellik kaybı | `fan_curve_cpu/gpu`, `nv_dynamic_boost`, `nv_temp_target` ve EPP (`amd-pstate-epp`) attr'ları kernel sürümüne bağlı; ctron bunları dürüstçe `--` / FAILED olarak raporlar, asla uydurmaz. |
| ASUS olmayan laptop (Lenovo / HP / Dell…) | 🔴 Kapsam dışı, çoğu ölü | ASUS WMI yığını bütünüyle yok: fan eğrileri, PPT, aura, klavye yok. Kalan: EPP, cpufreq limiti, k10temp (AMD ise), batarya limiti (`charge_control_end_threshold` geneldir). Platform profili yazımları genelde başarısız — `quiet` çoğu OEM'de yok. |
| NVIDIA dGPU yok (her marka, AMD dGPU dahil) | 🔴 GPU satırları ölü | `nvidia-smi` ve ASUS NV WMI attr'ları NVIDIA dGPU ister. |
| GNOME Wayland / X11 (her donanım) | 🔴 Hz kontrolü yok | Yenileme hızı için KDE Wayland (kscreen-doctor) ya da Hyprland gerekir; GNOME Wayland ve X11 backend'i yok. Geri kalan her şey ekrandan bağımsızdır. |

Notlar:

- **Sessiz değil, dürüst düşer.** Olmayan bir arayüz ya `--` gösterir
  (okuma) ya da log'a `FAILED (needs root; no passwordless sudo)`
  yazar (yazım). ctron'da uydurma veri yoktur.
- **En yaygın kırılma nedeni sudo'dur.** asusctl'siz makinelerde her
  yazım `sudo -n`'e düşer; standart Ubuntu / Fedora / NixOS kurulumunda
  yazım tarafı topluca başarısız olurken okumalar çalışmayı sürdürür.
- **İki doğrulanmış makine bilinçli olarak birbirinden farklı**: ASUS TUF A-series
  "her şey + armoury limitleri", ASUS TUF A-series (Hyprland) "her şey ama jenerik PPT
  tavanı + bayat okuma" profili çizer. Aradaki fark tam olarak
  kernel / asus-armoury farkıdır.
- **`amd-pstate-epp` + `power-profiles-daemon` + kernel `7.3.6` `processor_thermal`
  etkileşimleri (ASUS TUF A-series, kernel `7.3.6-3-cachyos`, `power-profiles-daemon 0.30`,
  2026-12-02/03 teşhis ve çözümü)**: `asusd` ile aynı anda `power-profiles-daemon`
  çalıştığında (`CpuDriver: amd_pstate`, `amd_pstate/status = active`), iki
  ayrı mekanizma EPP yazımlarını ve CPU frekans tavanını kilitleyebilir:
  1. **EPP'nin `performance`'a kilitlenmesi (`-EBUSY`):** `performance`
     (`Turbo`) profiline geçildiğinde `power-profiles-daemon`,
     `/sys/devices/system/cpu/cpufreq/policyN/scaling_governor` dosyalarına
     `"performance"` yazar. `drivers/cpufreq/amd-pstate.c`
     (`store_energy_performance_preference`) bu politikada
     `energy_performance_available_preferences` listesini yalnız `performance`
     ile sınırlar ve diğer tüm EPP değerlerine root ile bile `-EBUSY` döndürür.
     `ctrl_set_epp()` artık `amd-pstate-epp` / `intel_pstate` üzerinde
     `performance` dışı bir EPP yazmadan önce `scaling_governor`'ı otomatik
     olarak `"powersave"` yapar ve tüm çekirdeklerde geri okumayla doğrular.
  2. **CPU tavanının `2401 MHz`'te (`nominal_freq`) takılı kalması:**
     `power-saver` (`Quiet`) profilinde `power-profiles-daemon`, global
     `/sys/devices/system/cpu/cpufreq/boost`'a dokunmadan çekirdek bazlı
     `/sys/devices/system/cpu/cpufreq/policyN/boost` (`store_local_boost`)
     dosyalarına `0` yazar ve `policy->cpuinfo.max_freq` değerini CPPC
     `nominal_freq`'e (`2401000` kHz) indirir. Ek olarak kernel `7.3.6`
     `drivers/acpi/processor_thermal.c` (`cpufreq_set_cur_state`), pasif
     soğutma `cur_state = 0`'a döndüğünde (`power-saver` altındayken uyku/uyanma
     dahil) `&pr->thermal_req` (`FREQ_QOS_MAX`) kısıtına `0x7fffffff` yerine o
     anki `policy->cpuinfo.max_freq` (`2401000`) değerini yazar ve `Performance`
     profiline dönülse bile `2401 MHz` kilidi kalır. `ctron` artık global +
     çekirdek bazlı `boost` düğümlerini birlikte okur/yazar, `Quiet` altında
     açılsa bile gerçek donanım tavanını `amd_pstate_max_freq` üzerinden bilir
     ve `cur_state == 0` iken `scaling_max_freq < min(istenen, cpuinfo_max_freq)`
     algıladığında `/sys/devices/system/cpu/cpuN/firmware_node/thermal_cooling/cur_state`
     dosyalarına `"0"` yazarak kilidi otomatik açar (`cur_state > 0` aktif
     termal kısıtlamaya asla dokunmaz).
  - **Hızlı teşhis komutu:**
    `head -n 1 /sys/devices/system/cpu/cpufreq/boost /sys/devices/system/cpu/cpu0/cpufreq/{boost,cpuinfo_max_freq,scaling_max_freq,scaling_governor,energy_performance_available_preferences} /sys/class/thermal/cooling_device1/cur_state`
  - **Manuel kurtarma** (`ctron --freq 5386` ile eşdeğer):
    `echo 0 | sudo tee /sys/devices/system/cpu/cpu*/firmware_node/thermal_cooling/cur_state`
- **`asusctl fan-curve --default` bir tuzak (2026-10-18'de denendi)**:
  asusd'nin GENERIC yedek eğrilerini kurar — her profil `enabled:
  false` döner, quiet'e 255 °C sentinel noktası girer — OEM fabrika
  eğrisini değil. Önceden var olan `fan_curves.ron` (asusd ilk açılışta
  EC'den aldığı değerler) daha iyi fabrika referansı; fabrika davranışı
  bekleyerek sıfırlamayın.
- **ASUS EC özel fan modunu CPU + GPU için tek anahtarda birleştirir
  (ASUS TUF A16 `FA608PP`, kernel `7.3.8`, 2026-12-24 canlı ölçüldü)**:
  Linux `asus-wmi` `pwm1_enable` ve `pwm2_enable` düğümlerini ayrı
  gösterse de ASUS EC'de yalnızca tek bir genel özel-fan anahtarı vardır.
  `pwm1_enable = 2` (CPU auto) yazımı `throttle_thermal_policy` üzerinden
  **iki fanı birden** fabrika otomatik moduna döndürür — `pwm2_enable`
  hâlâ `1` okusa bile (canlı doğrulandı: `pwm1_enable=2, pwm2_enable=1`
  durumunda GPU `%78` veya `%0` iken `fan2` `2400–2500 RPM` fabrika
  hızında kaldı). Tersine `pwm1_enable = 1, pwm2_enable = 2` iken EC
  `fan2` için de özel tabloyu çalıştırır (`%0`'da `0 RPM`, `%78`'de
  `5100 RPM`). Bu yüzden `2 Fans` ekranı `o` / `Custom ON/OFF` ile CPU +
  GPU'yu birlikte değiştirir ve dışarıdan oluşmuş ayrık durumu dürüstçe
  uyarır; CPU fabrika eğrisinde kalırken GPU'ya özel eğri vermek için
  Custom ON açık tutup `m` Presets içinden yalnız CPU'ya Factory Ref
  yükleyip `w` ile yazın.
- **KDE M4 / Armoury Crate tuşu (ASUS TUF A-series, 2026-10-03'te doğrulandı)**:
  tuş `0x26` tarama kodu → `KEY_PROG3` → XKB `XF86Launch3` yollar; KDE
  kısayol seçicisinde **"Launch (3)"** olarak görünür. ctron'a
  bağlamak için: Sistem Ayarları → Klavye → Kısayollar → Yeni ekle →
  Komut veya betik (örn. `konsole -e ctron`), ardından tuşa bas.
  Seçici yakalamazsa gerçek kodu `sudo evtest /dev/input/event11`
  ("Asus WMI hotkeys") ile oku; XKB tuş kodu Linux input kodunun
  **8 fazlasıdır** (`KEY_PROG3` = 202 → `<I210>`) — bu tuzağa dikkat.
  Bağlanan tuşları kwin yakar; `kitty +kitten show_key` gibi araçlar
  göremez — bu normaldir. 2026-10-11'da re-login sonrası canlı
  doğrulandı. Komut olarak `ctron-toggle` kullan (`make install`
  `~/.local/bin`'e koyar): masaüstü kısayolu yalnızca süreç başlatır,
  çıplak `konsole -e ctron` her basışta yeni pencere açıyordu; toggle
  ayaktaki ctron'u kapatır.
- **CPU PPT watt ve Tctl limitleri (ASUS TUF A-series, 2026-12-24 güncellendi)**: eski
  nb-wmi `ppt_*` düğümleri yazımı kabul ediyor ama SMU yük altında yok sayıyor;
  `asus-armoury` ise `ENODEV` dönüyor. `ryzen_smu` DKMS modülü yüklüyken
  (`/sys/kernel/ryzen_smu_drv/`), ctron SPL, SPPT, FPPT ve `--cpu-temp`
  (`THM_LIMIT_CORE`, 60–95 °C) değerlerini çekirdeğin `amd_smu_mutex` korumalı
  MP1 posta kutusu üzerinden (`smu_args` + `mp1_smu_cmd`, monolitik Zen 2–5'te
  `rsmu_cmd 0x31` STAPM yedeği ve `0xFC` busy retry ile) donanım-sabit CPUID
  `family`/`model` tablosuyla (`codename`/`mp1_if_version` yedekli)
  **doğrudan** yazar ve `/sys/kernel/ryzen_smu_drv/pm_table` (8 KiB tampon:
  Dragon Range `0x00540208`, Fire Range `0x0062xxxx`, Rembrandt, Phoenix/Hawk
  Point, Krackan, Renoir, Cezanne, Strix Point, Strix Halo) üzerinden canlı
  geri okumayla doğrular — harici `ryzenadj` ikilisine veya `/dev/mem`
  erişimine gerek kalmaz. `ryzenadj` yalnızca `ryzen_smu` yüklü değilken
  isteğe bağlı yedek olarak tutulur. SMU limitleri reboot, suspend ve profil
  geçişlerinde yine uçucudur (`1 Power` ve `.ctr` uygulamaları önce platform
  profili → fan eğrilerini yazar ve Dragon Range'de EC'nin profil güç
  tablosunu `platform_profile` yazımından ~0,6 sn ve ~1,5 sn sonra iki kez
  yenilediği canlı ölçüldüğü için `ryzen_smu`/`ryzenadj`'de en az 3000 ms
  [armoury/RAPL'da 1000 ms] bekleyip PL/SMU limitlerini yazar). İsteğe bağlı
  en-az-yetki sarmalayıcısı için bkz. `contrib/ctron-ppt` ve `SECURITY.md §4.3`.
- **Doğrudan TUF klavye RGB ve `asus-armoury` `panel_overdrive` (ASUS TUF A16 FA608PP, 2026-12-24 canlı doğrulandı)**:
  `asusd`'nin `aura_support.ron` listesinde olmayan yeni TUF anakartlarda
  `asusd` `SupportedBasicModes`'ı yapay olarak `static only`'ye kısıtlar;
  ctron evrensel TUF modlarını (`static`, `breathe`, `rainbow-cycle`, `pulse`)
  doğrudan `/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode` düğümüne yazar
  (çekirdek varsayılanı `0222`, sıfır sudo, sıfır `asusd`). Panel overdrive
  da 7.x çekirdeklerde `asus-nb-wmi/panel_od`'den
  `asus-armoury/attributes/panel_overdrive/current_value`'ya taşındı; ctron
  önce `asus-armoury`'yi (`panel_overdrive`/`panel_od`, `nv_dynamic_boost`,
  `nv_temp_target`, `ppt_pl3_fppt`/`ppt_fppt`) dener, `ENODEV` durumunda
  `asus-nb-wmi`'ye düşer.
- **GPU saat kilidi (ASUS TUF A-series, 2026-12-24 güncellendi)**: laptop GPU
  watt limitleri kilitlidir (`power.limit` = `[N/A]`) ve nb-wmi
  `nv_dynamic_boost` / `nv_temp_target` satırları bu makinede
  gözlemlenebilir etki vermeden uygulanır. Çalışılan manivela çekirdek
  saati tavanıdır: `nvidia-smi -lgc 0,<mhz>` (sıfırlama `-rgc`) — yük
  altında çekirdeği `<mhz>` tavanında tutarken boşta P8'e inmesine izin
  verir (RTX 5070 / `620.85.02` sürücüsünde canlı doğrulandı: `0,1500`
  boşta `P8 / 180 MHz` kalırken eski `1500,1500` boşta `P5 / 1492 MHz`'e
  sabitliyordu). Güncel sürücülerde applications-clocks sorguları
  deprecated ve kilit için hiçbir event-reason biti yanmıyor; ctron
  bu yüzden `clocks.current.graphics` örnekleyerek doğrular (her
  örnek tavanın altında kalmalı). Gerçek yol için sudoers kuralı
  gerekir (`/usr/sbin/nvidia-smi`); persistence-mode uyarısı
  kozmetiktir.
- **CCD kapatma vs CPU boost tavanları (ASUS TUF A-series, 2026-10-06'da
  ölçüldü)**: tam GPU yükünde (114 W) CPU boost tavanı kendi kendine
  salınır — firmware CPPC yönetimi (Dynamic Boost güç aktarımı +
  paylaşımlı soğutucu; testere ~4,3-5,4 GHz, paket sıcaklığı ~95 °C
  yumuşak sınıra çakılı). Runtime çekirdek çevrimdışı bırakma bu
  politikayı DEĞİŞTİRMİYOR: CCD2'yi /sys üzerinden kapatınca makine
  nominal 2500 MHz'e 95 °C'de kilitlendi — 16 çekirdektekinden kötü.
  BIOS'tan CCD kapatmak değiştiriyor: gerçek 8-çekirdek topolojisiyle
  SMU gücü yeniden bütçeliyor (CPU paket gücü ~80 -> 45-60 W'a düştü
  gözlendi) ve tavan zamanın ~%80-85'inde 5386 MHz'de kalıyor;
  dalışlar sığ ve saniyeler içinde toparlıyor. Pratik: 8C/16T tek CCD
  (CCD'ler arası gecikme yok) oyun için makul bir yapı; runtime
  offline betiklemek yerine geçmez — BIOS değişikliği + reboot
  gerekir. Snapshot'lar (`.ctr`) CPU tavanlarını üç katmanda saklar
  (`freq`, `freq = group <tok>`, fiziksel çekirdek `freq = core <cpu-id>`)
  ve `# topo: <t>/<c>/<groups>` başlığı yazar: toplu ve `group`
  kuralları simetrik/asimetrik BIOS çekirdek kırpmalarında (`8+8` →
  `6+6`, `6+4`, `5+5`) doğrudan çalışırken, `8+0` olmayan `ccd1`'i ve
  `# topo:` kaymış per-core ID'leri yazım başlamadan reddeder.
- **Telemetri sensör haritası ('t' ekranı)** — nvidia-smi
  dışında (tek sorgu, 2 sn önbellek) her kaynak salt-okunur
  sysfs/procfs; olmayan sensör `--` basar, asla tahmin etmez:
  - **CPU**: AMD'de k10temp `temp1` (Tctl) + `Tccd` sensörleri (`temp2..temp10`,
    yalnızca etiket dosyaları `Tccd1`–`Tccd8` eşleşiyorsa kabul edilir,
    0.1 °C hassasiyet); Intel'de `coretemp` `Package id 0` + `temp*_crit`
    (`TjMax`) + `temp*_max` ve ham `topology/core_id` (`core_sysfs_id[]`)
    eşlemeli root'suz per-core sıcaklıklar + isteğe bağlı opt-in `intel-rapl`
    `energy_uj` paket/çekirdek/uncore watt okumaları (CVE-2020-8694 gereği
    varsayılan `0400` root-only — asla `sudo` çağırmadan dürüstçe `--`
    mandallanır); AMD'de isteğe bağlı, sudo'suz **çekirdek başına
    sıcaklık/güç ve ayrıştırılmış CPU/SoC güç rayları** — çekirdek dışı
    `ryzen_smu` DKMS modülü yüklüyse
    (`/sys/kernel/ryzen_smu_drv/pm_table`, 0444 izniyle, kesin sürüm
    kapılı — `0x00540208`: `0x000`/`0x008`/`0x010` canlı `SPL`/`FPPT`/`SPPT`
    limitleri, `0x028` `THM_LIMIT_CORE` Tctl tavanı, `0x050` `VDDCR_VDD` doğrudan
    CPU rayı W (çekirdek + L3/uncore), `0x054` `VDDCR_SOC` SoC/iGPU W, `0x058`
    `VDDCR_MISC` I/O-die misc W (`0x054..0x064` toplam `IOD / SOC` = `SOCKET_POWER
    - VDDCR_VDD`), `0x068` `SOCKET_POWER` toplam paket W, `0x0bc`/`0x0d0`
    `VDDCR_VDD`/`VDDCR_SOC` ray voltajları, `0x4a8` `CORE_POWER[16]` (toplam = `CPU CORES`), `0x4e8` `CORE_VOLTAGE[16]`, `0x528` `CORE_TEMP[16]`,
    tümü ASUS TUF A-series (Dragon Range) üzerinde çekirdek-sabitli
    yük testiyle canlı doğrulandı; desteklenmeyen sürümde veya modül
    yokken `TEMP`/`PWR`/`VOLT` sütunları ve ray satırları dürüstçe gizlenir);
    çekirdek başına tavanlar
    cpufreq `scaling_max_freq`'ten; çekirdek başına ANLIK kullanım
    `/proc/stat` jiffy delta'sından (busy = user+nice+system+irq+
    softirq+steal, SMT çifti maksimumla birleştirilir — total
    delta'sı kendisi saat olduğu için duvar saati gerekmez), canlı
    çekirdek saati amd-pstate `cpuinfo_avg_freq`'ten
    (`scaling_cur_freq` yedeğiyle; her iki düğümün politika
    geçişlerinden sonra kısa süre kaybolduğu gözlendi — bilinmeyen
    işareti dürüstçe `--` basar). `avg` serisi aynı çekirdek
    kullanımların ortalamasıdır (bilinmeyen çekirdek atlanır),
    `busiest` maksimumu — her biri tek sayı, çekirdek tablosu anlık
    kalır.
  - **Termal & Soğutma (`THERMAL 7`)**: asus hwmon `fan1/2_input` RPM
    (0 dürüst değerdir — birçok makinede EC, GPU fanını boşta durdurur),
    `acpitz` platform termal bölgesi (`temp1_input`), tüm makine için
    sıcaklık çubukları (CPU/CCD/GPU/iGPU/RAM/NVMe/ACPI) ve etkin
    8 noktalı CPU/GPU fan eğrilerinin salt-okunur önizlemesi (aktif
    sıcaklık basamağı vurgulanır).
  - **dGPU** (nvidia-smi, 2 sn önbellekli tek sorgu + açılışta tek sabit
    sorgu): ondalıklı çekirdek sıcaklığı (`0.1 °C`), termal tavana kalan
    pay (`temperature.gpu.tlimit`), kart güç tüketimi ve etkin TGP tavanı
    (`enforced.power.limit` + açılışta taban/maks TGP limitleri), grafik /
    VRAM / video saatleri (`clocks.current.{graphics,memory,video}` + maks
    saatler), SM / VRAM veriyolu / NVENC / NVDEC kullanımları, VRAM
    kullanılan/toplam, PCIe bağlantı nesli ve genişliği (anlık/maks),
    pstate, sürücü/VBIOS/model kimliği ve on adlandırılmış
    `clocks_event_reasons.*` bayrağı — PCI `runtime_status` `suspended`
    iken uyuyan dGPU'yu uyandırmamak için sorguyu otomatik durdurup açıkça
    `suspended (D3cold)` bildirir. Tuzaklar: `--help`'in yazdığı çizgili
    adlar GEÇERSİZ sorgu alanıdır (yalnız alt tire);
    `clocks_event_reasons.active` güncel sürücülerde hex bitmaska döner, bu
    yüzden kendi kendini etiketleyen Active/Not Active alanları ayrıştırılır;
    tek bilinmeyen alan TÜM sorguyu reddeder — ctron 3 kademeli kalıcı
    düşümle (26-alan tam → 23-alan uyumluluk → 6-alan temel) eski
    sürücülerde sıcaklığın kararmasını önler.
  - **iGPU**: Intel'de PCI `0x8086` doğrulamalı DRM `i915` (`gt_act_freq_mhz`
    / `gt/gt0/rps_act_freq_mhz`) ve `xe` (`device/tile0/gt0/freq0/act_freq`
    + isteğe bağlı `xe` hwmon sıcaklık/güç) NVIDIA `0x10de` kartlarına
    dokunmadan canlı GT saatini okur (sunulmayan busy % / UMA VRAM dürüstçe
    `--` kalır). AMD'de (`amdgpu` hwmon): sıcaklık, saat, `power1_input` = **SoC
    PPT — APU'nun TAM paketi (CPU + iGPU)**, yalnız iGPU rayı değil;
    vddgfx/vddnb milivoltları. DRM cihazı `gpu_busy_percent` (`GFX
    util`), `vcn_busy_percent` (`VCN util`, donanım video decode/encode),
    64-bit `mem_info_vram_{used,total}` (ayrılmış UMA VRAM) ve
    `mem_info_gtt_{used,total}` (paylaşımlı sistem RAM'i), etkin
    `pp_dpm_{sclk,mclk,socclk,vclk,dclk}` saatleri,
    `power_dpm_force_performance_level`, `power_state` ve
    `vbios_version` ekler (iGPU'suz işlemcilerde temizce
    `no AMD iGPU detected` gösterir). `gpu_metrics`: **bu
    blob'da Dragon Range'de canlı ray bazlı GÜÇ yoktur** — CPU blokları kalıcı
    0xFF ve bir ara "gfx ray watt'ı" olarak gösterilen u32@28 alanı
    aslında yüzde-yüzde-bir biriminde gfx **AKTİVİTESİDİR** (canlı
    çürütme 2026-10-29: `gpu_busy_percent` ile sıkı-eşleşmeli
    örneklemede 22'de 18'i birebir, yük altında 12'de 11'i ≤5 puan;
    "10.00 W tavanı" %100 kullanımmış — çalışırken 0 W çelişkisini
    kullanıcı yakaladı). Ayrıca `amdgpu` `power1_input`,
    `CurrentSocketPower` (`gpu_metrics` u16@40) alanını **16-bit işaretsiz
    miliwatt tamsayısı** (`0..65535 mW`) olarak okur; bu yüzden Raphael /
    Dragon Range (`1002:164E`) üzerinde paket gücü `65.535 W`'ı aştığında
    `65.536 W` modülünde sarar (canlı doğrulama 2026-12-07: `75 W` sürekli
    `SOCKET_POWER` altında `power1_input` `0.28–65.44 W` arasına sarıp
    `65.53 W`'ta tavan yaparken `VDDCR_VDD` `65 W`'ı geçti). Dolayısıyla
    çekirdek dışı `ryzen_smu` olmadan `power1_input` tek stok sudo'suz
    APU watt'ıdır (`65.5 W` altında doğru; RAPL `energy_uj` 0400
    root-only; çekirdek başına `power_core` perf PMU, kernel 6.14+,
    `perf_event_paranoid` ardında); doğrulanmış bir PM tablosuyla
    (`0x00540208`) `ryzen_smu` yüklüyken ctron `APU PPT` (telemetri +
    `--csv`) için 32-bit float `SOCKET_POWER` (`0x068`) değerini kullanır
    ve genişletilmiş CPU ekranında sudo'suz `VDDCR_VDD` (CPU çekirdekleri),
    `VDDCR_SOC` (SoC + iGPU) ile çekirdek başına `CORE_POWER` okur.
  - **RAM**: `/proc/meminfo` kapasite ve dökümü (aktif kullanılan, sayfa
    önbelleği, slab, shmem, buffers, dirty), varsa `/sys/block/zram0`
    sıkıştırma oranı ve etkin algoritması (`mm_stat`, `comp_algorithm`,
    `disksize`), ayrıca `spd5118` modül sıcaklıkları (`0.1 °C`),
    `temp1_max`/`temp1_crit` limitleri ve `max_alarm` bayrağı.
  - **Depolama**: NVMe bileşik (`temp1`, `0.1 °C`) + Sensor 1/2
    (`temp2/3`), termal limitler (`temp1_max`/`temp1_crit`), sürücü
    modeli, kapasitesi ve etkin I/O zamanlayıcısı (`device/model`,
    `nvme*n*/size`, `queue/scheduler`); statvfs ile `/` ve
    `/proc/self/mounts` için hizalı doluluk çubukları (`df` tabanlı
    Use%), `/proc/diskstats` canlı hız + açılıştan beri toplam okuma/yazma.
  - **NET**: `/sys/class/net/*/statistics` yalnız fiziksel + wifi
    arayüzler için (`lo`/`veth`/`docker`/`br-`/`vpn` hariç), MTU,
    ethernet hızı (`speed` Mbps), rx/tx hata ve düşen paket sayaçları,
    ve `/proc/net/wireless` wifi sinyal kalitesi.
  - **PSI** (pressure stall info): `/proc/pressure/{cpu,memory,io}`
    — sudo'suz, çekirdek hesaplar (CONFIG_PSI gerekir; olmayan
    çekirdekte dürüst `--`). ctron her birinin **`some` avg10**'unu
    çizer: son 10 saniyenin, o kaynakta en az bir görevin
    durakladığı payı. Kullanım sayaçlarının göremediği sinyal
    budur — IO bekleyen görevlerle dolu koşu kuyruğu %0 CPU busy
    okurken görevler aç kalır. Sağlıklı makinede değerler birkaç
    yüzdenin altındadır (bu boşta masaüstünde: CPU/bellek 0.00,
    IO ~%3); uydurma alarm eşikleri yok — sayının kendisi sinyaldir.
  - **Güç**: batarya %/durum/gerilim/akım, `energy_*` (veya
    `charge_* × voltage_min_design`) üzerinden Wh enerji ve sağlık
    çubukları, şarj/deşarj tahmini kalan süre (`|güç| >= 0.2 W`), toplam
    silikon tüketimi (`APU PPT + dGPU`) ve ucsi `type=USB` portları —
    `online` kontrolü sayesinde takılı olmayan (`online=0`) 5V/3A
    portların hayalet watt üretmesi engellenir.
