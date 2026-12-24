#ifndef CTRON_PANEL_PROFILES_INTERNAL_H
#define CTRON_PANEL_PROFILES_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include "ui_internal.h"

enum {
    ACT_PL_ITEM     = 1,   /* + snapshot index (0..MAX_PROFILES-1) */
    ACT_PL_FC_ITEM  = 100, /* + fan curve index (0..MAX_FCURVES-1) */
    ACT_PL_FIELD    = 200, /* + snapshot editor field index (0..SF_COUNT-1) */
    ACT_PL_FC_FIELD = 240, /* + fan curve editor row index (0..FCF_COUNT-1) */
    ACT_PL_BTN_EDIT = 300,
    ACT_PL_BTN_SAVE = 301,
    ACT_PL_BTN_SKIP = 302,
    ACT_PL_BTN_CURV = 303,
    ACT_PL_BTN_BACK = 304,
    ACT_PL_BTN_OPEN = 305, /* open saved fan curve in 2 Fans graph */
    ACT_PL_HDR_SNAP = 310,
    ACT_PL_HDR_FC   = 311,
};

enum { PL_INPUT_NONE = 0, PL_INPUT_SAVE, PL_INPUT_RENAME, PL_INPUT_NOTE };

enum {
    SF_PROFILE = 0,
    SF_EPP,
    SF_BOOST,
    SF_FREQ,
    SF_PL,
    SF_CPU_TEMP,
    SF_GPU_CLOCK,
    SF_ASUSD_AC,
    SF_ASUSD_BAT,
    SF_HZ,
    SF_PANEL_OD,
    SF_BAT,
    SF_KBD,
    SF_AURA,
    SF_FAN_CPU,
    SF_FAN_GPU,
    SF_FAN_MID,
    SF_COUNT
};

enum {
    FCF_CPU_MODE = 0,
    FCF_CPU_PT1  = 1,  /* 1..8 */
    FCF_GPU_MODE = 9,
    FCF_GPU_PT1  = 10, /* 10..17 */
    FCF_MID_MODE = 18,
    FCF_MID_PT1  = 19, /* 19..26 */
    FCF_COUNT_2  = 18,
    FCF_COUNT    = 27
};

/* Shared caches & label table (panel_profiles.c) */
extern const char *const PP_SF_LABELS[SF_COUNT];
extern profile_meta_t pp_meta[MAX_PROFILES];
extern bool           pp_meta_ok[MAX_PROFILES];
extern fcurve_meta_t  pp_fc_meta[MAX_FCURVES];
extern bool           pp_fc_ok[MAX_FCURVES];

void pp_sync_edit_from_sel(void);
void pp_sync_fc_edit_from_sel(void);
void pp_select_snapshot(int idx);
void pp_select_fcurve(int idx);

/* Field inspection & formatting (panel_profiles_draw.c) */
bool        pp_field_is_omitted(const profile_meta_t *m, int f);
int         pp_sf_visible_count(const hw_state_t *hw, const profile_meta_t *m);
int         pp_fc_visible_count(const hw_state_t *hw, const fcurve_meta_t *fm);
const char *pp_asusd_opt(int v);
void        pp_field_format(const profile_meta_t *m, const hw_state_t *hw, int f,
                            char *val, size_t vn, bool *omitted, bool *differs);

/* Snapshot editing & core limits grid (panel_profiles_edit.c) */
int  pp_identify_curve_source(const fan_curve_t *fc8, int side,
                              char *tag, size_t tagn);
void pp_apply_snap_fan_both(profile_meta_t *m, int from_side);
void pp_toggle_skip_field(profile_meta_t *m, const hw_state_t *hw, int f);
void pp_step_field(profile_meta_t *m, const hw_state_t *hw, int f, int dir);
void pp_capture_live_curve(profile_meta_t *m, const hw_state_t *hw, int f);
void pp_start_exact_edit(profile_meta_t *m, const hw_state_t *hw, int f);
void pp_commit_exact_edit(profile_meta_t *m, const hw_state_t *hw, int f);
void pp_save_edited_snapshot(bool exit_to_list);
void pp_prof_cores_open(void);

/* Saved fan curve editor (panel_profiles_fcurve.c) */
int  pp_fc_row_side(int row); /* 0 = CPU, 1 = GPU, 2 = MID */
int  pp_fc_row_pt(int row);
void pp_fc_toggle_skip(fcurve_meta_t *fm, const hw_state_t *hw, int row);
void pp_fc_step_row(fcurve_meta_t *fm, const hw_state_t *hw,
                    int row, int dir, int fine);
void pp_fc_cycle_ref(fcurve_meta_t *fm, int row);
void pp_fc_capture_live(fcurve_meta_t *fm, const hw_state_t *hw, int row);
void pp_fc_open_in_graph(const fcurve_meta_t *fm, const char *name);
void pp_fc_start_exact_edit(fcurve_meta_t *fm, const hw_state_t *hw, int row);
void pp_fc_commit_exact_edit(fcurve_meta_t *fm, const hw_state_t *hw, int row);
void pp_save_edited_fcurve(bool exit_to_list);

#endif /* CTRON_PANEL_PROFILES_INTERNAL_H */
