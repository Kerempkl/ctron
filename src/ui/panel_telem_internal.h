#ifndef CTRON_PANEL_TELEM_INTERNAL_H
#define CTRON_PANEL_TELEM_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ui_internal.h"
#include "../hw.h"
#include "../telem.h"
#include "../util.h"

typedef enum {
    U_TEMP, U_MHZ, U_W, U_VOLT, U_PCT, U_LOAD, U_MBPS, U_MB, U_RPM, U_PSI
} unit_t;

enum { ZN_NONE, ZN_TEMP, ZN_UTIL, ZN_CHARGE, ZN_VOLT };

typedef struct {
    const char *label;
    unit_t u;
    int sidx;
    const char *desc;
    int zone;
    int sidx2;
    const char *label2;
} chartdef_t;

#define CD_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* Shared formatting, zone-colouring & table/bar helpers (panel_telem_full.c) */
void     pt_fmt_int(char *out, size_t n, const char *unit, int v);
void     pt_fmt_pos(char *out, size_t n, const char *unit, int v);
void     pt_info_line(struct ncplane *n, int x, int y, int w, const char *s);
void     pt_bar(char *out, size_t n, int used, int total, int cells);
uint32_t pt_zone_color(int zn, double v, const palette_t *pal);
void     pt_dt_cols(int x, int w, int ce[4]);
void     pt_stat_row(struct ncplane *n, int x, int y,
                     const chartdef_t *cd, int sidx, const char *lab,
                     const int ce[4]);
void     pt_dt_sep(struct ncplane *n, int x, int y, int w, const char *tag);
bool     pt_gpu_is_suspended(const hw_state_t *hw);
bool     pt_igpu_present(const hw_state_t *hw);
void     pt_fmt_eta_short(char *out, size_t n, int mins);
void     pt_draw_util_bar(struct ncplane *n, int x, int y, int cells,
                          int pct, const palette_t *pal);
void     pt_draw_mem_bar_suf(struct ncplane *n, int x, int y, int w,
                             const char *tag, int used_mb, int total_mb,
                             const char *suf, const palette_t *pal);
void     pt_draw_mem_bar(struct ncplane *n, int x, int y, int w,
                         const char *tag, int used_mb, int total_mb,
                         const palette_t *pal);

/* Expanded detail pages */
void pt_detail_cpu(struct ncplane *n, const rect_t *r);
void pt_detail_gpu(struct ncplane *n, const rect_t *r);
void pt_detail_igpu(struct ncplane *n, const rect_t *r);
void pt_detail_ram(struct ncplane *n, const rect_t *r);
void pt_detail_disk(struct ncplane *n, const rect_t *r);
void pt_detail_net(struct ncplane *n, const rect_t *r);
void pt_detail_thermal(struct ncplane *n, const rect_t *r);
void pt_detail_power(struct ncplane *n, const rect_t *r);

#endif /* CTRON_PANEL_TELEM_INTERNAL_H */
