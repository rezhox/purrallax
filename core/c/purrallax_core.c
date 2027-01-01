/* SPDX-License-Identifier: MIT
 * Purrallax cross-platform C11 core implementation.
 * Zero malloc/free — pure deterministic value transforms over caller-owned structs.
 */
#include "purrallax_core.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    return (v < lo) ? lo : (v > hi) ? hi : v;
}

static double clamp_unit(double v) {
    return (v < -1.0) ? -1.0 : (v > 1.0) ? 1.0 : v;
}

static bool ci_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        a++;
        b++;
    }
    return *a == *b;
}

static bool ci_contains(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return false;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nl) return true;
    }
    return false;
}

static bool ends_with_ci(const char *s, const char *suffix) {
    if (!s || !suffix) return false;
    size_t sl = strlen(s), xl = strlen(suffix);
    if (sl < xl) return false;
    return ci_eq(s + (sl - xl), suffix);
}

static bool is_blank(const char *s) {
    if (!s) return true;
    while (*s) {
        if (!isspace((unsigned char)*s)) return false;
        s++;
    }
    return true;
}

static void trim_copy(const char *src, char *dst, size_t dst_sz) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (*src && isspace((unsigned char)*src)) src++;
    size_t n = strlen(src);
    while (n > 0 && isspace((unsigned char)src[n - 1])) n--;
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ---------------- Engine State Machine ---------------- */

bool purr_core_must_sleep_gpu(const purrallax_core_abi_PurrEngineC *s) {
    if (!s) return true;
    if (s->outputs == 0 || s->fullscreen || s->occluded || s->locked || s->battery_saver) {
        return true;
    }
    if (s->kind == 0) return true;            /* Static */
    if (s->kind == 1) return s->idle != 0;    /* Parallax */
    return false;                             /* Video / Shader */
}

bool purr_core_is_gpu_active(int32_t worker) {
    return worker == 2 || worker == 3;
}

int32_t purr_core_desired_worker(const purrallax_core_abi_PurrEngineC *s) {
    if (!s || s->outputs == 0 || s->locked) return 0; /* Stopped */
    if (s->fullscreen || s->occluded || s->battery_saver) return 1; /* ShmStatic */
    if (s->kind == 0) return 1; /* Static */
    if (s->kind == 1) return s->idle ? 1 : 2; /* Parallax */
    if (s->kind == 2) return (s->decode_tier == 2) ? 1 : 3; /* Video */
    return 2; /* Shader */
}

int32_t purr_core_engine_init(purrallax_core_abi_PurrEngineC *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->outputs = 1;
    out->idle = 1;
    return 0;
}

int32_t purr_core_engine_step(purrallax_core_abi_PurrEngineC *state, int32_t signal_code, uint64_t arg) {
    if (!state) return 0;
    int32_t prev_worker = state->worker;
    int32_t prev_tier = state->decode_tier;
    int32_t mask = 0;

    switch (signal_code) {
        case 0: /* WallpaperChanged */
            state->kind = (int32_t)arg;
            if (state->kind < 0 || state->kind > 3) state->kind = 0;
            state->decode_tier = 0;
            state->idle = (state->kind == 0) ? 1 : 0;
            break;
        case 1: /* PointerMoved */
            if (state->idle) state->idle = 0;
            if (state->kind == 1 && !purr_core_must_sleep_gpu(state)) {
                mask |= 32 | 16; /* ScheduleIdleSleep | RequestFrame */
            }
            break;
        case 2: /* IdleTimeout */
            if (state->kind == 1) state->idle = 1;
            break;
        case 3: state->fullscreen = (arg != 0) ? 1 : 0; break;
        case 4: state->occluded = (arg != 0) ? 1 : 0; break;
        case 5: state->locked = (arg != 0) ? 1 : 0; break;
        case 6: state->battery_saver = (arg != 0) ? 1 : 0; break;
        case 7: state->outputs = arg; break;
        case 8: /* HwDecodeFailed */
            if (state->decode_tier == 0) state->decode_tier = 1;
            break;
        case 9: /* SwDecodeFailed */
        default:
            state->decode_tier = 2;
            break;
    }

    int32_t next_worker = purr_core_desired_worker(state);
    if (next_worker != prev_worker) {
        if (purr_core_is_gpu_active(prev_worker) && !purr_core_is_gpu_active(next_worker)) {
            mask |= 64 | 1; /* CancelIdleSleep | StopGpuWorker */
        }
        if (next_worker == 1) mask |= 2;            /* UploadShmStatic */
        else if (next_worker == 2) mask |= 4 | 32 | 16; /* StartParallax | ScheduleIdle | RequestFrame */
        else if (next_worker == 3) mask |= 8;       /* StartGpuVideo */
    } else if (next_worker == 3 && prev_tier != state->decode_tier) {
        mask |= 1 | 8; /* StopGpuWorker | StartGpuVideo */
    }
    state->worker = next_worker;
    return mask;
}

/* ---------------- Parallax Camera & UV Fit ---------------- */

int32_t purr_core_camera_init(purrallax_core_abi_PurrCameraC *out) {
    if (!out) return -1;
    out->cur_x = 0.0;
    out->cur_y = 0.0;
    out->target_x = 0.0;
    out->target_y = 0.0;
    return 0;
}

int32_t purr_core_camera_set_target(purrallax_core_abi_PurrCameraC *cam, double nx, double ny) {
    if (!cam) return -1;
    cam->target_x = clamp_unit(nx);
    cam->target_y = clamp_unit(ny);
    return 0;
}

int32_t purr_core_camera_step(purrallax_core_abi_PurrCameraC *cam, double dt_sec, double responsiveness) {
    if (!cam) return 0;
    double alpha = dt_sec * responsiveness;
    if (alpha < 0.0) alpha = 0.0;
    if (alpha > 1.0) alpha = 1.0;
    double nx = clamp_unit(cam->cur_x + (cam->target_x - cam->cur_x) * alpha);
    double ny = clamp_unit(cam->cur_y + (cam->target_y - cam->cur_y) * alpha);
    const double eps = 0.0005;
    if (fabs(cam->target_x - nx) <= eps && fabs(cam->target_y - ny) <= eps) {
        cam->cur_x = cam->target_x;
        cam->cur_y = cam->target_y;
        return 1;
    }
    cam->cur_x = nx;
    cam->cur_y = ny;
    return 0;
}

PurrUvRect purr_core_compute_uv_rect(int32_t fit, double src_w, double src_h, double dst_w, double dst_h) {
    PurrUvRect r = { 1.0, 1.0, 0.0, 0.0 };
    if (src_w <= 0.0 || src_h <= 0.0 || dst_w <= 0.0 || dst_h <= 0.0) return r;
    double src_ar = src_w / src_h;
    double dst_ar = dst_w / dst_h;
    if (fit == 2) return r; /* Stretch */
    if (fit == 0) { /* Fill */
        if (dst_ar > src_ar) { r.scale_y = src_ar / dst_ar; r.offset_y = (1.0 - r.scale_y) * 0.5; }
        else { r.scale_x = dst_ar / src_ar; r.offset_x = (1.0 - r.scale_x) * 0.5; }
    } else if (fit == 1) { /* Fit */
        if (dst_ar > src_ar) { r.scale_x = dst_ar / src_ar; r.offset_x = (1.0 - r.scale_x) * 0.5; }
        else { r.scale_y = src_ar / dst_ar; r.offset_y = (1.0 - r.scale_y) * 0.5; }
    } else { /* Center */
        r.scale_x = dst_w / src_w;
        r.scale_y = dst_h / src_h;
        r.offset_x = (1.0 - r.scale_x) * 0.5;
        r.offset_y = (1.0 - r.scale_y) * 0.5;
    }
    return r;
}

/* ---------------- Adaptive Governor ---------------- */

static uint32_t clamp_cap(uint32_t max_fps) {
    return (max_fps < 15u) ? 15u : (max_fps > 240u) ? 240u : max_fps;
}

int32_t purr_core_governor_init(purrallax_core_abi_PurrGovernorC *out, uint32_t max_fps) {
    if (!out) return -1;
    out->target_fps = clamp_cap(max_fps);
    out->scale_pct = 100u;
    out->high_streak = 0u;
    out->low_streak = 0u;
    return 0;
}

int32_t purr_core_governor_update(purrallax_core_abi_PurrGovernorC *st, uint32_t max_fps, uint32_t cpu_pct) {
    if (!st) return 0;
    uint32_t cap = clamp_cap(max_fps);
    uint32_t min_fps = (cap < 15u) ? cap : 15u;
    const uint32_t high_cpu = 12u, low_cpu = 4u, min_scale = 50u, cooldown = 2u;

    if (cpu_pct >= high_cpu) {
        st->high_streak++;
        st->low_streak = 0u;
        if (st->high_streak >= cooldown) {
            st->high_streak = 0u;
            if (st->target_fps > min_fps) {
                st->target_fps = (st->target_fps > 15u + min_fps) ? (st->target_fps - 15u) : min_fps;
            } else if (st->scale_pct > min_scale) {
                st->scale_pct = (st->scale_pct > 10u + min_scale) ? (st->scale_pct - 10u) : min_scale;
            }
        }
    } else if (cpu_pct <= low_cpu) {
        st->low_streak++;
        st->high_streak = 0u;
        if (st->low_streak >= cooldown) {
            st->low_streak = 0u;
            if (st->scale_pct < 100u) {
                st->scale_pct = (st->scale_pct + 10u > 100u) ? 100u : (st->scale_pct + 10u);
            } else if (st->target_fps < cap) {
                st->target_fps = (st->target_fps + 15u > cap) ? cap : (st->target_fps + 15u);
            }
        }
    } else {
        st->high_streak = 0u;
        st->low_streak = 0u;
    }
    return (int32_t)st->target_fps;
}

/* ---------------- Appearance ---------------- */

int32_t purr_core_bar_accent_mode(int32_t translucent_bars, int32_t dynamic_blur) {
    if (!translucent_bars) return 0;
    return dynamic_blur ? 2 : 1;
}

const char *purr_core_bar_accent_name(int32_t translucent_bars, int32_t dynamic_blur) {
    int32_t m = purr_core_bar_accent_mode(translucent_bars, dynamic_blur);
    if (m == 1) return "translucent";
    if (m == 2) return "blur";
    return "disabled";
}

/* ---------------- Playlist ---------------- */

bool purr_core_in_time_window(uint32_t start_min, uint32_t end_min, uint32_t minute_of_day) {
    uint32_t m = minute_of_day % 1440u;
    uint32_t s = start_min % 1440u;
    uint32_t e = end_min % 1440u;
    if (s == e) return true;
    return (s < e) ? (m >= s && m < e) : (m >= s || m < e);
}

uint64_t purr_core_next_index(uint64_t current, uint64_t len) {
    return (len == 0u) ? 0u : ((current + 1u) % len);
}

uint64_t purr_core_prev_index(uint64_t current, uint64_t len) {
    if (len == 0u) return 0u;
    uint64_t idx = current % len;
    return (idx == 0u) ? (len - 1u) : (idx - 1u);
}

double purr_core_crossfade_progress(uint64_t elapsed_ms, uint64_t duration_ms) {
    if (duration_ms == 0u || elapsed_ms >= duration_ms) return 1.0;
    return (double)elapsed_ms / (double)duration_ms;
}

/* ---------------- Manifest Validation ---------------- */

static bool is_unsafe_manifest_path(const char *p) {
    if (!p) return true;
    return p[0] == '/' || strstr(p, "..") != NULL || strchr(p, '\\') != NULL;
}

static bool has_exec_ext(const char *p) {
    return ends_with_ci(p, ".sh") || ends_with_ci(p, ".so") || ends_with_ci(p, ".dll") ||
           ends_with_ci(p, ".exe") || ends_with_ci(p, ".js") || ends_with_ci(p, ".py") ||
           ends_with_ci(p, ".wasm");
}

PurrManifestErr purr_core_validate_manifest(
    const char *id, int32_t kind, const char *media_path, const char *depth_path,
    uint32_t max_fps, double parallax_strength) {
    if (is_blank(id)) return PURR_ME_EMPTY_ID;
    if (is_blank(media_path)) return PURR_ME_EMPTY_PATH;
    if (is_unsafe_manifest_path(media_path)) return PURR_ME_UNSAFE_PATH;
    if (has_exec_ext(media_path)) return PURR_ME_UNSUPPORTED_EXEC;
    if (kind == 1) { /* Parallax */
        if (is_blank(depth_path)) return PURR_ME_MISSING_DEPTH_MAP;
        if (is_unsafe_manifest_path(depth_path)) return PURR_ME_UNSAFE_PATH;
        if (has_exec_ext(depth_path)) return PURR_ME_UNSUPPORTED_EXEC;
    }
    if (max_fps == 0u || max_fps > 240u) return PURR_ME_INVALID_FPS;
    if (parallax_strength < 0.0 || parallax_strength > 1.0) return PURR_ME_INVALID_STRENGTH;
    return PURR_ME_OK;
}

/* ---------------- Widgets & Rainmeter Plugin Router ---------------- */

void purr_core_clamp_widget_cfg(PurrWidgetCfg *c) {
    if (!c) return;
    int32_t sx = (c->scale_x_pct <= 0) ? c->scale_pct : c->scale_x_pct;
    int32_t sy = (c->scale_y_pct <= 0) ? c->scale_pct : c->scale_y_pct;
    sx = clamp_i32(sx, 50, 400);
    sy = clamp_i32(sy, 50, 400);
    c->x = clamp_i32(c->x, -4096, 8192);
    c->y = clamp_i32(c->y, -4096, 8192);
    c->anchor = clamp_i32(c->anchor, 0, 4);
    c->monitor = clamp_i32(c->monitor, -1, 15);
    c->opacity_pct = clamp_i32(c->opacity_pct, 10, 100);
    c->scale_x_pct = sx;
    c->scale_y_pct = sy;
    c->scale_pct = clamp_i32((sx + sy) / 2, 50, 400);
    c->refresh_override_ms = (c->refresh_override_ms <= 0) ? 0 : clamp_i32(c->refresh_override_ms, 100, 60000);
}

void purr_core_reset_widget_aspect(PurrWidgetCfg *c) {
    if (!c) return;
    purr_core_clamp_widget_cfg(c);
    c->scale_x_pct = c->scale_pct;
    c->scale_y_pct = c->scale_pct;
}

PurrWidgetErr purr_core_validate_widget(const PurrWidgetCfg *c) {
    if (!c || is_blank(c->id)) return PURR_WE_EMPTY_ID;
    if (is_blank(c->skin_path)) return PURR_WE_EMPTY_PATH;
    if (strstr(c->skin_path, "..") || strpbrk(c->skin_path, "\n\r\t") ||
        strstr(c->id, "..") || strchr(c->id, '/') || strchr(c->id, '\\')) {
        return PURR_WE_UNSAFE_PATH;
    }
    if (!ends_with_ci(c->skin_path, ".ini") && !ends_with_ci(c->skin_path, ".prw")) {
        return PURR_WE_UNSUPPORTED_EXT;
    }
    return PURR_WE_OK;
}

const char *purr_core_translate_plugin(const char *name) {
    char t[64];
    trim_copy(name, t, sizeof(t));
    if (ci_eq(t, "webnowplaying") || ci_eq(t, "nowplaying")) return "mpris";
    if (ci_eq(t, "audiolevel")) return "pipewire_fft";
    if (ci_eq(t, "webparser")) return "https_regex";
    if (ci_eq(t, "recyclemanager")) return "linux_trash";
    if (ci_eq(t, "sysinfo")) return "linux_sysinfo";
    if (ci_eq(t, "coretemp") || ci_eq(t, "hwinfo") || ci_eq(t, "speedfan") || ci_eq(t, "msiafterburner")) return "linux_hwmon";
    if (ci_eq(t, "folderinfo") || ci_eq(t, "fileview")) return "linux_dir";
    if (ci_eq(t, "actiontimer")) return "action_timer";
    if (ci_eq(t, "ping") || ci_eq(t, "pingplugin")) return "tcp_ping";
    if (ci_eq(t, "quote") || ci_eq(t, "quoteplugin")) return "quote_file";
    if (ci_eq(t, "chameleon") || ci_eq(t, "wallpapercolor")) return "wallpaper_color";
    if (ci_eq(t, "script") || ci_eq(t, "lua")) return "lua54_sandbox";
    return "unsupported";
}

bool purr_core_is_supported_measure(const char *name) {
    char t[64];
    trim_copy(name, t, sizeof(t));
    return ci_eq(t, "time") || ci_eq(t, "cpu") || ci_eq(t, "physicalmemory") ||
           ci_eq(t, "swapmemory") || ci_eq(t, "freediskspace") || ci_eq(t, "uptime") ||
           ci_eq(t, "netin") || ci_eq(t, "netout") || ci_eq(t, "battery") ||
           ci_eq(t, "power") || ci_eq(t, "calc") || ci_eq(t, "string") ||
           ci_eq(t, "loop") || ci_eq(t, "script") || ci_eq(t, "recyclemanager") ||
           ci_eq(t, "sysinfo") || ci_eq(t, "webparser") || ci_eq(t, "plugin");
}

bool purr_core_is_supported_plugin(const char *name) {
    return strcmp(purr_core_translate_plugin(name), "unsupported") != 0;
}

bool purr_core_is_supported_meter(const char *name) {
    char t[64];
    trim_copy(name, t, sizeof(t));
    return ci_eq(t, "string") || ci_eq(t, "bar") || ci_eq(t, "roundline") ||
           ci_eq(t, "histogram") || ci_eq(t, "shape") || ci_eq(t, "image") ||
           ci_eq(t, "line") || ci_eq(t, "rotator") || ci_eq(t, "button");
}

const char *purr_core_classify_action(const char *action) {
    if (!action) return "none";
    if (ci_contains(action, "setposition")) return "seek";
    if (ci_contains(action, "previous")) return "prev";
    if (ci_contains(action, "next")) return "next";
    if (ci_contains(action, "playpause")) return "playpause";
    if (ci_contains(action, "pause")) return "pause";
    if (ci_contains(action, "play")) return "play";
    if (ci_contains(action, "stop")) return "stop";
    if (ci_contains(action, "!showmetergroup")) return "show_group";
    if (ci_contains(action, "!hidemetergroup")) return "hide_group";
    if (ci_contains(action, "!togglemetergroup")) return "toggle_group";
    if (ci_contains(action, "!showmeter")) return "show_meter";
    if (ci_contains(action, "!hidemeter")) return "hide_meter";
    if (ci_contains(action, "!togglemeter")) return "toggle_meter";
    if (ci_contains(action, "!setvariable")) return "set_var";
    if (ci_contains(action, "!setoption")) return "set_opt";
    if (ci_contains(action, "!refresh")) return "refresh";
    if (ci_contains(action, "!updatemeter") || ci_contains(action, "!redraw")) return "redraw";
    if (ci_contains(action, "https://") || ci_contains(action, "http://")) return "open_url";
    return "none";
}

bool purr_core_is_safe_open_url(const char *url) {
    char t[512];
    trim_copy(url, t, sizeof(t));
    if (strncmp(t, "https://", 8) != 0 && strncmp(t, "http://", 7) != 0) return false;
    return strpbrk(t, " \t;|&\x60$\n\r") == NULL;
}

int32_t purr_core_compat_score_pct(int32_t supported, int32_t total) {
    if (total <= 0) return 100;
    return clamp_i32((supported * 100) / total, 0, 100);
}

/* Legacy ABI shims */
int32_t blood_thread_enter(void) { return 0; }
void blood_thread_leave(void) {}
int32_t blood_last_trap_code(void) { return 0; }
const char *blood_last_trap_msg(void) { return ""; }
int32_t blood_cdylib_last_trap(void) { return 0; }
