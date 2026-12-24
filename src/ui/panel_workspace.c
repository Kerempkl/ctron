#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_workspace_internal.h"
#include "../util.h"

#include <stdio.h>
#include <string.h>

/* Right workspace router & shared formatting helpers:
 *   VIEW_POWER  -> src/ui/panel_power.c
 *   VIEW_FANS   -> src/ui/editor_fan.c
 *   VIEW_SYSTEM -> src/ui/panel_system.c */

/* ---- shared mode state (POWER Quick mode row + Settings modes) ---------- */

void ctl_capture_mode(const char *name, const char *steps)
{
    unsigned want = mode_touch_mask(steps);
    snprintf(g_ui.ctl_applied, sizeof(g_ui.ctl_applied), "%s", name ? name : "");
    g_ui.ctl_mode_mask = mode_snapshot(g_ui.hw, want, &g_ui.ctl_snap);
    g_ui.ctl_mode_pick = false;
}

void ws_mode_val(char *out, size_t n)
{
    if (g_ui.mode_n == 0) {
        snprintf(out, n, "(none — ',' to add)");
        return;
    }
    g_ui.ctl_mode_idx = ut_clamp_i(g_ui.ctl_mode_idx, 0, g_ui.mode_n - 1);
    const char *cand = g_ui.modes[g_ui.ctl_mode_idx].name;
    if (!g_ui.ctl_applied[0]) {
        if (!g_ui.ctl_mode_pick)
            snprintf(out, n, "- (%s)", cand);
        else
            snprintf(out, n, "- → %s (Enter applies)", cand);
        return;
    }
    int drift = mode_drift_count(g_ui.hw, g_ui.ctl_mode_mask, &g_ui.ctl_snap);
    if (!strcmp(cand, g_ui.ctl_applied) || !g_ui.ctl_mode_pick)
        snprintf(out, n, "%s%s", g_ui.ctl_applied, drift ? "*" : "");
    else
        snprintf(out, n, "%s%s → %s (Enter applies)", g_ui.ctl_applied,
                 drift ? "*" : "", cand);
}

/* ---- helpers ------------------------------------------------------------ */

int ws_popcount_u(unsigned m)
{
    int c = 0;
    while (m) {
        c += (int)(m & 1u);
        m >>= 1;
    }
    return c;
}

void ws_sum_app(char *out, size_t n, int *off, const char *entry)
{
    const char *sep = *off > 0 ? " · " : "";
    if (*off + (int)strlen(sep) + (int)strlen(entry) >= (int)n - 2)
        return;
    *off += snprintf(out + *off, n - (size_t)*off, "%s%s", sep, entry);
}

void ws_fmt_val_int(char *out, size_t n, int live, int staged,
                        const char *unit, const char *range)
{
    char lb[16], sb[16];
    if (live > 0)   snprintf(lb, sizeof(lb), "%d%s", live, unit);
    else            snprintf(lb, sizeof(lb), "--");
    if (staged > 0) snprintf(sb, sizeof(sb), "%d%s", staged, unit);
    else            snprintf(sb, sizeof(sb), "--");
    if (live > 0 && staged != live)
        snprintf(out, n, "%s → %s ●", lb, sb);
    else if (live <= 0 && staged > 0)
        snprintf(out, n, "%s (?)", sb);
    else if (range && range[0])
        snprintf(out, n, "%s (%s)", lb, range);
    else
        snprintf(out, n, "%s", lb);
}

void ws_fmt_val_mem_int(char *out, size_t n, int live, int set_val,
                            bool set_valid, int staged, bool touched,
                            const char *unit, const char *range)
{
    if (live > 0) {
        if (set_valid && set_val > 0 && !touched && staged == live) {
            int tol = (unit && !strcmp(unit, " W")) ? 2 : 1;
            int diff = live - set_val;
            if (diff < 0)
                diff = -diff;
            if (diff > tol) {
                snprintf(out, n, "%d%s ⚠drift (set %d%s)",
                         live, unit, set_val, unit);
                return;
            }
        }
        ws_fmt_val_int(out, n, live, staged, unit, range);
        return;
    }
    if (set_valid && set_val > 0) {
        if (touched && staged != set_val)
            snprintf(out, n, "%d%s → %d%s ●", set_val, unit, staged, unit);
        else if (touched)
            snprintf(out, n, "%d%s (set) ●", staged, unit);
        else if (range && range[0])
            snprintf(out, n, "%d%s (set) (%s)", set_val, unit, range);
        else
            snprintf(out, n, "%d%s (set)", set_val, unit);
        return;
    }
    if (touched && staged > 0)
        snprintf(out, n, "-- → %d%s ●", staged, unit);
    else if (range && range[0])
        snprintf(out, n, "-- (%s)", range);
    else
        snprintf(out, n, "--");
}

void ws_fmt_val_ppt(char *out, size_t n, int live, int set_val,
                        bool set_valid, int staged, bool touched,
                        const char *range)
{
    ws_fmt_val_mem_int(out, n, live, set_val, set_valid, staged, touched,
                    " W", range);
}

void ws_fmt_val_bool(char *out, size_t n, bool live, bool staged)
{
    if (staged != live)
        snprintf(out, n, "%s → %s ●", live ? "on" : "off",
                 staged ? "on" : "off");
    else
        snprintf(out, n, "%s", live ? "on" : "off");
}

void ws_fmt_val_enum(char *out, size_t n,
                         const char *live, const char *staged)
{
    if (strcmp(live, staged) != 0)
        snprintf(out, n, "%s → %s ●", live, staged);
    else
        snprintf(out, n, "%s", live);
}

void ws_draw_group_hdr(struct ncplane *n, int x, int y, int w,
                           const char *title)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    ui_putln(n, x, y, w, title, pal->muted, true);
    int tw = ut_cells(title) + 1;
    if (w - tw > 2)
        ui_hline(n, x + tw, y, w - tw, pal->border);
}


/* =========================================================================
 *  WORKSPACE DISPATCHER (VIEW_POWER, VIEW_FANS, VIEW_SYSTEM)
 * ========================================================================= */

void panel_workspace_draw(struct ncplane *n, const rect_t *r)
{
    switch (g_ui.view) {
    case VIEW_POWER:  panel_power_draw(n, r); break;
    case VIEW_FANS:   editor_fan_draw(n, r); break;
    case VIEW_SYSTEM: panel_system_draw(n, r); break;
    default: break;
    }
}

void panel_workspace_key(uint32_t key)
{
    switch (g_ui.view) {
    case VIEW_FANS:   editor_fan_key(key); break;
    case VIEW_POWER:  panel_power_key(key); break;
    case VIEW_SYSTEM: panel_system_key(key); break;
    default: break;
    }
}

void panel_workspace_act(int id)
{
    g_ui.pw_typing = false;
    g_ui.sys_bat_typing = false;

    if (id >= ACT_FE_BASE && id < ACT_FE_END) {
        if (g_ui.view == VIEW_FANS)
            editor_fan_act(id, 0, 0);
        return;
    }
    if (panel_power_act(id))
        return;
    (void)panel_system_act(id);
}
