#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "profile_internal.h"
#include "cmds.h"
#include "control.h"
#include "fan.h"
#include "settings.h"
#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/* ---- delete / rename / note -------------------------------------------- */

bool profile_exists(const char *name)
{
    if (!name || !name[0])
        return false;
    char path[520];
    prof_path(name, path, sizeof(path));
    return ut_path_exists(path);
}

int profile_delete(const char *name)
{
    char safe[PROFILE_NAME_MAX], path[520];
    profile_sanitize_name(name, safe, sizeof(safe));
    prof_path(safe, path, sizeof(path));
    if (unlink(path) == 0) {
        prof_cleanup_empty_group_dir(path);
        settings_on_snapshot_deleted(safe);
        ut_log("snapshot deleted: %s", safe);
        return 0;
    }
    return -1;
}

int profile_rename(const char *old_name, const char *new_name)
{
    char old_safe[PROFILE_NAME_MAX], safe[PROFILE_NAME_MAX];
    char oldp[520], newp[520];
    profile_sanitize_name(old_name, old_safe, sizeof(old_safe));
    prof_path(old_safe, oldp, sizeof(oldp));
    profile_sanitize_name(new_name, safe, sizeof(safe));
    prof_path(safe, newp, sizeof(newp));
    if (ut_path_exists(newp)) {
        ut_log("snapshot rename: '%s' already exists", safe);
        return -1;
    }
    prof_mkdir_parent(newp);
    if (rename(oldp, newp) != 0)
        return -1;
    prof_cleanup_empty_group_dir(oldp);
    settings_on_snapshot_renamed(old_safe, safe);
    ut_log("snapshot renamed: %s -> %s", old_safe, safe);
    return 0;
}

static bool note_append(char *out, size_t n, size_t *off,
                        const char *fmt, ...)
{
    if (*off > n - 2)
        *off = n - 2;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *off, n - *off, fmt, ap);
    va_end(ap);
    bool fit = (w >= 0 && (size_t)w < n - *off);
    if (w > 0)
        *off += (size_t)w;
    if (*off > n - 2)
        *off = n - 2;
    return fit;
}

int profile_set_note(const char *name, const char *note)
{
    char path[520];
    prof_path(name, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    char out[4096] = "";
    size_t off = 0;
    char line[512];
    bool inserted = !(note && note[0]);
    bool lost = false;
    int r;
    while ((r = ut_fgets_full(line, sizeof(line), f)) != 0) {
        if (r < 0) {
            lost = true;
            break;
        }
        char *s = ut_trim(line);
        if (!strncmp(s, "# note:", 7))
            continue;
        if (!inserted && s[0] && s[0] != '#') {
            if (!note_append(out, sizeof(out), &off, "# note: %s\n", note))
                lost = true;
            inserted = true;
        }
        if (!note_append(out, sizeof(out), &off, "%s\n", s))
            lost = true;
        if (lost)
            break;
    }
    fclose(f);
    if (lost) {
        ut_log("snapshot note: %s not saved (file would not round-trip)", name);
        return -1;
    }

    char tmp[544];
    f = ut_atomic_begin(path, tmp, sizeof(tmp));
    if (!f)
        return -1;
    fputs(out, f);
    if (ut_atomic_commit(f, tmp, path) != 0)
        return -1;
    ut_log("snapshot note: %s %s", name, note && note[0] ? "set" : "cleared");
    return 0;
}

/* ---- summary / metadata parse / live diff ------------------------------ */

void profile_meta_summary(const profile_meta_t *m, char *out, size_t n)
{
    char head[96] = "";
    if (m->note[0] || m->saved[0]) {
        char date[16] = "";
        if (strlen(m->saved) >= 16)
            snprintf(date, sizeof(date), "%.5s %.5s", m->saved + 5, m->saved + 11);
        snprintf(head, sizeof(head), "%s%s%s · ", date,
                 date[0] && m->note[0] ? " " : "", m->note);
    }
    char hz[16], bat[16], pl[48] = "";
    if (m->hz > 0) snprintf(hz, sizeof(hz), "%dHz", m->hz);
    else snprintf(hz, sizeof(hz), "-");
    if (m->bat > 0) snprintf(bat, sizeof(bat), "bat %d%%", m->bat);
    else snprintf(bat, sizeof(bat), "bat -");
    if (m->pl_off == 1)
        snprintf(pl, sizeof(pl), " · pl off");
    else if (m->pl_preset[0])
        snprintf(pl, sizeof(pl), " · %s", m->pl_preset);
    else if (m->pl_n == 2 && m->pl1 > 0 && m->pl2 > 0)
        snprintf(pl, sizeof(pl), " · %d/%dW", m->pl1, m->pl2);
    else if (m->pl1 > 0 && m->pl2 > 0 && m->pl3 > 0)
        snprintf(pl, sizeof(pl), " · %d/%d/%dW", m->pl1, m->pl2, m->pl3);

    char tctl[28] = "";
    if (m->cpu_temp == -1)
        snprintf(tctl, sizeof(tctl), " · temp off");
    else if (m->cpu_temp > 0)
        snprintf(tctl, sizeof(tctl), " · temp %d°C", m->cpu_temp);

    char aura[16] = "";
    if (m->aura[0]) {
        char hex[16];
        if (profile_aura_split(m->aura, NULL, 0, hex, sizeof(hex)) == 0)
            snprintf(aura, sizeof(aura), " · #%.6s", hex);
    }

    snprintf(out, n, "%s%s · %s · %s · kbd %s%s%s%s", head,
             m->profile[0] ? m->profile : "-", hz, bat,
             m->kbd[0] ? m->kbd : "-", aura, pl, tctl);
}

int profile_summary(const char *name, char *out, size_t n)
{
    profile_meta_t m;
    if (profile_meta_parse(name, &m) != 0)
        return -1;
    profile_meta_summary(&m, out, n);
    return 0;
}

static void record_grp_override(profile_meta_t *m, const char *tok, int mhz)
{
    if (!tok || !tok[0] || mhz <= 0)
        return;
    for (int i = 0; i < m->grp_n; i++) {
        if (ut_ascii_ieq(m->grp_tok[i], tok)) {
            m->grp_mhz[i] = mhz;
            return;
        }
    }
    if (m->grp_n < PROFILE_GRP_MAX) {
        snprintf(m->grp_tok[m->grp_n], sizeof(m->grp_tok[0]), "%s", tok);
        m->grp_mhz[m->grp_n] = mhz;
        m->grp_n++;
    }
}

static void record_core_override(profile_meta_t *m, int id, int mhz)
{
    if (id < 0 || id >= HW_CPU_MAX || mhz <= 0)
        return;
    for (int i = 0; i < m->core_n; i++) {
        if (m->core_ids[i] == id) {
            m->core_mhz[i] = mhz;
            return;
        }
    }
    if (m->core_n < HW_CPU_MAX) {
        m->core_ids[m->core_n] = id;
        m->core_mhz[m->core_n] = mhz;
        m->core_n++;
    }
}

/* stage "<mhz>" on one physical core (canonical primary thread id) or on a
 * whole group tier (`group <tok> <mhz>`, clearing any earlier per-core
 * exceptions inside that group so later rules always win) */
static int core_rule_store(profile_meta_t *m, const hw_state_t *hw,
                           bool by_grp, int sel, int mhz)
{
    if (!by_grp) {
        if (!hw_cpu_present(hw, sel))
            return -1;
        int cid = hw_cpu_canonical(hw, sel);
        int sib = hw_cpu_sibling(hw, cid);
        /* drop any stale sibling entry before recording */
        if (sib >= 0 && sib != cid) {
            int w = 0;
            for (int i = 0; i < m->core_n; i++) {
                if (m->core_ids[i] != sib) {
                    m->core_ids[w] = m->core_ids[i];
                    m->core_mhz[w] = m->core_mhz[i];
                    w++;
                }
            }
            m->core_n = w;
        }
        record_core_override(m, cid, mhz);
        return 0;
    }
    if (hw->topo_odd || hw->core_n <= 0 || sel < 0 || sel >= hw->grp_n)
        return -1;
    int present_in_grp = 0;
    for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
        if (hw->core_grp[k] == sel && hw_cpu_present(hw, hw->core_cpu[k]))
            present_in_grp++;
    }
    if (present_in_grp == 0)
        return -1;

    /* Remove any earlier per-core exceptions belonging to group `sel` */
    int w = 0;
    for (int i = 0; i < m->core_n; i++) {
        int k = hw_cpu_to_core(hw, m->core_ids[i]);
        if (k >= 0 && hw->core_grp[k] == sel)
            continue;
        m->core_ids[w] = m->core_ids[i];
        m->core_mhz[w] = m->core_mhz[i];
        w++;
    }
    m->core_n = w;
    /* Also replace any alias token that resolves to the same group */
    int gw = 0;
    for (int i = 0; i < m->grp_n; i++) {
        if (hw_grp_resolve(hw, m->grp_tok[i]) == sel)
            continue;
        if (gw != i) {
            memmove(m->grp_tok[gw], m->grp_tok[i], sizeof(m->grp_tok[0]));
            m->grp_mhz[gw] = m->grp_mhz[i];
        }
        gw++;
    }
    m->grp_n = gw;
    record_grp_override(m, hw_grp_token(hw, sel), mhz);
    return 0;
}

int profile_core_rule(profile_meta_t *m, const hw_state_t *hw, const char *spec,
                      char *err, size_t errn)
{
    if (err && errn)
        err[0] = '\0';
    if (!m || !hw || !spec || !spec[0] || strlen(spec) >= 256) {
        if (err && errn)
            snprintf(err, errn, "cpu ceiling: empty rule");
        return -1;
    }
    char text[256];
    snprintf(text, sizeof(text), "%s", spec);

    /* stage everything in a copy: one bad rule must change nothing */
    profile_meta_t t = *m;
    const int lo = hw->cpu_mhz_min > 0 ? hw->cpu_mhz_min : 100;
    const int hi = hw->cpu_mhz_max > 0 ? hw->cpu_mhz_max : 10000;
    const char *bad = NULL;
    const char *bad_part = NULL;
    int rules = 0;

    char *save = NULL;
    for (char *part = strtok_r(text, ",;", &save); part && !bad;
         part = strtok_r(NULL, ",;", &save)) {
        char *s = ut_trim(part);
        if (!*s)
            continue;
        char w1[24] = {0}, gtok[16] = {0}, extra[8] = {0};
        int sel = 0, mhz = 0;
        if (ut_ascii_ieq(s, "max")) {
            t.freq = hi;
        } else if (ut_ascii_ieq(s, "clear")) {
            t.grp_n = 0;
            t.core_n = 0;
            hw_topology_fingerprint(hw, t.topo, sizeof(t.topo));
        } else if (sscanf(s, "%23s %d %d %7s", w1, &sel, &mhz, extra) == 3 &&
                   ut_ascii_ieq(w1, "core")) {
            mhz = ut_clamp_i(mhz, lo, hi);
            if (sel < 0 || core_rule_store(&t, hw, false, sel, mhz) != 0) {
                bad = "no such cpu";
                bad_part = s;
            }
        } else if (sscanf(s, "%23s %15s %d %7s", w1, gtok, &mhz, extra) == 3 &&
                   ut_ascii_ieq(w1, "group")) {
            int g = hw_grp_resolve(hw, gtok);
            mhz = ut_clamp_i(mhz, lo, hi);
            if (g < 0 || core_rule_store(&t, hw, true, g, mhz) != 0) {
                bad = "no such group";
                bad_part = s;
            }
        } else if (sscanf(s, "%d %7s", &mhz, extra) == 1) {
            t.freq = ut_clamp_i(mhz, lo, hi);
        } else {
            bad = "expected <mhz> | core <cpu-id> <mhz> | group <name|n> <mhz> | max | clear";
            bad_part = s;
        }
        if (!bad)
            rules++;
    }
    if (bad) {
        if (err && errn)
            snprintf(err, errn, "cpu ceiling: '%.32s' — %s", bad_part, bad);
        return -1;
    }
    if (!rules) {
        if (err && errn)
            snprintf(err, errn, "cpu ceiling: empty rule");
        return -1;
    }
    profile_meta_compact(hw, &t);
    *m = t;
    return 0;
}

int profile_meta_parse(const char *name, profile_meta_t *m)
{
    char path[520];
    prof_path(name, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    profile_meta_init(m);
    char line[512];
    int r;
    while ((r = ut_fgets_full(line, sizeof(line), f)) != 0) {
        if (r < 0) {
            ut_log("snapshot '%s': overlong line skipped", name);
            continue;
        }
        char *s = ut_trim(line);
        if (!strncmp(s, "# saved:", 8)) {
            snprintf(m->saved, sizeof(m->saved), "%.*s",
                     (int)sizeof(m->saved) - 1, ut_trim(s + 8));
        } else if (!strncmp(s, "# device:", 9)) {
            snprintf(m->device, sizeof(m->device), "%.*s",
                     (int)sizeof(m->device) - 1, ut_trim(s + 9));
        } else if (!strncmp(s, "# topo:", 7)) {
            snprintf(m->topo, sizeof(m->topo), "%.*s",
                     (int)sizeof(m->topo) - 1, ut_trim(s + 7));
        } else if (!strncmp(s, "# note:", 7)) {
            snprintf(m->note, sizeof(m->note), "%.*s",
                     (int)sizeof(m->note) - 1, ut_trim(s + 7));
        } else if (ut_ascii_ineq(s, "freq core ", 10)) {
            int cid = -1, cmhz = 0;
            if (sscanf(s + 10, "%d %d", &cid, &cmhz) == 2)
                record_core_override(m, cid, cmhz);
        } else if (ut_ascii_ineq(s, "freq group ", 11)) {
            char gtok[16] = {0};
            int gmhz = 0;
            if (sscanf(s + 11, "%15s %d", gtok, &gmhz) == 2)
                record_grp_override(m, gtok, gmhz);
        } else if (ut_ascii_ineq(s, "fan-curve", 9)) {
            char which[8] = {0}, t[64] = {0}, p[64] = {0};
            if (sscanf(s + 9, " %7s = %63s %63s", which, t, p) != 3)
                continue;
            if (ut_ascii_ieq(which, "cpu")) {
                snprintf(m->fan_cpu_t, sizeof(m->fan_cpu_t), "%s", t);
                snprintf(m->fan_cpu_p, sizeof(m->fan_cpu_p), "%s", p);
            } else if (ut_ascii_ieq(which, "gpu")) {
                snprintf(m->fan_gpu_t, sizeof(m->fan_gpu_t), "%s", t);
                snprintf(m->fan_gpu_p, sizeof(m->fan_gpu_p), "%s", p);
            } else if (ut_ascii_ieq(which, "mid")) {
                snprintf(m->fan_mid_t, sizeof(m->fan_mid_t), "%s", t);
                snprintf(m->fan_mid_p, sizeof(m->fan_mid_p), "%s", p);
            }
        } else {
            char *eq = strchr(s, '=');
            if (!eq)
                continue;
            *eq = '\0';
            char *key = ut_trim(s);
            char *val = ut_trim(eq + 1);
            if (ut_ascii_ieq(key, "profile"))
                snprintf(m->profile, sizeof(m->profile), "%s", val);
            else if (ut_ascii_ieq(key, "epp"))
                snprintf(m->epp, sizeof(m->epp), "%s", val);
            else if (ut_ascii_ieq(key, "freq")) {
                int cid = -1, cmhz = 0;
                char gtok[16] = {0};
                if (ut_ascii_ineq(val, "core ", 5) &&
                    sscanf(val + 5, "%d %d", &cid, &cmhz) == 2)
                    record_core_override(m, cid, cmhz);
                else if (ut_ascii_ineq(val, "group ", 6) &&
                         sscanf(val + 6, "%15s %d", gtok, &cmhz) == 2)
                    record_grp_override(m, gtok, cmhz);
                else if (!ut_ascii_ineq(val, "core", 4) &&
                         !ut_ascii_ineq(val, "group", 5))
                    m->freq = atoi(val);
            } else if (ut_ascii_ieq(key, "hz"))
                m->hz = atoi(val);
            else if (ut_ascii_ieq(key, "battery"))
                m->bat = atoi(val);
            else if (ut_ascii_ieq(key, "kbd"))
                snprintf(m->kbd, sizeof(m->kbd), "%s", val);
            else if (ut_ascii_ieq(key, "aura"))
                profile_aura_normalize(val, m->aura, sizeof(m->aura));
            else if (ut_ascii_ieq(key, "ac-profile"))
                m->asusd_ac = prof_asusd_value(val);
            else if (ut_ascii_ieq(key, "battery-profile"))
                m->asusd_bat = prof_asusd_value(val);
            else if (ut_ascii_ieq(key, "panel-od"))
                m->panel_od = cmd_parse_bool(val);
            else if (ut_ascii_ieq(key, "cpu-boost"))
                m->cpu_boost = cmd_parse_bool(val);
            else if (ut_ascii_ieq(key, "gpu-clock")) {
                if (ut_ascii_ieq(val, "reset") || ut_ascii_ieq(val, "off"))
                    m->gpu_clock = 0;
                else {
                    int gc = atoi(val);
                    if (gc > 0)
                        m->gpu_clock = gc;
                }
            } else if (ut_ascii_ieq(key, "cpu-temp")) {
                if (ut_ascii_ieq(val, "off") || ut_ascii_ieq(val, "reset")) {
                    m->cpu_temp = -1;
                } else {
                    int ct = atoi(val);
                    if (ct >= 50 && ct <= 115)
                        m->cpu_temp = ct;
                }
            } else if (ut_ascii_ieq(key, "pl")) {
                int a = 0, b = 0, c = 0;
                char extra[8] = {0};
                if (ut_ascii_ieq(val, "off")) {
                    m->pl_off = 1;
                    m->pl_preset[0] = '\0';
                    m->pl_n = 0; m->pl1 = m->pl2 = m->pl3 = 0;
                } else if (ut_ascii_ieq(val, "Q45")) {
                    m->pl_off = -1;
                    snprintf(m->pl_preset, sizeof(m->pl_preset), "Q45");
                    m->pl_n = 0; m->pl1 = 45; m->pl2 = 55; m->pl3 = 55;
                } else if (ut_ascii_ieq(val, "B60")) {
                    m->pl_off = -1;
                    snprintf(m->pl_preset, sizeof(m->pl_preset), "B60");
                    m->pl_n = 0; m->pl1 = 60; m->pl2 = 75; m->pl3 = 75;
                } else if (ut_ascii_ieq(val, "P80")) {
                    m->pl_off = -1;
                    snprintf(m->pl_preset, sizeof(m->pl_preset), "P80");
                    m->pl_n = 0; m->pl1 = 80; m->pl2 = 80; m->pl3 = 80;
                } else if (sscanf(val, " %d , %d , %d %7s", &a, &b, &c, extra) == 3 &&
                           a > 0 && b > 0 && c > 0) {
                    m->pl_off = -1;
                    m->pl_preset[0] = '\0';
                    m->pl_n = 3; m->pl1 = a; m->pl2 = b; m->pl3 = c;
                } else if (sscanf(val, " %d , %d %7s", &a, &b, extra) == 2 &&
                           a > 0 && b > 0) {
                    m->pl_off = -1;
                    m->pl_preset[0] = '\0';
                    m->pl_n = 2; m->pl1 = a; m->pl2 = b; m->pl3 = 0;
                }
            } else if (ut_ascii_ieq(key, "fan_cpu"))
                m->fan_cpu_on = atoi(val) ? 1 : 0;
            else if (ut_ascii_ieq(key, "fan_gpu"))
                m->fan_gpu_on = atoi(val) ? 1 : 0;
            else if (ut_ascii_ieq(key, "fan_mid"))
                m->fan_mid_on = atoi(val) ? 1 : 0;
        }
    }
    fclose(f);
    return 0;
}

bool profile_aura_differs(const hw_state_t *hw, const char *aura)
{
    if (!aura || !aura[0] || !hw->has_aura)
        return false;
    char eff[32], hex[8];
    if (profile_aura_split(aura, eff, sizeof(eff), hex, sizeof(hex)) != 0)
        return false;
    int want_num = hw_aura_mode_num(eff);
    if (want_num < 0)
        return false;
    /* rainbow-cycle (2), rainbow-wave (3), rain (5) ignore colour1 */
    bool uses_colour = want_num != 2 && want_num != 3 && want_num != 5;
    if (hw->aura_mode >= 0) {
        if (hw->aura_mode != want_num)
            return true;
        return uses_colour && hw->aura_rgb >= 0 &&
               (int)strtol(hex, NULL, 16) != hw->aura_rgb;
    }
    if (hw->aura_mode == HW_AURA_MODE_NONSTATIC) {
        if (want_num == HW_AURA_MODE_STATIC)
            return true;
        return uses_colour && hw->aura_rgb >= 0 &&
               (int)strtol(hex, NULL, 16) != hw->aura_rgb;
    }
    return false;
}

static int curve_differs(const char *t, const char *p, const fan_curve_t *live)
{
    fan_curve_t fc, fc8, lv8;
    if (!t[0] || !p[0])
        return 0;
    if (fan_from_csv(&fc, t, p) < 0)
        return 1;
    fan_to_hw8(&fc, &fc8);
    fan_to_hw8(live, &lv8);
    return fan_curves_equal(&fc8, &lv8) ? 0 : 1;
}

bool profile_cores_differ(const hw_state_t *hw, const profile_meta_t *m)
{
    if (!hw || !m || hw->cpu_n <= 0)
        return false;
    if (profile_freq_incompatible(hw, m, NULL, 0))
        return true;

    bool has_sub = (m->grp_n > 0 || m->core_n > 0);
    if (!has_sub) {
        if (m->freq <= 0)
            return false;
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int id = hw->cpu_ids[c];
            int want = prof_eff_mhz_for_cpu(hw, id, m->freq);
            if (id >= 0 && id < HW_CPU_MAX && hw->cpu_mhz_core[id] > 0 &&
                hw->cpu_mhz_core[id] + 2 < want)
                return true;
        }
        return false;
    }

    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
        int id = hw->cpu_ids[c];
        if (id < 0 || id >= HW_CPU_MAX || hw->cpu_mhz_core[id] <= 0)
            continue;
        int want = m->freq > 0 ? m->freq : 0;
        int k = hw_cpu_to_core(hw, id);
        if (k >= 0) {
            int g = hw->core_grp[k];
            for (int i = 0; i < m->grp_n && i < PROFILE_GRP_MAX; i++) {
                if (m->grp_mhz[i] > 0 &&
                    hw_grp_resolve(hw, m->grp_tok[i]) == g)
                    want = m->grp_mhz[i];
            }
            for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
                if (m->core_mhz[i] > 0 &&
                    hw_cpu_to_core(hw, m->core_ids[i]) == k)
                    want = m->core_mhz[i];
            }
        } else {
            for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
                if (m->core_ids[i] == id && m->core_mhz[i] > 0)
                    want = m->core_mhz[i];
            }
        }
        want = prof_eff_mhz_for_cpu(hw, id, want);
        if (want > 0 && abs(hw->cpu_mhz_core[id] - want) > 2)
            return true;
    }
    return false;
}

static int diff_collect(const hw_state_t *hw, const profile_meta_t *m,
                        char *labels, size_t lcap)
{
    size_t off = 0;
    int ndiff = 0;
    if (labels && lcap > 0)
        labels[0] = '\0';

#define ADD_LABEL(lbl)                                                       \
    do {                                                                     \
        if (labels && lcap > off) {                                          \
            int wl = snprintf(labels + off, lcap - off, "%s%s",              \
                              ndiff ? " · " : "", lbl);                      \
            if (wl > 0 && (size_t)wl < lcap - off)                           \
                off += (size_t)wl;                                           \
        }                                                                    \
        ndiff++;                                                             \
    } while (0)

    if (m->profile[0] && !ut_ascii_ieq(m->profile, hw_profile_name(hw->profile)))
        ADD_LABEL("profile");
    if (m->epp[0] && hw->epp != HW_EPP_UNKNOWN &&
        !ut_ascii_ieq(m->epp, hw_epp_name(hw->epp)))
        ADD_LABEL("epp");
    if (m->freq > 0 && hw->cpu_mhz_limit > 0 && abs(m->freq - hw->cpu_mhz_limit) > 2)
        ADD_LABEL("freq");
    if (profile_cores_differ(hw, m))
        ADD_LABEL("cores");
    if (m->hz > 0 && hw->hz_cur > 0 && m->hz != hw->hz_cur)
        ADD_LABEL("hz");
    if (m->bat > 0 && hw->bat_limit > 0 && m->bat != hw->bat_limit)
        ADD_LABEL("battery");
    if (m->kbd[0] && !ut_ascii_ieq(m->kbd, hw_kbd_name(hw->kbd)))
        ADD_LABEL("kbd");
    if (profile_aura_differs(hw, m->aura))
        ADD_LABEL("aura");
    if (m->asusd_ac >= -1 && hw->asusd_ac >= -1 && m->asusd_ac != hw->asusd_ac)
        ADD_LABEL("asusd-ac");
    if (m->asusd_bat >= -1 && hw->asusd_bat >= -1 &&
        m->asusd_bat != hw->asusd_bat)
        ADD_LABEL("asusd-bat");
    if (m->panel_od >= 0 && m->panel_od != (int)hw->panel_od)
        ADD_LABEL("panel-od");
    if (m->cpu_boost >= 0 && m->cpu_boost != (int)hw->cpu_boost)
        ADD_LABEL("cpu-boost");
    if (m->gpu_clock >= 0 && m->gpu_clock != hw->gpu_clock_lock)
        ADD_LABEL("gpu-clock");
    if (m->pl_off == 1 && !hw->pl_off) {
        ADD_LABEL("pl");
    } else if (m->pl1 > 0) {
        int host_n = (hw->pl_n == 2) ? 2 : 3;
        bool arity_bad = (!m->pl_preset[0] &&
                          (m->pl_n == 2 || m->pl_n == 3) &&
                          m->pl_n != host_n);
        if (arity_bad) {
            ADD_LABEL("pl");
        } else if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3)) {
            bool diff = (m->pl1 != hw->pl1 || m->pl2 != hw->pl2);
            if (host_n != 2 && m->pl3 > 0 && m->pl3 != hw->pl3)
                diff = true;
            if (diff)
                ADD_LABEL("pl");
        }
    }
    if (m->cpu_temp != 0) {
        int live_ct = hw->cpu_temp_lim > 0 ? hw->cpu_temp_lim
                    : (hw->cpu_temp_set_valid ? hw->cpu_temp_set_c : -1);
        int want_ct = m->cpu_temp;
        if (want_ct == -1) {
            int hi = CTRL_CPU_TEMP_MAX;
            want_ct = ctrl_cpu_temp_range(hw, NULL, &hi) ? hi : -1;
        }
        if (live_ct > 0 && want_ct > 0 && live_ct != want_ct)
            ADD_LABEL("cpu-temp");
    }
    if (m->fan_cpu_on >= 0 && m->fan_cpu_on != (int)hw->fan_cpu_on)
        ADD_LABEL("fan-cpu");
    if (m->fan_gpu_on >= 0 && m->fan_gpu_on != (int)hw->fan_gpu_on)
        ADD_LABEL("fan-gpu");
    if (hw->has_fan_mid && m->fan_mid_on >= 0 && m->fan_mid_on != (int)hw->fan_mid_on)
        ADD_LABEL("fan-mid");
    if (m->fan_cpu_on != 0 && curve_differs(m->fan_cpu_t, m->fan_cpu_p, &hw->fan_cpu))
        ADD_LABEL("curve-cpu");
    if (m->fan_gpu_on != 0 && curve_differs(m->fan_gpu_t, m->fan_gpu_p, &hw->fan_gpu))
        ADD_LABEL("curve-gpu");
    if (hw->has_fan_mid && m->fan_mid_on != 0 &&
        curve_differs(m->fan_mid_t, m->fan_mid_p, &hw->fan_mid))
        ADD_LABEL("curve-mid");

#undef ADD_LABEL
    return ndiff;
}

int profile_meta_diff_count(const hw_state_t *hw, const profile_meta_t *m)
{
    return diff_collect(hw, m, NULL, 0);
}

void profile_meta_diff(const hw_state_t *hw, const profile_meta_t *m,
                       char *out, size_t n)
{
    char labels[160];
    int ndiff = diff_collect(hw, m, labels, sizeof(labels));
    if (ndiff == 0)
        snprintf(out, n, "≡ live");
    else
        snprintf(out, n, "Δ %s", labels);
}

