#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "profile.h"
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

void profile_gen_name(char *out, size_t n)
{
    static const char *tags[] = {
        "game", "eco", "cool", "fast", "calm", "work", "play", "trip"
    };
    srand((unsigned)(time(NULL) ^ getpid()));
    char buf[32];
    snprintf(buf, sizeof(buf), "%s-%03d", tags[rand() % 8], rand() % 1000);
    sanitize_name(buf, out, n);
}

/* ---- paths ------------------------------------------------------------ */

static void mkdir_parent(const char *path)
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
static void cleanup_empty_group_dir(const char *ctr_path)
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

static void profile_path(const char *name, char *out, size_t n)
{
    char safe[PROFILE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));
    char dir[460];
    settings_profiles_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/%s.ctr", dir, safe);
}

/* ---- list ------------------------------------------------------------- */

static void list_from_glob(char list[][PROFILE_NAME_MAX], int *count, int max,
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

static int name_cmp(const void *a, const void *b)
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
    list_from_glob(list, &count, max, pattern, dirlen);
    snprintf(pattern, sizeof(pattern), "%s/*/*.ctr", dir);
    list_from_glob(list, &count, max, pattern, dirlen);
    qsort(list, (size_t)count, PROFILE_NAME_MAX, name_cmp);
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

static int asusd_value(const char *val)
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

static int eff_mhz_for_cpu(const hw_state_t *hw, int cpu_id, int req)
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
                tgt[k] = eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq);
        }
        for (int i = 0; i < m->grp_n && i < PROFILE_GRP_MAX; i++) {
            int g = hw_grp_resolve(hw, m->grp_tok[i]);
            if (g >= 0 && g < ngrps && m->grp_mhz[i] > 0) {
                orig_has_grp[g] = true;
                for (int k = 0; k < ncores; k++)
                    if (hw->core_grp[k] == g)
                        tgt[k] = eff_mhz_for_cpu(hw, hw->core_cpu[k], m->grp_mhz[i]);
            }
        }
        for (int i = 0; i < m->core_n && i < HW_CPU_MAX; i++) {
            if (m->core_mhz[i] <= 0)
                continue;
            int k = hw_cpu_to_core(hw, m->core_ids[i]);
            if (k >= 0 && k < ncores) {
                tgt[k] = eff_mhz_for_cpu(hw, hw->core_cpu[k], m->core_mhz[i]);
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
            if (tgt[k] != eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq))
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
                        tgt[k] != eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq))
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
                                best_v != eff_mhz_for_cpu(hw, hw->core_cpu[k], m->freq)) {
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
                    int peff = eff_mhz_for_cpu(hw, hw->core_cpu[k], parent);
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
            if (m->freq > 0 && mhz[i] == eff_mhz_for_cpu(hw, ids[i], m->freq))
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
        int exp = eff_mhz_for_cpu(hw, id, hw->cpu_mhz_limit);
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
    /* only the static effect has a mode number ctron can write back */
    if (hw->has_aura && hw->aura_mode == HW_AURA_MODE_STATIC && hw->aura_rgb >= 0)
        snprintf(m->aura, sizeof(m->aura), "static %06x", hw->aura_rgb);
    m->asusd_ac = hw->asusd_ac;
    m->asusd_bat = hw->asusd_bat;
    m->fan_cpu_on = hw->fan_cpu_on ? 1 : 0;
    m->fan_gpu_on = hw->fan_gpu_on ? 1 : 0;
    fan_to_csv(&hw->fan_cpu, m->fan_cpu_t, sizeof(m->fan_cpu_t),
               m->fan_cpu_p, sizeof(m->fan_cpu_p));
    fan_to_csv(&hw->fan_gpu, m->fan_gpu_t, sizeof(m->fan_gpu_t),
               m->fan_gpu_p, sizeof(m->fan_gpu_p));
}

int profile_save_meta(const char *name, const profile_meta_t *m)
{
    char safe[PROFILE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));

    char path[520];
    profile_path(safe, path, sizeof(path));
    mkdir_parent(path);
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
    if (m->fan_cpu_t[0] && m->fan_cpu_p[0])
        fprintf(f, "fan-curve cpu = %s %s\n", m->fan_cpu_t, m->fan_cpu_p);
    if (m->fan_gpu_t[0] && m->fan_gpu_p[0])
        fprintf(f, "fan-curve gpu = %s %s\n", m->fan_gpu_t, m->fan_gpu_p);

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
                     "%s · epp %s · %s · boost %s · %s · od %s · bat %d%% · kbd %s · fans %s/%s",
                     hw_profile_name(hw->profile), hw_epp_name(hw->epp),
                     fq, hw->cpu_boost ? "on" : "off",
                     hz, hw->panel_od ? "on" : "off",
                     hw->bat_limit > 0 ? hw->bat_limit : 80,
                     hw_kbd_name(hw->kbd),
                     hw->fan_cpu_on ? "on" : "off", hw->fan_gpu_on ? "on" : "off");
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
    bool has_curves;
    char fc_t[128], fc_p[128];
    char fg_t[128], fg_p[128];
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

    char path[520];
    profile_path(name, path, sizeof(path));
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
            if (!strncasecmp(s, "freq core ", 10) ||
                !strncasecmp(s, "freq group ", 11)) {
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

        if (ut_ascii_ieq(key, "fan_cpu") || ut_ascii_ieq(key, "fan_gpu")) {
            int b = cmd_parse_bool(val);
            if (b < 0) {
                char m[64];
                snprintf(m, sizeof(m), "%s: expected 0|1|on|off", key);
                plan_err_add(name, &failed, agg, sizeof(agg), &agg_off, m);
                continue;
            }
            if (ut_ascii_ieq(key, "fan_cpu"))
                plan->fan_cpu_on = b;
            else
                plan->fan_gpu_on = b;
            if (plan->n_steps < PROFILE_STEPS_MAX) {
                profile_step_t *st = &plan->steps[plan->n_steps++];
                st->kind = PSTEP_FAN_SW;
                snprintf(st->key, sizeof(st->key), "%s", key);
                snprintf(st->val, sizeof(st->val), "%s", b ? "on" : "off");
            }
            continue;
        }

        if (!strncasecmp(key, "fan-curve", 9) &&
            (key[9] == ' ' || key[9] == '\t')) {
            char side_buf[32];
            snprintf(side_buf, sizeof(side_buf), "%.31s", key + 9);
            char *side = ut_trim(side_buf);
            char t[96] = {0}, p[96] = {0}, extra[8] = {0};
            fan_curve_t fc;
            if ((!ut_ascii_ieq(side, "cpu") && !ut_ascii_ieq(side, "gpu")) ||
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
            } else {
                snprintf(plan->fg_t, sizeof(plan->fg_t), "%s", t);
                snprintf(plan->fg_p, sizeof(plan->fg_p), "%s", p);
            }
            plan->has_curves = true;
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
            if (!strncasecmp(val, "core", 4) &&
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
    bool freq_settled = false;

    /* 1. Platform / asusd auto-profiles first so EC / power-profiles-daemon /
     *    asusd transitions never clobber CPU boost, EPP, ceilings, or SMU PPT. */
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
        }
    }

    if (profile_switched) {
        usleep(300000);
        freq_settled = true;
    }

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
                if (!strncasecmp(st->val, "core", 4) &&
                    sscanf(st->val + 4, " %d %d", &id, &mhz) == 2) {
                    stage_cpu_target(hw, tgt, ncpus, id, mhz);
                    int sib = hw_cpu_sibling(hw, id);
                    if (sib >= 0 && sib != id)
                        stage_cpu_target(hw, tgt, ncpus, sib, mhz);
                } else if (!strncasecmp(st->val, "group", 5) &&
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
                if (profile_switched)
                    freq_settled = true;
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

    /* 4. SMU PPT & Tctl after EC profile transition settles. */
    bool has_smu = false;
    for (int i = 0; i < plan->n_steps; i++) {
        if (plan->steps[i].kind == PSTEP_CMD && is_smu_step(plan->steps[i].key)) {
            has_smu = true;
            break;
        }
    }
    if (has_smu) {
        if (profile_switched && !freq_settled)
            usleep(300000);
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

    /* 5. Fan curves & custom-fan enable flags. */
    if (plan->fc_t[0] && plan->fc_p[0])
        fan_from_csv(&hw->fan_cpu, plan->fc_t, plan->fc_p);
    if (plan->fg_t[0] && plan->fg_p[0])
        fan_from_csv(&hw->fan_gpu, plan->fg_t, plan->fg_p);
    if (plan->fan_cpu_on >= 0)
        hw->fan_cpu_on = (plan->fan_cpu_on != 0);
    if (plan->fan_gpu_on >= 0)
        hw->fan_gpu_on = (plan->fan_gpu_on != 0);

    if (plan->has_curves) {
        /* caller (APPLY_SNAPSHOT / CLI snapshot apply) runs ctrl_fan_write */
        hw->fan_staged = true;
    } else if (plan->fan_cpu_on >= 0 || plan->fan_gpu_on >= 0) {
        /* enable/disable flags without curve points: apply directly */
        if (ctrl_fan_set_enabled(hw, hw->fan_cpu_on, hw->fan_gpu_on) != 0)
            failed++;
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
        if (plan->has_curves)
            fprintf(out, "dry-run: fan-write\n");
    }
    free(plan);
    return rc;
}

/* ---- delete / rename / note -------------------------------------------- */

bool profile_exists(const char *name)
{
    if (!name || !name[0])
        return false;
    char path[520];
    profile_path(name, path, sizeof(path));
    return ut_path_exists(path);
}

int profile_delete(const char *name)
{
    char safe[PROFILE_NAME_MAX], path[520];
    sanitize_name(name, safe, sizeof(safe));
    profile_path(safe, path, sizeof(path));
    if (unlink(path) == 0) {
        cleanup_empty_group_dir(path);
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
    sanitize_name(old_name, old_safe, sizeof(old_safe));
    profile_path(old_safe, oldp, sizeof(oldp));
    sanitize_name(new_name, safe, sizeof(safe));
    profile_path(safe, newp, sizeof(newp));
    if (ut_path_exists(newp)) {
        ut_log("snapshot rename: '%s' already exists", safe);
        return -1;
    }
    mkdir_parent(newp);
    if (rename(oldp, newp) != 0)
        return -1;
    cleanup_empty_group_dir(oldp);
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
    profile_path(name, path, sizeof(path));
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
            snprintf(m->grp_tok[gw], sizeof(m->grp_tok[0]), "%s", m->grp_tok[i]);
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
    profile_path(name, path, sizeof(path));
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
        } else if (!strncasecmp(s, "freq core ", 10)) {
            int cid = -1, cmhz = 0;
            if (sscanf(s + 10, "%d %d", &cid, &cmhz) == 2)
                record_core_override(m, cid, cmhz);
        } else if (!strncasecmp(s, "freq group ", 11)) {
            char gtok[16] = {0};
            int gmhz = 0;
            if (sscanf(s + 11, "%15s %d", gtok, &gmhz) == 2)
                record_grp_override(m, gtok, gmhz);
        } else if (!strncasecmp(s, "fan-curve", 9)) {
            char which[8] = {0}, t[64] = {0}, p[64] = {0};
            if (sscanf(s + 9, " %7s = %63s %63s", which, t, p) != 3)
                continue;
            if (!strcasecmp(which, "cpu")) {
                snprintf(m->fan_cpu_t, sizeof(m->fan_cpu_t), "%s", t);
                snprintf(m->fan_cpu_p, sizeof(m->fan_cpu_p), "%s", p);
            } else if (!strcasecmp(which, "gpu")) {
                snprintf(m->fan_gpu_t, sizeof(m->fan_gpu_t), "%s", t);
                snprintf(m->fan_gpu_p, sizeof(m->fan_gpu_p), "%s", p);
            }
        } else {
            char *eq = strchr(s, '=');
            if (!eq)
                continue;
            *eq = '\0';
            char *key = ut_trim(s);
            char *val = ut_trim(eq + 1);
            if (!strcasecmp(key, "profile"))
                snprintf(m->profile, sizeof(m->profile), "%s", val);
            else if (!strcasecmp(key, "epp"))
                snprintf(m->epp, sizeof(m->epp), "%s", val);
            else if (!strcasecmp(key, "freq")) {
                int cid = -1, cmhz = 0;
                char gtok[16] = {0};
                if (!strncasecmp(val, "core ", 5) &&
                    sscanf(val + 5, "%d %d", &cid, &cmhz) == 2)
                    record_core_override(m, cid, cmhz);
                else if (!strncasecmp(val, "group ", 6) &&
                         sscanf(val + 6, "%15s %d", gtok, &cmhz) == 2)
                    record_grp_override(m, gtok, cmhz);
                else if (strncasecmp(val, "core", 4) != 0 &&
                         strncasecmp(val, "group", 5) != 0)
                    m->freq = atoi(val);
            } else if (!strcasecmp(key, "hz"))
                m->hz = atoi(val);
            else if (!strcasecmp(key, "battery"))
                m->bat = atoi(val);
            else if (!strcasecmp(key, "kbd"))
                snprintf(m->kbd, sizeof(m->kbd), "%s", val);
            else if (!strcasecmp(key, "aura"))
                profile_aura_normalize(val, m->aura, sizeof(m->aura));
            else if (!strcasecmp(key, "ac-profile"))
                m->asusd_ac = asusd_value(val);
            else if (!strcasecmp(key, "battery-profile"))
                m->asusd_bat = asusd_value(val);
            else if (!strcasecmp(key, "panel-od"))
                m->panel_od = cmd_parse_bool(val);
            else if (!strcasecmp(key, "cpu-boost"))
                m->cpu_boost = cmd_parse_bool(val);
            else if (!strcasecmp(key, "gpu-clock")) {
                if (!strcasecmp(val, "reset") || !strcasecmp(val, "off"))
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
            } else if (!strcasecmp(key, "pl")) {
                int a = 0, b = 0, c = 0;
                char extra[8] = {0};
                if (!strcasecmp(val, "off")) {
                    m->pl_off = 1;
                    m->pl_preset[0] = '\0';
                    m->pl_n = 0; m->pl1 = m->pl2 = m->pl3 = 0;
                } else if (!strcasecmp(val, "Q45")) {
                    m->pl_off = -1;
                    snprintf(m->pl_preset, sizeof(m->pl_preset), "Q45");
                    m->pl_n = 0; m->pl1 = 45; m->pl2 = 55; m->pl3 = 55;
                } else if (!strcasecmp(val, "B60")) {
                    m->pl_off = -1;
                    snprintf(m->pl_preset, sizeof(m->pl_preset), "B60");
                    m->pl_n = 0; m->pl1 = 60; m->pl2 = 75; m->pl3 = 75;
                } else if (!strcasecmp(val, "P80")) {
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
            } else if (!strcasecmp(key, "fan_cpu"))
                m->fan_cpu_on = atoi(val) ? 1 : 0;
            else if (!strcasecmp(key, "fan_gpu"))
                m->fan_gpu_on = atoi(val) ? 1 : 0;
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
    bool want_static = (strcmp(eff, "static") == 0);
    bool live_static = (hw->aura_mode == HW_AURA_MODE_STATIC);
    /* a non-static live mode with no index is all the file tells */
    bool live_other = hw->aura_mode > 0 || hw->aura_mode == HW_AURA_MODE_NONSTATIC;
    /* two different non-static effects cannot be told apart, so only a
     * proven mode change or the colour counts as a diff */
    if (want_static != live_static && (live_static || live_other))
        return true;
    return (!want_static || live_static) && hw->aura_rgb >= 0 &&
           (int)strtol(hex, NULL, 16) != hw->aura_rgb;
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
            int want = eff_mhz_for_cpu(hw, id, m->freq);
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
        want = eff_mhz_for_cpu(hw, id, want);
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

    if (m->profile[0] && strcasecmp(m->profile, hw_profile_name(hw->profile)))
        ADD_LABEL("profile");
    if (m->epp[0] && hw->epp != HW_EPP_UNKNOWN &&
        strcasecmp(m->epp, hw_epp_name(hw->epp)))
        ADD_LABEL("epp");
    if (m->freq > 0 && hw->cpu_mhz_limit > 0 && abs(m->freq - hw->cpu_mhz_limit) > 2)
        ADD_LABEL("freq");
    if (profile_cores_differ(hw, m))
        ADD_LABEL("cores");
    if (m->hz > 0 && hw->hz_cur > 0 && m->hz != hw->hz_cur)
        ADD_LABEL("hz");
    if (m->bat > 0 && hw->bat_limit > 0 && m->bat != hw->bat_limit)
        ADD_LABEL("battery");
    if (m->kbd[0] && strcasecmp(m->kbd, hw_kbd_name(hw->kbd)))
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
    if (m->fan_cpu_on != 0 && curve_differs(m->fan_cpu_t, m->fan_cpu_p, &hw->fan_cpu))
        ADD_LABEL("curve-cpu");
    if (m->fan_gpu_on != 0 && curve_differs(m->fan_gpu_t, m->fan_gpu_p, &hw->fan_gpu))
        ADD_LABEL("curve-gpu");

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

/* =========================================================================
 *  Saved Fan Curves (~/.config/ctron/fan_curves/<name>.fc)
 * ========================================================================= */

static void cleanup_empty_fc_group_dir(const char *fc_path)
{
    char root[460], parent[520];
    settings_fancurves_dir(root, sizeof(root));
    snprintf(parent, sizeof(parent), "%s", fc_path);
    char *slash = strrchr(parent, '/');
    if (!slash || slash == parent)
        return;
    *slash = '\0';
    if (strcmp(parent, root) != 0)
        (void)rmdir(parent);
}

static void fcurve_path(const char *name, char *out, size_t n)
{
    char safe[FCURVE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));
    char dir[460];
    settings_fancurves_dir(dir, sizeof(dir));
    snprintf(out, n, "%s/%s.fc", dir, safe);
}

void fcurve_gen_name(char *out, size_t n)
{
    static const char *tags[] = {
        "quiet-fan", "cool-fan", "game-fan", "night-fan",
        "render-fan", "silent-fan", "desk-fan", "max-fan"
    };
    srand((unsigned)(time(NULL) ^ getpid()));
    char buf[36];
    snprintf(buf, sizeof(buf), "%s-%03d", tags[rand() % 8], rand() % 1000);
    sanitize_name(buf, out, n);
}

int fcurve_list(char list[][FCURVE_NAME_MAX], int max)
{
    char dir[460];
    settings_fancurves_dir(dir, sizeof(dir));
    ut_mkdir_p(dir);

    char pattern[560];
    int count = 0;
    size_t dirlen = strlen(dir);
    snprintf(pattern, sizeof(pattern), "%s/*.fc", dir);
    list_from_glob(list, &count, max, pattern, dirlen);
    snprintf(pattern, sizeof(pattern), "%s/*/*.fc", dir);
    list_from_glob(list, &count, max, pattern, dirlen);
    qsort(list, (size_t)count, FCURVE_NAME_MAX, name_cmp);
    return count;
}

void fcurve_meta_init(fcurve_meta_t *m)
{
    memset(m, 0, sizeof(*m));
    m->cpu_on = -1;
    m->gpu_on = -1;
    fan_default(&m->cpu);
    fan_default(&m->gpu);
}

void fcurve_meta_from_hw(const hw_state_t *hw, fcurve_meta_t *m)
{
    fcurve_meta_init(m);
    fan_to_hw8(&hw->fan_cpu, &m->cpu);
    fan_to_hw8(&hw->fan_gpu, &m->gpu);
    m->has_cpu = true;
    m->has_gpu = true;
    /* When saving a named fan curve while both fans sit in factory auto,
     * mark both sides enabled so applying or selecting the curve activates
     * the saved points instead of leaving custom mode off. */
    if (hw->fan_cpu_on || hw->fan_gpu_on) {
        m->cpu_on = hw->fan_cpu_on ? 1 : 0;
        m->gpu_on = hw->fan_gpu_on ? 1 : 0;
    } else {
        m->cpu_on = 1;
        m->gpu_on = 1;
    }
}

int fcurve_save(const char *name, const fcurve_meta_t *m)
{
    char safe[FCURVE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));

    char path[520];
    fcurve_path(safe, path, sizeof(path));
    mkdir_parent(path);
    char tmp[544];
    FILE *f = ut_atomic_begin(path, tmp, sizeof(tmp));
    if (!f)
        return -1;

    char saved[24] = "";
    time_t now = time(NULL);
    struct tm tm_buf;
    if (localtime_r(&now, &tm_buf))
        strftime(saved, sizeof(saved), "%Y-%m-%d %H:%M", &tm_buf);

    fprintf(f, "# ctron fan curve\n");
    fprintf(f, "# saved: %s\n",
            saved[0] ? saved : (m->saved[0] ? m->saved : "unknown"));
    if (m->note[0])
        fprintf(f, "# note: %s\n", m->note);

    fprintf(f, "[fan]\n");
    if (m->cpu_on >= 0)
        fprintf(f, "fan_cpu = %d\n", m->cpu_on ? 1 : 0);
    if (m->has_cpu && m->cpu_on != 0) {
        fan_curve_t c8;
        char t[96], p[96];
        fan_to_hw8(&m->cpu, &c8);
        fan_to_csv(&c8, t, sizeof(t), p, sizeof(p));
        fprintf(f, "fan-curve cpu = %s %s\n", t, p);
    }
    if (m->gpu_on >= 0)
        fprintf(f, "fan_gpu = %d\n", m->gpu_on ? 1 : 0);
    if (m->has_gpu && m->gpu_on != 0) {
        fan_curve_t g8;
        char t[96], p[96];
        fan_to_hw8(&m->gpu, &g8);
        fan_to_csv(&g8, t, sizeof(t), p, sizeof(p));
        fprintf(f, "fan-curve gpu = %s %s\n", t, p);
    }

    if (ut_atomic_commit(f, tmp, path) != 0)
        return -1;
    ut_log("fan curve saved: %s", safe);
    return 0;
}

int fcurve_export(const char *name, const hw_state_t *hw)
{
    char safe[FCURVE_NAME_MAX];
    sanitize_name(name, safe, sizeof(safe));

    fcurve_meta_t m, prev;
    fcurve_meta_from_hw(hw, &m);
    if (fcurve_parse(safe, &prev) == 0 && prev.note[0])
        snprintf(m.note, sizeof(m.note), "%s", prev.note);
    return fcurve_save(safe, &m);
}

int fcurve_parse(const char *name, fcurve_meta_t *m)
{
    char path[520];
    fcurve_path(name, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;

    fcurve_meta_init(m);
    char line[512];
    int r;
    while ((r = ut_fgets_full(line, sizeof(line), f)) != 0) {
        if (r < 0) {
            ut_log("fan curve '%s': overlong line skipped", name);
            continue;
        }
        char *s = ut_trim(line);
        if (!strncmp(s, "# saved:", 8)) {
            snprintf(m->saved, sizeof(m->saved), "%.*s",
                     (int)sizeof(m->saved) - 1, ut_trim(s + 8));
        } else if (!strncmp(s, "# note:", 7)) {
            snprintf(m->note, sizeof(m->note), "%.*s",
                     (int)sizeof(m->note) - 1, ut_trim(s + 7));
        } else if (!strncasecmp(s, "fan-curve", 9)) {
            char which[8] = {0}, t[96] = {0}, p[96] = {0};
            if (sscanf(s + 9, " %7s = %95s %95s", which, t, p) != 3)
                continue;
            fan_curve_t fc;
            if (fan_from_csv(&fc, t, p) < 0)
                continue;
            if (ut_ascii_ieq(which, "cpu")) {
                fan_to_hw8(&fc, &m->cpu);
                m->has_cpu = true;
                if (m->cpu_on < 0)
                    m->cpu_on = 1;
            } else if (ut_ascii_ieq(which, "gpu")) {
                fan_to_hw8(&fc, &m->gpu);
                m->has_gpu = true;
                if (m->gpu_on < 0)
                    m->gpu_on = 1;
            }
        } else {
            char *eq = strchr(s, '=');
            if (!eq)
                continue;
            *eq = '\0';
            char *key = ut_trim(s);
            char *val = ut_trim(eq + 1);
            if (ut_ascii_ieq(key, "fan_cpu"))
                m->cpu_on = atoi(val) ? 1 : 0;
            else if (ut_ascii_ieq(key, "fan_gpu"))
                m->gpu_on = atoi(val) ? 1 : 0;
        }
    }
    fclose(f);
    return 0;
}

int fcurve_apply(const char *name, hw_state_t *hw, char *err, size_t errn)
{
    fcurve_meta_t m;
    if (err && errn)
        err[0] = '\0';
    if (fcurve_parse(name, &m) != 0) {
        if (err && errn)
            snprintf(err, errn, "no such fan curve");
        return -1;
    }
    if (m.cpu_on < 0 && !m.has_cpu && m.gpu_on < 0 && !m.has_gpu) {
        ut_log("fan curve '%s': empty (both fans skipped)", name);
        return 0;
    }
    if (m.has_cpu)
        hw->fan_cpu = m.cpu;
    if (m.cpu_on >= 0)
        hw->fan_cpu_on = (m.cpu_on != 0);
    else if (m.has_cpu)
        hw->fan_cpu_on = true;

    if (m.has_gpu)
        hw->fan_gpu = m.gpu;
    if (m.gpu_on >= 0)
        hw->fan_gpu_on = (m.gpu_on != 0);
    else if (m.has_gpu)
        hw->fan_gpu_on = true;

    hw->fan_staged = true;
    if (ctrl_fan_write(hw) != 0) {
        if (err && errn)
            snprintf(err, errn, "fan curve write failed (see log)");
        return -1;
    }
    ut_log("fan curve applied: %s", name);
    return 0;
}

int fcurve_dry_run(const char *name, FILE *out, char *err, size_t errn)
{
    fcurve_meta_t m;
    if (err && errn)
        err[0] = '\0';
    if (fcurve_parse(name, &m) != 0) {
        if (err && errn)
            snprintf(err, errn, "no such fan curve");
        return -1;
    }
    if (out) {
        if (m.cpu_on >= 0)
            fprintf(out, "dry-run: fan_cpu = %s\n", m.cpu_on ? "on" : "off");
        if (m.has_cpu && m.cpu_on != 0) {
            char t[96], p[96];
            fan_to_csv(&m.cpu, t, sizeof(t), p, sizeof(p));
            fprintf(out, "dry-run: fan-curve cpu = %s %s\n", t, p);
        }
        if (m.gpu_on >= 0)
            fprintf(out, "dry-run: fan_gpu = %s\n", m.gpu_on ? "on" : "off");
        if (m.has_gpu && m.gpu_on != 0) {
            char t[96], p[96];
            fan_to_csv(&m.gpu, t, sizeof(t), p, sizeof(p));
            fprintf(out, "dry-run: fan-curve gpu = %s %s\n", t, p);
        }
        fprintf(out, "dry-run: fan-write\n");
    }
    return 0;
}

int fcurve_delete(const char *name)
{
    char path[520];
    fcurve_path(name, path, sizeof(path));
    if (unlink(path) == 0) {
        cleanup_empty_fc_group_dir(path);
        ut_log("fan curve deleted: %s", name);
        return 0;
    }
    return -1;
}

int fcurve_rename(const char *old_name, const char *new_name)
{
    char oldp[520], newp[520], safe[FCURVE_NAME_MAX];
    fcurve_path(old_name, oldp, sizeof(oldp));
    sanitize_name(new_name, safe, sizeof(safe));
    fcurve_path(safe, newp, sizeof(newp));
    if (ut_path_exists(newp)) {
        ut_log("fan curve rename: '%s' already exists", safe);
        return -1;
    }
    mkdir_parent(newp);
    if (rename(oldp, newp) != 0)
        return -1;
    cleanup_empty_fc_group_dir(oldp);
    ut_log("fan curve renamed: %s -> %s", old_name, safe);
    return 0;
}

int fcurve_set_note(const char *name, const char *note)
{
    fcurve_meta_t m;
    if (fcurve_parse(name, &m) != 0)
        return -1;
    if (note && strlen(note) >= sizeof(m.note)) {
        ut_log("fan curve note: %s too long (max %zu chars)",
               name, sizeof(m.note) - 1);
        return -1;
    }
    snprintf(m.note, sizeof(m.note), "%s", note ? note : "");
    if (fcurve_save(name, &m) != 0)
        return -1;
    ut_log("fan curve note: %s %s", name,
           note && note[0] ? "set" : "cleared");
    return 0;
}

void fcurve_summary(const fcurve_meta_t *m, char *out, size_t n)
{
    char cs[48], gs[48], head[80] = "";
    if (m->note[0])
        snprintf(head, sizeof(head), "%.40s · ", m->note);
    if (m->cpu_on < 0 && !m->has_cpu)
        snprintf(cs, sizeof(cs), "cpu —");
    else if (m->cpu_on == 0)
        snprintf(cs, sizeof(cs), "cpu auto");
    else
        snprintf(cs, sizeof(cs), "cpu %d-%d° (%d-%d%%)",
                 m->cpu.temp_c[0], m->cpu.temp_c[m->cpu.n - 1],
                 fan_pwm_to_pct(m->cpu.pwm[0]),
                 fan_pwm_to_pct(m->cpu.pwm[m->cpu.n - 1]));

    if (m->gpu_on < 0 && !m->has_gpu)
        snprintf(gs, sizeof(gs), "gpu —");
    else if (m->gpu_on == 0)
        snprintf(gs, sizeof(gs), "gpu auto");
    else
        snprintf(gs, sizeof(gs), "gpu %d-%d° (%d-%d%%)",
                 m->gpu.temp_c[0], m->gpu.temp_c[m->gpu.n - 1],
                 fan_pwm_to_pct(m->gpu.pwm[0]),
                 fan_pwm_to_pct(m->gpu.pwm[m->gpu.n - 1]));

    snprintf(out, n, "%s%s · %s", head, cs, gs);
}

static int fcurve_diff_collect(const hw_state_t *hw, const fcurve_meta_t *m,
                               char *labels, size_t lcap)
{
    size_t off = 0;
    int ndiff = 0;
    if (labels && lcap > 0)
        labels[0] = '\0';

#define FC_ADD(lbl)                                                          \
    do {                                                                     \
        if (labels && lcap > off) {                                          \
            int wl = snprintf(labels + off, lcap - off, "%s%s",              \
                              ndiff ? " · " : "", lbl);                      \
            if (wl > 0 && (size_t)wl < lcap - off)                           \
                off += (size_t)wl;                                           \
        }                                                                    \
        ndiff++;                                                             \
    } while (0)

    fan_curve_t lv_cpu, lv_gpu, m_cpu, m_gpu;
    fan_to_hw8(&hw->fan_cpu, &lv_cpu);
    fan_to_hw8(&hw->fan_gpu, &lv_gpu);

    if (m->cpu_on >= 0 && m->cpu_on != (int)hw->fan_cpu_on)
        FC_ADD("fan-cpu");
    if (m->has_cpu && m->cpu_on != 0) {
        fan_to_hw8(&m->cpu, &m_cpu);
        if (!fan_curves_equal(&m_cpu, &lv_cpu))
            FC_ADD("curve-cpu");
    }
    if (m->gpu_on >= 0 && m->gpu_on != (int)hw->fan_gpu_on)
        FC_ADD("fan-gpu");
    if (m->has_gpu && m->gpu_on != 0) {
        fan_to_hw8(&m->gpu, &m_gpu);
        if (!fan_curves_equal(&m_gpu, &lv_gpu))
            FC_ADD("curve-gpu");
    }

#undef FC_ADD
    return ndiff;
}

int fcurve_diff_count(const hw_state_t *hw, const fcurve_meta_t *m)
{
    return fcurve_diff_collect(hw, m, NULL, 0);
}

void fcurve_diff(const hw_state_t *hw, const fcurve_meta_t *m,
                 char *out, size_t n)
{
    char labels[128];
    int ndiff = fcurve_diff_collect(hw, m, labels, sizeof(labels));
    if (ndiff == 0)
        snprintf(out, n, "≡ live");
    else
        snprintf(out, n, "Δ %s", labels);
}
