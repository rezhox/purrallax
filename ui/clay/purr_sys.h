/* SPDX-License-Identifier: MIT
 * Purrallax Clay Studio — platform backend (zero GTK4/libadwaita dependency).
 * Uses only GLib/GIO, libcurl, json-glib, and gdk-pixbuf on Linux.
 */
#ifndef PURR_CLAY_SYS_H
#define PURR_CLAY_SYS_H

#ifdef _WIN32
#include "win/glib_mini.h"
#else
#include <glib.h>
#endif
#include <stdbool.h>
#include <stddef.h>

#define PURR_MAX_DISPLAYS 8

typedef struct {
    char connector[64];
    bool primary;
    int x, y, w, h;
} PurrDisplay;

typedef struct {
    char media[1024];
    char depth[1024];
    char kind[32];
    char bg[1024];
} PurrDisplayAssign;

typedef struct {
    char wallpaper_dir[1024];
    char author[128];
    char fit[32];
    char arrangement[32];
    int display_idx;
    char display_connector[64];
    char fps_cap[16];
    bool pause_fullscreen;
    bool pause_covered;
    bool pause_battery;
    bool pause_locked;
    bool static_fallback;
    bool downscale_1080p;
    bool translucent_bars;
    bool dynamic_blur;
    bool autostart;
    char last_media[1024];
    char last_depth[1024];
    char last_kind[32];
    int depth;
    int speed;
    char community_url[512];
    GHashTable *display_assignments;
    GHashTable *orig_background;
    char orig_kde_theme[128];
    bool kde_user_paused;
} PurrConfig;

typedef struct {
    char id[256];
    char title[128];
    char kind[16]; /* video | parallax | static */
    char media[1024];
    char depth[1024];
    char thumb[640];
} PurrLibItem;

typedef struct {
    char id[128];
    char title[160];
    char author[64];
    char meta[128];
    char desc[256];
    char source_page[512];
    char thumb_url[512];
    char preview_video_url[512];
    char download_url[512];
    char fallback_url[512];
    char filename[256];
    char sha256[80];
    char thumb_path[640];
    int upvotes;
    bool is_video;
} PurrDiscoverItem;

typedef struct {
    char wid[160];
    char title[128];
    char group[128];
    char author[64];
    char desc[160];
    char version[32];
    int meter_count;
    bool enabled;
    int x, y;
    char anchor[32];
    int monitor;
    int opacity_pct;
    int scale_pct;
    int scale_x_pct;
    int scale_y_pct;
    bool click_through;
    bool pause_fullscreen;
    int refresh_ms;
    char skin_path[1024];
    char preview_path[640];
    bool is_user;
} PurrWidgetRow;

typedef struct {
    char id[128];
    char title[128];
    char author[128];
    char license[32];
    char desc[256];
    char pack[64];
    int meter_count;
    long size_bytes;
    char preview_url[512];
    char preview_path[640];
    char download_url[512];
    char sha256[80];
} PurrCommWidget;

/* Config & paths */
void purr_sys_get_paths(char *config_dir, size_t csz, char *daemon_cwd, size_t dsz, char *bin_dir, size_t bsz);
void purr_cfg_init(PurrConfig *cfg);
void purr_cfg_free(PurrConfig *cfg);
void purr_cfg_load(PurrConfig *cfg);
bool purr_cfg_save(const PurrConfig *cfg);
void purr_cfg_write_display_conf(const PurrConfig *cfg);
void purr_cfg_write_bars_conf(const PurrConfig *cfg);
void purr_cfg_sync_autostart(bool enabled);

/* Displays & desktop environment */
int  purr_displays_list(PurrDisplay *out, int max_out);
int  purr_max_monitor_height(void);
bool purr_is_kde_session(void);
bool purr_is_x11_session(void);
void purr_restore_orig_gnome_bg(const PurrConfig *cfg);
void purr_apply_multi_static_bg(PurrConfig *cfg);

/* IPC & daemon control */
bool purr_ipc_send(const char *sock_path, const char *cmd, char *resp, size_t resp_sz);
bool purr_ipc_broadcast(const char *cmd, char *last_resp, size_t resp_sz);
int  purr_ipc_count_active(void);
bool purr_ipc_is_any_paused(void);
void purr_push_bars_ipc(const PurrConfig *cfg);
void purr_daemon_stop_all(bool restore_bg);
void purr_spawn_tray(void);
void purr_restore_widgets(void);
void purr_run_restore(PurrConfig *cfg);
bool purr_apply_item(PurrConfig *cfg, const char *media_path, const char *depth_path,
                     const char *kind, const char *target_conn, char *err, size_t err_sz);

/* Library scanning & thumbnails */
bool purr_is_video_ext(const char *path);
bool purr_is_image_ext(const char *path);
void purr_scan_library(const PurrConfig *cfg, GPtrArray *out_items);
void purr_library_promote(const char *media_path);
bool purr_ensure_video_thumb(const char *media, const char *thumb_path);

/* HTTP & Discover (Wallhaven + MotionBGs + Purrallax Community) */
typedef void (*PurrProgressFn)(double downloaded, double total, void *ud);
bool purr_http_get_mem(const char *url, GByteArray *out, long timeout_sec, char *err, size_t err_sz);
bool purr_http_get_file(const char *url, const char *dst, const char *sha256, long timeout_sec, char *err, size_t err_sz);
bool purr_http_get_file_progress(const char *url, const char *dst, const char *sha256, long timeout_sec,
                                 PurrProgressFn progress_cb, void *progress_ud, char *err, size_t err_sz);
void purr_fetch_discover(const PurrConfig *cfg, int source, const char *query, int page, GPtrArray *out_items, char *err, size_t err_sz);

/* Widgets conf & skins */
void purr_widgets_load(GPtrArray *out_rows, bool *out_edit_mode);
void purr_widgets_save(GPtrArray *rows, bool edit_mode);
void purr_widgets_sync_daemon(GPtrArray *rows, bool edit_mode);
void purr_widgets_send_edit(bool edit_mode);
bool purr_widgets_render_preview(const char *ini_path, const char *png_out);
bool purr_widgets_import_rmskin(const char *rmskin_path);
void purr_widgets_fetch_comm(GPtrArray *out_items, char *err, size_t err_sz);
bool purr_widgets_install_comm(const PurrCommWidget *cw, char *err, size_t err_sz);
bool purr_widgets_remove(const PurrWidgetRow *row);

/* Cross-platform image decode/scale helper (stb_image — zero gdk-pixbuf/GTK/Glycin!) */
/* Returns malloc'd RGBA8 buffer (caller frees with free()). */
unsigned char *purr_img_load_rgba_scaled(const char *path, int max_w, int max_h, int *out_w, int *out_h);

/* Local evolving taste / recommendation engine (~/.config/purrallax/taste.json) */
void purr_taste_init(void);
void purr_taste_free(void);
void purr_taste_record(const char *text, int source, double weight);
void purr_taste_rank_discover(GPtrArray *items, int source);
bool purr_taste_top_query(char *out, size_t sz);
int  purr_taste_total_events(void);

/* Wallpaper + Widget Presets (one-click save/load/cycle + global keybinds) */
#define PURR_MAX_PRESET_WIDGETS 8
typedef struct {
    char wid[160];
    int x, y;
    char anchor[32];
    int opacity_pct;
    int scale_x_pct;
    int scale_y_pct;
    char skin_path[1024];
    char preview_path[640];
} PurrMiniWidget;

typedef struct {
    char id[96];
    char name[96];
    char media[1024];
    char depth[1024];
    char kind[32];
    char fit[32];
    char arrangement[32];
    char display_connector[64];
    char thumb[640];
    char widgets_file[640];
    int widget_count;
    PurrMiniWidget widgets[PURR_MAX_PRESET_WIDGETS];
    int num_widgets;
    bool is_active;
} PurrPreset;

void purr_presets_load(GPtrArray *out_presets);
bool purr_presets_save_current(const PurrConfig *cfg, GPtrArray *w_rows, const char *name, char *err, size_t err_sz);
bool purr_presets_apply(PurrConfig *cfg, GPtrArray *w_rows, const PurrPreset *p, char *err, size_t err_sz);
bool purr_presets_delete(const char *id);
bool purr_presets_cycle(PurrConfig *cfg, GPtrArray *w_rows, int dir, char *out_name, size_t out_sz);
void purr_presets_load_keys(char *prev_out, size_t psz, char *next_out, size_t nsz);
void purr_presets_save_keys(const char *prev_bind, const char *next_bind);
bool purr_presets_global_keys_registered(void);
bool purr_presets_bind_global_keys(const char *prev_bind, const char *next_bind, char *msg, size_t msg_sz);
uint64_t purr_presets_mtime(void);

#endif /* PURR_CLAY_SYS_H */
