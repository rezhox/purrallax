/* SPDX-License-Identifier: MIT
 * Purrallax C11 Studio — config, display layout (Mutter DisplayConfig DBus),
 * GNOME background fallback & multi-monitor static composite helpers.
 */
#ifndef PURR_STUDIO_CONFIG_H
#define PURR_STUDIO_CONFIG_H

#include <glib.h>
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
    GHashTable *display_assignments; /* char* connector -> PurrDisplayAssign* */
    GHashTable *orig_background;     /* char* "schema|key" -> char* value */
    char orig_kde_theme[128];
    bool kde_user_paused;
    GHashTable *upvoted_ids;         /* char* id -> GINT_TO_POINTER(1) */
} PurrConfig;

void purr_cfg_init_defaults(PurrConfig *cfg);
void purr_cfg_free(PurrConfig *cfg);
void purr_cfg_load(PurrConfig *cfg);
bool purr_cfg_save(const PurrConfig *cfg);

void purr_cfg_get_paths(char *config_dir, size_t csz, char *daemon_cwd, size_t dsz, char *bin_dir, size_t bsz);
void purr_cfg_write_display_conf(const PurrConfig *cfg);
void purr_cfg_write_bars_conf(const PurrConfig *cfg);
void purr_cfg_sync_autostart(bool enabled);

/* Returns connected displays sorted Primary-first, then left-to-right. */
int purr_displays_list(PurrDisplay *out, int max_out);
int purr_max_monitor_height(void);

bool purr_is_kde_session(void);
bool purr_is_x11_session(void);

void purr_gsettings_set(const char *schema, const char *key, const char *val);
void purr_save_orig_gnome_bg(PurrConfig *cfg);
void purr_restore_orig_gnome_bg(const PurrConfig *cfg);
void purr_set_gnome_bg_image(PurrConfig *cfg, const char *img_path);
void purr_apply_multi_static_bg(PurrConfig *cfg);

#endif /* PURR_STUDIO_CONFIG_H */
