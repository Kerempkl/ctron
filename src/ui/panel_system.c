#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_workspace_internal.h"
#include "daeboard.h"
#include "../control.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 *  VIEW 3: DISPLAY, BATTERY & LIGHTING (VIEW_SYSTEM)
 * ========================================================================= */

enum {
    SYS_HZ = 0,
    SYS_PANEL_OD,
    SYS_BAT,
    SYS_BAT_ONESHOT,
    SYS_KBD,
    SYS_EFFECT,
    SYS_COLOR,
    SYS_HEX,
    SYS_AURA_PWR,
    SYS_DB_STATUS,
    SYS_DB_RELOAD,
    SYS_DB_EDITOR,
    SYS_DB_INSTALL,
    SYS_ROWS
};

static const struct { int first; const char *name; } SYS_GROUPS[] = {
    { SYS_HZ,        "DISPLAY" },
    { SYS_BAT,       "BATTERY" },
    { SYS_KBD,       "LIGHTING" },
    { SYS_DB_STATUS, "DAEBOARD (LED DAEMON)" },
};
#define SYS_GROUPS_N ((int)(sizeof(SYS_GROUPS) / sizeof(SYS_GROUPS[0])))

static const char *const SYS_DESCS[SYS_ROWS] = {
    "panel refresh rate via compositor backend (read-back verified)",
    "faster LCD pixel response (panel_od); costs a little battery",
    "battery charge ceiling (20–100 %) — h/l ±5 %, e exact, w applies",
    "charge to 100 % once until next plug cycle (Enter triggers immediately)",
    "keyboard backlight level (asus::kbd_backlight)",
    "single-zone AURA keyboard effect (applied on w / Enter)",
    "single-zone AURA keyboard preset color (applied on w / Enter)",
    "custom 6-digit hex color — press e/x to type, Enter applies",
    "TUF keyboard LED power states (boot / awake / sleep) — h/l cycles, w applies",
    "optional daeboard LED daemon — Enter starts or stops it",
    "recompile ~/.config/ctron/daeboard.binds without restarting daemon",
    "open interactive daeboard key-binds editor (shortcut: b)",
    "install daeboard daemon helper",
};

static const char *sys_group_name(int row)
{
    for (int g = 0; g < SYS_GROUPS_N; g++)
        if (SYS_GROUPS[g].first == row)
            return SYS_GROUPS[g].name;
    return NULL;
}

static int sys_slot(int row)
{
    int s = row;
    for (int g = 0; g < SYS_GROUPS_N; g++)
        if (SYS_GROUPS[g].first <= row)
            s++;
    return s;
}

static void sys_view_clamp(int budget)
{
    int total = SYS_ROWS + SYS_GROUPS_N;
    if (budget >= total) {
        g_ui.sys_top = 0;
        return;
    }
    int top = (g_ui.sys_top >= 0 && g_ui.sys_top < SYS_ROWS) ? g_ui.sys_top : 0;
    int sel = sys_slot(g_ui.sys_sel);
    for (int guard = 0; guard < SYS_ROWS + 2; guard++) {
        int tl = sys_slot(top) - (sys_group_name(top) ? 1 : 0);
        if (sel < tl) top = g_ui.sys_sel;
        else if (sel > tl + budget - 1) top++;
        else break;
    }
    for (int t = SYS_ROWS - 1; t >= 0; t--) {
        int tl = sys_slot(t) - (sys_group_name(t) ? 1 : 0);
        if (tl + budget - 1 >= total - 1 || t == 0) {
            if (top > t) top = t;
            break;
        }
    }
    g_ui.sys_top = top;
}

enum {
    SYS_W_HZ       = 1 << 0,
    SYS_W_PANEL_OD = 1 << 1,
    SYS_W_BAT      = 1 << 2,
    SYS_W_KBD      = 1 << 3,
    SYS_W_AURA     = 1 << 4,
    SYS_W_AURA_PWR = 1 << 5,
};

static const struct {
    int boot, awake, sleep;
    const char *label;
    const char *tok;
} AURA_PWR_PRESETS[] = {
    { 1, 1, 1, "boot + awake + sleep",    "1,1,1" },
    { 1, 1, 0, "boot + awake (no sleep)", "1,1,0" },
    { 0, 1, 0, "awake only",              "0,1,0" },
    { 0, 1, 1, "awake + sleep",           "0,1,1" },
    { 0, 0, 0, "all off",                 "0,0,0" },
};
#define AURA_PWR_PRESET_N ((int)(sizeof(AURA_PWR_PRESETS) / sizeof(AURA_PWR_PRESETS[0])))

static int aura_pwr_preset_idx(int b, int a, int s)
{
    for (int i = 0; i < AURA_PWR_PRESET_N; i++) {
        if (AURA_PWR_PRESETS[i].boot == b &&
            AURA_PWR_PRESETS[i].awake == a &&
            AURA_PWR_PRESETS[i].sleep == s)
            return i;
    }
    return -1;
}

static unsigned sys_write_mask(const hw_state_t *hw)
{
    unsigned m = 0;
    if (hw->hz_count > 0 && (g_ui.sys_touched & SYS_T_HZ)) {
        int idx = ut_clamp_i(g_ui.sys_hz_idx, 0, hw->hz_count - 1);
        if (hw->hz_modes[idx] != hw->hz_cur)
            m |= SYS_W_HZ;
    }
    if (g_ui.sys_panel_od != hw->panel_od)
        m |= SYS_W_PANEL_OD;
    if ((g_ui.sys_touched & SYS_T_BAT) ||
        (hw->bat_limit > 0 && g_ui.sys_bat != hw->bat_limit))
        m |= SYS_W_BAT;
    if (g_ui.sys_kbd_idx != (int)hw->kbd)
        m |= SYS_W_KBD;
    if (g_ui.sys_touched & SYS_T_AURA)
        m |= SYS_W_AURA;
    if (g_ui.sys_touched & SYS_T_AURA_PWR) {
        int idx = ut_clamp_i(g_ui.sys_aura_pwr_idx, 0, AURA_PWR_PRESET_N - 1);
        if (hw->aura_pwr_boot != AURA_PWR_PRESETS[idx].boot ||
            hw->aura_pwr_awake != AURA_PWR_PRESETS[idx].awake ||
            hw->aura_pwr_sleep != AURA_PWR_PRESETS[idx].sleep)
            m |= SYS_W_AURA_PWR;
    }
    return m;
}

void sys_recompute_dirty(void)
{
    g_ui.sys_dirty = sys_write_mask(g_ui.hw) != 0;
}

int sys_staged_count(void)
{
    return ws_popcount_u(sys_write_mask(g_ui.hw));
}

const char *sys_selected_desc(void)
{
    return SYS_DESCS[ut_clamp_i(g_ui.sys_sel, 0, SYS_ROWS - 1)];
}

void sys_sync_from_hw(void)
{
    const hw_state_t *hw = g_ui.hw;
    g_ui.sys_hz_idx = 0;
    for (int i = 1; i < hw->hz_count; i++) {
        if (hw->hz_cur > 0 &&
            abs(hw->hz_modes[i] - hw->hz_cur) <
                abs(hw->hz_modes[g_ui.sys_hz_idx] - hw->hz_cur))
            g_ui.sys_hz_idx = i;
    }
    g_ui.sys_panel_od = hw->panel_od;
    g_ui.sys_bat = hw->bat_limit > 0 ? hw->bat_limit : 80;
    g_ui.sys_kbd_idx = (int)hw->kbd;
    /* the colour rows start from what the keyboard actually shows */
    g_ui.lt_eff = 0;
    g_ui.lt_col = 0;
    if (hw->has_aura) {
        const char *nm = hw_aura_mode_name(hw->aura_mode);
        if (nm) {
            int ei = ctrl_aura_effect_idx(nm);
            if (ei >= 0)
                g_ui.lt_eff = ei;
        }
        if (hw->aura_rgb >= 0) {
            char hex[12];
            snprintf(hex, sizeof(hex), "%06x", (unsigned)hw->aura_rgb);
            tin_set(&g_ui.lt_hex, hex);
            for (int i = 0; i < AURA_COLOR_COUNT; i++)
                if (!strcmp(AURA_COLOR_HEX[i], hex))
                    g_ui.lt_col = i;
        }
    }
    {
        int pi = aura_pwr_preset_idx(hw->aura_pwr_boot, hw->aura_pwr_awake,
                                     hw->aura_pwr_sleep);
        g_ui.sys_aura_pwr_idx = pi >= 0 ? pi : 0;
    }
    g_ui.sys_touched = 0;
    sys_recompute_dirty();
}

static void sys_diff_summary(char *out, size_t n)
{
    const hw_state_t *hw = g_ui.hw;
    unsigned wm = sys_write_mask(hw);
    char e[48];
    int off = 0;
    out[0] = '\0';

    if (wm & SYS_W_HZ && hw->hz_count > 0) {
        int hz = hw->hz_modes[ut_clamp_i(g_ui.sys_hz_idx, 0, hw->hz_count - 1)];
        snprintf(e, sizeof(e), "refresh %d Hz", hz);
        ws_sum_app(out, n, &off, e);
    }
    if (wm & SYS_W_PANEL_OD)
        ws_sum_app(out, n, &off, g_ui.sys_panel_od ? "panel OD on" : "panel OD off");
    if (wm & SYS_W_BAT) {
        snprintf(e, sizeof(e), "battery %d%%", g_ui.sys_bat);
        ws_sum_app(out, n, &off, e);
    }
    if (wm & SYS_W_KBD) {
        static const char *const KBDS[] = { "off", "low", "med", "high" };
        snprintf(e, sizeof(e), "kbd %s", KBDS[ut_clamp_i(g_ui.sys_kbd_idx, 0, 3)]);
        ws_sum_app(out, n, &off, e);
    }
    if (wm & SYS_W_AURA) {
        snprintf(e, sizeof(e), "aura %s %s",
                 AURA_EFFECTS[ut_clamp_i(g_ui.lt_eff, 0, AURA_EFFECT_COUNT - 1)],
                 AURA_COLOR_NAMES[ut_clamp_i(g_ui.lt_col, 0, AURA_COLOR_COUNT - 1)]);
        ws_sum_app(out, n, &off, e);
    }
    if (wm & SYS_W_AURA_PWR) {
        int idx = ut_clamp_i(g_ui.sys_aura_pwr_idx, 0, AURA_PWR_PRESET_N - 1);
        snprintf(e, sizeof(e), "kbd power %s", AURA_PWR_PRESETS[idx].tok);
        ws_sum_app(out, n, &off, e);
    }
}

void sys_apply_writes(hw_state_t *hw, int *fails_out, char *sum, size_t sumn)
{
    int fails = 0;
    sys_diff_summary(sum, sumn);
    ut_progress("system: applying");

    if (sys_write_mask(hw) & SYS_W_HZ && hw->hz_count > 0) {
        int hz = hw->hz_modes[ut_clamp_i(g_ui.sys_hz_idx, 0, hw->hz_count - 1)];
        if (ctrl_set_hz(hw, hz) != 0)
            fails++;
    }
    if (sys_write_mask(hw) & SYS_W_PANEL_OD) {
        if (ctrl_set_panel_od(hw, g_ui.sys_panel_od) != 0)
            fails++;
    }
    if (sys_write_mask(hw) & SYS_W_BAT) {
        if (ctrl_set_battery_limit(hw, g_ui.sys_bat) != 0)
            fails++;
    }
    if (sys_write_mask(hw) & SYS_W_KBD) {
        if (ctrl_set_kbd(hw, (hw_kbd_t)ut_clamp_i(g_ui.sys_kbd_idx, 0, 3)) != 0)
            fails++;
    }
    if (sys_write_mask(hw) & SYS_W_AURA) {
        if (ctrl_set_aura(hw, g_ui.lt_eff, g_ui.lt_col) != 0)
            fails++;
    }
    if (sys_write_mask(hw) & SYS_W_AURA_PWR) {
        int idx = ut_clamp_i(g_ui.sys_aura_pwr_idx, 0, AURA_PWR_PRESET_N - 1);
        if (ctrl_set_aura_power(hw, AURA_PWR_PRESETS[idx].boot != 0,
                                AURA_PWR_PRESETS[idx].awake != 0,
                                AURA_PWR_PRESETS[idx].sleep != 0) != 0)
            fails++;
    }
    hw_refresh_live(hw);
    *fails_out = fails;
}

static void sys_nudge_row(int row, int dir)
{
    hw_state_t *hw = g_ui.hw;
    g_ui.pw_msg_ms = 0;
    switch (row) {
    case SYS_HZ:
        if (hw->hz_count > 0) {
            g_ui.sys_hz_idx = (g_ui.sys_hz_idx +
                               (dir > 0 ? 1 : hw->hz_count - 1)) % hw->hz_count;
            g_ui.sys_touched |= SYS_T_HZ;
        }
        break;
    case SYS_PANEL_OD:
        g_ui.sys_panel_od = !g_ui.sys_panel_od;
        g_ui.sys_touched |= SYS_T_PANEL_OD;
        break;
    case SYS_BAT:
        g_ui.sys_bat = ut_clamp_i(g_ui.sys_bat + 5 * dir, 20, 100);
        g_ui.sys_touched |= SYS_T_BAT;
        break;
    case SYS_KBD:
        g_ui.sys_kbd_idx = (g_ui.sys_kbd_idx + (dir > 0 ? 1 : 3)) % 4;
        g_ui.sys_touched |= SYS_T_KBD;
        break;
    case SYS_EFFECT: {
        if (hw_aura_static_only(hw)) {
            ut_log("aura: this keyboard only has the static effect");
            return;
        }
        int step = dir > 0 ? 1 : AURA_EFFECT_COUNT - 1;
        int next = g_ui.lt_eff;
        for (int tries = 0; tries < AURA_EFFECT_COUNT; tries++) {
            next = (next + step) % AURA_EFFECT_COUNT;
            if (ctrl_aura_supported(hw, next))
                break;
        }
        g_ui.lt_eff = next;
        g_ui.sys_touched |= SYS_T_AURA;
        break;
    }
    case SYS_COLOR:
        g_ui.lt_col = (g_ui.lt_col + (dir > 0 ? 1 : AURA_COLOR_COUNT - 1)) % AURA_COLOR_COUNT;
        g_ui.sys_touched |= SYS_T_AURA;
        break;
    case SYS_AURA_PWR:
        if (!hw->has_kbd_rgb_state && !hw->has_asusctl) {
            ut_log("kbd power: not supported on this keyboard");
            return;
        }
        g_ui.sys_aura_pwr_idx = (g_ui.sys_aura_pwr_idx +
                                 (dir > 0 ? 1 : AURA_PWR_PRESET_N - 1)) %
                                AURA_PWR_PRESET_N;
        g_ui.sys_touched |= SYS_T_AURA_PWR;
        break;
    default:
        return;
    }
    sys_recompute_dirty();
}

static void sys_action_row(int row)
{
    hw_state_t *hw = g_ui.hw;
    switch (row) {
    case SYS_BAT_ONESHOT:
        if (ctrl_battery_oneshot() == 0)
            ut_log("battery: one-shot 100%% charge armed");
        else
            ut_log("battery: one-shot FAILED");
        break;
    case SYS_HEX:
        if (strlen(g_ui.lt_hex.buf) == 6)
            ctrl_set_aura_hex(hw, g_ui.lt_hex.buf);
        else
            ut_log("hex: need 6 digits (press e to edit)");
        break;
    case SYS_DB_STATUS:
        if (db_up_cached(1)) {
            if (db_quit() != 0)
                ut_log("daeboard: stop failed");
        } else {
            if (db_start() != 0)
                ut_log("daeboard: start failed");
        }
        break;
    case SYS_DB_RELOAD: {
        char err[64];
        if (db_reload(err, (int)sizeof(err)) != 0)
            ut_log("daeboard: %s", err[0] ? err : "reload failed");
        else
            ut_log("daeboard: binds reloaded");
        break;
    }
    case SYS_DB_EDITOR:
        editor_daeboard_open();
        break;
    case SYS_DB_INSTALL:
        if (db_install() != 0)
            ut_log("daeboard: install failed");
        break;
    default:
        if (sys_staged_count() > 0)
            ui_spawn_apply(APPLY_SYSTEM, "display & lighting", "");
        break;
    }
}

void panel_system_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    const hw_state_t *hw = g_ui.hw;
    int x = r->x, w = r->w;
    if (w < 16 || r->h < 5)
        return;

    static const char *const KBDS[] = { "off", "low", "med", "high" };
    char hzv[48], odv[32], batv[48], kbdv[48], effv[48], colv[48], hexv[144], pwrv[64], note[160];

    if (hw->hz_count == 0) {
        snprintf(hzv, sizeof(hzv), "-- (no display backend)");
    } else {
        int idx = ut_clamp_i(g_ui.sys_hz_idx, 0, hw->hz_count - 1);
        char lh[16], sh[16];
        if (hw->hz_cur > 0) snprintf(lh, sizeof(lh), "%d Hz", hw->hz_cur);
        else snprintf(lh, sizeof(lh), "--");
        snprintf(sh, sizeof(sh), "%d Hz", hw->hz_modes[idx]);
        if (hw->hz_cur > 0 && hw->hz_modes[idx] != hw->hz_cur)
            snprintf(hzv, sizeof(hzv), "%s → %s ●", lh, sh);
        else
            snprintf(hzv, sizeof(hzv), "%s", sh);
    }
    ws_fmt_val_bool(odv, sizeof(odv), hw->panel_od, g_ui.sys_panel_od);
    ws_fmt_val_int(batv, sizeof(batv), hw->bat_limit, g_ui.sys_bat, "%", "20–100");
    ws_fmt_val_enum(kbdv, sizeof(kbdv),
                 KBDS[ut_clamp_i((int)hw->kbd, 0, 3)],
                 KBDS[ut_clamp_i(g_ui.sys_kbd_idx, 0, 3)]);
    if (hw_aura_static_only(hw))
        snprintf(effv, sizeof(effv), "%s", "static (the only effect here)");
    else
        snprintf(effv, sizeof(effv), "%s%s",
                 AURA_EFFECTS[ut_clamp_i(g_ui.lt_eff, 0, AURA_EFFECT_COUNT - 1)],
                 (g_ui.sys_touched & SYS_T_AURA) ? " ●" : "");
    {
        /* an untouched row shows the live colour even when it is not one
         * of the presets; stepping from there enters the preset ring */
        int preset = -1;
        for (int i = 0; i < AURA_COLOR_COUNT; i++)
            if (!strcmp(AURA_COLOR_HEX[i], g_ui.lt_hex.buf))
                preset = i;
        if (!(g_ui.sys_touched & SYS_T_AURA) && preset < 0 &&
            strlen(g_ui.lt_hex.buf) == 6)
            snprintf(colv, sizeof(colv), "#%.6s (live)", g_ui.lt_hex.buf);
        else
            snprintf(colv, sizeof(colv), "%s%s",
                     AURA_COLOR_NAMES[ut_clamp_i(g_ui.lt_col, 0, AURA_COLOR_COUNT - 1)],
                     (g_ui.sys_touched & SYS_T_AURA) ? " ●" : "");
    }
    {
        char disp[96];
        tin_format(&g_ui.lt_hex, disp, sizeof(disp), g_ui.lt_hex_active != 0);
        if (g_ui.lt_hex_active)
            snprintf(hexv, sizeof(hexv), "#%s  (Enter applies · Esc cancels)", disp);
        else
            snprintf(hexv, sizeof(hexv), "#%s  (e to edit)", disp);
    }
    if (!hw->has_kbd_rgb_state && !hw->has_asusctl) {
        snprintf(pwrv, sizeof(pwrv), "-- (unsupported)");
    } else if (!(g_ui.sys_touched & SYS_T_AURA_PWR)) {
        if (hw->aura_pwr_boot >= 0 && hw->aura_pwr_awake >= 0 && hw->aura_pwr_sleep >= 0) {
            int pi = aura_pwr_preset_idx(hw->aura_pwr_boot, hw->aura_pwr_awake,
                                         hw->aura_pwr_sleep);
            if (pi >= 0)
                snprintf(pwrv, sizeof(pwrv), "%s", AURA_PWR_PRESETS[pi].label);
            else
                snprintf(pwrv, sizeof(pwrv), "%d,%d,%d (live)",
                         hw->aura_pwr_boot, hw->aura_pwr_awake, hw->aura_pwr_sleep);
        } else {
            snprintf(pwrv, sizeof(pwrv), "-- (h/l to set)");
        }
    } else {
        int idx = ut_clamp_i(g_ui.sys_aura_pwr_idx, 0, AURA_PWR_PRESET_N - 1);
        if (sys_write_mask(hw) & SYS_W_AURA_PWR) {
            if (hw->aura_pwr_boot >= 0 && hw->aura_pwr_awake >= 0 && hw->aura_pwr_sleep >= 0)
                snprintf(pwrv, sizeof(pwrv), "%d,%d,%d → %s ●",
                         hw->aura_pwr_boot, hw->aura_pwr_awake, hw->aura_pwr_sleep,
                         AURA_PWR_PRESETS[idx].label);
            else
                snprintf(pwrv, sizeof(pwrv), "%s ●", AURA_PWR_PRESETS[idx].label);
        } else {
            snprintf(pwrv, sizeof(pwrv), "%s", AURA_PWR_PRESETS[idx].label);
        }
    }
    int up = db_up_cached(0);
    db_install_note(note, (int)sizeof(note));

    const char *vals[SYS_ROWS] = {
        hzv, odv,
        batv, "Enter to charge 100% once",
        kbdv, effv, colv, hexv, pwrv,
        up ? "running (Enter stops)" : "stopped (Enter starts)",
        "daeboard.binds",
        "open editor (b)",
        note,
    };
    static const char *const labels[SYS_ROWS] = {
        "Refresh rate", "Panel overdrive",
        "Charge limit", "Charge one-shot",
        "Kbd brightness", "Aura effect", "Aura color", "Custom hex", "Kbd power",
        "Daemon status", "Reload binds", "Binds editor", "Install",
    };

    char sum[160];
    sys_diff_summary(sum, sizeof(sum));
    int y0 = r->y;
    if (g_ui.sys_bat_typing) {
        char disp[32], line[128];
        tin_format(&g_ui.sys_bat_input, disp, sizeof(disp), true);
        snprintf(line, sizeof(line), "edit Charge limit (20–100): %s   (Enter stage · Esc cancel)",
                 disp);
        ui_putln(n, x, y0, w, line, pal->accent, true);
        y0 += 2;
    }

    int foot_h = sum[0] ? 2 : 0;
    int budget = (r->y + r->h) - y0 - foot_h;
    if (budget < 1)
        budget = 1;
    sys_view_clamp(budget);
    int top_line = sys_slot(g_ui.sys_top) - (sys_group_name(g_ui.sys_top) ? 1 : 0);

    int hex_row_y = -1;
    int ln = 0;
    for (int i = g_ui.sys_top; i < SYS_ROWS && ln < budget; i++) {
        int y = y0 + ln;
        const char *gn = sys_group_name(i);
        if (gn) {
            ws_draw_group_hdr(n, x, y, w, gn);
            ln++;
            if (ln >= budget)
                break;
            y = y0 + ln;
        }
        bool sel = (i == g_ui.sys_sel);
        ui_row(n, x, y, w, labels[i], vals[i], sel);
        tgt_register(x, y, w, 1, TGT(TGT_PANEL_WORKSPACE, ACT_WS_SYS_BASE + i));
        if (i == SYS_HEX)
            hex_row_y = y;
        ln++;
    }

    /* hex color swatch right-aligned on the Custom hex row */
    if (hex_row_y >= 0 && w >= 42) {
        int sw_x = x + w - 7;
        unsigned int hr = 0, hg = 0, hb = 0;
        if (strlen(g_ui.lt_hex.buf) == 6)
            sscanf(g_ui.lt_hex.buf, "%02x%02x%02x", &hr, &hg, &hb);
        uint64_t ch = ui_ch((hr << 16) | (hg << 8) | hb, g_ui.sys_sel == SYS_HEX);
        ncplane_set_channels(n, ch);
        ncplane_putstr_yx(n, hex_row_y, sw_x, "██████");
    }

    bool more_below = top_line + budget - 1 < SYS_ROWS + SYS_GROUPS_N - 1;
    if (g_ui.sys_top > 0 || more_below) {
        char mk[8] = "";
        if (g_ui.sys_top > 0) strcat(mk, "▲");
        if (more_below) strcat(mk, "▼");
        ui_putln(n, x + w - 2, r->y, 3, mk, pal->muted, false);
    }

    if (sum[0] && r->h >= 5) {
        int py = r->y + r->h - 1;
        char prev[176];
        snprintf(prev, sizeof(prev), "will write: %s", sum);
        ui_putln(n, x, py, w, prev, pal->warn, false);
    }
}


void panel_system_key(uint32_t key)
{
    if (g_ui.lt_hex_active) {
        if (key == NCKEY_ESC) {
            g_ui.lt_hex_active = 0;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            g_ui.lt_hex_active = 0;
            sys_action_row(SYS_HEX);
            return;
        }
        tin_key(&g_ui.lt_hex, key);
        return;
    }
    if (g_ui.sys_bat_typing) {
        if (key == NCKEY_ESC) {
            g_ui.sys_bat_typing = false;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            g_ui.sys_bat_typing = false;
            if (g_ui.sys_bat_input.buf[0]) {
                g_ui.sys_bat = ut_clamp_i(atoi(g_ui.sys_bat_input.buf), 20, 100);
                g_ui.sys_touched |= SYS_T_BAT;
                sys_recompute_dirty();
            }
            return;
        }
        if ((key >= '0' && key <= '9') || tin_is_edit_key(key))
            tin_key(&g_ui.sys_bat_input, key);
        return;
    }
    switch (key) {
    case 'j': case NCKEY_DOWN: g_ui.sys_sel = (g_ui.sys_sel + 1) % SYS_ROWS; return;
    case 'k': case NCKEY_UP:   g_ui.sys_sel = (g_ui.sys_sel + SYS_ROWS - 1) % SYS_ROWS; return;
    case 'h': case NCKEY_LEFT: sys_nudge_row(g_ui.sys_sel, -1); return;
    case 'l': case NCKEY_RIGHT: sys_nudge_row(g_ui.sys_sel, +1); return;
    case ' ':
        if (g_ui.sys_sel == SYS_PANEL_OD)
            sys_nudge_row(SYS_PANEL_OD, +1);
        else
            sys_action_row(g_ui.sys_sel);
        return;
    case 'w': case 'W':
        if (sys_staged_count() > 0)
            ui_spawn_apply(APPLY_SYSTEM, "display & lighting", "");
        else
            ut_log("system: nothing staged");
        return;
    case 'r': case 'R':
        hw_refresh_live(g_ui.hw);
        sys_sync_from_hw();
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "✓ display & lighting reverted to live values");
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        ut_log("display & lighting reverted");
        return;
    case 'e': case 'E':
        if (g_ui.sys_sel == SYS_HEX) {
            g_ui.lt_hex_active = 1;
        } else if (g_ui.sys_sel == SYS_BAT) {
            char seed[16];
            snprintf(seed, sizeof(seed), "%d", g_ui.sys_bat);
            tin_set(&g_ui.sys_bat_input, seed);
            g_ui.sys_bat_typing = true;
        }
        return;
    case 'x': case 'X':
        g_ui.sys_sel = SYS_HEX;
        g_ui.lt_hex_active = 1;
        tin_clear(&g_ui.lt_hex);
        return;
    case 'b': case 'B':
        editor_daeboard_open();
        return;
    case NCKEY_ENTER: case '\r': case '\n':
        sys_action_row(g_ui.sys_sel);
        return;
    default:
        return;
    }
}

bool panel_system_act(int id)
{
    if (id >= ACT_WS_SYS_BASE && id < ACT_WS_SYS_BASE + SYS_ROWS) {
        int row = id - ACT_WS_SYS_BASE;
        if (row == g_ui.sys_sel) {
            if (row == SYS_HEX)
                g_ui.lt_hex_active = 1;
            else if (row == SYS_BAT_ONESHOT || row >= SYS_DB_STATUS)
                sys_action_row(row);
            else
                sys_nudge_row(row, +1);
        } else {
            g_ui.sys_sel = row;
        }
        return true;
    }
    return false;
}
