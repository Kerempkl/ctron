#ifndef CTRON_PANEL_WORKSPACE_INTERNAL_H
#define CTRON_PANEL_WORKSPACE_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ui_internal.h"

enum {
    ACT_WS_PW_PRESET_BASE = 17, /* + preset index (0..2) */
    ACT_WS_PW_BASE        = 20, /* + PW_* row index */
    ACT_WS_SYS_BASE       = 50, /* + SYS_* row index */
};

/* Shared formatting & layout helpers (panel_workspace.c) */
void ws_mode_val(char *out, size_t n);
int  ws_popcount_u(unsigned m);
void ws_sum_app(char *out, size_t n, int *off, const char *entry);
void ws_fmt_val_int(char *out, size_t n, int live, int staged,
                    const char *unit, const char *range);
void ws_fmt_val_mem_int(char *out, size_t n, int live, int set_val,
                        bool set_valid, int staged, bool touched,
                        const char *unit, const char *range);
void ws_fmt_val_ppt(char *out, size_t n, int live, int set_val,
                    bool set_valid, int staged, bool touched,
                    const char *range);
void ws_fmt_val_bool(char *out, size_t n, bool live, bool staged);
void ws_fmt_val_enum(char *out, size_t n,
                     const char *live, const char *staged);
void ws_draw_group_hdr(struct ncplane *n, int x, int y, int w,
                       const char *title);

/* View 1: Power (panel_power.c) */
void panel_power_draw(struct ncplane *n, const rect_t *r);
void panel_power_key(uint32_t key);
bool panel_power_act(int id);

/* View 3: Display, Battery & Lighting (panel_system.c) */
void panel_system_draw(struct ncplane *n, const rect_t *r);
void panel_system_key(uint32_t key);
bool panel_system_act(int id);

#endif /* CTRON_PANEL_WORKSPACE_INTERNAL_H */
