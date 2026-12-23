# ctron — Agent Guidelines

Lightweight ASUS laptop control center for Linux. One C binary, one
dependency (notcurses). Verified live on **ASUS TUF A-series** laptops
(dual-CCD Ryzen + NVIDIA on Arch-based KDE Wayland, kernels 7.2–7.3
& 6.18-lts; and single-CCD Ryzen + NVIDIA on NixOS, Hyprland 0.55);
Intel Core / Core Ultra Phases A+B are implemented and hermetic
mock-verified (pending real Intel laptop §12 field check).

**Before doing anything, read `HANDOFF.md`** (latest session state) and
`CHANGELOG.md` (release-level changes; full engineering archive lives in
`docs/history/`). Open work is tracked in `NEXT.md` and `REVIEW.md`;
audit state lives in `AUDIT.md`. Append to `HANDOFF.md` (signed) and
`CHANGELOG.md` when you finish a session.

## What ctron is (v2)

- No-args `ctron` → fullscreen notcurses TUI in the current terminal.
- Any argument → headless CLI (`--status`, `--hz 60`, `--mode turbo`, ...);
  piped output never opens the TUI.
- Layout (Konsept C): thin top live summary header, slim 22-col left rail
  (`VIEWS` 1–5 + compact `LIVE` summary, auto-collapsing to inline top tabs
  below 96 cols), full-height right workspace (`1 Power`, `2 Fans`,
  `3 Display & Light`, `4 Snapshots`, `5 Telemetry`; startup tab selectable
  in `,` Preferences), and unified 2-row status/log + contextual keybar.
  Preferences (`,`), Event Log (`L`), Help (`?`), Fan Presets (`m`), and
  daeboard editor (`b`) run as clean single-line modals (`Esc` strictly backs
  out/closes); per-core limits (`c`) sit inline inside `1 Power`. `ui_layout()`
  in `src/ui/ui.c` is the only place that places regions.

## Architecture map

```
src/main.c     CLI parsing & subcommands; any arg = headless, none = TUI
               (version lives in VERSION and arrives via the Makefile);
               cli_status.c = --status/--doctor/--watch/--csv + JSON helpers
src/util.c     sysfs/exec/log/atomic-write helpers; ut_sys_path /
               ut_sys_unroot (CTRON_SYSFS_ROOT mock-root shield);
               ut_priv_write / ut_write_via_argv = the write doors (argv)
src/hw*.c      read layer split across five units (zero mutable statics):
               hw.c (init/live/paths/topology/cpufreq/fan), hw_parse.c
               (pure unit-tested sensor/telemetry parsers), hw_topo.c
               (CPU list, boost, hybrid core classification & v3 topology),
               hw_sensors.c (hw_refresh_fast, GPU/SMU/telemetry extras),
               hw_asusd.c (asusd D-Bus/RON: TUF aura & auto-profile)
src/control*.c write layer split across three units (asusctl -> direct sysfs
               -> sudo -n): control.c (platform/cpufreq/EPP/boost),
               control_power.c (PL1-3/SMU/RAPL/TCC/Tctl/nv/battery/panel-OD),
               control_periph.c (GPU clock lock, display Hz, kbd/aura, fans)
src/cmds.c     key/value command table shared by CLI, modes and .ctr profiles
src/fan.c      8-point fan curve model + asusd RON preset parser (unit-tested)
src/modes.c    user shortcut bundles (~/.config/ctron/modes.ini)
src/profile*.c .ctr snapshots & .fc saved fan curves split across three units:
               profile.c (export/validation/import), profile_meta.c
               (delete/rename/note/meta parse/live diff), profile_fcurve.c (.fc)
src/settings.c prefs + hardware persistence (~/.config/ctron/settings.ini)
src/telem.c    pure sample rings + window/since-reset stats (unit-tested)
src/daeboard.c optional LED daemon client (AF_UNIX seqpacket socket)
src/display/   compositor backends behind display_ops_t (kde done,
               hyprland handoff); add one = one file + registry line
src/ui/        Konsept C layout + modular views: ui.c (layout/chrome/loop),
               panel_workspace.c (router) + panel_power.c (1 Power) +
               panel_system.c (3 Display & Light); panel_profiles.c +
               panel_profiles_{edit,fcurve,draw}.c (4 Snapshots & .fc);
               panel_telem_full.c (SECTIONS[] registry/overview/poll) +
               panel_telem_{cpu,gpu,sys}.c (5 Telemetry detail pages);
               editor_corefreq.c = CORE LIMITS grid shared by 1 Power and
               4 Snapshots (through prof_cf_staged[])
tests/         make test (6 suites: test_core runner + fan, util_config,
               hw_parse, snapshots, sysfs_mock); scripts/tui_smoke.py =
               make tuitest (live) / make tuitest-offline (mock sysfs)
VERSION        the one place the version is written (make check-version)
man/           ctron(1): keep in step with --help and src/cmds.c
completions/   bash, zsh, fish; scripts/completion_test.py = make comptest
contrib/       PKGBUILD, launcher entry, privilege helpers (SECURITY.md 4.6)
```

## Hard-won rules (do not regress)

1. **LC_NUMERIC stays "C"** after `setlocale(LC_ALL, "")` in the TUI.
   On tr_TR, `strtod("59.87")` returns 59 and refresh lists corrupt
   (ghost 59/164 Hz, FAILED writes). Symptom seen 2026-09-21. Also keep
   ASCII key/value folding locale-independent (`ut_ascii_ieq` / ASCII
   helpers, never `toupper()` or `strcasecmp()` under `tr_TR` `LC_CTYPE`).
2. **No writes from poll loops.** Every write is a user action through
   `control.c`'s chain: asusctl → direct sysfs → `sudo -n` (clean error,
   never a prompt/hang).
3. **Honest reads.** Stale kernel cache (PPT `0`/`5`) prints `--`;
   never fabricate fallback data.
4. **Verify writes by reading back.** kscreen-doctor and Hyprland's
   `keyword monitor` both exit 0 without applying. kscreen-doctor needs
   **integer** refresh (`@60`, not `@60.00`). `asusctl aura effect` also
   exits 0 when asusd rejects an effect as unsupported, so aura writes are
   judged only by `hw_aura_read_live()`.
5. Quit key is `q`/`Q` only (not ESC — Kitty focus-out sends CSI).
6. **A new flag travels with all of its documentation, in one commit:**
   the `--help` line, the README flag block (byte-identical to the help
   output), `man/ctron.1` and the three completions. `make comptest`
   takes the flag list from the binary and fails when one is missing;
   `make check-help` fails when the README block drifts from the help.
7. **Build flags go through the environment, never on the make command
   line.** `make CFLAGS=...` replaces the flags the Makefile appends
   (`-std=c11 -Isrc -D_GNU_SOURCE`, notcurses); `CFLAGS=... make` keeps
   them. The version is passed outside `CFLAGS` for the same reason.
8. **Completions never run ctron.** `ctron mode list` and friends
   initialise the hardware layer (an nvidia-smi query, which can wake
   the GPU) and create files on a fresh machine (modes.ini, profiles/);
   the completions read the config directory directly instead.
9. **udev `GROUP=`/`MODE=` do not touch sysfs.** They apply to the
   `/dev` node only; a permission grant on sysfs is a `RUN` `chgrp`/
   `chmod` or a tmpfiles `z` line. The ASUS nodes also appear after
   `systemd-tmpfiles-setup` has run (measured on ASUS TUF A-series: 2.2 s vs
   5.1 s), hence the two-file design in `contrib/`.

## Build & verify

```bash
make            # must stay warning-free (-Wall -Wextra)
make test
./build/ctron --doctor     # capability report
./build/ctron --status     # live snapshot
make tuitest               # pty smoke test of the TUI (live machine)
make tuitest-offline       # hermetic offline TUI smoke test (mock sysfs)
make comptest              # shell completions (bash, zsh, fish)
make check-version         # VERSION == README badge == flake.nix == PKGBUILD == CHANGELOG
make check-help            # README flag block == ctron --help, byte for byte
make install               # ~/.local/bin/ctron (+ctron-toggle), man page, completions
```

`make install` is the user-local layout (it never writes a desktop
entry, so a hand-edited launcher survives); packaging passes
`PREFIX=/usr DESTDIR=... STRIP=0`. `make check-version` must pass
before a release commit. `CONTRIBUTING.md` lists the deeper checks
(`HARDEN=1 LTO=1`, clang, sanitizers).

TUI smoke test needs a real terminal or a pty that answers terminal
queries (DA/cursor/sync/OSC color). A plain pty with no responder hangs
inside `notcurses_init` — that is the test harness's fault, not ctron's.

## Scope decisions

- ASUS TUF + AMD Ryzen (live-verified) / Intel Core & Core Ultra (mock-verified)
  + NVIDIA; no device-plugin framework.
- Planned lean base branch: AMD-only without `5 Telemetry` for focused
  live-hardware verification & core iteration (see `REVIEW.md §4` and `NEXT.md`).
- Out of scope (parked): Waybar sync, MUX/dGPU switch,
  `throttle_thermal_policy` (overlaps platform profiles).
- Hyprland backend open items live in `README.md` ("Display backends" →
  Hyprland handoff state) and `NEXT.md`.
