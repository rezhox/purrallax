/* SPDX-License-Identifier: MIT
 * Shared cross-platform 2D vector drawing vtable for Conky/Rainmeter Lua scripts.
 * Linux backend: Cairo (widgets/conky_cairo_lua.c).
 * Windows backend: Direct2D / DirectWrite (can be plugged into RmDraw2DOps).
 */
#ifndef PURR_RM_DRAW2D_H
#define PURR_RM_DRAW2D_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RmDraw2DOps {
    void *ctx;
    void (*save)(void *ctx);
    void (*restore)(void *ctx);
    void (*new_path)(void *ctx);
    void (*close_path)(void *ctx);
    void (*stroke)(void *ctx);
    void (*stroke_preserve)(void *ctx);
    void (*fill)(void *ctx);
    void (*fill_preserve)(void *ctx);
    void (*translate)(void *ctx, double x, double y);
    void (*rotate)(void *ctx, double angle);
    void (*scale)(void *ctx, double sx, double sy);
    void (*set_source_rgba)(void *ctx, double r, double g, double b, double a);
    void (*set_line_width)(void *ctx, double w);
    void (*set_line_cap)(void *ctx, int cap);
    void (*arc)(void *ctx, double cx, double cy, double r, double a0, double a1);
    void (*arc_negative)(void *ctx, double cx, double cy, double r, double a0, double a1);
    void (*move_to)(void *ctx, double x, double y);
    void (*line_to)(void *ctx, double x, double y);
    void (*curve_to)(void *ctx, double x1, double y1, double x2, double y2, double x3, double y3);
    void (*rectangle)(void *ctx, double x, double y, double w, double h);
    void (*select_font_face)(void *ctx, const char *family, int slant, int weight);
    void (*set_font_size)(void *ctx, double sz);
    void (*show_text)(void *ctx, const char *text);
} RmDraw2DOps;

#define RM_LINE_CAP_BUTT   0
#define RM_LINE_CAP_ROUND  1
#define RM_LINE_CAP_SQUARE 2

#define RM_FONT_SLANT_NORMAL 0
#define RM_FONT_SLANT_ITALIC 1

#define RM_FONT_WEIGHT_NORMAL 0
#define RM_FONT_WEIGHT_BOLD   1

#ifdef __cplusplus
}
#endif

#endif /* PURR_RM_DRAW2D_H */
