# ctron — Security Model & Hardening Guide

This document outlines the current security model, potential attack
surfaces, and actionable hardening recommendations for ctron.

---

## 1. Current Security & Privilege Model

ctron operates primarily as an **unprivileged user-space process** (TUI or CLI).
When hardware settings need to be modified, it relies on a strict fallback chain:

```
User Action (TUI / CLI / mode / snapshot)
  └── ctrl_*() write functions (src/control*.c)
        └── ut_priv_write() (src/util.c)
              ├── 1. Direct sysfs write (fopen / fwrite) -> if file is writable by user
              └── 2. sudo -n tee <path> -> passwordless sudo fallback (non-interactive)
```

Other privileged operations:
- **CPU Watt & Temp Limits (PPT / Tctl):** Native binary writes to
  `/sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}` when `ryzen_smu` is
  loaded on supported silicon (direct if writable, else via `ctron-ppt` or
  `sudo -n tee`), falling back to `ctron-ppt` or `ryzenadj` via `sudo -n`
  (`ctrl_ppt_wrapper_argv` / `ctrl_ppt_ryzen_argv` / `ctrl_tctl_wrapper_argv`).
- **GPU Core-Clock Lock:** Direct execution of `nvidia-smi -lgc` via `sudo -n`.
- **Keyboard Backlight / Aura:** Communicated via `asusctl` CLI or `daeboard`
  UNIX domain socket (`AF_UNIX`).

---

## 2. Threat Analysis & Attack Surfaces

### 2.1. Privilege Escalation via Sudoers (`sudo -n`)
- **Current State:** Many users run ctron on systems where `sudoers` has
  `NOPASSWD: ALL` or broad binary rules.
- **Risk:**
  - `ryzenadj` running with full root privileges can write arbitrary registers
    to the SMU mailbox (e.g., `--tctl-temp` to raise thermal cutoffs).
  - Wildcards in `sudoers` (e.g., `/usr/bin/ryzenadj *`) do not restrict argument
    boundaries, allowing malicious flags if invoked outside ctron.

### 2.2. Subshell Execution (`/bin/sh -c`)
- **Current State:** Zero `system()`, zero `popen()`, and zero `/bin/sh`
  invocations exist anywhere in the `ctron` binary. Every external command
  (`asusctl`, `busctl`, `nvidia-smi`, `ryzenadj`, `kscreen-doctor`,
  `hyprctl`, `sudo -n tee`, `daeboard` start/install) executes through pure
  `fork` + `execvp` argv vectors (`ut_write_via_argv`, `ut_exec_argv*`)
  bounded by `timeout -k1 3`. Binary discovery (`ut_have_cmd`,
  `nvidia_smi_bin`) uses pure-C `PATH` scanning (`ut_find_in_path`,
  `stat S_ISREG` + `access X_OK`) with zero forks.
- **Residual Risk:** `ut_find_in_path()` skips empty and relative `PATH`
  segments (preventing `./<binary>` CWD hijacking), and `ut_priv_write()` /
  `ut_priv_write_bin()` / `sysfs_write_paths()` validate `ut_sysfs_path_safe()`
  (canonical `/sys/...`, no `.`/`..` traversal, no control bytes) before ever
  invoking `sudo -n tee`. No shell ever parses any argument or command string.
  *(Writes resolved 2026-10-26; remaining read-only `popen`/`ut_exec` calls
  retired 2026-11-24 in `v0.11.0`; `PATH` CWD-hijack & `/sys/` path-gate
  added 2026-12-23.)*

### 2.3. IPC & File Race Conditions
- **Current State:**
  - Singleton lock: `$XDG_RUNTIME_DIR/ctron-tui.pid` (falls back to
    `$TMPDIR/ctron-tui-<uid>.pid` or `/tmp/ctron-tui-<uid>.pid`, shared by
    no-args TUI and `--tui`; `ut_singleton_leave()` verifies `lstat` regular
    file + UID ownership before unlinking).
  - Toggle helper (`scripts/ctron-toggle.sh`): targets ONLY this user's live
    fullscreen TUI via the singleton pidfile (verified against UID and
    `/proc/<pid>/comm == ctron`, never signalling headless `--csv`/`--watch`/
    `--follow` or other users), scopes `/tmp` fallbacks by UID, creates KWin
    helper scripts atomically via `mktemp` under `umask 077`, refuses symlinked
    logs, and caps `ctron-toggle.log` at 32 KiB.
  - CSV telemetry logger (`--csv <file>`): opens once with
    `O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC` (mode `0600`),
    refuses symlinks and non-regular files, and validates the existing header
    via `pread()` with zero TOCTOU gap.
  - `daeboard` socket: `/run/daeboard/daeboard.sock` (mode `0660`, group `wheel`).
- **Build & CI verification:** `HARDEN=1` compiles and links with PIE
  (`-fPIE -pie`), Full RELRO (`-Wl,-z,relro,-z,now`), NX stack
  (`-Wl,-z,noexecstack`), `-fstack-protector-strong`,
  `-fstack-clash-protection`, `-D_FORTIFY_SOURCE=2`, and
  `-Wformat -Wformat-security`. `HARDEN=1 make check-security` (and
  `.github/workflows/ci.yml`) automatically verifies zero `system`/`popen`/
  `pclose` symbols, zero mutable `.data`/`.bss` in `hw*.o`, ELF mitigations,
  `contrib/ctron-ppt` adversarial rejection + payload encoding, toggle/CSV
  symlink guards, and `udevadm verify`.

### 2.4. Uncontrolled Configuration & File Parsing
- **Profile names:** Sanitized by `profile_sanitize_name()` to strictly allow
  `[A-Za-z0-9._-]` and safely handled `/` segment separators (`.` and `..` rejected).
- **Modes file (`modes.ini`):** Fixed buffer parsing. Stack overflow protections
  were audited on 2026-10-03 (32-entry table cap, `MODE_STEPS_MAX` truncation guards).
  Since 2026-11-17 overlong lines are skipped whole and logged
  (`ut_fgets_full`) — a cut value can never parse as a valid-but-wrong one.
  **Config-origin execution:** `steps`/`.ctr` keys run against ctron's OWN
  command table (`cmds.c`) with value-range guards, executed as argv vectors
  — never a shell. The config dir (`~/.config/ctron`, or `CTRON_CONFIG`) is
  trusted user-owned space: anyone who can write it can already run commands
  as that user.
- **Snapshot note rewrite:** the 2026-10-28 full-tree audit found a real stack
  buffer overflow in `profile_set_note()` — a `>4 KB .ctr` drove the offset
  past the buffer because `snprintf`'s return value is the WANTED length
  (ASan-proven with a PoC against the real function). Fixed the same day
  (`note_append()` clamps the offset; oversized files are rewritten truncated,
  never out of bounds) and locked with a regression test in `tests/test_snapshots.c`.
  The 2026-11-17 honesty round tightened the contract further: any rewrite
  that would not round-trip (file >4 KB, line >511 B) is now REFUSED with the
  file left byte-identical instead of silently shortened.
- **Offline mock root (`CTRON_SYSFS_ROOT`):** Setting `CTRON_SYSFS_ROOT` to an
  absolute path redirects `/sys/`, `/proc/`, `/etc/asusd/` and `/run/thermald/`
  accesses under
  that directory (`ut_sys_path()`, with `ut_sys_unroot()` keeping cached
  device paths canonical `"/sys/..."`) for hermetic unit and offline TUI smoke
  tests. Whenever `CTRON_SYSFS_ROOT` is set, `ut_sudo_fallback_allowed()` is
  hard-locked to `false`, evdev keyboard sniffing (`open_keyboard()` on
  `/sys/class/input` + `/dev/input/*`) is disabled, and host hardware/daemon
  helpers (`asusctl`, `busctl`, `nvidia-smi`, `ryzenadj`, display compositors,
  `daeboard`, `sudo -n true`) are skipped — so setting `CTRON_SYSFS_ROOT` can
  never redirect a `sudo -n tee` write or touch real host hardware.
  `/proc/<pid>/comm` in `ut_singleton_stale()` keeps reading the real kernel
  `/proc`.

---

## 3. Hardening Recommendations & Roadmap

### Phase 1: Immediate Hardening (Quick Wins)

1. **Eliminate Subshell in Privileged Writes (`fork` + `execve`):**
   - **Status: DONE 2026-10-26** — `ut_write_via_argv()` (src/util.c):
     `pipe2(O_CLOEXEC)` + fork, the child dup2's the read end onto stdin
     and `execvp`s a pure argv vector — `timeout -k1 3 sudo -n tee <path>`
     (the TERM-at-3 s / KILL-at-4 s cap survives as argv words, not a
     shell string). The
     parent survives a child that exits before reading (SIGPIPE ignored
     around the feed write; the exit status decides), and the old
     single-quote rejection is gone because nothing parses the
     arguments anymore.

2. **Deploy Least-Privilege Sudoers Wrapper for `ryzenadj`:**
   - **Status: DONE 2026-10-26** — see §4.2 (minimal code-verified
     ruleset) and §4.3 (the three-integer `/usr/local/bin/ctron-ppt`
     wrapper). ctron probes `/usr/local/bin/ctron-ppt` first when
     installed and executable, falling back to `ryzenadj` otherwise.

3. **Secure Atomic File Creation:**
   - Ensure all pidfile and timestamp claim operations use `open()` with
     `O_CREAT | O_EXCL | O_NOFOLLOW` and `0600` permissions, especially when
     falling back to `/tmp`.
   - **Status: DONE 2026-10-26** — the singleton pidfile claims with
     `O_CREAT|O_EXCL|O_NOFOLLOW, 0600` behind an lstat ownership gate;
     the toggle stamp was already symlink-safe (noclobber create,
     `rm -f` steal) and its log now refuses symlinked targets
     (`umask 077` for stamp/log/js).

---

### Phase 2: Execution & Subprocess Hardening

1. **Direct Execution for All Helpers (`ut_exec_argv`):**
   - **Status: DONE 2026-10-26** — `ut_exec_argv` / `_raw` / `_both` in
     src/util.c (fork + execvp under `timeout -k1 3` — TERM at 3 s,
     KILL escalation 1 s later so an unkillable child cannot hold the
     caller's waitpid hostage; stdout captured with
     full drain so a chatty child cannot fake a SIGPIPE failure). Every
     `nvidia-smi` call (hw temp + max-clock reads, the lock verify
     sampler, `sudo -n … -lgc/-rgc`), every `kscreen-doctor` call
     (`-o` query + mode apply) and every `hyprctl` call (`monitors -j`,
     `eval`, `keyword` fallback) now exec argv vectors. `ut_have_cmd`
     and `nvidia_smi_bin` keep the shell only because `command -v` is a
     builtin. The same-day follow-up pass closed the privileged rest:
     cpufreq's batched `sudo -n tee` feeds through `ut_write_via_argv`
     (journal-proven one invocation for every cpu path), ryzenadj and
     the ctron-ppt wrapper build argv vectors (`ctrl_ppt_*_argv`), and
     daeboard's start/install calls plus the `--doctor` sudo probe
     dropped `system()` for `ut_exec_argv`. Remaining `ut_exec` users
     are the unprivileged asusctl/busctl calls with constant/integer
     arguments. *(Follow-up 2026-11-24, `v0.11.0`: `ut_have_cmd` /
     `nvidia_smi_bin` switched to pure-C `ut_find_in_path()` and the
     remaining `asusctl`/`busctl` calls moved to `ut_exec_argv*` — zero
     `popen`/`/bin/sh` anywhere, see §2.2.)*

2. **Environment Variable Hygiene:**
   - In `ctron-toggle.sh`, sanitize `$TERMINAL` to ensure it resolves to a valid
     executable without arguments or escape sequences.
   - Ignore or sanitize `LD_PRELOAD` / `IFS` in setuid/sudo invocations.
   - **Status: DONE 2026-10-28** — the KWin helper `.js` is now created with
     `set -C` (noclobber, the stamp's rule), so a planted symlink or foreign
     regular file at the pid-based name in the shared `/tmp` fallback is
     never written through (retry on collision, else the KWin branch is
     skipped). `$TERMINAL` needs no sanitizing: it is checked with
     `command -v` and then exec'd as ONE quoted argv word — no shell ever
     parses it. `LD_PRELOAD`/`IFS` hygiene is moot: nothing in ctron runs
     setuid, and sudo scrubs the environment itself.

---

### Phase 3: Structural Privilege Separation (Long-term)

1. **Dedicated Helper / Polkit Action:**
   - Replace `sudo -n tee` with a minimal Polkit action (`org.ctron.set-profile`,
     `org.ctron.set-fan-curve`, `org.ctron.set-limits`) or a tiny systemd
     dbus/socket-activated helper daemon.
   - Allows fine-grained authorization via Polkit rules without granting
     arbitrary `sudo` privileges.

---

## 4. Recommended `/etc/sudoers.d/ctron` (code-verified, since v0.3.0)

Everything here is derived from what the binary actually execs with
`sudo -n` — nothing else needs root. Apply with
`visudo -f /etc/sudoers.d/ctron` (mode 0440) and verify per §4.5.
`contrib/sudoers.ctron.example` holds the §4.2 ruleset as a file to copy
from. The Settings `"no sudo"` preference gates every one of these
paths (since `v0.10.0`): with it set, each falls back from a denied
direct write to a clean error instead of `sudo -n`. If you install the
group-write rules of §4.6, the `tee` lines become unnecessary.

### 4.1 What ctron runs with sudo

| Purpose | Exact invocation | Where |
|---|---|---|
| sysfs writes: fan curve points + `pwmN_enable` (asus-nb-wmi hwmon), PL/panel-OD via asus-armoury attributes, Intel `intel-rapl` powercap (`enabled` / `constraint_*_power_limit_uw`) & `TCC Offset` (`cur_state` / `tcc_offset_degree_celsius`), `platform_profile`, per-core cpufreq `scaling_max_freq`/`scaling_governor`/`energy_performance_preference`/`boost` + global `boost` / `intel_pstate/no_turbo` + processor `firmware_node/thermal_cooling/cur_state` (`0` refresh only), charge threshold, kbd brightness | `sudo -n tee <path>` | `ut_priv_write` (util.c) / `sysfs_write_paths` (control.c) |
| PPT & CPU temp limit (SMU) | when `ryzen_smu` is loaded on supported silicon, direct binary writes to `/sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}` if writable, else `sudo -n /usr/local/bin/ctron-ppt <mW> <mW> <mW>` / `tctl <60..95>` if installed, else `sudo -n tee /sys/kernel/ryzen_smu_drv/{smu_args,mp1_smu_cmd}`, else `sudo -n <ryzenadj> -a/-c/-b` / `-f` fallback (`ryzenadj` optional) | `ppt_write` / `tctl_write` (control_power.c) |
| GPU clock lock / reset | `sudo -n /usr/sbin/nvidia-smi -lgc <m>,<m>` / `-rgc` — the absolute path is resolved on `PATH` via `ut_find_in_path()` at runtime | `ctrl_gpu_clock_*` (control_periph.c) |
| daeboard control (optional) | `sudo -n systemd-run --unit=daeboard --collect <bin>` and `sudo -n <install-script>` | daeboard.c |
| capability probes | `sudo -n true` | `--doctor`, daeboard |

**daeboard warning (read before adding any daeboard sudoers line):**
`db_start` execs a binary resolved from `DAEBOARD_BIN` / `~/Documents/`,
and `db_install` execs `~/Documents/daeboard/install.sh` — both are
USER-WRITABLE paths. ctron itself only execs them as argv words, but a
sudoers rule that allows them grants root to whatever sits at that path:
any local process running as your user could replace the script and run
it as root. The default §4.2 ruleset deliberately contains neither, so
out of the box these calls fail cleanly. Never add a sudoers line for
the install script; if you need the systemd-run rule, accept that it
amounts to `NOPASSWD:` for your user (the optional line is commented
out for exactly this reason).

**Merged-usr note (the footgun):** `/usr/sbin` is a symlink to
`/usr/bin` on Arch/CachyOS, so both spellings are the same file — but
sudoers matches the **literal** string ctron sends. Bare names
(`tee`, `systemd-run`) are resolved by sudo's `secure_path` (sbin
first); `nvidia-smi` arrives as whatever `ut_find_in_path()` resolves first
on `PATH` (`/usr/sbin/nvidia-smi` on the verified machine); `ryzenadj` arrives
as `/usr/bin/ryzenadj` (first candidate). If a write fails with
"password required" while `sudo -n true` works, the rule spelling
does not match the literal — check with `command -v` and §4.5.

### 4.2 Minimal ruleset

```sudoers
# /etc/sudoers.d/ctron — apply with visudo -f, mode 0440
Cmnd_Alias CTRON_SYSFS = /usr/sbin/tee /sys/devices/platform/asus-nb-wmi/*, \
                         /usr/sbin/tee /sys/class/firmware-attributes/asus-armoury/*, \
                         /usr/sbin/tee /sys/devices/system/cpu/*, \
                         /usr/sbin/tee /sys/class/powercap/intel-rapl:0/enabled, \
                         /usr/sbin/tee /sys/class/powercap/intel-rapl:0/constraint_[0-9]_power_limit_uw, \
                         /usr/sbin/tee /sys/class/powercap/intel-rapl-mmio:0/enabled, \
                         /usr/sbin/tee /sys/class/powercap/intel-rapl-mmio:0/constraint_[0-9]_power_limit_uw, \
                         /usr/sbin/tee /sys/bus/pci/devices/*/tcc_offset_degree_celsius, \
                         /usr/sbin/tee /sys/firmware/acpi/platform_profile, \
                         /usr/sbin/tee /sys/class/power_supply/*, \
                         /usr/sbin/tee /sys/class/leds/*, \
                         /usr/sbin/tee /sys/kernel/ryzen_smu_drv/smu_args, \
                         /usr/sbin/tee /sys/kernel/ryzen_smu_drv/mp1_smu_cmd, \
                         /usr/sbin/nvidia-smi -lgc *, \
                         /usr/sbin/nvidia-smi -rgc
youruser ALL=(root) NOPASSWD: CTRON_SYSFS

# optional, only if the daeboard control rows are used:
# youruser ALL=(root) NOPASSWD: /usr/sbin/systemd-run --unit=daeboard --collect *
```

Residual risk kept honest: sudoers `*` spans the whole argument
string, so `ryzenadj *` still allows *other* ryzenadj flags if typed
manually (e.g. `--tctl-temp`) — that is §2.1's escalation concern. If
your `/usr/bin/tee` spelling differs, adjust with
`command -v tee`. Kbd brightness and most LED nodes are usually
user-writable, so that line is belt-and-braces. The cpu line is the
widest: a sudoers `*` matches `/` too, so `tee /sys/devices/system/cpu/*`
covers every file under it. Section 4.6 replaces the sysfs `tee` lines
with group-write on exactly the nodes ctron writes.

### 4.3 Stricter variant: the `ctron-ppt` wrapper

Replace any `ryzenadj *` or `ryzen_smu_drv` `tee` sudoers rules with the
dedicated wrapper shipped in `contrib/ctron-ppt` (root-owned, mode `0755`):

```sudoers
youruser ALL=(root) NOPASSWD: /usr/local/bin/ctron-ppt
```

`contrib/ctron-ppt` runs with `set -eu`, `umask 077`, and a fixed `PATH`. It
accepts only either three strictly positive decimal integers without leading
zeros (`<SPL mW> <SPPT mW> <FPPT mW>`, `15000..150000 mW` with
`SPL <= SPPT <= FPPT`, eliminating POSIX octal traps such as `070 -> 56`) or
`tctl <60..95>`, refuses symlinked `ryzen_smu_drv` nodes, writes natively
through `/sys/kernel/ryzen_smu_drv` on supported silicon, and falls back to
`ryzenadj` named by absolute path in one `RYZENADJ=` line at the top (Arch
and CachyOS: `/usr/bin/ryzenadj`; elsewhere set the literal path there — it
never searches `PATH`).

On the C side, `src/control_power.c` probes `/usr/local/bin/ctron-ppt` first
via `ut_trusted_root_exec()` (`lstat` + `stat`: root-owned `uid == 0`,
regular file, neither group- nor world-writable) before invoking `sudo -n`.
An installed + allowed wrapper means `ryzenadj` is never invoked directly by
ctron; a missing wrapper or denied sudo rule falls through cleanly to the
direct candidates (§4.1). Install it with:

```sh
sudo install -o root -g root -m 0755 contrib/ctron-ppt /usr/local/bin/ctron-ppt
```

### 4.4 NixOS (ASUS TUF A-series / Hyprland)

Store paths change per generation, so a literal sudoers path goes
stale at the next `nixos-rebuild`. Prefer `security.sudo.extraRules`
with the generation-independent spelling
(`/run/current-system/sw/bin/...`), or package the §4.3 wrapper and
allow only that. This half is unverified on the NixOS machine (roadmap
FAZ 2, NixOS); until it is, treat any NixOS host's sudoers state as
machine-local and re-check the rule spelling after each rebuild. The
same goes for §4.6: there is no `/etc/udev/rules.d` or `/etc/tmpfiles.d`
to drop a file into, so the node list of `contrib/ctron.tmpfiles.conf`
belongs in `systemd.tmpfiles.rules` and the triggers of
`contrib/99-ctron.rules` in `services.udev.extraRules`, with
`/usr/bin/systemd-tmpfiles` spelled as the system resolves it.

### 4.5 Verifying an install

```sh
visudo -cf /etc/sudoers.d/ctron     # syntax
sudo -n -l                          # the rules as sudo sees them
./ctron --doctor                    # "sudo -n : passwordless"
./ctron --freq <current-ceiling>    # real round-trip: writes and reads back
```

### 4.6 Group-write instead of the `tee` lines (`udev` + `tmpfiles.d`)

The sysfs `tee` lines of §4.2 exist because sysfs nodes are owned by
root. Giving one group write access to exactly the nodes ctron writes
removes that need: the direct write in `ut_priv_write` then succeeds and
`sudo -n` is never reached for sysfs. What is left for sudo is the PPT
write (§4.3) and the GPU clock lock.

`contrib/ctron.tmpfiles.conf` lists the nodes; `contrib/99-ctron.rules`
keeps the list in force at boot. Install both:

```sh
sudo groupadd --system ctron && sudo usermod -aG ctron "$USER"
sudo install -m 644 contrib/ctron.tmpfiles.conf /etc/tmpfiles.d/ctron.conf
sudo install -m 644 contrib/99-ctron.rules /etc/udev/rules.d/99-ctron.rules
sudo udevadm control --reload && sudo systemd-tmpfiles --create
```

Log out and back in for the group to apply. To use a group you already
belong to, replace `ctron` in both files. Then check:

```sh
id -nG                                              # lists the group
ls -l /sys/devices/system/cpu/cpufreq/boost         # -rw-rw---- root <group>
ls -l /sys/devices/platform/asus-nb-wmi/panel_od    # same (after a reboot at the latest)
ctron --freq <current-ceiling>                      # direct write, no sudo
```

**What it grants.** Write access, for members of the group, to every
thread's frequency ceiling and EPP, the global boost switch and Intel
`intel_pstate/no_turbo`, the platform profile, the asus-nb-wmi PPT /
overdrive / NVIDIA nodes, the asus-armoury PL values, Intel RAPL PL1/PL2
limits (`intel-rapl:0` and `intel-rapl-mmio:0` `enabled` and
`constraint_*_power_limit_uw`), the Intel `TCC Offset` thermal cooling
device (`ATTR{type}=="TCC Offset"` `cur_state` only, plus the unique PCI
`tcc_offset_degree_celsius` attribute when present), the battery charge
limit, and the fan-curve points. Nothing else: neighbours of those files
in the same device directories (`gpu_mux_mode`, `driver_override`, cpu
`online`, unrelated `cooling_device*`, …) keep their kernel permissions.

**Intel security boundaries (never opened by default):**
- **`/sys/class/powercap/intel-rapl*/energy_uj` (CVE-2020-8694 PLATYPUS):**
  The kernel restricts `energy_uj` to mode `0400` (`root:root`) because
  high-rate energy readings can leak cryptographic secrets across users
  on shared machines. `ctron` NEVER opens `energy_uj` in default
  `contrib/ctron.tmpfiles.conf` and NEVER invokes `sudo` from poll loops:
  on `EACCES`/`EPERM`, `hw_read_intel_rapl_energy()` latches
  `rapl_energy_denied` once and renders `--` honestly. On a single-user
  personal laptop where you explicitly want live Intel `PKG PWR` / `CORE`
  / `UNCORE` watt telemetry, add a local opt-in drop-in (for example
  `/etc/tmpfiles.d/ctron-rapl-energy.conf`):
  ```text
  z /sys/class/powercap/intel-rapl:0/energy_uj     0440 root ctron -
  z /sys/class/powercap/intel-rapl:0:*/energy_uj   0440 root ctron -
  ```
- **`/dev/cpu/*/msr`:** `ctron` NEVER reads or writes raw MSR devices
  (`msr` kernel module is neither required nor accessed); Intel power
  limits and thermal ceilings use only mainline `powercap` and
  `TCC Offset` sysfs interfaces.

**Why two files.** `systemd-tmpfiles-setup.service` runs once, early.
Measured on an ASUS TUF A-series (kernel 7.3.1, systemd 262): it had finished at
2.2 s while `asus_wmi` only initialised at 5.1 s and created its nodes
after that. The cpufreq and boost nodes exist from the first moment of
boot, so tmpfiles handles them. The ASUS nodes are handled by the udev
rule: when the fan-curve hwmon appears it grants exactly that hwmon's
point and enable files, and when either asus-nb-wmi hwmon appears it
starts a one-shot timer that runs the tmpfiles file once more a second
later, after the driver has finished probing. The fan-curve grant is
per device on purpose — the sibling hwmon carries files with the same
names and another meaning.

**Why `RUN` with `chgrp`/`chmod`, not `GROUP=`/`MODE=`.** udev applies
those keys to the device node in `/dev` only; sysfs attributes keep the
kernel's permissions (on the same machine `/dev/rtc0` is `root:clock`
`0660` while `/sys/class/rtc/rtc0/*` stays `root:root`).

**Not covered.** The keyboard backlight: OpenRGB's udev rule opens that
node to everyone where it is installed, and ctron must not narrow it
under them — keep the `leds` `tee` line for `--kbd`, or skip the
feature. `nvidia-smi`, `ryzenadj` and `ctron-ppt` are programs, not
nodes.

**Verification status.** The tmpfiles lines were dry-run against the
live ASUS TUF A-series tree and applied on a scratch root with the real
`systemd-tmpfiles`, including the `--prefix=` calls the rule makes; the
rule passes `udevadm verify`, and its `find` expression matches exactly
the 34 fan-curve files of the device and nothing beside them. What has
**not** been exercised is the boot path itself — udev running `RUN`
and the timer firing — because that needs root: confirm it with the
`ls -l` lines above after the first reboot.
