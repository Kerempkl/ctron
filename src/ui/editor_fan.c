#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ui_internal.h"
#include "../control.h"
#include "../util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Big fan curve editor in the workspace (View 2: FANS).
 *   - 8-point curves with strictly increasing °C and monotonic PWM (0..255 / %)
 *   - Points nudged with keyboard (h/l temp, j/k ±5 pwm, J/K ±13 pwm),
 *     typed exactly (e temp, p pwm or %, Enter), or clicked on the graph
 *   - 'w' writes & verifies against live hwmon, 'r' reverts to live EC,
 *     's' saves as a reusable named fan curve (~/.config/ctron/fan_curves/),
 *     'm' opens Presets (OEM factory refs + live EC + saved fan curves). */

enum {
    ACT_FE_CPU = ACT_FE_BASE, /* 100 — forwarded from panel_workspace_act */
    ACT_FE_GPU,
    ACT_FE_MID,
    ACT_FE_ADD,
    ACT_FE_DEL,
    ACT_FE_WRITE,
    ACT_FE_TOGGLE,
    ACT_FE_T_FIELD,
    ACT_FE_P_FIELD,
    ACT_FE_SET,
    ACT_FE_PRESETS_BTN,                    /* opens FAN PRESETS modal */
    ACT_FE_REVERT,
    ACT_FE_SAVE_BTN,
    ACT_FE_ALL_MODE,
    ACT_FE_SAFE_MODE,
    ACT_FE_READ_EC,
    ACT_FE_PRESET_BASE = ACT_FE_BASE + 20, /* legacy stock/silent/cool/full */
    ACT_FE_NODE_BASE   = ACT_FE_BASE + 30, /* + point index (0..7) */
};

/* Actions for TGT_PANEL_FAN_PRESETS modal */
enum {
    ACT_FPR_TARGET_CPU = 1,
    ACT_FPR_TARGET_GPU = 2,
    ACT_FPR_APPLY      = 3,
    ACT_FPR_CANCEL     = 4,
    ACT_FPR_FETCH_EC   = 5,
    ACT_FPR_TARGET_MID = 6,
    ACT_FPR_ITEM_BASE  = 10, /* + item index (0..3 built-ins, 4.. saved) */
};

enum {
    FE_DRAG_NONE = 0,
    FE_DRAG_POINT,
    FE_DRAG_ALL,
};

static rect_t s_graph;
static bool s_typed_fresh; /* first digit after opening e/p replaces seed */
static int s_drag_mode;
static uint32_t s_drag_btn;
static int s_drag_last_rx, s_drag_last_ry;
static int s_drag_t0, s_drag_p0;
static fan_curve_t s_drag_base;
/* Backup of preserved custom curves taken before a WYSIWYG edit starts from
 * the active BIOS EC Auto view, so Revert ('r') restores them cleanly. */
static fan_curve_t s_pre_ec_cpu, s_pre_ec_gpu, s_pre_ec_mid;
static bool s_pre_ec_saved;

#define FE_UNDO_MAX 24

typedef struct {
    fan_curve_t cpu, gpu, mid;
    bool cpu_on, gpu_on, mid_on;
    bool fan_staged;
    bool custom_preserved;
    bool pre_ec_saved;
    fan_curve_t pre_ec_cpu, pre_ec_gpu, pre_ec_mid;
    int side;
    int sel;
    char loaded[FCURVE_NAME_MAX];
} fe_undo_t;

static fe_undo_t s_undo[FE_UNDO_MAX];
static int s_undo_n;
static fe_undo_t s_drag_undo_snap;
static bool s_drag_undo_pushed;

const rect_t *editor_fan_graph(void)
{
    return &s_graph;
}

void editor_fan_drag_end(void)
{
    s_drag_mode = FE_DRAG_NONE;
    s_drag_btn = 0;
    s_drag_undo_pushed = false;
}

void editor_fan_undo_clear(void)
{
    s_undo_n = 0;
    s_drag_undo_pushed = false;
}

static void fe_undo_capture(fe_undo_t *out)
{
    const hw_state_t *hw = g_ui.hw;
    memset(out, 0, sizeof(*out));
    out->cpu = hw->fan_cpu;
    out->gpu = hw->fan_gpu;
    out->mid = hw->fan_mid;
    out->cpu_on = hw->fan_cpu_on;
    out->gpu_on = hw->fan_gpu_on;
    out->mid_on = hw->fan_mid_on;
    out->fan_staged = hw->fan_staged;
    out->custom_preserved = hw->fan_custom_preserved;
    out->pre_ec_saved = s_pre_ec_saved;
    out->pre_ec_cpu = s_pre_ec_cpu;
    out->pre_ec_gpu = s_pre_ec_gpu;
    out->pre_ec_mid = s_pre_ec_mid;
    out->side = g_ui.fe_fan;
    out->sel = g_ui.fe_sel;
    snprintf(out->loaded, sizeof(out->loaded), "%s", g_ui.fe_loaded);
}

static void fe_undo_push(const fe_undo_t *snap)
{
    if (s_undo_n >= FE_UNDO_MAX) {
        memmove(&s_undo[0], &s_undo[1], (FE_UNDO_MAX - 1) * sizeof(s_undo[0]));
        s_undo_n = FE_UNDO_MAX - 1;
    }
    s_undo[s_undo_n++] = *snap;
}

bool editor_fan_dragging(uint32_t *btn_out)
{
    if (btn_out)
        *btn_out = s_drag_btn;
    return s_drag_mode != FE_DRAG_NONE;
}

static int fe_side(void)
{
    if (g_ui.fe_fan == 2 && !g_ui.hw->has_fan_mid)
        g_ui.fe_fan = 0;
    if (g_ui.fe_fan < 0 || g_ui.fe_fan > 2)
        g_ui.fe_fan = 0;
    return g_ui.fe_fan;
}

static const char *fe_side_name(int side)
{
    return side == 2 ? "MID" : (side == 1 ? "GPU" : "CPU");
}

static fan_curve_t *cur_curve(void)
{
    int s = fe_side();
    return s == 2 ? &g_ui.hw->fan_mid
         : s == 1 ? &g_ui.hw->fan_gpu
                  : &g_ui.hw->fan_cpu;
}

static bool cur_fan_on(void)
{
    int s = fe_side();
    return s == 2 ? g_ui.hw->fan_mid_on
         : s == 1 ? g_ui.hw->fan_gpu_on
                  : g_ui.hw->fan_cpu_on;
}

/* Cached real BIOS/EC factory curve for the active platform profile and
 * selected fan, or NULL when not yet fetched via pwmN_enable=3. */
static const fan_curve_t *cur_factory_curve(void)
{
    const hw_state_t *hw = g_ui.hw;
    int p = (int)hw->profile;
    if (p < 0 || p >= HW_PROF_COUNT || !hw->fan_factory_valid[p])
        return NULL;
    int s = fe_side();
    if (s == 2)
        return (hw->fan_factory_has_mid[p] && hw->fan_mid_factory[p].n > 0)
                   ? &hw->fan_mid_factory[p] : NULL;
    const fan_curve_t *fc = (s == 1) ? &hw->fan_gpu_factory[p]
                                     : &hw->fan_cpu_factory[p];
    return fc->n > 0 ? fc : NULL;
}

/* True when the editor is displaying the live BIOS/EC factory curve
 * (Custom OFF, no staged edits, and BIOS table cached for this profile). */
static bool showing_ec_factory(void)
{
    return !cur_fan_on() && !g_ui.hw->fan_staged && cur_factory_curve() != NULL;
}

static const fan_curve_t *disp_curve(void)
{
    return showing_ec_factory() ? cur_factory_curve() : cur_curve();
}

/* WYSIWYG transition: if the user edits a point while viewing the active
 * BIOS/EC factory curve, copy the displayed BIOS curves into the editable
 * custom slots (saving any preserved custom curve for 'r' Revert first). */
static void seed_custom_from_ec_if_viewing(void)
{
    if (!showing_ec_factory())
        return;
    hw_state_t *hw = g_ui.hw;
    int p = (int)hw->profile;
    if (p < 0 || p >= HW_PROF_COUNT || !hw->fan_factory_valid[p])
        return;
    if (hw->fan_custom_preserved && !s_pre_ec_saved) {
        s_pre_ec_cpu = hw->fan_cpu;
        s_pre_ec_gpu = hw->fan_gpu;
        s_pre_ec_mid = hw->fan_mid;
        s_pre_ec_saved = true;
    }
    hw->fan_cpu = hw->fan_cpu_factory[p];
    hw->fan_gpu = hw->fan_gpu_factory[p];
    if (hw->has_fan_mid && hw->fan_factory_has_mid[p])
        hw->fan_mid = hw->fan_mid_factory[p];
    hw->fan_custom_preserved = false;
}

static int cur_fan_live_temp(const hw_state_t *hw, int side)
{
    if (side == 1)
        return hw->gpu_temp;
    if (side == 2) {
        int t = hw->cpu_temp > hw->gpu_temp ? hw->cpu_temp : hw->gpu_temp;
        if (t <= 0 && hw->acpi_temp_mc > 0)
            t = hw->acpi_temp_mc / 1000;
        return t;
    }
    return hw->cpu_temp;
}

/* Any curve mutation stages the table AND enables custom mode on all
 * present fans: on ASUS EC / asus-wmi, custom fan mode is a single global
 * EC state (enabling one fan alone while CPU is off is ignored by the EC). */
static void fan_touch_side(int side)
{
    g_ui.hw->fan_staged = true;
    g_ui.hw->fan_cpu_on = true;
    g_ui.hw->fan_gpu_on = true;
    if (g_ui.hw->has_fan_mid)
        g_ui.hw->fan_mid_on = true;
    fan_curve_t *fc = cur_curve();
    if (fc->n > 0 && g_ui.fe_sel >= 0 && g_ui.fe_sel < fc->n) {
        int st = fc->temp_c[g_ui.fe_sel], sp = fc->pwm[g_ui.fe_sel];
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "staged %s pt %d → %d°C, %d%% (%d/255) · w write · r revert · s save",
                 fe_side_name(side), g_ui.fe_sel + 1, st,
                 fan_pwm_to_pct(sp), sp);
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
    }
}

static void fan_touch_side_all(int side, int dtemp, int dpwm)
{
    g_ui.hw->fan_staged = true;
    g_ui.hw->fan_cpu_on = true;
    g_ui.hw->fan_gpu_on = true;
    if (g_ui.hw->has_fan_mid)
        g_ui.hw->fan_mid_on = true;
    fan_curve_t *fc = cur_curve();
    if (fc->n > 0) {
        int tlo = fc->temp_c[0];
        int thi = fc->temp_c[fc->n - 1];
        int lo = fan_pwm_to_pct(fc->pwm[0]);
        int hi = fan_pwm_to_pct(fc->pwm[fc->n - 1]);
        if (dtemp != 0 && dpwm != 0)
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "staged %s all pts (%+d°C, %+d PWM · %d°–%d°C, %d%%–%d%%) · w write · r revert",
                     fe_side_name(side), dtemp, dpwm, tlo, thi, lo, hi);
        else if (dtemp != 0)
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "staged %s all pts (%+d°C · %d°–%d°C) · w write · r revert · s save",
                     fe_side_name(side), dtemp, tlo, thi);
        else
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "staged %s all pts (%+d PWM · %d%%–%d%%) · w write · r revert · s save",
                     fe_side_name(side), dpwm, lo, hi);
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
    }
}

static int px(const fan_curve_t *fc, int i)
{
    int t = ut_clamp_i(fc->temp_c[i], FAN_TMIN, FAN_TMAX);
    if (s_graph.w <= 1)
        return s_graph.x;
    return s_graph.x + (t - FAN_TMIN) * (s_graph.w - 1) / (FAN_TMAX - FAN_TMIN);
}

static int py(const fan_curve_t *fc, int i)
{
    int p = ut_clamp_i(fc->pwm[i], 0, 255);
    if (s_graph.h <= 1)
        return s_graph.y;
    return s_graph.y + s_graph.h - 1 - p * (s_graph.h - 1) / 255;
}

static void cell_to_xy(int mx, int my, int *temp, int *pwm)
{
    int x = ut_clamp_i(mx, 0, s_graph.w - 1);
    int y = ut_clamp_i(my, 0, s_graph.h - 1);
    if (s_graph.w > 1)
        *temp = FAN_TMIN + x * (FAN_TMAX - FAN_TMIN) / (s_graph.w - 1);
    else
        *temp = FAN_TMIN;
    if (s_graph.h > 1)
        *pwm = 255 - y * 255 / (s_graph.h - 1);
    else
        *pwm = 0;
    *temp = ut_clamp_i(*temp, FAN_TMIN, FAN_TMAX);
    *pwm = ut_clamp_i(*pwm, 0, 255);
}

static void fill_xy_bufs(void)
{
    const fan_curve_t *fc = disp_curve();
    if (fc->n > 0) {
        if (g_ui.fe_sel >= fc->n)
            g_ui.fe_sel = fc->n - 1;
        if (g_ui.fe_sel < 0)
            g_ui.fe_sel = 0;
        char b[16];
        snprintf(b, sizeof(b), "%d", fc->temp_c[g_ui.fe_sel]);
        tin_set(&g_ui.fe_x, b);
        snprintf(b, sizeof(b), "%d", fc->pwm[g_ui.fe_sel]);
        tin_set(&g_ui.fe_y, b);
    }
}

void editor_fan_sync_bufs(void)
{
    fill_xy_bufs();
}

static int parse_pwm_str(const char *s)
{
    if (!s || !*s)
        return 0;
    const char *pct = strchr(s, '%');
    if (pct)
        return fan_pct_to_pwm(atoi(s));
    return ut_clamp_i(atoi(s), 0, 255);
}

static void do_write_ec(void)
{
    editor_fan_drag_end();
    ui_spawn_apply(APPLY_FAN_WRITE, "fan write", "");
}

/* ASUS EC / asus-wmi controls custom fan mode globally across fans:
 * pwm1_enable=2 resets the whole EC to factory auto (even while pwm2/3_enable
 * still read 1), and pwm1_enable=1 enables custom mode.
 * Always toggle all present fans together so the UI never claims one is
 * active when the EC has turned it off. */
static void do_toggle_custom(void)
{
    if (atomic_load(&g_ui.apply_busy))
        return;
    bool next = !cur_fan_on();
    g_ui.fe_op_next = next;
    g_ui.fe_op_fac_ok = false;
    editor_fan_drag_end();
    ui_spawn_apply(APPLY_FAN_TOGGLE,
                   next ? "fan custom ON" : "fan custom OFF", "");
}

static void do_read_ec_factory(void)
{
    if (atomic_load(&g_ui.apply_busy))
        return;
    hw_state_t *hw = g_ui.hw;
    if (hw->fan_staged) {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "staged edits pending — apply (w) or revert (r) before reading BIOS EC");
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        return;
    }
    g_ui.fe_op_was_cpu = hw->fan_cpu_on;
    g_ui.fe_op_was_gpu = hw->fan_gpu_on;
    g_ui.fe_op_was_mid = hw->fan_mid_on;
    g_ui.fe_op_was_on = hw->fan_cpu_on || hw->fan_gpu_on ||
                        (hw->has_fan_mid && hw->fan_mid_on);
    g_ui.fe_op_restore_rc = 0;
    editor_fan_drag_end();
    ui_spawn_apply(APPLY_FAN_READ_EC, "BIOS EC read", "");
}

void editor_fan_run_apply(int kind, hw_state_t *hw)
{
    switch (kind) {
    case APPLY_FAN_WRITE:
        g_ui.apply_ok = (ctrl_fan_write(hw) == 0);
        break;
    case APPLY_FAN_TOGGLE: {
        int rc;
        bool fac_ok = false;
        if (g_ui.fe_op_next) {
            ut_progress("enabling custom fan curves");
            rc = ctrl_fan_set_enabled_ex(hw, true, true,
                                         hw->has_fan_mid ? true : hw->fan_mid_on);
        } else {
            ut_progress("disabling custom & reading BIOS EC");
            rc = ctrl_fan_disable_with_factory(hw, &fac_ok);
        }
        if (rc != 0 && !hw->fan_staged)
            hw_refresh_live(hw);
        g_ui.fe_op_fac_ok = fac_ok;
        g_ui.apply_ok = (rc == 0);
        break;
    }
    case APPLY_FAN_READ_EC:
        ut_progress("reading active BIOS factory curve");
        if (ctrl_fan_read_factory_ex(hw, NULL, NULL, NULL) != 0) {
            g_ui.apply_ok = false;
            break;
        }
        g_ui.apply_ok = true;
        if (g_ui.fe_op_was_on) {
            ut_progress("BIOS EC: restoring custom ON");
            g_ui.fe_op_restore_rc =
                ctrl_fan_set_enabled_ex(hw, g_ui.fe_op_was_cpu,
                                        g_ui.fe_op_was_gpu,
                                        hw->has_fan_mid ? g_ui.fe_op_was_mid : false);
        } else {
            g_ui.fe_op_restore_rc = 0;
        }
        break;
    case APPLY_FAN_FETCH_EC:
        memset(&g_ui.fe_op_c_cpu, 0, sizeof(g_ui.fe_op_c_cpu));
        memset(&g_ui.fe_op_c_gpu, 0, sizeof(g_ui.fe_op_c_gpu));
        memset(&g_ui.fe_op_c_mid, 0, sizeof(g_ui.fe_op_c_mid));
        ut_progress("reading BIOS factory curve from EC");
        g_ui.apply_ok =
            (ctrl_fan_read_factory_ex(hw,
                                      g_ui.fe_op_t_cpu ? &g_ui.fe_op_c_cpu : NULL,
                                      g_ui.fe_op_t_gpu ? &g_ui.fe_op_c_gpu : NULL,
                                      g_ui.fe_op_t_mid ? &g_ui.fe_op_c_mid : NULL) == 0);
        break;
    case APPLY_FAN_PRESET:
        ut_progress("applying fan preset");
        g_ui.apply_ok = (ctrl_fan_preset(hw, g_ui.fe_op_arg) == 0);
        break;
    default:
        break;
    }
}

void editor_fan_finish_apply(int kind)
{
    hw_state_t *hw = g_ui.hw;
    switch (kind) {
    case APPLY_FAN_WRITE:
        if (g_ui.apply_ok) {
            s_pre_ec_saved = false;
            editor_fan_undo_clear();
        }
        fill_xy_bufs();
        if (g_ui.apply_ok) {
            if (hw->has_fan_mid) {
                if (hw->fan_cpu_on && hw->fan_gpu_on && hw->fan_mid_on)
                    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                             "✓ fan curves written (CPU+GPU+MID custom ON)");
                else if (!hw->fan_cpu_on && !hw->fan_gpu_on && !hw->fan_mid_on)
                    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                             "✓ fan curves written (CPU+GPU+MID factory auto)");
                else
                    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                             "✓ fan curves written (cpu %s, gpu %s, mid %s)",
                             hw->fan_cpu_on ? "on" : "auto",
                             hw->fan_gpu_on ? "on" : "auto",
                             hw->fan_mid_on ? "on" : "auto");
            } else if (hw->fan_cpu_on && hw->fan_gpu_on) {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ fan curves written (CPU+GPU custom ON)");
            } else if (!hw->fan_cpu_on && !hw->fan_gpu_on) {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ fan curves written (CPU+GPU factory auto)");
            } else {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ fan curves written (cpu %s, gpu %s)",
                         hw->fan_cpu_on ? "on" : "auto",
                         hw->fan_gpu_on ? "on" : "auto");
            }
            g_ui.pw_msg_fail = false;
        } else {
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "⚠ fan curve write FAILED (press L for log)");
            g_ui.pw_msg_fail = true;
        }
        g_ui.pw_msg_ms = ut_mono_ms();
        break;
    case APPLY_FAN_TOGGLE: {
        const char *grp = hw->has_fan_mid ? "CPU+GPU+MID" : "CPU+GPU";
        if (g_ui.apply_ok) {
            s_pre_ec_saved = false;
            editor_fan_undo_clear();
            if (g_ui.fe_op_fac_ok)
                settings_save(hw);
        }
        fill_xy_bufs();
        if (g_ui.apply_ok) {
            if (g_ui.fe_op_next) {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ custom fans ON (%s curves active)", grp);
            } else if (g_ui.fe_op_fac_ok) {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ custom fans OFF (%s BIOS EC auto · %s curve loaded · o restores custom)",
                         grp, hw_profile_name(hw->profile));
            } else if (cur_factory_curve() != NULL) {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ custom fans OFF (%s BIOS EC auto · cached %s curve · o restores custom)",
                         grp, hw_profile_name(hw->profile));
            } else {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ custom fans OFF (%s factory auto · press b to read BIOS curve)",
                         grp);
            }
            g_ui.pw_msg_fail = false;
        } else {
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "⚠ custom fan toggle FAILED (press L for log)");
            g_ui.pw_msg_fail = true;
        }
        g_ui.pw_msg_ms = ut_mono_ms();
        break;
    }
    case APPLY_FAN_READ_EC:
        if (!g_ui.apply_ok) {
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "⚠ BIOS EC read FAILED (needs asusctl or fan hwmon write access · L log)");
            g_ui.pw_msg_fail = true;
            g_ui.pw_msg_ms = ut_mono_ms();
            break;
        }
        editor_fan_undo_clear();
        settings_save(hw);
        fill_xy_bufs();
        if (g_ui.fe_op_was_on) {
            if (g_ui.fe_op_restore_rc == 0) {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "✓ BIOS EC factory curve cached (%s · shown as ○ ghost ref · Custom ON)",
                         hw_profile_name(hw->profile));
                g_ui.pw_msg_fail = false;
            } else {
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "⚠ BIOS EC cached (%s), but restoring Custom ON failed (press w)",
                         hw_profile_name(hw->profile));
                g_ui.pw_msg_fail = true;
            }
        } else {
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "✓ active BIOS EC factory curve loaded (%s · cached for auto view)",
                     hw_profile_name(hw->profile));
            g_ui.pw_msg_fail = false;
        }
        g_ui.pw_msg_ms = ut_mono_ms();
        break;
    case APPLY_FAN_FETCH_EC:
        if (!g_ui.apply_ok) {
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "⚠ BIOS EC fetch FAILED (needs asusctl or fan hwmon write access)");
            g_ui.pw_msg_fail = true;
            g_ui.pw_msg_ms = ut_mono_ms();
            break;
        }
        if (g_ui.fe_op_t_cpu && g_ui.fe_op_c_cpu.n > 0)
            hw->fan_cpu = g_ui.fe_op_c_cpu;
        if (g_ui.fe_op_t_gpu && g_ui.fe_op_c_gpu.n > 0)
            hw->fan_gpu = g_ui.fe_op_c_gpu;
        if (g_ui.fe_op_t_mid && g_ui.fe_op_c_mid.n > 0)
            hw->fan_mid = g_ui.fe_op_c_mid;
        hw->fan_custom_preserved = false;
        s_pre_ec_saved = false;
        g_ui.fe_loaded[0] = '\0';
        hw->fan_staged = false;
        editor_fan_undo_clear();
        settings_save(hw);
        fill_xy_bufs();
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "✓ BIOS factory curve read from EC (%s · auto; w to customize)",
                 hw_profile_name(hw->profile));
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        break;
    case APPLY_FAN_PRESET:
        if (g_ui.apply_ok)
            editor_fan_undo_clear();
        fill_xy_bufs();
        break;
    default:
        break;
    }
}

static void do_toggle_all_mode(void)
{
    g_ui.fe_all_mode = !g_ui.fe_all_mode;
    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
             g_ui.fe_all_mode
                 ? "All-points mode ON: drag (2D), wheel, or h/j/k/l/arrows shift whole curve (v exit)"
                 : "Single-point mode: drag/wheel edits one point (v, Right-drag, or Shift+arrows for all)");
    g_ui.pw_msg_fail = false;
    g_ui.pw_msg_ms = ut_mono_ms();
}

static bool apply_safe_if_on(fan_curve_t *fc)
{
    return g_prefs.fan_safety_floor && fan_apply_safety_floor(fc);
}

static void do_toggle_safe_mode(void)
{
    g_prefs.fan_safety_floor = !g_prefs.fan_safety_floor;
    if (g_prefs.fan_safety_floor && !showing_ec_factory()) {
        fe_undo_t snap;
        fe_undo_capture(&snap);
        fan_curve_t *fc = cur_curve();
        if (fan_apply_safety_floor(fc)) {
            fe_undo_push(&snap);
            fill_xy_bufs();
            g_ui.hw->fan_staged = true;
            g_ui.hw->fan_cpu_on = true;
            g_ui.hw->fan_gpu_on = true;
            if (g_ui.hw->has_fan_mid)
                g_ui.hw->fan_mid_on = true;
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "Safe floor ON: raised %s curve above >70°C floor (w write · f off)",
                     fe_side_name(fe_side()));
        } else {
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "Safe floor ON: guards >70°C min speed while editing (f off)");
        }
    } else if (g_prefs.fan_safety_floor) {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "Safe floor ON: guards >70°C min speed while editing (f off)");
    } else {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "Safe floor OFF: 0%% allowed at any temperature (f on)");
    }
    g_ui.pw_msg_fail = false;
    g_ui.pw_msg_ms = ut_mono_ms();
}

static void do_revert_ec(void)
{
    hw_state_t *hw = g_ui.hw;
    hw->fan_staged = false;
    g_ui.fe_loaded[0] = '\0';
    if (s_pre_ec_saved) {
        hw->fan_cpu = s_pre_ec_cpu;
        hw->fan_gpu = s_pre_ec_gpu;
        hw->fan_mid = s_pre_ec_mid;
        hw->fan_custom_preserved = true;
        s_pre_ec_saved = false;
    }
    hw_refresh_live(hw);
    editor_fan_undo_clear();
    fill_xy_bufs();
    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
             "✓ fan curves reverted to live EC");
    g_ui.pw_msg_fail = false;
    g_ui.pw_msg_ms = ut_mono_ms();
    ut_log("fan curves reverted to live EC");
}

static void do_undo_edit(void)
{
    if (s_undo_n <= 0) {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "nothing to undo (press r to revert to live EC)");
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        return;
    }
    const fe_undo_t *u = &s_undo[--s_undo_n];
    hw_state_t *hw = g_ui.hw;
    hw->fan_cpu = u->cpu;
    hw->fan_gpu = u->gpu;
    hw->fan_mid = u->mid;
    hw->fan_cpu_on = u->cpu_on;
    hw->fan_gpu_on = u->gpu_on;
    hw->fan_mid_on = u->mid_on;
    hw->fan_staged = u->fan_staged;
    hw->fan_custom_preserved = u->custom_preserved;
    s_pre_ec_saved = u->pre_ec_saved;
    s_pre_ec_cpu = u->pre_ec_cpu;
    s_pre_ec_gpu = u->pre_ec_gpu;
    s_pre_ec_mid = u->pre_ec_mid;
    g_ui.fe_fan = u->side;
    g_ui.fe_sel = u->sel;
    snprintf(g_ui.fe_loaded, sizeof(g_ui.fe_loaded), "%s", u->loaded);
    fill_xy_bufs();
    if (hw->fan_staged)
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "↶ undid %s fan edit (%d left · w write · r revert)",
                 fe_side_name(fe_side()), s_undo_n);
    else
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "↶ undid %s fan edit (back to clean state)",
                 fe_side_name(fe_side()));
    g_ui.pw_msg_fail = false;
    g_ui.pw_msg_ms = ut_mono_ms();
}

static void do_open_save_prompt(void)
{
    tin_set(&g_ui.fe_save_name,
            g_ui.fe_loaded[0] ? g_ui.fe_loaded : "my-fan");
    g_ui.fe_input = 3;
}

static void do_commit_save(void)
{
    if (!g_ui.fe_save_name.buf[0]) {
        g_ui.fe_input = 0;
        return;
    }
    char safe[FCURVE_NAME_MAX];
    profile_sanitize_name(g_ui.fe_save_name.buf, safe, sizeof(safe));
    if (fcurve_export(safe, g_ui.hw) == 0) {
        snprintf(g_ui.fe_loaded, sizeof(g_ui.fe_loaded), "%s", safe);
        panel_profiles_reload();
        for (int i = 0; i < g_ui.fc_n; i++) {
            if (!strcmp(g_ui.fcurves[i], safe)) {
                g_ui.fc_sel = i;
                break;
            }
        }
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "✓ fan curve '%s' saved (available in 4 Snapshots & m Presets)",
                 safe);
        g_ui.pw_msg_fail = false;
    } else {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "⚠ fan curve '%s': save FAILED", safe);
        g_ui.pw_msg_fail = true;
    }
    g_ui.pw_msg_ms = ut_mono_ms();
    g_ui.fe_input = 0;
}

static void plot_line(struct ncplane *n, int x0, int y0, int x1, int y1, uint64_t ch)
{
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    ncplane_set_channels(n, ch);
    for (;;) {
        if (x0 >= s_graph.x && x0 < s_graph.x + s_graph.w &&
            y0 >= s_graph.y && y0 < s_graph.y + s_graph.h)
            ncplane_putstr_yx(n, y0, x0, "·");
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void editor_fan_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    hw_state_t *hw = g_ui.hw;
    int side = fe_side();
    bool on = cur_fan_on();
    const fan_curve_t *fref = cur_factory_curve();
    bool ec_active = !on && !hw->fan_staged && fref != NULL;
    const fan_curve_t *fc = ec_active ? fref : cur_curve();
    const fan_curve_t *ghost = NULL;
    if (on && fref && !fan_curves_equal(fref, fc))
        ghost = fref;
    else if (ec_active && cur_curve()->n > 0 && !fan_curves_equal(cur_curve(), fref))
        ghost = cur_curve();

    if (fc->n > 0) {
        if (g_ui.fe_sel >= fc->n)
            g_ui.fe_sel = fc->n - 1;
        if (g_ui.fe_sel < 0)
            g_ui.fe_sel = 0;
        if (!g_ui.fe_x.buf[0] && g_ui.fe_input == 0)
            fill_xy_bufs();
    } else {
        g_ui.fe_sel = -1;
    }

    int x = r->x;
    int w = r->w;
    if (w < 16 || r->h < 8)
        return;

    /* Control row — on 2-fan laptops, exact same 8 buttons & coordinates */
    int cy = r->y;
    ui_btndef_t ctl[9];
    int nctl = 0;
    ctl[nctl++] = (ui_btndef_t){ " CPU ", side == 0, TGT(TGT_PANEL_WORKSPACE, ACT_FE_CPU) };
    ctl[nctl++] = (ui_btndef_t){ " GPU ", side == 1, TGT(TGT_PANEL_WORKSPACE, ACT_FE_GPU) };
    if (hw->has_fan_mid)
        ctl[nctl++] = (ui_btndef_t){ " MID ", side == 2, TGT(TGT_PANEL_WORKSPACE, ACT_FE_MID) };
    ctl[nctl++] = (ui_btndef_t){ " + ",        false,            TGT(TGT_PANEL_WORKSPACE, ACT_FE_ADD) };
    ctl[nctl++] = (ui_btndef_t){ " - ",        false,            TGT(TGT_PANEL_WORKSPACE, ACT_FE_DEL) };
    ctl[nctl++] = (ui_btndef_t){ " Write ",    hw->fan_staged,   TGT(TGT_PANEL_WORKSPACE, ACT_FE_WRITE) };
    ctl[nctl++] = (ui_btndef_t){ on ? " Custom ON " : " Custom OFF ", on, TGT(TGT_PANEL_WORKSPACE, ACT_FE_TOGGLE) };
    ctl[nctl++] = (ui_btndef_t){ " Revert ",   false,            TGT(TGT_PANEL_WORKSPACE, ACT_FE_REVERT) };
    ctl[nctl++] = (ui_btndef_t){ " Save (s) ", g_ui.fe_input == 3, TGT(TGT_PANEL_WORKSPACE, ACT_FE_SAVE_BTN) };
    int next_x = ui_btn_row(n, cy, x, w, ctl, nctl);
    {
        char live[160];
        int ltemp = cur_fan_live_temp(hw, side);
        int lrpm  = (side == 2) ? hw->rpm_mid : (side == 1 ? hw->rpm_gpu : hw->rpm_cpu);
        char ts[16], rs[16], tgt[20] = "", tag[44] = "";
        if (ltemp < 0) snprintf(ts, sizeof(ts), "--");
        else           snprintf(ts, sizeof(ts), "%d°C", ltemp);
        if (lrpm < 0)  snprintf(rs, sizeof(rs), "--");
        else           snprintf(rs, sizeof(rs), "%d rpm", lrpm);
        if ((on || ec_active) && ltemp > 0 && fc->n > 0) {
            int ep = fan_eval_pwm(fc, ltemp);
            if (ep >= 0)
                snprintf(tgt, sizeof(tgt), " · %d%%", fan_pwm_to_pct(ep));
        }
        if (ec_active)
            snprintf(tag, sizeof(tag), "[EC Auto · %s] · ", hw_profile_name(hw->profile));
        else if (!on)
            snprintf(tag, sizeof(tag), "[inactive · b read EC] · ");
        else if (g_ui.fe_loaded[0])
            snprintf(tag, sizeof(tag), "[%.20s] · ", g_ui.fe_loaded);
        snprintf(live, sizeof(live), "%slive %s · %s%s", tag, ts, rs, tgt);
        int lw = ut_cells(live);
        if (x + w - lw > next_x + 2)
            ui_putln(n, x + w - lw, cy, lw + 1, live,
                     ec_active ? pal->ok : (!on ? pal->warn : pal->muted), false);
    }

    /* Row r->y + 1: honest active-curve banner + ghost legend */
    {
        char banner[160];
        uint32_t bcol;
        bool bbold = false;
        const char *prof = hw_profile_name(hw->profile);
        if (g_ui.fe_copy_arm == side) {
            const char *dst = !hw->has_fan_mid
                                  ? (side == 0 ? "GPU" : "CPU")
                              : side == 0 ? "GPU & MID"
                              : side == 1 ? "CPU & MID"
                                          : "CPU & GPU";
            snprintf(banner, sizeof(banner),
                     "COPY ARMED: press y again to copy %s → %s · any other key / Esc cancels",
                     fe_side_name(side), dst);
            bcol = pal->warn;
            bbold = true;
        } else if (ec_active) {
            if (ghost)
                snprintf(banner, sizeof(banner),
                         "ACTIVE: BIOS EC Factory (%s · auto)  ·  ○ dimmed: saved Custom (o restore · b refresh)",
                         prof);
            else
                snprintf(banner, sizeof(banner),
                         "ACTIVE: BIOS EC Factory (%s · auto)  ·  drag/edit to customize · b refresh EC",
                         prof);
            bcol = pal->ok;
            bbold = true;
        } else if (!on) {
            if (side > 0 && hw->fan_cpu_on) {
                snprintf(banner, sizeof(banner),
                         "EC LINKED: CPU custom ON overrides %s · press o to sync all fans",
                         fe_side_name(side));
            } else {
                snprintf(banner, sizeof(banner),
                         "EC AUTO (%s) — showing inactive buffer · press b to read active BIOS curve",
                         prof);
            }
            bcol = pal->warn;
            bbold = true;
        } else if (side > 0 && !hw->fan_cpu_on) {
            snprintf(banner, sizeof(banner),
                     "EC AUTO: CPU custom OFF keeps all fans on auto · press o to enable all");
            bcol = pal->warn;
            bbold = true;
        } else if (hw->fan_staged) {
            if (ghost)
                snprintf(banner, sizeof(banner),
                         "STAGED: Custom (%s · %s) · w write · r revert  ·  ○ dimmed: BIOS EC ref",
                         fe_side_name(side), prof);
            else
                snprintf(banner, sizeof(banner),
                         "STAGED: Custom (%s · %s) · w write · r revert",
                         fe_side_name(side), prof);
            bcol = pal->warn;
        } else {
            if (ghost)
                snprintf(banner, sizeof(banner),
                         "ACTIVE: Custom (%s · %s)  ·  ○ dimmed: BIOS EC factory ref",
                         fe_side_name(side), prof);
            else
                snprintf(banner, sizeof(banner),
                         "ACTIVE: Custom (%s · %s)  ·  b caches BIOS EC ref",
                         fe_side_name(side), prof);
            bcol = pal->accent;
        }
        ui_putln(n, x, r->y + 1, w, banner, bcol, bbold);
    }

    /* Graph area */
    s_graph.x = r->x + 5;
    s_graph.y = r->y + 2;
    s_graph.w = r->w - 7;
    s_graph.h = r->h - 7;
    if (s_graph.w < 10)
        s_graph.w = 10;
    if (s_graph.h < 4)
        s_graph.h = 4;

    uint64_t ch_ax = ui_ch(pal->border, false);
    uint64_t ch_ln = ui_ch(on ? pal->accent2 : (ec_active ? pal->ok : pal->muted), false);
    uint64_t ch_pt = ui_ch(on ? pal->accent  : (ec_active ? pal->ok : pal->muted), false);
    uint64_t ch_lb = ui_ch(pal->muted, false);

    /* Axes */
    ncplane_set_channels(n, ch_ax);
    for (int yy = 0; yy < s_graph.h; yy++)
        ncplane_putstr_yx(n, s_graph.y + yy, s_graph.x - 1, "│");
    ncplane_putstr_yx(n, s_graph.y + s_graph.h, s_graph.x - 1, "└");
    for (int xx = 0; xx < s_graph.w; xx++)
        ncplane_putstr(n, "─");

    ncplane_set_channels(n, ch_lb);
    ncplane_putstr_yx(n, s_graph.y, s_graph.x - 5, "100%");
    if (s_graph.h >= 7 && !g_ui.fe_grid)
        ncplane_putstr_yx(n, s_graph.y + s_graph.h / 2, s_graph.x - 5, " 50%");
    ncplane_putstr_yx(n, s_graph.y + s_graph.h - 1, s_graph.x - 5, "  0%");
    ncplane_putstr_yx(n, s_graph.y + s_graph.h, s_graph.x, "20°C");
    {
        char lb[16];
        snprintf(lb, sizeof(lb), "%d°", FAN_TMAX);
        ncplane_putstr_yx(n, s_graph.y + s_graph.h, s_graph.x + s_graph.w - 4, lb);
    }

    /* Value guides ('i') */
    if (g_ui.fe_grid) {
        static const int G_PWM[] = { 64, 128, 192 };
        ncplane_set_channels(n, ch_ax);
        for (int t = 30; t <= 100; t += 10) {
            int gx = s_graph.x + (t - FAN_TMIN) * (s_graph.w - 1) /
                     (FAN_TMAX - FAN_TMIN);
            for (int yy = 0; yy < s_graph.h; yy++)
                ncplane_putstr_yx(n, s_graph.y + yy, gx, "·");
        }
        for (size_t i = 0; i < sizeof(G_PWM) / sizeof(G_PWM[0]); i++) {
            int gy = s_graph.y + s_graph.h - 1 -
                     G_PWM[i] * (s_graph.h - 1) / 255;
            for (int xx = 0; xx < s_graph.w; xx++)
                ncplane_putstr_yx(n, gy, s_graph.x + xx, "·");
        }
        ncplane_set_channels(n, ch_lb);
        char lb[16];
        for (int t = 40; t <= 100; t += 20) {
            int gx = s_graph.x + (t - FAN_TMIN) * (s_graph.w - 1) /
                     (FAN_TMAX - FAN_TMIN);
            snprintf(lb, sizeof(lb), "%d", t);
            ncplane_putstr_yx(n, s_graph.y + s_graph.h, gx, lb);
        }
        for (size_t i = 0; i < sizeof(G_PWM) / sizeof(G_PWM[0]); i++) {
            int gy = s_graph.y + s_graph.h - 1 -
                     G_PWM[i] * (s_graph.h - 1) / 255;
            snprintf(lb, sizeof(lb), "%d", G_PWM[i]);
            ncplane_putstr_yx(n, gy, s_graph.x - 4, lb);
        }
    }

    /* Live temp marker on X-axis */
    {
        int live_t = cur_fan_live_temp(hw, side);
        if (live_t > 0) {
            int lx = s_graph.x +
                     (ut_clamp_i(live_t, FAN_TMIN, FAN_TMAX) - FAN_TMIN) *
                     (s_graph.w - 1) / (FAN_TMAX - FAN_TMIN);
            ncplane_set_channels(n, ui_ch(pal->warn, false));
            ncplane_putstr_yx(n, s_graph.y + s_graph.h, lx, "▲");
        }
    }

    /* Thermal safety floor guide (>70 °C) when Safe mode is ON */
    if (g_prefs.fan_safety_floor && s_graph.w > 4 && s_graph.h > 2) {
        ncplane_set_channels(n, ui_ch(pal->border, false));
        for (int xx = 0; xx < s_graph.w; xx++) {
            int gt = FAN_TMIN + xx * (FAN_TMAX - FAN_TMIN) / (s_graph.w - 1);
            int fp = fan_safe_min_pwm(gt);
            if (fp > 0) {
                int gy = s_graph.y + s_graph.h - 1 - fp * (s_graph.h - 1) / 255;
                ncplane_putstr_yx(n, gy, s_graph.x + xx, "_");
            }
        }
    }

    /* Ghost reference curve (drawn underneath active curve for comparison) */
    if (ghost && ghost->n > 0) {
        uint64_t ch_gln = ui_ch(pal->border, false);
        uint64_t ch_gpt = ui_ch(pal->muted, false);
        for (int i = 0; i + 1 < ghost->n; i++)
            plot_line(n, px(ghost, i), py(ghost, i),
                      px(ghost, i + 1), py(ghost, i + 1), ch_gln);
        ncplane_set_channels(n, ch_gpt);
        for (int i = 0; i < ghost->n; i++)
            ncplane_putstr_yx(n, py(ghost, i), px(ghost, i), "○");
    }

    /* Polyline + points */
    for (int i = 0; i + 1 < fc->n; i++)
        plot_line(n, px(fc, i), py(fc, i), px(fc, i + 1), py(fc, i + 1), ch_ln);
    ncplane_set_styles(n, NCSTYLE_BOLD);
    for (int i = 0; i < fc->n; i++) {
        bool hl = (s_drag_mode == FE_DRAG_ALL) ||
                  (s_drag_mode == FE_DRAG_POINT && i == g_ui.fe_sel) ||
                  g_ui.fe_all_mode;
        ncplane_set_channels(n, hl ? ui_ch(pal->warn, false) : ch_pt);
        ncplane_putstr_yx(n, py(fc, i), px(fc, i),
                          i == g_ui.fe_sel ? "◆" : "●");
    }
    ncplane_set_styles(n, NCSTYLE_NONE);

    /* Point chips under the graph (keeps "1:40°,80" prefix for smoke regex) */
    int chy = r->y + r->h - 3;
    int stride = w >= 84 ? 20 : 14;
    for (int i = 0; i < fc->n; i++) {
        char chip[28];
        if (w >= 84)
            snprintf(chip, sizeof(chip), " %d:%d°,%d(%d%%) ",
                     i + 1, fc->temp_c[i], fc->pwm[i], fan_pwm_to_pct(fc->pwm[i]));
        else
            snprintf(chip, sizeof(chip), " %d:%d°,%d ",
                     i + 1, fc->temp_c[i], fc->pwm[i]);
        int cx = x + (i % 4) * stride;
        int cyy = chy + i / 4;
        if (cyy < r->y + r->h - 1 && cx + ut_cells(chip) <= x + w) {
            ui_btn(n, cx, cyy, chip, i == g_ui.fe_sel, false,
                   TGT(TGT_PANEL_WORKSPACE, ACT_FE_NODE_BASE + i));
        }
    }

    /* Bottom row: inline save prompt OR X/Y input + selected point summary */
    int iy = r->y + r->h - 1;
    if (g_ui.fe_input == 3) {
        char disp[72], line[160];
        tin_format(&g_ui.fe_save_name, disp, sizeof(disp), true);
        snprintf(line, sizeof(line),
                 "save fan curve (%s): %s   (Enter save · Esc cancel)",
                 hw->has_fan_mid ? "CPU+GPU+MID" : "CPU+GPU", disp);
        ui_putln(n, x, iy, w, line, pal->accent, true);
        return;
    }

    char xd[12], yd[12], tb[28], pb[28];
    tin_format(&g_ui.fe_x, xd, sizeof(xd), g_ui.fe_input == 1);
    tin_format(&g_ui.fe_y, yd, sizeof(yd), g_ui.fe_input == 2);
    snprintf(tb, sizeof(tb), " T[%s°] ", xd);
    snprintf(pb, sizeof(pb), " P[%s] ", yd);
    const ui_btndef_t xy[] = {
        { tb,    g_ui.fe_input == 1, TGT(TGT_PANEL_WORKSPACE, ACT_FE_T_FIELD) },
        { pb,    g_ui.fe_input == 2, TGT(TGT_PANEL_WORKSPACE, ACT_FE_P_FIELD) },
        { " Set ", false,            TGT(TGT_PANEL_WORKSPACE, ACT_FE_SET) },
        { g_ui.fe_all_mode ? " All: ON (v) " : " All: OFF (v) ",
          g_ui.fe_all_mode, TGT(TGT_PANEL_WORKSPACE, ACT_FE_ALL_MODE) },
        { g_prefs.fan_safety_floor ? " Safe: ON (f) " : " Safe: OFF (f) ",
          g_prefs.fan_safety_floor, TGT(TGT_PANEL_WORKSPACE, ACT_FE_SAFE_MODE) },
        { " Presets (m) ", g_ui.fe_presets_overlay, TGT(TGT_PANEL_WORKSPACE, ACT_FE_PRESETS_BTN) },
        { fref ? " EC (b) " : " Read EC (b) ",
          (!on && !fref), TGT(TGT_PANEL_WORKSPACE, ACT_FE_READ_EC) },
    };
    int end_x = ui_btn_row(n, iy, x, w, xy, 7);
    if (fc->n > 0 && g_ui.fe_sel >= 0 && g_ui.fe_sel < fc->n) {
        char info[96];
        int st = fc->temp_c[g_ui.fe_sel], sp = fc->pwm[g_ui.fe_sel];
        const char *state_tag = "";
        uint32_t icol = pal->text;
        if (ec_active) {
            state_tag = " · EC Auto";
            icol = pal->ok;
        } else if (!on) {
            if (side > 0 && hw->fan_cpu_on)
                state_tag = " · EC custom (CPU on)";
            else
                state_tag = " · inactive (b read EC)";
            icol = pal->warn;
        } else if (side > 0 && !hw->fan_cpu_on) {
            state_tag = " · EC auto (CPU off!)";
            icol = pal->warn;
        }
        snprintf(info, sizeof(info), "Pt %d/%d: %d°C → %d%% (%d/255)%s",
                 g_ui.fe_sel + 1, fc->n, st, fan_pwm_to_pct(sp), sp, state_tag);
        int iw = ut_cells(info);
        if (x + w - iw > end_x + 2)
            ui_putln(n, x + w - iw, iy, iw + 1, info, icol, false);
    }
}

/* ---- input -------------------------------------------------------------- */

static void apply_xy(void)
{
    if (g_ui.fe_sel < 0)
        return;
    fe_undo_t snap;
    fe_undo_capture(&snap);
    seed_custom_from_ec_if_viewing();
    fan_curve_t *fc = cur_curve();
    int t = atoi(g_ui.fe_x.buf);
    int p = parse_pwm_str(g_ui.fe_y.buf);
    bool safe_clamped = false;
    if (g_prefs.fan_safety_floor) {
        int fl = fan_safe_min_pwm(t);
        if (p < fl) {
            p = fl;
            safe_clamped = true;
        }
    }
    g_ui.fe_sel = fan_set_point(fc, g_ui.fe_sel, t, p);
    if (apply_safe_if_on(fc))
        safe_clamped = true;
    fe_undo_push(&snap);
    fill_xy_bufs();
    g_ui.fe_input = 0;
    s_typed_fresh = false;
    fan_touch_side(fe_side());
    if (safe_clamped && g_ui.fe_sel >= 0 && g_ui.fe_sel < fc->n) {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "staged %s pt %d → %d°C, %d%% (Safe floor min · f to disable)",
                 fe_side_name(fe_side()), g_ui.fe_sel + 1,
                 fc->temp_c[g_ui.fe_sel], fan_pwm_to_pct(fc->pwm[g_ui.fe_sel]));
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
    }
    ut_log("fan pt %d set (%d°C, %d%%)%s",
           g_ui.fe_sel + 1, fc->temp_c[g_ui.fe_sel],
           fan_pwm_to_pct(fc->pwm[g_ui.fe_sel]),
           safe_clamped ? " [safe floor]" : "");
}

static const char *fe_copy_target_label(int side, bool has_mid)
{
    if (!has_mid)
        return side == 0 ? "GPU" : "CPU";
    return side == 0 ? "GPU & MID" : (side == 1 ? "CPU & MID" : "CPU & GPU");
}

static void do_copy_curve_to_other(void)
{
    int side = fe_side();
    hw_state_t *hw = g_ui.hw;
    const fan_curve_t *src_view = disp_curve();
    if (!src_view || src_view->n < 1)
        return;

    const char *dst = fe_copy_target_label(side, hw->has_fan_mid);
    if (g_ui.fe_copy_arm != side) {
        g_ui.fe_copy_arm = side;
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "copy %s curve → %s? press y again to confirm (Esc cancels)",
                 fe_side_name(side), dst);
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        return;
    }

    g_ui.fe_copy_arm = -1;
    fan_curve_t copy = *src_view;
    fe_undo_t snap;
    fe_undo_capture(&snap);
    fe_undo_push(&snap);
    seed_custom_from_ec_if_viewing();

    if (side != 0)
        hw->fan_cpu = copy;
    if (side != 1)
        hw->fan_gpu = copy;
    if (hw->has_fan_mid && side != 2)
        hw->fan_mid = copy;
    hw->fan_cpu_on = true;
    hw->fan_gpu_on = true;
    if (hw->has_fan_mid)
        hw->fan_mid_on = true;
    hw->fan_custom_preserved = false;
    hw->fan_staged = true;
    g_ui.fe_loaded[0] = '\0';
    fill_xy_bufs();

    ut_log("copied %s fan curve → %s (staged · Ctrl+Z undo)",
           fe_side_name(side), dst);
    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
             "✓ copied %s curve → %s (w write · Ctrl+Z undo)",
             fe_side_name(side), dst);
    g_ui.pw_msg_fail = false;
    g_ui.pw_msg_ms = ut_mono_ms();
}

static void open_xy_field(int which)
{
    fill_xy_bufs();
    g_ui.fe_input = which;
    s_typed_fresh = true;
}

void editor_fan_key(uint32_t key)
{
    fan_curve_t *fc = NULL;

    if (g_ui.fe_input == 3) {
        if (key == NCKEY_ESC) {
            g_ui.fe_input = 0;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            do_commit_save();
            return;
        }
        tin_key(&g_ui.fe_save_name, key);
        return;
    }

    /* Typing fields swallow keys */
    if (g_ui.fe_input == 1 || g_ui.fe_input == 2) {
        tinput_t *t = g_ui.fe_input == 1 ? &g_ui.fe_x : &g_ui.fe_y;
        if (key == NCKEY_ESC) {
            g_ui.fe_input = 0;
            s_typed_fresh = false;
            fill_xy_bufs();
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            apply_xy();
            return;
        }
        if (key == '\t') {
            g_ui.fe_input = g_ui.fe_input == 1 ? 2 : 1;
            s_typed_fresh = true;
            return;
        }
        if ((key >= '0' && key <= '9') ||
            (g_ui.fe_input == 2 && key == '%')) {
            if (s_typed_fresh) {
                tin_clear(t);
                s_typed_fresh = false;
            }
            tin_key(t, key);
            return;
        }
        if (tin_is_edit_key(key)) {
            s_typed_fresh = false;
            tin_key(t, key);
            return;
        }
        g_ui.fe_input = 0;
        s_typed_fresh = false;
        fill_xy_bufs();
        return;
    }

    if (key != 'y' && key != 'Y')
        g_ui.fe_copy_arm = -1;

    switch (key) {
    case 'c':
    case 'C':
        g_ui.fe_fan = 0;
        fill_xy_bufs();
        break;
    case 'g':
    case 'G':
        g_ui.fe_fan = 1;
        fill_xy_bufs();
        break;
    case 'd':
    case 'D':
        if (g_ui.hw->has_fan_mid) {
            g_ui.fe_fan = 2;
            fill_xy_bufs();
        }
        break;
    case 'i':
    case 'I':
        g_ui.fe_grid = !g_ui.fe_grid;
        break;
    case 'm':
    case 'M':
        editor_fan_presets_open();
        break;
    case 's':
    case 'S':
        do_open_save_prompt();
        break;
    case 'r':
    case 'R':
        do_revert_ec();
        break;
    case 0x1a: /* Ctrl+Z */
        do_undo_edit();
        break;
    case 0x13: /* Ctrl+S */
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "use w to write curve to EC, or s to save a named curve");
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        break;

    case '+':
    case 'a':
    case 'A':
        /* Auto-place new point in the widest temperature gap with
         * linearly interpolated PWM (never duplicates selected point). */
        if (disp_curve()->n < FAN_POINTS) {
            fe_undo_t snap;
            fe_undo_capture(&snap);
            seed_custom_from_ec_if_viewing();
            fc = cur_curve();
            g_ui.fe_sel = fan_add_point(fc, -1, -1);
            fe_undo_push(&snap);
            fill_xy_bufs();
            fan_touch_side(fe_side());
        } else {
            ut_log("fan curve already has all %d hardware points", FAN_POINTS);
        }
        break;
    case '-':
    case 'x':
    case 'X':
        if (disp_curve()->n > 2) {
            fe_undo_t snap;
            fe_undo_capture(&snap);
            seed_custom_from_ec_if_viewing();
            fc = cur_curve();
            g_ui.fe_sel = fan_del_point(fc, g_ui.fe_sel);
            fe_undo_push(&snap);
            fill_xy_bufs();
            fan_touch_side(fe_side());
        } else {
            ut_log("fan curve requires at least 2 points");
        }
        break;
    case 'v':
    case 'V':
        do_toggle_all_mode();
        break;
    case 'f':
    case 'F':
        do_toggle_safe_mode();
        break;
    case 'b':
    case 'B':
        do_read_ec_factory();
        break;
    case 'w':
    case 'W':
        do_write_ec();
        break;
    case 'o':
    case 'O':
        do_toggle_custom();
        break;
    case 'y':
    case 'Y':
        do_copy_curve_to_other();
        break;
    case 'e':
    case 'E':
        open_xy_field(1);
        break;
    case 'p':
    case 'P':
        open_xy_field(2);
        break;
    case 'h':
    case NCKEY_LEFT:
        if (g_ui.fe_all_mode) {
            editor_fan_shift_all_step(-1, 0);
        } else if (g_ui.fe_sel >= 0) {
            const fan_curve_t *dfc = disp_curve();
            fan_curve_t next_c = *dfc;
            int nsel = fan_nudge_point(&next_c, g_ui.fe_sel, -1, 0);
            apply_safe_if_on(&next_c);
            if (!fan_curves_equal(dfc, &next_c)) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                fe_undo_push(&snap);
                seed_custom_from_ec_if_viewing();
                *cur_curve() = next_c;
                g_ui.fe_sel = nsel;
                fill_xy_bufs();
                fan_touch_side(fe_side());
            }
        }
        break;
    case 'l':
    case NCKEY_RIGHT:
        if (g_ui.fe_all_mode) {
            editor_fan_shift_all_step(1, 0);
        } else if (g_ui.fe_sel >= 0) {
            const fan_curve_t *dfc = disp_curve();
            fan_curve_t next_c = *dfc;
            int nsel = fan_nudge_point(&next_c, g_ui.fe_sel, 1, 0);
            apply_safe_if_on(&next_c);
            if (!fan_curves_equal(dfc, &next_c)) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                fe_undo_push(&snap);
                seed_custom_from_ec_if_viewing();
                *cur_curve() = next_c;
                g_ui.fe_sel = nsel;
                fill_xy_bufs();
                fan_touch_side(fe_side());
            }
        }
        break;
    case 'j':
    case NCKEY_DOWN:
        if (g_ui.fe_all_mode) {
            editor_fan_shift_all_step(0, -5);
        } else if (g_ui.fe_sel >= 0) {
            const fan_curve_t *dfc = disp_curve();
            fan_curve_t next_c = *dfc;
            int nsel = fan_nudge_point(&next_c, g_ui.fe_sel, 0, -5);
            bool clamped = apply_safe_if_on(&next_c);
            if (!fan_curves_equal(dfc, &next_c)) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                fe_undo_push(&snap);
                seed_custom_from_ec_if_viewing();
                *cur_curve() = next_c;
                g_ui.fe_sel = nsel;
                fill_xy_bufs();
                fan_touch_side(fe_side());
            } else if (clamped) {
                fill_xy_bufs();
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "Safe floor active (>70°C thermal min · press f to disable)");
                g_ui.pw_msg_fail = false;
                g_ui.pw_msg_ms = ut_mono_ms();
            }
        }
        break;
    case 'J':
        if (g_ui.fe_all_mode) {
            editor_fan_shift_all_step(0, -13);
        } else if (g_ui.fe_sel >= 0) {
            const fan_curve_t *dfc = disp_curve();
            fan_curve_t next_c = *dfc;
            int nsel = fan_nudge_point(&next_c, g_ui.fe_sel, 0, -13);
            bool clamped = apply_safe_if_on(&next_c);
            if (!fan_curves_equal(dfc, &next_c)) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                fe_undo_push(&snap);
                seed_custom_from_ec_if_viewing();
                *cur_curve() = next_c;
                g_ui.fe_sel = nsel;
                fill_xy_bufs();
                fan_touch_side(fe_side());
            } else if (clamped) {
                fill_xy_bufs();
                snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                         "Safe floor active (>70°C thermal min · press f to disable)");
                g_ui.pw_msg_fail = false;
                g_ui.pw_msg_ms = ut_mono_ms();
            }
        }
        break;
    case 'k':
    case NCKEY_UP:
        if (g_ui.fe_all_mode) {
            editor_fan_shift_all_step(0, 5);
        } else if (g_ui.fe_sel >= 0) {
            const fan_curve_t *dfc = disp_curve();
            fan_curve_t next_c = *dfc;
            int nsel = fan_nudge_point(&next_c, g_ui.fe_sel, 0, 5);
            apply_safe_if_on(&next_c);
            if (!fan_curves_equal(dfc, &next_c)) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                fe_undo_push(&snap);
                seed_custom_from_ec_if_viewing();
                *cur_curve() = next_c;
                g_ui.fe_sel = nsel;
                fill_xy_bufs();
                fan_touch_side(fe_side());
            }
        }
        break;
    case 'K':
        if (g_ui.fe_all_mode) {
            editor_fan_shift_all_step(0, 13);
        } else if (g_ui.fe_sel >= 0) {
            const fan_curve_t *dfc = disp_curve();
            fan_curve_t next_c = *dfc;
            int nsel = fan_nudge_point(&next_c, g_ui.fe_sel, 0, 13);
            apply_safe_if_on(&next_c);
            if (!fan_curves_equal(dfc, &next_c)) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                fe_undo_push(&snap);
                seed_custom_from_ec_if_viewing();
                *cur_curve() = next_c;
                g_ui.fe_sel = nsel;
                fill_xy_bufs();
                fan_touch_side(fe_side());
            }
        }
        break;
    case NCKEY_PGUP:
        editor_fan_shift_all_step(0, 13);
        break;
    case NCKEY_PGDOWN:
        editor_fan_shift_all_step(0, -13);
        break;
    case NCKEY_ENTER:
    case '\r':
    case '\n':
    case ' ':
        apply_xy();
        break;
    case '<':
        if (g_ui.fe_sel > 0)
            g_ui.fe_sel--;
        fill_xy_bufs();
        break;
    case '>':
        if (g_ui.fe_sel + 1 < disp_curve()->n)
            g_ui.fe_sel++;
        fill_xy_bufs();
        break;
    default:
        break;
    }
}

void editor_fan_act(int id, int mx, int my)
{
    fan_curve_t *fc = NULL;
    g_ui.fe_copy_arm = -1;

    if (id >= ACT_FE_BASE && id < ACT_FE_END) {
        if (id != ACT_FE_T_FIELD && id != ACT_FE_P_FIELD &&
            id != ACT_FE_SET && id != ACT_FE_SAVE_BTN)
            g_ui.fe_input = 0;
        switch (id) {
        case ACT_FE_CPU:
            g_ui.fe_fan = 0;
            fill_xy_bufs();
            return;
        case ACT_FE_GPU:
            g_ui.fe_fan = 1;
            fill_xy_bufs();
            return;
        case ACT_FE_MID:
            if (g_ui.hw->has_fan_mid) {
                g_ui.fe_fan = 2;
                fill_xy_bufs();
            }
            return;
        case ACT_FE_ADD:
            if (disp_curve()->n < FAN_POINTS) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                seed_custom_from_ec_if_viewing();
                fc = cur_curve();
                g_ui.fe_sel = fan_add_point(fc, -1, -1);
                fe_undo_push(&snap);
                fill_xy_bufs();
                fan_touch_side(fe_side());
            }
            return;
        case ACT_FE_DEL:
            if (disp_curve()->n > 2) {
                fe_undo_t snap;
                fe_undo_capture(&snap);
                seed_custom_from_ec_if_viewing();
                fc = cur_curve();
                g_ui.fe_sel = fan_del_point(fc, g_ui.fe_sel);
                fe_undo_push(&snap);
                fill_xy_bufs();
                fan_touch_side(fe_side());
            }
            return;
        case ACT_FE_WRITE:
            do_write_ec();
            return;
        case ACT_FE_REVERT:
            do_revert_ec();
            return;
        case ACT_FE_SAVE_BTN:
            do_open_save_prompt();
            return;
        case ACT_FE_ALL_MODE:
            do_toggle_all_mode();
            return;
        case ACT_FE_SAFE_MODE:
            do_toggle_safe_mode();
            return;
        case ACT_FE_READ_EC:
            do_read_ec_factory();
            return;
        case ACT_FE_TOGGLE:
            do_toggle_custom();
            return;
        case ACT_FE_T_FIELD:
            open_xy_field(1);
            return;
        case ACT_FE_P_FIELD:
            open_xy_field(2);
            return;
        case ACT_FE_SET:
            apply_xy();
            return;
        case ACT_FE_PRESETS_BTN:
            editor_fan_presets_open();
            return;
        default:
            if (id >= ACT_FE_PRESET_BASE && id < ACT_FE_PRESET_BASE + 4) {
                if (atomic_load(&g_ui.apply_busy))
                    return;
                g_ui.fe_op_arg = id - ACT_FE_PRESET_BASE;
                editor_fan_drag_end();
                ui_spawn_apply(APPLY_FAN_PRESET, "fan preset", "");
                return;
            }
            if (id >= ACT_FE_NODE_BASE && id < ACT_FE_NODE_BASE + FAN_POINTS) {
                int i = id - ACT_FE_NODE_BASE;
                if (i < disp_curve()->n) {
                    g_ui.fe_sel = i;
                    fill_xy_bufs();
                }
                return;
            }
            return;
        }
    }

    /* Graph click (legacy entry point, e.g. non-drag dispatch) */
    editor_fan_graph_press(mx, my, false, NCKEY_BUTTON1);
    editor_fan_drag_end();
}

static int find_near_point(const fan_curve_t *fc, int rx, int ry)
{
    int near = -1, nd = 99;
    for (int i = 0; i < fc->n; i++) {
        int dx = px(fc, i) - s_graph.x - rx;
        int dy = py(fc, i) - s_graph.y - ry;
        int d = dx * dx + dy * dy;
        if (d < nd) {
            nd = d;
            near = i;
        }
    }
    return (near >= 0 && nd <= 4) ? near : -1;
}

void editor_fan_graph_press(int rx, int ry, bool shift_all, uint32_t btn)
{
    const fan_curve_t *dfc = disp_curve();
    if (s_graph.w <= 0 || s_graph.h <= 0)
        return;
    g_ui.fe_copy_arm = -1;
    g_ui.fe_input = 0;
    s_typed_fresh = false;
    rx = ut_clamp_i(rx, 0, s_graph.w - 1);
    ry = ut_clamp_i(ry, 0, s_graph.h - 1);

    int t, p;
    cell_to_xy(rx, ry, &t, &p);
    fe_undo_capture(&s_drag_undo_snap);
    s_drag_undo_pushed = false;

    if (shift_all) {
        if (dfc->n < 1)
            return;
        s_drag_mode = FE_DRAG_ALL;
        s_drag_btn = btn;
        s_drag_last_rx = rx;
        s_drag_last_ry = ry;
        s_drag_t0 = t;
        s_drag_p0 = p;
        s_drag_base = *dfc;
        return;
    }

    int near = find_near_point(dfc, rx, ry);
    if (near >= 0) {
        if (g_ui.fe_sel == near) {
            if (g_prefs.fan_safety_floor) {
                int fl = fan_safe_min_pwm(t);
                if (p < fl)
                    p = fl;
            }
            if (dfc->temp_c[near] != t || dfc->pwm[near] != p) {
                fe_undo_push(&s_drag_undo_snap);
                s_drag_undo_pushed = true;
                seed_custom_from_ec_if_viewing();
                fan_curve_t *fc = cur_curve();
                g_ui.fe_sel = fan_set_point(fc, near, t, p);
                apply_safe_if_on(fc);
                fan_touch_side(fe_side());
            }
        } else {
            g_ui.fe_sel = near;
        }
    } else if (dfc->n < FAN_POINTS) {
        if (g_prefs.fan_safety_floor) {
            int fl = fan_safe_min_pwm(t);
            if (p < fl)
                p = fl;
        }
        fe_undo_push(&s_drag_undo_snap);
        s_drag_undo_pushed = true;
        seed_custom_from_ec_if_viewing();
        fan_curve_t *fc = cur_curve();
        g_ui.fe_sel = fan_add_point(fc, t, p);
        apply_safe_if_on(fc);
        fan_touch_side(fe_side());
    } else {
        if (g_prefs.fan_safety_floor) {
            int fl = fan_safe_min_pwm(t);
            if (p < fl)
                p = fl;
        }
        fe_undo_push(&s_drag_undo_snap);
        s_drag_undo_pushed = true;
        seed_custom_from_ec_if_viewing();
        fan_curve_t *fc = cur_curve();
        g_ui.fe_sel = fan_set_point(fc, g_ui.fe_sel, t, p);
        apply_safe_if_on(fc);
        fan_touch_side(fe_side());
    }
    fill_xy_bufs();
    s_drag_mode = FE_DRAG_POINT;
    s_drag_btn = btn;
    s_drag_last_rx = rx;
    s_drag_last_ry = ry;
}

void editor_fan_drag_move(int rx, int ry)
{
    if (s_drag_mode == FE_DRAG_NONE || s_graph.w <= 0 || s_graph.h <= 0)
        return;
    const fan_curve_t *dfc = disp_curve();
    if (dfc->n < 1)
        return;
    rx = ut_clamp_i(rx, 0, s_graph.w - 1);
    ry = ut_clamp_i(ry, 0, s_graph.h - 1);
    if (rx == s_drag_last_rx && ry == s_drag_last_ry)
        return;
    s_drag_last_rx = rx;
    s_drag_last_ry = ry;

    int t, p;
    cell_to_xy(rx, ry, &t, &p);

    if (s_drag_mode == FE_DRAG_ALL) {
        int dt = t - s_drag_t0;
        int dp = p - s_drag_p0;
        fan_curve_t next_c;
        fan_shift_from(&next_c, &s_drag_base, dt, dp);
        apply_safe_if_on(&next_c);
        if (!fan_curves_equal(dfc, &next_c)) {
            if (!s_drag_undo_pushed) {
                fe_undo_push(&s_drag_undo_snap);
                s_drag_undo_pushed = true;
            }
            seed_custom_from_ec_if_viewing();
            fan_curve_t *fc = cur_curve();
            *fc = next_c;
            fill_xy_bufs();
            fan_touch_side_all(fe_side(), dt, dp);
        }
        return;
    }

    if (g_ui.fe_sel >= 0 && g_ui.fe_sel < dfc->n) {
        if (g_prefs.fan_safety_floor) {
            int fl = fan_safe_min_pwm(t);
            if (p < fl)
                p = fl;
        }
        fan_curve_t next_c = *dfc;
        int new_sel = fan_set_point(&next_c, g_ui.fe_sel, t, p);
        apply_safe_if_on(&next_c);
        if (!fan_curves_equal(dfc, &next_c)) {
            if (!s_drag_undo_pushed) {
                fe_undo_push(&s_drag_undo_snap);
                s_drag_undo_pushed = true;
            }
            seed_custom_from_ec_if_viewing();
            fan_curve_t *fc = cur_curve();
            *fc = next_c;
            g_ui.fe_sel = new_sel;
            fill_xy_bufs();
            fan_touch_side(fe_side());
        }
    }
}

void editor_fan_shift_all_step(int dtemp, int dpwm)
{
    const fan_curve_t *dfc = disp_curve();
    if (dfc->n < 1 || (dtemp == 0 && dpwm == 0))
        return;
    fan_curve_t next_c = *dfc;
    bool moved = fan_shift_all(&next_c, dtemp, dpwm);
    bool clamped = apply_safe_if_on(&next_c);
    if (!fan_curves_equal(dfc, &next_c)) {
        fe_undo_t snap;
        fe_undo_capture(&snap);
        fe_undo_push(&snap);
        seed_custom_from_ec_if_viewing();
        *cur_curve() = next_c;
        fill_xy_bufs();
        fan_touch_side_all(fe_side(), dtemp, dpwm);
    } else {
        if (clamped && moved)
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "Safe floor active (>70°C thermal min · press f to disable)");
        else if (dtemp != 0 && dpwm == 0)
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "%s curve already at %d°C limit (%d°–%d°C)",
                     fe_side_name(fe_side()),
                     dtemp > 0 ? FAN_TMAX : FAN_TMIN, FAN_TMIN, FAN_TMAX);
        else
            snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                     "%s curve already at %s limit (0%%–100%%)",
                     fe_side_name(fe_side()),
                     dpwm > 0 ? "100% ceiling" : "0% floor");
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
    }
}

void editor_fan_scroll(int mx, int my, int dir, bool shift_all)
{
    const fan_curve_t *dfc = disp_curve();
    if (dfc->n < 1 || dir == 0)
        return;
    int step = dir > 0 ? 5 : -5; /* ~2% PWM per wheel notch */

    if (shift_all) {
        editor_fan_shift_all_step(0, step);
        return;
    }

    /* Hovering a point chip or graph node targets that point directly */
    int hit = tgt_find(mx, my);
    if (((hit >> 24) & 0x7f) == TGT_PANEL_WORKSPACE) {
        int id = hit & TGT_ID_MASK;
        if (id >= ACT_FE_NODE_BASE && id < ACT_FE_NODE_BASE + dfc->n)
            g_ui.fe_sel = id - ACT_FE_NODE_BASE;
    } else if (s_graph.w > 0 && s_graph.h > 0 &&
               mx >= s_graph.x && mx < s_graph.x + s_graph.w &&
               my >= s_graph.y && my < s_graph.y + s_graph.h) {
        int near = find_near_point(dfc, mx - s_graph.x, my - s_graph.y);
        if (near >= 0)
            g_ui.fe_sel = near;
    }

    if (g_ui.fe_sel < 0 || g_ui.fe_sel >= dfc->n)
        g_ui.fe_sel = 0;
    fan_curve_t next_c = *dfc;
    int new_sel = fan_nudge_point(&next_c, g_ui.fe_sel, 0, step);
    bool clamped = apply_safe_if_on(&next_c);
    if (!fan_curves_equal(dfc, &next_c)) {
        fe_undo_t snap;
        fe_undo_capture(&snap);
        fe_undo_push(&snap);
        seed_custom_from_ec_if_viewing();
        *cur_curve() = next_c;
        g_ui.fe_sel = new_sel;
        fill_xy_bufs();
        fan_touch_side(fe_side());
    } else if (clamped) {
        fill_xy_bufs();
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "Safe floor active (>70°C thermal min · press f to disable)");
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
    }
}

/* ---- fan presets & saved fan curves modal ('m') ------------------------- */

static const char *const s_preset_labels[4] = {
    "1: Quiet (Factory Ref)",
    "2: Balanced (Factory Ref)",
    "3: Performance (Factory Ref)",
    "4: Active (Live EC)",
};

static int s_pr_cached_sel = -1;
static fan_curve_t s_pr_cpu, s_pr_gpu, s_pr_mid;
static fan_preset_info_t s_pr_info;

static int pr_total_count(void)
{
    return 4 + (g_ui.fc_n > 0 ? g_ui.fc_n : 0);
}

void editor_fan_presets_open(void)
{
    panel_profiles_reload();
    g_ui.fe_presets_overlay = true;
    s_pr_cached_sel = -1;
    int tot = pr_total_count();
    if (g_ui.fe_pr_sel < 0 || g_ui.fe_pr_sel >= tot)
        g_ui.fe_pr_sel = 0;
    g_ui.fe_pr_top = 0;
    if (!g_ui.hw->has_fan_mid)
        g_ui.fe_pr_target_mid = false;
    if (!g_ui.fe_pr_target_cpu && !g_ui.fe_pr_target_gpu &&
        (!g_ui.hw->has_fan_mid || !g_ui.fe_pr_target_mid)) {
        g_ui.fe_pr_target_cpu = true;
        g_ui.fe_pr_target_gpu = true;
        g_ui.fe_pr_target_mid = g_ui.hw->has_fan_mid;
    }
}

static void apply_selected_preset(void)
{
    bool t_mid = g_ui.hw->has_fan_mid && g_ui.fe_pr_target_mid;
    if (!g_ui.fe_pr_target_cpu && !g_ui.fe_pr_target_gpu && !t_mid)
        return;

    int sel = g_ui.fe_pr_sel;
    if (sel >= 4 && sel - 4 < g_ui.fc_n) {
        int idx = sel - 4;
        const fcurve_meta_t *fm = panel_profiles_fcurve_meta(idx);
        if (!fm)
            return;
        fe_undo_t snap;
        fe_undo_capture(&snap);
        fe_undo_push(&snap);
        if (g_ui.fe_pr_target_cpu) {
            if (fm->has_cpu)
                g_ui.hw->fan_cpu = fm->cpu;
            g_ui.hw->fan_cpu_on = (fm->cpu_on != 0);
        }
        if (g_ui.fe_pr_target_gpu) {
            if (fm->has_gpu)
                g_ui.hw->fan_gpu = fm->gpu;
            g_ui.hw->fan_gpu_on = (fm->gpu_on != 0);
        }
        if (t_mid) {
            if (fm->has_mid)
                g_ui.hw->fan_mid = fm->mid;
            g_ui.hw->fan_mid_on = (fm->mid_on != 0);
        }
        if (g_ui.hw->fan_cpu_on || g_ui.hw->fan_gpu_on ||
            (g_ui.hw->has_fan_mid && g_ui.hw->fan_mid_on)) {
            g_ui.hw->fan_cpu_on = true;
            g_ui.hw->fan_gpu_on = true;
            if (g_ui.hw->has_fan_mid)
                g_ui.hw->fan_mid_on = true;
        }
        snprintf(g_ui.fe_loaded, sizeof(g_ui.fe_loaded), "%s", g_ui.fcurves[idx]);
        g_ui.hw->fan_custom_preserved = false;
        s_pre_ec_saved = false;
        g_ui.hw->fan_staged = true;
        fill_xy_bufs();
        g_ui.fe_presets_overlay = false;
        g_ui.pw_msg_ms = 0;
        ut_log("saved fan curve '%s' loaded into editor", g_ui.fcurves[idx]);
        return;
    }

    fan_curve_t c_cpu = {0}, c_gpu = {0}, c_mid = {0};
    fan_preset_get_ex(g_ui.hw, (fan_preset_t)sel,
                      g_ui.fe_pr_target_cpu ? &c_cpu : NULL,
                      g_ui.fe_pr_target_gpu ? &c_gpu : NULL,
                      t_mid ? &c_mid : NULL, NULL);

    fe_undo_t snap;
    fe_undo_capture(&snap);
    fe_undo_push(&snap);

    if (g_ui.fe_pr_target_cpu && c_cpu.n > 0)
        g_ui.hw->fan_cpu = c_cpu;
    if (g_ui.fe_pr_target_gpu && c_gpu.n > 0)
        g_ui.hw->fan_gpu = c_gpu;
    if (t_mid && c_mid.n > 0)
        g_ui.hw->fan_mid = c_mid;
    if ((g_ui.fe_pr_target_cpu && c_cpu.n > 0) ||
        (g_ui.fe_pr_target_gpu && c_gpu.n > 0) ||
        (t_mid && c_mid.n > 0)) {
        g_ui.hw->fan_cpu_on = true;
        g_ui.hw->fan_gpu_on = true;
        if (g_ui.hw->has_fan_mid)
            g_ui.hw->fan_mid_on = true;
    }
    g_ui.fe_loaded[0] = '\0';
    g_ui.hw->fan_custom_preserved = false;
    s_pre_ec_saved = false;
    g_ui.hw->fan_staged = true;
    fill_xy_bufs();
    g_ui.fe_presets_overlay = false;
    g_ui.pw_msg_ms = 0;
    ut_log("fan preset '%s' loaded into editor",
           fan_preset_name((fan_preset_t)sel));
}

static void fetch_bios_ec_factory(void)
{
    if (atomic_load(&g_ui.apply_busy))
        return;
    bool t_mid = g_ui.hw->has_fan_mid && g_ui.fe_pr_target_mid;
    if (!g_ui.fe_pr_target_cpu && !g_ui.fe_pr_target_gpu && !t_mid)
        return;
    g_ui.fe_op_t_cpu = g_ui.fe_pr_target_cpu;
    g_ui.fe_op_t_gpu = g_ui.fe_pr_target_gpu;
    g_ui.fe_op_t_mid = t_mid;
    g_ui.fe_presets_overlay = false;
    editor_fan_drag_end();
    ui_spawn_apply(APPLY_FAN_FETCH_EC, "BIOS EC fetch", "");
}

static void fmt_curve_summary(const fan_curve_t *fc, char *out, size_t n)
{
    if (!fc || fc->n <= 0) {
        snprintf(out, n, "--");
        return;
    }
    size_t pos = 0;
    out[0] = '\0';
    for (int i = 0; i < fc->n && i < FAN_POINTS; i++) {
        int w = snprintf(out + pos, n - pos, "%s%d°:%d%%",
                         i ? " " : "", fc->temp_c[i], fan_pwm_to_pct(fc->pwm[i]));
        if (w <= 0 || pos + (size_t)w >= n)
            break;
        pos += (size_t)w;
    }
}

static const char *preset_src_str(fan_preset_src_t s)
{
    switch (s) {
    case FAN_PSRC_RON:     return "asusd ron";
    case FAN_PSRC_BUILTIN: return "OEM factory reference";
    case FAN_PSRC_HWMON:   return "live EC curve";
    case FAN_PSRC_STOCK:   return "init snapshot (hwmon unreadable)";
    default:               return "generic default (no data)";
    }
}

void editor_fan_presets_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    ui_window(n, r, "FAN PRESETS & SAVED CURVES");

    int x = r->x + 2;
    int w = r->w - 4;
    int last = r->y + r->h - 2;
    if (w < 16 || r->h < 10)
        return;

    bool has_mid = g_ui.hw->has_fan_mid;
    ui_putln(n, x, r->y + 1, w,
             has_mid
                 ? "j/k or 1..4 select · Enter load · c CPU · g GPU · d MID · Esc close"
                 : "j/k or 1..4 select · Enter load · c CPU · g GPU · Esc close",
             pal->muted, false);

    ui_putln(n, x, r->y + 2, 11, "Apply to:  ", pal->text, true);
    ui_btn(n, x + 11, r->y + 2,
           g_ui.fe_pr_target_cpu ? "[✓ CPU]" : "[  CPU]",
           g_ui.fe_pr_target_cpu, false,
           TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_TARGET_CPU));
    ui_btn(n, x + 21, r->y + 2,
           g_ui.fe_pr_target_gpu ? "[✓ GPU]" : "[  GPU]",
           g_ui.fe_pr_target_gpu, false,
           TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_TARGET_GPU));
    if (has_mid)
        ui_btn(n, x + 31, r->y + 2,
               g_ui.fe_pr_target_mid ? "[✓ MID]" : "[  MID]",
               g_ui.fe_pr_target_mid, false,
               TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_TARGET_MID));

    int tot = pr_total_count();
    if (g_ui.fe_pr_sel >= tot)
        g_ui.fe_pr_sel = tot - 1;
    if (g_ui.fe_pr_sel < 0)
        g_ui.fe_pr_sel = 0;

    int list_y0 = r->y + 4;
    int prev_y  = last - (has_mid ? 5 : 4);
    int list_rows = prev_y - list_y0 - 1;
    if (list_rows < 2)
        list_rows = 2;

    if (tot <= list_rows) {
        g_ui.fe_pr_top = 0;
    } else {
        if (g_ui.fe_pr_top > g_ui.fe_pr_sel)
            g_ui.fe_pr_top = g_ui.fe_pr_sel;
        if (g_ui.fe_pr_sel >= g_ui.fe_pr_top + list_rows)
            g_ui.fe_pr_top = g_ui.fe_pr_sel - list_rows + 1;
        if (g_ui.fe_pr_top + list_rows > tot)
            g_ui.fe_pr_top = tot - list_rows;
        if (g_ui.fe_pr_top < 0)
            g_ui.fe_pr_top = 0;
    }

    for (int i = g_ui.fe_pr_top, shown = 0;
         i < tot && shown < list_rows; i++, shown++) {
        int pyy = list_y0 + shown;
        if (pyy > last)
            break;
        bool sel = (i == g_ui.fe_pr_sel);
        char line[96];
        if (i < 4)
            snprintf(line, sizeof(line), "%s %s",
                     sel ? "▸" : " ", s_preset_labels[i]);
        else
            snprintf(line, sizeof(line), "%s Saved: %s",
                     sel ? "▸" : " ", g_ui.fcurves[i - 4]);
        ui_putln(n, x, pyy, w, line, sel ? pal->accent : pal->text, sel);
        tgt_register(x, pyy, w, 1, TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_ITEM_BASE + i));
    }

    const fan_curve_t *prev_cpu = NULL, *prev_gpu = NULL, *prev_mid = NULL;
    char src[112] = "";
    if (g_ui.fe_pr_sel >= 4 && g_ui.fe_pr_sel - 4 < g_ui.fc_n) {
        const fcurve_meta_t *fm = panel_profiles_fcurve_meta(g_ui.fe_pr_sel - 4);
        if (fm) {
            prev_cpu = fm->has_cpu ? &fm->cpu : NULL;
            prev_gpu = fm->has_gpu ? &fm->gpu : NULL;
            prev_mid = fm->has_mid ? &fm->mid : NULL;
            snprintf(src, sizeof(src), "Saved curve '%s'%s%s",
                     g_ui.fcurves[g_ui.fe_pr_sel - 4],
                     fm->note[0] ? " · " : "", fm->note);
        }
    } else {
        if (s_pr_cached_sel != g_ui.fe_pr_sel) {
            memset(&s_pr_cpu, 0, sizeof(s_pr_cpu));
            memset(&s_pr_gpu, 0, sizeof(s_pr_gpu));
            memset(&s_pr_mid, 0, sizeof(s_pr_mid));
            memset(&s_pr_info, 0, sizeof(s_pr_info));
            fan_preset_get_ex(g_ui.hw, (fan_preset_t)g_ui.fe_pr_sel,
                              &s_pr_cpu, &s_pr_gpu,
                              has_mid ? &s_pr_mid : NULL, &s_pr_info);
            s_pr_cached_sel = g_ui.fe_pr_sel;
        }
        prev_cpu = &s_pr_cpu;
        prev_gpu = &s_pr_gpu;
        prev_mid = has_mid ? &s_pr_mid : NULL;
        snprintf(src, sizeof(src), "Source: %s", preset_src_str(s_pr_info.src));
    }

    if (prev_y <= last - 2) {
        ui_hline(n, x, prev_y - 1, w, pal->border);
        ui_putln(n, x, prev_y, w, src, pal->muted, true);
    }

    char c_sum[128], g_sum[128], c_line[160], g_line[160];
    fmt_curve_summary(prev_cpu, c_sum, sizeof(c_sum));
    fmt_curve_summary(prev_gpu, g_sum, sizeof(g_sum));

    if (g_ui.fe_pr_target_cpu)
        snprintf(c_line, sizeof(c_line), "CPU: %s", c_sum);
    else
        snprintf(c_line, sizeof(c_line), "CPU: (not targeted)");
    if (prev_y + 1 <= last - 1)
        ui_putln(n, x, prev_y + 1, w, c_line,
                 g_ui.fe_pr_target_cpu ? pal->text : pal->muted, false);

    if (g_ui.fe_pr_target_gpu)
        snprintf(g_line, sizeof(g_line), "GPU: %s", g_sum);
    else
        snprintf(g_line, sizeof(g_line), "GPU: (not targeted)");
    if (prev_y + 2 <= last - 1)
        ui_putln(n, x, prev_y + 2, w, g_line,
                 g_ui.fe_pr_target_gpu ? pal->text : pal->muted, false);

    if (has_mid && prev_y + 3 <= last - 1) {
        char m_sum[128], m_line[160];
        fmt_curve_summary(prev_mid, m_sum, sizeof(m_sum));
        if (g_ui.fe_pr_target_mid)
            snprintf(m_line, sizeof(m_line), "MID: %s", m_sum);
        else
            snprintf(m_line, sizeof(m_line), "MID: (not targeted)");
        ui_putln(n, x, prev_y + 3, w, m_line,
                 g_ui.fe_pr_target_mid ? pal->text : pal->muted, false);
    }

    int by = last;
    bool can_apply = g_ui.fe_pr_target_cpu || g_ui.fe_pr_target_gpu ||
                     (has_mid && g_ui.fe_pr_target_mid);
    ui_btn(n, x, by, " Load into editor (Enter) ", can_apply, false,
           TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_APPLY));
    ui_btn(n, x + 27, by, " Cancel (Esc) ", false, false,
           TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_CANCEL));
    if (x + 42 + 21 <= x + w)
        ui_btn(n, x + 42, by, " Fetch BIOS EC (b) ", can_apply, false,
               TGT(TGT_PANEL_FAN_PRESETS, ACT_FPR_FETCH_EC));
}

void editor_fan_presets_key(uint32_t key)
{
    int tot = pr_total_count();
    if (key != 'y' && key != 'Y')
        g_ui.fe_copy_arm = -1;

    switch (key) {
    case NCKEY_ESC:
    case 'q':
    case 'Q':
    case 'm':
    case 'M':
        g_ui.fe_presets_overlay = false;
        return;
    case '1': g_ui.fe_pr_sel = 0; return;
    case '2': g_ui.fe_pr_sel = 1; return;
    case '3': g_ui.fe_pr_sel = 2; return;
    case '4': g_ui.fe_pr_sel = 3; return;
    case 'j':
    case NCKEY_DOWN:
        g_ui.fe_pr_sel = (g_ui.fe_pr_sel + 1) % tot;
        return;
    case 'k':
    case NCKEY_UP:
        g_ui.fe_pr_sel = (g_ui.fe_pr_sel + tot - 1) % tot;
        return;
    case 'c':
    case 'C':
        g_ui.fe_pr_target_cpu = !g_ui.fe_pr_target_cpu;
        return;
    case 'g':
    case 'G':
        g_ui.fe_pr_target_gpu = !g_ui.fe_pr_target_gpu;
        return;
    case 'd':
    case 'D':
        if (g_ui.hw->has_fan_mid)
            g_ui.fe_pr_target_mid = !g_ui.fe_pr_target_mid;
        return;
    case 'b':
    case 'B':
        fetch_bios_ec_factory();
        return;
    case NCKEY_ENTER:
    case '\r':
    case '\n':
    case ' ':
        apply_selected_preset();
        return;
    default:
        return;
    }
}

void editor_fan_presets_act(int id)
{
    int tot = pr_total_count();
    switch (id) {
    case ACT_FPR_TARGET_CPU:
        g_ui.fe_pr_target_cpu = !g_ui.fe_pr_target_cpu;
        return;
    case ACT_FPR_TARGET_GPU:
        g_ui.fe_pr_target_gpu = !g_ui.fe_pr_target_gpu;
        return;
    case ACT_FPR_TARGET_MID:
        if (g_ui.hw->has_fan_mid)
            g_ui.fe_pr_target_mid = !g_ui.fe_pr_target_mid;
        return;
    case ACT_FPR_APPLY:
        apply_selected_preset();
        return;
    case ACT_FPR_CANCEL:
        g_ui.fe_presets_overlay = false;
        return;
    case ACT_FPR_FETCH_EC:
        fetch_bios_ec_factory();
        return;
    default:
        if (id >= ACT_FPR_ITEM_BASE && id < ACT_FPR_ITEM_BASE + tot) {
            int sel = id - ACT_FPR_ITEM_BASE;
            if (g_ui.fe_pr_sel == sel)
                apply_selected_preset();
            else
                g_ui.fe_pr_sel = sel;
            return;
        }
        break;
    }
}
