#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ui_internal.h"
#include "../control.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Per-core frequency editor overlay (daeboard pattern). Limits stage
 * per thread id in cf_staged[] and SURVIVE closing — they ride the
 * POWER Apply (single write door): the worker's write half is
 * cf_apply_staged (read-back verified in ctrl_set_cpu_max_mhz_core);
 * 'w'/Apply here just closes the overlay and spawns that apply.
 * POWER's global CPU-limit row writes first, then these — the specific
 * intent wins, nothing is overwritten.
 *
 * Two presentations:
 *  - CORE mode (topology known): physical cores as c0·16 cells under
 *    CCD headers (L3 groups). Editing a cell stages BOTH threads of
 *    the core — the kernel treats them as one physical core anyway.
 *    With a header selected, h/l/t/o/a operate on the whole CCD.
 *    'a' = apply the selected value to its CCD, 'A' = to every core.
 *  - CPU mode (topo_odd fallback): the per-thread grid over the real
 *    present ids, exactly as before the topology work. */

enum {
    ACT_CF_CELL = 1,       /* + entry (grid position, incl. unmapped rows) */
    ACT_CF_WRITE = 1000,   /* stay clear of 1 + HW_CPU_MAX + CF_ABSENT_MAX */
    ACT_CF_REVERT,
};

/* ---- shared ------------------------------------------------------------ */

/* Snapshot mode (the `4 Snapshots` editor, CPU-ceiling row): the same grid
 * and keys, but over prof_cf_staged[] — what the .ctr will replay —
 * instead of POWER's cf_staged[]. Nothing here reaches hardware, and
 * because the two pools are separate a snapshot edit can never show up
 * as a pending POWER write. Leaving folds the staged threads back into
 * the snapshot model. */
static bool cf_snapshot_mode(void)
{
    return g_ui.prof_in_cores;
}

/* the pool the grid writes to in the current mode */
static int *cf_pool(void)
{
    return cf_snapshot_mode() ? g_ui.prof_cf_staged : g_ui.cf_staged;
}

static int cf_clamp_for(int id, int v)
{
    hw_state_t *hw = g_ui.hw;
    int lo = hw_cpu_min_mhz_for(hw, id);
    int hi = hw_cpu_max_mhz_for(hw, id);
    if (hi > 0)
        v = ut_clamp_i(v, lo > 0 ? lo : 100, hi);
    return v;
}

static bool cf_is_capped(int id, int val)
{
    int cmax = hw_cpu_max_mhz_for(g_ui.hw, id);
    return cmax > 0 && val > 0 && val + 2 < cmax;
}

/* value of a thread nobody staged: the live ceiling, or in a snapshot
 * the aggregate the snapshot would write over every thread (clamped to core max) */
static int cf_base(int id)
{
    if (cf_snapshot_mode()) {
        int ceiling = g_ui.prof_edit.freq;
        if (ceiling > 0 && hw_cpu_present(g_ui.hw, id)) {
            int cmax = hw_cpu_max_mhz_for(g_ui.hw, id);
            return (cmax > 0 && ceiling > cmax) ? cmax : ceiling;
        }
    }
    return g_ui.hw->cpu_mhz_core[id];
}

static int cf_eff(int id)
{
    if (id < 0 || id >= HW_CPU_MAX)
        return 0;
    return cf_pool()[id] > 0 ? cf_pool()[id] : cf_base(id);
}

static void cf_revert(void)
{
    memset(g_ui.cf_staged, 0, sizeof(g_ui.cf_staged));
}

/* leaving the view with a grid open: POWER keeps its staging (it rides
 * the next Apply), a snapshot grid is simply dropped — the edit it
 * belonged to is discarded with the editor */
void editor_corefreq_close(void)
{
    if (cf_snapshot_mode()) {
        panel_profiles_cores_close(false);
        return;
    }
    g_ui.cf_input_active = 0;
    g_ui.pw_in_cores = false;
}

/* POWER's revert drops core staging too — one pool, one revert */
void cf_reset_staging(void)
{
    cf_revert();
    /* a snapshot grid cannot be open while an apply starts, but its pool
     * must never outlive the edit either way */
    memset(g_ui.prof_cf_staged, 0, sizeof(g_ui.prof_cf_staged));
    g_ui.prof_cf_absent_n = 0;
    g_ui.prof_in_cores = false;
    pw_recompute_dirty();
}

/* leaving the grid: a snapshot one keeps what was staged */
static void cf_leave(void)
{
    g_ui.cf_input_active = 0;
    if (cf_snapshot_mode()) {
        panel_profiles_cores_close(true);
        return;
    }
    g_ui.pw_in_cores = false;
}

/* ---- entry walk (navigation + mouse share one numbering) ---------------
 * CORE mode: per ccd group g — an optional header row (only when there
 * is more than one group), then that group's cores in core order.
 * CPU mode: entries are the cpu grid positions 0..cpu_n-1. */

static bool cf_core_mode(void)
{
    hw_state_t *hw = g_ui.hw;
    return !hw->topo_odd && hw->core_n > 0;
}

static int cf_live_entries(void)
{
    hw_state_t *hw = g_ui.hw;
    if (!cf_core_mode()) {
        int n = hw->cpu_n;
        return n > 0 && n <= HW_CPU_MAX ? n : 0;
    }
    int hdrs = hw->grp_n > 1 ? hw->grp_n : 0;
    return hdrs + hw->core_n;
}

static int cf_absent_entries(void)
{
    if (!cf_snapshot_mode() || g_ui.prof_cf_absent_n <= 0)
        return 0;
    return g_ui.prof_cf_absent_n <= CF_ABSENT_MAX
               ? g_ui.prof_cf_absent_n : CF_ABSENT_MAX;
}

static int cf_entries(void)
{
    return cf_live_entries() + cf_absent_entries();
}

static void cf_absent_drop(int ai)
{
    int an = cf_absent_entries();
    if (ai < 0 || ai >= an)
        return;
    int kind = g_ui.prof_cf_absent_kind[ai];
    int id = g_ui.prof_cf_absent_id[ai];
    char tok[16];
    snprintf(tok, sizeof(tok), "%s", g_ui.prof_cf_absent_tok[ai]);
    for (int i = ai; i + 1 < an; i++) {
        g_ui.prof_cf_absent_kind[i] = g_ui.prof_cf_absent_kind[i + 1];
        g_ui.prof_cf_absent_id[i] = g_ui.prof_cf_absent_id[i + 1];
        snprintf(g_ui.prof_cf_absent_tok[i], sizeof(g_ui.prof_cf_absent_tok[0]),
                 "%s", g_ui.prof_cf_absent_tok[i + 1]);
        g_ui.prof_cf_absent_mhz[i] = g_ui.prof_cf_absent_mhz[i + 1];
    }
    g_ui.prof_cf_absent_n = an - 1;
    int tot = cf_entries();
    if (tot > 0 && g_ui.cf_sel >= tot)
        g_ui.cf_sel = tot - 1;
    else if (tot == 0)
        g_ui.cf_sel = 0;
    if (kind == 1)
        ut_log("core grid: dropped unmapped group '%s' rule", tok);
    else
        ut_log("core grid: dropped unmapped core %d rule", id);
}

/* entry -> core index; -1 = header row (*g_out = its group), -2 = bad */
static int cf_entry_at(int e, int *g_out)
{
    hw_state_t *hw = g_ui.hw;
    if (!cf_core_mode())
        return (e >= 0 && e < hw->cpu_n) ? e : -2;
    bool hdrs = hw->grp_n > 1;
    int seen = 0;
    for (int g = 0; g < hw->grp_n; g++) {
        if (hdrs) {
            if (e == seen) {
                if (g_out)
                    *g_out = g;
                return -1;
            }
            seen++;
        }
        for (int k = 0; k < hw->core_n; k++) {
            if (hw->core_grp[k] != g)
                continue;
            if (e == seen) {
                if (g_out)
                    *g_out = g;
                return k;
            }
            seen++;
        }
    }
    return -2;
}

/* ---- CORE mode helpers -------------------------------------------------- */

static int cf_core_a(int k)
{
    return g_ui.hw->core_cpu[k];
}

static int cf_core_b(int k)
{
    return g_ui.hw->core_sib[k]; /* -1 = no second thread */
}

/* stage v (clamped per-core when > 0) to both threads of core k */
static void cf_scope_stage(int k, int v)
{
    int *pool = cf_pool();
    int a = cf_core_a(k);
    int cv = v > 0 ? cf_clamp_for(a, v) : 0;
    pool[a] = cv;
    int b = cf_core_b(k);
    if (b >= 0)
        pool[b] = cv;
}

static bool cf_scope_diff(int k)
{
    hw_state_t *hw = g_ui.hw;
    int a = cf_core_a(k), b = cf_core_b(k);
    /* 0 = never staged/seeded (app start): NOT a pending write —
     * cf_staged is zero-initialised and the editor seeds on open */
    if (g_ui.cf_staged[a] != 0 && g_ui.cf_staged[a] != hw->cpu_mhz_core[a])
        return true;
    return b >= 0 && g_ui.cf_staged[b] != 0 &&
           g_ui.cf_staged[b] != hw->cpu_mhz_core[b];
}

/* value of the current selection; a header borrows its first core */
static int cf_sel_base(void)
{
    hw_state_t *hw = g_ui.hw;
    int g = 0;
    int k = cf_entry_at(g_ui.cf_sel, &g);
    if (k == -1) {
        for (int i = 0; i < hw->core_n; i++)
            if (hw->core_grp[i] == g)
                return cf_eff(cf_core_a(i));
        return hw->cpu_mhz_max;
    }
    return cf_eff(cf_core_a(k));
}

/* stage v to the selection's scope (one core, or a whole group header) */
static void cf_sel_apply(int v)
{
    hw_state_t *hw = g_ui.hw;
    int g = 0;
    int k = cf_entry_at(g_ui.cf_sel, &g);
    if (k == -1) {
        for (int i = 0; i < hw->core_n; i++)
            if (hw->core_grp[i] == g)
                cf_scope_stage(i, v);
    } else if (k >= 0) {
        cf_scope_stage(k, v);
    }
}

/* restore each core in the current selection to its own hardware max */
static void cf_sel_max(void)
{
    hw_state_t *hw = g_ui.hw;
    int g = 0;
    int k = cf_entry_at(g_ui.cf_sel, &g);
    if (k == -1) {
        for (int i = 0; i < hw->core_n; i++)
            if (hw->core_grp[i] == g)
                cf_scope_stage(i, hw_cpu_max_mhz_for(hw, cf_core_a(i)));
    } else if (k >= 0) {
        cf_scope_stage(k, hw_cpu_max_mhz_for(hw, cf_core_a(k)));
    }
}

/* stage v to every core of group g */
static void cf_group_stage(int g, int v)
{
    hw_state_t *hw = g_ui.hw;
    for (int i = 0; i < hw->core_n; i++)
        if (hw->core_grp[i] == g)
            cf_scope_stage(i, v);
}

/* ---- counts / write ------------------------------------------------------ */

int cf_staged_n(void)
{
    hw_state_t *hw = g_ui.hw;
    int n = 0;
    if (cf_core_mode()) {
        for (int k = 0; k < hw->core_n; k++)
            if (cf_scope_diff(k))
                n++;
    } else {
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int id = hw->cpu_ids[c];
            if (g_ui.cf_staged[id] != 0 &&
                g_ui.cf_staged[id] != hw->cpu_mhz_core[id])
                n++;
        }
    }
    return n;
}

static int cf_capped_count(void)
{
    hw_state_t *hw = g_ui.hw;
    int n = 0;
    if (cf_core_mode()) {
        for (int k = 0; k < hw->core_n; k++) {
            int a = cf_core_a(k);
            if (cf_is_capped(a, cf_eff(a)))
                n++;
        }
    } else {
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int id = hw->cpu_ids[c];
            if (cf_is_capped(id, cf_eff(id)))
                n++;
        }
    }
    return n;
}

/* Capture the per-core write set BEFORE any other POWER write runs:
 * "staged != live" is the user's explicit intent only against the
 * baseline at apply START — the global CPU-limit write legitimately
 * moves hw->cpu_mhz_core underneath, and a core whose staging merely
 * echoes the old baseline must not be "restored" over the new value
 * (live-caught: global 2200 + CCD1 2000 ended with CCD2 back at the
 * stale 2401). */
void cf_capture_staged(hw_state_t *hw, int ids[HW_CPU_MAX],
                       int vals[HW_CPU_MAX], int *n_out)
{
    int n = 0;
    if (cf_core_mode()) {
        for (int k = 0; k < hw->core_n && n + 1 < HW_CPU_MAX; k++) {
            if (!cf_scope_diff(k))
                continue;
            /* the cpufreq policy is per thread — write both siblings;
             * when the kernel propagates anyway the second write is an
             * idempotent same-value write */
            ids[n] = cf_core_a(k);
            vals[n] = g_ui.cf_staged[cf_core_a(k)];
            n++;
            int b = cf_core_b(k);
            if (b >= 0) {
                ids[n] = b;
                vals[n] = g_ui.cf_staged[b];
                n++;
            }
        }
    } else {
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int id = hw->cpu_ids[c];
            if (g_ui.cf_staged[id] != 0 &&
                g_ui.cf_staged[id] != hw->cpu_mhz_core[id]) {
                ids[n] = id;
                vals[n] = g_ui.cf_staged[id];
                n++;
            }
        }
    }
    *n_out = n;
}

/* the WRITE half, called from the POWER apply worker over the captured
 * set; grouped by target MHz into batched ctrl_set_cpu_max_mhz_list calls.
 * Touches hw + the write layer only (reads of g_ui are gated-while-busy safe) */
int cf_apply_list(hw_state_t *hw, const int ids[HW_CPU_MAX],
                  const int vals[HW_CPU_MAX], int n, int *fails_out)
{
    int wrote = 0, fails = 0;
    bool done[HW_CPU_MAX] = {0};
    for (int i = 0; i < n && i < HW_CPU_MAX; i++) {
        if (done[i])
            continue;
        int mhz = vals[i];
        int grp[HW_CPU_MAX];
        int gn = 0;
        for (int j = i; j < n && j < HW_CPU_MAX; j++) {
            if (!done[j] && vals[j] == mhz) {
                grp[gn++] = ids[j];
                done[j] = true;
            }
        }
        if (ctrl_set_cpu_max_mhz_list(hw, grp, gn, mhz) == 0)
            wrote += gn;
        else
            fails += gn;
    }
    if (wrote || fails)
        ut_log("core limits: %d written · %s", wrote,
               fails ? "FAILED entries above" : "verified");
    *fails_out = fails;
    return wrote;
}

/* ---- open / draw --------------------------------------------------------- */

void editor_corefreq_open(void)
{
    g_ui.cf_input_active = 0;
    if (g_ui.cf_sel >= cf_entries())
        g_ui.cf_sel = 0;
    g_ui.pw_in_cores = true;
    pw_recompute_dirty();
}

static const char *cf_group_label(int g)
{
    return hw_grp_label(g_ui.hw, g);
}

/* "c0·16" / "c8" — label of core k */
static void cf_core_label(int k, char *out, size_t n)
{
    int b = cf_core_b(k);
    if (b >= 0)
        snprintf(out, n, "c%d·%d", cf_core_a(k), b);
    else
        snprintf(out, n, "c%d", cf_core_a(k));
}

/* cores of group g below their own hardware max (for header labels) */
static int cf_group_capped(int g)
{
    hw_state_t *hw = g_ui.hw;
    int n = 0;
    for (int i = 0; i < hw->core_n; i++) {
        int a = cf_core_a(i);
        if (hw->core_grp[i] == g && cf_is_capped(a, cf_eff(a)))
            n++;
    }
    return n;
}

static int cf_group_cores(int g)
{
    hw_state_t *hw = g_ui.hw;
    int n = 0;
    for (int i = 0; i < hw->core_n; i++)
        if (hw->core_grp[i] == g)
            n++;
    return n;
}

/* snapshot mode: a thread counts as "set" when the file will name it —
 * a staged value equal to its effective aggregate needs no line of its own */
static bool cf_named(int id)
{
    int v = g_ui.prof_cf_staged[id];
    int ceiling = g_ui.prof_edit.freq;
    if (v <= 0)
        return false;
    if (ceiling <= 0)
        return true;
    int cmax = hw_cpu_max_mhz_for(g_ui.hw, id);
    int eff = (cmax > 0 && ceiling > cmax) ? cmax : ceiling;
    return v != eff;
}

static int cf_set_count(void)
{
    hw_state_t *hw = g_ui.hw;
    int n = 0;
    if (cf_core_mode()) {
        for (int k = 0; k < hw->core_n; k++)
            if (cf_named(cf_core_a(k)))
                n++;
    } else {
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++)
            if (cf_named(hw->cpu_ids[c]))
                n++;
    }
    return n;
}

/* the ● mark: a pending POWER write, or a thread the snapshot names */
static bool cf_marked_core(int k)
{
    if (cf_snapshot_mode())
        return cf_named(cf_core_a(k));
    return cf_scope_diff(k);
}

static bool cf_marked_thread(int id)
{
    if (cf_snapshot_mode())
        return cf_named(id);
    return g_ui.cf_staged[id] != 0 &&
           g_ui.cf_staged[id] != g_ui.hw->cpu_mhz_core[id];
}

void editor_corefreq_draw(struct ncplane *n, const rect_t *r)
{
    const palette_t *pal = ui_palette(g_prefs.theme);
    hw_state_t *hw = g_ui.hw;
    int x = r->x, w = r->w;
    if (w < 16 || r->h < 4)
        return;

    bool snap = cf_snapshot_mode();
    bool foc = g_ui.pw_in_cores || snap;
    char hdr[96];
    int ntot = cf_core_mode() ? hw->core_n : hw->cpu_n;
    int ncap = cf_capped_count();
    int nstg = cf_staged_n();
    int nabs = cf_absent_entries();
    if (snap) {
        char ceiling[16];
        if (g_ui.prof_edit.freq > 0)
            snprintf(ceiling, sizeof(ceiling), "%d", g_ui.prof_edit.freq);
        else
            snprintf(ceiling, sizeof(ceiling), "--");
        if (nabs > 0)
            snprintf(hdr, sizeof(hdr),
                     "SNAPSHOT CORE LIMITS · ceiling %s MHz · %d/%d set · ✗ %d unmapped",
                     ceiling, cf_set_count(), ntot, nabs);
        else
            snprintf(hdr, sizeof(hdr),
                     "SNAPSHOT CORE LIMITS · ceiling %s MHz · %d/%d set",
                     ceiling, cf_set_count(), ntot);
    } else if (nstg > 0) {
        snprintf(hdr, sizeof(hdr), "CORE LIMITS · %d/%d capped · %d staged",
                 ncap, ntot, nstg);
    } else if (ncap > 0) {
        snprintf(hdr, sizeof(hdr), "CORE LIMITS · %d/%d capped", ncap, ntot);
    } else {
        snprintf(hdr, sizeof(hdr), "CORE LIMITS (c)");
    }
    ui_putln(n, x, r->y, w, hdr, foc ? pal->accent : pal->muted, true);
    {
        int hw_cells = ut_cells(hdr) + 1;
        if (w - hw_cells > 2)
            ui_hline(n, x + hw_cells, r->y, w - hw_cells,
                     foc ? pal->accent : pal->border);
    }

    int y0 = r->y + 1;
    if (g_ui.cf_input_active) {
        char disp[68], line[144];
        tin_format(&g_ui.cf_input, disp, sizeof(disp), true);
        if (cf_core_mode()) {
            int g = 0;
            int k = cf_entry_at(g_ui.cf_sel, &g);
            char lab[16];
            if (k == -1)
                snprintf(lab, sizeof(lab), "%s", cf_group_label(g));
            else if (k >= 0)
                cf_core_label(k, lab, sizeof(lab));
            else
                snprintf(lab, sizeof(lab), "core");
            snprintf(line, sizeof(line), "edit %s MHz: %s  (Enter ok · Esc cancel)",
                     lab, disp);
        } else {
            int id = (g_ui.cf_sel >= 0 && g_ui.cf_sel < hw->cpu_n)
                         ? hw->cpu_ids[g_ui.cf_sel] : 0;
            snprintf(line, sizeof(line), "edit cpu %d MHz: %s  (Enter ok · Esc cancel)",
                     id, disp);
        }
        ui_putln(n, x, y0, w, line, pal->accent, true);
        y0++;
    }

    int ymax = r->y + r->h - 1;
    int rows = ymax - y0;
    if (rows < 1)
        rows = 1;

    int max_y_used = y0;
    if (!cf_core_mode()) {
        int cellw = 12;
        int cols = w / cellw;
        if (cols < 1)
            cols = 1;
        for (int i = 0; i < hw->cpu_n && i / cols < rows; i++) {
            int id = hw->cpu_ids[i];
            int cx = x + (i % cols) * cellw;
            int cy = y0 + i / cols;
            if (cy + 1 > max_y_used)
                max_y_used = cy + 1;
            bool sel = foc && (i == g_ui.cf_sel);
            int val = cf_eff(id);
            bool capped = cf_is_capped(id, val);
            bool staged = cf_marked_thread(id);
            char cell[24];
            snprintf(cell, sizeof(cell), "%sc%02d %4d%s",
                     sel ? "▸" : " ", id, val,
                     staged ? "●" : " ");
            uint32_t fg = sel ? pal->accent
                        : staged ? pal->warn
                        : capped ? pal->accent : pal->text;
            ncplane_set_channels(n, ui_ch(fg, sel));
            ncplane_set_styles(n, sel ? NCSTYLE_BOLD : NCSTYLE_NONE);
            ncplane_putstr_yx(n, cy, cx, cell);
            ncplane_set_styles(n, NCSTYLE_NONE);
            tgt_register(cx, cy, cellw, 1,
                         TGT(TGT_PANEL_COREFREQ, ACT_CF_CELL + i));
        }
    } else {
        int cellw = 16;
        int ngrps = hw->grp_n > 0 ? hw->grp_n : 1;
        /* 3+ groups (e.g. Core Ultra P/E/LP-E): side-by-side when wide enough,
         * otherwise fold group 2+ neatly beneath column 1. */
        bool stack_tail = (ngrps >= 3 && w < ngrps * cellw);
        int vis_cols = stack_tail ? 2 : ngrps;
        int colw = w / vis_cols;
        if (colw < cellw)
            colw = cellw;
        int col_y[HW_GRP_MAX];
        for (int c = 0; c < HW_GRP_MAX; c++)
            col_y[c] = y0;
        int e = 0;
        for (int g = 0; g < ngrps; g++) {
            int col = stack_tail ? (g < 2 ? g : 1) : g;
            int cx = x + col * colw;
            int y = col_y[col];
            if (stack_tail && g >= 2 && y > y0 && y + 1 < ymax)
                y++; /* breathing row above stacked LP-E group */
            if (ngrps > 1) {
                if (y < ymax && cx < x + w) {
                    char lab[40];
                    int lw = colw - 1;
                    if (lw > 24) lw = 24;
                    if (cx + lw > x + w) lw = x + w - cx;
                    bool hsel = foc && (g_ui.cf_sel == e);
                    snprintf(lab, sizeof(lab), "%s%s %d/%d",
                             hsel ? "▸" : " ", cf_group_label(g),
                             cf_group_capped(g), cf_group_cores(g));
                    ui_trunc(lab, lw);
                    ncplane_set_channels(n, ui_ch(hsel ? pal->accent : pal->muted, hsel));
                    ncplane_set_styles(n, NCSTYLE_BOLD);
                    ncplane_putstr_yx(n, y, cx, lab);
                    ncplane_set_styles(n, NCSTYLE_NONE);
                    tgt_register(cx, y, lw, 1,
                                 TGT(TGT_PANEL_COREFREQ, ACT_CF_CELL + e));
                }
                e++;
                y++;
            }
            for (int k = 0; k < hw->core_n; k++) {
                if (hw->core_grp[k] != g)
                    continue;
                if (y < ymax && cx < x + w) {
                    int a = cf_core_a(k);
                    int val = cf_eff(a);
                    bool sel = foc && (g_ui.cf_sel == e);
                    bool capped = cf_is_capped(a, val);
                    bool staged = cf_marked_core(k);
                    char cell[40], lab[16];
                    cf_core_label(k, lab, sizeof(lab));
                    snprintf(cell, sizeof(cell), "%s%-7s %4d%s",
                             sel ? "▸" : " ", lab, val,
                             staged ? "●" : " ");
                    int cw = cellw;
                    if (cx + cw > x + w) cw = x + w - cx;
                    ui_trunc(cell, cw);
                    uint32_t fg = sel ? pal->accent
                                : staged ? pal->warn
                                : capped ? pal->accent : pal->text;
                    ncplane_set_channels(n, ui_ch(fg, sel));
                    ncplane_set_styles(n, sel ? NCSTYLE_BOLD : NCSTYLE_NONE);
                    ncplane_putstr_yx(n, y, cx, cell);
                    ncplane_set_styles(n, NCSTYLE_NONE);
                    tgt_register(cx, y, cw, 1,
                                 TGT(TGT_PANEL_COREFREQ, ACT_CF_CELL + e));
                }
                e++;
                y++;
                if (y > max_y_used)
                    max_y_used = y;
            }
            col_y[col] = y;
        }
    }

    if (snap && nabs > 0 && max_y_used < ymax) {
        int ay = max_y_used + (max_y_used + 2 <= ymax ? 1 : 0);
        if (ay < ymax) {
            char sub[96];
            if (g_ui.prof_edit.topo[0])
                snprintf(sub, sizeof(sub),
                         "── unmapped from %.32s (select + x to drop) ──",
                         g_ui.prof_edit.topo);
            else
                snprintf(sub, sizeof(sub),
                         "── unmapped on live topology (select + x to drop) ──");
            ui_putln(n, x, ay++, w, sub, pal->warn, false);
        }
        int cellw = 18;
        int cols = w / cellw;
        if (cols < 1)
            cols = 1;
        int live_n = cf_live_entries();
        for (int ai = 0; ai < nabs && ay + ai / cols < ymax; ai++) {
            int e = live_n + ai;
            int cx = x + (ai % cols) * cellw;
            int cy = ay + ai / cols;
            bool sel = foc && (g_ui.cf_sel == e);
            char lab[16], cell[40];
            if (g_ui.prof_cf_absent_kind[ai] == 1)
                snprintf(lab, sizeof(lab), "grp %s", g_ui.prof_cf_absent_tok[ai]);
            else
                snprintf(lab, sizeof(lab), "core %d", g_ui.prof_cf_absent_id[ai]);
            snprintf(cell, sizeof(cell), "%s✗ %-7s %4d ",
                     sel ? "▸" : " ", lab, g_ui.prof_cf_absent_mhz[ai]);
            int cw = cellw;
            if (cx + cw > x + w)
                cw = x + w - cx;
            ui_trunc(cell, cw);
            ncplane_set_channels(n, ui_ch(sel ? pal->accent : pal->muted, sel));
            ncplane_set_styles(n, sel ? NCSTYLE_BOLD : NCSTYLE_NONE);
            ncplane_putstr_yx(n, cy, cx, cell);
            ncplane_set_styles(n, NCSTYLE_NONE);
            if (ACT_CF_CELL + e < ACT_CF_WRITE)
                tgt_register(cx, cy, cw, 1,
                             TGT(TGT_PANEL_COREFREQ, ACT_CF_CELL + e));
        }
    }

    if (r->h >= 5) {
        const char *foot;
        if (snap && nabs > 0)
            foot = "j/k move · x drop ✗ rule · h/l ±100 · e exact · a group · A all · r undo · Esc/c back";
        else if (snap)
            foot = "h/l ±100 · e exact · x clear · a group · A all · o max · r undo · Esc/c back";
        else if (foc)
            foot = "h/l ±100 · e exact · a group · A all · o max · r revert · Esc power";
        else
            foot = "press c or click a core to edit per-core ceilings";
        ui_putln(n, x, r->y + r->h - 1, w, foot, pal->muted, false);
    }
}

/* ---- keys ---------------------------------------------------------------- */

void editor_corefreq_key(uint32_t key)
{
    hw_state_t *hw = g_ui.hw;
    int live_n = cf_live_entries();
    int n = cf_entries();

    if (g_ui.cf_input_active) {
        if (key == NCKEY_ESC) {
            g_ui.cf_input_active = 0;
            return;
        }
        if (key == NCKEY_ENTER || key == '\r' || key == '\n') {
            if (g_ui.cf_input.buf[0] && g_ui.cf_sel < live_n) {
                int raw = atoi(g_ui.cf_input.buf);
                if (cf_core_mode())
                    cf_sel_apply(raw);
                else if (g_ui.cf_sel >= 0 && g_ui.cf_sel < hw->cpu_n) {
                    int tid = hw->cpu_ids[g_ui.cf_sel];
                    cf_pool()[tid] = cf_clamp_for(tid, raw);
                }
                if (!cf_snapshot_mode())
                    pw_recompute_dirty();
            }
            g_ui.cf_input_active = 0;
            return;
        }
        if ((key >= '0' && key <= '9') || tin_is_edit_key(key))
            tin_key(&g_ui.cf_input, key);
        return;
    }

    if (n == 0) {
        if (key == NCKEY_ESC || key == 'c' || key == 'C')
            cf_leave();
        return;
    }
    if (g_ui.cf_sel >= n)
        g_ui.cf_sel = 0;

    /* Unmapped / absent rule selected in snapshot mode */
    if (cf_snapshot_mode() && g_ui.cf_sel >= live_n) {
        switch (key) {
        case NCKEY_ESC:
        case 'c':
        case 'C':
        case 'w':
        case 'W':
        case NCKEY_ENTER:
        case '\r':
        case '\n':
        case ' ':
            cf_leave();
            return;
        case 'j': case NCKEY_DOWN:
            g_ui.cf_sel = (g_ui.cf_sel + 1) % n;
            return;
        case 'k': case NCKEY_UP:
            g_ui.cf_sel = (g_ui.cf_sel + n - 1) % n;
            return;
        case 'x': case 'X':
        case NCKEY_DEL: case NCKEY_BACKSPACE: case 0x7f:
            cf_absent_drop(g_ui.cf_sel - live_n);
            return;
        case 'r': case 'R':
            panel_profiles_cores_reload();
            return;
        default:
            ut_log("unmapped rule — press x to remove, or move to a live core above");
            return;
        }
    }

    if (cf_core_mode()) {
        int g = 0;
        int k = cf_entry_at(g_ui.cf_sel, &g);
        switch (key) {
        case NCKEY_ESC:
        case 'c':
        case 'C':
            cf_leave();
            return;
        case 'j': case NCKEY_DOWN:
            g_ui.cf_sel = (g_ui.cf_sel + 1) % n;
            return;
        case 'k': case NCKEY_UP:
            g_ui.cf_sel = (g_ui.cf_sel + n - 1) % n;
            return;
        case 'h': case NCKEY_LEFT:
            cf_sel_apply(cf_sel_base() - 100);
            pw_recompute_dirty();
            return;
        case 'l': case NCKEY_RIGHT:
            cf_sel_apply(cf_sel_base() + 100);
            pw_recompute_dirty();
            return;
        case 'e': case 'E':
        case 't': case 'T':
            g_ui.cf_input_active = 1;
            tin_clear(&g_ui.cf_input);
            return;
        case 'x': case 'X': case NCKEY_DEL:
            /* snapshot only: drop the selection from the .ctr (POWER has
             * no "unstage" — untouched is its default) */
            if (cf_snapshot_mode())
                cf_sel_apply(0);
            return;
        case 'a': case 'A': {
            int v = cf_sel_base();
            if (key == 'a') {
                cf_group_stage(g, v);
            } else {
                for (int i = 0; i < hw->core_n; i++)
                    cf_scope_stage(i, v);
            }
            if (!cf_snapshot_mode())
                pw_recompute_dirty();
            (void)k;
            return;
        }
        case 'o': case 'O':
            cf_sel_max();
            pw_recompute_dirty();
            return;
        case 'r': case 'R':
            if (cf_snapshot_mode()) {
                panel_profiles_cores_reload();
                return;
            }
            pw_revert_all();
            return;
        case 'w': case 'W':
        case NCKEY_ENTER: case '\r': case '\n': case ' ':
            if (cf_snapshot_mode()) {
                cf_leave();
                return;
            }
            g_ui.pw_in_cores = false;
            ui_spawn_apply(APPLY_POWER, "power settings", "");
            return;
        default:
            return;
        }
    }

    int id = hw->cpu_ids[g_ui.cf_sel];
    int *pool = cf_pool();
    switch (key) {
    case NCKEY_ESC:
    case 'c':
    case 'C':
        cf_leave();
        return;
    case 'j': case NCKEY_DOWN:
        g_ui.cf_sel = (g_ui.cf_sel + 1) % n;
        return;
    case 'k': case NCKEY_UP:
        g_ui.cf_sel = (g_ui.cf_sel + n - 1) % n;
        return;
    case 'h': case NCKEY_LEFT:
        pool[id] = cf_clamp_for(id, cf_eff(id) - 100);
        pw_recompute_dirty();
        return;
    case 'l': case NCKEY_RIGHT:
        pool[id] = cf_clamp_for(id, cf_eff(id) + 100);
        pw_recompute_dirty();
        return;
    case 'e': case 'E':
    case 't': case 'T':
        g_ui.cf_input_active = 1;
        tin_clear(&g_ui.cf_input);
        return;
    case 'x': case 'X': case NCKEY_DEL:
        if (cf_snapshot_mode())
            pool[id] = 0;
        return;
    case 'a': case 'A': {
        int v = cf_eff(id);
        for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
            int tid = hw->cpu_ids[c];
            pool[tid] = cf_clamp_for(tid, v);
        }
        pw_recompute_dirty();
        return;
    }
    case 'o': case 'O':
        pool[id] = hw_cpu_max_mhz_for(hw, id);
        pw_recompute_dirty();
        return;
    case 'r': case 'R':
        if (cf_snapshot_mode()) {
            panel_profiles_cores_reload();
            return;
        }
        pw_revert_all();
        return;
    case 'w': case 'W':
    case NCKEY_ENTER: case '\r': case '\n': case ' ':
        if (cf_snapshot_mode()) {
            cf_leave();
            return;
        }
        g_ui.pw_in_cores = false;
        ui_spawn_apply(APPLY_POWER, "power settings", "");
        return;
    default:
        return;
    }
}

void editor_corefreq_act(int id_)
{
    int live_n = cf_live_entries();
    int n = cf_entries();
    if (id_ >= ACT_CF_CELL && id_ < ACT_CF_WRITE) {
        int e = id_ - ACT_CF_CELL;
        if (e >= n)
            return;
        if (e >= live_n) {
            if (e == g_ui.cf_sel)
                cf_absent_drop(e - live_n);
            else
                g_ui.cf_sel = e;
            return;
        }
        if (e == g_ui.cf_sel) {
            if (cf_core_mode()) {
                cf_sel_apply(cf_sel_base() + 100);
            } else {
                int cid = g_ui.hw->cpu_ids[e];
                cf_pool()[cid] = cf_clamp_for(cid, cf_eff(cid) + 100);
            }
            pw_recompute_dirty();
        } else {
            g_ui.cf_sel = e;
        }
        return;
    }
    switch (id_) {
    case ACT_CF_WRITE:
        g_ui.pw_in_cores = false;
        ui_spawn_apply(APPLY_POWER, "power settings", "");
        break;
    case ACT_CF_REVERT:
        if (cf_snapshot_mode())
            panel_profiles_cores_reload();
        else
            pw_revert_all();
        break;
    default:
        break;
    }
}
