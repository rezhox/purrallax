/* SPDX-License-Identifier: MIT
 * Purrallax cross-platform C11 core (zero heap allocation, caller-owned state).
 * Drop-in ABI-compatible replacement for Blood purrallax_core + purrallax_core_abi.
 */
#ifndef PURRALLAX_CORE_C11_H
#define PURRALLAX_CORE_C11_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(PURR_CORE_BUILD_DLL)
#  define PURR_API __declspec(dllexport)
#elif defined(_WIN32) && !defined(PURR_CORE_STATIC)
#  define PURR_API __declspec(dllimport)
#else
#  define PURR_API
#endif

/* Exact ABI structs matching existing include/purrallax_core.h */
typedef struct purrallax_core_abi_PurrCameraC {
    double cur_x;
    double cur_y;
    double target_x;
    double target_y;
} purrallax_core_abi_PurrCameraC;

typedef struct purrallax_core_abi_PurrEngineC {
    int32_t kind;
    int32_t worker;
    int32_t decode_tier;
    int32_t fullscreen;
    int32_t occluded;
    int32_t locked;
    int32_t battery_saver;
    uint64_t outputs;
    int32_t idle;
} purrallax_core_abi_PurrEngineC;

typedef struct purrallax_core_abi_PurrGovernorC {
    uint32_t target_fps;
    uint32_t scale_pct;
    uint32_t high_streak;
    uint32_t low_streak;
} purrallax_core_abi_PurrGovernorC;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(purrallax_core_abi_PurrCameraC) == 32, "PurrCameraC size mismatch");
_Static_assert(_Alignof(purrallax_core_abi_PurrCameraC) == 8, "PurrCameraC align mismatch");
_Static_assert(sizeof(purrallax_core_abi_PurrEngineC) == 48, "PurrEngineC size mismatch");
_Static_assert(_Alignof(purrallax_core_abi_PurrEngineC) == 8, "PurrEngineC align mismatch");
_Static_assert(sizeof(purrallax_core_abi_PurrGovernorC) == 16, "PurrGovernorC size mismatch");
_Static_assert(_Alignof(purrallax_core_abi_PurrGovernorC) == 4, "PurrGovernorC align mismatch");
#endif

/* WallKind: 0=Static, 1=Parallax, 2=Video, 3=Shader */
/* WorkerMode: 0=Stopped, 1=ShmStatic, 2=GpuParallax, 3=GpuVideo */
/* DecodeTier: 0=HwZeroCopy, 1=SwNv12, 2=StaticPoster */
/* FitMode: 0=Fill, 1=Fit, 2=Stretch, 3=Center */
/* Signal: 0=WallpaperChanged, 1=PointerMoved, 2=IdleTimeout, 3=Fullscreen,
 *         4=Occluded, 5=Locked, 6=BatterySaver, 7=OutputCount, 8=HwFail, 9=SwFail */
/* Action mask: 1=StopGpu, 2=UploadShm, 4=StartParallax, 8=StartVideo,
 *              16=RequestFrame, 32=ScheduleIdle, 64=CancelIdle */

int32_t purr_core_engine_init(purrallax_core_abi_PurrEngineC *out);
int32_t purr_core_engine_step(purrallax_core_abi_PurrEngineC *state, int32_t signal_code, uint64_t arg);
bool purr_core_must_sleep_gpu(const purrallax_core_abi_PurrEngineC *state);
bool purr_core_is_gpu_active(int32_t worker);
int32_t purr_core_desired_worker(const purrallax_core_abi_PurrEngineC *state);

int32_t purr_core_camera_init(purrallax_core_abi_PurrCameraC *out);
int32_t purr_core_camera_set_target(purrallax_core_abi_PurrCameraC *cam, double nx, double ny);
int32_t purr_core_camera_step(purrallax_core_abi_PurrCameraC *cam, double dt_sec, double responsiveness);

typedef struct PurrUvRect {
    double scale_x;
    double scale_y;
    double offset_x;
    double offset_y;
} PurrUvRect;
PurrUvRect purr_core_compute_uv_rect(int32_t fit, double src_w, double src_h, double dst_w, double dst_h);

int32_t purr_core_governor_init(purrallax_core_abi_PurrGovernorC *out, uint32_t max_fps);
int32_t purr_core_governor_update(purrallax_core_abi_PurrGovernorC *st, uint32_t max_fps, uint32_t cpu_pct);

/* Appearance bar accent mode: 0=disabled, 1=translucent, 2=dynamic blur */
int32_t purr_core_bar_accent_mode(int32_t translucent_bars, int32_t dynamic_blur);
const char *purr_core_bar_accent_name(int32_t translucent_bars, int32_t dynamic_blur);

/* Playlist helpers */
bool purr_core_in_time_window(uint32_t start_min, uint32_t end_min, uint32_t minute_of_day);
uint64_t purr_core_next_index(uint64_t current, uint64_t len);
uint64_t purr_core_prev_index(uint64_t current, uint64_t len);
double purr_core_crossfade_progress(uint64_t elapsed_ms, uint64_t duration_ms);

/* Manifest validation errors (0=OK) */
typedef enum PurrManifestErr {
    PURR_ME_OK = 0,
    PURR_ME_EMPTY_ID,
    PURR_ME_EMPTY_PATH,
    PURR_ME_UNSAFE_PATH,
    PURR_ME_MISSING_DEPTH_MAP,
    PURR_ME_INVALID_FPS,
    PURR_ME_INVALID_STRENGTH,
    PURR_ME_UNSUPPORTED_EXEC
} PurrManifestErr;

PurrManifestErr purr_core_validate_manifest(
    const char *id,
    int32_t kind,
    const char *media_path,
    const char *depth_path,
    uint32_t max_fps,
    double parallax_strength);

/* Widget config & Rainmeter compatibility policy */
typedef struct PurrWidgetCfg {
    char id[64];
    char skin_path[512];
    bool enabled;
    int32_t x;
    int32_t y;
    int32_t anchor; /* 0=top_left, 1=top_right, 2=bottom_left, 3=bottom_right, 4=center */
    int32_t monitor;
    int32_t opacity_pct;
    int32_t scale_pct;
    int32_t scale_x_pct;
    int32_t scale_y_pct;
    bool click_through;
    bool pause_fullscreen;
    int32_t refresh_override_ms;
} PurrWidgetCfg;

typedef enum PurrWidgetErr {
    PURR_WE_OK = 0,
    PURR_WE_EMPTY_ID,
    PURR_WE_EMPTY_PATH,
    PURR_WE_UNSAFE_PATH,
    PURR_WE_UNSUPPORTED_EXT
} PurrWidgetErr;

void purr_core_clamp_widget_cfg(PurrWidgetCfg *c);
void purr_core_reset_widget_aspect(PurrWidgetCfg *c);
PurrWidgetErr purr_core_validate_widget(const PurrWidgetCfg *c);
const char *purr_core_translate_plugin(const char *name);
bool purr_core_is_supported_measure(const char *name);
bool purr_core_is_supported_plugin(const char *name);
bool purr_core_is_supported_meter(const char *name);
const char *purr_core_classify_action(const char *action);
bool purr_core_is_safe_open_url(const char *url);
int32_t purr_core_compat_score_pct(int32_t supported, int32_t total);

/* Legacy embedding shim no-ops for callers linking against old Blood headers */
int32_t blood_thread_enter(void);
void blood_thread_leave(void);
int32_t blood_last_trap_code(void);
const char *blood_last_trap_msg(void);
int32_t blood_cdylib_last_trap(void);

#ifdef __cplusplus
}
#endif

#endif /* PURRALLAX_CORE_C11_H */
