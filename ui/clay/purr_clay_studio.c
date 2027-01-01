/* SPDX-License-Identifier: MIT
 * Purrallax Studio — Unified pure C11 + Clay 0.14 + SDL3 + Cairo/Pango GUI.
 * Zero GTK, zero Qt, zero Python. Pixel-matched to the original GTK4 Studio UI.
 *
 * Usage:
 *   purrallax-ui                           Launch Studio
 *   purrallax-ui --restore                 Headless login restore (displays + widgets + tray)
 *   purrallax-ui --snapshot out.png [tab]  Headless PNG render
 *                                          tabs: splash|library|community|widgets|widgets_comm|settings|settings_bot
 */
#ifdef _WIN32
#define CLAY_IMPLEMENTATION
#include "clay.h"
#include "purr_sys.h"
#include "win/clay_win_shims.h"
#include <io.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef unlink
#define unlink _unlink
#endif
#else
#define _GNU_SOURCE
#define CLAY_IMPLEMENTATION
#include "clay.h"
#include "purr_sys.h"

#include <SDL3/SDL.h>
#include <cairo/cairo.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define SUBMIT_WALL_URL   "https://github.com/rezhox/purrallax-wallpapers/issues/new?template=submit-wallpaper.yml"
#define SUBMIT_WIDGET_URL "https://github.com/rezhox/purrallax-wallpapers/issues/new?template=submit-widget.yml"

/* ---------------- Exact Purrallax Monochrome Palette ---------------- */
static const Clay_Color C_BG        = { 19,  19,  21, 255 }; /* #131315 */
static const Clay_Color C_SIDEBAR   = { 27,  27,  29, 255 }; /* #1b1b1d */
static const Clay_Color C_CARD      = { 32,  31,  33, 255 }; /* #201f21 */
static const Clay_Color C_HOVER     = { 36,  36,  39, 255 }; /* #242427 */
static const Clay_Color C_ACTIVE    = { 42,  42,  44, 255 }; /* #2a2a2c */
static const Clay_Color C_BORDER    = { 42,  42,  44, 255 }; /* #2a2a2c */
static const Clay_Color C_BORDER_CT = { 53,  52,  55, 255 }; /* #353437 */
static const Clay_Color C_BORDER_HI = { 93,  94,  96, 255 }; /* #5d5e60 */
static const Clay_Color C_BORDER_SL = { 229, 225, 228, 255 }; /* #e5e1e4 */
static const Clay_Color C_CHECK_BD  = { 38,  38,  43, 255 }; /* #26262b */
static const Clay_Color C_MON_BD    = { 68,  71,  73, 255 }; /* #444749 */
static const Clay_Color C_TEXT      = { 229, 225, 228, 255 }; /* #e5e1e4 */
static const Clay_Color C_SUB       = { 196, 199, 201, 255 }; /* #c4c7c9 */
static const Clay_Color C_MUTED     = { 142, 145, 147, 255 }; /* #8e9193 */
static const Clay_Color C_WHITE     = { 255, 255, 255, 255 };
static const Clay_Color C_DARK_TXT  = { 19,  19,  21, 255 };
static const Clay_Color C_SW_OFF    = { 53,  52,  55, 255 }; /* #353437 */
static const Clay_Color C_EDIT_BLUE = { 122, 184, 255, 255 }; /* #7ab8ff */
static const Clay_Color C_DANGER_BG = { 59,  35,  38, 255 };
static const Clay_Color C_DANGER_BD = { 180, 92,  99, 255 };
static const Clay_Color C_DANGER_TX = { 255, 166, 171, 255 };
static const Clay_Color C_CLEAR     = { 0,   0,   0,   0   };
static const Clay_Color C_DIM       = { 10,  10,  12,  185 };

/* ---------------- Pure Vector Purrallax Logo & Icons (zero librsvg/gdk-pixbuf!) ---------------- */
static const struct { int ox, oy; double r, g, b, a; double lag; } LOGO_PLANES[3] = {
    { 186, 130,  61.0/255.0,  61.0/255.0,  69.0/255.0, 0.92, 1.70 },
    { 162, 150, 117.0/255.0, 117.0/255.0, 130.0/255.0, 0.96, 0.85 },
    { 138, 170, 245.0/255.0, 245.0/255.0, 247.0/255.0, 1.00, 0.00 },
};

static void trace_logo_path(cairo_t *cr) {
    cairo_new_path(cr);
    cairo_move_to(cr, 0, 30);
    cairo_curve_to(cr, 0, 11, 10, 3, 24, 12);
    cairo_line_to(cr, 58, 34);
    cairo_curve_to(cr, 76, 31, 112, 31, 130, 34);
    cairo_line_to(cr, 164, 12);
    cairo_curve_to(cr, 178, 3, 188, 11, 188, 30);
    cairo_line_to(cr, 188, 158);
    cairo_curve_to(cr, 188, 194, 166, 212, 134, 212);
    cairo_line_to(cr, 54, 212);
    cairo_curve_to(cr, 22, 212, 0, 194, 0, 158);
    cairo_close_path(cr);
}

enum {
    ICO_LIBRARY = 0,
    ICO_COMMUNITY,
    ICO_WIDGETS,
    ICO_SETTINGS,
    ICO_PLUS,
    ICO_POWER,
    ICO_CHEVRON_DOWN,
    ICO_CHECK,
    ICO_WIN_MIN,
    ICO_WIN_MAX,
    ICO_WIN_CLOSE,
    ICO_COUNT
};

static const char *ANCHOR_KEYS[9] = {
    "top_left", "top_center", "top_right",
    "center_left", "center", "center_right",
    "bottom_left", "bottom_center", "bottom_right",
};
static const char *ANCHOR_NAMES[9] = {
    "Top Left", "Top Center", "Top Right",
    "Center Left", "Center", "Center Right",
    "Bottom Left", "Bottom Center", "Bottom Right",
};

static const char *anchor_label(const char *k) {
    for (int i = 0; i < 9; i++) if (k && strcmp(k, ANCHOR_KEYS[i]) == 0) return ANCHOR_NAMES[i];
    return "Top Left";
}

/* Custom Clay element userData tags */
#define UD_CONTAIN     ((void *)(uintptr_t)1)
#define UD_LOGO_SPIN   ((void *)(uintptr_t)2)
#define UD_SPINNER     ((void *)(uintptr_t)3)
#define UD_SPINNER_DIM ((void *)(uintptr_t)4)
#define UD_PREV_VIDEO  ((void *)(uintptr_t)5)

/* ---------------- App State ---------------- */
typedef struct {
    PurrConfig cfg;
    PurrDisplay displays[PURR_MAX_DISPLAYS];
    int num_displays;

    int tab; /* 0=Library, 1=Community, 2=Widgets, 3=Settings */
    int win_w, win_h;
    bool maximized;
    bool running;
    bool snapshot_mode;
    SDL_Window *sdl_win;

    /* Input */
    float mx, my, wheel_y;
    bool m_down, m_clicked;
    bool search_focused;
    char search_buf[256];
    char w_search_buf[256];
    bool w_search_focused;
    bool caret_on;
    uint64_t last_caret_ns;

    /* Animation, Splash & Toast */
    float anim_phase;
    float splash_t;
    float splash_alpha;
    bool splash_done;
    char toast_msg[200];
    float toast_t;
    bool confirm_remove;
    bool confirm_remove_widget;
    float force_scroll_y;
    bool has_force_scroll;

    /* Library */
    GPtrArray *lib_items; /* PurrLibItem* */
    int lib_sel;
    bool paused;
    bool applying;

    /* Community / Discover */
    int disc_src; /* 0=Wallhaven, 1=MotionBGs */
    int disc_page;
    int disc_sel; /* -1 = preview pane closed */
    int mb_quality; /* 0=4K, 1=HD (MotionBGs download quality) */
    bool disc_loaded;
    bool disc_fetching;
    guint disc_gen;
    char disc_status[128];
    GPtrArray *disc_items; /* PurrDiscoverItem* */

    /* Download progress */
    bool dl_active;
    bool dl_is_try;
    char dl_id[128];
    char dl_title[160];
    int dl_pct;
    double dl_now_mb;
    double dl_total_mb;

    /* Try on Desktop preview mode */
    bool try_active;
    bool try_is_remote;
    char try_title[160];
    char try_tmp_path[1024];
    char try_filename[256];
    char try_kind[16];
    char try_prev_media[1024];
    char try_prev_depth[1024];
    char try_prev_kind[32];

    /* Dropdown popups */
    bool disp_menu_open;
    bool anchor_menu_open;

    /* Throttled IPC */
    uint64_t last_ipc_ms;

    /* Live looping video preview pane (GPU SDL_Texture composited @ 24fps, zero Cairo redraw!) */
    cairo_surface_t *prev_surf;
    uint8_t *prev_buf;
    char prev_target[1024];
    char prev_fallback[1024];
    volatile int prev_gen;
    volatile int prev_pid;
    volatile int prev_has_frame;
    volatile int prev_loading;
    volatile int prev_frame_dirty;
    SDL_FRect prev_dst;
    bool prev_dst_valid;

    /* Widgets */
    int w_tab; /* 0=Installed, 1=Community */
    bool w_edit;
    bool w_comm_loaded;
    bool w_comm_fetching;
    bool w_comm_installing;
    char w_comm_inst_id[128];
    int w_sel;
    int wc_sel;
    GPtrArray *w_rows;       /* PurrWidgetRow* */
    GPtrArray *w_comm_items; /* PurrCommWidget* */

    /* Assets cache */
    GMutex lock;
    GThreadPool *asset_pool;
    GHashTable *surf_cache;
    GHashTable *inflight;
    cairo_surface_t *logo;
    cairo_surface_t *logo_planes[3];
    cairo_surface_t *icons_dim[ICO_COUNT];
    cairo_surface_t *icons_hi[ICO_COUNT];
    cairo_surface_t *icons_sub[ICO_COUNT];
    cairo_surface_t *measure_surf;
    cairo_t *measure_cr;
    PangoLayout *measure_layout;

    /* Pending cross-thread actions */
    volatile int need_redraw;
    volatile int need_lib_refresh;
    volatile int need_w_refresh;
    volatile int w_comm_inst_done;
    char pending_toast[200];
    volatile int has_pending_toast;
    volatile int apply_done_flag;
    volatile int apply_ok_flag;
    char apply_err[256];
    GPtrArray *pending_disc;
    int pending_disc_append;
    char pending_disc_status[128];
    volatile int has_pending_disc;
    GPtrArray *pending_wcomm;
    volatile int has_pending_wcomm;
    char pending_file_add[1024];
    volatile int has_pending_add;
    char pending_rmskin[1024];
    volatile int has_pending_rmskin;
    char pending_folder[1024];
    volatile int has_pending_folder;
} Studio;

static Studio g_st;

/* Frame-scoped string arena (zero stack-use-after-return in Clay) */
static char g_fstr[128][192];
static int g_fstr_i = 0;

static Clay_String cs(const char *s) {
    if (!s) s = "";
    return (Clay_String){ .isStaticallyAllocated = false, .length = (int32_t)strlen(s), .chars = s };
}

static Clay_String cf(const char *fmt, ...) {
    char *b = g_fstr[g_fstr_i++ & 127];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, 192, fmt, ap);
    va_end(ap);
    return cs(b);
}

static void set_toast(const char *msg) {
    g_strlcpy(g_st.toast_msg, msg ? msg : "", sizeof(g_st.toast_msg));
    g_st.toast_t = 2.6f;
}

static void post_toast(const char *msg) {
    g_mutex_lock(&g_st.lock);
    g_strlcpy(g_st.pending_toast, msg ? msg : "", sizeof(g_st.pending_toast));
    g_st.has_pending_toast = 1;
    g_mutex_unlock(&g_st.lock);
}

static void on_clay_err(Clay_ErrorData err) { (void)err; }

/* ---------------- Cairo / Pango Image & Vector Icon Helpers (zero gdk-pixbuf!) ---------------- */
static void icon_rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

static cairo_surface_t *load_vec_icon(int idx, double cr_col, double cg_col, double cb_col, int px) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, (double)px / 24.0, (double)px / 24.0);
    cairo_set_source_rgba(cr, cr_col, cg_col, cb_col, 1.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    switch (idx) {
        case ICO_LIBRARY:
            cairo_set_line_width(cr, 1.6);
            icon_rrect(cr, 4, 3, 16, 18, 2); cairo_stroke(cr);
            cairo_arc(cr, 9, 9, 1.5, 0, 2 * M_PI); cairo_fill(cr);
            cairo_move_to(cr, 20, 15); cairo_line_to(cr, 15.5, 10.5); cairo_line_to(cr, 7, 19); cairo_stroke(cr);
            break;
        case ICO_COMMUNITY:
            cairo_set_line_width(cr, 1.6);
            cairo_arc(cr, 12, 12, 9, 0, 2 * M_PI); cairo_stroke(cr);
            cairo_set_line_width(cr, 1.45);
            cairo_move_to(cr, 3, 12); cairo_line_to(cr, 21, 12); cairo_stroke(cr);
            cairo_save(cr); cairo_translate(cr, 12, 12); cairo_scale(cr, 0.46, 1.0);
            cairo_arc(cr, 0, 0, 9, 0, 2 * M_PI); cairo_restore(cr); cairo_stroke(cr);
            break;
        case ICO_WIDGETS:
            cairo_set_line_width(cr, 1.6);
            icon_rrect(cr, 3, 3, 8, 8, 2); cairo_stroke(cr);
            icon_rrect(cr, 13, 3, 8, 5, 1.5); cairo_stroke(cr);
            icon_rrect(cr, 13, 10, 8, 11, 2); cairo_stroke(cr);
            icon_rrect(cr, 3, 13, 8, 8, 2); cairo_stroke(cr);
            break;
        case ICO_SETTINGS:
            cairo_set_line_width(cr, 1.5);
            cairo_arc(cr, 12, 12, 3.0, 0, 2 * M_PI); cairo_stroke(cr);
            cairo_arc(cr, 12, 12, 7.2, 0, 2 * M_PI); cairo_stroke(cr);
            cairo_set_line_width(cr, 2.3);
            for (int k = 0; k < 8; k++) {
                double a = k * (M_PI / 4.0);
                cairo_move_to(cr, 12 + cos(a) * 6.8, 12 + sin(a) * 6.8);
                cairo_line_to(cr, 12 + cos(a) * 9.2, 12 + sin(a) * 9.2);
                cairo_stroke(cr);
            }
            break;
        case ICO_PLUS:
            cairo_set_line_width(cr, 1.8);
            cairo_move_to(cr, 12, 5); cairo_line_to(cr, 12, 19);
            cairo_move_to(cr, 5, 12); cairo_line_to(cr, 19, 12);
            cairo_stroke(cr);
            break;
        case ICO_POWER:
            cairo_set_line_width(cr, 1.7);
            cairo_move_to(cr, 12, 3); cairo_line_to(cr, 12, 12); cairo_stroke(cr);
            cairo_arc(cr, 12, 12, 7.8, -M_PI * 0.25, M_PI * 1.25); cairo_stroke(cr);
            break;
        case ICO_CHEVRON_DOWN:
            cairo_set_line_width(cr, 1.7);
            cairo_move_to(cr, 6, 9); cairo_line_to(cr, 12, 15); cairo_line_to(cr, 18, 9); cairo_stroke(cr);
            break;
        case ICO_CHECK:
            cairo_set_line_width(cr, 2.0);
            cairo_move_to(cr, 5.2, 12.6); cairo_line_to(cr, 9.8, 17.0); cairo_line_to(cr, 18.8, 7.6); cairo_stroke(cr);
            break;
        case ICO_WIN_MIN:
            cairo_set_line_width(cr, 1.85);
            cairo_move_to(cr, 6.5, 12); cairo_line_to(cr, 17.5, 12); cairo_stroke(cr);
            break;
        case ICO_WIN_MAX:
            cairo_set_line_width(cr, 1.75);
            icon_rrect(cr, 6.5, 6.5, 11, 11, 1.5); cairo_stroke(cr);
            break;
        case ICO_WIN_CLOSE:
            cairo_set_line_width(cr, 1.85);
            cairo_move_to(cr, 7, 7); cairo_line_to(cr, 17, 17);
            cairo_move_to(cr, 17, 7); cairo_line_to(cr, 7, 17);
            cairo_stroke(cr);
            break;
        default: break;
    }
    cairo_destroy(cr);
    return s;
}

static cairo_surface_t *load_logo_plane(int idx, int px) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, (double)px / 512.0, (double)px / 512.0);
    cairo_translate(cr, LOGO_PLANES[idx].ox, LOGO_PLANES[idx].oy);
    trace_logo_path(cr);
    cairo_set_source_rgba(cr, LOGO_PLANES[idx].r, LOGO_PLANES[idx].g, LOGO_PLANES[idx].b, LOGO_PLANES[idx].a);
    cairo_fill(cr);
    cairo_destroy(cr);
    return s;
}

static cairo_surface_t *load_logo_composite(int px) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, (double)px / 512.0, (double)px / 512.0);
    for (int i = 0; i < 3; i++) {
        cairo_save(cr);
        cairo_translate(cr, LOGO_PLANES[i].ox, LOGO_PLANES[i].oy);
        trace_logo_path(cr);
        cairo_set_source_rgba(cr, LOGO_PLANES[i].r, LOGO_PLANES[i].g, LOGO_PLANES[i].b, LOGO_PLANES[i].a);
        cairo_fill(cr);
        cairo_restore(cr);
    }
    cairo_destroy(cr);
    return s;
}

static cairo_surface_t *load_img_file(const char *path, int mw, int mh) {
    int w = 0, h = 0;
    unsigned char *rgba = purr_img_load_rgba_scaled(path, mw, mh, &w, &h);
    if (!rgba || w <= 0 || h <= 0) { free(rgba); return NULL; }
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    unsigned char *dst = cairo_image_surface_get_data(s);
    int drs = cairo_image_surface_get_stride(s);
    for (int y = 0; y < h; y++) {
        const unsigned char *sp = rgba + (size_t)y * w * 4;
        uint32_t *dp = (uint32_t *)(dst + y * drs);
        for (int x = 0; x < w; x++) {
            uint32_t r = sp[x * 4], g = sp[x * 4 + 1], b = sp[x * 4 + 2], a = sp[x * 4 + 3];
            dp[x] = (a << 24) | (((r * a) / 255) << 16) | (((g * a) / 255) << 8) | ((b * a) / 255);
        }
    }
    cairo_surface_mark_dirty(s);
    free(rgba);
    return s;
}

static void surf_destroy_cb(gpointer p) {
    if (p) cairo_surface_destroy((cairo_surface_t *)p);
}

typedef struct {
    char kind[16];
    char src[1024];
    char dst[640];
    int mw, mh;
} AssetJob;

static void asset_pool_fn(gpointer d, gpointer ud) {
    (void)ud;
    AssetJob *j = (AssetJob *)d;
    bool ok = false;
    if (strcmp(j->kind, "vthumb") == 0) ok = purr_ensure_video_thumb(j->src, j->dst);
    else if (strcmp(j->kind, "dthumb") == 0) {
        if (g_file_test(j->dst, G_FILE_TEST_IS_REGULAR)) ok = true;
        else { char e[128]; ok = purr_http_get_file(j->src, j->dst, NULL, 15, e, sizeof(e)); }
    } else if (strcmp(j->kind, "wprev") == 0) ok = purr_widgets_render_preview(j->src, j->dst);
    else if (strcmp(j->kind, "local") == 0) ok = g_file_test(j->dst, G_FILE_TEST_IS_REGULAR);

    cairo_surface_t *s = ok ? load_img_file(j->dst, j->mw, j->mh) : NULL;
    g_mutex_lock(&g_st.lock);
    if (s) {
        g_hash_table_insert(g_st.surf_cache, g_strdup(j->dst), s);
        g_st.need_redraw = 1;
    } else {
        g_hash_table_remove(g_st.inflight, j->dst);
    }
    g_mutex_unlock(&g_st.lock);
    g_free(j);
}

static cairo_surface_t *get_cached_img(const char *path, const char *src, const char *kind, int mw, int mh) {
    if (!path || !path[0]) return NULL;
    g_mutex_lock(&g_st.lock);
    cairo_surface_t *s = (cairo_surface_t *)g_hash_table_lookup(g_st.surf_cache, path);
    if (s) { g_mutex_unlock(&g_st.lock); return s; }
    if (g_st.snapshot_mode) {
        g_mutex_unlock(&g_st.lock);
        bool ok = g_file_test(path, G_FILE_TEST_IS_REGULAR);
        if (!ok && src && src[0] && kind) {
            if (strcmp(kind, "vthumb") == 0) ok = purr_ensure_video_thumb(src, path);
            else if (strcmp(kind, "wprev") == 0) ok = purr_widgets_render_preview(src, path);
            else if (strcmp(kind, "dthumb") == 0) { char e[128]; ok = purr_http_get_file(src, path, NULL, 10, e, sizeof(e)); }
        }
        if (ok) {
            s = load_img_file(path, mw, mh);
            if (s) { g_mutex_lock(&g_st.lock); g_hash_table_insert(g_st.surf_cache, g_strdup(path), s); g_mutex_unlock(&g_st.lock); }
            return s;
        }
        return NULL;
    }
    /* Never decode large images synchronously on UI thread — queue on bounded thread pool! */
    if (!g_hash_table_contains(g_st.inflight, path)) {
        bool exists = g_file_test(path, G_FILE_TEST_IS_REGULAR);
        if (exists || (src && src[0] && kind)) {
            g_hash_table_insert(g_st.inflight, g_strdup(path), GINT_TO_POINTER(1));
            AssetJob *j = g_new0(AssetJob, 1);
            g_strlcpy(j->kind, exists ? "local" : kind, sizeof(j->kind));
            g_strlcpy(j->src, src ? src : "", sizeof(j->src));
            g_strlcpy(j->dst, path, sizeof(j->dst));
            j->mw = mw; j->mh = mh;
            if (g_st.asset_pool) g_thread_pool_push(g_st.asset_pool, j, NULL);
            else g_free(j);
        }
    }
    g_mutex_unlock(&g_st.lock);
    return NULL;
}

/* ---------------- Async Jobs ---------------- */
typedef struct { char media[1024], depth[1024], kind[16], title[128]; } ApplyArgs;
static gpointer apply_worker(gpointer d) {
    ApplyArgs *a = (ApplyArgs *)d;
    char err[256] = "";
    bool ok = purr_apply_item(&g_st.cfg, a->media, a->depth, a->kind, NULL, err, sizeof(err));
    g_mutex_lock(&g_st.lock);
    g_st.apply_ok_flag = ok ? 1 : 0;
    g_strlcpy(g_st.apply_err, err, sizeof(g_st.apply_err));
    g_st.apply_done_flag = 1;
    g_mutex_unlock(&g_st.lock);
    if (ok) {
        purr_library_promote(a->media);
        g_st.need_lib_refresh = 1;
        char m[180]; snprintf(m, sizeof(m), "Applied %s", a->title);
        post_toast(m);
    } else post_toast(err[0] ? err : "Apply failed");
    g_free(a);
    return NULL;
}

typedef struct { int src, page; guint gen; char query[256]; bool append; } DiscArgs;
/* Map UI tab index (0=Wallhaven, 1=MotionBGs) -> purr_sys source (0=Wallhaven, 1=MotionBGs) */
static int disc_sys_src(int ui_src) {
    return ui_src == 1 ? 1 : 0;
}

static gpointer disc_worker(gpointer d) {
    DiscArgs *a = (DiscArgs *)d;
    GPtrArray *res = g_ptr_array_new_with_free_func(g_free);
    char err[256] = "";
    purr_fetch_discover(&g_st.cfg, disc_sys_src(a->src), a->query, a->page, res, err, sizeof(err));
    g_mutex_lock(&g_st.lock);
    if (a->gen == g_st.disc_gen) {
        if (g_st.pending_disc) g_ptr_array_free(g_st.pending_disc, TRUE);
        g_st.pending_disc = res;
        g_st.pending_disc_append = a->append ? 1 : 0;
        g_strlcpy(g_st.pending_disc_status, err, sizeof(g_st.pending_disc_status));
        g_st.has_pending_disc = 1;
    } else {
        g_ptr_array_free(res, TRUE);
    }
    g_mutex_unlock(&g_st.lock);
    g_free(a);
    return NULL;
}

static void start_disc_fetch(bool append) {
    g_st.disc_gen++;
    g_st.disc_fetching = true;
    g_st.disc_page = append ? (g_st.disc_page + 1) : 1;
    g_strlcpy(g_st.disc_status, "Loading…", sizeof(g_st.disc_status));
    DiscArgs *a = g_new0(DiscArgs, 1);
    a->src = g_st.disc_src;
    a->page = g_st.disc_page;
    a->gen = g_st.disc_gen;
    a->append = append;
    g_strlcpy(a->query, g_st.search_buf, sizeof(a->query));
    if (!append && a->query[0]) purr_taste_record(a->query, a->src, 2.5);
    g_thread_unref(g_thread_new("disc", disc_worker, a));
}

static void on_dl_progress(double dl_now, double dl_total, void *ud) {
    (void)ud;
    g_mutex_lock(&g_st.lock);
    g_st.dl_now_mb = dl_now / (1024.0 * 1024.0);
    g_st.dl_total_mb = dl_total > 0 ? (dl_total / (1024.0 * 1024.0)) : 0.0;
    if (dl_total > 0) {
        int pct = (int)((dl_now * 100.0) / dl_total + 0.5);
        g_st.dl_pct = pct < 0 ? 0 : (pct > 100 ? 100 : pct);
    } else {
        g_st.dl_pct = -1;
    }
    g_st.need_redraw = 1;
    g_mutex_unlock(&g_st.lock);
}

static bool is_item_in_library(const char *filename) {
    if (!filename || !filename[0]) return false;
    char *p = g_build_filename(g_st.cfg.wallpaper_dir, filename, NULL);
    bool exists = g_file_test(p, G_FILE_TEST_IS_REGULAR);
    g_free(p);
    return exists;
}

typedef struct { PurrDiscoverItem it; bool is_try; } DlJob;

/* Helper: apply user-selected MotionBGs 4K/HD quality to a copied discover item */
static void apply_mb_quality(PurrDiscoverItem *it) {
    if (!it || strncmp(it->id, "mb-", 3) != 0) return;
    const char *id_num = it->id + 3;
    const char *want = (g_st.mb_quality == 1) ? "hd" : "4k";
    const char *alt  = (g_st.mb_quality == 1) ? "4k" : "hd";
    snprintf(it->download_url, sizeof(it->download_url), "https://motionbgs.com/dl/%s/%s", want, id_num);
    snprintf(it->fallback_url, sizeof(it->fallback_url), "https://motionbgs.com/dl/%s/%s", alt, id_num);
}

static gpointer dl_worker(gpointer d) {
    DlJob *dj = (DlJob *)d;
    PurrDiscoverItem *it = &dj->it;
    char dst[1024];
    if (dj->is_try) {
#ifdef _WIN32
        snprintf(dst, sizeof(dst), "%s\\purrallax-try-%s.%s",
                 g_getenv("TEMP") ? g_getenv("TEMP") : ".", it->id, it->is_video ? "mp4" : "jpg");
#else
        snprintf(dst, sizeof(dst), "/tmp/purrallax-try-%s.%s", it->id, it->is_video ? "mp4" : "jpg");
#endif
    } else {
        snprintf(dst, sizeof(dst), "%s/%s", g_st.cfg.wallpaper_dir, it->filename);
    }
    g_mutex_lock(&g_st.lock);
    g_st.dl_active = true;
    g_st.dl_is_try = dj->is_try;
    g_strlcpy(g_st.dl_id, it->id, sizeof(g_st.dl_id));
    g_strlcpy(g_st.dl_title, it->title, sizeof(g_st.dl_title));
    g_st.dl_pct = 0;
    g_st.dl_now_mb = 0.0;
    g_st.dl_total_mb = 0.0;
    g_st.need_redraw = 1;
    g_mutex_unlock(&g_st.lock);

    char err[256] = "";
    bool ok = false;
    if (dj->is_try && is_item_in_library(it->filename)) {
        snprintf(dst, sizeof(dst), "%s/%s", g_st.cfg.wallpaper_dir, it->filename);
        ok = true;
    } else {
        ok = purr_http_get_file_progress(it->download_url, dst, dj->is_try ? NULL : it->sha256,
                                         180, on_dl_progress, NULL, err, sizeof(err));
        if (!ok && it->fallback_url[0]) {
            err[0] = '\0';
            ok = purr_http_get_file_progress(it->fallback_url, dst, NULL, 180, on_dl_progress, NULL, err, sizeof(err));
        }
    }

    if (ok && dj->is_try) {
        char prev_m[1024], prev_d[1024], prev_k[32];
        g_mutex_lock(&g_st.lock);
        if (!g_st.try_active) {
            g_strlcpy(prev_m, g_st.cfg.last_media, sizeof(prev_m));
            g_strlcpy(prev_d, g_st.cfg.last_depth, sizeof(prev_d));
            g_strlcpy(prev_k, g_st.cfg.last_kind, sizeof(prev_k));
        } else {
            g_strlcpy(prev_m, g_st.try_prev_media, sizeof(prev_m));
            g_strlcpy(prev_d, g_st.try_prev_depth, sizeof(prev_d));
            g_strlcpy(prev_k, g_st.try_prev_kind, sizeof(prev_k));
        }
        g_mutex_unlock(&g_st.lock);

        const char *kind = it->is_video ? "video" : "static";
        bool aok = purr_apply_item(&g_st.cfg, dst, "", kind, NULL, err, sizeof(err));
        if (aok) {
            g_mutex_lock(&g_st.lock);
            g_st.try_active = true;
            g_st.try_is_remote = (strstr(dst, "purrallax-try-") != NULL);
            g_strlcpy(g_st.try_title, it->title, sizeof(g_st.try_title));
            g_strlcpy(g_st.try_tmp_path, dst, sizeof(g_st.try_tmp_path));
            g_strlcpy(g_st.try_filename, it->filename, sizeof(g_st.try_filename));
            g_strlcpy(g_st.try_kind, kind, sizeof(g_st.try_kind));
            g_strlcpy(g_st.try_prev_media, prev_m, sizeof(g_st.try_prev_media));
            g_strlcpy(g_st.try_prev_depth, prev_d, sizeof(g_st.try_prev_depth));
            g_strlcpy(g_st.try_prev_kind, prev_k, sizeof(g_st.try_prev_kind));
            g_mutex_unlock(&g_st.lock);
            post_toast("Trying on desktop — Keep or Revert");
        } else {
            post_toast(err[0] ? err : "Preview failed");
        }
    } else if (ok) {
        g_st.need_lib_refresh = 1;
        char m[200]; snprintf(m, sizeof(m), "Downloaded %s", it->title);
        post_toast(m);
    } else {
        post_toast(err[0] ? err : "Download failed");
    }

    g_mutex_lock(&g_st.lock);
    g_st.dl_active = false;
    g_st.dl_id[0] = '\0';
    g_st.dl_pct = 0;
    g_st.need_redraw = 1;
    g_mutex_unlock(&g_st.lock);
    g_free(dj);
    return NULL;
}

typedef struct { char prev_m[1024], prev_d[1024], prev_k[32], tmp[1024]; bool is_remote; } RevertJob;
static gpointer try_revert_worker(gpointer d) {
    RevertJob *rj = (RevertJob *)d;
    char err[256] = "";
    if (rj->prev_m[0] && g_file_test(rj->prev_m, G_FILE_TEST_IS_REGULAR)) {
        purr_apply_item(&g_st.cfg, rj->prev_m, rj->prev_d, rj->prev_k[0] ? rj->prev_k : "video", NULL, err, sizeof(err));
    } else {
        purr_ipc_broadcast("pause", NULL, 0);
        g_st.cfg.last_media[0] = '\0';
        purr_cfg_save(&g_st.cfg);
    }
    if (rj->is_remote && rj->tmp[0]) unlink(rj->tmp);
    post_toast("Reverted wallpaper");
    g_free(rj);
    return NULL;
}

static void start_try_local(const PurrLibItem *it) {
    if (!it) return;
    g_mutex_lock(&g_st.lock);
    if (!g_st.try_active) {
        g_strlcpy(g_st.try_prev_media, g_st.cfg.last_media, sizeof(g_st.try_prev_media));
        g_strlcpy(g_st.try_prev_depth, g_st.cfg.last_depth, sizeof(g_st.try_prev_depth));
        g_strlcpy(g_st.try_prev_kind, g_st.cfg.last_kind, sizeof(g_st.try_prev_kind));
    }
    g_st.try_active = true;
    g_st.try_is_remote = false;
    g_strlcpy(g_st.try_title, it->title, sizeof(g_st.try_title));
    g_strlcpy(g_st.try_tmp_path, it->media, sizeof(g_st.try_tmp_path));
    g_strlcpy(g_st.try_kind, it->kind, sizeof(g_st.try_kind));
    g_mutex_unlock(&g_st.lock);

    ApplyArgs *a = g_new0(ApplyArgs, 1);
    g_strlcpy(a->media, it->media, sizeof(a->media));
    g_strlcpy(a->depth, it->depth, sizeof(a->depth));
    g_strlcpy(a->kind, it->kind, sizeof(a->kind));
    g_strlcpy(a->title, it->title, sizeof(a->title));
    g_st.applying = true;
    g_thread_unref(g_thread_new("try_loc", apply_worker, a));
}

static gpointer wcomm_worker(gpointer d) {
    (void)d;
    GPtrArray *res = g_ptr_array_new_with_free_func(g_free);
    char err[256] = "";
    purr_widgets_fetch_comm(res, err, sizeof(err));
    g_mutex_lock(&g_st.lock);
    if (g_st.pending_wcomm) g_ptr_array_free(g_st.pending_wcomm, TRUE);
    g_st.pending_wcomm = res;
    g_st.has_pending_wcomm = 1;
    g_mutex_unlock(&g_st.lock);
    return NULL;
}

static gpointer wcomm_inst_worker(gpointer d) {
    PurrCommWidget *cw = (PurrCommWidget *)d;
    char err[256] = "";
    if (purr_widgets_install_comm(cw, err, sizeof(err))) {
        g_st.need_w_refresh = 1;
        post_toast("Installed community widget");
    } else post_toast(err[0] ? err : "Install failed");
    g_mutex_lock(&g_st.lock);
    g_st.w_comm_inst_done = 1;
    g_mutex_unlock(&g_st.lock);
    g_free(cw);
    return NULL;
}

/* Native SDL3 file/folder dialogs */
static void SDLCALL on_add_file_cb(void *ud, const char *const *filelist, int filter) {
    (void)ud; (void)filter;
    if (filelist && filelist[0]) {
        g_mutex_lock(&g_st.lock);
        g_strlcpy(g_st.pending_file_add, filelist[0], sizeof(g_st.pending_file_add));
        g_st.has_pending_add = 1;
        g_mutex_unlock(&g_st.lock);
    }
}
static void SDLCALL on_rmskin_cb(void *ud, const char *const *filelist, int filter) {
    (void)ud; (void)filter;
    if (filelist && filelist[0]) {
        g_mutex_lock(&g_st.lock);
        g_strlcpy(g_st.pending_rmskin, filelist[0], sizeof(g_st.pending_rmskin));
        g_st.has_pending_rmskin = 1;
        g_mutex_unlock(&g_st.lock);
    }
}
static void SDLCALL on_folder_cb(void *ud, const char *const *filelist, int filter) {
    (void)ud; (void)filter;
    if (filelist && filelist[0]) {
        g_mutex_lock(&g_st.lock);
        g_strlcpy(g_st.pending_folder, filelist[0], sizeof(g_st.pending_folder));
        g_st.has_pending_folder = 1;
        g_mutex_unlock(&g_st.lock);
    }
}

static gpointer rmskin_import_worker(gpointer d) {
    char *p = (char *)d;
    bool ok = purr_widgets_import_rmskin(p);
    g_free(p);
    g_mutex_lock(&g_st.lock);
    g_st.w_comm_installing = false;
    if (ok) g_st.need_w_refresh = 1;
    g_st.need_redraw = 1;
    g_mutex_unlock(&g_st.lock);
    post_toast(ok ? "Imported .rmskin widgets" : "Failed to unpack .rmskin");
    return NULL;
}

static bool pump_pending(void) {
    bool dirty = false;
    if (g_st.need_redraw) { g_st.need_redraw = 0; dirty = true; }
    if (g_st.has_pending_toast) {
        g_mutex_lock(&g_st.lock);
        set_toast(g_st.pending_toast);
        g_st.has_pending_toast = 0;
        g_mutex_unlock(&g_st.lock);
        dirty = true;
    }
    if (g_st.apply_done_flag) {
        g_mutex_lock(&g_st.lock);
        g_st.applying = false;
        if (g_st.apply_ok_flag) g_st.paused = false;
        g_st.apply_done_flag = 0;
        g_mutex_unlock(&g_st.lock);
        dirty = true;
    }
    if (g_st.need_lib_refresh) {
        g_st.need_lib_refresh = 0;
        char prev_sel_media[1024] = "";
        if (g_st.lib_sel >= 0 && g_st.lib_sel < (int)g_st.lib_items->len)
            g_strlcpy(prev_sel_media, ((PurrLibItem *)g_st.lib_items->pdata[g_st.lib_sel])->media, sizeof(prev_sel_media));
        purr_scan_library(&g_st.cfg, g_st.lib_items);
        if (prev_sel_media[0]) {
            g_st.lib_sel = 0;
            for (guint i = 0; i < g_st.lib_items->len; i++) {
                if (strcmp(((PurrLibItem *)g_st.lib_items->pdata[i])->media, prev_sel_media) == 0) {
                    g_st.lib_sel = (int)i;
                    break;
                }
            }
        } else {
            g_st.lib_sel = g_st.lib_items->len > 0 ? 0 : -1;
        }
        dirty = true;
    }
    if (g_st.need_w_refresh) {
        g_st.need_w_refresh = 0;
        purr_widgets_load(g_st.w_rows, &g_st.w_edit);
        dirty = true;
    }
    if (g_st.has_pending_disc) {
        g_mutex_lock(&g_st.lock);
        GPtrArray *res = g_st.pending_disc;
        g_st.pending_disc = NULL;
        bool app = g_st.pending_disc_append != 0;
        char err[128]; g_strlcpy(err, g_st.pending_disc_status, sizeof(err));
        g_st.has_pending_disc = 0;
        g_st.disc_fetching = false;
        g_mutex_unlock(&g_st.lock);
        if (res) {
            if (!app) g_ptr_array_set_size(g_st.disc_items, 0);
            for (guint i = 0; i < res->len; i++) {
                g_ptr_array_add(g_st.disc_items, res->pdata[i]);
                res->pdata[i] = NULL;
            }
            if (!app) purr_taste_rank_discover(g_st.disc_items, g_st.disc_src);
            if (err[0] && res->len == 0) g_strlcpy(g_st.disc_status, err, sizeof(g_st.disc_status));
            else snprintf(g_st.disc_status, sizeof(g_st.disc_status), "%u wallpapers", g_st.disc_items->len);
            g_ptr_array_free(res, TRUE);
        }
        dirty = true;
    }
    if (g_st.has_pending_wcomm) {
        g_mutex_lock(&g_st.lock);
        GPtrArray *res = g_st.pending_wcomm;
        g_st.pending_wcomm = NULL;
        g_st.has_pending_wcomm = 0;
        g_st.w_comm_fetching = false;
        g_mutex_unlock(&g_st.lock);
        if (res) {
            g_ptr_array_free(g_st.w_comm_items, TRUE);
            g_st.w_comm_items = res;
            if (g_st.wc_sel < 0 && g_st.w_comm_items->len > 0) g_st.wc_sel = 0;
        }
        dirty = true;
    }
    if (g_st.w_comm_inst_done) {
        g_mutex_lock(&g_st.lock);
        g_st.w_comm_inst_done = 0;
        g_st.w_comm_installing = false;
        g_st.w_comm_inst_id[0] = '\0';
        g_mutex_unlock(&g_st.lock);
        dirty = true;
    }
    if (g_st.has_pending_add) {
        char p[1024];
        g_mutex_lock(&g_st.lock);
        g_strlcpy(p, g_st.pending_file_add, sizeof(p));
        g_st.has_pending_add = 0;
        g_mutex_unlock(&g_st.lock);
        char *bn = g_path_get_basename(p);
        char *dst = g_build_filename(g_st.cfg.wallpaper_dir, bn, NULL);
        char *av[] = { "cp", "-n", p, dst, NULL };
        g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
        g_free(dst); g_free(bn);
        purr_scan_library(&g_st.cfg, g_st.lib_items);
        set_toast("Added wallpaper to library");
        dirty = true;
    }
    if (g_st.has_pending_rmskin) {
        char *p = g_strdup(g_st.pending_rmskin);
        g_mutex_lock(&g_st.lock);
        g_st.has_pending_rmskin = 0;
        g_st.w_comm_installing = true;
        g_mutex_unlock(&g_st.lock);
        g_thread_unref(g_thread_new("rmskin_imp", rmskin_import_worker, p));
        set_toast("Importing .rmskin widgets...");
        dirty = true;
    }
    if (g_st.has_pending_folder) {
        g_mutex_lock(&g_st.lock);
        g_strlcpy(g_st.cfg.wallpaper_dir, g_st.pending_folder, sizeof(g_st.cfg.wallpaper_dir));
        g_st.has_pending_folder = 0;
        g_mutex_unlock(&g_st.lock);
        purr_cfg_save(&g_st.cfg);
        purr_scan_library(&g_st.cfg, g_st.lib_items);
        set_toast("Updated wallpaper folder");
        dirty = true;
    }
    return dirty;
}

/* ---------------- Cairo / Pango Renderer ---------------- */
static void set_font(PangoLayout *l, uint16_t fid, uint16_t fsz) {
    char d[72];
    const char *wt = (fid == 1) ? "Medium" : (fid == 2 ? "SemiBold" : "Normal");
    snprintf(d, sizeof(d), "Adwaita Sans,Inter %s %upx", wt, fsz);
    PangoFontDescription *fd = pango_font_description_from_string(d);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
}

static Clay_Dimensions measure_text(Clay_StringSlice text, Clay_TextElementConfig *cfg, void *ud) {
    (void)ud;
    set_font(g_st.measure_layout, cfg->fontId, cfg->fontSize);
    pango_layout_set_width(g_st.measure_layout, -1);
    pango_layout_set_text(g_st.measure_layout, text.chars, text.length);
    int w = 0, h = 0;
    pango_layout_get_pixel_size(g_st.measure_layout, &w, &h);
    return (Clay_Dimensions){ (float)w + 1.0f, (float)h };
}

static void rrect(cairo_t *cr, double x, double y, double w, double h, Clay_CornerRadius r) {
    double m = fmin(w, h) * 0.5;
    double tl = fmin(r.topLeft, m), tr = fmin(r.topRight, m), br = fmin(r.bottomRight, m), bl = fmin(r.bottomLeft, m);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - tr, y + tr, tr, -M_PI / 2, 0);
    cairo_arc(cr, x + w - br, y + h - br, br, 0, M_PI / 2);
    cairo_arc(cr, x + bl, y + h - bl, bl, M_PI / 2, M_PI);
    cairo_arc(cr, x + tl, y + tl, tl, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

/* Exact 3-layer staggered parallax logo mark (matches PurrallaxLogoLoader in GTK4 & D2D) */
static void draw_logo_mark(cairo_t *cr, double cx, double cy, double size, float phase, double alpha) {
    double s = size / 512.0;
    for (int i = 0; i < 3; i++) {
        cairo_surface_t *pl = g_st.logo_planes[i];
        if (!pl) continue;
        int pw = cairo_image_surface_get_width(pl), ph = cairo_image_surface_get_height(pl);
        double sc = size / fmax(pw, ph);
        double dy = sin(phase - LOGO_PLANES[i].lag) * 24.0 * s;
        cairo_save(cr);
        cairo_translate(cr, cx - pw * sc * 0.5, cy - ph * sc * 0.5 + dy);
        cairo_scale(cr, sc, sc);
        cairo_set_source_surface(cr, pl, 0, 0);
        cairo_paint_with_alpha(cr, alpha);
        cairo_restore(cr);
    }
}

static void render_clay(cairo_t *cr, Clay_RenderCommandArray cmds) {
    g_st.prev_dst_valid = false;
    PangoLayout *txt_layout = pango_cairo_create_layout(cr);
    cairo_set_source_rgba(cr, C_BG.r / 255.0, C_BG.g / 255.0, C_BG.b / 255.0, 1.0);
    cairo_paint(cr);
    for (int32_t i = 0; i < cmds.length; i++) {
        Clay_RenderCommand *cmd = Clay_RenderCommandArray_Get(&cmds, i);
        Clay_BoundingBox bb = cmd->boundingBox;
        switch (cmd->commandType) {
            case CLAY_RENDER_COMMAND_TYPE_RECTANGLE: {
                Clay_RectangleRenderData *rd = &cmd->renderData.rectangle;
                cairo_set_source_rgba(cr, rd->backgroundColor.r / 255.0, rd->backgroundColor.g / 255.0,
                                      rd->backgroundColor.b / 255.0, rd->backgroundColor.a / 255.0);
                rrect(cr, bb.x, bb.y, bb.width, bb.height, rd->cornerRadius);
                cairo_fill(cr);
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_BORDER: {
                Clay_BorderRenderData *bd = &cmd->renderData.border;
                cairo_set_source_rgba(cr, bd->color.r / 255.0, bd->color.g / 255.0, bd->color.b / 255.0, bd->color.a / 255.0);
                if (bd->width.top > 0 && bd->width.bottom > 0 && bd->width.left > 0 && bd->width.right > 0) {
                    cairo_set_line_width(cr, bd->width.top);
                    double ins = bd->width.top * 0.5;
                    rrect(cr, bb.x + ins, bb.y + ins, bb.width - ins * 2, bb.height - ins * 2, bd->cornerRadius);
                    cairo_stroke(cr);
                } else {
                    if (bd->width.left > 0)   { cairo_rectangle(cr, bb.x, bb.y, bd->width.left, bb.height); cairo_fill(cr); }
                    if (bd->width.right > 0)  { cairo_rectangle(cr, bb.x + bb.width - bd->width.right, bb.y, bd->width.right, bb.height); cairo_fill(cr); }
                    if (bd->width.top > 0)    { cairo_rectangle(cr, bb.x, bb.y, bb.width, bd->width.top); cairo_fill(cr); }
                    if (bd->width.bottom > 0) { cairo_rectangle(cr, bb.x, bb.y + bb.height - bd->width.bottom, bb.width, bd->width.bottom); cairo_fill(cr); }
                }
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_IMAGE: {
                Clay_ImageRenderData *id = &cmd->renderData.image;
                if (cmd->userData == UD_LOGO_SPIN) {
                    draw_logo_mark(cr, bb.x + bb.width * 0.5, bb.y + bb.height * 0.5, fmin(bb.width, bb.height), g_st.anim_phase, 1.0);
                    break;
                }
                if (cmd->userData == UD_SPINNER || cmd->userData == UD_SPINNER_DIM) {
                    bool dim = (cmd->userData == UD_SPINNER_DIM);
                    draw_logo_mark(cr, bb.x + bb.width * 0.5, bb.y + bb.height * 0.5,
                                   fmin(bb.width, bb.height), g_st.anim_phase, dim ? 0.52 : 1.0);
                    break;
                }
                if (cmd->userData == UD_PREV_VIDEO && !g_st.snapshot_mode) {
                    /* Record destination rect; main loop composites GPU SDL_Texture directly over UI texture */
                    g_st.prev_dst = (SDL_FRect){ bb.x, bb.y, bb.width, bb.height };
                    g_st.prev_dst_valid = true;
                    break;
                }
                cairo_surface_t *img = (cairo_surface_t *)id->imageData;
                if (!img) break;
                int iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img);
                if (iw > 0 && ih > 0) {
                    bool contain = (cmd->userData == UD_CONTAIN);
                    cairo_save(cr);
                    rrect(cr, bb.x, bb.y, bb.width, bb.height, id->cornerRadius);
                    cairo_clip(cr);
                    double sx = bb.width / iw, sy = bb.height / ih;
                    double sc = contain ? fmin(sx, sy) : fmax(sx, sy);
                    cairo_translate(cr, bb.x + (bb.width - iw * sc) * 0.5, bb.y + (bb.height - ih * sc) * 0.5);
                    cairo_scale(cr, sc, sc);
                    cairo_set_source_surface(cr, img, 0, 0);
                    cairo_paint(cr);
                    cairo_restore(cr);
                }
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_TEXT: {
                Clay_TextRenderData *td = &cmd->renderData.text;
                set_font(txt_layout, td->fontId, td->fontSize);
                pango_layout_set_text(txt_layout, td->stringContents.chars, td->stringContents.length);
                cairo_set_source_rgba(cr, td->textColor.r / 255.0, td->textColor.g / 255.0,
                                      td->textColor.b / 255.0, td->textColor.a / 255.0);
                cairo_move_to(cr, bb.x, bb.y);
                pango_cairo_show_layout(cr, txt_layout);
                break;
            }
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START:
                cairo_save(cr);
                cairo_rectangle(cr, bb.x, bb.y, bb.width, bb.height);
                cairo_clip(cr);
                break;
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:
                cairo_restore(cr);
                break;
            default:
                break;
        }
    }

    /* Exact Splash Overlay — matches orig_splash.png (no squircle, no spinner ring) */
    if (!g_st.splash_done && g_st.splash_alpha > 0.01f) {
        double a = g_st.splash_alpha;
        cairo_save(cr);
        cairo_set_source_rgba(cr, 19.0 / 255, 19.0 / 255, 21.0 / 255, a);
        cairo_rectangle(cr, 0, 0, g_st.win_w, g_st.win_h);
        cairo_fill(cr);

        double cx = g_st.win_w * 0.5, cy = g_st.win_h * 0.5 - 16.0;
        draw_logo_mark(cr, cx, cy, 72.0, g_st.anim_phase, a);

        set_font(txt_layout, 0, 16);
        pango_layout_set_text(txt_layout, "Purrallax", -1);
        int tw = 0, th = 0; pango_layout_get_pixel_size(txt_layout, &tw, &th);
        cairo_set_source_rgba(cr, 229.0 / 255, 225.0 / 255, 228.0 / 255, a);
        cairo_move_to(cr, cx - tw * 0.5, cy + 44.0);
        pango_cairo_show_layout(cr, txt_layout);

        cairo_restore(cr);
    }
    g_object_unref(txt_layout);
}

/* ---------------- Reusable Controls ---------------- */
static void trunc_str(const char *in, char *out, size_t sz, size_t max_chars) {
    if (!in || sz == 0) { if (sz) out[0] = '\0'; return; }
    if (!g_utf8_validate(in, -1, NULL)) {
        char *clean = g_utf8_make_valid(in, -1);
        trunc_str(clean, out, sz, max_chars);
        g_free(clean);
        return;
    }
    glong nchars = g_utf8_strlen(in, -1);
    if ((size_t)nchars <= max_chars || max_chars < 4) {
        g_strlcpy(out, in, sz);
        return;
    }
    const char *end = g_utf8_offset_to_pointer(in, (glong)(max_chars - 1));
    size_t cp = (size_t)(end - in);
    if (cp > sz - 4) {
        cp = sz - 4;
        while (cp > 0 && ((unsigned char)in[cp] & 0xC0) == 0x80) cp--;
    }
    memcpy(out, in, cp);
    memcpy(out + cp, "…", 4);
}

static bool toggle_switch(bool *val, int idx, bool enabled) {
    bool changed = false;
    Clay_Color bg = (*val && enabled) ? C_TEXT : C_SW_OFF;
    CLAY(CLAY_IDI("TP", idx), {
        .layout = {
            .sizing = { CLAY_SIZING_FIXED(36), CLAY_SIZING_FIXED(20) },
            .padding = { 3, 3, 3, 3 },
            .childAlignment = { (*val && enabled) ? CLAY_ALIGN_X_RIGHT : CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
        },
        .backgroundColor = bg,
        .cornerRadius = CLAY_CORNER_RADIUS(10),
    }) {
        if (enabled && Clay_Hovered() && g_st.m_clicked) { *val = !(*val); changed = true; }
        CLAY(CLAY_IDI("TK", idx), {
            .layout = { .sizing = { CLAY_SIZING_FIXED(14), CLAY_SIZING_FIXED(14) } },
            .backgroundColor = (*val && enabled) ? C_DARK_TXT : (enabled ? C_WHITE : C_MUTED),
            .cornerRadius = CLAY_CORNER_RADIUS(7),
        }) {}
    }
    return changed;
}

static bool toggle_row_pad(const char *label, bool *val, int idx, bool enabled, bool last, uint16_t pad_x, uint16_t h) {
    bool changed = false;
    CLAY(CLAY_IDI("TR", idx), {
        .layout = {
            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(h) },
            .padding = { pad_x, pad_x, 0, 0 },
            .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
        },
        .border = { .color = C_BORDER, .width = { .bottom = last ? 0 : 1 } },
    }) {
        if (enabled && Clay_Hovered() && g_st.m_clicked) { *val = !(*val); changed = true; }
        CLAY_TEXT(cs(label), { .fontId = 0, .fontSize = 13, .textColor = enabled ? C_TEXT : C_MUTED });
        CLAY(CLAY_IDI("TS", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        Clay_Color bg = (*val && enabled) ? C_TEXT : C_SW_OFF;
        CLAY(CLAY_IDI("TPI", idx), {
            .layout = {
                .sizing = { CLAY_SIZING_FIXED(36), CLAY_SIZING_FIXED(20) },
                .padding = { 3, 3, 3, 3 },
                .childAlignment = { (*val && enabled) ? CLAY_ALIGN_X_RIGHT : CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = bg,
            .cornerRadius = CLAY_CORNER_RADIUS(10),
        }) {
            CLAY(CLAY_IDI("TKI", idx), {
                .layout = { .sizing = { CLAY_SIZING_FIXED(14), CLAY_SIZING_FIXED(14) } },
                .backgroundColor = (*val && enabled) ? C_DARK_TXT : (enabled ? C_WHITE : C_MUTED),
                .cornerRadius = CLAY_CORNER_RADIUS(7),
            }) {}
        }
    }
    return changed;
}

static bool slider_ctrl(const char *label, int *val, int min_v, int max_v, const char *unit, int idx, bool center_val) {
    bool changed = false;
    Clay_String vstr = cf("%d%s", *val, unit ? unit : "");
    Clay_ElementId sid = CLAY_IDI("SL", idx);
    CLAY(CLAY_IDI("SW", idx), {
        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 },
    }) {
        if (center_val) {
            CLAY_TEXT(cs(label), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            CLAY(CLAY_IDI("SCV", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } } }) {
                CLAY_TEXT(vstr, { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            }
        } else {
            CLAY(CLAY_IDI("ST", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } } }) {
                CLAY_TEXT(cs(label), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                CLAY(CLAY_IDI("SS", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                CLAY_TEXT(vstr, { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            }
        }
        CLAY(sid, { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(14) }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
            Clay_ElementData ed = Clay_GetElementData(sid);
            if (ed.found && g_st.m_down && !g_st.confirm_remove && !g_st.confirm_remove_widget && g_st.splash_done &&
                g_st.mx >= ed.boundingBox.x && g_st.mx <= ed.boundingBox.x + ed.boundingBox.width &&
                g_st.my >= ed.boundingBox.y - 5 && g_st.my <= ed.boundingBox.y + ed.boundingBox.height + 5) {
                float t = (g_st.mx - ed.boundingBox.x) / ed.boundingBox.width;
                t = fmaxf(0.0f, fminf(1.0f, t));
                int nv = min_v + (int)(t * (float)(max_v - min_v) + 0.5f);
                if (nv != *val) { *val = nv; changed = true; }
            }
            float pct = (float)(*val - min_v) / (float)(max_v - min_v);
            CLAY(CLAY_IDI("SK", idx), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(2) }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = C_MON_BD,
                .cornerRadius = CLAY_CORNER_RADIUS(1),
            }) {
                CLAY(CLAY_IDI("SF", idx), {
                    .layout = { .sizing = { CLAY_SIZING_PERCENT(pct), CLAY_SIZING_FIXED(2) } },
                    .backgroundColor = C_TEXT,
                    .cornerRadius = CLAY_CORNER_RADIUS(1),
                }) {}
                CLAY(CLAY_IDI("SH", idx), {
                    .layout = { .sizing = { CLAY_SIZING_FIXED(12), CLAY_SIZING_FIXED(12) } },
                    .backgroundColor = C_WHITE,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) {}
            }
        }
    }
    return changed;
}

static bool seg_inline(const char **opts, int cnt, const char *active, int *out_clicked, int id_base, bool full_w) {
    bool hit = false;
    CLAY(CLAY_IDI("SG", id_base), {
        .layout = {
            .sizing = { full_w ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0) },
            .padding = { 2, 2, 2, 2 },
            .childGap = 2,
        },
        .backgroundColor = C_BG,
        .cornerRadius = CLAY_CORNER_RADIUS(6),
        .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
    }) {
        for (int i = 0; i < cnt; i++) {
            bool a = active && strcmp(active, opts[i]) == 0;
            CLAY(CLAY_IDI("SGB", id_base * 10 + i), {
                .layout = {
                    .sizing = { full_w ? CLAY_SIZING_GROW(0) : CLAY_SIZING_FIT(0), CLAY_SIZING_FIXED(26) },
                    .padding = { 12, 12, 0, 0 },
                    .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER },
                },
                .backgroundColor = a ? C_ACTIVE : C_CLEAR,
                .cornerRadius = CLAY_CORNER_RADIUS(4),
            }) {
                if (Clay_Hovered() && g_st.m_clicked) { hit = true; *out_clicked = i; }
                CLAY_TEXT(cs(opts[i]), { .fontId = 0, .fontSize = 12, .textColor = a ? C_WHITE : C_MUTED });
            }
        }
    }
    return hit;
}

static bool seg_row(const char *label, const char **opts, int cnt, const char *active, int *out_clicked, int id_base, bool last) {
    bool hit = false;
    CLAY(CLAY_IDI("SGR", id_base), {
        .layout = {
            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(48) },
            .padding = { 16, 16, 0, 0 },
            .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
        },
        .border = { .color = C_BORDER, .width = { .bottom = last ? 0 : 1 } },
    }) {
        CLAY_TEXT(cs(label), { .fontId = 0, .fontSize = 13, .textColor = C_TEXT });
        CLAY(CLAY_IDI("SGS", id_base), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        hit = seg_inline(opts, cnt, active, out_clicked, id_base, false);
    }
    return hit;
}

/* ---------------- Top-Right Minimal Window Controls (floating overlay) ---------------- */
static void build_window_controls_floating(void) {
    CLAY(CLAY_ID("WinCtrlFloat"), {
        .floating = {
            .attachTo = CLAY_ATTACH_TO_ROOT,
            .attachPoints = { CLAY_ATTACH_POINT_RIGHT_TOP, CLAY_ATTACH_POINT_RIGHT_TOP },
            .offset = { -10, 8 },
            .zIndex = 20,
        },
        .layout = {
            .padding = { 0, 0, 0, 0 },
            .childGap = 2,
            .childAlignment = { CLAY_ALIGN_X_RIGHT, CLAY_ALIGN_Y_CENTER },
        },
    }) {
        int bicos[3] = { ICO_WIN_MIN, ICO_WIN_MAX, ICO_WIN_CLOSE };
        for (int i = 0; i < 3; i++) {
            bool is_close = (i == 2);
            bool hov = false;
            CLAY(CLAY_IDI("WinB", i), {
                .layout = {
                    .sizing = { CLAY_SIZING_FIXED(30), CLAY_SIZING_FIXED(24) },
                    .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER },
                },
                .backgroundColor = Clay_Hovered() ? (is_close ? (Clay_Color){ 196, 43, 28, 225 } : (Clay_Color){ 255, 255, 255, 18 }) : C_CLEAR,
                .cornerRadius = CLAY_CORNER_RADIUS(5),
            }) {
                hov = Clay_Hovered();
                if (hov && g_st.m_clicked && g_st.sdl_win) {
                    g_st.m_clicked = false; /* consume immediately so WM_SIZE live-resize never replays! */
                    if (i == 0) SDL_MinimizeWindow(g_st.sdl_win);
                    else if (i == 1) {
                        if (g_st.maximized) { SDL_RestoreWindow(g_st.sdl_win); g_st.maximized = false; }
                        else { SDL_MaximizeWindow(g_st.sdl_win); g_st.maximized = true; }
                    } else g_st.running = false;
                }
                cairo_surface_t *ic = hov ? g_st.icons_hi[bicos[i]] : g_st.icons_dim[bicos[i]];
                if (ic) {
                    CLAY(CLAY_IDI("WinBI", i), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(10) } },
                        .image = { .imageData = ic },
                    }) {}
                }
            }
        }
    }
}

/* ---------------- Library Page (exact orig_library.png) ---------------- */
static bool is_item_applied(const PurrLibItem *it) {
    if (!it) return false;
    if (g_st.cfg.display_connector[0]) {
        const PurrDisplayAssign *a = (const PurrDisplayAssign *)g_hash_table_lookup(
            g_st.cfg.display_assignments, g_st.cfg.display_connector);
        return a && strcmp(a->media, it->media) == 0;
    }
    return strcmp(g_st.cfg.last_media, it->media) == 0;
}

static void build_library_center(void) {
    CLAY(CLAY_ID("LHdr"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
        CLAY_TEXT(CLAY_STRING("Library"), { .fontId = 0, .fontSize = 20, .textColor = C_TEXT });
        CLAY(CLAY_ID("LHSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        CLAY_TEXT(cf("%u items", g_st.lib_items->len), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
    }
    CLAY(CLAY_ID("LScroll"), {
        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .childGap = 18 },
        .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
    }) {
        if (g_st.lib_items->len == 0) {
            CLAY_TEXT(CLAY_STRING("No wallpapers yet. Click Add or browse Community."), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
        } else {
            float avail = fmaxf(200.0f, (float)(g_st.win_w - 216 - 300 - 56));
            int cols = (avail < 480.0f) ? 2 : 3;
            int rows = ((int)g_st.lib_items->len + cols - 1) / cols;
            float cw = fmaxf(120.0f, floorf((avail - (float)(cols - 1) * 14.0f) / (float)cols));
            float ch = floorf(cw * 0.59f);
            size_t max_tchars = (size_t)fmaxf(14.0f, floorf(cw / 8.5f));
            for (int r = 0; r < rows; r++) {
                CLAY(CLAY_IDI("LR", r), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 14 } }) {
                    for (int c = 0; c < cols; c++) {
                        int idx = r * cols + c;
                        if (idx >= (int)g_st.lib_items->len) break;
                        PurrLibItem *it = (PurrLibItem *)g_st.lib_items->pdata[idx];
                        bool sel = (g_st.lib_sel == idx);
                        const char *jk = strcmp(it->kind, "video") == 0 ? "vthumb" : NULL;
                        cairo_surface_t *img = get_cached_img(it->thumb, it->media, jk, 480, 280);
                        char tshort[64]; trunc_str(it->title, tshort, sizeof(tshort), max_tchars);
                        CLAY(CLAY_IDI("LC", idx), {
                            .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(cw), CLAY_SIZING_FIT(0) }, .childGap = 6 },
                        }) {
                            bool hov = Clay_Hovered();
                            if (hov && g_st.m_clicked) g_st.lib_sel = idx;
                            CLAY(CLAY_IDI("LTF", idx), {
                                .layout = { .sizing = { CLAY_SIZING_FIXED(cw), CLAY_SIZING_FIXED(ch) }, .padding = { 1, 1, 1, 1 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                .backgroundColor = C_CARD,
                                .cornerRadius = CLAY_CORNER_RADIUS(8),
                                .border = { .color = sel ? C_BORDER_SL : (hov ? C_BORDER_HI : C_BORDER), .width = { 1, 1, 1, 1 } },
                            }) {
                                if (img) {
                                    CLAY(CLAY_IDI("LT", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                                        .image = { .imageData = img },
                                    }) {}
                                } else {
                                    CLAY(CLAY_IDI("LTS", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20) } },
                                        .image = { .imageData = g_st.logo },
                                        .userData = UD_SPINNER_DIM,
                                    }) {}
                                }
                            }
                            CLAY_TEXT(cf("%s", tshort), { .fontId = 1, .fontSize = 13, .textColor = C_TEXT });
                            CLAY_TEXT(strcmp(it->kind, "video") == 0 ? CLAY_STRING("Video")
                                      : (strcmp(it->kind, "parallax") == 0 ? CLAY_STRING("Parallax") : CLAY_STRING("Static")),
                                      { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                        }
                    }
                }
            }
        }
    }
}

/* ---------------- Live Looping Streaming Video Preview ---------------- */
#ifdef _WIN32
#define PREV_W 528
#define PREV_H 304
#else
#define PREV_W 264
#define PREV_H 152
#endif
#define PREV_FRAME_BYTES (PREV_W * PREV_H * 4)

static void prev_stop(void) {
    g_mutex_lock(&g_st.lock);
    g_st.prev_gen++;
    g_st.prev_target[0] = '\0';
    g_st.prev_fallback[0] = '\0';
    g_st.prev_has_frame = 0;
    g_st.prev_loading = 0;
    g_st.prev_frame_dirty = 0;
    g_st.prev_dst_valid = false;
    int pid = g_st.prev_pid;
    g_st.prev_pid = 0;
    g_mutex_unlock(&g_st.lock);
#ifndef _WIN32
    if (pid > 0) kill(pid, SIGKILL);
#else
    (void)pid;
#endif
}

/* Pre-mask 4 rounded corners (r=7px) directly in alpha channel so GPU SDL_Texture
 * composites with razor-sharp rounded corners matching CIPFrame / IPrev. */
static void prev_apply_corner_mask(uint8_t *bgra) {
    const int r = 7;
    for (int y = 0; y < r; y++) {
        for (int x = 0; x < r; x++) {
            float dx = (float)(r - x) - 0.5f;
            float dy = (float)(r - y) - 0.5f;
            float dist = sqrtf(dx * dx + dy * dy);
            uint8_t a = 255;
            if (dist >= (float)r + 0.5f) a = 0;
            else if (dist > (float)r - 0.5f) a = (uint8_t)(((float)r + 0.5f - dist) * 255.0f);
            if (a == 255) continue;
            int pts[4][2] = {
                { x, y },
                { PREV_W - 1 - x, y },
                { x, PREV_H - 1 - y },
                { PREV_W - 1 - x, PREV_H - 1 - y },
            };
            for (int k = 0; k < 4; k++) {
                uint8_t *px = bgra + (pts[k][1] * PREV_W + pts[k][0]) * 4;
                px[0] = (uint8_t)((px[0] * a) / 255);
                px[1] = (uint8_t)((px[1] * a) / 255);
                px[2] = (uint8_t)((px[2] * a) / 255);
                px[3] = a;
            }
        }
    }
}

typedef struct { int gen; char url[1024]; char fallback[1024]; } PrevJob;

#ifdef _WIN32
typedef struct { int gen; uint8_t *tmp; } WinPrevCtx;
static void win_prev_on_frame(void *ud) {
    WinPrevCtx *c = (WinPrevCtx *)ud;
    prev_apply_corner_mask(c->tmp);
    g_mutex_lock(&g_st.lock);
    if (c->gen == g_st.prev_gen && g_st.prev_buf) {
        bool first = !g_st.prev_has_frame;
        memcpy(g_st.prev_buf, c->tmp, PREV_FRAME_BYTES);
        g_st.prev_has_frame = 1;
        g_st.prev_loading = 0;
        g_st.prev_frame_dirty = 1;
        if (first) g_st.need_redraw = 1;
    }
    g_mutex_unlock(&g_st.lock);
}
static bool prev_run_stream(int gen, const char *src) {
    uint8_t *tmp = (uint8_t *)calloc(1, PREV_FRAME_BYTES);
    if (!tmp) return false;
    WinPrevCtx ctx = { gen, tmp };
    bool ok = purr_win_prev_stream(src, PREV_W, PREV_H, (volatile LONG *)&g_st.prev_gen, gen, tmp, win_prev_on_frame, &ctx);
    free(tmp);
    return ok;
}
#else
static bool prev_run_stream_mode(int gen, const char *src, bool use_vaapi) {
    if (!src || !src[0]) return false;
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return false; }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, STDERR_FILENO); close(dn); }
        bool is_http = g_str_has_prefix(src, "https://") || g_str_has_prefix(src, "http://");
        if (use_vaapi && is_http) {
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                   "-threads", "1",
                   "-hwaccel", "vaapi", "-hwaccel_device", "/dev/dri/renderD128",
                   "-hwaccel_output_format", "vaapi",
                   "-user_agent", "Mozilla/5.0 Purrallax/0.6",
                   "-reconnect", "1", "-reconnect_streamed", "1", "-reconnect_delay_max", "2",
                   "-stream_loop", "-1", "-i", src,
                   "-an", "-sn", "-dn",
                   "-vf", "scale_vaapi=w=264:h=152:format=nv12,hwdownload,format=nv12,fps=24",
                   "-f", "rawvideo", "-pix_fmt", "bgra", "pipe:1", (char *)NULL);
        } else if (use_vaapi) {
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                   "-threads", "1",
                   "-hwaccel", "vaapi", "-hwaccel_device", "/dev/dri/renderD128",
                   "-hwaccel_output_format", "vaapi",
                   "-stream_loop", "-1", "-i", src,
                   "-an", "-sn", "-dn",
                   "-vf", "scale_vaapi=w=264:h=152:format=nv12,hwdownload,format=nv12,fps=24",
                   "-f", "rawvideo", "-pix_fmt", "bgra", "pipe:1", (char *)NULL);
        } else if (is_http) {
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                   "-user_agent", "Mozilla/5.0 Purrallax/0.6",
                   "-reconnect", "1", "-reconnect_streamed", "1", "-reconnect_delay_max", "2",
                   "-stream_loop", "-1", "-i", src,
                   "-an", "-sn", "-dn",
                   "-vf", "scale=264:152:force_original_aspect_ratio=increase,crop=264:152,fps=24",
                   "-f", "rawvideo", "-pix_fmt", "bgra", "pipe:1", (char *)NULL);
        } else {
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
                   "-stream_loop", "-1", "-i", src,
                   "-an", "-sn", "-dn",
                   "-vf", "scale=264:152:force_original_aspect_ratio=increase,crop=264:152,fps=24",
                   "-f", "rawvideo", "-pix_fmt", "bgra", "pipe:1", (char *)NULL);
        }
        _exit(127);
    }
    close(pfd[1]);

    g_mutex_lock(&g_st.lock);
    if (gen != g_st.prev_gen) {
        g_mutex_unlock(&g_st.lock);
        kill(pid, SIGKILL);
        close(pfd[0]);
        waitpid(pid, NULL, 0);
        return true;
    }
    g_st.prev_pid = (int)pid;
    g_mutex_unlock(&g_st.lock);

    /* Exact monotonic 24 fps pacing (41.667 ms/frame) so local files and HTTPS streams
     * both play smoothly at true 1x speed with zero fast-forward or burst stutter. */
    const gint64 frame_us = 1000000 / 24;
    gint64 next_pts_us = 0;
    uint8_t *frame = (uint8_t *)malloc(PREV_FRAME_BYTES);
    bool got_any = false;
    while (frame) {
        size_t got = 0;
        while (got < PREV_FRAME_BYTES) {
            ssize_t r = read(pfd[0], frame + got, PREV_FRAME_BYTES - got);
            if (r <= 0) goto done;
            got += (size_t)r;
        }
        prev_apply_corner_mask(frame);
        gint64 now_us = g_get_monotonic_time();
        if (next_pts_us == 0) {
            next_pts_us = now_us;
        } else if (next_pts_us > now_us) {
            gint64 wait_us = next_pts_us - now_us;
            while (wait_us > 0 && gen == g_st.prev_gen) {
                gint64 chunk = wait_us > 10000 ? 10000 : wait_us;
                g_usleep((gulong)chunk);
                wait_us -= chunk;
            }
        } else if (now_us - next_pts_us > frame_us * 4) {
            /* Resync cleanly after a network hiccup so video doesn't fast-forward to catch up */
            next_pts_us = now_us;
        }
        next_pts_us += frame_us;

        g_mutex_lock(&g_st.lock);
        if (gen != g_st.prev_gen) { g_mutex_unlock(&g_st.lock); break; }
        if (g_st.prev_buf) {
            bool first = !g_st.prev_has_frame;
            memcpy(g_st.prev_buf, frame, PREV_FRAME_BYTES);
            g_st.prev_has_frame = 1;
            g_st.prev_loading = 0;
            g_st.prev_frame_dirty = 1;
            /* Only trigger full Cairo UI redraw on the FIRST frame (to hide the spinner);
             * subsequent frames composite strictly via GPU SDL_Texture! */
            if (first) g_st.need_redraw = 1;
            got_any = true;
        }
        g_mutex_unlock(&g_st.lock);
    }
done:
    free(frame);
    close(pfd[0]);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    g_mutex_lock(&g_st.lock);
    if (g_st.prev_pid == (int)pid) g_st.prev_pid = 0;
    g_mutex_unlock(&g_st.lock);
    return got_any;
}

static bool prev_run_stream(int gen, const char *src) {
    bool has_vaapi = (access("/dev/dri/renderD128", R_OK | W_OK) == 0);
    if (has_vaapi) {
        if (prev_run_stream_mode(gen, src, true)) return true;
        if (gen != g_st.prev_gen) return true;
    }
    return prev_run_stream_mode(gen, src, false);
}
#endif

static gpointer prev_worker(gpointer d) {
    PrevJob *pj = (PrevJob *)d;
    bool ok = prev_run_stream(pj->gen, pj->url);
    if (!ok && pj->fallback[0] && pj->gen == g_st.prev_gen) {
        ok = prev_run_stream(pj->gen, pj->fallback);
    }
    g_mutex_lock(&g_st.lock);
    if (pj->gen == g_st.prev_gen) {
        g_st.prev_loading = 0;
        g_st.need_redraw = 1;
    }
    g_mutex_unlock(&g_st.lock);
    g_free(pj);
    return NULL;
}

static void prev_sync_target(const char *url, const char *fallback) {
    if (g_st.snapshot_mode) return;
    if (!url || !url[0]) {
        if (g_st.prev_target[0]) prev_stop();
        return;
    }
    if (strcmp(g_st.prev_target, url) == 0) return;

    prev_stop();
    g_mutex_lock(&g_st.lock);
    if (!g_st.prev_buf) {
        g_st.prev_buf = (uint8_t *)calloc(1, PREV_FRAME_BYTES);
        g_st.prev_surf = cairo_image_surface_create_for_data(
            g_st.prev_buf, CAIRO_FORMAT_ARGB32, PREV_W, PREV_H, PREV_W * 4);
    }
    int gen = g_st.prev_gen;
    g_strlcpy(g_st.prev_target, url, sizeof(g_st.prev_target));
    g_strlcpy(g_st.prev_fallback, fallback ? fallback : "", sizeof(g_st.prev_fallback));
    g_st.prev_loading = 1;
    g_st.prev_has_frame = 0;
    g_mutex_unlock(&g_st.lock);

    PrevJob *pj = g_new0(PrevJob, 1);
    pj->gen = gen;
    g_strlcpy(pj->url, url, sizeof(pj->url));
    g_strlcpy(pj->fallback, fallback ? fallback : "", sizeof(pj->fallback));
    g_thread_unref(g_thread_new("lprev", prev_worker, pj));
}

static void build_library_inspector(void) {
    PurrLibItem *sel = (g_st.lib_sel >= 0 && g_st.lib_sel < (int)g_st.lib_items->len)
        ? (PurrLibItem *)g_st.lib_items->pdata[g_st.lib_sel] : NULL;
    if (sel && strcmp(sel->kind, "video") == 0) prev_sync_target(sel->media, NULL);
    else prev_sync_target(NULL, NULL);

    bool use_gpu_prev = (sel && strcmp(sel->kind, "video") == 0 && g_st.prev_has_frame && !g_st.snapshot_mode);
    cairo_surface_t *pimg = sel ? get_cached_img(sel->thumb, sel->media,
                                strcmp(sel->kind, "video") == 0 ? "vthumb" : NULL, 480, 280) : NULL;
    CLAY(CLAY_ID("IPrev"), {
        .layout = { .sizing = { CLAY_SIZING_FIXED(260), CLAY_SIZING_FIXED(152) }, .padding = { 1, 1, 1, 1 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
        .backgroundColor = C_CARD,
        .cornerRadius = CLAY_CORNER_RADIUS(8),
        .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
    }) {
        if (use_gpu_prev) {
            CLAY(CLAY_ID("IPrevImg"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                .cornerRadius = CLAY_CORNER_RADIUS(7),
                .image = { .imageData = g_st.prev_surf },
                .userData = UD_PREV_VIDEO,
            }) {}
        } else if (pimg) {
            CLAY(CLAY_ID("IPrevImg"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                .cornerRadius = CLAY_CORNER_RADIUS(7),
                .image = { .imageData = pimg },
            }) {}
        }
        if ((sel && strcmp(sel->kind, "video") == 0 && g_st.prev_loading) || (sel && !pimg && !use_gpu_prev)) {
            CLAY(CLAY_ID("IPrevSpin"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_CENTER, CLAY_ATTACH_POINT_CENTER_CENTER }, .zIndex = 20 },
                .layout = { .sizing = { CLAY_SIZING_FIXED(34), CLAY_SIZING_FIXED(34) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = (Clay_Color){ 16, 16, 20, 175 },
                .cornerRadius = CLAY_CORNER_RADIUS(17),
            }) {
                CLAY(CLAY_ID("IPrevSpinI"), {
                    .layout = { .sizing = { CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20) } },
                    .image = { .imageData = g_st.logo },
                    .userData = UD_SPINNER,
                }) {}
            }
        }
    }

    CLAY(CLAY_ID("IMeta"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 2 } }) {
        CLAY(CLAY_ID("ITRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
            char tbuf[64]; trunc_str(sel ? sel->title : "Select a wallpaper", tbuf, sizeof(tbuf), 20);
            CLAY_TEXT(cf("%s", tbuf), { .fontId = 0, .fontSize = 16, .textColor = C_TEXT });
            CLAY(CLAY_ID("ITSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
            if (sel) {
                CLAY(CLAY_ID("RmBtn"), {
                    .layout = { .padding = { 10, 10, 4, 4 } },
                    .backgroundColor = Clay_Hovered() ? C_DANGER_BG : C_CLEAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(5),
                    .border = { .color = Clay_Hovered() ? C_DANGER_BD : C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                }) {
                    if (Clay_Hovered() && g_st.m_clicked) g_st.confirm_remove = true;
                    CLAY_TEXT(CLAY_STRING("Remove"), { .fontId = 0, .fontSize = 12, .textColor = Clay_Hovered() ? C_DANGER_TX : C_MUTED });
                }
            }
        }
        CLAY_TEXT(sel ? (strcmp(sel->kind, "video") == 0 ? CLAY_STRING("Video")
                         : (strcmp(sel->kind, "parallax") == 0 ? CLAY_STRING("Parallax") : CLAY_STRING("Static")))
                      : CLAY_STRING(""),
                  { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
    }

    if (sel && strcmp(sel->kind, "parallax") == 0) {
        if (slider_ctrl("Depth", &g_st.cfg.depth, 0, 100, "%", 1, false)) {
            purr_cfg_save(&g_st.cfg);
            char c[64]; snprintf(c, sizeof(c), "config depth %d", g_st.cfg.depth);
            purr_ipc_broadcast(c, NULL, 0);
        }
        if (slider_ctrl("Speed", &g_st.cfg.speed, 0, 100, "%", 2, false)) {
            purr_cfg_save(&g_st.cfg);
            char c[64]; snprintf(c, sizeof(c), "config speed %d", g_st.cfg.speed);
            purr_ipc_broadcast(c, NULL, 0);
        }
    } else {
        CLAY_TEXT(CLAY_STRING("Depth and Speed apply to Parallax wallpapers."), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
    }

    /* Fit segmented control (exact orig_library.png placement!) */
    CLAY(CLAY_ID("IFit"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
        CLAY_TEXT(CLAY_STRING("Fit"), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
        const char *fits[3] = { "Fill", "Fit", "Center" };
        int pick = 0;
        if (seg_inline(fits, 3, g_st.cfg.fit, &pick, 20, true)) {
            g_strlcpy(g_st.cfg.fit, fits[pick], sizeof(g_st.cfg.fit));
            purr_cfg_save(&g_st.cfg);
            char *lo = g_ascii_strdown(fits[pick], -1);
            char c[64]; snprintf(c, sizeof(c), "config fit %s", lo);
            purr_ipc_broadcast(c, NULL, 0);
            g_free(lo);
        }
    }

    /* Display dropdown (opens real floating popup menu!) */
    CLAY(CLAY_ID("IDisp"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
        CLAY_TEXT(CLAY_STRING("Display"), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
        CLAY(CLAY_ID("IDispBtn"), {
            .layout = {
                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) },
                .padding = { 12, 12, 0, 0 },
                .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
            },
            .backgroundColor = Clay_Hovered() ? C_HOVER : C_BG,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = g_st.disp_menu_open ? C_BORDER_HI : C_BORDER, .width = { 1, 1, 1, 1 } },
        }) {
            if (Clay_Hovered() && g_st.m_clicked) g_st.disp_menu_open = !g_st.disp_menu_open;
            Clay_String dlbl = cs("All displays");
            if (g_st.cfg.display_connector[0]) {
                char expected[32];
                snprintf(expected, sizeof(expected), "Display %d", g_st.cfg.display_idx + 1);
                if (strcmp(g_st.cfg.display_connector, expected) == 0)
                    dlbl = cf("Display %d", g_st.cfg.display_idx + 1);
                else
                    dlbl = cf("Display %d \xC2\xB7 %s", g_st.cfg.display_idx + 1, g_st.cfg.display_connector);
            }
            CLAY_TEXT(dlbl, { .fontId = 0, .fontSize = 13, .textColor = C_TEXT });
            CLAY(CLAY_ID("IDispSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
            if (g_st.icons_sub[ICO_CHEVRON_DOWN]) {
                CLAY(CLAY_ID("IDispCh"), { .layout = { .sizing = { CLAY_SIZING_FIXED(14), CLAY_SIZING_FIXED(14) } }, .image = { .imageData = g_st.icons_sub[ICO_CHEVRON_DOWN] } }) {}
            }
            if (g_st.disp_menu_open) {
                CLAY(CLAY_ID("IDispMenu"), {
                    .floating = {
                        .attachTo = CLAY_ATTACH_TO_PARENT,
                        .attachPoints = { CLAY_ATTACH_POINT_LEFT_TOP, CLAY_ATTACH_POINT_LEFT_BOTTOM },
                        .offset = { 0, 5 },
                        .zIndex = 60,
                    },
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(264), CLAY_SIZING_FIT(0) },
                        .padding = { 5, 5, 5, 5 },
                        .childGap = 2,
                    },
                    .backgroundColor = (Clay_Color){ 27, 27, 31, 255 },
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = (Clay_Color){ 255, 255, 255, 28 }, .width = { 1, 1, 1, 1 } },
                }) {
                    int total = 1 + g_st.num_displays;
                    for (int di = 0; di < total; di++) {
                        bool is_sel = (di == 0) ? (g_st.cfg.display_connector[0] == '\0')
                            : (strcmp(g_st.cfg.display_connector, g_st.displays[di - 1].connector) == 0);
                        Clay_String main_lbl = (di == 0) ? cs("All displays") : cf("Display %d", di);
                        Clay_String meta_lbl = cs("");
                        if (di > 0) {
                            const PurrDisplay *d = &g_st.displays[di - 1];
                            char expected[32];
                            snprintf(expected, sizeof(expected), "Display %d", di);
                            bool dup_name = (strcmp(d->connector, expected) == 0);
                            if (d->primary && dup_name)
                                meta_lbl = cf("Primary \xC2\xB7 %d\xC3\x97%d", d->w, d->h);
                            else if (d->primary)
                                meta_lbl = cf("%s \xC2\xB7 %d\xC3\x97%d", d->connector, d->w, d->h);
                            else if (dup_name)
                                meta_lbl = cf("%d\xC3\x97%d", d->w, d->h);
                            else
                                meta_lbl = cf("%s \xC2\xB7 %d\xC3\x97%d", d->connector, d->w, d->h);
                        }
                        CLAY(CLAY_IDI("IDispOpt", di), {
                            .layout = {
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(32) },
                                .padding = { 8, 10, 0, 0 },
                                .childGap = 8,
                                .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = Clay_Hovered() ? (Clay_Color){ 255, 255, 255, 20 }
                                             : (is_sel ? (Clay_Color){ 255, 255, 255, 11 } : C_CLEAR),
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) {
                                if (di == 0) { g_st.cfg.display_idx = -1; g_st.cfg.display_connector[0] = '\0'; }
                                else { g_st.cfg.display_idx = di - 1; g_strlcpy(g_st.cfg.display_connector, g_st.displays[di - 1].connector, sizeof(g_st.cfg.display_connector)); }
                                purr_cfg_save(&g_st.cfg);
                                purr_cfg_write_display_conf(&g_st.cfg);
                                g_st.disp_menu_open = false;
                            }
                            CLAY(CLAY_IDI("IDispCk", di), {
                                .layout = { .sizing = { CLAY_SIZING_FIXED(12), CLAY_SIZING_FIXED(12) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                            }) {
                                if (is_sel && g_st.icons_hi[ICO_CHECK]) {
                                    CLAY(CLAY_IDI("IDispCkI", di), {
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(12), CLAY_SIZING_FIXED(12) } },
                                        .image = { .imageData = g_st.icons_hi[ICO_CHECK] },
                                    }) {}
                                }
                            }
                            CLAY_TEXT(main_lbl, { .fontId = is_sel ? 1 : 0, .fontSize = 12, .textColor = is_sel ? C_WHITE : C_TEXT });
                            if (meta_lbl.length > 0) {
                                CLAY(CLAY_IDI("IDispOSp", di), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                CLAY_TEXT(meta_lbl, { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
                            }
                        }
                    }
                }
            }
        }
    }

    /* Try on Desktop button for local wallpaper */
    if (sel) {
        CLAY(CLAY_ID("LibTryB"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(32) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
        }) {
            if (Clay_Hovered() && g_st.m_clicked && !g_st.applying) start_try_local(sel);
            CLAY_TEXT(CLAY_STRING("Try on Desktop"), { .fontId = 0, .fontSize = 12, .textColor = C_SUB });
        }
    }

    /* Push bottom action row flush to bottom of inspector */
    CLAY(CLAY_ID("ISpacer"), { .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0) } } }) {}

    bool applied = is_item_applied(sel);
    CLAY(CLAY_ID("ABRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
        /* Pause on LEFT (86px fixed, exact orig_library.png!) */
        CLAY(CLAY_ID("PauseB"), {
            .layout = { .sizing = { CLAY_SIZING_FIXED(86), CLAY_SIZING_FIXED(34) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
        }) {
            if (Clay_Hovered() && g_st.m_clicked) {
                if (purr_ipc_count_active() == 0) set_toast("Apply a wallpaper first");
                else {
                    g_st.paused = !g_st.paused;
                    purr_ipc_broadcast(g_st.paused ? "pause" : "resume", NULL, 0);
                    set_toast(g_st.paused ? "Wallpaper paused" : "Wallpaper resumed");
                }
            }
            CLAY_TEXT(g_st.paused ? CLAY_STRING("Resume") : CLAY_STRING("Pause"),
                      { .fontId = 1, .fontSize = 12, .textColor = C_TEXT });
        }
        /* Apply on RIGHT (white primary, grow) */
        bool dis = (!sel || g_st.applying || applied);
        CLAY(CLAY_ID("ApplyB"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = dis ? (g_st.applying ? (Clay_Color){37,37,41,255} : (Clay_Color){43,43,47,255})
                                   : (Clay_Hovered() ? (Clay_Color){226,226,227,255} : C_WHITE),
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = g_st.applying ? (Clay_Color){58,58,64,255} : C_CLEAR, .width = g_st.applying ? (Clay_BorderWidth){1,1,1,1} : (Clay_BorderWidth){0} },
        }) {
            if (!dis && Clay_Hovered() && g_st.m_clicked && sel) {
                g_st.applying = true;
                ApplyArgs *a = g_new0(ApplyArgs, 1);
                g_strlcpy(a->media, sel->media, sizeof(a->media));
                g_strlcpy(a->depth, sel->depth, sizeof(a->depth));
                g_strlcpy(a->kind, sel->kind, sizeof(a->kind));
                g_strlcpy(a->title, sel->title, sizeof(a->title));
                g_thread_unref(g_thread_new("apply", apply_worker, a));
            }
            if (g_st.applying) {
                CLAY(CLAY_ID("ApplyLdr"), {
                    .layout = { .sizing = { CLAY_SIZING_FIXED(16), CLAY_SIZING_FIXED(16) } },
                    .image = { .imageData = g_st.logo },
                    .userData = UD_LOGO_SPIN,
                }) {}
            }
            const char *lbl = g_st.applying ? "Applying…" : (applied ? "Applied" : "Apply");
            CLAY_TEXT(cs(lbl), { .fontId = 1, .fontSize = 13, .textColor = dis ? (g_st.applying ? C_WHITE : (Clay_Color){158,159,164,255}) : (Clay_Color){47,49,50,255} });
        }
    }
}

/* ---------------- Community Page (exact orig_community.png + Wallhaven/MotionBGs) ---------------- */
static void build_community_center(void) {
    CLAY(CLAY_ID("CHdr"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 10, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
        CLAY_TEXT(CLAY_STRING("Community"), { .fontId = 0, .fontSize = 20, .textColor = C_TEXT });
        CLAY(CLAY_ID("CHSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        /* Search input */
        CLAY(CLAY_ID("SInput"), {
            .layout = { .sizing = { CLAY_SIZING_FIXED(205), CLAY_SIZING_FIXED(32) }, .padding = { 10, 10, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = C_SIDEBAR,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = g_st.search_focused ? C_BORDER_HI : C_BORDER, .width = { 1, 1, 1, 1 } },
        }) {
            if (g_st.m_clicked) {
                g_st.search_focused = Clay_Hovered();
                if (g_st.search_focused) { g_st.w_search_focused = false; g_st.caret_on = true; g_st.last_caret_ns = SDL_GetTicksNS(); }
                if (g_st.sdl_win) {
                    if (g_st.search_focused || g_st.w_search_focused) SDL_StartTextInput(g_st.sdl_win);
                    else SDL_StopTextInput(g_st.sdl_win);
                }
            }
            bool empty = (g_st.search_buf[0] == '\0');
            char tq[48] = "";
            Clay_String ph = (empty && purr_taste_top_query(tq, sizeof(tq)))
                ? cf("Search (For You: %s)", tq)
                : CLAY_STRING("Search wallpapers");
            if (empty) {
                if (g_st.search_focused && g_st.caret_on) {
                    CLAY(CLAY_ID("SCaretE"), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(1.5f), CLAY_SIZING_FIXED(14) } },
                        .backgroundColor = C_TEXT,
                    }) {}
                }
                CLAY_TEXT(ph, { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            } else {
                CLAY_TEXT(cs(g_st.search_buf), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                if (g_st.search_focused && g_st.caret_on) {
                    CLAY(CLAY_ID("SCaret"), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(1.5f), CLAY_SIZING_FIXED(14) } },
                        .backgroundColor = C_TEXT,
                    }) {}
                }
            }
        }
        const char *srcs[2] = { "Wallhaven", "MotionBGs" };
        int pick = 0;
        if (seg_inline(srcs, 2, srcs[g_st.disc_src == 1 ? 1 : 0], &pick, 30, false)) {
            g_st.disc_src = pick;
            g_st.disc_sel = -1;
            prev_stop();
            g_ptr_array_set_size(g_st.disc_items, 0);
            start_disc_fetch(false);
        }
    }

    CLAY(CLAY_ID("CScroll"), {
        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .childGap = 16 },
        .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
    }) {
        if (g_st.disc_items->len == 0) {
            CLAY(CLAY_ID("CEmptyLoad"), {
                .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(260) }, .childGap = 12, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            }) {
                if (g_st.disc_fetching) {
                    CLAY(CLAY_ID("CEmptySpin"), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(28), CLAY_SIZING_FIXED(28) } },
                        .image = { .imageData = g_st.logo },
                        .userData = UD_SPINNER,
                    }) {}
                }
                CLAY_TEXT(g_st.disc_status[0] ? cs(g_st.disc_status) : CLAY_STRING("Loading wallpapers…"),
                          { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            }
        } else {
            int cols = 3;
            bool pane_open = (g_st.disc_sel >= 0 && g_st.disc_sel < (int)g_st.disc_items->len);
            float avail = (float)(g_st.win_w - 216 - (pane_open ? 300 : 0) - 56 - 28);
            float cw = fmaxf(175.0f, floorf(avail / cols));
            float ch = floorf(cw * 0.56f);
            int rows = ((int)g_st.disc_items->len + cols - 1) / cols;
            for (int r = 0; r < rows; r++) {
                CLAY(CLAY_IDI("DR", r), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 14 } }) {
                    for (int c = 0; c < cols; c++) {
                        int idx = r * cols + c;
                        if (idx >= (int)g_st.disc_items->len) break;
                        PurrDiscoverItem *it = (PurrDiscoverItem *)g_st.disc_items->pdata[idx];
                        bool sel = (g_st.disc_sel == idx);
                        bool is_dl = (g_st.dl_active && strcmp(g_st.dl_id, it->id) == 0);
                        bool in_lib = is_item_in_library(it->filename);
                        cairo_surface_t *img = get_cached_img(it->thumb_path, it->thumb_url, "dthumb", 480, 270);
                        char ts[64]; trunc_str(it->title, ts, sizeof(ts), pane_open ? 18 : 24);
                        CLAY(CLAY_IDI("DC", idx), {
                            .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(cw), CLAY_SIZING_FIT(0) }, .childGap = 7 },
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) {
                                g_st.disc_sel = idx;
                                purr_taste_record(it->title, g_st.disc_src, 1.0);
                            }
                            CLAY(CLAY_IDI("DTF", idx), {
                                .layout = { .sizing = { CLAY_SIZING_FIXED(cw), CLAY_SIZING_FIXED(ch) }, .padding = { 1, 1, 1, 1 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                .backgroundColor = C_CARD,
                                .cornerRadius = CLAY_CORNER_RADIUS(8),
                                .border = { .color = sel ? C_BORDER_SL : (Clay_Hovered() ? C_BORDER_HI : C_BORDER), .width = { 1, 1, 1, 1 } },
                            }) {
                                if (img) {
                                    CLAY(CLAY_IDI("DT", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                                        .cornerRadius = CLAY_CORNER_RADIUS(7),
                                        .image = { .imageData = img },
                                    }) {}
                                } else {
                                    CLAY(CLAY_IDI("DTS", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20) } },
                                        .image = { .imageData = g_st.logo },
                                        .userData = UD_SPINNER_DIM,
                                    }) {}
                                }
                            }
                            if (is_dl && g_st.dl_pct >= 0) {
                                float pf = fmaxf(0.02f, fminf(1.0f, (float)g_st.dl_pct / 100.0f));
                                CLAY(CLAY_IDI("DPB", idx), {
                                    .layout = { .sizing = { CLAY_SIZING_FIXED(cw), CLAY_SIZING_FIXED(3) } },
                                    .backgroundColor = C_SW_OFF,
                                    .cornerRadius = CLAY_CORNER_RADIUS(2),
                                }) {
                                    CLAY(CLAY_IDI("DPF", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_PERCENT(pf), CLAY_SIZING_FIXED(3) } },
                                        .backgroundColor = C_WHITE,
                                        .cornerRadius = CLAY_CORNER_RADIUS(2),
                                    }) {}
                                }
                            }
                            CLAY(CLAY_IDI("DF", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
                                CLAY(CLAY_IDI("DM", idx), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 1 } }) {
                                    if (Clay_Hovered() && g_st.m_clicked) {
                                    g_st.disc_sel = idx;
                                    purr_taste_record(it->title, g_st.disc_src, 1.0);
                                }
                                    CLAY_TEXT(cf("%s", ts), { .fontId = 1, .fontSize = 12, .textColor = C_TEXT });
                                    CLAY_TEXT(cf("%s", it->meta), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
                                }
                                CLAY(CLAY_IDI("DSp", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                CLAY(CLAY_IDI("DDL", idx), {
                                    .layout = { .padding = { 10, 10, 5, 5 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                    .backgroundColor = is_dl ? C_ACTIVE : (Clay_Hovered() ? C_ACTIVE : C_CARD),
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                    .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                                }) {
                                    if (!is_dl && !g_st.dl_active && Clay_Hovered() && g_st.m_clicked) {
                                        g_st.disc_sel = idx;
                                        purr_taste_record(it->title, g_st.disc_src, 6.0);
                                        DlJob *dj = g_new0(DlJob, 1); dj->it = *it; dj->is_try = false;
                                        apply_mb_quality(&dj->it);
                                        g_thread_unref(g_thread_new("dl", dl_worker, dj));
                                    }
                                    Clay_String dlbl = is_dl ? (g_st.dl_pct >= 0 ? cf("%d%%", g_st.dl_pct) : cs("…"))
                                                       : (in_lib ? cs("Saved") : cs("Get"));
                                    CLAY_TEXT(dlbl, { .fontId = 1, .fontSize = 11, .textColor = is_dl ? C_WHITE : (in_lib ? C_MUTED : C_TEXT) });
                                }
                            }
                        }
                    }
                }
            }
            if (g_st.disc_items->len >= 12) {
                /* Dynamic infinite scroll: auto-load next page near the bottom! */
                Clay_ScrollContainerData scd = Clay_GetScrollContainerData(CLAY_ID("CScroll"));
                if (scd.found && !g_st.disc_fetching && scd.scrollPosition &&
                    scd.contentDimensions.height > scd.scrollContainerDimensions.height + 20.0f &&
                    scd.scrollPosition->y <= -(scd.contentDimensions.height - scd.scrollContainerDimensions.height - 260.0f)) {
                    start_disc_fetch(true);
                }
            }
            /* Show only a centered spinner while fetching more pages (zero ugly button) */
            if (g_st.disc_fetching) {
                CLAY(CLAY_ID("LoadSpinRow"), {
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(44) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                }) {
                    CLAY(CLAY_ID("LoadSpinner"), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(26), CLAY_SIZING_FIXED(26) } },
                        .image = { .imageData = g_st.logo },
                        .userData = UD_SPINNER,
                    }) {}
                }
            }
        }
    }
}

static void build_community_inspector(void) {
    if (g_st.disc_sel < 0 || g_st.disc_sel >= (int)g_st.disc_items->len) return;
    PurrDiscoverItem *it = (PurrDiscoverItem *)g_st.disc_items->pdata[g_st.disc_sel];
    bool is_dl = (g_st.dl_active && strcmp(g_st.dl_id, it->id) == 0);
    bool in_lib = is_item_in_library(it->filename);

    /* Zero-download live video preview: use local file if already downloaded, else stream 960x540 clip! */
    char local_path[1024] = "";
    if (in_lib && it->is_video) {
        snprintf(local_path, sizeof(local_path), "%s/%s", g_st.cfg.wallpaper_dir, it->filename);
        prev_sync_target(local_path, it->preview_video_url);
    } else if (it->is_video && it->preview_video_url[0]) {
        prev_sync_target(it->preview_video_url, it->download_url);
    } else if (it->is_video && it->download_url[0]) {
        prev_sync_target(it->download_url, it->fallback_url);
    } else {
        prev_sync_target(NULL, NULL);
    }

    bool use_gpu_prev = (it->is_video && g_st.prev_has_frame && !g_st.snapshot_mode);
    cairo_surface_t *img = get_cached_img(it->thumb_path, it->thumb_url, "dthumb", 560, 320);

    CLAY(CLAY_ID("CIPHdr"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
        CLAY_TEXT(CLAY_STRING("Preview"), { .fontId = 1, .fontSize = 13, .textColor = C_SUB });
        CLAY(CLAY_ID("CIPSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        CLAY(CLAY_ID("CIPClose"), {
            .layout = { .sizing = { CLAY_SIZING_FIXED(24), CLAY_SIZING_FIXED(24) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CLEAR,
            .cornerRadius = CLAY_CORNER_RADIUS(12),
        }) {
            if (Clay_Hovered() && g_st.m_clicked) { g_st.disc_sel = -1; prev_stop(); }
            CLAY_TEXT(CLAY_STRING("×"), { .fontId = 0, .fontSize = 16, .textColor = C_MUTED });
        }
    }

    CLAY(CLAY_ID("CIPFrame"), {
        .layout = { .sizing = { CLAY_SIZING_FIXED(264), CLAY_SIZING_FIXED(152) }, .padding = { 1, 1, 1, 1 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
        .backgroundColor = C_CARD,
        .cornerRadius = CLAY_CORNER_RADIUS(8),
        .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
    }) {
        if (use_gpu_prev) {
            CLAY(CLAY_ID("CIPImg"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                .cornerRadius = CLAY_CORNER_RADIUS(7),
                .image = { .imageData = g_st.prev_surf },
                .userData = UD_PREV_VIDEO,
            }) {}
        } else if (img) {
            CLAY(CLAY_ID("CIPImg"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                .cornerRadius = CLAY_CORNER_RADIUS(7),
                .image = { .imageData = img },
            }) {}
        }
        if ((it->is_video && g_st.prev_loading) || (!img && !use_gpu_prev)) {
            CLAY(CLAY_ID("CIPSpin"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_PARENT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_CENTER, CLAY_ATTACH_POINT_CENTER_CENTER }, .zIndex = 20 },
                .layout = { .sizing = { CLAY_SIZING_FIXED(34), CLAY_SIZING_FIXED(34) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = (Clay_Color){ 16, 16, 20, 175 },
                .cornerRadius = CLAY_CORNER_RADIUS(17),
            }) {
                CLAY(CLAY_ID("CIPSpinI"), {
                    .layout = { .sizing = { CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20) } },
                    .image = { .imageData = g_st.logo },
                    .userData = UD_SPINNER,
                }) {}
            }
        }
    }

    CLAY(CLAY_ID("CIPMeta"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 } }) {
        char tb[64]; trunc_str(it->title, tb, sizeof(tb), 28);
        CLAY_TEXT(cf("%s", tb), { .fontId = 0, .fontSize = 16, .textColor = C_TEXT });
        CLAY_TEXT(cs(it->meta), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
        if (it->desc[0]) {
            CLAY_TEXT(cs(it->desc), { .fontId = 0, .fontSize = 11, .textColor = C_SUB });
        }
    }

    if (is_dl) {
        CLAY(CLAY_ID("CIPProg"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 } }) {
            Clay_String pt = (g_st.dl_pct >= 0)
                ? cf("%s %d%% (%.1f / %.1f MB)", g_st.dl_is_try ? "Previewing…" : "Downloading…", g_st.dl_pct, g_st.dl_now_mb, g_st.dl_total_mb)
                : cf("%s %.1f MB", g_st.dl_is_try ? "Previewing…" : "Downloading…", g_st.dl_now_mb);
            CLAY_TEXT(pt, { .fontId = 1, .fontSize = 11, .textColor = C_SUB });
            float pf = g_st.dl_pct >= 0 ? fmaxf(0.02f, fminf(1.0f, (float)g_st.dl_pct / 100.0f)) : 0.35f;
            CLAY(CLAY_ID("CIPBar"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(5) } },
                .backgroundColor = C_SW_OFF,
                .cornerRadius = CLAY_CORNER_RADIUS(3),
            }) {
                CLAY(CLAY_ID("CIPFill"), {
                    .layout = { .sizing = { CLAY_SIZING_PERCENT(pf), CLAY_SIZING_FIXED(5) } },
                    .backgroundColor = C_WHITE,
                    .cornerRadius = CLAY_CORNER_RADIUS(3),
                }) {}
            }
        }
    }

    CLAY(CLAY_ID("CIPSpacer"), { .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0) } } }) {}

    /* MotionBGs quality toggle: 4K | HD */
    if (strncmp(it->id, "mb-", 3) == 0) {
        CLAY(CLAY_ID("CIPQual"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 } }) {
            CLAY_TEXT(CLAY_STRING("Download quality"), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            const char *qopts[2] = { "4K", "HD (1080p)" };
            int qpick = 0;
            if (seg_inline(qopts, 2, qopts[g_st.mb_quality == 1 ? 1 : 0], &qpick, 70, true)) {
                g_st.mb_quality = qpick;
            }
        }
    }

    /* Try on Desktop button (frame-rust style live preview!) */
    CLAY(CLAY_ID("CIPTry"), {
        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
        .backgroundColor = g_st.dl_active ? C_CARD : (Clay_Hovered() ? C_ACTIVE : C_CARD),
        .cornerRadius = CLAY_CORNER_RADIUS(6),
        .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
    }) {
        if (!g_st.dl_active && Clay_Hovered() && g_st.m_clicked) {
            purr_taste_record(it->title, g_st.disc_src, 3.0);
            DlJob *dj = g_new0(DlJob, 1); dj->it = *it; dj->is_try = true;
            apply_mb_quality(&dj->it);
            g_thread_unref(g_thread_new("try_dl", dl_worker, dj));
        }
        CLAY_TEXT(CLAY_STRING("Try on Desktop"), { .fontId = 1, .fontSize = 12, .textColor = C_TEXT });
    }

    /* Primary Download button */
    CLAY(CLAY_ID("CIPDl"), {
        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
        .backgroundColor = (is_dl || in_lib) ? (Clay_Color){43,43,47,255} : (Clay_Hovered() ? (Clay_Color){226,226,227,255} : C_WHITE),
        .cornerRadius = CLAY_CORNER_RADIUS(6),
    }) {
        if (!is_dl && !in_lib && !g_st.dl_active && Clay_Hovered() && g_st.m_clicked) {
            DlJob *dj = g_new0(DlJob, 1); dj->it = *it; dj->is_try = false;
            apply_mb_quality(&dj->it);
            g_thread_unref(g_thread_new("dl", dl_worker, dj));
        }
        if (is_dl) {
            CLAY(CLAY_ID("CIPDlSpin"), {
                .layout = { .sizing = { CLAY_SIZING_FIXED(15), CLAY_SIZING_FIXED(15) } },
                .image = { .imageData = g_st.logo },
                .userData = UD_SPINNER,
            }) {}
        }
        Clay_String bl = is_dl ? (g_st.dl_pct >= 0 ? cf("Downloading %d%%", g_st.dl_pct) : cs("Downloading…"))
                         : (in_lib ? cs("Downloaded") : cs("Download to Library"));
        CLAY_TEXT(bl, { .fontId = 1, .fontSize = 13, .textColor = (is_dl || in_lib) ? C_MUTED : C_DARK_TXT });
    }

    if (it->source_page[0]) {
        CLAY(CLAY_ID("CIPSrc"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(32) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CLEAR,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
        }) {
            if (Clay_Hovered() && g_st.m_clicked) SDL_OpenURL(it->source_page);
            CLAY_TEXT(CLAY_STRING("Open Source Page"), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
        }
    }
}

/* ---------------- Widgets Page (exact orig_widgets.png & orig_widgets_comm.png) ---------------- */
static void w_skins_folder_open(void) {
    char d[640];
    snprintf(d, sizeof(d), "file://%s/.local/share/purrallax/widgets/skins", g_get_home_dir());
    g_mkdir_with_parents(d + 7, 0755);
    SDL_OpenURL(d);
}

static bool is_comm_widget_installed(const PurrCommWidget *cw) {
    for (guint i = 0; i < g_st.w_rows->len; i++) {
        const PurrWidgetRow *r = (const PurrWidgetRow *)g_st.w_rows->pdata[i];
        if (g_ascii_strcasecmp(r->title, cw->title) == 0 || strstr(r->wid, cw->id) != NULL)
            return true;
    }
    return false;
}

static void build_widgets_center(void) {
    CLAY(CLAY_ID("WHdr"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
        CLAY(CLAY_ID("WTCol"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 2 } }) {
            CLAY_TEXT(CLAY_STRING("Widgets"), { .fontId = 0, .fontSize = 20, .textColor = C_TEXT });
            CLAY_TEXT(CLAY_STRING("Rainmeter-compatible desktop widgets (.ini)"), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
        }
        CLAY(CLAY_ID("WHSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        const char *wt[2] = { "Installed", "Community" };
        int pick = 0;
        if (seg_inline(wt, 2, wt[g_st.w_tab], &pick, 40, false)) {
            g_st.w_tab = pick;
            if (pick == 1 && !g_st.w_comm_loaded && !g_st.w_comm_fetching) {
                g_st.w_comm_loaded = true;
                g_st.w_comm_fetching = true;
                g_thread_unref(g_thread_new("wc", wcomm_worker, NULL));
            }
        }
        if (g_st.w_tab == 0) {
            CLAY(CLAY_ID("EditB"), {
                .layout = { .padding = { 12, 12, 7, 7 } },
                .backgroundColor = g_st.w_edit ? C_EDIT_BLUE : (Clay_Hovered() ? C_ACTIVE : C_CARD),
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = g_st.w_edit ? C_EDIT_BLUE : C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked) {
                    /* Reload latest dragged positions from disk before flipping @edit so we never clobber them */
                    purr_widgets_load(g_st.w_rows, NULL);
                    g_st.w_edit = !g_st.w_edit;
                    purr_widgets_save(g_st.w_rows, g_st.w_edit);
                    if (g_st.w_edit) purr_widgets_sync_daemon(g_st.w_rows, true);
                    else purr_widgets_send_edit(false);
                    set_toast(g_st.w_edit ? "Edit Mode ON" : "Edit Mode OFF");
                }
                CLAY_TEXT(CLAY_STRING("Edit Mode"), { .fontId = 1, .fontSize = 12, .textColor = g_st.w_edit ? C_DARK_TXT : C_TEXT });
            }
            CLAY(CLAY_ID("ImpB"), {
                .layout = { .padding = { 14, 14, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? (Clay_Color){226,226,227,255} : C_WHITE,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                if (Clay_Hovered() && g_st.m_clicked && g_st.sdl_win)
                    SDL_ShowOpenFileDialog(on_rmskin_cb, NULL, g_st.sdl_win, NULL, 0, NULL, false);
                CLAY_TEXT(CLAY_STRING("Import Skin"), { .fontId = 1, .fontSize = 12, .textColor = C_DARK_TXT });
            }
            CLAY(CLAY_ID("FldrB"), {
                .layout = { .padding = { 12, 12, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked) w_skins_folder_open();
                CLAY_TEXT(CLAY_STRING("Folder"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
            }
            CLAY(CLAY_ID("RelB"), {
                .layout = { .padding = { 12, 12, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked) { purr_widgets_load(g_st.w_rows, &g_st.w_edit); set_toast("Reloaded widgets"); }
                CLAY_TEXT(CLAY_STRING("Reload"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
            }
        } else {
            CLAY(CLAY_ID("WCInput"), {
                .layout = { .sizing = { CLAY_SIZING_FIXED(150), CLAY_SIZING_FIXED(31) }, .padding = { 10, 10, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = C_SIDEBAR,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = g_st.w_search_focused ? C_BORDER_HI : C_BORDER, .width = { 1, 1, 1, 1 } },
            }) {
                if (g_st.m_clicked) {
                    g_st.w_search_focused = Clay_Hovered();
                    if (g_st.w_search_focused) { g_st.search_focused = false; g_st.caret_on = true; g_st.last_caret_ns = SDL_GetTicksNS(); }
                    if (g_st.sdl_win) {
                        if (g_st.w_search_focused || g_st.search_focused) SDL_StartTextInput(g_st.sdl_win);
                        else SDL_StopTextInput(g_st.sdl_win);
                    }
                }
                bool empty = (g_st.w_search_buf[0] == '\0');
                if (empty) {
                    if (g_st.w_search_focused && g_st.caret_on) {
                        CLAY(CLAY_ID("WSCaretE"), {
                            .layout = { .sizing = { CLAY_SIZING_FIXED(1.5f), CLAY_SIZING_FIXED(14) } },
                            .backgroundColor = C_TEXT,
                        }) {}
                    }
                    CLAY_TEXT(CLAY_STRING("Search widgets"), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                } else {
                    CLAY_TEXT(cs(g_st.w_search_buf), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                    if (g_st.w_search_focused && g_st.caret_on) {
                        CLAY(CLAY_ID("WSCaret"), {
                            .layout = { .sizing = { CLAY_SIZING_FIXED(1.5f), CLAY_SIZING_FIXED(14) } },
                            .backgroundColor = C_TEXT,
                        }) {}
                    }
                }
            }
            CLAY(CLAY_ID("WSubB"), {
                .layout = { .padding = { 14, 14, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? (Clay_Color){226,226,227,255} : C_WHITE,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
            }) {
                if (Clay_Hovered() && g_st.m_clicked) SDL_OpenURL(SUBMIT_WIDGET_URL);
                CLAY_TEXT(CLAY_STRING("Submit"), { .fontId = 1, .fontSize = 12, .textColor = C_DARK_TXT });
            }
            CLAY(CLAY_ID("WCRefB"), {
                .layout = { .padding = { 12, 12, 7, 7 } },
                .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked && !g_st.w_comm_fetching) {
                    g_st.w_comm_fetching = true;
                    g_thread_unref(g_thread_new("wc", wcomm_worker, NULL));
                }
                CLAY_TEXT(CLAY_STRING("Refresh"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
            }
        }
    }

    CLAY_TEXT(CLAY_STRING("Full native .ini engine: Time, CPU, RAM, Disk, Swap, Uptime, Network, Battery, Calc, Loop, Trash, SysInfo, WebParser, AudioLevel FFT, HWMon/GPU, FolderInfo, Ping, Quote, Chameleon, MPRIS & sandboxed Lua 5.4."),
              { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });

    CLAY(CLAY_ID("WScroll"), {
        .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) }, .childGap = 14 },
        .clip = { .vertical = true, .childOffset = Clay_GetScrollOffset() },
    }) {
        int cols = 2;
        float avail = (float)(g_st.win_w - 216 - 300 - 56 - 14);
        float card_w = fmaxf(250.0f, floorf(avail / cols));

        if (g_st.w_tab == 0) {
            /* Group by uppercase group name (PURRALLAX · 4, MOND · 4) */
            guint i = 0;
            int gidx = 0;
            while (i < g_st.w_rows->len) {
                const char *gname = ((PurrWidgetRow *)g_st.w_rows->pdata[i])->group;
                guint j = i;
                while (j < g_st.w_rows->len && g_ascii_strcasecmp(((PurrWidgetRow *)g_st.w_rows->pdata[j])->group, gname) == 0) j++;
                char *up = g_ascii_strup(gname, -1);
                CLAY_TEXT(cf("%s · %u", up, j - i), { .fontId = 1, .fontSize = 11, .textColor = C_MUTED });
                g_free(up);

                int cnt = (int)(j - i);
                int rows = (cnt + cols - 1) / cols;
                for (int r = 0; r < rows; r++) {
                    CLAY(CLAY_IDI("WR", gidx * 100 + r), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 14 } }) {
                        for (int c = 0; c < cols; c++) {
                            int off = r * cols + c;
                            if (off >= cnt) break;
                            int idx = (int)i + off;
                            PurrWidgetRow *w = (PurrWidgetRow *)g_st.w_rows->pdata[idx];
                            bool sel = (g_st.w_sel == idx);
                            cairo_surface_t *img = get_cached_img(w->preview_path, w->skin_path, "wprev", 420, 220);
                            char ts[64]; trunc_str(w->title, ts, sizeof(ts), 26);
                            CLAY(CLAY_IDI("WC", idx), {
                                .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(card_w), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 10, 12 }, .childGap = 10 },
                                .backgroundColor = sel ? (Clay_Color){32,32,36,255} : C_SIDEBAR,
                                .cornerRadius = CLAY_CORNER_RADIUS(10),
                                .border = { .color = sel ? C_BORDER_SL : (Clay_Hovered() ? C_MON_BD : C_BORDER), .width = { 1, 1, 1, 1 } },
                            }) {
                                CLAY(CLAY_IDI("WP", idx), {
                                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(112) }, .padding = { 12, 12, 10, 10 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                    .backgroundColor = C_BG,
                                    .cornerRadius = CLAY_CORNER_RADIUS(7),
                                    .border = { .color = C_CHECK_BD, .width = { 1, 1, 1, 1 } },
                                }) {
                                    if (Clay_Hovered() && g_st.m_clicked) g_st.w_sel = idx;
                                    if (img) {
                                        CLAY(CLAY_IDI("WPI", idx), {
                                            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                                            .image = { .imageData = img },
                                            .userData = UD_CONTAIN,
                                        }) {}
                                    } else {
                                        CLAY(CLAY_IDI("WPIS", idx), {
                                            .layout = { .sizing = { CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20) } },
                                            .image = { .imageData = g_st.logo },
                                            .userData = UD_SPINNER_DIM,
                                        }) {}
                                    }
                                }
                                CLAY(CLAY_IDI("WF", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
                                    CLAY(CLAY_IDI("WM", idx), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 2 } }) {
                                        if (Clay_Hovered() && g_st.m_clicked) g_st.w_sel = idx;
                                        CLAY_TEXT(cf("%s", ts), { .fontId = 1, .fontSize = 13, .textColor = C_TEXT });
                                        CLAY_TEXT(cf("%s · %d meters", w->group, w->meter_count), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
                                    }
                                    CLAY(CLAY_IDI("WS", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                    if (w->is_user) {
                                        CLAY(CLAY_IDI("WCRm", idx), {
                                            .layout = { .padding = { 8, 8, 4, 4 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                            .backgroundColor = Clay_Hovered() ? C_DANGER_BG : C_CLEAR,
                                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                                            .border = { .color = Clay_Hovered() ? C_DANGER_BD : C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                                        }) {
                                            if (Clay_Hovered() && g_st.m_clicked) { g_st.w_sel = idx; g_st.confirm_remove_widget = true; }
                                            CLAY_TEXT(CLAY_STRING("Remove"), { .fontId = 0, .fontSize = 11, .textColor = Clay_Hovered() ? C_DANGER_TX : C_MUTED });
                                        }
                                        CLAY(CLAY_IDI("WCRmG", idx), { .layout = { .sizing = { CLAY_SIZING_FIXED(8), CLAY_SIZING_FIXED(1) } } }) {}
                                    }
                                    if (toggle_switch(&w->enabled, 200 + idx, true)) {
                                        purr_widgets_save(g_st.w_rows, g_st.w_edit);
                                        purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit);
                                        set_toast(w->enabled ? "Widget enabled" : "Widget hidden");
                                    }
                                }
                            }
                        }
                    }
                }
                i = j;
                gidx++;
            }
        } else {
            /* Community Widgets (exact orig_widgets_comm.png) */
            if (g_st.w_comm_fetching && g_st.w_comm_items->len == 0) {
                CLAY(CLAY_ID("WCEmptyLoad"), {
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(260) }, .childGap = 12, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                }) {
                    CLAY(CLAY_ID("WCEmptySpin"), {
                        .layout = { .sizing = { CLAY_SIZING_FIXED(28), CLAY_SIZING_FIXED(28) } },
                        .image = { .imageData = g_st.logo },
                        .userData = UD_SPINNER,
                    }) {}
                    CLAY_TEXT(CLAY_STRING("Loading community widgets…"), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                }
            } else {
                CLAY_TEXT(cf("%u community widgets available", g_st.w_comm_items->len), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
            }
            int rows = ((int)g_st.w_comm_items->len + cols - 1) / cols;
            for (int r = 0; r < rows; r++) {
                CLAY(CLAY_IDI("WCR", r), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 14 } }) {
                    for (int c = 0; c < cols; c++) {
                        int idx = r * cols + c;
                        if (idx >= (int)g_st.w_comm_items->len) break;
                        PurrCommWidget *cw = (PurrCommWidget *)g_st.w_comm_items->pdata[idx];
                        if (g_st.w_search_buf[0] && !strcasestr(cw->title, g_st.w_search_buf) && !strcasestr(cw->author, g_st.w_search_buf)) continue;
                        bool sel = (g_st.wc_sel == idx);
                        bool inst = is_comm_widget_installed(cw);
                        cairo_surface_t *img = cw->preview_url[0] ? get_cached_img(cw->preview_path, cw->preview_url, "dthumb", 420, 240) : NULL;
                        CLAY(CLAY_IDI("WCC", idx), {
                            .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(card_w), CLAY_SIZING_FIT(0) }, .padding = { 10, 10, 10, 12 }, .childGap = 10 },
                            .backgroundColor = C_SIDEBAR,
                            .cornerRadius = CLAY_CORNER_RADIUS(10),
                            .border = { .color = sel ? C_BORDER_SL : C_BORDER, .width = { 1, 1, 1, 1 } },
                        }) {
                            CLAY(CLAY_IDI("WCP", idx), {
                                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(172) }, .padding = { 10, 10, 10, 10 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                .backgroundColor = C_BG,
                                .cornerRadius = CLAY_CORNER_RADIUS(7),
                                .border = { .color = C_CHECK_BD, .width = { 1, 1, 1, 1 } },
                            }) {
                                if (Clay_Hovered() && g_st.m_clicked) g_st.wc_sel = idx;
                                if (img) {
                                    CLAY(CLAY_IDI("WCPI", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                                        .image = { .imageData = img },
                                        .userData = UD_CONTAIN,
                                    }) {}
                                } else {
                                    CLAY(CLAY_IDI("WCPIS", idx), {
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(20), CLAY_SIZING_FIXED(20) } },
                                        .image = { .imageData = g_st.logo },
                                        .userData = UD_SPINNER_DIM,
                                    }) {}
                                }
                            }
                            CLAY(CLAY_IDI("WCF", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
                                CLAY(CLAY_IDI("WCM", idx), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 2 } }) {
                                    CLAY_TEXT(cs(cw->title), { .fontId = 1, .fontSize = 13, .textColor = C_TEXT });
                                    CLAY_TEXT(cf("%s · %s · %d meters", cw->author, cw->license, cw->meter_count), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
                                }
                                CLAY(CLAY_IDI("WCSp", idx), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                                bool is_inst_now = (g_st.w_comm_installing && strcmp(g_st.w_comm_inst_id, cw->id) == 0);
                                CLAY(CLAY_IDI("WCI", idx), {
                                    .layout = { .padding = { 14, 14, 6, 6 }, .childGap = 6, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                    .backgroundColor = (inst || is_inst_now) ? C_CARD : (Clay_Hovered() ? (Clay_Color){226,226,227,255} : C_WHITE),
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                    .border = { .color = (inst || is_inst_now) ? C_BORDER_CT : C_CLEAR, .width = (inst || is_inst_now) ? (Clay_BorderWidth){1,1,1,1} : (Clay_BorderWidth){0} },
                                }) {
                                    if (!inst && !g_st.w_comm_installing && Clay_Hovered() && g_st.m_clicked) {
                                        PurrCommWidget *cp = g_new(PurrCommWidget, 1); *cp = *cw;
                                        g_st.w_comm_installing = true;
                                        g_strlcpy(g_st.w_comm_inst_id, cw->id, sizeof(g_st.w_comm_inst_id));
                                        set_toast("Downloading widget…");
                                        g_thread_unref(g_thread_new("wci", wcomm_inst_worker, cp));
                                    }
                                    if (is_inst_now) {
                                        CLAY(CLAY_IDI("WCISp", idx), {
                                            .layout = { .sizing = { CLAY_SIZING_FIXED(12), CLAY_SIZING_FIXED(12) } },
                                            .image = { .imageData = g_st.logo },
                                            .userData = UD_SPINNER,
                                        }) {}
                                    }
                                    CLAY_TEXT(is_inst_now ? CLAY_STRING("Installing…") : (inst ? CLAY_STRING("Installed") : CLAY_STRING("Install")),
                                              { .fontId = 1, .fontSize = 12, .textColor = (inst || is_inst_now) ? C_TEXT : C_DARK_TXT });
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

static void build_widgets_inspector(void) {
    if (g_st.w_tab == 1) {
        /* Community Widget Inspector (exact orig_widgets_comm.png) */
        PurrCommWidget *cw = (g_st.wc_sel >= 0 && g_st.wc_sel < (int)g_st.w_comm_items->len)
            ? (PurrCommWidget *)g_st.w_comm_items->pdata[g_st.wc_sel] : NULL;
        if (!cw) { CLAY_TEXT(CLAY_STRING("Select a widget"), { .fontId = 0, .fontSize = 15, .textColor = C_MUTED }); return; }
        cairo_surface_t *img = cw->preview_url[0] ? get_cached_img(cw->preview_path, cw->preview_url, "dthumb", 420, 260) : NULL;
        CLAY_TEXT(cs(cw->title), { .fontId = 0, .fontSize = 16, .textColor = C_TEXT });
        CLAY(CLAY_ID("WCIP"), {
            .layout = { .sizing = { CLAY_SIZING_FIXED(264), CLAY_SIZING_FIXED(340) }, .padding = { 12, 12, 12, 12 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = C_BG,
            .cornerRadius = CLAY_CORNER_RADIUS(8),
            .border = { .color = C_CHECK_BD, .width = { 1, 1, 1, 1 } },
        }) {
            if (img) CLAY(CLAY_ID("WCIPI"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
                .image = { .imageData = img },
                .userData = UD_CONTAIN,
            }) {}
        }
        if (cw->desc[0]) CLAY_TEXT(cs(cw->desc), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
        CLAY_TEXT(cf("Author: %s\nLicense: %s\nPack: %s · %d meters\nSize: %ld B · Format: .rmskin",
                     cw->author, cw->license, cw->pack, cw->meter_count, cw->size_bytes),
                  { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
        CLAY(CLAY_ID("WCISp"), { .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0) } } }) {}
        CLAY(CLAY_ID("WCInstB"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(36) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? (Clay_Color){226,226,227,255} : C_WHITE,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
        }) {
            if (Clay_Hovered() && g_st.m_clicked) {
                PurrCommWidget *cp = g_new(PurrCommWidget, 1); *cp = *cw;
                set_toast("Downloading widget…");
                g_thread_unref(g_thread_new("wci", wcomm_inst_worker, cp));
            }
            CLAY_TEXT(CLAY_STRING("Install Copy"), { .fontId = 1, .fontSize = 13, .textColor = C_DARK_TXT });
        }
        CLAY(CLAY_ID("WCCfgB"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
        }) {
            if (Clay_Hovered() && g_st.m_clicked) g_st.w_tab = 0;
            CLAY_TEXT(CLAY_STRING("Configure in Installed"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
        }
        return;
    }

    PurrWidgetRow *r = (g_st.w_sel >= 0 && g_st.w_sel < (int)g_st.w_rows->len)
        ? (PurrWidgetRow *)g_st.w_rows->pdata[g_st.w_sel] : NULL;
    if (!r) { CLAY_TEXT(CLAY_STRING("Select a widget"), { .fontId = 0, .fontSize = 16, .textColor = C_TEXT }); return; }

    cairo_surface_t *img = get_cached_img(r->preview_path, r->skin_path, "wprev", 420, 220);
    CLAY(CLAY_ID("WITRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
        CLAY_TEXT(r->version[0] ? cf("%s v%s", r->title, r->version) : cs(r->title), { .fontId = 0, .fontSize = 16, .textColor = C_TEXT });
        CLAY(CLAY_ID("WITSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
        if (r->is_user) {
            CLAY(CLAY_ID("WRmBtn"), {
                .layout = { .padding = { 10, 10, 4, 4 } },
                .backgroundColor = Clay_Hovered() ? C_DANGER_BG : C_CLEAR,
                .cornerRadius = CLAY_CORNER_RADIUS(5),
                .border = { .color = Clay_Hovered() ? C_DANGER_BD : C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked) g_st.confirm_remove_widget = true;
                CLAY_TEXT(CLAY_STRING("Remove"), { .fontId = 0, .fontSize = 12, .textColor = Clay_Hovered() ? C_DANGER_TX : C_MUTED });
            }
        }
    }
    CLAY(CLAY_ID("WIP"), {
        .layout = { .sizing = { CLAY_SIZING_FIXED(264), CLAY_SIZING_FIXED(112) }, .padding = { 8, 8, 8, 8 }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
        .backgroundColor = C_BG,
        .cornerRadius = CLAY_CORNER_RADIUS(8),
        .border = { .color = C_CHECK_BD, .width = { 1, 1, 1, 1 } },
    }) {
        if (img) CLAY(CLAY_ID("WIPI"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
            .image = { .imageData = img },
            .userData = UD_CONTAIN,
        }) {}
    }
    CLAY(CLAY_ID("WIMeta"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 2 } }) {
        CLAY_TEXT(cf("Author: %s", r->author), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
        if (r->desc[0]) CLAY_TEXT(cs(r->desc), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
    }

    /* Title & Group display boxes matching orig_widgets.png */
    CLAY(CLAY_ID("WTitleL"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
        CLAY_TEXT(CLAY_STRING("Title"), { .fontId = 0, .fontSize = 12, .textColor = C_SUB });
        CLAY(CLAY_ID("WTitleBox"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = C_SIDEBAR,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
        }) { CLAY_TEXT(cs(r->title), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT }); }
    }
    CLAY(CLAY_ID("WGrpL"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
        CLAY_TEXT(CLAY_STRING("Group"), { .fontId = 0, .fontSize = 12, .textColor = C_SUB });
        CLAY(CLAY_ID("WGrpRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 6 } }) {
            CLAY(CLAY_ID("WGrpBox"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = C_SIDEBAR,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
            }) { CLAY_TEXT(cs(r->group), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT }); }
            CLAY(CLAY_ID("WSaveB"), {
                .layout = { .sizing = { CLAY_SIZING_FIXED(54), CLAY_SIZING_FIXED(34) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked) { purr_widgets_save(g_st.w_rows, g_st.w_edit); set_toast("Saved widget"); }
                CLAY_TEXT(CLAY_STRING("Save"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
            }
        }
    }

    /* Anchor dropdown (opens real floating popup menu!) */
    CLAY(CLAY_ID("WAnch"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
        CLAY_TEXT(CLAY_STRING("Anchor"), { .fontId = 0, .fontSize = 12, .textColor = C_SUB });
        CLAY(CLAY_ID("WAnchB"), {
            .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
            .backgroundColor = Clay_Hovered() ? C_HOVER : C_BG,
            .cornerRadius = CLAY_CORNER_RADIUS(6),
            .border = { .color = g_st.anchor_menu_open ? C_BORDER_HI : C_BORDER, .width = { 1, 1, 1, 1 } },
        }) {
            if (Clay_Hovered() && g_st.m_clicked) g_st.anchor_menu_open = !g_st.anchor_menu_open;
            CLAY_TEXT(cs(anchor_label(r->anchor)), { .fontId = 1, .fontSize = 12, .textColor = C_TEXT });
            CLAY(CLAY_ID("WAnchSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
            if (g_st.icons_sub[ICO_CHEVRON_DOWN]) CLAY(CLAY_ID("WAnchCh"), { .layout = { .sizing = { CLAY_SIZING_FIXED(14), CLAY_SIZING_FIXED(14) } }, .image = { .imageData = g_st.icons_sub[ICO_CHEVRON_DOWN] } }) {}
            if (g_st.anchor_menu_open) {
                CLAY(CLAY_ID("WAnchMenu"), {
                    .floating = {
                        .attachTo = CLAY_ATTACH_TO_PARENT,
                        .attachPoints = { CLAY_ATTACH_POINT_LEFT_TOP, CLAY_ATTACH_POINT_LEFT_BOTTOM },
                        .offset = { 0, 4 },
                        .zIndex = 60,
                    },
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(264), CLAY_SIZING_FIT(0) },
                        .padding = { 4, 4, 4, 4 },
                        .childGap = 1,
                    },
                    .backgroundColor = (Clay_Color){ 27, 27, 31, 255 },
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = (Clay_Color){ 255, 255, 255, 28 }, .width = { 1, 1, 1, 1 } },
                }) {
                    for (int ai = 0; ai < 9; ai++) {
                        bool is_sel = (strcmp(r->anchor, ANCHOR_KEYS[ai]) == 0);
                        CLAY(CLAY_IDI("WAnchOpt", ai), {
                            .layout = {
                                .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(28) },
                                .padding = { 8, 10, 0, 0 },
                                .childGap = 8,
                                .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER },
                            },
                            .backgroundColor = Clay_Hovered() ? (Clay_Color){ 255, 255, 255, 20 }
                                             : (is_sel ? (Clay_Color){ 255, 255, 255, 11 } : C_CLEAR),
                            .cornerRadius = CLAY_CORNER_RADIUS(5),
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) {
                                g_strlcpy(r->anchor, ANCHOR_KEYS[ai], sizeof(r->anchor));
                                if (strcmp(ANCHOR_KEYS[ai], "center") == 0) { r->x = 0; r->y = 0; }
                                purr_widgets_save(g_st.w_rows, g_st.w_edit);
                                purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit);
                                g_st.anchor_menu_open = false;
                            }
                            CLAY(CLAY_IDI("WAnchCk", ai), {
                                .layout = { .sizing = { CLAY_SIZING_FIXED(12), CLAY_SIZING_FIXED(12) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                            }) {
                                if (is_sel && g_st.icons_hi[ICO_CHECK]) {
                                    CLAY(CLAY_IDI("WAnchCkI", ai), {
                                        .layout = { .sizing = { CLAY_SIZING_FIXED(12), CLAY_SIZING_FIXED(12) } },
                                        .image = { .imageData = g_st.icons_hi[ICO_CHECK] },
                                    }) {}
                                }
                            }
                            CLAY_TEXT(cs(ANCHOR_NAMES[ai]), { .fontId = is_sel ? 1 : 0, .fontSize = 12, .textColor = is_sel ? C_WHITE : C_TEXT });
                        }
                    }
                }
            }
        }
    }

    /* X / Y offset steppers side-by-side matching orig_widgets.png */
    CLAY(CLAY_ID("WPosRow"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8 } }) {
        int *vals[2] = { &r->x, &r->y };
        const char *lbls[2] = { "X offset (px)", "Y offset (px)" };
        for (int k = 0; k < 2; k++) {
            CLAY(CLAY_IDI("WPC", k), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 4 } }) {
                CLAY_TEXT(cs(lbls[k]), { .fontId = 0, .fontSize = 12, .textColor = C_SUB });
                CLAY(CLAY_IDI("WPB", k), {
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(32) }, .padding = { 8, 2, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                    .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
                }) {
                    CLAY_TEXT(cf("%d", *vals[k]), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                    CLAY(CLAY_IDI("WPS", k), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY(CLAY_IDI("WPM", k), { .layout = { .sizing = { CLAY_SIZING_FIXED(26), CLAY_SIZING_FIXED(26) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } }, .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CLEAR, .cornerRadius = CLAY_CORNER_RADIUS(4) }) {
                        if (Clay_Hovered() && g_st.m_clicked) { *vals[k] -= 4; purr_widgets_save(g_st.w_rows, g_st.w_edit); purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit); }
                        CLAY_TEXT(CLAY_STRING("−"), { .fontId = 0, .fontSize = 14, .textColor = C_TEXT });
                    }
                    CLAY(CLAY_IDI("WPP", k), { .layout = { .sizing = { CLAY_SIZING_FIXED(26), CLAY_SIZING_FIXED(26) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } }, .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CLEAR, .cornerRadius = CLAY_CORNER_RADIUS(4) }) {
                        if (Clay_Hovered() && g_st.m_clicked) { *vals[k] += 4; purr_widgets_save(g_st.w_rows, g_st.w_edit); purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit); }
                        CLAY_TEXT(CLAY_STRING("+"), { .fontId = 0, .fontSize = 14, .textColor = C_TEXT });
                    }
                }
            }
        }
    }

    if (slider_ctrl("Opacity", &r->opacity_pct, 10, 100, "", 10, true)) { purr_widgets_save(g_st.w_rows, g_st.w_edit); purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit); }
    if (slider_ctrl("Width Scale", &r->scale_x_pct, 50, 400, "%", 11, false)) { r->scale_pct = r->scale_x_pct; purr_widgets_save(g_st.w_rows, g_st.w_edit); purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit); }
    if (slider_ctrl("Height Scale", &r->scale_y_pct, 50, 400, "%", 12, false)) { purr_widgets_save(g_st.w_rows, g_st.w_edit); purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit); }
    if (toggle_row_pad("Click-through", &r->click_through, 50, true, true, 0, 32)) { purr_widgets_save(g_st.w_rows, g_st.w_edit); purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit); }
}

/* ---------------- Settings Page (exact orig_settings.png & orig_settings_bot.png) ---------------- */
static void build_settings_center(void) {
    CLAY(CLAY_ID("SScroll"), {
        .layout = {
            .layoutDirection = CLAY_TOP_TO_BOTTOM,
            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) },
            .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_TOP },
        },
        .clip = { .vertical = true, .childOffset = g_st.has_force_scroll ? (Clay_Vector2){ 0, g_st.force_scroll_y } : Clay_GetScrollOffset() },
    }) {
        CLAY(CLAY_ID("SClamp"), {
            .layout = {
                .layoutDirection = CLAY_TOP_TO_BOTTOM,
                .sizing = { CLAY_SIZING_FIXED(640), CLAY_SIZING_FIT(0) },
                .padding = { 28, 28, 28, 32 },
                .childGap = 24,
            },
        }) {
            CLAY_TEXT(CLAY_STRING("Settings"), { .fontId = 0, .fontSize = 20, .textColor = C_TEXT });

            /* Section: Displays */
            CLAY(CLAY_ID("SecDisp"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 10 } }) {
                CLAY_TEXT(CLAY_STRING("Displays"), { .fontId = 1, .fontSize = 13, .textColor = C_SUB });
                CLAY(CLAY_ID("DCard"), {
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
                }) {
                    /* Visual Monitor Diagram (exact orig_settings.png!) */
                    CLAY(CLAY_ID("MDiag"), {
                        .layout = {
                            .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                            .padding = { 0, 0, 26, 22 },
                            .childGap = 18,
                            .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_BOTTOM },
                        },
                        .border = { .color = C_BORDER, .width = { .bottom = 1 } },
                    }) {
                        int n = g_st.num_displays > 0 ? g_st.num_displays : 1;
                        for (int i = 0; i < n; i++) {
                            CLAY(CLAY_IDI("MonW", i), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } } }) {
                                CLAY(CLAY_IDI("MonR", i), {
                                    .layout = { .sizing = { CLAY_SIZING_FIXED(i == 0 ? 148 : 120), CLAY_SIZING_FIXED(i == 0 ? 88 : 72) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                                    .backgroundColor = C_CARD,
                                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                                    .border = { .color = C_MON_BD, .width = { 1, 1, 1, 1 } },
                                }) {
                                    CLAY_TEXT(cf("%d", i + 1), { .fontId = 1, .fontSize = 12, .textColor = C_SUB });
                                }
                                Clay_String cap = (g_st.num_displays > 0)
                                    ? cf("Display %d — %d×%d", i + 1, g_st.displays[i].w, g_st.displays[i].h)
                                    : cs("Display 1");
                                CLAY_TEXT(cap, { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                            }
                        }
                    }
                    int pick = 0;
                    const char *arrs[3] = { "Per display", "Span", "Duplicate" };
                    if (seg_row("Arrangement mode", arrs, 3, g_st.cfg.arrangement, &pick, 2, true)) {
                        g_strlcpy(g_st.cfg.arrangement, arrs[pick], sizeof(g_st.cfg.arrangement));
                        purr_cfg_save(&g_st.cfg);
                        purr_cfg_write_display_conf(&g_st.cfg);
                    }
                }
            }

            /* Section: Playback */
            CLAY(CLAY_ID("SecPlay"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 10 } }) {
                CLAY_TEXT(CLAY_STRING("Playback"), { .fontId = 1, .fontSize = 13, .textColor = C_SUB });
                CLAY(CLAY_ID("PCard"), {
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
                }) {
                    if (toggle_row_pad("Start on login", &g_st.cfg.autostart, 7, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); purr_cfg_sync_autostart(g_st.cfg.autostart); }
                    if (toggle_row_pad("Pause when fullscreen", &g_st.cfg.pause_fullscreen, 1, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); purr_ipc_broadcast(g_st.cfg.pause_fullscreen ? "policy fullscreen on" : "policy fullscreen off", NULL, 0); }
                    if (toggle_row_pad("Pause when covered", &g_st.cfg.pause_covered, 2, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); purr_ipc_broadcast(g_st.cfg.pause_covered ? "policy occluded on" : "policy occluded off", NULL, 0); }
                    if (toggle_row_pad("Pause on battery saver", &g_st.cfg.pause_battery, 3, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); purr_ipc_broadcast(g_st.cfg.pause_battery ? "policy battery on" : "policy battery off", NULL, 0); }
                    if (toggle_row_pad("Pause when locked", &g_st.cfg.pause_locked, 4, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); purr_ipc_broadcast(g_st.cfg.pause_locked ? "policy locked on" : "policy locked off", NULL, 0); }
                    if (toggle_row_pad("Keep static wallpaper underneath", &g_st.cfg.static_fallback, 5, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); if (!g_st.cfg.static_fallback) purr_restore_orig_gnome_bg(&g_st.cfg); else purr_apply_multi_static_bg(&g_st.cfg); }
                    if (toggle_row_pad("Optimize 4K video for 1080p (saves RAM)", &g_st.cfg.downscale_1080p, 6, true, false, 16, 46)) { purr_cfg_save(&g_st.cfg); }
                    int pick = 0;
                    const char *fps[4] = { "24", "30", "60", "Auto" };
                    if (seg_row("Frame rate cap", fps, 4, g_st.cfg.fps_cap, &pick, 3, true)) {
                        g_strlcpy(g_st.cfg.fps_cap, fps[pick], sizeof(g_st.cfg.fps_cap));
                        purr_cfg_save(&g_st.cfg);
                        char c[64]; snprintf(c, sizeof(c), "config fps %s", strcmp(fps[pick], "Auto") == 0 ? "0" : fps[pick]);
                        purr_ipc_broadcast(c, NULL, 0);
                    }
                }
            }

            /* Section: Appearance */
            CLAY(CLAY_ID("SecApp"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 10 } }) {
                CLAY_TEXT(CLAY_STRING("Appearance"), { .fontId = 1, .fontSize = 13, .textColor = C_SUB });
                CLAY(CLAY_ID("ACard"), {
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) } },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
                }) {
                    if (toggle_row_pad("Translucent top bar and dock", &g_st.cfg.translucent_bars, 8, true, false, 16, 46)) {
                        if (!g_st.cfg.translucent_bars) g_st.cfg.dynamic_blur = false;
                        purr_cfg_save(&g_st.cfg); purr_push_bars_ipc(&g_st.cfg);
                    }
                    if (toggle_row_pad("Dynamic bar blur", &g_st.cfg.dynamic_blur, 9, g_st.cfg.translucent_bars, true, 16, 46)) {
                        purr_cfg_save(&g_st.cfg); purr_push_bars_ipc(&g_st.cfg);
                    }
                }
            }

            /* Section: Storage */
            CLAY(CLAY_ID("SecSto"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 10 } }) {
                CLAY_TEXT(CLAY_STRING("Storage"), { .fontId = 1, .fontSize = 13, .textColor = C_SUB });
                CLAY(CLAY_ID("StCard"), {
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(64) }, .padding = { 16, 16, 0, 0 }, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(8),
                    .border = { .color = C_BORDER, .width = { 1, 1, 1, 1 } },
                }) {
                    CLAY(CLAY_ID("StMeta"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 2 } }) {
                        CLAY_TEXT(CLAY_STRING("Wallpaper folder"), { .fontId = 0, .fontSize = 13, .textColor = C_TEXT });
                        CLAY_TEXT(cs(g_st.cfg.wallpaper_dir), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                    }
                    CLAY(CLAY_ID("StSp"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                    CLAY(CLAY_ID("StChg"), {
                        .layout = { .padding = { 14, 14, 7, 7 } },
                        .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                        .cornerRadius = CLAY_CORNER_RADIUS(6),
                        .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                    }) {
                        if (Clay_Hovered() && g_st.m_clicked && g_st.sdl_win)
                            SDL_ShowOpenFolderDialog(on_folder_cb, NULL, g_st.sdl_win, g_st.cfg.wallpaper_dir, false);
                        CLAY_TEXT(CLAY_STRING("Change"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                    }
                }
            }
        }
    }
}

/* ---------------- Root Layout ---------------- */
static Clay_RenderCommandArray build_ui(float dt) {
    g_fstr_i = 0;
    Clay_BeginLayout();

    CLAY(CLAY_ID("Root"), {
        .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
        .backgroundColor = C_BG,
    }) {
        /* Exact 216px Sidebar */
        CLAY(CLAY_ID("Sidebar"), {
            .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(216), CLAY_SIZING_GROW(0) }, .padding = { 12, 12, 20, 14 }, .childGap = 3 },
            .backgroundColor = C_SIDEBAR,
            .border = { .color = C_BORDER, .width = { .right = 1 } },
        }) {
            CLAY(CLAY_ID("Brand"), { .layout = { .padding = { 4, 4, 2, 22 }, .childGap = 10, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } } }) {
                CLAY(CLAY_ID("Logo"), { .layout = { .sizing = { CLAY_SIZING_FIXED(28), CLAY_SIZING_FIXED(28) } }, .cornerRadius = CLAY_CORNER_RADIUS(7), .image = { .imageData = g_st.logo } }) {}
                CLAY(CLAY_ID("BTxt"), { .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .childGap = 1 } }) {
                    CLAY_TEXT(CLAY_STRING("Purrallax"), { .fontId = 2, .fontSize = 15, .textColor = C_TEXT });
                    CLAY_TEXT(CLAY_STRING("Wallpaper Studio"), { .fontId = 0, .fontSize = 11, .textColor = C_MUTED });
                }
            }
            const char *nlabels[4] = { "Library", "Community", "Widgets", "Settings" };
            int nicos[4] = { ICO_LIBRARY, ICO_COMMUNITY, ICO_WIDGETS, ICO_SETTINGS };
            for (int i = 0; i < 4; i++) {
                bool a = (g_st.tab == i);
                CLAY(CLAY_IDI("Nav", i), {
                    .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .padding = { 10, 10, 0, 0 }, .childGap = 10, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                    .backgroundColor = a ? C_ACTIVE : (Clay_Hovered() ? C_HOVER : C_CLEAR),
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) {
                    if (Clay_Hovered() && g_st.m_clicked) {
                        if (g_st.tab != i) prev_stop();
                        g_st.tab = i;
                        g_st.disp_menu_open = false;
                        g_st.anchor_menu_open = false;
                        if (i == 1 && !g_st.disc_loaded) { g_st.disc_loaded = true; start_disc_fetch(false); }
                        if (i == 2) purr_widgets_load(g_st.w_rows, &g_st.w_edit);
                    }
                    cairo_surface_t *ic = a ? g_st.icons_hi[nicos[i]] : g_st.icons_dim[nicos[i]];
                    if (ic) CLAY(CLAY_IDI("NI", i), { .layout = { .sizing = { CLAY_SIZING_FIXED(16), CLAY_SIZING_FIXED(16) } }, .image = { .imageData = ic } }) {}
                    CLAY_TEXT(cs(nlabels[i]), { .fontId = a ? 1 : 0, .fontSize = 13, .textColor = a ? C_WHITE : C_MUTED });
                }
            }
            CLAY(CLAY_ID("SbSp"), { .layout = { .sizing = { CLAY_SIZING_FIXED(1), CLAY_SIZING_GROW(0) } } }) {}
            CLAY(CLAY_ID("AddB"), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(34) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CLEAR,
                .cornerRadius = CLAY_CORNER_RADIUS(6),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                if (Clay_Hovered() && g_st.m_clicked && g_st.sdl_win)
                    SDL_ShowOpenFileDialog(on_add_file_cb, NULL, g_st.sdl_win, NULL, 0, NULL, false);
                if (g_st.icons_sub[ICO_PLUS]) CLAY(CLAY_ID("AIco"), { .layout = { .sizing = { CLAY_SIZING_FIXED(15), CLAY_SIZING_FIXED(15) } }, .image = { .imageData = g_st.icons_sub[ICO_PLUS] } }) {}
                CLAY_TEXT(CLAY_STRING("Add"), { .fontId = 0, .fontSize = 13, .textColor = C_SUB });
            }
        }

        /* Right Content Area (Edge-to-edge Page + Full-height Inspector) */
        CLAY(CLAY_ID("RightArea"), {
            .layout = { .layoutDirection = CLAY_LEFT_TO_RIGHT, .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) } },
        }) {
            bool show_comm_insp = (g_st.tab == 1 && g_st.disc_sel >= 0 && g_st.disc_sel < (int)g_st.disc_items->len);
            CLAY(CLAY_ID("Center"), {
                .layout = {
                    .layoutDirection = CLAY_TOP_TO_BOTTOM,
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0) },
                    /* Give Community extra top clearance when inspector is closed so header controls
                     * never sit behind the floating top-right - □ × window buttons! */
                    .padding = g_st.tab == 3 ? (Clay_Padding){ 0, 0, 0, 0 }
                             : (g_st.tab == 1 && !show_comm_insp) ? (Clay_Padding){ 28, 28, 44, 20 }
                             : (Clay_Padding){ 28, 28, 24, 20 },
                    .childGap = 16,
                },
            }) {
                if (g_st.tab == 0) build_library_center();
                else if (g_st.tab == 1) build_community_center();
                else if (g_st.tab == 2) build_widgets_center();
                else build_settings_center();
            }

            if (g_st.tab == 0 || g_st.tab == 2 || show_comm_insp) {
                CLAY(CLAY_ID("Insp"), {
                    .layout = {
                        .layoutDirection = CLAY_TOP_TO_BOTTOM,
                        .sizing = { CLAY_SIZING_FIXED(300), CLAY_SIZING_GROW(0) },
                        .padding = g_st.tab == 2 ? (Clay_Padding){ 18, 18, 48, 14 } : (Clay_Padding){ 18, 18, 48, 20 },
                        .childGap = g_st.tab == 2 ? 10 : 12,
                    },
                    .backgroundColor = C_SIDEBAR,
                    .border = { .color = C_BORDER, .width = { .left = 1 } },
                }) {
                    if (g_st.tab == 0) build_library_inspector();
                    else if (g_st.tab == 1) build_community_inspector();
                    else build_widgets_inspector();
                }
            }
        }

        build_window_controls_floating();

        /* Floating Try-on-Desktop bar (Keep / Revert) */
        if (g_st.try_active) {
            CLAY(CLAY_ID("TryBar"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_BOTTOM, CLAY_ATTACH_POINT_CENTER_BOTTOM }, .offset = { 0, -24 }, .zIndex = 50 },
                .layout = { .padding = { 16, 10, 8, 8 }, .childGap = 10, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = (Clay_Color){ 28, 28, 32, 248 },
                .cornerRadius = CLAY_CORNER_RADIUS(10),
                .border = { .color = C_BORDER_HI, .width = { 1, 1, 1, 1 } },
            }) {
                char tt[48]; trunc_str(g_st.try_title, tt, sizeof(tt), 26);
                CLAY_TEXT(cf("Trying \"%s\" on desktop", tt), { .fontId = 1, .fontSize = 12, .textColor = C_TEXT });
                CLAY(CLAY_ID("TryKeep"), {
                    .layout = { .padding = { 12, 12, 6, 6 } },
                    .backgroundColor = C_WHITE,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                }) {
                    if (Clay_Hovered() && g_st.m_clicked) {
                        if (g_st.try_is_remote && g_st.try_tmp_path[0] && g_st.try_filename[0]) {
                            char *dst = g_build_filename(g_st.cfg.wallpaper_dir, g_st.try_filename, NULL);
                            char *av[] = { "cp", "-f", g_st.try_tmp_path, dst, NULL };
                            g_spawn_sync(NULL, av, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, NULL, NULL, NULL);
                            unlink(g_st.try_tmp_path);
                            g_strlcpy(g_st.cfg.last_media, dst, sizeof(g_st.cfg.last_media));
                            purr_cfg_save(&g_st.cfg);
                            g_free(dst);
                            purr_scan_library(&g_st.cfg, g_st.lib_items);
                        }
                        g_st.try_active = false;
                        set_toast("Saved wallpaper to desktop");
                    }
                    CLAY_TEXT(g_st.try_is_remote ? CLAY_STRING("Save & Keep") : CLAY_STRING("Keep"),
                              { .fontId = 1, .fontSize = 12, .textColor = C_DARK_TXT });
                }
                CLAY(CLAY_ID("TryRev"), {
                    .layout = { .padding = { 12, 12, 6, 6 } },
                    .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                    .cornerRadius = CLAY_CORNER_RADIUS(6),
                    .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                }) {
                    if (Clay_Hovered() && g_st.m_clicked) {
                        RevertJob *rj = g_new0(RevertJob, 1);
                        g_strlcpy(rj->prev_m, g_st.try_prev_media, sizeof(rj->prev_m));
                        g_strlcpy(rj->prev_d, g_st.try_prev_depth, sizeof(rj->prev_d));
                        g_strlcpy(rj->prev_k, g_st.try_prev_kind, sizeof(rj->prev_k));
                        g_strlcpy(rj->tmp, g_st.try_tmp_path, sizeof(rj->tmp));
                        rj->is_remote = g_st.try_is_remote;
                        g_st.try_active = false;
                        g_thread_unref(g_thread_new("try_rev", try_revert_worker, rj));
                    }
                    CLAY_TEXT(CLAY_STRING("Revert"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                }
            }
        } else if (g_st.dl_active) {
            CLAY(CLAY_ID("DlPill"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_BOTTOM, CLAY_ATTACH_POINT_CENTER_BOTTOM }, .offset = { 0, -24 }, .zIndex = 50 },
                .layout = { .padding = { 14, 16, 9, 9 }, .childGap = 10, .childAlignment = { CLAY_ALIGN_X_LEFT, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = (Clay_Color){ 28, 28, 32, 248 },
                .cornerRadius = CLAY_CORNER_RADIUS(8),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                CLAY(CLAY_ID("DlPillLdr"), {
                    .layout = { .sizing = { CLAY_SIZING_FIXED(18), CLAY_SIZING_FIXED(18) } },
                    .image = { .imageData = g_st.logo },
                    .userData = UD_LOGO_SPIN,
                }) {}
                char dt[48]; trunc_str(g_st.dl_title, dt, sizeof(dt), 24);
                Clay_String msg = g_st.dl_pct >= 0
                    ? cf("%s %s · %d%% (%.1f MB)", g_st.dl_is_try ? "Previewing" : "Downloading", dt, g_st.dl_pct, g_st.dl_now_mb)
                    : cf("%s %s · %.1f MB", g_st.dl_is_try ? "Previewing" : "Downloading", dt, g_st.dl_now_mb);
                CLAY_TEXT(msg, { .fontId = 1, .fontSize = 12, .textColor = C_WHITE });
            }
        }

        /* Toast pill */
        if (!g_st.try_active && !g_st.dl_active && g_st.toast_t > 0.0f && g_st.toast_msg[0]) {
            CLAY(CLAY_ID("Toast"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_BOTTOM, CLAY_ATTACH_POINT_CENTER_BOTTOM }, .offset = { 0, -24 } },
                .layout = { .padding = { 18, 18, 10, 10 } },
                .backgroundColor = (Clay_Color){ 34, 34, 38, 248 },
                .cornerRadius = CLAY_CORNER_RADIUS(8),
                .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
            }) {
                CLAY_TEXT(cs(g_st.toast_msg), { .fontId = 1, .fontSize = 12, .textColor = C_WHITE });
            }
        }

        /* Remove widget confirm modal */
        if (g_st.confirm_remove_widget && g_st.w_sel >= 0 && g_st.w_sel < (int)g_st.w_rows->len) {
            PurrWidgetRow *wr = (PurrWidgetRow *)g_st.w_rows->pdata[g_st.w_sel];
            CLAY(CLAY_ID("WModalBg"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_CENTER, CLAY_ATTACH_POINT_CENTER_CENTER } },
                .layout = { .sizing = { CLAY_SIZING_FIXED((float)g_st.win_w), CLAY_SIZING_FIXED((float)g_st.win_h) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = C_DIM,
            }) {
                CLAY(CLAY_ID("WModal"), {
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(360), CLAY_SIZING_FIT(0) }, .padding = { 24, 24, 22, 20 }, .childGap = 14 },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(12),
                    .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                }) {
                    CLAY_TEXT(cf("Remove \"%s\"?", wr->title), { .fontId = 1, .fontSize = 15, .textColor = C_TEXT });
                    CLAY_TEXT(CLAY_STRING("This removes the installed widget skin pack from disk."), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                    CLAY(CLAY_ID("WMR"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_RIGHT, CLAY_ALIGN_Y_CENTER } } }) {
                        CLAY(CLAY_ID("WMCancel"), {
                            .layout = { .padding = { 14, 14, 7, 7 } },
                            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) g_st.confirm_remove_widget = false;
                            CLAY_TEXT(CLAY_STRING("Cancel"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                        }
                        CLAY(CLAY_ID("WMDel"), {
                            .layout = { .padding = { 14, 14, 7, 7 } },
                            .backgroundColor = C_DANGER_BG,
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .border = { .color = C_DANGER_BD, .width = { 1, 1, 1, 1 } },
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) {
                                bool ok = purr_widgets_remove(wr);
                                g_st.confirm_remove_widget = false;
                                if (ok) {
                                    purr_widgets_load(g_st.w_rows, &g_st.w_edit);
                                    g_st.w_sel = g_st.w_rows->len > 0 ? (g_st.w_sel < (int)g_st.w_rows->len ? g_st.w_sel : (int)g_st.w_rows->len - 1) : -1;
                                    purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit);
                                    set_toast("Removed widget");
                                } else {
                                    set_toast("Could not remove widget");
                                }
                            }
                            CLAY_TEXT(CLAY_STRING("Remove"), { .fontId = 1, .fontSize = 12, .textColor = C_DANGER_TX });
                        }
                    }
                }
            }
        }

        /* Remove confirm modal */
        if (g_st.confirm_remove && g_st.lib_sel >= 0 && g_st.lib_sel < (int)g_st.lib_items->len) {
            PurrLibItem *sel = (PurrLibItem *)g_st.lib_items->pdata[g_st.lib_sel];
            CLAY(CLAY_ID("ModalBg"), {
                .floating = { .attachTo = CLAY_ATTACH_TO_ROOT, .attachPoints = { CLAY_ATTACH_POINT_CENTER_CENTER, CLAY_ATTACH_POINT_CENTER_CENTER } },
                .layout = { .sizing = { CLAY_SIZING_FIXED((float)g_st.win_w), CLAY_SIZING_FIXED((float)g_st.win_h) }, .childAlignment = { CLAY_ALIGN_X_CENTER, CLAY_ALIGN_Y_CENTER } },
                .backgroundColor = C_DIM,
            }) {
                CLAY(CLAY_ID("Modal"), {
                    .layout = { .layoutDirection = CLAY_TOP_TO_BOTTOM, .sizing = { CLAY_SIZING_FIXED(360), CLAY_SIZING_FIT(0) }, .padding = { 24, 24, 22, 20 }, .childGap = 14 },
                    .backgroundColor = C_SIDEBAR,
                    .cornerRadius = CLAY_CORNER_RADIUS(12),
                    .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                }) {
                    CLAY_TEXT(cf("Remove \"%s\"?", sel->title), { .fontId = 1, .fontSize = 15, .textColor = C_TEXT });
                    CLAY_TEXT(CLAY_STRING("This deletes the wallpaper file from disk."), { .fontId = 0, .fontSize = 12, .textColor = C_MUTED });
                    CLAY(CLAY_ID("MR"), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .childGap = 8, .childAlignment = { CLAY_ALIGN_X_RIGHT, CLAY_ALIGN_Y_CENTER } } }) {
                        CLAY(CLAY_ID("MCancel"), {
                            .layout = { .padding = { 14, 14, 7, 7 } },
                            .backgroundColor = Clay_Hovered() ? C_ACTIVE : C_CARD,
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .border = { .color = C_BORDER_CT, .width = { 1, 1, 1, 1 } },
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) g_st.confirm_remove = false;
                            CLAY_TEXT(CLAY_STRING("Cancel"), { .fontId = 0, .fontSize = 12, .textColor = C_TEXT });
                        }
                        CLAY(CLAY_ID("MDel"), {
                            .layout = { .padding = { 14, 14, 7, 7 } },
                            .backgroundColor = C_DANGER_BG,
                            .cornerRadius = CLAY_CORNER_RADIUS(6),
                            .border = { .color = C_DANGER_BD, .width = { 1, 1, 1, 1 } },
                        }) {
                            if (Clay_Hovered() && g_st.m_clicked) {
                                if (strcmp(g_st.cfg.last_media, sel->media) == 0) {
                                    purr_ipc_broadcast("pause", NULL, 0);
                                    g_st.cfg.last_media[0] = '\0';
                                    purr_cfg_save(&g_st.cfg);
                                }
                                unlink(sel->media);
                                g_st.confirm_remove = false;
                                purr_scan_library(&g_st.cfg, g_st.lib_items);
                                g_st.lib_sel = g_st.lib_items->len > 0 ? 0 : -1;
                                set_toast("Removed wallpaper");
                            }
                            CLAY_TEXT(CLAY_STRING("Remove"), { .fontId = 1, .fontSize = 12, .textColor = C_DANGER_TX });
                        }
                    }
                }
            }
        }
    }
    return Clay_EndLayout(dt);
}

/* Custom borderless hit-test for drag strip + resize edges */
static SDL_HitTestResult SDLCALL win_hit_test(SDL_Window *win, const SDL_Point *pt, void *ud) {
    (void)win; (void)ud;
    int w = g_st.win_w, h = g_st.win_h;
    int b = 6;
    if (pt->x < b && pt->y < b) return SDL_HITTEST_RESIZE_TOPLEFT;
    if (pt->x > w - b && pt->y < b) return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (pt->x < b && pt->y > h - b) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (pt->x > w - b && pt->y > h - b) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (pt->x < b) return SDL_HITTEST_RESIZE_LEFT;
    if (pt->x > w - b) return SDL_HITTEST_RESIZE_RIGHT;
    if (pt->y < b) return SDL_HITTEST_RESIZE_TOP;
    if (pt->y > h - b) return SDL_HITTEST_RESIZE_BOTTOM;
    if (pt->y < 36 && pt->x < w - 120) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

static void init_icons(void) {
    g_st.logo = load_logo_composite(256);
    for (int i = 0; i < 3; i++) g_st.logo_planes[i] = load_logo_plane(i, 160);
    for (int i = 0; i < ICO_COUNT; i++) {
        g_st.icons_dim[i] = load_vec_icon(i, 142.0/255.0, 145.0/255.0, 147.0/255.0, 64);
        g_st.icons_sub[i] = load_vec_icon(i, 196.0/255.0, 199.0/255.0, 201.0/255.0, 64);
        g_st.icons_hi[i]  = load_vec_icon(i, 1.0, 1.0, 1.0, 64);
    }
}

#ifdef _WIN32
static SDL_Renderer *g_hw_win_ren = NULL;
static cairo_t *g_hw_win_cr = NULL;
static SDL_Texture *g_hw_prev_tex = NULL;

static void on_win_live_resize(int nw, int nh) {
    if (!g_hw_win_ren || !g_hw_win_cr || nw < 1 || nh < 1) return;
    /* CRITICAL: never replay a pending click (e.g. Maximize -> Restore!) during WM_SIZE live-resize */
    bool saved_click = g_st.m_clicked;
    g_st.m_clicked = false;
    g_st.win_w = nw;
    g_st.win_h = nh;
    Clay_SetLayoutDimensions((Clay_Dimensions){ (float)nw, (float)nh });
    Clay_SetPointerState((Clay_Vector2){ g_st.mx, g_st.my }, g_st.m_down);
    Clay_RenderCommandArray cmds = build_ui(0.0f);
    g_st.m_clicked = saved_click;
    purr_win_hw_begin(g_hw_win_ren, g_hw_win_cr);
    render_clay(g_hw_win_cr, cmds);
    if (g_hw_prev_tex && g_st.prev_dst_valid && g_st.prev_has_frame && g_st.splash_done)
        purr_win_render_preview_rounded(g_hw_win_ren, g_hw_prev_tex, &g_st.prev_dst, 7.0f);
    purr_win_hw_end(g_hw_win_ren, g_hw_win_cr);
}
#endif

/* FNV-1a hash of Clay render commands: lets us skip full Cairo software redraw
 * and 4.1 MB OpenGL texture upload whenever mouse motion causes zero visual change! */
static uint64_t fnv_mix(uint64_t h, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static uint64_t hash_render_cmds(Clay_RenderCommandArray cmds) {
    uint64_t h = 14695981039346656037ULL;
    h = fnv_mix(h, &cmds.length, sizeof(cmds.length));
    for (int32_t i = 0; i < cmds.length; i++) {
        Clay_RenderCommand *cmd = Clay_RenderCommandArray_Get(&cmds, i);
        h = fnv_mix(h, &cmd->commandType, sizeof(cmd->commandType));
        h = fnv_mix(h, &cmd->boundingBox, sizeof(cmd->boundingBox));
        h = fnv_mix(h, &cmd->userData, sizeof(cmd->userData));
        if (cmd->commandType == CLAY_RENDER_COMMAND_TYPE_RECTANGLE) {
            h = fnv_mix(h, &cmd->renderData.rectangle.backgroundColor, sizeof(Clay_Color));
            h = fnv_mix(h, &cmd->renderData.rectangle.cornerRadius, sizeof(Clay_CornerRadius));
        } else if (cmd->commandType == CLAY_RENDER_COMMAND_TYPE_BORDER) {
            h = fnv_mix(h, &cmd->renderData.border.color, sizeof(Clay_Color));
            h = fnv_mix(h, &cmd->renderData.border.width, sizeof(Clay_BorderWidth));
        } else if (cmd->commandType == CLAY_RENDER_COMMAND_TYPE_TEXT) {
            Clay_TextRenderData *td = &cmd->renderData.text;
            h = fnv_mix(h, &td->textColor, sizeof(Clay_Color));
            h = fnv_mix(h, &td->fontId, sizeof(td->fontId));
            h = fnv_mix(h, &td->fontSize, sizeof(td->fontSize));
            if (td->stringContents.chars && td->stringContents.length > 0)
                h = fnv_mix(h, td->stringContents.chars, (size_t)td->stringContents.length);
        } else if (cmd->commandType == CLAY_RENDER_COMMAND_TYPE_IMAGE) {
            h = fnv_mix(h, &cmd->renderData.image.imageData, sizeof(void *));
        }
    }
    return h;
}

int main(int argc, char **argv) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    memset(&g_st, 0, sizeof(g_st));
    g_mutex_init(&g_st.lock);
    purr_cfg_init(&g_st.cfg);
    purr_cfg_load(&g_st.cfg);
    purr_taste_init();

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--restore") == 0) {
            purr_run_restore(&g_st.cfg);
            purr_taste_free();
    purr_cfg_free(&g_st.cfg);
            g_mutex_clear(&g_st.lock);
            curl_global_cleanup();
            return 0;
        }
    }

    const char *snap_path = NULL;
    const char *snap_tab = "library";
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--snapshot") == 0) {
            snap_path = argv[i + 1];
            if (i + 2 < argc) snap_tab = argv[i + 2];
        }
    }

    g_st.win_w = 1341;
    g_st.win_h = 760;
    g_st.running = true;
    g_st.disc_sel = -1;
    g_st.snapshot_mode = (snap_path != NULL);
    g_st.splash_alpha = 1.0f;
    g_st.lib_items = g_ptr_array_new_with_free_func(g_free);
    g_st.disc_items = g_ptr_array_new_with_free_func(g_free);
    g_st.w_rows = g_ptr_array_new_with_free_func(g_free);
    g_st.w_comm_items = g_ptr_array_new_with_free_func(g_free);
    g_st.asset_pool = g_thread_pool_new(asset_pool_fn, NULL, 4, FALSE, NULL);
    g_st.surf_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, surf_destroy_cb);
    g_st.inflight = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    g_st.measure_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    g_st.measure_cr = cairo_create(g_st.measure_surf);
    g_st.measure_layout = pango_cairo_create_layout(g_st.measure_cr);

    init_icons();
    g_st.num_displays = purr_displays_list(g_st.displays, PURR_MAX_DISPLAYS);
    purr_scan_library(&g_st.cfg, g_st.lib_items);
    g_st.lib_sel = g_st.lib_items->len > 0 ? 0 : -1;
    purr_widgets_load(g_st.w_rows, &g_st.w_edit);
    g_st.w_sel = g_st.w_rows->len > 0 ? 0 : -1;
    g_st.paused = purr_ipc_is_any_paused();

    uint64_t mem_sz = Clay_MinMemorySize();
    void *arena_mem = malloc(mem_sz);
    Clay_Initialize(Clay_CreateArenaWithCapacityAndMemory(mem_sz, arena_mem),
                    (Clay_Dimensions){ (float)g_st.win_w, (float)g_st.win_h },
                    (Clay_ErrorHandler){ on_clay_err, NULL });
    Clay_SetMeasureTextFunction(measure_text, NULL);

    if (snap_path) {
        if (strcmp(snap_tab, "splash") == 0) {
            g_st.splash_done = false; g_st.splash_t = 0.2f; g_st.splash_alpha = 1.0f; g_st.anim_phase = 0.4f;
        } else {
            g_st.splash_done = true; g_st.splash_alpha = 0.0f;
            if (strcmp(snap_tab, "community") == 0 || strcmp(snap_tab, "community_preview") == 0) {
                g_st.tab = 1;
                char err[256] = "";
                purr_fetch_discover(&g_st.cfg, disc_sys_src(g_st.disc_src), "", 1, g_st.disc_items, err, sizeof(err));
                if (strcmp(snap_tab, "community_preview") == 0 && g_st.disc_items->len > 0) g_st.disc_sel = 1 < (int)g_st.disc_items->len ? 1 : 0;
            } else if (strcmp(snap_tab, "widgets") == 0) {
                g_st.tab = 2; g_st.w_tab = 0;
            } else if (strcmp(snap_tab, "widgets_comm") == 0) {
                g_st.tab = 2; g_st.w_tab = 1;
                char err[256] = "";
                purr_widgets_fetch_comm(g_st.w_comm_items, err, sizeof(err));
                g_st.wc_sel = g_st.w_comm_items->len > 0 ? 0 : -1;
            } else if (strcmp(snap_tab, "settings") == 0) {
                g_st.tab = 3;
            } else if (strcmp(snap_tab, "settings_bot") == 0) {
                g_st.tab = 3; g_st.has_force_scroll = true; g_st.force_scroll_y = -460.0f;
            }
        }
        Clay_SetPointerState((Clay_Vector2){ 0, 0 }, false);
        Clay_RenderCommandArray cmds = build_ui(1.0f / 60.0f);
        cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, g_st.win_w, g_st.win_h);
        cairo_t *cr = cairo_create(surf);
        render_clay(cr, cmds);
        cairo_surface_write_to_png(surf, snap_path);
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        printf("Saved %s (%s, %d cmds)\n", snap_path, snap_tab, cmds.length);
    } else {
        purr_spawn_tray();
        /* Critical: set Wayland app_id / X11 WM_CLASS to dev.purrallax.studio so:
         *  1) purrallax-anchor extension never misidentifies Studio as a wallpaper worker
         *  2) GNOME dock groups the window cleanly under dev.purrallax.studio.desktop */
        SDL_SetHint(SDL_HINT_APP_ID, "dev.purrallax.studio");
        SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
        SDL_SetAppMetadata("Purrallax", "0.6.0", "dev.purrallax.studio");
        if (!SDL_Init(SDL_INIT_VIDEO)) { fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }
        g_st.sdl_win = SDL_CreateWindow("Purrallax Studio", g_st.win_w, g_st.win_h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE);
        SDL_SetWindowHitTest(g_st.sdl_win, win_hit_test, NULL);
        SDL_Renderer *ren = SDL_CreateRenderer(g_st.sdl_win, NULL);
        if (g_getenv("PURRALLAX_DEBUG")) fprintf(stderr, "SDL3 renderer: %s\n", SDL_GetRendererName(ren));
        SDL_Texture *prev_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, PREV_W, PREV_H);
        SDL_SetTextureBlendMode(prev_tex, SDL_BLENDMODE_BLEND);
#ifdef _WIN32
        SDL_Texture *tex = NULL;
        cairo_surface_t *surf = NULL;
        cairo_t *cr = purr_win_create_hw_cairo(ren);
        g_hw_win_ren = ren;
        g_hw_win_cr = cr;
        g_hw_prev_tex = prev_tex;
        purr_win_set_resize_cb(on_win_live_resize);
#else
        SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, g_st.win_w, g_st.win_h);
        cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, g_st.win_w, g_st.win_h);
        cairo_t *cr = cairo_create(surf);
#endif

        bool dirty = true;
        bool force_paint = true;
        bool motion_pending = false;
        uint64_t last_motion_ns = 0;
        uint64_t last_cmd_hash = 0;
        uint64_t last_ns = SDL_GetTicksNS();
        while (g_st.running) {
            bool is_min = g_st.sdl_win && (SDL_GetWindowFlags(g_st.sdl_win) & SDL_WINDOW_MINIMIZED);
            bool has_inflight = false;
            g_mutex_lock(&g_st.lock);
            has_inflight = (g_st.inflight && g_hash_table_size(g_st.inflight) > 0);
            g_mutex_unlock(&g_st.lock);
            bool animating = !is_min && (!g_st.splash_done || g_st.applying || g_st.toast_t > 0.0f ||
                              g_st.disc_fetching || g_st.w_comm_fetching || g_st.w_comm_installing ||
                              g_st.prev_loading || g_st.dl_active || has_inflight);
            bool input_focused = !is_min && (g_st.search_focused || g_st.w_search_focused);
            bool previewing = !is_min && (g_st.prev_has_frame && (g_st.tab == 0 || (g_st.tab == 1 && g_st.disc_sel >= 0)));
            SDL_Event ev;
            int wait_to = is_min ? 500 : ((previewing || motion_pending) ? 33 : (input_focused ? 120 : 250));
            int got_ev = animating ? SDL_PollEvent(&ev) : SDL_WaitEventTimeout(&ev, wait_to);
            uint64_t now_ns = SDL_GetTicksNS();
            if (input_focused) {
                if (g_st.last_caret_ns == 0) { g_st.last_caret_ns = now_ns; g_st.caret_on = true; }
                else if (now_ns - g_st.last_caret_ns >= 530000000ULL) {
                    g_st.caret_on = !g_st.caret_on;
                    g_st.last_caret_ns = now_ns;
                    dirty = true;
                }
            } else {
                g_st.caret_on = false;
                g_st.last_caret_ns = 0;
            }
            float dt = (float)(now_ns - last_ns) / 1e9f;
            if (dt > 0.05f) dt = 0.05f;
            last_ns = now_ns;
            if (animating) { g_st.anim_phase += dt * 8.4f; dirty = true; force_paint = true; }

            g_st.m_clicked = false;
            g_st.wheel_y = 0.0f;
            while (got_ev) {
                if (ev.type == SDL_EVENT_QUIT) g_st.running = false;
                else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                    g_st.mx = ev.motion.x; g_st.my = ev.motion.y;
                    if (g_st.m_down) { dirty = true; motion_pending = false; }
                    else motion_pending = true;
                }
                else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) { g_st.m_down = true; g_st.m_clicked = true; dirty = true; motion_pending = false; }
                else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT) { g_st.m_down = false; dirty = true; motion_pending = false; }
                else if (ev.type == SDL_EVENT_MOUSE_WHEEL) { g_st.wheel_y += ev.wheel.y * 28.0f; dirty = true; }
                else if (ev.type == SDL_EVENT_WINDOW_EXPOSED || ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED) { dirty = true; force_paint = true; }
                else if (ev.type == SDL_EVENT_TEXT_INPUT) {
                    char *buf = g_st.search_focused ? g_st.search_buf : (g_st.w_search_focused ? g_st.w_search_buf : NULL);
                    if (buf) {
                        size_t l = strlen(buf), tl = strlen(ev.text.text);
                        if (l + tl + 1 < 256) strcat(buf, ev.text.text);
                        g_st.caret_on = true; g_st.last_caret_ns = now_ns;
                        dirty = true;
                    }
                } else if (ev.type == SDL_EVENT_KEY_DOWN && (g_st.search_focused || g_st.w_search_focused)) {
                    char *buf = g_st.search_focused ? g_st.search_buf : g_st.w_search_buf;
                    if (ev.key.key == SDLK_BACKSPACE) {
                        size_t l = strlen(buf);
                        if (l > 0) buf[l - 1] = '\0';
                        g_st.caret_on = true; g_st.last_caret_ns = now_ns;
                        dirty = true;
                    } else if ((ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER) && g_st.search_focused) {
                        g_ptr_array_set_size(g_st.disc_items, 0);
                        start_disc_fetch(false);
                        dirty = true;
                    }
                } else if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_DELETE &&
                           !g_st.search_focused && !g_st.w_search_focused &&
                           g_st.tab == 2 && g_st.w_tab == 0 &&
                           g_st.w_sel >= 0 && g_st.w_sel < (int)g_st.w_rows->len) {
                    PurrWidgetRow *wr = (PurrWidgetRow *)g_st.w_rows->pdata[g_st.w_sel];
                    if (wr->is_user) {
                        g_st.confirm_remove_widget = true;
                    } else if (wr->enabled) {
                        wr->enabled = false;
                        purr_widgets_save(g_st.w_rows, g_st.w_edit);
                        purr_widgets_sync_daemon(g_st.w_rows, g_st.w_edit);
                        set_toast("Widget removed from desktop");
                    }
                    dirty = true;
                } else if (ev.type == SDL_EVENT_WINDOW_RESIZED) {
                    g_st.win_w = ev.window.data1; g_st.win_h = ev.window.data2;
#ifndef _WIN32
                    cairo_destroy(cr); cairo_surface_destroy(surf); SDL_DestroyTexture(tex);
                    surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, g_st.win_w, g_st.win_h);
                    cr = cairo_create(surf);
                    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, g_st.win_w, g_st.win_h);
#endif
                    Clay_SetLayoutDimensions((Clay_Dimensions){ (float)g_st.win_w, (float)g_st.win_h });
                    dirty = true; force_paint = true;
                }
                got_ev = SDL_PollEvent(&ev);
            }

            /* Coalesce hover mouse-motion checks to <=30 Hz so sweeping the pointer never burns CPU */
            if (motion_pending && (now_ns - last_motion_ns) >= 33000000ULL) {
                motion_pending = false;
                last_motion_ns = now_ns;
                dirty = true;
            }

            if (!g_st.splash_done) {
                g_st.splash_t += dt;
                if (g_st.splash_t > 1.05f) {
                    g_st.splash_alpha -= dt / 0.35f;
                    if (g_st.splash_alpha <= 0.0f) { g_st.splash_alpha = 0.0f; g_st.splash_done = true; }
                }
                dirty = true; force_paint = true;
            }
            if (g_st.toast_t > 0.0f) {
                g_st.toast_t -= dt;
                if (g_st.toast_t <= 0.0f) g_st.toast_t = 0.0f;
                dirty = true; force_paint = true;
            }
            if (g_st.applying) { dirty = true; force_paint = true; }
            if (pump_pending()) { dirty = true; force_paint = true; }

            bool prev_dirty = false;
            if (g_st.prev_frame_dirty) {
                g_mutex_lock(&g_st.lock);
                if (g_st.prev_frame_dirty && g_st.prev_buf) {
                    SDL_UpdateTexture(prev_tex, NULL, g_st.prev_buf, PREV_W * 4);
                    g_st.prev_frame_dirty = 0;
                    prev_dirty = true;
                }
                g_mutex_unlock(&g_st.lock);
            }

            if (dirty) {
                bool was_click = g_st.m_clicked;
                Clay_SetPointerState((Clay_Vector2){ g_st.mx, g_st.my }, g_st.m_down);
                Clay_UpdateScrollContainers(true, (Clay_Vector2){ 0.0f, g_st.wheel_y }, dt);
                Clay_RenderCommandArray cmds = build_ui(dt);
                uint64_t ch = hash_render_cmds(cmds);
#ifdef _WIN32
                if (force_paint || ch != last_cmd_hash || prev_dirty) {
                    last_cmd_hash = ch;
                    purr_win_hw_begin(ren, cr);
                    render_clay(cr, cmds);
                    if (g_st.prev_dst_valid && g_st.prev_has_frame && g_st.splash_done) {
                        purr_win_render_preview_rounded(ren, prev_tex, &g_st.prev_dst, 7.0f);
                    }
                    purr_win_hw_end(ren, cr);
                }
#else
                if (force_paint || ch != last_cmd_hash) {
                    last_cmd_hash = ch;
                    render_clay(cr, cmds);
                    cairo_surface_flush(surf);
                    SDL_UpdateTexture(tex, NULL, cairo_image_surface_get_data(surf), cairo_image_surface_get_stride(surf));
                    SDL_RenderTexture(ren, tex, NULL, NULL);
                    if (g_st.prev_dst_valid && g_st.prev_has_frame && g_st.splash_done) {
                        SDL_RenderTexture(ren, prev_tex, NULL, &g_st.prev_dst);
                    }
                    SDL_RenderPresent(ren);
                } else if (prev_dirty && g_st.prev_dst_valid && g_st.prev_has_frame && g_st.splash_done) {
                    /* No UI visual change from mouse motion; composite preview frame only! */
                    SDL_RenderTexture(ren, tex, NULL, NULL);
                    SDL_RenderTexture(ren, prev_tex, NULL, &g_st.prev_dst);
                    SDL_RenderPresent(ren);
                }
#endif
                /* Render one follow-up frame after a click so Clay sees hover/state updates immediately */
                dirty = was_click;
                force_paint = false;
            } else if (prev_dirty && g_st.prev_dst_valid && g_st.prev_has_frame && g_st.splash_done) {
#ifdef _WIN32
                Clay_RenderCommandArray cmds = build_ui(0.0f);
                purr_win_hw_begin(ren, cr);
                render_clay(cr, cmds);
                purr_win_render_preview_rounded(ren, prev_tex, &g_st.prev_dst, 7.0f);
                purr_win_hw_end(ren, cr);
#else
                /* Fast GPU-only preview frame composite: ZERO Cairo redraw, ZERO 4MB upload! */
                SDL_RenderTexture(ren, tex, NULL, NULL);
                SDL_RenderTexture(ren, prev_tex, NULL, &g_st.prev_dst);
                SDL_RenderPresent(ren);
#endif
            }
            if (animating) SDL_Delay((!g_st.splash_done || g_st.applying || g_st.toast_t > 0.0f) ? 16 : 33);
        }
#ifdef _WIN32
        purr_win_set_resize_cb(NULL);
        g_hw_win_ren = NULL; g_hw_win_cr = NULL; g_hw_prev_tex = NULL;
        cairo_destroy(cr);
        SDL_DestroyTexture(prev_tex); SDL_DestroyRenderer(ren); SDL_DestroyWindow(g_st.sdl_win);
#else
        cairo_destroy(cr); cairo_surface_destroy(surf);
        SDL_DestroyTexture(prev_tex); SDL_DestroyTexture(tex); SDL_DestroyRenderer(ren); SDL_DestroyWindow(g_st.sdl_win);
#endif
        SDL_Quit();
    }

    prev_stop();
    if (g_st.asset_pool) g_thread_pool_free(g_st.asset_pool, TRUE, TRUE);
    if (g_st.prev_surf) cairo_surface_destroy(g_st.prev_surf);
    free(g_st.prev_buf);
    g_mutex_lock(&g_st.lock);
    g_hash_table_destroy(g_st.surf_cache);
    g_hash_table_destroy(g_st.inflight);
    if (g_st.pending_disc) g_ptr_array_free(g_st.pending_disc, TRUE);
    if (g_st.pending_wcomm) g_ptr_array_free(g_st.pending_wcomm, TRUE);
    g_mutex_unlock(&g_st.lock);
    g_mutex_clear(&g_st.lock);
    for (int i = 0; i < ICO_COUNT; i++) {
        if (g_st.icons_dim[i]) cairo_surface_destroy(g_st.icons_dim[i]);
        if (g_st.icons_sub[i]) cairo_surface_destroy(g_st.icons_sub[i]);
        if (g_st.icons_hi[i]) cairo_surface_destroy(g_st.icons_hi[i]);
    }
    for (int i = 0; i < 3; i++) if (g_st.logo_planes[i]) cairo_surface_destroy(g_st.logo_planes[i]);
    if (g_st.logo) cairo_surface_destroy(g_st.logo);
    g_object_unref(g_st.measure_layout);
    cairo_destroy(g_st.measure_cr);
    cairo_surface_destroy(g_st.measure_surf);
    g_ptr_array_free(g_st.lib_items, TRUE);
    g_ptr_array_free(g_st.disc_items, TRUE);
    g_ptr_array_free(g_st.w_rows, TRUE);
    g_ptr_array_free(g_st.w_comm_items, TRUE);
    purr_taste_free();
    purr_cfg_free(&g_st.cfg);
    free(arena_mem);
    curl_global_cleanup();
    return 0;
}
