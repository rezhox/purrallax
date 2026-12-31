#pragma once
#ifdef _WIN32
#include <windows.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Callbacks implemented by windows/purrallax_win.c (engine + config + OS). */
typedef struct PurrStudioItem {
    wchar_t title[128];
    int kind; /* 0 = static, 1 = parallax, 2 = video */
    wchar_t media[MAX_PATH * 4];
} PurrStudioItem;

typedef struct PurrStudioConfig {
    const wchar_t *active_media;
    const wchar_t *library_dir;
    int paused;
    int fit_mode;        /* 0 Fill, 1 Fit, 2 Center */
    int display_idx;     /* -1 All, >=0 specific monitor */
    int arrangement_idx; /* 0 Per display, 1 Span, 2 Duplicate */
    int cap_fps;         /* 24, 30, 60, 0 Auto */
    int autostart;
    int pause_fullscreen;
    int pause_covered;
    int pause_battery;
    int pause_locked;
    int static_fallback;
    int downscale_1080p;
    int translucent_bars;
    int dynamic_blur;
    int depth_pct;       /* 0..100 */
    int speed_pct;       /* 0..100 */
} PurrStudioConfig;

typedef struct PurrMonitorInfo {
    int width;
    int height;
    int primary;
} PurrMonitorInfo;

/* Host API called by studio_d2d.cpp */
void purr_host_get_config(PurrStudioConfig *out);
void purr_host_get_monitors(PurrMonitorInfo *out, int max_n, int *out_n);
void purr_host_get_exe_dir(wchar_t *out, int cap);
void purr_host_get_cfg_path(wchar_t *out, int cap);
int  purr_host_apply_media(const wchar_t *path);
void purr_host_toggle_pause(void);
void purr_host_set_fit(int mode);
void purr_host_set_display(int idx);
void purr_host_set_arrangement(int idx);
void purr_host_set_fps(int fps);
void purr_host_set_toggle(int which, int value);
void purr_host_set_parallax_params(int depth_pct, int speed_pct);
void purr_host_add_wallpaper(void);
void purr_host_change_library_folder(HWND owner);
/* Toggle host preview shared-memory writer (0 on Community/Settings/minimized). */
void purr_host_set_preview_active(int active);
/* Copies the current video frame downscaled to BGRA (top-down) into dst.
   Returns 1 if a frame was copied, 0 otherwise. */
int  purr_host_copy_live_preview(uint8_t *dst, int dst_w, int dst_h, int *out_w, int *out_h);
/* Generates a 480x300 BGRA thumbnail for a local video (Shell cache -> NV12 -> RGB32). */
HBITMAP purr_host_make_video_thumb(const wchar_t *path);
/* Extracts up to max_frames (260x152 BGRA top-down) evenly spaced for smooth
   looping preview of an unapplied video. Returns frame count (>0 on success). */
int  purr_host_extract_video_reel(const wchar_t *path, uint8_t *out_frames, int max_frames, int w, int h);
/* Deletes a wallpaper (and companion .pgm) from disk; if it was active, clears it. */
int  purr_host_remove_media(const wchar_t *path);

/* Studio lifecycle called by purrallax_win.c */
void studio_d2d_register(HINSTANCE inst);
void studio_d2d_show(int show);
void studio_d2d_sync(void);
void studio_d2d_destroy(void);
HWND studio_d2d_hwnd(void);
int  studio_d2d_is_visible(void);

#ifdef __cplusplus
}
#endif
#endif
