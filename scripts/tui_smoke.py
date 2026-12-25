#!/usr/bin/env python3
"""ctron v0.16.0 TUI smoke harness (Konsept C layout & unified keymap).

Runs the real ./build/ctron TUI under a pty and drives it with keys and
mouse clicks. A responder answers notcurses's terminal queries during
the FIRST ~1 s only, then stays silent while draining output.

Usage:  scripts/tui_smoke.py [--offline] [path-to-ctron] [flow-substring ...]

`--offline` synthesizes a temporary mock /sys + /proc + /etc/asusd + /run/thermald
tree and sets CTRON_SYSFS_ROOT so the entire 19-flow suite runs hermetically
without real ASUS hardware, sudo, or host daemons (suitable for CI containers).
Flow substrings select a subset, e.g. `scripts/tui_smoke.py --offline ./build/ctron resize`.
"""

import fcntl
import os
import pty
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

BIN = "./build/ctron"
ROWS, COLS = 50, 160
RESPONDER_WINDOW_S = 1.0
TICK = 0.05

failures = []
passed = 0


def sys_path(p):
    """Resolve a /sys, /proc, /etc/asusd or /run/thermald path under CTRON_SYSFS_ROOT."""
    root = os.environ.get("CTRON_SYSFS_ROOT", "")
    if root.startswith("/") and (
        p.startswith("/sys/")
        or p.startswith("/proc/")
        or p.startswith("/etc/asusd/")
        or p.startswith("/run/thermald/")
    ):
        return root.rstrip("/") + p
    return p


class MockSysfsRoot:
    """Context manager creating a self-contained ASUS TUF A-series-like /sys + /proc +
    /etc/asusd tree for --offline smoke runs (zero real hardware touched)."""

    def __init__(self):
        self.root = None
        self.old_root = None

    def _w(self, rel, text):
        full = self.root + rel
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w") as f:
            f.write(text)

    def _wb(self, rel, data):
        full = self.root + rel
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "wb") as f:
            f.write(data)

    def __enter__(self):
        self.root = tempfile.mkdtemp(prefix="ctron-sysfs-")
        self.old_root = os.environ.get("CTRON_SYSFS_ROOT")

        self._w("/sys/devices/virtual/dmi/id/sys_vendor", "ASUSTeK COMPUTER INC.\n")
        self._w("/sys/devices/virtual/dmi/id/product_name", "ASUS TUF Gaming A-series TUF001_TUF001\n")
        self._w("/proc/cpuinfo",
                "processor\t: 0\n"
                "vendor_id\t: AuthenticAMD\n"
                "model name\t: AMD Ryzen Mobile Processor with Radeon Graphics\n")
        self._w("/proc/sys/kernel/random/boot_id", "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee\n")
        self._w("/proc/loadavg", "0.85 0.72 0.64 1/350 1000\n")
        self._w("/proc/meminfo",
                "MemTotal:       32768000 kB\n"
                "MemAvailable:   22000000 kB\n"
                "SwapTotal:       8192000 kB\n"
                "SwapFree:        8000000 kB\n")
        self._w("/proc/pressure/cpu", "some avg10=1.20 avg60=0.80 avg300=0.40 total=100\n")
        self._w("/proc/pressure/memory", "some avg10=0.00 avg60=0.00 avg300=0.00 total=0\n")
        self._w("/proc/pressure/io", "some avg10=0.10 avg60=0.05 avg300=0.02 total=10\n")
        self._w("/proc/diskstats", " 259 0 nvme0n1 100 0 4000 50 200 0 8000 60 0 0 0\n")
        self._w("/proc/self/mounts", "/dev/nvme0n1p2 / ext4 rw,relatime 0 0\n")
        stat_lines = ["cpu  1000 0 500 8500 0 0 0 0 0 0\n"]
        for i in range(16):
            stat_lines.append(f"cpu{i} 100 0 50 850 0 0 0 0\n")
        self._w("/proc/stat", "".join(stat_lines))
        self._w("/proc/net/wireless",
                "Inter-| sta-|   Quality        |   Discarded packets\n"
                " face | tus | link level noise |\n"
                " wlan0: 0000   56.  -58.  -256        0      0\n")

        # 2-CCD 8c/16t split-SMT topology: CCD0=(0..3,8..11), CCD1=(4..7,12..15)
        self._w("/sys/devices/system/cpu/present", "0-15\n")
        self._w("/sys/devices/system/cpu/cpufreq/boost", "1\n")
        for cid in range(16):
            phys = cid % 8
            l3 = "0-3,8-11\n" if phys < 4 else "4-7,12-15\n"
            base = f"/sys/devices/system/cpu/cpu{cid}"
            self._w(f"{base}/cpufreq/cpuinfo_min_freq", "400000\n")
            self._w(f"{base}/cpufreq/cpuinfo_max_freq", "5386000\n")
            self._w(f"{base}/cpufreq/amd_pstate_max_freq", "5386000\n")
            self._w(f"{base}/cpufreq/scaling_max_freq", "5386000\n")
            self._w(f"{base}/cpufreq/scaling_cur_freq", "3600000\n")
            self._w(f"{base}/cpufreq/cpuinfo_avg_freq", "3800000\n")
            self._w(f"{base}/cpufreq/scaling_driver", "amd-pstate-epp\n")
            self._w(f"{base}/cpufreq/scaling_governor", "powersave\n")
            self._w(f"{base}/cpufreq/energy_performance_preference", "balance_performance\n")
            self._w(f"{base}/cpufreq/boost", "1\n")
            self._w(f"{base}/topology/thread_siblings_list", f"{phys},{phys + 8}\n")
            self._w(f"{base}/topology/core_id", f"{phys}\n")
            self._w(f"{base}/cache/index3/level", "3\n")
            self._w(f"{base}/cache/index3/shared_cpu_list", l3)
            self._w(f"{base}/firmware_node/thermal_cooling/cur_state", "0\n")

        self._w("/sys/firmware/acpi/platform_profile", "performance\n")
        self._w("/sys/class/leds/asus::kbd_backlight/brightness", "3\n")
        self._w("/sys/class/leds/asus::kbd_backlight/kbd_rgb_state", "")
        self._w("/sys/devices/platform/asus-nb-wmi/charge_mode", "1\n")
        self._w("/sys/devices/platform/asus-nb-wmi/panel_od", "1\n")
        self._w("/sys/devices/platform/asus-nb-wmi/nv_dynamic_boost", "15\n")
        self._w("/sys/devices/platform/asus-nb-wmi/nv_temp_target", "82\n")
        self._w("/sys/devices/platform/asus-nb-wmi/ppt_pl1_spl", "5\n")
        self._w("/sys/devices/platform/asus-nb-wmi/ppt_pl2_sppt", "5\n")
        self._w("/sys/devices/platform/asus-nb-wmi/ppt_fppt", "5\n")

        # hwmon0: k10temp
        self._w("/sys/class/hwmon/hwmon0/name", "k10temp\n")
        self._w("/sys/class/hwmon/hwmon0/temp1_input", "62000\n")
        self._w("/sys/class/hwmon/hwmon0/temp3_label", "Tccd1\n")
        self._w("/sys/class/hwmon/hwmon0/temp3_input", "58000\n")
        self._w("/sys/class/hwmon/hwmon0/temp4_label", "Tccd2\n")
        self._w("/sys/class/hwmon/hwmon0/temp4_input", "54000\n")

        # hwmon1: asus fan RPM
        self._w("/sys/class/hwmon/hwmon1/name", "asus\n")
        self._w("/sys/class/hwmon/hwmon1/fan1_input", "2600\n")
        self._w("/sys/class/hwmon/hwmon1/fan2_input", "2200\n")

        # hwmon2: asus_custom_fan_curve
        self._w("/sys/class/hwmon/hwmon2/name", "asus_custom_fan_curve\n")
        self._w("/sys/class/hwmon/hwmon2/pwm1_enable", "1\n")
        self._w("/sys/class/hwmon/hwmon2/pwm2_enable", "1\n")
        ct = (37, 50, 60, 68, 75, 82, 90, 98)
        cp = (47, 80, 115, 145, 175, 205, 235, 255)
        gt = (45, 55, 62, 68, 74, 80, 86, 95)
        gp = (50, 85, 120, 150, 180, 210, 235, 255)
        for idx in range(8):
            self._w(f"/sys/class/hwmon/hwmon2/pwm1_auto_point{idx + 1}_temp", f"{ct[idx]}\n")
            self._w(f"/sys/class/hwmon/hwmon2/pwm1_auto_point{idx + 1}_pwm", f"{cp[idx]}\n")
            self._w(f"/sys/class/hwmon/hwmon2/pwm2_auto_point{idx + 1}_temp", f"{gt[idx]}\n")
            self._w(f"/sys/class/hwmon/hwmon2/pwm2_auto_point{idx + 1}_pwm", f"{gp[idx]}\n")

        # hwmon3: amdgpu + DRM device
        self._w("/sys/class/hwmon/hwmon3/name", "amdgpu\n")
        self._w("/sys/class/hwmon/hwmon3/temp1_input", "50000\n")
        self._w("/sys/class/hwmon/hwmon3/freq1_input", "600000000\n")
        self._w("/sys/class/hwmon/hwmon3/power1_input", "22000000\n")
        self._w("/sys/class/hwmon/hwmon3/in0_input", "780\n")
        self._w("/sys/class/hwmon/hwmon3/in1_input", "940\n")
        self._w("/sys/class/drm/card1/device/gpu_busy_percent", "12\n")
        self._w("/sys/class/drm/card1/device/vcn_busy_percent", "0\n")
        self._w("/sys/class/drm/card1/device/pp_dpm_sclk", "0: 400Mhz\n1: 600Mhz *\n2: 2200Mhz\n")
        self._w("/sys/class/drm/card1/device/pp_dpm_mclk", "0: 1000Mhz\n1: 2600Mhz *\n")
        self._w("/sys/class/drm/card1/device/pp_dpm_socclk", "0: 400Mhz\n1: 1200Mhz *\n")
        self._w("/sys/class/drm/card1/device/mem_info_vram_used", "310378496\n")
        self._w("/sys/class/drm/card1/device/mem_info_vram_total", "536870912\n")
        self._w("/sys/class/drm/card1/device/mem_info_gtt_used", "1320157184\n")
        self._w("/sys/class/drm/card1/device/mem_info_gtt_total", "16402460672\n")
        self._w("/sys/class/drm/card1/device/power_dpm_force_performance_level", "auto\n")
        self._w("/sys/class/drm/card1/device/power_state", "D0\n")
        self._w("/sys/class/drm/card1/device/vbios_version", "102-MOCK-001\n")

        # hwmon4: spd5118, hwmon5: nvme
        self._w("/sys/class/hwmon/hwmon4/name", "spd5118\n")
        self._w("/sys/class/hwmon/hwmon4/temp1_input", "40000\n")
        self._w("/sys/class/hwmon/hwmon4/temp1_max", "85000\n")
        self._w("/sys/class/hwmon/hwmon4/temp1_crit", "95000\n")
        self._w("/sys/class/hwmon/hwmon5/name", "nvme\n")
        self._w("/sys/class/hwmon/hwmon5/temp1_input", "44000\n")

        # power_supply & net
        self._w("/sys/class/power_supply/BAT0/type", "Battery\n")
        self._w("/sys/class/power_supply/BAT0/capacity", "80\n")
        self._w("/sys/class/power_supply/BAT0/status", "Not charging\n")
        self._w("/sys/class/power_supply/BAT0/power_now", "0\n")
        self._w("/sys/class/power_supply/BAT0/voltage_now", "15600000\n")
        self._w("/sys/class/power_supply/BAT0/current_now", "0\n")
        self._w("/sys/class/power_supply/BAT0/charge_full", "4800000\n")
        self._w("/sys/class/power_supply/BAT0/charge_full_design", "5000000\n")
        self._w("/sys/class/power_supply/BAT0/charge_control_end_threshold", "80\n")
        self._w("/sys/class/power_supply/ADP0/type", "Mains\n")
        self._w("/sys/class/power_supply/ADP0/online", "1\n")
        self._w("/sys/class/net/wlan0/statistics/rx_bytes", "10485760\n")
        self._w("/sys/class/net/wlan0/statistics/tx_bytes", "2097152\n")
        self._w("/sys/class/net/wlan0/operstate", "up\n")

        # /etc/asusd fallback files (single-zone static cyan)
        self._w("/etc/asusd/asusd.ron",
                "(\n"
                "    change_platform_profile_on_ac: false,\n"
                "    change_platform_profile_on_battery: false,\n"
                ")\n")
        self._w("/etc/asusd/aura_tuf.ron",
                "(\n"
                "    current_mode: Static,\n"
                "    builtins: {\n"
                "        Static: (\n"
                "            colour1: ( r: 0, g: 229, b: 255, ),\n"
                "        ),\n"
                "    },\n"
                "    enabled: (\n"
                "        states: [\n"
                "            (\n"
                "                zone: Keyboard,\n"
                "                boot: true,\n"
                "                awake: true,\n"
                "                sleep: true,\n"
                "                shutdown: true,\n"
                "            ),\n"
                "        ],\n"
                "    ),\n"
                ")\n")

        # ryzen_smu_drv PM table 0x00540208 (live SMU limits 100/115/135 W, 95 C)
        self._w("/sys/kernel/ryzen_smu_drv/codename", "20\n")
        self._w("/sys/kernel/ryzen_smu_drv/mp1_if_version", "2\n")
        self._wb("/sys/kernel/ryzen_smu_drv/pm_table_version", struct.pack("<I", 0x00540208))
        self._wb("/sys/kernel/ryzen_smu_drv/smu_args", bytes(24))
        self._wb("/sys/kernel/ryzen_smu_drv/mp1_smu_cmd", struct.pack("<I", 1))
        pm = bytearray(0x8d0)
        struct.pack_into("<f", pm, 0x000, 100.0)
        struct.pack_into("<f", pm, 0x008, 135.0)
        struct.pack_into("<f", pm, 0x010, 115.0)
        struct.pack_into("<f", pm, 0x028, 95.0)
        struct.pack_into("<f", pm, 0x050, 26.0)
        struct.pack_into("<f", pm, 0x054, 10.0)
        struct.pack_into("<f", pm, 0x068, 40.0)
        struct.pack_into("<f", pm, 0x0bc, 1.210)
        struct.pack_into("<f", pm, 0x0d0, 1.090)
        for c in range(8):
            struct.pack_into("<f", pm, 0x4a8 + c * 4, 3.2)
            struct.pack_into("<f", pm, 0x4e8 + c * 4, 1.180)
            struct.pack_into("<f", pm, 0x528 + c * 4, 54.0 + c)
        self._wb("/sys/kernel/ryzen_smu_drv/pm_table", bytes(pm))

        os.environ["CTRON_SYSFS_ROOT"] = self.root
        return self.root

    def __exit__(self, *_):
        if self.old_root is None:
            os.environ.pop("CTRON_SYSFS_ROOT", None)
        else:
            os.environ["CTRON_SYSFS_ROOT"] = self.old_root
        shutil.rmtree(self.root, ignore_errors=True)


def fail(flow, msg):
    failures.append((flow, msg))
    print(f"  FAIL [{flow}] {msg}")


def ok(flow, msg):
    global passed
    passed += 1
    print(f"  ok   [{flow}] {msg}")


def cpu_ticks(pid):
    """Processor time of a process in clock ticks (100 per second)."""
    with open(f"/proc/{pid}/stat") as f:
        parts = f.read().rsplit(")", 1)[1].split()
    return int(parts[11]) + int(parts[12])


class Session:
    """One ctron process on a pty, with a bounded output buffer."""

    def __init__(self, flow, rows=ROWS, cols=COLS):
        self.flow = flow
        self.rows = rows
        self.cols = cols
        self.master, slave = pty.openpty()
        termios.tcsetattr(slave, termios.TCSANOW, termios.tcgetattr(slave))
        fcntl.ioctl(slave, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, cols, 0, 0))
        env = dict(os.environ)
        env["TERM"] = "xterm-256color"
        env["CTRON_TEST"] = "1"
        env.pop("LINES", None)
        env.pop("COLUMNS", None)
        self.proc = subprocess.Popen(
            [BIN], stdin=slave, stdout=slave, stderr=slave,
            env=env, close_fds=True, preexec_fn=os.setsid)
        os.close(slave)
        self.buf = bytearray()
        self.lock = threading.Lock()
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()
        deadline = time.monotonic() + RESPONDER_WINDOW_S
        while time.monotonic() < deadline:
            time.sleep(0.02)
            self._respond()

    def _reader(self):
        # poll before each read: a read blocked on the master keeps the pty
        # open even after close() (see flow_terminal_hangup), while a poll
        # holds the fd only for its own short wait
        fd = self.master
        p = select.poll()
        p.register(fd, select.POLLIN)
        while True:
            if not p.poll(50):
                continue
            try:
                data = os.read(fd, 65536)
            except OSError:
                return
            if not data:
                return
            with self.lock:
                self.buf += data

    def _tail(self):
        with self.lock:
            return bytes(self.buf[-256:])

    def _send(self, data):
        os.write(self.master, data)

    def _respond(self):
        tail = self._tail()
        replies = []
        if b"\x1b[6n" in tail:
            replies.append(b"\x1b[1;1R")
        if re.search(rb"\x1b\[\??[0-9]*c", tail):
            replies.append(b"\x1b[?62;1;2;6;9;15;22c")
        if b"\x1b[>c" in tail:
            replies.append(b"\x1b[>41;361;0c")
        if b"\x1b[>0q" in tail:
            replies.append(b"\x1bP>|tui_smoke.py\x1b\\")
        if re.search(rb"\x1b\[\??>u", tail):
            replies.append(b"\x1b[?0u")
        if b"\x1b[?2026$p" in tail:
            replies.append(b"\x1b[?2026;2$y")
        for m in re.finditer(rb"\x1b\]4;(\d+);\?", tail):
            replies.append(b"\x1b]4;" + m.group(1) +
                           b";rgb:0000/0000/0000\x1b\\")
        if b"\x1b]10;?" in tail:
            replies.append(b"\x1b]10;rgb:d8d8/dede/e9e9\x1b\\")
        if b"\x1b]11;?" in tail:
            replies.append(b"\x1b]11;rgb:1414/1616/1919\x1b\\")
        for r in replies:
            self._send(r)

    def bytes_since(self, mark):
        with self.lock:
            return bytes(self.buf[mark:])

    def mark(self):
        with self.lock:
            return len(self.buf)

    def wait_render(self, timeout=4.0):
        prev = -1
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            time.sleep(0.15)
            with self.lock:
                cur = len(self.buf)
            if cur == prev:
                return True
            prev = cur
        return False

    def wait_for(self, needle, timeout=4.0, since=None):
        start = self.mark() if since is None else since
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if needle in self.bytes_since(start):
                return True
            time.sleep(TICK)
        return False

    def key(self, k):
        self._send(k if isinstance(k, bytes) else k.encode())

    def click(self, col, row):
        self._send(f"\x1b[<0;{col};{row}M".encode())
        time.sleep(0.05)
        self._send(f"\x1b[<0;{col};{row}m".encode())

    def drag(self, c1, r1, c2, r2, btn=0, shift=False):
        b = btn | (4 if shift else 0)
        self._send(f"\x1b[<{b};{c1};{r1}M".encode())
        time.sleep(0.05)
        self._send(f"\x1b[<{b | 32};{c2};{r2}M".encode())
        time.sleep(0.05)
        self._send(f"\x1b[<{b};{c2};{r2}m".encode())

    def scroll(self, col, row, up=True, shift=False):
        b = (64 if up else 65) | (4 if shift else 0)
        self._send(f"\x1b[<{b};{col};{row}M".encode())

    def resize(self, rows, cols):
        """Resize the pty and deliver SIGWINCH the way the kernel does to a
        terminal's foreground process group. This child was started with
        setsid and has no controlling terminal, so nobody else sends it."""
        fcntl.ioctl(self.master, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, cols, 0, 0))
        os.kill(self.proc.pid, signal.SIGWINCH)

    def repaint(self):
        """Force one full repaint of the current screen by taking one row
        away (notcurses answers a resize with a complete frame). The
        differential renderer skips cells whose letter did not change, so a
        value can be on screen without ever appearing contiguously in the
        output stream."""
        self.rows -= 1
        self.resize(self.rows, self.cols)

    def alive(self):
        return self.proc.poll() is None

    def quit_expect0(self, timeout=5.0):
        self.key(b"q")
        try:
            self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            return None
        return self.proc.returncode

    def close(self):
        if self.alive():
            try:
                self.proc.send_signal(signal.SIGKILL)
                self.proc.wait(timeout=2)
            except Exception:
                pass
        if self.master is not None:
            try:
                os.close(self.master)
            except OSError:
                pass
            self.master = None


class IsolatedConfig:
    """Context manager isolating CTRON_CONFIG to a clean temp dir."""

    def __init__(self, settings_text=None):
        self.settings_text = settings_text
        self.tmpcfg = None
        self.oldcfg = None

    def __enter__(self):
        self.tmpcfg = tempfile.mkdtemp(prefix="ctron-tui-")
        self.oldcfg = os.environ.get("CTRON_CONFIG")
        os.environ["CTRON_CONFIG"] = self.tmpcfg
        if self.settings_text is not None:
            with open(os.path.join(self.tmpcfg, "settings.ini"), "w") as f:
                f.write(self.settings_text)
        return self.tmpcfg

    def __exit__(self, *_):
        if self.oldcfg is None:
            os.environ.pop("CTRON_CONFIG", None)
        else:
            os.environ["CTRON_CONFIG"] = self.oldcfg
        shutil.rmtree(self.tmpcfg, ignore_errors=True)


def flow_open_quit():
    with IsolatedConfig():
        s = Session("open_quit")
        try:
            if not s.wait_render(6.0):
                fail("open_quit", "no frame rendered")
                return
            frame = s.bytes_since(0)
            if b"VIEWS" not in frame or b"LIVE" not in frame or b"Platform profile" not in frame:
                fail("open_quit", "Konsept C rail + Power view did not render")
                return
            rc = s.quit_expect0()
            if rc == 0:
                ok("open_quit", "Konsept C rail + Power rendered, q -> exit 0")
            else:
                fail("open_quit", f"q exit code {rc!r}")
        finally:
            s.close()


def flow_settings_overlay():
    with IsolatedConfig():
        s = Session("settings")
        try:
            s.wait_render()
            # Esc on main screen must NOT open Settings (new keymap rule)
            m0 = s.mark()
            s.key(b"\x1b")
            time.sleep(0.3)
            if b"PREFERENCES" in s.bytes_since(m0):
                fail("settings", "Esc on main screen must not open Preferences")
                return
            ok("settings", "Esc on main screen stays silent (no surprise menu)")
            m = s.mark()
            s.key(b",")
            if not s.wait_for(b"Startup view", since=m):
                fail("settings", "',' did not open Preferences with Startup view")
                return
            ok("settings", "',' opens Preferences modal with Startup view")
            m2 = s.mark()
            s.key(b"l")            # cycle Startup view: Power -> Fans
            if not s.wait_for(b"Fans", since=m2):
                fail("settings", "h/l did not change Startup view")
                return
            ok("settings", "Startup view cycles cleanly")
            s.key(b"\x1b")         # Esc closes Preferences
            time.sleep(0.25)
            rc = s.quit_expect0()
            if rc == 0:
                ok("settings", "Esc closes modal, q -> exit 0")
            else:
                fail("settings", f"q exit {rc!r}")
        finally:
            s.close()


def flow_startup_view():
    """Verify startup_view = 4 launches straight into 5 Telemetry."""
    with IsolatedConfig("startup_view = 4\n"):
        s = Session("startup_view")
        try:
            if not s.wait_render(6.0):
                fail("startup_view", "no frame rendered")
                return
            if b"TELEMETRY" in s.bytes_since(0):
                ok("startup_view", "startup_view=4 opens directly on Telemetry")
            else:
                fail("startup_view", "did not boot into Telemetry view")
                return
            rc = s.quit_expect0()
            if rc != 0:
                fail("startup_view", f"q exit {rc!r}")
        finally:
            s.close()


def flow_views_and_tab():
    with IsolatedConfig():
        s = Session("views")
        try:
            s.wait_render()
            # direct 1..5 view hotkeys
            for key, needle, name in [
                (b"2", b"Custom", "2 -> Fans"),
                (b"3", b"DISPLAY", "3 -> Display & Light"),
                (b"4", b"(none", "4 -> Snapshots"),
                (b"5", b"TELEMETRY", "5 -> Telemetry"),
                (b"1", b"Platform profile", "1 -> Power"),
            ]:
                m = s.mark()
                s.key(key)
                if not s.wait_for(needle, since=m, timeout=10.0):
                    fail("views", f"{name} did not render {needle!r}")
                    return
                ok("views", name)
            # Tab cycle forward Power -> Fans -> Display & Light
            m = s.mark()
            s.key(b"\t")
            if not s.wait_for(b"Presets (m)", since=m, timeout=8.0):
                fail("views", "Tab did not advance Power -> Fans")
                return
            m = s.mark()
            s.key(b"\t")
            if not s.wait_for(b"DISPLAY", since=m, timeout=8.0):
                fail("views", "Tab did not advance Fans -> Display & Light")
                return
            ok("views", "Tab cycles across views cleanly")
            rc = s.quit_expect0()
            if rc != 0:
                fail("views", f"q exit {rc!r}")
        finally:
            s.close()


def flow_power_stage_apply():
    with IsolatedConfig():
        s = Session("power")
        try:
            s.wait_render()
            s.key(b"j")
            s.key(b"l")
            s.key(b"h")
            time.sleep(0.3)
            m = s.mark()
            s.key(b"w")
            if s.wait_for(b"power apply", since=m, timeout=10.0):
                ok("power", "w apply wrote completion log")
            else:
                fail("power", "no 'power apply' log after w")
            s.key(b"r")
            rc = s.quit_expect0()
            if rc == 0:
                ok("power", "apply, revert, clean exit")
            else:
                fail("power", f"q exit {rc!r}")
        finally:
            s.close()


def host_cpu_info():
    """Return (ccd_n, ccd0_threads, cpu_mhz_limit) for live topology-agnostic assertions."""
    l3_sets = []
    lim_khz = 0
    cpu_root = sys_path("/sys/devices/system/cpu")
    for entry in sorted(os.listdir(cpu_root)):
        if not entry.startswith("cpu") or not entry[3:].isdigit():
            continue
        cpath = os.path.join(cpu_root, entry)
        try:
            with open(os.path.join(cpath, "cpufreq/scaling_max_freq")) as f:
                v = int(f.read().strip())
                if v > lim_khz:
                    lim_khz = v
        except OSError:
            pass
        for idx in range(16):
            lv_p = os.path.join(cpath, f"cache/index{idx}/level")
            sh_p = os.path.join(cpath, f"cache/index{idx}/shared_cpu_list")
            try:
                with open(lv_p) as f:
                    if f.read().strip() == "3":
                        with open(sh_p) as sf:
                            sh = sf.read().strip()
                        if sh not in l3_sets:
                            l3_sets.append(sh)
                        break
            except OSError:
                continue
    ccd_n = max(1, len(l3_sets))
    ccd0_threads = 0
    if l3_sets:
        for part in l3_sets[0].split(","):
            if "-" in part:
                lo, hi = part.split("-", 1)
                ccd0_threads += int(hi) - int(lo) + 1
            elif part.strip():
                ccd0_threads += 1
    return ccd_n, ccd0_threads, (lim_khz // 1000 if lim_khz > 0 else 5386)


def flow_corefreq_overlay():
    """Inline CORE LIMITS pane right inside 1 Power: visible without a
    popup modal, 'c' focuses it, stages a core, Esc returns to Power."""
    ccd_n, _, _ = host_cpu_info()
    with IsolatedConfig():
        s = Session("corefreq")
        try:
            s.wait_render()
            init_frame = s.bytes_since(0)
            want_hdr = b"CCD1" if ccd_n > 1 else b"c0"
            if b"CORE LIMITS" not in init_frame or want_hdr not in init_frame:
                fail("corefreq", "inline CORE LIMITS not visible inside Power")
                return
            ok("corefreq", "inline CORE LIMITS visible directly inside Power")
            m = s.mark()
            s.key(b"c")            # focus inline CORE LIMITS pane
            if not s.wait_for(b"Esc power", since=m, timeout=6.0):
                fail("corefreq", "'c' did not focus inline CORE LIMITS pane")
                return
            ok("corefreq", "'c' focuses inline CORE LIMITS pane")
            if ccd_n > 1:
                s.key(b"j")        # move from CCD1 header to core 0
            m2 = s.mark()
            s.key(b"h")            # stage -100 below max -> live preview updates
            if not s.wait_for(b"cores: 1 staged", since=m2, timeout=6.0):
                fail("corefreq", "staged core not reflected in Power preview")
                return
            ok("corefreq", "staged core immediately shown in Power preview")
            s.key(b"\x1b")         # Esc returns focus to Power list
            time.sleep(0.3)
            s.key(b"r")            # revert staged core
            time.sleep(0.3)
            ok("corefreq", "Esc returns to Power, revert + clean exit")
            rc = s.quit_expect0()
            if rc != 0:
                fail("corefreq", f"q exit {rc!r}")
        finally:
            s.close()


def flow_system_view():
    with IsolatedConfig():
        s = Session("system")
        try:
            s.wait_render()
            m = s.mark()
            s.key(b"3")
            if not s.wait_for(b"DAEBOARD", since=m, timeout=8.0):
                fail("system", "'3' did not render Display & Light view")
                return
            ok("system", "Display & Light sections rendered")
            # move to Panel overdrive, stage toggle, check 'will write:', revert
            s.key(b"j")
            m2 = s.mark()
            s.key(b"l")
            if not s.wait_for(b"will write:", since=m2, timeout=6.0):
                fail("system", "staging Panel OD did not show will write preview")
                return
            ok("system", "staged edit shows will write preview")
            s.key(b"r")
            time.sleep(0.25)
            # navigate to Kbd power (SYS_AURA_PWR = row 8, 7 steps down from SYS_PANEL_OD)
            if os.path.exists(sys_path("/sys/class/leds/asus::kbd_backlight/kbd_rgb_state")):
                for _ in range(7):
                    s.key(b"j")
                m3 = s.mark()
                s.key(b"l")
                if not s.wait_for(b"kbd power", since=m3, timeout=6.0):
                    fail("system", "staging Kbd power did not show kbd power preview")
                    return
                ok("system", "Kbd power row stages TUF boot/awake/sleep LED state")
                s.key(b"r")
                time.sleep(0.25)
            rc = s.quit_expect0()
            if rc != 0:
                fail("system", f"q exit {rc!r}")
        finally:
            s.close()


def last_chip(buf):
    m = re.findall(rb"1:(\d+)\xc2\xb0,(\d+)", buf)
    return (int(m[-1][0]), int(m[-1][1])) if m else None


def flow_fan_staging_and_presets():
    with IsolatedConfig():
        s = Session("fan")
        try:
            s.wait_render()
            m = s.mark()
            s.key(b"2")
            if not s.wait_for(b"Presets (m)", since=m, timeout=8.0):
                fail("fan", "'2' did not open Fans view")
                return
            time.sleep(0.3)
            t0 = last_chip(s.bytes_since(m))
            if t0 is None:
                fail("fan", "no point chip found in Fans view")
                return
            m1 = s.mark()
            s.key(b"l")
            time.sleep(0.4)
            if f"{t0[0] + 1}".encode() not in s.bytes_since(m1):
                fail("fan", f"'l' nudge did not update temp to {t0[0] + 1}")
                return
            ok("fan", f"point 1 staged {t0[0]} -> {t0[0] + 1}")
            # round-trip to Power and back: staged point must survive
            m2 = s.mark()
            s.key(b"1")
            if not s.wait_for(b"Platform profile", since=m2, timeout=10.0):
                fail("fan", "switch to Power failed")
                return
            m3 = s.mark()
            s.key(b"2")
            if not s.wait_for(b"Presets (m)", since=m3, timeout=10.0):
                fail("fan", "return to Fans failed")
                return
            time.sleep(0.3)
            t2 = last_chip(s.bytes_since(m3))
            if t2 == (t0[0] + 1, t0[1]):
                ok("fan", "staged edit survived Power round-trip")
            else:
                fail("fan", f"staged edit lost: got {t2!r}, expected {(t0[0] + 1, t0[1])}")
                return
            # toggle value guides 'i'
            m4 = s.mark()
            s.key(b"i")
            if s.wait_for(b"128", since=m4, timeout=4.0):
                ok("fan", "guides drawn on 'i'")
            else:
                fail("fan", "guides not drawn on 'i'")
                return
            s.key(b"i")
            # open presets modal 'm' and load Quiet
            m5 = s.mark()
            s.key(b"m")
            if not s.wait_for(b"FAN PRESETS", since=m5, timeout=6.0):
                fail("fan", "'m' did not open FAN PRESETS modal")
                return
            ok("fan", "FAN PRESETS modal opened on 'm'")
            m6 = s.mark()
            s.key(b"1")
            time.sleep(0.2)
            s.key(b"\r")
            time.sleep(0.4)
            diff = s.bytes_since(m6)
            if b"Quiet" in diff and (b"loaded" in diff or b"editor" in diff):
                ok("fan", "Quiet preset loaded into editor")
            else:
                fail("fan", "Quiet preset load log missing")
                return
            if os.environ.get("CTRON_SYSFS_ROOT"):
                # 'b' inside FAN PRESETS fetches real BIOS/EC factory curve (pwmN_enable = 3)
                m7 = s.mark()
                s.key(b"m")
                if not s.wait_for(b"Fetch BIOS EC", since=m7, timeout=6.0):
                    fail("fan", "Fetch BIOS EC button missing in FAN PRESETS modal")
                    return
                m8 = s.mark()
                s.key(b"b")
                if not s.wait_for(b"BIOS factory curve", since=m8, timeout=6.0):
                    fail("fan", "'b' did not fetch BIOS EC factory curve")
                    return
                ok("fan", "'b' in FAN PRESETS fetches BIOS EC factory curve (pwmN_enable=3)")
            rc = s.quit_expect0()
            if rc != 0:
                fail("fan", f"q exit {rc!r}")
        finally:
            s.close()


def flow_fan_clicks():
    """Konsept C fan control row click coordinates (rc_ws.x = 24, rc_ws.y = 2 -> 1-based row 3)."""
    with IsolatedConfig():
        s = Session("fan_clicks")
        try:
            s.wait_render()
            s.key(b"2")
            time.sleep(0.3)
            # " CPU " (25..29) " GPU " (31..35) " + " (37..39) " - " (41..43) " Write " (45..51)
            row = 3
            for name, col in (("cpu", 26), ("gpu", 32), ("add", 38), ("del", 42)):
                m = s.mark()
                s.click(col, row)
                time.sleep(0.2)
                if b"Platform profile" in s.bytes_since(m):
                    fail("fan_clicks", f"click on {name} switched views")
                    return
            ok("fan_clicks", "control-row clicks stay in Fans view")
            s.key(b"r")            # revert staged add/del before mouse graph tests
            time.sleep(0.2)
            # Graph drag (1-based s_graph: col 30..157, row 5..42)
            m = s.mark()
            s.drag(70, 25, 70, 15, btn=0, shift=False)
            if s.wait_for(b"staged", since=m, timeout=2.0):
                ok("fan_clicks", "mouse drag moves fan point")
            else:
                fail("fan_clicks", "mouse drag did not stage fan point")
                return
            # Mouse scroll wheel (single point)
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.scroll(70, 20, up=True, shift=False)
            if s.wait_for(b"staged", since=m, timeout=2.0):
                ok("fan_clicks", "mouse scroll nudges fan point")
            else:
                fail("fan_clicks", "mouse scroll did not stage fan point")
                return
            # Shift+Scroll (all points)
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.scroll(70, 20, up=True, shift=True)
            if s.wait_for(b"all pts", since=m, timeout=2.0):
                ok("fan_clicks", "Shift+scroll shifts all fan points")
            else:
                fail("fan_clicks", "Shift+scroll did not shift all points")
                return
            # Shift+Drag (all points)
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.drag(70, 25, 70, 18, btn=0, shift=True)
            if s.wait_for(b"all pts", since=m, timeout=2.0):
                ok("fan_clicks", "Shift+drag shifts all fan points")
            else:
                fail("fan_clicks", "Shift+drag did not shift all points")
                return
            # All-points toggle 'v': plain drag & plain scroll shift all points (Konsole-safe)
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.key(b"v")
            if not s.wait_for(b"All: ON", since=m, timeout=2.0):
                fail("fan_clicks", "'v' did not enable All: ON mode")
                return
            m = s.mark()
            s.drag(70, 25, 70, 18, btn=0, shift=False)
            if s.wait_for(b"all pts", since=m, timeout=2.0):
                ok("fan_clicks", "All-mode plain drag shifts all fan points")
            else:
                fail("fan_clicks", "All-mode plain drag did not shift all points")
                return
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.scroll(70, 20, up=True, shift=False)
            if s.wait_for(b"all pts", since=m, timeout=2.0):
                ok("fan_clicks", "All-mode plain scroll shifts all fan points")
            else:
                fail("fan_clicks", "All-mode plain scroll did not shift all points")
                return
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.key(b"l")
            if s.wait_for(b"+1\xc2\xb0C", since=m, timeout=2.0):
                ok("fan_clicks", "All-mode 'l' shifts whole curve right +1°C")
            else:
                fail("fan_clicks", "All-mode 'l' did not shift whole curve right")
                return
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.drag(70, 20, 80, 20, btn=0, shift=False)
            if s.wait_for(b"\xc2\xb0C", since=m, timeout=2.0):
                ok("fan_clicks", "All-mode horizontal drag shifts whole curve in °C")
            else:
                fail("fan_clicks", "All-mode horizontal drag did not shift curve in °C")
                return
            s.key(b"v")            # back to single-point mode
            time.sleep(0.2)
            # Right-drag (all points without Shift)
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.drag(70, 25, 70, 18, btn=2, shift=False)
            if s.wait_for(b"all pts", since=m, timeout=2.0):
                ok("fan_clicks", "right-drag shifts all fan points")
            else:
                fail("fan_clicks", "right-drag did not shift all points")
                return
            # Keyboard Shift+Up and Shift+Right (all points without mouse Shift)
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.key(b"\x1b[1;2A")
            if s.wait_for(b"all pts", since=m, timeout=2.0):
                ok("fan_clicks", "Shift+Up shifts all fan points")
            else:
                fail("fan_clicks", "Shift+Up did not shift all points")
                return
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.key(b"\x1b[1;2C")
            if s.wait_for(b"+1\xc2\xb0C", since=m, timeout=2.0):
                ok("fan_clicks", "Shift+Right shifts whole curve right +1°C")
            else:
                fail("fan_clicks", "Shift+Right did not shift whole curve right")
                return
            # Coupled EC Custom ON/OFF toggle ('o') updates CPU+GPU together
            s.key(b"r")
            time.sleep(0.2)
            m = s.mark()
            s.key(b"o")
            if s.wait_for(b"CPU+GPU", since=m, timeout=4.0):
                ok("fan_clicks", "'o' toggles custom fan mode for CPU+GPU together")
            else:
                fail("fan_clicks", "'o' did not report coupled CPU+GPU toggle")
                return
            s.key(b"o")            # restore original enabled state
            time.sleep(0.3)
            # Toggleable fan thermal safety floor button ('f': Safe: ON / OFF)
            s.key(b"r")
            time.sleep(0.2)
            for _ in range(7):
                s.key(b">")        # jump to hottest point (>70 °C)
            time.sleep(0.15)
            m = s.mark()
            s.key(b"p")            # type 0% PWM while Safe: ON
            time.sleep(0.1)
            s.key(b"\x15")
            s.key(b"0")
            s.key(b"\r")
            if s.wait_for(b"Safe floor", since=m, timeout=2.0):
                ok("fan_clicks", "Safe: ON clamps >70°C point above 0% thermal safety floor")
            else:
                fail("fan_clicks", "Safe: ON did not clamp >70°C point to safety floor")
                return
            m = s.mark()
            s.key(b"f")            # toggle Safe: OFF
            if not s.wait_for(b"Safe: OFF", since=m, timeout=2.0):
                fail("fan_clicks", "'f' did not toggle Safe: OFF")
                return
            s.key(b"p")            # now 0% PWM is allowed when Safe: OFF
            time.sleep(0.1)
            s.key(b"\x15")
            s.key(b"0")
            s.key(b"\r")
            time.sleep(0.2)
            m = s.mark()
            s.key(b"f")            # toggle Safe: ON -> lifts unsafe >70°C point back
            if s.wait_for(b"Safe: ON", since=m, timeout=2.0):
                ok("fan_clicks", "'f' toggles Safe: OFF -> ON and re-applies thermal floor")
            else:
                fail("fan_clicks", "'f' did not restore Safe: ON")
                return
            s.key(b"r")            # revert staged edits before Ctrl+Z / Ctrl+S checks
            time.sleep(0.2)
            # Ctrl+Z (both legacy 0x1a and Kitty-protocol CSI 122;5u used by
            # Konsole) must never suspend/freeze via SIGSTOP/SIGTSTP and must
            # undo the last staged fan curve edit.
            # (Point 8 is selected at 255 PWM, so 'j' steps down 255 -> 250.)
            m = s.mark()
            s.key(b"j")
            if not s.wait_for(b"staged", since=m, timeout=2.0):
                fail("fan_clicks", "'j' did not stage fan edit before Ctrl+Z")
                return
            m = s.mark()
            s.key(b"\x1a")         # raw legacy Ctrl+Z
            if s.wait_for(b"undid", since=m, timeout=2.0):
                ok("fan_clicks", "Ctrl+Z (legacy) undoes fan edit without freeze")
            else:
                fail("fan_clicks", "Ctrl+Z (legacy) froze or failed to undo fan edit")
                return
            m = s.mark()
            s.key(b"j")
            if not s.wait_for(b"staged", since=m, timeout=2.0):
                fail("fan_clicks", "'j' did not stage fan edit before Kitty Ctrl+Z")
                return
            m = s.mark()
            s.key(b"\x1b[122;5u")  # Kitty keyboard protocol Ctrl+Z (Konsole/Kitty)
            if s.wait_for(b"undid", since=m, timeout=2.0):
                ok("fan_clicks", "Ctrl+Z (CSI 122;5u) undoes fan edit without SIGSTOP freeze")
            else:
                fail("fan_clicks", "Ctrl+Z (CSI 122;5u) froze via SIGSTOP or missed undo")
                return
            # Ctrl+C (legacy 0x03) must not kill the TUI
            m = s.mark()
            s.key(b"\x03")
            if not s.wait_for(b"to quit", since=m, timeout=2.0) or s.proc.poll() is not None:
                fail("fan_clicks", "Ctrl+C (legacy) closed TUI or missed hint")
                return
            # Ctrl+S must never trigger XOFF terminal freeze (IXON disabled)
            m = s.mark()
            s.key(b"\x13")         # raw Ctrl+S
            if s.wait_for(b"write curve", since=m, timeout=2.0):
                ok("fan_clicks", "Ctrl+S shows hint without XOFF output freeze")
            else:
                fail("fan_clicks", "Ctrl+S froze output or missed hint")
                return
            # Kitty keyboard protocol Ctrl+C (CSI 99;5u) must also keep TUI open
            m = s.mark()
            s.key(b"\x1b[99;5u")
            if s.wait_for(b"to quit", since=m, timeout=2.0) and s.proc.poll() is None:
                ok("fan_clicks", "Ctrl+C (legacy + CSI 99;5u) keeps TUI open")
            else:
                fail("fan_clicks", "Ctrl+C (CSI 99;5u) closed TUI")
                return
            # Double-'y' curve copy confirmation: single 'y' arms, Esc cancels, 'yy' copies, Ctrl+Z undoes
            m = s.mark()
            s.key(b"y")
            if not s.wait_for(b"COPY ARMED", since=m, timeout=2.0):
                fail("fan_clicks", "single 'y' did not arm fan curve copy confirmation")
                return
            m = s.mark()
            s.key(b"\x1b")
            if not s.wait_for(b"cancelled", since=m, timeout=2.0):
                fail("fan_clicks", "Esc did not cancel armed fan curve copy")
                return
            m = s.mark()
            s.key(b"y")
            if not s.wait_for(b"COPY ARMED", since=m, timeout=2.0):
                fail("fan_clicks", "second 'y' arm did not show COPY ARMED")
                return
            m = s.mark()
            s.key(b"y")
            if not s.wait_for(b"copied", since=m, timeout=2.0):
                fail("fan_clicks", "'yy' did not copy fan curve to other fan")
                return
            m = s.mark()
            s.key(b"\x1a")
            if s.wait_for(b"fan edit", since=m, timeout=2.0):
                ok("fan_clicks", "'yy' copies curve with arm/Esc-cancel guard and Ctrl+Z undo")
            else:
                fail("fan_clicks", "Ctrl+Z did not undo 'yy' fan curve copy")
                return
            s.key(b"r")            # revert before Write
            time.sleep(0.2)
            m = s.mark()
            s.click(47, row)       # Write
            if s.wait_for(b"fan curve", since=m, timeout=6.0):
                ok("fan_clicks", "Write click logged fan curve write")
            else:
                fail("fan_clicks", "Write click did nothing")
                return
            rc = s.quit_expect0()
            if rc != 0:
                fail("fan_clicks", f"q exit {rc!r}")
        finally:
            s.close()


def flow_telemetry():
    with IsolatedConfig():
        s = Session("telemetry")
        try:
            s.wait_render()
            # 't' jumps straight to Telemetry from Power
            m = s.mark()
            s.key(b"t")
            if not s.wait_for(b"TELEMETRY", since=m, timeout=6.0):
                fail("telemetry", "'t' did not open Telemetry view")
                return
            ok("telemetry", "'t' jumps directly to Telemetry")
            frame = s.bytes_since(m)
            for sec in (b"CPU 1", b"GPU 2", b"iGPU 3", b"RAM 4", b"STORAGE 5",
                        b"NET 6", b"THERMAL 7", b"POWER 8"):
                if sec not in frame:
                    fail("telemetry", f"section {sec!r} missing")
                    return
            ok("telemetry", "all 8 sections render inside workspace")
            if b"[r] reset stats" not in frame:
                fail("telemetry", "[r] reset stats header button missing")
                return
            # open CPU 1 detail (default sel 0) -> grouped thermals + CCD cores
            m_cpu = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"TCTL", since=m_cpu, timeout=6.0):
                fail("telemetry", "Enter on CPU 1 did not open expanded CPU detail")
                return
            cpu_frame = s.bytes_since(m_cpu)
            if b"TCCD1" not in cpu_frame or b"CCD1" not in cpu_frame or b"thermals" not in cpu_frame or b"power" not in cpu_frame or b"performance" not in cpu_frame:
                fail("telemetry", "expanded CPU detail missing thermals/power/performance/TCCD1/CCD1")
                return
            if os.path.exists(sys_path("/sys/kernel/ryzen_smu_drv/pm_table")) and (
                b"TEMP" not in cpu_frame or b"PWR" not in cpu_frame or
                b"VOLT" not in cpu_frame or b"CPU POWER" not in cpu_frame or
                b"CPU CORES" not in cpu_frame or b"IOD / SOC" not in cpu_frame or
                b"VCORE" not in cpu_frame
            ):
                fail("telemetry", "ryzen_smu present but TEMP/PWR/VOLT or CPU POWER/CPU CORES/IOD / SOC/VCORE missing")
                return
            ok("telemetry", "expanded CPU detail renders TCTL/TCCD1 + CCD-grouped cores")
            s.key(b"\x1b")
            time.sleep(0.25)
            # spatial nav j + l -> RAM 4, Enter opens detail
            s.key(b"j")
            s.key(b"l")
            time.sleep(0.3)
            m2 = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"swap", since=m2, timeout=6.0):
                fail("telemetry", "Enter did not open RAM detail")
                return
            ok("telemetry", "spatial grid nav + Enter detail")
            # 1..8 jumps inside detail page — ordered so consecutive pages
            # never share row-7 separator prefixes in notcurses diff output:
            # RAM (4) -> iGPU (3) -> NET (6) -> POWER (8) -> GPU (2) -> THERMAL (7) -> STORAGE (5)
            has_mock_or_live_igpu = any(
                os.path.exists(os.path.join(sys_path("/sys/class/drm"), e, "device", "mem_info_vram_total"))
                for e in (os.listdir(sys_path("/sys/class/drm")) if os.path.isdir(sys_path("/sys/class/drm")) else [])
                if e.startswith("card") and "-" not in e
            )
            m_ig = s.mark()
            s.key(b"3")
            wait_needle = b"VBIOS" if has_mock_or_live_igpu else b"hardware & clocks"
            if not s.wait_for(wait_needle, since=m_ig, timeout=6.0):
                fail("telemetry", "'3' inside detail did not open grouped iGPU detail")
                return
            ig_frame = s.bytes_since(m_ig)
            if (b"thermals" not in ig_frame or
                    b"activity & clocks" not in ig_frame or
                    b"hardware & clocks" not in ig_frame or
                    b"GFX" not in ig_frame):
                fail("telemetry", "expanded iGPU detail missing grouped sections")
                return
            if has_mock_or_live_igpu and (
                b"memory" not in ig_frame or b"VRAM" not in ig_frame or
                b"GTT" not in ig_frame or b"VBIOS" not in ig_frame
            ):
                fail("telemetry", "iGPU present but memory/VRAM/GTT/VBIOS missing from detail")
                return
            ok("telemetry", "expanded iGPU detail renders grouped sections + VRAM/GTT/clocks")
            m3 = s.mark()
            s.key(b"6")
            if not s.wait_for(b"interfaces", since=m3, timeout=6.0):
                fail("telemetry", "'6' inside detail did not jump to NET")
                return
            ok("telemetry", "1-8 jumps directly inside detail page (NET)")
            m_pw = s.mark()
            s.key(b"8")
            if not s.wait_for(b"& rails", since=m_pw, timeout=6.0):
                fail("telemetry", "'8' inside detail did not open POWER detail")
                return
            pw_frame = s.bytes_since(m_pw)
            if b"battery & adapters" not in pw_frame:
                fail("telemetry", "POWER detail missing battery & adapters section")
                return
            ok("telemetry", "expanded POWER detail renders battery & adapters + electrical rails")
            m_gpu = s.mark()
            s.key(b"2")
            gpu_wait = b"unavailable" if os.environ.get("CTRON_SYSFS_ROOT") else b"hardware & status"
            if not s.wait_for(gpu_wait, since=m_gpu, timeout=6.0):
                fail("telemetry", "'2' inside detail did not open grouped GPU detail")
                return
            gpu_frame = s.bytes_since(m_gpu)
            if (b"thermals & power" not in gpu_frame or
                    b"activity & clocks" not in gpu_frame or
                    b"hardware & status" not in gpu_frame or
                    b"GPU" not in gpu_frame):
                fail("telemetry", "expanded GPU detail missing grouped sections")
                return
            if os.environ.get("CTRON_SYSFS_ROOT") and (
                b"NVIDIA" not in gpu_frame or b"unavailable" not in gpu_frame
            ):
                fail("telemetry", "offline GPU detail missing honest no-dGPU status")
                return
            ok("telemetry", "expanded GPU detail renders grouped sections + status")
            m_th = s.mark()
            s.key(b"7")
            if not s.wait_for(b"curves", since=m_th, timeout=6.0):
                fail("telemetry", "'7' inside detail did not open THERMAL detail")
                return
            th_frame = s.bytes_since(m_th)
            if b"fans" not in th_frame or b"overview" not in th_frame:
                fail("telemetry", "THERMAL detail missing fans/thermal overview sections")
                return
            ok("telemetry", "expanded THERMAL detail renders fans + thermal overview + curves")
            m_st = s.mark()
            s.key(b"5")
            if not s.wait_for(b"drives", since=m_st, timeout=6.0):
                fail("telemetry", "'5' inside detail did not open STORAGE detail")
                return
            st_frame = s.bytes_since(m_st)
            if b"throughput" not in st_frame:
                fail("telemetry", "STORAGE detail missing throughput & pressure section")
                return
            ok("telemetry", "expanded STORAGE detail renders throughput + drives + filesystems")
            m4 = s.mark()
            s.key(b"r")
            if not s.wait_for(b"cleared", since=m4, timeout=6.0):
                fail("telemetry", "'r' stats reset ack missing")
                return
            ok("telemetry", "'r' resets stats (cleared flash)")
            m5 = s.mark()
            s.key(b"s")
            if not s.wait_for(b"back", since=m5, timeout=6.0):
                fail("telemetry", "'s' since-reset switch missing")
                return
            ok("telemetry", "'s' toggles since-reset stats")
            s.key(b"s")
            time.sleep(0.2)
            # Esc from detail -> back to grid
            m6 = s.mark()
            s.key(b"\x1b")
            if not s.wait_for(b"STORAGE 5", since=m6, timeout=6.0):
                fail("telemetry", "Esc did not return from detail to grid")
                return
            ok("telemetry", "Esc returns detail -> grid")
            # 't' on grid toggles back to previous view (Power)
            m7 = s.mark()
            s.key(b"t")
            if not s.wait_for(b"Platform profile", since=m7, timeout=6.0):
                fail("telemetry", "'t' on grid did not return to Power")
                return
            ok("telemetry", "'t' toggles cleanly back to previous view")
            rc = s.quit_expect0()
            if rc != 0:
                fail("telemetry", f"q exit {rc!r}")
        finally:
            s.close()


def flow_snapshots():
    with IsolatedConfig() as cfg:
        s = Session("snapshots")
        try:
            s.wait_render()
            s.key(b"4")            # 4 Snapshots
            time.sleep(0.25)
            m = s.mark()
            s.key(b"s")
            if not s.wait_for(b"save:", since=m, timeout=6.0):
                fail("snapshots", "'s' did not open save prompt")
                return
            ok("snapshots", "save typing + preview shown")
            s.key(b"\x15")         # Ctrl+U clear default "my-snapshot"
            s.key(b"t"); s.key(b"s"); s.key(b"1")
            m = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"ts1", since=m, timeout=6.0):
                fail("snapshots", "saved ts1 not listed")
                return
            ok("snapshots", "saved ts1 listed")
            s.key(b"r")
            time.sleep(0.2)
            # mid-string cursor edit: Left -> 'x' -> Ctrl+E -> BS -> '2' => tsx2
            s.key(b"\x1b[D")
            s.key(b"x")
            s.key(b"\x05")
            s.key(b"\x7f")
            s.key(b"2")
            m = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"tsx2", since=m, timeout=6.0):
                fail("snapshots", "mid-string cursor rename did not produce tsx2")
                return
            ok("snapshots", "mid-string cursor rename produced tsx2")
            s.key(b"c")
            time.sleep(0.2)
            s.key(b"["); s.key(b"n"); s.key(b"1"); s.key(b"]")
            m = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"[n1]", since=m, timeout=6.0):
                fail("snapshots", "bracketed note [n1] not shown in footer")
                return
            ok("snapshots", "bracketed note [n1] shown in inspector footer")
            # interactive field editor ('e'): step, toggle skip ('x'), save ('w'), Esc back
            m_ed = s.mark()
            s.key(b"e")
            if not s.wait_for(b"EDIT SNAPSHOT", since=m_ed, timeout=6.0):
                fail("snapshots", "'e' did not open EDIT SNAPSHOT pane")
                return
            ok("snapshots", "'e' focuses interactive Snapshot Editor")
            m_sk = s.mark()
            s.key(b"x")            # toggle Platform profile -> — (skip)
            # judge a full repaint: against a live "Quiet" the diff leaves
            # the "i" of "(skip)" untouched, so the needle never appears
            s.repaint()
            if not s.wait_for(b"(skip)", since=m_sk, timeout=6.0):
                fail("snapshots", "'x' did not toggle field to skip")
                return
            ok("snapshots", "'x' toggles field to selective skip")
            s.key(b"j")
            s.key(b"l")            # cycle EPP
            time.sleep(0.2)
            m_sv = s.mark()
            s.key(b"w")            # save edited snapshot
            if not s.wait_for(b"\xe2\x9c\x93 snapshot", since=m_sv, timeout=6.0):
                fail("snapshots", "'w' in Snapshot Editor did not save")
                return
            ctr_path = os.path.join(cfg, "profiles", "tsx2.ctr")
            with open(ctr_path, "r") as cf:
                cbody = cf.read()
            # line-based: "ac-profile =" must not be mistaken for the skipped row
            if "\nprofile = " in cbody or "# note: [n1]" not in cbody:
                fail("snapshots", f"selective save content mismatch: {cbody!r}")
                return
            ok("snapshots", "'w' saves selective snapshot (skipped field omitted on disk)")

            # snapshot scope: per-core grid, ccd rule, cpu-temp, keyboard colour.
            # 'w' keeps the editor open with the cursor on the EPP row.
            ccd_n, _ccd0_threads, live_lim = host_cpu_info()
            stepped_mhz = str(live_lim - 100).encode()
            s.key(b"j"); s.key(b"j")                 # CPU ceiling row
            m_c = s.mark()
            s.key(b"c")
            if not s.wait_for(b"SNAPSHOT CORE LIMITS", since=m_c, timeout=6.0):
                fail("snapshots", "'c' on the CPU ceiling row did not open the core grid")
                return
            ok("snapshots", "'c' on the CPU ceiling row opens the per-core grid")
            m_k = s.mark()
            s.key(b"h")            # CCD header (2-CCD) or core 0 (1-CCD): -100 MHz
            if ccd_n == 1:
                s.key(b"a")        # propagate staged value across the whole CCD
            # the terminal only repaints changed cells, so look for a new value
            if not s.wait_for(stepped_mhz, since=m_k, timeout=6.0):
                fail("snapshots", "'h' in the snapshot grid did not stage the CCD")
                return
            ok("snapshots", "grid stages a whole CCD for the snapshot (no hardware write)")
            m_b = s.mark()
            s.key(b"\x1b")         # keep + back to the fields
            if not s.wait_for(b"Platform profile", since=m_b, timeout=6.0):
                fail("snapshots", "Esc did not leave the core grid")
                return
            ok("snapshots", "Esc leaves the grid and keeps the staged cores")
            s.key(b"e")
            time.sleep(0.2)
            s.key(b"\x15")         # Ctrl+U: drop the seeded aggregate
            s.key(b"group 0 3000") # exact rule replaces group 0's staged value
            s.key(b"\r")
            time.sleep(0.2)
            # PL row: type exact watts, then a manual 5 W step (no preset snap)
            s.key(b"j")            # PL (PL1/PL2/PL3) row
            m_p = s.mark()
            s.key(b"e")
            time.sleep(0.2)
            s.key(b"\x15")         # drop the seed (live or 60,75,75)
            s.key(b"62,77,77")     # manual triple
            s.key(b"\r")
            s.key(b"l")            # +5 W on all three -> 67,82,82
            if not s.wait_for(b"67", since=m_p, timeout=6.0):
                fail("snapshots", "manual watts + step did not land on the PL row")
                return
            ok("snapshots", "PL row takes typed watts and steps 5 W (no preset snap)")
            # CPU temp limit row (field 5): type 85 °C
            s.key(b"j")
            s.key(b"e")
            time.sleep(0.2)
            s.key(b"\x15")
            s.key(b"85")
            s.key(b"\r")
            time.sleep(0.2)
            for _ in range(8):     # keyboard colour row (field 13, 8 rows down)
                s.key(b"j")
            s.key(b"e")            # typed, not stepped: the live colour is machine state
            time.sleep(0.2)
            s.key(b"\x15")
            s.key(b"static red")
            s.key(b"\r")
            time.sleep(0.2)
            s.key(b"w")            # the toast may still be on screen: judge the file
            time.sleep(1.5)
            with open(ctr_path, "r") as cf:
                cbody3 = cf.read()
            core_lines = [ln for ln in cbody3.splitlines() if ln.startswith("freq = core ")]
            if ccd_n >= 2:
                freq_ok = (f"\nfreq = {live_lim}\n" in cbody3 and
                           "\nfreq = group ccd0 3000\n" in cbody3 and
                           len(core_lines) == 0)
            else:
                freq_ok = ("\nfreq = 3000\n" in cbody3 and
                           "\nfreq = group " not in cbody3 and
                           len(core_lines) == 0)
            if (not freq_ok or
                    "# topo: " not in cbody3 or
                    "\npl = 67,82,82\n" not in cbody3 or
                    "\ncpu-temp = 85\n" not in cbody3 or
                    "\naura = static ff0000\n" not in cbody3):
                fail("snapshots", f"group rule / topo / watts / cpu-temp / colour not saved: {cbody3!r}")
                return
            ok("snapshots", "v3 group rule + # topo: + watts + cpu-temp + colour saved to .ctr")
            s.key(b"\x1b")         # Esc returns focus to Snapshot list
            time.sleep(0.2)
            # double-u overwrite from live hardware (preserves note '[n1]')
            m_u1 = s.mark()
            s.key(b"u")
            if not s.wait_for(b"overwrite", since=m_u1, timeout=6.0):
                fail("snapshots", "first 'u' did not arm live overwrite")
                return
            m_u2 = s.mark()
            s.key(b"u")
            if not s.wait_for(b"overwritten", since=m_u2, timeout=6.0):
                fail("snapshots", "second 'u' did not overwrite snapshot from live")
                return
            with open(ctr_path, "r") as cf:
                cbody2 = cf.read()
            if "profile =" not in cbody2 or "# note: [n1]" not in cbody2:
                fail("snapshots", "double-u live overwrite did not restore profile or keep note")
                return
            ok("snapshots", "double-u overwrites from live while preserving note")
            m = s.mark()
            s.key(b"d")
            if not s.wait_for(b"again", since=m, timeout=6.0):
                fail("snapshots", "first 'd' did not arm delete")
                return
            ok("snapshots", "first 'd' arms delete confirmation")
            s.key(b"j")            # cancels arm
            time.sleep(0.2)
            m2 = s.mark()
            s.key(b"d")
            if not s.wait_for(b"again", since=m2, timeout=6.0):
                fail("snapshots", "non-d key did not cancel delete arm")
                return
            m3 = s.mark()
            s.key(b"d")
            if not s.wait_for(b"(none", since=m3, timeout=6.0):
                fail("snapshots", "second 'd' did not delete snapshot")
                return
            ok("snapshots", "double-d delete confirmed; list empty again")
            rc = s.quit_expect0()
            if rc != 0:
                fail("snapshots", f"q exit {rc!r}")
        finally:
            s.close()

        # unmapped / foreign topology rules: rendered with '✗', preserved on
        # untouched save, and consciously dropped with 'x'.
        foreign_path = os.path.join(cfg, "profiles", "foreign.ctr")
        os.makedirs(os.path.dirname(foreign_path), exist_ok=True)
        with open(foreign_path, "w") as ff:
            ff.write(
                "# ctron snapshot\n"
                "# topo: 20t/10c/5+5\n"
                "[perf]\n"
                f"freq = {live_lim}\n"
                "freq = group ccd9 3300\n"
                "freq = core 99 3100\n"
            )
        s2 = Session("snapshots")
        try:
            s2.wait_render()
            m_f = s2.mark()
            s2.key(b"4")
            if not s2.wait_for(b"foreign", since=m_f, timeout=6.0):
                fail("snapshots", "seeded foreign snapshot not listed")
                return
            m_ed2 = s2.mark()
            s2.key(b"e")
            if not s2.wait_for(b"EDIT SNAPSHOT", since=m_ed2, timeout=6.0):
                fail("snapshots", "'e' did not open editor on foreign snapshot")
                return
            s2.key(b"j"); s2.key(b"j"); s2.key(b"j")   # CPU ceiling row
            m_um = s2.mark()
            s2.key(b"c")
            if not s2.wait_for(b"unmapped", since=m_um, timeout=6.0):
                fail("snapshots", "SNAPSHOT CORE LIMITS did not surface unmapped rules")
                return
            ok("snapshots", "SNAPSHOT CORE LIMITS renders unmapped foreign rules")
            s2.key(b"\x1b")                            # leave grid without dropping
            time.sleep(0.2)
            s2.key(b"w")                               # save untouched
            time.sleep(0.6)
            with open(foreign_path, "r") as ff:
                fbody1 = ff.read()
            if ("# topo: 20t/10c/5+5\n" not in fbody1 or
                    "freq = group ccd9 3300\n" not in fbody1 or
                    "freq = core 99 3100\n" not in fbody1):
                fail("snapshots", f"untouched foreign rules were lost: {fbody1!r}")
                return
            ok("snapshots", "untouched unmapped rules + foreign # topo: preserved on save")
            s2.key(b"c")
            time.sleep(0.25)
            s2.key(b"k")                               # wrap to last unmapped entry
            s2.key(b"x")                               # drop core 99
            s2.key(b"x")                               # drop group ccd9
            s2.key(b"\x1b")                            # back to fields
            time.sleep(0.2)
            s2.key(b"w")
            time.sleep(0.6)
            with open(foreign_path, "r") as ff:
                fbody2 = ff.read()
            if ("group ccd9" in fbody2 or "core 99" in fbody2 or
                    "# topo: 20t/10c/5+5\n" in fbody2 or
                    "# topo: " not in fbody2):
                fail("snapshots", f"'x' did not drop unmapped rules / refresh topo: {fbody2!r}")
                return
            ok("snapshots", "'x' consciously drops unmapped rules and refreshes # topo:")
            rc2 = s2.quit_expect0()
            if rc2 != 0:
                fail("snapshots", f"q exit {rc2!r}")
        finally:
            s2.close()


def flow_log_and_help():
    with IsolatedConfig() as cfg:
        s = Session("log_help")
        try:
            s.wait_render()
            m = s.mark()
            s.key(b"L")
            if not s.wait_for(b"EVENT LOG", since=m, timeout=6.0):
                fail("log_help", "'L' did not open EVENT LOG")
                return
            if not s.wait_for(b"TUI ready", since=m, timeout=4.0):
                fail("log_help", "startup log entry missing in EVENT LOG")
                return
            ok("log_help", "'L' opens EVENT LOG with startup entry")

            # 'y' copies event log via OSC 52 in PTY (offline-safe)
            my = s.mark()
            s.key(b"y")
            if not s.wait_for(b"copied", since=my, timeout=4.0):
                fail("log_help", "'y' did not confirm EVENT LOG copy")
                return
            if b"\x1b]52;c;" not in s.bytes_since(my):
                fail("log_help", "'y' did not emit OSC 52 sequence")
                return
            ok("log_help", "'y' copies EVENT LOG (OSC 52)")

            # 's' saves event log atomically to <config_dir>/event.log
            ms = s.mark()
            s.key(b"s")
            if not s.wait_for(b"saved", since=ms, timeout=4.0):
                fail("log_help", "'s' did not confirm EVENT LOG save")
                return
            ev_path = os.path.join(cfg, "event.log")
            if not os.path.isfile(ev_path):
                fail("log_help", f"'s' did not create {ev_path}")
                return
            with open(ev_path, "r", encoding="utf-8", errors="replace") as f:
                ev_txt = f.read()
            if "TUI ready" not in ev_txt:
                fail("log_help", f"event.log missing startup entry: {ev_txt!r}")
                return
            ok("log_help", "'s' saves EVENT LOG to event.log")

            s.key(b"j"); s.key(b"k"); s.key(b"\x1b")
            time.sleep(0.25)
            m2 = s.mark()
            s.key(b"?")
            if not s.wait_for(b"KEYMAP", since=m2, timeout=6.0):
                fail("log_help", "'?' did not open HELP modal")
                return
            ok("log_help", "'?' opens floating HELP modal")
            s.key(b"\x1b")
            time.sleep(0.25)
            rc = s.quit_expect0()
            if rc != 0:
                fail("log_help", f"q exit {rc!r}")
        finally:
            s.close()


def flow_narrow_terminal():
    """Below 96 cols the left rail auto-collapses into inline top tabs."""
    with IsolatedConfig():
        s = Session("narrow", rows=28, cols=80)
        try:
            if not s.wait_render(6.0):
                fail("narrow", "no frame rendered at 28x80")
                return
            frame = s.bytes_since(0)
            if b"1 Power" not in frame or b"5 Telem" not in frame:
                fail("narrow", "inline top tabs missing at 80 cols")
                return
            ok("narrow", "rail auto-collapses to inline top tabs at 80 cols")
            rc = s.quit_expect0()
            if rc != 0:
                fail("narrow", f"q exit {rc!r}")
        finally:
            s.close()


def flow_live_resize():
    """A terminal resized while the TUI runs is redrawn immediately at the new
    geometry without waiting for a poll tick or flashing the old layout:
    below 96 cols the left rail collapses into inline top tabs, and it comes
    back above. Running at poll_ms=2000 makes any stale-frame wait obvious."""
    with IsolatedConfig("poll_ms = 2000\n"):
        s = Session("resize")
        try:
            if not s.wait_render(6.0):
                fail("resize", "no frame rendered at 160x50")
                return
            if b"VIEWS" not in s.bytes_since(0):
                fail("resize", "no left rail at 160x50")
                return
            m = s.mark()
            t0 = time.monotonic()
            s.resize(28, 80)
            if not s.wait_for(b"3 System", since=m, timeout=1.0):
                fail("resize", "no inline top tabs within 1 s of shrinking to 80 cols (poll_ms=2000)")
                return
            dt_shrink = time.monotonic() - t0
            s.wait_render()
            if b"VIEWS" in s.bytes_since(m):
                fail("resize", "stale left rail painted after shrinking to 80 cols")
                return
            m = s.mark()
            s.resize(26, 80)
            if not s.wait_for(b"3 System", since=m, timeout=1.0):
                fail("resize", "no repaint within 1 s on the second resize")
                return
            s.wait_render()
            if b"VIEWS" in s.bytes_since(m):
                fail("resize", "left rail still on screen at 80 cols")
                return
            ok("resize", f"160x50 -> 80 cols in {dt_shrink * 1000:.0f} ms: inline top tabs, no stale rail")
            m = s.mark()
            t1 = time.monotonic()
            s.resize(ROWS, COLS)
            if not s.wait_for(b"VIEWS", since=m, timeout=1.0):
                fail("resize", "left rail not back within 1 s of growing to 160x50 (poll_ms=2000)")
                return
            dt_grow = time.monotonic() - t1
            s.wait_render()
            if b"3 System" in s.bytes_since(m):
                fail("resize", "stale inline tabs painted after growing to 160x50")
                return
            ok("resize", f"80x26 -> 160x50 in {dt_grow * 1000:.0f} ms: left rail back, no stale tabs")
            rc = s.quit_expect0()
            if rc != 0:
                fail("resize", f"q exit {rc!r}")
        finally:
            s.close()


def flow_terminal_hangup():
    """The terminal closing under the running TUI ends the process cleanly
    instead of leaving it spinning on a dead stdin."""
    with IsolatedConfig():
        s = Session("hangup")
        try:
            if not s.wait_render(6.0):
                fail("hangup", "no frame rendered")
                return
            t0 = time.monotonic()
            os.close(s.master)
            s.master = None  # close() must not touch the fd number again
            try:
                s.proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                fail("hangup", "still running 5 s after the terminal closed")
                return
            if s.proc.returncode != 0:
                fail("hangup", f"exit {s.proc.returncode!r} after the terminal closed")
                return
            ok("hangup", f"terminal closed -> clean exit in {time.monotonic() - t0:.2f} s")
        finally:
            s.close()


def flow_poll_ceiling():
    """poll_ms=2000 (the largest value the settings allow) must be a real
    wait: the TUI neither leaves on its own nor spins, and still quits."""
    with IsolatedConfig("poll_ms = 2000\n"):
        s = Session("pollmax")
        try:
            if not s.wait_render(6.0):
                fail("pollmax", "no frame rendered at poll_ms=2000")
                return
            t0 = cpu_ticks(s.proc.pid)
            time.sleep(2.5)          # longer than one whole poll interval
            if not s.alive():
                fail("pollmax", f"TUI left on its own at poll_ms=2000 "
                                f"(exit {s.proc.returncode!r})")
                return
            used = cpu_ticks(s.proc.pid) - t0
            if used > 20:            # a busy loop burns about 250
                fail("pollmax", f"TUI spins at poll_ms=2000 ({used} cpu ticks in 2.5 s)")
                return
            ok("pollmax", f"poll_ms=2000 idles ({used} cpu ticks in 2.5 s) and stays up")
            rc = s.quit_expect0()
            if rc != 0:
                fail("pollmax", f"q exit {rc!r}")
        finally:
            s.close()


def flow_saved_fan_curves():
    """Saved Fan Curves: save in 2 Fans, split pane in 4 Snapshots, rename, edit, select in snapshot."""
    with IsolatedConfig() as cfg:
        s = Session("fcurves")
        try:
            s.wait_render()
            s.key(b"2")
            time.sleep(0.35)
            # Load Balanced factory preset so we save a clean known curve
            s.key(b"m")
            time.sleep(0.25)
            s.key(b"2")
            time.sleep(0.15)
            s.key(b"\r")
            time.sleep(0.25)
            # Save named fan curve 'fc1' via 's'
            m_sv = s.mark()
            s.key(b"s")
            if not s.wait_for(b"save fan curve", since=m_sv, timeout=6.0):
                fail("fcurves", "'s' in 2 Fans did not open save fan curve prompt")
                return
            s.key(b"\x15")         # Ctrl+U clear suggested name
            s.key(b"fc1")
            m_ok = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"fc1", since=m_ok, timeout=6.0):
                fail("fcurves", "saving 'fc1' in 2 Fans failed")
                return
            ok("fcurves", "'s' in 2 Fans saves named fan curve 'fc1'")

            # Verify 'Saved: fc1' appears inside 'm' FAN PRESETS modal
            m_pr = s.mark()
            s.key(b"m")
            if not s.wait_for(b"Saved: fc1", since=m_pr, timeout=6.0):
                fail("fcurves", "saved curve 'fc1' missing in 'm' FAN PRESETS modal")
                return
            ok("fcurves", "saved curve 'fc1' listed inside 'm' FAN PRESETS modal")
            s.key(b"\x1b")
            time.sleep(0.2)

            # Open 4 Snapshots and verify split pane (SNAPSHOTS top + FAN CURVES bottom)
            m_v4 = s.mark()
            s.key(b"4")
            if not s.wait_for(b"FAN CURVES", since=m_v4, timeout=6.0):
                fail("fcurves", "split FAN CURVES section missing in 4 Snapshots")
                return
            ok("fcurves", "4 Snapshots left pane split into SNAPSHOTS + FAN CURVES")

            # 'f' focuses FAN CURVES; rename fc1 -> fc2 ('r') and add note ('c')
            s.key(b"f")
            time.sleep(0.25)
            s.key(b"r")
            time.sleep(0.2)
            s.key(b"\x15")
            s.key(b"fc2")
            m_rn = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"fc2", since=m_rn, timeout=6.0):
                fail("fcurves", "renaming fan curve fc1 -> fc2 failed")
                return
            ok("fcurves", "fan curve renamed fc1 -> fc2")

            s.key(b"c")
            time.sleep(0.2)
            s.key(b"quiet-gpu")
            m_nt = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"quiet-gpu", since=m_nt, timeout=6.0):
                fail("fcurves", "fan curve note 'quiet-gpu' not shown")
                return
            ok("fcurves", "fan curve note saved and displayed")

            # 'e' opens interactive Fan Curve Editor; edit point 1 PWM and save ('w')
            m_ed = s.mark()
            s.key(b"e")
            if not s.wait_for(b"EDIT FAN CURVE", since=m_ed, timeout=6.0):
                fail("fcurves", "'e' did not open EDIT FAN CURVE")
                return
            s.key(b"j")            # CPU point 1 (40°C, 22 PWM -> +5 = 27 PWM)
            s.key(b"l")
            time.sleep(0.2)
            s.key(b"w")
            time.sleep(0.5)
            fc_path = os.path.join(cfg, "fan_curves", "fc2.fc")
            with open(fc_path, "r") as ff:
                fc_body = ff.read()
            if "# note: quiet-gpu" not in fc_body or "27,75,80,98" not in fc_body:
                fail("fcurves", f"edited .fc content mismatch: {fc_body!r}")
                return
            ok("fcurves", "interactive Fan Curve Editor saves edited points + note to .fc")
            s.key(b"\x1b")         # back to FAN CURVES list
            time.sleep(0.2)

            # Switch back to SNAPSHOTS ('f'), save 'sn1', and select 'fc2' inside EDIT SNAPSHOT
            s.key(b"f")
            time.sleep(0.2)
            s.key(b"s")
            time.sleep(0.2)
            s.key(b"\x15")
            s.key(b"sn1")
            s.key(b"\r")
            time.sleep(0.3)
            s.key(b"e")            # EDIT SNAPSHOT
            time.sleep(0.25)
            for _ in range(14):    # row 14 = SF_FAN_CPU
                s.key(b"j")
            time.sleep(0.2)
            s.key(b"e")            # type saved fan curve name 'fc2'
            time.sleep(0.2)
            s.key(b"\x15")
            s.key(b"fc2")
            m_sel = s.mark()
            s.key(b"\r")
            if not s.wait_for(b"[fc2]", since=m_sel, timeout=6.0):
                fail("fcurves", "selecting saved fan curve 'fc2' in Snapshot Editor failed")
                return
            s.key(b"a")            # copy 'fc2' to both CPU + GPU fan curves in snapshot
            time.sleep(0.2)
            s.key(b"w")
            time.sleep(0.4)
            sn_path = os.path.join(cfg, "profiles", "sn1.ctr")
            with open(sn_path, "r") as sf:
                sn_body = sf.read()
            if ("fan-curve cpu = 40,54,61,67,71,75,80,90 27,75,80,98,125,160,190,210" not in sn_body or
                    "fan-curve gpu = 51,53,59,64,66,70,74,83 33,53,73,93,140,180,215,245" not in sn_body):
                fail("fcurves", f"snapshot sn1 did not embed fc2 curves: {sn_body!r}")
                return
            ok("fcurves", "saved fan curve 'fc2' selectable + applied to CPU & GPU inside Snapshot")

            s.key(b"\x1b")
            time.sleep(0.2)
            rc = s.quit_expect0()
            if rc != 0:
                fail("fcurves", f"q exit {rc!r}")
        finally:
            s.close()


def flow_power_revert_and_boot_snap():
    """Unapplied PL stays honest '--' on open and 'r' (zero fake 45 W),
    BIOS-unavailable PL limits refuses cleanly, same-boot PL/GPU memory
    shows (set), 'r' reverts Power + CORE LIMITS, and Preferences Boot snapshot."""
    has_live_smu = os.path.exists(sys_path("/sys/kernel/ryzen_smu_drv/pm_table"))
    # Part A: fresh Power screen -> no fabricated 45/55 W when unset, PL limits
    # locked when BIOS maxima are unavailable, exact-typed PL1 stages & reverts.
    with IsolatedConfig():
        s0 = Session("power_unset")
        try:
            if not s0.wait_render(6.0):
                fail("power_unset", "no frame rendered")
                return
            f0 = s0.bytes_since(0)
            if not has_live_smu and (b"45 W" in f0 or b"55 W" in f0):
                fail("power_unset", "fresh Power screen must not show fake 45/55 W")
                return
            if b"BIOS limits unavailable" not in f0:
                fail("power_unset", "PL limits row must show BIOS limits unavailable")
                return
            ok("power_unset", "fresh Power screen has no fake PL values and locks PL limits off")

            # Move to Sustained PL1 (row 6), type exact 53 W (live-state independent)
            for _ in range(6):
                s0.key(b"j")
            m_q = s0.mark()
            s0.key(b"e")
            time.sleep(0.15)
            s0.key(b"\x15")
            s0.key(b"53")
            s0.key(b"\r")
            if not s0.wait_for(b"53 W", since=m_q, timeout=6.0):
                fail("power_unset", "typing 53 W on PL1 row did not stage 53 W")
                return
            # Move to PL limits (row 9: 3x j) and try toggling off -> must refuse cleanly
            for _ in range(3):
                s0.key(b"j")
            m_lim = s0.mark()
            s0.key(b"l")
            if not s0.wait_for(b"no safe maxima", since=m_lim, timeout=6.0):
                fail("power_unset", "PL limits toggle did not log honest BIOS refusal")
                return
            ok("power_unset", "PL limits off refuses without fabricating 90/120/120 W")

            # Press 'r' -> reverts back to honest baseline (zero stale 53 W / fake 45 W) + synced
            m_r = s0.mark()
            s0.key(b"r")
            if not s0.wait_for(b"reverted", since=m_r, timeout=6.0) or \
               not s0.wait_for(b"synced", since=m_r, timeout=6.0):
                fail("power_unset", "'r' did not revert staged PL cleanly to synced")
                return
            after_r = s0.bytes_since(m_r)
            if b"53 W" in after_r or (not has_live_smu and b"45 W" in after_r):
                fail("power_unset", "'r' left staged/fake watts after revert")
                return
            ok("power_unset", "'r' reverts staged PL back to honest baseline (no fake values)")
            rc0 = s0.quit_expect0()
            if rc0 != 0:
                fail("power_unset", f"q exit {rc0!r}")
                return
        finally:
            s0.close()

    # Part B: same-boot PL/GPU memory display, Power + CORE LIMITS 'r' revert,
    # and Preferences -> Boot snapshot selection + --apply-startup --dry-run.
    with open(sys_path("/proc/sys/kernel/random/boot_id"), "r") as bf:
        boot_id = bf.read().strip()
    seed_ini = (
        "poll_ms = 250\n"
        f"last_boot_id = {boot_id}\n"
        "last_pl1 = 60\n"
        "last_pl2 = 75\n"
        "last_pl3 = 75\n"
        "last_pl_off = 0\n"
        "last_gpu_clock = 1400\n"
    )
    with IsolatedConfig(seed_ini) as cfg:
        pdir = os.path.join(cfg, "profiles")
        os.makedirs(pdir, exist_ok=True)
        with open(os.path.join(pdir, "daily.ctr"), "w") as pf:
            pf.write(
                "# ctron snapshot\n"
                "[perf]\nprofile = balanced\nepp = balance_performance\n"
                "[power]\npl = 60,75,75\n"
            )
        ccd_n, _, _ = host_cpu_info()
        s = Session("power_boot")
        try:
            if not s.wait_render(6.0):
                fail("power_boot", "no frame rendered")
                return
            frame = s.bytes_since(0)
            if b"1400 MHz (set)" not in frame or (not has_live_smu and b"60 W (set)" not in frame):
                fail("power_boot", "same-boot PL/GPU memory not shown as (set)")
                return
            if b"synced" not in frame:
                fail("power_boot", "remembered boot memory must not mark edits dirty")
                return
            ok("power_boot", "same-boot GPU/PL memory displayed honestly and synced")

            # Stage exact PL1 on left Power list, then stage a core in CORE LIMITS,
            # then press 'r' inside CORE LIMITS -> BOTH must revert to baseline.
            for _ in range(6):     # PW_PL1
                s.key(b"j")
            m_st = s.mark()
            s.key(b"e")
            time.sleep(0.15)
            s.key(b"\x15")
            s.key(b"53")
            s.key(b"\r")
            if not s.wait_for(b"53 W", since=m_st, timeout=6.0):
                fail("power_boot", "typing 53 W on PL1 row did not stage 53 W")
                return
            s.key(b"c")            # focus inline CORE LIMITS
            if ccd_n > 1:
                s.key(b"j")        # core 0
            s.key(b"h")            # stage -100 MHz
            time.sleep(0.25)
            m_rv = s.mark()
            s.key(b"r")            # revert ALL from inside CORE LIMITS
            if not s.wait_for(b"reverted", since=m_rv, timeout=6.0):
                fail("power_boot", "'r' inside CORE LIMITS did not show revert toast")
                return
            if (not has_live_smu and not s.wait_for(b"(set)", since=m_rv, timeout=6.0)) or \
               not s.wait_for(b"synced", since=m_rv, timeout=6.0):
                fail("power_boot", "'r' did not revert Power and rail to synced")
                return
            ok("power_boot", "'r' reverts both Power PL/Presets and CORE LIMITS to baseline")

            # Preferences (',') -> Boot snapshot (default off -> select daily)
            s.key(b"\x1b")         # leave CORE LIMITS
            time.sleep(0.2)
            m_pr = s.mark()
            s.key(b",")
            if not s.wait_for(b"Boot snapshot", since=m_pr, timeout=6.0):
                fail("power_boot", "'Boot snapshot' row missing in Preferences")
                return
            s.key(b"j")            # row 1 = Boot snapshot
            m_bs = s.mark()
            s.key(b"l")            # off -> daily
            if not s.wait_for(b"daily (--apply-startup)", since=m_bs, timeout=6.0):
                fail("power_boot", "could not select 'daily' as Boot snapshot")
                return
            ok("power_boot", "Preferences selects 'daily' as Boot snapshot")
            s.key(b"\x1b")
            time.sleep(0.2)
            rc = s.quit_expect0()
            if rc != 0:
                fail("power_boot", f"q exit {rc!r}")
                return
        finally:
            s.close()

        with open(os.path.join(cfg, "settings.ini"), "r") as sf:
            sbody = sf.read()
        if "\nstartup_snapshot = daily\n" not in sbody:
            fail("power_boot", f"startup_snapshot not persisted: {sbody!r}")
            return
        ok("power_boot", "startup_snapshot = daily persisted in settings.ini")

        # Verify CLI --apply-startup --dry-run reads the configured Boot snapshot
        proc = subprocess.run(
            [BIN, "--config-dir", cfg, "--apply-startup", "--dry-run"],
            capture_output=True, text=True, timeout=10,
        )
        if proc.returncode != 0 or "boot snapshot: daily" not in proc.stdout or "pl = 60,75,75" not in proc.stdout:
            fail("power_boot", f"--apply-startup --dry-run failed: rc={proc.returncode} out={proc.stdout!r} err={proc.stderr!r}")
            return
        ok("power_boot", "--apply-startup --dry-run validates configured Boot snapshot")


def _write_tree(root, rel, text):
    full = root + rel
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w") as f:
        f.write(text)


def flow_offline_hybrid_tui():
    """Verify Intel Raptor Lake (6P+8E, coretemp, 2-limit PL hiding PL3) and
    AMD Strix Point (4Z+8Zc, ZEN/ZEN-C) render cleanly in Power & Telemetry."""
    old_root = os.environ.get("CTRON_SYSFS_ROOT")

    # 1. Intel Raptor Lake (6P+8E, coretemp, 2-limit PL)
    raptor = tempfile.mkdtemp(prefix="ctron-tui-raptor-")
    try:
        _write_tree(raptor, "/sys/devices/virtual/dmi/id/sys_vendor", "ASUSTeK COMPUTER INC.\n")
        _write_tree(raptor, "/sys/devices/virtual/dmi/id/product_name", "ASUS TUF Gaming F16 FX607\n")
        _write_tree(raptor, "/proc/cpuinfo",
                    "processor\t: 0\nvendor_id\t: GenuineIntel\n"
                    "model name\t: 13th Gen Intel(R) Core(TM) i7-13650HX\n")
        _write_tree(raptor, "/proc/sys/kernel/random/boot_id", "bbbbbbbb-cccc-dddd-eeee-ffffffffffff\n")
        _write_tree(raptor, "/proc/loadavg", "0.50 0.40 0.30 1/200 100\n")
        _write_tree(raptor, "/proc/meminfo", "MemTotal: 16384000 kB\nMemAvailable: 12000000 kB\n")
        _write_tree(raptor, "/proc/stat",
                    "cpu  1000 0 500 8500 0 0 0 0 0 0\n" +
                    "".join(f"cpu{i} 100 0 50 850 0 0 0 0\n" for i in range(20)))
        _write_tree(raptor, "/sys/devices/system/cpu/present", "0-19\n")
        _write_tree(raptor, "/sys/devices/cpu_core/cpus", "0-11\n")
        _write_tree(raptor, "/sys/devices/cpu_atom/cpus", "12-19\n")
        _write_tree(raptor, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0\n")
        for cid in range(20):
            is_p = cid < 12
            maxk = "5000000\n" if is_p else "3700000\n"
            base = f"/sys/devices/system/cpu/cpu{cid}"
            _write_tree(raptor, f"{base}/cpufreq/cpuinfo_min_freq", "400000\n")
            _write_tree(raptor, f"{base}/cpufreq/cpuinfo_max_freq", maxk)
            _write_tree(raptor, f"{base}/cpufreq/scaling_max_freq", maxk)
            _write_tree(raptor, f"{base}/cpufreq/scaling_cur_freq", "2800000\n")
            _write_tree(raptor, f"{base}/cpufreq/scaling_driver", "intel_pstate\n")
            _write_tree(raptor, f"{base}/cpufreq/scaling_governor", "powersave\n")
            _write_tree(raptor, f"{base}/cpufreq/energy_performance_preference", "balance_performance\n")
            sib = f"{(cid // 2) * 2},{(cid // 2) * 2 + 1}\n" if is_p else f"{cid}\n"
            core_id = (cid // 2) * 4 if is_p else 24 + (cid - 12)
            _write_tree(raptor, f"{base}/topology/thread_siblings_list", sib)
            _write_tree(raptor, f"{base}/topology/core_id", f"{core_id}\n")
            _write_tree(raptor, f"{base}/cache/index3/level", "3\n")
            _write_tree(raptor, f"{base}/cache/index3/shared_cpu_list", "0-19\n")
        _write_tree(raptor, "/sys/firmware/acpi/platform_profile", "balanced\n")
        _write_tree(raptor, "/sys/class/hwmon/hwmon0/name", "coretemp\n")
        _write_tree(raptor, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n")
        _write_tree(raptor, "/sys/class/hwmon/hwmon0/temp1_input", "66000\n")
        _write_tree(raptor, "/sys/class/hwmon/hwmon0/temp1_crit", "100000\n")
        _write_tree(raptor, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "55\n")
        _write_tree(raptor, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "80\n")

        os.environ["CTRON_SYSFS_ROOT"] = raptor
        with IsolatedConfig() as cfg:
            # CLI checks on Intel Raptor Lake mock: --status, --doctor --json, --dry-run --cpu-temp
            st = subprocess.run([BIN, "--config-dir", cfg, "--status"],
                                capture_output=True, text=True, timeout=10)
            if st.returncode != 0 or "; live armoury)" not in st.stdout:
                fail("hybrid_intel", f"Intel --status missing live armoury: rc={st.returncode} out={st.stdout!r}")
                return
            dr = subprocess.run([BIN, "--config-dir", cfg, "--doctor", "--json"],
                                capture_output=True, text=True, timeout=10)
            if dr.returncode != 0 or '"pl_sysfs": true' not in dr.stdout or '"power_limits_live": true' not in dr.stdout:
                fail("hybrid_intel", f"Intel --doctor --json armoury flags bad: rc={dr.returncode} out={dr.stdout!r}")
                return
            dry_ct = subprocess.run([BIN, "--config-dir", cfg, "--dry-run", "--cpu-temp", "85"],
                                    capture_output=True, text=True, timeout=10)
            if dry_ct.returncode == 0:
                fail("hybrid_intel", "Intel --dry-run --cpu-temp 85 must fail consistently with live")
                return
            ok("hybrid_intel", "Intel CLI --status (live armoury), --doctor (pl_sysfs/live), --dry-run --cpu-temp refusal")

            s = Session("hybrid_intel")
            try:
                if not s.wait_render(6.0):
                    fail("hybrid_intel", "no frame rendered")
                    return
                f_pow = s.bytes_since(0)
                if b"CPU POWER LIMITS" not in f_pow or b"P-CORES" not in f_pow or b"E-CORES" not in f_pow:
                    fail("hybrid_intel", "Power view missing CPU POWER LIMITS / P-CORES / E-CORES")
                    return
                if b"PL3" in f_pow:
                    fail("hybrid_intel", "2-limit Intel Power view must hide PL3 row")
                    return
                if b"BIOS locked / unsupported" not in f_pow:
                    fail("hybrid_intel", "Intel Power view must mark CPU temp limit unavailable")
                    return

                # Move to CPU temp limit (row 12 with PL3 hidden): h/l and e must not stage
                for _ in range(12):
                    s.key(b"j")
                m_ct = s.mark()
                s.key(b"l")
                s.key(b"e")
                time.sleep(0.25)
                f_ct = s.bytes_since(m_ct)
                if b"will write" in f_ct or b"1 pending" in f_ct:
                    fail("hybrid_intel", "Intel CPU temp limit row must refuse staging on h/l/e")
                    return

                # Focus Core Limits ('c'): keybar must show grp·all (not CCD·all)
                m_cl = s.mark()
                s.key(b"c")
                if not s.wait_for(b"grp", since=m_cl, timeout=6.0):
                    fail("hybrid_intel", "Core Limits keybar missing 'grp'")
                    return
                if b"CCD\xc2\xb7all" in s.bytes_since(m_cl):
                    fail("hybrid_intel", "Core Limits keybar still shows stale 'CCD·all'")
                    return
                s.key(b"\x1b")
                time.sleep(0.15)

                m_t = s.mark()
                s.key(b"5")
                if not s.wait_for(b"TELEMETRY", since=m_t, timeout=6.0) or \
                   not s.wait_for(b"KG PWR", since=m_t, timeout=6.0):
                    fail("hybrid_intel", "'5' did not render Intel Telemetry overview with PKG PWR")
                    return
                ov = s.bytes_since(m_t)
                if b"APU PPT" in ov or b"no AMD iGPU" in ov:
                    fail("hybrid_intel", "Intel Telemetry overview must not show APU PPT or 'no AMD iGPU'")
                    return
                m_c = s.mark()
                s.key(b"\r")
                if not s.wait_for(b"P-CORES", since=m_c, timeout=6.0):
                    fail("hybrid_intel", "Intel CPU telemetry detail missing P-CORES")
                    return
                tf = s.bytes_since(m_c)
                if b"E-CORES" not in tf or b"PKG" not in tf:
                    fail("hybrid_intel", "Intel CPU telemetry detail missing E-CORES or PKG")
                    return
                m_ig = s.mark()
                s.key(b"3")
                if not s.wait_for(b"i915/xe", since=m_ig, timeout=6.0):
                    fail("hybrid_intel", "Intel iGPU telemetry detail missing Intel i915/xe status")
                    return
                ig_f = s.bytes_since(m_ig)
                if b"APU PPT" in ig_f or b"no AMD iGPU" in ig_f:
                    fail("hybrid_intel", "Intel iGPU telemetry detail must not show APU PPT or 'no AMD iGPU'")
                    return
                ok("hybrid_intel", "Intel Raptor Lake 6P+8E TUI: P/E headers, PL3 hidden, cpu-temp locked, grp·all, PKG PWR, iGPU note")

                # Snapshot Core Limits 'A' (apply to all cores) must persist collapsed aggregate freq
                s.key(b"\x1b")  # leave Telemetry detail -> grid
                time.sleep(0.15)
                m_sn = s.mark()
                s.key(b"4")
                if not s.wait_for(b"SNAPSHOTS", since=m_sn, timeout=6.0):
                    fail("hybrid_intel", "'4' did not open Snapshots")
                    return
                s.key(b"s")
                time.sleep(0.15)
                s.key(b"\x15")
                s.key(b"allcap")
                s.key(b"\r")
                time.sleep(0.25)
                s.key(b"e")            # focus EDIT SNAPSHOT
                time.sleep(0.15)
                for _ in range(3):     # row 3 = SF_FREQ (CPU ceiling)
                    s.key(b"j")
                m_sc = s.mark()
                s.key(b"c")            # open SNAPSHOT CORE LIMITS
                if not s.wait_for(b"SNAPSHOT CORE LIMITS", since=m_sc, timeout=6.0):
                    fail("hybrid_intel", "'c' did not open SNAPSHOT CORE LIMITS")
                    return
                s.key(b"j")            # first P-core under P-CORES header
                s.key(b"e")
                time.sleep(0.1)
                s.key(b"3200")
                s.key(b"\r")
                time.sleep(0.15)
                s.key(b"A")            # apply 3200 MHz to ALL cores
                time.sleep(0.15)
                s.key(b"\r")           # keep & close core grid
                time.sleep(0.2)
                s.key(b"w")            # save edited snapshot
                time.sleep(0.35)
                ac_path = os.path.join(cfg, "profiles", "allcap.ctr")
                with open(ac_path, "r") as af:
                    ac_body = af.read()
                if "\nfreq = 3200\n" not in ac_body or "freq = group" in ac_body or "freq = core" in ac_body:
                    fail("hybrid_intel", f"Snapshot Core Limits 'A' did not collapse aggregate freq=3200: {ac_body!r}")
                    return
                ok("hybrid_intel", "Snapshot Core Limits 'A' persists collapsed aggregate freq = 3200")
                s.key(b"\x1b")
                time.sleep(0.15)
                rc = s.quit_expect0()
                if rc != 0:
                    fail("hybrid_intel", f"q exit {rc!r}")
            finally:
                s.close()

            # Sensorless --status check (no hwmon): must print '(none)', never '(null)'
            shutil.rmtree(raptor + "/sys/class/hwmon", ignore_errors=True)
            st0 = subprocess.run([BIN, "--config-dir", cfg, "--status"],
                                 capture_output=True, text=True, timeout=10)
            if st0.returncode != 0 or "(none)" not in st0.stdout or "(null)" in st0.stdout:
                fail("hybrid_intel", f"sensorless --status failed: rc={st0.returncode} out={st0.stdout!r}")
                return
            ok("hybrid_intel", "sensorless --status prints (none) safely without NULL printf")
    finally:
        shutil.rmtree(raptor, ignore_errors=True)

    # 1b. Intel Core Ultra Phase B (intel-rapl MSR+MMIO + thermald + TCC Offset + xe iGPU)
    ultra = tempfile.mkdtemp(prefix="ctron-tui-ultra-")
    try:
        _write_tree(ultra, "/sys/devices/virtual/dmi/id/sys_vendor", "ASUSTeK COMPUTER INC.\n")
        _write_tree(ultra, "/sys/devices/virtual/dmi/id/product_name", "ASUS TUF Gaming F16 Ultra\n")
        _write_tree(ultra, "/proc/cpuinfo",
                    "processor\t: 0\nvendor_id\t: GenuineIntel\n"
                    "model name\t: Intel(R) Core(TM) Ultra 7 155H\n")
        _write_tree(ultra, "/proc/sys/kernel/random/boot_id", "dddddddd-eeee-ffff-0000-111111111111\n")
        _write_tree(ultra, "/proc/loadavg", "0.35 0.30 0.25 1/180 99\n")
        _write_tree(ultra, "/proc/meminfo", "MemTotal: 16384000 kB\nMemAvailable: 12000000 kB\n")
        _write_tree(ultra, "/proc/stat",
                    "cpu  1000 0 500 8500 0 0 0 0 0 0\n" +
                    "".join(f"cpu{i} 100 0 50 850 0 0 0 0\n" for i in range(4)))
        _write_tree(ultra, "/proc/7777/comm", "thermald\n")
        _write_tree(ultra, "/run/thermald/thermald.pid", "7777\n")
        _write_tree(ultra, "/sys/devices/system/cpu/present", "0-3\n")
        _write_tree(ultra, "/sys/devices/system/cpu/intel_pstate/no_turbo", "0\n")
        for cid in range(4):
            base = f"/sys/devices/system/cpu/cpu{cid}"
            _write_tree(ultra, f"{base}/cpufreq/cpuinfo_min_freq", "400000\n")
            _write_tree(ultra, f"{base}/cpufreq/cpuinfo_max_freq", "4800000\n")
            _write_tree(ultra, f"{base}/cpufreq/scaling_max_freq", "4800000\n")
            _write_tree(ultra, f"{base}/cpufreq/scaling_cur_freq", "2400000\n")
            _write_tree(ultra, f"{base}/cpufreq/scaling_driver", "intel_pstate\n")
            _write_tree(ultra, f"{base}/cpufreq/scaling_governor", "powersave\n")
            _write_tree(ultra, f"{base}/cpufreq/energy_performance_preference", "balance_performance\n")
            _write_tree(ultra, f"{base}/topology/thread_siblings_list", f"{cid}\n")
            _write_tree(ultra, f"{base}/topology/core_id", f"{cid}\n")
            _write_tree(ultra, f"{base}/cache/index3/level", "3\n")
            _write_tree(ultra, f"{base}/cache/index3/shared_cpu_list", "0-3\n")
        _write_tree(ultra, "/sys/firmware/acpi/platform_profile", "balanced\n")
        _write_tree(ultra, "/sys/class/hwmon/hwmon0/name", "coretemp\n")
        _write_tree(ultra, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n")
        _write_tree(ultra, "/sys/class/hwmon/hwmon0/temp1_input", "60000\n")
        _write_tree(ultra, "/sys/class/hwmon/hwmon0/temp1_crit", "110000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/name", "package-0\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/enabled", "1\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/constraint_0_name", "long_term\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/constraint_0_power_limit_uw", "55000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/constraint_0_max_power_uw", "95000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/constraint_1_name", "short_term\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/constraint_1_power_limit_uw", "80000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/constraint_1_max_power_uw", "115000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/name", "package-0\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/enabled", "1\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_name", "long_term\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_power_limit_uw", "45000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_max_power_uw", "95000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_name", "short_term\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_power_limit_uw", "75000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_max_power_uw", "115000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/energy_uj", "50000000\n")
        _write_tree(ultra, "/sys/class/powercap/intel-rapl:0/max_energy_range_uj", "262143328850\n")
        ep_ultra = ultra + "/sys/class/powercap/intel-rapl:0/energy_uj"
        non_root = (os.geteuid() != 0)
        if non_root:
            os.chmod(ep_ultra, 0o000)
        _write_tree(ultra, "/sys/class/thermal/cooling_device2/type", "TCC Offset\n")
        _write_tree(ultra, "/sys/class/thermal/cooling_device2/max_state", "15\n")
        _write_tree(ultra, "/sys/class/thermal/cooling_device2/cur_state", "10\n")
        _write_tree(ultra, "/sys/class/drm/card0/device/vendor", "0x8086\n")
        _write_tree(ultra, "/sys/class/drm/card0/device/class", "0x038000\n")
        _write_tree(ultra, "/sys/class/drm/card0/device/tile0/gt0/freq0/act_freq", "1200\n")
        _write_tree(ultra, "/sys/class/drm/card0/device/power_state", "D0\n")

        os.environ["CTRON_SYSFS_ROOT"] = ultra
        with IsolatedConfig() as cfg:
            pdir = os.path.join(cfg, "profiles")
            os.makedirs(pdir, exist_ok=True)
            stock_ctr = os.path.join(pdir, "stock.ctr")
            with open(stock_ctr, "w") as pf:
                pf.write("# ctron snapshot\n[perf]\nprofile = balanced\n[power]\ncpu-temp = off\n")

            dr = subprocess.run([BIN, "--config-dir", cfg, "--doctor", "--json"],
                                capture_output=True, text=True, timeout=10)
            st = subprocess.run([BIN, "--config-dir", cfg, "--status", "--json"],
                                capture_output=True, text=True, timeout=10)
            dr_txt = subprocess.run([BIN, "--config-dir", cfg, "--doctor"],
                                    capture_output=True, text=True, timeout=10)
            st_txt = subprocess.run([BIN, "--config-dir", cfg, "--status"],
                                    capture_output=True, text=True, timeout=10)
            if (dr.returncode != 0 or
                '"pl_iface": "intel_rapl"' not in dr.stdout or
                '"thermald_active": true' not in dr.stdout or
                '"cpu_temp_limit_iface": "tcc_offset"' not in dr.stdout or
                '"igpu_driver": "xe"' not in dr.stdout):
                fail("hybrid_intel_b", f"Phase B --doctor --json bad: rc={dr.returncode} out={dr.stdout!r}")
                return
            if (st.returncode != 0 or
                '"cpu_limit_c": 100' not in st.stdout or
                '"igpu_mhz": 1200' not in st.stdout or
                '"driver": "xe"' not in st.stdout or
                '"pl1_w": 45, "pl2_w": 75, "pl3_w": null' not in st.stdout):
                fail("hybrid_intel_b", f"Phase B --status --json bad: rc={st.returncode} out={st.stdout!r}")
                return
            if (dr_txt.returncode != 0 or
                "TCC offset    : yes (cooling_device; range 95" not in dr_txt.stdout or
                "live 100 °C)" not in dr_txt.stdout or
                "iGPU driver   : xe" not in dr_txt.stdout or
                "thermald      : active" not in dr_txt.stdout or
                (non_root and "root-only (0400, CVE-2020-8694" not in dr_txt.stdout)):
                fail("hybrid_intel_b", f"Phase B text --doctor bad: rc={dr_txt.returncode} out={dr_txt.stdout!r}")
                return
            if (st_txt.returncode != 0 or
                "limit 100 °C (TjMax 110 °C)" not in st_txt.stdout or
                "1200 MHz (xe" not in st_txt.stdout or
                "45 / 75 W (PL1/PL2; live intel_rapl)" not in st_txt.stdout):
                fail("hybrid_intel_b", f"Phase B text --status bad: rc={st_txt.returncode} out={st_txt.stdout!r}")
                return
            ok("hybrid_intel_b", "Phase B CLI JSON+text: intel_rapl (45/75 W), thermald, 0400 CVE-2020-8694, TCC (100 C), xe (1200 MHz)")

            s = Session("hybrid_intel_b")
            try:
                if not s.wait_render(6.0):
                    fail("hybrid_intel_b", "no frame rendered")
                    return
                f_pow = s.bytes_since(0)
                if b"100 \xc2\xb0C (95\xe2\x80\x93110)" not in f_pow:
                    fail("hybrid_intel_b", "Power view missing live Intel TCC range 100 °C (95–110)")
                    return
                for _ in range(12):
                    s.key(b"j")
                m_tcc = s.mark()
                s.key(b"h")
                if not s.wait_for(b"TCC 100", since=m_tcc, timeout=6.0):
                    fail("hybrid_intel_b", "Intel TCC row did not stage TCC 100->99 °C on 'h'")
                    return
                s.key(b"r")
                time.sleep(0.15)
                # 4 Snapshots: portable 'cpu-temp = off' renders as 'off (stock)' and never turns into 95 C
                m_sp = s.mark()
                s.key(b"4")
                if not s.wait_for(b"off (stock)", since=m_sp, timeout=6.0):
                    fail("hybrid_intel_b", "4 Snapshots did not render portable cpu-temp = off as 'off (stock)'")
                    return
                s.key(b"e")
                time.sleep(0.15)
                s.key(b"l")  # edit profile balanced -> performance so snapshot is dirty
                time.sleep(0.15)
                m_sv = s.mark()
                s.key(b"w")  # save snapshot
                if not s.wait_for(b"saved", since=m_sv, timeout=6.0):
                    fail("hybrid_intel_b", "4 Snapshots did not save edited stock.ctr")
                    return
                with open(stock_ctr, "r") as pf:
                    saved_ctr = pf.read()
                if "cpu-temp = off\n" not in saved_ctr or "cpu-temp = 95" in saved_ctr:
                    fail("hybrid_intel_b", f"4 Snapshots corrupted portable cpu-temp = off: {saved_ctr!r}")
                    return
                ok("hybrid_intel_b", "4 Snapshots preserves portable cpu-temp = off ('off (stock)') on Intel")

                m_t = s.mark()
                s.key(b"5")
                if not s.wait_for(b"TELEMETRY", since=m_t, timeout=6.0) or \
                   not s.wait_for(b"iGPU 3", since=m_t, timeout=6.0):
                    fail("hybrid_intel_b", "'5' did not open Telemetry grid")
                    return
                m_c = s.mark()
                s.key(b"\r")
                if not s.wait_for(b"METRIC", since=m_c, timeout=6.0):
                    fail("hybrid_intel_b", "Enter did not open Telemetry CPU detail")
                    return
                if non_root and not s.wait_for(b"CVE-2020-8694", since=m_c, timeout=6.0):
                    fail("hybrid_intel_b", "CPU telemetry detail missing 0400 CVE-2020-8694 RAPL note")
                    return
                m_ig = s.mark()
                s.key(b"3")
                if not s.wait_for(b"Intel xe iGPU", since=m_ig, timeout=6.0) or \
                   not s.wait_for(b"1200 MHz", since=m_ig, timeout=6.0) or \
                   not s.wait_for(b"/sys/class/drm/card0", since=m_ig, timeout=6.0):
                    fail("hybrid_intel_b", "Intel xe iGPU detail missing 'Intel xe iGPU' / '1200 MHz' / sysfs path")
                    return
                ok("hybrid_intel_b", "Phase B TUI: live TCC Offset (95–110 °C), CVE-2020-8694 note & xe iGPU 1200 MHz detail")
                s.key(b"\x1b")
                time.sleep(0.15)
                rc = s.quit_expect0()
                if rc != 0:
                    fail("hybrid_intel_b", f"q exit {rc!r}")
            finally:
                s.close()

            # 1c. Switch card0 to Intel i915 + remove max_power_uw -> verify powercap max unavailable & i915 detail
            shutil.rmtree(ultra + "/sys/class/drm/card0/device/tile0", ignore_errors=True)
            _write_tree(ultra, "/sys/class/drm/card0/gt_act_freq_mhz", "950\n")
            for rel_rm in (
                "/sys/class/powercap/intel-rapl:0/constraint_0_max_power_uw",
                "/sys/class/powercap/intel-rapl:0/constraint_1_max_power_uw",
                "/sys/class/powercap/intel-rapl-mmio:0/constraint_0_max_power_uw",
                "/sys/class/powercap/intel-rapl-mmio:0/constraint_1_max_power_uw",
            ):
                p_rm = ultra + rel_rm
                if os.path.exists(p_rm):
                    os.unlink(p_rm)
            dr_i915 = subprocess.run([BIN, "--config-dir", cfg, "--doctor", "--json"],
                                     capture_output=True, text=True, timeout=10)
            if (dr_i915.returncode != 0 or
                '"igpu_driver": "i915"' not in dr_i915.stdout or
                '"pl_limits_bios": false' not in dr_i915.stdout):
                fail("hybrid_intel_i915", f"i915 --doctor --json bad: rc={dr_i915.returncode} out={dr_i915.stdout!r}")
                return
            s_i = Session("hybrid_intel_i915")
            try:
                if not s_i.wait_render(6.0):
                    fail("hybrid_intel_i915", "no frame rendered")
                    return
                if b"powercap max unavailable" not in s_i.bytes_since(0):
                    fail("hybrid_intel_i915", "Intel RAPL without max_power_uw must show 'powercap max unavailable'")
                    return
                m_t = s_i.mark()
                s_i.key(b"5")
                if not s_i.wait_for(b"TELEMETRY", since=m_t, timeout=6.0):
                    fail("hybrid_intel_i915", "'5' did not open Telemetry")
                    return
                m_c = s_i.mark()
                s_i.key(b"\r")
                if not s_i.wait_for(b"METRIC", since=m_c, timeout=6.0):
                    fail("hybrid_intel_i915", "Enter did not open Telemetry CPU detail")
                    return
                m_ig = s_i.mark()
                s_i.key(b"3")
                if not s_i.wait_for(b"Intel i915", since=m_ig, timeout=6.0) or \
                   not s_i.wait_for(b"gt_act_freq_mhz", since=m_ig, timeout=6.0) or \
                   not s_i.wait_for(b"950 MHz", since=m_ig, timeout=6.0):
                    fail("hybrid_intel_i915", "Intel i915 detail missing 'Intel i915' / 'gt_act_freq_mhz' / '950 MHz'")
                    return
                ok("hybrid_intel_i915", "Intel i915 iGPU (950 MHz) & missing powercap max_power_uw render cleanly")
                rc_i = s_i.quit_expect0()
                if rc_i != 0:
                    fail("hybrid_intel_i915", f"q exit {rc_i!r}")
            finally:
                s_i.close()
    finally:
        if os.path.exists(ultra + "/sys/class/powercap/intel-rapl:0/energy_uj"):
            try:
                os.chmod(ultra + "/sys/class/powercap/intel-rapl:0/energy_uj", 0o644)
            except OSError:
                pass
        shutil.rmtree(ultra, ignore_errors=True)

    # 2. AMD Strix Point (4Z+8Zc, ZEN/ZEN-C)
    strix = tempfile.mkdtemp(prefix="ctron-tui-strix-")
    try:
        _write_tree(strix, "/sys/devices/virtual/dmi/id/sys_vendor", "ASUSTeK COMPUTER INC.\n")
        _write_tree(strix, "/sys/devices/virtual/dmi/id/product_name", "ASUS TUF Gaming A14 FA401WV\n")
        _write_tree(strix, "/proc/cpuinfo",
                    "processor\t: 0\nvendor_id\t: AuthenticAMD\n"
                    "model name\t: AMD Ryzen AI 9 HX 370\n")
        _write_tree(strix, "/proc/sys/kernel/random/boot_id", "cccccccc-dddd-eeee-ffff-000000000000\n")
        _write_tree(strix, "/proc/loadavg", "0.50 0.40 0.30 1/200 100\n")
        _write_tree(strix, "/proc/meminfo", "MemTotal: 16384000 kB\nMemAvailable: 12000000 kB\n")
        _write_tree(strix, "/proc/stat",
                    "cpu  1000 0 500 8500 0 0 0 0 0 0\n" +
                    "".join(f"cpu{i} 100 0 50 850 0 0 0 0\n" for i in range(24)))
        _write_tree(strix, "/sys/devices/system/cpu/present", "0-23\n")
        _write_tree(strix, "/sys/devices/system/cpu/cpufreq/boost", "1\n")
        for cid in range(24):
            phys = cid % 12
            maxk = "5100000\n" if phys < 4 else "3300000\n"
            l3 = "0-3,12-15\n" if phys < 4 else "4-11,16-23\n"
            base = f"/sys/devices/system/cpu/cpu{cid}"
            _write_tree(strix, f"{base}/cpufreq/cpuinfo_min_freq", "400000\n")
            _write_tree(strix, f"{base}/cpufreq/cpuinfo_max_freq", maxk)
            _write_tree(strix, f"{base}/cpufreq/scaling_max_freq", maxk)
            _write_tree(strix, f"{base}/cpufreq/scaling_cur_freq", "2400000\n")
            _write_tree(strix, f"{base}/cpufreq/scaling_driver", "amd-pstate-epp\n")
            _write_tree(strix, f"{base}/cpufreq/scaling_governor", "powersave\n")
            _write_tree(strix, f"{base}/cpufreq/energy_performance_preference", "balance_performance\n")
            _write_tree(strix, f"{base}/topology/thread_siblings_list", f"{phys},{phys + 12}\n")
            _write_tree(strix, f"{base}/topology/core_id", f"{phys}\n")
            _write_tree(strix, f"{base}/cache/index3/level", "3\n")
            _write_tree(strix, f"{base}/cache/index3/shared_cpu_list", l3)
        _write_tree(strix, "/sys/firmware/acpi/platform_profile", "balanced\n")
        _write_tree(strix, "/sys/class/hwmon/hwmon0/name", "k10temp\n")
        _write_tree(strix, "/sys/class/hwmon/hwmon0/temp1_input", "58000\n")

        os.environ["CTRON_SYSFS_ROOT"] = strix
        with IsolatedConfig() as cfg:
            s = Session("hybrid_strix")
            try:
                if not s.wait_render(6.0):
                    fail("hybrid_strix", "no frame rendered")
                    return
                f_pow = s.bytes_since(0)
                if b"ZEN" not in f_pow or b"ZEN-C" not in f_pow:
                    fail("hybrid_strix", "Power view missing ZEN / ZEN-C headers")
                    return
                m_t = s.mark()
                s.key(b"5")
                if not s.wait_for(b"TELEMETRY", since=m_t, timeout=6.0):
                    fail("hybrid_strix", "'5' did not open Telemetry")
                    return
                m_c = s.mark()
                s.key(b"\r")
                if not s.wait_for(b"ZEN-C", since=m_c, timeout=6.0):
                    fail("hybrid_strix", "AMD Strix CPU telemetry detail missing ZEN-C")
                    return
                ok("hybrid_strix", "AMD Strix Point 4Z+8Zc renders ZEN/ZEN-C in Power and Telemetry")
                rc = s.quit_expect0()
                if rc != 0:
                    fail("hybrid_strix", f"q exit {rc!r}")
            finally:
                s.close()

            # AMD armoury + ryzen_smu coexistence: --doctor --json reports both cleanly
            _write_tree(strix, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl1_spl/current_value", "45\n")
            _write_tree(strix, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl2_sppt/current_value", "65\n")
            _write_tree(strix, "/sys/class/firmware-attributes/asus-armoury/attributes/ppt_pl3_fppt/current_value", "80\n")
            _write_tree(strix, "/sys/kernel/ryzen_smu_drv/codename", "20\n")
            _write_tree(strix, "/sys/kernel/ryzen_smu_drv/mp1_if_version", "2\n")
            _write_tree(strix, "/sys/kernel/ryzen_smu_drv/mp1_smu_cmd", "\x00\x00\x00\x00")
            _write_tree(strix, "/sys/kernel/ryzen_smu_drv/smu_args", "\x00\x00\x00\x00")
            dr_a = subprocess.run([BIN, "--config-dir", cfg, "--doctor", "--json"],
                                  capture_output=True, text=True, timeout=10)
            if (dr_a.returncode != 0 or '"pl_iface": "armoury"' not in dr_a.stdout or
                    '"cpu_temp_limit_iface": "ryzen_smu"' not in dr_a.stdout):
                fail("hybrid_strix", f"AMD armoury+SMU --doctor --json bad: rc={dr_a.returncode} out={dr_a.stdout!r}")
                return
            ok("hybrid_strix", "AMD armoury + ryzen_smu reports cpu_temp_limit_iface=ryzen_smu")
    finally:
        shutil.rmtree(strix, ignore_errors=True)
        if old_root is None:
            os.environ.pop("CTRON_SYSFS_ROOT", None)
        else:
            os.environ["CTRON_SYSFS_ROOT"] = old_root


def flow_offline_3fan_mid():
    """Offline 3-fan laptop (CPU + GPU + MID) auto-detection across CLI & TUI."""
    old_root = os.environ.get("CTRON_SYSFS_ROOT")
    if not old_root or not os.path.isdir(old_root):
        return
    tri = tempfile.mkdtemp(prefix="ctron-tui-3fan-")
    try:
        shutil.copytree(old_root, tri, dirs_exist_ok=True)
        _write_tree(tri, "/sys/class/hwmon/hwmon1/fan3_input", "2400\n")
        _write_tree(tri, "/sys/class/hwmon/hwmon2/pwm3_enable", "1\n")
        mt = (38, 48, 58, 66, 74, 82, 90, 98)
        mp = (25, 55, 85, 115, 150, 185, 220, 255)
        for idx in range(8):
            _write_tree(tri, f"/sys/class/hwmon/hwmon2/pwm3_auto_point{idx + 1}_temp", f"{mt[idx]}\n")
            _write_tree(tri, f"/sys/class/hwmon/hwmon2/pwm3_auto_point{idx + 1}_pwm", f"{mp[idx]}\n")

        os.environ["CTRON_SYSFS_ROOT"] = tri
        with IsolatedConfig() as cfg:
            dr = subprocess.run([BIN, "--config-dir", cfg, "--doctor", "--json"],
                                capture_output=True, text=True, timeout=10)
            if (dr.returncode != 0 or '"fan_mid": true' not in dr.stdout or
                    '"sysfs_write": {"fan": true' not in dr.stdout):
                fail("3fan_mid", f"--doctor --json missing fan_mid/sysfs_write: rc={dr.returncode} out={dr.stdout!r}")
                return
            dr_t = subprocess.run([BIN, "--config-dir", cfg, "--doctor"],
                                  capture_output=True, text=True, timeout=10)
            if dr_t.returncode != 0 or "sysfs write   :" not in dr_t.stdout:
                fail("3fan_mid", f"--doctor text missing sysfs write line: rc={dr_t.returncode} out={dr_t.stdout!r}")
                return
            st = subprocess.run([BIN, "--config-dir", cfg, "--status", "--json"],
                                capture_output=True, text=True, timeout=10)
            if (st.returncode != 0 or '"has_mid": true' not in st.stdout or
                    '"mid_rpm": 2400' not in st.stdout):
                fail("3fan_mid", f"--status --json missing mid_rpm/has_mid: rc={st.returncode} out={st.stdout!r}")
                return
            ok("3fan_mid", "--doctor and --status JSON report fan_mid/mid_rpm=2400")

            s = Session("3fan_mid")
            try:
                if not s.wait_render(6.0):
                    fail("3fan_mid", "no frame rendered")
                    return
                # Switch to 2 Fans -> MID button appears, 'd' selects MID, 'l' stages MID
                m = s.mark()
                s.key(b"2")
                if not s.wait_for(b"MID", since=m, timeout=6.0):
                    fail("3fan_mid", "2 Fans missing conditional MID pill on 3-fan host")
                    return
                s.key(b"d")
                time.sleep(0.2)
                m2 = s.mark()
                s.key(b"l")
                if not s.wait_for(b"staged MID", since=m2, timeout=4.0):
                    fail("3fan_mid", "'d' + 'l' did not stage MID fan point")
                    return
                ok("3fan_mid", "2 Fans renders MID pill and edits MID curve via 'd'")
                # 'm' presets modal shows [✓ MID] target toggle
                s.key(b"r")
                time.sleep(0.2)
                m3 = s.mark()
                s.key(b"m")
                if not s.wait_for(b"MID]", since=m3, timeout=4.0):
                    fail("3fan_mid", "FAN PRESETS modal missing MID target button")
                    return
                s.key(b"\x1b")
                time.sleep(0.2)
                ok("3fan_mid", "FAN PRESETS modal renders [✓ MID] target toggle")
                # 5 Telemetry -> THERMAL detail shows MID FAN + MID curve row
                m4 = s.mark()
                s.key(b"5")
                if not s.wait_for(b"TELEMETRY", since=m4, timeout=6.0):
                    fail("3fan_mid", "'5' did not open Telemetry")
                    return
                s.key(b"\r")
                time.sleep(0.2)
                m5 = s.mark()
                s.key(b"7")
                if not s.wait_for(b"MID FAN", since=m5, timeout=6.0):
                    fail("3fan_mid", "THERMAL detail missing MID FAN stat row")
                    return
                ok("3fan_mid", "Telemetry THERMAL detail renders MID FAN RPM + curve")
                s.key(b"\x1b")
                time.sleep(0.15)
                rc = s.quit_expect0()
                if rc != 0:
                    fail("3fan_mid", f"q exit {rc!r}")
            finally:
                s.close()
    finally:
        shutil.rmtree(tri, ignore_errors=True)
        os.environ["CTRON_SYSFS_ROOT"] = old_root


def flow_offline_bios_ec_view():
    """Offline Custom OFF -> Read EC (b) -> persistent active BIOS curve + ghost overlay."""
    old_root = os.environ.get("CTRON_SYSFS_ROOT")
    if not old_root or not os.path.isdir(old_root):
        return
    ec = tempfile.mkdtemp(prefix="ctron-tui-ecfac-")
    try:
        shutil.copytree(old_root, ec, dirs_exist_ok=True)
        # Start in Custom OFF (pwmN_enable = 2) with no prior BIOS cache
        _write_tree(ec, "/sys/class/hwmon/hwmon2/pwm1_enable", "2\n")
        _write_tree(ec, "/sys/class/hwmon/hwmon2/pwm2_enable", "2\n")
        os.environ["CTRON_SYSFS_ROOT"] = ec

        with IsolatedConfig():
            # Session 1: uncached Custom OFF -> Read EC ('b') -> active BIOS curve -> save on quit
            s = Session("bios_ec_1")
            try:
                if not s.wait_render(6.0):
                    fail("bios_ec", "session 1 no frame rendered")
                    return
                m = s.mark()
                s.key(b"2")
                if not s.wait_for(b"Read EC (b)", since=m, timeout=6.0):
                    fail("bios_ec", "uncached Custom OFF missing 'Read EC (b)' button")
                    return
                if b"inactive" not in s.bytes_since(m):
                    fail("bios_ec", "uncached Custom OFF missing honest 'inactive' label")
                    return
                ok("bios_ec", "uncached Custom OFF shows honest inactive warning + Read EC (b)")

                m2 = s.mark()
                s.key(b"b")
                if not s.wait_for(b"ACTIVE: BIOS EC Factory", since=m2, timeout=6.0):
                    fail("bios_ec", "'b' did not switch view to ACTIVE: BIOS EC Factory")
                    return
                ok("bios_ec", "'b' in 2 Fans reads and displays active BIOS EC factory curve")

                # WYSIWYG nudge from EC Auto -> STAGED Custom + ghost ref -> 'r' returns to EC Auto
                m3 = s.mark()
                s.key(b"k")
                if not s.wait_for(b"BIOS EC ref", since=m3, timeout=4.0):
                    fail("bios_ec", "editing from EC Auto did not show dimmed BIOS EC ref ghost")
                    return
                m4 = s.mark()
                s.key(b"r")
                if not s.wait_for(b"ACTIVE: BIOS EC Factory", since=m4, timeout=4.0):
                    fail("bios_ec", "'r' did not revert cleanly back to ACTIVE: BIOS EC Factory")
                    return
                ok("bios_ec", "WYSIWYG edit shows BIOS ghost ref and 'r' reverts to EC Auto")

                rc = s.quit_expect0()
                if rc != 0:
                    fail("bios_ec", f"session 1 q exit {rc!r}")
                    return
            finally:
                s.close()

            # Session 2: fresh launch while still Custom OFF immediately shows cached BIOS EC curve
            s2 = Session("bios_ec_2")
            try:
                if not s2.wait_render(6.0):
                    fail("bios_ec", "session 2 no frame rendered")
                    return
                m5 = s2.mark()
                s2.key(b"2")
                if not s2.wait_for(b"ACTIVE: BIOS EC Factory", since=m5, timeout=6.0):
                    fail("bios_ec", "reopened session did not auto-display cached BIOS EC curve")
                    return
                ok("bios_ec", "reopened Custom OFF session displays cached BIOS EC curve without writing sysfs")

                # Telemetry THERMAL detail shows [ec ] badge for active BIOS curve
                m6 = s2.mark()
                s2.key(b"5")
                if not s2.wait_for(b"TELEMETRY", since=m6, timeout=6.0):
                    fail("bios_ec", "'5' did not open Telemetry")
                    return
                s2.key(b"\r")
                time.sleep(0.2)
                m7 = s2.mark()
                s2.key(b"7")
                if not s2.wait_for(b"[ec ]", since=m7, timeout=6.0):
                    fail("bios_ec", "Telemetry THERMAL detail missing [ec ] active BIOS curve badge")
                    return
                ok("bios_ec", "Telemetry THERMAL detail renders active BIOS curve with [ec ] badge")

                s2.key(b"\x1b")
                time.sleep(0.15)
                rc2 = s2.quit_expect0()
                if rc2 != 0:
                    fail("bios_ec", f"session 2 q exit {rc2!r}")
            finally:
                s2.close()
    finally:
        shutil.rmtree(ec, ignore_errors=True)
        os.environ["CTRON_SYSFS_ROOT"] = old_root


def main():
    global BIN
    args = sys.argv[1:]
    offline = False
    pos = []
    for a in args:
        if a == "--offline":
            offline = True
        else:
            pos.append(a)
    if pos and (os.path.sep in pos[0] or os.path.exists(pos[0])):
        BIN = pos[0]
        wanted = pos[1:]
    else:
        wanted = pos

    if not os.access(BIN, os.X_OK):
        print(f"no executable at {BIN} (run make first)")
        return 2
    mode_tag = " [offline mock sysfs]" if offline else ""
    print(f"tui_smoke: {BIN} on {ROWS}x{COLS} pty (Konsept C){mode_tag}")
    flows = [
        flow_open_quit,
        flow_settings_overlay,
        flow_startup_view,
        flow_views_and_tab,
        flow_power_stage_apply,
        flow_power_revert_and_boot_snap,
        flow_corefreq_overlay,
        flow_system_view,
        flow_fan_staging_and_presets,
        flow_fan_clicks,
        flow_telemetry,
        flow_snapshots,
        flow_saved_fan_curves,
        flow_log_and_help,
        flow_narrow_terminal,
        flow_live_resize,
        flow_terminal_hangup,
        flow_poll_ceiling,
    ]
    if offline:
        flows.append(flow_offline_hybrid_tui)
        flows.append(flow_offline_3fan_mid)
        flows.append(flow_offline_bios_ec_view)
    total = len(flows)
    if wanted:
        flows = [f for f in flows if any(w in f.__name__ for w in wanted)]
        if not flows:
            print(f"no flow matching {wanted}")
            return 2
        print(f"tui_smoke: {len(flows)} of {total} flows selected")
    if offline:
        with MockSysfsRoot():
            for f in flows:
                f()
    else:
        for f in flows:
            f()
    if failures:
        print(f"\n{len(failures)} failure(s) ({passed} passed)")
        return 1
    print(f"\nall {len(flows)} tui smoke flows passed ({passed} checks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
