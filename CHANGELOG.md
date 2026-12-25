# Changelog

All notable changes to **ctron** are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and
Semantic Versioning.

*For the verbatim per-session engineering log from 2026-09 through 2026-11,
see [docs/history/changelog-2026-09-11.md](docs/history/changelog-2026-09-11.md).*

---

## [0.18.3] — 2026-12-25

### Fixed
- **Resilient `asusctl` timeout & honest failure-reason logging across all write paths (`src/util.{h,c}`, `src/control.{h,c,_power.c,_periph.c}`, `src/control_internal.h`):**
  - Added `ut_exec_argv_both_timeout()` and raised `ctrl_asusctl_exec_ex()`'s timeout ceiling from `3 s` to `10 s` (`CTRL_ASUSCTL_TIMEOUT_S = 10`) while keeping fast poll probes at `3 s`. Diagnosed live on ASUS TUF A-series while gaming with a Bluetooth Xbox Wireless Controller connected: `asusd` can stall for `6.0 s` (`2 × 3 s` kernel `HIDP GET_REPORT` timeouts) before handling a D-Bus `fan-curve` request, causing the old `3 s` timeout to kill `asusctl` mid-flight on every write.
  - Added pure `ctrl_asusctl_err_fmt()` and propagated exact `asusctl` failure reasons (`timed out (>10s)` or the first D-Bus/CLI error line) across `fan-curve`, `profile`, `asusd` auto-profile, `battery limit`/`oneshot`, `kbd`, `aura`, and `aura-power`.
- **Reset `fan_sysfs_dead` when switching write preference (`src/ui/panel_settings.c`):** changing `Write method` in `,` Preferences now clears any prior session sysfs lockout so switching back to `sysfs first` re-probes cleanly without restarting `ctron`.
- **Kernel 6.14+/7.x `platform-profile` group-write rule (`contrib/ctron.tmpfiles.conf`, `contrib/99-ctron.rules`):**
  - Added `/sys/class/platform-profile/platform-profile-*/profile` alongside legacy `/sys/firmware/acpi/platform_profile` so least-privilege `sysfs first` installs work rootlessly on kernels 6.14+/7.x as well.

### Added
- **Event Log (`L`) 64-entry ring, mouse scroll, clipboard copy (`y`) & file export (`s`) (`src/util.{h,c}`, `src/ui/{ui.c,ui_internal.h}`):**
  - Expanded `UT_LOG_ENTRIES` from `24` to `64`, enabled mouse wheel scrolling inside the `EVENT LOG` overlay, added RFC 4648 `ut_base64_encode()`, wired `y` to copy all logged lines to the clipboard (`wl-copy` / KDE Klipper `qdbus6` / `xclip` / `xsel` when live, plus terminal OSC 52 zero-dependency delivery), and wired `s` to save them atomically to `<config_dir>/event.log`.
- **`2 Fans` double-press `yy` curve copy (`src/ui/{editor_fan.c,ui.c,ui_internal.h}`):**
  - Pressing `y` once in `2 Fans` arms copy confirmation (`COPY ARMED: press y again to copy CPU → GPU · Esc cancels`, preventing accidental overwrites); confirming with a second `y` copies the active curve to the other fan(s) and pushes onto the `Ctrl+Z` undo stack.
- **`--doctor` rootless `sysfs write` diagnostics (`src/cli_status.c`):**
  - Added read-only `W_OK` probing across `fan`, `profile`, `cpufreq`, `battery`, and `panel_od` sysfs targets, surfaced as `sysfs write : ...` in `--doctor` and `"sysfs_write": {...}` in `--doctor --json` so users can immediately verify `99-ctron.rules` + `ctron` group membership.
  - Added unit, mock-sysfs, and PTY smoke coverage (`1727` unit/mock checks; `21/21` offline TUI smoke flows, `123` checks).

---

## [0.18.2] — 2026-12-25

### Fixed
- **Non-blocking `2 Fans` EC writes/reads, fail-fast `asusctl` & worker-thread cleanup (`src/ui/{editor_fan.c,ui.c,ui_internal.h}`, `src/control_periph.c`, `tests/test_sysfs_mock.c`):**
  - Moved all 5 `2 Fans` hardware actions (`w` Write, `o` Custom ON/OFF, `b` Read EC, `m → b` Fetch BIOS EC, legacy presets) off the UI thread onto the shared `apply_worker` (`APPLY_FAN_WRITE`..`APPLY_FAN_PRESET`), removing dead synchronous `ui_flash()`. Even if `asusd` or the ASUS EC pauses for seconds right after a power-profile switch, the TUI keeps rendering a live spinner + progress step + elapsed timer, caps `notcurses_get()` wait to `60 ms` while busy, and ignores duplicate keypresses instead of freezing or piling up writes.
  - Made `fan_write_asusctl()` fail fast on the first failed/timed-out `asusctl` call instead of burning 4–6 sequential 3–4 s timeouts (`16–24 s` stall) before falling back to direct sysfs, and short-circuited remaining `--data` restores in `fan_read_factory_asusctl()` on `asusd` error.
  - Fixed `finalize_apply()` in `ui.c` to trigger cleanly on `g_ui.apply_spawned && !busy` (closing a sub-millisecond completion race) and call `pthread_join()` immediately (fixing joinable worker thread stack leaks across repeated applies).

---

## [0.18.1] — 2026-12-25

### Fixed
- **Prevent TUI freeze on `Ctrl+Z` (`SIGSTOP`/`SIGTSTP`), abrupt exit on `Ctrl+C`, and XOFF freeze on `Ctrl+S` (`src/ui/ui.c`, `src/ui/editor_fan.c`, `src/ui/ui_internal.h`, `scripts/tui_smoke.py`):**
  - Called `notcurses_linesigs_disable(nc)` right after `notcurses_init()`, ignored `SIGTSTP` (`sigaction`, restored on exit), and cleared tty `IXON`/`ISIG`/`VSUSP` (`notcurses_stop()` restores original termios). Under terminals with Kitty keyboard protocol (Konsole, Kitty, WezTerm), `notcurses` with `linesigs` enabled synthesizes `raise(SIGSTOP)` on `CSI 122;5u` (`Ctrl+Z`) — which cannot be caught or ignored and permanently freezes `konsole -e ctron` — and `raise(SIGINT)` on `CSI 99;5u` (`Ctrl+C`).
  - Normalized `Ctrl+letter` chords in `dispatch_key()` so `Ctrl+C` never kills the TUI (`press q to quit`, honoring Rule 5), `Ctrl+Z` (`0x1a`) triggers a 24-step undo stack in `2 Fans` (nudges, exact T/P edits, add/delete, single-step drags, wheel, whole-curve shifts, Safe-floor clamps, and preset loads), and `Ctrl+S` (`0x13`) displays a non-destructive `w`/`s` hint instead of freezing terminal output.

---

## [0.18.0] — 2026-12-24

### Added
- **Adapter type (`charge_mode`) & `asusd.ron` conflict diagnostics (`src/hw.{h,c}`, `src/hw_internal.h`, `src/hw_sensors.c`, `src/hw_asusd.c`, `src/cli_status.c`, `src/ui/panel_power.c`):**
  - Probed `asus-armoury/attributes/charge_mode/current_value` (with `asus-nb-wmi/charge_mode` fallback) to distinguish `AC barrel` (`1`), `USB-C PD` (`2`), `AC + USB-C` (`3`), and `none` (`0`) across `--status` / `--status --json` (`battery.charge_mode`), `--doctor` / `--doctor --json`, and `1 Power` (flagging `· USB-C PD` on the profile row when running off USB-C PD).
  - Parsed `/etc/asusd/asusd.ron` in `hw_asusd_ron_conflicts()` for `platform_profile_linked_epp: true` and active `ac_profile_tunings` / `dc_profile_tunings` / `enable_ppt_group` overrides, surfacing an explicit `asusd hooks : WARNING: ...` diagnostic in `--doctor` and `asusd_linked_epp` / `asusd_ppt_group` in `--doctor --json` so users immediately see why `asusd` may fight manual EPP or PPT tweaks.
- **Coupled `PL1 <= PL2 <= PL3` stepping & SMU `PPT`/`Tctl` drift alerts (`src/control.h`, `src/control.c`, `src/control_power.c`, `src/ui/panel_workspace.c`, `src/ui/panel_power.c`):**
  - Added `ctrl_pl_order_from()` anchoring the edited rail (`PL1`, `PL2`, or `PL3`) so lowering `PL3` or `PL2` pulls lower rails down cleanly while raising `PL1` or `PL2` pushes higher rails up, keeping `PL1 <= PL2 <= PL3` invariant in both stepped and typed edits.
  - Added live SMU drift detection in `ws_fmt_val_mem_int()`: when live `pm_table` / `asus-armoury` PPT (`>= 2 W`) or `Tctl` (`>= 1 °C`) drifts away from the value `ctron` applied this boot (e.g. after AC/PD renegotiation or EC reset), `1 Power` surfaces `⚠drift (set ...)` cleanly (and clears remembered targets on intentional `ctrl_set_profile()` switches).
- **Toggleable fan thermal safety floor & BIOS/EC factory curve fetch (`src/fan.{h,c}`, `src/settings.{h,c}`, `src/control.h`, `src/control_periph.c`, `src/ui/editor_fan.c`, `src/ui/ui.c`):**
  - Added pure `fan_safe_min_pwm()` (`(temp - 70) * 1.2%` above 70 °C) and `fan_apply_safety_floor()`, wired to a clickable **`Safe: ON/OFF (f)`** button in `2 Fans` (persisted as `fan_safety_floor` in `settings.ini`, default `ON`), drawing a subtle `_` safety floor guide on the graph and clamping unsafe `> 70 °C` curve edits unless explicitly toggled `OFF`.
  - Added `ctrl_fan_read_factory()` / `ctrl_fan_read_factory_ex()` (`ut_write_file` direct `pwm1/2[/3]_enable = 3` → passwordless `asusctl --default` + custom `--data` restore + `--enable-fan-curves false` fallback → `sudo -n` fallback) and `ctrl_fan_disable_with_factory()`, wired to **`Custom OFF` (`o`)** and a direct **`Read EC (b)` / `EC (b)`** button in `2 Fans` (plus **`Fetch BIOS EC (b)`** in `m` `FAN PRESETS`). Real per-profile BIOS/EC factory curves (`Quiet`/`Balanced`/`Performance`) are cached separately from user custom curves and persisted model-keyed (`fan_fac_model` / `fan_fac_*`) in `settings.ini` (Rule 3: rejected on mismatched laptop models). While `Custom OFF`, `2 Fans` displays the active BIOS/EC factory curve (`ACTIVE: BIOS EC Factory`, live target `%`, WYSIWYG editing with `r` revert, and preserved custom curve restored on `Custom ON`); while `Custom ON`, the cached BIOS curve renders underneath as a dimmed `○` ghost reference, and `5 Telemetry → THERMAL` shows `[ec ]` active BIOS curves.
  - Added kernel 6.14+/7.x `/sys/class/platform-profile/platform-profile-0/{profile,choices}` fallback (`hw_platform_profile_path()`, `hw_read_platform_profile()`, `hw_read_platform_profile_choices()`) across `hw.c`, fast polling (`hw_sensors.c`), and `control.c`.
- **TUF keyboard RGB boot/awake/sleep power states (`src/hw.{h,c}`, `src/hw_asusd.c`, `src/control.h`, `src/control_periph.c`, `src/cmds.c`, `src/main.c`, `src/cli_status.c`, `src/ui/ui_internal.h`, `src/ui/panel_system.c`, `contrib/ctron.tmpfiles.conf`, `man/ctron.1`, `completions/`):**
  - Added `--aura-power <on|off|awake|b,a,s>` CLI flag, `aura-power` key in `cmds.c` (modes & snapshots), `Kbd power` row in `3 Display & Light`, `aura_tuf.ron` `Keyboard` power-state reader (`hw_aura_power_ron_parse()`), direct `/sys/class/leds/asus::kbd_backlight/kbd_rgb_state` write support (`ctrl_aura_tuf_state_fmt()` `"<cmd> <boot> <awake> <sleep> <shutdown>"`, `cmd=1` → `cmd=0` fallback) alongside `asusctl aura power-tuf --keyboard`, write-only `0220` tmpfiles rule, and synchronized man page & bash/zsh/fish completions.
- **Auto-detected 3rd (`MID` / middle / chassis) fan support (`src/hw.{h,c}`, `src/hw_sensors.c`, `src/fan.{h,c}`, `src/control.{h,_periph.c}`, `src/cmds.c`, `src/main.c`, `src/cli_status.c`, `src/settings.c`, `src/profile*.{h,c}`, `src/telem.h`, `src/ui/{ui_internal.h,ui.c,editor_fan.c,panel_profiles*.{h,c},panel_telem_{full,sys}.c}`, `contrib/99-ctron.rules`, `README.md`, `man/ctron.1`, `completions/`):**
  - Probed `asus` hwmon `fan3_input` (`has_fan_mid_rpm` / `rpm_mid`, glitch-filtered) and `asus_custom_fan_curve` `pwm3_enable` + `pwm3_auto_point1..8_{temp,pwm}` (`has_fan_mid` / `fan_mid` / `fan_mid_on`), with `asusctl --fan mid` + direct sysfs `pwm3` read-back verification (`fan_write_verdict_ex()`), `ctrl_fan_set_enabled_ex()`, `ctrl_fan_read_factory_ex()` (`pwm3_enable=3`), `fan_ron_parse_ex()` (`fan: MID`), and `contrib/99-ctron.rules` `pwm[123]*` group-write grant.
  - Wired conditional 3rd-fan UX across `--fan mid on|off`, `--fan-curve mid <temps> <pwms>`, `--status` / `--doctor` / `--watch` (incl. JSON `fan_mid`, `mid_rpm`, `has_mid`, `mid_custom`), `.fc` saved fan curves, `.ctr` snapshots (portable across 2-fan and 3-fan hosts), `settings.ini`, `2 Fans` (`MID` pill + `'d'` key + `[✓ MID]` in `m` `FAN PRESETS`), `4 Snapshots`, left rail, and `5 Telemetry` (`TS_FAN_MID` + `MID FAN` detail & curve row). On 2-fan laptops (`has_fan_mid == false`), every view, output line, and config file stays completely uncluttered and unchanged.

### Tests
- **Expanded unit, mock-sysfs, completion & PTY suites (`tests/test_fan.c`, `tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`, `scripts/completion_test.py`, `scripts/tui_smoke.py`):**
  - Added `check_fan_safety_floor()`, `check_fan_mid_unit()`, `check_v0180_tier1_parse()`, `check_mock_v0180_tier1()`, `check_mock_3fan_mid()`, and `check_mock_bios_factory_cache()` (`1691 + 19 = 1710` checks), `--aura-power` and `--fan`/`--fan-curve mid` completion cases (bash/zsh/fish `78/78`), and offline PTY smoke checks for `Safe: ON/OFF (f)`, `Fetch BIOS EC (b)`, `Kbd power`, `flow_offline_3fan_mid`, and `flow_offline_bios_ec_view` (`21/21` flows, `116` checks).

## [0.17.0] — 2026-12-24

### Added
- **Direct TUF keyboard RGB (`kbd_rgb_mode`) without `asusd` & complete `AuraModeNum` table (`src/hw.{h,c}`, `src/hw_asusd.c`, `src/control.h`, `src/control_periph.c`, `src/profile.c`, `src/profile_meta.c`, `src/ui/panel_system.c`, `src/cli_status.c`):**
  - Added exact ASUS `AuraModeNum` lookup helpers (`hw_aura_mode_name()`, `hw_aura_mode_num()`, `hw_aura_tuf_direct_mode()`, covering `0=static`, `1=breathe`, `2=rainbow-cycle`, `3=rainbow-wave`, `4=stars`, `5=rain`, `6=highlight`, `7=laser`, `8=ripple`, gap at `9`, `10=pulse`, `11=comet`, `12=flash`). `hw_aura_mode_label()`, `hw_aura_ron_parse()`, `ctrl_aura_supported()`, snapshot capture (`profile_meta_from_hw()`), live diff (`profile_aura_differs()`), and `3 Display & Light` now name, verify, capture, and cycle exact effects instead of collapsing non-static modes.
  - Probed `/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode` (`hw->has_kbd_rgb_mode`, `kbd_rgb_mode` in `--doctor --json`) and added direct write-only sysfs formatting/writes (`ctrl_aura_tuf_sysfs_fmt()` → `"<cmd> <mode> <r> <g> <b> <speed>"`, with `cmd=1` save → `cmd=0` transient fallback). Single-zone TUF keyboards now work with **zero `asusctl`/`asusd`/`busctl`**, and bypass `asusd`'s unlisted-board `static only` lockout (live-verified on ASUS TUF A16 `FA608PP`: `--aura breathe ff0000` + `--aura static ff0000` with zero sudo).
- **Native `ryzen_smu` CPUID opcode resolution, 8 KiB multi-family PM-table parser & RSMU/Busy handling (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/control_power.c`, `src/cli_status.c`, `contrib/ctron-ppt`):**
  - Parsed `/proc/cpuinfo` `cpu family` + `model` (`hw_parse_cpu_fam_model()`) and added hardware-fixed `hw_ryzen_smu_cpuid_ops()` + combined `hw_ryzen_smu_ops()` covering Zen 2–5 mobile families (Raven/Picasso/Dali, Renoir/Lucienne/Van Gogh/Mendocino, Cezanne, Rembrandt/Rembrandt-R, Dragon Range, Phoenix/Hawk Point, Strix Point, Fire Range, Krackan Point, Strix Halo), eliminating `ryzen_smu` fork `codename` enum drift and `ryzenadj` dependency on supported AMD laptops. Updated `contrib/ctron-ppt` with matching CPUID + `rsmu_cmd` fallback.
  - Expanded `pm_table` reads to `8192` B (`PM_TABLE_MAX_SIZE = 6832` B) using `hw->cache.proc_buf` in poll loops (zero stack bloat, zero poll-loop `malloc`) and heap in `hw_smu_limits_read_live()`, added verified multi-family PM-table layouts (Fire Range `0x0062xxxx`, Rembrandt `0x00450004/5`, Phoenix/Hawk Point `0x004C0006..9`, Krackan `0x00650005`, Renoir `0x00370000..5`, Cezanne `0x00400004/5`, Strix Point `0x005D0008/9/B`, Strix Halo `0x0064020C`) plus an all-zero post-suspend guard while keeping unverified per-core/rail offsets honest `-1`.
  - Added `hw_smu_rsmu_rsp()` + `hw_smu_rsp_name()` diagnostics, `SMU_Return_Busy` (`0xFC`) 10 ms × 3 retry, and Group A monolithic `rsmu_cmd` (`0x31`) STAPM fallback when MP1 `0x14` is rejected by firmware.
- **`asus-armoury` PL3 & peripheral attribute migration (`src/hw.{h,c}`, `src/control_power.c`, `contrib/ctron.tmpfiles.conf`, `contrib/sudoers.ctron.example`):**
  - Added `hw_armoury_pl3_attr()` (`ppt_pl3_fppt` → `ppt_fppt` fallback across probe, read, write, verify, and `ctrl_pl_limits()`), `hw_armoury_panel_od_attr()` (`panel_overdrive` → `panel_od` → legacy `asus-nb-wmi/panel_od`, live-verified on `FA608PP` kernel 7.x where `Panel OD` now reads `on`), and armoury-first `nv_dynamic_boost` / `nv_temp_target` with dynamic `min_value`/`max_value` bounds and `ENODEV`-safe fallback to `asus-nb-wmi` (keeping `nv_base_tgp` strictly read-only).
  - Added `z` group-write rules for `ppt_fppt`, `panel_overdrive`, `panel_od`, `nv_dynamic_boost`, and `nv_temp_target` in `contrib/ctron.tmpfiles.conf` while keeping raw `ryzen_smu_drv/{smu_args,mp1_smu_cmd,rsmu_cmd}` out of default tmpfiles (`SECURITY.md §4.3`).

- **Interactive mouse fan-curve editing & coupled ASUS EC custom-fan toggle (`src/fan.{h,c}`, `src/control_periph.c`, `src/ui/editor_fan.c`, `src/ui/ui.c`, `src/ui/ui_internal.h`, `HARDWARE.md`):**
  - Enabled `NCMICE_BUTTON_EVENT | NCMICE_DRAG_EVENT` and proper `NCTYPE_RELEASE` tracking so any point on the `2 Fans` graph can be grabbed and dragged smoothly across `(°C, PWM%)` in real time, and mouse scroll wheel (`NCKEY_SCROLL_UP`/`NCKEY_SCROLL_DOWN`) nudges the hovered or selected point by ±5 PWM (~±2%).
  - Added pure, unit-tested `fan_shift_from()` / `fan_shift_all()` for shifting **all** fan points together in **2D (`°C` + `PWM%`)** from the drag-start snapshot, strictly clamped per-point within `[0, 255]` PWM (`0%–100%`) and strictly increasing `[20, 105] °C` (so curves anchored at `20°C` or `105°C` still shift interior points cleanly without flattening shape while dragging back and forth). Works reliably on **Konsole / Kitty / Alacritty / Wayland** (where `Shift+mouse` is intercepted by the terminal for text selection/scrollback) via a clickable **`All: ON/OFF (v)`** mode pill (turns plain 2D left-drag, scroll wheel, and `h`/`j`/`k`/`l`/arrows into whole-curve shifting), **Right/Middle-drag (2D)**, **`Alt`/`Ctrl`/`Shift` + drag/scroll**, horizontal wheel (`Button6`/`Button7`, `±1°C`), and keyboard **`Shift+arrows`** / **`PgUp`/`PgDn`**.
  - **Honest coupled ASUS EC custom-fan toggle (`editor_fan.c`, `control_periph.c`):** live hardware probing on ASUS TUF A16 `FA608PP` (`kernel 7.3.8`, `asus-wmi`) proved the ASUS EC has only a single global custom-fan switch (`pwm1_enable=2, pwm2_enable=1` silently reverts **both** fans to factory auto while `pwm2_enable` still reports `1`; `pwm1_enable=1, pwm2_enable=2` still applies custom curves to both). `2 Fans` now toggles CPU + GPU custom mode together (`o` / `Custom ON/OFF`), enables both on curve edits, flags any externally split EC state honestly, and rolls back `fan_cpu_on`/`fan_gpu_on` in `ctrl_fan_set_enabled()` on write failure.

### Tests
- **Expanded unit, mock-sysfs, PTY & security suites (`tests/test_fan.c`, `tests/test_snapshots.c`, `tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`, `scripts/tui_smoke.py`, `scripts/check-security.sh`):**
  - Added `check_fan_shift()` (`fan_shift_from()` / `fan_shift_all()` 2D `°C` + `PWM` ceiling/floor clamping, `20°–105°C` endpoint shifting & drag-back restoration), `ctrl_fan_set_enabled()` coupled toggle + rollback tests, full `AuraModeNum` (incl. index `9` gap) + `ctrl_aura_tuf_sysfs_fmt()` + direct `kbd_rgb_mode` bypass tests, CPUID + multi-family 6832 B PM-table + zero-table guard + Group A `rsmu_cmd 0x31` fallback tests, `asus-armoury` `ppt_fppt`/`panel_overdrive`/`nv_*` + `ENODEV` fallback tests (`1577 + 19 = 1596` checks), PTY SGR drag / scroll / `All: ON (v)` 2D drag, scroll & `'l'` `+1°C` / right-drag / `Shift+Up` / `Shift+Right` / `Shift+drag` / `Shift+scroll` / coupled `o` toggle checks in `tui_smoke.py` (`19` flows / `103` checks), and `contrib/ctron-ppt` CPUID fallback verification in `check-security.sh` (`48 checks, elf=1`).

## [0.16.3] — 2026-12-24

### Fixed
- **Direct sysfs fan-curve single-fan disable ordering (`src/control_periph.c`):** `fan_write_sysfs()` now writes disabled (`pwmN_enable = 2`) flags first, 8-point curves second, and enabled (`pwmN_enable = 1`) flags last (with matching disable-first order in `fan_write_asusctl()`). Previously, disabling one fan after enabling the other triggered `asus-wmi`'s global custom-curve reset and silently turned off the active fan.
- **Snapshot apply order & Dragon Range EC profile settle (`src/profile.c`, `src/ui/panel_power.c`, `HARDWARE.md`):** `profile_import()` now applies fan curves and custom-fan enables *before* `pl` / `cpu-temp` writes (preventing ASUS EC fan-mode changes from wiping freshly written PPT/SMU limits), and both `profile_import()` and `pw_apply_writes()` now wait until `>= 3000 ms` post-profile-switch on `ryzen_smu`/`ryzenadj` (`1000 ms` on armoury/RAPL; `0 ms` under `CTRON_SYSFS_ROOT`) so Dragon Range's two-stage EC profile power-table flush (~0.6 s and ~1.5 s, verified live on ASUS TUF A-series) cannot overwrite newly applied SMU limits.
- **`asusctl 6.x` exit-0 error detection across all write paths (`src/control.{h,c}`, `src/control_internal.h`, `src/control_power.c`, `src/control_periph.c`):** promoted `ctrl_asusctl_exec_ok()` (backed by pure, unit-tested `ctrl_asusctl_out_ok()`) from fan-only to every `asusctl` call (`profile set`, `asusd` auto-profile, `leds set`, `battery limit`/`oneshot`, `aura effect`, and `fan-curve`), catching `[ERROR ...]` / `DBus.Error` / `NotSupported` / `MethodError` exit-0 failures and falling through cleanly to direct sysfs where available.
- **NVIDIA GPU clock lock caps boost without pinning idle (`src/control_periph.c`, `HARDWARE.md`):** `ctrl_gpu_clock_lock()` now passes `nvidia-smi -lgc 0,<mhz>` instead of `<mhz>,<mhz>` (live-verified on RTX 5070 / driver `620.85.02`: idle stays at `P8 / 180 MHz / ~5.9 W` instead of pinning at `P5 / 1492 MHz / 7.3 W`, while load stays capped at `<mhz>`).
- **Mainline ACPI `platform_profile` `"low-power"` fallback (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/control.c`):** added pure `hw_profile_from_acpi()` and `hw_acpi_profile_token()` so kernels exposing `"low-power"` instead of `"quiet"` in `platform_profile_choices` read and write `HW_QUIET` cleanly across `hw_init()`, fast polls, and `ctrl_set_profile()`.
- **System battery discovery & non-`BAT*` charge-limit write (`src/hw.c`, `src/control_power.c`):** `power_supply_find("Battery", ...)` now skips peripheral batteries (`scope == "Device"`, e.g. Bluetooth mice/headsets) and prioritizes system batteries exposing `charge_control_end_threshold`, then `BAT*`; `ctrl_set_battery_limit()` tries `hw->paths.battery` before globbing `BAT*`.
- **EC fan RPM glitch spike filter (`src/hw.h`, `src/hw_parse.c`, `src/hw_sensors.c`):** added pure `hw_sanitize_fan_rpm()` (`HW_FAN_RPM_MAX = 10400`) so transient ASUS EC spike readings (e.g. `25500` RPM) report honestly as `--` (`-1`) without dropping the cached hwmon path.

### Tests
- **Unit & hermetic mock-sysfs regression coverage (`tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`):** added `check_step1_fixes_parse()` and `check_mock_v0163_fixes()` (`1505 + 19 = 1524` checks) covering `ctrl_asusctl_out_ok()`, `low-power` read/write round-trips, `hw_sanitize_fan_rpm()` + 25500 RPM glitch filtering, `scope=Device` mouse battery exclusion + `CMB0` non-`BAT*` limit writes, `fan_write_sysfs()` disable-before-points ordering, and `profile_import()` `profile → fan curves → PL` log-order verification.

## [0.16.2] — 2026-12-23

### Performance
- **Zero-`hw_init()` config-only & daemon-control CLI (`src/main.c`, `src/settings.{h,c}`, `tests/test_util_config.c`):**
  - Extended `settings_load(NULL)` to populate `g_prefs` without touching hardware state, and moved `--setup`, `mode list|show|add|delete`, `snapshot list|delete`, `fancurve list|delete|apply --dry-run`, no-op `--apply-startup`, and `--daeboard-start|stop|reload` ahead of `hw_init()` — eliminating sysfs scans and `nvidia-smi` dGPU wakeups on config-only CLI invocations (`REVIEW.md §2.4`).

### Changed
- **Every stack frame strictly under 8 KiB (`src/hw.h`, `src/hw_sensors.c`, `src/hw_asusd.c`, `src/control.c`, `src/fan.c`, `src/main.c`, `src/ui/editor_daeboard.c`, `src/display/display_{kde,hypr}.c`, `.github/workflows/ci.yml`):**
  - Eliminated all `-Wframe-larger-than=8192` warnings across all 40 C translation units (verified with GCC & Clang `-Werror -Wframe-larger-than=8192` and enforced in CI): moved the reusable 16 KiB `/proc`/RON scratch buffer into `hw_cache_t` (zero poll-loop `malloc`, zero static BSS) with out-of-line `read_telem_extras()`/`read_core_now()`, heap-allocated `hw_state_t` / mode tables / one-shot worker & display buffers, replaced `hypr_obj_from()`'s 16 KiB copy with a pointer, and dropped `display_hypr.c`'s static `kw[]` (`REVIEW.md §2.2`).
- **Remaining mutable-static, dead-code & formatting cleanup (`src/hw.h`, `src/control_{power,periph}.c`, `src/ui/{ui,ui_internal.h,panel_telem_full,editor_daeboard}.c`, `src/util.{h,c}`, `src/telem.{h,c}`, `src/daeboard.{h,c}`, `.editorconfig`, `.clang-format`, `tests/`):**
  - Moved `s_smu_tee_dead` and `sysfs_dead_logged` into `hw_cache_t`, moved `telem_poll()` delta statics into `ui_ctx_t`, switched `ut_log_get()` to re-entrant `int ut_log_get(int idx, char *buf, size_t n)`, removed dead `telem_spark()`, added `.editorconfig` and `.clang-format`, and converted leading tabs in `daeboard.{h,c}` / `editor_daeboard.c` to 4 spaces (`REVIEW.md §2.3`).
- **Build & packaging polish (`Makefile`, `flake.nix`):**
  - Switched `Makefile` to compiler-generated `-MMD -MP` per-object dependency files (`-include $(DEP)`) with `VERSION` scoped strictly to `build/main.o` and `build/cli_status.o` (touching an unrelated UI header rebuilds only its dependent objects, not all 40 files).
  - Aligned `flake.nix` with `make install PREFIX=$out STRIP=0` (shipping `ctron`, `ctron-toggle`, man page, and bash/zsh/fish completions), enabled `doCheck` (`make test`), and restricted `systems` to `x86_64-linux` (`REVIEW.md §2.5`).

### Documentation
- **Prominent unverified Intel hardware notice (`README.md`):** qualified the top CPU badge, added an upfront `[!NOTE]` banner, and highlighted in the Compatibility matrix that Intel Core / Core Ultra support is currently mock-verified only and awaiting real-laptop field confirmation.
- **Synced `REVIEW.md`, `NEXT.md`, and `HANDOFF.md`** (`REVIEW.md §2` 5/5 architectural hygiene items closed).

## [0.16.1] — 2026-12-23

### Security
- **Privilege, wrapper, path & script hardening (`src/util.{h,c}`, `src/control.c`, `src/control_power.c`, `src/cmds.c`, `src/cli_status.c`, `contrib/ctron-ppt`, `scripts/ctron-toggle.sh`, `Makefile`, `scripts/check-security.sh`, `.github/workflows/ci.yml`):**
  - **Root `contrib/ctron-ppt` wrapper & C trust gate:** added `set -eu`, `umask 077`, fixed `PATH`, strict positive-decimal parsing (`is_pos_dec()` rejecting leading zeros to eliminate POSIX octal traps such as `tctl 070 -> 56 °C` and `080` failures), realistic `15000..150000 mW` + `SPL <= SPPT <= FPPT` bounds, and `ryzen_smu_drv` symlink refusal; `src/control_power.c` now verifies `/usr/local/bin/ctron-ppt` via `ut_trusted_root_exec()` (`lstat`+`stat`: root-owned, regular, non-group/world-writable) before invoking `sudo -n`.
  - **PATH CWD-hijack & `/sys/` write-path guards:** `ut_find_in_path()` now skips empty and relative `PATH` entries (never resolving `./<binary>`), and `ut_priv_write()` / `ut_priv_write_bin()` / `sysfs_write_paths()` enforce `ut_sysfs_path_safe()` (canonical `/sys/...`, no `.`/`..` traversal, no control bytes) before invoking `sudo -n tee`.
  - **Strict integer & token validation:** added `ut_parse_int_exact()` and migrated `cmds.c` (`hz`, `battery`, `nv-boost`, `nv-temp`, `gpu-clock`, `cpu-temp`) off raw `atoi()` while rejecting extra trailing tokens in `aura`, `fan-curve`, and `fan`; `ut_read_int()` now returns `-1` (`EINVAL`) on non-numeric/empty/trailing-garbage sysfs files rather than `0` (protecting inverted `0 = ON` nodes like `intel_pstate/no_turbo`).
  - **FD leak & symlink hardening:** fixed `ut_atomic_commit()` short-circuit `&&` so `fclose(f)` always runs on `fflush`/`fsync` errors; closed `/dev/null` descriptors with `O_CLOEXEC` in `argv_run()` / `write_bytes_via_argv_impl()`; hardened `--csv <file>` to open once with `O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC` (`0600`) + `pread()` header verification; added `lstat` ownership check to `ut_singleton_leave()`.
  - **Hardened `scripts/ctron-toggle.sh`:** targets only this user's live fullscreen TUI via its singleton pidfile (UID + `/proc/<pid>/comm == ctron`, never killing headless `--csv`/`--watch`/`--follow` or other users), scopes `/tmp` fallback paths by UID, creates KWin helper scripts atomically via `mktemp` (removing `$RANDOM` bashism), caps `ctron-toggle.log` at 32 KiB, and falls back across common terminal emulators.
  - **Full ELF mitigations, automated security gate & GitHub Actions CI:** expanded `Makefile` `HARDEN=1` to PIE (`-fPIE -pie`), Full RELRO (`-Wl,-z,relro,-z,now`), NX stack (`-Wl,-z,noexecstack`), `-fstack-protector-strong`, `-fstack-clash-protection`, `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2`, and `-Wformat -Wformat-security` (plus `format(printf)` attributes on `ut_log`/`ut_progress`/`errf`); added `make check-security` (`scripts/check-security.sh`, 47 offline checks incl. zero `system`/`popen`/`pclose`/`strcasecmp`/`strncasecmp`/`strcasestr` symbol locks) and `.github/workflows/ci.yml` (`gcc`+`clang` `-Werror`, `HARDEN=1 LTO=1`, `clang --analyze -analyzer-werror`, UBSan+LSan, `shellcheck`, `udevadm verify`, `groff`, `check-version`, `check-help`, `comptest`, `tuitest-offline`, staged install/uninstall).

### Fixed
- **Locale-independent ASCII case folding under `tr_TR.UTF-8` (`src/util.{h,c}` + 14 C units):** added `ut_ascii_ineq()` and `ut_ascii_icontains()` and replaced all 125 `strcasecmp`/`strncasecmp`/`strcasestr` calls across `src/` so ASCII identifiers containing `I`/`i` (`Ice`, `Quiet`, `static`, `freq core`, `busy`) never break under Turkish `LC_CTYPE` inside the TUI (locked via `nm -u` in `scripts/check-security.sh` and tested under `LC_CTYPE=tr_TR.UTF-8`).
- **Bracket characters (`[` / `]`) swallowed in TUI text inputs (`src/ui/ui.c`, `src/ui/editor_daeboard.c`, `src/ui/ui_internal.h`):** added `ui_text_input_active()` (covering all `tinput_t` inputs and `editor_daeboard_typing()`) so `[` and `]` reach active text fields cleanly instead of being dropped by the stray-CSI filter (verified end-to-end with `[n1]` snapshot notes in `scripts/tui_smoke.py`).
- **Repeated `srand()` re-seeding in auto-generated names (`src/profile.c`, `src/profile_fcurve.c`, `src/profile_internal.h`):** switched `profile_gen_name()` and `fcurve_gen_name()` to one-shot `prof_seed_rng()` so back-to-back saves within the same second do not collide.
- **Strict `-O1 -Werror` compiler findings (`src/hw_sensors.c`, `src/profile_meta.c`, `tests/test_hw_parse.c`):** eliminated `-Wformat-truncation` on `nvme_model` / test buffers and replaced overlapping-array `snprintf` in `core_rule_store()` with `memmove()` (`-Wrestrict`).

### Changed
- **Modular split of oversized C translation units (`src/`, `src/ui/`, `Makefile`, `scripts/check-security.sh`):**
  - Split the 7 largest C source files (`1,794–3,899` lines) into focused `~190–1,300`-line units (26 → 40 `.c` files total, zero behavior change): `panel_telem_full.c` → `panel_telem_{full,cpu,gpu,sys}.c` (retiring duplicate `utf_cells()` in favor of `ut_cells()`), `panel_profiles.c` → `panel_profiles{,_edit,_fcurve,_draw}.c`, `control.c` → `control{,_power,_periph}.c`, `profile.c` → `profile{,_meta,_fcurve}.c`, `panel_workspace.c` → `panel_{workspace,power,system}.c`, `hw_parse.c` → `hw_{parse,topo}.c` (also covered by `check-security.sh` zero-`.data`/`.bss` verification), and `main.c` → `main.c` + `cli_status.c`.
- **Test suite refresh (`tests/`, `scripts/completion_test.py`, `scripts/tui_smoke.py`):**
  - Upgraded `tests/test_harness.h` and `tests/test_core.c` with per-assertion counting, per-suite summaries (`1485 checks` across 5 suites, plus `19` in `test_daeboard` → **1504 checks** total including `tr_TR.UTF-8` ASCII folding, security helpers, and RNG coverage), and CLI suite substring filtering (`./build/test_core <substr>`), and expanded `tests/test_daeboard.c` with brightness/color boundary and `CTRON_SYSFS_ROOT` offline-shield tests.
  - Strengthened `tests/test_util_config.c` (`ut_read_u64()` exact `errno` preservation including `ERANGE` overflow and `0000` `EACCES` CVE-2020-8694) and `tests/test_sysfs_mock.c` (`/run/thermald/thermald.pid` `ut_sys_path`/`ut_sys_unroot` coverage and read-only TCC `ut_priv_denied()` assertion).
  - Expanded `scripts/completion_test.py` from 64 to **75 checks** per shell (bash, zsh, fish) covering `--pl`, `--cpu-temp`, `--freq=`, `--battery`, `--nv-boost`, `--nv-temp`, and `--apply-startup --dry-run`.
  - Updated `scripts/tui_smoke.py` to `v0.16.0` (`/run/thermald/` in `sys_path()`, check-count summary, `PPT` → `PL` test labels) and expanded offline Intel Phase B coverage (`hybrid_intel_b` text `--doctor`/`--status`, portable `cpu-temp = off` snapshot preservation, `CVE-2020-8694` note; new `hybrid_intel_i915` sub-flow covering Intel `i915` iGPU detail and `powercap max unavailable` handling) — **19/19 offline (91 checks)** and **18/18 live (81 checks)**.

### Documentation
- **Full `v0.16.0` critique, doc reorganization & AMD-only core branch note (`REVIEW.md`, `AUDIT.md`, `NEXT.md`, `README.md`, `AGENTS.md`, `HARDWARE.md`, `SECURITY.md`, `HANDOFF.md`, `docs/history/`):**
  - Archived the completed `v0.9.0` `REVIEW.md` (`docs/history/review-v0.9.0.md`), closed Phase A `docs/intel-problems.md` (`docs/history/intel-problems-2026-12.md`), and `2026-11-17`–`2026-12-07` `HANDOFF.md` sessions (`docs/history/handoff-2026-11-12-07.md`) verbatim with zero data loss.
  - Replaced root `REVIEW.md` with the `v0.16.0` code-verified critique logging 7 newly discovered P0 bugs/hardening items (`tr_TR.UTF-8` `strcasecmp` ×124, `ut_atomic_commit()` short-circuit `fclose` leak, `contrib/ctron-ppt` octal/watt-bound hardening, `[`/`]` dropped in `tinput_t`, `cmds.c` `atoi` / `ut_read_int` garbage handling, `scripts/ctron-toggle.sh` headless collision + bashism, `srand`/`ctron.desktop` hygiene), updated corresponding `AUDIT.md` entries (`A1`, `A7`, `C7`, `F4`, `F5`, `H1`) to `[~]`, and synced `README.md`, `AGENTS.md`, `HARDWARE.md`, `SECURITY.md`, and `NEXT.md`.
  - Recorded the user's strategic plan in `REVIEW.md §4` and `NEXT.md` to create a lean **AMD-only, non-telemetry base `ctron` branch** focused on real-hardware verification and core control-center iteration.
  - Archived the two completed design specs (`design-intel-hybrid-cpu.md`, `design-snapshot-topology-v2.md`) under `docs/history/`, pruned closed-release duplication in `NEXT.md` and the duplicate Turkish quick-start block in `README.md`, and aligned `SECURITY.md` (§4.3 `ctron-ppt` / `control*.c`), `REVIEW.md`, `CONTRIBUTING.md`, and `man/ctron.1` with `v0.16.1`.

## [0.16.0] — 2026-12-08

### Added
- **Intel CPU feature parity — Phase B (`src/util.c`, `src/hw.{h,c}`, `src/hw_internal.h`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/control.{h,c}`, `src/cmds.c`, `src/profile.c`, `src/main.c`, `src/ui/{panel_workspace,panel_profiles,panel_telem_full}.c`, `contrib/`, `SECURITY.md`, `HARDWARE.md`, `README.md`, `man/ctron.1`, `tests/`, `scripts/tui_smoke.py`):**
  - **Intel RAPL powercap PL1/PL2 control & `thermald` detection (`HW_PL_INTEL_RAPL`):** probes `/sys/class/powercap/intel-rapl:0` (MSR) and optional `/sys/class/powercap/intel-rapl-mmio:0` (MMIO) via `constraint_*_name` (`long_term` / `short_term`), computes effective `min(MSR, MMIO)` limits (`hw_rapl_uw_to_w()`, `hw_rapl_effective_w()`), flips `enabled` `0 → 1` when needed, writes both MSR and MMIO (continuing to MMIO even if firmware locked MSR), verifies effective read-back (`rapl_verify_pl()` ±1 W, flagging `MSR PL locked by firmware`), supports `ctrl_pl_off()` when both domains expose valid `max_power_uw` (`15..250 W` and `>=` live PL1/PL2), and adds zero-fork `hw_thermald_active()` (`/run/thermald/thermald.pid` + `/proc/<pid>/comm` via `ut_sys_path()`) reported in `--doctor [--json]`.
  - **Intel RAPL `energy_uj` watt telemetry (CVE-2020-8694 compliant):** probes `package-0`, `core`, and `uncore` RAPL paths on Intel even when `asus-armoury` owns PL1/PL2; computes wrap-around-safe power deltas (`hw_rapl_delta_mw()` with ≥20 ms cadence gate and >500 W spike guard) into `cpu_pkg_mw`/`cpu_cores_mw`/`cpu_soc_mw` (`cpu_power.source = "intel_rapl"` in `--status --json`, `PKG PWR`/`CORE PWR`/`UNCORE` in `5 Telemetry`), and latches per-domain `rapl_energy_denied[3]` on the first `EACCES`/`EPERM` (`0400` root-only) with zero `sudo` calls from poll loops.
  - **Intel mainline `TCC Offset` `--cpu-temp`:** probes `/sys/class/thermal/cooling_device*` (`type == "TCC Offset"`) with `/sys/bus/pci/devices/*/tcc_offset_degree_celsius` fallback via strict unsigned parsing strictly when `coretemp` `TjMax` (`temp*_crit`) is known (no raw `/dev/cpu/*/msr`, no fabricated `100 °C`), exposes dynamic `[max(50, TjMax - max_offset)..TjMax]` via `ctrl_cpu_temp_range()` (`off` → `TjMax` / offset `0`), performs Rule 4 dual read-back against both `cur_state` and `coretemp` `temp*_max`, preserves portable `cpu-temp = off` and `50..115 °C` across `.ctr` snapshots, and wires `1 Power` (`TCC →… °C`), `4 Snapshots`, `--doctor` (`cpu_temp_limit_iface = "tcc_offset"`), `--help`, and `man/ctron.1`.
  - **Intel `i915` & `xe` iGPU telemetry:** probes `/sys/class/drm/card[0-9]*` verified strictly by PCI vendor `0x8086` and class `0x03*` (skipping NVIDIA `0x10de` and connector entries), reads live GT clock from `xe` (`device/tile0/gt0/freq0/act_freq` + optional one-shot-probed `xe` hwmon temp/power isolated from `hw_apu_ppt_mw()`) or `i915` (`gt_act_freq_mhz` / `gt/gt0/rps_act_freq_mhz`), and renders driver-aware `--status [--json]`, `--doctor [--json]`, and `5 Telemetry · iGPU`.
  - **Least-privilege `contrib/` rules & Phase B tests:** added Intel RAPL `enabled`/`constraint_*_power_limit_uw` and PCI `tcc_offset_degree_celsius` entries in `contrib/ctron.tmpfiles.conf` (deliberately excluding `energy_uj`) and `contrib/sudoers.ctron.example`, targeted `ATTR{type}=="TCC Offset"` / `tcc_offset_degree_celsius` `chgrp`/`chmod 0660` + scoped `ACTION=="add", SUBSYSTEM=="powercap", KERNEL=="intel-rapl:0|intel-rapl-mmio:0"` rules in `contrib/99-ctron.rules` (`udevadm verify` clean), documented CVE-2020-8694 opt-in in `SECURITY.md` and full Intel Phase A+B status in `HARDWARE.md` (EN+TR), and added full Phase B unit, hermetic mock-sysfs, snapshot, and offline TUI smoke coverage (`hybrid_intel_b`).
- **Intel CPU & unified hybrid topology support — Phase A (`src/hw*.{h,c}`, `src/control.{h,c}`, `src/cmds.c`, `src/modes.{h,c}`, `src/profile.{h,c}`, `src/settings.c`, `src/main.c`, `src/ui/*`, `contrib/ctron.tmpfiles.conf`, `tests/`, `scripts/tui_smoke.py`):**
  - **Vendor & thermal read layer:** added `hw_cpu_vendor_t` (`vendor_id` → `amd`/`intel`/`unknown`) and `coretemp` hwmon reader (cached `temp*_label` glob for `Package id 0`, `TjMax` via `temp*_crit`, `temp*_max`, and rootless per-core temperatures strictly matched against raw `topology/core_id` in `core_sysfs_id[i]`); `hw_read_cpu_temp()` immediately re-probes once on stale hwmon after suspend/resume.
  - **Intel boost & honest EPP:** added inverted `intel_pstate/no_turbo` read/write/verify (`hw_eval_cpu_boost_ex()`, `ctrl_set_cpu_boost()`, plus `contrib/ctron.tmpfiles.conf` rule) and `HW_EPP_DEFAULT` / `HW_EPP_UNKNOWN` (`has_epp` flag; numeric/unknown EPP values render honestly as `--`).
  - **Unified hybrid core topology engine (Intel `P`/`E`/`LP-E` + AMD `Zen`/`Zen-c`):** added per-CPU `cpu_mhz_core_min/max[]`, `hw_classify_cores()` (`cpu_core`/`cpu_atom` masks + missing-L3 LP-E detection + ≥ 15 % max-clock gap for AMD Zen/Zen-c while keeping X3D V-Cache CCDs `STD`), single `(core_kind, l3_domain)` grouping (`hw_topology_group_ex()`, `hw_grp_assign_names()`, `hw_grp_resolve()`), `# topo:` v3 fingerprints (`20t/14c/6P+8E/adj`, `22t/16c/6P+8E+2L/adj`, `24t/12c/4Z+8Zc`, `12t/6c/2Z+4Zc`), hybrid-aware per-CPU ceiling clamping in `control.c`, `profile.c`, and `editor_corefreq.c` (stock uncapped hybrid CPUs export zero redundant E-core/Zen-c lines), symbolic `grp_tok[][]` preservation across mismatched hardware, and dynamic group/label rendering (`P-CORES`/`E-CORES`/`LP-E`, `ZEN`/`ZEN-C`, `CCD1`/`CCD2`, `Package`/`Tctl`, `PKG PWR`/`APU PPT`, 2-limit PL hiding `PL3`).
  - **2-limit `asus-armoury` support:** auto-detects 2-limit (`PL1/PL2`) vs 3-limit (`PL1/PL2/PL3`) firmware attributes with live `current_value` read-back (`> 5 W` stale guard), strict 2-vs-3 arity validation, and full `panel_workspace`/`modes`/`settings`/`profile` `pl_n == 2` support.
  - **Hermetic offline test coverage:** expanded `tests/test_hw_parse.c`, `tests/test_snapshots.c`, `tests/test_util_config.c`, `tests/test_sysfs_mock.c` (all 5 `CTRON_SYSFS_ROOT` profiles: `amd-dual-ccd`, `amd-strix-hybrid`, `amd-phoenix2-hybrid`, `intel-raptor-hybrid`, `intel-ultra-hybrid`), and `scripts/tui_smoke.py --offline` (`flow_offline_hybrid_tui` verifying Intel Raptor Lake 6P+8E and AMD Strix Point 4Z+8Zc rendering).

### Changed (Breaking)
- **Clean vendor-neutral CLI, config, JSON, CSV & UI renames (Phase A, no legacy aliases):**
  - `--ppt` → `--pl` (`pl` key in `.ctr` snapshots and `modes.ini`; `MS_PPT` → `MS_PL`; `ctrl_ppt_*` → `ctrl_pl_*`; `last_ppt_{spl,sppt,fppt,off}` → `last_pl{1,2,3,_off}` in `settings.ini`); `--pl` enforces strict 2-value (`PL1,PL2`) vs 3-value (`PL1,PL2,PL3`) arity matching the active platform while presets `Q45`/`B60`/`P80`, `off`, `on` work on both.
  - `--freq ccd <n> <mhz>` → `--freq group <name|n> <mhz>` (accepts symbolic tokens `ccd0`, `p`, `e`, `lpe`, `zen`, `zenc` or 0-based group indices); `.ctr` writes `freq = group <tok> <mhz>`.
  - `--epp` now accepts `default`.
  - `--doctor --json`, `--status --json`, and `--csv` switched to vendor-neutral keys (`cpu_vendor`, `cpu_topology`, `cpu_temp_c`/`cpu_temp_sensor`, `per_core_temp`/`source`/`volt`, `power_limits_live`, `pl_sysfs`/`iface`/`count`/`limits_bios`, `cpu_temp_limit_iface`, `igpu_driver`; `temps.die_c`/`tjmax_c`, `cpu_power`, `power.pl{1,2,3}_w`/`pl_count`/`pl_off`; CSV `cpu_pkg_mw`).
  - Updated `--help`, `README.md` flag block (`make check-help`), `man/ctron.1`, and bash/zsh/fish completions (`make comptest`, 64/64 each; stabilized zsh `compinit` wait in `scripts/completion_test.py`).

- **Unified revamp of remaining `5 Telemetry` sections (`RAM`, `STORAGE`, `NET`, `THERMAL 7`, `POWER 8`) (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`):**
  - **`RAM 4`:** added `/proc/meminfo` breakdown (`Cached`, `Buffers`, `Slab`, `Shmem`, `Dirty`), optional `/sys/block/zram0` compression ratio & active algorithm (`hw_parse_zram_mm_stat()`, `hw_parse_bracket_token()`), and `0.1 °C` `spd5118` DIMM precision; redesigned `TELEMETRY · RAM` with aligned `RAM`/`SWAP` capacity bars, breakdown line, and `── module thermals ──`.
  - **`STORAGE 5`:** added NVMe drive model, capacity (GiB), active block I/O scheduler, Sensor 1/2 breakdown, `temp1_max`/`temp1_crit` limits, and cumulative read/write totals since boot; redesigned `TELEMETRY · STORAGE` with grouped `── throughput & pressure ──`, `── drives & thermals ──`, and aligned `── filesystems ──` bars.
  - **`NET 6`:** added per-interface MTU, Wi-Fi/ethernet detection, active ethernet link speed (`Mbps`), and `rx`/`tx` error & drop counters; redesigned `TELEMETRY · NET` with a structured `── interfaces ──` table.
  - **`THERMAL 7` (replaces thin `FAN 7`):** repurposed slot 7 into a whole-machine Thermal & Cooling Hub with `TS_ACPI_TEMP` (`acpitz`), `── fans ──` RPM stats, `── thermal overview ──` zone-colored 0–100 °C bars across CPU/CCD/GPU/iGPU/RAM/NVMe/ACPI, and a read-only `── active fan curves ──` preview highlighting each curve's active temperature bracket.
  - **`POWER 8`:** added Wh energy capacity (`energy_*` or `charge_* × voltage_min_design`), battery chemistry/model/cycles, pure `hw_bat_eta_min()` runtime/charge ETA, live `BAT` & `HLTH` Wh bars, whole-system silicon draw (`APU PPT + dGPU`), and per-port USB-C PD status; enriched `--status` and `--status --json` with additive fields across `memory`, `storage`, `network`, `fans`, and `battery`.
- **Expanded `5 Telemetry` dGPU view & 3-tier NVIDIA telemetry (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`):**
  - Expanded the existing one-shot init `nvidia-smi` query (`hw_parse_gpu_info_csv()`) and 2 s cached live query (`hw_parse_gpu_sample_csv()` with a 3-tier fallback ladder: 26-field full → 23-field compat → 6-field basic, zero extra forks, preserving PCI `D3cold` sleep gating) to read fractional temperature (`0.1 °C`), thermal headroom (`temperature.gpu.tlimit`), enforced TGP limit (`enforced.power.limit`, plus base/max TGP), VRAM & video clocks (`clocks.current.{memory,video}` + max mem clock), VRAM controller / NVENC / NVDEC utilisations, PCIe link gen/width (current/max), and model/driver/VBIOS identity.
  - Added `TS_GPU_MEM_MHZ`, `TS_GPU_MEM_UTIL`, `TS_GPU_ENC`, `TS_GPU_DEC`, and `TS_GPU_VRAM` rings; redesigned `TELEMETRY · GPU` to match `CPU` and `iGPU` with grouped `── thermals & power ──` (`TEMP`, `POWER`, live zone-colored `TGP` power bar with base TGP / NV boost W / temp target °C), `── activity & clocks ──` (`GPU UTIL`, `MEM UTIL`, `NVENC`, `NVDEC`, `GFX CLOCK`, `MEM CLOCK`), `── memory ──` (`VRAM` stats + live capacity bar), `── hardware & status ──` (model/driver/VBIOS, `pstate`/PCIe/headroom/throttle or explicit `suspended (D3cold)` / polling-off / no-dGPU status, clock ceilings & lock), and `── notes ──`; enriched `GPU 2` overview card, `--status` (`GPU`, `GPU live`, `GPU mem/bus`), and `--status --json` (`gpu.*` additive fields).
- **Expanded `5 Telemetry` iGPU view & rootless `amdgpu` memory/video/clock telemetry (`src/util.{h,c}`, `src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`):**
  - Added 64-bit `ut_read_u64()` (`> 4 GiB` byte counters) and read rootless `amdgpu` DRM attributes: `mem_info_vram_{used,total}` (dedicated UMA VRAM), `mem_info_gtt_{used,total}` (shared system RAM), `vcn_busy_percent` (hardware video decode/encode engine), active `pp_dpm_{mclk,socclk,vclk,dclk}` clocks (fixing `hw_parse_pp_dpm()` to populate `active_mhz` when `active == NULL`), `power_dpm_force_performance_level`, `power_state`, and `vbios_version`.
  - Added `TS_IGPU_VCN`, `TS_IGPU_VRAM`, and `TS_IGPU_GTT` telemetry rings; reorganized `TELEMETRY · iGPU` into grouped `── thermals & power ──` (`TEMP`, `APU PPT`, optional `SOC+IGPU` via `VDDCR_SOC`), `── activity & clocks ──` (`GFX UTIL`, `VCN UTIL`, `GFX CLOCK`), `── memory ──` (`VRAM`/`GTT` stats + live zone-colored capacity bars), `── hardware & clocks ──` (`VBIOS`/state/DPM/`vddgfx`/`vddnb` + all active clocks, or honest `no AMD iGPU detected` on iGPU-less CPUs), and `── notes ──`; updated `iGPU 3` overview card, `--status` (`iGPU live` / `iGPU clocks`), and `--status --json` (`igpu.*` additive fields).
- **Offline test shield (`CTRON_SYSFS_ROOT` mock `/sys`+`/proc`+`/etc/asusd` & `make tuitest-offline`):**
  - Added `ut_sys_root()` / `ut_sys_path()` / `ut_sys_unroot()` (`src/util.{h,c}` + hooks in `settings.c`, `hw.c`, `hw_sensors.c`, `hw_asusd.c`, `control.c`, `daeboard.c`, `editor_daeboard.c`, `display.c`, `main.c`): when `CTRON_SYSFS_ROOT` is set to an absolute path, `/sys/`, `/proc/` and `/etc/asusd/` reads/writes resolve beneath that directory (cached device paths stay canonical `"/sys/..."` even under >270-byte mock roots, `"/"` normalises cleanly without double slashes, and `hw_hwmon_path*` / `power_supply_find` / `hw_cached_*` fail closed on truncation) while `sudo -n`, real `/dev/input` keyboard sniffing, and host daemons (`asusctl`, `busctl`, `nvidia-smi`, `ryzenadj`, display compositors, `daeboard`) are hard-disabled (`SECURITY.md` §2.4, `man/ctron.1`).
  - Added `tests/test_sysfs_mock.c` exercising real `hw_init()`, 2-tick `hw_refresh_fast()`, `hw_refresh_live()`, live `hwmon` renumbering (`hwmon0 → hwmon9`), direct `ctrl_*()` write/read-back across profile/EPP governor unlock/boost/batched CPU ceilings/battery/panel-OD/kbd/armoury PPT/fan curves, `cmd_run()` + `mode_apply()` + `.ctr` snapshot round-trip, and read-only privilege-denial without `sudo`.
  - Added `--offline` mode (`MockSysfsRoot`) to `scripts/tui_smoke.py` and `make tuitest-offline` so all 18 TUI smoke flows (76 checks) run hermetically without real ASUS hardware.

### Changed
- **Reorganized `5 Telemetry` CPU power & performance layout + added direct `CPU POWER` and total `IOD / SOC` (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`):** split the mixed `── performance & power ──` block in `TELEMETRY · CPU` into separate, logically ordered `── power ──` (`APU PPT` → `CPU POWER` [`VDDCR_VDD` rail] → `CPU CORES` [`Σ CORE_POWER`, matching `CCD1 + CCD2`] → `IOD / SOC` [total I/O Die: `VDDCR_SOC + VDDCR_MISC + VDDIO/PHY`, closing `CPU POWER + IOD / SOC == APU PPT`] → `VCORE`) and `── performance ──` (`CLOCK`, `AVG UTIL`, `BUSIEST`, `LOAD 1M`, `PSI CPU`) sections, parsed `VDDCR_MISC` (`0x058`) and total `iod_mw` (`0x054..0x064`) with `SoC … W @ … V · Misc … W` breakdown in `── hardware ──` and `--status` `CPU SMU`, added `TS_CPU_PWR_MW`/`TS_CPU_IOD_MW` and pure `hw_core_pwr_sum_mw()`, hid the `1 CCD` label in `── hardware ──` on monolithic single-L3 CPUs lacking `Tccd*`, and reordered the overview `CPU` card cleanly.
- **Split `tests/test_core.c` into topic-based test suites (`tests/test_harness.h`, `tests/test_core.c`, `tests/test_fan.c`, `tests/test_util_config.c`, `tests/test_hw_parse.c`, `tests/test_snapshots.c`, `tests/test_sysfs_mock.c`, `Makefile`):** broke the 3,989-line monolith into six focused suites driving the single `build/test_core` runner.
- **Modular hardware read layer & zero hidden `static` caches (`src/hw.{h,c}`, `src/hw_internal.h`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/hw_asusd.c`, `Makefile`, `tests/test_core.c`):** split the 3,012-line `src/hw.c` into four cohesive units (`hw.c`, pure `hw_parse.c`, `hw_sensors.c`, `hw_asusd.c`) and moved all eight function-local/file-scope mutable caches (NVIDIA PCI runtime path & 2 s `nvidia-smi` cache, `amdgpu` DRM device path, `k10temp` `Tccd` channel map, `ryzen_smu` PM table version & 5 s retry timer, `/proc/stat` jiffy baseline, `cpu_limits_sweep` timestamp, and `hw_topology_build()` scratch buffers) into per-instance `hw_state_t` (`hw->paths` / `hw->cache`, reset via `hw_cache_reset()`) or local init-only buffers — zero mutable static state across `hw*.o`, ready for isolated mock-sysfs testing.

### Fixed
- **Phantom unplugged USB-C PD input watts (`src/hw_sensors.c`):** `read_pd_ports()` summed `voltage_now × current_now` on every `type=USB` UCSI supply even when `online=0` (e.g., an unplugged port carrying a stale `5 V × 3 A` descriptor reported `15.0 W` input); `read_pd_ports()` now checks `online` when present and only counts online ports toward `pd_in_mw`.
- **`APU PPT` capped/wrapped at `65.535 W` on Raphael / Dragon Range (`src/hw.h`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/ui/panel_telem_full.c`, `src/main.c`, `HARDWARE.md`):** on `1002:164E` (`yellow_carp` SMU), `amdgpu` hwmon `power1_input` reads `CurrentSocketPower` from a `uint16_t` milliwatt field (`0..65535 mW`), wrapping modulo `65.536 W` whenever total package power exceeds `65.535 W` — causing `APU PPT` to cap at `~65 W` while `CPU CORES` (`ryzen_smu` `VDDCR_VDD`) honestly reached `100 W`. Added pure, unit-tested `hw_apu_ppt_mw()` preferring 32-bit float `ryzen_smu` `SOCKET_POWER` (`0x068`) over `amdgpu` `power1_input` across `5 Telemetry` (`TS_IGPU_MW`) and `--csv` (`apu_ppt_mw`), falling back honestly to `amdgpu` `power1_input` when `ryzen_smu` is absent.
- **`flow_power_revert_and_boot_snap` in `scripts/tui_smoke.py` depended on live PPT state:** stepping `PW_PRESET` assumed the host was not already in `B60` (`60/75/75 W`) or `Q45`; it now types an exact `53 W` SPL value (`e`) so `make tuitest` passes regardless of the machine's active PPT preset.
- **Missing NULL guards in `hw_parse_gpu_csv()` (`src/hw_parse.c`):** writing parsed `temp`/`mw`/`mhz`/`util`/`vram_used`/`vram_total` values now checks each output pointer for `NULL` consistently with the top-of-function reset block (surfaced by `clang --analyze` on the isolated unit).

### Documentation
- **Monolithic AMD APU telemetry capture & comparison guide (`docs/monolithic-telemetry-test.md`):** standalone Turkish field-test runbook with read-only Python capture scripts (CPU idle/load/pinned-core + active iGPU/VCN/DPM/`pm_table` diffs and TUI checklist) for comparing monolithic Ryzen APUs against the chiplet Dragon Range reference before implementing monolithic PM table offsets and the unified iGPU telemetry upgrade.
- **Intel CPU & unified hybrid topology design spec (`docs/design-intel-hybrid-cpu.md`, `NEXT.md`):** documented the two-phase `v0.17.0` plan for Intel Core / Core Ultra and hybrid AMD (Zen 4c/5c) support — `coretemp` package + `temp*_label` glob rootless per-core temps (`core_sysfs_id[i]`), `intel_pstate/no_turbo` + honest EPP `default`/`unknown`, per-CPU `cpu_mhz_core_max[]` (incl. `cf_clamp()`) and `(core_kind, l3_domain)` grouping (`P-CORES`/`E-CORES`/`LP-E`, `ZEN`/`ZEN-C`, `CCD`, symbolic `grp_tok[][]` `.ctr` preservation), `PL1/PL2/PL3` (`--pl`, `pl_n == 2` across `panel_workspace`/`modes`/`settings`/`profile`, `asus-armoury` 2/3-limit + `intel-rapl` MSR/MMIO + `ut_read_u64()` wrap-around-safe `energy_uj`), mainline `TCC Offset` `--cpu-temp`, `i915`/`xe` iGPU clocks, clean vendor-neutral CLI/JSON/CSV/settings renaming table, `contrib/` privilege rules, 5 hermetic `CTRON_SYSFS_ROOT` mock profiles, an 8-point `§12` field-verification checklist, and a read-only Intel/hybrid-AMD sysfs capture command.
- **Revamped `README.md`, added `docs/tui-display.png` & generalized hardware identifiers:** expanded and restyled the landing page with centered `flat-square` badges, section jump bar, design principles, full 5-view TUI walkthrough with captioned screenshots for every view (including a newly captured `3 Display & Light` screenshot), categorized keymap, installation/packaging/systemd guides, side-by-side `modes.ini` & `.ctr` snapshot examples, privilege chain & `ryzen_smu` notes, color-coded compatibility matrix (laptop/OS/CPU/GPU/desktop), and collapsible reference blocks; generalized personal laptop/CPU/GPU model codes across all docs, code comments, test/smoke fixtures, contrib/issue templates, and the top-left header bar of all five `docs/tui-*.png` screenshots to `ASUS TUF A-series`; updated remaining `--ppt` examples in `CONTRIBUTING.md` and `.github/ISSUE_TEMPLATE/hardware_report.yml` to `--pl`.

## [0.15.2] — 2026-12-04

### Added
- **The TUI smoke test covers live resize, terminal hangup and the largest poll interval (`scripts/tui_smoke.py`):** `flow_live_resize` resizes the pty under the running TUI at `poll_ms = 2000` (160×50 → 80 columns → back), requiring the layout to switch within 1 s with zero stale-layout frames painted in between. `flow_terminal_hangup` closes the terminal and expects a clean exit within 5 s (through `v0.15.0` the TUI spun forever). `flow_poll_ceiling` runs the TUI at `poll_ms = 2000` and fails if it leaves on its own or spins. Each flow was checked against a planted regression. Flow substrings after the binary path select a subset (`scripts/tui_smoke.py build/ctron resize hangup`); the suite is 18 flows and 76 checks.

### Fixed
- **TUI leaving on its own about one second after start with `poll_ms = 2000` (`src/util.{h,c}`, `src/ui/ui.c`, `tests/test_core.c`) — a `v0.15.1` regression.** The main loop built its wait deadline by adding the poll interval to `tv_nsec` and carrying once. At the largest interval the settings allow (2000 ms) that left `tv_nsec` above one second, so every `notcurses_get()` failed with `EINVAL` and returned at once. Through `v0.15.0` the same setting made the TUI spin at 100 % of one core; the error-streak guard added in `v0.15.1` turned that into a clean exit. The deadline is now built by `ut_ts_add_ms()` (whole seconds first, so one carry always suffices; unit-tested for every interval).
- **Stale layout painted for one poll interval after a live terminal resize (`src/ui/ui.c`, `scripts/tui_smoke.py`):** `NCKEY_RESIZE` arrived while `stdn` still held the previous dimensions, so `ui_run()` drew the old layout at the new size and waited up to `poll_ms` (2 s at `poll_ms = 2000`) before laying out at the new geometry. `NCKEY_RESIZE` is now drained through the input loop and synced via `ncpile_render(stdn)` before drawing (updating `stdn` geometry without rasterizing a stale frame while the next `notcurses_render()` still emits a full repaint), with an immediate post-render retry if the terminal resizes mid-frame and an `NCKEY_EOF` check inside the drain loop. Measured at `poll_ms = 2000`: 2153 ms + stale rail → 50–100 ms with zero stale frame.
- **`flow_snapshots` in the smoke test depended on the machine's live state:** it looked for `(skip)` in the differential output, which never contains the needle while the live profile is `Quiet` (the shared `i` cell is not re-emitted), and stepped the keyboard colour assuming the live one was `Ice`. It now judges a full repaint and types the colour, so `make tuitest` passes with a `Quiet` profile and a red keyboard as well.

### Documentation
- `NEXT.md` 9 closed: `contrib/PKGBUILD` was built for the first time from
  the real tag source (`git+https://…#tag=v0.15.1`, `makepkg -f`, build
  only): 0 warnings, `check()` green inside the build, the packaged binary
  reporting `0.15.1`, every plain file and the gunzipped man page
  byte-identical to the tagged tree. `namcap` is still not installed, so
  the package remains unlinted.

## [0.15.1] — 2026-12-04

### Fixed
- **`--dry-run` is no longer ignored by the destructive subcommands (`src/main.c`, `man/ctron.1`, `README.md`, `completions/`, `scripts/completion_test.py`):**
  `snapshot delete <name> --dry-run`, `fancurve delete <name> --dry-run`, `mode add … --dry-run` and `mode delete <name> --dry-run` now validate exactly like the real run (bad name/steps, table full, missing entry) and print `dry-run: would delete/add …` without touching any file; real `snapshot|fancurve delete` failures print an honest error instead of exiting 1 silently. `--help`/synopsis annotate the widened scope (`apply|delete [--dry-run]`), the man page documents it per subcommand, and bash/zsh/fish now offer `--dry-run` after `delete` (and `mode add|delete`) — `make comptest` grew to 63 checks per shell.
- **`--ppt on` with nothing to restore is no longer a silent no-op (`src/cmds.c`, `tests/test_core.c`):** without same-boot saved limits it refuses with `ppt on: nothing to restore (no limits applied this boot — set Q45/B60/P80 or spl,sppt,fppt)` and exit 1, with the same verdict under `--dry-run` (the `1 Power` row keeps its event-log behavior).
- **`--tui` without a terminal now exits 2 (`src/main.c`, `man/ctron.1`):** a usage error like the no-argument path, per the documented exit-code contract.
- **Live terminal resize + the stdin-death spin (`src/ui/ui.c`):** `NCOPTION_NO_WINCH_SIGHANDLER` is gone, so a live resize arrives as `NCKEY_RESIZE` and the whole layout redraws immediately (pty-verified: content past the old 100th column right after the signal). When the terminal goes away (closed pty, ssh drop) notcurses delivers `NCKEY_EOF` on every call — the input drain now leaves through the clean shutdown path instead of spinning at 100 % CPU forever (pty-verified: self-exit in 0.2 s, exit 0), and a 100-streak of `notcurses_get()` error returns exits gracefully too.
- **EPP `-EBUSY` governor lock, per-CPU `boost` divergence & kernel `7.3.6` `2401 MHz` `processor_thermal` QoS latch (`src/util.{h,c}`, `src/hw.{h,c}`, `src/control.{h,c}`, `src/profile.c`, `src/modes.c`, `src/ui/panel_workspace.c`, `contrib/ctron.tmpfiles.conf`, `SECURITY.md`):**
  - `ctrl_set_epp()` now unlocks `scaling_governor` from `"performance"` to `"powersave"` on `amd-pstate-epp` / `intel_pstate` before writing non-`performance` EPP hints (resolving `power-profiles-daemon` locking EPP on `Performance`) and verifies read-back across all present CPUs.
  - `hw_cpu_boost_read_live()` and `ctrl_set_cpu_boost()` now reconcile global `/sys/devices/system/cpu/cpufreq/boost` with per-policy `cpuN/cpufreq/boost` (ordering global `1` before per-CPU `1` so `store_local_boost` never fails with `-EINVAL`), and `hw_init()` / `cpu_limits_sweep()` also read `amd_pstate_max_freq` so `cpu_mhz_max` (`5386 MHz`) is known even when launched under `Quiet`.
  - `ctrl_apply_cpu_ceilings()`, `ctrl_set_cpu_max_mhz_list()`, and `ctrl_set_cpu_boost(true)` detect and clear stale `drivers/acpi/processor_thermal.c` `cur_state = 0` `FREQ_QOS_MAX` latches (`2401 MHz` after passive cooling or suspend/resume under `power-saver`) by refreshing `/sys/devices/system/cpu/cpuN/firmware_node/thermal_cooling/cur_state` with `"0"` when `cur_state == 0` and `scaling_max_freq < min(requested, cpuinfo_max_freq)` (never overriding active passive throttling `cur_state > 0`).
  - `sysfs_write_paths()` / `ut_write_via_argv_err()` classify `tee:` kernel rejections (`-EBUSY` / `-EINVAL`) separately from `sudo:` refusals, eliminating the 32× per-CPU `sudo` fallback storm and false exit-code `3` privilege-denial flags, and `1 Power` / `.ctr` / `mode` applies settle `300 ms` after profile switches and apply `cpu-boost` before `freq`.

### Documentation
- `HARDWARE.md` (EN + TR), `NEXT.md`, and `HANDOFF.md`: documented the
  ASUS TUF A-series (kernel `7.3.6-3-cachyos`, `power-profiles-daemon 0.30`) root-cause
  diagnosis for `amd-pstate-epp` locking EPP writes (`-EBUSY`) under
  `scaling_governor = performance`, per-CPU `policyN/boost` vs global
  `cpufreq/boost` divergence on `Quiet`/`power-saver`, and the kernel
  `processor_thermal` (`cpufreq_set_cur_state(0)`) `2401 MHz` `FREQ_QOS_MAX`
  latch — including one-line sysfs diagnostic and rebootless recovery
  commands plus planned `ctron` fixes.

## [0.15.0] — 2026-11-29

### Added
- **Snapshot core-identity v2, `# topo:` topology fingerprint & unified pre-apply validation (`src/hw.{h,c}`, `src/control.{h,c}`, `src/cmds.c`, `src/modes.c`, `src/profile.{h,c}`, `src/main.c`, `src/ui/ui.c`, `src/ui/ui_internal.h`, `src/ui/panel_profiles.c`, `src/ui/editor_corefreq.c`, `man/ctron.1`, `README.md`, `HARDWARE.md`, `docs/design-snapshot-topology-v2.md`):**
  - Replaced per-thread `.ctr` CPU-ceiling bloat with a 3-tier model: aggregate `freq = <mhz>`, CCD-level `freq = ccd <n> <mhz>`, and canonical physical-core `freq = core <cpu-id> <mhz>` (automatically expanding SMT siblings via `hw_cpu_sibling()` at apply time across snapshots, `modes.ini`, and `--freq core`). Legacy 32-line v1 `.ctr` files parse seamlessly and fold cleanly on re-save without losing `ccd` + `core` exceptions (`freq = 5000, ccd 1 = 3600, core 8 = 5000`) or promoting selective `freq = 0` snapshots to aggregate.
  - Added pure `hw_topology_fingerprint()` (`"32t/16c/8+8"`, `"20t/10c/6+4"`, `"16t/8c/8"`, `"/adj"` for adjacent SMT, `"@<ranges>"` for sparse hotplug lists, `"Nt/odd"` fallback) written as `# topo:` in `.ctr` headers: aggregate and `ccd` rules carry across BIOS core trims (`8+8` → `6+6`, `6+4`, `5+5`), while `8+0` rejects an absent `ccd 1` and `# topo:` blocks shifted per-core IDs even when the numeric CPU ID still exists.
  - Unified `profile_dry_run()` and `profile_import()` onto a single strict `profile_plan_build()` pre-validation pass (and added `mode_dry_run()` pre-check in `mode_apply()`), refusing any invalid or topology-mismatched snapshot/mode before touching hardware, and added batched `ctrl_apply_cpu_ceilings()` / `ctrl_set_cpu_max_mhz_list()` so equal-MHz CPUs write in one `tee` invocation.
  - Added unmapped-rule preservation in `4 Snapshots` (`SNAPSHOT CORE LIMITS`): absent `ccd` and absent/mismatched `core` entries render with dim `✗` (`x` consciously drops them, while untouched open → `Esc` → `w` preserves both the foreign rules and the original `# topo:` header), and unified `profile_export()` onto `profile_save_meta()`.
- **Native `ryzen_smu` SMU write backend (`HW_PPT_RYZEN_SMU`), live SMU limit read-back & `--cpu-temp` (`Tctl`) thermal ceiling (`src/util.{h,c}`, `src/hw.{h,c}`, `src/control.{h,c}`, `src/cmds.c`, `src/modes.{h,c}`, `src/profile.{h,c}`, `src/settings.c`, `src/main.c`, `src/ui/panel_workspace.c`, `src/ui/panel_profiles.c`, `contrib/`, `man/ctron.1`, `completions/`):**
  - Eliminated mandatory `ryzenadj` dependency on supported AMD laptops: when `/sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}` is present on a recognized codename (`hw_ryzen_smu_mp1_ops()`: Raphael/Dragon Range `20/2` and Rembrandt/Cezanne/Phoenix/HawkPoint `11|14|21|24`), `ctron` writes CPU PPT (`SPL`/`SPPT`/`FPPT`) and `Tctl` directly through the kernel's `amd_smu_mutex`-protected MP1 mailbox via binary-safe `ut_write_bin()` / `ut_write_bytes_via_argv()` (or root-owned `contrib/ctron-ppt`), keeping `ryzenadj` only as an optional fallback.
  - Added live rootless read-back of active SMU `SPL` (`0x000`), `FPPT` (`0x008`), `SPPT` (`0x010`), and `THM_LIMIT_CORE` / `Tctl` ceiling (`0x028`) from `/sys/kernel/ryzen_smu_drv/pm_table` (`0x00540208`), verifying PPT (`±1 W`) and `Tctl` (`±1 °C`) writes by reading back (`hw_smu_limits_read_live()`) and updating `1 Power`, `--status [--json]`, and `--doctor [--json]` live on external `Fn+F5` profile switches without phantom dirty state.
  - Added end-to-end **CPU temperature ceiling (`--cpu-temp <60..95|off>`)**: `CPU temp limit` row in `1 Power` (`h`/`l` ±1 °C, `e` exact typing) and `4 Snapshots` (`SF_CPU_TEMP`), `cpu-temp` key in `modes.ini` (with `MS_CPUTEMP` drift tracking) and `.ctr` snapshots, same-boot `last_cpu_temp` memory when kernel read-back is absent, `contrib/ctron-ppt tctl <60..95>`, `man/ctron.1`, `README.md`, and bash/zsh/fish completions.
  - Raised generic non-armoury PPT clamp ceilings from `90/120/120 W` to `120/135/150 W` so stock Dragon Range `Performance` limits (`100/115/135 W` on ASUS TUF A-series) are representable without clamping while keeping `--ppt off` refused when BIOS `max_value` is `ENODEV`.
- **Rootless CPU core & rail voltage telemetry (`src/hw.{h,c}`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`):**
  - Parsed live `VDDCR_VDD` (`0x0bc`), `VDDCR_SOC` (`0x0d0`), and per-core `CORE_VOLTAGE[0..15]` (`0x4e8`, mapping sleeping/disabled `0.000 V` cores honestly to `--`) from `ryzen_smu` `pm_table` (`0x00540208`).
  - Added `TS_CPU_VOLT_MV` (`VCORE` `%.3f V` with `MIN / AVG / MAX` stats and high-VID zone colouring), `SoC %.3f V` + `Tctl lim` in `── hardware ──`, per-core `VOLT` column (`%.3fV` wide / `%.2fV` medium) in `5 Telemetry` expanded CPU detail, and `CPU SMU` / `cpu_smu` voltage fields in `--status` and `--status --json`.
- **Expanded `5 Telemetry` CPU detail view & optional `ryzen_smu` per-core temperatures and power (`src/hw.{h,c}`, `src/telem.h`, `src/main.c`, `src/ui/panel_telem_full.c`):**
  - Added `TS_CPU_CCD1` (`cpu_ccd1_temp`), `TS_CPU_CCD2` (`cpu_ccd2_temp`), `TS_CPU_CORES_MW` (`cpu_cores_mw`), and `TS_CPU_SOC_MW` (`cpu_soc_mw`) telemetry series with full 60 s window & since-reset `MIN / AVG / MAX` stats and threshold colouring, plus `0.1 °C` millidegree precision (`cpu_temp_mc`, `cpu_temp_ccd1_mc`, `cpu_temp_ccd2_mc`) for `k10temp` `Tctl` and `Tccd1`/`Tccd2`.
  - Generalized `k10temp` `Tccd` channel discovery (`temp2..temp10` verified via pure `hw_parse_tccd_label()`, re-probed automatically if hwmon renumbers after suspend/resume) and added pure `hw_ccd_stats()` per-CCD live util/clock aggregation.
  - Added optional, rootless **`ryzen_smu` PM table reader** from `/sys/kernel/ryzen_smu_drv/pm_table` (mode `0444`, zero sudo, 5 s absence throttle, strictly version-gated via pure `hw_ryzen_smu_ver_supported()` / `hw_parse_ryzen_smu_pm()` — `0x00540208` Raphael/Dragon Range: `0x050` `VDDCR_VDD` CPU cores rail, `0x054` `VDDCR_SOC` SoC/I/O-die + iGPU rail, `0x068` `SOCKET_POWER` package total, `0x4a8` `CORE_POWER[16]`, `0x528` `CORE_TEMP[16]`, all live-verified via core-pinned load tests) and reported `ryzen_smu` capability in `--doctor` / `--doctor --json`.
  - Reorganized the expanded `TELEMETRY · CPU` page (`detail_cpu`, leaving the 8-card overview grid untouched) into `thermals` (`TCTL`, `TCCD1`, `TCCD2`), `performance & power` (`CLOCK`, `APU PPT`, optional `CPU CORES` / `SOC+IGPU`, `AVG UTIL`, `BUSIEST`, `LOAD 1M`, `PSI CPU`), compact `hardware` context (live or same-boot `(set)` PPT plus `SMU pkg W` when available), and a **per-CCD grouped live core table** (`CCD1` / `CCD2` side-by-side on normal widths, 2-col on single-CCD, compact fallback at 80×24) with each CCD's zone-coloured temperature + summed core watts + avg util + peak clock on the header and per-core `TEMP` + `PWR` (when `ryzen_smu` is loaded), util %, zone-coloured load bar, live clock, and `CAP` (`scaling_max_freq`, highlighted when clamped).

### Fixed
- **Runtime CPU hotplug jiffy delta initialization (`src/hw.c`):** `read_core_now()` now initializes `busy[]`/`total[]` and offline `s_busy[]`/`s_total[]` slots to `-1`, preventing uninitialized stack reads or bogus utilisation spikes when an offline CPU thread vanishes from `/proc/stat` and later returns online.
- **SMU PPT / `Tctl` clobber on profile transitions (`src/ui/panel_workspace.c`, `src/profile.c`, `src/modes.c`, `src/hw.c`):** `pw_apply_writes()` previously ran `ctrl_set_asusd_auto()` (`asusctl profile set`) *after* `ctrl_set_ppt()`, immediately resetting SMU watt limits back to firmware defaults, and `hw_refresh_live()` overwrote live `ppt_*` with `-1` from stale `nb-wmi` nodes. Profile and `asusd` auto-profile writes now always execute and settle *before* SMU `PPT` and `cpu-temp` writes across `1 Power`, `.ctr` snapshot imports, and `modes.ini` bundles, and `hw_refresh_live()` preserves live `pm_table` SMU limits.
- **Single-CCD & dynamic CPPC smoke-test compatibility (`scripts/tui_smoke.py`):** Removed hardcoded 2-CCD (`CCD1` header / 16-thread) and `5386 MHz` assumptions so `make tuitest` passes on both 1-CCD (`8c/16t`, BIOS CCD2 disabled / ASUS TUF A-series (Hyprland)) and 2-CCD (`16c/32t`) setups.
- **Wide-terminal detail separator truncation (`src/ui/panel_telem_full.c`):** `dt_sep()` now draws its trailing rule via `ui_hline()` instead of building a 3-byte-per-cell UTF-8 string into `ui_putln()`'s 256-byte buffer, so section dividers span the full content width cleanly past 85 columns on all detail pages.

---

## [0.14.0] — 2026-11-26

Packaging release: one version source, a standard install layout, a man
page, shell completions for three shells, and the privilege helpers that
let a machine drop most of its `sudo` rules. Nothing changed in what the
TUI can do.

### Added
- **Single `VERSION` file and a standard `Makefile` install (`VERSION`,
  `Makefile`, `src/main.c`, `flake.nix`, `scripts/check-version.sh`,
  `scripts/check-help.sh`):**
  - The version is written once, in the `VERSION` file at the repository
    root; the Makefile hands it to the compiler as `-DCTRON_VERSION`,
    outside `CFLAGS`, so a `make CFLAGS=...` override cannot drop it. A
    build outside `make` reports `dev` instead of guessing.
  - `make install` honours `PREFIX`, `DESTDIR`, `BINDIR`, `MANDIR` and
    `DATADIR`. The default stays the user-local layout and now also
    installs the man page and the bash/zsh/fish completions under
    `~/.local/share`. `STRIP=0` keeps the symbols for packagers, `make
    uninstall` removes exactly what was installed, and the link rule
    honours `LDFLAGS`.
  - `make check-version` fails when `VERSION`, the README badge,
    `flake.nix`, `contrib/PKGBUILD` or the newest dated `CHANGELOG.md`
    heading disagree; `make check-help` fails when the README flag block
    is no longer byte-identical to `ctron --help`.
- **Man page (`man/ctron.1`):** every flag and subcommand with the shape
  of its value, the exit codes, environment variables, files, the TUI
  keys and examples. Plain ASCII roff; renders without warnings.
- **Shell completions (`completions/`, `scripts/completion_test.py`):**
  bash, zsh and fish complete the flags, their values, the `mode` /
  `snapshot` / `fancurve` subcommands and the names of the user's own
  modes, snapshots and saved fan curves. The names are read from the
  config directory, never through ctron, whose subcommands initialise
  the hardware layer (an nvidia-smi query) and can create files on a
  fresh machine. `--dry-run` is offered for `apply` only, because under
  it `delete` would act for real. `make comptest` drives all three shells
  the way Tab reaches them (61 checks each) and takes the flag list from
  the binary, so a flag without a completion fails the test.
- **Privilege helpers (`contrib/`):**
  - `99-ctron.rules` + `ctron.tmpfiles.conf` give one group write access
    to exactly the sysfs nodes ctron writes — CPU ceilings and EPP,
    boost, platform profile, the asus-nb-wmi PPT / overdrive / NVIDIA
    nodes, the asus-armoury PPT values, the battery charge limit and the
    fan-curve points — so those writes need no `sudo` rule. Two
    measurements shaped the design (ASUS TUF A-series, kernel 7.3.1, systemd 262):
    udev's `GROUP=`/`MODE=` apply to the device node in `/dev` only,
    never to sysfs attributes; and the ASUS nodes appear after
    `systemd-tmpfiles-setup` has finished (2.2 s vs 5.1 s), so a udev
    rule re-applies the list when the devices show up. Details and the
    limits of what was verified: `SECURITY.md` 4.6.
  - `ctron-ppt`: the three-integer wrapper of `SECURITY.md` 4.3 as a
    file, stricter than the snippet (positive decimal integers of at
    most six digits, ryzenadj named by absolute path).
  - `sudoers.ctron.example`: the `SECURITY.md` 4.2 ruleset as a file to
    copy through `visudo`, with the daeboard warning and a NixOS note.
  - `ctron.desktop`: a launcher entry (`Terminal=true`). `make install`
    deliberately places none, so a hand-edited
    `~/.local/share/applications/ctron.desktop` is never overwritten.
  - `PKGBUILD`: the Arch package from a release tag, with the unit tests
    as `check()`, the launcher entry and the two optional systemd units
    included, and the privilege helpers under
    `/usr/share/doc/ctron/contrib`.
- **`CONTRIBUTING.md` and a hardware-report issue form**
  (`.github/ISSUE_TEMPLATE/hardware_report.yml`).

### Changed
- **`ctron --help` reads `mode list|show <name>|add <name> <steps>|delete
  <name>`.** It said `<n>`; the subcommands take names.
- **`ctron-toggle` finds ctron when it is not in `~/.local/bin`:** a home
  copy still wins, otherwise the one on `PATH` — the packaged
  `/usr/bin/ctron`.
- **Documentation:** `SECURITY.md` gained section 4.6 and lost a stale
  note (the `"no sudo"` setting has gated every privileged path since
  v0.10.0, not only `ut_priv_write`); the README install and packaging
  section was rewritten and its sentence about PPT limits without BIOS
  values corrected (v0.13.0 refuses `--ppt off` there); `AGENTS.md`
  gained rules 6–9; `NEXT.md` lists what is still open after this
  release, including three findings verified against the code
  (`--dry-run` is ignored by `delete` / `add`, `--ppt on` without saved
  values is a silent no-op, live resize and the stdin hang-up spin).

### Not verified here
- The udev rule's boot path — udev running `RUN`, the one-second timer
  firing — needs root and has not been exercised on a real boot.
- `contrib/PKGBUILD` was built with `makepkg` from a local git source; the
  `git+https://…#tag=` source can only be tried once the tag is pushed.
  `shellcheck` and `namcap` are not installed on the build machine.

---

## [0.13.0] — 2026-11-25

### Added
- **Boot Snapshot preference & `--apply-startup` (`settings.{h,c}`, `profile.{h,c}`,
  `panel_settings.c`, `main.c`, `contrib/`):**
  - Added **Boot snapshot** row under `,` Preferences (defaults to `off`,
    cycles `off` + existing `.ctr` snapshots, shows `(missing!)` if removed
    externally, persists immediately to `settings.ini`, and auto-syncs on
    `profile_rename()` / clears to `off` on `profile_delete()`).
  - Added `ctron --apply-startup [--dry-run]` (no-op exit `0` when `off`),
    `boot snapshot` reporting in `--doctor` / `--doctor --json`, and optional
    zero-daemon oneshot systemd templates `contrib/ctron-startup.service`
    (`--user`, login) and `contrib/ctron-resume@.service` (system, post-suspend).
- **Same-boot memory for write-only PPT & GPU clock lock (`hw.h`, `control.c`,
  `settings.{h,c}`, `panel_workspace.c`, `ui.c`):**
  - Successful PPT (`SPL`/`SPPT`/`FPPT` or `PPT limits off`) and NVIDIA GPU
    clock lock writes are stored on `hw_state_t` (`ppt_set_*`, `gpu_clock_lock`)
    and persisted in `settings.ini` tagged with Linux's `/proc/sys/kernel/random/boot_id`.
  - Reopening `ctron` in the same boot honestly shows those remembered values
    as `(set)` with zero auto-writes on startup; after a reboot (new `boot_id`),
    volatile entries are ignored cleanly and `--status --json` never fabricates
    live kernel reads.
- **Saved Fan Curves (`~/.config/ctron/fan_curves/*.fc`) & Split `4 Snapshots`
  Workspace (`profile.{h,c}`, `settings.{h,c}`, `panel_profiles.c`,
  `editor_fan.c`, `cmds.c`, `main.c`, `ui.c`):**
  - First-class reusable fan curve presets (`fcurve_*` CRUD, `group/name`
    subdirectories, `# saved:` / `# note:` headers, selective CPU/GPU `— (skip)`
    or `off (factory auto)` modes, and live diff badges `≡ live` / `Δ N`).
  - **Split left pane in `4 Snapshots`:** top half lists `SNAPSHOTS` (`.ctr`),
    bottom half lists `FAN CURVES` (`.fc`); `f` or clicking either header/row
    switches focus. Saved fan curves support the exact same management workflow
    as snapshots: `Enter` applies via background `APPLY_FAN_CURVE`, `s`/`n`
    saves from live (also `s` directly inside `2 Fans`), `r` renames, `c` sets
    notes, `uu` overwrites from live preserving notes, `dd` deletes, and `e`
    opens an 18-row interactive **Fan Curve Inspector & Editor** (`h`/`l` PWM,
    `<`/`>` °C, `e` exact `<temp> <pwm|pct%>`, `x` skip, `f` capture live, `m`
    cycle OEM references, `o` open directly in `2 Fans` graph, `w`/`Enter` save).
  - **Selectable inside Snapshots, `2 Fans`, and CLI:** in `EDIT SNAPSHOT` on
    `CPU fan curve` / `GPU fan curve`, `h`/`l` cycles OEM presets and saved fan
    curves (`[curve-name]`), `a` copies to both CPU + GPU, and `e` accepts a
    saved curve name or raw CSV. Also listed inside `2 Fans` → `m` (`FAN PRESETS
    & SAVED CURVES`) and exposed on CLI via `--fan <saved-curve>` and
    `ctron fancurve list|apply [--dry-run]|diff|export|delete <name>`.
- **Two-pane `4 Snapshots` Inspector & Interactive Field Editor (`panel_profiles.c`, `profile.{h,c}`):**
  - Replaced the single-column snapshot list with a Konsept C two-pane workspace:
    left pane lists snapshots with live diff count badges (`≡ live` / `Δ N`),
    right pane shows a 15-field live Inspector & Interactive Editor (`e` / `l`
    or click any field to edit).
  - Supports **selective / partial `.ctr` snapshots** via `profile_save_meta()`:
    pressing `x` / `Del` toggles any field to `— (skip)` so omitted hardware
    domains stay completely untouched on apply; `h`/`l` step values, `e` types
    exact values (`MHz`, `SPL,SPPT,FPPT` / `Q45`/`B60`/`P80`/`off`, `gpu-clock`,
    `Hz`, `battery %`), `f` captures live CPU/GPU fan curves or per-core caps,
    and `w`/`Enter` saves atomically.
  - **Double-`u` (`uu`) live overwrite:** overwrites the selected snapshot from
    fresh live hardware while preserving its `# note:` header.
- **Snapshot scope widened to everything the Power and Display & Light views
  can write (`profile.{h,c}`, `panel_profiles.c`, `editor_corefreq.c`):**
  - **Keyboard colour (`aura = static <hex>` in `[light]`)**: captured from the
    live keyboard, diffed against it, stepped (`h`/`l` walk the 8 preset
    colours), typed (`static 1a2b3c`, `breathe red`), or captured with `f`.
  - **asusd power-source profiles (`ac-profile` / `battery-profile`)**: the
    two POWER rows that snapshots could not carry; `off|Quiet|Balanced|
    Performance` each, omitted (`—`) unless the snapshot names them.
  - **Per-core ceilings can now be assigned from the Snapshot Editor**, not
    only captured from live hardware: `c` on the `CPU ceiling` row opens the
    CORE LIMITS grid in snapshot mode (`h`/`l`, `e`, `a`/`A`, `o`, `x` to drop
    a thread, `r` undo) over its own `prof_cf_staged[]` pool, so a snapshot
    edit is never a pending POWER write; `e` accepts joined rules —
    `5386`, `core <cpu-id> <mhz>` (SMT sibling included), `ccd <n> <mhz>`,
    `max`, `clear` — validated as a whole by the new pure
    `profile_core_rule()`.
- **Keyboard LED state is now read (`hw.c`, `hw.h`):** asusd's TUF aura
  interface (`LedModeData`, `SupportedBasicModes` over D-Bus, with
  `/etc/asusd/aura_tuf.ron` as the daemon-down fallback) fills
  `hw->aura_mode` / `aura_rgb` / `aura_modes`; `--status` prints an `Aura`
  line, `--status --json` a `keyboard.aura` object, `--doctor` the interface
  and its effect list. While daeboard is up nothing is read (it owns the
  keyboard). Pure parsers `hw_aura_dbus_parse()`, `hw_aura_modes_parse()`,
  `hw_aura_ron_parse()` are unit-tested against the exact asusctl 6.5.0
  output of ASUS TUF A-series.

### Changed
- **Snapshot Editor PPT row steps watts, not presets (`panel_profiles.c`):**
  `h`/`l` no longer jumps between the Q45/B60/P80/off presets — one step
  could replace hand-entered watts wholesale (a typed `50,60,70` snapped
  straight to B60's `60/75/75` or P80). The row now steps all three watt
  limits in 5 W increments inside `1 Power`'s own windows
  (`ctrl_ppt_limits`) with the `fppt >= sppt >= spl` ordering
  (`ctrl_ppt_order`), entering from `off`/omitted at the live values or
  `60/75/75`. `e` is the manual path — `SPL,SPPT,FPPT`, one value for all
  three, or `off`; `Q45`/`B60`/`P80` still parse as typing shortcuts, they
  just no longer own the stepping.
- **`3 Display & Light` AURA rows show the real keyboard (`panel_workspace.c`):**
  the colour rows start from what the keyboard shows (an untouched custom
  colour is displayed as `#rrggbb (live)`), and on a keyboard whose effect
  list is just `static` the `Aura effect` row says so instead of cycling
  through 11 effects the hardware will reject.
- **`aura` command semantics (`cmds.c`, `control.c`):** `aura = <effect> <hex>`
  now applies that effect with that hex (it used to force `static` for any
  hex value); `--dry-run` and the real write share one verdict, so an effect
  the keyboard does not offer fails both without touching asusctl.
- **README visuals refreshed for the v0.12.0 Konsept C TUI:** re-shot
  `docs/tui-{fan,power,telem}.png` (rail + workspace layout, inline
  `CORE LIMITS`, 8-section Telemetry grid), added a `docs/tui-snap.png`
  two-pane Snapshots inspector image to the README, and added an opt-in
  `CTRON_SHOT_CONFIG=<dir>` to `scripts/tui_screenshot.py` for shooting
  against a pre-seeded config.
- `docs/tui-snap.png` re-shot for the 15-field inspector.

### Fixed
- **`1 Power` / `CORE LIMITS` / `3 Display & Light` `r` revert & honest PPT
  (`panel_workspace.c`, `editor_corefreq.c`, `control.{h,c}`, `cmds.c`,
  `settings.c`, `ui.c`, `main.c`):**
  - `pw_sync_from_hw()` now reverts `SPL`/`SPPT`/`FPPT` and `Presets` back to
    the real live or same-boot `(set)` baseline — or honest `--` (zero fake
    `45/55/55 W` values or highlighted `Q45` pill) when no PPT limit has been
    applied since boot; also reverts `Quick mode` (`ctl_mode_pick`) and
    `cpu_mhz_limit`.
  - Pressing `r` from either the Power list or the inline `CORE LIMITS` pane
    now runs unified `pw_revert_all()` (`hw_refresh_live` + full Power & core
    revert + toast/log), and `3 Display & Light` `r` now also resets `lt_eff`
    with live refresh + toast/log.
  - **Honest `PPT limits: off` lock when BIOS returns `ENODEV`:**
    `ctrl_ppt_limits()` now reports whether all three `asus-armoury`
    `max_value` files were actually read from BIOS. When unavailable (e.g.
    ASUS TUF A-series `ENODEV`), `1 Power` displays `-- (BIOS limits unavailable)` and
    both TUI and CLI (`--ppt off` / `--dry-run`) refuse instead of writing
    guessed `90/120/120 W` maxima; `--doctor` / `--doctor --json` report the
    BIOS limits status explicitly.
  - Added `-- → N W ●` / `(set) ●` staging indicators on unknown-live PPT rows,
    empty `e` input when editing from `--`, and missing `pw_recompute_dirty()`
    after `CORE LIMITS` exact `Enter` and `a`/`A` broadcasts.
  - Fixed `settings_load()` overwriting live `hw->cpu_mhz_limit` with stale
    values from `settings.ini` and removed the duplicate `settings_load()` call
    in `ui_run()`.
- **Fan curve subsystem overhaul (`fan.{h,c}`, `control.c`, `hw.c`,
  `editor_fan.c`):**
  - **Read-back verification & silent `asusctl` failure detection (`control.c`):**
    `asusctl 6.5.0` exits `0` even when printing `[ERROR asusctl]` (e.g. `< 8`
    curve points or D-Bus errors). `ctrl_fan_write()` now expands curves to 8
    hardware points (`fan_to_hw8()`), refreshes live `platform_profile` first,
    checks `asusctl` output via `asusctl_exec_ok()`, avoids clobbering stored
    curve points when a fan is set to factory auto (`pwmN_enable = 2`), bails
    fast on sysfs permission denial instead of 34 doomed `sudo -n` spawns, and
    verifies `pwm{1,2}_enable` + all 16 hwmon points on read-back.
  - **Uncorrupted OEM factory presets & real `stock` mode (`fan.c`,
    `control.c`):** `fan_preset_get()` now returns clean built-in OEM reference
    curves for `Quiet` / `Balanced` / `Performance` instead of reading back
    user-overwritten `/etc/asusd/fan_curves.ron` tables; `ctrl_fan_preset("stock")`
    genuinely restores `fan_cpu_on = fan_gpu_on = false` (EC auto).
  - **Curve normalization, left-nudge freeze & monotonic PWM (`fan.c`):**
    `fan_enforce_from()` / `fan_normalize()` now cascade colliding left/right
    neighbours outward without reordering nudged point indices, enforce
    monotonic non-decreasing PWM (`0..255`), and keep a 2-point minimum floor in
    `fan_del_point()`.
  - **`2 Fans` editor bugs (`editor_fan.c`, `hw.c`):** `+`/`a` now auto-places
    new points in the widest temperature gap instead of duplicating `fe_x` at
    `T+1`; editing a curve auto-stages `fan_*_on = true` so `w` activates it;
    implemented `r` (`Revert` to live EC); preserved staged enable flags across
    `hw_refresh_live()`; tracked external `Fn+F5` profile + `pwm{1,2}_enable`
    transitions in `hw_refresh_fast()`; added `%` axis/chip/input support.
- **Aura writes reported success when the keyboard did not change
  (`control.c`):** asusctl 6.5.0 prints
  `org.freedesktop.DBus.Error.NotSupported` for an effect the keyboard lacks
  and still **exits 0**, so `--aura breathe red` and the `Aura effect` row
  logged `ok` on ASUS TUF A-series (which only has `static`) while nothing changed.
  `ctrl_set_aura_ex()` now reads the LEDs back through asusd and fails unless
  the mode and colour match; proven live with an invisible 1-unit colour
  change (`00fffe` read back, then restored to `00ffff`).
- **`"ice"` never matched the `Ice` colour under a Turkish locale:** colour
  names were compared with `strcasecmp()`, which folds `I`/`i` differently
  under `tr_TR` (the TUI's locale). New locale-independent
  `ut_ascii_ieq()` is used for colour, mode and asusd-profile names.
- **Duplicated board name in the device model string (`hw.c`):** some ASUS
  firmware repeats the board name in DMI `product_name`
  (`ASUS TUF Gaming A-series MODEL_MODEL`), which leaked into the TUI header,
  `--status`/`--doctor`/`--json` model field, and `.ctr` `# device:` headers.
  New pure `hw_sanitize_model()` collapses the repeated trailing token
  (word-bounded only), unit-tested in `check_model_sanitize()`.
- **Snapshot backend & apply bugs (`profile.c`, `ui.c`, `main.c`, `panel_profiles.c`):**
  - **Fresh live reads before TUI save/inspect:** entering `4 Snapshots`,
    opening Save (`s`/`n`), saving, and `uu` overwriting now call
    `hw_refresh_live()` first instead of exporting stale startup values for
    `bat_limit`, `panel_od`, `cpu_boost`, `epp`, `hz_cur`, and `ppt_*`.
  - **No unconditional fan curve clobber on apply:** `profile_import()`,
    `APPLY_SNAPSHOT`, and `ctron snapshot apply` no longer force
    `fan_cpu_on = fan_gpu_on = true` or run `ctrl_fan_write()` when a `.ctr`
    omits fan curves; `ctrl_fan_write()` errors are now surfaced instead of
    silently ignored, and post-apply refreshes `hw_refresh_live()`,
    `cf_reset_staging()`, and cached snapshot metadata.
  - **Lossless per-core & `ppt = off` metadata + diff:** `profile_meta_parse()`
    and `profile_meta_diff()` now track `freq = core <id> <mhz>` (plus legacy
    `freq core`) and `ppt = off`, preserve `# note:` on `profile_export()`
    overwrite, skip redundant `gpu-clock = reset` when unlocked, and clean up
    empty 1-level group subdirectories on `profile_delete()` / `profile_rename()`.
- **Inline `CORE LIMITS` background thermal ceiling oscillation (`editor_corefreq.c`):**
  untouched cores now keep `cf_staged[id] == 0` and read live ceilings via
  `cf_eff(id)` instead of seeding `cf_staged[]` on draw, preventing firmware
  thermal ceiling shifts from staging phantom per-core writes on `w`.

---

## [0.12.0] — 2026-11-24

### Changed
- **Complete TUI redesign (Konsept C — Left Rail + Full-Height Workspace):**
  - Replaced the 4-box neon Bento layout, faux GUI button clutter, and
    duplicate `CONTROLS`/`LIVE` panels (deleted `panel_controls.c` and
    `panel_telemetry.c`) with a clean UNIX layout: thin top summary header,
    slim 22-col left rail (`VIEWS 1–5` + compact `LIVE` metrics, auto-collapsing
    to inline top tabs below 96 cols), full-height right workspace, and a
    unified 2-row status/progress + contextual keybar footer.
  - **Terminal-native themes:** new `Native` (default) and `Mono` themes
    preserve the terminal's default background/transparency (`default_bg`),
    joined by restrained `Slate`, `Gruvbox`, and `Light` palettes; clean
    single-line modals (`ui_window`) without double-line drop shadows, and
    full-width selection bars (`ui_row`).
  - **Unified conflict-free keymap:** flat `1`–`5` / `Tab` / `Shift+Tab` view
    switching (`1 Power`, `2 Fans`, `3 Display & Light`, `4 Snapshots`,
    `5 Telemetry`), `t` toggles Telemetry, `Esc` strictly backs out / cancels /
    closes modals (never opens a menu), `,` opens Preferences & CLI shortcuts,
    `?` opens a floating Help modal, `e` edits exact values consistently, and
    `w`/`r` apply/revert staged edits across Power & Display/Light.

### Added
- **5th View `Telemetry` + configurable `startup_view`:** the 8-section
  read-only telemetry screen now runs directly as View `5` (preserving detail
  pages, `1`–`8` jumps inside detail, `r` reset, and `s` window/since-reset),
  and `,` Preferences lets you choose which of the 5 views `ctron` opens on
  (`startup_view = 0..4` persisted in `settings.ini`, backward-compatible with
  older configs).
- **Unified `Display & Light` view (`3`):** brings Refresh rate, Panel
  overdrive, Battery charge limit (`e` exact), one-shot 100% charge
  (`ctrl_battery_oneshot()`), Keyboard backlight, Aura, Custom hex swatch, and
  daeboard controls under one clean staged view backed by the `APPLY_SYSTEM`
  background worker.
- **Inline `CORE LIMITS` pane inside `1 Power`:** per-core / per-CCD frequency
  ceilings now sit directly beside (wide terminals `>= 89` workspace cols) or
  below (`>= 28` rows) the Power settings list with live CCD1/CCD2 ceilings,
  focused via `c` or clicking any core cell (`Esc`/`c` returns focus to Power;
  no popup modal needed).
- **GPU live temp marker (`▲`)** on the Fan Curve x-axis when editing GPU curve.

### Fixed
- **`editor_fan_act()` stale `fe_input` state:** clicking non-field buttons
  (`CPU`/`GPU`/`-`/`Write`/`Toggle`) now clears inline typing mode so `q` and
  shortcuts work immediately afterward.

---

## [0.11.0] — 2026-11-24

### Added
- **Machine-readable JSON output (`--status --json`, `--doctor --json`)** with
  zero external libraries — unknown/stale sensor reads serialize honestly as
  JSON `null` (ready for `jq`, Waybar custom modules, and scripts).
- **`ctron snapshot diff <name>`** exposing `profile_meta_diff()` on the CLI
  (and live-refreshing before `snapshot export` so exported values match).
- **`--dry-run` validation & preview** for `--mode <name>`, `snapshot apply <name>`,
  and hardware CLI flags without touching hardware.
- **Documented exit-code contract:** `0` ok · `1` runtime/verify error · `2`
  usage error · `3` permission/sudo denied (`ut_priv_denied` sticky indicator).
- **Full `.ctr` snapshot scope:** export, capture preview, parse, and diff now
  cover `panel-od`, `cpu-boost`, `gpu-clock` (only when locked `> 0`), and
  `ppt` (only when all 3 limits read `> 0`; stale `-1` never written).
- **TUI Event Log viewer (`L`):** floating window displaying the 24-entry
  `ut_log` ring newest-first with error highlighting, `j`/`k`/`g`/`G` scrolling,
  `Esc`/`L`/outside-click close; also accessible via `l` in LIVE or clicking the
  LIVE log row.
- **Cursor-aware `tinput_t` (`src/tinput.{h,c}`):** full `Left`/`Right`,
  `Home`/`End`, `Delete`, `Ctrl+A`/`E`/`K`/`U`/`W`, and mid-string `|` / end `_`
  cursor rendering across every TUI input widget (unit-tested + PTY smoke tested).
- **Double-`d` delete confirmation** for snapshots (`panel_profiles.c`) and
  modes (`panel_settings.c`): first `d` arms with an inline prompt, second `d`
  deletes, any other key or focus/overlay exit cancels.

### Security
- **Zero `/bin/sh` and zero `popen()` in the entire binary (`AUDIT.md C6`):**
  replaced `ut_have_cmd()` and `nvidia_smi_bin()` with pure-C `ut_find_in_path()`
  (`stat S_ISREG + X_OK`, zero fork/shell), migrated all 17 remaining `asusctl`/
  `busctl` calls to `ut_exec_argv*`, and deleted `ut_exec` / `ut_exec_raw`
  (verified via `nm -u build/ctron`).

### Fixed
- **Honest unsupported POWER rows:** when `asusd_ac == -2` / `asusd_bat == -2`,
  `pw_nudge_row()` no longer mutates hidden staging values and displays
  `-- (asusd absent)`.
- **`snapshot export` stale state:** `cmd_profile()` now calls `hw_refresh_live()`
  before exporting so battery limit and other live fields are fresh.

---

## [0.10.0] — 2026-11-23

### Added
- **Full-tree audit checklist (`AUDIT.md`)** covering categories A–L (~50 items)
  with live measurements (8-minute TUI RSS drift = 0 KB, extreme terminal resize
  `20×6`/`30×40`/`300×80`, hostile config battery, CLI bad-input table).
- **Professionalization critique & roadmap (`REVIEW.md`)** documenting 11
  code-verified P0 bugs/honesty cracks (all closed in this release) and the
  `v0.11.0` → `v1.0.0` roadmap.
- **Shared monotonic clock helper `ut_mono_ms()`** (`src/util.c`) and cached
  draw-path helpers (`profile_meta_summary()`, `db_up_cached()`).

### Fixed
- **Honest-reads pass (`REVIEW.md` 1.2, 1.3, 1.4, 1.10):**
  - Wi-Fi `wifi_level_dbm` unknown sentinel changed from `-1` to `0` (valid dBm
    is always negative) and inverted `detail_net` condition fixed.
  - Multi-line sysfs/procfs reads (`pp_dpm_sclk`, `/proc/pressure/*`) switched
    from first-line `ut_read_file()` to `ut_read_file_all()`, with case-insensitive
    `MHz`/`Mhz` matching in `hw_parse_pp_dpm()` (live-verified `sclk DPM`).
  - Stopped fans (`0 RPM`) now report `0` honestly (`>= 0`) instead of `--`.
  - Unreadable `nv_boost`/`nv_temp` and missing `hw_init()` telemetry fields now
    use `-1` sentinels; raw `-1`/`0` outputs eliminated across `--status`,
    `--watch`, `panel_telem_full.c`, and `panel_telemetry.c`.
- **Snapshot, CLI & privilege accuracy (`REVIEW.md` 1.1, 1.6, 1.10, 1.11, 2.2):**
  - Per-core `.ctr` export now writes `freq = core <id> <mhz>` (import stays
    backward-compatible with legacy `freq core ...`), `freq_replay` raised to
    `HW_CPU_MAX + 1`, and `profile_meta_parse()` ignores `core`/`ccd` lines so
    the aggregate `freq` is never overwritten with `0`.
  - `PREF_NO_SUDO` (`ut_sudo_fallback_allowed()`) is now enforced across all
    privileged paths (`cpufreq_write_all`, `ppt_write`, `ctrl_gpu_clock_lock`/
    `reset`, `db_start`/`db_install`) with honest error logs; `cpufreq_write_all`
    now tries direct `ut_write_file()` before batched `sudo -n tee`.
  - `ctron --tui` / `-t` now shares the `ut_singleton_enter("ctron")` lock, and
    the fallback pidfile without `XDG_RUNTIME_DIR` is UID-scoped
    (`ctron-tui-<uid>.pid`).
  - Failed CLI runs no longer call `settings_save()`; snapshot save/rename
    matches against sanitized names; per-core freq verification uses `±2 MHz`
    tolerance matching all-cores.
- **Monotonic timers & draw-path I/O (`REVIEW.md` 1.7, 1.9):**
  - Replaced all 3 wall-clock `time(NULL)` cache timers and 7+ duplicate
    `CLOCK_MONOTONIC` ms helpers with `ut_mono_ms()`.
  - Removed per-frame disk/heap/blocking-socket I/O: snapshot summary uses
    cached `profile_meta_summary()`; fan presets modal caches its preview per
    selection (zero per-frame `fan_ron_parse` `malloc`/`free`); `db_up_cached()`
    caps ping timeout at 100 ms with a 2 s monotonic TTL; `is_nixos()` is cached.
- **TUI SETTINGS, `editor_daeboard.c` & smoke harness (`REVIEW.md` 1.5, 1.8):**
  - SETTINGS `CLI SHORTCUTS (modes.ini)` is now fully keyboard-navigable
    (`Tab` or unified `j`/`k` walk, `Enter` applies); MODE EDITOR arrow keys no
    longer close the editor; dead code removed.
  - Added `editor_daeboard_close()` closing evdev `cap_fd` on `keypick` finish,
    ESC, outside-click (`ui.c`), and TUI shutdown; replaced hardcoded keyboard
    name with `EV_KEY` + capability discovery; added `ut_mkdir_p()` in
    `save_file()`, `ut_fgets_full()` in `load_file()`, and fixed dead arrow/`x`
    branches and `Tab` cycling into `focus == 2` (`ctron` command row).
  - Fixed `CTRON_CONFIG` / `tmpcfg` cleanup leak in `tui_smoke.py`
    `flow_telem_full`.
- **Power honesty & CORE LIMITS unification** (`1611f5e`): single `PW_W_*`
  write-gate mask shared by `●`, Apply button, quit guard, diff preview and
  apply writes; unreadable `asusd.ron` (`-2`) guard on writes; CORE LIMITS
  staging survives close/open and rides the single POWER apply worker (global
  first, per-core captured pre-apply); fixed `cf_staged` zero-init and
  stale-baseline echo bugs.
- **Whole-line config parsing & note-rewrite contract** (`4d32a8e`): added
  `ut_fgets_full()` so truncated lines in `settings.ini`, `modes.ini`, and
  `.ctr` files are skipped and logged instead of parsed half-cut;
  `profile_set_note()` now refuses rewrites that cannot round-trip (file left
  byte-identical); `db_reload()` clears `err` on entry.
- **Undefined-behavior & upper-bound guards** (`3ac694c`): bounded double→int
  casts in `hw_parse_gpu_csv()` (C11 6.3.1.4 UB at `1e300`); upper bound
  (`≤10000`) on `settings.ini` `cpu_mhz_limit`.
- **Worker-vs-render data race** (`db349e1`): render loop now draws from a
  frozen copy (`s_hw_frozen`) while the background apply worker writes real
  `hw` (`apply_hw`), restored on finalize and signal-exit after `pthread_join`.
- **Process timeout escalation** (`2aaaea8`): added `-k1` KILL escalation to
  all four `timeout` call sites (TERM at 3 s, KILL at 4 s).
- **Atomic config writes** (`274f630`): added `ut_atomic_begin`/`commit`
  (`O_EXCL|O_NOFOLLOW`, `0600`, `fflush`+`fsync`+`rename`) across all six
  config writers; logged persistence failures and guarded `ut_log`
  `localtime_r` (`f06aeb6`).

### Changed / Docs
- **README & HARDWARE refresh** (`8e3d4b2`): re-verified on kernel `7.3.1-cachyos`
  (kernels `7.2–7.3` & `6.18-lts`), re-shot TUI screenshots (`docs/tui-*.png`).
- **Documentation audit & streamlining** (`9072975`): verified `REVIEW.md`
  claim-by-claim against source and live `--status`; fixed broken GitHub
  anchors in `README.md` and stale paths across `AGENTS.md`, `SECURITY.md`,
  `HARDWARE.md`, and `AUDIT.md` (all categories A–L except `I2` field closed
  `[x]`); archived historical logs under `docs/history/`.

---

## [0.9.0] — 2026-10-30

### Added
- **Numbers-only telemetry (`t`)**: replaced charts with right-aligned
  zone-coloured values, grid window min–max ranges, spaced detail reports
  (`NOW`/`MIN`/`AVG`/`MAX`), `'r'` stats reset, and `'s'` window vs since-reset
  lifetime stats.
- **Expanded telemetry (22 → 30 series)**: per-core NOW table (SMT merged) +
  `busiest`/`avg` series, CPU/memory/IO PSI stall `%` (`/proc/pressure/*`),
  APU PPT mirrored into CPU, RAM temp/swap, NVMe hottest temp, iGPU `util`,
  wifi signal quality (`/proc/net/wireless`), load 1/5/15 min, df-exact
  per-mount disk usage (`/proc/self/mounts`).
- **`--csv <file>` logger**: append-safe 22-column telemetry capture with
  column-count header guard and monotonic delta rates.
- **POWER panel readability & TUI navigation**: visual group headers, scroll
  viewport with `▲▼` markers, selected-row descriptions, pre-apply
  `"will write:"` preview; LIVE-strip `4` + `Enter`/`Space` opens fullscreen
  telemetry; `Shift+arrows` move focus geometrically between panels.

### Fixed
- **Security passes 2–3**: mouse input respects the `apply_busy` lock;
  initialized worker `err` buffers; validated `mode add` steps against newline
  injection (`mode_steps_ok`); hardened `ut_read_int`/`ut_parse_ints` clamps;
  mode-name validation at both creation sites.
- **APU split honesty correction**: live tight-pair proof showed `gpu_metrics`
  `u32@28` is gfx activity (centi-percent), not watts — retired the parser and
  kept amdgpu `power1_input` as the sole honest APU PPT reading.
- Fixed CPU grid box labelling threads as cores (now `8c/16t` / `16c`),
  per-core ceilings block bar replaced with numeric summary, ASCII-only
  uppercasing for `tr_TR` locale safety.

---

## [0.8.1] — 2026-10-28

### Security / Fixed
- Fixed stack buffer overflow in `profile_set_note()` on `>4 KB` `.ctr` files
  (`off += snprintf` wrap, ASan-proven) with hard-clamped `note_append()` +
  regression test.
- Hardened `scripts/ctron-toggle.sh` KWin `.js` creation with `set -C`
  noclobber; added `make HARDEN=1` (`-fstack-protector-strong`,
  `_FORTIFY_SOURCE=2`) and explicit `daeboard` sudoers warning in `SECURITY.md`.

---

## [0.8.0] — 2026-10-28

### Added
- **FAN telemetry section** (8th section, full 4×2 grid) + `HARDWARE.md`
  telemetry sensor map (EN + TR).
- `scripts/ctron-toggle.sh` polite `SIGTERM` → `SIGKILL` escalation (~2 s).

---

## [0.7.0] — 2026-10-27

### Added
- Telemetry sensors: `k10temp` `Tccd1`/`Tccd2` (label-verified), `spd5118` RAM
  thresholds & alarm flags, NVMe Sensor 1/2 hottest temps, iGPU
  `gpu_busy_percent` & `pp_dpm_sclk`.
- Automated CCD column verification on ASUS TUF A-series (`CCD1`/`CCD2` matched sysfs L3
  groups).

---

## [0.6.0] — 2026-10-27

### Added
- **NET telemetry section** (physical/wifi interfaces via `/sys/class/net`,
  container/VPN plumbing excluded) and NVIDIA `pstate` + named
  `clocks_event_reasons` throttle flags.
- Added MIT `LICENSE`.

---

## [0.5.0] — 2026-10-26

### Added
- Fullscreen telemetry **detail pages** (`Enter` / `1`–`8`, `h`/`l` section
  flip, spatial 2D grid navigation), iGPU `vddgfx`/`vddnb` voltages, battery
  health (`charge_full`/`design`), and USB-C PD input watts.

### Security & Performance
- Eliminated `system()` and completed shell-free argv exec for batched cpufreq,
  PPT (`ctrl_ppt_*_argv`), and daeboard calls.
- Landed performance pass (input batching + 120 ms key-refresh rate limit cut
  key-burst CPU by 62%; split `cpu_limits_sweep` static/dynamic passes; strip
  on install + opt-in `make LTO=1`).

---

## [0.4.0] — 2026-10-26

### Added
- **Fullscreen read-only telemetry (`t`/`T`)** powered by pure sample rings
  (`src/telem.c`) and a `SECTIONS[]` registry (`src/ui/panel_telem_full.c`).
- Extended single `nvidia-smi` query, amdgpu hwmon, RAM/NVMe hwmon,
  `/proc/meminfo`, `/proc/loadavg`, `/proc/diskstats`, and `statvfs("/")`.
- Added `flake.nix` (`packages.ctron` + `devShell`) and multi-monitor parsing
  for KDE (`eDP*` block) and Hyprland (focused monitor object).

---

## [0.3.1] — 2026-10-26

### Security / Fixed
- Replaced `/bin/sh` in `ut_priv_write` with fork+execve `ut_write_via_argv()`;
  migrated `nvidia-smi`, `kscreen-doctor`, and `hyprctl` to `ut_exec_argv*`.
- Hardened singleton pidfile (`O_CREAT|O_EXCL|O_NOFOLLOW`, `0600`) and
  `ctron-toggle` claims; added `/usr/local/bin/ctron-ppt` probe and
  `SECURITY.md §4` sudoers guide.

---

## [0.3.0] — 2026-10-25

### Added
- Fan presets modal (`m`) with provenance labels, Armoury Crate M4 toggle
  (`scripts/ctron-toggle.sh`) + single-instance guard + clean `SIGTERM` exit.
- `ryzenadj` PPT write path, NVIDIA GPU core-clock lock (`--gpu-clock`),
  optional `daeboard` LED daemon client + binds editor, background apply worker,
  per-core / per-CCD frequency limits (`CORE LIMITS` overlay), and redesigned
  `README.md` with TUI screenshots.

---

## [0.2.1] — 2026-09-27

### Added
- `HARDWARE.md` bilingual support matrix, in-tree PTY smoke suite
  (`make tuitest` / `scripts/tui_smoke.py`), fan write read-back verification,
  and staged POWER view (`Apply`/`Revert`, toast, exact typing, presets).

---

## [0.2.0 / v2] — 2026-09-19 to 2026-09-22

### Added
- Initial **ctron v2** single-binary C11 + notcurses TUI/CLI rewrite:
  snapshots (`.ctr`), modes (`modes.ini`), fan curve editor, KDE & Hyprland
  0.55 display backends, `LC_NUMERIC="C"` `tr_TR` fix, per-CPU cpufreq writes,
  floating Settings overlay with live layout controls.
