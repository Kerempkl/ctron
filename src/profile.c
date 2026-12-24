#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "profile_internal.h"
#include "cmds.h"
#include "control.h"
#include "settings.h"
#include "util.h"

#include <ctype.h>
#include <glob.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

/* ---- names ------------------------------------------------------------ */

void profile_sanitize_name(const char *in, char *out, size_t n)
{
    size_t w = 0;
    int prev_dash = 0;
    for (const char *p = in; *p && w + 1 < n; p++) {
        if (isalnum((unsigned char)*p) || *p == '.' || *p == '_') {
            out[w++] = *p;
            prev_dash = 0;
        } else if (*p == '/') {
            if (w == 0 || out[w - 1] == '/')
                continue;
            out[w++] = '/';
            prev_dash = 0;
        } else if (!prev_dash && w > 0 && out[w - 1] != '/') {
            out[w++] = '-';
            prev_dash = 1;
        }
    }
    while (w && (out[w - 1] == '-' || out[w - 1] == '/'))
        w--;
    for (size_t i = 0; i < w; ) {
        size_t j = i;
        while (j < w && out[j] != '/')
            j++;
        size_t len = j - i;
        if ((len == 1 && out[i] == '.') ||
            (len == 2 && out[i] == '.' && out[i + 1] == '.')) {
            out[i] = '-';
            if (len == 2)
                out[i + 1] = '-';
        }
        i = j + 1;
    }
    while (w && (out[w - 1] == '-' || out[w - 1] == '/'))
        w--;
    if (w == 0 && n > 0)
        out[w++] = 'p';
    out[w] = '\0';
}

static void sanitize_name(const char *in, char *out, size_t n)
{
    profile_sanitize_name(in, out, n);
}

void prof_seed_rng(void)
{
    static bool s_seeded;
    if (!s_seeded) {
        srand((unsigned)(time(NULL) ^ (getpid() << 16)));
        s_seeded = true;
    }
}

void profile_gen_name(char *out, size_t n)
{
    static const char *tags[] = {
        "game", "eco", "cool", "fast", "calm", "work", "play", "trip"
    };
    prof_seed_rng();
    char buf[32];
    snprintf(buf, sizeof(buf), "%s-%03d", tags[rand() % 8], rand() % 1000);
    sanitize_name(buf, out, n);
}

/* ---- paths ------------------------------------------------------------ */

void prof_mkdir_parent(const char *path)
{
    char buf[520];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (!slash || slash == buf)
        return;
    *slash = '\0';
    ut_mkdir_p(buf);
}

/* Remove an empty 1-level group subdirectory after deleting/moving the
 * last snapshot inside it (never removes the root profiles/ dir). */
void prof_cleanup_empty_group_dir(const char *ctr_path)
{
    char root[460], parent[520];
    settings_profiles_dir(root, sizeof(root));
    snprintf(parent, sizeof(parent), "%s", ctr_path);
    char *slash = strrchr(parent, '/');
    if (!slash || slash == parent)
        return;
    *slash = '\0';
    if (strcmp(parent, root) != 0)
        (void)rmdir(parent);
}

void prof_path(const char *name, char *out, size_t n)
{
    char safe[PROFILE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));
    char dir[460];
    settings_profiles_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/%s.ctr", dir, safe);
}

/* ---- list ------------------------------------------------------------- */

void prof_list_from_glob(char list[][PROFILE_NAME_MAX], int *count, int max,
                           const char *pattern, size_t dirlen)
{
    glob_t g;
    if (glob(pattern, 0, NULL, &g) != 0)
        return;
    for (size_t i = 0; i < g.gl_pathc && *count < max; i++) {
        const char *rel = g.gl_pathv[i] + dirlen + 1;
        const char *dot = strrchr(rel, '.');
        size_t len = dot ? (size_t)(dot - rel) : strlen(rel);
        if (len == 0 || len >= PROFILE_NAME_MAX)
            continue;
        if (strchr(rel, '/') && strchr(strchr(rel, '/') + 1, '/'))
            continue;
        snprintf(list[(*count)++], PROFILE_NAME_MAX, "%.*s", (int)len, rel);
    }
    globfree(&g);
}

int prof_name_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

int profile_list(char list[][PROFILE_NAME_MAX], int max)
{
    char dir[460];
    settings_profiles_dir(dir, sizeof(dir));
    ut_mkdir_p(dir);

    char pattern[560];
    int count = 0;
    size_t dirlen = strlen(dir);
    snprintf(pattern, sizeof(pattern), "%s/*.ctr", dir);
    prof_list_from_glob(list, &count, max, pattern, dirlen);
    snprintf(pattern, sizeof(pattern), "%s/*/*.ctr", dir);
    prof_list_from_glob(list, &count, max, pattern, dirlen);
    qsort(list, (size_t)count, PROFILE_NAME_MAX, prof_name_cmp);
    return count;
}

/* ---- model & serialization -------------------------------------------- */

void profile_meta_init(profile_meta_t *m)
{
    memset(m, 0, sizeof(*m));
    m->cpu_boost = -1;
    m->pl_off = -1;
    m->gpu_clock = -1;
    m->panel_od = -1;
    m->fan_cpu_on = -1;
    m->fan_gpu_on = -1;
    m->fan_mid_on = -1;
    m->asusd_ac = -2;
    m->asusd_bat = -2;
}

/* "off" | "Quiet" | "Balanced" | "Performance" for the ac/battery-profile
 * lines; -2 (asusd absent) never reaches a file */
static const char *asusd_name(int v)
{
    if (v == -1)
        return "off";
    return hw_profile_name((hw_profile_t)ut_clamp_i(v, 0, HW_PROF_COUNT - 1));
}

int prof_asusd_value(const char *val)
{
    if (ut_ascii_ieq(val, "off"))
        return -1;
    int v = hw_profile_from_name(val);
    return v >= 0 ? v : -2;
}

bool profile_freq_incompatible(const hw_state_t *hw, const profile_meta_t *m,
                               char *reason, size_t rlen)
{
    if (reason && rlen)
        reason[0] = '\0';
    if (!hw || !m || hw->cpu_n <= 0)
        return false;

    if (m->core_n > 0 && m->topo[0] != '\0') {
        char live_topo[64];
        hw_topology_fingerprint(hw, live_topo, sizeof(live_topo));
        if (live_topo[0] != '\0' && strcmp(m->topo, live_topo) != 0) {
            if (reason && rlen)
                snprintf(reason, rlen, "topo %s != live %s",
                         m->topo, live_topo);
            return true;
        }
    }

    for (int i = 0; i < m->grp_n && i < PROFILE_GRP_MAX; i++) {
        int g = hw_grp_resolve(hw, m->grp_tok[i]);
        if (hw->topo_odd || hw->grp_n <= 0 || g < 0 || g >= hw->grp_n) {
            if (reason && rlen)
                snprintf(reason, rlen, "group '%s' absent", m->grp_tok[i]);
            return true;
        }
        bool any = false;
        for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
            if (hw->core_grp[k] == g && hw_cpu_present(hw, hw->core_cpu[k])) {
                any = true;
                break;
            }
        }
        if (!any) {
            if (reason && rlen)
                snprintf(reason, rlen, "group '%s' has no present cores", m->grp_tok[i]);
            return true;
        }
    }

    for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
        int id = m->core_ids[i];
        if (id < 0 || id >= HW_CPU_MAX || !hw_cpu_present(hw, id)) {
            if (reason && rlen)
                snprintf(reason, rlen, "core %d absent", id);
            return true;
        }
    }
    return false;
}

int prof_eff_mhz_for_cpu(const hw_state_t *hw, int cpu_id, int req)
{
    if (req <= 0)
        return 0;
    int cmax = hw_cpu_max_mhz_for(hw, cpu_id);
    if (cmax > 0 && req > cmax)
        return cmax;
    return req;
}

void profile_meta_compact(const hw_state_t *hw, profile_meta_t *m)
{
    if (!hw || !m || hw->cpu_n <= 0)
        return;
    /* Never silently drop absent rules or forge a new # topo: onto a
     * snapshot whose per-core entries came from another topology. */
    if (profile_freq_incompatible(hw, m, NULL, 0))
        return;

    if (!hw->topo_odd && hw->core_n > 0 && hw->grp_n > 0) {
        int ncores = hw->core_n < HW_CPU_MAX ? hw->core_n : HW_CPU_MAX;
        int ngrps = hw->grp_n < PROFILE_GRP_MAX ? hw->grp_n : PROFILE_GRP_MAX;
        bool orig_has_grp[PROFILE_GRP_MAX] = {0};
        bool orig_has_core_in_grp[PROFILE_GRP_MAX] = {0};
        int tgt[HW_CPU_MAX] = {0};

        if (m->freq > 0) {
            for (int k = 0; k < ncores; k++)
                tgt[k] = prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq);
        }
        for (int i = 0; i < m->grp_n && i < PROFILE_GRP_MAX; i++) {
            int g = hw_grp_resolve(hw, m->grp_tok[i]);
            if (g >= 0 && g < ngrps && m->grp_mhz[i] > 0) {
                orig_has_grp[g] = true;
                for (int k = 0; k < ncores; k++)
                    if (hw->core_grp[k] == g)
                        tgt[k] = prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], m->grp_mhz[i]);
            }
        }
        for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
            if (m->core_mhz[i] <= 0)
                continue;
            int k = hw_cpu_to_core(hw, m->core_ids[i]);
            if (k >= 0 && k < ncores) {
                tgt[k] = prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], m->core_mhz[i]);
                int g = hw->core_grp[k];
                if (g >= 0 && g < ngrps)
                    orig_has_core_in_grp[g] = true;
            }
        }

        m->grp_n = 0;
        m->core_n = 0;

        /* When the snapshot already owns the aggregate ceiling (freq > 0) and
         * every physical core on the CPU resolves to the exact same MHz (or to
         * its own effective aggregate ceiling), collapse directly into `freq`. */
        bool matches_agg = (m->freq > 0 && ncores >= 1);
        for (int k = 0; matches_agg && k < ncores; k++) {
            if (tgt[k] != prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq))
                matches_agg = false;
        }
        bool cpu_uniform = (m->freq > 0 && ncores >= 2 && tgt[0] > 0);
        for (int k = 1; cpu_uniform && k < ncores; k++) {
            if (tgt[k] != tgt[0])
                cpu_uniform = false;
        }
        if (matches_agg) {
            /* keep m->freq, zero group/core overrides */
        } else if (cpu_uniform) {
            m->freq = tgt[0];
        } else {
            for (int g = 0; g < ngrps; g++) {
                int grp_cores = 0;
                bool all_set = true;
                bool grp_matches_agg = (m->freq > 0);
                for (int k = 0; k < ncores; k++) {
                    if (hw->core_grp[k] != g)
                        continue;
                    grp_cores++;
                    if (tgt[k] <= 0)
                        all_set = false;
                    if (m->freq > 0 &&
                        tgt[k] != prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq))
                        grp_matches_agg = false;
                }
                if (grp_cores <= 0 || grp_matches_agg)
                    continue;

                int eff_grp = 0;
                if (all_set) {
                    int best_v = 0, best_cnt = 0;
                    for (int k = 0; k < ncores; k++) {
                        if (hw->core_grp[k] != g)
                            continue;
                        int cnt = 0;
                        for (int j = 0; j < ncores; j++)
                            if (hw->core_grp[j] == g && tgt[j] == tgt[k])
                                cnt++;
                        if (cnt > best_cnt) {
                            best_cnt = cnt;
                            best_v = tgt[k];
                        }
                    }
                    bool fold_grp = (grp_cores >= 2)
                                        ? (best_cnt * 2 > grp_cores)
                                        : (orig_has_grp[g] && !orig_has_core_in_grp[g]);
                    bool best_matches_agg = (m->freq > 0);
                    if (best_matches_agg) {
                        for (int k = 0; k < ncores; k++) {
                            if (hw->core_grp[k] == g &&
                                best_v != prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq)) {
                                best_matches_agg = false;
                                break;
                            }
                        }
                    }
                    if (fold_grp && best_v > 0 && !best_matches_agg &&
                        m->grp_n < PROFILE_GRP_MAX) {
                        snprintf(m->grp_tok[m->grp_n], sizeof(m->grp_tok[0]),
                                 "%s", hw_grp_token(hw, g));
                        m->grp_mhz[m->grp_n] = best_v;
                        m->grp_n++;
                        eff_grp = best_v;
                    }
                }

                int parent = eff_grp > 0 ? eff_grp : m->freq;
                for (int k = 0; k < ncores; k++) {
                    if (hw->core_grp[k] != g)
                        continue;
                    int peff = prof_eff_mhz_for_cpu(hw, hw->core_cpu[k], parent);
                    if (tgt[k] > 0 && tgt[k] != peff && m->core_n < HW_CPU_MAX) {
                        m->core_ids[m->core_n] = hw->core_cpu[k];
                        m->core_mhz[m->core_n] = tgt[k];
                        m->core_n++;
                    }
                }
            }
        }
    } else {
        /* topo_odd fallback: keep unique thread overrides that differ from freq */
        m->grp_n = 0;
        int ids[HW_CPU_MAX], mhz[HW_CPU_MAX], n = 0;
        for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
            int id = m->core_ids[i], v = m->core_mhz[i];
            if (id < 0 || id >= HW_CPU_MAX || v <= 0)
                continue;
            int pos = -1;
            for (int j = 0; j < n; j++) {
                if (ids[j] == id) {
                    pos = j;
                    break;
                }
            }
            if (pos >= 0) {
                mhz[pos] = v;
            } else if (n < HW_CPU_MAX) {
                ids[n] = id;
                mhz[n] = v;
                n++;
            }
        }
        m->core_n = 0;
        for (int i = 0; i < n; i++) {
            if (m->freq > 0 && mhz[i] == prof_eff_mhz_for_cpu(hw, ids[i], m->freq))
                continue;
            m->core_ids[m->core_n] = ids[i];
            m->core_mhz[m->core_n] = mhz[i];
            m->core_n++;
        }
    }

    for (int i = m->grp_n; i < PROFILE_GRP_MAX; i++) {
        m->grp_tok[i][0] = '\0';
        m->grp_mhz[i] = 0;
    }
    for (int i = m->core_n; i < HW_CPU_MAX; i++) {
        m->core_ids[i] = 0;
        m->core_mhz[i] = 0;
    }

    hw_topology_fingerprint(hw, m->topo, sizeof(m->topo));
}

void profile_meta_from_hw(const hw_state_t *hw, profile_meta_t *m)
{
    profile_meta_init(m);
    snprintf(m->device, sizeof(m->device), "%s", hw->model);
    hw_topology_fingerprint(hw, m->topo, sizeof(m->topo));
    snprintf(m->profile, sizeof(m->profile), "%s", hw_profile_name(hw->profile));
    if (hw->epp != HW_EPP_UNKNOWN)
        snprintf(m->epp, sizeof(m->epp), "%s", hw_epp_name(hw->epp));
    m->cpu_boost = hw->cpu_boost ? 1 : 0;
    m->freq = hw->cpu_mhz_limit > 0 ? hw->cpu_mhz_limit : 0;
    for (int c = 0; c < hw->cpu_n && c < HW_CPU_MAX; c++) {
        int id = hw->cpu_ids[c];
        int exp = prof_eff_mhz_for_cpu(hw, id, hw->cpu_mhz_limit);
        if (hw->cpu_mhz_core[id] > 0 && exp > 0 &&
            hw->cpu_mhz_core[id] + 2 < exp &&
            m->core_n < HW_CPU_MAX) {
            m->core_ids[m->core_n] = id;
            m->core_mhz[m->core_n] = hw->cpu_mhz_core[id];
            m->core_n++;
        }
    }
    profile_meta_compact(hw, m);
    if (hw->pl_off) {
        m->pl_off = 1;
    } else if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3)) {
        m->pl_n = (hw->pl_n == 2) ? 2 : 3;
        m->pl1 = hw->pl1;
        m->pl2 = hw->pl2;
        m->pl3 = (m->pl_n == 2) ? 0 : hw->pl3;
    }
    if (hw->cpu_temp_lim > 0)
        m->cpu_temp = hw->cpu_temp_lim;
    else if (hw->cpu_temp_set_valid && hw->cpu_temp_set_c > 0)
        m->cpu_temp = hw->cpu_temp_set_c;
    if (hw->gpu_clock_lock > 0)
        m->gpu_clock = hw->gpu_clock_lock;
    m->panel_od = hw->panel_od ? 1 : 0;
    m->hz = hw->hz_cur > 0 ? hw->hz_cur : 0;
    m->bat = hw->bat_limit > 0 ? hw->bat_limit : 80;
    snprintf(m->kbd, sizeof(m->kbd), "%s", hw_kbd_name(hw->kbd));
    const char *anm = hw_aura_mode_name(hw->aura_mode);
    if (hw->has_aura && anm && hw->aura_rgb >= 0)
        snprintf(m->aura, sizeof(m->aura), "%s %06x", anm, hw->aura_rgb);
    m->asusd_ac = hw->asusd_ac;
    m->asusd_bat = hw->asusd_bat;
    m->fan_cpu_on = hw->fan_cpu_on ? 1 : 0;
    m->fan_gpu_on = hw->fan_gpu_on ? 1 : 0;
    fan_to_csv(&hw->fan_cpu, m->fan_cpu_t, sizeof(m->fan_cpu_t),
               m->fan_cpu_p, sizeof(m->fan_cpu_p));
    fan_to_csv(&hw->fan_gpu, m->fan_gpu_t, sizeof(m->fan_gpu_t),
               m->fan_gpu_p, sizeof(m->fan_gpu_p));
    if (hw->has_fan_mid) {
        m->fan_mid_on = hw->fan_mid_on ? 1 : 0;
        fan_to_csv(&hw->fan_mid, m->fan_mid_t, sizeof(m->fan_mid_t),
                   m->fan_mid_p, sizeof(m->fan_mid_p));
    }
}

int profile_save_meta(const char *name, const profile_meta_t *m)
{
    char safe[PROFILE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));

    char path[520];
    prof_path(safe, path, sizeof(path));
    prof_mkdir_parent(path);
    char tmp[544];
    FILE *f = ut_atomic_begin(path, tmp, sizeof(tmp));
    if (!f)
        return -1;

    char saved[24] = "";
    time_t now = time(NULL);
    struct tm tm_buf;
    if (localtime_r(&now, &tm_buf))
        strftime(saved, sizeof(saved), "%Y-%m-%d %H:%M", &tm_buf);

    fprintf(f, "# ctron snapshot\n");
    fprintf(f, "# saved: %s\n", saved[0] ? saved : (m->saved[0] ? m->saved : "unknown"));
    if (m->device[0])
        fprintf(f, "# device: %s\n", m->device);
    if (m->topo[0])
        fprintf(f, "# topo: %s\n", m->topo);
    if (m->note[0])
        fprintf(f, "# note: %s\n", m->note);

    fprintf(f, "[perf]\n");
    if (m->profile[0])
        fprintf(f, "profile = %s\n", m->profile);
    if (m->epp[0])
        fprintf(f, "epp = %s\n", m->epp);
    if (m->cpu_boost >= 0)
        fprintf(f, "cpu-boost = %s\n", m->cpu_boost ? "on" : "off");
    if (m->asusd_ac >= -1)
        fprintf(f, "ac-profile = %s\n", asusd_name(m->asusd_ac));
    if (m->asusd_bat >= -1)
        fprintf(f, "battery-profile = %s\n", asusd_name(m->asusd_bat));
    if (m->freq > 0)
        fprintf(f, "freq = %d\n", m->freq);
    for (int i = 0; i < m->grp_n && i < PROFILE_GRP_MAX; i++) {
        if (m->grp_tok[i][0] && m->grp_mhz[i] > 0)
            fprintf(f, "freq = group %s %d\n", m->grp_tok[i], m->grp_mhz[i]);
    }
    for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
        if (m->core_mhz[i] > 0)
            fprintf(f, "freq = core %d %d\n", m->core_ids[i], m->core_mhz[i]);
    }

    fprintf(f, "[power]\n");
    if (m->pl_off == 1)
        fprintf(f, "pl = off\n");
    else if (m->pl_preset[0])
        fprintf(f, "pl = %s\n", m->pl_preset);
    else if (m->pl_n == 2 && m->pl1 > 0 && m->pl2 > 0)
        fprintf(f, "pl = %d,%d\n", m->pl1, m->pl2);
    else if (m->pl1 > 0 && m->pl2 > 0 && m->pl3 > 0)
        fprintf(f, "pl = %d,%d,%d\n", m->pl1, m->pl2, m->pl3);
    if (m->cpu_temp == -1)
        fprintf(f, "cpu-temp = off\n");
    else if (m->cpu_temp > 0)
        fprintf(f, "cpu-temp = %d\n", m->cpu_temp);
    if (m->gpu_clock == 0)
        fprintf(f, "gpu-clock = reset\n");
    else if (m->gpu_clock > 0)
        fprintf(f, "gpu-clock = %d\n", m->gpu_clock);
    if (m->panel_od >= 0)
        fprintf(f, "panel-od = %s\n", m->panel_od ? "on" : "off");
    if (m->hz > 0)
        fprintf(f, "hz = %d\n", m->hz);
    if (m->bat > 0)
        fprintf(f, "battery = %d\n", m->bat);
    if (m->fan_cpu_on >= 0)
        fprintf(f, "fan_cpu = %d\n", m->fan_cpu_on ? 1 : 0);
    if (m->fan_gpu_on >= 0)
        fprintf(f, "fan_gpu = %d\n", m->fan_gpu_on ? 1 : 0);
    if (m->fan_mid_on >= 0)
        fprintf(f, "fan_mid = %d\n", m->fan_mid_on ? 1 : 0);
    if (m->fan_cpu_t[0] && m->fan_cpu_p[0])
        fprintf(f, "fan-curve cpu = %s %s\n", m->fan_cpu_t, m->fan_cpu_p);
    if (m->fan_gpu_t[0] && m->fan_gpu_p[0])
        fprintf(f, "fan-curve gpu = %s %s\n", m->fan_gpu_t, m->fan_gpu_p);
    if (m->fan_mid_t[0] && m->fan_mid_p[0])
        fprintf(f, "fan-curve mid = %s %s\n", m->fan_mid_t, m->fan_mid_p);

    fprintf(f, "[light]\n");
    if (m->kbd[0])
        fprintf(f, "kbd = %s\n", m->kbd);
    if (m->aura[0])
        fprintf(f, "aura = %s\n", m->aura);

    if (ut_atomic_commit(f, tmp, path) != 0)
        return -1;
    ut_log("snapshot saved: %s", safe);
    return 0;
}

/* ---- export ----------------------------------------------------------- */

void profile_capture_line(const hw_state_t *hw, char *out, size_t n)
{
    char hz[16], fq[16];
    if (hw->hz_cur > 0) snprintf(hz, sizeof(hz), "%d Hz", hw->hz_cur);
    else snprintf(hz, sizeof(hz), "-- Hz");
    if (hw->cpu_mhz_limit > 0) snprintf(fq, sizeof(fq), "%d MHz", hw->cpu_mhz_limit);
    else snprintf(fq, sizeof(fq), "-- MHz");

    int w = snprintf(out, n,
                     "%s · epp %s · %s · boost %s · %s · od %s · bat %d%% · kbd %s · fans %s/%s%s%s",
                     hw_profile_name(hw->profile), hw_epp_name(hw->epp),
                     fq, hw->cpu_boost ? "on" : "off",
                     hz, hw->panel_od ? "on" : "off",
                     hw->bat_limit > 0 ? hw->bat_limit : 80,
                     hw_kbd_name(hw->kbd),
                     hw->fan_cpu_on ? "on" : "off", hw->fan_gpu_on ? "on" : "off",
                     hw->has_fan_mid ? "/" : "",
                     hw->has_fan_mid ? (hw->fan_mid_on ? "on" : "off") : "");
    if (w < 0 || (size_t)w >= n)
        return;
    size_t off = (size_t)w;
    if (hw->gpu_clock_lock > 0 && off < n) {
        w = snprintf(out + off, n - off, " · gpu %d", hw->gpu_clock_lock);
        if (w > 0 && (size_t)w < n - off)
            off += (size_t)w;
    }
    if (hw->pl_off && off < n) {
        w = snprintf(out + off, n - off, " · pl off");
        if (w > 0 && (size_t)w < n - off)
            off += (size_t)w;
    } else if (hw_pl_vals_valid(hw->pl_n, hw->pl1, hw->pl2, hw->pl3) && off < n) {
        if (hw->pl_n == 2)
            w = snprintf(out + off, n - off, " · pl %d/%d", hw->pl1, hw->pl2);
        else
            w = snprintf(out + off, n - off, " · pl %d/%d/%d",
                         hw->pl1, hw->pl2, hw->pl3);
        if (w > 0 && (size_t)w < n - off)
            off += (size_t)w;
    }
    if (hw->cpu_temp_lim > 0 && off < n)
        snprintf(out + off, n - off, " · %s %d°C",
                 hw->cpu_vendor == HW_CPU_INTEL ? "tcc" : "tctl",
                 hw->cpu_temp_lim);
}

int profile_export(const char *name, const hw_state_t *hw)
{
    char safe[PROFILE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));

    profile_meta_t m, prev;
    profile_meta_from_hw(hw, &m);
    /* preserve an existing note when overwriting/updating a snapshot */
    if (profile_meta_parse(safe, &prev) == 0 && prev.note[0])
        snprintf(m.note, sizeof(m.note), "%s", prev.note);

    return profile_save_meta(safe, &m);
}

/* ---- aura / core-rule helpers ------------------------------------------ */

static bool is_hex6(const char *s)
{
    return strlen(s) == 6 &&
           strspn(s, "0123456789abcdefABCDEF") == 6;
}

int profile_aura_normalize(const char *val, char *out, size_t n)
{
    if (out && n)
        out[0] = '\0';
    char eff[32] = {0}, col[32] = {0}, extra[8] = {0};
    if (!val || sscanf(val, "%31s %31s", eff, col) < 1)
        return -1;
    /* anything after the colour is a typo, not part of the value */
    if (sscanf(val, "%*s %*s %7s", extra) == 1)
        return -1;
    int e = ctrl_aura_effect_idx(eff);
    if (e < 0)
        return -1;
    const char *hex = AURA_COLOR_HEX[0];
    if (col[0]) {
        if (is_hex6(col)) {
            hex = col;
        } else {
            hex = NULL;
            for (int i = 0; i < AURA_COLOR_COUNT; i++) {
                if (ut_ascii_ieq(col, AURA_COLOR_NAMES[i])) {
                    hex = AURA_COLOR_HEX[i];
                    break;
                }
            }
            if (!hex)
                return -1;
        }
    }
    int w = snprintf(out, n, "%s %s", AURA_EFFECTS[e], hex);
    return (w > 0 && (size_t)w < n) ? 0 : -1;
}

int profile_aura_split(const char *aura, char *eff, size_t effn,
                       char *hex, size_t hexn)
{
    if (eff && effn)
        eff[0] = '\0';
    if (hex && hexn)
        hex[0] = '\0';
    char e[32] = {0}, h[8] = {0};
    if (!aura || sscanf(aura, "%31s %7s", e, h) != 2 ||
        ctrl_aura_effect_idx(e) < 0 || !is_hex6(h))
        return -1;
    if (eff)
        snprintf(eff, effn, "%s", e);
    if (hex)
        snprintf(hex, hexn, "%s", h);
    return 0;
}

/* ---- unified validation & import -------------------------------------- */

#define PROFILE_STEPS_MAX (HW_CPU_MAX + 64)

enum {
    PSTEP_CMD = 0,
    PSTEP_FAN_SW,
    PSTEP_FAN_CURVE,
};

typedef struct {
    int kind;
    char key[32];
    char val[224];
} profile_step_t;

typedef struct {
    char topo[64];
    bool has_core_freq;
    bool has_freq;
    int fan_cpu_on;
    int fan_gpu_on;
    int fan_mid_on;
    bool has_curves;
    bool has_mid_curve;
    char fc_t[128], fc_p[128];
    char fg_t[128], fg_p[128];
    char fm_t[128], fm_p[128];
    int n_steps;
    profile_step_t steps[PROFILE_STEPS_MAX];
} profile_plan_t;

static void plan_err_add(const char *snap, int *failed, char *agg, size_t aggn,
                         size_t *off, const char *msg)
{
    (*failed)++;
    ut_log("snapshot '%s': invalid — %s", snap, msg);
    if (!agg || aggn == 0 || *off + 1 >= aggn)
        return;
    int w = snprintf(agg + *off, aggn - *off, "%s%s",
                     *failed > 1 ? "; " : "", msg);
    if (w > 0) {
        size_t adv = (size_t)w;
        *off = (*off + adv < aggn) ? (*off + adv) : (aggn - 1);
    }
}

static int profile_plan_build(const char *name, const hw_state_t *hw,
                              profile_plan_t *plan, char *err, size_t errn)
{
    if (err && errn)
        err[0] = '\0';
    memset(plan, 0, sizeof(*plan));
    plan->fan_cpu_on = -1;
    plan->fan_gpu_on = -1;
    plan->fan_mid_on = -1;

    char path[520];
    prof_path(name, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) {
        if (err && errn)
            snprintf(err, errn, "no such snapshot");
        return -1;
    }

    char line[512];
    char agg[256] = "";
    size_t agg_off = 0;
    int failed = 0;
    int lineno = 0;
    int r;

    while ((r = ut_fgets_full(line, sizeof(line), f)) != 0) {
        lineno++;
        if (r < 0) {
            char m[64];
            snprintf(m, sizeof(m), "line %d: overlong line", lineno);
            plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
            continue;
        }
        char *s = ut_trim(line);
        if (!*s)
            continue;
        if (!strncmp(s, "# topo:", 7)) {
            snprintf(plan->topo, sizeof(plan->topo), "%.*s",
                     (int)sizeof(plan->topo) - 1, ut_trim(s + 7));
            continue;
        }
        if (*s == '#' || *s == ';')
            continue;
        if (*s == '[') {
            if (!strchr(s, ']')) {
                char m[64];
                snprintf(m, sizeof(m), "line %d: unterminated section", lineno);
                plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
            }
            continue;
        }

        const char *key = NULL, *val = NULL;
        char *eq = strchr(s, '=');
        if (!eq) {
            if (ut_ascii_ineq(s, "freq core ", 10) ||
                ut_ascii_ineq(s, "freq group ", 11)) {
                key = "freq";
                val = ut_trim(s + 5);
            } else {
                char m[96];
                snprintf(m, sizeof(m), "line %d: expected key = value ('%.40s')",
                         lineno, s);
                plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
                continue;
            }
        } else {
            *eq = '\0';
            key = ut_trim(s);
            val = ut_trim(eq + 1);
            if (!*key) {
                char m[64];
                snprintf(m, sizeof(m), "line %d: empty key", lineno);
                plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
                continue;
            }
        }

        if (ut_ascii_ieq(key, "fan_cpu") || ut_ascii_ieq(key, "fan_gpu") ||
            ut_ascii_ieq(key, "fan_mid")) {
            int b = cmd_parse_bool(val);
            if (b < 0) {
                char m[64];
                snprintf(m, sizeof(m), "%s: expected 0|1|on|off", key);
                plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
                continue;
            }
            if (ut_ascii_ieq(key, "fan_cpu"))
                plan->fan_cpu_on = b;
            else if (ut_ascii_ieq(key, "fan_gpu"))
                plan->fan_gpu_on = b;
            else
                plan->fan_mid_on = b;
            if (plan->n_steps < PROFILE_STEPS_MAX) {
                profile_step_t *st = &plan->steps[plan->n_steps++];
                st->kind = PSTEP_FAN_SW;
                snprintf(st->key, sizeof(st->key), "%s", key);
                snprintf(st->val, sizeof(st->val), "%s", b ? "on" : "off");
            }
            continue;
        }

        if (ut_ascii_ineq(key, "fan-curve", 9) &&
            (key[9] == ' ' || key[9] == '\t')) {
            char side_buf[32];
            snprintf(side_buf, sizeof(side_buf), "%.31s", key + 9);
            char *side = ut_trim(side_buf);
            char t[96] = {0}, p[96] = {0}, extra[8] = {0};
            fan_curve_t fc;
            if ((!ut_ascii_ieq(side, "cpu") && !ut_ascii_ieq(side, "gpu") &&
                 !ut_ascii_ieq(side, "mid")) ||
                sscanf(val, "%95s %95s %7s", t, p, extra) != 2 ||
                fan_from_csv(&fc, t, p) < 0) {
                char m[96];
                snprintf(m, sizeof(m), "fan-curve %.16s: bad csv",
                         side[0] ? side : "?");
                plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
                continue;
            }
            if (ut_ascii_ieq(side, "cpu")) {
                snprintf(plan->fc_t, sizeof(plan->fc_t), "%s", t);
                snprintf(plan->fc_p, sizeof(plan->fc_p), "%s", p);
                plan->has_curves = true;
            } else if (ut_ascii_ieq(side, "gpu")) {
                snprintf(plan->fg_t, sizeof(plan->fg_t), "%s", t);
                snprintf(plan->fg_p, sizeof(plan->fg_p), "%s", p);
                plan->has_curves = true;
            } else {
                snprintf(plan->fm_t, sizeof(plan->fm_t), "%s", t);
                snprintf(plan->fm_p, sizeof(plan->fm_p), "%s", p);
                plan->has_mid_curve = true;
            }
            if (plan->n_steps < PROFILE_STEPS_MAX) {
                profile_step_t *st = &plan->steps[plan->n_steps++];
                st->kind = PSTEP_FAN_CURVE;
                snprintf(st->key, sizeof(st->key), "%s", side);
                snprintf(st->val, sizeof(st->val), "%s %s", t, p);
            }
            continue;
        }

        char serr[128] = "";
        if (cmd_validate(hw, key, val, serr, sizeof(serr)) != 0) {
            char m[160];
            if (serr[0])
                snprintf(m, sizeof(m), "%s", serr);
            else
                snprintf(m, sizeof(m), "%s: invalid value", key);
            plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
            continue;
        }

        if (plan->n_steps >= PROFILE_STEPS_MAX) {
            plan_err_add(name, &failed, agg, sizeof(agg), &agg_off,
                         "too many steps in snapshot");
            break;
        }

        if (ut_ascii_ieq(key, "freq")) {
            plan->has_freq = true;
            if (ut_ascii_ineq(val, "core", 4) &&
                (val[4] == ' ' || val[4] == '\t'))
                plan->has_core_freq = true;
        }

        profile_step_t *st = &plan->steps[plan->n_steps++];
        st->kind = PSTEP_CMD;
        snprintf(st->key, sizeof(st->key), "%.*s",
                 (int)sizeof(st->key) - 1, key);
        snprintf(st->val, sizeof(st->val), "%.*s",
                 (int)sizeof(st->val) - 1, val);
    }
    fclose(f);

    if (plan->has_core_freq && plan->topo[0] != '\0') {
        char live_topo[64];
        hw_topology_fingerprint(hw, live_topo, sizeof(live_topo));
        if (live_topo[0] != '\0' && strcmp(plan->topo, live_topo) != 0) {
            char m[256];
            snprintf(m, sizeof(m),
                     "topology mismatch (%s != live %s) — clear per-core caps [c->x] or re-export",
                     plan->topo, live_topo);
            plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
        }
    }

    if (failed > 0) {
        if (err && errn) {
            if (failed == 1)
                snprintf(err, errn, "%s", agg);
            else
                snprintf(err, errn, "%d errors: %s", failed, agg);
        }
        return -1;
    }
    return 0;
}

static bool is_prof_step(const char *key)
{
    return ut_ascii_ieq(key, "profile") ||
           ut_ascii_ieq(key, "ac-profile") ||
           ut_ascii_ieq(key, "battery-profile");
}

static bool is_smu_step(const char *key)
{
    return ut_ascii_ieq(key, "pl") || ut_ascii_ieq(key, "cpu-temp");
}

static void stage_cpu_target(const hw_state_t *hw, int *tgt, int ncpus,
                             int cpu_id, int mhz)
{
    for (int c = 0; c < ncpus; c++) {
        if (hw->cpu_ids[c] == cpu_id) {
            tgt[c] = mhz;
            return;
        }
    }
}

int profile_import(const char *name, hw_state_t *hw, char *err, size_t errn)
{
    profile_plan_t *plan = calloc(1, sizeof(*plan));
    if (!plan) {
        if (err && errn)
            snprintf(err, errn, "out of memory");
        return -1;
    }
    if (profile_plan_build(name, hw, plan, err, errn) != 0) {
        free(plan);
        return -1;
    }

    int failed = 0;
    bool profile_switched = false;
    long prof_ms = 0;

    /* 1. Platform / asusd auto-profiles first so EC / power-profiles-daemon /
     *    asusd transitions never clobber CPU boost, EPP, ceilings, fans, or PL. */
    for (int i = 0; i < plan->n_steps; i++) {
        const profile_step_t *st = &plan->steps[i];
        if (st->kind != PSTEP_CMD || !is_prof_step(st->key))
            continue;
        char serr[128] = "";
        if (cmd_run(hw, st->key, st->val, serr, sizeof(serr)) != 0) {
            ut_log("snapshot '%s': step '%s' failed (%s)",
                   name, st->key, serr);
            failed++;
        } else {
            profile_switched = true;
            prof_ms = ut_mono_ms();
        }
    }

    if (profile_switched && !ut_sys_root())
        usleep(300000);

    /* 1b. Apply cpu-boost BEFORE CPU frequency ceilings so `cpu-boost = on`
     *     opens `cpuinfo_max_freq` before `scaling_max_freq` is written. */
    for (int i = 0; i < plan->n_steps; i++) {
        const profile_step_t *st = &plan->steps[i];
        if (st->kind != PSTEP_CMD || !ut_ascii_ieq(st->key, "cpu-boost"))
            continue;
        char serr[128] = "";
        if (cmd_run(hw, st->key, st->val, serr, sizeof(serr)) != 0) {
            ut_log("snapshot '%s': step '%s' failed (%s)",
                   name, st->key, serr);
            failed++;
        }
    }

    /* 2. Consolidated CPU frequency ceilings (aggregate -> ccd -> core in
     *    file order), written in batched MHz buckets with post-switch settle. */
    if (plan->has_freq) {
        if (hw->cpu_n > 0) {
            int ncpus = hw->cpu_n < HW_CPU_MAX ? hw->cpu_n : HW_CPU_MAX;
            int tgt[HW_CPU_MAX] = {0};
            for (int i = 0; i < plan->n_steps; i++) {
                const profile_step_t *st = &plan->steps[i];
                if (st->kind != PSTEP_CMD || !ut_ascii_ieq(st->key, "freq"))
                    continue;
                int id = 0, mhz = 0;
                char gtok[32] = {0};
                if (ut_ascii_ineq(st->val, "core", 4) &&
                    sscanf(st->val + 4, " %d %d", &id, &mhz) == 2) {
                    stage_cpu_target(hw, tgt, ncpus, id, mhz);
                    int sib = hw_cpu_sibling(hw, id);
                    if (sib >= 0 && sib != id)
                        stage_cpu_target(hw, tgt, ncpus, sib, mhz);
                } else if (ut_ascii_ineq(st->val, "group", 5) &&
                           sscanf(st->val + 5, " %31s %d", gtok, &mhz) == 2) {
                    int g = hw_grp_resolve(hw, gtok);
                    if (g >= 0) {
                        for (int k = 0; k < hw->core_n && k < HW_CPU_MAX; k++) {
                            if (hw->core_grp[k] != g)
                                continue;
                            stage_cpu_target(hw, tgt, ncpus, hw->core_cpu[k], mhz);
                            if (hw->core_sib[k] >= 0)
                                stage_cpu_target(hw, tgt, ncpus,
                                                 hw->core_sib[k], mhz);
                        }
                    }
                } else if (sscanf(st->val, " %d", &mhz) == 1 && mhz > 0) {
                    for (int c = 0; c < ncpus; c++)
                        tgt[c] = mhz;
                }
            }
            int ids[HW_CPU_MAX], vals[HW_CPU_MAX], nt = 0;
            for (int c = 0; c < ncpus; c++) {
                if (tgt[c] > 0) {
                    ids[nt] = hw->cpu_ids[c];
                    vals[nt] = tgt[c];
                    nt++;
                }
            }
            if (nt > 0) {
                if (ctrl_apply_cpu_ceilings(hw, ids, vals, nt,
                                            profile_switched) != 0)
                    failed++;
            }
        } else {
            failed++;
        }
    }

    /* 3. Non-profile, non-cpu-boost, non-freq, non-SMU commands. */
    for (int i = 0; i < plan->n_steps; i++) {
        const profile_step_t *st = &plan->steps[i];
        if (st->kind != PSTEP_CMD || is_prof_step(st->key) ||
            ut_ascii_ieq(st->key, "cpu-boost") ||
            ut_ascii_ieq(st->key, "freq") || is_smu_step(st->key))
            continue;
        /* avoid needless sudo nvidia-smi -rgc if GPU is already unlocked */
        if (ut_ascii_ieq(st->key, "gpu-clock") &&
            (ut_ascii_ieq(st->val, "reset") || ut_ascii_ieq(st->val, "off")) &&
            hw->gpu_clock_lock == 0)
            continue;

        char serr[128] = "";
        if (cmd_run(hw, st->key, st->val, serr, sizeof(serr)) != 0) {
            ut_log("snapshot '%s': step '%s' failed (%s)",
                   name, st->key, serr);
            failed++;
        }
    }

    /* 4. Fan curves & custom-fan enable flags BEFORE SMU/PPT writes:
     *    enabling/switching ASUS EC fan curves changes EC fan mode and can
     *    wipe previously written PPT/SMU limits (verified in asusd + EC). */
    if (plan->fc_t[0] && plan->fc_p[0])
        fan_from_csv(&hw->fan_cpu, plan->fc_t, plan->fc_p);
    if (plan->fg_t[0] && plan->fg_p[0])
        fan_from_csv(&hw->fan_gpu, plan->fg_t, plan->fg_p);
    if (hw->has_fan_mid && plan->fm_t[0] && plan->fm_p[0])
        fan_from_csv(&hw->fan_mid, plan->fm_t, plan->fm_p);
    if (plan->fan_cpu_on >= 0)
        hw->fan_cpu_on = (plan->fan_cpu_on != 0);
    if (plan->fan_gpu_on >= 0)
        hw->fan_gpu_on = (plan->fan_gpu_on != 0);
    if (hw->has_fan_mid && plan->fan_mid_on >= 0)
        hw->fan_mid_on = (plan->fan_mid_on != 0);

    bool fan_applied = false;
    bool write_curves = plan->has_curves || (hw->has_fan_mid && plan->has_mid_curve);
    bool write_sw = (plan->fan_cpu_on >= 0 || plan->fan_gpu_on >= 0 ||
                     (hw->has_fan_mid && plan->fan_mid_on >= 0));
    if (write_curves) {
        hw->fan_staged = true;
        if (hw->has_fan_curve || hw->has_asusctl) {
            ut_progress("snapshot: fan curves");
            if (ctrl_fan_write(hw) != 0)
                failed++;
            else
                fan_applied = true;
        }
    } else if (write_sw) {
        if (ctrl_fan_set_enabled_ex(hw, hw->fan_cpu_on, hw->fan_gpu_on,
                                    hw->fan_mid_on) != 0)
            failed++;
        else
            fan_applied = true;
    }

    /* 5. SMU PPT & Tctl LAST, after EC profile and fan-mode transitions finish
     *    flushing. Measured live on ASUS TUF A16 FA608PP (Dragon Range):
     *    EC re-applies stock profile limits at +0.6 s and again around +1.5 s
     *    after platform_profile changes; waiting until >=3000 ms post-switch
     *    on ryzen_smu/ryzenadj (1000 ms on armoury/RAPL) makes writes stick. */
    bool has_smu = false;
    for (int i = 0; i < plan->n_steps; i++) {
        if (plan->steps[i].kind == PSTEP_CMD && is_smu_step(plan->steps[i].key)) {
            has_smu = true;
            break;
        }
    }
    if (has_smu) {
        if (!ut_sys_root()) {
            if (profile_switched) {
                long target = (hw->pl_mode == HW_PL_RYZEN_SMU ||
                               hw->pl_mode == HW_PL_RYZENADJ) ? 3000 : 1000;
                long elapsed = ut_mono_ms() - prof_ms;
                long rem = target - elapsed;
                if (rem > 0) {
                    ut_progress("ec: settling after profile switch");
                    usleep((useconds_t)rem * 1000u);
                }
            } else if (fan_applied) {
                usleep(300000);
            }
        }
        for (int i = 0; i < plan->n_steps; i++) {
            const profile_step_t *st = &plan->steps[i];
            if (st->kind != PSTEP_CMD || !is_smu_step(st->key))
                continue;
            char serr[128] = "";
            if (cmd_run(hw, st->key, st->val, serr, sizeof(serr)) != 0) {
                ut_log("snapshot '%s': step '%s' failed (%s)",
                       name, st->key, serr);
                failed++;
            }
        }
    }

    free(plan);
    if (failed && err && errn)
        snprintf(err, errn, "%d step(s) failed (see log)", failed);
    ut_log("snapshot applied: %s", name);
    return failed ? -1 : 0;
}

int profile_dry_run(const char *name, const hw_state_t *hw, FILE *out,
                    char *err, size_t errn)
{
    profile_plan_t *plan = calloc(1, sizeof(*plan));
    if (!plan) {
        if (err && errn)
            snprintf(err, errn, "out of memory");
        return -1;
    }
    int rc = profile_plan_build(name, hw, plan, err, errn);
    if (rc == 0 && out) {
        for (int i = 0; i < plan->n_steps; i++) {
            const profile_step_t *st = &plan->steps[i];
            if (st->kind == PSTEP_FAN_CURVE)
                fprintf(out, "dry-run: fan-curve %s = %s\n", st->key, st->val);
            else
                fprintf(out, "dry-run: %s = %s\n", st->key, st->val);
        }
        if (plan->has_curves || plan->has_mid_curve)
            fprintf(out, "dry-run: fan-write\n");
    }
    free(plan);
    return rc;
}

