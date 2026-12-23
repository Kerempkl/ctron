#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "panel_profiles_internal.h"
#include "../cmds.h"
#include "../control.h"
#include "../util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- saved fan curve interactive editor --------------------------------- */

bool pp_fc_row_is_gpu(int row)
{
    return row >= FCF_GPU_MODE;
}

int pp_fc_row_pt(int row)
{
    if (row >= FCF_CPU_PT1 && row < FCF_CPU_PT1 + FAN_POINTS)
        return row - FCF_CPU_PT1;
    if (row >= FCF_GPU_PT1 && row < FCF_GPU_PT1 + FAN_POINTS)
        return row - FCF_GPU_PT1;
    return -1;
}

static void fc_ensure_side_seeded(fcurve_meta_t *fm, const hw_state_t *hw, bool gpu)
{
    if (!gpu) {
        if (!fm->has_cpu) {
            fan_to_hw8(&hw->fan_cpu, &fm->cpu);
            fm->has_cpu = true;
        }
        if (fm->cpu_on < 0)
            fm->cpu_on = 1;
    } else {
        if (!fm->has_gpu) {
            fan_to_hw8(&hw->fan_gpu, &fm->gpu);
            fm->has_gpu = true;
        }
        if (fm->gpu_on < 0)
            fm->gpu_on = 1;
    }
}

void pp_fc_toggle_skip(fcurve_meta_t *fm, const hw_state_t *hw, int row)
{
    bool gpu = pp_fc_row_is_gpu(row);
    int *on = gpu ? &fm->gpu_on : &fm->cpu_on;
    bool *has = gpu ? &fm->has_gpu : &fm->has_cpu;
    if (*on < 0 && !*has) {
        fc_ensure_side_seeded(fm, hw, gpu);
    } else {
        *on = -1;
        *has = false;
    }
    g_ui.fc_edit_dirty = true;
}

void pp_fc_step_row(fcurve_meta_t *fm, const hw_state_t *hw,
                        int row, int dtemp, int dpwm)
{
    bool gpu = pp_fc_row_is_gpu(row);
    int pt = pp_fc_row_pt(row);
    fc_ensure_side_seeded(fm, hw, gpu);
    if (pt < 0) {
        int *on = gpu ? &fm->gpu_on : &fm->cpu_on;
        *on = (*on == 1) ? 0 : 1;
    } else {
        int *on = gpu ? &fm->gpu_on : &fm->cpu_on;
        *on = 1;
        fan_curve_t *fc = gpu ? &fm->gpu : &fm->cpu;
        fan_to_hw8(fc, fc);
        int np = fan_nudge_point(fc, pt, dtemp, dpwm);
        if (np >= 0 && np < FAN_POINTS)
            g_ui.fc_edit_sel = (gpu ? FCF_GPU_PT1 : FCF_CPU_PT1) + np;
    }
    g_ui.fc_edit_dirty = true;
}

void pp_fc_cycle_ref(fcurve_meta_t *fm, int row)
{
    static int s_ref_idx;
    bool gpu = pp_fc_row_is_gpu(row);
    fan_curve_t rc, rg;
    fan_preset_t p = (fan_preset_t)(s_ref_idx % 3);
    s_ref_idx = (s_ref_idx + 1) % 3;
    if (fan_preset_builtin(p, &rc, &rg) != 0)
        return;
    if (!gpu) {
        fm->cpu = rc;
        fm->has_cpu = true;
        fm->cpu_on = 1;
    } else {
        fm->gpu = rg;
        fm->has_gpu = true;
        fm->gpu_on = 1;
    }
    g_ui.fc_edit_dirty = true;
    ut_log("fan curve editor: loaded %s factory reference into %s",
           fan_preset_name(p), gpu ? "GPU" : "CPU");
}

void pp_fc_capture_live(fcurve_meta_t *fm, const hw_state_t *hw, int row)
{
    bool gpu = pp_fc_row_is_gpu(row);
    if (!gpu) {
        fan_to_hw8(&hw->fan_cpu, &fm->cpu);
        fm->has_cpu = true;
        fm->cpu_on = 1;
    } else {
        fan_to_hw8(&hw->fan_gpu, &fm->gpu);
        fm->has_gpu = true;
        fm->gpu_on = 1;
    }
    g_ui.fc_edit_dirty = true;
    ut_log("fan curve editor: captured live %s curve", gpu ? "GPU" : "CPU");
}

void pp_fc_open_in_graph(const fcurve_meta_t *fm, const char *name)
{
    if (fm->has_cpu)
        g_ui.hw->fan_cpu = fm->cpu;
    if (fm->cpu_on >= 0)
        g_ui.hw->fan_cpu_on = (fm->cpu_on != 0);
    if (fm->has_gpu)
        g_ui.hw->fan_gpu = fm->gpu;
    if (fm->gpu_on >= 0)
        g_ui.hw->fan_gpu_on = (fm->gpu_on != 0);
    g_ui.hw->fan_staged = true;
    snprintf(g_ui.fe_loaded, sizeof(g_ui.fe_loaded), "%s", name ? name : "");
    g_ui.fe_gpu = (g_ui.prof_in_edit && pp_fc_row_is_gpu(g_ui.fc_edit_sel)) ? 1 : 0;
    ui_set_view(VIEW_FANS);
    ut_log("opened fan curve '%s' in 2 Fans graph (s saves back, w writes EC)",
           name ? name : "");
}

void pp_fc_start_exact_edit(fcurve_meta_t *fm, const hw_state_t *hw, int row)
{
    int pt = pp_fc_row_pt(row);
    if (pt < 0) {
        pp_fc_step_row(fm, hw, row, 0, 0);
        return;
    }
    bool gpu = pp_fc_row_is_gpu(row);
    fc_ensure_side_seeded(fm, hw, gpu);
    const fan_curve_t *fc = gpu ? &fm->gpu : &fm->cpu;
    char seed[32];
    snprintf(seed, sizeof(seed), "%d %d%%",
             fc->temp_c[pt], fan_pwm_to_pct(fc->pwm[pt]));
    tin_set(&g_ui.prof_val_in, seed);
    g_ui.prof_val_typing = true;
}

static int parse_fc_pwm_tok(const char *tok)
{
    if (strchr(tok, '%'))
        return fan_pct_to_pwm(atoi(tok));
    return ut_clamp_i(atoi(tok), 0, 255);
}

void pp_fc_commit_exact_edit(fcurve_meta_t *fm, const hw_state_t *hw, int row)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "%.63s", g_ui.prof_val_in.buf);
    char *s = ut_trim(buf);
    if (!*s || !strcmp(s, "-") || ut_ascii_ieq(s, "skip")) {
        pp_fc_toggle_skip(fm, hw, row);
        return;
    }
    int pt = pp_fc_row_pt(row);
    if (pt < 0)
        return;

    bool gpu = pp_fc_row_is_gpu(row);
    fc_ensure_side_seeded(fm, hw, gpu);
    fan_curve_t *fc = gpu ? &fm->gpu : &fm->cpu;
    int *(on) = gpu ? &fm->gpu_on : &fm->cpu_on;
    *on = 1;

    for (char *p = s; *p; p++)
        if (*p == ',' || *p == ':')
            *p = ' ';

    char w1[24] = {0}, w2[24] = {0};
    int n = sscanf(s, "%23s %23s", w1, w2);
    int temp = fc->temp_c[pt], pwm;
    if (n >= 2) {
        temp = atoi(w1);
        pwm = parse_fc_pwm_tok(w2);
    } else if (n == 1) {
        pwm = parse_fc_pwm_tok(w1);
    } else {
        ut_log("point expects '<temp> <pwm|pct%%>' (e.g. '65 50%%' or '65 128')");
        return;
    }
    int np = fan_set_point(fc, pt, temp, pwm);
    if (np >= 0 && np < FAN_POINTS)
        g_ui.fc_edit_sel = (gpu ? FCF_GPU_PT1 : FCF_CPU_PT1) + np;
    g_ui.fc_edit_dirty = true;
}

void pp_save_edited_fcurve(bool exit_to_list)
{
    if (g_ui.fc_n <= 0 || g_ui.fc_sel < 0 || g_ui.fc_sel >= g_ui.fc_n)
        return;
    char name[FCURVE_NAME_MAX];
    snprintf(name, sizeof(name), "%s", g_ui.fcurves[g_ui.fc_sel]);
    if (fcurve_save(name, &g_ui.fc_edit) == 0) {
        panel_profiles_reload();
        if (exit_to_list)
            g_ui.prof_in_edit = false;
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "✓ fan curve '%s' saved", name);
        g_ui.pw_msg_fail = false;
        g_ui.pw_msg_ms = ut_mono_ms();
        ut_log("fan curve '%s' updated", name);
    } else {
        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                 "⚠ fan curve '%s': save FAILED", name);
        g_ui.pw_msg_fail = true;
        g_ui.pw_msg_ms = ut_mono_ms();
    }
}

