// SPDX-License-Identifier: MIT
#ifndef PURR_RAINMETER_INI_H
#define PURR_RAINMETER_INI_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RM_MAX_VARS 192
#define RM_MAX_MEASURES 256
#define RM_MAX_METERS 192
#define RM_MAX_UNSUP 16
#define RM_MAX_SHAPES 8
#define RM_MAX_GRADS 4
#define RM_MAX_SUBS 32
#define RM_MAX_STYLES 24
#define RM_MAX_STYLE_KVS 20
#define RM_MAX_AUDIO_BANDS 64
#define RM_HIST_LEN 64
#define RM_MAX_STR 256
#define RM_MAX_LONG 512

typedef struct {
    double r, g, b, a;
} RmColor;

typedef struct {
    char key[64];
    char val[1024];
} RmVar;

typedef struct {
    char key[64];
    char val[RM_MAX_LONG];
} RmKV;

typedef struct {
    char name[64];
    RmKV kvs[RM_MAX_STYLE_KVS];
    int num_kvs;
} RmStyle;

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
    RM_M_RECYCLE,    // Measure=RecycleManager -> ~/.local/share/Trash
    RM_M_SYSINFO,    // Measure=SysInfo -> hostname/OS/user/screen/IP
    RM_M_LOOP,       // Measure=Loop
    RM_M_AUDIO,      // Plugin=AudioLevel -> PipeWire/PulseAudio FFT
    RM_M_WEBPARSER,  // Plugin=WebParser -> async HTTPS + GRegex
    RM_M_HWMON,      // CoreTemp / HWiNFO / SpeedFan / MSIAfterburner -> /sys/class/hwmon & drm
    RM_M_FOLDERINFO, // FolderInfo / FileView -> directory count & size
    RM_M_PING,       // Ping -> async TCP latency probe
    RM_M_QUOTE,      // Quote / QuotePlugin -> random line from file
    RM_M_CHAMELEON,  // Chameleon / WallpaperColor -> active wallpaper dominant RGB
    RM_M_ACTIONTIMER,// ActionTimer -> scheduled bang queue
    RM_M_SCRIPT,     // Measure=Script -> sandboxed Lua 5.4.7 SKIN: API
    RM_M_TOP,        // Conky ${top} / ${top_mem} process list
    RM_M_UNSUPPORTED // Unknown Windows-only DLL plugin
} RmMeasureKind;

#define RM_MAX_TOP 10
typedef struct {
    char name[32];
    int pid;
    double cpu_pct;
    double mem_pct;
} RmTopProc;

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
    char sysinfo_type[48];
    char recycle_type[32];
    char audio_type[24]; // RMS, FFT, Band
    int audio_band;
    int cpu_index;       // 0 = total, 1..N = core
    int invert;
    int total;
    int percent;
    int max_value_set;
    int regexp_sub;
    int update_divider;

    // Loop measure state
    double loop_start;
    double loop_end;
    double loop_step;
    double loop_cur;
    int loop_count;
    int loop_done;

    // WebParser measure config & cached result
    char wp_url[RM_MAX_LONG];
    char wp_regexp[RM_MAX_LONG];
    char wp_parent[64];
    int wp_string_index;
    int wp_update_rate;
    int64_t wp_next_ms;
    char wp_result[RM_MAX_LONG];
    char wp_raw_body[4096];

    // Native translated plugin fields
    char sensor_type[32]; // cpu_temp, gpu_temp, gpu_load, fan
    int sensor_index;
    char folder_path[RM_MAX_LONG];
    char folder_type[24]; // FileCount, FolderCount, FolderSize
    char ping_host[128];
    int ping_port;
    double ping_ms;
    int64_t ping_next_ms;
    char quote_path[RM_MAX_LONG];
    char quote_cur[RM_MAX_STR];
    int64_t quote_next_ms;
    char script_path[RM_MAX_LONG];
    void *lua_ctx;
    char timer_action[RM_MAX_STR];
    int timer_ms;
    int64_t timer_next_ms;

    // Conditional actions
    char if_cond[RM_MAX_STR];
    char if_true_action[RM_MAX_STR];
    char if_false_action[RM_MAX_STR];
    int if_last_state; // -1=unset, 0=false, 1=true
    int has_if_eq, has_if_ab, has_if_bl;
    double if_eq_val, if_ab_val, if_bl_val;
    char if_eq_action[RM_MAX_STR];
    char if_ab_action[RM_MAX_STR];
    char if_bl_action[RM_MAX_STR];

    // Plugin=InputText / Plugin=Mouse flags
    int is_input_text;
    char input_default[128];
    char input_command[RM_MAX_STR];

    // Conky ${top} / ${top_mem} selector
    int top_by_mem;
    int top_index; // 1-based
    int top_field; // 0=name, 1=cpu, 2=mem, 3=pid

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
    RM_T_IMAGE,
    RM_T_LINE,
    RM_T_ROTATOR,
    RM_T_BUTTON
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
    char group[48];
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
    int update_divider;
    double angle;        // radians (String/Image/Rotator rotation)

    char measure_names[4][64];
    int num_measures;

    // String meter
    char text[RM_MAX_LONG];
    char prefix[64];
    char postfix[64];
    char font_face[96];
    double font_size;
    RmColor font_color;
    char font_color_expr[96];
    int has_font_effect;
    int string_effect; // 0=none, 1=shadow, 2=border
    RmColor font_effect_color;
    int bold;
    int italic;
    int underline;
    double char_spacing;
    int has_inline_color;
    RmColor inline_color;
    double inline_size;
    int inline_weight;
    char inline_face[96];
    int has_inline_shadow;
    double inline_shadow_dx, inline_shadow_dy;
    RmColor inline_shadow_color;
    int str_case; // 0=none, 1=upper, 2=lower, 3=proper
    int num_decimals;
    int autoscale;
    int percentual;
    int clip_string; // 0=none, 1=ellipsis, 2=word-wrap
    RmAlign align;
    RmVAlign valign;

    // Shared fill/background
    int has_solid;
    RmColor solid_color;
    char solid_color_expr[96];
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

    // Histogram / Line graph
    RmColor primary_color;
    RmColor line_colors[4];
    double hist[RM_HIST_LEN];
    double hist_multi[4][RM_HIST_LEN];
    int hist_head;
    int hist_count;

    // Shape (supports Shape=, Shape2=, ..., Shape8= with dynamic [Measure] refs & named gradients)
    char shape_specs[RM_MAX_SHAPES][RM_MAX_LONG];
    int num_shapes;
    char grad_names[RM_MAX_GRADS][48];
    char grad_specs[RM_MAX_GRADS][RM_MAX_STR];
    int num_grads;

    // Image / Rotator / Button
    char image_expr[RM_MAX_LONG];
    char image_path[RM_MAX_LONG];
    char image_dir[RM_MAX_LONG];
    char mask_image_path[RM_MAX_LONG];
    char button_image_path[RM_MAX_LONG];
    double image_alpha;
    int preserve_aspect;
    int greyscale;
    int image_flip; // 0=none, 1=horiz, 2=vert, 3=both
    double image_rotate_deg;
    int has_tint;
    RmColor image_tint;
    double offset_x, offset_y; // Rotator pivot offset
    double rot_start_angle;
    double rot_angle;

    // Click / hover / drag / scroll actions
    char mouse_action[RM_MAX_STR];
    char left_down_action[RM_MAX_STR];
    char left_drag_action[RM_MAX_STR];
    char mouse_over_action[RM_MAX_STR];
    char mouse_leave_action[RM_MAX_STR];
    char right_mouse_action[RM_MAX_STR];
    char scroll_up_action[RM_MAX_STR];
    char scroll_down_action[RM_MAX_STR];
    int action_kind; // 0=none, 1=prev, 2=next, 3=playpause, 4=play, 5=pause, 6=stop, 7=seek, 8=bang, 9=url
    int hovered;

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
    int tick_count;
    char on_refresh_action[RM_MAX_STR];
    char scroll_up_action[RM_MAX_STR];
    char scroll_down_action[RM_MAX_STR];
    char context_titles[8][64];
    char context_actions[8][RM_MAX_STR];
    int num_context;
    char group[96];
    char root_config[96];
    char root_config_path[RM_MAX_LONG];
    char current_config[192];

    // Variables & Styles
    RmVar vars[RM_MAX_VARS];
    int num_vars;
    RmStyle styles[RM_MAX_STYLES];
    int num_styles;

    // Measures & Meters
    RmMeasure measures[RM_MAX_MEASURES];
    int num_measures;
    RmMeter meters[RM_MAX_METERS];
    int num_meters;

    // Unsupported plugin / script notices
    char unsupported[RM_MAX_UNSUP][96];
    int num_unsupported;

    // Computed skin canvas size (unscaled) & visible bounding-box origin offset
    double canvas_w;
    double canvas_h;
    double canvas_off_x;
    double canvas_off_y;

    // Optional Conky Cairo Lua draw hook (sandboxed Lua 5.4.7)
    char conky_lua_script[RM_MAX_LONG];
    char conky_lua_hook[64];
    void *conky_lua_ctx;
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
    char media_art_path[RM_MAX_LONG];
    double media_pos_sec;
    double media_len_sec;
    double media_progress; // 0..1

    // Trash (RecycleManager)
    int64_t trash_count;
    double trash_bytes;

    // SysInfo
    char host_name[128];
    char user_name[64];
    char os_version[128];
    char ip_address[64];

    // AudioLevel (PipeWire / PulseAudio loopback FFT)
    int audio_active;
    double audio_rms;
    double audio_bands[RM_MAX_AUDIO_BANDS];

    // Hardware sensors (/sys/class/hwmon & /sys/class/drm)
    double cpu_temp_c;
    double gpu_temp_c;
    double gpu_load_pct;
    double fan_rpm[4];
    int num_fans;

    // Chameleon dominant wallpaper color (0..255)
    int wall_r, wall_g, wall_b;
    int has_wall_color;

    // Top processes (Conky ${top} / ${top_mem})
    RmTopProc top_cpu[RM_MAX_TOP];
    int num_top_cpu;
    RmTopProc top_mem[RM_MAX_TOP];
    int num_top_mem;
} RmMetrics;

int rm_parse_color(const char *s, RmColor *out);
int rm_load_skin(const char *ini_path, int screen_w, int screen_h, RmSkin *out);
void rm_update_skin(RmSkin *skin, const RmMetrics *metrics, int screen_w, int screen_h);
void rm_format_bytes(double bytes, int decimals, char *buf, size_t len);
double rm_eval_expr(const char *expr, const RmSkin *skin);
void rm_expand_measures(const RmSkin *skin, const char *in, char *out, size_t out_sz);
void rm_decode_escapes(char *s, size_t sz);
void rm_resolve_path(const char *base_dir, const char *rel, char *out, size_t out_sz);
const RmMeasure *rm_find_measure(const RmSkin *skin, const char *name);
RmMeasure *rm_find_measure_mut(RmSkin *skin, const char *name);
RmMeter *rm_find_meter_mut(RmSkin *skin, const char *name);
const RmStyle *rm_find_style_const(const RmSkin *skin, const char *name);
const char *rm_find_style_kv(const RmSkin *skin, const char *style_name, const char *key);
void rm_set_var(RmSkin *skin, const char *key, const char *val);
const char *rm_get_var(const RmSkin *skin, const char *key);
int rm_write_key_value_file(const char *path, const char *section, const char *key, const char *value);
void rm_set_meter_hidden(RmSkin *skin, const char *name, int hidden);
void rm_set_group_hidden(RmSkin *skin, const char *group, int hidden);
void rm_apply_str_case(char *s, int mode);
int rm_compat_pct(const RmSkin *skin);

#ifdef __cplusplus
}
#endif

#endif // PURR_RAINMETER_INI_H
