#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "control_internal.h"
#include "daeboard.h"
#include "util.h"
#include "settings.h"
#include "display/display.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* ---- aura tables ------------------------------------------------------ */

const char *const AURA_EFFECTS[] = {
    "static", "breathe", "rainbow-cycle", "rainbow-wave",
    "pulse", "comet", "flash", "stars",
    "rain", "highlight", "laser", "ripple"
};
const int AURA_EFFECT_COUNT = (int)(sizeof(AURA_EFFECTS) / sizeof(AURA_EFFECTS[0]));

const char *const AURA_COLOR_NAMES[] = {
    "Ice", "Red", "Green", "Blue", "Yellow", "Purple", "Orange", "White"
};
const char *const AURA_COLOR_HEX[] = {
    "00ffff", "ff0000", "00ff00", "0055ff", "ffff00", "ff00ff", "ff7700", "ffffff"
};
const int AURA_COLOR_COUNT = (int)(sizeof(AURA_COLOR_NAMES) / sizeof(AURA_COLOR_NAMES[0]));

int ctrl_aura_effect_idx(const char *name)
{
    if (!name)
        return -1;
    for (int i = 0; i < AURA_EFFECT_COUNT; i++)
        if (ut_ascii_ieq(name, AURA_EFFECTS[i]))
            return i;
    return -1;
}

/* ---- GPU clock lock ----------------------------------------------------- */

int ctrl_gpu_clock_ok(int mhz, const char *samples)
{
    int v[8];
    int n = ut_parse_ints(samples, v, 8);

    if (n < 1)
        return 0; /* nothing readable: cannot verify */
    for (int i = 0; i < n; i++)
        if (v[i] > mhz + 2) /* +2: the driver snaps to its clock grid */
            return 0;
    return 1;
}

/* the driver reports success ("GPU clocks set to ...") but exposes no
 * lock flag to read back (applications clocks are deprecated on 615+,
 * the event-reason mask ignores the lock) — so rule 4 here means
 * sampling the current clock: every sample must sit at or below the
 * lock. Two load-race guards: a settle delay first (the current clock
 * can still report the pre-lock boost right after the write), then up
 * to three rounds — one stale high sample under load must not fail an
 * applied lock; a consistent overshoot must. */
static int gpu_clock_verify(int mhz, char *samples, size_t n)
{
    usleep(250000);
    for (int round = 0; round < 3; round++) {
        size_t off = 0;
        samples[0] = '\0';
        for (int i = 0; i < 3; i++) {
            char one[32] = {0};
            const char *q[] = { "nvidia-smi",
                                "--query-gpu=clocks.current.graphics",
                                "--format=csv,noheader,nounits", NULL };
            if (ut_exec_argv(q, one, sizeof(one)) == 0 && one[0]) {
                int w = snprintf(samples + off, n - off, "%s%s",
                                 off ? "," : "", one);
                if (w < 0 || (size_t)w >= n - off)
                    break;
                off += (size_t)w;
            }
            usleep(120000);
        }
        if (ctrl_gpu_clock_ok(mhz, samples))
            return 1;
        usleep(250000);
    }
    return 0;
}

/* sudo resets PATH, so the binary has to be an absolute path. It is
 * not /usr/sbin/nvidia-smi on NixOS or Debian. */
static int nvidia_smi_bin(char *out, size_t n)
{
    if (ut_find_in_path("nvidia-smi", out, n) != 0)
        return -1;
    if (out[0] != '/' || strchr(out, '\'') || strchr(out, ' '))
        return -1;
    return 0;
}

int ctrl_gpu_clock_lock(hw_state_t *hw, int mhz)
{
    char bin[256];
    if (!hw->has_nvidia_smi || nvidia_smi_bin(bin, sizeof(bin)) != 0) {
        ut_log("gpu clock: nvidia-smi is not on PATH");
        return -1;
    }
    int cap = hw->gpu_mhz_max > 0 ? hw->gpu_mhz_max : 4096;
    mhz = ut_clamp_i(mhz, 200, cap);

    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        ut_log("gpu clock: lock %d FAILED (disabled by write_pref=no sudo)",
               mhz);
        return -1;
    }

    char out[256] = {0};
    char pair[24];
    /* 0,<mhz>: cap boost ceiling at mhz while letting idle drop to P8 */
    snprintf(pair, sizeof(pair), "0,%d", mhz);
    const char *av[] = { "sudo", "-n", bin, "-lgc", pair, NULL };
    int rc = ut_exec_argv_both(av, out, sizeof(out));
    if (rc != 0 || !strstr(out, "GPU clocks set to")) {
        if (rc != 0 && (strstr(out, "sudo:") || strstr(out, "password")))
            ut_priv_denied_mark();
        ut_log("gpu clock: lock %d FAILED (sudo -n %s) %s",
               mhz, bin, out[0] ? out : "no output");
        return -1;
    }
    char samples[128];
    if (!gpu_clock_verify(mhz, samples, sizeof(samples))) {
        ut_log("gpu clock: lock %d VERIFY FAILED (samples: %s)", mhz, samples);
        return -1;
    }
    hw->gpu_clock_lock = mhz;
    hw->gpu_clock_from_mem = false;
    ut_log("gpu clock: locked %d MHz (verified: %s)", mhz, samples);
    return 0;
}

int ctrl_gpu_clock_reset(hw_state_t *hw)
{
    char bin[256];
    if (!hw->has_nvidia_smi || nvidia_smi_bin(bin, sizeof(bin)) != 0) {
        ut_log("gpu clock: nvidia-smi is not on PATH");
        return -1;
    }
    if (!ut_sudo_fallback_allowed()) {
        ut_priv_denied_mark();
        ut_log("gpu clock: reset FAILED (disabled by write_pref=no sudo)");
        return -1;
    }
    char out[256] = {0};
    const char *av[] = { "sudo", "-n", bin, "-rgc", NULL };
    int rc = ut_exec_argv_both(av, out, sizeof(out));
    if (rc != 0) {
        if (strstr(out, "sudo:") || strstr(out, "password"))
            ut_priv_denied_mark();
        ut_log("gpu clock: reset FAILED (sudo -n %s) %s",
               bin, out[0] ? out : "no output");
        return -1;
    }
    hw->gpu_clock_lock = 0;
    hw->gpu_clock_from_mem = false;
    /* no driver flag marks "unlocked": rc + output is all we get */
    ut_log("gpu clock: lock reset (rc=0, not further verifiable)");
    return 0;
}

/* ---- display ---------------------------------------------------------- */

int ctrl_set_hz(hw_state_t *hw, int hz)
{
    const display_ops_t *d = display_get();
    if (!d) {
        ut_log("display: no backend for this session");
        return -1;
    }
    int want = display_nearest_hz(hz);
    if (d->set_hz(want) == 0) {
        hw->hz_cur = want;
        ut_log("display: %d Hz (%s)", want, d->name);
        return 0;
    }
    ut_log("display: set %d Hz FAILED", want);
    return -1;
}

/* ---- keyboard / aura --------------------------------------------------- */

int ctrl_set_kbd(hw_state_t *hw, hw_kbd_t lvl)
{
    if (lvl < 0 || lvl >= HW_KBD_COUNT)
        return -1;
    if (db_up()) {
        if (db_set_brightness((int)lvl) == 0) {
            hw->kbd = lvl;
            ut_log("kbd backlight: %s via daeboard", hw_kbd_name(lvl));
            return 0;
        }
        ut_log("kbd backlight: daeboard refused");
        return -1;
    }
    int rc = -1;
    char a_why[96] = "";

    if (hw->has_asusctl && ctrl_use_asusctl_first()) {
        const char *av[] = { "asusctl", "leds", "set", hw_kbd_name(lvl), NULL };
        rc = ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, a_why, sizeof(a_why));
    }
    if (rc != 0) {
        /* the leds node takes an integer level, not the name — a
         * name write fails EINVAL and the fallback never worked */
        char val[8];
        snprintf(val, sizeof(val), "%d", (int)lvl);
        rc = ut_priv_write("/sys/class/leds/asus::kbd_backlight/brightness", val);
    }
    if (rc == 0) {
        hw->kbd = lvl;
        ut_log("kbd backlight: %s", hw_kbd_name(lvl));
    } else if (a_why[0]) {
        ut_log("kbd backlight: FAILED (asusctl: %.60s; sysfs unwritable)", a_why);
    } else {
        ut_log("kbd backlight: FAILED");
    }
    return rc;
}

int ctrl_aura_supported(const hw_state_t *hw, int effect_idx)
{
    if (effect_idx < 0 || effect_idx >= AURA_EFFECT_COUNT)
        return 0;
    if (!hw || !hw->has_aura)
        return 1;
    int num = hw_aura_mode_num(AURA_EFFECTS[effect_idx]);
    if (num < 0)
        return 0;
    if (hw->has_kbd_rgb_mode && hw_aura_tuf_direct_mode(num))
        return 1;
    if (hw->aura_mode_n > 0) {
        for (int i = 0; i < hw->aura_mode_n; i++)
            if (hw->aura_modes[i] == num)
                return 1;
        return 0;
    }
    if (hw->has_kbd_rgb_mode)
        return 0;
    return 1;
}

static bool aura_hex_ok(const char *hex)
{
    return hex && strlen(hex) == 6 &&
           strspn(hex, "0123456789abcdefABCDEF") == 6;
}

int ctrl_aura_tuf_sysfs_fmt(int cmd, int mode_num, const char *hex,
                            int speed, char *out, size_t n)
{
    if (!out || n == 0 || (cmd != 0 && cmd != 1) ||
        !hw_aura_tuf_direct_mode(mode_num) || !aura_hex_ok(hex))
        return -1;
    if (speed <= 0)
        speed = 235; /* 0xEB = Med */
    if (speed != 225 && speed != 235 && speed != 245)
        return -1;
    unsigned v = (unsigned)strtoul(hex, NULL, 16);
    unsigned r = (v >> 16) & 0xFFu;
    unsigned g = (v >> 8) & 0xFFu;
    unsigned b = v & 0xFFu;
    int w = snprintf(out, n, "%d %d %u %u %u %d", cmd, mode_num, r, g, b, speed);
    return (w > 0 && (size_t)w < n) ? 0 : -1;
}

static bool aura_asusd_lists_mode(const hw_state_t *hw, int mode_num)
{
    if (!hw || hw->aura_mode_n <= 0)
        return true; /* unknown list: let asusctl try */
    for (int i = 0; i < hw->aura_mode_n; i++)
        if (hw->aura_modes[i] == mode_num)
            return true;
    return false;
}

static int aura_write_tuf_sysfs(hw_state_t *hw, const char *effect,
                                int mode_num, const char *hex)
{
    if (!hw->has_kbd_rgb_mode || !hw_aura_tuf_direct_mode(mode_num))
        return -1;
    char payload[48];
    if (ctrl_aura_tuf_sysfs_fmt(1, mode_num, hex, 235,
                                payload, sizeof(payload)) != 0)
        return -1;
    const char *path = "/sys/class/leds/asus::kbd_backlight/kbd_rgb_mode";
    int rc = ut_priv_write(path, payload);
    if (rc != 0) {
        /* Some TUF firmwares reject cmd=1 (save); retry transient cmd=0 */
        if (ctrl_aura_tuf_sysfs_fmt(0, mode_num, hex, 235,
                                    payload, sizeof(payload)) == 0)
            rc = ut_priv_write(path, payload);
    }
    if (rc == 0) {
        hw->has_aura = true;
        hw->aura_mode = mode_num;
        hw->aura_rgb = (int)strtol(hex, NULL, 16);
        hw->aura_direct_active = true;
        ut_log("aura: %s #%s via kbd_rgb_mode (write-only sysfs)", effect, hex);
        return 0;
    }
    ut_log("aura: %s #%s FAILED (kbd_rgb_mode sysfs)", effect, hex);
    return -1;
}

int ctrl_set_aura_ex(hw_state_t *hw, int effect_idx, const char *hex)
{
    if (effect_idx < 0 || effect_idx >= AURA_EFFECT_COUNT || !aura_hex_ok(hex))
        return -1;

    const char *effect = AURA_EFFECTS[effect_idx];
    int mode_num = hw_aura_mode_num(effect);
    bool is_static = (mode_num == HW_AURA_MODE_STATIC);

    if (!ctrl_aura_supported(hw, effect_idx)) {
        ut_log("aura: FAILED — %s is not supported on this keyboard", effect);
        return -1;
    }

    if (db_up()) {
        if (!is_static) {
            ut_log("aura: %s stays with daeboard macros, not asusctl", effect);
            return -1;
        }
        if (db_set_color(hex) == 0) {
            ut_log("aura: static #%s via daeboard (unverified)", hex);
            return 0;
        }
        ut_log("aura: daeboard color failed");
        return -1;
    }

    bool can_tuf_direct = hw->has_kbd_rgb_mode && hw_aura_tuf_direct_mode(mode_num);
    bool try_asusctl = hw->has_asusctl && ctrl_use_asusctl_first() &&
                       (aura_asusd_lists_mode(hw, mode_num) || !can_tuf_direct);

    if (!try_asusctl) {
        if (can_tuf_direct)
            return aura_write_tuf_sysfs(hw, effect, mode_num, hex);
        if (!hw->has_asusctl) {
            ut_log("aura: no kbd_rgb_mode sysfs and asusctl not available");
            return -1;
        }
    }

    const char *av[12];
    int n = 0;
    av[n++] = "asusctl";
    av[n++] = "aura";
    av[n++] = "effect";

    if (!strcmp(effect, "static") || !strcmp(effect, "pulse") ||
        !strcmp(effect, "comet") || !strcmp(effect, "flash")) {
        av[n++] = effect;
        av[n++] = "-c";
        av[n++] = hex;
    } else if (!strcmp(effect, "highlight") || !strcmp(effect, "laser") ||
               !strcmp(effect, "ripple")) {
        av[n++] = effect;
        av[n++] = "-c";
        av[n++] = hex;
        av[n++] = "--speed";
        av[n++] = "med";
    } else if (!strcmp(effect, "breathe") || !strcmp(effect, "stars")) {
        av[n++] = effect;
        av[n++] = "--colour";
        av[n++] = hex;
        av[n++] = "--colour2";
        av[n++] = "000000";
        av[n++] = "--speed";
        av[n++] = "med";
    } else if (!strcmp(effect, "rainbow-cycle") || !strcmp(effect, "rain")) {
        av[n++] = effect;
        av[n++] = "--speed";
        av[n++] = "med";
    } else if (!strcmp(effect, "rainbow-wave")) {
        av[n++] = "rainbow-wave";
        av[n++] = "--direction";
        av[n++] = "right";
        av[n++] = "--speed";
        av[n++] = "med";
    } else {
        av[n++] = effect;
        av[n++] = "-c";
        av[n++] = hex;
    }
    av[n] = NULL;

    char a_why[96] = "";
    int rc = ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, a_why, sizeof(a_why));
    if (rc != 0) {
        if (can_tuf_direct)
            return aura_write_tuf_sysfs(hw, effect, mode_num, hex);
        ut_log("aura: %s #%s FAILED%s%.56s%s", effect, hex,
               a_why[0] ? " (" : "", a_why, a_why[0] ? ")" : "");
        return -1;
    }
    if (!hw->has_aura) {
        ut_log("aura: %s #%s sent (asusd unreadable — unverified)", effect, hex);
        return 0;
    }

    int want = (int)strtol(hex, NULL, 16);
    /* rainbow-cycle / rain / rainbow-wave take no colour argument at all
     * (see the argv above), so the read-back cannot expect ours */
    bool uses_colour = strcmp(effect, "rainbow-cycle") != 0 &&
                       strcmp(effect, "rain") != 0 &&
                       strcmp(effect, "rainbow-wave") != 0;
    int mode = -1, rgb = -1;
    bool read_ok = false, applied = false;
    for (int try = 0; try < 3 && !applied; try++) {
        if (try)
            usleep(60 * 1000);
        read_ok = hw_aura_read_live(&mode, &rgb) == 0;
        applied = read_ok && mode == mode_num &&
                  (!uses_colour || rgb == want);
    }
    if (read_ok) {
        hw->aura_mode = mode;
        hw->aura_rgb = rgb;
        hw->aura_direct_active = false;
    }
    if (applied) {
        ut_log("aura: %s #%s verified", effect, hex);
        return 0;
    }
    if (!read_ok && can_tuf_direct)
        return aura_write_tuf_sysfs(hw, effect, mode_num, hex);
    if (read_ok) {
        char lab[24];
        ut_log("aura: %s #%s FAILED — LEDs did not change (live: %s #%06x)",
               effect, hex, hw_aura_mode_label(mode, lab, sizeof(lab)), rgb);
    } else {
        ut_log("aura: %s #%s FAILED — asusd did not answer the read-back",
               effect, hex);
    }
    return -1;
}

int ctrl_set_aura(hw_state_t *hw, int effect_idx, int color_idx)
{
    if (color_idx < 0 || color_idx >= AURA_COLOR_COUNT)
        color_idx = 0;
    return ctrl_set_aura_ex(hw, effect_idx, AURA_COLOR_HEX[color_idx]);
}

int ctrl_set_aura_hex(hw_state_t *hw, const char *hex)
{
    return ctrl_set_aura_ex(hw, ctrl_aura_effect_idx("static"), hex);
}

static int aura_parse_bool_tok(const char *s, size_t len)
{
    while (len > 0 && (*s == ' ' || *s == '\t')) { s++; len--; }
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t')) len--;
    if (len == 0 || len >= 16)
        return -1;
    char tok[16];
    memcpy(tok, s, len);
    tok[len] = '\0';
    if (ut_ascii_ieq(tok, "1") || ut_ascii_ieq(tok, "on") || ut_ascii_ieq(tok, "true"))
        return 1;
    if (ut_ascii_ieq(tok, "0") || ut_ascii_ieq(tok, "off") || ut_ascii_ieq(tok, "false"))
        return 0;
    return -1;
}

int ctrl_aura_power_parse(const char *s, int *boot, int *awake, int *sleep)
{
    if (!s || !s[0])
        return -1;
    while (*s == ' ' || *s == '\t')
        s++;
    size_t slen = strlen(s);
    while (slen > 0 && (s[slen - 1] == ' ' || s[slen - 1] == '\t'))
        slen--;
    if (slen == 0 || slen >= 48)
        return -1;

    char buf[48];
    memcpy(buf, s, slen);
    buf[slen] = '\0';

    int b = -1, a = -1, sl = -1;
    if (ut_ascii_ieq(buf, "on") || ut_ascii_ieq(buf, "all")) {
        b = 1; a = 1; sl = 1;
    } else if (ut_ascii_ieq(buf, "off") || ut_ascii_ieq(buf, "none")) {
        b = 0; a = 0; sl = 0;
    } else if (ut_ascii_ieq(buf, "awake") || ut_ascii_ieq(buf, "nosleep")) {
        b = 0; a = 1; sl = 0;
    } else {
        const char *c1 = strchr(buf, ',');
        const char *c2 = c1 ? strchr(c1 + 1, ',') : NULL;
        if (!c1 || !c2 || strchr(c2 + 1, ','))
            return -1;
        b = aura_parse_bool_tok(buf, (size_t)(c1 - buf));
        a = aura_parse_bool_tok(c1 + 1, (size_t)(c2 - (c1 + 1)));
        sl = aura_parse_bool_tok(c2 + 1, strlen(c2 + 1));
        if (b < 0 || a < 0 || sl < 0)
            return -1;
    }

    if (boot)  *boot = b;
    if (awake) *awake = a;
    if (sleep) *sleep = sl;
    return 0;
}

int ctrl_aura_tuf_state_fmt(int cmd, int boot, int awake, int sleep,
                            char *out, size_t n)
{
    if (!out || n == 0 || (cmd != 0 && cmd != 1))
        return -1;
    if ((boot != 0 && boot != 1) || (awake != 0 && awake != 1) ||
        (sleep != 0 && sleep != 1))
        return -1;
    /* shutdown animation follows boot state */
    int w = snprintf(out, n, "%d %d %d %d %d", cmd, boot, awake, sleep, boot);
    return (w > 0 && (size_t)w < n) ? 0 : -1;
}

static int aura_write_tuf_state_sysfs(hw_state_t *hw, bool boot, bool awake, bool sleep)
{
    if (!hw->has_kbd_rgb_state)
        return -1;
    int b = boot ? 1 : 0, a = awake ? 1 : 0, s = sleep ? 1 : 0;
    char payload[32];
    if (ctrl_aura_tuf_state_fmt(1, b, a, s, payload, sizeof(payload)) != 0)
        return -1;
    const char *path = "/sys/class/leds/asus::kbd_backlight/kbd_rgb_state";
    int rc = ut_priv_write(path, payload);
    if (rc != 0) {
        /* Some TUF firmwares reject cmd=1 (save); retry transient cmd=0 */
        if (ctrl_aura_tuf_state_fmt(0, b, a, s, payload, sizeof(payload)) == 0)
            rc = ut_priv_write(path, payload);
    }
    if (rc == 0) {
        hw->aura_pwr_boot = b;
        hw->aura_pwr_awake = a;
        hw->aura_pwr_sleep = s;
        hw->aura_pwr_direct_active = true;
        ut_log("aura power: boot=%s awake=%s sleep=%s via kbd_rgb_state (write-only sysfs)",
               b ? "on" : "off", a ? "on" : "off", s ? "on" : "off");
        return 0;
    }
    ut_log("aura power: boot=%s awake=%s sleep=%s FAILED (kbd_rgb_state sysfs)",
           b ? "on" : "off", a ? "on" : "off", s ? "on" : "off");
    return -1;
}

int ctrl_set_aura_power(hw_state_t *hw, bool boot, bool awake, bool sleep)
{
    if (!hw)
        return -1;
    int b = boot ? 1 : 0, a = awake ? 1 : 0, s = sleep ? 1 : 0;

    if (hw->has_asusctl && ctrl_use_asusctl_first()) {
        char a_why[96] = "";
        const char *av[] = {
            "asusctl", "aura", "power-tuf", "--keyboard",
            "--boot",  b ? "true" : "false",
            "--awake", a ? "true" : "false",
            "--sleep", s ? "true" : "false",
            NULL
        };
        if (ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S,
                                 a_why, sizeof(a_why)) == 0) {
            hw->aura_pwr_boot = b;
            hw->aura_pwr_awake = a;
            hw->aura_pwr_sleep = s;
            hw->aura_pwr_direct_active = false;
            ut_log("aura power: boot=%s awake=%s sleep=%s",
                   b ? "on" : "off", a ? "on" : "off", s ? "on" : "off");
            return 0;
        }
        if (hw->has_kbd_rgb_state)
            return aura_write_tuf_state_sysfs(hw, boot, awake, sleep);
        ut_log("aura power: boot=%s awake=%s sleep=%s FAILED (asusctl%s%.48s)",
               b ? "on" : "off", a ? "on" : "off", s ? "on" : "off",
               a_why[0] ? ": " : "", a_why);
        return -1;
    }

    if (hw->has_kbd_rgb_state)
        return aura_write_tuf_state_sysfs(hw, boot, awake, sleep);

    if (hw->has_asusctl) {
        char a_why[96] = "";
        const char *av[] = {
            "asusctl", "aura", "power-tuf", "--keyboard",
            "--boot",  b ? "true" : "false",
            "--awake", a ? "true" : "false",
            "--sleep", s ? "true" : "false",
            NULL
        };
        if (ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S,
                                 a_why, sizeof(a_why)) == 0) {
            hw->aura_pwr_boot = b;
            hw->aura_pwr_awake = a;
            hw->aura_pwr_sleep = s;
            hw->aura_pwr_direct_active = false;
            ut_log("aura power: boot=%s awake=%s sleep=%s",
                   b ? "on" : "off", a ? "on" : "off", s ? "on" : "off");
            return 0;
        }
        ut_log("aura power: boot=%s awake=%s sleep=%s FAILED (asusctl%s%.48s)",
               b ? "on" : "off", a ? "on" : "off", s ? "on" : "off",
               a_why[0] ? ": " : "", a_why);
        return -1;
    }

    ut_log("aura power: no kbd_rgb_state sysfs and asusctl not available");
    return -1;
}


/* ---- fans ------------------------------------------------------------- */

static int fan_curve_base(hw_state_t *hw, char *out, size_t n)
{
    /* same path cache the read layer uses, so reads and writes can
     * never disagree after a renumber */
    return hw_path_fan_curve(hw, out, n);
}

/* "30c:40,45c:90,..." for asusctl fan-curve --data (always 8 points). */
static void fan_curve_data_str(const fan_curve_t *fc8, char *out, size_t n)
{
    size_t off = 0;
    out[0] = '\0';
    int cnt = (fc8 && fc8->n > 0 && fc8->n <= FAN_POINTS) ? fc8->n : 0;
    for (int i = 0; i < cnt; i++) {
        int w = snprintf(out + off, n - off, "%s%dc:%d",
                         i ? "," : "", fc8->temp_c[i], fc8->pwm[i]);
        if (w < 0 || (size_t)w >= n - off)
            break;
        off += (size_t)w;
    }
}

/* pwmN_enable read-back. Points are not enough: the driver keeps them
 * while the curve is off (enable 2). */
static int fan_enable_ok(const char *base, const char *pwm, bool on)
{
    char p[300];
    snprintf(p, sizeof(p), "%s/%s_enable", base, pwm);
    return ut_read_int(p) == fan_enable_raw(on);
}

/* Rule 4 — verify the writes by reading back from asus_custom_fan_curve
 * hwmon (world-readable even when sysfs writes go through asusctl/asusd).
 * When a fan's custom curve is disabled (`on == false`), `pwmN_enable == 2`
 * is the effective hardware state; when enabled (`on == true`), all 8
 * temperature+PWM points AND `pwmN_enable == 1` must match. */
static void fan_verify_hw8(const char *base,
                           const fan_curve_t *cpu8, bool cpu_on,
                           const fan_curve_t *gpu8, bool gpu_on,
                           const fan_curve_t *mid8, bool mid_on, bool has_mid,
                           int *cpu_ok, int *gpu_ok, int *mid_ok,
                           int *en_cpu, int *en_gpu, int *en_mid)
{
    *en_cpu = fan_enable_ok(base, "pwm1", cpu_on);
    *en_gpu = fan_enable_ok(base, "pwm2", gpu_on);
    *en_mid = has_mid ? fan_enable_ok(base, "pwm3", mid_on) : 1;
    *cpu_ok = cpu_on ? 0 : (*en_cpu ? FAN_POINTS : 0);
    *gpu_ok = gpu_on ? 0 : (*en_gpu ? FAN_POINTS : 0);
    *mid_ok = has_mid ? (mid_on ? 0 : (*en_mid ? FAN_POINTS : 0)) : FAN_POINTS;

    char p[300];
    for (int i = 0; i < FAN_POINTS; i++) {
        int t, w;
        if (cpu_on) {
            snprintf(p, sizeof(p), "%s/pwm1_auto_point%d_temp", base, i + 1);
            t = ut_read_int(p);
            snprintf(p, sizeof(p), "%s/pwm1_auto_point%d_pwm", base, i + 1);
            w = ut_read_int(p);
            if (t == cpu8->temp_c[i] && w == cpu8->pwm[i])
                (*cpu_ok)++;
        }
        if (gpu_on) {
            snprintf(p, sizeof(p), "%s/pwm2_auto_point%d_temp", base, i + 1);
            t = ut_read_int(p);
            snprintf(p, sizeof(p), "%s/pwm2_auto_point%d_pwm", base, i + 1);
            w = ut_read_int(p);
            if (t == gpu8->temp_c[i] && w == gpu8->pwm[i])
                (*gpu_ok)++;
        }
        if (has_mid && mid_on) {
            snprintf(p, sizeof(p), "%s/pwm3_auto_point%d_temp", base, i + 1);
            t = ut_read_int(p);
            snprintf(p, sizeof(p), "%s/pwm3_auto_point%d_pwm", base, i + 1);
            w = ut_read_int(p);
            if (t == mid8->temp_c[i] && w == mid8->pwm[i])
                (*mid_ok)++;
        }
    }
}

static int fan_write_asusctl(const hw_state_t *hw,
                             const fan_curve_t *cpu8,
                             const fan_curve_t *gpu8,
                             const fan_curve_t *mid8,
                             char *why, size_t why_n)
{
    const char *prof = hw_profile_name(hw->profile);
    char data[256];
    if (why && why_n > 0)
        why[0] = '\0';

    /* Fail fast on the first failed/timed-out asusctl call: right after a
     * power profile switch asusd may stall on D-Bus, and burning 4-6 sequential
     * timeouts in a row is pointless when ctrl_fan_write() falls back to
     * direct sysfs whenever a_ok != 1. */
    if (!hw->fan_cpu_on || !hw->fan_gpu_on ||
        (hw->has_fan_mid && !hw->fan_mid_on))
        ut_progress("fan curves: asusctl (disable)");

    /* Disable off fans first so EC auto-reset cannot clear an active fan. */
    if (!hw->fan_cpu_on) {
        const char *av[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", "false", "--fan", "cpu", NULL
        };
        if (ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
    }
    if (!hw->fan_gpu_on) {
        const char *av[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", "false", "--fan", "gpu", NULL
        };
        if (ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
    }
    if (hw->has_fan_mid && !hw->fan_mid_on) {
        const char *av[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", "false", "--fan", "mid", NULL
        };
        if (ctrl_asusctl_exec_ex(av, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
    }

    if (hw->fan_cpu_on) {
        ut_progress("fan curves: asusctl (CPU)");
        fan_curve_data_str(cpu8, data, sizeof(data));
        const char *av1[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "cpu", "--data", data, NULL
        };
        if (ctrl_asusctl_exec_ex(av1, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
        const char *av2[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", "true", "--fan", "cpu", NULL
        };
        if (ctrl_asusctl_exec_ex(av2, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
    }
    if (hw->fan_gpu_on) {
        ut_progress("fan curves: asusctl (GPU)");
        fan_curve_data_str(gpu8, data, sizeof(data));
        const char *av3[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "gpu", "--data", data, NULL
        };
        if (ctrl_asusctl_exec_ex(av3, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
        const char *av4[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", "true", "--fan", "gpu", NULL
        };
        if (ctrl_asusctl_exec_ex(av4, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
    }
    if (hw->has_fan_mid && hw->fan_mid_on) {
        ut_progress("fan curves: asusctl (MID)");
        fan_curve_data_str(mid8, data, sizeof(data));
        const char *av5[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "mid", "--data", data, NULL
        };
        if (ctrl_asusctl_exec_ex(av5, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
        const char *av6[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curve", "true", "--fan", "mid", NULL
        };
        if (ctrl_asusctl_exec_ex(av6, CTRL_ASUSCTL_TIMEOUT_S, why, why_n) != 0)
            return 0;
    }
    return 1;
}

static int fan_write_sysfs(hw_state_t *hw, const char *base,
                           const fan_curve_t *cpu8,
                           const fan_curve_t *gpu8,
                           const fan_curve_t *mid8)
{
    char path[300], val[16];

    /* 1. Write disabled (2) flags FIRST: in asus-wmi, writing pwmN_enable = 2
     *    resets custom-curve enable across ALL fans in the EC, so disabling a
     *    fan after enabling another would silently turn the other off too.
     *    This also serves as an immediate permission probe (<80 ms bail). */
    if (!hw->fan_cpu_on) {
        snprintf(path, sizeof(path), "%s/pwm1_enable", base);
        snprintf(val, sizeof(val), "%d", fan_enable_raw(false));
        if (ut_priv_write(path, val) != 0)
            goto denied;
    }
    if (!hw->fan_gpu_on) {
        snprintf(path, sizeof(path), "%s/pwm2_enable", base);
        snprintf(val, sizeof(val), "%d", fan_enable_raw(false));
        if (ut_priv_write(path, val) != 0)
            goto denied;
    }
    if (hw->has_fan_mid && !hw->fan_mid_on) {
        snprintf(path, sizeof(path), "%s/pwm3_enable", base);
        snprintf(val, sizeof(val), "%d", fan_enable_raw(false));
        if (ut_priv_write(path, val) != 0)
            goto denied;
    }

    /* 2. Write 8-point curves for active fans (point writes clear enable). */
    for (int i = 0; i < FAN_POINTS; i++) {
        if (hw->fan_cpu_on) {
            snprintf(path, sizeof(path), "%s/pwm1_auto_point%d_temp", base, i + 1);
            snprintf(val, sizeof(val), "%d", cpu8->temp_c[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
            snprintf(path, sizeof(path), "%s/pwm1_auto_point%d_pwm", base, i + 1);
            snprintf(val, sizeof(val), "%d", cpu8->pwm[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
        }
        if (hw->fan_gpu_on) {
            snprintf(path, sizeof(path), "%s/pwm2_auto_point%d_temp", base, i + 1);
            snprintf(val, sizeof(val), "%d", gpu8->temp_c[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
            snprintf(path, sizeof(path), "%s/pwm2_auto_point%d_pwm", base, i + 1);
            snprintf(val, sizeof(val), "%d", gpu8->pwm[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
        }
        if (hw->has_fan_mid && hw->fan_mid_on) {
            snprintf(path, sizeof(path), "%s/pwm3_auto_point%d_temp", base, i + 1);
            snprintf(val, sizeof(val), "%d", mid8->temp_c[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
            snprintf(path, sizeof(path), "%s/pwm3_auto_point%d_pwm", base, i + 1);
            snprintf(val, sizeof(val), "%d", mid8->pwm[i]);
            if (ut_priv_write(path, val) != 0)
                goto denied;
        }
    }

    /* 3. Enable (1) active fans LAST so points and disables cannot clear them. */
    if (hw->fan_cpu_on) {
        snprintf(path, sizeof(path), "%s/pwm1_enable", base);
        snprintf(val, sizeof(val), "%d", fan_enable_raw(true));
        if (ut_priv_write(path, val) != 0)
            goto denied;
    }
    if (hw->fan_gpu_on) {
        snprintf(path, sizeof(path), "%s/pwm2_enable", base);
        snprintf(val, sizeof(val), "%d", fan_enable_raw(true));
        if (ut_priv_write(path, val) != 0)
            goto denied;
    }
    if (hw->has_fan_mid && hw->fan_mid_on) {
        snprintf(path, sizeof(path), "%s/pwm3_enable", base);
        snprintf(val, sizeof(val), "%d", fan_enable_raw(true));
        if (ut_priv_write(path, val) != 0)
            goto denied;
    }
    return 0;

denied:
    hw->fan_sysfs_dead = true;
    if (!hw->cache.fan_sysfs_dead_logged) {
        hw->cache.fan_sysfs_dead_logged = true;
        ut_log("fan sysfs path unwritable this session — asusctl path only");
    }
    return -1;
}

fan_write_verdict_t fan_write_verdict_ex(int rc, int vok_cpu, int vok_gpu,
                                         int vok_mid, bool has_mid, int a_ok)
{
    if (rc == 0) {
        bool mid_ok = !has_mid || vok_mid == FAN_POINTS;
        if (vok_cpu == FAN_POINTS && vok_gpu == FAN_POINTS && mid_ok)
            return FAN_W_VERIFIED;
        if (vok_cpu >= 0)
            return FAN_W_VERIFY_FAIL;
        /* no fan hwmon: the sysfs block never ran — the asusctl
         * outcome is the ONLY thing that happened */
        return a_ok == 1 ? FAN_W_ASUSCTL : FAN_W_FAILED;
    }
    if (a_ok == 1)
        return FAN_W_ASUSCTL;
    return FAN_W_FAILED;
}

fan_write_verdict_t fan_write_verdict(int rc, int vok_cpu, int vok_gpu, int a_ok)
{
    return fan_write_verdict_ex(rc, vok_cpu, vok_gpu, FAN_POINTS, false, a_ok);
}

int ctrl_fan_write(hw_state_t *hw)
{
    char base[256];
    int rc = -1;
    int enable_bad = 0;
    int vok_cpu = -1, vok_gpu = -1, vok_mid = -1; /* -1: no hwmon, not verified */
    int a_ok = -1;                                /* -1: not attempted */
    char a_why[96] = "";
    bool sysfs_ok = false;

    /* Always target the real live platform_profile so asusctl --mod-profile
     * modifies the active profile rather than a stale cached one. */
    int live_prof = ctrl_active_profile_read();
    if (live_prof >= 0)
        hw->profile = (hw_profile_t)live_prof;

    fan_curve_t cpu8, gpu8, mid8;
    fan_to_hw8(&hw->fan_cpu, &cpu8);
    fan_to_hw8(&hw->fan_gpu, &gpu8);
    fan_to_hw8(&hw->fan_mid, &mid8);

    bool have_hwmon = (fan_curve_base(hw, base, sizeof(base)) == 0);

    ut_progress("fan curves: writing to the EC");

    /* Rule 2 chain: asusctl first (passwordless D-Bus + daemon persistence),
     * then direct/sudo sysfs fallback when asusctl is absent, disabled by
     * preference, or fails. */
    if (hw->has_asusctl && ctrl_use_asusctl_first())
        a_ok = fan_write_asusctl(hw, &cpu8, &gpu8, &mid8, a_why, sizeof(a_why));

    if (have_hwmon && !hw->fan_sysfs_dead && a_ok != 1) {
        ut_progress("fan curves: writing sysfs");
        if (fan_write_sysfs(hw, base, &cpu8, &gpu8, &mid8) == 0)
            sysfs_ok = true;
    }

    if (hw->has_asusctl && a_ok < 0)
        a_ok = fan_write_asusctl(hw, &cpu8, &gpu8, &mid8, a_why, sizeof(a_why));

    /* Rule 4: whenever asus_custom_fan_curve hwmon exists, read back all
     * enable flags and curve points — whether written via sysfs OR via
     * asusctl/asusd. Retry briefly in case asusd is still flushing. */
    if (have_hwmon) {
        ut_progress("fan curves: verifying EC");
        int en_cpu = 0, en_gpu = 0, en_mid = 1;
        bool wrote_any = (a_ok == 1 || sysfs_ok);
        int tries = wrote_any ? 3 : 1;
        for (int t = 0; t < tries; t++) {
            if (t > 0)
                usleep(50 * 1000);
            fan_verify_hw8(base, &cpu8, hw->fan_cpu_on,
                           &gpu8, hw->fan_gpu_on,
                           &mid8, hw->fan_mid_on, hw->has_fan_mid,
                           &vok_cpu, &vok_gpu, &vok_mid,
                           &en_cpu, &en_gpu, &en_mid);
            if (en_cpu && en_gpu && en_mid &&
                vok_cpu == FAN_POINTS && vok_gpu == FAN_POINTS &&
                (!hw->has_fan_mid || vok_mid == FAN_POINTS))
                break;
        }
        if (wrote_any) {
            if (!en_cpu || !en_gpu || !en_mid) {
                rc = -1;
                a_ok = 0; /* asusd claimed ok, but EC enable did not land */
                enable_bad = 1;
                if (hw->has_fan_mid)
                    ut_log("fan enable read-back: cpu %s, gpu %s, mid %s",
                           en_cpu ? "ok" : "FAILED",
                           en_gpu ? "ok" : "FAILED",
                           en_mid ? "ok" : "FAILED");
                else
                    ut_log("fan enable read-back: cpu %s, gpu %s",
                           en_cpu ? "ok" : "FAILED", en_gpu ? "ok" : "FAILED");
            } else {
                rc = 0;
                if (vok_cpu != FAN_POINTS || vok_gpu != FAN_POINTS ||
                    (hw->has_fan_mid && vok_mid != FAN_POINTS))
                    a_ok = 0; /* force FAN_W_VERIFY_FAIL instead of unverified ok */
            }
        }
    }

    switch (fan_write_verdict_ex(rc, vok_cpu, vok_gpu, vok_mid,
                                 hw->has_fan_mid, a_ok)) {
    case FAN_W_VERIFIED:
        if (hw->fan_cpu_on)
            hw->fan_cpu = cpu8;
        if (hw->fan_gpu_on)
            hw->fan_gpu = gpu8;
        if (hw->has_fan_mid && hw->fan_mid_on)
            hw->fan_mid = mid8;
        if (hw->fan_cpu_on || hw->fan_gpu_on ||
            (hw->has_fan_mid && hw->fan_mid_on))
            hw->fan_custom_preserved = false;
        hw->fan_staged = false;
        rc = 0;
        if (hw->has_fan_mid)
            ut_log("fan curves written (cpu %s, gpu %s, mid %s) · verified %d/%d + %d/%d + %d/%d pts, enable ok",
                   hw->fan_cpu_on ? "on" : "off",
                   hw->fan_gpu_on ? "on" : "off",
                   hw->fan_mid_on ? "on" : "off",
                   vok_cpu, FAN_POINTS, vok_gpu, FAN_POINTS, vok_mid, FAN_POINTS);
        else
            ut_log("fan curves written (cpu %s, gpu %s) · verified %d/%d + %d/%d pts, enable ok",
                   hw->fan_cpu_on ? "on" : "off", hw->fan_gpu_on ? "on" : "off",
                   vok_cpu, FAN_POINTS, vok_gpu, FAN_POINTS);
        if (a_ok == 0 && sysfs_ok && a_why[0])
            ut_log("note: asusctl failed (%.64s) — wrote via sysfs", a_why);
        if (!hw->fan_cpu_on && hw->fan_gpu_on)
            ut_log("note: CPU custom off with GPU on — ASUS EC keeps both on auto until both are enabled");
        else if (hw->fan_cpu_on && !hw->fan_gpu_on)
            ut_log("note: GPU custom off with CPU on — ASUS EC applies custom mode to both fans together");
        break;
    case FAN_W_VERIFY_FAIL:
        /* read-back mismatch: keep staging so retry 'w' is not clobbered */
        if (hw->has_fan_mid)
            ut_log("fan curves written (cpu %s, gpu %s, mid %s) · VERIFY FAILED: cpu %d/%d, gpu %d/%d, mid %d/%d pts",
                   hw->fan_cpu_on ? "on" : "off",
                   hw->fan_gpu_on ? "on" : "off",
                   hw->fan_mid_on ? "on" : "off",
                   vok_cpu, FAN_POINTS, vok_gpu, FAN_POINTS, vok_mid, FAN_POINTS);
        else
            ut_log("fan curves written (cpu %s, gpu %s) · VERIFY FAILED: cpu %d/%d, gpu %d/%d pts",
                   hw->fan_cpu_on ? "on" : "off", hw->fan_gpu_on ? "on" : "off",
                   vok_cpu, FAN_POINTS, vok_gpu, FAN_POINTS);
        rc = -1;
        break;
    case FAN_W_ASUSCTL:
        if (hw->fan_cpu_on)
            hw->fan_cpu = cpu8;
        if (hw->fan_gpu_on)
            hw->fan_gpu = gpu8;
        if (hw->has_fan_mid && hw->fan_mid_on)
            hw->fan_mid = mid8;
        if (hw->fan_cpu_on || hw->fan_gpu_on ||
            (hw->has_fan_mid && hw->fan_mid_on))
            hw->fan_custom_preserved = false;
        hw->fan_staged = false;
        ut_log("fan curves applied via asusctl/asusd (no fan hwmon; unverified)");
        if (a_ok == 0 && sysfs_ok && a_why[0])
            ut_log("note: asusctl failed (%.64s) — wrote via sysfs", a_why);
        if (!hw->fan_cpu_on && hw->fan_gpu_on)
            ut_log("note: CPU custom off with GPU on — ASUS EC keeps both on auto until both are enabled");
        else if (hw->fan_cpu_on && !hw->fan_gpu_on)
            ut_log("note: GPU custom off with CPU on — ASUS EC applies custom mode to both fans together");
        rc = 0;
        break;
    case FAN_W_FAILED:
    default:
        if (vok_cpu >= 0) {
            if (enable_bad) {
                /* enable read-back already logged its failure */
            } else if (a_ok == 0) {
                if (a_why[0])
                    ut_log("fan curves: FAILED (asusctl: %.60s; sysfs unwritable)", a_why);
                else
                    ut_log("fan curves: FAILED (asusctl errored and sysfs unwritable)");
            } else {
                ut_log("fan curves: sysfs write FAILED (needs root; no passwordless sudo)");
            }
        } else if (a_ok == 0) {
            if (a_why[0])
                ut_log("fan curves: FAILED (no fan hwmon; asusctl: %.60s)", a_why);
            else
                ut_log("fan curves: FAILED (no fan hwmon AND asusctl errored)");
        } else {
            ut_log("fan curves: no write path (no fan hwmon, no asusctl) — curve kept staged");
        }
        rc = -1;
        break;
    }
    return rc;
}

int ctrl_fan_set_enabled_ex(hw_state_t *hw, bool cpu_on, bool gpu_on, bool mid_on)
{
    bool prev_cpu = hw->fan_cpu_on;
    bool prev_gpu = hw->fan_gpu_on;
    bool prev_mid = hw->fan_mid_on;
    hw->fan_cpu_on = cpu_on;
    hw->fan_gpu_on = gpu_on;
    if (hw->has_fan_mid)
        hw->fan_mid_on = mid_on;
    int rc = ctrl_fan_write(hw);
    if (rc != 0) {
        hw->fan_cpu_on = prev_cpu;
        hw->fan_gpu_on = prev_gpu;
        hw->fan_mid_on = prev_mid;
    }
    return rc;
}

int ctrl_fan_set_enabled(hw_state_t *hw, bool cpu_on, bool gpu_on)
{
    bool mid_on = (cpu_on == gpu_on) ? cpu_on : hw->fan_mid_on;
    return ctrl_fan_set_enabled_ex(hw, cpu_on, gpu_on, mid_on);
}

static int fan_read_factory_sysfs(hw_state_t *hw, const char *base, bool allow_sudo)
{
    char path[300];
    int (*wr)(const char *, const char *) = allow_sudo ? ut_priv_write : ut_write_file;
    snprintf(path, sizeof(path), "%s/pwm1_enable", base);
    if (wr(path, "3") != 0)
        return -1;
    snprintf(path, sizeof(path), "%s/pwm2_enable", base);
    if (wr(path, "3") != 0)
        return -1;
    if (hw->has_fan_mid) {
        snprintf(path, sizeof(path), "%s/pwm3_enable", base);
        if (wr(path, "3") != 0)
            return -1;
    }
    return 0;
}

static int fan_read_factory_asusctl(hw_state_t *hw, const char *base,
                                    fan_curve_t *fc_cpu, fan_curve_t *fc_gpu,
                                    fan_curve_t *fc_mid)
{
    const char *prof = hw_profile_name(hw->profile);

    /* Snapshot the user's current custom curves so we can restore their data
     * into asusd's fan_curves.ron (disabled) after reading the BIOS table. */
    fan_curve_t prev_cpu = hw->fan_cpu;
    fan_curve_t prev_gpu = hw->fan_gpu;
    fan_curve_t prev_mid = hw->fan_mid;
    if (prev_cpu.n <= 0 || prev_gpu.n <= 0)
        hw_fan_hwmon_read_live_ex(hw, prev_cpu.n <= 0 ? &prev_cpu : NULL,
                                  prev_gpu.n <= 0 ? &prev_gpu : NULL,
                                  (hw->has_fan_mid && prev_mid.n <= 0) ? &prev_mid : NULL);

    ut_progress("BIOS EC: reading via asusctl");
    const char *av_def[] = {
        "asusctl", "fan-curve", "--mod-profile", prof, "--default", NULL
    };
    if (ctrl_asusctl_exec_ok(av_def) != 0) {
        const char *av_def2[] = { "asusctl", "fan-curve", "--default", NULL };
        if (ctrl_asusctl_exec_ok(av_def2) != 0)
            return -1;
    }

    /* Read real BIOS/EC curves back from world-readable hwmon; retry briefly
     * in case asusd is still flushing pwmN_enable=3 -> sysfs. */
    for (int t = 0; t < 3; t++) {
        if (t > 0)
            usleep(50 * 1000);
        if (hw_fan_hwmon_read_live_ex(hw, fc_cpu, fc_gpu,
                                      hw->has_fan_mid ? fc_mid : NULL) != 0)
            return -1;
        bool same_as_prev =
            (prev_cpu.n > 0 && fan_curves_equal(fc_cpu, &prev_cpu)) &&
            (prev_gpu.n > 0 && fan_curves_equal(fc_gpu, &prev_gpu)) &&
            (!hw->has_fan_mid || prev_mid.n <= 0 ||
             fan_curves_equal(fc_mid, &prev_mid));
        if (!same_as_prev)
            break;
    }

    /* Restore preserved custom curve data back into fan_curves.ron so
     * --default never destroys the user's stored custom curve, then force
     * enabled=false because asusctl --data auto-enables curves in asusd 6.x. */
    ut_progress("BIOS EC: restoring custom data");
    bool restored_any = false;
    bool restore_ok = true;
    char data[256];
    fan_curve_t p8;
    if (prev_cpu.n > 0 && !fan_curves_equal(&prev_cpu, fc_cpu)) {
        fan_to_hw8(&prev_cpu, &p8);
        fan_curve_data_str(&p8, data, sizeof(data));
        const char *av[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "cpu", "--data", data, NULL
        };
        if (ctrl_asusctl_exec_ok(av) == 0)
            restored_any = true;
        else
            restore_ok = false;
    }
    if (restore_ok && prev_gpu.n > 0 && !fan_curves_equal(&prev_gpu, fc_gpu)) {
        fan_to_hw8(&prev_gpu, &p8);
        fan_curve_data_str(&p8, data, sizeof(data));
        const char *av[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "gpu", "--data", data, NULL
        };
        if (ctrl_asusctl_exec_ok(av) == 0)
            restored_any = true;
        else
            restore_ok = false;
    }
    if (restore_ok && hw->has_fan_mid && prev_mid.n > 0 &&
        !fan_curves_equal(&prev_mid, fc_mid)) {
        fan_to_hw8(&prev_mid, &p8);
        fan_curve_data_str(&p8, data, sizeof(data));
        const char *av[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--fan", "mid", "--data", data, NULL
        };
        if (ctrl_asusctl_exec_ok(av) == 0)
            restored_any = true;
    }

    if (restored_any) {
        const char *av_off[] = {
            "asusctl", "fan-curve", "--mod-profile", prof,
            "--enable-fan-curves", "false", NULL
        };
        if (ctrl_asusctl_exec_ok(av_off) != 0) {
            const char *av_c[] = {
                "asusctl", "fan-curve", "--mod-profile", prof,
                "--enable-fan-curve", "false", "--fan", "cpu", NULL
            };
            const char *av_g[] = {
                "asusctl", "fan-curve", "--mod-profile", prof,
                "--enable-fan-curve", "false", "--fan", "gpu", NULL
            };
            (void)ctrl_asusctl_exec_ok(av_c);
            (void)ctrl_asusctl_exec_ok(av_g);
            if (hw->has_fan_mid) {
                const char *av_m[] = {
                    "asusctl", "fan-curve", "--mod-profile", prof,
                    "--enable-fan-curve", "false", "--fan", "mid", NULL
                };
                (void)ctrl_asusctl_exec_ok(av_m);
            }
        }
    }

    /* Rule 4 read-back verify: EC must be left in factory auto (enable != 1). */
    for (int t = 0; t < 3; t++) {
        if (t > 0)
            usleep(50 * 1000);
        char p[300];
        snprintf(p, sizeof(p), "%s/pwm1_enable", base);
        bool c_on = fan_raw_is_on(ut_read_int(p));
        snprintf(p, sizeof(p), "%s/pwm2_enable", base);
        bool g_on = fan_raw_is_on(ut_read_int(p));
        bool m_on = false;
        if (hw->has_fan_mid) {
            snprintf(p, sizeof(p), "%s/pwm3_enable", base);
            m_on = fan_raw_is_on(ut_read_int(p));
        }
        if (!c_on && !g_on && !m_on)
            break;
    }
    return 0;
}

static int fan_read_factory_impl(hw_state_t *hw, fan_curve_t *cpu_out,
                                 fan_curve_t *gpu_out, fan_curve_t *mid_out,
                                 bool *used_asusctl_out)
{
    if (used_asusctl_out)
        *used_asusctl_out = false;
    char base[256];
    if (!hw || fan_curve_base(hw, base, sizeof(base)) != 0) {
        ut_log("fan factory read: no asus_custom_fan_curve hwmon");
        return -1;
    }
    int live_prof = ctrl_active_profile_read();
    if (live_prof >= 0 && live_prof < HW_PROF_COUNT)
        hw->profile = (hw_profile_t)live_prof;

    fan_curve_t fc_cpu = {0}, fc_gpu = {0}, fc_mid = {0};
    const char *via = NULL;

    /* 1. Direct rootless sysfs (udev rule / root / mock sysfs): fastest (~2 ms),
     *    never touches asusd or fan_curves.ron. */
    if (fan_read_factory_sysfs(hw, base, false) == 0) {
        if (hw_fan_hwmon_read_live_ex(hw, &fc_cpu, &fc_gpu,
                                      hw->has_fan_mid ? &fc_mid : NULL) != 0) {
            ut_log("fan factory read: hwmon read-back failed");
            return -1;
        }
        hw->fan_sysfs_dead = false;
        via = "pwmN_enable=3";
    } else if (hw->has_asusctl &&
               fan_read_factory_asusctl(hw, base, &fc_cpu, &fc_gpu, &fc_mid) == 0) {
        /* 2. Passwordless asusctl/asusd D-Bus fallback (preserves custom data). */
        if (used_asusctl_out)
            *used_asusctl_out = true;
        via = "asusctl --default";
    } else if (fan_read_factory_sysfs(hw, base, true) == 0) {
        /* 3. Passwordless sudo -n tee fallback (asusd-free sudoers installs). */
        if (hw_fan_hwmon_read_live_ex(hw, &fc_cpu, &fc_gpu,
                                      hw->has_fan_mid ? &fc_mid : NULL) != 0) {
            ut_log("fan factory read: hwmon read-back failed");
            return -1;
        }
        hw->fan_sysfs_dead = false;
        via = "sudo pwmN_enable=3";
    } else {
        ut_log("fan factory read: FAILED (needs udev/sysfs write access, asusctl, or sudo -n)");
        return -1;
    }

    int p = (int)hw->profile;
    if (p >= 0 && p < HW_PROF_COUNT) {
        hw->fan_cpu_factory[p] = fc_cpu;
        hw->fan_gpu_factory[p] = fc_gpu;
        if (hw->has_fan_mid)
            hw->fan_mid_factory[p] = fc_mid;
        hw->fan_factory_valid[p] = true;
        hw->fan_factory_has_mid[p] = hw->has_fan_mid;
    }
    if (cpu_out)
        *cpu_out = fc_cpu;
    if (gpu_out)
        *gpu_out = fc_gpu;
    if (mid_out && hw->has_fan_mid)
        *mid_out = fc_mid;
    /* EC is now in factory auto (enable=2). Keep hw->fan_cpu/gpu/mid intact so
     * re-enabling Custom ON restores the user's custom curves without loss. */
    hw->fan_cpu_on = false;
    hw->fan_gpu_on = false;
    if (hw->has_fan_mid)
        hw->fan_mid_on = false;
    if (hw->fan_cpu.n > 0 && hw->fan_gpu.n > 0 &&
        (!fan_curves_equal(&hw->fan_cpu, &fc_cpu) ||
         !fan_curves_equal(&hw->fan_gpu, &fc_gpu) ||
         (hw->has_fan_mid && hw->fan_mid.n > 0 &&
          !fan_curves_equal(&hw->fan_mid, &fc_mid)))) {
        hw->fan_custom_preserved = true;
    }
    ut_log("fan factory curves read from EC (%s, %s)",
           hw_profile_name(hw->profile), via);
    return 0;
}

int ctrl_fan_read_factory_ex(hw_state_t *hw, fan_curve_t *cpu_out,
                             fan_curve_t *gpu_out, fan_curve_t *mid_out)
{
    return fan_read_factory_impl(hw, cpu_out, gpu_out, mid_out, NULL);
}

int ctrl_fan_read_factory(hw_state_t *hw, fan_curve_t *cpu_out, fan_curve_t *gpu_out)
{
    return ctrl_fan_read_factory_ex(hw, cpu_out, gpu_out, NULL);
}

int ctrl_fan_disable_with_factory(hw_state_t *hw, bool *factory_ok)
{
    if (factory_ok)
        *factory_ok = false;
    if (!hw)
        return -1;

    int live_prof = ctrl_active_profile_read();
    if (live_prof >= 0 && live_prof < HW_PROF_COUNT)
        hw->profile = (hw_profile_t)live_prof;
    int p = (int)hw->profile;
    bool already_cached = (p >= 0 && p < HW_PROF_COUNT && hw->fan_factory_valid[p]);

    /* When asusctl is primary:
     *  - If this profile's BIOS curve is not cached yet, read it via
     *    fan_read_factory_impl() (direct sysfs if writable, else passwordless
     *    asusctl --default + restore custom data + disable). If direct sysfs
     *    handled the read, also tell asusd enabled=false so fan_curves.ron
     *    stays in sync.
     *  - If already cached and sysfs is not directly writable, just disable via
     *    asusctl (fast, zero --default churn; 'b' still forces a live refresh). */
    if (hw->has_asusctl && ctrl_use_asusctl_first()) {
        bool used_asusctl = false;
        if (!already_cached &&
            fan_read_factory_impl(hw, NULL, NULL, NULL, &used_asusctl) == 0) {
            if (!used_asusctl)
                (void)ctrl_fan_set_enabled_ex(hw, false, false, false);
            hw->fan_staged = false;
            if (factory_ok)
                *factory_ok = true;
            return 0;
        }
        int rc = ctrl_fan_set_enabled_ex(hw, false, false, false);
        if (rc == 0 && !hw->fan_sysfs_dead) {
            char base[256];
            if (fan_curve_base(hw, base, sizeof(base)) == 0 &&
                fan_read_factory_sysfs(hw, base, false) == 0) {
                fan_curve_t fc = {0}, fg = {0}, fm = {0};
                if (hw_fan_hwmon_read_live_ex(hw, &fc, &fg,
                                              hw->has_fan_mid ? &fm : NULL) == 0 &&
                    p >= 0 && p < HW_PROF_COUNT) {
                    hw->fan_cpu_factory[p] = fc;
                    hw->fan_gpu_factory[p] = fg;
                    if (hw->has_fan_mid)
                        hw->fan_mid_factory[p] = fm;
                    hw->fan_factory_valid[p] = true;
                    hw->fan_factory_has_mid[p] = hw->has_fan_mid;
                    if (factory_ok)
                        *factory_ok = true;
                }
            }
        }
        return rc;
    }

    /* Direct sysfs / no-asusctl path: pwmN_enable=3 disables custom mode AND
     * populates pwmN_auto_point* with the active BIOS curve in one operation. */
    if (!hw->fan_sysfs_dead &&
        ctrl_fan_read_factory_ex(hw, NULL, NULL, NULL) == 0) {
        hw->fan_staged = false;
        if (factory_ok)
            *factory_ok = true;
        return 0;
    }

    return ctrl_fan_set_enabled_ex(hw, false, false, false);
}

int ctrl_fan_preset(hw_state_t *hw, int preset)
{
    int live_prof = ctrl_active_profile_read();
    if (live_prof >= 0)
        hw->profile = (hw_profile_t)live_prof;

    fan_preset_t bp = (hw->profile == HW_QUIET)       ? FAN_PRESET_QUIET
                    : (hw->profile == HW_PERFORMANCE) ? FAN_PRESET_PERF
                                                      : FAN_PRESET_BALANCED;
    fan_curve_t ref_cpu, ref_gpu, ref_mid;
    fan_preset_builtin(bp, &ref_cpu, &ref_gpu);
    fan_preset_builtin_mid(bp, &ref_mid);

    switch (preset) {
    case 1: /* silent */
        fan_preset_builtin(FAN_PRESET_QUIET, &ref_cpu, &ref_gpu);
        fan_preset_builtin_mid(FAN_PRESET_QUIET, &ref_mid);
        fan_scale(&hw->fan_cpu, &ref_cpu, 85, 100);
        fan_scale(&hw->fan_gpu, &ref_gpu, 85, 100);
        if (hw->has_fan_mid) {
            fan_scale(&hw->fan_mid, &ref_mid, 85, 100);
            hw->fan_mid_on = true;
        }
        hw->fan_cpu_on = true;
        hw->fan_gpu_on = true;
        break;
    case 2: /* cool */
        fan_scale(&hw->fan_cpu, &ref_cpu, 125, 100);
        fan_scale(&hw->fan_gpu, &ref_gpu, 125, 100);
        hw->fan_cpu.pwm[FAN_POINTS - 1] = 255;
        hw->fan_gpu.pwm[FAN_POINTS - 1] = 255;
        if (hw->has_fan_mid) {
            fan_scale(&hw->fan_mid, &ref_mid, 125, 100);
            hw->fan_mid.pwm[FAN_POINTS - 1] = 255;
            hw->fan_mid_on = true;
        }
        hw->fan_cpu_on = true;
        hw->fan_gpu_on = true;
        break;
    case 3: /* full */
        hw->fan_cpu = ref_cpu;
        hw->fan_gpu = ref_gpu;
        for (int i = 4; i < FAN_POINTS; i++) {
            hw->fan_cpu.pwm[i] = 255;
            hw->fan_gpu.pwm[i] = 255;
        }
        if (hw->has_fan_mid) {
            hw->fan_mid = ref_mid;
            for (int i = 4; i < FAN_POINTS; i++)
                hw->fan_mid.pwm[i] = 255;
            hw->fan_mid_on = true;
        }
        hw->fan_cpu_on = true;
        hw->fan_gpu_on = true;
        break;
    default: /* stock: genuine factory automatic EC control (Custom OFF) */
        hw->fan_cpu = ref_cpu;
        hw->fan_gpu = ref_gpu;
        hw->fan_cpu_on = false;
        hw->fan_gpu_on = false;
        if (hw->has_fan_mid) {
            hw->fan_mid = ref_mid;
            hw->fan_mid_on = false;
        }
        break;
    }
    return ctrl_fan_write(hw);
}
