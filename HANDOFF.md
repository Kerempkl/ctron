# Ctron Handoff

*Older sessions are archived verbatim in
[docs/history/handoff-2026-09-10.md](docs/history/handoff-2026-09-10.md)
(2026-09-19 through 2026-10-30) and
[docs/history/handoff-2026-11-12-07.md](docs/history/handoff-2026-11-12-07.md)
(2026-11-17 through 2026-12-07).*

---

## Latest session — 2026-12-25 (Release `v0.18.3` — 10 s `asusctl` Timeout & Error Details, 64-Line Copyable Event Log, `2 Fans` `yy` Copy & `--doctor` Rootless `sysfs write`)

**Antigravity / ASUS TUF A-series** — forensically diagnosed intermittent in-game `2 Fans` write failures (`fan curves: FAILED (asusctl errored and sysfs unwritable)`) via `journalctl` down to a 6-second `asusd` stall triggered by Bluetooth Xbox Wireless Controller `HIDP GET_REPORT` timeouts, fixed `asusctl` timeout/diagnostics across all write paths, expanded Event Log, added `2 Fans` `yy` copy confirmation, added `--doctor` rootless `sysfs write` checks, and installed `contrib/{99-ctron.rules,ctron.tmpfiles.conf}` live:

- **Root cause:** While gaming with a Bluetooth Xbox Wireless Controller (`80:E4:04:12:45:33`) connected, every `asusctl fan-curve` D-Bus call hit two 3-second kernel `bluetoothd` `HIDP GET_REPORT` timeouts (`6.0 s` total) inside `asusd`. `ctron`'s hardcoded `timeout -k1 3` killed `asusctl` at `3.0 s` (`rc=124`), fell back to unwritable `root:root 0644` hwmon sysfs, and swallowed the `rc=124` / error text inside `ctrl_asusctl_exec_ok()`.
- **Fix & features (`src/util.{h,c}`, `src/control.{h,c,_power.c,_periph.c}`, `src/control_internal.h`, `src/cli_status.c`, `src/ui/{ui.c,ui_internal.h,editor_fan.c,panel_settings.c}`, `contrib/{ctron.tmpfiles.conf,99-ctron.rules}`, `tests/`, `scripts/tui_smoke.py`):**
  - Added `ut_exec_argv_both_timeout()`, `ctrl_asusctl_exec_ex()` with `CTRL_ASUSCTL_TIMEOUT_S = 10` (poll probes stay `3 s`), and pure `ctrl_asusctl_err_fmt()` surfacing exact `asusctl` errors (`timed out (>10s)` or first D-Bus/CLI line) across `fan-curve`, `profile`, `asusd` auto-profile, `battery limit`/`oneshot`, `kbd`, `aura`, and `aura-power`.
  - Expanded Event Log (`L`) to `UT_LOG_ENTRIES = 64`, added mouse wheel scrolling, `ut_base64_encode()`, `y` clipboard copy (`wl-copy` / KDE Klipper `qdbus6` / `xclip` / `xsel` + terminal OSC 52), and `s` atomic export to `<config_dir>/event.log`.
  - Added guarded double-press `yy` curve copy in `2 Fans` (single `y` arms `COPY ARMED` banner, `Esc`/any other key cancels, second `y` copies to other fan(s) with `Ctrl+Z` undo), and reset `hw->fan_sysfs_dead` when switching `Write method` in `,` Preferences.
  - Added read-only `W_OK` `sysfs write` diagnostics (`fan`, `profile`, `cpufreq`, `battery`, `panel_od`) to `--doctor` and `--doctor --json`, plus kernel 6.14+/7.x `/sys/class/platform-profile/platform-profile-*/profile` in `contrib/ctron.tmpfiles.conf` and `contrib/99-ctron.rules`.
  - Live host setup: installed `ctron` group, `/etc/tmpfiles.d/ctron.conf`, `/etc/udev/rules.d/99-ctron.rules`, verified `root:ctron` perms on all live ASUS/cpufreq/battery/profile nodes, and set `write_pref = 1` (`sysfs first`).
- **Verification:** GCC `HARDEN=1 LTO=1 -Werror -Wframe-larger-than=8192`, `make test` (`1708 + 19 = 1727` checks), `HARDEN=1 make check-security` (`48 checks, elf=1`), `udevadm verify contrib/99-ctron.rules`, `clang --analyze -analyzer-werror` (0 findings), `make check-version`, `make check-help`, `LANG=C.UTF-8 make tuitest-offline` (`21/21` flows, `123` checks), and `make install`: ALL PASS.

Signed: **Antigravity** — `v0.18.3` ready for release commit/tag.

---

## Previous session — 2026-12-25 (Release `v0.18.2` — Async `2 Fans` EC Worker & Fail-Fast `asusctl`)

**Antigravity / ASUS TUF A-series** — resolved transient UI stalls when pressing `Write` (`w`) in `2 Fans` immediately after a power-profile switch:

- **Root cause:** Unlike `1 Power`, `3 Display & Light`, and `4 Snapshots`, all 5 `2 Fans` hardware operations (`w`, `o`, `b`, `m → b`, presets) still executed synchronously on the main UI thread via `ui_flash()`. Moreover, `fan_write_asusctl()` did not bail on the first failed/timed-out `asusctl` call — so when `asusd` stalled on D-Bus mid-profile-switch, it burned up to 4–6 × 4 s timeouts (16–24 s) synchronously before falling back to sysfs.
- **Fix (`src/ui/{editor_fan.c,ui.c,ui_internal.h}`, `src/control_periph.c`, `tests/test_sysfs_mock.c`):**
  - Moved all 5 `2 Fans` EC operations onto the shared `apply_worker` (`APPLY_FAN_WRITE`, `APPLY_FAN_TOGGLE`, `APPLY_FAN_READ_EC`, `APPLY_FAN_FETCH_EC`, `APPLY_FAN_PRESET`), removed dead `ui_flash()`, capped `notcurses_get()` wait to `60 ms` while `apply_busy`, switched completion check to `g_ui.apply_spawned && !busy` (closing a sub-ms completion race), and added `pthread_join()` in `finalize_apply()` (preventing per-apply thread leaks).
  - Made `fan_write_asusctl()` fail fast on the first failed `asusctl` call with granular `ut_progress()` updates (`asusctl`, `sysfs`, `verifying EC`), and short-circuited remaining `--data` restores on `asusd` error in `fan_read_factory_asusctl()`.
  - Added mock regression test in `tests/test_sysfs_mock.c` verifying `fan_write_asusctl()` bails after call #1 and falls back cleanly to direct sysfs (`1693 + 19 = 1712` checks).
- **Verification:** GCC `HARDEN=1 LTO=1 -Werror -Wframe-larger-than=8192`, `make test` (`1712` checks), `HARDEN=1 make check-security` (`48 checks, elf=1`), `clang --analyze` (0 findings), `make check-version`, `make check-help`, `LANG=C.UTF-8 make tuitest-offline` (`21/21` flows, `120` checks), and `make install`: ALL PASS.

Signed: **Antigravity** — `2 Fans` EC ops moved to async worker with fail-fast `asusctl`.

---

## Previous session — 2026-12-25 (Release `v0.18.1` — `Ctrl+Z`/`Ctrl+C`/`Ctrl+S` TUI Fix & 24-Step Fan Curve Undo)

**Antigravity / ASUS TUF A-series** — diagnosed a live TUI freeze while editing fan curves (`konsole -e ~/.local/bin/ctron` stuck in `T<sl+` / `do_signal_stop`) down to `notcurses`'s internal Kitty keyboard protocol signal synthesis and hardened `ui_run()` + `2 Fans`:

- **Root cause:** With `ictx->linesigs` enabled (the default in `notcurses_init()`), terminals using the Kitty keyboard protocol (Konsole, Kitty, WezTerm) send `CSI 122;5u` for `Ctrl+Z` and `CSI 99;5u` for `Ctrl+C`; `libnotcurses-core` itself intercepts those and calls **`raise(SIGSTOP)`** (`0x13`, uncatchable/unignorable!) on `Ctrl+Z` and **`raise(SIGINT)`** on `Ctrl+C` (and legacy tty `ISIG`/`VSUSP`/`IXON` also caused `SIGTSTP`/`SIGINT`/XOFF freezes). Under `konsole -e ctron` (no job-control shell for `fg`), `SIGSTOP` permanently froze the window.
- **Fix (`src/ui/ui.c`, `src/ui/ui_internal.h`, `src/ui/editor_fan.c`, `scripts/tui_smoke.py`):**
  - Called `notcurses_linesigs_disable(nc)` right after `notcurses_init()`, installed `SIG_IGN` for `SIGTSTP` (restored on exit), and cleared tty `IXON`/`ISIG`/`VSUSP` (`notcurses_stop()` restores original termios).
  - Normalized `Ctrl+letter` chords in `dispatch_key()` (`Ctrl+C` → `press q to quit` honoring Rule 5; unhandled `Ctrl+<letter>` dropped cleanly so they never trigger single-letter shortcuts or type stray characters into `tinput_t`; `Ctrl+arrows` preserved for `2 Fans` whole-curve shift).
  - Added a 24-step undo stack (`FE_UNDO_MAX = 24`) in `editor_fan.c` wired to `Ctrl+Z` (`0x1a`, both legacy and `CSI 122;5u`, covering nudges, exact T/P edits, add/delete, drags as one step per drag, wheel, whole-curve shifts, Safe-floor clamps, and preset loads; cleared on write/toggle/EC read/revert) and a `w`/`s` hint toast on `Ctrl+S`.
  - Added legacy + Kitty-protocol (`CSI 122;5u`, `CSI 99;5u`) `Ctrl+Z`, `Ctrl+C`, and `Ctrl+S` checks to `flow_fan_clicks()` in `scripts/tui_smoke.py`.
- **Verification:** GCC `HARDEN=1 LTO=1 -Werror -Wframe-larger-than=8192` + `make test` (`1691 + 19 = 1710` checks) + `HARDEN=1 make check-security` (`48 checks, elf=1`) + `clang --analyze -analyzer-werror` (0 findings) + `make check-version` + `make check-help` + `LANG=C.UTF-8 make tuitest-offline` (`21/21` flows, `120` checks): ALL PASS.

Signed: **Antigravity** — `Ctrl+Z` (`SIGSTOP`/`SIGTSTP`), `Ctrl+C`, and `Ctrl+S` TUI handling fixed and verified.

---

## Previous session — 2026-12-24 (Release `v0.18.0` — Tier-1 Features + Auto-Detected 3rd `MID` Fan Support)

**Antigravity / ASUS TUF A-series** — implemented all four Tier-1 features derived from clean-room reference notes (`asusctl`/`asusd`, `ryzen_smu`/`RyzenAdj`, `g-helper`), **auto-detected 3rd (`MID`) fan support**, and **active BIOS/EC factory fan-curve view with passwordless `asusctl` fallback & kernel 6.14+/7.x `platform-profile-0` support**, cutting **`v0.18.0`**:

- **1. Adapter type (`charge_mode`) & `asusd.ron` conflict diagnostics (`src/hw.{h,c}`, `src/hw_internal.h`, `src/hw_sensors.c`, `src/hw_asusd.c`, `src/cli_status.c`, `src/ui/panel_power.c`):**
  - Probed `asus-armoury/attributes/charge_mode/current_value` (`asus-nb-wmi/charge_mode` fallback) for `none`/`AC barrel`/`USB-C PD`/`AC + USB-C`, surfaced in `--status`, `--status --json` (`battery.charge_mode`), `--doctor`, `--doctor --json` (`charge_mode`), and `1 Power` (`· USB-C PD` badge when on USB-C PD).
  - Parsed `/etc/asusd/asusd.ron` via `hw_asusd_ron_conflicts()` for `platform_profile_linked_epp: true` and active `ac_profile_tunings`/`dc_profile_tunings`/`enable_ppt_group`, emitting `asusd hooks : WARNING: ...` in `--doctor` and `asusd_linked_epp`/`asusd_ppt_group` in `--doctor --json`.
- **2. Coupled `PL1 <= PL2 <= PL3` stepping & SMU `PPT`/`Tctl` drift alerts (`src/control.{h,c}`, `src/control_power.c`, `src/ui/panel_workspace.c`, `src/ui/panel_power.c`):**
  - Added `ctrl_pl_order_from()` anchoring the edited rail (`PL1`/`PL2`/`PL3`) so lowering higher rails pulls lower rails down and raising lower rails pushes higher rails up cleanly across stepped and typed edits.
  - Added live SMU drift detection (`>= 2 W` PPT / `>= 1 °C` Tctl vs remembered same-boot targets) showing `⚠drift (set ...)` in `1 Power`, cleared cleanly on intentional `ctrl_set_profile()` switches.
- **3. Toggleable fan thermal safety floor & active BIOS/EC factory curve view (`src/fan.{h,c}`, `src/hw.{h,c}`, `src/hw_sensors.c`, `src/settings.{h,c}`, `src/control.{h,c,_periph.c}`, `src/ui/{editor_fan.c,panel_telem_sys.c,ui.c}`):**
  - Added pure `fan_safe_min_pwm()` (`(T - 70) * 1.2%` above 70 °C) and `fan_apply_safety_floor()`, wired to a clickable **`Safe: ON/OFF (f)`** pill in `2 Fans` (persisted as `fan_safety_floor` in `settings.ini`, default `ON`), subtle `_` safety floor guide on the canvas, and clear toast feedback when edits clamp to the safety floor.
  - Separated per-profile real BIOS/EC factory curves (`hw->fan_*_factory[HW_PROF_COUNT]`, cached model-keyed in `settings.ini` as `fan_fac_model` / `fan_fac_*`) from user custom curves (`hw->fan_cpu/gpu/mid`, preserved across `Custom OFF` toggles and restarts via `fan_custom_preserved`). `ctrl_fan_read_factory_ex()` tries direct rootless sysfs `pwmN_enable = 3` first, then falls back cleanly to passwordless `asusctl --mod-profile <prof> --default` (restoring the user's preserved custom `--data` back into `asusd` and disabling via `--enable-fan-curves false` so `fan_curves.ron` stays intact and EC stays in factory auto), and finally `sudo -n`. Turning `Custom OFF` (`o`) runs `ctrl_fan_disable_with_factory()`, and **`Read EC (b)` / `EC (b)`** in `2 Fans` refreshes/caches BIOS tables directly (restoring `Custom ON` immediately if called while `Custom ON`). `2 Fans` renders the active BIOS curve in `Custom OFF` (with honest `inactive` warning when uncached, live target `%`, WYSIWYG edit + `r` revert) and a dimmed `○` ghost reference curve behind active curves; `5 Telemetry → THERMAL` renders `[ec ]` active BIOS curves.
  - Added kernel 6.14+/7.x `/sys/class/platform-profile/platform-profile-0/{profile,choices}` fallback (`hw_read_platform_profile()` / `hw_platform_profile_path()`) across `hw.c`, `hw_sensors.c` fast polls, and `control.c`.
- **4. TUF keyboard RGB boot/awake/sleep power states (`src/hw.{h,c}`, `src/hw_asusd.c`, `src/control.h`, `src/control_periph.c`, `src/cmds.c`, `src/main.c`, `src/cli_status.c`, `src/ui/ui_internal.h`, `src/ui/panel_system.c`, `contrib/ctron.tmpfiles.conf`, `man/ctron.1`, `completions/`):**
  - Added `--aura-power <on|off|awake|b,a,s>`, `aura-power` command key, `Kbd power` row in `3 Display & Light`, `hw_aura_power_ron_parse()` for `/etc/asusd/aura_tuf.ron`, direct `/sys/class/leds/asus::kbd_backlight/kbd_rgb_state` writes (`ctrl_aura_tuf_state_fmt()` `"<cmd> <boot> <awake> <sleep> <shutdown>"`, `cmd=1` → `cmd=0` fallback) + `asusctl aura power-tuf --keyboard`, write-only `0220` tmpfiles rule, and Rule 6 lockstep docs + bash/zsh/fish completions.
- **5. Auto-detected 3rd (`MID` / chassis) fan support (`src/hw.{h,c}`, `src/hw_sensors.c`, `src/fan.{h,c}`, `src/control.{h,_periph.c}`, `src/cmds.c`, `src/main.c`, `src/cli_status.c`, `src/settings.c`, `src/profile*.{h,c}`, `src/telem.h`, `src/ui/{ui_internal.h,ui.c,editor_fan.c,panel_profiles*.{h,c},panel_telem_{full,sys}.c}`, `contrib/99-ctron.rules`, `README.md`, `man/ctron.1`, `completions/`):**
  - Probed `fan3_input` (`has_fan_mid_rpm` / `rpm_mid`, glitch-filtered) and `pwm3_enable` + `pwm3_auto_point1..8_{temp,pwm}` (`has_fan_mid` / `fan_mid` / `fan_mid_on`), wired through `asusctl --fan mid` + direct sysfs `pwm3` read-back verification (`fan_write_verdict_ex()`), `ctrl_fan_set_enabled_ex()`, `ctrl_fan_read_factory_ex()` (`pwm3_enable=3`), `fan_ron_parse_ex()` (`fan: MID`), `contrib/99-ctron.rules` (`pwm[123]*`), `--fan mid on|off`, `--fan-curve mid <temps> <pwms>`, `--status`/`--doctor`/`--watch`, `.fc` fan curves, `.ctr` snapshots (2-fan ↔ 3-fan portable), `settings.ini`, `2 Fans` (conditional `MID` pill + `'d'` + `[✓ MID]` in `m` `FAN PRESETS`), `4 Snapshots`, left rail, and `5 Telemetry` (`TS_FAN_MID` + `MID FAN` detail & curve row). Completely hidden on 2-fan laptops (`has_fan_mid == false`).
- **Verification:**
  - Offline: `clang --analyze -Xclang -analyzer-werror` (all modified units, 0 findings), Clang `HARDEN=1 -O2 -Werror -Wframe-larger-than=8192` + `HARDEN=1 make check-security` (`48 checks, elf=1`), UBSan+LSan `make all test` (`1691 + 19 = 1710` checks, 0 UB, 0 leaks), GCC `HARDEN=1 LTO=1 -O2 -Werror -Wframe-larger-than=8192` + `make test` (`1710` checks) + `HARDEN=1 make check-security` (`48 checks, elf=1`), `make check-version` (`0.18.0`), `make check-help`, `groff -man -Tutf8 -z -ww man/ctron.1`, `LANG=C.UTF-8 make comptest` (bash/zsh/fish `78/78`), `LANG=C.UTF-8 make tuitest-offline` (`21/21` flows, `116` checks incl. `Safe: ON/OFF (f)`, `Fetch BIOS EC (b)`, `Kbd power`, `flow_offline_3fan_mid`, `flow_offline_bios_ec_view`): ALL PASS.
  - Live read-only check on **ASUS TUF A16 FA608PP** (2-fan host): `./build/ctron --doctor` & `--status` stay cleanly 2-fan (`"fan_mid": false`, `"has_mid": false`, `"mid_rpm": null`), `--fan mid on --dry-run` cleanly refuses (`no 3rd (mid) fan on this laptop`), and `charger : AC barrel` / `asusd hooks` / `kbd rgb power : boot=on awake=on sleep=on` all verified live.
- **Next:** continue with the planned lean AMD-only core branch (`REVIEW.md §4`) or real Intel laptop §12 field verification when hardware is available.

Signed: **Antigravity** — `v0.18.0` released, verified, tagged, and pushed.

---

## Previous session — 2026-12-24 (Release `v0.17.0` — Dependency Independence: Direct TUF RGB, CPUID `ryzen_smu` & `asus-armoury` Migration)

**Antigravity / ASUS TUF A-series** — implemented all three Step 2 pillars (`../ctron-refs/plan-fixes-and-deps.md`) so core ASUS TUF controls run directly on Linux sysfs with zero mandatory `asusd`/`asusctl`/`ryzenadj`, verified live on **ASUS TUF A16 FA608PP** and across the full offline hardened/sanitizer suite, cutting **`v0.17.0`**:

- **Pillar 1 — Direct TUF RGB (`kbd_rgb_mode`) & complete `AuraModeNum` (`src/hw.{h,c}`, `src/hw_asusd.c`, `src/control.h`, `src/control_periph.c`, `src/profile.c`, `src/profile_meta.c`, `src/ui/panel_system.c`, `src/cli_status.c`):**
  - Added exact `AuraModeNum` lookup (`0..8`, gap at `9`, `10=pulse`, `11=comet`, `12=flash`), updating `hw_aura_mode_label()`, `hw_aura_ron_parse()`, `ctrl_aura_supported()`, snapshot capture/diff, and `3 Display & Light` effect cycling.
  - Added `/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode` probe (`hw->has_kbd_rgb_mode`) and direct sysfs write helper (`ctrl_aura_tuf_sysfs_fmt()` → `"1 <mode> <r> <g> <b> 235"`, `cmd=0` fallback), enabling TUF keyboard effects (`static`, `breathe`, `rainbow-cycle`, `pulse`) with zero `asusd` and bypassing `asusd`'s unlisted-board `static only` lockout.
- **Pillar 2 — Native `ryzen_smu` upgrade (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/control_power.c`, `src/cli_status.c`, `contrib/ctron-ppt`):**
  - Added `/proc/cpuinfo` `cpu family` + `model` parsing (`hw_parse_cpu_fam_model()`), `hw_ryzen_smu_cpuid_ops()` + combined `hw_ryzen_smu_ops()` covering Zen 2–5 mobile families (with `contrib/ctron-ppt` CPUID + `rsmu_cmd` parity).
  - Upgraded `pm_table` reads to `8192` B (reusing `hw->cache.proc_buf` in poll loops and heap in `hw_smu_limits_read_live()` to stay strictly `<8 KiB` stack), removed the redundant `core_n <= 0` early return in `hw_read_ryzen_smu_core_temps()`, added verified multi-family PM tables (`0x0062xxxx` Fire Range, Rembrandt, Phoenix/Hawk Point, Krackan, Renoir, Cezanne, Strix Point, Strix Halo) + all-zero post-suspend guard, plus `hw_smu_rsmu_rsp()` / `hw_smu_rsp_name()`, `SMU_Return_Busy` (`0xFC`) 10 ms × 3 retry, and Group A `rsmu_cmd 0x31` STAPM fallback.
- **Pillar 3 — `asus-armoury` migration (`B6`) & least-privilege `contrib/` (`src/hw.{h,c}`, `src/control_power.c`, `contrib/ctron.tmpfiles.conf`, `contrib/sudoers.ctron.example`):**
  - Added `hw_armoury_pl3_attr()` (`ppt_pl3_fppt` → `ppt_fppt`), `hw_armoury_panel_od_attr()` (`panel_overdrive` → `panel_od` → `asus-nb-wmi/panel_od`), and `ENODEV`-safe armoury-first `nv_dynamic_boost` / `nv_temp_target` with dynamic `min_value`/`max_value` bounds (keeping `nv_base_tgp` strictly read-only) and matching `ctron.tmpfiles.conf` `z` rules (keeping raw `ryzen_smu_drv/*` out of default tmpfiles per `SECURITY.md §4.3`).
- **Interactive mouse fan-curve editing & coupled ASUS EC custom-fan toggle (`src/fan.{h,c}`, `src/control_periph.c`, `src/ui/editor_fan.c`, `src/ui/ui.c`, `src/ui/ui_internal.h`, `HARDWARE.md`):**
  - Enabled `NCMICE_BUTTON_EVENT | NCMICE_DRAG_EVENT` + `NCTYPE_RELEASE` tracking: left-drag moves any graph point smoothly, scroll wheel nudges hovered/selected point ±5 PWM (~2%), and 2D (`°C` + `PWM%`) whole-curve shifting (`fan_shift_from()` / `fan_shift_all()`, strictly clamped inside `0..255` PWM and strictly increasing `20..105 °C` even when endpoints sit at `20°C`/`105°C`) works across Konsole/Kitty/Wayland (where terminals intercept `Shift+mouse` for text selection/scrollback) via clickable **`All: ON/OFF (v)`** mode (plain 2D left-drag / scroll / `h`/`j`/`k`/`l`/arrows), **Right/Middle-drag (2D)**, `Alt`/`Ctrl`/`Shift` + drag/scroll, horizontal wheel (`Button6`/`Button7`, `±1°C`), and keyboard `Shift+arrows` / `PgUp`/`PgDn`.
  - Probed live on **ASUS TUF A16 FA608PP** (`kernel 7.3.8`): ASUS EC couples CPU + GPU custom mode into one global switch (`pwm1_enable=2, pwm2_enable=1` forces both fans to factory auto while `pwm2_enable` still reads `1`; `pwm1_enable=1, pwm2_enable=2` still applies custom curves to both). `2 Fans` now toggles CPU + GPU together (`o` / `Custom ON/OFF`), stages both ON when editing either curve, flags externally split states honestly, and rolls back `ctrl_fan_set_enabled()` flags on failure.
- **Verification:**
  - Offline: GCC `HARDEN=1 LTO=1 -Werror -Wframe-larger-than=8192` + `make test` (`1577 + 19 = 1596` checks) + `HARDEN=1 make check-security` (`48 checks, elf=1`), Clang `HARDEN=1 -Werror -Wframe-larger-than=8192` + `HARDEN=1 make check-security` (`48 checks, elf=1`), `clang --analyze -Xclang -analyzer-werror` (0 findings), UBSan+LSan `make all test` (0 UB, 0 leaks), `make check-version` (`0.17.0`), `make check-help`, `groff -man -Tutf8 -z -ww man/ctron.1`, `LANG=C.UTF-8 make comptest`, `LANG=C.UTF-8 make tuitest-offline` (19/19 flows, 103 checks incl. `All: ON (v)` 2D drag/scroll/`'l'`, right-drag, `Shift+Up`/`Shift+Right`, coupled `o` toggle): ALL PASS.
  - Live on **ASUS TUF A16 FA608PP**: `./build/ctron --doctor` & `--status` now report `Panel OD : on` (from `asus-armoury/panel_overdrive`), `NV boost/temp : 5 W / 75 °C` (`ENODEV` fallback to `asus-nb-wmi`), `aura : single-zone TUF keyboard (kbd_rgb_mode + asusd) · static #ff0000`, `aura effects : static + 3`; live `./build/ctron --aura breathe ff0000` succeeded directly via `kbd_rgb_mode` with zero sudo (bypassing `asusd`'s `static only`), then restored `--aura static ff0000` cleanly.
- **Next:** commit/tag/push `v0.17.0`; then proceed to Step 3 — cutting the planned lean AMD-only, non-telemetry core `ctron` branch (`REVIEW.md §4`) for focused two-machine physical field verification.

Signed: **Antigravity** — `v0.17.0` live-verified and offline-hardened.

---

## Previous session — 2026-12-24 (Release `v0.16.3` — Hardware/EC Reliability Fixes & Live ASUS TUF A-series Verification)

**Antigravity / ASUS TUF A-series** — executed live hardware verification probes (Step 0) and landed all Step 1 P0/P1 reliability fixes from clean-room reference notes (`../ctron-refs/plan-fixes-and-deps.md`), cutting **`v0.16.3`**:

- **Live Step 0 hardware findings (ASUS TUF A16 FA608PP, Dragon Range Ryzen 9 8940HX + RTX 5070 / driver `620.85.02`):**
  - `nvidia-smi -lgc 0,1500` caps boost at 1500 MHz while keeping idle at `P8 / 180 MHz / 5.93 W` (whereas old `1500,1500` pinned idle at `P5 / 1492 MHz / 7.30 W`).
  - `/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode` is world-writable (`--w--w--w-`, `DIRECT_WRITE_OK`) even while `asusd` artificially restricts unlisted `FA608PP` to `static only` (`SupportedBasicModes = au 1 0`) — confirming `v0.17.0` direct TUF RGB independence; `asus-armoury/attributes/panel_overdrive` is also present (`current_value = 1`).
  - Measured Dragon Range EC profile transition flush: steady-state SMU writes (`65/85/95 W`) persist cleanly, while `Quiet -> Balanced` triggers two EC stock-table flushes (`~+0.6 s` and `~+1.5 s`), wiping SMU writes sent at `0.3 s` or `1.1 s`; settling `>= 3.0 s` post-profile-switch holds `65/85/95 W` past `t=5.2 s` live.
- **P0 & P1 fixes (`src/control_periph.c`, `src/profile.c`, `src/ui/panel_power.c`, `src/control.{h,c}`, `src/control_internal.h`, `src/control_power.c`, `src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `HARDWARE.md`):**
  - **B1:** `fan_write_sysfs()` writes `pwmN_enable = 2` (off fans) FIRST → 8×2 curve points → `pwmN_enable = 1` (on fans) LAST (matching disable-first order in `fan_write_asusctl()`), preventing `asus-wmi`'s global custom-curve reset when disabling one fan.
  - **B2 + EC settle:** `profile_import()` applies fan curves (`ctrl_fan_write()`) strictly BEFORE `pl`/`cpu-temp` writes, and both `profile_import()` and `pw_apply_writes()` wait `>= 3000 ms` post-profile-switch on `ryzen_smu`/`ryzenadj` (`1000 ms` on armoury/RAPL; `0 ms` under `CTRON_SYSFS_ROOT`).
  - **B3:** Shared `ctrl_asusctl_exec_ok()` + unit-tested `ctrl_asusctl_out_ok()` across all `asusctl` invocations (`profile`, `asusd` auto-profile, `leds`, `battery limit`/`oneshot`, `aura`, `fan-curve`).
  - **B4:** `ctrl_gpu_clock_lock()` switched from `<mhz>,<mhz>` to `0,<mhz>`.
  - **B5:** Added `hw_profile_from_acpi()` + `hw_acpi_profile_token()` for `"low-power"` ↔ `"quiet"` fallback across `hw.c`, `hw_sensors.c`, and `control.c`.
  - **B7:** `power_supply_find("Battery", ...)` skips `scope == "Device"` peripheral batteries and ranks `charge_control_end_threshold` > `BAT*` > other system batteries; `ctrl_set_battery_limit()` tries `hw->paths.battery` before `BAT*` glob.
  - **B8:** Added `hw_sanitize_fan_rpm()` (`HW_FAN_RPM_MAX = 10400`) filtering EC glitch spikes (`25500` → `-1`) without dropping the cached hwmon path.
- **Tests & verification (`tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`):**
  - Added `check_step1_fixes_parse()` and `check_mock_v0163_fixes()` (`1505 + 19 = 1524` checks).
  - Offline checks: GCC `HARDEN=1 LTO=1 -Werror -Wframe-larger-than=8192` + `make check-security` (`47 checks, elf=1`), Clang `HARDEN=1 -Werror -Wframe-larger-than=8192` + `make check-security` (`47 checks, elf=1`), `clang --analyze -analyzer-werror` (all 8 modified `.c` files, 0 findings), UBSan+LSan `make all test` (`1524 checks`, 0 UB, 0 leaks), `make check-version` (`0.16.3`), `make check-help`, `groff -man -Tutf8 -z -ww man/ctron.1`, `LANG=C.UTF-8 make comptest`, `LANG=C.UTF-8 make tuitest-offline` (`19/19` flows, `91` checks): ALL PASS.
  - Live checks on ASUS TUF A16 FA608PP: `./build/ctron --gpu-clock 1500` (idle stayed `P8 / 180 MHz / 5.96 W`, `--gpu-clock reset` clean) and temp-config `ctron snapshot apply` (`Quiet -> Balanced` + `pl = 65,85,95` verified holding `65/85/95 W` at `t=0.2 s` and `t=5.2 s`, then restored to `70/90/100 W`): ALL PASS.
- **Next:** commit `v0.16.3`; then proceed to Step 2 (`v0.17.0` — `asusd`-free TUF `kbd_rgb_mode`/`kbd_rgb_state` + full `AuraModeNum` table, CPUID-based `ryzen_smu` + 8 KiB `pm_table` + `rsmu_cmd`, `asus-armoury` PL3/periph paths, and `99-ctron.rules`/`tmpfiles` updates).

Signed: **Antigravity** — `v0.16.3` live-verified and offline-hardened.

---

## Previous session — 2026-12-23 (Release `v0.16.2` — Architectural Hygiene, <8 KiB Stacks, Zero-`hw_init` Config CLI & Build Polish)

**Antigravity / ASUS TUF A-series** — closed every remaining `REVIEW.md §2.2–§2.5` architectural hygiene item in 5 clean atomic commits atop `v0.16.1` (`3c36543`), added a prominent unverified-Intel-hardware note to `README.md`, enforced `-Wframe-larger-than=8192` in CI, and cut **`v0.16.2`**:

- **`b37d985` — Zero-`hw_init()` config-only & daemon-control CLI (`src/main.c`, `src/settings.{h,c}`, `tests/test_util_config.c`):** added `settings_load(NULL)` and moved `--setup`, `mode list|show|add|delete`, `snapshot list|delete`, `fancurve list|delete|apply --dry-run`, no-op `--apply-startup`, and `--daeboard-start|stop|reload` ahead of `hw_init()` (verified zero `nvidia-smi` invocation on config-only CLI).
- **`a77ea53` — All stack frames strictly under 8 KiB (`src/hw.h`, `src/hw_sensors.c`, `src/hw_asusd.c`, `src/control.c`, `src/fan.c`, `src/main.c`, `src/ui/editor_daeboard.c`, `src/display/display_{kde,hypr}.c`):** added reusable `hw_cache_t.proc_buf[16384]` (zero poll-loop `malloc`, zero static BSS) with out-of-line `read_telem_extras()`/`read_core_now()`, heap-allocated `hw_state_t` / mode tables / one-shot worker & display buffers, replaced `hypr_obj_from()`'s 16 KiB copy with a pointer, and removed `display_hypr.c` static `kw[]`. Enforced via `-Wframe-larger-than=8192` in `.github/workflows/ci.yml`.
- **`2a8bcb0` — Remaining mutable-static, dead-code & style hygiene (`src/hw.h`, `src/control_{power,periph}.c`, `src/ui/{ui,ui_internal.h,panel_telem_full,editor_daeboard}.c`, `src/util.{h,c}`, `src/telem.{h,c}`, `src/daeboard.{h,c}`, `.editorconfig`, `.clang-format`, `tests/`):** moved `s_smu_tee_dead` & `sysfs_dead_logged` into `hw_cache_t` and `telem_poll()` delta statics into `ui_ctx_t`, switched `ut_log_get()` to re-entrant caller-buffer `int ut_log_get(int idx, char *buf, size_t n)`, deleted dead `telem_spark()`, added `.editorconfig` + `.clang-format`, and converted leading tabs in `daeboard.{h,c}` / `editor_daeboard.c` to 4 spaces.
- **`e7115a0` — Build & packaging polish (`Makefile`, `flake.nix`):** switched `Makefile` to `-MMD -MP` automatic per-object header dependencies (`-include $(DEP)`) with `VERSION` scoped to `build/main.o` and `build/cli_status.o` (verified touching `panel_telem_internal.h` rebuilds only 4 objects), and aligned `flake.nix` with `make install PREFIX="$out" STRIP=0` + `doCheck = true` + `systems = [ "x86_64-linux" ]`.
- **`d4705a8` — README unverified Intel notice (`README.md`):** qualified the CPU badge, added an upfront `[!NOTE]` banner, and highlighted in the Compatibility matrix that Intel Core / Core Ultra support is mock-verified only and not yet confirmed on real hardware.
- **Release bump (`v0.16.2`):** updated `VERSION`, `README.md` badge, `flake.nix`, `contrib/PKGBUILD`, `CHANGELOG.md`, `REVIEW.md` (`§2` 5/5 closed), `NEXT.md`, and `.github/workflows/ci.yml` (`-Wframe-larger-than=8192` locked). Local `contrib/ctron.desktop` and `docs/banner.png` remain untouched.
- **Verification (100% offline):**
  - GCC `CFLAGS="-O2 -Wall -Wextra -Werror -Wframe-larger-than=8192" HARDEN=1 LTO=1 make && HARDEN=1 make check-security`: PASS (0 warnings, `47 checks, elf=1`).
  - Clang `CC=clang CFLAGS="-O2 -Wall -Wextra -Werror -Wframe-larger-than=8192" HARDEN=1 make && HARDEN=1 make check-security`: PASS (0 warnings, `47 checks, elf=1`).
  - Full-tree `clang --analyze -Xanalyzer -analyzer-werror`: PASS (40/40 `.c` files, 0 findings).
  - UBSan + LSan (`-O1 -g -Wall -Wextra -Werror -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fsanitize=undefined,leak -fno-sanitize-recover=all`) `make all test`: PASS (`1483 + 19 = 1502 checks`, 0 warnings, 0 UB, 0 leaks).
  - `make check-version` (`0.16.2`), `make check-help`, `groff -man -Tutf8 -z -ww man/ctron.1`, `udevadm verify contrib/99-ctron.rules`, `LANG=C.UTF-8 make comptest` (bash/zsh/fish 75/75), `LANG=C.UTF-8 make tuitest-offline` (19/19 flows, 91 checks), and staged `make install PREFIX=/usr DESTDIR=... STRIP=0` + `make uninstall`: ALL PASS.
- **Next:** push `main` + `v0.16.2` tag; then cut the lean AMD-only, non-telemetry core `ctron` branch (`REVIEW.md §4`) or run real-hardware field checks (`NEXT.md` §1–§10).

Signed: **Antigravity** — `v0.16.2` release ready, verified offline.

---

## Previous session — 2026-12-23 (Release `v0.16.1` — Security Hardening, Remaining P0 Closures, CI & Modular Split)

**Antigravity / ASUS TUF A-series** — closed all `v0.16.1` P0 findings (`REVIEW.md §1.1–§1.7`, flipping all remaining code `AUDIT.md` entries `A1, A7, C7, F4, F5, H1` back to `[x]`), added full ELF hardening + `make check-security` + GitHub Actions CI, split the 7 largest C source files into 40 focused units, and cut **`v0.16.1`**:

- **C utility, control, CLI & CSV hardening (`src/util.{h,c}`, `src/control.c`, `src/control_power.c`, `src/cmds.c`, `src/cli_status.c`):**
  - Fixed `ut_atomic_commit()` short-circuit `&&` fd leak (`fclose(f)` always executes) and closed `/dev/null` descriptors with `O_CLOEXEC` inside `argv_run()` / `write_bytes_via_argv_impl()`.
  - Fixed `ut_find_in_path()` CWD binary-hijack bug (empty and relative `PATH` segments are skipped instead of resolving `./<name>`).
  - Added `ut_sysfs_path_safe()` (canonical `/sys/...`, rejecting `.`/`..`, empty/trailing segments, and control bytes) gating `ut_priv_write()`, `ut_priv_write_bin()`, and `sysfs_write_paths()` prior to `sudo -n tee`.
  - Added `ut_mode_root_exec_safe()` + `ut_trusted_root_exec()` (`lstat`+`stat` root-owned regular/symlink non-group/world-writable check) gating `/usr/local/bin/ctron-ppt` in `src/control_power.c`.
  - Added `ut_parse_int_exact()`, migrated `cmds.c` (`hz`, `battery`, `nv-boost`, `nv-temp`, `gpu-clock`, `cpu-temp`) off raw `atoi()`, rejected trailing garbage tokens in `aura`/`fan-curve`/`fan`, and tightened `ut_read_int()` to return `-1` (`EINVAL`) on non-numeric/empty/trailing-garbage sysfs files instead of `0`.
  - Hardened `--csv <file>` (`cmd_csv()`) to open once via `O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC` (`0600`) + `fstat(S_ISREG)` + `pread()` header verification, and added `lstat` ownership check to `ut_singleton_leave()`.
  - Added `ut_ascii_ineq()` and `ut_ascii_icontains()`, replacing all 125 `strcasecmp`/`strncasecmp`/`strcasestr` calls across `src/` so ASCII folding stays immune to `tr_TR.UTF-8` `LC_CTYPE` (locked in `scripts/check-security.sh` `nm -u` check and tested under `LC_CTYPE=tr_TR.UTF-8`).
  - Fixed `[` / `]` being dropped in active TUI text inputs (`ui_text_input_active()` + `editor_daeboard_typing()` in `src/ui/{ui,editor_daeboard}.c`; verified with `[n1]` notes in `scripts/tui_smoke.py`), switched `profile_gen_name()` / `fcurve_gen_name()` to one-shot `prof_seed_rng()`, annotated `ut_log`/`ut_progress`/`errf` with `format(printf)`, and fixed `-O1 -Werror` warnings in `src/hw_sensors.c` / `src/profile_meta.c`.
- **Script hardening (`contrib/ctron-ppt`, `scripts/ctron-toggle.sh`):**
  - Hardened `contrib/ctron-ppt` with `set -eu`, `umask 077`, fixed `PATH`, `is_pos_dec()` rejecting leading zeros (eliminating POSIX octal traps like `tctl 070 -> 56 °C`), `15000..150000 mW` + `SPL <= SPPT <= FPPT` enforcement, and `SMU_DIR` symlink refusal.
  - Hardened `scripts/ctron-toggle.sh` to target only this user's live TUI via its singleton pidfile (`UID` + `/proc/<pid>/comm == ctron`, never signalling headless `--csv`/`--watch`/`--follow` or other users), scope `/tmp` fallback files by UID, create KWin scripts via `mktemp` (`$RANDOM` bashism removed), cap `ctron-toggle.log` at 32 KiB, and support common terminal emulators.
- **Full ELF `HARDEN=1`, `make check-security`, tests & CI (`Makefile`, `scripts/check-security.sh`, `.github/workflows/ci.yml`, `tests/test_{util_config,hw_parse}.c`):**
  - Expanded `HARDEN=1` to PIE (`-fPIE -pie`), Full RELRO (`-Wl,-z,relro,-z,now`), NX stack (`-Wl,-z,noexecstack`), `-fstack-protector-strong`, `-fstack-clash-protection`, `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2`, and `-Wformat -Wformat-security`.
  - Added `scripts/check-security.sh` (`make check-security`, **47 checks** under `LC_ALL=C`: zero `system`/`popen`/`pclose`/`strcasecmp`/`strncasecmp`/`strcasestr` symbols, zero mutable `.data`/`.bss` in `hw*.o`, ELF PIE/Full RELRO/NX/Canary, POSIX `sh -n`, 27 adversarial `ctron-ppt` rejections + mock-SMU binary payload + symlink refusal, `ctron-toggle.sh` invariants & symlinked log test, `--csv` symlink refusal, `udevadm verify`, optional `shellcheck`).
  - Added `.github/workflows/ci.yml` (`permissions: contents: read`, GCC+Clang `-Werror`, `HARDEN=1 LTO=1`, `clang --analyze -analyzer-werror`, UBSan+LSan, `shellcheck`, `udevadm verify`, `groff`, `check-version`, `check-help`, `comptest`, `tuitest-offline`, staged `install`/`uninstall`).
- **Modular split of oversized C files (`src/`, `src/ui/`, `Makefile`, `scripts/check-security.sh`):**
  - Split the 7 largest `.c` files (`1,794–3,899 L`) into focused `~190–1,300 L` units (26 → 40 `.c` files total, zero behavior change): `panel_telem_{full,cpu,gpu,sys}.c`, `panel_profiles{,_edit,_fcurve,_draw}.c`, `control{,_power,_periph}.c`, `profile{,_meta,_fcurve}.c`, `hw_{parse,topo}.c`, `panel_{workspace,power,system}.c`, and `main.c` + `cli_status.c` (retired duplicate `utf_cells()` → `ut_cells()`).
- **Release bump & doc cleanup (`v0.16.1`):** updated `VERSION`, `README.md` badge (dropped duplicate TR quick-start block, synced `CTRON_SYSFS_ROOT` & `check-security`), `flake.nix`, `contrib/PKGBUILD`, promoted `CHANGELOG.md` `[0.16.1] — 2026-12-23`, synced `AGENTS.md`, `SECURITY.md` (fixed §4.3 `ctron-ppt` contradiction & `control*.c` refs), `CONTRIBUTING.md`, `REVIEW.md` (refreshed split-file refs & counts), `AUDIT.md`, `man/ctron.1`, trimmed completed-release repeats in `NEXT.md`, and archived the 2 completed design specs (`design-intel-hybrid-cpu.md`, `design-snapshot-topology-v2.md`) into `docs/history/` (deliberately leaving local `contrib/ctron.desktop` and `docs/banner.png` untouched).
- **Verification (100% offline):**
  - GCC `CFLAGS="-O2 -Wall -Wextra -Werror" HARDEN=1 LTO=1 make && HARDEN=1 make check-security`: PASS (0 warnings, `47 checks, elf=1`).
  - Clang `CC=clang CFLAGS="-O2 -Wall -Wextra -Werror" HARDEN=1 make && HARDEN=1 make check-security`: PASS (0 warnings, `47 checks, elf=1`).
  - Full-tree `clang --analyze -Xanalyzer -analyzer-werror`: PASS (40/40 `.c` files, 0 findings).
  - UBSan + LSan (`-O1 -g -Wall -Wextra -Werror -fsanitize=undefined,leak -fno-sanitize-recover=all`) `make test`: PASS (`1485 + 19 = 1504 checks`, 0 UB, 0 leaks).
  - `make check-version` (`0.16.1`), `make check-help`, `groff -man -Tutf8 -z -ww man/ctron.1`, `udevadm verify contrib/99-ctron.rules`, `make comptest` (bash/zsh/fish 75/75 each), `make tuitest-offline` (19/19 flows, 91 checks incl. `[n1]` bracketed note), and staged `make install PREFIX=/usr DESTDIR=... STRIP=0` + `make uninstall`: ALL PASS.
- **Next:** push `v0.16.1` + tag `v0.16.1` (verifies first GitHub Actions CI run); then branch the lean AMD-only non-telemetry core `ctron` line or proceed to `v0.17.0` remaining hygiene (`REVIEW.md §2.2–§2.5`).

Signed: **Antigravity** — `v0.16.1` release ready, verified offline.

---

## Previous session — 2026-12-10 (v0.16.0 Code Critique, Documentation Reorganization & AMD-Only Core Branch Note)

**Antigravity / ASUS TUF A-series** — performed a fresh full-codebase engineering critique of `v0.16.0` (`5640f6b`), reorganized and archived stale documentation verbatim, logged all newly discovered bugs into `REVIEW.md` and `AUDIT.md`, and recorded the user's strategic branch plan:

- **Verbatim history archiving (`docs/history/`):**
  - Archived the completed `v0.9.0` critique to [docs/history/review-v0.9.0.md](docs/history/review-v0.9.0.md), closed Phase A audit notes to [docs/history/intel-problems-2026-12.md](docs/history/intel-problems-2026-12.md) (removing `docs/intel-problems.md`), and `2026-11-17`–`2026-12-07` handoff sessions (`1,324` lines) to [docs/history/handoff-2026-11-12-07.md](docs/history/handoff-2026-11-12-07.md) so root `HANDOFF.md` stays concise and single-read friendly.
- **Refreshed `REVIEW.md` & `AUDIT.md` (7 newly verified code findings for `v0.16.1`):**
  - Recorded every verified bug/risk from this audit in [REVIEW.md](REVIEW.md) (§1.1–§1.7) and flipped matching entries in [AUDIT.md](AUDIT.md) (`A1`, `A7`, `C7`, `F4`, `F5`, `H1`) to `[~]`:
    1. `tr_TR.UTF-8` `strcasecmp`/`strncasecmp` (`124` call sites across `src/` break on `i`/`I` inside the TUI where `LC_CTYPE` stays `tr_TR.UTF-8`; live-proven `strcasecmp("Ice","ice") == -32`).
    2. `ut_atomic_commit()` (`src/util.c:181`) short-circuit `&&` skips `fclose(f)` on `fflush`/`fsync` failure (`FILE *`/fd leak).
    3. Root `NOPASSWD` `contrib/ctron-ppt` lacks leading-zero rejection (live-proven POSIX octal failure on `080` and silent `070` → `56 °C` miswrite) and has no min/max Watt safety clamp (`1..999999 mW`).
    4. `src/ui/ui.c:1701` globally drops `[` and `]` even inside active `tinput_t` text inputs.
    5. `src/cmds.c` raw `atoi()` (`hz`/`battery`/`nv-boost`/`nv-temp`/`gpu-clock`) silently accepts trailing garbage, and `ut_read_int()` (`src/util.c:199`) returns `0` instead of `-1` on non-numeric sysfs garbage (`intel_pstate/no_turbo` risk).
    6. `scripts/ctron-toggle.sh` `pgrep`/`pkill -x ctron` collides with headless `--csv`/`--watch`/`--follow` processes, uses bashism `$RANDOM` in `#!/bin/sh`, lacks UID in `/tmp` fallback, and grows `ctron-toggle.log` unbounded.
    7. `profile_gen_name()`/`fcurve_gen_name()` re-seed `srand()` on every call; uncommitted `contrib/ctron.desktop` shebang + `0755` hygiene.
  - Logged architectural/build debt (`REVIEW.md §2`: god-files `panel_telem_full.c` 3,899 L / `panel_profiles.c` 3,096 L / `control.c` 2,668 L / `profile.c` 2,222 L, 24–39 KiB stack frames, remaining statics/`ut_log_get`/`utf_cells`/`telem_spark`/tabs, early `hw_init()` in config-only CLI, `Makefile` `-MMD -MP`, `flake.nix`) and zero CI/CD (`§3`).
- **Strategic note — planned AMD-only, non-telemetry base `ctron` branch (`REVIEW.md §4`, `NEXT.md`, `AGENTS.md`):**
  - Documented the user's decision to create a lean base `ctron` branch **without `5 Telemetry` and targeting AMD CPUs only**, keeping the 4 control views (`1 Power`, `2 Fans`, `3 Display & Light`, `4 Snapshots`) + live top summary strip so real-hardware verification and core architectural progress advance cleanly on live AMD ASUS TUF machines.
- **Root doc sync (`README.md`, `NEXT.md`, `AGENTS.md`, `HARDWARE.md`, `SECURITY.md`, `CHANGELOG.md`):**
  - Fixed drift across `README.md` (`FAN` → `THERMAL`, `19 flows / 91 checks`, `--cpu-temp` AMD/Intel comment), `AGENTS.md` (CPU scope, Rule 1 ASCII folding note, core branch note), `NEXT.md` (`v0.16.1` bugfix+CI + AMD core branch plan + closed item 6), `HARDWARE.md` (`120/135/150 W`, `freq = group <tok>`), `SECURITY.md` (`/run/thermald/`, updated `ctron-ppt` summary + §1.3 note), and `CHANGELOG.md` (`[Unreleased]` Documentation entry).
- **Next:** commit doc reorganization; fix `v0.16.1` P0 findings (`REVIEW.md §1`) + add `.github/workflows/ci.yml`; then branch the lean AMD-only, non-telemetry core `ctron` line.

Signed: **Antigravity** — `v0.16.0` critique, documentation reorganization, open bug ledger & AMD-only core branch note.

---

## Previous session — 2026-12-08 (Test Suite Modernization & Phase B Coverage Refresh)

**Antigravity / ASUS TUF A-series** — refreshed the automated unit, mock-sysfs, shell-completion, and TUI smoke suites atop `v0.16.0` (`a7caf74`):

- **Unit test runner & daeboard coverage (`tests/test_harness.h`, `tests/test_core.c`, `tests/test_daeboard.c`):**
  - Added global assertion counter (`g_test_checks`), per-suite check counts (`fan` 128, `util_config` 515, `hw_parse` 307, `snapshots` 229, `sysfs_mock` 226 → **1405 checks**), and CLI substring suite filtering (`./build/test_core <substr>`, exit `2` on no match).
  - Added check counter and `file:line` failure diagnostics to `test_daeboard.c`, plus brightness/color boundary cases and `CTRON_SYSFS_ROOT` offline-shield verification (**19 checks**).
- **Hardened `errno` & mock-sysfs assertions (`tests/test_util_config.c`, `tests/test_sysfs_mock.c`):**
  - Verified exact `errno` preservation in `ut_read_u64()` (`EINVAL`, `ERANGE` overflow, empty-file error, `EACCES` on `chmod 0000` CVE-2020-8694 when non-root, and `ENOENT`).
  - Added `/run/thermald/thermald.pid` edge-case & round-trip checks in `check_sys_path_edges()` and verified `ut_priv_denied()` latching on read-only TCC `cur_state`.
- **Shell completion & TUI smoke expansion (`scripts/completion_test.py`, `scripts/tui_smoke.py`):**
  - Added 11 new completion test cases (**75/75 checks** each across bash, zsh, and fish) covering `--freq=`, `--battery`, `--pl`, `--cpu-temp`, `--nv-boost`, `--nv-temp`, and `--apply-startup --dr`.
  - Updated `scripts/tui_smoke.py` to `v0.16.0` (`sys_path()` synced with `/run/thermald/`, check-count summary, remaining `PPT` test strings updated to `PL`) and expanded `flow_offline_hybrid_tui()` (`hybrid_intel_b` text `--doctor`/`--status`, `4 Snapshots` portable `cpu-temp = off` round-trip, `CVE-2020-8694` CPU Telemetry note; plus `hybrid_intel_i915` verifying Intel `i915` `gt_act_freq_mhz` 950 MHz detail and missing `max_power_uw` → `powercap max unavailable`).
- **Verification:** UBSan+LSan (`-fno-sanitize-recover=all`) `make test` (`1405 + 19 = 1424 checks`, 0 UB, 0 leaks), clean `make` (0 warnings), `make comptest` (bash/zsh/fish 75/75 each), `make tuitest-offline` (19/19 flows, **91 checks**), live `make tuitest` (18/18 flows, **81 checks**), `make check-version`, and `make check-help` all PASS.
- **Next:** working tree ready for user commit (`test: refresh unit, mock-sysfs, completion and TUI smoke suites`).

Signed: **Antigravity** — `v0.16.0` test suite refresh complete and verified.

---

## Previous session — 2026-12-08 (Release v0.16.0 Prepared & Verified)

**Antigravity / ASUS TUF A-series** — completed final pre-release audit across the entire codebase and cut **`v0.16.0`** (consolidating the `CTRON_SYSFS_ROOT` offline test shield & 4-unit `hw*.c` split, full `5 Telemetry` revamp, and Intel Core / Core Ultra + unified hybrid topology Phases A & B):

- **Pre-release doc cleanup:** replaced remaining `--ppt` examples with `--pl` in `CONTRIBUTING.md` and `.github/ISSUE_TEMPLATE/hardware_report.yml`.
- **Version bump (`v0.16.0`):** updated `VERSION`, `README.md` badge, `flake.nix`, `contrib/PKGBUILD`, promoted `CHANGELOG.md` `[Unreleased]` → `[0.16.0] — 2026-12-08`, and moved remaining Phase 2C/2D CI & modular refactor work to `v0.17.0` in `NEXT.md`.
- **Full release verification:** `make` (`build/ctron --version` → `ctron 0.16.0`), `HARDEN=1 LTO=1 make`, `CC=clang make` (0 warnings), UBSan+LSan (`-fno-sanitize-recover=all`) `make test` (`core tests ok` + `test_daeboard ok`, 0 UB, 0 leaks), full-tree `clang --analyze` (all 26 `.c` files, 0 findings), `make check-version`, `make check-help`, `make comptest` (bash/zsh/fish 64/64 each), `udevadm verify contrib/99-ctron.rules`, `groff -man -Tutf8 -z -ww man/ctron.1`, staged `make install PREFIX=/usr DESTDIR=... STRIP=0`, `make tuitest-offline` (19/19 flows / 84 checks), and live `make tuitest` (18/18 flows / 76 checks) all PASS.
- **Next:** commit release bump + create annotated tag `v0.16.0` (user runs `git commit` / `git tag -a v0.16.0` / `git push` outside sandbox); then proceed to `v0.17.0` (CI workflow + modular UI/control/profile split) and §12 real Intel laptop field verification.

Signed: **Antigravity** — `v0.16.0` release ready.

---

## Previous session — 2026-12-08 (Phase B Audit — All 13 Findings Fixed & Verified)

**Antigravity / ASUS TUF A-series** — performed a line-by-line adversarial audit of Phase B (`411dc61`) and resolved all **13 findings** (3 high, 5 medium, 5 low) with regression tests:

- **Snapshot `cpu-temp = off` portability & UI seeds (`src/profile.{h,c}`, `src/ui/panel_profiles.c`, `src/ui/panel_workspace.c`, `src/cmds.c`):**
  - Added portable `m->cpu_temp == -1` sentinel for `cpu-temp = off`/`reset` so `.ctr` round-trips as `cpu-temp = off` (never collapsing to `95 °C` maximum throttle on Intel Core Ultra) and diffs against live `ctrl_cpu_temp_range()` `hi` (`110 °C` on Intel, `95 °C` on AMD).
  - Clamped fallback `85 °C` seeds via `ctrl_cpu_temp_range()` across `panel_workspace.c` and `panel_profiles.c`, labeled Intel TCC as `tcc` in `profile_capture_line()` and `temp` in `profile_meta_summary()`, and aligned `HW_PL_INTEL_RAPL` missing-maxima messages (`intel-rapl` / `powercap`).
- **Hardware & control RAPL/TCC/iGPU hardening (`src/hw.{h,c}`, `src/hw_sensors.c`, `src/control.c`, `src/ui/panel_telem_full.c`):**
  - Preserved true live `hw->cpu_temp_max_c` when Intel TCC dual read-back fails on locked `coretemp` `temp*_max` (never overwriting `hw->cpu_temp_lim` with unapplied `cur_state`).
  - Guarded `ctrl_pl_limits()` against nominal-TDP `max_power_uw` below live `PL1`/`PL2` so `pl off` never throttles stock power and `B60`/`P80` are not clamped down.
  - Cleared stale `ut_priv_denied()` on verified `ctrl_set_pl()`/`ctrl_pl_off()` success (partial-domain MMIO `EACCES` while MSR succeeds).
  - Switched `rapl_energy_denied` to per-domain `rapl_energy_denied[3]` so `0400` `core`/`uncore` sub-domains latch independently without 250 ms `EACCES` churn.
  - Switched `tcc_probe()`, `hw_read_tcc_live()`, and `ctrl_set_cpu_temp()` read-back to strict `ut_read_u64()` (rejecting non-numeric sysfs garbage instead of `atoi == 0`).
  - Added `igpu_hwmon_looked` so `xe` iGPUs without an `hwmon` node stop re-globbing `/sys/class/hwmon/hwmon*` every 250 ms (re-probing only if a previously cached hwmon directory vanishes).
- **`--doctor`, `--status`, `contrib/` & `SECURITY.md` (`src/main.c`, `contrib/{ctron.tmpfiles.conf,99-ctron.rules,sudoers.ctron.example}`, `SECURITY.md`):**
  - Used `dash_if()` for `--doctor` TCC `live` temperature, dropped misleading `ut_path_exists(ep)` fallback on `rapl energy` status, and added a ≤40 ms priming-window settle in `--status [--json]` strictly when opt-in Intel `energy_uj` is already primed on live hardware (0 ms cost on AMD and default `0400` Intel).
  - Added least-privilege PCI `tcc_offset_degree_celsius` rules to `ctron.tmpfiles.conf`, `99-ctron.rules`, `sudoers.ctron.example`, and `SECURITY.md`, narrowed `99-ctron.rules` powercap trigger to `ACTION=="add", SUBSYSTEM=="powercap", KERNEL=="intel-rapl:0|intel-rapl-mmio:0"`, and narrowed `sudoers.ctron.example` RAPL targets to `intel-rapl:0` / `intel-rapl-mmio:0` + `constraint_[0-9]_power_limit_uw`.
- **Tests & verification (`tests/test_{hw_parse,snapshots,sysfs_mock}.c`):**
  - Added regression assertions for `.ctr` `cpu-temp = off` round-trip/diff, Intel TCC dual-verify preservation, non-numeric TCC rejection, nominal-TDP `max_power_uw` refusal, partial MMIO `EACCES` `priv_denied` clearing, per-domain `rapl_energy_denied[1]`, and `xe` without `hwmon`.
  - **All checks PASS:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make` (0 warnings), UBSan+LSan `make test` (0 UB, 0 leaks, `core tests ok` + `test_daeboard ok`), `clang --analyze` (0 findings across 9 modified `.c` files), `nm` (0 static BSS in `hw*.o`, 0 `popen`/`pclose`/`system`), `udevadm verify contrib/99-ctron.rules` (`Success: 1, Fail: 0`), `groff -man -Tutf8 -z -ww man/ctron.1` (0 warnings), `make check-version`, `make check-help`, `make comptest` (bash/zsh/fish 64/64 each), `make tuitest-offline` (19/19 flows / 84 checks), live `make tuitest` (18/18 flows / 76 checks), and live `--doctor --json` / `--status --json`.
- **Next:** working tree ready for user review/commit (`fix(cpu): ...`); real Intel laptop §12 field verification remains open until hardware is available.

Signed: **Antigravity** — Phase B audit fixes complete and verified.

---

## Previous session — 2026-12-08 (Intel CPU Support — Phase B Complete)

**Antigravity / ASUS TUF A-series** — implemented **Phase B** of [docs/history/design-intel-hybrid-cpu.md](docs/history/design-intel-hybrid-cpu.md) across all 5 packages (Intel RAPL PL1/PL2 + `thermald`, wrap-around-safe `energy_uj` watt telemetry, mainline `TCC Offset` `--cpu-temp`, PCI-verified `i915`/`xe` iGPU telemetry, `contrib/` least-privilege rules, docs, and full hermetic tests):

- **Paket 1 — `HW_PL_INTEL_RAPL` (MSR + MMIO) & `thermald` (`src/util.c`, `src/hw.{h,c}`, `src/hw_parse.c`, `src/control.c`, `src/main.c`):**
  - Added `/run/thermald/` to `ut_sys_path()`/`ut_sys_unroot()`, preserved `fopen`/`fgets` `errno` across `ut_read_file()`/`ut_read_u64()`, added pure `hw_rapl_uw_to_w()` and `hw_rapl_effective_w()`, and cached RAPL MSR/MMIO/core/uncore paths + constraint indices on `hw_state_t` (zero mutable static BSS).
  - Implemented `rapl_probe()` (always runs on Intel so `energy_uj` coexists with `asus-armoury`), live `min(MSR, MMIO)` reads in `hw_read_sysfs_pl()`, `ctrl_pl_limits()` (`max_power_uw` in `15..250 W`), dual-domain MSR+MMIO writes in `pl_write()` (enabling `enabled=1`, continuing to MMIO when MSR is firmware-locked), Rule 4 `rapl_verify_pl()` in `ctrl_set_pl()` and `ctrl_pl_off()`, and zero-fork `hw_thermald_active()` surfaced in `--doctor [--json]`.
- **Paket 2 — `intel-rapl` `energy_uj` watt telemetry (`src/hw.{h,c}`, `src/hw_internal.h`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/main.c`, `src/ui/panel_telem_full.c`):**
  - Added pure wrap-around-safe `hw_rapl_delta_mw()` (`dt_ms <= 0 || >= 30000` & `> 500 W` guards), `hw_read_intel_rapl_energy()` with ≥20 ms cadence gate and one-shot `EACCES`/`EPERM` `rapl_energy_denied` latch (CVE-2020-8694, zero `sudo` from poll loops), `cpu_power.source = "intel_rapl"` in `--status --json`, `rapl energy` status in `--doctor`, and honest Intel `PKG PWR`/`CORE PWR`/`UNCORE` labels + `PKG` silicon draw in `5 Telemetry`.
- **Paket 3 — Intel mainline `TCC Offset` `--cpu-temp` (`src/hw.{h,c}`, `src/hw_parse.c`, `src/control.{h,c}`, `src/cmds.c`, `src/profile.c`, `src/main.c`, `src/ui/{panel_workspace,panel_profiles}.c`):**
  - Added `hw_tcc_iface_t`, pure `hw_tcc_target_to_offset()` / `hw_tcc_offset_to_target()`, `tcc_probe()` (`cooling_device*` `TCC Offset` then PCI `tcc_offset_degree_celsius`, disabled when `TjMax` unknown, zero `/dev/cpu/*/msr`), `hw_read_tcc_live()`, shared `ctrl_cpu_temp_range()` (`[max(50, TjMax - max_offset)..TjMax]`, `off` → `TjMax`), Rule 4 dual read-back (`cur_state` + `coretemp` `temp*_max`), `50..115 °C` `.ctr` parsing, and dynamic TUI/CLI/`--doctor` wiring (`cpu_temp_limit_iface = "tcc_offset"`).
- **Paket 4 — Intel `i915` & `xe` iGPU telemetry (`src/hw.h`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/main.c`, `src/ui/panel_telem_full.c`):**
  - Added `hw_igpu_drv_t` / `hw_igpu_drv_name()`, PCI `0x8086` + class `0x03*`-verified DRM probing (excluding NVIDIA `0x10de` and connector entries), live `xe` (`act_freq` + optional `xe` hwmon temp/power isolated from `hw_apu_ppt_mw()`) and `i915` (`gt_act_freq_mhz` / `rps_act_freq_mhz`) reads, and driver-aware `--status [--json]`, `--doctor [--json]`, and `5 Telemetry · iGPU` rendering.
- **Paket 5 — `contrib/`, docs & full Phase B tests (`contrib/*`, `SECURITY.md`, `HARDWARE.md`, `README.md`, `man/ctron.1`, `NEXT.md`, `CHANGELOG.md`, `tests/test_{hw_parse,sysfs_mock}.c`, `scripts/tui_smoke.py`):**
  - Updated `contrib/ctron.tmpfiles.conf` (RAPL limits without `energy_uj`), `contrib/99-ctron.rules` (`ATTR{type}=="TCC Offset"` + `SUBSYSTEM=="powercap"`), `contrib/sudoers.ctron.example`, `SECURITY.md`, `HARDWARE.md` (EN+TR), `README.md`, `man/ctron.1`, and `NEXT.md`.
  - **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make` (0 warnings across all), UBSan+LSan `make test` (0 UB, 0 leaks, `core tests ok` + `test_daeboard ok`), `clang --analyze` (0 findings across all 11 modified `.c` files), `nm` zero mutable static BSS in `hw*.o` and zero `popen`/`pclose`/`system` in `build/ctron`, `udevadm verify contrib/99-ctron.rules` (Success: 1, Fail: 0), `groff -man -Tutf8 -z -ww man/ctron.1` (0 warnings), `make check-version`, `make check-help`, `make comptest` (bash/zsh/fish 64/64 each), `make tuitest-offline` (19/19 flows / 84 checks incl. `hybrid_intel_b`), live `make tuitest` (18/18 flows / 76 checks), and live `--doctor --json` / `--status --json` (valid JSON) all PASS.
- **Next:** working tree ready for user review/commit; real Intel laptop §12 field verification remains open until hardware is available, or continue `v0.16.0` Phase 2C CI workflow.

Signed: **Antigravity** — Intel CPU support Phase B complete.

---

## Previous session — 2026-12-08 (Second-Pass Phase A Audit Follow-up Fixes)

**Antigravity / ASUS TUF A-series** — closed 3 remaining edge-case bugs uncovered by a second full pass over Phase A (`7851284`) and `8d54975`:

- **Snapshot Core Limits `A` aggregate preservation (`src/ui/panel_profiles.c`):** `panel_profiles_cores_close()` now copies `res.freq = live_part.freq` (and includes `res.freq` in `changed`) so staging all live cores to a single MHz via `A` inside Snapshot Core Limits persists the collapsed aggregate ceiling instead of silently reverting to the old `freq`.
- **Control layer consistency (`src/control.c`):** added 3-state `armoury_verify_pl()` Rule 4 read-back verification in `ctrl_pl_off()`, aligned `ctrl_set_cpu_temp()`'s missing-driver log branch with `ctrl_has_ryzen_smu_tctl(hw)` (for `asus-armoury` + `ryzen_smu` coexistence), and guarded `ctrl_set_epp()` against missing `energy_performance_preference` BEFORE unlocking `scaling_governor` (zero side effects on non-EPP CPUs).
- **Regression tests (`tests/test_sysfs_mock.c`, `scripts/tui_smoke.py`):** added mock-sysfs assertions for `ctrl_pl_off()` read-back + no-side-effect missing-EPP refusal, and offline Intel TUI coverage of Snapshot Core Limits `A` collapsing to `freq = 3200`.
- **Next:** ready to commit these 3 follow-up fixes, then proceed to **Phase B** of [docs/history/design-intel-hybrid-cpu.md](docs/history/design-intel-hybrid-cpu.md).

Signed: **Antigravity** — Phase A second-pass audit fixes.

---

## Previous session — 2026-12-08 (Phase A Audit Fixes — All 12 `docs/history/intel-problems-2026-12.md` Items Resolved)

**Antigravity / ASUS TUF A-series** — resolved all 12 findings logged in [docs/history/intel-problems-2026-12.md](docs/history/intel-problems-2026-12.md) with regression tests across unit, mock-sysfs, CLI, and offline TUI suites:

- **Hardware, write-verify & CLI diagnostics (`src/hw_parse.c`, `src/hw.c`, `src/control.{h,c}`, `src/cmds.c`, `src/main.c`):**
  - Guarded `cmd_status()` against `NULL` `hw_temp_src_name(HW_TEMP_NONE)` (`"none"` fallback).
  - Unified `hw_read_sysfs_pl()` in `hw_init()` / `hw_refresh_live()` so valid `asus-armoury` reads set `hw->pl_limits_live = true` (clearing honestly on stale `≤ 5 W` when `ryzen_smu` is absent), added 3-state Rule 4 `armoury_verify_pl()` read-back verification in `ctrl_set_pl()`, dynamic `cmd_status()` live-source label (`live armoury` / `live ryzen_smu` / `live intel_rapl`), and `asus-armoury` detection in `cmd_doctor()` `pl_sysfs`.
  - Added shared `ctrl_has_ryzen_smu_tctl()` so `cmd_doctor()` accurately reports `cpu_temp_limit_iface = "ryzen_smu"` even when `asus-armoury` handles PL1/2/3 alongside `ryzen_smu`.
  - Aligned `cmds.c` `--dry-run --cpu-temp` with live Intel refusal (`AMD Tctl limit unavailable on Intel CPU`).
  - Fixed `hw_classify_cores()` Intel fallback to separate L3-less `LP-E` cores before computing the `P`/`E` frequency midpoint (avoiding promoting Core Ultra E-cores to P-cores) and added `core_max[k] <= 0` guards on both Intel and AMD loops.
- **Snapshots & PL portability (`src/profile.{h,c}`, `src/ui/panel_profiles.c`):**
  - Fixed `profile_meta_compact()` to skip emitting redundant `freq = group e ...` when a hybrid group's majority clock already matches `eff_mhz_for_cpu(hw, cpu, m->freq)`.
  - Added `profile_meta_t.pl_preset[8]` so `pl = Q45|B60|P80` round-trips as a portable preset across 2-limit Intel and 3-limit AMD hosts; explicit 2-vs-3 numeric arity mismatches now surface in `diff_collect()` and `panel_profiles.c` (`⚠`).
  - Fixed `seed_field_from_live(SF_EPP)` to fall back to `"balance_performance"` when `hw->epp == HW_EPP_UNKNOWN`.
- **TUI & README polish (`src/ui/{panel_workspace,panel_telem_full,ui}.c`, `README.md`):**
  - Locked `1 Power` `CPU temp limit` on Intel (`-- (unavailable on Intel)`, refusing staging on `h/l/e`) and prevented `pw_view_clamp()` from landing on hidden `PW_PL3`.
  - Replaced stale `"CCD·all"` keybars with `"grp·all"`, rendered `"PKG PWR"` across `5 Telemetry` overview (`CPU` + `iGPU`) and iGPU detail on Intel (plus `"no supported iGPU detected"`), and updated remaining `README.md` prose (`PL1/PL2[/PL3]`, `group`).
- **Tests & verification (`tests/test_{hw_parse,snapshots,sysfs_mock}.c`, `scripts/tui_smoke.py`, `docs/history/intel-problems-2026-12.md`):**
  - Added regression tests covering all 12 items; verified with `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, UBSan+LSan `make test`, `clang --analyze` (0 findings across 10 modified files), zero mutable static BSS in `hw*.o`, zero shell symbols in `build/ctron`, `make tuitest-offline` (19/19), live `make tuitest` (18/18), `make comptest` (3×64/64), `make check-version`, `make check-help`, and live `--doctor --json` / `--status --json`.
- **Next:** ready to commit the Phase A fixes when requested, then proceed to **Phase B** of [docs/history/design-intel-hybrid-cpu.md](docs/history/design-intel-hybrid-cpu.md).

Signed: **Antigravity** — Phase A audit fixes (`docs/history/intel-problems-2026-12.md` 12/12 closed).

---

## Previous session — 2026-12-08 (Phase A Code Audit → `docs/history/intel-problems-2026-12.md`)

**Antigravity / ASUS TUF A-series** — performed a line-by-line post-commit audit of Phase A (`7851284`) against [docs/history/design-intel-hybrid-cpu.md](docs/history/design-intel-hybrid-cpu.md) and `AGENTS.md` rules, and captured every finding with exact file/line locations, fixes, and regression test plans in [docs/history/intel-problems-2026-12.md](docs/history/intel-problems-2026-12.md):

- **6 high-priority bugs logged:** `cmd_status()` unguarded `NULL` `hw_temp_src_name()` `printf("%s")`; `asus-armoury` live flag (`pl_limits_live`), Rule 4 read-back verify in `ctrl_set_pl()`, hardcoded `live ryzen_smu` label, and `pl_sysfs` armoury check; redundant `freq = group e ...` emission in `profile_meta_compact()` on hybrid single-core caps; snapshot `pl = Q45|B60|P80` and 2-vs-3 PL arity mismatch between `diff` and `apply`; Intel `--dry-run --cpu-temp` & TUI `1 Power` `CPU temp limit` staging mismatch; and `cmd_doctor()` `cpu_temp_limit_iface` missing `ryzen_smu` when `pl_mode == HW_PL_ARMOURY`.
- **3 medium edge cases + cosmetic leftovers logged:** `hw_classify_cores()` Intel 3-tier fallback (`P`/`E`/`LP-E`) & `core_max <= 0` guard; `seed_field_from_live(SF_EPP)` no-op on `HW_EPP_UNKNOWN`; `pw_view_clamp()` landing on hidden `PW_PL3`; plus stale `"CCD·all"` keybar, `"APU PPT"` / `"no AMD iGPU detected"` overview labels, and remaining README prose (`PPT`/`CCD`).
- **Next:** resolve all items in [docs/history/intel-problems-2026-12.md](docs/history/intel-problems-2026-12.md) in a focused `fix(cpu): ...` commit (with regression tests), then proceed to **Phase B** of [docs/history/design-intel-hybrid-cpu.md](docs/history/design-intel-hybrid-cpu.md).

Signed: **Antigravity** — Phase A audit recorded in `docs/history/intel-problems-2026-12.md`.

---

## Previous session — 2026-12-08 (Intel CPU & Unified Hybrid Topology — Phase A + Clean `PL`/`group` Rename)

**Antigravity / ASUS TUF A-series** — implemented **Phase A** of [docs/history/design-intel-hybrid-cpu.md](docs/history/design-intel-hybrid-cpu.md) across all 32 touched files (hardware read/write layers, CLI/JSON/CSV, all TUI views, man/README/completions/tmpfiles, unit tests, all 5 hermetic `CTRON_SYSFS_ROOT` profiles, and offline hybrid TUI smoke tests):

- **Hardware read layer (`src/hw.h`, `src/hw_internal.h`, `src/hw_parse.c`, `src/hw.c`, `src/hw_sensors.c`):**
  - Added `hw_cpu_vendor_t` (`vendor_id` → `amd`/`intel`/`unknown`), `hw_temp_src_t`, and cached `coretemp` reader (`Package id 0`, `TjMax` via `temp*_crit`, `temp*_max`, and rootless per-core temps matched strictly against raw `core_sysfs_id[i]`); `hw_read_cpu_temp()` re-probes once immediately on stale hwmon after suspend/resume.
  - Added inverted `intel_pstate/no_turbo` support (`hw_eval_cpu_boost_ex()`), `HW_EPP_DEFAULT` / `HW_EPP_UNKNOWN` (`has_epp`), and `asus-armoury` 2-limit vs 3-limit detection with live `current_value` read-back (`> 5 W` stale guard).
  - Implemented the unified hybrid topology engine: per-CPU `cpu_mhz_core_min/max[]`, `hw_classify_cores()` (`cpu_core`/`cpu_atom` masks + missing-L3 LP-E + ≥ 15 % max-clock gap for AMD Zen/Zen-c while preserving X3D V-Cache as `STD`), single `(core_kind, l3_domain)` grouping (`hw_topology_group_ex()`, `hw_grp_assign_names()`, `hw_grp_resolve()` matching canonical `grp_tok[]` without colliding with 1-based UI labels `CCD1`/`CCD2`), and v3 `hw_topology_fingerprint()`. Zero mutable static BSS in `hw*.o`.
- **Control, commands, modes, settings & snapshots (`src/control.{h,c}`, `src/cmds.c`, `src/modes.{h,c}`, `src/settings.c`, `src/profile.{h,c}`):**
  - Clean breaking renames: `ctrl_pl_*`, `MS_PL`, `pl` command (strict 2-vs-3 arity), `freq group <name|n> <mhz>`, `epp default`, `last_pl{1,2,3,_off}` in `settings.ini`, `pl_n`/`pl1..pl3` and symbolic `grp_tok[PROFILE_GRP_MAX][16]` in `.ctr` snapshots.
  - Hybrid-aware per-CPU clamping in `ctrl_apply_cpu_ceilings()`, `ctrl_set_cpu_max_mhz_list()`, `profile_meta_from_hw()`, `profile_meta_compact()`, and `profile_cores_differ()` so stock uncapped hybrid CPUs export zero spurious E-core/Zen-c overrides and global `--freq <peak>` verifies cleanly without regressing AMD Quiet→Performance or boost-off checks.
  - Intel `ctrl_set_cpu_boost()` writes inverted `intel_pstate/no_turbo`; AMD Tctl `ctrl_set_cpu_temp()` refuses cleanly on Intel until Phase B `TCC Offset`.
- **CLI, JSON, CSV, TUI & docs (`src/main.c`, `src/ui/*`, `man/ctron.1`, `README.md`, `completions/*`, `contrib/ctron.tmpfiles.conf`):**
  - Updated `--help`, `--doctor [--json]`, `--status [--json]`, and `--csv` (`cpu_pkg_mw`) to the vendor-neutral Phase A schema; updated all TUI views (`editor_corefreq.c`, `panel_workspace.c` hiding `PL3` when `pl_n == 2`, `panel_profiles.c`, `panel_telem_full.c`, `panel_settings.c`) for dynamic group/sensor/limit labels and 3-group Core Ultra layouts.
  - Synced `man/ctron.1`, `README.md`, bash/zsh/fish completions, `contrib/ctron.tmpfiles.conf` (`intel_pstate/no_turbo`), and stabilized `scripts/completion_test.py` zsh `compinit` prompt synchronization.
- **Tests & verification:**
  - Added Phase A unit tests in `tests/test_hw_parse.c`, `tests/test_util_config.c`, `tests/test_snapshots.c`, all **5 hermetic `CTRON_SYSFS_ROOT` profiles** (`amd-dual-ccd`, `amd-strix-hybrid`, `amd-phoenix2-hybrid`, `intel-raptor-hybrid`, `intel-ultra-hybrid`) in `tests/test_sysfs_mock.c`, and `flow_offline_hybrid_tui` (Intel Raptor Lake 6P+8E + AMD Strix Point 4Z+8Zc) in `scripts/tui_smoke.py`.
  - **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make` (0 warnings), `CFLAGS="-O1 -g -fsanitize=undefined,leak -fno-omit-frame-pointer" LDFLAGS="-fsanitize=undefined,leak" make test` (0 UB, 0 leaks, `core tests ok` + `test_daeboard ok`), `clang --analyze` across all 15 modified `.c` files (0 findings), `nm` zero mutable static BSS in `hw*.o` and zero `popen`/`pclose`/`system` in `build/ctron`, `make tuitest-offline` (19/19 flows, 78 checks), live `make tuitest` (18/18 flows, 76 checks), `make comptest` (bash/zsh/fish 64/64 each), `make check-version`, `make check-help`, `groff -man -Tutf8 -z -ww man/ctron.1` (0 warnings), and live `--doctor [--json]` / `--status [--json]` (valid JSON) all PASS.
- **Next:** ready to commit Phase A when requested, then proceed to **Phase B** (`HW_PL_INTEL_RAPL` MSR+MMIO write, `energy_uj` watt telemetry, Intel `TCC Offset` `--cpu-temp`, `i915`/`xe` iGPU clocks, `contrib/` rules) or `v0.16.0` Phase 2C CI workflow.

Signed: **Antigravity** — Intel CPU & unified hybrid topology Phase A + clean `PL`/`group` rename.

---

