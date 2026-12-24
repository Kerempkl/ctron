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

/* View 4: SNAPSHOTS & SAVED FAN CURVES — Two-pane Konsept C workspace:
 *   Left pane (split into 2 sections, 'f' or click switches):
 *     Top    : Saved .ctr snapshots ("group/name") with live diff badges
 *              (≡ live / Δ N). Enter applies, e/l edits fields, s/n saves,
 *              uu overwrites from live, r renames, c note, dd deletes.
 *     Bottom : Saved .fc fan curves ("group/name") with live diff badges.
 *              Enter applies to EC, e/l edits points, o opens in 2 Fans
 *              graph, s/n saves, uu overwrites, r renames, c note, dd del.
 *   Right pane:
 *     - Snapshot Inspector + 15-Field Interactive Editor (when top list
 *       is active): CPU/GPU fan curve rows step through saved fan curves,
 *       factory refs, live curve, or off ('a' applies curve to both fans).
 *     - Fan Curve Inspector + 18-Row Interactive Editor (when bottom list
 *       is active): edit CPU/GPU custom mode + 8 points each (PWM %, °C). */


const char *const PP_SF_LABELS[SF_COUNT] = {
    "Platform profile",
    "Energy perf (EPP)",
    "CPU boost",
    "CPU ceiling",
    "Power limits (PL)",
    "CPU temp limit",
    "GPU clock lock",
    "Asusd AC profile",
    "Asusd battery profile",
    "Refresh rate",
    "Panel overdrive",
    "Battery limit",
    "Keyboard light",
    "Keyboard colour",
    "CPU fan curve",
    "GPU fan curve",
    "MID fan curve",
};

/* Cached parsed metadata — loaded once on reload, zero per-frame disk I/O. */
profile_meta_t pp_meta[MAX_PROFILES];
bool pp_meta_ok[MAX_PROFILES];
fcurve_meta_t pp_fc_meta[MAX_FCURVES];
bool pp_fc_ok[MAX_FCURVES];

const fcurve_meta_t *panel_profiles_fcurve_meta(int idx)
{
    if (idx < 0 || idx >= g_ui.fc_n || !pp_fc_ok[idx])
        return NULL;
    return &pp_fc_meta[idx];
}

void pp_sync_edit_from_sel(void)
{
    g_ui.prof_edit_dirty = false;
    g_ui.prof_val_typing = false;
    if (g_ui.prof_n > 0 && g_ui.prof_sel >= 0 && g_ui.prof_sel < g_ui.prof_n &&
        pp_meta_ok[g_ui.prof_sel]) {
        g_ui.prof_meta = pp_meta[g_ui.prof_sel];
        g_ui.prof_meta_ok = true;
        g_ui.prof_meta_sel = g_ui.prof_sel;
        g_ui.prof_edit = pp_meta[g_ui.prof_sel];
    } else {
        profile_meta_init(&g_ui.prof_meta);
        profile_meta_init(&g_ui.prof_edit);
        g_ui.prof_meta_ok = false;
        g_ui.prof_meta_sel = g_ui.prof_sel;
    }
}

void pp_sync_fc_edit_from_sel(void)
{
    g_ui.fc_edit_dirty = false;
    g_ui.prof_val_typing = false;
    if (g_ui.fc_n > 0 && g_ui.fc_sel >= 0 && g_ui.fc_sel < g_ui.fc_n &&
        pp_fc_ok[g_ui.fc_sel]) {
        g_ui.fc_edit = pp_fc_meta[g_ui.fc_sel];
        fan_to_hw8(&g_ui.fc_edit.cpu, &g_ui.fc_edit.cpu);
        fan_to_hw8(&g_ui.fc_edit.gpu, &g_ui.fc_edit.gpu);
        if (g_ui.fc_edit.has_mid)
            fan_to_hw8(&g_ui.fc_edit.mid, &g_ui.fc_edit.mid);
    } else {
        fcurve_meta_init(&g_ui.fc_edit);
    }
}

void panel_profiles_reload(void)
{
    g_ui.prof_n = profile_list(g_ui.profs, MAX_PROFILES);
    if (g_ui.prof_n <= 0)
        g_ui.prof_sel = 0;
    else if (g_ui.prof_sel >= g_ui.prof_n)
        g_ui.prof_sel = g_ui.prof_n - 1;
    for (int i = 0; i < g_ui.prof_n; i++)
        pp_meta_ok[i] = profile_meta_parse(g_ui.profs[i], &pp_meta[i]) == 0;

    g_ui.fc_n = fcurve_list(g_ui.fcurves, MAX_FCURVES);
    if (g_ui.fc_n <= 0)
        g_ui.fc_sel = 0;
    else if (g_ui.fc_sel >= g_ui.fc_n)
        g_ui.fc_sel = g_ui.fc_n - 1;
    for (int i = 0; i < g_ui.fc_n; i++)
        pp_fc_ok[i] = fcurve_parse(g_ui.fcurves[i], &pp_fc_meta[i]) == 0;

    g_ui.prof_meta_sel = -1;
    pp_sync_edit_from_sel();
    pp_sync_fc_edit_from_sel();
}

void pp_select_snapshot(int idx)
{
    if (idx < 0 || idx >= g_ui.prof_n)
        return;
    if (idx != g_ui.prof_sel || g_ui.prof_meta_sel != idx) {
        g_ui.prof_sel = idx;
        pp_sync_edit_from_sel();
    }
}

void pp_select_fcurve(int idx)
{
    if (idx < 0 || idx >= g_ui.fc_n)
        return;
    g_ui.fc_sel = idx;
    pp_sync_fc_edit_from_sel();
}


/* ---- list actions & key handling ---------------------------------------- */

static void apply_selected(void)
{
    if (g_ui.prof_in_fcurves) {
        if (g_ui.fc_n == 0 || g_ui.fc_sel >= g_ui.fc_n)
            return;
        ui_spawn_apply(APPLY_FAN_CURVE, "fan curve", g_ui.fcurves[g_ui.fc_sel]);
        return;
    }
    if (g_ui.prof_n == 0 || g_ui.prof_sel >= g_ui.prof_n)
        return;
    ui_spawn_apply(APPLY_SNAPSHOT, "snapshot", g_ui.profs[g_ui.prof_sel]);
}

static void save_current(void)
{
    if (!g_ui.prof_name.buf[0])
        return;
    if (g_ui.prof_in_fcurves) {
        /* If user did not stage un-written curve edits, refresh from live EC */
        if (!g_ui.hw->fan_staged)
            hw_refresh_live(g_ui.hw);
        if (fcurve_export(g_ui.prof_name.buf, g_ui.hw) == 0) {
            char safe[FCURVE_NAME_MAX];
            profile_sanitize_name(g_ui.prof_name.buf, safe, sizeof(safe));
            panel_profiles_reload();
            for (int i = 0; i < g_ui.fc_n; i++)
                if (!strcmp(g_ui.fcurves[i], safe))
                    pp_select_fcurve(i);
        }
        return;
    }
    hw_refresh_live(g_ui.hw);
    if (profile_export(g_ui.prof_name.buf, g_ui.hw) == 0) {
        char safe[PROFILE_NAME_MAX];
        profile_sanitize_name(g_ui.prof_name.buf, safe, sizeof(safe));
        panel_profiles_reload();
        for (int i = 0; i < g_ui.prof_n; i++)
            if (!strcmp(g_ui.profs[i], safe))
                pp_select_snapshot(i);
    }
}

static void rename_selected(void)
{
    if (g_ui.prof_in_fcurves) {
        if (g_ui.fc_n == 0 || g_ui.fc_sel >= g_ui.fc_n)
            return;
        const char *old = g_ui.fcurves[g_ui.fc_sel];
        if (fcurve_rename(old, g_ui.prof_name.buf) != 0)
            return;
        char safe[FCURVE_NAME_MAX];
        profile_sanitize_name(g_ui.prof_name.buf, safe, sizeof(safe));
        panel_profiles_reload();
        for (int i = 0; i < g_ui.fc_n; i++)
            if (!strcmp(g_ui.fcurves[i], safe))
                pp_select_fcurve(i);
        return;
    }
    if (g_ui.prof_n == 0 || g_ui.prof_sel >= g_ui.prof_n)
        return;
    const char *old = g_ui.profs[g_ui.prof_sel];
    if (profile_rename(old, g_ui.prof_name.buf) != 0)
        return;
    char safe[PROFILE_NAME_MAX];
    profile_sanitize_name(g_ui.prof_name.buf, safe, sizeof(safe));
    panel_profiles_reload();
    for (int i = 0; i < g_ui.prof_n; i++)
        if (!strcmp(g_ui.profs[i], safe))
            pp_select_snapshot(i);
}

static void note_selected(void)
{
    if (g_ui.prof_in_fcurves) {
        if (g_ui.fc_n == 0 || g_ui.fc_sel >= g_ui.fc_n)
            return;
        if (fcurve_set_note(g_ui.fcurves[g_ui.fc_sel], g_ui.prof_note.buf) == 0)
            panel_profiles_reload();
        return;
    }
    if (g_ui.prof_n == 0 || g_ui.prof_sel >= g_ui.prof_n)
        return;
    if (profile_set_note(g_ui.profs[g_ui.prof_sel], g_ui.prof_note.buf) == 0)
        panel_profiles_reload();
}

static void handle_fcurve_editor_key(uint32_t key)
{
    if (g_ui.prof_val_typing) {
        if (key == NCKEY_ESC) {
            g_ui.prof_val_typing = false;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            pp_fc_commit_exact_edit(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel);
            g_ui.prof_val_typing = false;
            return;
        }
        tin_key(&g_ui.prof_val_in, key);
        return;
    }

    switch (key) {
    case NCKEY_ESC:
        if (g_ui.fc_edit_dirty) {
            pp_sync_fc_edit_from_sel();
            ut_log("fan curve edit discarded");
        }
        g_ui.prof_in_edit = false;
        break;
    case 'j':
    case NCKEY_DOWN:
        if (g_ui.fc_edit_sel + 1 < pp_fc_visible_count(g_ui.hw, &g_ui.fc_edit))
            g_ui.fc_edit_sel++;
        break;
    case 'k':
    case NCKEY_UP:
        if (g_ui.fc_edit_sel > 0)
            g_ui.fc_edit_sel--;
        break;
    case 'h':
    case NCKEY_LEFT:
        pp_fc_step_row(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel, 0, -5);
        break;
    case 'l':
    case NCKEY_RIGHT:
    case ' ':
        pp_fc_step_row(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel, 0, +5);
        break;
    case '<':
    case '-':
        if (pp_fc_row_pt(g_ui.fc_edit_sel) >= 0)
            pp_fc_step_row(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel, -1, 0);
        break;
    case '>':
    case '+':
    case '=':
        if (pp_fc_row_pt(g_ui.fc_edit_sel) >= 0)
            pp_fc_step_row(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel, +1, 0);
        break;
    case 'x':
    case 'X':
    case NCKEY_DEL:
    case NCKEY_BACKSPACE:
    case 0x7f:
        pp_fc_toggle_skip(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel);
        break;
    case 'e':
    case 'E':
        pp_fc_start_exact_edit(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel);
        break;
    case 'f':
    case 'F':
        pp_fc_capture_live(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel);
        break;
    case 'm':
    case 'M':
        pp_fc_cycle_ref(&g_ui.fc_edit, g_ui.fc_edit_sel);
        break;
    case 'o':
    case 'O':
        if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n)
            pp_fc_open_in_graph(&g_ui.fc_edit, g_ui.fcurves[g_ui.fc_sel]);
        break;
    case 'r':
    case 'R':
        pp_sync_fc_edit_from_sel();
        ut_log("fan curve reverted to saved file");
        break;
    case 'w':
    case 'W':
        pp_save_edited_fcurve(false);
        break;
    case NCKEY_ENTER:
    case '\r':
    case '\n':
        pp_save_edited_fcurve(true);
        break;
    default:
        break;
    }
}

static void handle_editor_key(uint32_t key)
{
    if (g_ui.prof_in_fcurves) {
        handle_fcurve_editor_key(key);
        return;
    }

    if (g_ui.prof_in_cores) {
        editor_corefreq_key(key);
        return;
    }

    if (g_ui.prof_val_typing) {
        if (key == NCKEY_ESC) {
            g_ui.prof_val_typing = false;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            pp_commit_exact_edit(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel);
            g_ui.prof_val_typing = false;
            return;
        }
        tin_key(&g_ui.prof_val_in, key);
        return;
    }

    switch (key) {
    case NCKEY_ESC:
        if (g_ui.prof_edit_dirty) {
            pp_sync_edit_from_sel();
            ut_log("snapshot edit discarded");
        }
        g_ui.prof_in_edit = false;
        break;
    case 'j':
    case NCKEY_DOWN:
        if (g_ui.prof_edit_sel + 1 < pp_sf_visible_count(g_ui.hw, &g_ui.prof_edit))
            g_ui.prof_edit_sel++;
        break;
    case 'k':
    case NCKEY_UP:
        if (g_ui.prof_edit_sel > 0)
            g_ui.prof_edit_sel--;
        break;
    case 'h':
    case NCKEY_LEFT:
        pp_step_field(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel, -1);
        break;
    case 'l':
    case NCKEY_RIGHT:
    case ' ':
        pp_step_field(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel, +1);
        break;
    case 'a':
    case 'A':
        if (g_ui.prof_edit_sel == SF_FAN_CPU ||
            g_ui.prof_edit_sel == SF_FAN_GPU ||
            g_ui.prof_edit_sel == SF_FAN_MID) {
            int side = g_ui.prof_edit_sel == SF_FAN_MID ? 2
                     : g_ui.prof_edit_sel == SF_FAN_GPU ? 1 : 0;
            pp_apply_snap_fan_both(&g_ui.prof_edit, side);
        }
        break;
    case 'x':
    case 'X':
    case NCKEY_DEL:
    case NCKEY_BACKSPACE:
    case 0x7f:
        pp_toggle_skip_field(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel);
        break;
    case 'e':
    case 'E':
        pp_start_exact_edit(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel);
        break;
    case 'f':
    case 'F':
        pp_capture_live_curve(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel);
        break;
    case 'c':
    case 'C':
        if (g_ui.prof_edit_sel == SF_FREQ)
            pp_prof_cores_open();
        else
            ut_log("per-core ceilings: move to the CPU ceiling row, then c");
        break;
    case 'r':
    case 'R':
        pp_sync_edit_from_sel();
        ut_log("snapshot fields reverted to saved file");
        break;
    case 'w':
    case 'W':
        pp_save_edited_snapshot(false);
        break;
    case NCKEY_ENTER:
    case '\r':
    case '\n':
        pp_save_edited_snapshot(true);
        break;
    default:
        break;
    }
}

void panel_profiles_key(uint32_t key)
{
    if (g_ui.prof_input != PL_INPUT_NONE) {
        tinput_t *fld = g_ui.prof_input == PL_INPUT_NOTE
                            ? &g_ui.prof_note : &g_ui.prof_name;
        if (key == NCKEY_ESC) {
            g_ui.prof_input = PL_INPUT_NONE;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            if (g_ui.prof_input == PL_INPUT_SAVE)
                save_current();
            else if (g_ui.prof_input == PL_INPUT_RENAME)
                rename_selected();
            else
                note_selected();
            g_ui.prof_input = PL_INPUT_NONE;
            return;
        }
        tin_key(fld, key);
        return;
    }

    if (g_ui.prof_in_edit) {
        handle_editor_key(key);
        return;
    }

    if (key != 'd' && key != 'D')
        g_ui.prof_del_arm = -1;
    if (key != 'u' && key != 'U')
        g_ui.prof_upd_arm = -1;

    if (key == 'f' || key == 'F') {
        g_ui.prof_in_fcurves = !g_ui.prof_in_fcurves;
        if (g_ui.prof_in_fcurves)
            pp_sync_fc_edit_from_sel();
        else
            pp_sync_edit_from_sel();
        return;
    }

    if (g_ui.prof_in_fcurves) {
        switch (key) {
        case 'j':
        case NCKEY_DOWN:
            if (g_ui.fc_sel + 1 < g_ui.fc_n)
                pp_select_fcurve(g_ui.fc_sel + 1);
            break;
        case 'k':
        case NCKEY_UP:
            if (g_ui.fc_sel > 0)
                pp_select_fcurve(g_ui.fc_sel - 1);
            break;
        case NCKEY_ENTER:
        case '\r':
        case '\n':
        case ' ':
            apply_selected();
            break;
        case 'e':
        case 'E':
        case 'l':
        case NCKEY_RIGHT:
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
                pp_sync_fc_edit_from_sel();
                g_ui.prof_in_edit = true;
            }
            break;
        case 'o':
        case 'O':
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n &&
                pp_fc_ok[g_ui.fc_sel])
                pp_fc_open_in_graph(&pp_fc_meta[g_ui.fc_sel],
                                 g_ui.fcurves[g_ui.fc_sel]);
            break;
        case 's':
        case 'S':
            if (!g_ui.hw->fan_staged)
                hw_refresh_live(g_ui.hw);
            tin_set(&g_ui.prof_name, "my-fan");
            g_ui.prof_input = PL_INPUT_SAVE;
            break;
        case 'n':
        case 'N': {
            if (!g_ui.hw->fan_staged)
                hw_refresh_live(g_ui.hw);
            char name[36];
            fcurve_gen_name(name, sizeof(name));
            tin_set(&g_ui.prof_name, name);
            g_ui.prof_input = PL_INPUT_SAVE;
            break;
        }
        case 'u':
        case 'U':
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
                if (g_ui.prof_upd_arm == g_ui.fc_sel) {
                    g_ui.prof_upd_arm = -1;
                    char nm[FCURVE_NAME_MAX];
                    snprintf(nm, sizeof(nm), "%s", g_ui.fcurves[g_ui.fc_sel]);
                    hw_refresh_live(g_ui.hw);
                    if (fcurve_export(nm, g_ui.hw) == 0) {
                        panel_profiles_reload();
                        snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                                 "✓ fan curve '%s' overwritten from live", nm);
                        g_ui.pw_msg_fail = false;
                        g_ui.pw_msg_ms = ut_mono_ms();
                    }
                } else {
                    g_ui.prof_upd_arm = g_ui.fc_sel;
                    ut_log("press u again to overwrite fan curve '%s' from live",
                           g_ui.fcurves[g_ui.fc_sel]);
                }
            }
            break;
        case 'r':
        case 'R':
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
                tin_set(&g_ui.prof_name, g_ui.fcurves[g_ui.fc_sel]);
                g_ui.prof_input = PL_INPUT_RENAME;
            }
            break;
        case 'c':
        case 'C':
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
                tin_set(&g_ui.prof_note,
                        pp_fc_ok[g_ui.fc_sel] ? pp_fc_meta[g_ui.fc_sel].note : "");
                g_ui.prof_input = PL_INPUT_NOTE;
            }
            break;
        case 'd':
        case 'D':
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
                if (g_ui.prof_del_arm == g_ui.fc_sel) {
                    g_ui.prof_del_arm = -1;
                    fcurve_delete(g_ui.fcurves[g_ui.fc_sel]);
                    panel_profiles_reload();
                } else {
                    g_ui.prof_del_arm = g_ui.fc_sel;
                    ut_log("press d again to delete fan curve '%s' (any other key cancels)",
                           g_ui.fcurves[g_ui.fc_sel]);
                }
            }
            break;
        default:
            break;
        }
        return;
    }

    switch (key) {
    case 'j':
    case NCKEY_DOWN:
        if (g_ui.prof_sel + 1 < g_ui.prof_n)
            pp_select_snapshot(g_ui.prof_sel + 1);
        break;
    case 'k':
    case NCKEY_UP:
        if (g_ui.prof_sel > 0)
            pp_select_snapshot(g_ui.prof_sel - 1);
        break;
    case NCKEY_ENTER:
    case '\r':
    case '\n':
    case ' ':
        apply_selected();
        break;
    case 'e':
    case 'E':
    case 'l':
    case NCKEY_RIGHT:
        if (g_ui.prof_n > 0 && g_ui.prof_sel < g_ui.prof_n) {
            pp_sync_edit_from_sel();
            g_ui.prof_in_edit = true;
        }
        break;
    case 's':
    case 'S':
        hw_refresh_live(g_ui.hw);
        if (!g_ui.prof_name.buf[0])
            tin_set(&g_ui.prof_name, "my-snapshot");
        g_ui.prof_input = PL_INPUT_SAVE;
        break;
    case 'n':
    case 'N': {
        hw_refresh_live(g_ui.hw);
        char name[32];
        profile_gen_name(name, sizeof(name));
        tin_set(&g_ui.prof_name, name);
        g_ui.prof_input = PL_INPUT_SAVE;
        break;
    }
    case 'u':
    case 'U':
        if (g_ui.prof_n > 0 && g_ui.prof_sel < g_ui.prof_n) {
            if (g_ui.prof_upd_arm == g_ui.prof_sel) {
                g_ui.prof_upd_arm = -1;
                char nm[PROFILE_NAME_MAX];
                snprintf(nm, sizeof(nm), "%s", g_ui.profs[g_ui.prof_sel]);
                hw_refresh_live(g_ui.hw);
                if (profile_export(nm, g_ui.hw) == 0) {
                    panel_profiles_reload();
                    snprintf(g_ui.pw_msg, sizeof(g_ui.pw_msg),
                             "✓ snapshot '%s' overwritten from live", nm);
                    g_ui.pw_msg_fail = false;
                    g_ui.pw_msg_ms = ut_mono_ms();
                    ut_log("snapshot '%s' overwritten from live hardware", nm);
                }
            } else {
                g_ui.prof_upd_arm = g_ui.prof_sel;
                ut_log("press u again to overwrite '%s' from live (any other key cancels)",
                       g_ui.profs[g_ui.prof_sel]);
            }
        }
        break;
    case 'r':
    case 'R':
        if (g_ui.prof_n > 0 && g_ui.prof_sel < g_ui.prof_n) {
            tin_set(&g_ui.prof_name, g_ui.profs[g_ui.prof_sel]);
            g_ui.prof_input = PL_INPUT_RENAME;
        }
        break;
    case 'c':
    case 'C':
        if (g_ui.prof_n > 0 && g_ui.prof_sel < g_ui.prof_n) {
            tin_set(&g_ui.prof_note,
                    pp_meta_ok[g_ui.prof_sel] ? pp_meta[g_ui.prof_sel].note : "");
            g_ui.prof_input = PL_INPUT_NOTE;
        }
        break;
    case 'd':
    case 'D':
        if (g_ui.prof_n > 0 && g_ui.prof_sel < g_ui.prof_n) {
            if (g_ui.prof_del_arm == g_ui.prof_sel) {
                g_ui.prof_del_arm = -1;
                profile_delete(g_ui.profs[g_ui.prof_sel]);
                panel_profiles_reload();
            } else {
                g_ui.prof_del_arm = g_ui.prof_sel;
                ut_log("press d again to delete '%s' (any other key cancels)",
                       g_ui.profs[g_ui.prof_sel]);
            }
        }
        break;
    default:
        break;
    }
}

void panel_profiles_act(int id)
{
    g_ui.prof_del_arm = -1;
    g_ui.prof_upd_arm = -1;
    g_ui.prof_val_typing = false;
    if (g_ui.prof_in_cores)
        panel_profiles_cores_close(true);

    if (id == ACT_PL_HDR_SNAP) {
        g_ui.prof_in_edit = false;
        g_ui.prof_in_fcurves = false;
        pp_sync_edit_from_sel();
        return;
    }
    if (id == ACT_PL_HDR_FC) {
        g_ui.prof_in_edit = false;
        g_ui.prof_in_fcurves = true;
        pp_sync_fc_edit_from_sel();
        return;
    }

    if (id >= ACT_PL_ITEM && id < ACT_PL_ITEM + MAX_PROFILES) {
        int i = id - ACT_PL_ITEM;
        if (i < g_ui.prof_n) {
            bool was_snap = !g_ui.prof_in_fcurves && !g_ui.prof_in_edit;
            g_ui.prof_in_fcurves = false;
            g_ui.prof_in_edit = false;
            if (was_snap && i == g_ui.prof_sel)
                apply_selected();
            else
                pp_select_snapshot(i);
        }
        return;
    }

    if (id >= ACT_PL_FC_ITEM && id < ACT_PL_FC_ITEM + MAX_FCURVES) {
        int i = id - ACT_PL_FC_ITEM;
        if (i < g_ui.fc_n) {
            bool was_fc = g_ui.prof_in_fcurves && !g_ui.prof_in_edit;
            g_ui.prof_in_fcurves = true;
            g_ui.prof_in_edit = false;
            if (was_fc && i == g_ui.fc_sel)
                apply_selected();
            else
                pp_select_fcurve(i);
        }
        return;
    }

    if (id >= ACT_PL_FIELD && id < ACT_PL_FIELD + SF_COUNT) {
        if (g_ui.prof_n <= 0 || g_ui.prof_sel >= g_ui.prof_n)
            return;
        g_ui.prof_in_fcurves = false;
        int f = id - ACT_PL_FIELD;
        if (!g_ui.prof_in_edit) {
            pp_sync_edit_from_sel();
            g_ui.prof_in_edit = true;
            g_ui.prof_edit_sel = f;
        } else if (g_ui.prof_edit_sel == f) {
            pp_step_field(&g_ui.prof_edit, g_ui.hw, f, +1);
        } else {
            g_ui.prof_edit_sel = f;
        }
        return;
    }

    if (id >= ACT_PL_FC_FIELD && id < ACT_PL_FC_FIELD + FCF_COUNT) {
        if (g_ui.fc_n <= 0 || g_ui.fc_sel >= g_ui.fc_n)
            return;
        g_ui.prof_in_fcurves = true;
        int row = id - ACT_PL_FC_FIELD;
        if (!g_ui.prof_in_edit) {
            pp_sync_fc_edit_from_sel();
            g_ui.prof_in_edit = true;
            g_ui.fc_edit_sel = row;
        } else if (g_ui.fc_edit_sel == row) {
            pp_fc_step_row(&g_ui.fc_edit, g_ui.hw, row, 0, +5);
        } else {
            g_ui.fc_edit_sel = row;
        }
        return;
    }

    switch (id) {
    case ACT_PL_BTN_EDIT:
        if (g_ui.prof_in_fcurves) {
            if (g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
                pp_sync_fc_edit_from_sel();
                g_ui.prof_in_edit = true;
            }
        } else if (g_ui.prof_n > 0 && g_ui.prof_sel < g_ui.prof_n) {
            pp_sync_edit_from_sel();
            g_ui.prof_in_edit = true;
        }
        break;
    case ACT_PL_BTN_SAVE:
        if (g_ui.prof_in_edit) {
            if (g_ui.prof_in_fcurves)
                pp_save_edited_fcurve(false);
            else
                pp_save_edited_snapshot(false);
        }
        break;
    case ACT_PL_BTN_SKIP:
        if (g_ui.prof_in_edit) {
            if (g_ui.prof_in_fcurves)
                pp_fc_toggle_skip(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel);
            else
                pp_toggle_skip_field(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel);
        }
        break;
    case ACT_PL_BTN_CURV:
        if (g_ui.prof_in_edit) {
            if (g_ui.prof_in_fcurves)
                pp_fc_capture_live(&g_ui.fc_edit, g_ui.hw, g_ui.fc_edit_sel);
            else
                pp_capture_live_curve(&g_ui.prof_edit, g_ui.hw, g_ui.prof_edit_sel);
        }
        break;
    case ACT_PL_BTN_OPEN:
        if (g_ui.prof_in_fcurves && g_ui.fc_n > 0 && g_ui.fc_sel < g_ui.fc_n) {
            const fcurve_meta_t *fm = g_ui.prof_in_edit
                ? &g_ui.fc_edit : &pp_fc_meta[g_ui.fc_sel];
            pp_fc_open_in_graph(fm, g_ui.fcurves[g_ui.fc_sel]);
        }
        break;
    case ACT_PL_BTN_BACK:
        if (g_ui.prof_in_edit) {
            if (g_ui.prof_in_fcurves && g_ui.fc_edit_dirty)
                pp_sync_fc_edit_from_sel();
            else if (!g_ui.prof_in_fcurves && g_ui.prof_edit_dirty)
                pp_sync_edit_from_sel();
            g_ui.prof_in_edit = false;
        }
        break;
    default:
        break;
    }
}
