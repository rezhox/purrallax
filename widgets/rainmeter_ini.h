// SPDX-License-Identifier: MIT
#ifndef PURR_RAINMETER_INI_H
#define PURR_RAINMETER_INI_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RM_MAX_VARS 128
#define RM_MAX_MEASURES 64
#define RM_MAX_METERS 96
#define RM_MAX_UNSUP 16
#define RM_MAX_SHAPES 8
#define RM_MAX_SUBS 8
#define RM_HIST_LEN 64
#define RM_MAX_STR 256
#define RM_MAX_LONG 512

typedef struct {
    double r, g, b, a;
} RmColor;

typedef struct {
    char key[64];
    char val[RM_MAX_STR];
} RmVar;

typedef enum {
    RM_M_NONE = 0,
    RM_M_TIME,
    RM_M_CPU,
    RM_M_RAM,
    RM_M_SWAP,
    RM_M_DISK,
    RM_M_UPTIME,
    RM_M_NET_IN,
    RM_M_NET_OUT,
    RM_M_BATTERY,
    RM_M_CALC,
    RM_M_STRING,
    RM_M_MEDIA,      // Plugin=WebNowPlaying / NowPlaying -> Linux MPRIS
    RM_M_UNSUPPORTED // Windows DLL plugin / Script
} RmMeasureKind;

typedef struct {
    char from[96];
    char to[192];
} RmSub;

typedef struct {
    char name[64];
    RmMeasureKind kind;
    char format[128];
    char formula[RM_MAX_STR];
    char str_val[RM_MAX_STR];
    char raw_plugin[64];
    char media_type[48]; // Title, Artist, Album, Status, State, Progress, Duration, Position, Cover
    char drive[32];
    int cpu_index;       // 0 = total, 1..N = core
    int invert;
    int total;
    int percent;
    int max_value_set;
    int regexp_sub;
    RmSub subs[RM_MAX_SUBS];
    int num_subs;
    double min_val;
    double max_val;
    double num_val;
    char text_val[RM_MAX_STR];
} RmMeasure;

typedef enum {
    RM_T_NONE = 0,
    RM_T_STRING,
    RM_T_BAR,
    RM_T_ROUNDLINE,
    RM_T_HISTOGRAM,
    RM_T_SHAPE,
    RM_T_IMAGE
} RmMeterKind;

typedef enum {
    RM_ALIGN_LEFT = 0,
    RM_ALIGN_CENTER,
    RM_ALIGN_RIGHT
} RmAlign;

typedef enum {
    RM_VALIGN_TOP = 0,
    RM_VALIGN_CENTER,
    RM_VALIGN_BOTTOM
} RmVAlign;

typedef struct {
    char name[64];
    RmMeterKind kind;
    int has_x, has_y;
    char x_expr[48];
    char y_expr[48];
    double x, y;         // resolved pixels relative to skin top-left
    double w, h;         // resolved width/height
    int has_w, has_h;
    int pad_l, pad_t, pad_r, pad_b;
    int hidden;
    int dynamic_vars;

    char measure_names[4][64];
    int num_measures;

    // String meter
    char text[RM_MAX_LONG];
    char prefix[64];
    char postfix[64];
    char font_face[96];
    double font_size;
    RmColor font_color;
    int bold;
    int italic;
    double char_spacing;
    int str_case; // 0=none, 1=upper, 2=lower, 3=proper
    int num_decimals;
    int autoscale;
    int percentual;
    int clip_string;
    RmAlign align;
    RmVAlign valign;

    // Shared fill/background
    int has_solid;
    RmColor solid_color;
    int corner_radius;

    // Bar
    int bar_vertical;
    int bar_flip;
    RmColor bar_color;
    int has_bar_color;

    // Roundline
    double start_angle;
    double rotation_angle;
    double line_length;
    double line_start;
    double line_width;
    RmColor line_color;
    int solid_round;

    // Histogram
    RmColor primary_color;
    double hist[RM_HIST_LEN];
    int hist_head;
    int hist_count;

    // Shape (supports Shape=, Shape2=, ..., Shape8= with dynamic [Measure] refs)
    char shape_specs[RM_MAX_SHAPES][RM_MAX_LONG];
    int num_shapes;

    // Image (supports dynamic ImageName=[MeasureName] and ImageTint)
    char image_expr[RM_MAX_LONG];
    char image_path[RM_MAX_LONG];
    double image_alpha;
    int preserve_aspect;
    int has_tint;
    RmColor image_tint;

    // Click action (supports MPRIS Previous/Next/PlayPause/Play/Pause/Stop/SetPosition)
    char mouse_action[RM_MAX_STR];
    int action_kind; // 0=none, 1=prev, 2=next, 3=playpause, 4=play, 5=pause, 6=stop, 7=seek

    // Last rendered bounds (for relative r/R positioning & hit testing)
    double last_x, last_y, last_w, last_h;
    double hit_x, hit_y, hit_w, hit_h;
} RmMeter;

typedef struct {
    char skin_path[RM_MAX_LONG];
    char skin_dir[RM_MAX_LONG];
    time_t mtime;

    // [Metadata]
    char meta_name[128];
    char meta_author[96];
    char meta_version[48];
    char meta_info[256];

    // [Rainmeter]
    int update_ms;
    int bg_mode; // 0=image, 1=transparent, 2=solid
    RmColor solid_color;
    int has_solid;

    // Variables
    RmVar vars[RM_MAX_VARS];
    int num_vars;

    // Measures & Meters
    RmMeasure measures[RM_MAX_MEASURES];
    int num_measures;
    RmMeter meters[RM_MAX_METERS];
    int num_meters;

    // Unsupported plugin / script notices
    char unsupported[RM_MAX_UNSUP][96];
    int num_unsupported;

    // Computed skin canvas size (unscaled)
    double canvas_w;
    double canvas_h;
} RmSkin;

typedef struct {
    double cpu_total;
    double cpu_cores[64];
    int num_cores;

    double ram_used_bytes;
    double ram_total_bytes;
    double swap_used_bytes;
    double swap_total_bytes;
    double uptime_sec;

    double net_in_bps;
    double net_out_bps;

    double battery_pct;
    int battery_present;
    int ac_online;

    int has_media;
    char media_title[128];
    char media_artist[128];
    char media_album[128];
    char media_status[32]; // Playing, Paused, Stopped
    double media_pos_sec;
    double media_len_sec;
    double media_progress; // 0..1
} RmMetrics;

int rm_parse_color(const char *s, RmColor *out);
int rm_load_skin(const char *ini_path, int screen_w, int screen_h, RmSkin *out);
void rm_update_skin(RmSkin *skin, const RmMetrics *metrics, int screen_w, int screen_h);
void rm_format_bytes(double bytes, int decimals, char *buf, size_t len);
double rm_eval_expr(const char *expr, const RmSkin *skin);
void rm_expand_measures(const RmSkin *skin, const char *in, char *out, size_t out_sz);
void rm_resolve_path(const char *base_dir, const char *rel, char *out, size_t out_sz);
const RmMeasure *rm_find_measure(const RmSkin *skin, const char *name);
void rm_apply_str_case(char *s, int mode);

#ifdef __cplusplus
}
#endif

#endif // PURR_RAINMETER_INI_H
