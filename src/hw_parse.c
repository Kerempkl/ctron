#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "hw.h"
#include "util.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- name tables ----------------------------------------------------- */

const char *hw_profile_name(hw_profile_t p)
{
    switch (p) {
    case HW_QUIET:       return "Quiet";
    case HW_BALANCED:    return "Balanced";
    case HW_PERFORMANCE: return "Performance";
    default:             return "Unknown";
    }
}

int hw_profile_from_name(const char *s)
{
    if (!s) return -1;
    if (ut_ascii_ieq(s, "quiet"))    return HW_QUIET;
    if (ut_ascii_ieq(s, "balanced")) return HW_BALANCED;
    if (ut_ascii_ieq(s, "performance") || ut_ascii_ieq(s, "perf"))
        return HW_PERFORMANCE;
    return -1;
}

static bool acpi_choices_has(const char *choices, const char *tok)
{
    if (!choices || !tok || !tok[0])
        return false;
    size_t tl = strlen(tok);
    const char *p = choices;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            p++;
        const char *s = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
            p++;
        size_t len = (size_t)(p - s);
        if (len == tl && ut_ascii_ineq(s, tok, tl))
            return true;
    }
    return false;
}

int hw_profile_from_acpi(const char *s)
{
    if (!s)
        return -1;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    const char *e = s;
    while (*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '\n')
        e++;
    size_t n = (size_t)(e - s);
    if (n == 0)
        return -1;
    if ((n == 5 && ut_ascii_ineq(s, "quiet", 5)) ||
        (n == 9 && ut_ascii_ineq(s, "low-power", 9)))
        return HW_QUIET;
    if (n == 8 && ut_ascii_ineq(s, "balanced", 8))
        return HW_BALANCED;
    if (n == 11 && ut_ascii_ineq(s, "performance", 11))
        return HW_PERFORMANCE;
    return -1;
}

const char *hw_acpi_profile_token(hw_profile_t p, const char *choices)
{
    if (p == HW_PERFORMANCE)
        return "performance";
    if (p == HW_BALANCED)
        return "balanced";
    if (p == HW_QUIET) {
        if (acpi_choices_has(choices, "quiet"))
            return "quiet";
        if (acpi_choices_has(choices, "low-power"))
            return "low-power";
        return "quiet";
    }
    return "balanced";
}

int hw_sanitize_fan_rpm(int raw)
{
    return (raw >= 0 && raw <= HW_FAN_RPM_MAX) ? raw : -1;
}

const char *hw_cpu_vendor_name(hw_cpu_vendor_t v)
{
    switch (v) {
    case HW_CPU_AMD:   return "amd";
    case HW_CPU_INTEL: return "intel";
    default:           return "unknown";
    }
}

hw_cpu_vendor_t hw_parse_cpu_vendor(const char *cpuinfo)
{
    if (!cpuinfo)
        return HW_CPU_UNKNOWN;
    const char *p = cpuinfo;
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len > 9 && strncmp(p, "vendor_id", 9) == 0) {
            const char *colon = memchr(p, ':', len);
            if (colon) {
                const char *v = colon + 1;
                const char *end = p + len;
                while (v < end && (*v == ' ' || *v == '\t'))
                    v++;
                while (end > v && (end[-1] == ' ' || end[-1] == '\t' ||
                                   end[-1] == '\r'))
                    end--;
                size_t vl = (size_t)(end - v);
                if (vl == 12 && memcmp(v, "AuthenticAMD", 12) == 0)
                    return HW_CPU_AMD;
                if (vl == 12 && memcmp(v, "GenuineIntel", 12) == 0)
                    return HW_CPU_INTEL;
                return HW_CPU_UNKNOWN;
            }
        }
        p = e ? e + 1 : p + len;
    }
    return HW_CPU_UNKNOWN;
}

const char *hw_temp_src_name(hw_temp_src_t s)
{
    switch (s) {
    case HW_TEMP_K10TEMP:  return "k10temp";
    case HW_TEMP_CORETEMP: return "coretemp";
    default:               return NULL;
    }
}

const char *hw_igpu_drv_name(hw_igpu_drv_t d)
{
    switch (d) {
    case HW_IGPU_AMDGPU: return "amdgpu";
    case HW_IGPU_I915:   return "i915";
    case HW_IGPU_XE:     return "xe";
    default:             return NULL;
    }
}

int hw_rapl_uw_to_w(uint64_t uw)
{
    uint64_t w = uw / 1000000ULL;
    if (w <= 5 || w > 500)
        return -1;
    return (int)w;
}

int hw_rapl_effective_w(int msr_w, int mmio_w)
{
    if (msr_w > 0 && mmio_w > 0)
        return msr_w < mmio_w ? msr_w : mmio_w;
    if (msr_w > 0)
        return msr_w;
    if (mmio_w > 0)
        return mmio_w;
    return -1;
}

int hw_rapl_delta_mw(uint64_t prev_uj, uint64_t now_uj,
                     uint64_t max_range_uj, long dt_ms)
{
    if (dt_ms <= 0 || dt_ms >= 30000)
        return -1;
    uint64_t duj;
    if (now_uj >= prev_uj) {
        duj = now_uj - prev_uj;
    } else {
        if (max_range_uj <= prev_uj)
            return -1;
        duj = (max_range_uj - prev_uj) + now_uj;
    }
    /* 1 µJ / 1 ms == 1 mW; guard rounding add against uint64_t overflow. */
    uint64_t dt = (uint64_t)dt_ms;
    uint64_t mw = (duj > UINT64_MAX - dt / 2)
                      ? (duj / dt)
                      : ((duj + dt / 2) / dt);
    if (mw > 500000ULL)
        return -1;
    return (int)mw;
}

int hw_tcc_target_to_offset(int target_c, int tjmax_c, int max_offset)
{
    if (tjmax_c <= 50 || tjmax_c > 125 || max_offset <= 0 || max_offset > 63)
        return -1;
    int lo = tjmax_c - max_offset;
    if (lo < 50)
        lo = 50;
    if (target_c < lo || target_c > tjmax_c)
        return -1;
    int off = tjmax_c - target_c;
    if (off < 0 || off > max_offset)
        return -1;
    return off;
}

int hw_tcc_offset_to_target(int offset_c, int tjmax_c)
{
    if (tjmax_c <= 50 || tjmax_c > 125 || offset_c < 0 || offset_c > 63)
        return -1;
    int tgt = tjmax_c - offset_c;
    return (tgt >= 30 && tgt <= 125) ? tgt : -1;
}

const char *hw_epp_name(hw_epp_t e)
{
    switch (e) {
    case HW_EPP_POWER:     return "power";
    case HW_EPP_BAL_POWER: return "balance_power";
    case HW_EPP_BAL_PERF:  return "balance_performance";
    case HW_EPP_PERF:      return "performance";
    case HW_EPP_DEFAULT:   return "default";
    default:               return "--";
    }
}

int hw_epp_from_name(const char *s)
{
    if (!s)
        return HW_EPP_UNKNOWN;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    char buf[32];
    size_t n = 0;
    while (s[n] && s[n] != ' ' && s[n] != '\t' && s[n] != '\r' &&
           s[n] != '\n' && n + 1 < sizeof buf) {
        buf[n] = s[n];
        n++;
    }
    buf[n] = '\0';
    const char *tail = s + n;
    while (*tail == ' ' || *tail == '\t' || *tail == '\r' || *tail == '\n')
        tail++;
    if (*tail != '\0' || n == 0)
        return HW_EPP_UNKNOWN;
    if (ut_ascii_ieq(buf, "power"))                return HW_EPP_POWER;
    if (ut_ascii_ieq(buf, "balance_power"))        return HW_EPP_BAL_POWER;
    if (ut_ascii_ieq(buf, "balance_performance"))  return HW_EPP_BAL_PERF;
    if (ut_ascii_ieq(buf, "performance"))          return HW_EPP_PERF;
    if (ut_ascii_ieq(buf, "default"))              return HW_EPP_DEFAULT;
    /* Numeric raw EPP values (e.g. "128") or unknown strings stay honest unknown */
    return HW_EPP_UNKNOWN;
}

const char *hw_kbd_name(hw_kbd_t k)
{
    switch (k) {
    case HW_KBD_OFF:  return "off";
    case HW_KBD_LOW:  return "low";
    case HW_KBD_MED:  return "med";
    case HW_KBD_HIGH: return "high";
    default:          return "unknown";
    }
}

int hw_kbd_from_name(const char *s)
{
    if (!s) return -1;
    if (ut_ascii_ieq(s, "off"))  return HW_KBD_OFF;
    if (ut_ascii_ieq(s, "low"))  return HW_KBD_LOW;
    if (ut_ascii_ieq(s, "med"))  return HW_KBD_MED;
    if (ut_ascii_ieq(s, "high")) return HW_KBD_HIGH;
    return -1;
}

/* ---- formatters & sanitizers ----------------------------------------- */

/* Some ASUS firmware repeats the board name in DMI product_name
 * ("ASUS TUF Gaming A-series MODEL_MODEL"); collapse the duplicated
 * trailing token. Pure, unit-tested. */
void hw_sanitize_model(const char *in, char *out, size_t n)
{
    snprintf(out, n, "%s", in);
    char *last = strrchr(out, '_');
    if (!last || !last[1])
        return;
    size_t rem = (size_t)(last - out);
    size_t tl = strlen(last + 1);
    if (rem < tl)
        return;
    const char *prev = out + rem - tl;
    if (memcmp(prev, last + 1, tl) != 0)
        return;
    /* the earlier copy must be a whole word, not mid-token */
    if (prev > out && prev[-1] != ' ' && prev[-1] != '_')
        return;
    *last = '\0';
}

/* cumulative byte total for --status / telemetry: GB with one
 * decimal, MB below, "--" when unknown */
void hw_fmt_bytes(char *out, size_t n, long long bytes)
{
    if (!out || n == 0)
        return;
    if (bytes < 0)
        snprintf(out, n, "--");
    else if (bytes >= (1LL << 30))
        snprintf(out, n, "%.1f GB", (double)bytes / (1LL << 30));
    else
        snprintf(out, n, "%.0f MB", (double)bytes / (1LL << 20));
}

void hw_fmt_power(char *out, size_t n, bool known, int mw)
{
    if (!out || n == 0)
        return;
    if (!known) {
        snprintf(out, n, "--");
        return;
    }
    const char *tag;
    int mag;
    if (mw >= 100) {
        tag = "dis";
        mag = mw;
    } else if (mw <= -100) {
        tag = "chg";
        mag = -mw;
    } else {
        snprintf(out, n, "0.0W");
        return;
    }
    int tenths = (mag + 50) / 100;
    if (tenths < 1)
        tenths = 1;
    snprintf(out, n, "%s %d.%dW", tag, tenths / 10, tenths % 10);
}

int hw_gpu_temp_allowed(int pref_on, const char *runtime_status)
{
    if (!pref_on)
        return 0;
    if (runtime_status &&
        (!strcmp(runtime_status, "suspended") ||
         !strcmp(runtime_status, "suspending")))
        return 0;
    return 1;
}

/* ---- telemetry source parsers (pure, unit-tested) -------------------- */

int hw_parse_meminfo_kb(const char *text, const char *key, long *out_kb)
{
    if (!text || !key || !out_kb)
        return -1;
    size_t klen = strlen(key);
    const char *p = text;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == ':') {
            *out_kb = strtol(p + klen + 1, NULL, 10);
            return 0;
        }
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return -1;
}

int hw_parse_gpu_csv(const char *line, int *temp, int *mw, int *mhz,
                     int *util, int *vram_used, int *vram_total,
                     char *pstate, size_t pstate_n, unsigned *reasons)
{
    if (temp) *temp = -1;
    if (mw) *mw = -1;
    if (mhz) *mhz = -1;
    if (util) *util = -1;
    if (vram_used) *vram_used = -1;
    if (vram_total) *vram_total = -1;
    if (pstate && pstate_n)
        pstate[0] = '\0';
    if (reasons)
        *reasons = 0;
    if (!line)
        return -1;
    double f[6] = {0};
    int got[6] = {0};
    const char *p = line;
    for (int i = 0; i < 6; i++) {
        char *end = NULL;
        double v = strtod(p, &end);
        if (end != p) {
            f[i] = v;
            got[i] = 1;
        }
        const char *c = strchr(p, ',');
        if (!c)
            break;
        p = c + 1;
    }
    /* upper bounds are UB guards, not range opinions: casting a double
     * no int can represent is undefined (C11 6.3.1.4), so an absurd
     * driver value leaves the field honestly at -1 */
    if (temp && got[0] && f[0] > 0 && f[0] < 130)
        *temp = (int)f[0];
    if (mw && got[1] && f[1] >= 0 && f[1] < 1e9)
        *mw = (int)(f[1] * 1000.0 + 0.5);
    if (mhz && got[2] && f[2] >= 0 && f[2] < 1e7)
        *mhz = (int)f[2];
    if (util && got[3] && f[3] >= 0 && f[3] < 1e6)
        *util = (int)f[3];
    if (vram_used && got[4] && f[4] >= 0 && f[4] < 1e9)
        *vram_used = (int)f[4];
    if (vram_total && got[5] && f[5] >= 0 && f[5] < 1e9)
        *vram_total = (int)f[5];

    /* fields 7+: "P2, Not Active, Active, ..." — pstate is a Pn token,
     * each later field an "Active"/"Not Active" (anything else, e.g.
     * "[N/A]", simply does not set the bit) */
    if (pstate && pstate_n && p && *p) {
        size_t w = 0;
        while (*p == ' ')
            p++;
        while (p[w] && p[w] != ',' && w + 1 < pstate_n)
            w++;
        if (p[0] == 'P' && p[1] >= '0' && p[1] <= '9') {
            memcpy(pstate, p, w);
            pstate[w] = '\0';
        }
        const char *c = strchr(p, ',');
        p = c ? c + 1 : NULL;
    }
    if (reasons && p) {
        for (int r = 0; p && r < HW_GPU_REASON_N; r++) {
            while (*p == ' ')
                p++;
            const char *c = strchr(p, ',');
            size_t len = c ? (size_t)(c - p) : strlen(p);
            while (len > 0 && p[len - 1] == ' ')
                len--;
            if (len == 6 && strncmp(p, "Active", 6) == 0)
                *reasons |= 1u << r;
            p = c ? c + 1 : NULL;
        }
    }
    return 0;
}

static bool csv_is_na(const char *s)
{
    return !s || !s[0] || s[0] == '[' || ut_ascii_ieq(s, "N/A");
}

static bool csv_next(const char **pp, char *tok, size_t n, bool rest_of_line)
{
    if (tok && n)
        tok[0] = '\0';
    if (!pp || !*pp || !**pp || **pp == '\n' || **pp == '\r')
        return false;
    const char *p = *pp;
    const char *e = p;
    while (*e && *e != '\n' && *e != '\r' && (rest_of_line || *e != ','))
        e++;
    const char *s = p, *t = e;
    while (s < t && (*s == ' ' || *s == '\t'))
        s++;
    while (t > s && (t[-1] == ' ' || t[-1] == '\t'))
        t--;
    if (tok && n) {
        size_t len = (size_t)(t - s);
        if (len >= n)
            len = n - 1;
        memcpy(tok, s, len);
        tok[len] = '\0';
    }
    *pp = (!rest_of_line && *e == ',') ? e + 1 : NULL;
    return true;
}

static bool csv_double(const char *tok, double *out)
{
    if (csv_is_na(tok))
        return false;
    char *end = NULL;
    double v = strtod(tok, &end);
    if (end == tok)
        return false;
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end != '\0')
        return false;
    *out = v;
    return true;
}

int hw_parse_gpu_info_csv(const char *line, hw_gpu_info_t *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    out->mhz_max = out->mem_mhz_max = -1;
    out->pwr_default_w = out->pwr_max_w = -1;
    out->pcie_gen_max = out->pcie_width_max = -1;
    if (!line || !line[0])
        return -1;

    const char *p = line;
    char tok[96];
    double v;
    bool any = false;

    if (!csv_next(&p, tok, sizeof tok, false))
        return -1;
    if (csv_double(tok, &v) && v > 0 && v < 16384) {
        out->mhz_max = (int)(v + 0.5);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v > 0 && v < 65536) {
        out->mem_mhz_max = (int)(v + 0.5);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v > 0 && v < 2000) {
        out->pwr_default_w = (int)(v + 0.5);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v > 0 && v < 2000) {
        out->pwr_max_w = (int)(v + 0.5);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 1 && v <= 8) {
        out->pcie_gen_max = (int)(v + 0.5);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 1 && v <= 32) {
        out->pcie_width_max = (int)(v + 0.5);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) && !csv_is_na(tok)) {
        snprintf(out->driver, sizeof out->driver, "%.31s", tok);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, false) && !csv_is_na(tok)) {
        snprintf(out->vbios, sizeof out->vbios, "%.31s", tok);
        any = true;
    }
    if (csv_next(&p, tok, sizeof tok, true) && !csv_is_na(tok)) {
        snprintf(out->name, sizeof out->name, "%.63s", tok);
        any = true;
    }
    return any ? 0 : -1;
}

int hw_parse_gpu_sample_csv(const char *line, int tier, hw_gpu_sample_t *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    out->temp = out->temp_mc = out->mw = out->mhz = out->util = -1;
    out->vram_used = out->vram_total = -1;
    out->mem_mhz = out->vid_mhz = -1;
    out->mem_util = out->enc_util = out->dec_util = -1;
    out->pwr_limit_mw = -1;
    out->pcie_gen = out->pcie_width = out->tlimit_c = -1;
    if (!line || !line[0])
        return -1;

    const char *p = line;
    char tok[64];
    double v;

    /* 0..5: temp, power.draw, clocks.graphics, util.gpu, mem.used, mem.total */
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v > 0 && v < 130) {
        out->temp_mc = (int)(v * 1000.0 + 0.5);
        out->temp = (out->temp_mc + 500) / 1000;
    }
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v < 1e9)
        out->mw = (int)(v * 1000.0 + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v < 1e7)
        out->mhz = (int)(v + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v <= 100)
        out->util = (int)(v + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v < 1e9)
        out->vram_used = (int)(v + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v < 1e9)
        out->vram_total = (int)(v + 0.5);

    if (tier >= 2 || !p)
        return 0;

    /* 6: pstate */
    if (csv_next(&p, tok, sizeof tok, false) &&
        tok[0] == 'P' && tok[1] >= '0' && tok[1] <= '9')
        snprintf(out->pstate, sizeof out->pstate, "%.7s", tok);

    /* 7..16: clocks_event_reasons (10 flags) */
    for (int r = 0; r < HW_GPU_REASON_N; r++) {
        if (!csv_next(&p, tok, sizeof tok, false))
            return 0;
        if (strcmp(tok, "Active") == 0)
            out->reasons |= 1u << r;
    }

    /* 17..19: clocks.memory, clocks.video, utilization.memory */
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v < 1e7)
        out->mem_mhz = (int)(v + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v < 1e7)
        out->vid_mhz = (int)(v + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 0 && v <= 100)
        out->mem_util = (int)(v + 0.5);

    if (tier == 0) {
        /* 20..21: utilization.encoder, utilization.decoder */
        if (csv_next(&p, tok, sizeof tok, false) &&
            csv_double(tok, &v) && v >= 0 && v <= 100)
            out->enc_util = (int)(v + 0.5);
        if (csv_next(&p, tok, sizeof tok, false) &&
            csv_double(tok, &v) && v >= 0 && v <= 100)
            out->dec_util = (int)(v + 0.5);
    }

    /* enforced.power.limit, pcie.gen, pcie.width */
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v > 0 && v < 1e7)
        out->pwr_limit_mw = (int)(v * 1000.0 + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 1 && v <= 8)
        out->pcie_gen = (int)(v + 0.5);
    if (csv_next(&p, tok, sizeof tok, false) &&
        csv_double(tok, &v) && v >= 1 && v <= 32)
        out->pcie_width = (int)(v + 0.5);

    if (tier == 0) {
        /* 25: temperature.gpu.tlimit (headroom °C to thermal target, >= 0) */
        if (csv_next(&p, tok, sizeof tok, false) &&
            csv_double(tok, &v) && v >= 0 && v < 130)
            out->tlimit_c = (int)(v + 0.5);
    }
    return 0;
}

int hw_parse_pp_dpm(const char *text, int *count, int *active,
                    int *active_mhz)
{
    if (count) *count = 0;
    if (active) *active = -1;
    if (active_mhz) *active_mhz = -1;
    if (!text)
        return -1;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[96];
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            int lvl, mhz;
            char unit[8] = {0};
            if (sscanf(line, "%d: %d %7[A-Za-z]", &lvl, &mhz, unit) == 3 &&
                ut_ascii_ieq(unit, "mhz") && lvl >= 0 && mhz > 0) {
                if (count)
                    (*count)++;
                if (strchr(line, '*')) {
                    if (active)
                        *active = lvl;
                    if (active_mhz)
                        *active_mhz = mhz;
                }
            }
        }
        p = e ? e + 1 : NULL;
    }
    return 0;
}

/* Dragon Range gpu_metrics: the blob (signature 78 00 02 01) was read
 * here for its u32@28, shipped as "gfx rail watts" — WRONG, see the
 * read_telem_extras note in hw_sensors.c. The field is gfx ACTIVITY in
 * centi-percent; the parser is retired. No live per-rail power exists
 * in this blob. */

const char *const hw_gpu_reason_names[HW_GPU_REASON_N] = {
    "idle", "app clocks", "sw power cap", "hw slowdown", "sync boost",
    "sw thermal", "hw thermal", "hw brake", "board limit", "reliability",
};

void hw_gpu_throttle_str(unsigned reasons, char *out, size_t n)
{
    if (!out || n == 0)
        return;
    size_t w = 0;
    if (!reasons) {
        snprintf(out, n, "none");
        return;
    }
    for (int i = 0; i < HW_GPU_REASON_N; i++) {
        if (!(reasons & (1u << i)))
            continue;
        int k = snprintf(out + w, n - w, "%s%s", w ? ", " : "",
                         hw_gpu_reason_names[i]);
        if (k < 0 || (size_t)k >= n - w)
            break;
        w += (size_t)k;
    }
}

/* Whole-disk lines only: partitions (nvme0n1p2, mmcblk0p1, sda1) and
 * loop/ram/dm/zram devices are excluded so bytes are not counted
 * twice (partition totals roll up into their disk). */
static bool diskstats_whole(const char *name)
{
    if (!strncmp(name, "loop", 4) || !strncmp(name, "ram", 3) ||
        !strncmp(name, "dm-", 3) || !strncmp(name, "zram", 4))
        return false;
    if (!strncmp(name, "nvme", 4) || !strncmp(name, "mmcblk", 6))
        return strchr(name, 'p') == NULL;
    if (name[0] == 's' && name[1] == 'd') {
        for (const char *p = name + 2; *p; p++)
            if (!isalpha((unsigned char)*p))
                return false; /* sda1 & friends are partitions */
        return true;
    }
    return false;
}

int hw_parse_diskstats(const char *text, long long *rd_sectors,
                       long long *wr_sectors)
{
    if (rd_sectors)
        *rd_sectors = 0;
    if (wr_sectors)
        *wr_sectors = 0;
    if (!text || !rd_sectors || !wr_sectors)
        return -1;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[512];
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            long long maj, min;
            char name[64];
            unsigned long long d1, d2, rds, d3, d4, d5, wrs, d6;
            /* fields: major minor name reads rd_merged rd_sectors rd_ms
             *         writes wr_merged wr_sectors wr_ms ... */
            if (sscanf(line, "%lld %lld %63s %llu %llu %llu %llu %llu %llu %llu %llu",
                       &maj, &min, name, &d1, &d2, &rds, &d3,
                       &d4, &d5, &wrs, &d6) == 11 &&
                diskstats_whole(name)) {
                *rd_sectors += (long long)rds;
                *wr_sectors += (long long)wrs;
            }
        }
        p = e ? e + 1 : NULL;
    }
    return 0;
}

bool hw_net_if_whole(const char *name)
{
    if (!name || !name[0])
        return false;
    static const char *const skip[] = {
        "lo", "veth", "docker", "br-", "virbr", "tap", "tun", "wg",
        "tailscale", NULL
    };
    for (int i = 0; skip[i]; i++) {
        if (!strncmp(name, skip[i], strlen(skip[i])))
            return false;
    }
    return true;
}

/* /proc/net/wireless (mac80211): rows look like
 *   "wlan0: 0000   53.  -57.  -256        0      0 ..."
 * — status is hex, link/level/noise carry a trailing '.'. Link is raw
 * quality (0-70 on this driver family); level is dBm only when
 * negative, other scales are reported as unknown. */
int hw_parse_wireless(const char *text, const char *ifname,
                      int *link, int *level_dbm)
{
    if (link)
        *link = -1;
    if (level_dbm)
        *level_dbm = 0;
    if (!text || !ifname || !ifname[0])
        return -1;
    size_t nlen = strlen(ifname);
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        const char *ln = p; /* data rows carry one leading space */
        while (*ln == ' ' || *ln == '\t')
            ln++;
        if (strncmp(ln, ifname, nlen) == 0 && ln[nlen] == ':') {
            unsigned status;
            double lk = -1, lv = 0;
            /* %lf consumes the fields' trailing '.', so no literal
             * dots in the format (a literal would have to match the
             * NEXT char, which is a space) */
            if (sscanf(ln + nlen + 1, " %x %lf %lf", &status, &lk, &lv) == 3 &&
                lk >= 0 && lk <= 1000) {
                if (link)
                    *link = (int)lk;
                if (level_dbm && (int)lv < 0)
                    *level_dbm = (int)lv;
                return 0;
            }
            return -1;
        }
        p = e ? e + 1 : NULL;
    }
    return -1;
}

/* /proc/loadavg: "0.52 0.58 0.59 1/123 456" — the first three fields */
int hw_parse_loadavg(const char *s, double *l1, double *l5, double *l15)
{
    if (l1)
        *l1 = -1;
    if (l5)
        *l5 = -1;
    if (l15)
        *l15 = -1;
    if (!s)
        return -1;
    double a = -1, b = -1, c = -1;
    int n = sscanf(s, "%lf %lf %lf", &a, &b, &c);
    if (n < 1 || a < 0)
        return -1;
    if (l1)
        *l1 = a;
    if (n >= 2 && b >= 0 && l5)
        *l5 = b;
    if (n >= 3 && c >= 0 && l15)
        *l15 = c;
    return 0;
}

int hw_parse_bracket_token(const char *s, char *out, size_t n)
{
    if (out && n)
        out[0] = '\0';
    if (!s || !out || n < 2)
        return -1;
    const char *lb = strchr(s, '[');
    if (lb) {
        const char *rb = strchr(lb + 1, ']');
        if (rb && rb > lb + 1) {
            size_t len = (size_t)(rb - (lb + 1));
            if (len >= n)
                len = n - 1;
            memcpy(out, lb + 1, len);
            out[len] = '\0';
            return 0;
        }
    }
    /* Fallback: single whitespace-trimmed token (e.g. "none") */
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    if (!*s)
        return -1;
    const char *e = s;
    while (*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '\n')
        e++;
    size_t len = (size_t)(e - s);
    if (len >= n)
        len = n - 1;
    memcpy(out, s, len);
    out[len] = '\0';
    return 0;
}

int hw_parse_zram_mm_stat(const char *s, unsigned long long *orig_b,
                          unsigned long long *compr_b)
{
    if (orig_b)
        *orig_b = 0;
    if (compr_b)
        *compr_b = 0;
    if (!s)
        return -1;
    unsigned long long a = 0, b = 0;
    if (sscanf(s, " %llu %llu", &a, &b) != 2)
        return -1;
    if (orig_b)
        *orig_b = a;
    if (compr_b)
        *compr_b = b;
    return 0;
}

int hw_bat_eta_min(int bat_now_mwh, int bat_full_mwh, int bat_mw,
                   int bat_limit_pct)
{
    if (bat_mw >= 200) {
        if (bat_now_mwh <= 0)
            return -1;
        return (int)(((long long)bat_now_mwh * 60LL + bat_mw / 2) / bat_mw);
    }
    if (bat_mw <= -200) {
        if (bat_now_mwh < 0 || bat_full_mwh <= 0)
            return -1;
        int pct = (bat_limit_pct >= 20 && bat_limit_pct <= 100)
                      ? bat_limit_pct : 100;
        long long target = (long long)bat_full_mwh * pct / 100LL;
        if (target <= bat_now_mwh)
            return -1;
        int rate = -bat_mw;
        return (int)(((target - bat_now_mwh) * 60LL + rate / 2) / rate);
    }
    return -1;
}

/* /proc/stat per-cpu jiffies: "cpuN user nice system idle iowait irq
 * softirq steal ...". busy = user+nice+system+irq+softirq+steal (guest
 * is already folded into user on the host), total = busy+idle+iowait —
 * the delta of total IS the elapsed time, so per-core utilisation needs
 * no wall clock. The aggregate "cpu " line does not match cpu%d and is
 * skipped. Returns the highest cpu id seen + 1, 0 when nothing parsed.
 * Pure — tested. */
int hw_parse_cpu_stat(const char *s, long long *busy, long long *total,
                      int max_cpu)
{
    if (!s || !busy || !total || max_cpu <= 0)
        return 0;
    int top = 0;
    const char *p = s;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[256];
        if (len > 0 && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = '\0';
            int id;
            long long u, n, sy, idl, io = 0, irq = 0, sirq = 0, st = 0;
            if (sscanf(line, "cpu%d %lld %lld %lld %lld %lld %lld %lld %lld",
                       &id, &u, &n, &sy, &idl, &io, &irq, &sirq, &st) >= 4 &&
                id >= 0 && id < max_cpu) {
                busy[id] = u + n + sy + irq + sirq + st;
                total[id] = busy[id] + idl + io;
                if (id + 1 > top)
                    top = id + 1;
            }
        }
        p = e ? e + 1 : NULL;
    }
    return top;
}

/* /proc/pressure/<res>: two lines, "full avg10=.. avg60=.. avg300=.. total=.."
 * then the same with "some". We chart the "some" avg10 — the share of the
 * last 10 s in which at least one task was stalled on the resource (the
 * utilisation counters cannot see this: a runqueue full of IO-waiters
 * reads 0% CPU busy). Pure — tested. */
int hw_parse_psi(const char *s, double *some_avg10)
{
    if (some_avg10)
        *some_avg10 = -1;
    if (!s)
        return -1;
    const char *p = s;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len > 5 && strncmp(p, "some ", 5) == 0) {
            double v = -1;
            if (sscanf(p + 5, "avg10=%lf", &v) == 1 && v >= 0) {
                if (some_avg10)
                    *some_avg10 = v;
                return 0;
            }
            return -1;
        }
        p = e ? e + 1 : NULL;
    }
    return -1;
}

/* mean of the valid (>= 0) utilisation entries, rounded to nearest %;
 * -1 when nothing is valid (priming poll, sensors gone). Pure — tested. */
int hw_core_avg_util(const int *util, int n)
{
    if (!util || n <= 0)
        return -1;
    long sum = 0;
    int cnt = 0;
    for (int i = 0; i < n; i++) {
        if (util[i] >= 0) {
            sum += util[i];
            cnt++;
        }
    }
    if (cnt == 0)
        return -1;
    return (int)((sum * 2 + cnt) / (2 * cnt));
}

int hw_grp_stats(const int *core_grp, const int *core_util,
                 const int *core_mhz, int core_n, int grp_idx,
                 int *avg_util_out, int *peak_mhz_out)
{
    if (avg_util_out)
        *avg_util_out = -1;
    if (peak_mhz_out)
        *peak_mhz_out = -1;
    if (!core_grp || core_n <= 0 || grp_idx < 0)
        return 0;
    long usum = 0;
    int cnt = 0, ucnt = 0, peak = -1;
    for (int i = 0; i < core_n; i++) {
        if (core_grp[i] != grp_idx)
            continue;
        cnt++;
        if (core_util && core_util[i] >= 0) {
            usum += core_util[i];
            ucnt++;
        }
        if (core_mhz && core_mhz[i] > peak)
            peak = core_mhz[i];
    }
    if (avg_util_out && ucnt > 0)
        *avg_util_out = (int)((usum * 2 + ucnt) / (2 * ucnt));
    if (peak_mhz_out)
        *peak_mhz_out = peak;
    return cnt;
}

int hw_parse_tccd_label(const char *label)
{
    if (!label || strncmp(label, "Tccd", 4) != 0)
        return -1;
    const char *p = label + 4;
    if (*p < '1' || *p > '8')
        return -1;
    int idx = *p - '0';
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    return *p == '\0' ? idx : -1;
}

int hw_parse_coretemp_label(const char *label, int *id_out)
{
    if (id_out)
        *id_out = -1;
    if (!label)
        return -1;
    while (*label == ' ' || *label == '\t')
        label++;
    int kind = -1;
    const char *p = NULL;
    if (strncmp(label, "Package id ", 11) == 0) {
        kind = 0;
        p = label + 11;
    } else if (strncmp(label, "Core ", 5) == 0) {
        kind = 1;
        p = label + 5;
    } else {
        return -1;
    }
    if (*p < '0' || *p > '9')
        return -1;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (!end || end == p || v < 0 || v > 4096)
        return -1;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n')
        end++;
    if (*end != '\0')
        return -1;
    if (id_out)
        *id_out = (int)v;
    return kind;
}

int hw_parse_cpu_fam_model(const char *cpuinfo, int *family, int *model)
{
    if (family) *family = -1;
    if (model)  *model  = -1;
    if (!cpuinfo)
        return -1;
    int fam = -1, mod = -1;
    const char *p = cpuinfo;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (fam < 0 && len > 10 && strncmp(p, "cpu family", 10) == 0 &&
            (p[10] == ' ' || p[10] == '\t' || p[10] == ':')) {
            const char *c = memchr(p + 10, ':', len - 10);
            if (c) {
                int v = -1;
                if (sscanf(c + 1, " %d", &v) == 1 && v >= 0)
                    fam = v;
            }
        } else if (mod < 0 && len > 5 && strncmp(p, "model", 5) == 0 &&
                   (p[5] == ' ' || p[5] == '\t' || p[5] == ':')) {
            const char *c = memchr(p + 5, ':', len - 5);
            if (c) {
                bool only_ws = true;
                for (const char *q = p + 5; q < c; q++) {
                    if (*q != ' ' && *q != '\t') {
                        only_ws = false;
                        break;
                    }
                }
                if (only_ws) {
                    int v = -1;
                    if (sscanf(c + 1, " %d", &v) == 1 && v >= 0)
                        mod = v;
                }
            }
        }
        if (fam >= 0 && mod >= 0)
            break;
        p = e ? e + 1 : NULL;
    }
    if (fam < 0 || mod < 0)
        return -1;
    if (family) *family = fam;
    if (model)  *model  = mod;
    return 0;
}

typedef struct {
    unsigned tctl_off;     /* THM_LIMIT_CORE (°C), 0 = unsupported */
    unsigned pkg_off;      /* SOCKET_POWER (W), 0 = unverified */
    unsigned soc_w_off;    /* VDDCR_SOC (W), 0 = unverified */
    unsigned soc_v_off;    /* VDDCR_SOC (V), 0 = unverified */
    unsigned core_pwr_off; /* CORE_POWER[core_n] (W), 0 = unverified */
    unsigned core_v_off;   /* CORE_VOLTAGE[core_n] (V), 0 = unverified */
    unsigned core_t_off;   /* CORE_TEMP[core_n] (°C), 0 = unverified */
    int core_n;            /* 0..16 */
    bool full_dragon;      /* 0x00540208 exact full layout */
} smu_pm_layout_t;

static bool smu_pm_layout(unsigned ver, smu_pm_layout_t *l)
{
    memset(l, 0, sizeof *l);
    /* Dragon Range / Raphael (live-verified on ASUS TUF A-series) */
    if (ver == 0x00540208u) {
        l->tctl_off = 0x028u;
        l->full_dragon = true;
        return true;
    }
    /* Fire Range (Zen 5 HX chiplet): universal limits + Tctl @ 0x028 */
    if ((ver >> 16) == 0x0062u) {
        l->tctl_off = 0x028u;
        return true;
    }
    /* Renoir / Lucienne (Zen 2 mobile) */
    if (ver >= 0x00370000u && ver <= 0x00370005u) {
        l->tctl_off = 0x040u;
        l->pkg_off = 0x098u;
        l->soc_v_off = 0x198u;
        l->soc_w_off = 0x1a0u;
        l->core_n = 8;
        if (ver == 0x00370005u) {
            l->core_pwr_off = 0x31cu;
            l->core_v_off   = 0x33cu;
            l->core_t_off   = 0x35cu;
        } else {
            l->core_pwr_off = 0x300u;
            l->core_v_off   = 0x320u;
            l->core_t_off   = 0x340u;
        }
        return true;
    }
    /* Cezanne / Barcelo (Zen 3 mobile) */
    if (ver == 0x00400004u || ver == 0x00400005u) {
        l->tctl_off = 0x040u;
        l->pkg_off = 0x098u;
        l->soc_v_off = 0x19cu;
        l->soc_w_off = 0x1a4u;
        l->core_n = 8;
        l->core_pwr_off = 0x320u;
        l->core_v_off   = 0x340u;
        l->core_t_off   = 0x360u;
        return true;
    }
    /* Rembrandt / Rembrandt-R (Zen 3+ mobile): limits + Tctl */
    if (ver == 0x00450004u || ver == 0x00450005u) {
        l->tctl_off = 0x040u;
        return true;
    }
    /* Phoenix / Hawk Point (Zen 4 monolithic): limits + Tctl */
    if (ver >= 0x004c0006u && ver <= 0x004c0009u) {
        l->tctl_off = 0x040u;
        return true;
    }
    /* Strix Point (Zen 5 + 5c): limits + Tctl + socket power + 12-core */
    if (ver == 0x005d0008u || ver == 0x005d0009u || ver == 0x005d000bu) {
        l->tctl_off = 0x040u;
        l->pkg_off = 0x0d0u;
        l->core_n = 12;
        l->core_pwr_off = 0x9d8u;
        l->core_v_off   = 0xa08u;
        l->core_t_off   = 0xa38u;
        return true;
    }
    /* Strix Halo (Zen 5 MAX): limits + Tctl + 16-core */
    if (ver == 0x0064020cu) {
        l->tctl_off = 0x058u;
        l->core_n = 16;
        l->core_pwr_off = 0xb90u;
        l->core_v_off   = 0xbd0u;
        l->core_t_off   = 0xc10u;
        return true;
    }
    /* Krackan Point (Zen 5 lite): limits + Tctl */
    if (ver == 0x00650005u) {
        l->tctl_off = 0x040u;
        return true;
    }
    return false;
}

bool hw_ryzen_smu_ver_supported(unsigned ver)
{
    smu_pm_layout_t l;
    return smu_pm_layout(ver, &l);
}

const char *hw_smu_rsp_name(int rsp)
{
    switch (rsp) {
    case 0x01: return "OK";
    case 0xFF: return "Failed";
    case 0xFE: return "UnknownCmd";
    case 0xFD: return "RejectedPrereq";
    case 0xFC: return "Busy";
    case 0xFB: return "Timeout";
    case 0xFA: return "InvalidArg";
    case 0xF9: return "Unsupported";
    default:   return "Error";
    }
}

int hw_ryzen_smu_cpuid_ops(int family, int model,
                           unsigned *op_spl, unsigned *op_sppt,
                           unsigned *op_fppt, unsigned *op_tctl,
                           unsigned *rsmu_spl)
{
    if (op_spl)   *op_spl   = 0;
    if (op_sppt)  *op_sppt  = 0;
    if (op_fppt)  *op_fppt  = 0;
    if (op_tctl)  *op_tctl  = 0;
    if (rsmu_spl) *rsmu_spl = 0;

    /* Group B (Chiplet HX): Dragon Range (0x19/0x61), Fire Range (0x1A/0x44) */
    if ((family == 0x19 && model == 0x61) ||
        (family == 0x1a && model == 0x44)) {
        if (op_spl)  *op_spl  = 0x4fu;
        if (op_sppt) *op_sppt = 0x5fu;
        if (op_fppt) *op_fppt = 0x3eu;
        if (op_tctl) *op_tctl = 0x3fu;
        return 0;
    }

    /* Group A (Monolithic Zen 2..5):
     *   0x17: Renoir (0x60), Lucienne (0x68), Van Gogh (0x90/0x91), Mendocino (0xA0)
     *   0x19: Rembrandt (0x40), Rembrandt-R (0x44), Cezanne (0x50),
     *         Phoenix (0x74), Hawk Point (0x75), Phoenix2 (0x78), Krackan/HP (0x7C)
     *   0x1A: Strix Point (0x20/0x24), Krackan Point (0x60/0x68), Strix Halo (0x70) */
    bool group_a =
        (family == 0x17 && (model == 0x60 || model == 0x68 ||
                            model == 0x90 || model == 0x91 || model == 0xa0)) ||
        (family == 0x19 && (model == 0x40 || model == 0x44 || model == 0x50 ||
                            model == 0x74 || model == 0x75 || model == 0x78 ||
                            model == 0x7c)) ||
        (family == 0x1a && (model == 0x20 || model == 0x24 || model == 0x60 ||
                            model == 0x68 || model == 0x70));
    if (group_a) {
        if (op_spl)   *op_spl   = 0x14u;
        if (op_sppt)  *op_sppt  = 0x16u;
        if (op_fppt)  *op_fppt  = 0x15u;
        if (op_tctl)  *op_tctl  = 0x19u;
        if (rsmu_spl) *rsmu_spl = 0x31u;
        return 0;
    }

    /* Group C (Legacy Zen/Zen+ APU): Raven (0x11), Picasso (0x18), Dali (0x20) */
    if (family == 0x17 && (model == 0x11 || model == 0x18 || model == 0x20)) {
        if (op_spl)  *op_spl  = 0x1au;
        if (op_sppt) *op_sppt = 0x1cu;
        if (op_fppt) *op_fppt = 0x1bu;
        if (op_tctl) *op_tctl = 0x1fu;
        return 0;
    }

    return -1;
}

int hw_ryzen_smu_mp1_ops(int codename, int mp1_if_ver,
                         unsigned *op_spl, unsigned *op_sppt,
                         unsigned *op_fppt, unsigned *op_tctl)
{
    if (op_spl)  *op_spl  = 0;
    if (op_sppt) *op_sppt = 0;
    if (op_fppt) *op_fppt = 0;
    if (op_tctl) *op_tctl = 0;

    /* CODENAME_RAPHAEL (20) + IF_VERSION_11 (2): Zen 4 Dragon Range / Raphael
     * (e.g. dual-CCD Ryzen on ASUS TUF A-series). MP1 opcodes verified against
     * ryzenadj v0.19.0 FAM_RAPHAEL + ryzen_smu smu.c MP1_DETECT. */
    if (codename == 20 && mp1_if_ver == 2) {
        if (op_spl)  *op_spl  = 0x4fu;
        if (op_sppt) *op_sppt = 0x5fu;
        if (op_fppt) *op_fppt = 0x3eu;
        if (op_tctl) *op_tctl = 0x3fu;
        return 0;
    }

    /* Cezanne (14, IF_VERSION_12 = 3) and Rembrandt (11, e.g. single-CCD Ryzen
     * on ASUS TUF A-series), Phoenix (21), HawkPoint (24) (IF_VERSION_13 = 4). */
    if ((codename == 14 && mp1_if_ver == 3) ||
        ((codename == 11 || codename == 21 || codename == 24) &&
         mp1_if_ver == 4)) {
        if (op_spl)  *op_spl  = 0x14u;
        if (op_sppt) *op_sppt = 0x16u;
        if (op_fppt) *op_fppt = 0x15u;
        if (op_tctl) *op_tctl = 0x19u;
        return 0;
    }

    return -1;
}

int hw_ryzen_smu_ops(const hw_state_t *hw,
                     unsigned *op_spl, unsigned *op_sppt,
                     unsigned *op_fppt, unsigned *op_tctl,
                     unsigned *rsmu_spl)
{
    if (op_spl)   *op_spl   = 0;
    if (op_sppt)  *op_sppt  = 0;
    if (op_fppt)  *op_fppt  = 0;
    if (op_tctl)  *op_tctl  = 0;
    if (rsmu_spl) *rsmu_spl = 0;
    if (!hw)
        return -1;
    if (hw->cpu_family > 0 && hw->cpu_model >= 0 &&
        hw_ryzen_smu_cpuid_ops(hw->cpu_family, hw->cpu_model,
                               op_spl, op_sppt, op_fppt, op_tctl,
                               rsmu_spl) == 0)
        return 0;
    unsigned s = 0;
    if (hw_ryzen_smu_mp1_ops(hw->smu_codename, hw->smu_mp1_ver,
                             &s, op_sppt, op_fppt, op_tctl) == 0) {
        if (op_spl)   *op_spl   = s;
        if (rsmu_spl) *rsmu_spl = (s == 0x14u) ? 0x31u : 0u;
        return 0;
    }
    return -1;
}

static int pm_read_w_mw(const unsigned char *pm, size_t off, float max_w)
{
    float f = 0.0f;
    memcpy(&f, pm + off, sizeof f);
    /* >= 0.0f also rejects NaN (IEEE 754) */
    if (f >= 0.0f && f < max_w)
        return (int)(f * 1000.0f + 0.5f);
    return -1;
}

static int pm_read_v_mv(const unsigned char *pm, size_t off)
{
    float f = 0.0f;
    memcpy(&f, pm + off, sizeof f);
    /* Sleeping / disabled CCD cores read 0.000 V in pm_table — reject < 0.2 V
     * so unpowered cores stay honest -1 ("--") instead of fake 0.00 V. */
    if (f >= 0.2f && f <= 2.2f)
        return (int)(f * 1000.0f + 0.5f);
    return -1;
}

static int pm_read_lim_int(const unsigned char *pm, size_t off,
                           float lo, float hi)
{
    float f = 0.0f;
    memcpy(&f, pm + off, sizeof f);
    if (f >= lo && f <= hi)
        return (int)(f + 0.5f);
    return -1;
}

/* ryzen_smu PM table parser (SMU limits + power/voltage rails + per-core).
 * Version-gated so an unknown AGESA layout never decodes garbage:
 *   0x00540208 (Raphael / Dragon Range / Dragon Range Refresh, 16-core):
 *     0x000 = STAPM_LIMIT (SPL W), 0x008 = PPT_LIMIT_FAST (FPPT W),
 *     0x010 = PPT_LIMIT_SLOW (SPPT W), 0x028 = THM_LIMIT_CORE (Tctl °C),
 *     0x050 = VDDCR_VDD (CPU cores W), 0x054 = VDDCR_SOC (SoC/iGPU W),
 *     0x068 = SOCKET_POWER (package W), 0x0bc = VDDCR_VDD (V),
 *     0x0d0 = VDDCR_SOC (V), 0x4a8 = CORE_POWER[16] (W),
 *     0x4e8 = CORE_VOLTAGE[16] (V), 0x528 = CORE_TEMP[16] (°C) —
 *     all live-verified on Dragon Range (ASUS TUF A-series). */
int hw_parse_ryzen_smu_pm(unsigned ver, const unsigned char *pm,
                          size_t pm_len, hw_smu_pm_t *out)
{
    if (!out)
        return -1;
    out->pkg_mw = out->cores_mw = out->soc_mw = -1;
    out->misc_mw = out->iod_mw = -1;
    out->vdd_mv = out->soc_mv = -1;
    out->spl_w = out->sppt_w = out->fppt_w = out->tctl_lim_c = -1;
    out->valid_temps = out->valid_pwrs = out->valid_volts = 0;
    for (int i = 0; i < 16; i++) {
        out->core_temp_mc[i] = -1;
        out->core_pwr_mw[i] = -1;
        out->core_volt_mv[i] = -1;
    }
    smu_pm_layout_t l;
    if (!pm || !smu_pm_layout(ver, &l))
        return -1;

    if (l.full_dragon) {
        if (pm_len < 0x528u + 16u * sizeof(float))
            return -1;
    } else if (pm_len < l.tctl_off + sizeof(float)) {
        return -1;
    }

    out->spl_w      = pm_read_lim_int(pm, 0x000u, 5.0f, 300.0f);
    out->fppt_w     = pm_read_lim_int(pm, 0x008u, 5.0f, 350.0f);
    out->sppt_w     = pm_read_lim_int(pm, 0x010u, 5.0f, 350.0f);
    out->tctl_lim_c = pm_read_lim_int(pm, l.tctl_off, 40.0f, 115.0f);

    if (l.full_dragon) {
        out->cores_mw = pm_read_w_mw(pm, 0x050u, 500.0f);
        out->soc_mw   = pm_read_w_mw(pm, 0x054u, 200.0f);
        out->misc_mw  = pm_read_w_mw(pm, 0x058u, 200.0f);
        out->pkg_mw   = pm_read_w_mw(pm, 0x068u, 500.0f);
        out->vdd_mv   = pm_read_v_mv(pm, 0x0bcu);
        out->soc_mv   = pm_read_v_mv(pm, 0x0d0u);

        /* Total I/O Die power (0x054..0x064: VDDCR_SOC + VDDCR_MISC + VDDIO/PHY
         * + fixed small rails; verified exact sum == SOCKET_POWER - VDDCR_VDD to
         * 0.0000 W on Dragon Range 0x00540208). */
        int r5c = pm_read_w_mw(pm, 0x05cu, 100.0f);
        int r60 = pm_read_w_mw(pm, 0x060u, 100.0f);
        int r64 = pm_read_w_mw(pm, 0x064u, 100.0f);
        if (out->soc_mw >= 0 && out->misc_mw >= 0 &&
            r5c >= 0 && r60 >= 0 && r64 >= 0)
            out->iod_mw = out->soc_mw + out->misc_mw + r5c + r60 + r64;
        else if (out->soc_mw >= 0 && out->misc_mw >= 0)
            out->iod_mw = out->soc_mw + out->misc_mw;
        else if (out->soc_mw >= 0)
            out->iod_mw = out->soc_mw;

        for (int i = 0; i < 16; i++) {
            int pw = pm_read_w_mw(pm, 0x4a8u + (size_t)i * sizeof(float), 100.0f);
            if (pw >= 0) {
                out->core_pwr_mw[i] = pw;
                out->valid_pwrs++;
            }
            int mv = pm_read_v_mv(pm, 0x4e8u + (size_t)i * sizeof(float));
            if (mv >= 0) {
                out->core_volt_mv[i] = mv;
                out->valid_volts++;
            }
            float f = 0.0f;
            memcpy(&f, pm + 0x528u + (size_t)i * sizeof(float), sizeof f);
            if (f > 0.0f && f < 150.0f) {
                out->core_temp_mc[i] = (int)(f * 1000.0f + 0.5f);
                out->valid_temps++;
            }
        }
    } else {
        if (l.pkg_off && pm_len >= l.pkg_off + sizeof(float))
            out->pkg_mw = pm_read_w_mw(pm, l.pkg_off, 500.0f);
        if (l.soc_w_off && pm_len >= l.soc_w_off + sizeof(float))
            out->soc_mw = pm_read_w_mw(pm, l.soc_w_off, 200.0f);
        if (l.soc_v_off && pm_len >= l.soc_v_off + sizeof(float))
            out->soc_mv = pm_read_v_mv(pm, l.soc_v_off);
        int cn = l.core_n > 16 ? 16 : l.core_n;
        if (cn > 0) {
            if (l.core_pwr_off &&
                pm_len >= l.core_pwr_off + (size_t)cn * sizeof(float)) {
                for (int i = 0; i < cn; i++) {
                    int pw = pm_read_w_mw(pm, l.core_pwr_off + (size_t)i * sizeof(float), 100.0f);
                    if (pw >= 0) {
                        out->core_pwr_mw[i] = pw;
                        out->valid_pwrs++;
                    }
                }
            }
            if (l.core_v_off &&
                pm_len >= l.core_v_off + (size_t)cn * sizeof(float)) {
                for (int i = 0; i < cn; i++) {
                    int mv = pm_read_v_mv(pm, l.core_v_off + (size_t)i * sizeof(float));
                    if (mv >= 0) {
                        out->core_volt_mv[i] = mv;
                        out->valid_volts++;
                    }
                }
            }
            if (l.core_t_off &&
                pm_len >= l.core_t_off + (size_t)cn * sizeof(float)) {
                for (int i = 0; i < cn; i++) {
                    float f = 0.0f;
                    memcpy(&f, pm + l.core_t_off + (size_t)i * sizeof(float), sizeof f);
                    if (f > 0.0f && f < 150.0f) {
                        out->core_temp_mc[i] = (int)(f * 1000.0f + 0.5f);
                        out->valid_temps++;
                    }
                }
            }
        }
    }

    /* Guard against all-zero / uninitialized PM tables (e.g. post-suspend
     * before SMU completes its first DRAM transfer). */
    if (out->spl_w < 0 && out->fppt_w < 0 && out->sppt_w < 0 &&
        out->tctl_lim_c < 0 && out->valid_temps == 0 && out->valid_volts == 0 &&
        out->pkg_mw <= 0 && out->cores_mw <= 0 && out->soc_mw <= 0)
        return -1;
    return 0;
}

int hw_parse_ryzen_smu_core_temps(unsigned ver, const unsigned char *pm,
                                  size_t pm_len, int *out_mc, int max_cores)
{
    if (!out_mc || max_cores <= 0)
        return 0;
    for (int i = 0; i < max_cores; i++)
        out_mc[i] = -1;
    hw_smu_pm_t parsed;
    if (hw_parse_ryzen_smu_pm(ver, pm, pm_len, &parsed) != 0)
        return 0;
    int n = max_cores < 16 ? max_cores : 16;
    int valid = 0;
    for (int i = 0; i < n; i++) {
        out_mc[i] = parsed.core_temp_mc[i];
        if (out_mc[i] >= 0)
            valid++;
    }
    return valid;
}

int hw_core_pwr_sum_mw(const int *core_pwr_mw, int core_n)
{
    if (!core_pwr_mw || core_n <= 0)
        return -1;
    int n = core_n < HW_CPU_MAX ? core_n : HW_CPU_MAX;
    long sum = 0;
    int seen = 0;
    for (int i = 0; i < n; i++) {
        if (core_pwr_mw[i] >= 0) {
            sum += core_pwr_mw[i];
            seen++;
        }
    }
    return seen > 0 ? (int)sum : -1;
}

int hw_apu_ppt_mw(const hw_state_t *hw)
{
    if (!hw)
        return -1;
    if (hw->cpu_pkg_mw >= 0)
        return hw->cpu_pkg_mw;
    if (hw->cpu_vendor == HW_CPU_INTEL)
        return -1;
    return hw->igpu_mw >= 0 ? hw->igpu_mw : -1;
}

bool hw_mount_whole(const char *dev, const char *fs)
{
    if (!dev || !fs || !dev[0] || !fs[0])
        return false;
    if (strncmp(dev, "/dev/", 5) != 0)
        return false;
    if (!strncmp(dev, "/dev/loop", 9) || !strncmp(dev, "/dev/zram", 9))
        return false;
    if (!strcmp(fs, "squashfs"))
        return false;
    return true;
}

/* \040-style octal escapes of /proc/mounts field text, decoded in
 * place (\040 space, \011 tab, \012 newline, \134 backslash) */
static void mounts_unescape(char *s)
{
    char *w = s;
    for (const char *r = s; *r;) {
        if (r[0] == '\\' && r[1] >= '0' && r[1] <= '7' &&
            r[2] >= '0' && r[2] <= '7' && r[3] >= '0' && r[3] <= '7') {
            int v = (r[1] - '0') * 64 + (r[2] - '0') * 8 + (r[3] - '0');
            if (v > 0 && v < 256) {
                *w++ = (char)v;
                r += 4;
                continue;
            }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

int hw_parse_mounts(const char *text, hw_mount_t *out, int max, int *dupes)
{
    if (dupes)
        *dupes = 0;
    if (!text || !out || max <= 0)
        return 0;
    int n = 0, dup = 0;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        char dev[64], point[160], fs[16];
        if (sscanf(p, "%63s %159s %15s", dev, point, fs) == 3 &&
            hw_mount_whole(dev, fs)) {
            int seen = -1;
            for (int i = 0; i < n; i++) {
                if (!strcmp(out[i].dev, dev)) {
                    seen = i;
                    break;
                }
            }
            if (seen >= 0) {
                dup++;
            } else {
                mounts_unescape(point);
                snprintf(out[n].dev, sizeof out[n].dev, "%.23s", dev);
                snprintf(out[n].point, sizeof out[n].point, "%.71s", point);
                snprintf(out[n].fs, sizeof out[n].fs, "%.7s", fs);
                n++;
                if (n == max)
                    break;
            }
        }
        p = e ? e + 1 : NULL;
    }
    if (dupes)
        *dupes = dup;
    return n;
}

