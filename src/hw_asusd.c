#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hw_internal.h"
#include "daeboard.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- TUF AURA keyboard (kbd_rgb_mode sysfs + asusd) ------------------- */

#define AURA_BUS   "xyz.ljones.Asusd"
#define AURA_OBJ   "/xyz/ljones/aura/tuf"
#define AURA_IFACE "xyz.ljones.Aura"
#define AURA_RON   "/etc/asusd/aura_tuf.ron"

/* Exact ASUS AuraModeNum lookup table (index 9 is unused in the protocol). */
static const struct {
    int id;
    const char *cli; /* ctron / asusctl CLI token */
    const char *ron; /* asusd RON PascalCase token */
    const char *alt; /* optional RON alias */
} AURA_MODE_MAP[] = {
    {  0, "static",        "Static",       NULL },
    {  1, "breathe",       "Breathe",      NULL },
    {  2, "rainbow-cycle", "RainbowCycle", NULL },
    {  3, "rainbow-wave",  "RainbowWave",  NULL },
    {  4, "stars",         "Stars",        "Star" },
    {  5, "rain",          "Rain",         NULL },
    {  6, "highlight",     "Highlight",    NULL },
    {  7, "laser",         "Laser",        NULL },
    {  8, "ripple",        "Ripple",       NULL },
    { 10, "pulse",         "Pulse",        NULL },
    { 11, "comet",         "Comet",        NULL },
    { 12, "flash",         "Flash",        NULL },
};

const char *hw_aura_mode_name(int mode)
{
    for (size_t i = 0; i < sizeof(AURA_MODE_MAP) / sizeof(AURA_MODE_MAP[0]); i++) {
        if (AURA_MODE_MAP[i].id == mode)
            return AURA_MODE_MAP[i].cli;
    }
    return NULL;
}

int hw_aura_mode_num(const char *name)
{
    if (!name || !name[0])
        return -1;
    for (size_t i = 0; i < sizeof(AURA_MODE_MAP) / sizeof(AURA_MODE_MAP[0]); i++) {
        if (ut_ascii_ieq(name, AURA_MODE_MAP[i].cli) ||
            ut_ascii_ieq(name, AURA_MODE_MAP[i].ron) ||
            (AURA_MODE_MAP[i].alt && ut_ascii_ieq(name, AURA_MODE_MAP[i].alt)))
            return AURA_MODE_MAP[i].id;
    }
    return -1;
}

bool hw_aura_tuf_direct_mode(int mode)
{
    return mode == 0 || mode == 1 || mode == 2 || mode == 10;
}

/* ASCII-only helper: mode names in asusd's file are always ASCII, while
 * isalnum() follows the TUI's locale */
static bool asc_word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

int hw_aura_dbus_parse(const char *out, int *mode, int *zone, int *rgb)
{
    if (mode) *mode = -1;
    if (zone) *zone = -1;
    if (rgb)  *rgb = -1;
    if (!out)
        return -1;
    int m, z, r, g, b;
    /* signature word, then: mode zone r g b r g b "speed" "direction" */
    if (sscanf(out, "%*s %d %d %d %d %d", &m, &z, &r, &g, &b) != 5)
        return -1;
    if (m < 0 || m > 255 || z < 0 || z > 255 ||
        r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255)
        return -1;
    if (mode) *mode = m;
    if (zone) *zone = z;
    if (rgb)  *rgb = (r << 16) | (g << 8) | b;
    return 0;
}

int hw_aura_modes_parse(const char *out, int *ids, int max)
{
    if (!out || !ids || max <= 0)
        return -1;
    const char *p = out;
    while (*p == ' ' || *p == '\t') p++;
    while (*p && *p != ' ' && *p != '\t') p++;          /* signature */
    while (*p == ' ' || *p == '\t') p++;
    if (!*p)
        return -1;
    long n = strtol(p, (char **)&p, 10);                /* element count */
    if (n < 0 || n > max)
        return -1;
    int got = 0;
    for (long i = 0; i < n; i++) {
        while (*p == ' ' || *p == '\t') p++;
        char *end;
        long v = strtol(p, &end, 10);
        if (end == p || v < 0 || v > 255)
            return -1;
        ids[got++] = (int)v;
        p = end;
    }
    return got;
}

/* r/g/b inside "( r: 0, g: 255, b: 255, )" */
static int ron_component(const char *p, const char *end, char label)
{
    for (; p + 1 < end; p++) {
        if (p[0] != label || p[1] != ':')
            continue;
        p += 2;
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
        if (p >= end || *p < '0' || *p > '9')
            return -1;
        int v = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            if (v > 9999)
                return -1;
            p++;
        }
        return v <= 255 ? v : -1;
    }
    return -1;
}

int hw_aura_ron_parse(const char *text, int *mode, int *rgb)
{
    if (mode) *mode = -1;
    if (rgb)  *rgb = -1;
    if (!text)
        return -1;

    const char *p = strstr(text, "current_mode");
    if (!p)
        return -1;
    p = strchr(p, ':');
    if (!p)
        return -1;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '"' || *p == '\'')
        p++;
    size_t n = 0;
    while (p[n] && asc_word(p[n]) && n < 31)
        n++;
    if (n == 0)
        return -1;
    char name[32];
    memcpy(name, p, n);
    name[n] = '\0';

    int kind = hw_aura_mode_num(name);
    if (kind < 0)
        return -1;
    if (mode)
        *mode = kind;

    /* the colour lives in that mode's builtin block: "<Name>: ( ... )" */
    const char *from = strstr(text, "builtins");
    if (!from)
        return 0;
    char key[40];
    snprintf(key, sizeof(key), "%s: (", name);
    const char *b = strstr(from, key);
    if (!b) {
        snprintf(key, sizeof(key), "\"%s\": (", name);
        b = strstr(from, key);
    }
    if (!b)
        return 0;
    b = strchr(b, '(');
    int depth = 0;
    const char *e = b;
    for (; *e; e++) {
        if (*e == '(') {
            depth++;
        } else if (*e == ')' && --depth == 0) {
            break;
        }
    }
    if (!*e)
        return 0;
    const char *c1 = b;
    while (c1 + 7 < e && strncmp(c1, "colour1", 7) != 0)
        c1++;
    if (c1 + 7 >= e)
        return 0;
    int r = ron_component(c1, e, 'r');
    int g = ron_component(c1, e, 'g');
    int bl = ron_component(c1, e, 'b');
    if (r >= 0 && g >= 0 && bl >= 0 && rgb)
        *rgb = (r << 16) | (g << 8) | bl;
    return 0;
}

static int ron_bool_field(const char *start, const char *end, const char *key)
{
    size_t klen = strlen(key);
    for (const char *p = start; p + klen < end; p++) {
        if (strncmp(p, key, klen) != 0)
            continue;
        if (p > start && asc_word(p[-1]))
            continue;
        const char *v = p + klen;
        while (v < end && (*v == ' ' || *v == '\t'))
            v++;
        if (v >= end || *v != ':')
            continue;
        v++;
        while (v < end && (*v == ' ' || *v == '\t'))
            v++;
        if (v + 4 <= end && strncmp(v, "true", 4) == 0)
            return 1;
        if (v + 5 <= end && strncmp(v, "false", 5) == 0)
            return 0;
    }
    return -1;
}

int hw_aura_power_ron_parse(const char *text, int *boot, int *awake, int *sleep)
{
    if (boot)  *boot = -1;
    if (awake) *awake = -1;
    if (sleep) *sleep = -1;
    if (!text)
        return -1;
    const char *en = strstr(text, "enabled:");
    if (!en)
        return -1;
    const char *st = strstr(en, "states:");
    if (!st)
        return -1;
    const char *kb = strstr(st, "zone: Keyboard");
    if (!kb)
        kb = strstr(st, "zone: \"Keyboard\"");
    if (!kb)
        return -1;
    /* Find enclosing '(' .. ')' of this state tuple */
    const char *end = strchr(kb, ')');
    if (!end)
        return -1;
    int b = ron_bool_field(kb, end, "boot");
    int a = ron_bool_field(kb, end, "awake");
    int s = ron_bool_field(kb, end, "sleep");
    if (b < 0 || a < 0 || s < 0)
        return -1;
    if (boot)  *boot = b;
    if (awake) *awake = a;
    if (sleep) *sleep = s;
    return 0;
}

const char *hw_aura_mode_label(int mode, char *out, size_t n)
{
    const char *nm = hw_aura_mode_name(mode);
    if (nm)
        snprintf(out, n, "%s", nm);
    else if (mode == HW_AURA_MODE_NONSTATIC)
        snprintf(out, n, "non-static");
    else if (mode >= 0)
        snprintf(out, n, "mode %d", mode);
    else
        snprintf(out, n, "--");
    return out;
}

bool hw_aura_static_only(const hw_state_t *hw)
{
    return hw && hw->has_aura && !hw->has_kbd_rgb_mode &&
           hw->aura_mode_n == 1 &&
           hw->aura_modes[0] == HW_AURA_MODE_STATIC;
}

const char *hw_aura_effects_label(const hw_state_t *hw, char *out, size_t n)
{
    if (!hw || (!hw->has_kbd_rgb_mode && hw->aura_mode_n <= 0)) {
        snprintf(out, n, "--");
    } else if (hw_aura_static_only(hw)) {
        snprintf(out, n, "static only");
    } else {
        int seen[16];
        int nseen = 0;
        if (hw->has_kbd_rgb_mode) {
            static const int TUF_DIRECT[] = { 0, 1, 2, 10 };
            for (size_t i = 0; i < sizeof(TUF_DIRECT) / sizeof(TUF_DIRECT[0]); i++)
                seen[nseen++] = TUF_DIRECT[i];
        }
        for (int i = 0; i < hw->aura_mode_n; i++) {
            int id = hw->aura_modes[i];
            bool dup = false;
            for (int j = 0; j < nseen; j++)
                if (seen[j] == id) { dup = true; break; }
            if (!dup && nseen < 16)
                seen[nseen++] = id;
        }
        int others = nseen;
        for (int i = 0; i < nseen; i++)
            if (seen[i] == HW_AURA_MODE_STATIC)
                others--;
        snprintf(out, n, "static + %d", others);
    }
    return out;
}

int hw_aura_read_live(int *mode, int *rgb)
{
    if (mode) *mode = -1;
    if (rgb)  *rgb = -1;
    if (ut_sys_root())
        return -1;
    char out[192] = {0};
    const char *av[] = {
        "busctl", "get-property", AURA_BUS, AURA_OBJ, AURA_IFACE,
        "LedModeData", NULL
    };
    if (ut_exec_argv_raw(av, out, sizeof(out)) != 0)
        return -1;
    return hw_aura_dbus_parse(out, mode, NULL, rgb);
}

void hw_aura_probe_modes(hw_state_t *hw)
{
    /* TUF aura: direct kernel kbd_rgb_mode sysfs makes the keyboard usable
     * with zero asusd/asusctl; asusd SupportedBasicModes is also read once
     * when available so ROG/extra modes are known too. */
    hw->aura_mode = -1;
    hw->aura_rgb = -1;
    hw->aura_direct_active = false;
    if (hw->has_kbd_rgb_mode)
        hw->has_aura = true;
    if (hw->has_asusctl) {
        char out[256] = {0};
        const char *av[] = {
            "busctl", "get-property", AURA_BUS, AURA_OBJ, AURA_IFACE,
            "SupportedBasicModes", NULL
        };
        if (ut_exec_argv_raw(av, out, sizeof(out)) == 0) {
            int n = hw_aura_modes_parse(out, hw->aura_modes, AURA_MODES_MAX);
            hw->aura_mode_n = n > 0 ? n : 0;
        }
    }
}

void hw_aura_read(hw_state_t *hw)
{
    int mode = -1, rgb = -1;
    if (db_up()) {
        /* the daemon is the keyboard's only writer while it is up: what
         * asusd remembers is not what the LEDs show */
        hw->aura_mode = -1;
        hw->aura_rgb = -1;
        hw->aura_direct_active = false;
        return;
    }
    if (hw->has_kbd_rgb_mode)
        hw->has_aura = true;
    if (!hw->aura_pwr_direct_active) {
        char *buf = hw->cache.proc_buf;
        if (ut_read_file_all(AURA_RON, buf, 8192) == 0) {
            int pb = -1, pa = -1, ps = -1;
            if (hw_aura_power_ron_parse(buf, &pb, &pa, &ps) == 0) {
                hw->aura_pwr_boot = pb;
                hw->aura_pwr_awake = pa;
                hw->aura_pwr_sleep = ps;
            }
        }
    }
    if (hw->aura_direct_active) {
        /* Last write went straight to write-only kbd_rgb_mode sysfs, so asusd
         * D-Bus / aura_tuf.ron would reflect stale pre-write state. Keep the
         * session-written mode/rgb until an asusctl write takes over again. */
        return;
    }
    if (hw_aura_read_live(&mode, &rgb) == 0) {
        hw->has_aura = true;
    } else {
        char *buf = hw->cache.proc_buf;
        if (ut_read_file_all(AURA_RON, buf, 8192) == 0) {
            hw->has_aura = true;
            hw_aura_ron_parse(buf, &mode, &rgb);
        }
    }
    hw->aura_mode = mode;
    hw->aura_rgb = rgb;
}

/* ---- asusd power-source profile takeover ---------------------------------
 * On every AC/battery event the daemon re-applies its chosen profile
 * (observed fighting the KDE shortcut on USB-C PD renegotiations).
 * Live daemon state is the authoritative source: asusd.ron flushes
 * asynchronously, so a file read races an immediate re-read after a
 * write (that stale file value is what kept the TUI row showing the
 * old setting right after an apply). Names only — asusd's numeric
 * enum differs from ours, never map by value. */

int hw_asusd_auto_flag(const char *prop)
{
    if (ut_sys_root())
        return -2;
    char out[64] = {0};
    const char *av[] = {
        "busctl", "get-property", "xyz.ljones.Asusd", "/xyz/ljones",
        "xyz.ljones.Platform", prop, NULL
    };
    if (ut_exec_argv_raw(av, out, sizeof(out)) != 0)
        return -2;
    if (strstr(out, "true"))
        return 1;
    if (strstr(out, "false"))
        return 0;
    return -2;
}

static int asusd_profile_from_get_out(const char *out, int ac)
{
    const char *key = ac ? "AC profile" : "Battery profile";
    const char *p = strstr(out, key);
    if (!p)
        return -2;
    p += strlen(key);
    while (*p == ' ')
        p++;
    const char *end = p;
    while (*end && *end != '\n' && *end != '\r')
        end++;
    char name[24];
    size_t n = (size_t)(end - p);
    if (n >= sizeof(name))
        n = sizeof(name) - 1;
    memcpy(name, p, n);
    name[n] = '\0';
    return hw_profile_from_name(name);
}

int hw_asusd_auto_profile(int ac)
{
    if (ut_sys_root())
        return -2;
    char out[512] = {0};
    const char *av[] = { "asusctl", "profile", "get", NULL };
    /* raw: the default exec capture truncates at the first newline,
     * and the AC/Battery lines are on later lines */
    if (ut_exec_argv_raw(av, out, sizeof(out)) != 0)
        return -2;
    return asusd_profile_from_get_out(out, ac);
}

/* Pure: parse the asusd.ron body for the power-source profile takeover.
 * *ac and *bat: -1 auto-switching off, 0..2 the hw_profile_t, -2 unknown.
 * Order matters: the change_ keys contain the profile keys as
 * substrings, so they must match first. */
void hw_asusd_ron_parse(const char *text, int *ac, int *bat)
{
    *ac = -1;
    *bat = -1;
    if (!text)
        return;
    char buf[4096];
    snprintf(buf, sizeof(buf), "%s", text);

    bool ac_change = false, bat_change = false;
    int ac_prof = -2, bat_prof = -2;
    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl)
            *nl = '\0';
        /* order matters: the change_ keys contain the profile keys */
        if (strstr(line, "change_platform_profile_on_ac:"))
            ac_change = strstr(line, "true") != NULL;
        else if (strstr(line, "change_platform_profile_on_battery:"))
            bat_change = strstr(line, "true") != NULL;
        else if (strstr(line, "platform_profile_on_ac:")) {
            char *v = strstr(line, "platform_profile_on_ac:");
            v += strlen("platform_profile_on_ac:");
            while (*v == ' ' || *v == '\t')
                v++;
            char *comma = strchr(v, ',');
            if (comma)
                *comma = '\0';
            ac_prof = hw_profile_from_name(v);
        }
        else if (strstr(line, "platform_profile_on_battery:")) {
            char *v = strstr(line, "platform_profile_on_battery:");
            v += strlen("platform_profile_on_battery:");
            while (*v == ' ' || *v == '\t')
                v++;
            char *comma = strchr(v, ',');
            if (comma)
                *comma = '\0';
            bat_prof = hw_profile_from_name(v);
        }
        line = nl ? nl + 1 : NULL;
    }
    *ac = ac_change ? (ac_prof >= 0 ? ac_prof : -2) : -1;
    *bat = bat_change ? (bat_prof >= 0 ? bat_prof : -2) : -1;
}

void hw_asusd_ron_conflicts(const char *text, bool *linked_epp, bool *ppt_group)
{
    if (linked_epp) *linked_epp = false;
    if (ppt_group)  *ppt_group = false;
    if (!text)
        return;

    bool in_tunings = false;
    int brace_depth = 0;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[256];
        if (len >= sizeof(line))
            len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';

        if (strstr(line, "platform_profile_linked_epp:") &&
            strstr(line, "true")) {
            if (linked_epp)
                *linked_epp = true;
        }
        if (strstr(line, "enable_ppt_group:") && strstr(line, "true")) {
            if (ppt_group)
                *ppt_group = true;
        }
        if (strstr(line, "ac_profile_tunings:") ||
            strstr(line, "dc_profile_tunings:")) {
            in_tunings = true;
            brace_depth = 0;
        }
        if (in_tunings) {
            for (size_t i = 0; i < len; i++) {
                if (line[i] == '{')
                    brace_depth++;
                else if (line[i] == '}') {
                    if (--brace_depth <= 0) {
                        in_tunings = false;
                        brace_depth = 0;
                        break;
                    }
                }
            }
            if (strstr(line, "enabled:") && strstr(line, "true")) {
                if (ppt_group)
                    *ppt_group = true;
            }
        }
        p = nl ? nl + 1 : p + strlen(p);
    }
}

void hw_asusd_auto_read(hw_state_t *hw)
{
    hw->asusd_ac = -2;
    hw->asusd_bat = -2;
    hw->asusd_linked_epp = false;
    hw->asusd_ppt_group = false;

    /* Read asusd.ron once for EPP/PPT hook conflict diagnostics (and as
     * fallback for auto-profile when D-Bus is absent or mocked). */
    char *ron = hw->cache.proc_buf;
    bool have_ron = (ut_read_file_all("/etc/asusd/asusd.ron", ron, 8192) == 0);
    if (have_ron)
        hw_asusd_ron_conflicts(ron, &hw->asusd_linked_epp, &hw->asusd_ppt_group);

    int fac = hw_asusd_auto_flag("ChangePlatformProfileOnAc");
    int fbat = hw_asusd_auto_flag("ChangePlatformProfileOnBattery");
    int pac = -2, pbat = -2;
    if (fac == 1 || fbat == 1) {
        char out[512] = {0};
        const char *av[] = { "asusctl", "profile", "get", NULL };
        if (ut_exec_argv_raw(av, out, sizeof(out)) == 0) {
            if (fac == 1)
                pac = asusd_profile_from_get_out(out, 1);
            if (fbat == 1)
                pbat = asusd_profile_from_get_out(out, 0);
        }
    }
    if ((fac == 0 || pac >= 0) && (fbat == 0 || pbat >= 0)) {
        hw->asusd_ac = fac == 0 ? -1 : pac;
        hw->asusd_bat = fbat == 0 ? -1 : pbat;
        return;                     /* daemon answered: authoritative */
    }
    if (fac != -2 || fbat != -2)
        return;                     /* partial answer: stay unknown */

    if (have_ron)
        hw_asusd_ron_parse(ron, &hw->asusd_ac, &hw->asusd_bat);
}

int hw_asusd_enforced(const hw_state_t *hw)
{
    int v = hw->ac_online ? hw->asusd_ac : hw->asusd_bat;
    return v >= 0 ? v : -1;
}
