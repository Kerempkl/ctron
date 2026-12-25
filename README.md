<div align="center">

# ctron

**Lightweight ASUS laptop control center for Linux.**

*One C11 binary · One dependency ([notcurses](https://github.com/dankamongmen/notcurses)) · No background daemon · Fullscreen TUI & headless CLI*

<p>
  <img alt="version" src="https://img.shields.io/badge/version-v0.18.3-0072c6?style=flat-square">
  <img alt="license" src="https://img.shields.io/badge/license-MIT-0072c6?style=flat-square">
  <img alt="language" src="https://img.shields.io/badge/language-C11-659ad2?style=flat-square">
  <img alt="dependency" src="https://img.shields.io/badge/dependency-notcurses%20only-2ea043?style=flat-square">
  <img alt="platform" src="https://img.shields.io/badge/platform-Linux%20%C2%B7%20ASUS%20TUF-555?style=flat-square">
  <img alt="cpu" src="https://img.shields.io/badge/cpu-AMD%20Ryzen%20%C2%B7%20Intel%20Core%20(unverified)-1f6feb?style=flat-square">
</p>

<p>
  <a href="#features">Features</a> ·
  <a href="#the-tui">TUI Tour</a> ·
  <a href="#build--install">Build &amp; Install</a> ·
  <a href="#cli-reference">CLI &amp; Automation</a> ·
  <a href="#privilege-model--hardware-notes">Privilege Model</a> ·
  <a href="#compatibility">Compatibility</a> ·
  <a href="#documentation">Docs</a>
</p>

</div>

---

**No arguments** opens the fullscreen terminal interface in your current terminal. **Any argument** runs headless: applies the command, verifies the result, prints output, and exits. Script- and SSH-friendly — piped output never opens the TUI.

> [!NOTE]
> **Intel CPU support is not yet verified on real hardware.** `ctron` is live-verified on **AMD Ryzen + NVIDIA** ASUS TUF laptops. Intel Core / Core Ultra support (`coretemp`, `intel_pstate`, hybrid `P`/`E`/`LP-E`, `intel-rapl`, `TCC Offset`, `i915`/`xe`) is implemented and tested only against hermetic sysfs mocks (`CTRON_SYSFS_ROOT`) — if you test on a physical Intel ASUS laptop, opening a *Hardware report* issue with `ctron --doctor` output is very welcome.

<p align="center">
  <img src="docs/tui-fan.png" alt="ctron TUI — interactive 8-point fan curve editor and live summary rail">
  <br>
  <sub><b>2 Fans</b> — dual 8-point CPU/GPU curve editor with live temperature cursor, monotonic normalization, and EC read-back verification.</sub>
</p>

## Why ctron?

Most laptop control centers run a persistent GUI/daemon stack or wrap shell pipelines around hardware tools. `ctron` is built around four strict invariants, enforced in code:

| Principle | How it is enforced |
| --- | --- |
| **Zero background writes** | Nothing is ever written on startup or from a poll loop. Every mutation is an explicit user action — in the TUI, values are staged first and only hit hardware on `w` / `Enter`. |
| **Verify by reading back** | Tools like `kscreen-doctor`, Hyprland's `keyword monitor`, `asusctl aura`, and EC fan writes can exit `0` without applying. `ctron` confirms writes against live hardware state. |
| **Honest telemetry** | Unavailable sensors or stale kernel caches (such as PPT returning `0` or `5`) render as `--`, never guessed or fabricated fallback numbers. |
| **Zero shell execution** | Zero `system()`, zero `popen()`, zero `/bin/sh -c`. Every external helper runs through direct `fork` + `execvp` `argv` vectors with hard timeouts. |

---

## Features

| Area | Capabilities |
| --- | --- |
| **Power & Clocks** | Platform profiles (`quiet` / `balanced` / `performance`), `asusd` AC & battery auto-profile takeover + `asusd.ron` EPP/PPT hook conflict diagnostics (`--doctor`), adapter type detection (`AC barrel` vs `USB-C PD`), CPU EPP (with automatic `amd-pstate-epp` / `intel_pstate` governor unlock), coupled `PL1 ≤ PL2 ≤ PL3` CPU power limits (`--pl Q45` / `B60` / `P80` or custom `PL1,PL2[,PL3]`) via `asus-armoury`, native `ryzen_smu` MP1 mailbox (with live `pm_table` read-back & `⚠drift` alerts when EC/BIOS resets a limit), `ryzenadj` fallback, or Intel `intel-rapl` powercap (MSR + MMIO dual-domain read-back & `thermald` check); CPU thermal ceiling (`--cpu-temp`: AMD `60–95 °C` `Tctl` or Intel mainline `TCC Offset` over `[max(50, TjMax - max_state)..TjMax]`); global & per-CPU boost (including `intel_pstate/no_turbo` and stale kernel `processor_thermal` `FREQ_QOS_MAX` latch recovery); all-thread, per-group (`CCD` / `P`·`E`·`LP-E` / `Zen`·`Zen-c`), and per-physical-core (`+SMT`) frequency ceilings; NVIDIA core-clock lock (`--gpu-clock`), dynamic boost (`--nv-boost`), and temp target (`--nv-temp`). |
| **Fans** | Interactive mouse + keyboard dual 8-point CPU/GPU fan curve graph (`%` and raw `0–255` PWM), live temperature indicator, 2D whole-curve shifting (`All: ON/OFF (v)` / right-drag / `Shift+arrows`), toggleable thermal safety floor (`Safe: ON/OFF (f)`, `(T − 70) × 1.2%` above 70 °C), automatic monotonic curve normalization, uncorrupted OEM presets + real BIOS/EC factory curve fetch (`pwmN_enable = 3`), reusable saved fan curves (`fan_curves/*.fc`), coupled EC custom on/off toggle, and EC write with full `hwmon` read-back verification. |
| **Display & Battery** | Compositor refresh-rate switching (`KDE Plasma Wayland` & `Hyprland`, read-back verified), panel overdrive (`panel_overdrive` / `panel_od`), battery charge limit (`20–100%`), one-shot charge-to-100% (`--battery-oneshot`), AC barrel vs USB-C PD charger detection (`charge_mode`). |
| **Lighting** | Keyboard backlight (`off` / `low` / `med` / `high`), direct TUF `kbd_rgb_mode` + `asusd` single-zone AURA effects, preset colors and custom 6-digit hex codes, TUF keyboard boot/awake/sleep LED power states (`--aura-power` / `kbd_rgb_state`), optional `daeboard` LED daemon start/stop/reload and interactive key-binds editor (`b`). |
| **Snapshots & Modes** | Hardware snapshots (`profiles/*.ctr`), saved fan curves (`fan_curves/*.fc`), and shortcut bundles (`modes.ini`). Supports `group/name` folders, `# note:` annotations, `# topo:` CPU topology fingerprints, partial/selective fields (`— (skip)`), live diff badges (`≡ live` / `Δ N`), strict pre-apply validation before touching hardware, `--dry-run` preview, and an optional **Boot snapshot** (`--apply-startup`). |
| **Telemetry** | Read-only 8-section live dashboard (CPU, GPU, iGPU, RAM, Storage, Network, Thermal, Power) with zone coloring, per-section detail pages (`now / min / avg / max` over rolling 60 s or since-reset, per-physical-core live util% & clock grid, PSI stalls, VRAM/pstate/throttle info, NVMe & RAM module temps, Wi-Fi signal, USB-C PD draw), plus headless `--status [--json]`, `--watch`, `--csv`, and `--doctor [--json]`. |
| **Terminal UX** | Responsive layout with a slim 22-col left navigation + live summary rail (auto-collapsing to inline top tabs below 96 columns), 5 themes (`Native` preserving terminal transparency, `Slate`, `Gruvbox`, `Mono`, `Light`), configurable startup view, mouse click support, instant flicker-free live resize, single-instance lock, and a 64-entry scrollable in-TUI Event Log (`L`, with `y` copy & `s` save). |

---

## The TUI

Launch `ctron` with no arguments to open the fullscreen interface. The top bar keeps live thermals, clocks, RPM, refresh rate, and battery visible at all times; the left rail switches between the five views (`1`–`5` or `Tab`) and tracks whether staged edits are `synced` or pending; the bottom bar shows contextual key hints and the latest action log.

### 1 · Power & Core Limits

Stage platform profile, `asusd` AC/battery auto-profiles, EPP preference, Quick mode, power-limit presets/watt ceilings (`PL1`/`PL2` on 2-limit platforms, `PL1`/`PL2`/`PL3` on AMD), GPU clock lock, CPU boost, aggregate CPU clock limit, and CPU thermal limit (AMD `Tctl` or Intel `TCC Offset`). Press `c` (or click a core) to focus the side-by-side **CORE LIMITS** grid — physical cores grouped by domain (`CCD1`/`CCD2`, `P-CORES`/`E-CORES`/`LP-E`, or `ZEN`/`ZEN-C`; editing one cell stages both SMT threads together, or select a group header to cap the whole group at once). Nothing writes until you press `w` or `Enter`; `r` reverts all staged changes to live hardware.

<p align="center">
  <img src="docs/tui-power.png" alt="ctron TUI — 1 Power view with inline group/per-core frequency limits grid">
  <br>
  <sub><b>1 Power</b> — staged power/clock controls alongside the inline group &amp; per-core frequency ceiling grid.</sub>
</p>

### 2 · Fans

Full-height interactive 8-point graph for both CPU and GPU curves (`c`/`g`). Step between points (`<`/`>`), nudge temperature/PWM (`h`/`l`/`j`/`k`, `J`/`K` for ±5%), type exact temperature or PWM/% (`e`/`p`), add or delete points (`+`/`-`), or drag/scroll directly on the graph canvas (`v` toggles `All: ON/OFF` for 2D whole-curve shifting; `f` toggles the `Safe: ON/OFF` thermal floor above 70 °C). Press `m` for the **Fan Presets** modal (OEM factory Quiet/Balanced/Performance references, live EC curve, `b` to fetch real BIOS/EC factory tables via `pwmN_enable = 3`, and all saved `.fc` curves), `s` to save the current curve as a reusable `.fc` preset, `o` to toggle custom mode on/off, and `w` to write and verify against `hwmon`.

### 3 · Display & Light

Brings display, battery, keyboard lighting, and optional LED-daemon controls into one staged view — nothing writes until you press `w` or `Enter`, and `r` reverts pending edits:

- **Display:** Switch panel refresh rate (`h`/`l` cycles the modes reported by KDE Plasma / Hyprland, verified by reading back) and toggle **Panel overdrive** (`panel_od`).
- **Battery:** Step the charge ceiling (`20–100%` in 5% steps or exact `e` input) and trigger a **one-shot charge to 100%** directly with `Enter` (`asusctl battery oneshot`).
- **Lighting:** Adjust keyboard backlight (`off` / `low` / `med` / `high`), select single-zone **AURA** effects (via direct TUF `kbd_rgb_mode` sysfs or `asusd`), cycle preset colors, type any 6-digit **Custom hex** color (`e`) with a live RGB swatch preview, and configure TUF **Kbd power** states (boot / awake / sleep LEDs via `kbd_rgb_state` or `asusctl aura power-tuf`).
- **daeboard (LED daemon):** Optional integration to start/stop the daemon (`Enter`), reload `~/.config/ctron/daeboard.binds`, or press `b` to open the interactive **daeboard key-binds editor**.

<p align="center">
  <img src="docs/tui-display.png" alt="ctron TUI — 3 Display & Light view with refresh rate, battery limit, AURA hex swatch, and daeboard controls">
  <br>
  <sub><b>3 Display &amp; Light</b> — compositor refresh rate, panel overdrive, battery ceiling &amp; one-shot, keyboard AURA with live hex preview swatch, and optional <code>daeboard</code> daemon controls.</sub>
</p>

### 4 · Snapshots & Saved Fan Curves

Splits the left pane into **Snapshots** (`profiles/*.ctr`) on top and **Saved Fan Curves** (`fan_curves/*.fc`) on the bottom (`f` or click switches lists; both support `group/name` folders and live diff badges `≡ live` / `Δ N`), paired with a live **Inspector & Interactive Editor** on the right.

- `Enter` applies immediately · `s`/`n` saves from live hardware · `uu` updates from live while keeping `# note:` · `r` renames · `c` edits the note · `dd` deletes.
- Press `e` to edit fields directly without touching live hardware: `h`/`l` steps values (on `CPU fan curve` / `GPU fan curve`, cycles OEM presets and every saved `.fc` curve; `a` copies to both fans), `e` enters exact values (`PL1,PL2[,PL3]` or `off` on Power limits; comma-joined ceiling rules like `3500, group ccd1 2800, core 8 3000` on CPU ceiling), `x` toggles `— (skip)` for partial snapshots, `f` captures live state, and `w`/`Enter` saves.
- On `CPU ceiling`, pressing `c` opens the **per-core grid in snapshot mode** — editing only what the `.ctr` file will replay, preserving `# topo:` and any foreign/unmapped rules (`✗`) unless explicitly dropped with `x`.
- Pressing `o` on a saved fan curve opens it directly in `2 Fans`.

<p align="center">
  <img src="docs/tui-snap.png" alt="ctron TUI — 4 Snapshots inspector and live diff badges">
  <br>
  <sub><b>4 Snapshots</b> — live diff badges (<code>≡ live</code> / <code>Δ N</code>), metadata notes, selective <code>— (skip)</code> fields, and interactive field editing.</sub>
</p>

### 5 · Telemetry (`t`)

Press `5` or `t` from anywhere (press `t` again to jump back) to open the **8-section read-only telemetry dashboard**: `CPU`, `GPU`, `iGPU`, `RAM`, `STORAGE`, `NET`, `THERMAL`, and `POWER`, all zone-colored in real time.

- Walk the grid with `h`/`j`/`k`/`l` and press `Enter` to open a section's **detail page** (`1`–`8` jump directly between sections, `h`/`l` step prev/next, `Esc` returns to the grid).
- Detail pages show `now / min / avg / max` tables alongside fresh hardware context (PL/EPP, per-core ceilings, GPU pstate/VRAM/throttle reasons, battery health, load 1/5/15 min, mount usage, Wi-Fi signal). The CPU detail page includes a live per-physical-core utilization & clock grid (SMT merged) plus `busiest` and `avg` series.
- Press `s` to toggle `MIN/AVG/MAX` between the rolling **60 s window** and **since last reset**; press `r` (or click `[r] reset stats`) to clear all counters.

<p align="center">
  <img src="docs/tui-telem.png" alt="ctron TUI — 5 Telemetry 8-section live hardware dashboard">
  <br>
  <sub><b>5 Telemetry</b> — read-only 8-section live overview with rolling stats, PSI pressure, iGPU/dGPU/NVMe/RAM sensors, and per-section detail pages.</sub>
</p>

### Keymap

| Scope | Keys | Action |
| --- | --- | --- |
| **Global** | `1`–`5` / `Tab` | Switch view (`Power` · `Fans` · `Display & Light` · `Snapshots` · `Telemetry`) |
| | `t` | Toggle Telemetry view (returns to previous view on second press) |
| | `,` | Open **Preferences & CLI Shortcuts** (`modes.ini`, startup view, Boot snapshot, theme, poll rate, write order) |
| | `L` / `?` | Open Event Log (`y` copy, `s` save, scroll, last 64 entries; or click bottom log) · Keymap Help overlay |
| | `Esc` | Strictly back / cancel / close overlay (never opens a menu or quits) |
| | `q` | Quit (asks twice when staged edits are pending) |
| **Power & Display/Light** | `j` / `k` · `h` / `l` | Select row · stage stepped value (nothing writes yet) |
| | `e` | Type exact value (watts, MHz, °C, battery %, 6-digit hex color) |
| | `w` / `Enter` · `r` | Apply all staged edits · revert staged edits to live hardware |
| | `c` / `b` | Focus inline **Core Limits** grid (`1 Power`) · **daeboard** binds editor (`3 Display & Light`) |
| **Core Limits** | `h`/`l` · `e` · `a`/`A` · `o` · `r` | Step ±100 MHz · exact MHz · apply to group / all cores · reset to max · undo |
| **Fans** | `c` / `g` *(+`d`)* · `<` / `>` | Switch CPU / GPU *(+ auto-detected MID 3rd fan)* curve · select curve point |
| | `h`/`l`/`j`/`k` (`J`/`K`) | Nudge selected point Temp / PWM (`J`/`K` ±5%) |
| | `e` / `p` · `+` / `-` · `v` · `f` · `i` | Exact Temp / PWM (or %) · add/remove point · whole-curve mode · safety floor · grid guides |
| | `m` · `s` · `yy` · `o` · `w` · `r` | Presets modal (`b` fetch BIOS EC) · save `.fc` curve · copy curve to other fan(s) · custom on/off · write to EC · revert |
| **Snapshots & Curves** | `f` · `Enter` · `e` | Toggle Snapshots / Saved Fan Curves list · apply · focus right-hand editor |
| | `s`/`n` · `uu` · `r` · `c` · `dd` | Save from live · overwrite keeping note · rename · edit note · delete |
| | `x` · `f` · `a` · `c` · `o` | *(In editor)* skip field · capture live · copy fan curve to both · snapshot Core Limits · open `.fc` in `2 Fans` |
| **Telemetry** | `h`/`j`/`k`/`l` · `Enter` | Navigate 8-section grid · open section detail (`1`–`8` jump inside detail) |
| | `s` · `r` | Flip 60 s rolling window vs since-reset · reset all stats |

> [!TIP]
> **Terminal-native themes & preferences (`,`):** The default `Native` theme leaves your terminal's own background and transparency intact. `Slate`, `Gruvbox`, `Mono`, and `Light` are available under `,` Preferences alongside your preferred **Startup view**, optional **Boot snapshot**, poll rate, write method (`asusctl first` / `sysfs first` / `no sudo`), and the inline `modes.ini` shortcut editor. Mouse clicking is supported across views (mouse under Hyprland is a known open item — see [Display backends](#display-backends-compositor-refresh-rate-control)).

---

## Build & install

### Build from source

Only a C11 compiler, GNU `make`, `pkg-config`, and `notcurses` are required:

```bash
# Arch / CachyOS
sudo pacman -S base-devel notcurses

# Fedora
sudo dnf install gcc make pkgconf notcurses-devel

# Debian / Ubuntu
sudo apt install build-essential pkg-config libnotcurses-dev

# Nix
nix-shell -p gcc pkg-config notcurses gnumake
```

Compile, test locally, and install to `~/.local`:

```bash
make
./build/ctron --doctor      # check what your machine supports
./build/ctron --status      # live hardware snapshot
make install
```

`make install` installs:
- `ctron` and `ctron-toggle` (see [KDE Armoury Crate M4 key](#kde-armoury-crate-m4-key)) → `~/.local/bin`
- `man ctron` (`ctron.1`) → `~/.local/share/man/man1`
- Shell completions for **bash**, **zsh**, and **fish** → `~/.local/share` *(zsh users need `~/.local/share/zsh/site-functions` in `fpath` before `compinit`)*

`make uninstall` removes exactly those files.

> [!NOTE]
> `make install` deliberately does **not** install a `.desktop` file so a hand-edited `~/.local/share/applications/ctron.desktop` is never overwritten. Copy `contrib/ctron.desktop` manually if you want an application-menu launcher.

### Packaging & hardened builds

```bash
# Distro packaging (staged tree, unstripped symbols for debug split)
make install PREFIX=/usr DESTDIR="$PWD/pkg" STRIP=0

# Hardened + LTO build (pass custom CFLAGS via environment, not make arguments)
make HARDEN=1 LTO=1
```

- **Arch Linux:** `contrib/PKGBUILD` builds from a release tag, runs `make test` in `check()`, and packages `ctron`, `ctron-toggle`, man page, completions, desktop entry, optional systemd units, and privilege helper templates under `/usr/share/doc/ctron/contrib`.
- **Nix / NixOS:** `flake.nix` builds the same `Makefile` (`nix build` / `nix develop`).

### Optional runtime helpers

External tools are **probed on `PATH`, never linked**. If one is absent, its rows simply disable cleanly without errors or side effects:

| Helper / Module | Used for |
| --- | --- |
| `asusctl` / `asusd` | Rootless platform profiles, AC/battery auto-profiles, battery oneshot, keyboard backlight & AURA |
| `ryzen_smu` *(kernel module)* | Native CPU PPT watt limits (`SPL`/`SPPT`/`FPPT`) & `--cpu-temp` (`Tctl`) via MP1 mailbox + live `pm_table` read-back |
| `ryzenadj` | Optional fallback for locked-PPT AMD laptops when `ryzen_smu` is not loaded |
| `nvidia-smi` | NVIDIA dGPU telemetry (temp, power, clock, util, VRAM, pstate) and `--gpu-clock` lock |
| `kscreen-doctor` / `hyprctl` | Display refresh-rate control on KDE Plasma Wayland / Hyprland |
| `daeboard` | Optional AF_UNIX LED daemon & key-binds integration |

### Optional boot & resume snapshot automation

`ctron` has no background daemon. If you want a **Boot snapshot** applied automatically on login or re-applied after suspend (helpful on laptops whose SMU watt limits or GPU clock locks reset on reboot/sleep):

1. Pick your snapshot under **`,` Preferences → Boot snapshot** (off by default).
2. Enable the optional oneshot units:

```bash
# Login / session start (user oneshot)
mkdir -p ~/.config/systemd/user
cp contrib/ctron-startup.service ~/.config/systemd/user/
systemctl --user daemon-reload
systemctl --user enable --now ctron-startup.service

# Post-suspend / resume (optional system oneshot — replace <user>)
sudo cp contrib/ctron-resume@.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable ctron-resume@<user>.service
```

---

## CLI reference

Every hardware flag can be combined on a single command line (applied in order), tested safely with `--dry-run`, or saved into `modes.ini` and `.ctr` snapshots.

### Everyday examples

```bash
# Diagnostics & live monitoring
ctron --doctor                     # capability & backend report (--json supported)
ctron --status                     # full live snapshot (--json supported)
ctron --watch                      # rolling one-line telemetry (Ctrl-C stops)
ctron --csv session.csv            # append telemetry rows to CSV (Ctrl-C stops)

# Power, thermal & clocks
ctron --profile balanced --epp balance_performance
ctron --pl Q45                     # quick presets: Q45 (45/55[/55]), B60 (60/75[/75]), P80 (80/80[/80])
ctron --pl 45,55,65 --dry-run      # validate custom PL1,PL2[,PL3] (W) without writing
ctron --cpu-temp 85                # CPU thermal ceiling (AMD 60..95 °C, Intel TCC; off = max)
ctron --freq group ccd1 3500       # cap a core group (ccd0/ccd1, zen/zenc, p/e/lpe, or 0..N; or: --freq core 4 5386)
ctron --gpu-clock 1400             # lock NVIDIA core clock (or: reset)

# Fans, display, battery & lighting
ctron --fan-curve cpu 40,60,80 80,140,220 --fan-write
ctron --fan cpu on                 # enable custom curve on CPU fan (or: stock/silent/cool/full)
ctron --hz 165                     # switch refresh rate (or: max)
ctron --battery 80                 # 20..100 % charge ceiling
ctron --battery-oneshot            # charge to 100 % once
ctron --kbd med --aura static ffa500 --aura-power 1,1,0

# Modes, snapshots & saved fan curves
ctron --mode turbo                 # apply a shortcut bundle from modes.ini
ctron snapshot export gaming       # capture current live state into profiles/gaming.ctr
ctron snapshot diff gaming         # compare snapshot against live hardware
ctron snapshot apply gaming --dry-run
ctron fancurve list                # list reusable saved curves (fan_curves/*.fc)
```

### Config files & formats (`~/.config/ctron/`)

| Path | Purpose |
| --- | --- |
| `settings.ini` | TUI preferences (`startup_view`, `startup_snapshot`, `theme`, `poll_ms`, `write_pref`) and same-boot (`boot_id`) remembered hardware state |
| `modes.ini` | Named CLI shortcut bundles (editable in TUI via **`,` → CLI SHORTCUTS** or `ctron mode add`) |
| `profiles/*.ctr` | Hardware snapshots (supports 1-level `group/name` subdirectories) |
| `fan_curves/*.fc` | Reusable saved CPU/GPU fan curves |
| `daeboard.binds` | Key bindings for the optional `daeboard` LED daemon |

<table>
<tr>
<th><code>modes.ini</code></th>
<th><code>profiles/gaming.ctr</code></th>
</tr>
<tr>
<td valign="top">

```ini
[turbo]
steps = profile performance, pl P80, fan cool, hz max

[silent]
steps = profile quiet, pl Q45, fan silent, hz 60
```

</td>
<td valign="top">

```ini
# ctron snapshot
# saved: 2026-12-04 22:10
# topo: 32t/16c/8+8
# note: quiet gaming ceiling on CCD 1
[perf]
profile = performance
epp = balance_performance
cpu-boost = on
freq = 5000
freq = group ccd1 3600
[power]
pl = 60,75,75
cpu-temp = 85
hz = 165
battery = 80
[light]
kbd = med
aura = static 00ffff
```

</td>
</tr>
</table>

<details>
<summary><b>Full flag list</b> (<code>ctron --help</code>)</summary>

```
Usage: ctron [flags] | ctron mode <sub> | ctron snapshot <sub> | ctron fancurve <sub>

No arguments opens the fullscreen TUI (needs a terminal).

Information:
  --status, -s [--json]   live hardware snapshot
  --watch, -w             rolling one-line telemetry (Ctrl-C stops)
  --csv <file>            append telemetry rows to a CSV (Ctrl-C stops)
  --doctor [--json]       capability report
  --help, -h              this help
  --version, -V           version

Modes, snapshots & fan curves:
  --mode <name> [--dry-run]   apply (or preview) a shortcut bundle
  --apply-startup [--dry-run] apply configured Boot snapshot (no-op if off)
  mode list|show <name>|add <name> <steps>|delete <name> [--dry-run]
  snapshot list   (alias: profile)
  snapshot apply|delete [--dry-run]|diff|export <name>
  fancurve list|apply|delete [--dry-run]|diff|export <name>

Hardware (key = value pairs, same as mode steps):
  --profile quiet|balanced|performance
  --ac-profile off|quiet|balanced|performance
  --battery-profile off|quiet|balanced|performance
  --epp power|balance_power|balance_performance|performance|default
  --freq <mhz>                 every thread
  --freq core <cpu-id> <mhz>   one physical core (+SMT sibling)
  --freq group <name|n> <mhz>  every thread in that core group
  --hz <rate|max>         display refresh (compositor backend)
  --battery <20..100>     charge limit
  --battery-oneshot       charge to full once
  --pl Q45|B60|P80|<pl1>,<pl2>[,<pl3>]|off|on
  --cpu-temp <C|off>      CPU thermal limit (AMD 60..95; Intel TCC)
  --nv-boost <5..25 W>    NVIDIA dynamic boost
  --nv-temp <75..87 C>    NVIDIA temp target
  --gpu-clock <mhz>|reset NVIDIA core-clock lock
  --panel-od on|off       panel overdrive
  --cpu-boost on|off      cpufreq boost
  --kbd off|low|med|high  keyboard backlight
  --follow            run ctron actions from daeboard binds
  --daeboard-start    start the daemon (sudo -n systemd-run)
  --daeboard-stop     ask the daemon to quit
  --daeboard-reload   recompile ~/.config/ctron/daeboard.binds
  --aura <effect> [color|hex]
  --aura-power <on|off|awake|b,a,s>  TUF keyboard boot/awake/sleep LEDs
  --fan stock|silent|cool|full|on|off|cpu|gpu|mid on|off|<curve>
  --fan-curve cpu|gpu|mid <temps> <pwms>
  --fan-write             write in-memory curve to the EC
  --dry-run               validate flags/mode/snapshot without writing

Config: ctron [--config-dir DIR]
Exit codes: 0 ok · 1 runtime/verify error · 2 usage error · 3 permission/sudo denied
```

</details>

<details>
<summary><b>Exit codes &amp; environment variables</b></summary>

**Exit codes**

| Code | Meaning |
| --- | --- |
| `0` | Success |
| `1` | Runtime or read-back verification error (unknown name, rejected value, or failed write) |
| `2` | Usage error (unknown flag, missing value, or TUI started without a terminal) |
| `3` | Permission / `sudo -n` denied (no passwordless rule, or `no sudo` preference enabled) |

**Environment variables**

| Variable | Effect |
| --- | --- |
| `CTRON_CONFIG` | Override config directory (also lifts the TUI single-instance lock for side-by-side testing) |
| `CTRON_SYSFS_ROOT` | Absolute path to a mock `/sys`+`/proc`+`/etc/asusd`+`/run/thermald` tree for hermetic offline testing (hard-disables `sudo -n`, evdev capture, and host daemons) |
| `DISPLAY_BACKEND` | Force a display backend (`kde` or `hyprland`) |
| `TERMINAL` | Terminal emulator used by `ctron-toggle` (default: `konsole`) |
| `DAEBOARD_BIN` / `DAEBOARD_SRC` | Override `daeboard` binary or installer source path |

</details>

---

## Privilege model & hardware notes

Every hardware write flows through one deterministic fallback chain — **never interactive, never blocking**:

```text
User action (TUI / CLI / mode / snapshot)
  └─▶ 1. asusctl        when installed & supported (no root needed)
  └─▶ 2. direct sysfs   when the node is writable by your user/group
  └─▶ 3. sudo -n        non-interactive passwordless sudo only (clean error on denial, never prompts)
```

### Least-privilege setup (recommended)

Instead of broad `sudo` rules, [SECURITY.md §4.6](SECURITY.md) provides a two-file group-permission setup (`contrib/ctron.tmpfiles.conf` + `contrib/99-ctron.rules`) that grants write access to **only** the sysfs nodes `ctron` touches, leaving `sudo -n` strictly for CPU watt/Tctl limits (`contrib/ctron-ppt`) and NVIDIA GPU clock locks (`nvidia-smi -lgc`). Ready-to-review templates live in `contrib/sudoers.ctron.example`.

### PPT, `ryzen_smu`, and volatile limits

- **Firmware-exposed PPT (`asus-armoury`):** Min/max windows are read directly from `asus-armoury` firmware attributes when exposed.
- **Locked-PPT AMD laptops (`asus-armoury` returning `ENODEV`):** `ctron` steps inside built-in safe windows (**PL1/SPL 15–120 W**, **PL2/SPPT 35–135 W**, **PL3/FPPT 35–150 W**) and refuses `--pl off` (`-- (BIOS limits unavailable)` since lifting limits requires BIOS maxima). Writes go **natively** through `/sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}` with live `pm_table` read-back verification (`±1 W` / `±1 °C`) when `ryzen_smu` is loaded, falling back to `ryzenadj` only when `ryzen_smu` is absent.
- **Same-boot memory:** SMU limits and GPU clock locks are volatile across reboots, suspends, and platform profile switches. Within the same `boot_id`, `ctron` remembers the last applied PPT, `Tctl`, and GPU clock lock and marks them `(set)` when live kernel read-back is unavailable.
- **Kernel cpufreq & EPP resilience:** `ctron` automatically unlocks `scaling_governor` from `performance` to `powersave` on `amd-pstate-epp` / `intel_pstate` before writing non-`performance` EPP values, reconciles global and per-policy `boost`, and clears stale kernel `processor_thermal` `FREQ_QOS_MAX` latches without overriding active passive throttling.

---

## Compatibility

Support is **row-by-row, not all-or-nothing** — missing interfaces disable cleanly or display `--` without breaking the rest of the app.

<sub>🟢 Verified / full support &nbsp;·&nbsp; 🟡 Partial / expected support &nbsp;·&nbsp; 🔴 Unsupported / unavailable</sub>

| Layer | 🟢 Supported / Verified | 🟡 Partial / Expected | 🔴 Unsupported |
| --- | --- | --- | --- |
| **Laptop** | ASUS TUF A-series *(AMD + NVIDIA)* | ASUS ROG / Zephyrus *(untested)* · Vivobook / Zenbook *(subset)* | Non-ASUS laptops *(no ASUS WMI stack)* |
| **OS / Kernel** | Linux — Arch / CachyOS, NixOS *(kernels `6.18-lts`, `7.2–7.3`)* | Fedora, Debian / Ubuntu, other Linux *(kernel ≥ 6.2)* | Windows · macOS · Linux ≲ 6.1 *(missing WMI/EPP nodes)* |
| **CPU** | AMD Ryzen *(`k10temp`, `amd-pstate-epp`, `ryzen_smu` / `ryzenadj`, dual-CCD & hybrid Zen/Zen-c)* | Intel Core & Core Ultra *(**unverified on real hardware** — Phase A+B implemented and mock-verified only: `coretemp` pkg+per-core+`TjMax`, `intel_pstate/no_turbo`, EPP, hybrid `P`/`E`/`LP-E`, 2-limit `asus-armoury` & `intel-rapl` MSR+MMIO + `thermald` check, opt-in `energy_uj`, mainline `TCC Offset`)* | Non-x86 / ARM *(no ASUS WMI or SMU)* |
| **GPU** | NVIDIA dGPU *(`nvidia-smi` + clock lock)* · AMD iGPU *(`amdgpu`)* | Intel iGPU *(`i915` / `xe` GT clock, mock-verified)* · iGPU-only *(NVIDIA rows greyed out cleanly)* | AMD / Intel dGPU clock & boost control |
| **Desktop / Hz** | KDE Plasma Wayland · Hyprland `0.55+` | GNOME · Sway / wlroots · X11 *(everything except Hz)* | GNOME / X11 / `wlr-randr` Hz switching |

For the full machine-by-machine matrix, kernel quirks, and sensor map, see [HARDWARE.md](HARDWARE.md) *(English + Türkçe)*.

---

## Integrations & internals

<a id="display-backends-compositor-refresh-rate-control"></a>
<details>
<summary><b>Display backends</b> (compositor refresh-rate control)</summary>

```c
typedef struct display_ops {
    const char *name;
    bool (*detect)(void);
    int  (*current_hz)(void);
    int  (*modes_hz)(int *out, int max);
    int  (*set_hz)(int hz);
} display_ops_t;
```

- `display_kde.c` — **complete**, verified on KDE Plasma (`kscreen-doctor`, integer `@Hz` with read-back).
- `display_hypr.c` — **Hyprland handoff** (see checklist below).
- Adding a backend = one file implementing `display_ops_t` + one entry in `src/display/display.c`. Force a backend with `DISPLAY_BACKEND=<name>`.

Hyprland handoff state:

- [x] detect via `HYPRLAND_INSTANCE_SIGNATURE` + `hyprctl monitors -j`
- [x] JSON is a **raw array** (no `"monitors"` wrapper, no `currentMode`); parse top-level `name` / `width` / `height` / `refreshRate` on the focused output. Verified on Hyprland **0.55.4** (NixOS, ASUS TUF A-series).
- [x] `availableModes` (`60` / `144` on the TUF panel)
- [x] `set_hz` via `hyprctl eval 'hl.monitor({...})'` (0.55 Lua parser; `keyword monitor` is a no-op). Position and scale copied from JSON. Fallback: legacy `hyprctl keyword monitor`.
- [ ] HDMI-A-1 / multi-monitor: only the focused output is changed.
- [ ] TUI mouse under Hyprland (v1 edge-tab history).

</details>

<a id="kde-armoury-crate-m4-key"></a>
<details>
<summary><b>KDE: Armoury Crate (M4) key</b></summary>

The TUF's M4 key emits `KEY_PROG3` → XKB `XF86Launch3`; KDE's shortcut picker shows it as **"Launch (3)"**. Bind `ctron` under **System Settings → Keyboard → Shortcuts → Add New → Command or Script**:

```text
Name:    ctron
Command: ctron-toggle           # installed by `make install`
```

`ctron-toggle` gives the key clean open/close behaviour: pressing M4 while `ctron` is open closes it (along with its terminal window); pressing it when closed opens a new instance. It honours `$TERMINAL` and falls back to `konsole`, and works identically in a `.desktop` `Exec` line.

> [!IMPORTANT]
> KDE's `kglobalaccel` caches service shortcut commands at session start — changes to a `.desktop` `Exec` take effect after re-login. Independently of the toggle script, the fullscreen TUI enforces a single-instance pidfile lock so a second launch exits cleanly instead of stacking windows.

If the capture dialog ignores the key, inspect its raw code with `sudo evtest /dev/input/event11` ("Asus WMI hotkeys"; XKB keycodes are Linux input code `+ 8`). The binding lives completely in KDE — `ctron` never runs a background listener.

</details>

<details>
<summary><b>Architecture &amp; repository layout</b></summary>

```text
src/
  main.c            CLI parser & subcommands; no args = TUI, any arg = headless
  cli_status.c      --status/--doctor/--watch/--csv & zero-dependency JSON output
  util.c            sysfs/exec/log/atomic-write helpers, CTRON_SYSFS_ROOT shield, argv write doors
  hw.c              read layer: init, live refresh, device path cache, topology, cpufreq, fans
  hw_parse.c        pure sensor & telemetry parsers (zero I/O, unit-tested)
  hw_topo.c         CPU list, boost, hybrid core classification & v3 topology fingerprints
  hw_sensors.c      fast poll, GPU runtime PM / nvidia-smi cache, SMU & procfs telemetry
  hw_asusd.c        asusd D-Bus & RON readers (TUF AURA & AC/battery auto-profiles)
  control*.c        write layer: control.c (platform/cpufreq), control_power.c (PL/Tctl/TCC/bat), control_periph.c (GPU/Hz/kbd/fan)
  cmds.c            shared key/value command table powering CLI flags, modes.ini & .ctr snapshots
  fan.c             8-point fan curve model & asusd RON preset parser (pure, unit-tested)
  modes.c           shortcut bundles (~/.config/ctron/modes.ini)
  profile*.c        snapshots (.ctr) & saved fan curves (.fc): profile.c (export/import), profile_meta.c (meta/diff), profile_fcurve.c (.fc)
  settings.c        preferences & boot_id-scoped hardware state persistence
  telem.c           sample rings & rolling/since-reset statistics (pure, unit-tested)
  tinput.c          cursor-aware single-line text input (pure, unit-tested)
  daeboard.c        optional LED daemon client (AF_UNIX seqpacket socket)
  ui/               Konsept C layout (ui.c), workspace views (panel_power, panel_system, panel_profiles*, panel_telem_*), editors
  display/          compositor backends (display_kde.c, display_hypr.c)
VERSION             single source of truth for version (make check-version)
tests/              6 topic-based unit & mock-sysfs suites (make test)
man/                ctron(1) manual page
completions/        bash, zsh & fish completions (never invoke ctron on Tab)
contrib/            PKGBUILD, desktop entry, systemd oneshot units, tmpfiles/udev/ctron-ppt/sudoers
scripts/            live & offline PTY TUI smoke harness, completion/security/consistency checks
```

</details>

<details>
<summary><b>Testing &amp; verification</b></summary>

```bash
make                  # zero-warning build (-Wall -Wextra)
make test             # 6 unit & end-to-end mock-sysfs test suites (no hardware needed)
make tuitest-offline  # hermetic offline TUI PTY smoke test (21 flows / 123 checks, mock sysfs)
make tuitest          # live-machine TUI PTY smoke test
make comptest         # bash, zsh & fish completion regression suite
make check-version            # VERSION == README badge == flake.nix == PKGBUILD == CHANGELOG
make check-help               # README flag block == ctron --help (byte-for-byte)
HARDEN=1 make check-security  # zero shell/static/strcasecmp symbols, ELF mitigations, wrapper & symlink guards
```

See [CONTRIBUTING.md](CONTRIBUTING.md) for `HARDEN=1 LTO=1`, `CC=clang`, UBSan/LSan, and `clang --analyze` checks.

</details>

---

## Roadmap (parked)

Active engineering work is tracked in [NEXT.md](NEXT.md) and [REVIEW.md](REVIEW.md). Intentionally parked / out of scope:

- Waybar color sync *(use `--status --json` for external bars)*
- MUX / dGPU switch (`gpu_mux_mode`, `dgpu_disable` — requires reboot flow)
- `throttle_thermal_policy` *(overlaps platform profiles)*
- `wlr-randr` / `xrandr` display backends
- UI language table (EN/TR)
- Polkit helper (`SECURITY.md` Phase 3)
- Per-key keyboard color *(target TUF keyboards are single-zone)*
- `daeboard` daemon-side work *(tracked in the `daeboard` repository)*

---

## Documentation

| Document | Contents |
| --- | --- |
| [HARDWARE.md](HARDWARE.md) | Row-by-row support matrix, kernel quirks & sensor map *(English + Türkçe)* |
| [SECURITY.md](SECURITY.md) | Privilege model, attack-surface audit, least-privilege sysfs & `ctron-ppt` setup |
| [CHANGELOG.md](CHANGELOG.md) | Release-level changelog *(full archive in `docs/history/`)* |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Build, verification, sanitizer & release conventions |
| [NEXT.md](NEXT.md) · [REVIEW.md](REVIEW.md) | Open field work, version policy & `0.x` engineering roadmap |
| [AUDIT.md](AUDIT.md) | Error-class security & reliability audit checklist |
| [HANDOFF.md](HANDOFF.md) · [AGENTS.md](AGENTS.md) | Session handoffs & agent/contributor guardrails |
| `man ctron` | Complete CLI, config, exit-code & environment manual page |

<p align="center">
  <sub>MIT License · Built for Linux laptops that deserve a fast, honest, daemon-free control center.</sub>
</p>
