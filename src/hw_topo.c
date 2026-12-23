#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hw.h"
#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- CPU list, boost & topology (pure, unit-tested) ------------------ */

/* Parse a CPU list like "0-31" or "0-15,32-47" into ids (capped at
 * max). Returns the count, or 0 when nothing parsed. Pure — tested. */
int hw_cpu_list_parse(const char *s, int *ids, int max)
{
    if (!s || !ids || max <= 0)
        return 0;
    int n = 0;
    while (*s && n < max) {
        int lo, hi;
        if (sscanf(s, "%d-%d", &lo, &hi) == 2 && lo <= hi) {
            for (int i = lo; i <= hi && n < max; i++)
                ids[n++] = i;
        } else if (sscanf(s, "%d", &lo) == 1) {
            ids[n++] = lo;
        } else {
            break;
        }
        while (*s && *s != ',')
            s++;
        if (*s == ',')
            s++;
    }
    return n;
}

bool hw_eval_cpu_boost_ex(int global_boost, int per_cpu_seen, int per_cpu_on,
                          int intel_no_turbo)
{
    if (global_boost >= 0 || per_cpu_seen > 0) {
        if (global_boost == 0)
            return false;
        if (per_cpu_seen > 0)
            return per_cpu_on == per_cpu_seen;
        return global_boost > 0;
    }
    if (intel_no_turbo >= 0)
        return intel_no_turbo == 0; /* inverted: 0 = turbo ON, 1 = OFF */
    return false;
}

bool hw_eval_cpu_boost(int global_boost, int per_cpu_seen, int per_cpu_on)
{
    return hw_eval_cpu_boost_ex(global_boost, per_cpu_seen, per_cpu_on, -1);
}

int hw_cpu_max_mhz_for(const hw_state_t *hw, int cpu_id)
{
    if (!hw)
        return 0;
    if (cpu_id >= 0 && cpu_id < HW_CPU_MAX && hw->cpu_mhz_core_max[cpu_id] > 0)
        return hw->cpu_mhz_core_max[cpu_id];
    return hw->cpu_mhz_max;
}

int hw_cpu_min_mhz_for(const hw_state_t *hw, int cpu_id)
{
    if (!hw)
        return 0;
    if (cpu_id >= 0 && cpu_id < HW_CPU_MAX && hw->cpu_mhz_core_min[cpu_id] > 0)
        return hw->cpu_mhz_core_min[cpu_id];
    return hw->cpu_mhz_min;
}

const char *hw_grp_token(const hw_state_t *hw, int g)
{
    if (hw && g >= 0 && g < hw->grp_n && g < HW_GRP_MAX && hw->grp_tok[g][0])
        return hw->grp_tok[g];
    return "0";
}

const char *hw_grp_label(const hw_state_t *hw, int g)
{
    if (hw && g >= 0 && g < hw->grp_n && g < HW_GRP_MAX && hw->grp_label[g][0])
        return hw->grp_label[g];
    return "CORES";
}

int hw_grp_resolve(const hw_state_t *hw, const char *tok)
{
    if (!hw || !tok || !tok[0] || hw->topo_odd || hw->grp_n <= 0)
        return -1;
    while (*tok == ' ' || *tok == '\t')
        tok++;
    char buf[24];
    size_t n = 0;
    while (tok[n] && tok[n] != ' ' && tok[n] != '\t' && n + 1 < sizeof buf) {
        buf[n] = tok[n];
        n++;
    }
    buf[n] = '\0';
    if (n == 0)
        return -1;

    int ng = hw->grp_n < HW_GRP_MAX ? hw->grp_n : HW_GRP_MAX;

    /* Pure non-negative integer index ("0".."15") */
    bool all_digits = true;
    for (size_t i = 0; i < n; i++) {
        if (buf[i] < '0' || buf[i] > '9') {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        int idx = atoi(buf);
        return (idx >= 0 && idx < ng) ? idx : -1;
    }

    /* Direct case-insensitive match against canonical group token */
    for (int g = 0; g < ng; g++) {
        if (hw->grp_tok[g][0] && ut_ascii_ieq(buf, hw->grp_tok[g]))
            return g;
    }

    /* Friendly semantic aliases when that core kind is uniquely represented */
    hw_core_kind_t want = HW_CORE_STD;
    bool have_want = false;
    if (ut_ascii_ieq(buf, "pcore") || ut_ascii_ieq(buf, "pcores") ||
        ut_ascii_ieq(buf, "p-core") || ut_ascii_ieq(buf, "p-cores")) {
        want = HW_CORE_P; have_want = true;
    } else if (ut_ascii_ieq(buf, "ecore") || ut_ascii_ieq(buf, "ecores") ||
               ut_ascii_ieq(buf, "e-core") || ut_ascii_ieq(buf, "e-cores")) {
        want = HW_CORE_E; have_want = true;
    } else if (ut_ascii_ieq(buf, "lpecore") || ut_ascii_ieq(buf, "lp-e")) {
        want = HW_CORE_LPE; have_want = true;
    } else if (ut_ascii_ieq(buf, "zen-c")) {
        want = HW_CORE_ZENC; have_want = true;
    }
    if (have_want) {
        int hit = -1, cnt = 0;
        for (int g = 0; g < ng; g++) {
            if (hw->grp_kind[g] == want) {
                hit = g;
                cnt++;
            }
        }
        if (cnt == 1)
            return hit;
    }
    return -1;
}

bool hw_cpu_present(const hw_state_t *hw, int id)
{
    if (!hw || id < 0)
        return false;
    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++)
        if (hw->cpu_ids[c] == id)
            return true;
    return false;
}

int hw_cpu_to_core(const hw_state_t *hw, int cpu_id)
{
    if (!hw || hw->topo_odd || hw->core_n <= 0 || cpu_id < 0)
        return -1;
    for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
        if (hw->core_cpu[k] == cpu_id ||
            (hw->core_sib[k] >= 0 && hw->core_sib[k] == cpu_id))
            return k;
    }
    return -1;
}

int hw_cpu_canonical(const hw_state_t *hw, int cpu_id)
{
    int k = hw_cpu_to_core(hw, cpu_id);
    return k >= 0 ? hw->core_cpu[k] : cpu_id;
}

int hw_cpu_sibling(const hw_state_t *hw, int cpu_id)
{
    int k = hw_cpu_to_core(hw, cpu_id);
    if (k < 0)
        return -1;
    return cpu_id == hw->core_cpu[k] ? hw->core_sib[k] : hw->core_cpu[k];
}

static void fp_append(char *out, size_t n, size_t *off, const char *fmt, ...)
{
    if (!out || n == 0 || *off + 1 >= n)
        return;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(out + *off, n - *off, fmt, ap);
    va_end(ap);
    if (w > 0) {
        size_t adv = (size_t)w;
        *off = (*off + adv < n) ? (*off + adv) : (n - 1);
    }
}

static const char *fp_kind_suffix(hw_core_kind_t k)
{
    switch (k) {
    case HW_CORE_P:    return "P";
    case HW_CORE_E:    return "E";
    case HW_CORE_LPE:  return "L";
    case HW_CORE_ZEN:  return "Z";
    case HW_CORE_ZENC: return "Zc";
    default:           return "";
    }
}

void hw_topology_fingerprint(const hw_state_t *hw, char *out, size_t n)
{
    if (!out || n == 0)
        return;
    out[0] = '\0';
    if (!hw || hw->cpu_n <= 0)
        return;

    int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
    int ids[HW_CPU_MAX];
    for (int i = 0; i < ncpus; i++)
        ids[i] = hw->cpu_ids[i];
    /* insertion sort so non-sorted synthetic test arrays stay canonical */
    for (int i = 1; i < ncpus; i++) {
        int v = ids[i], j = i - 1;
        while (j >= 0 && ids[j] > v) {
            ids[j + 1] = ids[j];
            j--;
        }
        ids[j + 1] = v;
    }
    bool non_contig = false;
    for (int i = 0; i < ncpus; i++) {
        if (ids[i] != i) {
            non_contig = true;
            break;
        }
    }

    size_t off = 0;
    if (!hw->topo_odd && hw->core_n > 0 && hw->grp_n > 0) {
        int ncores = hw->core_n < HW_CPU_MAX ? hw->core_n : HW_CPU_MAX;
        int ng = hw->grp_n < HW_GRP_MAX ? hw->grp_n : HW_GRP_MAX;
        fp_append(out, n, &off, "%dt/%dc/", ncpus, ncores);
        for (int g = 0; g < ng; g++) {
            int cnt = 0;
            for (int k = 0; k < ncores; k++) {
                if (hw->core_grp[k] == g)
                    cnt++;
            }
            fp_append(out, n, &off, "%s%d%s", g ? "+" : "", cnt,
                      fp_kind_suffix(hw->grp_kind[g]));
        }
        /* Adjacent SMT check on the first SMT-capable physical core */
        if (ncores > 1) {
            for (int k = 0; k < ncores; k++) {
                if (hw->core_sib[k] >= 0) {
                    if (hw->core_sib[k] == hw->core_cpu[k] + 1)
                        fp_append(out, n, &off, "/adj");
                    break;
                }
            }
        }
    } else {
        fp_append(out, n, &off, "%dt/odd", ncpus);
    }

    if (non_contig) {
        fp_append(out, n, &off, "@");
        int i = 0;
        while (i < ncpus) {
            int lo = ids[i], hi = lo;
            while (i + 1 < ncpus && ids[i + 1] <= hi + 1) {
                i++;
                hi = ids[i];
            }
            if (lo == hi)
                fp_append(out, n, &off, "%s%d", lo == ids[0] ? "" : ",", lo);
            else
                fp_append(out, n, &off, "%s%d-%d",
                          lo == ids[0] ? "" : ",", lo, hi);
            i++;
        }
    }
}

/* ---- physical topology (cores from SMT siblings, groups from (kind, L3)) - */

static bool id_in_list(int id, const int *list, int n)
{
    for (int i = 0; i < n; i++)
        if (list[i] == id)
            return true;
    return false;
}

void hw_classify_cores(hw_cpu_vendor_t vendor, const int *core_cpu,
                       const int *core_max, const bool *core_has_l3,
                       int core_n, const char *p_cpus, const char *e_cpus,
                       hw_core_kind_t *core_kind)
{
    if (!core_kind || core_n <= 0)
        return;
    for (int k = 0; k < core_n; k++)
        core_kind[k] = HW_CORE_STD;
    if (!core_cpu)
        return;

    if (vendor == HW_CPU_INTEL) {
        int pids[HW_CPU_MAX], eids[HW_CPU_MAX];
        int pn = (p_cpus && p_cpus[0]) ? hw_cpu_list_parse(p_cpus, pids, HW_CPU_MAX) : 0;
        int en = (e_cpus && e_cpus[0]) ? hw_cpu_list_parse(e_cpus, eids, HW_CPU_MAX) : 0;
        if (pn > 0 || en > 0) {
            bool any_no_l3_atom = false;
            int atom_hi = 0, atom_lo = 0;
            for (int k = 0; k < core_n; k++) {
                if (pn > 0 && id_in_list(core_cpu[k], pids, pn)) {
                    core_kind[k] = HW_CORE_P;
                } else if (en > 0 && id_in_list(core_cpu[k], eids, en)) {
                    bool has_l3 = core_has_l3 ? core_has_l3[k] : true;
                    if (!has_l3) {
                        core_kind[k] = HW_CORE_LPE;
                        any_no_l3_atom = true;
                    } else {
                        core_kind[k] = HW_CORE_E;
                        if (core_max && core_max[k] > 0) {
                            if (core_max[k] > atom_hi) atom_hi = core_max[k];
                            if (atom_lo == 0 || core_max[k] < atom_lo) atom_lo = core_max[k];
                        }
                    }
                }
            }
            /* Secondary LP-E split when atom cores all report L3 but have
             * a >= 20% clock-tier split (low <= 80% of high). */
            if (!any_no_l3_atom && atom_hi > 0 && atom_lo > 0 &&
                atom_lo * 100 <= atom_hi * 80 && core_max) {
                int mid = (atom_hi + atom_lo) / 2;
                for (int k = 0; k < core_n; k++) {
                    if (core_kind[k] == HW_CORE_E && core_max[k] > 0 &&
                        core_max[k] < mid)
                        core_kind[k] = HW_CORE_LPE;
                }
            }
            return;
        }
        /* Fallback (older kernel/VM without cpu_core/cpu_atom):
         * 1. When both L3-bearing and L3-less cores exist (Core Ultra LP-E
         *    island), separate L3-less cores as LP-E first so their lower
         *    clock does not drag the P/E midpoint below real E-cores.
         * 2. Split remaining cores with a >=15% max-frequency tier gap. */
        bool any_l3 = false, any_no_l3 = false;
        if (core_has_l3) {
            for (int k = 0; k < core_n; k++) {
                if (core_has_l3[k]) any_l3 = true;
                else any_no_l3 = true;
            }
            if (any_l3 && any_no_l3) {
                for (int k = 0; k < core_n; k++)
                    if (!core_has_l3[k])
                        core_kind[k] = HW_CORE_LPE;
            }
        }
        if (core_max) {
            int hi = 0, lo = 0;
            for (int k = 0; k < core_n; k++) {
                if (core_kind[k] != HW_CORE_STD || core_max[k] <= 0)
                    continue;
                if (core_max[k] > hi) hi = core_max[k];
                if (lo == 0 || core_max[k] < lo) lo = core_max[k];
            }
            if (hi > 0 && lo > 0 && lo * 100 <= hi * 85) {
                int mid = (hi + lo) / 2;
                for (int k = 0; k < core_n; k++) {
                    if (core_kind[k] != HW_CORE_STD || core_max[k] <= 0)
                        continue;
                    core_kind[k] = (core_max[k] >= mid) ? HW_CORE_P : HW_CORE_E;
                }
            } else if (any_l3 && any_no_l3) {
                /* Uniform L3 cores + L3-less LP-E island (no separate E tier) */
                for (int k = 0; k < core_n; k++)
                    if (core_kind[k] == HW_CORE_STD)
                        core_kind[k] = HW_CORE_P;
            }
        }
        return;
    }

    if (vendor == HW_CPU_AMD && core_max) {
        int hi = 0, lo = 0;
        for (int k = 0; k < core_n; k++) {
            if (core_max[k] > 0) {
                if (core_max[k] > hi) hi = core_max[k];
                if (lo == 0 || core_max[k] < lo) lo = core_max[k];
            }
        }
        /* >= 15% max-frequency tier gap separates Zen+Zen-c (28-36%) while
         * staying far above X3D (4-9%) and CPPC preferred-core variance. */
        if (hi > 0 && lo > 0 && lo * 100 <= hi * 85) {
            int mid = (hi + lo) / 2;
            for (int k = 0; k < core_n; k++) {
                if (core_max[k] <= 0)
                    continue;
                core_kind[k] = (core_max[k] >= mid) ? HW_CORE_ZEN : HW_CORE_ZENC;
            }
        }
    }
}

static int kind_sort_prio(hw_core_kind_t k)
{
    switch (k) {
    case HW_CORE_P:    return 0;
    case HW_CORE_ZEN:  return 0;
    case HW_CORE_STD:  return 1;
    case HW_CORE_E:    return 2;
    case HW_CORE_ZENC: return 2;
    case HW_CORE_LPE:  return 3;
    default:           return 4;
    }
}

void hw_grp_assign_names(hw_cpu_vendor_t vendor, const hw_core_kind_t *grp_kind,
                         int grp_n, char grp_tok[][16], char grp_label[][16])
{
    if (!grp_kind || grp_n <= 0)
        return;
    int ng = grp_n < HW_GRP_MAX ? grp_n : HW_GRP_MAX;
    int kind_cnt[8] = {0}, kind_occ[8] = {0};
    for (int g = 0; g < ng; g++) {
        int ki = (int)grp_kind[g];
        if (ki >= 0 && ki < 8)
            kind_cnt[ki]++;
    }
    for (int g = 0; g < ng; g++) {
        hw_core_kind_t k = grp_kind[g];
        int ki = (int)k;
        int occ = ((ki >= 0 && ki < 8) ? kind_occ[ki]++ : g) & 15;
        int multi = (ki >= 0 && ki < 8) ? (kind_cnt[ki] > 1) : 0;
        char tok[16] = "0", lab[16] = "CORES";
        switch (k) {
        case HW_CORE_P:
            if (!multi) { snprintf(tok, sizeof tok, "p"); snprintf(lab, sizeof lab, "P-CORES"); }
            else        { snprintf(tok, sizeof tok, "p%d", occ); snprintf(lab, sizeof lab, "P-%d", occ + 1); }
            break;
        case HW_CORE_E:
            if (!multi) { snprintf(tok, sizeof tok, "e"); snprintf(lab, sizeof lab, "E-CORES"); }
            else        { snprintf(tok, sizeof tok, "e%d", occ); snprintf(lab, sizeof lab, "E-%d", occ + 1); }
            break;
        case HW_CORE_LPE:
            if (!multi) { snprintf(tok, sizeof tok, "lpe"); snprintf(lab, sizeof lab, "LP-E"); }
            else        { snprintf(tok, sizeof tok, "lpe%d", occ); snprintf(lab, sizeof lab, "LP-E%d", occ + 1); }
            break;
        case HW_CORE_ZEN:
            if (!multi) { snprintf(tok, sizeof tok, "zen"); snprintf(lab, sizeof lab, "ZEN"); }
            else        { snprintf(tok, sizeof tok, "zen%d", occ); snprintf(lab, sizeof lab, "ZEN-%d", occ + 1); }
            break;
        case HW_CORE_ZENC:
            if (!multi) { snprintf(tok, sizeof tok, "zenc"); snprintf(lab, sizeof lab, "ZEN-C"); }
            else        { snprintf(tok, sizeof tok, "zenc%d", occ); snprintf(lab, sizeof lab, "ZEN-C%d", occ + 1); }
            break;
        default: /* HW_CORE_STD */
            if (ng == 1) {
                snprintf(tok, sizeof tok, "0");
                snprintf(lab, sizeof lab, "CORES");
            } else if (vendor == HW_CPU_AMD) {
                snprintf(tok, sizeof tok, "ccd%d", occ);
                snprintf(lab, sizeof lab, "CCD%d", occ + 1);
            } else {
                snprintf(tok, sizeof tok, "l3-%d", occ);
                snprintf(lab, sizeof lab, "L3-%d", occ + 1);
            }
            break;
        }
        if (grp_tok)
            snprintf(grp_tok[g], 16, "%s", tok);
        if (grp_label)
            snprintf(grp_label[g], 16, "%s", lab);
    }
}

int hw_topology_group_ex(hw_cpu_vendor_t vendor,
                         const int *ids, const char *const *sib,
                         const char *const *l3, const int *cpu_max_mhz,
                         int n, const char *p_cpus, const char *e_cpus,
                         int *core_cpu, int *core_sib, int *core_grp,
                         hw_core_kind_t *core_kind,
                         hw_core_kind_t *grp_kind,
                         char grp_tok[][16], char grp_label[][16],
                         int *grp_n_out, bool *odd_out)
{
    *odd_out = false;
    *grp_n_out = 1;
    if (n <= 0 || n > HW_CPU_MAX) {
        *odd_out = true;
        return 0;
    }

    /* L3 domains: identical shared_cpu_list strings = same domain; NULL
     * and "" read the same (no L3 / unknown L3 -> own domain). */
    int l3_dom[HW_CPU_MAX];
    int l3_n = 0;
    for (int i = 0; i < n; i++) {
        l3_dom[i] = -1;
        const char *li = (l3 && l3[i]) ? l3[i] : "";
        for (int j = 0; j < i; j++) {
            const char *lj = (l3 && l3[j]) ? l3[j] : "";
            if (strcmp(li, lj) == 0) {
                l3_dom[i] = l3_dom[j];
                break;
            }
        }
        if (l3_dom[i] < 0)
            l3_dom[i] = l3_n++;
    }

    /* Physical cores: present members of each thread_siblings_list; keyed by
     * lowest present id (canonical rep), >2 present threads = odd. */
    int core_n = 0;
    int core_l3[HW_CPU_MAX];
    int core_max[HW_CPU_MAX];
    bool core_has_l3[HW_CPU_MAX];
    for (int i = 0; i < n; i++) {
        int pair[2];
        int m = 0;
        bool over = false;

        int tmp[8];
        int t = 0;
        const char *s = (sib && sib[i]) ? sib[i] : "";
        if (s[0])
            t = hw_cpu_list_parse(s, tmp, 8);
        for (int k = 0; k < t && !over; k++) {
            bool present = false;
            for (int j = 0; j < n; j++) {
                if (ids[j] == tmp[k]) {
                    present = true;
                    break;
                }
            }
            if (!present)
                continue; /* sibling offline / not in the list */
            if (m >= 2) {
                over = true;
                break;
            }
            pair[m++] = tmp[k];
        }
        if (!over) {
            bool self = false;
            for (int k = 0; k < m; k++)
                if (pair[k] == ids[i])
                    self = true;
            if (!self) {
                if (m >= 2)
                    over = true;
                else
                    pair[m++] = ids[i];
            }
        }
        if (over) {
            *odd_out = true;
            return 0;
        }

        if (m == 2 && pair[0] > pair[1]) {
            int sw = pair[0];
            pair[0] = pair[1];
            pair[1] = sw;
        }

        int found = -1;
        for (int k = 0; k < core_n; k++)
            if (core_cpu[k] == pair[0]) {
                found = k;
                break;
            }
        if (found < 0) {
            const char *li = (l3 && l3[i]) ? l3[i] : "";
            core_cpu[core_n] = pair[0];
            core_sib[core_n] = m > 1 ? pair[1] : -1;
            core_l3[core_n] = l3_dom[i];
            core_has_l3[core_n] = (li[0] != '\0');
            int cmax = 0;
            if (cpu_max_mhz) {
                if (pair[0] >= 0 && pair[0] < HW_CPU_MAX && cpu_max_mhz[pair[0]] > cmax)
                    cmax = cpu_max_mhz[pair[0]];
                if (m > 1 && pair[1] >= 0 && pair[1] < HW_CPU_MAX &&
                    cpu_max_mhz[pair[1]] > cmax)
                    cmax = cpu_max_mhz[pair[1]];
            }
            core_max[core_n] = cmax;
            core_n++;
        }
    }

    hw_core_kind_t ckind_local[HW_CPU_MAX];
    hw_core_kind_t *ck = core_kind ? core_kind : ckind_local;
    hw_classify_cores(vendor, core_cpu, cpu_max_mhz ? core_max : NULL,
                      core_has_l3, core_n, p_cpus, e_cpus, ck);

    /* Group by (core_kind, l3_domain) */
    hw_core_kind_t raw_k[HW_GRP_MAX];
    int raw_l3[HW_GRP_MAX];
    int raw_g[HW_CPU_MAX];
    int ng = 0;
    for (int k = 0; k < core_n; k++) {
        int found = -1;
        for (int g = 0; g < ng; g++) {
            if (raw_k[g] == ck[k] && raw_l3[g] == core_l3[k]) {
                found = g;
                break;
            }
        }
        if (found < 0) {
            if (ng < HW_GRP_MAX) {
                found = ng;
                raw_k[ng] = ck[k];
                raw_l3[ng] = core_l3[k];
                ng++;
            } else {
                found = HW_GRP_MAX - 1;
            }
        }
        raw_g[k] = found;
    }
    if (ng == 0) {
        ng = 1;
        raw_k[0] = HW_CORE_STD;
        raw_l3[0] = 0;
    }

    /* Stable sort groups by kind priority (P/ZEN -> STD -> E/ZENC -> LPE) */
    int perm[HW_GRP_MAX];
    for (int g = 0; g < ng; g++)
        perm[g] = g;
    for (int i = 1; i < ng; i++) {
        int cur = perm[i];
        int pcur = kind_sort_prio(raw_k[cur]);
        int j = i - 1;
        while (j >= 0 && kind_sort_prio(raw_k[perm[j]]) > pcur) {
            perm[j + 1] = perm[j];
            j--;
        }
        perm[j + 1] = cur;
    }
    int inv[HW_GRP_MAX];
    hw_core_kind_t gk_local[HW_GRP_MAX];
    hw_core_kind_t *gk = grp_kind ? grp_kind : gk_local;
    for (int g = 0; g < ng; g++) {
        inv[perm[g]] = g;
        gk[g] = raw_k[perm[g]];
    }
    for (int k = 0; k < core_n; k++)
        core_grp[k] = inv[raw_g[k]];

    *grp_n_out = ng;
    hw_grp_assign_names(vendor, gk, ng, grp_tok, grp_label);
    return core_n;
}

int hw_topology_group(const int *ids, const char *const *sib,
                      const char *const *l3, int n,
                      int *core_cpu, int *core_sib, int *core_grp,
                      int *grp_n_out, bool *odd_out)
{
    return hw_topology_group_ex(HW_CPU_AMD, ids, sib, l3, NULL, n,
                                NULL, NULL, core_cpu, core_sib, core_grp,
                                NULL, NULL, NULL, NULL, grp_n_out, odd_out);
}
