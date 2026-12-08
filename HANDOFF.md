# Ctron Handoff

*Older sessions (2026-09-19 through 2026-10-30) are archived verbatim in
[docs/history/handoff-2026-09-10.md](docs/history/handoff-2026-09-10.md).*

---

## Latest session — 2026-12-08 (Test Suite Modernization & Phase B Coverage Refresh)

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

**Antigravity / ASUS TUF A-series** — implemented **Phase B** of [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md) across all 5 packages (Intel RAPL PL1/PL2 + `thermald`, wrap-around-safe `energy_uj` watt telemetry, mainline `TCC Offset` `--cpu-temp`, PCI-verified `i915`/`xe` iGPU telemetry, `contrib/` least-privilege rules, docs, and full hermetic tests):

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
- **Next:** ready to commit these 3 follow-up fixes, then proceed to **Phase B** of [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md).

Signed: **Antigravity** — Phase A second-pass audit fixes.

---

## Previous session — 2026-12-08 (Phase A Audit Fixes — All 12 `docs/intel-problems.md` Items Resolved)

**Antigravity / ASUS TUF A-series** — resolved all 12 findings logged in [docs/intel-problems.md](docs/intel-problems.md) with regression tests across unit, mock-sysfs, CLI, and offline TUI suites:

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
- **Tests & verification (`tests/test_{hw_parse,snapshots,sysfs_mock}.c`, `scripts/tui_smoke.py`, `docs/intel-problems.md`):**
  - Added regression tests covering all 12 items; verified with `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, UBSan+LSan `make test`, `clang --analyze` (0 findings across 10 modified files), zero mutable static BSS in `hw*.o`, zero shell symbols in `build/ctron`, `make tuitest-offline` (19/19), live `make tuitest` (18/18), `make comptest` (3×64/64), `make check-version`, `make check-help`, and live `--doctor --json` / `--status --json`.
- **Next:** ready to commit the Phase A fixes when requested, then proceed to **Phase B** of [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md).

Signed: **Antigravity** — Phase A audit fixes (`docs/intel-problems.md` 12/12 closed).

---

## Previous session — 2026-12-08 (Phase A Code Audit → `docs/intel-problems.md`)

**Antigravity / ASUS TUF A-series** — performed a line-by-line post-commit audit of Phase A (`7851284`) against [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md) and `AGENTS.md` rules, and captured every finding with exact file/line locations, fixes, and regression test plans in [docs/intel-problems.md](docs/intel-problems.md):

- **6 high-priority bugs logged:** `cmd_status()` unguarded `NULL` `hw_temp_src_name()` `printf("%s")`; `asus-armoury` live flag (`pl_limits_live`), Rule 4 read-back verify in `ctrl_set_pl()`, hardcoded `live ryzen_smu` label, and `pl_sysfs` armoury check; redundant `freq = group e ...` emission in `profile_meta_compact()` on hybrid single-core caps; snapshot `pl = Q45|B60|P80` and 2-vs-3 PL arity mismatch between `diff` and `apply`; Intel `--dry-run --cpu-temp` & TUI `1 Power` `CPU temp limit` staging mismatch; and `cmd_doctor()` `cpu_temp_limit_iface` missing `ryzen_smu` when `pl_mode == HW_PL_ARMOURY`.
- **3 medium edge cases + cosmetic leftovers logged:** `hw_classify_cores()` Intel 3-tier fallback (`P`/`E`/`LP-E`) & `core_max <= 0` guard; `seed_field_from_live(SF_EPP)` no-op on `HW_EPP_UNKNOWN`; `pw_view_clamp()` landing on hidden `PW_PL3`; plus stale `"CCD·all"` keybar, `"APU PPT"` / `"no AMD iGPU detected"` overview labels, and remaining README prose (`PPT`/`CCD`).
- **Next:** resolve all items in [docs/intel-problems.md](docs/intel-problems.md) in a focused `fix(cpu): ...` commit (with regression tests), then proceed to **Phase B** of [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md).

Signed: **Antigravity** — Phase A audit recorded in `docs/intel-problems.md`.

---

## Previous session — 2026-12-08 (Intel CPU & Unified Hybrid Topology — Phase A + Clean `PL`/`group` Rename)

**Antigravity / ASUS TUF A-series** — implemented **Phase A** of [docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md) across all 32 touched files (hardware read/write layers, CLI/JSON/CSV, all TUI views, man/README/completions/tmpfiles, unit tests, all 5 hermetic `CTRON_SYSFS_ROOT` profiles, and offline hybrid TUI smoke tests):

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

## Previous session — 2026-12-07 (Complete `5 Telemetry` revamp: `RAM`, `STORAGE`, `NET`, `THERMAL 7` hub & `POWER 8` + USB-C PD phantom-watt fix)

**Antigravity / ASUS TUF A-series** — finished revamping all remaining `5 Telemetry` sections so every one of the 8 detail pages shares one unified, grouped visual hierarchy, repurposed the thin `FAN 7` slot into **`THERMAL 7`** (user-chosen whole-machine Thermal & Cooling Hub), and fixed a live phantom-watt bug in USB-C PD reporting:

- **Hardware & parser layer (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`):**
  - Added pure unit-tested `hw_parse_bracket_token()`, `hw_parse_zram_mm_stat()`, and `hw_bat_eta_min()`.
  - Extended rootless reads (0 extra forks): `/proc/meminfo` breakdown (`Cached`/`Buffers`/`Slab`/`Shmem`/`Dirty`), `/sys/block/zram0` (`disksize`/`mm_stat`/`comp_algorithm`), `0.1 °C` `spd5118` & NVMe temps + drive `model`/`size`/`scheduler`/`S1`/`S2`/`max`/`crit`, per-interface `mtu`/`speed`/`errors`/`dropped`/wifi flag, `acpitz` platform thermal zone (`TS_ACPI_TEMP`), and battery Wh energy/cycles/chemistry/model + live `bat_now_mwh` fast refresh.
  - **Bug fix:** `read_pd_ports()` now checks `online` on UCSI `type=USB` supplies so unplugged ports reporting stale `5 V / 3 A` descriptors (`online=0`) no longer emit phantom `15.0 W` input watts; tracks per-port `pd_online[]`, `pd_mw[]`, `pd_mv[]`, `pd_ma[]`.
  - Eliminated remaining `-Wformat-truncation` and `clang --analyze` dead-store warnings across `hw_parse.c`, `hw_sensors.c`, and `panel_telem_full.c`.
- **UI & CLI (`src/ui/panel_telem_full.c`, `src/main.c`):**
  - Redesigned `RAM 4` (capacity/swap bars + zram ratio + mem breakdown + `0.1 °C` DIMMs), `STORAGE 5` (I/O rates + since-boot totals + NVMe drive inventory/temps + aligned filesystem bars), `NET 6` (structured interface table with state/type/link/MTU/totals/err+drop), **`THERMAL 7`** (CPU/GPU fan RPM + whole-machine 0–100 °C thermal bars + read-only 8-point CPU/GPU fan curves highlighting the active temperature bracket), and `POWER 8` (`BAT`/`HLTH` Wh bars + ETA + electricals + total silicon draw `APU + dGPU` + honest per-port USB-C PD); retired the legacy generic `detail_table()` helper.
  - Enriched `--status` (`RAM` cache/zram, `Battery` Wh/health) and `--status --json` (`memory`, `storage.nvme[]`, `network.interfaces[]`, `fans.acpi_temp_c`, `battery.{now,full,design}_mwh/cycles/technology/model`).
- **Tests & docs (`tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`, `scripts/tui_smoke.py`, `HARDWARE.md`, `CHANGELOG.md`):**
  - Added unit tests for `TS_ACPI_TEMP`, `hw_parse_bracket_token()`, `hw_parse_zram_mm_stat()`, `hw_bat_eta_min()`, mock NVMe/zram/acpitz/net/battery-Wh, and offline `ucsi1` (`online=0`) phantom-watt rejection; updated `scripts/tui_smoke.py` for `THERMAL 7` and full 8-page detail checks (`CPU`/`RAM`/`iGPU`/`NET`/`POWER`/`GPU`/`THERMAL`/`STORAGE`).
- **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green; `clang --analyze` 0 findings; `nm -u build/ctron` clean; `make check-version`, `make check-help`, `make comptest` (3 × 63/63), live `telemetry` smoke, `make tuitest-offline` (18/18), live `--status` / `--status --json`, and visual `48×140` inspection of all 5 revamped views all PASS.
- **Next:** compare monolithic APU capture reports (`docs/monolithic-telemetry-test.md`) when returned, or continue `v0.16.0` Phase 2C / `v0.17.0` Phase A.

Signed: **Antigravity** — Complete `5 Telemetry` revamp (`RAM`, `STORAGE`, `NET`, `THERMAL 7`, `POWER 8`) + unplugged USB-C PD fix.

---

## Previous session — 2026-12-07 (`TELEMETRY · GPU` dGPU overhaul: TGP/VRAM bars, NVENC/NVDEC, mem/video clocks, PCIe & sleep state)

**Antigravity / ASUS TUF A-series** — revamped `5 Telemetry` → `GPU` (dGPU overview card, expanded detail page, `--status`, and `--status --json`) to match `TELEMETRY · CPU` and `TELEMETRY · iGPU` with zero extra `nvidia-smi` forks and preserved `D3cold` sleep gating:

- **Hardware & parser layer (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`):**
  - Expanded the existing single `hw_init()` `nvidia-smi` call (`hw_parse_gpu_info_csv()`, with 1-field fallback) for `clocks.max.memory`, `power.{default,max}_limit`, `pcie.link.{gen,width}.max`, `driver_version`, `vbios_version`, and `name`.
  - Replaced the binary `gpu_ext_bad` flag with a 3-tier `gpu_query_tier` fallback ladder (`0` full 26-field → `1` compat 23-field without `encoder`/`decoder`/`tlimit` → `2` basic 6-field) parsed by pure `hw_parse_gpu_sample_csv()`, adding fractional `0.1 °C` temp (`gpu_temp_mc`), thermal headroom (`temperature.gpu.tlimit`), enforced TGP limit (`enforced.power.limit`), `clocks.current.{memory,video}`, `utilization.{memory,encoder,decoder}`, `pcie.link.{gen,width}.current`, and live PCI `gpu_rt_state`.
  - Added `TS_GPU_MEM_MHZ`, `TS_GPU_MEM_UTIL`, `TS_GPU_ENC`, `TS_GPU_DEC`, and `TS_GPU_VRAM` sample rings (`TS_GPU_TEMP` now receives `gpu_temp_mc / 1000.0`).
- **UI & CLI (`src/ui/panel_telem_full.c`, `src/main.c`):**
  - Updated `GPU 2` overview card with `VRAM X/Y MB · P-state · TGP cap · PCIe Gen×width` (or honest `suspended (sleep preserved)` / `polling off in Preferences (,)` / `no NVIDIA dGPU detected`).
  - Redesigned `detail_gpu` into `── thermals & power ──` (`TEMP`, `POWER`, aligned live `TGP` capacity bar + base/NV boost/target suffix), `── activity & clocks ──` (`GPU UTIL`, `MEM UTIL`, `NVENC`, `NVDEC`, `GFX CLOCK`, `MEM CLOCK`), `── memory ──` (`VRAM` stats + live capacity bar), `── hardware & status ──` (model/driver/VBIOS, `pstate`/PCIe/headroom/throttle or sleep/off/absent status, clock ceilings & lock), and `── notes ──`.
  - Enriched `--status` (`GPU`, `GPU temp` with headroom, `GPU live` with TGP cap + mem/enc/dec util, `GPU mem/bus`) and `--status --json` (`gpu.*` additive fields).
- **Tests & docs (`tests/test_hw_parse.c`, `scripts/tui_smoke.py`, `HARDWARE.md`, `CHANGELOG.md`):**
  - Added unit tests for `TS_GPU_*` keys, `hw_parse_gpu_info_csv()`, 3-tier `hw_parse_gpu_sample_csv()` (fractional temp, `tlimit == 0`, `[N/A]`, out-of-range UB guards), and updated `check_hw_cache_isolation()`; added `TELEMETRY · GPU` jump + section + offline no-dGPU checks in `scripts/tui_smoke.py`.
- **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, and UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green; `clang --analyze` 0 findings on all 5 modified units; `nm -u build/ctron` clean; `make check-version`, `make check-help`, `make comptest` (3 × 63/63), live `telemetry` smoke, `make tuitest-offline` (18/18), live `--status` / `--status --json` (valid JSON), and visual `48×140` `TELEMETRY · GPU` frame check all PASS.
- **Next:** compare monolithic APU test capture reports (`docs/monolithic-telemetry-test.md`) when returned, or continue `v0.16.0` Phase 2C / `v0.17.0` Phase A.

Signed: **Antigravity** — `TELEMETRY · GPU` (dGPU) overhaul (TGP/VRAM bars, NVENC/NVDEC, mem/video clocks, PCIe & sleep state).

---

## Previous session — 2026-12-07 (`TELEMETRY · iGPU` overhaul: VRAM/GTT bars, VCN video engine, DPM clocks & iGPU-less handling)

**Antigravity / ASUS TUF A-series** — upgraded `5 Telemetry` → `iGPU` (overview card, expanded detail page, `--status`, and `--status --json`) with all live-verified rootless `amdgpu` DRM sensors:

- **Hardware & parser layer (`src/util.{h,c}`, `src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`):**
  - Added `ut_read_u64()` (safe 64-bit sysfs reader for `> 4 GiB` byte counters like `mem_info_gtt_total` and large UMA carve-outs).
  - Fixed `hw_parse_pp_dpm()` so `active_mhz` is populated even when `active == NULL` (supporting multi-`*` `pp_dpm_mclk` and idle-`-1` `pp_dpm_vclk`/`dclk`).
  - Read `vcn_busy_percent`, `mem_info_vram_{used,total}`, `mem_info_gtt_{used,total}`, `pp_dpm_{mclk,socclk,vclk,dclk}`, `power_dpm_force_performance_level`, `power_state`, and `vbios_version` from `/sys/class/drm/card*/device/` on every fast poll; added `TS_IGPU_VCN`, `TS_IGPU_VRAM`, `TS_IGPU_GTT` series.
- **UI & CLI (`src/ui/panel_telem_full.c`, `src/main.c`):**
  - Upgraded `iGPU 3` overview card with `VRAM`/`GTT`/`vddgfx` summary (or honest `no AMD iGPU detected` on iGPU-less CPUs like Ryzen 7 7435HS).
  - Redesigned `detail_igpu` to match `detail_cpu`: `── thermals & power ──` (`TEMP`, `APU PPT`, optional `SOC+IGPU` `VDDCR_SOC`), `── activity & clocks ──` (`GFX UTIL`, `VCN UTIL`, `GFX CLOCK`), `── memory ──` (`VRAM`/`GTT` min/avg/max + live zone-colored capacity bars), `── hardware & clocks ──` (`VBIOS`, `state`, `DPM`, `vddgfx`/`vddnb`, `sclk`/`mclk`/`socclk`/`vclk`/`dclk`), and `── notes ──`.
  - Enriched `--status` (`iGPU live`, `iGPU clocks`) and `--status --json` (`igpu.*` additive fields, `null` when absent).
- **Tests & docs (`tests/test_util_config.c`, `tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`, `scripts/tui_smoke.py`, `HARDWARE.md`, `CHANGELOG.md`):**
  - Added `check_read_u64()`, `hw_parse_pp_dpm()` NULL-active/multi-`*`/idle tests, `TS_IGPU_*` key checks, full mock-sysfs `amdgpu` DRM fixtures + assertions, and `TELEMETRY · iGPU` jump + section checks in `scripts/tui_smoke.py`.
- **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, and UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green; `clang --analyze` 0 findings on all 6 modified units; `make check-version`, `make check-help`, `make comptest` (3 × 63/63), `make tuitest-offline` (18/18), live `make tuitest` (`telemetry`), live `--status` / `--status --json` (valid JSON), and visual `48×140` `TELEMETRY · iGPU` frame check all PASS.
- **Next:** compare monolithic APU test capture reports (`docs/monolithic-telemetry-test.md`) when returned to add verified monolithic `pm_table` offsets (incl. `VDDCR_GFX` if present), or continue `v0.16.0` Phase 2C / `v0.17.0` Phase A.

Signed: **Antigravity** — `TELEMETRY · iGPU` overhaul (VRAM/GTT, VCN, DPM clocks, iGPU-less handling).

---

## Previous session — 2026-12-07 (Telemetry CPU `power`/`performance` split, direct `CPU POWER`, total `IOD / SOC` & monolithic test guide)

**Antigravity / ASUS TUF A-series** — reorganized `5 Telemetry` → `CPU` (`detail_cpu`) readability, added direct `CPU POWER` (`VDDCR_VDD`) and full chiplet I/O Die power (`IOD / SOC` + `VDDCR_MISC` breakdown), polished monolithic single-die display, and authored a standalone tester guide for monolithic AMD APUs:

- **CPU Telemetry reorganization + I/O Die (`IOD / SOC` & `VDDCR_MISC`) (`src/hw.{h,c}`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`, `tests/`, `scripts/tui_smoke.py`):**
  - Verified live on `0x00540208` that `SOCKET_POWER (0x068) == VDDCR_VDD (0x050) + VDDCR_SOC (0x054) + VDDCR_MISC (0x058, verified == 0x0f0 == 0x0e8 * 0x0ec) + 0x05c (VDDIO) + 0x060 (1.0 W) + 0x064 (0.2 W)` to `0.0000 W` (`VDDCR_MISC` alone pulls `5.2–5.5 W`, exceeding `VDDCR_SOC` under low SoC states).
  - Parsed `misc_mw` (`0x058`) and `iod_mw` (`0x054..0x064`) in `hw_parse_ryzen_smu_pm()`, added pure, unit-tested `hw_core_pwr_sum_mw()` (`hw->cpu_core_sum_mw`, matching `CCD1 W + CCD2 W`), and added `TS_CPU_PWR_MW` + `TS_CPU_IOD_MW`.
  - Split `── performance & power ──` into two dedicated, top-down sections:
    - `── power ──`: `APU PPT` (`SOCKET_POWER` / `amdgpu` fallback) → `CPU POWER` (`VDDCR_VDD` direct CPU rail) → `CPU CORES` (`Σ CORE_POWER`) → `IOD / SOC` (total I/O Die so `CPU POWER + IOD / SOC == APU PPT`) → `VCORE` (`VDDCR_VDD` V).
    - `── performance ──`: `CLOCK`, `AVG UTIL`, `BUSIEST`, `LOAD 1M`, `PSI CPU`.
  - Surfaced `SoC …W @ …V · Misc …W` breakdown in `── hardware ──` and `IOD … W (SoC … · Misc …)` in `--status` `CPU SMU`, hid `1 CCD` in `── hardware ──` on monolithic single-L3 CPUs without `Tccd*`, and reordered the overview `CPU` card cleanly.
  - Updated `tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`, and `scripts/tui_smoke.py`.
- **Monolithic APU comparison runbook ([docs/monolithic-telemetry-test.md](docs/monolithic-telemetry-test.md)):**
  - Authored a self-contained, 100% read-only Turkish field-test guide for external testers with monolithic AMD Ryzen laptops: automated CPU idle/all-core/pinned-core capture (`ctron-monolit-cpu.txt`), active iGPU/VCN/VRAM/GTT/DPM/`pm_table` capture (`ctron-monolit-igpu.txt`), and TUI checklist — all embedded bash/python blocks live-tested cleanly (`bash -euo pipefail`, zero errors).
- **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, and UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green; `clang --analyze` 0 findings on all 5 modified units; `make check-version`, `make check-help`, `make comptest` (3 × 63/63), `make tuitest-offline` (18/18), and live `make tuitest` (`telemetry` + visual `48×140` frame check) PASS.
- **Next:** compare returned monolithic capture reports (`ctron-monolit-cpu.txt` / `ctron-monolit-igpu.txt`) against the chiplet reference, add verified monolithic `pm_table` offsets (incl. `VDDCR_GFX` if present), and implement the unified `TELEMETRY · iGPU` upgrade.

Signed: **Antigravity** — Telemetry CPU `power`/`performance` split, `IOD / SOC` + `VDDCR_MISC`, monolithic polish, and monolithic APU test guide.

---

## Previous session — 2026-12-07 (Fix `APU PPT` 65.535 W `uint16_t` wraparound on Raphael / Dragon Range)

**Antigravity / ASUS TUF A-series** — user reported a contradiction in `5 Telemetry`: `APU PPT` (whole-APU CPU + iGPU package power) maxed out at `~65 W` while `CPU CORES` (`VDDCR_VDD`) reached `100 W`.

- **Root cause (verified live on ASUS TUF A-series, kernel `7.3.7-2-cachyos`, `amdgpu` PCI `1002:164E`, `ryzen_smu` `pm_table` `0x00540208`):**
  - `amdgpu` hwmon `power1_input` (`gpu_metrics` v2.1 `u16@40` `CurrentSocketPower`) is a **16-bit unsigned milliwatt integer (`0..65535 mW`)** — accurate below `65.535 W`, but wrapping modulo `65.536 W` whenever total APU package power exceeds `65.535 W` (measured live at `75 W` sustained `SOCKET_POWER`: `power1_input` wrapped to `0.28–65.44 W` and could never exceed `65.535 W`, while `ryzen_smu` `pm_table` float32 `SOCKET_POWER` @ `0x068` held `74.7–75.6 W`, `VDDCR_VDD` @ `0x050` held `52.7–54.0 W` matching `0x0bc * 0x0c4` & `0x0c8`, and the rail sum `0x050..0x064` equaled `0x068` to `0.0000 W`).
  - `telem_poll()` (`TS_IGPU_MW` / `APU PPT`) and `ctron --csv` (`apu_ppt_mw`) always fed `hw->igpu_mw` (`amdgpu power1_input`), ignoring `hw->cpu_pkg_mw` (`ryzen_smu` `SOCKET_POWER`) even though `hw_read_ryzen_smu_core_temps()` already read it every fast poll.
- **Fix (`src/hw.h`, `src/hw_parse.c`, `src/hw_sensors.c`, `src/ui/panel_telem_full.c`, `src/main.c`, `tests/test_hw_parse.c`, `tests/test_sysfs_mock.c`, `HARDWARE.md`, `CHANGELOG.md`):**
  - Added pure, unit-tested `hw_apu_ppt_mw(const hw_state_t *hw)`: returns `hw->cpu_pkg_mw` (`ryzen_smu` `SOCKET_POWER`, 32-bit float W) when `>= 0`, falling back honestly to `hw->igpu_mw` (`amdgpu power1_input`) when `ryzen_smu` is absent/unsupported.
  - Switched `telem_poll()` (`TS_IGPU_MW`, driving `APU PPT` across the CPU/iGPU overview cards and detail pages) and `--csv` (`apu_ppt_mw`) onto `hw_apu_ppt_mw(hw)`, keeping `hw->igpu_mw` and `--status --json` `igpu.power_w` as the honest raw `amdgpu` reading alongside `cpu_smu.pkg_w`.
  - Updated `detail_cpu` and `detail_igpu` sensor-source notes to honestly reflect `SMU pkg` / `ryzen_smu SOCKET_POWER` when SMU is active, and documented the `65.535 W` `uint16_t` `power1_input` wraparound in `HARDWARE.md` (EN + TR).
  - Added unit tests in `tests/test_hw_parse.c` (`hw_apu_ppt_mw` NULL/unknown, amdgpu fallback, `>65.535 W` wrapped-amdgpu preference, honest `0 mW`) and `tests/test_sysfs_mock.c`.
- **Verification:**
  - Live `--csv` under load at `120/120/120 W` PPT reported `apu_ppt_mw = 113.8–120.0 W` cleanly (no wraparound); `--status` and `--doctor` honest.
  - `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, and UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green; `clang --analyze` 0 findings on all 4 modified units; `nm -u build/ctron` zero `popen`/`pclose`/`system`; `make check-version` (`0.15.2`), `make check-help`, `make comptest` (3 × 63/63), `make tuitest-offline` (18/18 flows), and live `make tuitest` (18/18 flows) all PASS.
- **Next:** continue `v0.16.0` Phase 2C (`.github/workflows/ci.yml`) or begin `v0.17.0` Phase A implementation when ready. (Note: user may run `make install` to update `~/.local/bin/ctron` with this fix.)

Signed: **Antigravity** — `APU PPT` `ryzen_smu` `SOCKET_POWER` preference fix (`amdgpu` 65.535 W `uint16_t` wraparound).

---

## Previous session — 2026-12-06 (Intel CPU & unified hybrid topology design spec — docs only)

**Antigravity / ASUS TUF A-series** — discussed and authored the architecture and phased implementation specification for Intel CPU support and unified hybrid CPU topology (covering both Intel P/E/LP-E and AMD Zen 4/4c + Zen 5/5c):

- **Design document ([docs/design-intel-hybrid-cpu.md](docs/design-intel-hybrid-cpu.md)):**
  - **Unified hybrid topology (`(core_kind, l3_domain)`):** per-CPU `cpu_mhz_core_max[]` (eliminates false `VERIFY FAILED`, false `capped` flags, `cf_clamp()` overshoots, and `.ctr` export bloat on heterogeneous Intel P/E/LP-E, AMD Zen/Zen-c, and AMD X3D CPUs); `hw_core_kind_t` (`STD`/`P`/`E`/`LPE`/`ZEN`/`ZENC`) via Intel `cpu_core`/`cpu_atom` + L3 LP-E separation and AMD `amd_pstate_max_freq` ≥ 15% tier separation (one-shot at `hw_init()`, immune to X3D ~4–9% and `Quiet` boost-off, noting ~Linux 6.13+ core-type boost requirement); `# topo:` v3 fingerprints (`6P+8E/adj`, `6P+8E+2L/adj`, `4Z+8Zc`, `2Z+4Zc`, `8P+16E`), vendor-neutral `--freq group <name|n> <mhz>`, and string `grp_tok[][]` foreign-rule preservation in `.ctr` metadata/UI.
  - **Unified power-limit model (`PL1/PL2/PL3` via `--pl` / `pl`):** Intel 2-limit (`PL1/PL2`) vs AMD 3-limit (`PL1/PL2/PL3` = `SPL/SPPT/FPPT`) with strict arity validation, explicit `pl_n == 2` guard updates across `panel_workspace`/`modes`/`settings`/`profile`, `asus-armoury` attribute-driven 2- or 3-limit + live `current_value` read-back, mainline `HW_PL_INTEL_RAPL` (`intel-rapl:0` MSR + `intel-rapl-mmio:0` MMIO `constraint_*_name` mapping, MSR lock-bit handling, dual-write + Rule 4 read-back, `thermald` warning), and 64-bit `ut_read_u64()` + wrap-around-safe `energy_uj` watt telemetry respecting CVE-2020-8694 `0400` permissions (zero `sudo` in polls).
  - **Sensors, boost, thermal cap & iGPU:** `coretemp` (`Package id 0` + `temp*_label` glob cached `Core <id>` → raw `core_sysfs_id[i]` rootless per-core temps + `TjMax` via `temp*_crit` and `temp*_max` read-back), `intel_pstate/no_turbo` (inverted polarity) + `HW_EPP_DEFAULT`/`HW_EPP_UNKNOWN` (rejecting numeric EPP reads honestly), mainline `TCC Offset` `--cpu-temp` (registration scope documented, no raw `/dev/cpu/*/msr`), and PCI `0x8086`-verified `i915`/`xe` iGPU clock reads.
  - **Clean breaking renames, privilege/test plan & §12 field checklist:** full rename table (`--pl`, `--freq group`, `settings.ini` `last_pl*`, `modes.c` defaults, vendor-neutral `--doctor`/`--status --json` & `--csv`, dynamic TUI labels), `contrib/` `tmpfiles.d`/`udev`/`sudoers` additions, 5 hermetic `CTRON_SYSFS_ROOT` mock profiles, an enhanced 1-second read-only sysfs capture command for occasional physical Intel/hybrid-AMD access, and an 8-point `§12` field-verification checklist separating verified Linux contracts from untested Intel hardware assumptions.
- **Roadmap ([NEXT.md](NEXT.md)):** added `v0.17.0` (Phase A + Phase B) linking to `docs/design-intel-hybrid-cpu.md`, plus field item #12 for opportunistic real-Intel sysfs capture. No C source files or live user-facing feature docs (`README.md`/`HARDWARE.md`/`man/ctron.1`) were changed yet.
- **Next:** continue `v0.16.0` Phase 2C (`.github/workflows/ci.yml`) or begin `v0.17.0` Phase A implementation when ready.

Signed: **Antigravity** — Intel CPU & unified hybrid topology (`PL1/PL2/PL3`) design specification.

---

## Previous session — 2026-12-06 (GitHub repository metadata & comprehensive `README.md` revamp)

**Antigravity / ASUS TUF A-series** — polished the public GitHub presentation of `ctron`:

- **GitHub repository metadata (`Kerempkl/ctron` via `gh repo edit`):** set the repository About description and discovery topics (`linux`, `asus`, `asus-tuf`, `tui`, `cli`, `c`, `notcurses`, `fan-control`, `ryzen`, `nvidia`).
- **Comprehensive `README.md` revamp & `docs/tui-display.png`:** rewrote `README.md` to cover the entire application cleanly and aesthetically — centered hero header with `flat-square` shields and jump navigation, core engineering principles, full feature matrix, 5-view TUI tour with captioned screenshots across all 5 views (`docs/tui-{fan,power,display,snap,telem}.png`), complete categorized keymap, distro build/install/packaging/systemd-oneshot guides, everyday CLI recipes + Turkish quick start, side-by-side `modes.ini` and `.ctr` snapshot examples, byte-identical `ctron --help` block, exit codes & environment variables, privilege-chain & `ryzen_smu`/cpufreq notes, color-coded compatibility matrix (laptop/OS/CPU/GPU/desktop, generalized to `ASUS TUF A-series`), preserved display-backend & M4-key anchors, architecture tree, test commands, and synced parked roadmap.
- **Hardware-model generalization across repository & screenshots:** generalized specific laptop/CPU/GPU model codes and tester handles to `ASUS TUF A-series` / architecture family names across source comments (`src/{control,fan,hw_parse}.c`, `src/hw.h`, `src/ui/panel_telem_full.c`), test & offline-smoke fixtures (`tests/test_{hw_parse,snapshots,sysfs_mock}.c`, `scripts/tui_smoke.py`), `.github/ISSUE_TEMPLATE/hardware_report.yml`, `contrib/{99-ctron.rules,ctron.tmpfiles.conf}`, all root & archived markdown docs, and pixel-matched top-left headers on all five `docs/tui-{fan,power,display,snap,telem}.png` screenshots (zero runtime behavior change).
- **Verification:** `make` (0 warnings), `make test`, `make tuitest-offline`, `make comptest` (3 × 63/63), `make check-version` (`0.15.2`), `make check-help`, zero residual model-code hits across tracked files, and all internal GitHub heading anchors and relative file/image links verified cleanly.
- **Next:** `v0.16.0` Phase 2C — `.github/workflows/ci.yml` (and commit/push the updated `README.md` when ready).

Signed: **Antigravity** — GitHub metadata & comprehensive `README.md` revamp.

---

## Previous session — 2026-12-04 (`v0.16.0` Phase 2B: `CTRON_SYSFS_ROOT` offline test shield, `tui_smoke.py --offline` & `tests/` split)

**Antigravity / ASUS TUF A-series** — executed Phase 2B of the `v0.16.0`
roadmap (hermetic offline testing prerequisite for Phase 2C CI/CD):

- **`CTRON_SYSFS_ROOT` mock-root isolation (`src/util.{h,c}`, `src/settings.c`,
  `src/hw.c`, `src/hw_sensors.c`, `src/hw_asusd.c`, `src/control.c`,
  `src/daeboard.c`, `src/display/display.c`, `src/main.c`, `SECURITY.md`,
  `man/ctron.1`):**
  - Added `ut_sys_root()` / `ut_sys_path()` / `ut_sys_unroot()` redirecting
    `/sys/`, `/proc/` and `/etc/asusd/` reads/writes/globs/opens beneath
    `$CTRON_SYSFS_ROOT` (normalising `"/"` roots without double slashes and
    keeping cached `hw->paths.*` entries canonical `"/sys/..."` even under
    >270-byte mock roots, with fail-closed truncation checks) while leaving
    `/proc/<pid>/comm` in `ut_singleton_stale()` on real `/proc` and gating
    `editor_daeboard.c:open_keyboard()` out of real `/sys/class/input` &
    `/dev/input/*`.
  - Security invariant: whenever `CTRON_SYSFS_ROOT` is set,
    `ut_sudo_fallback_allowed()` returns `0` unconditionally and host
    daemons/tools (`asusctl`, `busctl`, `nvidia-smi`, `ryzenadj`, display
    backends, `daeboard`, `sudo -n true`) are skipped — zero risk of
    env-var-redirected `sudo -n tee` or touching real host hardware.
- **Topic-based unit test split + end-to-end mock-sysfs suite (`tests/`, `Makefile`):**
  - Split 3,989-line `tests/test_core.c` into `tests/test_harness.h`,
    `tests/test_core.c` (runner), `tests/test_fan.c`,
    `tests/test_util_config.c`, `tests/test_hw_parse.c`,
    `tests/test_snapshots.c`, and `tests/test_sysfs_mock.c`.
  - Added `check_mock_sysfs_read_and_renumber()` and
    `check_mock_sysfs_control_and_cmds()` in `tests/test_sysfs_mock.c`:
    proves `hw_init()` + 2-tick `hw_refresh_fast()` + `hw_refresh_live()`,
    live `hwmon0 → hwmon9` renumbering recovery, `ctrl_*()` write + read-back
    across profile / EPP governor unlock / boost / batched CPU ceilings /
    battery / panel-OD / kbd / armoury PPT / fan curves, `cmd_run()` +
    `mode_apply()` + `.ctr` snapshot export/mutate/diff/import round-trip,
    and read-only mock sysfs privilege-denial without `sudo`.
- **Offline TUI smoke test (`scripts/tui_smoke.py --offline`, `Makefile`
  `tuitest-offline`):**
  - Added `MockSysfsRoot` (2-CCD 8c/16t ASUS TUF A-series-like mock `/sys`+`/proc`+
    `/etc/asusd` with valid `0x00540208` `ryzen_smu` PM table) and `sys_path()`
    so all 18 flows (76 checks) run hermetically without real ASUS hardware.
  - Also made `flow_power_revert_and_boot_snap()` live-state-independent
    (exact-typing `53 W` on `PW_SPL` instead of stepping `PW_PRESET`, which
    failed when the live laptop was running in `B60` `60/75/75 W`).
- **Documentation sync (`AGENTS.md`, `CONTRIBUTING.md`, `SECURITY.md`,
  `man/ctron.1`, `README.md`, `REVIEW.md`, `NEXT.md`):**
  - Updated test/verify maps (`make tuitest-offline`, 6 split `tests/`
    suites, working `clang --analyze` invocation, `hw.c`/`hw_sensors.c`/
    `hw_parse.c` sensor pointers), fixed stale `man/ctron.1` `--ppt on`
    behavior (exit 1 when nothing to restore, matching `v0.15.1`), updated
    `SECURITY.md` (`ryzen_smu`, `ut_find_in_path()`, `ut_sys_unroot()`,
    evdev gate, `tests/test_snapshots.c`), and marked Phase 2A/2B progress
    in `REVIEW.md` and `NEXT.md`.
- **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make` (0
  warnings, `make test` green); UBSan + LSan (`CFLAGS`/`LDFLAGS` via env)
  `make test` green; `clang --analyze` 0 findings on all modified `src/*.c`
  units; `groff -man -Tutf8 -z -ww man/ctron.1` 0 warnings; `nm -u build/ctron`
  zero `popen`/`pclose`/`system`; `make comptest` 3 × 63/63; `make check-help`;
  `make check-version` (`0.15.2`); **`make tuitest-offline` 18/18 flows (76
  checks) PASS** and live **`make tuitest` 18/18 flows (76 checks) PASS**.
- **Next:** `v0.16.0` Phase 2C — `.github/workflows/ci.yml` (`gcc`+`clang`,
  `HARDEN=1 LTO=1`, UBSan+LSan, `clang --analyze`, `shellcheck`,
  `make check-version`, `make check-help`, `make comptest`,
  `make tuitest-offline`), then Phase 2D (remaining UI/control/profile
  module splits + formatting hygiene).

Signed: **Antigravity** — `CTRON_SYSFS_ROOT` offline test shield, `tui_smoke.py --offline` & `tests/` split (`v0.16.0` Phase 2B).

---

## Previous session — 2026-12-04 (`v0.16.0` Phase 2A: `src/hw.c` modular split + zero hidden `static` caches)

**Antigravity / ASUS TUF A-series** — executed Phase 2A of the `v0.16.0`
roadmap (prerequisite for Phase 2B `CTRON_SYSFS_ROOT` offline mock-sysfs
tests so repeated in-process `hw_init()` / poll cycles never share hidden
process-wide state):

- **Per-instance caches (`src/hw.h`, `src/hw.c`, `src/hw_sensors.c`, `tests/test_core.c`):**
  - Added `amdgpu_dev`, `gpu_rt`, and `gpu_rt_looked` to `hw_paths_t`, added
    `hw_cache_t cache` inside `hw_state_t` (holding the 2 s `nvidia-smi`
    cache, `k10temp` `Tccd1`/`Tccd2` channel map, `ryzen_smu` PM table
    version + 5 s retry timer, `/proc/stat` per-CPU jiffy baseline, and
    `cpu_limits_sweep` full-sweep timestamp), and added `hw_cache_reset()`.
  - Replaced `hw_topology_build()`'s 24 KB `static` `sib_buf`/`l3_buf` with
    init-only `calloc`/`free` (plus `id < HW_CPU_MAX` guard) so all `hw*.o`
    object files have **zero BSS / mutable static variables** (verified via
    `nm`).
  - Added `check_hw_cache_isolation()` in `tests/test_core.c` verifying
    instance isolation and sentinel reset.
- **Four-way modular split (`src/hw_internal.h`, `src/hw.c`, `src/hw_parse.c`,
  `src/hw_sensors.c`, `src/hw_asusd.c`, `Makefile`, `AGENTS.md`, `README.md`):**
  - `src/hw.c` (696 L): device path discovery/cache, `hw_cache_reset`, fan
    hwmon, cpufreq limits sweep & boost, topology sysfs, `hw_init()`,
    `hw_refresh_live()`.
  - `src/hw_parse.c` (1,058 L): 100% pure unit-tested parsers, classifiers,
    formatters, and topology/boost math (zero I/O).
  - `src/hw_sensors.c` (908 L): `hw_refresh_fast()`, GPU runtime PM &
    `nvidia-smi` cache, PD/net/procfs/hwmon extras, `ryzen_smu` live readers.
  - `src/hw_asusd.c` (416 L): asusd D-Bus + RON readers/parsers for TUF AURA
    and AC/battery profile takeover.
- **Static-analyzer bug caught & fixed (`src/hw_parse.c`):** splitting
  exposed 4 `core.NullDereference` findings in `hw_parse_gpu_csv()` where
  the top of the function guarded optional output pointers for `NULL` but
  the parsed write-backs did not — all 6 write-backs now check for `NULL`.
- **Verification:** `make`, `HARDEN=1 LTO=1 make`, `CC=clang make` (0
  warnings, `make test` green); UBSan + LSan (`CFLAGS`/`LDFLAGS` via env)
  `make test` + `--doctor --json` / `--status --json` clean; `clang --analyze`
  0 findings on all 4 `hw*.c` units; `nm hw*.o` zero BSS static state;
  `nm -u build/ctron` zero `popen`/`pclose`/`system`; `make comptest`
  3 × 63/63; `make check-help`; `make check-version` (`0.15.2`); valid JSON
  outputs; `make tuitest` all 18 flows / 76 checks PASS.
- **Next:** `v0.16.0` Phase 2B — `CTRON_SYSFS_ROOT` mock `/sys` + `/proc`
  tests (for `hw_init`, `hw_refresh_fast`, `cmds.c`, `control.c`),
  `scripts/tui_smoke.py --offline`, and splitting `tests/test_core.c`.

Signed: **Antigravity** — `hw.c` modular split + zero hidden static caches (`v0.16.0` Phase 2A).

---

## Previous session — 2026-12-04 (`v0.15.2` release: live-resize stale-frame fix + `poll_ms = 2000` regression carry)

**Antigravity / ASUS TUF A-series** — reviewed the open-work roadmap and
executed Phase 1 (`v0.15.2`): closed the live-resize stale-frame finding and
cut **`v0.15.2`** carrying `5263f4c` (`poll_ms = 2000` wait-deadline fix),
`0c3b1fc` (terminal smoke coverage + live-state-independent `flow_snapshots`),
and today's resize fix.

- **Live-resize stale-frame fix (`4be4ad7`, `src/ui/ui.c`, `scripts/tui_smoke.py`):**
  - Probed notcurses 3.0.17 directly on a pty: `notcurses_get()` delivers
    `NCKEY_RESIZE` before `stdn` is resized, while `ncpile_render(stdn)`
    syncs `stdn` to the new terminal geometry **without rasterizing a single
    byte** and the subsequent `notcurses_render(nc)` still emits a full
    non-differential repaint at the new size (`Session.repaint()` stays
    intact).
  - Measured before fix at `poll_ms = 2000`: shrinking `160×50 → 80×28` and
    growing back both waited **2153 ms** (full poll tick) while painting a
    clipped stale frame first.
  - Unified `NCKEY_RESIZE` through the input drain loop (coalescing resize
    bursts and also handling `NCKEY_EOF` mid-drain), called
    `ncpile_render(stdn)` after `maybe_refresh()` when `resized && running`,
    and added a post-`notcurses_render()` dimension check (`posty != dimy ||
    postx != dimx`) to retry immediately if a resize raced mid-frame.
  - Tightened `flow_live_resize` in `scripts/tui_smoke.py` to run at
    `poll_ms = 2000` with a `1.0 s` deadline and negative checks ensuring
    neither `VIEWS` (on shrink) nor `3 System` (on grow) is painted in the
    post-resize stream. Verified failure on the unfixed binary, then pass in
    **50–100 ms** with zero stale frames.
- **Verification (pre-release & post-bump):**
  - `make` / `HARDEN=1 LTO=1 make` / `CC=clang make`: 0 warnings, `make test`
    green (`core tests ok`, `test_daeboard ok`).
  - UBSan + LSan (`CFLAGS`/`LDFLAGS` via env): `make test` green +
    `flow_live_resize`, `flow_terminal_hangup`, `flow_poll_ceiling` clean
    (zero UB, zero leaks; `poll_ms = 2000` idled at 1 CPU tick / 2.5 s).
  - `clang --analyze` on `src/ui/ui.c`: 0 findings; `nm -u build/ctron`: zero
    `popen`/`pclose`/`system`; `make comptest` 3 × 63/63; `make check-help`;
    `make check-version` green on `0.15.2`; `make tuitest` all 18 flows / 76
    checks PASS; live `--doctor` / `--status` verified honest.
- **Release (`v0.15.2`):** bumped `VERSION`, `README.md` badge, `flake.nix`,
  `contrib/PKGBUILD`, promoted `CHANGELOG.md [0.15.2] — 2026-12-04`, closed
  the open finding in `NEXT.md` & `AUDIT.md` `F3`, created annotated local
  tag `v0.15.2` (push is the user's).
- **Next:** `v0.16.0` Phase 2A (`src/hw.c` hidden `static` cache cleanup into
  `hw_state_t` + module split) → Phase 2B (`CTRON_SYSFS_ROOT` mock tests +
  `tui_smoke.py --offline` + `test_core.c` split) → Phase 2C (`.github/workflows/ci.yml`)
  → Phase 2D (remaining UI/control/profile splits + formatting hygiene).

Signed: **Antigravity** — live-resize stale-frame fix + `v0.15.2` release.

---

## Previous session — 2026-12-04 (Smoke coverage for the terminal fixes; a `v0.15.1` regression found and fixed)

**ZCode / GLM 5.4 / ASUS TUF A-series** — the user asked for further
work one job at a time. The job was to make the `v0.15.1` resize and
terminal-hangup fixes permanent in `make tuitest`; running the whole
suite then turned up two things that were on no list.

- **Smoke flows (`0c3b1fc`, `scripts/tui_smoke.py`):** `flow_live_resize`
  (160×50 → 80 columns → back; the left rail collapses into inline top
  tabs and returns), `flow_terminal_hangup` (the terminal closes →
  clean exit within 5 s; `v0.15.0` spun forever) and `flow_poll_ceiling`
  (`poll_ms = 2000`: neither leaves nor spins). Each flow was checked
  against a planted regression: removing the SIGWINCH handler fails the
  first, disabling the `NCKEY_EOF` branch the second, restoring the old
  deadline code (with or without the streak guard) the third. Flow
  substrings after the binary path select a subset. The suite is 18
  flows, 76 checks.
- **A `v0.15.1` regression, fixed in `5263f4c`:** with `poll_ms = 2000`
  (the largest value the settings accept) the TUI left on its own about
  one second after start. Root cause, proven with a standalone C test:
  the main loop added the poll interval to `tv_nsec` and carried once, so
  at 2000 ms the field stayed above one second and every
  `notcurses_get()` failed with `EINVAL` and returned at once. Through
  `v0.15.0` that setting made the TUI spin at 100 % of one core
  (measured on the old code: 249 of 250 ticks in 2.5 s); the
  error-streak guard added in `v0.15.1` turned the spin into a clean
  exit. `ut_ts_add_ms()` now puts whole seconds into `tv_sec` first
  (unit-tested for every interval) and `flow_poll_ceiling` keeps it so.
  **`v0.15.1` is pushed and carries the regression**; the fix is on
  `main` and wants a patch release.
- **`flow_snapshots` depended on live state (fixed in `0c3b1fc`):** the
  suite had passed earlier tonight only because the machine was in
  `Performance` with an `Ice` keyboard. In `Quiet` the value `— (skip)`
  shares its `i` cell with the live `Quiet`, the differential renderer
  does not re-emit it and the needle never appears; the colour row
  stepped once assuming the live colour was `Ice`. It now judges a full
  repaint and types the colour.
- **Harness lessons (also in `NEXT.md`):** a reader blocked in
  `read(master)` keeps the pty open after `close()` — the hangup only
  arrived with the TUI's next output (0.7–2.9 s; `cat` never saw EOF) —
  so the reader polls before each read; the harness child has no
  controlling terminal, so `Session.resize()` delivers SIGWINCH itself;
  notcurses answers every resize with one full repaint of the screen as
  it stands, which `Session.repaint()` uses to obtain a complete frame.
- **Verified, left open (`NEXT.md`):** after a resize the old layout is
  repainted at the new size and stays until the next poll tick — about
  300 ms at the default interval, 2 s at `poll_ms = 2000`. A zero-wait
  loop iteration after a resize would close it.
- **Verification:** `make` / `HARDEN=1 LTO=1` / `CC=clang` 0 warnings;
  `make test` green in all four builds (UBSan+LSan through env
  `CFLAGS`/`LDFLAGS`); `clang --analyze` 0 findings on `util.c` and
  `ui.c`; `nm -u` still zero `popen`/`pclose`/`system`; `make tuitest`
  all 18 flows green in four consecutive runs after the last change;
  `make check-help`, `make check-version` (`0.15.1`).
- **Next:** cut `v0.15.2` for the regression (release commit + tag; push
  is the user's), then `v0.16.0`.

Signed: **GLM 5.4** — smoke coverage, `poll_ms = 2000` regression fix.

---

## Previous session — 2026-12-04 (`v0.15.1` release: the four verified open findings closed)

**ZCode / GLM 5.4 / ASUS TUF A-series** — reviewed the open-work state
(`NEXT.md` open findings + `[Unreleased]` CHANGELOG holding the 12-03
EPP/boost/QoS fixes), then closed the four code-verified findings and cut
**`v0.15.1`** as one PATCH over `v0.15.0`:

- **`--dry-run` honoured by destructive subcommands (`src/main.c`):**
  `snapshot|fancurve delete <name> --dry-run` validate existence and print
  `dry-run: would delete …` without touching the file; `mode add …
  --dry-run` validates name/steps/duplicates/table and prints what would be
  added; `mode delete <name> --dry-run` validates existence. Real
  `snapshot|fancurve delete` failures now print an honest error instead of
  exiting 1 silently. Help lines updated to `apply|delete [--dry-run]`
  (README block byte-identical, `make check-help`), man page synopsis +
  per-subcommand wording updated, and bash/zsh/fish now offer `--dry-run`
  after `delete` and `mode add|delete` (`make comptest` grew 61 → 63 checks
  per shell, all green).
- **`--ppt on` honesty (`src/cmds.c` + `check_ppt_on_honesty` in
  `tests/test_core.c`):** with no same-boot saved limits it now refuses with
  `ppt on: nothing to restore …` (exit 1) — same verdict under `--dry-run`;
  the `1 Power` row keeps its event-log behavior (`ctrl_ppt_restore`
  untouched).
- **`--tui` without a terminal exits 2** (usage error, matching the
  no-argument path; man EXIT STATUS updated).
- **Live resize + terminal-death exit (`src/ui/ui.c`):** dropped
  `NCOPTION_NO_WINCH_SIGHANDLER` (present since the v2 rewrite, never a
  deliberate choice) so a live resize arrives as `NCKEY_RESIZE` and the
  layout redraws immediately — pty-verified: content past the old 100th
  column right after `TIOCSWINSZ` + SIGWINCH. Root-caused the stdin-death
  behavior against the notcurses 3.0.17 source (`src/lib/in.c`): once the
  pty dies its input thread sets `stdineof`, and `internal_get()` then
  returns `NCKEY_EOF` **immediately on every call** — the drain loop
  (`while key != -1 && key != 0`) spun at 100 % CPU forever and never
  returned to the `s_term_flag` check. The loop now treats `NCKEY_EOF` as
  terminal death and leaves through the clean shutdown path, the drain
  excludes it, and a 100-streak of `-1` error returns also exits
  gracefully. Pty-verified end to end: closing the master now self-exits in
  0.2 s with exit 0 (before: infinite 100 % CPU spin). Diagnostic lesson
  recorded in `NEXT.md`: a responder-less pty hangs *inside
  `notcurses_init`* (the known AGENTS.md harness trap) — the earlier
  "blocked in futex forever" reading was that artifact, not the real
  failure mode.
- **Verification:** `make` / `HARDEN=1 LTO=1` / `CC=clang` 0 warnings;
  `make test` green in all four builds (incl. UBSan+LSan through env
  `CFLAGS`/`LDFLAGS`); `clang --analyze` 0 findings on the modified units;
  `nm -u build/ctron` still zero `popen`/`pclose`/`system`; `make tuitest`
  all flows PASS; `make comptest` 3 × 63/63; `make check-help`;
  `make check-version` green on `0.15.1`; `groff -man -z -ww` clean; 11-point
  live CLI verification of the dry-run/ppt/tui fixes against a sandbox
  config; live `--status`/`--doctor` honest.
- **Release (`v0.15.1`):** `VERSION`, README badge, `flake.nix`,
  `contrib/PKGBUILD` and the `CHANGELOG.md [0.15.1] — 2026-12-04` heading
  in one release commit (carrying the 12-03 EPP/boost/QoS fixes from
  `[Unreleased]` plus today's four), `NEXT.md` open-findings section closed
  (post-OCCT reboot item closed as live-proven by the 12-03 rebootless
  unlatch), annotated tag `v0.15.1` (local; push is the user's).
- **Next:** `v0.16.0` — offline test shield (`CTRON_SYSFS_ROOT`,
  `tui_smoke.py --offline`), CI/CD, `src/hw.c` + UI module split.

Signed: **GLM 5.4** — four-finding closure + `v0.15.1` release.

**Field follow-up (ZCode / GLM 5.4 / ASUS TUF A-series, 2026-12-04, after
the user pushed `v0.15.1`):** first build of `contrib/PKGBUILD` from the
real tag source. `git+https://…#tag=v0.15.1` + `makepkg -f --noconfirm`
(build only, nothing installed) in the git-ignored `build/pkg-tagtest/`:
the bare clone checked out `b202410` (`git describe` → `v0.15.1`), 0
warnings under the system flags (`-march=native -O3 … -flto=auto`), `check()`
green inside the build (`core tests ok`, `test_daeboard ok`), package
`ctron-0.15.1-1-x86_64.pkg.tar.zst` (354 KB) holding exactly the expected
layout (binary + toggle, both units, desktop entry, three completions, man
page, LICENSE, five `contrib/` documents), the packaged binary reporting
`0.15.1`, eleven plain files plus the gunzipped man page byte-identical to
the tagged tree, and both units pointing at `/usr/bin/ctron`. Not done:
`namcap` is not installed (no lint). Cosmetic: the `sed`-stripped unit
files start with a blank line (harmless to systemd). `NEXT.md` 9 updated.

Signed: **GLM 5.4** — PKGBUILD tag-source verification.

---

## Previous session — 2026-12-03 (Fix & live ASUS TUF A-series verification: EPP `-EBUSY` unlock, per-CPU `boost` sync & `2401 MHz` `processor_thermal` QoS unlatch)

**Antigravity / ASUS TUF A-series** — the `2401 MHz` CPU ceiling clamp and
EPP `-EBUSY` lock recurred live on ASUS TUF A-series after a suspend/resume cycle under
`power-saver` (`22:39:20` `PM: suspend exit` ran `cpufreq_set_cur_state(0)` while
`cpuinfo.max_freq == 2401000`, latching `&pr->thermal_req` at `2401 MHz`,
followed at `22:39:32` by switching to `performance` which restored
`cpuinfo_max_freq = 5386028` and locked `scaling_governor = performance`).
Implemented and live-verified the complete fix across `util`, `hw`, `control`,
`profile`, `modes`, `panel_workspace`, `contrib`, and unit tests:

- **Fixes implemented:**
  1. **`src/util.{h,c}` & `src/control.{h,c}` (`sysfs_write_paths`,
     `ctrl_classify_tee_err`, `ut_write_via_argv_err`):** preserved `fwrite`/
     `fflush` `errno` across `fclose()` in `ut_write_file()`; skipped doomed
     `sudo -n tee` on non-permission errors; captured child stderr so `tee:`
     kernel rejections (`-EBUSY`/`-EINVAL`) never trigger 32× per-CPU `sudo`
     fallback storms or false `ut_priv_denied_mark()`; single-arg `pathv[0]`
     probe short-circuits multi-arg sudoers checks in 1 call instead of 32.
  2. **EPP unlock + read-back (`ctrl_set_epp`, `ctrl_epp_needs_powersave_gov`):**
     on `amd-pstate-epp` / `intel_pstate`, automatically switches any present
     CPU with `scaling_governor == "performance"` to `"powersave"` before
     writing a non-`performance` EPP hint, then verifies read-back on all CPUs.
  3. **Global + per-CPU `boost` reconciliation & `amd_pstate_max_freq`
     (`src/hw.{h,c}`, `ctrl_set_cpu_boost`):** `hw_eval_cpu_boost()` /
     `hw_cpu_boost_read_live()` combine global `/sys/devices/system/cpu/cpufreq/boost`
     with per-policy `cpuN/cpufreq/boost` (honestly reporting `off` under
     `power-profiles-daemon` `Quiet`); `ctrl_set_cpu_boost()` orders global `1`
     before per-CPU `1` (avoiding `-EINVAL`) and verifies read-back; `hw_init()`
     and `cpu_limits_sweep()` also read `amd_pstate_max_freq` so `cpu_mhz_max`
     (`5386 MHz`) is known even if `ctron` starts under `Quiet`.
  4. **Automatic rebootless `processor_thermal` `2401 MHz` QoS unlatch
     (`ctrl_thermal_qos_latched`, `refresh_thermal_qos_if_latched`):** when a
     user-initiated ceiling/boost write leaves `scaling_max_freq` clamped below
     `min(requested, cpuinfo_max_freq)` while
     `/sys/devices/system/cpu/cpuN/firmware_node/thermal_cooling/cur_state` is
     already `0`, `ctron` writes `"0"` to those `cur_state` nodes (covered by
     existing `tee /sys/devices/system/cpu/*` sudoers and `contrib/ctron.tmpfiles.conf`,
     never touching active passive throttling `cur_state > 0`), re-applies
     `scaling_max_freq`, and verifies read-back. Also fast-fails with an honest
     `(CPU boost is off)` log instead of sleeping `6.3 s` when boost is off and
     no profile switch occurred.
  5. **Profile-switch ordering (`src/ui/panel_workspace.c`, `src/profile.c`,
     `src/modes.c`):** settled `300 ms` after profile changes so asynchronous
     `power-profiles-daemon` / `asusd` / EC updates finish before `cpu-boost`,
     `epp`, `freq`, and SMU `ppt`/`cpu-temp` writes, and ordered `cpu-boost`
     before `freq` in `.ctr` snapshot imports.
  6. **`contrib/ctron.tmpfiles.conf` & `SECURITY.md`:** added `0664` `z` rules
     for `cpu*/cpufreq/scaling_governor`, `cpu*/cpufreq/boost`, and
     `cpu*/firmware_node/thermal_cooling/cur_state` (verified with
     `systemd-tmpfiles --create` across symlinked sysfs directories).
- **Verification on ASUS TUF A-series:**
  - `make`, `HARDEN=1 LTO=1 make`, `clang --analyze` (0 warnings across all
    modified `.c` units), `make test` (`core tests ok` incl.
    `check_epp_boost_and_thermal_qos`, `test_daeboard ok`), `make comptest`
    (bash/zsh/fish 3 × 61/61), `make check-version`, `make check-help`, and
    `make tuitest` (all smoke flows PASS).
  - **Live hardware proof on the stuck `2401 MHz` / `gov=performance` state:**
    `./build/ctron --freq 5386` cleared the stale `cur_state=0` QoS clamp
    rebootlessly (`policy0..31/scaling_max_freq`: `2401000 → 5386000`);
    `./build/ctron --epp balance_performance` unlocked
    `policy0..31/scaling_governor` (`performance → powersave`) and verified
    `balance_performance` across all 32 threads.

Signed: **Antigravity** — EPP governor unlock, per-CPU `boost` reconciliation, and rebootless `2401 MHz` `processor_thermal` QoS unlatch.

---

## Previous session — 2026-12-03 (ASUS TUF A-series root-cause diagnosis: EPP `-EBUSY` lock & `2401 MHz` CPU ceiling latch — docs only)

**Antigravity / ASUS TUF A-series** — investigated why `ctron` on ASUS TUF A-series
(AMD Ryzen (Dragon Range), CachyOS, kernel `7.3.6-3-cachyos`, `asusd 6.5.0`,
`power-profiles-daemon 0.30`) could neither change EPP nor raise CPU max
frequency above `2.40 GHz` (`2401000` kHz), and why a reboot cleared the
`2401 MHz` clamp. No C source changes yet; findings and planned fixes are
recorded in `HARDWARE.md` (EN+TR), `NEXT.md`, `CHANGELOG.md`, and here.

- **Root cause #1 — EPP rejected with `-EBUSY` (still reproducible live right after reboot):**
  - Disassembly of `/usr/lib/power-profiles-daemon` (`ppd_driver_amd_pstate_activate_profile`)
    and `vmlinux` `7.3.6-3-cachyos` (`drivers/cpufreq/amd-pstate.c`
    `store_energy_performance_preference`) + `journalctl -b -1` / `journalctl -b 0`
    proved that switching to `performance` (`Turbo`) causes
    `power-profiles-daemon` to write `"performance"` to
    `policy0..31/scaling_governor`. Under `CPUFREQ_POLICY_PERFORMANCE`,
    `amd-pstate-epp` shrinks `energy_performance_available_preferences` to
    `performance` only and returns `-EBUSY` for any other EPP write even as
    root.
  - Confirmed live on the fresh `2026-12-03` boot (`journalctl -b 0`):
    booted in `power-saver` (`scaling_governor = powersave`), EPP writes at
    `10:24:53`/`10:24:55` succeeded in a single batched `sudo -n tee`;
    switching to `performance` at `10:24:57` immediately re-locked
    `scaling_governor = performance` and `available_preferences = performance`.
  - Code defects verified in `src/control.c`: `ctrl_set_epp()` (`219–234`)
    never switches `scaling_governor` to `powersave` first, skips read-back
    verification (Rule 4), and reports `"needs root; no passwordless sudo"`
    on kernel `-EBUSY`; `cpufreq_write_ids()` (`128–140`) misinterprets
    batched `sudo -n tee` `-EBUSY` as a multi-arg sudoers rejection,
    spawning 32 individual `sudo -n tee` PAM sessions (132 logged in
    `journalctl -b -1` `23:11:00–23:11:43`) and falsely calling
    `ut_priv_denied_mark()`.
- **Root cause #2 — CPU max frequency stuck at `2401 MHz` (`nominal_freq`) until reboot:**
  - `2401 MHz` is AMD Ryzen (Dragon Range)'s CPPC `nominal_freq` (`acpi_cppc/nominal_freq`).
    Live write tests on `2026-12-02` proved `--freq 2000` succeeded
    (`scaling_max_freq = 2000000`) while `--freq 5386` remained clamped at
    `2401000`, proving a second `FREQ_QOS_MAX` request on `&policy->constraints`
    held `2401000`.
  - Two interacting mechanisms proved from `/usr/lib/power-profiles-daemon`
    and `vmlinux` `7.3.6-3-cachyos`:
    1. **Per-CPU `policyN/boost` vs global `cpufreq/boost`:** on `power-saver`
       (`Quiet`), `power-profiles-daemon` writes `0` to per-policy
       `policy0..31/boost` (`store_local_boost`) without touching global
       `/sys/devices/system/cpu/cpufreq/boost` (`1`). `src/hw.c:2198,2950`
       and `ctrl_set_cpu_boost()` (`src/control.c:590–600`) only read/write
       the global file, so `ctron` shows `CPU Boost: on` while per-CPU boost
       is off (`policy->cpuinfo.max_freq = 2401000`); if global boost is `0`,
       `store_local_boost("1")` fails with `-EINVAL`.
    2. **Kernel `7.3.6` `drivers/acpi/processor_thermal.c` (`cpufreq_set_cur_state`)
       QoS latch:** returning `cooling_device*/cur_state` to `0` calls
       `freq_qos_update_request(&pr->thermal_req, (policy->cpuinfo.max_freq * 100) / 100)`
       instead of `FREQ_QOS_MAX_DEFAULT_VALUE` (`0x7fffffff`). When this
       fires while `cpuinfo.max_freq == 2401000` (during `Quiet`),
       `pr->thermal_req` permanently latches `2401000` kHz even after
       `Performance` restores `boost = 1` and `cpuinfo_max_freq = 5386028`
       (and even after global boost `0→1` toggles at `23:10:40–23:10:42`),
       because `cur_state` is already `0`. Reboot clears it via
       `acpi_thermal_cpufreq_init()` (`0x7fffffff`); rebootless recovery is
       `echo 0 | sudo tee /sys/class/thermal/cooling_device1/cur_state`
       (verified in `processor_set_cur_state` — refreshes the whole package).
- **Next (code implementation, not yet started):**
  1. `src/control.c`: switch `scaling_governor` to `powersave` before
     writing non-`performance` EPP on `amd-pstate-epp`, add EPP read-back
     verification and honest error classification, and short-circuit
     `cpufreq_write_ids()`'s per-CPU fallback if `cpu0` single-arg fails.
  2. `src/hw.c` & `src/control.c`: read/sync per-CPU `cpu*/cpufreq/boost`
     with global `cpufreq/boost`, and detect/refresh (or clearly log) a
     stale `cooling_device*/cur_state == 0` `pr->thermal_req` latch when
     `scaling_max_freq < cpuinfo_max_freq`.
  3. `contrib/ctron.tmpfiles.conf` & `nix/module.nix`: add `0664` `z` lines
     for `cpu*/cpufreq/scaling_governor` and `cpu*/cpufreq/boost`
     (`contrib/sudoers.ctron.example` already covers `/sys/devices/system/cpu/*`).

Signed: **Antigravity** — ASUS TUF A-series `amd-pstate-epp` / `power-profiles-daemon` / kernel `7.3.6` `processor_thermal` root-cause documentation.

---

## Previous session — 2026-11-29 (Snapshot core-identity v2, `# topo:` topology fingerprint, 3-tier `freq` & unified pre-apply validation)

**Antigravity / ASUS TUF A-series** — user asked to review `docs/design-snapshot-topology-v2.md` and then implement the full v2 snapshot core-identity & topology-safety design across all edge cases (`8+8` → `6+6` / `6+4` / `5+5` / `8+0`, adjacent vs split SMT, sparse hotplug holes, legacy 32-line v1 `.ctr` files, `ccd` + `core` exceptions, selective `freq = 0` snapshots, and foreign `# topo:` preservation).

- **Topology & hotplug safety (`src/hw.{h,c}`):**
  - Initialized `busy[]`/`total[]` and offline `s_busy[]`/`s_total[]` slots to `-1` in `read_core_now()` so runtime CPU hotplug holes never read uninitialized stack memory or compute bogus deltas when a thread re-onlines.
  - Added pure `hw_cpu_to_core()`, `hw_cpu_canonical()`, `hw_cpu_sibling()`, and `hw_topology_fingerprint()` (`"32t/16c/8+8"`, `"20t/10c/6+4"`, `"16t/8c/8"`, `"/adj"` for adjacent SMT, `"@<ranges>"` for sparse `present` lists, `"Nt/odd"` fallback).
- **Batched cpufreq writes & mode pre-validation (`src/control.{h,c}`, `src/cmds.c`, `src/modes.c`, `src/main.c`, `README.md`, `man/ctron.1`):**
  - Added batched `ctrl_set_cpu_max_mhz_list()` and `ctrl_apply_cpu_ceilings()` (groups equal-MHz CPUs into single `tee` calls, verifies read-back across the `cpuinfo_max_freq` window, settles after profile switches when `profile_switched == true`, and recomputes `hw->cpu_mhz_limit`).
  - Updated `cmds.c` `freq core <cpu-id> <mhz>` to expand SMT siblings via `hw_cpu_sibling()` and `freq ccd <n> <mhz>` to write in one batch; added `mode_dry_run()` pre-check at the start of `mode_apply()`.
- **3-tier `.ctr` model, `# topo:` guard & unified import (`src/profile.{h,c}`, `src/ui/ui.c`):**
  - Added `ccd_n`/`ccd_ids[]`/`ccd_mhz[]` and `topo[64]` to `profile_meta_t`, unified `profile_export()` onto `profile_save_meta()`, and implemented `profile_freq_incompatible()`, `profile_meta_compact()` (collapses uniform/majority CCDs, preserves `core == agg` exceptions inside overridden CCDs, keeps `freq = 0` selective snapshots out of aggregate, and leaves incompatible/foreign entries untouched), and 3-tier `profile_cores_differ()`.
  - Unified `profile_dry_run()` and `profile_import()` onto strict `profile_plan_build()` pre-validation (refusing any bad line, absent `ccd`, or `# topo:` mismatch before touching hardware; executing `profile` → `ctrl_apply_cpu_ceilings` → other steps → post-settle `ppt`/`cpu-temp` → `fan`).
- **TUI Snapshot Editor & Core Limits Grid (`src/ui/ui_internal.h`, `src/ui/panel_profiles.c`, `src/ui/editor_corefreq.c`):**
  - Added `prof_cf_absent_{n,kind,id,mhz}` staging so absent `ccd` and absent/`# topo:`-mismatched `core` rules render as dim `✗` entries in `SNAPSHOT CORE LIMITS` (`c`), survive untouched `Esc` + `w` (along with the original `# topo:`), and are dropped only via conscious `x`.
  - Surfaced `# topo:` and `⚠` incompatibility reasons in Snapshot Inspector / `SF_FREQ` row.
- **Verification:**
  - `make`, `HARDEN=1 LTO=1 make`, `CC=clang make`, and UBSan+ASan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green (`core tests ok`, `test_daeboard ok`, incl. `check_snapshot_topology_v2`).
  - `clang --analyze` 0 findings across all 9 modified `.c` files; `groff -man -Tutf8 -z -ww man/ctron.1` 0 warnings; `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `make check-help`, `make check-version` (`0.14.0`), `make comptest` (bash/zsh/fish 3 × 61/61), and `make tuitest` (all flows incl. v2 `.ctr` save + unmapped `✗` preservation & `x` drop) PASS.

Signed: **Antigravity** — snapshot core-identity v2, `# topo:` fingerprint, 3-tier `freq`, and unified pre-apply validation.

**Independent verification + `v0.15.0` release (ZCode / GLM 5.3 / ASUS TUF A-series, 2026-11-29):** clean rebuild 0 warnings (`-Wall -Wextra`) under gcc, `HARDEN=1 LTO=1`, and `CC=clang`; `make test` green in all four builds (normal, HARDEN/LTO, clang, UBSan+LSan through env `CFLAGS`/`LDFLAGS`); `clang --analyze` 0 findings on the 9 modified units; `nm -u build/ctron` still zero `popen`/`pclose`/`system`; live `--doctor` / `--status` honest (`ryzen_smu` per-core T°/W/V + MP1 iface), `--doctor --json` / `--status --json` parse clean; `make check-help`, `make comptest` (3 × 61/61), `make tuitest` (all flows) PASS. Live v2 sanity on the user's real legacy 32-line `30w-silent.ctr`: `snapshot diff` + `apply --dry-run` pass strict `profile_plan_build()` validation untouched. Cut `v0.15.0` (SMU write backend + telemetry expansion + snapshot v2 as one MINOR over `v0.14.0`): `VERSION`, README badge, `flake.nix`, `contrib/PKGBUILD`, `CHANGELOG.md [0.15.0] — 2026-11-29` in one release commit, `NEXT.md`/`REVIEW.md` roadmap shifted (offline test shield → `v0.16.0`), annotated tag `v0.15.0` (local; push is the user's), `make check-version` green on `0.15.0`.

Signed: **GLM 5.3** — independent verification + `v0.15.0` release.

---

## Previous session — 2026-11-28 (Native `ryzen_smu` SMU write backend + live limit read-back + `--cpu-temp` (`Tctl`) + per-core/rail voltage telemetry + profile-order clobber fix)

**Antigravity / ASUS TUF A-series** — user reported severe CPU overheating under heavy multi-core load on 2-CCD (`97–99 °C` on Linux vs `95 °C` @ `0.815 V` / `105 W` on Windows), intermittent PPT enforcement ("watt limitler bazen uygulanıyormuş gibi hissettirmiyor"), asked to add a CPU temperature ceiling (`Tctl`), asked whether mandatory `ryzenadj` dependency could be eliminated, and requested CPU core voltage telemetry in `ctron`. Live hardware audit on ASUS TUF A-series (`ryzen_smu` `0.1.7`, `codename = 20`, `mp1_if_version = 2`, `pm_table_version = 0x00540208`) uncovered all root causes and verified exact `pm_table` + MP1 mailbox contracts:

- **Root causes found & fixed:**
  1. On ASUS TUF A-series, `asus-armoury` returns `ENODEV` and `amd_pmf` is absent, leaving SMU at `135 W FPPT / 115 W SPPT / 100 W SPL` + `95 °C THM_LIMIT_CORE` PI overshoot (`97–99 °C`) unless capped via SMU `PPT` + `Tctl`.
  2. `pw_apply_writes()` (`src/ui/panel_workspace.c`) previously called `ctrl_set_asusd_auto()` (`asusctl profile set`) *after* `ctrl_set_ppt()`, and `profile_import()` / `mode_apply()` did not re-assert SMU limits after EC profile transitions — silently clobbering freshly written PPT limits! In addition, `hw_refresh_live()` overwrote `hw->ppt_*` with `-1` from `asus-nb-wmi` (`5`).
  3. GPU fan at idle (`53 °C`) was pinned to `2800 RPM` because `pwm2_auto_point*` held a flat `53 PWM` custom curve (`ctron --fan stock` or `2 Fans` → `m` restores factory curve).
- **Native `ryzen_smu` SMU backend & live read-back (`src/util.{h,c}`, `src/hw.{h,c}`, `src/control.{h,c}`, `contrib/ctron-ppt`):**
  - Added `ut_write_bin()`, `ut_priv_write_bin()`, `ut_write_bytes_via_argv()`, pure `hw_ryzen_smu_mp1_ops()` (codename-gated for Raphael/Dragon Range `20/2` → `0x4f/0x5f/0x3e/0x3f` and Rembrandt/Cezanne/Phoenix/HawkPoint `11|14|21|24` → `0x14/0x16/0x15/0x19`), `ctrl_smu_mp1_pack()`, and `HW_PPT_RYZEN_SMU` (direct binary sysfs → `ctron-ppt` → `sudo -n tee` → optional `ryzenadj` fallback).
  - Extended `hw_parse_ryzen_smu_pm()` (`0x00540208`) with live `SPL` (`0x000`), `FPPT` (`0x008`), `SPPT` (`0x010`), and `THM_LIMIT_CORE` (`0x028`), plus `hw_smu_limits_read_live()` so `ctrl_set_ppt()` and `ctrl_set_cpu_temp()` verify writes by reading back (`±1 W` / `±1 °C` across `pm_jiffies` gate). Raised fallback clamp maxima to `120/135/150 W` so stock `100/115/135 W` is representable.
- **CPU temperature limit (`--cpu-temp <60..95|off>`) & profile-order fix (`src/cmds.c`, `src/modes.{h,c}`, `src/profile.{h,c}`, `src/settings.c`, `src/ui/panel_workspace.c`, `src/ui/panel_profiles.c`, `src/main.c`, `man/ctron.1`, `completions/`):**
  - Added `PW_CPUTEMP` (`CPU temp limit`) in `1 Power`, `SF_CPU_TEMP` in `4 Snapshots`, `cpu-temp` in `cmds.c` / `modes.ini` (`MS_CPUTEMP`) / `.ctr` `[power]`, same-boot `last_cpu_temp` in `settings.ini`, and `pw_sync_untouched()` so external `Fn+F5` transitions update live SMU limits in `1 Power` without phantom dirty flags.
  - Reordered `pw_apply_writes()` and added post-profile settle/re-assert in `pw_apply_writes()`, `profile_import()`, and `mode_apply()` so SMU `PPT` and `Tctl` always land *after* `platform_profile` / `asusctl`.
- **CPU core & rail voltage telemetry (`src/hw.{h,c}`, `src/telem.h`, `src/ui/panel_telem_full.c`, `src/main.c`):**
  - Added live `VDDCR_VDD` (`0x0bc`), `VDDCR_SOC` (`0x0d0`), and `CORE_VOLTAGE[0..15]` (`0x4e8`, mapping `0.000 V` sleeping/disabled cores honestly to `-1` / `--`).
  - Added `TS_CPU_VOLT_MV` (`VCORE` `%.3f V` with `MIN / AVG / MAX` + `ZN_VOLT`), `SoC %.3f V` + `Tctl lim` in `── hardware ──`, per-core `VOLT` column (`%.3fV` at `160×50`, `%.2fV` at `120×36`), and `CPU SMU` / `cpu_smu` voltage output in `--status [--json]`.
- **Verification:**
  - `make`, `make HARDEN=1 LTO=1`, `make CC=clang`, UBSan+ASan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green (`core tests ok`, `test_daeboard ok`).
  - `clang --analyze` 0 findings; `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `make check-help`, `make check-version` (`0.14.0`), `make comptest` (bash/zsh/fish 3 × 61/61) green; live `--doctor [--json]` and `--status [--json]` verified on ASUS TUF A-series; `make tuitest` **15/15 flows PASS** (including 1-CCD topology compatibility).

Signed: **Antigravity** — native `ryzen_smu` SMU writes + live read-back, `--cpu-temp` (`Tctl`), core/rail voltage telemetry, and profile-clobber fix.

**Independent verification before commit (ZCode / ASUS TUF A-series, 2026-11-28):** clean rebuild warning-free (`-Wall -Wextra`); `make test` green (`core tests ok`, `test_daeboard ok`, incl. new `check_smu_native_cputemp_and_volt`); live `--doctor` resolves `ppt iface = ryzen_smu MP1 mailbox (live pm_table read-back)`, `--status` shows live PPT `100/115/135 W`, Tctl `limit 95 °C`, `CPU SMU pkg/cores/SoC + V`, and `--status --json` parses with `cpu_limit_c` / `cpu_smu`; `make check-version` (`0.14.0`), `make check-help`, `make comptest` (bash/zsh/fish 3 × 61/61) and `make tuitest` (all flows) PASS; `nm -u build/ctron` still zero `popen`/`pclose`/`system`. No SMU writes were performed during verification (read-only probes + unit tests only). Committed as one feature commit.

---

## Previous session — 2026-11-27 (Expanded `5 Telemetry` CPU detail: `ryzen_smu` CPU/SoC power rails + per-core watts)

**Antigravity / ASUS TUF A-series** — following up on `e141501`, the user noticed `btop` reporting separate CPU and iGPU watt readings (via `cap_dac_read_search,cap_perfmon=ep` on `/usr/bin/btop` reading root-only `0400` RAPL `energy_uj` plus `amdgpu` `power1_input`) and asked to add honest rootless CPU power breakdown to `ctron`. Live audit of the already-loaded `ryzen_smu` PM table (`0x00540208`, `0x8d0` B, mode `0444`, zero sudo) cross-checked against `V × A` rail telemetry and core-pinned load tests (`cpu2` → `9.81 W`, `cpu12` → `9.96 W`, idle cores `0.05–0.09 W`) verified five additional power fields: `0x050` `VDDCR_VDD` (CPU cores rail), `0x054` `VDDCR_SOC` (SoC / I/O-die + iGPU rail), `0x068` `SOCKET_POWER` (total package), and `0x4a8` `CORE_POWER[0..15]`.

- **Hardware & telemetry (`src/hw.{h,c}`, `src/telem.h`, `src/main.c`):**
  - Added `hw_smu_pm_t` and pure version-gated `hw_parse_ryzen_smu_pm()` (`0x00540208`; kept `hw_parse_ryzen_smu_core_temps()` as a thin wrapper) populating `cpu_pkg_mw`, `cpu_cores_mw`, `cpu_soc_mw`, `core_pwr_mw[HW_CPU_MAX]`, and `has_core_pwr` alongside per-core temperatures in one rootless `pm_table` read.
  - Added `TS_CPU_CORES_MW` (`cpu_cores_mw`) and `TS_CPU_SOC_MW` (`cpu_soc_mw`) telemetry rings (60 s / since-reset `MIN / AVG / MAX`), pushed in `telem_poll()`.
  - Updated `--doctor` to report `ryzen_smu : yes (pm_table 0x540208; per-core temp & power)`.
- **Expanded CPU detail (`src/ui/panel_telem_full.c`) — 8-card overview grid untouched:**
  - Added `CPU CORES` (`VDDCR_VDD`) and `SOC+IGPU` (`VDDCR_SOC`) rows under `── performance & power ──` when `ryzen_smu` provides rail data (at ultra-short `avail < 18` / `80×24`, swaps `APU PPT` → `CPU CORES` so all 16 cores still fit).
  - Added `SMU pkg %.1f W` (`SOCKET_POWER`) to `── hardware ──` with dynamic line budgeting so the full 16-core CCD table always fits cleanly.
  - Added per-CCD summed core watts to `dt_ccd_hdr()` across all widths (`160×50` full, `120×36` `· 18.0W · 5% · 5339 MHz`, `80×24` `· 12.8W · 2%`), added the per-core `PWR` column (`%.1fW`) next to `TEMP` in `core_rich_layout()` / `draw_core_rich_*()`, and updated `── notes ──`.
- **Tests & docs (`tests/test_core.c`, `scripts/tui_smoke.py`, `HARDWARE.md`, `CHANGELOG.md`):**
  - Added `TS_CPU_CORES_MW`/`TS_CPU_SOC_MW` key checks and `hw_parse_ryzen_smu_pm()` unit tests (rails, per-core watts, invalid/negative/>100 W rejection, temps alongside power).
  - Extended `flow_telemetry()` in `scripts/tui_smoke.py` to assert `TEMP`, `PWR`, and `CPU CORES` when `ryzen_smu` is loaded.
  - Synced `HARDWARE.md` (EN + TR CPU & iGPU sensor map bullets) and `CHANGELOG.md` (`[Unreleased]`).
- **Verification:**
  - `make`, `make HARDEN=1 LTO=1`, `make CC=clang`, and UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green (`core tests ok`, `test_daeboard ok`).
  - `clang --analyze` 0 findings (`src/hw.c`, `src/main.c`, `src/telem.c`, `src/ui/panel_telem_full.c`); `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `make check-help`, `make check-version` (`0.14.0`), `make comptest` (bash/zsh/fish 3 × 61/61) green; live `--doctor`, `--doctor --json` (valid JSON), `--status` verified.
  - Verified layout at `160×50`, `120×36`, and `80×24` — zero clipping, aligned columns, full edge-to-edge dividers.
  - `make tuitest`: **15/15 flows (66/66 assertions) PASS**.

Signed: **Antigravity** — `ryzen_smu` CPU/SoC power rails and per-core watts in expanded `5 Telemetry` CPU detail.

---

## Previous session — 2026-11-27 (Expanded `5 Telemetry` CPU detail: `Tccd1`/`Tccd2` series + `ryzen_smu` per-core temperatures + CCD-grouped live core grid)

**Antigravity / ASUS TUF A-series** — user asked to reorganize Telemetry and add CCD + per-core temperatures to CPU. After confirming `k10temp` only exposes `Tctl` + `Tccd1`/`Tccd2`, the user installed `ryzen_smu-dkms-git` (`amkillam/ryzen_smu`, `0.1.7`, DKMS installed on both `7.3.6-3-cachyos` and `6.18.65-1-cachyos-lts`). Live audit of `/sys/kernel/ryzen_smu_drv/` showed `pm_table_version = 0x00540208`, `pm_table_size = 0x8d0` (2256 B), world-readable (`0444`, zero sudo, `0.19 ms` avg read), and core-pinned load tests (`cpu12` → `+28.3 °C`, `cpu2` → `+24.1 °C`) live-verified the 16 per-core temperature floats at byte offset `0x528`. Per user direction, the 8-card overview grid stayed untouched while the expanded `TELEMETRY · CPU` page was redesigned end-to-end:

- **Hardware & telemetry rings (`src/hw.{h,c}`, `src/telem.h`, `src/main.c`):**
  - Added millidegree CPU temperature fields (`cpu_temp_mc`, `cpu_temp_ccd1_mc`, `cpu_temp_ccd2_mc`) alongside integer °C fields (preserving all existing CLI/header/rail/JSON/CSV callers) and pushed `0.1 °C` values into `TS_CPU_TEMP` plus new `TS_CPU_CCD1` (`cpu_ccd1_temp`) and `TS_CPU_CCD2` (`cpu_ccd2_temp`) rings.
  - Added pure, unit-tested `hw_parse_tccd_label()` (`"Tccd1".."Tccd8"`), `hw_ccd_stats()`, `hw_ryzen_smu_ver_supported()`, and `hw_parse_ryzen_smu_core_temps()` (version-gated to proven `0x00540208` `float[16]` @ `0x528`, rejecting `0.0f`/negative/`>=150°C`/NaN/truncated blobs). Generalized `k10temp` `Tccd` probing to `temp2..temp10` with suspend/resume re-probe.
  - Added rootless `read_ryzen_smu_core_temps()` (with `EINTR` handling, 5 s absence throttle, unsupported-version early return before SMU transfer, and `core_phys[]` via unique sysfs `topology/core_id` in `hw_topology_build()`), plus `ryzen_smu` capability reporting in `--doctor` and `--doctor --json`.
- **Expanded CPU detail page (`src/ui/panel_telem_full.c`):**
  - Left the 8-card overview grid (`SECTIONS[]`, `sec_*`, `CD_CPU`) intact.
  - Reorganized `detail_cpu()` into: (1) `── thermals ──` (`TCTL`, `TCCD1`, `TCCD2` — dynamically omitting absent `Tccd2` on single-CCD chips) with `NOW / MIN / AVG / MAX` + zone colouring; (2) `── performance & power ──` (`CLOCK`, `APU PPT`, `AVG UTIL`, `BUSIEST`, `LOAD 1M`, `PSI CPU`); (3) compact `── hardware ──` block; (4) **CCD-grouped live core table (`core_ccd_table`)** — side-by-side `CCD1` (`c0..c7`) | `CCD2` (`c8..c15`) with bold zone-coloured CCD temp + avg util + peak clock on headers, and per-core **`TEMP`** (0.1 °C bold zone-coloured when `ryzen_smu` is loaded; hidden cleanly when absent), `UTIL %`, zone-coloured `LOAD` bar, live `CLOCK`, and `CAP` (`scaling_max`, amber if clamped > 50 MHz below `cpu_mhz_max`), gracefully fitting `120×36` and compact `CORE T° U% MHz` at `80×24`; (5) dynamic `── notes ──`.
  - Simplified `detail_table()` (removed unused `tail`/`tail_min`) and fixed `dt_sep()` using `ui_hline()` so section dividers span full width past 85 cols on all detail pages. Updated `HARDWARE.md` (EN+TR).
- **Verification:**
  - `make`, `make HARDEN=1 LTO=1`, `make CC=clang`, and UBSan+LSan (`CFLAGS`/`LDFLAGS` via env): 0 warnings, `make test` green (including `TS_CPU_CCD1`/`TS_CPU_CCD2`, `hw_parse_tccd_label`, `hw_ccd_stats`, and `hw_parse_ryzen_smu_core_temps` checks in `tests/test_core.c`).
  - `clang --analyze` 0 findings on `src/hw.c`, `src/main.c`, `src/telem.c`, `src/ui/panel_telem_full.c`; `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `make check-help`, `make check-version`, `make comptest` (3 × 61/61) green; live `--doctor` (`ryzen_smu : yes (pm_table 0x540208; per-core temp)`), `--doctor --json` valid JSON, `--status` verified.
  - Visually inspected rendered screenshots at `160×50` (8-card grid + expanded CPU detail with live per-core temps), `120×36`, and `80×24` — zero clipping, pixel-aligned columns, edge-to-edge rules across all sizes.
  - `make tuitest`: **15/15 flows (66/66 assertions) PASS** (exit 0, including `TCTL`/`TCCD1`/`CCD1`/`thermals`/`TEMP` verification).
- Still `[Unreleased]` on top of `v0.14.0` (no version bump requested).

Signed: **Antigravity** — expanded `5 Telemetry` CPU detail (`Tccd1`/`Tccd2` series + rootless `ryzen_smu` per-core temperatures).

---

## Previous session — 2026-11-26 (`v0.14.0` release: packaging, man page, shell completions, privilege helpers)

**GLM 5.4 / ASUS TUF A-series** — the user asked to start `v0.14.0`
(`REVIEW.md` §2.2, 4.1, 4.2, 4.4). Everything in the planned scope landed
and the release was cut. The privilege-reduction design was corrected on
the way: two of its assumptions did not survive measurement.

- **Build (`VERSION`, `Makefile`, `src/main.c`, `scripts/check-version.sh`,
  `scripts/check-help.sh`, `flake.nix`):** the version is written once, in
  the root `VERSION` file, and handed to the compiler as `-DCTRON_VERSION`
  outside `CFLAGS` (a build outside `make` says `dev`). `make install`
  honours `PREFIX`/`DESTDIR`/`BINDIR`/`MANDIR`/`DATADIR`, keeps the
  user-local default and now also installs the man page and the three
  completions; `STRIP=0`, `make uninstall`, `LDFLAGS` on the link rule.
  `make check-version` (VERSION, README badge, `flake.nix`, `PKGBUILD`,
  newest dated CHANGELOG heading) and `make check-help` (README flag block
  == `ctron --help`). `flake.nix` changed in one comment only: the literal
  `version` stays and is checked; reading `VERSION` from nix is not
  verified (no nix on this machine).
- **`man/ctron.1` and `completions/` (bash, zsh, fish), `make comptest`:**
  the man page covers every flag of `--help`; the completions cover flags,
  values, subcommands and the user's own mode / snapshot / fan-curve
  names, read straight from the config directory. They never run ctron for
  that: its subcommands initialise the hardware layer (an nvidia-smi
  query) and can create files on a fresh machine (`modes_write_defaults`,
  `profile_list` → `ut_mkdir_p`). `--dry-run` is offered for `apply` only —
  under it, `delete` acts for real (see "Found on the way").
- **Privilege helpers (`contrib/`), with the two measurements that changed
  the design:**
  1. **udev `GROUP=`/`MODE=` do not touch sysfs.** Measured on systemd 262:
     `/dev/rtc0` is `root:clock 0660` (the default rule) while
     `/sys/class/rtc/rtc0/*` stays `root:root`. The rule `REVIEW.md` §2.2
     planned could not work; the grant has to be an explicit
     `chgrp`/`chmod`.
  2. **tmpfiles runs too early for the ASUS nodes.** Same boot:
     `systemd-tmpfiles-setup` finished at 2.2 s, `asus_wmi` initialised at
     5.1 s and created the fan-curve hwmon, the platform attributes, the
     LED and the battery nodes after that. Some files are even created
     after their device's "add" event (asus-armoury's attributes, the ASUS
     battery extension's `charge_control_end_threshold`), read off the
     kernel sources (`asus_wmi_add()` order, `asus_fw_attr_add()`).

  Final shape: `ctron.tmpfiles.conf` holds the node list (`z` lines: cpufreq
  ceilings + EPP, boost, platform profile, six asus-nb-wmi attributes,
  armoury PPT `current_value`, battery threshold). `99-ctron.rules` grants
  the fan-curve hwmon's own 34 files with `find`/`chgrp`/`chmod` (per
  device: the sibling hwmon `asus` carries `pwmN_enable` with another
  meaning) and starts a one-shot `systemd-run --on-active=1s` that re-runs
  the tmpfiles file once the driver is done. The keyboard backlight is left
  alone on purpose (OpenRGB's rule opens it to everyone where installed).
  The group is one `ENV{CTRON_GROUP}="ctron"` line.
- **`contrib/ctron-ppt`, `sudoers.ctron.example`, `ctron.desktop`,
  `PKGBUILD`:** the 4.3 wrapper as a file, stricter than the snippet; the
  4.2 ruleset to copy through `visudo`; a launcher entry that `make
  install` deliberately does not place (a hand-edited
  `~/.local/share/applications/ctron.desktop` must survive); an Arch
  PKGBUILD with the unit tests as `check()`, the entry, the two optional
  units (pointed at `/usr/bin/ctron`) and the helpers under
  `/usr/share/doc/ctron/contrib`.
- **Smaller fixes:** `ctron --help` says `mode show <name>` /
  `delete <name>` (it said `<n>`; README block in step). `ctron-toggle`
  finds a packaged `ctron` on `PATH` when `~/.local/bin/ctron` is absent
  (the home copy still wins). `SECURITY.md` lost a stale note — `"no
  sudo"` gates every privileged path since `v0.10.0`, not only
  `ut_priv_write` — and README its stale sentence about PPT limits without
  BIOS values (`v0.13.0` refuses `--ppt off` there).
- **Verification:** `make` 0 warnings; `make test`; `make HARDEN=1 LTO=1`
  and `make CC=clang` 0 warnings with tests green; `clang --analyze` 0
  findings on all 23 units (the same command flags a planted bug); UBSan +
  LSan build through `CFLAGS`/`LDFLAGS` in the environment, tests and
  `--doctor` / `--status --json` / dry-runs clean; `make tuitest` all flows
  pass (exit 0); `make comptest` 3 × 61/61 (bash 5.3, zsh 5.9.2, fish
  4.9.3), each shell catching a planted mutation; `make check-version` and
  `make check-help`. Both install layouts staged through `DESTDIR` plus
  `uninstall` — which caught `install -s` being applied to the toggle
  script, fixed before any commit. `makepkg` from a local git source: 0
  warnings under the system flags, `check()` green, packaged files
  byte-identical to the tree. `udevadm verify` Success; tmpfiles dry-run on
  the live tree and real application on a scratch root including the
  `--prefix=` calls; the `find` expression matching exactly 34 files; the
  wrapper against a stand-in ryzenadj; the toggle with stubbed
  `pgrep`/`pkill` in three scenarios; `visudo -cf` parsed OK;
  `desktop-file-validate` clean. Each of the four commits before the
  release commit was exported and built on its own (`make`, `make test`
  and the checks that exist at that commit).
- **Not verified (also in `CHANGELOG.md`, `NEXT.md` 8–11, `SECURITY.md`
  4.6):** the udev rule's boot path (udev running `RUN`, the timer firing)
  needs root; `PKGBUILD`'s `git+https://…#tag=` source needs the pushed
  tag; `shellcheck` and `namcap` are not installed here; Nix is untouched
  beyond a comment (NixOS/Hyprland); the GitHub `hardware` label does not exist
  yet.
- **Found on the way, left open (`NEXT.md`):** `--dry-run` is ignored by
  `snapshot|fancurve delete` and `mode add|delete`; `--ppt on` with nothing
  saved is a silent no-op; `--tui` without a terminal exits 1 where the
  no-argument path exits 2; live resize and the stdin hang-up spin are
  still in `src/ui/ui.c`.
- **Release (`v0.14.0`):** bumped `VERSION`, the `README.md` badge,
  `flake.nix` and `contrib/PKGBUILD` in one commit with the `CHANGELOG.md`
  heading, updated `NEXT.md`/`REVIEW.md`, annotated tag `v0.14.0` (local;
  push is the user's).
- **Next:** **`v0.15.0`** — offline test shield (`CTRON_SYSFS_ROOT`,
  `tui_smoke.py --offline`), CI (`make check-version`, `make check-help`
  and `make comptest` are ready to run there), the `src/hw.c` and UI module
  split. Field first: the udev boot check after a reboot (`SECURITY.md`
  4.6) and the tag-sourced `makepkg`.

Signed: **GLM 5.4** — `v0.14.0` packaging release.

---

## Previous session — 2026-11-25 (`v0.13.0` release: Power `r` revert, honest PPT limits, same-boot memory & Boot snapshot)

**Antigravity / ASUS TUF A-series** — closed the `1 Power` revert gaps, added honest same-boot memory (`boot_id`) for write-only PPT and GPU clock lock without auto-writing on TUI open, and added optional `Boot snapshot` selection in `,` Preferences + `ctron --apply-startup`:

- **`1 Power` / `CORE LIMITS` / `3 Display & Light` revert & honest PPT (`panel_workspace.c`, `editor_corefreq.c`, `control.{h,c}`, `cmds.c`, `panel_profiles.c`, `ui_internal.h`):**
  - Added `pw_ppt_base()` and unified `pw_revert_all()` (`hw_refresh_live` + full Power + `CORE LIMITS` revert + toast/log), wired to `r` in both `1 Power` and inline `CORE LIMITS` (Snapshot Editor's `prof_in_cores` keeps `panel_profiles_cores_reload()`).
  - When no PPT has been applied since boot and kernel read-back is unknown, `pw_ppt_base()` returns `0/0/0` so startup and `r` show honest `--` (no fake `45/55/55 W` or highlighted `Q45` pill); stepping from `--` seeds `45/55/55` and displays `-- → 45 W ●`, `e` opens an empty input instead of `"0"`, and `r` reverts cleanly back to `--`.
  - `ctrl_ppt_limits()` now returns `bool` (`true` only when all three `asus-armoury` `max_value` attributes are readable from BIOS). When BIOS returns `ENODEV` (confirmed in live `7.3.1-1-cachyos` `asus-armoury.ko.zst` — `ASUS TUF A-series` is absent from its DMI table), `PPT limits` displays `-- (BIOS limits unavailable)` and both TUI (`PW_PPT_LIMITS`) and CLI (`--ppt off` / `--dry-run`) refuse instead of writing guessed `90/120/120 W`; `--doctor` / `--doctor --json` report `ppt limits` status.
  - Cleared `ctl_mode_pick` on revert, added `fmt_val_ppt()` showing `(set)` / `-- → N W ●`, fixed `PPT limits` `on → off → on` restoring baseline watts when BIOS limits exist, fixed missing `pw_recompute_dirty()` in `editor_corefreq_key()` (`Enter` exact and `a`/`A`), and added `lt_eff = 0` + `hw_refresh_live` + toast/log to `3 Display & Light` `r`.
- **Same-boot memory & `Boot snapshot` (`hw.h`, `control.c`, `settings.{h,c}`, `profile.{h,c}`, `panel_settings.c`, `ui.c`, `main.c`, `contrib/`):**
  - Added `hw->ppt_set_{valid,spl,sppt,fppt,off}` and `hw->gpu_clock_from_mem` on `hw_state_t` (updated only on `rc == 0` in `control.c` — zero worker/UI data race, never wiped by `hw_refresh_live()`, and never fabricating live `hw->ppt_spl` in `--status --json`).
  - Added `settings_boot_id()` (`/proc/sys/kernel/random/boot_id`), `g_prefs.startup_snapshot` (default `""` = `off`, strict path-traversal rejection in `settings_set_startup_snapshot()`), atomic `settings_on_snapshot_renamed()` / `settings_on_snapshot_deleted()` hooks in `profile_rename()`/`profile_delete()`, and `if (hw->cpu_mhz_limit <= 0)` guard in `settings_load()` (plus removed duplicate `settings_load()` in `ui_run()`).
  - Added `Boot snapshot` row in `,` Preferences (`off` + reloaded `.ctr` list + `(missing!)` indicator, persisted immediately), `settings_save()` in `finalize_apply()` / CLI `snapshot apply` / `--mode` / `fancurve apply`, `ctron --apply-startup [--dry-run]`, `--doctor` / `--doctor --json` reporting, `contrib/ctron-startup.service` (`--user`), and `contrib/ctron-resume@.service` (system).
- **Verification:** `make clean && make HARDEN=1 && make test` and standard `make clean && make && make test` 0 warnings (including `check_boot_memory_and_startup_snap()` and BIOS-unavailable `ppt off` checks in `tests/test_core.c`); UBSan clean; `clang --analyze` 0 findings on all modified C files; `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `--doctor` / `--doctor --json` valid JSON; `README.md` `--help` block byte-identical; `make tuitest` **15/15 flows (65/65 assertions) PASS** (exit 0, including clean-boot unset PPT `--` + BIOS refusal + same-boot `(set)` + `Boot snapshot`).

- **Release (`v0.13.0`):** bumped `VERSION` (`src/main.c`, `README.md`, `flake.nix`) to `0.13.0`, cut `CHANGELOG.md` `[0.13.0] — 2026-11-25`, shifted Packaging/`udev` to `v0.14.0` and Offline CI/Modular cleanup to `v0.15.0` in `NEXT.md`/`REVIEW.md`, and created annotated tag `v0.13.0` (ready for user to push).
- **Next:** **`v0.14.0`** — Packaging, `udev` + `tmpfiles.d` privilege reduction, `man/ctron.1`, shell completions (`bash`/`zsh`/`fish`), `CONTRIBUTING.md`.

Signed: **Antigravity** — `v0.13.0` release (Power `r` revert, honest PPT limits, same-boot memory & Boot snapshot).

---

## Previous session — 2026-11-25 (Fan curve subsystem overhaul & Saved Fan Curves in `4 Snapshots`)

**Antigravity / ASUS TUF A-series** — audited the entire fan curve subsystem end-to-end against live ASUS TUF A-series hardware (`/etc/asusd/fan_curves.ron` + `asus_custom_fan_curve` `hwmon11`), fixed 9 root-cause reliability/UX bugs, and added first-class **Saved Fan Curves** (`~/.config/ctron/fan_curves/*.fc`) with a split `4 Snapshots` workspace:

- **Live diagnosis & fan curve fixes (`fan.{h,c}`, `control.c`, `hw.c`, `editor_fan.c`):**
  - Live read of the host showed the `Performance` GPU curve stuck at `temp: 61..68`, `pwm: 53..53` (~20% / 2800 RPM) from cascading editor + `asusctl` bugs:
    1. `asusctl 6.5.0` exits `0` even when printing `[ERROR asusctl]` (`< 8` points, D-Bus error); `ctrl_fan_write()` now expands curves to 8 points (`fan_to_hw8()`), refreshes live `platform_profile`, checks `asusctl` stdout/stderr via `asusctl_exec_ok()`, avoids overwriting stored RON points when a fan is set to factory auto (`pwmN_enable = 2`), bails on the first denied sysfs node instead of 34 doomed `sudo -n` spawns, and **verifies `pwm{1,2}_enable` + all 16 hwmon points on read-back** (`FAN_W_VERIFY_FAIL` returns `-1`).
    2. `fan_preset_get()` previously read `/etc/asusd/fan_curves.ron` before `fan_preset_builtin()`, so user writes overwrote the `Quiet`/`Balanced`/`Performance` presets; it now always returns uncorrupted built-in OEM reference curves (`FAN_PSRC_BUILTIN`), and `ctrl_fan_preset("stock")` genuinely sets `fan_cpu_on = fan_gpu_on = false` (EC auto).
    3. `fan_enforce_from()` / `fan_normalize()` now cascade colliding left/right neighbours outward without reordering nudged point indices (eliminating left-nudge freeze on tightly packed points), enforce monotonic non-decreasing PWM (`0..255`), and keep a 2-point minimum floor in `fan_del_point()`.
    4. Fixed `editor_fan.c` `+`/`a` duplicating `fe_x` at `T+1` (now auto-places in widest temperature gap), auto-staged `fan_*_on = true` when editing points, implemented `r` (`Revert` to live EC), preserved staged enable flags across `hw_refresh_live()`, tracked external `Fn+F5` profile + `pwm{1,2}_enable` transitions in `hw_refresh_fast()`, and added `%` axis/chip/input support.
- **Saved Fan Curves & split `4 Snapshots` pane (`profile.{h,c}`, `settings.{h,c}`, `panel_profiles.c`, `editor_fan.c`, `cmds.c`, `main.c`, `ui.c`):**
  - Added `fcurve_meta_t` & `fcurve_*` CRUD/diff/dry-run (`~/.config/ctron/fan_curves/<name>.fc`, `group/name` subdirectories, `# saved:` / `# note:`, selective CPU/GPU `— (skip)` or `off (factory auto)`).
  - Split the left pane of `4 Snapshots` into top `SNAPSHOTS` and bottom `FAN CURVES` (`f` or click switches focus). Saved fan curves support `Enter` apply (`APPLY_FAN_CURVE` worker), `s`/`n` save (also `s` inside `2 Fans`), `r` rename, `c` note, `uu` live overwrite, `dd` delete, and `e` 18-row interactive **Fan Curve Inspector & Editor** (`h`/`l` PWM, `<`/`>` °C, `e` exact `<temp> <pwm|pct%>`, `x` skip, `f` live, `m` OEM ref, `o` open in `2 Fans` graph, `w`/`Enter` save).
  - Selectable inside `EDIT SNAPSHOT` on `CPU fan curve` / `GPU fan curve` (`h`/`l` cycles OEM presets + saved curves, `a` applies to both CPU + GPU, `e` accepts curve name or CSV), inside `2 Fans` → `m` (`FAN PRESETS & SAVED CURVES`), and via CLI (`--fan <curve>`, `ctron fancurve list|apply [--dry-run]|diff|export|delete <name>`).
- **Verification:** `make clean && make HARDEN=1 && make test` and standard `make && make test` 0 warnings (including `check_fcurves_and_fan_fixes()` in `tests/test_core.c`); UBSan (`-fsanitize=undefined -fno-sanitize-recover=all`) clean; `clang --analyze` 0 findings across all 10 modified C files; `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `make tuitest` **14/14 flows (57/57 assertions) PASS** (exit 0).

Signed: **Antigravity** — fan curve subsystem overhaul & Saved Fan Curves.

---

## Previous session — 2026-11-25 (Snapshot Editor: PPT row edits watts by hand)

**GLM 5.4 / ASUS TUF A-series** — user follow-up on the widened snapshot
scope: the `PPT (SPL/SPPT/FPPT)` row stepped only through the
Q45/B60/P80/off presets, so hand-entered watts were one `h`/`l` away from
being replaced wholesale (a typed `50,60,70` snapped to B60/P80).

- **`step_field()` SF_PPT (`panel_profiles.c`):** preset cycling replaced
  with exactly `1 Power`'s stepping — all three limits ±5 W per press,
  clamped into `ctrl_ppt_limits()` windows, ordering kept by
  `ctrl_ppt_order()`; entering from `off`/omitted starts at the live
  values (seeded already) or `60/75/75`. `e` remains the manual path
  (`SPL,SPPT,FPPT`, one value = all three, `off`); `Q45`/`B60`/`P80` still
  parse as typing shortcuts, they just no longer own the stepping. Hint
  texts now lead with the watts format.
- **Verified:** 0 warnings, unit tests green; `make tuitest` all flows
  pass with a new step in `flow_snapshots` (type `62,77,77`, press `l` →
  `67/82/82`, save → `\nppt = 67,82,82\n` in the `.ctr`); screenshot
  over a seeded `52,64,70` snapshot shows `57 / 69 / 75 W` after one `l`.
- Still `[Unreleased]`; version cut remains the user's call (see the
  2026-11-24 entry below).

Signed: **GLM 5.4** — snapshot PPT row manual watt stepping.

---

## Previous session — 2026-11-24 (Snapshot scope: keyboard colour, asusd profiles, per-core grid)

**GLM 5.4 / ASUS TUF A-series** — user asked to widen what `4 Snapshots`
can carry ("keyboard light modes, colours, per-core frequency limits, and
the like"). Three things landed, all on existing write doors (no new
privilege):

- **What the machine really offers, measured first (asusctl 6.5.0):**
  - asusd's TUF aura interface (`xyz.ljones.Aura` on
    `/xyz/ljones/aura/tuf`) reports `SupportedBasicModes = [0]`: this
    keyboard has **one effect, `static`** — only the colour changes.
  - `asusctl aura effect breathe …` is rejected with
    `org.freedesktop.DBus.Error.NotSupported` **and still exits 0**.
    ctron trusted that status and logged `aura: breathe … ok` while the
    LEDs never changed.
  - Only `static = 0` has a proven mode number (the daemon's file names
    it while the bus reports 0). The other effects' indices are not
    documented, so nothing maps them by position.

- **Keyboard colour (`hw.{h,c}`, `control.{h,c}`, `cmds.c`, `util.{h,c}`):**
  - New read layer: `hw_aura_dbus_parse()` / `hw_aura_modes_parse()` /
    `hw_aura_ron_parse()` (pure, tested against the exact daemon output),
    `hw_aura_read()` (D-Bus first, `/etc/asusd/aura_tuf.ron` when the
    daemon is down, nothing while daeboard is up — it owns the keyboard),
    `hw_aura_mode_label()` / `hw_aura_static_only()` /
    `hw_aura_effects_label()`.
  - `ctrl_set_aura_ex()` applies effect + hex and **fails unless the
    LEDs read back** in mode and colour (3 tries, 60 ms apart);
    `ctrl_set_aura()` / `ctrl_set_aura_hex()` are its two shapes.
    `ctrl_aura_supported()` is the pure verdict shared by `--dry-run` and
    the real write, so an unsupported effect is refused without touching
    asusctl. `aura = <effect> <hex>` no longer forces `static`.
  - `ut_ascii_ieq()`: `strcasecmp()` folds `I`/`i` differently under the
    TUI's `tr_TR`, so the colour name `Ice` never matched `"ice"`.
  - `--status` gained an `Aura` line, `--status --json` a
    `keyboard.aura` object, `--doctor` the interface and effect list.

- **Snapshot model (`profile.{h,c}`):** `profile_meta_t` carries `aura`
  (`"static 00ffff"`) and `asusd_ac` / `asusd_bat` → `.ctr` lines
  `aura = …` in `[light]`, `ac-profile = …` / `battery-profile = …` in
  `[perf]`. A non-static live effect is never captured (it could not be
  replayed honestly); `profile_aura_differs()` counts only a proven mode
  change or a colour change. New pure `profile_core_rule()` applies
  CPU-ceiling rules (`<mhz>`, `core <cpu-id> <mhz>` with the SMT sibling,
  `ccd <n> <mhz>`, `max`, `clear`, joined by `,`/`;`) all-or-nothing.

- **Snapshot Editor (`panel_profiles.c`, `editor_corefreq.c`, `ui.c`,
  `ui_internal.h`):** 12 → 15 fields (Keyboard colour, Asusd AC profile,
  Asusd battery profile). On the `CPU ceiling` row, `c` opens the CORE
  LIMITS grid **in snapshot mode**: same cells and keys, `x` drops a
  thread from the file, `r` undoes to the saved list, leaving folds the
  staged threads back into `prof_edit`. It writes through its own
  `prof_cf_staged[]` pool — the first version shared `cf_staged[]` and a
  screenshot caught the rail showing `Power ● / Edit: 1 pending` for a
  snapshot edit. `e` on that row takes the joined rules above.

- **`3 Display & Light` (`panel_workspace.c`):** colour rows start from
  the live keyboard (a custom colour shows as `#rrggbb (live)` until
  touched) and a static-only keyboard says so on the `Aura effect` row
  instead of cycling through 11 effects the hardware rejects.

- **Verification:** `make clean && make HARDEN=1 && make test` and the
  standard build 0 warnings; 81 new CHECKs in `check_snapshot_scope()`
  (parsers, normalise/split, `.ctr` round-trip, diff cases, every rule
  shape incl. atomic failure); UBSan + LSan builds clean for the tests
  and the live CLI; `clang --analyze` 0 findings on the 10 changed units;
  `nm -u` 0 `popen`/`pclose`/`system`; `make tuitest` **13/13 flows (52/52
  assertions) PASS** with the extended snapshot flow (grid open, CCD staged, rule saved as 16
  per-core lines, colour stepped). Live: `--aura static 00fffe` read back
  `00fffe`, restored to `00ffff`; `--aura breathe red` refused before and
  after `--dry-run` with the LEDs unchanged. `docs/tui-snap.png` re-shot
  (15 fields) against a seeded `CTRON_SHOT_CONFIG`.

- **Notes for the next session:**
  - Every snapshot exported from live hardware now carries
    `ac-profile` / `battery-profile` (whatever asusd currently enforces,
    `off` on this machine). Applying it re-asserts that value — a
    `busctl set-property` of the same value plus the read-back, no change
    to the active profile (`-1` takes the bus path only).
  - Not added on purpose: `nv-boost` / `nv-temp` (dropped from POWER by a
    user decision), `battery-oneshot` (an action, not a state), non-static
    AURA effects (no proven mode numbers). Listed under `NEXT.md`.
  - No version cut: this sits in `[Unreleased]`; `NEXT.md` still plans
    `v0.13.0` as the packaging release, so whether this ships as its own
    MINOR is the user's call.

Signed: **GLM 5.4** — snapshot scope widening, aura read layer + verified writes.

---

## Previous session — 2026-11-24 (GitHub visual refresh: README screenshots for Konsept C)

**GLM / ASUS TUF A-series** — the GitHub page still carried the pre-v0.12.0
Bento screenshots (`docs/tui-*.png` dated 2026-11-19) even though `origin/main`
was current through `d4fc51e`. Re-shot every README image against the shipped
Konsept C TUI:

- **Re-shot `docs/tui-{fan,power,telem}.png`** (views `2`/`1`/`5`, 160×50,
  `Native` theme): left rail + full-height workspace, inline `CORE LIMITS`
  pane inside `1 Power`, 8-section Telemetry grid with live numbers.
- **Added `docs/tui-snap.png`** (view `4`): two-pane snapshot list + 12-field
  inspector with a `Δ N` badge and `(live: …)` diffs. Seeded an isolated
  config with `ctron snapshot export` (stock / hand-edited `gaming` /
  `quiet/office` group entry) and added an opt-in `CTRON_SHOT_CONFIG=<dir>`
  env to `scripts/tui_screenshot.py` so future shots can run against a
  prepared config dir instead of an empty throwaway.
- **README:** embedded the snapshot image in the view-`4` paragraph and fixed
  `u u` → `uu` (matches code/CHANGELOG wording).
- **Follow-up (same session): duplicated device name fixed.** The ASUS TUF A-series
  firmware repeats the board name in DMI `product_name`
  (`ASUS TUF Gaming A-series MODEL_MODEL`), which ctron copied verbatim into
  the TUI header, `--status`/`--doctor`/`--json`, and `.ctr` `# device:`
  headers. New pure `hw_sanitize_model()` (`hw.c`/`hw.h`, declared next to
  `hw_cpu_list_parse`) collapses the repeated word-bounded trailing token;
  unit-tested in `check_model_sanitize()` (8 cases: space/underscore/whole-
  string dedupe + 5 unchanged negative cases). Also re-seeded the screenshot
  config so the `gaming` example snapshot is technically sane (user caught
  the old one: 80 W CPU PPT **and** a GPU clock clamp is contradictory) —
  now `ppt = 45,55,65`, no `gpu-clock` lock, note "GPU left at stock clocks".
  All 4 PNGs re-shot again and re-verified visually (single `ASUS TUF A-series`
  everywhere, `1 Power` inline CORE LIMITS, 8-section Telemetry, Snapshots
  PPT 45/55/65 with no GPU lock row).
- **Verified:** real `--help` byte-identical to the README flag block,
  `--version` 0.12.0 = README badge, all 4 image refs resolve, each PNG
  visually inspected (Konsept C rail + workspace confirmed), script
  `py_compile` OK, `make test` green (including the new model-sanitize
  cases), `make` 0 warnings, live `--status`/`--doctor` show the single
  `ASUS TUF A-series`.
- **Field note:** tags `v0.10.0`, `v0.11.0`, `v0.12.0` are still local-only —
  GitHub releases lag until they are pushed (user's call).

Signed: **GLM 5.3** — README + screenshot refresh for v0.12.0.

---

## Previous session — 2026-11-24 (Snapshot backend audit & two-pane interactive Snapshot Editor)

**Antigravity / ASUS TUF A-series** — audited the entire `.ctr` snapshot
pipeline (`src/profile.{h,c}`, `src/main.c`, `src/ui/ui.c`,
`src/ui/panel_profiles.c`), fixed 6 backend bugs, and replaced the black-box
Snapshot list with a two-pane Konsept C **Snapshot List + Live Inspector &
12-Field Interactive Editor**:

- **Snapshot backend fixes (`src/profile.{h,c}`, `src/main.c`, `src/ui/ui.c`):**
  1. **Stale TUI exports fixed:** entering `4 Snapshots`, opening `s`/`n`,
     saving, and `uu` overwriting now run `hw_refresh_live()` first so fields
     outside `hw_refresh_fast()` (`bat_limit`, `panel_od`, `cpu_boost`, `epp`,
     `hz_cur`, `ppt_*`) are never exported stale.
  2. **Unconditional fan clobber fixed:** `profile_import()` now initializes
     `fan_cpu_on`/`fan_gpu_on` to `-1` (omitted) and `has_curves = false`;
     `APPLY_SNAPSHOT` and `ctron snapshot apply` only call `ctrl_fan_write()`
     when `hw->fan_staged` is set by curve lines, and check `ctrl_fan_write()`'s
     return value instead of ignoring EC write failures.
  3. **Post-apply sync fixed:** `APPLY_SNAPSHOT` now runs `hw_refresh_live(hw)`
     at worker completion, and `finalize_apply()` runs `cf_reset_staging()` +
     `panel_profiles_reload()` so live diffs and Power/System/Core views update
     immediately.
  4. **Per-core & `ppt = off` diff + round-trip:** `profile_meta_t` now tracks
     `core_ids[]`/`core_mhz[]` and `ppt_off`, `profile_meta_diff()` detects
     `"cores"` and `"ppt"` (`off`) diffs, `profile_export()` preserves `# note:`
     when overwriting an existing snapshot, `profile_import()` skips redundant
     `gpu-clock = reset` when `gpu_clock_lock == 0`, and `profile_delete()` /
     `profile_rename()` remove empty 1-level group subdirectories.
- **Two-pane Snapshot Inspector & Interactive Editor (`src/ui/panel_profiles.c`):**
  - Left pane caches `s_meta[MAX_PROFILES]` on reload (zero per-frame disk I/O)
    and displays `≡ live` / `Δ N` badges per snapshot; `uu` double-confirms
    overwriting the selected snapshot from fresh live hardware.
  - Right pane shows all 12 `.ctr` fields alongside `(live: ...)` diffs; `e`/`l`
    or clicking any field enters edit mode (`h`/`l` step, `e` exact input, `x`
    toggles `— (skip)` for selective/partial snapshots via `profile_save_meta()`,
    `f` captures live fan curves or per-core caps, `w`/`Enter` saves).
- **Bonus bug caught by PTY smoke (`src/ui/editor_corefreq.c`):** untouched
  cores in inline `CORE LIMITS` now keep `cf_staged[id] == 0` and read live
  ceilings via `cf_eff(id)` instead of seeding on draw, preventing firmware
  thermal ceiling oscillation from triggering phantom per-core writes on `w`.
- **Verification:** `make clean && make HARDEN=1 && make test` and standard
  `make && make test` 0 warnings (including new unit tests in `check_snapshots`
  for selective `profile_save_meta`, fanless import, note-preserving overwrite,
  per-core/`ppt=off` diff, and empty group dir cleanup); UBSan + LSan clean;
  `clang --analyze` 0 findings on `profile.c`, `main.c`, `ui.c`,
  `panel_profiles.c`, `editor_corefreq.c`; `make tuitest` **13/13 flows (48/48
  assertions) PASS** (exit 0).

Signed: **Antigravity** — Snapshot backend fixes & interactive Snapshot Editor.

---

## Previous session — 2026-11-24 (`v0.12.0` Konsept C TUI redesign & unified keymap)

**Antigravity / ASUS TUF A-series** — dropped the `v1.0` milestone (`dde0ceb`),
designed interactive TUI concepts with the user, and implemented, verified, and
released **`v0.12.0`** (`REVIEW.md §3.6`) with **Konsept C (Left Rail + Full
Workspace)**, `5 Telemetry` as a first-class view, and configurable
`startup_view`:

- **`7baf997` (Konsept C TUI redesign, native themes, `startup_view`, unified keymap):**
  - Deleted duplicate `src/ui/panel_controls.c` and `src/ui/panel_telemetry.c`
    (net `-155` LOC overall). Replaced the 4-box neon Bento screen with thin
    top live summary header, slim 22-col left rail (`VIEWS 1–5` + compact `LIVE`
    metrics, auto-collapsing to inline top tabs below 96 cols), full-height
    workspace (`1 Power`, `2 Fans`, `3 Display & Light`, `4 Snapshots`,
    `5 Telemetry`), and unified 2-row status/progress/log + contextual keybar.
  - Added 5 restrained terminal-native palettes (`Native` default-bg transparent,
    `Slate`, `Gruvbox`, `Mono` default-bg, `Light`), unified `ui_ch()` channel
    helper (respects `default_bg` outside modals and solid `pal->bg` inside
    single-line `ui_window` modals), and full-width `ui_row()` selection bars.
  - Added `startup_view` (`0..4`) to `settings.{h,c}` (persisted in
    `settings.ini`, unit-tested in `check_settings_roundtrip()`, legacy layout
    keys tolerated silently), integrated `Quick mode` into `1 Power`, unified
    Display/Battery/Lighting + `ctrl_battery_oneshot()` into `3 Display & Light`
    (`APPLY_SYSTEM` worker), and mounted `panel_telem_full.c` directly in
    `rc_ws` as View `5`.
  - Unified keymap: `1`–`5` / `Tab` / `Shift+Tab` switch views, `t` toggles
    Telemetry, `Esc` strictly backs out / closes modals (never opens Settings),
    `,` opens Preferences, `L` Event Log, `?` floating Help modal, `e` edits
    exact values everywhere, `w`/`r` apply/revert staged edits. Also fixed
    `editor_fan_act()` leaving `fe_input` active on non-field button clicks.
- **`76f01dd` (TUI smoke suite updated for Konsept C):**
  - Rewrote `scripts/tui_smoke.py` covering 13 interactive flows (43/43
    assertions passing inside sandbox, exit 0), including `Esc` silent on main
    screen, `,` Preferences + `startup_view=4` direct boot into Telemetry,
    `1..5`/`Tab`, Power/System/Fan staging & presets, Fan clicks, Telemetry
    workspace + `1..8` detail jumps + reset/since, Snapshots cursor rename +
    double-`d` confirm, `L` Log + `?` Help, and 80-col rail auto-collapse.
- **Inline `CORE LIMITS` in `1 Power` (follow-up):** replaced the popup modal
  (`cf_overlay`) with an inline pane right inside `1 Power` (side-by-side when
  `rc_ws.w >= 89`, stacked when tall, compact swap on tiny terminals); `c` or
  clicking any core cell focuses it and `Esc`/`c` returns focus to Power rows.
- **Verification:** `make clean && make HARDEN=1 && make test` and standard
  `make clean && make && make test` 0 warnings; UBSan + LSan clean;
  `clang --analyze` 0 findings on all 9 modified C files; `nm -u build/ctron`
  0 `popen`/`pclose`/`system` symbols; `make tuitest` **13/13 flows (43/43
  assertions) PASS** (exit 0).
- **Release:** bumped `VERSION` (`src/main.c`, `README.md`, `flake.nix`) to
  `0.12.0`, synced `README.md`, `AGENTS.md`, `CHANGELOG.md`, `NEXT.md`,
  `REVIEW.md`, tagged `v0.12.0` (local commits & tag ready for user to push).
- **Next:** **`v0.13.0`** — Packaging, `udev` privilege reduction & desktop/CLI
  artifacts (`Makefile` `PREFIX`/`DESTDIR` + single `VERSION` +
  `make check-version`, `contrib/` `99-ctron.rules` + `ctron.tmpfiles.conf` +
  `ctron-ppt` + `sudoers` + `.desktop` + `PKGBUILD`, `man/ctron.1`, shell
  completions, `CONTRIBUTING.md`).

Signed: **Antigravity** — `v0.12.0` Konsept C TUI redesign & release.

---

## Previous session — 2026-11-24 (`v0.11.0` UX, CLI & zero-shell release)

**Antigravity / ASUS TUF A-series** — implemented, verified, and released
**`v0.11.0`** covering `REVIEW.md §2.1` and `§3.1–3.5` across 3 focused
commits plus release bump:

- **`143d2f7` (Paket 2A — Zero `/bin/sh` & zero `popen()`, `AUDIT.md C6` → `[x]`):**
  added pure-C `ut_find_in_path()` (`stat S_ISREG + X_OK`, zero fork/shell),
  rewrote `ut_have_cmd()` and `nvidia_smi_bin()`, migrated all 17 remaining
  `asusctl`/`busctl` calls (`control.c` ×13, `hw.c` ×4) to `ut_exec_argv*`,
  deleted `ut_exec` / `ut_exec_raw`, synced `SECURITY.md §2.2`, and verified
  zero `popen`/`pclose`/`system` symbols via `nm -u build/ctron`.
- **`e77622f` (Paket 2B — JSON/dry-run/diff CLI, exit code 3, `.ctr` scope):**
  added zero-dep `--status --json` and `--doctor --json` (unknown values emit
  JSON `null`), `cmd_validate()` / `mode_dry_run()` / `profile_dry_run()` and
  `--dry-run` across `--mode`, `snapshot apply`, and hardware flags,
  `snapshot diff <name>` (fixing missing `hw_refresh_live()` in `snapshot export`),
  `ut_priv_denied` sticky flag with exit code `3` (`0/1/2/3` contract in `--help`),
  and extended `.ctr` export/parse/diff/capture-line with `panel-od`, `cpu-boost`,
  `gpu-clock` (only `> 0`), and `ppt` (only all 3 `> 0`).
- **`2241130` (Paket 2C — Cursor `tinput_t`, `L` event log overlay, double-`d`, honest POWER):**
  extracted pure `src/tinput.{h,c}` (`Left`/`Right`, `Home`/`End`, `Del`,
  `Ctrl+A/E/K/U/W`, `|` mid / `_` end cursor rendering across all 6 UI inputs,
  notcurses Ctrl chord normalization in `dispatch_key()`, unit-tested in
  `check_tinput()`); added floating `EVENT LOG` overlay (`L` globally, `l` in
  LIVE, or click LIVE log row, 24 entries newest-first, red error highlight,
  `j`/`k`/`g`/`G` scroll); added double-`d` delete confirmation on snapshots
  and modes; guarded unsupported `asusd_ac`/`asusd_bat == -2` rows in
  `pw_nudge_row()` and displayed `-- (asusd absent)`.
- **Verification:** `make` & `make HARDEN=1` 0 warnings; `make test` +
  UBSan/LSan clean; `clang --analyze` 0 findings on all modified units;
  `nm -u build/ctron` 0 `popen`/`pclose`/`system` symbols; `python3 -m json.tool`
  validated live `--status --json` and `--doctor --json`; `make tuitest`
  13/14 flows (50/51 assertions, including mid-string cursor rename, double-`d`
  delete, and `flow_log_overlay`) pass in sandbox (only `mode_drift` requires
  host D-Bus/`asusctl`).
- **Release:** bumped `VERSION` (`src/main.c`, `README.md`, `flake.nix`) to
  `0.11.0`, synced `README.md` CLI help & TUI table, updated `CHANGELOG.md`/
  `NEXT.md`/`REVIEW.md`, tagged `v0.11.0` (local commits & tag ready for user
  to push).
- **Next (updated 2026-11-24):** `v1.0` milestone dropped (`0.x` continuous
  releases). Next up is **`v0.12.0` — TUI redesign & keymap overhaul**
  (`REVIEW.md §3.6`: replace the 4-box neon/faux-button "AI slop" layout with
  a clean terminal-native tab/workspace/unified-keybar TUI, `ESC` = back/cancel
  only, flat `1..N`/`Tab` navigation, conflict-free keymap), followed by
  **`v0.13.0`** (Packaging + `udev`/`tmpfiles` + `man`/completions) and
  **`v0.14.0`** (`CTRON_SYSFS_ROOT` + `--offline` smoke + CI + module split).

Signed: **Antigravity** — `v0.11.0` UX, CLI & zero-shell release.

---

## Previous session — 2026-11-23 (`v0.10.0` P0 accuracy & honesty release)

**Antigravity / ASUS TUF A-series** — committed the 2026-11-23 documentation
streamlining (`9072975`), then implemented, verified, and released **`v0.10.0`**
closing all 11 P0 findings from `REVIEW.md §1` plus `cpufreq_write_all`
direct-first across 4 focused commits:

- **`8a70b77` (Paket 1A — Honest reads, `AUDIT.md D5` → `[x]`):**
  `wifi_level_dbm` sentinel `0` + `detail_net` inverted check; `pp_dpm_sclk`
  and `/proc/pressure/*` `ut_read_file_all()` + case-insensitive `MHz` parser
  (live-proven `--status`: `iGPU busy : 0 % · sclk DPM 2/3 @ 600 MHz`);
  stopped fan `0 RPM` (`>= 0`); `nv_boost`/`nv_temp` `-1` sentinel + missing
  `hw_init()` sentinels; raw `-1`/`0` eliminated across `--status`, `--watch`,
  `panel_telem_full.c`, `panel_telemetry.c`.
- **`9d5caf9` (Paket 1B — Snapshots, CLI & privilege, `AUDIT.md E3, H4` → `[x]`):**
  per-core `.ctr` export (`freq = core <id> <mhz>`) + legacy `freq core ...`
  import compatibility + `freq_replay[HW_CPU_MAX + 1]` + `profile_meta_parse()`
  guard (round-trip tested); `PREF_NO_SUDO` enforced on all 4 privileged paths
  (`cpufreq_write_all` direct-first, `ppt_write`, `ctrl_gpu_clock_lock`/`reset`,
  `db_start`/`db_install`, tested via `check_no_sudo`); `--tui` singleton gate
  via shared `run_tui()` + UID-scoped `/tmp/ctron-tui-<uid>.pid` (tested +
  `SECURITY.md §2.3` synced); failed CLI skips `settings_save()`; snapshot
  save/rename matches sanitized name; per-core freq verify `±2 MHz`.
- **`b349b6c` (Paket 1C — Monotonic timers & draw-path I/O, `AUDIT.md A1, K4` → `[x]`):**
  unified `ut_mono_ms()` replacing 3 `time(NULL)` caches and 7+ duplicate
  `CLOCK_MONOTONIC` helpers; `profile_meta_summary()` eliminates per-frame
  disk opens in `panel_profiles.c`; fan presets modal caches preview per
  selection (zero per-frame `fan_ron_parse` `malloc`/`free`); `db_up_cached()`
  (100 ms ping cap, 2 s monotonic TTL) + cached `is_nixos()`.
- **`b1eabe3` (Paket 1D — SETTINGS, `editor_daeboard.c` & smoke, `AUDIT.md C1` → `[x]`):**
  SETTINGS `CLI SHORTCUTS` keyboard navigation (`Tab` + unified `j`/`k` walk,
  `Enter` apply) + MODE EDITOR arrow fix & dead-code removal;
  `editor_daeboard_close()` closing evdev `cap_fd` on all exits (`keypick`,
  ESC, outside-click `ui.c`, TUI shutdown), `EV_KEY` capability keyboard
  discovery, `ut_mkdir_p()` in `save_file()`, `ut_fgets_full()` in `load_file()`,
  fixed arrow/`x` branches and `Tab` → `focus == 2` (`ctron` row);
  `tui_smoke.py` `flow_telem_full` `CTRON_CONFIG`/`tmpcfg` cleanup.
- **Verification:** `make` + `make HARDEN=1` 0 warnings, `make test` + UBSan/LSan
  clean, `clang --analyze` 0 findings on all modified units, `--doctor` &
  `--status` live-verified, `make tuitest` 12/13 flows pass in sandbox (only
  `mode_drift` needs host D-Bus/asusctl). All `AUDIT.md` A–L items except `I2`
  (Hyprland tester field) are `[x]`.
- **Release:** bumped `VERSION` (`src/main.c`, `README.md`, `flake.nix`) to
  `0.10.0`, updated `CHANGELOG.md`/`NEXT.md`/`REVIEW.md`, tagged `v0.10.0`
  (local commits & tag ready for user to push).
- **Next:** start **`v0.11.0`** (`--json`, `snapshot diff`, `--dry-run`, exit
  codes, TUI LOG viewer, cursor `tinput_t`, double-`d` delete confirmation,
  `.ctr` scope completion, zero-shell `ut_find_in_path` + `ut_exec_argv`).

Signed: **Antigravity** — `v0.10.0` P0 closure & release.

---

## 2026-11-23 — `REVIEW.md` verification + full documentation audit & streamlining

**Antigravity / ASUS TUF A-series** — user asked to verify the newly
created `REVIEW.md` against the real codebase, then update `REVIEW.md`,
check all docs for accuracy, and simplify/streamline them. Docs-only
session; zero source files modified.

- **`REVIEW.md` verified claim-by-claim against source & live `--status`:**
  all 10 original P0 findings confirmed (1.3 `pp_dpm_sclk` live-proven:
  `./build/ctron --status` drops `· sclk DPM 2/3 @ 600 MHz` because `*` is
  on line 2). Updated `REVIEW.md` with verified catches and technical
  corrections:
  - **1.1 regression trap added:** changing export to `freq = core %d %d`
    without updating `profile_meta_parse` (`src/profile.c:493-522`) causes
    `atoi("core ...")` to overwrite `m->freq` with `0`.
  - **New P0 (1.11):** `PREF_NO_SUDO` (`ut_sudo_fallback_allowed()`) is
    bypassed in 4 privileged paths (`cpufreq_write_all`, `ppt_write`,
    `ctrl_gpu_clock_lock`/`reset`, `db_start`/`db_install`).
  - **2.2 technical correction:** `cpufreq_write_all` currently invokes
    `sudo -n tee` *before* direct `ut_write_file()`, and
    `/sys/firmware/acpi/platform_profile` + `cpufreq/boost` need
    `systemd-tmpfiles.d` alongside `udev` (`99-ctron.rules` +
    `ctron.tmpfiles.conf`).
  - Additional verified catches folded in: `hw_parse_pp_dpm` `MHz` vs
    kernel `Mhz`, `nv_boost`/`nv_temp` `0` vs `dash_if < 0`,
    `gpu_vram_used_mb` / partial-PPT raw `%d`, `editor_daeboard.c` dead
    arrow/`x` branches + unreachable `Tab` `focus == 2` + `ui.c:509` close
    hook, `fan_ron_parse` per-frame `malloc`/`free`, exact `ut_exec` counts
    (13 in `control.c` + 1 `popen`, 4 in `hw.c`), 7+ `CLOCK_MONOTONIC` ms
    copies, unused `telem_spark()` & `ACT_SET_MODE_*`, `tui_smoke.py`
    `flow_telem_full` `CTRON_CONFIG`/`tmpcfg` cleanup leak, `Makefile`
    `PREFIX ?= $(HOME)/.local` recommendation.
- **All repository documentation audited & streamlined (lossless archive):**
  - Moved historical `PLAN.md` & `PLANS.md` to `docs/history/`; archived
    2026-09/10 `HANDOFF.md` (2408 lines) to
    `docs/history/handoff-2026-09-10.md` and full detailed `CHANGELOG.md`
    (2862 lines, restoring 3 missing 2026-11-17 headings) to
    `docs/history/changelog-2026-09-11.md`.
  - Root `CHANGELOG.md` rewritten in release-level Keep a Changelog format;
    `NEXT.md` stripped of 15 already-closed `[BİTTİ]`/`[KAPANDI]` items so
    it holds only open work, version policy, parked list, and lessons.
  - Fixed real drift across active docs: **2 broken GitHub anchors** in
    `README.md` (`<a id="...">` added before `<details>`), `min_value`/
    `max_value`, synced parked list & doc table; **`AGENTS.md`** fixed
    stale `gpu_metrics`, `sparkline`, `kernel 7.2`, workspace view list,
    missing `settings.c`; **`SECURITY.md`** fixed stale `ctrl_ppt_*_cmd`
    names, contradictory Phase 1.2 note, honest current pidfile path;
    **`HARDWARE.md`** fixed stale `ctron-ppt` future-opt-in note (EN+TR),
    stale `v0.7.0` tag, typo `boştayla`; **`AUDIT.md`** removed duplicate
    `F4` entry, fixed typos, and honestly reopened `A1`/`C1`/`D5`/`E3`/
    `H4`/`K4` to `[~]` with `REVIEW.md` pointers.
- Next: commit doc cleanup (if user wants) and start **`v0.10.0`** (P0
  bug/honesty pass from `REVIEW.md` §1).

Signed: **Antigravity** — `REVIEW.md` verification & full doc audit/streamlining.

---

## 2026-11-20 — full codebase read + professionalization critique (`REVIEW.md`)

**Antigravity / ASUS TUF A-series** — full codebase read and initial
creation of `REVIEW.md` covering 10 code-verified P0 bugs, P1/P2
architecture/UX/packaging roadmap (`v0.10.0` → `v1.0.0`). Docs-only.

Signed: **Antigravity** — full codebase read, initial `REVIEW.md`.

---

## 2026-11-19 — file audit + README renewal

**GLM / ASUS TUF A-series** — verified zero empty files; verified every
`README.md` claim against code/binary; updated kernel support claim to
`7.2–7.3` (live re-verified on `7.3.1-cachyos`: 0 warnings, `make test`,
`make tuitest`, `--status`, `--doctor`; synced `HARDWARE.md` EN+TR);
re-shot `docs/tui-{fan,power,telem}.png` and verified pixel stats.

Signed: **GLM 5.3** — file audit, README/HARDWARE renewal, screenshots.

---

## 2026-11-17 — audit rounds A1–L3 (`AUDIT.md` born & processed)

**GLM / ASUS TUF A-series** — created `AUDIT.md` (categories A–L, ~50
items) and audited every category except `I2` (Hyprland tester field items):

- **Fixes landed (7):** `ut_fgets_full()` whole-line config parsing (A5);
  `profile_set_note` refuses non-round-trip rewrites (A5); `db_reload`
  clears `err` on entry (A6); `hw_parse_gpu_csv` upper-bound UB guards +
  `cpu_mhz_limit` bound (A7); freeze-frame `s_hw_frozen` draw copy during
  background apply (B2/BULGU 5); `ut_atomic_begin`/`commit` across all 6
  config writers (J1); persistence failure logging + `ut_log` `localtime_r`
  guard (L2/K4).
- **Hardenings & evidence:** `-k1` KILL escalation on all 4 `timeout`
  sites (C4); hostile-config + RON drift test battery (D2/D7); extreme
  resize live proof `20×6`/`30×40`/`300×80` (F3); 8-minute TUI RSS flat
  at `45588 KB` with 0 KB drift (G4); live CLI bad-input table (H1).
- Verified: 0 warnings, `make test`, full `make tuitest`, `clang --analyze`
  + UBSan + LSan clean.

Signed: **GLM 5.3** — audit rounds A–L, fixes, regression tests.
