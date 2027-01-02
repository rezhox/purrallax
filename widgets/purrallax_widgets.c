// SPDX-License-Identifier: MIT
// Native ultra-light Rainmeter-compatible desktop widget overlay for Purrallax.
// - Wayland: wlr-layer-shell LAYER_BOTTOM on wlroots/KDE/COSMIC; xdg_toplevel
//   (app_id=purrallax-widgets) anchored above wallpaper & below normal windows on GNOME.
// - Crisp Cairo + Pango rendering into a single double-buffered ARGB8888 wl_shm surface.
// - Empty wl_surface input region in normal mode (100% click-through to desktop icons);
//   widget-scoped input region in Edit Mode for direct drag + 16px snap-to-grid.
// - Zero WebView, redraws only when values change, pauses at 0% CPU when fullscreen/locked.

#define _GNU_SOURCE
#include "rainmeter_ini.h"
#include "conky_cairo_lua.h"
#include "rm_lua.h"

#include <cairo/cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <fontconfig/fontconfig.h>
#include <gio/gio.h>
#include <glib.h>
#include <ifaddrs.h>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pango/pangocairo.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>

#include "../video_dmabuf/protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "../video_dmabuf/protocols/xdg-shell-client-protocol.h"

#define MAX_WIDGETS 96
#define SNAP_GRID 16
#define SHM_SLOTS 2

typedef struct {
    char id[64];
    char skin_path[RM_MAX_LONG];
    int enabled;
    int x, y;
    char anchor[24]; // top_left, top_right, bottom_left, bottom_right, center
    int monitor;
    int opacity_pct;
    int scale_pct;
    int scale_x_pct;
    int scale_y_pct;
    int click_through;
    int pause_fullscreen;
    int refresh_override_ms;

    RmSkin skin;
    int loaded;
    int64_t next_update_ms;
    int64_t fade_start_ms;
    double fade_alpha;
    // Last computed screen-space box (scaled)
    double box_x, box_y, box_w, box_h;
} WidgetInst;

typedef struct {
    struct wl_buffer *buf;
    uint8_t *ptr;
    size_t size;
    int w, h;
    int busy;
} ShmBuf;

static volatile sig_atomic_t g_stop = 0;

static struct wl_display *g_wl = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct wl_seat *g_seat = NULL;
static struct wl_pointer *g_ptr = NULL;
static struct wl_keyboard *g_kbd = NULL;
static struct wl_cursor_theme *g_cursor_theme = NULL;
static struct wl_surface *g_cursor_surf = NULL;
static uint32_t g_ptr_enter_serial = 0;
static const char *g_cur_cursor = NULL;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static struct xdg_wm_base *g_xdg_base = NULL;
static struct wl_output *g_output = NULL;

static struct wl_surface *g_surf = NULL;
static struct zwlr_layer_surface_v1 *g_layer_surf = NULL;
static struct xdg_surface *g_xdg_surf = NULL;
static struct xdg_toplevel *g_xdg_top = NULL;

static int g_win_w = 1920;
static int g_win_h = 1080;
static int g_configured = 0;
static int g_frame_pending = 0;
static int64_t g_frame_pending_since_ms = 0;
static int g_surface_kind = 0; // 1=layer-shell, 2=xdg

static ShmBuf g_shm_bufs[SHM_SLOTS];
static int g_cur_slot = 0;

static int g_ipc_fd = -1;
static char g_ipc_path[256] = "";
static char g_conf_path[512] = "";
static time_t g_conf_mtime = 0;

static WidgetInst g_widgets[MAX_WIDGETS];
static int g_num_widgets = 0;
static int g_edit_mode = 0;
static int g_paused = 0;
static int g_dirty = 1;
static int g_input_dirty = 1;

// Dragging & resizing state (Edit Mode)
// g_resize_mode: 0=move, 1=corner uniform, 2=right edge (width), 3=bottom edge (height)
static double g_ptr_x = 0, g_ptr_y = 0;
static int g_drag_idx = -1;
static int g_selected_idx = -1;

// Normal-mode interactive drag slider, right-click context menu & InputText overlay state
static int g_slider_w = -1;
static int g_slider_mt = -1;
static int g_ctx_open = 0;
static int g_ctx_w = -1;
static double g_ctx_x = 0, g_ctx_y = 0;
static int g_ctx_hover = -1;
static int g_input_active = 0;
static int g_input_w = -1;
static int g_input_ms = -1;
static char g_input_buf[256] = "";
static int g_kbd_shift = 0;
static int g_kbd_alt = 0;
static int g_resize_mode = 0;
static double g_drag_off_x = 0, g_drag_off_y = 0;
static double g_resize_start_x = 0, g_resize_start_y = 0;
static double g_resize_pin_x = 0, g_resize_pin_y = 0;
static int g_resize_start_sx = 100, g_resize_start_sy = 100;
static double g_bbox_min_x = 0, g_bbox_min_y = 0, g_bbox_max_x = 0, g_bbox_max_y = 0;
static char g_mpris_bus[192] = "";
static char g_mpris_obj_path[192] = "";
static char g_mpris_trackid[256] = "";
static char g_hits_path[288] = "";
static char g_last_hits[2048] = "";

// System metrics sampling state
static RmMetrics g_metrics;
static uint64_t g_prev_cpu_total[65];
static uint64_t g_prev_cpu_idle[65];
static uint64_t g_prev_rx = 0, g_prev_tx = 0;
static int64_t g_prev_net_ms = 0;
static int64_t g_next_metrics_ms = 0;
static int64_t g_next_mpris_ms = 0;
static int64_t g_next_trash_ms = 0;
static int64_t g_next_hwmon_ms = 0;
static int64_t g_next_folder_ms = 0;
static int64_t g_next_chameleon_ms = 0;
static int64_t g_next_top_ms = 0;
static int64_t g_next_watch_ms = 0;
static GDBusConnection *g_dbus = NULL;
static void register_skin_fonts(const RmSkin *sk);
static void execute_rm_action(WidgetInst *w, const char *action);
static void run_measure_conditions(WidgetInst *w);
static void sync_audio_collector(void);
static void layout_and_draw_skin(cairo_t *cr, WidgetInst *w, int draw);
static void compute_widget_box(WidgetInst *w);

static void free_skin_lua(RmSkin *sk) {
    if (!sk) return;
    for (int i = 0; i < sk->num_measures; i++) {
        if (sk->measures[i].lua_ctx) {
            rm_lua_destroy((RmLuaCtx *)sk->measures[i].lua_ctx);
            sk->measures[i].lua_ctx = NULL;
        }
    }
    if (sk->conky_lua_ctx) {
        conky_lua_destroy((ConkyLuaCtx *)sk->conky_lua_ctx);
        sk->conky_lua_ctx = NULL;
    }
}

// Live PipeWire/PulseAudio loopback FFT thread (runs ONLY when an AudioLevel widget is loaded)
static pthread_t g_audio_thread;
static volatile sig_atomic_t g_audio_running = 0;
static pthread_mutex_t g_audio_mtx = PTHREAD_MUTEX_INITIALIZER;
static double g_audio_rms_buf = 0.0;
static double g_audio_bands_buf[RM_MAX_AUDIO_BANDS];
static FILE *g_audio_pipe = NULL;

// Async WebParser mutex
static pthread_mutex_t g_wp_mtx = PTHREAD_MUTEX_INITIALIZER;

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static void copy_cstr(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= sz) n = sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void resolve_paths(void) {
    const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
    if (xdg_rt && xdg_rt[0]) {
        snprintf(g_ipc_path, sizeof(g_ipc_path), "%s/purrallax-widgets.sock", xdg_rt);
        snprintf(g_hits_path, sizeof(g_hits_path), "%s/purrallax-widgets.hits", xdg_rt);
    } else {
        snprintf(g_ipc_path, sizeof(g_ipc_path), "/tmp/purrallax-widgets-%ld.sock", (long)getuid());
        snprintf(g_hits_path, sizeof(g_hits_path), "/tmp/purrallax-widgets-%ld.hits", (long)getuid());
    }

    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg_cfg && xdg_cfg[0])
        snprintf(g_conf_path, sizeof(g_conf_path), "%s/purrallax/widgets.conf", xdg_cfg);
    else if (home && home[0])
        snprintf(g_conf_path, sizeof(g_conf_path), "%s/.config/purrallax/widgets.conf", home);
    else
        copy_cstr(g_conf_path, sizeof(g_conf_path), "/tmp/purrallax-widgets.conf");
}

// ---------------------------------------------------------------------------
// Config load/save (shared tab-separated format with core/widgets.blood & UI)
// ---------------------------------------------------------------------------
static void save_conf(void) {
    char tmp[560];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_conf_path);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "# Purrallax widgets config (tab-separated)\n");
    fprintf(fp, "@edit %d\n", g_edit_mode ? 1 : 0);
    for (int i = 0; i < g_num_widgets; i++) {
        const WidgetInst *w = &g_widgets[i];
        int sx = w->scale_x_pct > 0 ? w->scale_x_pct : w->scale_pct;
        int sy = w->scale_y_pct > 0 ? w->scale_y_pct : w->scale_pct;
        fprintf(fp, "%s\t%d\t%d\t%d\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%s\t%d\t%d\n",
                w->id, w->enabled ? 1 : 0, w->x, w->y, w->anchor, w->monitor,
                w->opacity_pct, w->scale_pct, w->click_through ? 1 : 0,
                w->pause_fullscreen ? 1 : 0, w->refresh_override_ms, w->skin_path,
                sx, sy);
    }
    fclose(fp);
    rename(tmp, g_conf_path);
    struct stat st;
    if (stat(g_conf_path, &st) == 0) g_conf_mtime = st.st_mtime;
}

static void load_conf(void) {
    struct stat st;
    if (stat(g_conf_path, &st) != 0) {
        g_num_widgets = 0;
        g_conf_mtime = 0;
        g_dirty = 1;
        g_input_dirty = 1;
        return;
    }
    g_conf_mtime = st.st_mtime;

    FILE *fp = fopen(g_conf_path, "r");
    if (!fp) return;

    /* Snapshot previously loaded widgets so unchanged widgets keep fade_alpha=1.0
     * while newly added/switched/moved widgets smoothly fade in over 260ms. */
    typedef struct { char id[64]; char skin_path[RM_MAX_LONG]; int x, y; } PrevWid;
    PrevWid prev_w[MAX_WIDGETS];
    int prev_n = 0;
    for (int i = 0; i < g_num_widgets && prev_n < MAX_WIDGETS; i++) {
        if (!g_widgets[i].loaded) continue;
        copy_cstr(prev_w[prev_n].id, sizeof(prev_w[prev_n].id), g_widgets[i].id);
        copy_cstr(prev_w[prev_n].skin_path, sizeof(prev_w[prev_n].skin_path), g_widgets[i].skin_path);
        prev_w[prev_n].x = g_widgets[i].x;
        prev_w[prev_n].y = g_widgets[i].y;
        prev_n++;
    }
    int64_t load_now_ms = mono_ms();

    /* Free existing Lua VMs and reset drag state before reloading so adding/removing
     * a 2nd widget never leaks Lua state or leaves g_drag_idx pointing at the wrong slot. */
    for (int i = 0; i < g_num_widgets; i++) free_skin_lua(&g_widgets[i].skin);
    g_drag_idx = -1;
    g_resize_mode = 0;

    int count = 0;
    char line[1024];
    while (fgets(line, sizeof(line), fp) && count < MAX_WIDGETS) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        if (n == 0 || line[0] == '#') continue;
        if (strncmp(line, "@edit ", 6) == 0) {
            g_edit_mode = atoi(line + 6) != 0;
            continue;
        }
        char *fields[14];
        int nf = 0;
        char *p = line;
        while (nf < 14 && p) {
            fields[nf++] = p;
            char *tab = strchr(p, '\t');
            if (!tab) break;
            *tab = '\0';
            p = tab + 1;
        }
        if (nf < 12) continue;

        WidgetInst *w = &g_widgets[count++];
        w->loaded = 0;
        w->next_update_ms = 0;
        w->fade_start_ms = 0;
        w->fade_alpha = 1.0;
        w->box_x = w->box_y = w->box_w = w->box_h = 0.0;
        copy_cstr(w->id, sizeof(w->id), fields[0]);
        w->enabled = atoi(fields[1]) != 0;
        w->x = atoi(fields[2]);
        w->y = atoi(fields[3]);
        copy_cstr(w->anchor, sizeof(w->anchor), fields[4][0] ? fields[4] : "top_left");
        w->monitor = atoi(fields[5]);
        w->opacity_pct = atoi(fields[6]);
        if (w->opacity_pct < 10) w->opacity_pct = 10;
        if (w->opacity_pct > 100) w->opacity_pct = 100;
        w->scale_pct = atoi(fields[7]);
        if (w->scale_pct < 50) w->scale_pct = 50;
        if (w->scale_pct > 400) w->scale_pct = 400;
        w->scale_x_pct = (nf >= 13 && fields[12][0]) ? atoi(fields[12]) : w->scale_pct;
        w->scale_y_pct = (nf >= 14 && fields[13][0]) ? atoi(fields[13]) : w->scale_pct;
        if (w->scale_x_pct < 50) w->scale_x_pct = 50;
        if (w->scale_x_pct > 400) w->scale_x_pct = 400;
        if (w->scale_y_pct < 50) w->scale_y_pct = 50;
        if (w->scale_y_pct > 400) w->scale_y_pct = 400;
        w->click_through = atoi(fields[8]) != 0;
        w->pause_fullscreen = atoi(fields[9]) != 0;
        w->refresh_override_ms = atoi(fields[10]);
        copy_cstr(w->skin_path, sizeof(w->skin_path), fields[11]);

        if (w->enabled && rm_load_skin(w->skin_path, g_win_w, g_win_h, &w->skin) == 0) {
            w->loaded = 1;
            register_skin_fonts(&w->skin);
            int unchanged = 0;
            for (int pi = 0; pi < prev_n; pi++) {
                if (strcmp(prev_w[pi].id, w->id) == 0 &&
                    strcmp(prev_w[pi].skin_path, w->skin_path) == 0 &&
                    prev_w[pi].x == w->x && prev_w[pi].y == w->y) {
                    unchanged = 1;
                    break;
                }
            }
            if (unchanged) {
                w->fade_start_ms = 0;
                w->fade_alpha = 1.0;
            } else {
                w->fade_start_ms = load_now_ms;
                w->fade_alpha = 0.0;
            }
            rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
            if (w->skin.on_refresh_action[0]) execute_rm_action(w, w->skin.on_refresh_action);
            run_measure_conditions(w);
            w->next_update_ms = 0;
        }
    }
    fclose(fp);
    g_num_widgets = count;
    if (g_selected_idx >= g_num_widgets) g_selected_idx = -1;
    if (g_edit_mode) g_paused = 0;
    /* Immediately measure bounding boxes so input region & hit-testing are valid
     * even before the next Wayland frame callback fires. */
    cairo_surface_t *ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t *mcr = cairo_create(ms);
    for (int i = 0; i < g_num_widgets; i++) {
        if (!g_widgets[i].loaded) continue;
        layout_and_draw_skin(mcr, &g_widgets[i], 0);
        compute_widget_box(&g_widgets[i]);
    }
    cairo_destroy(mcr);
    cairo_surface_destroy(ms);
    sync_audio_collector();
    g_dirty = 1;
    g_input_dirty = 1;
}

// ---------------------------------------------------------------------------
// Live Linux system & MPRIS collectors
// ---------------------------------------------------------------------------
static void sample_cpu(void) {
    FILE *fp = fopen("/proc/stat", "r");
    if (!fp) return;
    char line[256];
    int core_idx = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "cpu", 3) != 0) break;
        int slot = 0;
        if (line[3] == ' ') {
            slot = 0;
        } else if (line[3] >= '0' && line[3] <= '9') {
            slot = 1 + atoi(line + 3);
            if (slot > 64) continue;
            if (slot > core_idx) core_idx = slot;
        } else {
            continue;
        }
        unsigned long long u=0, n=0, s=0, id=0, io=0, irq=0, sirq=0, st=0;
        const char *sp = strchr(line, ' ');
        if (!sp) continue;
        sscanf(sp, " %llu %llu %llu %llu %llu %llu %llu %llu",
               &u, &n, &s, &id, &io, &irq, &sirq, &st);
        uint64_t total = u + n + s + id + io + irq + sirq + st;
        uint64_t idle = id + io;
        uint64_t dt = (g_prev_cpu_total[slot] > 0 && total >= g_prev_cpu_total[slot])
            ? (total - g_prev_cpu_total[slot]) : 0;
        uint64_t di = (g_prev_cpu_idle[slot] > 0 && idle >= g_prev_cpu_idle[slot])
            ? (idle - g_prev_cpu_idle[slot]) : 0;
        g_prev_cpu_total[slot] = total;
        g_prev_cpu_idle[slot] = idle;
        if (dt > 0) {
            double pct = (1.0 - (double)di / (double)dt) * 100.0;
            if (pct < 0.0) pct = 0.0;
            if (pct > 100.0) pct = 100.0;
            if (slot == 0) g_metrics.cpu_total = pct;
            else g_metrics.cpu_cores[slot - 1] = pct;
        }
    }
    g_metrics.num_cores = core_idx;
    fclose(fp);
}

static void sample_mem_uptime(void) {
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        char k[64];
        unsigned long long v = 0;
        double mt = 0, ma = 0, st = 0, sf = 0;
        while (fscanf(fp, "%63s %llu %*s\n", k, &v) == 2) {
            if (strcmp(k, "MemTotal:") == 0) mt = (double)v * 1024.0;
            else if (strcmp(k, "MemAvailable:") == 0) ma = (double)v * 1024.0;
            else if (strcmp(k, "SwapTotal:") == 0) st = (double)v * 1024.0;
            else if (strcmp(k, "SwapFree:") == 0) sf = (double)v * 1024.0;
        }
        fclose(fp);
        g_metrics.ram_total_bytes = mt;
        g_metrics.ram_used_bytes = (mt >= ma) ? (mt - ma) : 0.0;
        g_metrics.swap_total_bytes = st;
        g_metrics.swap_used_bytes = (st >= sf) ? (st - sf) : 0.0;
    }

    fp = fopen("/proc/uptime", "r");
    if (fp) {
        double up = 0;
        if (fscanf(fp, "%lf", &up) == 1) g_metrics.uptime_sec = up;
        fclose(fp);
    }
}

static void sample_net(int64_t now_ms) {
    FILE *fp = fopen("/proc/net/dev", "r");
    if (!fp) return;
    char line[512];
    int ln = 0;
    uint64_t rx_sum = 0, tx_sum = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (++ln <= 2) continue;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        char *iface = line;
        while (*iface == ' ' || *iface == '\t') iface++;
        if (strcmp(iface, "lo") == 0) continue;
        unsigned long long rx = 0, tx = 0;
        if (sscanf(colon + 1, " %llu %*u %*u %*u %*u %*u %*u %*u %llu", &rx, &tx) == 2) {
            rx_sum += rx;
            tx_sum += tx;
        }
    }
    fclose(fp);
    if (g_prev_net_ms > 0 && now_ms > g_prev_net_ms) {
        double dt = (double)(now_ms - g_prev_net_ms) / 1000.0;
        g_metrics.net_in_bps = (rx_sum >= g_prev_rx) ? (double)(rx_sum - g_prev_rx) / dt : 0.0;
        g_metrics.net_out_bps = (tx_sum >= g_prev_tx) ? (double)(tx_sum - g_prev_tx) / dt : 0.0;
    }
    g_prev_rx = rx_sum;
    g_prev_tx = tx_sum;
    g_prev_net_ms = now_ms;
}

static void sample_battery(void) {
    g_metrics.battery_present = 0;
    g_metrics.ac_online = 0;
    const char *bats[] = {
        "/sys/class/power_supply/BAT0/capacity",
        "/sys/class/power_supply/BAT1/capacity",
        "/sys/class/power_supply/BATC/capacity",
    };
    for (int i = 0; i < 3; i++) {
        FILE *fp = fopen(bats[i], "r");
        if (fp) {
            double pct = 0;
            if (fscanf(fp, "%lf", &pct) == 1) {
                g_metrics.battery_pct = pct;
                g_metrics.battery_present = 1;
            }
            fclose(fp);
            break;
        }
    }
    const char *acs[] = {
        "/sys/class/power_supply/AC/online",
        "/sys/class/power_supply/ACAD/online",
        "/sys/class/power_supply/ADP0/online",
        "/sys/class/power_supply/ADP1/online",
    };
    for (int i = 0; i < 4; i++) {
        FILE *fp = fopen(acs[i], "r");
        if (fp) {
            int on = 0;
            if (fscanf(fp, "%d", &on) == 1 && on) g_metrics.ac_online = 1;
            fclose(fp);
            break;
        }
    }
}

static void sample_mpris(void) {
    int need_media = 0;
    for (int i = 0; i < g_num_widgets; i++) {
        if (!g_widgets[i].loaded) continue;
        for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
            if (g_widgets[i].skin.measures[j].kind == RM_M_MEDIA) {
                need_media = 1;
                break;
            }
        }
        if (need_media) break;
    }
    if (!need_media) return;

    if (!g_dbus) {
        GError *err = NULL;
        g_dbus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
        if (err) g_error_free(err);
        if (!g_dbus) return;
    }

    g_metrics.has_media = 0;
    g_metrics.media_title[0] = '\0';
    g_metrics.media_artist[0] = '\0';
    g_metrics.media_album[0] = '\0';
    copy_cstr(g_metrics.media_status, sizeof(g_metrics.media_status), "Stopped");
    g_metrics.media_pos_sec = 0;
    g_metrics.media_len_sec = 0;
    g_metrics.media_progress = 0;
    g_mpris_trackid[0] = '\0';

    GVariant *names_ret = g_dbus_connection_call_sync(
        g_dbus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "ListNames", NULL, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 120, NULL, NULL);
    if (!names_ret) return;

    GVariantIter *iter = NULL;
    g_variant_get(names_ret, "(as)", &iter);
    const char *name = NULL;
    char chosen[192] = "";
    char first_bus[192] = "";
    while (g_variant_iter_loop(iter, "&s", &name)) {
        if (strncmp(name, "org.mpris.MediaPlayer2.", 23) != 0) continue;
        if (!first_bus[0]) copy_cstr(first_bus, sizeof(first_bus), name);
        /* Prefer the actively Playing player over a paused/idle tab */
        GVariant *st_ret = g_dbus_connection_call_sync(
            g_dbus, name, "/org/mpris/MediaPlayer2",
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.mpris.MediaPlayer2.Player", "PlaybackStatus"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 80, NULL, NULL);
        if (st_ret) {
            GVariant *sv = NULL;
            g_variant_get(st_ret, "(v)", &sv);
            if (sv) {
                const char *st = g_variant_get_string(sv, NULL);
                if (st && strcasecmp(st, "Playing") == 0) {
                    copy_cstr(chosen, sizeof(chosen), name);
                    g_variant_unref(sv);
                    g_variant_unref(st_ret);
                    break;
                }
                g_variant_unref(sv);
            }
            g_variant_unref(st_ret);
        }
    }
    if (!chosen[0]) copy_cstr(chosen, sizeof(chosen), first_bus);
    g_variant_iter_free(iter);
    g_variant_unref(names_ret);
    if (!chosen[0]) {
        g_mpris_bus[0] = '\0';
        g_mpris_obj_path[0] = '\0';
        return;
    }
    copy_cstr(g_mpris_bus, sizeof(g_mpris_bus), chosen);
    copy_cstr(g_mpris_obj_path, sizeof(g_mpris_obj_path), "/org/mpris/MediaPlayer2");

    GVariant *props_ret = g_dbus_connection_call_sync(
        g_dbus, chosen, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties",
        "GetAll", g_variant_new("(s)", "org.mpris.MediaPlayer2.Player"),
        G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 120, NULL, NULL);
    if (!props_ret) return;

    GVariant *dict = NULL;
    g_variant_get(props_ret, "(@a{sv})", &dict);
    if (dict) {
        g_metrics.has_media = 1;
        GVariant *v_stat = g_variant_lookup_value(dict, "PlaybackStatus", G_VARIANT_TYPE_STRING);
        if (v_stat) {
            copy_cstr(g_metrics.media_status, sizeof(g_metrics.media_status), g_variant_get_string(v_stat, NULL));
            g_variant_unref(v_stat);
        }
        GVariant *v_pos = g_variant_lookup_value(dict, "Position", G_VARIANT_TYPE_INT64);
        if (v_pos) {
            g_metrics.media_pos_sec = (double)g_variant_get_int64(v_pos) / 1000000.0;
            g_variant_unref(v_pos);
        }
        GVariant *v_meta = g_variant_lookup_value(dict, "Metadata", G_VARIANT_TYPE("a{sv}"));
        if (v_meta) {
            GVariant *vt = g_variant_lookup_value(v_meta, "xesam:title", G_VARIANT_TYPE_STRING);
            if (vt) {
                copy_cstr(g_metrics.media_title, sizeof(g_metrics.media_title), g_variant_get_string(vt, NULL));
                g_variant_unref(vt);
            }
            GVariant *va = g_variant_lookup_value(v_meta, "xesam:artist", G_VARIANT_TYPE_STRING_ARRAY);
            if (va) {
                gsize alen = 0;
                const gchar **arr = g_variant_get_strv(va, &alen);
                if (arr && alen > 0 && arr[0])
                    copy_cstr(g_metrics.media_artist, sizeof(g_metrics.media_artist), arr[0]);
                g_free(arr);
                g_variant_unref(va);
            }
            GVariant *valb = g_variant_lookup_value(v_meta, "xesam:album", G_VARIANT_TYPE_STRING);
            if (valb) {
                copy_cstr(g_metrics.media_album, sizeof(g_metrics.media_album), g_variant_get_string(valb, NULL));
                g_variant_unref(valb);
            }
            GVariant *vl = g_variant_lookup_value(v_meta, "mpris:length", G_VARIANT_TYPE_INT64);
            if (vl) {
                g_metrics.media_len_sec = (double)g_variant_get_int64(vl) / 1000000.0;
                g_variant_unref(vl);
            }
            GVariant *vtid = g_variant_lookup_value(v_meta, "mpris:trackid", G_VARIANT_TYPE_OBJECT_PATH);
            if (vtid) {
                copy_cstr(g_mpris_trackid, sizeof(g_mpris_trackid), g_variant_get_string(vtid, NULL));
                g_variant_unref(vtid);
            }
            GVariant *vart = g_variant_lookup_value(v_meta, "mpris:artUrl", G_VARIANT_TYPE_STRING);
            if (vart) {
                const char *au = g_variant_get_string(vart, NULL);
                if (au && strncmp(au, "file://", 7) == 0) {
                    gchar *path = g_filename_from_uri(au, NULL, NULL);
                    if (path) {
                        copy_cstr(g_metrics.media_art_path, sizeof(g_metrics.media_art_path), path);
                        g_free(path);
                    }
                }
                g_variant_unref(vart);
            }
            g_variant_unref(v_meta);
        }
        if (g_metrics.media_len_sec > 0.1) {
            double pr = g_metrics.media_pos_sec / g_metrics.media_len_sec;
            if (pr < 0.0) pr = 0.0;
            if (pr > 1.0) pr = 1.0;
            g_metrics.media_progress = pr;
        }
        g_variant_unref(dict);
    }
    g_variant_unref(props_ret);

    /* MPRIS2 spec: GetAll may omit or cache Position; explicitly fetch live Position! */
    GVariant *pos_ret = g_dbus_connection_call_sync(
        g_dbus, chosen, "/org/mpris/MediaPlayer2",
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.mpris.MediaPlayer2.Player", "Position"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 80, NULL, NULL);
    if (pos_ret) {
        GVariant *pv = NULL;
        g_variant_get(pos_ret, "(v)", &pv);
        if (pv && g_variant_is_of_type(pv, G_VARIANT_TYPE_INT64)) {
            double psec = (double)g_variant_get_int64(pv) / 1000000.0;
            if (psec < 0.0) psec = 0.0;
            if (g_metrics.media_len_sec > 0.1 && psec > g_metrics.media_len_sec)
                psec = g_metrics.media_len_sec;
            g_metrics.media_pos_sec = psec;
            if (g_metrics.media_len_sec > 0.1)
                g_metrics.media_progress = fmin(1.0, fmax(0.0, psec / g_metrics.media_len_sec));
        }
        if (pv) g_variant_unref(pv);
        g_variant_unref(pos_ret);
    }
}

static void sample_sysinfo(void) {
    char hbuf[128] = "";
    if (gethostname(hbuf, sizeof(hbuf) - 1) == 0)
        copy_cstr(g_metrics.host_name, sizeof(g_metrics.host_name), hbuf);
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_name)
        copy_cstr(g_metrics.user_name, sizeof(g_metrics.user_name), pw->pw_name);
    copy_cstr(g_metrics.os_version, sizeof(g_metrics.os_version), "Linux");
    FILE *fp = fopen("/etc/os-release", "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            if (strncmp(line, "PRETTY_NAME=", 12) == 0) {
                char *v = line + 12;
                size_t n = strlen(v);
                while (n > 0 && (v[n - 1] == '\n' || v[n - 1] == '\r' || v[n - 1] == '"')) v[--n] = '\0';
                if (*v == '"') v++;
                copy_cstr(g_metrics.os_version, sizeof(g_metrics.os_version), v);
                break;
            }
        }
        fclose(fp);
    }
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) == 0) {
        for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if (ifa->ifa_name && strcmp(ifa->ifa_name, "lo") == 0) continue;
            char ip[INET_ADDRSTRLEN] = "";
            struct sockaddr_in *sa = (struct sockaddr_in *)ifa->ifa_addr;
            if (inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof(ip))) {
                copy_cstr(g_metrics.ip_address, sizeof(g_metrics.ip_address), ip);
                break;
            }
        }
        freeifaddrs(ifaddr);
    }
}

static void sum_dir_recursive(const char *path, int depth, int64_t *count, double *bytes) {
    if (depth > 4) return;
    DIR *d = opendir(path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' && (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0')))
            continue;
        char full[RM_MAX_LONG];
        snprintf(full, sizeof(full), "%s/%s", path, de->d_name);
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (depth == 0) (*count)++;
        if (S_ISDIR(st.st_mode)) sum_dir_recursive(full, depth + 1, count, bytes);
        else *bytes += (double)st.st_size;
    }
    closedir(d);
}

static void sample_trash(void) {
    int need = 0;
    for (int i = 0; i < g_num_widgets && !need; i++) {
        if (!g_widgets[i].loaded) continue;
        for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
            if (g_widgets[i].skin.measures[j].kind == RM_M_RECYCLE) { need = 1; break; }
        }
    }
    if (!need) return;
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char tdir[RM_MAX_LONG];
    snprintf(tdir, sizeof(tdir), "%s/.local/share/Trash/files", home);
    int64_t cnt = 0;
    double bytes = 0.0;
    sum_dir_recursive(tdir, 0, &cnt, &bytes);
    g_metrics.trash_count = cnt;
    g_metrics.trash_bytes = bytes;
}

static void *audio_worker(void *arg) {
    (void)arg;
    // Prefer parecord --monitor-stream fallback or pw-record raw s16le mono 22050Hz
    const char *cmd = (access("/usr/bin/parecord", X_OK) == 0)
        ? "parecord --raw --rate=22050 --channels=1 --format=s16le -d @DEFAULT_MONITOR@ 2>/dev/null"
        : "pw-record --rate=22050 --channels=1 --format=s16 - 2>/dev/null";
    FILE *pipe = popen(cmd, "r");
    if (!pipe) { g_audio_running = 0; return NULL; }
    g_audio_pipe = pipe;

    const int N = 256;
    int16_t pcm[256];
    double win[256];
    for (int i = 0; i < N; i++) win[i] = 0.5 - 0.5 * cos(2.0 * M_PI * i / (double)(N - 1));

    while (g_audio_running) {
        size_t got = fread(pcm, sizeof(int16_t), (size_t)N, pipe);
        if (got < (size_t)N) break;
        double sum_sq = 0.0;
        double samples[256];
        for (int i = 0; i < N; i++) {
            double s = (double)pcm[i] / 32768.0;
            sum_sq += s * s;
            samples[i] = s * win[i];
        }
        double rms = sqrt(sum_sq / (double)N) * 2.5;
        if (rms > 1.0) rms = 1.0;

        double bands[RM_MAX_AUDIO_BANDS];
        for (int b = 0; b < RM_MAX_AUDIO_BANDS; b++) {
            int k = 1 + (b * (N / 2 - 2)) / RM_MAX_AUDIO_BANDS;
            double re = 0.0, im = 0.0;
            double w = -2.0 * M_PI * (double)k / (double)N;
            for (int n = 0; n < N; n++) {
                double ang = w * (double)n;
                re += samples[n] * cos(ang);
                im += samples[n] * sin(ang);
            }
            double mag = sqrt(re * re + im * im) / (double)(N / 4);
            if (mag > 1.0) mag = 1.0;
            bands[b] = mag;
        }
        pthread_mutex_lock(&g_audio_mtx);
        g_audio_rms_buf = g_audio_rms_buf * 0.45 + rms * 0.55;
        for (int b = 0; b < RM_MAX_AUDIO_BANDS; b++)
            g_audio_bands_buf[b] = g_audio_bands_buf[b] * 0.5 + bands[b] * 0.5;
        pthread_mutex_unlock(&g_audio_mtx);
    }
    g_audio_pipe = NULL;
    pclose(pipe);
    g_audio_running = 0;
    return NULL;
}

static void sync_audio_collector(void) {
    int need = 0;
    if (!g_paused) {
        for (int i = 0; i < g_num_widgets && !need; i++) {
            if (!g_widgets[i].loaded) continue;
            for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
                if (g_widgets[i].skin.measures[j].kind == RM_M_AUDIO) { need = 1; break; }
            }
        }
    }
    if (need && !g_audio_running) {
        g_audio_running = 1;
        if (pthread_create(&g_audio_thread, NULL, audio_worker, NULL) != 0)
            g_audio_running = 0;
        else
            pthread_detach(g_audio_thread);
    } else if (!need && g_audio_running) {
        g_audio_running = 0;
    }
    g_metrics.audio_active = g_audio_running ? 1 : 0;
    if (g_audio_running) {
        pthread_mutex_lock(&g_audio_mtx);
        g_metrics.audio_rms = g_audio_rms_buf;
        memcpy(g_metrics.audio_bands, g_audio_bands_buf, sizeof(g_metrics.audio_bands));
        pthread_mutex_unlock(&g_audio_mtx);
    } else {
        g_metrics.audio_rms = 0.0;
        memset(g_metrics.audio_bands, 0, sizeof(g_metrics.audio_bands));
    }
}

typedef struct {
    int widget_idx;
    int measure_idx;
    char url[RM_MAX_LONG];
    char regexp[RM_MAX_LONG];
    int string_index;
} WpJob;

static char g_font_dirs[64][RM_MAX_LONG];
static int g_num_font_dirs = 0;

static void register_font_dir_once(const char *dir) {
    if (!dir || !dir[0] || strstr(dir, "..") != NULL) return;
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    for (int i = 0; i < g_num_font_dirs; i++) {
        if (strcmp(g_font_dirs[i], dir) == 0) return;
    }
    if (g_num_font_dirs < 64) {
        copy_cstr(g_font_dirs[g_num_font_dirs++], RM_MAX_LONG, dir);
        FcConfigAppFontAddDir(FcConfigGetCurrent(), (const FcChar8 *)dir);
    }
}

static void register_skin_fonts(const RmSkin *sk) {
    if (!sk) return;
    char d[RM_MAX_LONG];
    if (sk->root_config_path[0]) {
        char root[RM_MAX_LONG];
        copy_cstr(root, sizeof(root), sk->root_config_path);
        size_t rl = strlen(root);
        while (rl > 1 && root[rl - 1] == '/') root[--rl] = '\0';
        snprintf(d, sizeof(d), "%s/@Resources/Fonts", root);
        register_font_dir_once(d);
    }
    if (sk->skin_dir[0]) {
        snprintf(d, sizeof(d), "%s/Fonts", sk->skin_dir);
        register_font_dir_once(d);
    }
}

static void seed_weather_mocks(RmSkin *sk) {
    if (!sk) return;
    int has_weather = 0;
    for (int i = 0; i < sk->num_measures; i++) {
        const RmMeasure *m = &sk->measures[i];
        if (m->kind == RM_M_WEBPARSER &&
            (strcasestr(m->wp_url, "weather") || strcasestr(m->name, "Weather") ||
             strcasestr(m->name, "City") || strcasestr(m->name, "Country") ||
             strcasestr(m->name, "Temp") || strcasestr(m->name, "Condition") ||
             strcasestr(m->name, "Description") || strcasestr(m->name, "Icon"))) {
            has_weather = 1;
            break;
        }
    }
    if (!has_weather) return;
    for (int i = 0; i < sk->num_measures; i++) {
        RmMeasure *m = &sk->measures[i];
        if (m->kind != RM_M_WEBPARSER || m->wp_result[0]) continue;
        if (strcasestr(m->name, "City") || strcasestr(m->name, "Location")) copy_cstr(m->wp_result, sizeof(m->wp_result), "Tokyo");
        else if (strcasestr(m->name, "Country")) copy_cstr(m->wp_result, sizeof(m->wp_result), "Japan");
        else if (strcasestr(m->name, "Icon")) copy_cstr(m->wp_result, sizeof(m->wp_result), "partly_cloudy_day");
        else if (strcasestr(m->name, "Desc") || strcasestr(m->name, "Cond")) copy_cstr(m->wp_result, sizeof(m->wp_result), "Partly Cloudy");
        else if (strcasestr(m->name, "Fahrenheit") || strcasestr(m->name, "TempF")) copy_cstr(m->wp_result, sizeof(m->wp_result), "72");
        else if (strcasestr(m->name, "Celsius") || strcasestr(m->name, "TempC") || strcasestr(m->name, "Temp")) copy_cstr(m->wp_result, sizeof(m->wp_result), "22");
        else if (strcasestr(m->name, "High") || strcasestr(m->name, "Max")) copy_cstr(m->wp_result, sizeof(m->wp_result), "25");
        else if (strcasestr(m->name, "Low") || strcasestr(m->name, "Min")) copy_cstr(m->wp_result, sizeof(m->wp_result), "17");
        else if (strcasestr(m->name, "Humid")) copy_cstr(m->wp_result, sizeof(m->wp_result), "58%");
        else if (strcasestr(m->name, "Wind")) copy_cstr(m->wp_result, sizeof(m->wp_result), "12 km/h");
    }
}

static int is_dead_weather_url(const char *url) {
    if (!url || !url[0]) return 0;
    return strcasestr(url, "yahoo.com/news/weather") != NULL ||
           strcasestr(url, "wxdata.weather.com") != NULL ||
           strcasestr(url, "weather.com/wx/today") != NULL;
}

static void populate_live_weather_from_wttr(int widx) {
    char *argv[] = {
        "/usr/bin/curl", "--silent", "--location", "--max-time", "8",
        "--max-filesize", "524288", "--proto", "=https", "--proto-redir", "=https",
        "https://wttr.in/?format=%l|%C|%t|%f|%h|%w", NULL
    };
    gchar *out = NULL; gint status = 0;
    if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                      &out, NULL, &status, NULL) || status != 0 || !out) {
        g_free(out);
        return;
    }
    g_strstrip(out);
    char **parts = g_strsplit(out, "|", 6);
    g_free(out);
    if (!parts || g_strv_length(parts) < 3) {
        if (parts) g_strfreev(parts);
        return;
    }
    const char *loc = parts[0] ? parts[0] : "";
    const char *desc = parts[1] ? parts[1] : "Clear";
    const char *temp_s = parts[2] ? parts[2] : "22";
    const char *hum = (g_strv_length(parts) > 4 && parts[4]) ? parts[4] : "";
    const char *wind = (g_strv_length(parts) > 5 && parts[5]) ? parts[5] : "";
    char city[128] = "", country[128] = "";
    const char *comma = strchr(loc, ',');
    if (comma) {
        size_t cl = (size_t)(comma - loc);
        if (cl >= sizeof(city)) cl = sizeof(city) - 1;
        memcpy(city, loc, cl); city[cl] = '\0';
        g_strstrip(city);
        copy_cstr(country, sizeof(country), comma + 1);
        g_strstrip(country);
    } else {
        copy_cstr(city, sizeof(city), loc[0] ? loc : "Local");
        copy_cstr(country, sizeof(country), "");
    }
    int temp_c = atoi(temp_s);
    if (strchr(temp_s, 'F') || strchr(temp_s, 'f')) temp_c = (int)round((temp_c - 32) * 5.0 / 9.0);
    int temp_f = (int)round(temp_c * 9.0 / 5.0 + 32.0);
    const char *icon = "clear_day";
    if (strcasestr(desc, "rain") || strcasestr(desc, "drizzle") || strcasestr(desc, "shower")) icon = "rain";
    else if (strcasestr(desc, "snow") || strcasestr(desc, "blizzard")) icon = "snow";
    else if (strcasestr(desc, "sleet")) icon = "sleet";
    else if (strcasestr(desc, "fog") || strcasestr(desc, "mist") || strcasestr(desc, "haze")) icon = "fog";
    else if (strcasestr(desc, "wind")) icon = "wind";
    else if (strcasestr(desc, "partly") || strcasestr(desc, "scattered")) icon = "partly_cloudy_day";
    else if (strcasestr(desc, "cloud") || strcasestr(desc, "overcast")) icon = "cloudy";

    pthread_mutex_lock(&g_wp_mtx);
    if (widx >= 0 && widx < g_num_widgets && g_widgets[widx].loaded) {
        RmSkin *sk = &g_widgets[widx].skin;
        for (int j = 0; j < sk->num_measures; j++) {
            RmMeasure *m = &sk->measures[j];
            if (m->kind != RM_M_WEBPARSER) continue;
            if (strcasestr(m->name, "City") || strcasestr(m->name, "Location")) copy_cstr(m->wp_result, sizeof(m->wp_result), city);
            else if (strcasestr(m->name, "Country")) copy_cstr(m->wp_result, sizeof(m->wp_result), country);
            else if (strcasestr(m->name, "Icon")) copy_cstr(m->wp_result, sizeof(m->wp_result), icon);
            else if (strcasestr(m->name, "Desc") || strcasestr(m->name, "Cond")) copy_cstr(m->wp_result, sizeof(m->wp_result), desc);
            else if (strcasestr(m->name, "Fahrenheit") || strcasestr(m->name, "TempF")) snprintf(m->wp_result, sizeof(m->wp_result), "%d", temp_f);
            else if (strcasestr(m->name, "Celsius") || strcasestr(m->name, "TempC") || strcasestr(m->name, "Temp")) snprintf(m->wp_result, sizeof(m->wp_result), "%d", temp_c);
            else if (strcasestr(m->name, "Humid") && hum[0]) copy_cstr(m->wp_result, sizeof(m->wp_result), hum);
            else if (strcasestr(m->name, "Wind") && wind[0]) copy_cstr(m->wp_result, sizeof(m->wp_result), wind);
        }
        g_dirty = 1;
    }
    pthread_mutex_unlock(&g_wp_mtx);
    g_strfreev(parts);
}

static void *wp_worker(void *arg) {
    WpJob *job = (WpJob *)arg;
    if (is_dead_weather_url(job->url)) {
        populate_live_weather_from_wttr(job->widget_idx);
        free(job);
        return NULL;
    }
    // Strict HTTPS-only fetch with hard timeout and size cap; never executes shell code.
    if (strncmp(job->url, "https://", 8) == 0 && !strpbrk(job->url, " \t\r\n'\"`;|&$")) {
        char *argv[] = {
            "/usr/bin/curl", "--silent", "--location", "--max-time", "8",
            "--max-filesize", "2097152", "--proto", "=https", "--proto-redir", "=https",
            job->url, NULL
        };
        gchar *out = NULL;
        gint status = 0;
        if (g_spawn_sync(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL,
                         &out, NULL, &status, NULL) && status == 0 && out) {
            char extracted[RM_MAX_LONG] = "";
            if (job->regexp[0]) {
                GError *err = NULL;
                GRegex *re = g_regex_new(job->regexp,
                    (GRegexCompileFlags)(G_REGEX_DOTALL | G_REGEX_CASELESS), (GRegexMatchFlags)0, &err);
                if (re) {
                    GMatchInfo *mi = NULL;
                    if (g_regex_match(re, out, (GRegexMatchFlags)0, &mi)) {
                        int idx = job->string_index > 0 ? job->string_index : 1;
                        gchar *cap = g_match_info_fetch(mi, idx);
                        if (cap) { copy_cstr(extracted, sizeof(extracted), cap); g_free(cap); }
                    }
                    if (mi) g_match_info_free(mi);
                    g_regex_unref(re);
                }
                if (err) g_error_free(err);
            } else {
                copy_cstr(extracted, sizeof(extracted), out);
            }
            if (extracted[0]) {
                rm_decode_escapes(extracted, sizeof(extracted));
                pthread_mutex_lock(&g_wp_mtx);
                if (job->widget_idx >= 0 && job->widget_idx < g_num_widgets &&
                    job->measure_idx >= 0 && job->measure_idx < g_widgets[job->widget_idx].skin.num_measures) {
                    RmMeasure *m = &g_widgets[job->widget_idx].skin.measures[job->measure_idx];
                    copy_cstr(m->wp_result, sizeof(m->wp_result), extracted);
                    g_dirty = 1;
                }
                pthread_mutex_unlock(&g_wp_mtx);
            }
            g_free(out);
        }
    }
    free(job);
    return NULL;
}

static void tick_webparser(int64_t now_ms) {
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        for (int j = 0; j < w->skin.num_measures; j++) {
            RmMeasure *m = &w->skin.measures[j];
            if (m->kind != RM_M_WEBPARSER || !m->wp_url[0]) continue;
            if (now_ms < m->wp_next_ms) continue;
            int rate_s = m->wp_update_rate > 30 ? m->wp_update_rate : 900;
            m->wp_next_ms = now_ms + (int64_t)rate_s * 1000LL;
            WpJob *job = (WpJob *)calloc(1, sizeof(WpJob));
            if (!job) continue;
            job->widget_idx = i;
            job->measure_idx = j;
            copy_cstr(job->url, sizeof(job->url), m->wp_url);
            copy_cstr(job->regexp, sizeof(job->regexp), m->wp_regexp);
            job->string_index = m->wp_string_index;
            pthread_t th;
            if (pthread_create(&th, NULL, wp_worker, job) == 0) pthread_detach(th);
            else free(job);
        }
    }
}

static void sample_hwmon(void) {
    int need = 0;
    for (int i = 0; i < g_num_widgets && !need; i++) {
        if (!g_widgets[i].loaded) continue;
        for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
            if (g_widgets[i].skin.measures[j].kind == RM_M_HWMON) { need = 1; break; }
        }
    }
    if (!need) return;

    double cpu_t = 0.0, gpu_t = 0.0, gpu_busy = 0.0;
    int fans = 0;
    DIR *hd = opendir("/sys/class/hwmon");
    if (hd) {
        struct dirent *de;
        while ((de = readdir(hd)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char base[256];
            snprintf(base, sizeof(base), "/sys/class/hwmon/%s", de->d_name);
            char name_p[300], hname[64] = "";
            snprintf(name_p, sizeof(name_p), "%s/name", base);
            FILE *nf = fopen(name_p, "r");
            if (nf) {
                if (fgets(hname, sizeof(hname), nf)) {
                    size_t ln = strlen(hname);
                    while (ln > 0 && hname[ln - 1] <= ' ') hname[--ln] = '\0';
                }
                fclose(nf);
            }
            int is_gpu = (strcasestr(hname, "amdgpu") || strcasestr(hname, "nouveau") || strcasestr(hname, "i915") || strcasestr(hname, "xe"));
            char tpath[300];
            snprintf(tpath, sizeof(tpath), "%s/temp1_input", base);
            FILE *tf = fopen(tpath, "r");
            if (tf) {
                long mc = 0;
                if (fscanf(tf, "%ld", &mc) == 1 && mc > 0) {
                    double c = (double)mc / 1000.0;
                    if (is_gpu && gpu_t <= 0.1) gpu_t = c;
                    else if (!is_gpu && c > cpu_t) cpu_t = c;
                }
                fclose(tf);
            }
            for (int fi = 1; fi <= 4 && fans < 4; fi++) {
                char fpath[300];
                snprintf(fpath, sizeof(fpath), "%s/fan%d_input", base, fi);
                FILE *ff = fopen(fpath, "r");
                if (ff) {
                    double rpm = 0;
                    if (fscanf(ff, "%lf", &rpm) == 1) g_metrics.fan_rpm[fans++] = rpm;
                    fclose(ff);
                }
            }
        }
        closedir(hd);
    }
    g_metrics.cpu_temp_c = cpu_t;
    g_metrics.gpu_temp_c = gpu_t > 0.1 ? gpu_t : cpu_t;
    g_metrics.num_fans = fans;

    for (int ci = 0; ci < 4; ci++) {
        char gp[128];
        snprintf(gp, sizeof(gp), "/sys/class/drm/card%d/device/gpu_busy_percent", ci);
        FILE *gf = fopen(gp, "r");
        if (gf) {
            if (fscanf(gf, "%lf", &gpu_busy) == 1) { g_metrics.gpu_load_pct = gpu_busy; fclose(gf); break; }
            fclose(gf);
        }
    }
}

static void sample_folders(void) {
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        for (int j = 0; j < w->skin.num_measures; j++) {
            RmMeasure *m = &w->skin.measures[j];
            if (m->kind != RM_M_FOLDERINFO || !m->folder_path[0]) continue;
            DIR *d = opendir(m->folder_path);
            if (!d) continue;
            int64_t files = 0, dirs = 0;
            double bytes = 0.0;
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (de->d_name[0] == '.' && (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0')))
                    continue;
                char full[RM_MAX_LONG];
                snprintf(full, sizeof(full), "%s/%s", m->folder_path, de->d_name);
                struct stat st;
                if (lstat(full, &st) != 0) continue;
                if (S_ISDIR(st.st_mode)) dirs++;
                else { files++; bytes += (double)st.st_size; }
            }
            closedir(d);
            if (strcasecmp(m->folder_type, "FolderCount") == 0) m->num_val = (double)dirs;
            else if (strcasecmp(m->folder_type, "FolderSize") == 0) m->num_val = bytes;
            else m->num_val = (double)files;
        }
    }
}

typedef struct {
    int widget_idx;
    int measure_idx;
    char host[128];
    int port;
} PingJob;

static void *ping_worker(void *arg) {
    PingJob *job = (PingJob *)arg;
    double ms = -1.0;
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", job->port > 0 ? job->port : 443);
    if (getaddrinfo(job->host, port_s, &hints, &res) == 0 && res) {
        int fd = socket(res->ai_family, res->ai_socktype | SOCK_NONBLOCK, res->ai_protocol);
        if (fd >= 0) {
            int64_t t0 = mono_ms();
            int rc = connect(fd, res->ai_addr, res->ai_addrlen);
            if (rc == 0) {
                ms = (double)(mono_ms() - t0);
            } else {
                struct pollfd pf = { .fd = fd, .events = POLLOUT };
                if (poll(&pf, 1, 2000) > 0) {
                    int err = 0; socklen_t el = sizeof(err);
                    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0)
                        ms = (double)(mono_ms() - t0);
                }
            }
            close(fd);
        }
        freeaddrinfo(res);
    }
    pthread_mutex_lock(&g_wp_mtx);
    if (job->widget_idx >= 0 && job->widget_idx < g_num_widgets &&
        job->measure_idx >= 0 && job->measure_idx < g_widgets[job->widget_idx].skin.num_measures) {
        g_widgets[job->widget_idx].skin.measures[job->measure_idx].ping_ms = ms;
        g_dirty = 1;
    }
    pthread_mutex_unlock(&g_wp_mtx);
    free(job);
    return NULL;
}

static void tick_pings(int64_t now_ms) {
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        for (int j = 0; j < w->skin.num_measures; j++) {
            RmMeasure *m = &w->skin.measures[j];
            if (m->kind != RM_M_PING || !m->ping_host[0] || now_ms < m->ping_next_ms) continue;
            m->ping_next_ms = now_ms + 10000;
            PingJob *pj = (PingJob *)calloc(1, sizeof(PingJob));
            if (!pj) continue;
            pj->widget_idx = i;
            pj->measure_idx = j;
            copy_cstr(pj->host, sizeof(pj->host), m->ping_host);
            pj->port = m->ping_port > 0 ? m->ping_port : 443;
            pthread_t th;
            if (pthread_create(&th, NULL, ping_worker, pj) == 0) pthread_detach(th);
            else free(pj);
        }
    }
}

static void tick_quotes(int64_t now_ms) {
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        for (int j = 0; j < w->skin.num_measures; j++) {
            RmMeasure *m = &w->skin.measures[j];
            if (m->kind != RM_M_QUOTE || !m->quote_path[0] || now_ms < m->quote_next_ms) continue;
            m->quote_next_ms = now_ms + 30000;
            FILE *fp = fopen(m->quote_path, "r");
            if (!fp) continue;
            char chosen[RM_MAX_STR] = "";
            char line[RM_MAX_STR];
            int count = 0;
            while (fgets(line, sizeof(line), fp)) {
                size_t n = strlen(line);
                while (n > 0 && line[n - 1] <= ' ') line[--n] = '\0';
                if (!n) continue;
                count++;
                if ((rand() % count) == 0) copy_cstr(chosen, sizeof(chosen), line);
            }
            fclose(fp);
            if (chosen[0]) copy_cstr(m->quote_cur, sizeof(m->quote_cur), chosen);
        }
    }
}

static void sample_chameleon(void) {
    int need = 0;
    for (int i = 0; i < g_num_widgets && !need; i++) {
        if (!g_widgets[i].loaded) continue;
        for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
            if (g_widgets[i].skin.measures[j].kind == RM_M_CHAMELEON) { need = 1; break; }
        }
    }
    if (!need) return;
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char spath[RM_MAX_LONG];
    snprintf(spath, sizeof(spath), "%s/.cache/purrallax/static_frame.png", home);
    cairo_surface_t *img = cairo_image_surface_create_from_png(spath);
    if (cairo_surface_status(img) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(img);
        snprintf(spath, sizeof(spath), "%s/.cache/purrallax/multi_static.png", home);
        img = cairo_image_surface_create_from_png(spath);
    }
    if (cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) {
        int iw = cairo_image_surface_get_width(img);
        int ih = cairo_image_surface_get_height(img);
        int stride = cairo_image_surface_get_stride(img);
        const uint8_t *px = cairo_image_surface_get_data(img);
        double rs = 0, gs = 0, bs = 0; int cnt = 0;
        if (px && iw > 0 && ih > 0) {
            int step_x = iw > 32 ? iw / 32 : 1;
            int step_y = ih > 32 ? ih / 32 : 1;
            for (int y = 0; y < ih; y += step_y) {
                for (int x = 0; x < iw; x += step_x) {
                    const uint8_t *p = px + y * stride + x * 4;
                    bs += p[0]; gs += p[1]; rs += p[2]; cnt++;
                }
            }
        }
        if (cnt > 0) {
            g_metrics.wall_r = (int)(rs / cnt);
            g_metrics.wall_g = (int)(gs / cnt);
            g_metrics.wall_b = (int)(bs / cnt);
            g_metrics.has_wall_color = 1;
        }
    }
    cairo_surface_destroy(img);
}

static void lua_bang_bridge(void *user_data, const char *bang_cmd) {
    WidgetInst *w = (WidgetInst *)user_data;
    if (w && bang_cmd) execute_rm_action(w, bang_cmd);
}

static void tick_lua_and_timers(int64_t now_ms) {
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        for (int j = 0; j < w->skin.num_measures; j++) {
            RmMeasure *m = &w->skin.measures[j];
            if (m->kind == RM_M_SCRIPT && m->script_path[0]) {
                if (!m->lua_ctx) {
                    m->lua_ctx = rm_lua_create(m->script_path, &w->skin, lua_bang_bridge, w);
                    if (m->lua_ctx) rm_lua_call_init((RmLuaCtx *)m->lua_ctx);
                }
                if (m->lua_ctx) {
                    double nv = 0.0;
                    char sv[RM_MAX_STR] = "";
                    if (rm_lua_call_update((RmLuaCtx *)m->lua_ctx, &nv, sv, sizeof(sv))) {
                        m->num_val = nv;
                        if (sv[0]) copy_cstr(m->text_val, sizeof(m->text_val), sv);
                    }
                }
            } else if (m->kind == RM_M_ACTIONTIMER && m->timer_action[0] && now_ms >= m->timer_next_ms) {
                int iv = m->timer_ms >= 50 ? m->timer_ms : 1000;
                m->timer_next_ms = now_ms + iv;
                execute_rm_action(w, m->timer_action);
            }
        }
    }
}

static int cmp_top_cpu(const void *a, const void *b) {
    double da = ((const RmTopProc *)a)->cpu_pct, db = ((const RmTopProc *)b)->cpu_pct;
    return (db > da) - (db < da);
}
static int cmp_top_mem(const void *a, const void *b) {
    double da = ((const RmTopProc *)a)->mem_pct, db = ((const RmTopProc *)b)->mem_pct;
    return (db > da) - (db < da);
}

static void sample_top_procs(void) {
    int need = 0;
    for (int i = 0; i < g_num_widgets && !need; i++) {
        if (!g_widgets[i].loaded) continue;
        for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
            if (g_widgets[i].skin.measures[j].kind == RM_M_TOP) { need = 1; break; }
        }
        if (g_widgets[i].skin.conky_lua_script[0]) need = 1;
    }
    if (!need) return;

    double mem_total_kb = g_metrics.ram_total_bytes > 0 ? g_metrics.ram_total_bytes / 1024.0 : 1.0;
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    if (page_kb <= 0) page_kb = 4;

    RmTopProc arr[256];
    int n = 0;
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < 256) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        int pid = atoi(de->d_name);
        if (pid <= 0) continue;
        char sp[64];
        snprintf(sp, sizeof(sp), "/proc/%d/stat", pid);
        FILE *f = fopen(sp, "r");
        if (!f) continue;
        char line[512];
        if (!fgets(line, sizeof(line), f)) { fclose(f); continue; }
        fclose(f);
        char *lp = strchr(line, '('), *rp = strrchr(line, ')');
        if (!lp || !rp || rp <= lp) continue;
        RmTopProc *tp = &arr[n];
        memset(tp, 0, sizeof(*tp));
        tp->pid = pid;
        size_t nl = (size_t)(rp - lp - 1);
        if (nl >= sizeof(tp->name)) nl = sizeof(tp->name) - 1;
        memcpy(tp->name, lp + 1, nl);
        tp->name[nl] = '\0';
        // Parse utime, stime, starttime, rss from fields after ')'
        unsigned long long ut = 0, st = 0, startt = 0;
        long rss = 0;
        char *q = rp + 2;
        int field = 3;
        while (*q && field <= 24) {
            while (*q == ' ') q++;
            if (field == 14) ut = strtoull(q, NULL, 10);
            else if (field == 15) st = strtoull(q, NULL, 10);
            else if (field == 22) startt = strtoull(q, NULL, 10);
            else if (field == 24) rss = strtol(q, NULL, 10);
            while (*q && *q != ' ') q++;
            field++;
        }
        double ticks = (double)sysconf(_SC_CLK_TCK);
        if (ticks <= 0) ticks = 100.0;
        double age = g_metrics.uptime_sec - ((double)startt / ticks);
        if (age > 0.5) tp->cpu_pct = (((double)(ut + st) / ticks) / age) * 100.0;
        tp->mem_pct = (((double)rss * (double)page_kb) / mem_total_kb) * 100.0;
        if (tp->mem_pct > 100.0) tp->mem_pct = 100.0;
        n++;
    }
    closedir(d);

    qsort(arr, (size_t)n, sizeof(arr[0]), cmp_top_cpu);
    int k = n < RM_MAX_TOP ? n : RM_MAX_TOP;
    memcpy(g_metrics.top_cpu, arr, (size_t)k * sizeof(arr[0]));
    g_metrics.num_top_cpu = k;

    qsort(arr, (size_t)n, sizeof(arr[0]), cmp_top_mem);
    memcpy(g_metrics.top_mem, arr, (size_t)k * sizeof(arr[0]));
    g_metrics.num_top_mem = k;
}

static void tick_metrics(int64_t now_ms) {
    if (now_ms >= g_next_metrics_ms) {
        sample_cpu();
        sample_mem_uptime();
        sample_net(now_ms);
        sample_battery();
        g_next_metrics_ms = now_ms + 1000;
    }
    if (now_ms >= g_next_mpris_ms) {
        sample_mpris();
        int is_playing = (g_metrics.has_media && strcasecmp(g_metrics.media_status, "Playing") == 0);
        g_next_mpris_ms = now_ms + (is_playing ? 500 : 1000);
        if (is_playing) {
            for (int i = 0; i < g_num_widgets; i++) {
                if (!g_widgets[i].loaded) continue;
                for (int j = 0; j < g_widgets[i].skin.num_measures; j++) {
                    if (g_widgets[i].skin.measures[j].kind == RM_M_MEDIA) {
                        g_widgets[i].next_update_ms = 0;
                        break;
                    }
                }
            }
        }
    }
    if (now_ms >= g_next_trash_ms) {
        sample_trash();
        g_next_trash_ms = now_ms + 3000;
    }
    if (now_ms >= g_next_hwmon_ms) {
        sample_hwmon();
        g_next_hwmon_ms = now_ms + 2000;
    }
    if (now_ms >= g_next_folder_ms) {
        sample_folders();
        g_next_folder_ms = now_ms + 5000;
    }
    if (now_ms >= g_next_chameleon_ms) {
        sample_chameleon();
        g_next_chameleon_ms = now_ms + 5000;
    }
    if (now_ms >= g_next_top_ms) {
        sample_top_procs();
        g_next_top_ms = now_ms + 2000;
    }
    sync_audio_collector();
    tick_webparser(now_ms);
    tick_pings(now_ms);
    tick_quotes(now_ms);
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        int iv = w->refresh_override_ms > 0 ? w->refresh_override_ms : w->skin.update_ms;
        if (iv < 100) iv = 100;
        if (g_metrics.audio_active && iv > 50) iv = 50;
        if (now_ms >= w->next_update_ms) {
            rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
            run_measure_conditions(w);
            tick_lua_and_timers(now_ms);
            w->next_update_ms = now_ms + iv;
            g_dirty = 1;
        }
    }
}

// ---------------------------------------------------------------------------
// Cairo + Pango rendering for Rainmeter meters
// ---------------------------------------------------------------------------
static void round_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2.0, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

static void format_meter_text(const RmSkin *skin, const RmMeter *mt, char *out, size_t out_sz) {
    char base[RM_MAX_LONG];
    if (mt->text[0]) {
        copy_cstr(base, sizeof(base), mt->text);
        // Replace %1..%4 with MeasureName..MeasureName4
        for (int mi = 0; mi < mt->num_measures && mi < 4; mi++) {
            const RmMeasure *m = rm_find_measure(skin, mt->measure_names[mi]);
            if (!m) continue;
            char tok[4] = { '%', (char)('1' + mi), '\0' };
            char *pos = strstr(base, tok);
            int is_byte_measure = (m->kind == RM_M_RAM || m->kind == RM_M_SWAP ||
                                   m->kind == RM_M_DISK || m->kind == RM_M_NET_IN ||
                                   m->kind == RM_M_NET_OUT ||
                                   (m->kind == RM_M_RECYCLE && strcasecmp(m->recycle_type, "SIZE") == 0));
            char rep[RM_MAX_STR];
            if (mt->percentual && m->max_val > m->min_val) {
                double pct = ((m->num_val - m->min_val) / (m->max_val - m->min_val)) * 100.0;
                snprintf(rep, sizeof(rep), "%.*f", mt->num_decimals, pct);
            } else if (mt->autoscale && is_byte_measure) {
                rm_format_bytes(m->num_val, mt->num_decimals, rep, sizeof(rep));
                // Avoid double "BB" / "MBB" when a Rainmeter skin already appends 'B' after %2
                if (pos && (pos[2] == 'B' || pos[2] == 'b')) {
                    size_t rl = strlen(rep);
                    if (rl > 0 && rep[rl - 1] == 'B') rep[rl - 1] = '\0';
                }
            } else {
                copy_cstr(rep, sizeof(rep), m->text_val);
            }
            if (pos) {
                char buf[RM_MAX_LONG];
                size_t pre = (size_t)(pos - base);
                snprintf(buf, sizeof(buf), "%.*s%s%s", (int)pre, base, rep, pos + 2);
                copy_cstr(base, sizeof(base), buf);
            }
        }
    } else if (mt->num_measures > 0) {
        const RmMeasure *m = rm_find_measure(skin, mt->measure_names[0]);
        if (m) {
            if (mt->percentual && m->max_val > m->min_val) {
                double pct = ((m->num_val - m->min_val) / (m->max_val - m->min_val)) * 100.0;
                snprintf(base, sizeof(base), "%.*f", mt->num_decimals, pct);
            } else if (mt->autoscale) {
                rm_format_bytes(m->num_val, mt->num_decimals, base, sizeof(base));
            } else {
                copy_cstr(base, sizeof(base), m->text_val);
            }
        } else {
            base[0] = '\0';
        }
    } else {
        base[0] = '\0';
    }
    snprintf(out, out_sz, "%s%s%s", mt->prefix, base, mt->postfix);
    if (mt->str_case) rm_apply_str_case(out, mt->str_case);
}

static double resolve_coord(const RmSkin *sk, const char *expr, double prev_start, double prev_size, double fallback) {
    if (!expr || !expr[0]) return fallback;
    size_t len = strlen(expr);
    char last = expr[len - 1];
    if (last == 'r' || last == 'R') {
        char num[64];
        copy_cstr(num, sizeof(num), expr);
        num[len - 1] = '\0';
        double off = rm_eval_expr(num, sk);
        return (last == 'r') ? (prev_start + off) : (prev_start + prev_size + off);
    }
    return rm_eval_expr(expr, sk);
}

static double measure_fraction(const RmSkin *skin, const RmMeter *mt) {
    if (mt->num_measures <= 0) return 0.0;
    const RmMeasure *m = rm_find_measure(skin, mt->measure_names[0]);
    if (!m) return 0.0;
    double max_v = m->max_val;
    if (!m->max_value_set && m->kind == RM_M_CALC && strcasestr(m->formula, "MeasureAudio") != NULL)
        max_v = 1.0;
    double range = max_v - m->min_val;
    if (range <= 1e-9) return 0.0;
    double f = (m->num_val - m->min_val) / range;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    return f;
}

static double skin_var_double(const RmSkin *sk, const char *name, double fb) {
    if (!sk || !name) return fb;
    for (int i = 0; i < sk->num_vars; i++) {
        if (strcasecmp(sk->vars[i].key, name) == 0) {
            return rm_eval_expr(sk->vars[i].val, sk);
        }
    }
    return fb;
}

static int g_cond_guard = 0;
static int g_in_init_script = 0;
static int g_in_preview = 0;

static int try_run_helper_init_skin(WidgetInst *parent, const char *ini_path) {
    if (!parent || !ini_path || !ini_path[0] || g_in_init_script) return 0;
    if (!strcasestr(ini_path, "/init/") && !strcasestr(ini_path, "Initialize")) return 0;
    static RmSkin helper;
    if (rm_load_skin(ini_path, g_win_w, g_win_h, &helper) != 0) return 0;
    /* Copy parent's live variables so helper scripts (e.g. Rotate.lua) read live Config/BarCount/BarWidth */
    for (int vi = 0; vi < parent->skin.num_vars; vi++) {
        rm_set_var(&helper, parent->skin.vars[vi].key, parent->skin.vars[vi].val);
    }
    int ran = 0;
    g_in_init_script = 1;
    for (int mi = 0; mi < helper.num_measures; mi++) {
        RmMeasure *ms = &helper.measures[mi];
        if (ms->kind == RM_M_SCRIPT && ms->script_path[0]) {
            RmLuaCtx *ctx = rm_lua_create(ms->script_path, &helper, lua_bang_bridge, parent);
            if (ctx) {
                rm_lua_call_init(ctx);
                rm_lua_destroy(ctx);
                ran = 1;
            }
        }
    }
    g_in_init_script = 0;
    return ran;
}

static void run_measure_conditions(WidgetInst *w) {
    if (!w || !w->loaded || g_cond_guard) return;
    g_cond_guard = 1;
    for (int j = 0; j < w->skin.num_measures; j++) {
        RmMeasure *ms = &w->skin.measures[j];
        if (ms->if_cond[0]) {
            char exp[RM_MAX_STR];
            rm_expand_measures(&w->skin, ms->if_cond, exp, sizeof(exp));
            int truth = (rm_eval_expr(exp, &w->skin) != 0.0) ? 1 : 0;
            if (truth != ms->if_last_state) {
                ms->if_last_state = truth;
                const char *act = truth ? ms->if_true_action : ms->if_false_action;
                if (act && act[0]) execute_rm_action(w, act);
            }
        }
        if (ms->has_if_eq && fabs(ms->num_val - ms->if_eq_val) < 1e-6 && ms->if_eq_action[0]) {
            execute_rm_action(w, ms->if_eq_action);
        }
        if (ms->has_if_ab && ms->num_val > ms->if_ab_val && ms->if_ab_action[0]) {
            execute_rm_action(w, ms->if_ab_action);
        }
        if (ms->has_if_bl && ms->num_val < ms->if_bl_val && ms->if_bl_action[0]) {
            execute_rm_action(w, ms->if_bl_action);
        }
    }
    g_cond_guard = 0;
}

static void mpris_action(int kind, double seek_frac);
static void recycle_action_linux(int empty_bin) {
    if (!empty_bin) {
        char *av[] = { "xdg-open", "trash:///", NULL };
        g_spawn_async(NULL, av, NULL, (GSpawnFlags)(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                      NULL, NULL, NULL, NULL);
        return;
    }
    const char *xd = g_get_user_data_dir();
    if (!xd || !xd[0]) return;
    const char *subs[2] = { "Trash/files", "Trash/info" };
    for (int s = 0; s < 2; s++) {
        char dp[768];
        snprintf(dp, sizeof(dp), "%s/%s", xd, subs[s]);
        GDir *d = g_dir_open(dp, 0, NULL);
        if (!d) continue;
        const gchar *name;
        while ((name = g_dir_read_name(d)) != NULL) {
            char full[1024];
            snprintf(full, sizeof(full), "%s/%s", dp, name);
            gchar *rm[] = { "rm", "-rf", full, NULL };
            g_spawn_sync(NULL, rm, NULL, (GSpawnFlags)(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                         NULL, NULL, NULL, NULL, NULL, NULL);
        }
        g_dir_close(d);
    }
    g_next_trash_ms = 0;
}

static void propagate_var_to_siblings_linux(const WidgetInst *src, const char *key, const char *val) {
    if (!src || !src->skin.root_config_path[0] || !key || !key[0]) return;
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *sib = &g_widgets[i];
        if (!sib->loaded || sib == src) continue;
        if (strcmp(sib->skin.root_config_path, src->skin.root_config_path) != 0) continue;
        rm_set_var(&sib->skin, key, val);
        rm_update_skin(&sib->skin, &g_metrics, g_win_w, g_win_h);
    }
}

static void resolve_rm_config_ini(const WidgetInst *w, const char *cfg_arg, const char *ini_arg, char *out, size_t out_sz) {
    out[0] = '\0';
    if (!w || !ini_arg || !ini_arg[0]) return;
    char root[RM_MAX_LONG];
    copy_cstr(root, sizeof(root), w->skin.root_config_path[0] ? w->skin.root_config_path : w->skin.skin_dir);
    size_t rl = strlen(root);
    while (rl > 1 && root[rl - 1] == '/') root[--rl] = '\0';

    char rel[RM_MAX_LONG];
    copy_cstr(rel, sizeof(rel), cfg_arg ? cfg_arg : "");
    for (char *q = rel; *q; q++) if (*q == '\\') *q = '/';
    char *rp = rel;
    while (*rp == '/') rp++;
    size_t rel_len = strlen(rp);
    while (rel_len > 0 && rp[rel_len - 1] == '/') rp[--rel_len] = '\0';

    const char *rn = w->skin.root_config;
    const char *sub = rp;
    if (rn[0] && strcasecmp(rp, rn) == 0) {
        sub = "";
    } else if (rn[0] && strncasecmp(rp, rn, strlen(rn)) == 0 && rp[strlen(rn)] == '/') {
        sub = rp + strlen(rn) + 1;
    } else {
        const char *sl = strchr(rp, '/');
        if (sl) sub = sl + 1;
    }
    if (strstr(sub, "..") || strstr(ini_arg, "..")) return;

    char ini_norm[RM_MAX_STR];
    copy_cstr(ini_norm, sizeof(ini_norm), ini_arg);
    for (char *q = ini_norm; *q; q++) if (*q == '\\') *q = '/';

    if (sub[0]) snprintf(out, out_sz, "%s/%s/%s", root, sub, ini_norm);
    else snprintf(out, out_sz, "%s/%s", root, ini_norm);
    if (access(out, R_OK) == 0) return;

    /* Fallback: sibling skin inside SKINSPATH */
    const char *sp = rm_get_var(&w->skin, "SKINSPATH");
    if (sp && sp[0] && rp[0] && !strstr(rp, "..")) {
        char sp_clean[RM_MAX_LONG];
        copy_cstr(sp_clean, sizeof(sp_clean), sp);
        size_t sl = strlen(sp_clean);
        while (sl > 1 && sp_clean[sl - 1] == '/') sp_clean[--sl] = '\0';
        snprintf(out, out_sz, "%s/%s/%s", sp_clean, rp, ini_norm);
        if (access(out, R_OK) == 0) return;
    }
    out[0] = '\0';
}

static void reload_widget_inst(WidgetInst *w) {
    if (!w || !w->enabled) return;
    free_skin_lua(&w->skin);
    if (rm_load_skin(w->skin_path, g_win_w, g_win_h, &w->skin) == 0) {
        w->loaded = 1;
        rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
        if (w->skin.on_refresh_action[0]) execute_rm_action(w, w->skin.on_refresh_action);
        run_measure_conditions(w);
        sync_audio_collector();
        g_dirty = 1; g_input_dirty = 1;
    }
}

static void exec_single_rm_bang(WidgetInst *w, const char *raw_cmd) {
    if (!w || !raw_cmd || !raw_cmd[0]) return;
    while (*raw_cmd == ' ' || *raw_cmd == '\t') raw_cmd++;
    if (*raw_cmd != '!') return;

    // Quote-aware tokenizer (up to 6 tokens for !WriteKeyValue Sec Key Val File)
    char toks[6][RM_MAX_STR];
    memset(toks, 0, sizeof(toks));
    int nt = 0;
    const char *q = raw_cmd + 1;
    while (*q && nt < 6) {
        while (*q == ' ' || *q == '\t') q++;
        if (!*q) break;
        char delim = 0;
        if (*q == '"' || *q == '\'') delim = *q++;
        size_t len = 0;
        while (*q && (delim ? (*q != delim) : (*q != ' ' && *q != '\t')) && len + 1 < sizeof(toks[0]))
            toks[nt][len++] = *q++;
        toks[nt][len] = '\0';
        if (delim && *q == delim) q++;
        nt++;
    }
    if (nt == 0 || !toks[0][0]) return;

    // Legacy Rainmeter 1.x bang compatibility (!RainmeterShowMeter -> !ShowMeter, !RainmeterPluginBang -> !CommandMeasure)
    const char *bang = toks[0];
    if (strncasecmp(bang, "Rainmeter", 9) == 0 && bang[9] != '\0') bang += 9;
    const char *arg1 = (nt > 1) ? toks[1] : "";
    const char *arg2 = (nt > 2) ? toks[2] : "";
    const char *arg3 = (nt > 3) ? toks[3] : "";
    const char *arg4 = (nt > 4) ? toks[4] : "";

    char bang_mapped[64];
    if (strcasecmp(bang, "PluginBang") == 0) {
        copy_cstr(bang_mapped, sizeof(bang_mapped), "CommandMeasure");
        bang = bang_mapped;
    }

    if (strcasecmp(bang, "ShowMeter") == 0) {
        rm_set_meter_hidden(&w->skin, arg1, 0);
        g_dirty = 1; g_input_dirty = 1;
    } else if (strcasecmp(bang, "HideMeter") == 0) {
        rm_set_meter_hidden(&w->skin, arg1, 1);
        g_dirty = 1; g_input_dirty = 1;
    } else if (strcasecmp(bang, "ToggleMeter") == 0) {
        rm_set_meter_hidden(&w->skin, arg1, -1);
        g_dirty = 1; g_input_dirty = 1;
    } else if (strcasecmp(bang, "ShowMeterGroup") == 0) {
        rm_set_group_hidden(&w->skin, arg1, 0);
        g_dirty = 1; g_input_dirty = 1;
    } else if (strcasecmp(bang, "HideMeterGroup") == 0) {
        rm_set_group_hidden(&w->skin, arg1, 1);
        g_dirty = 1; g_input_dirty = 1;
    } else if (strcasecmp(bang, "ToggleMeterGroup") == 0) {
        rm_set_group_hidden(&w->skin, arg1, -1);
        g_dirty = 1; g_input_dirty = 1;
    } else if (strcasecmp(bang, "SetVariable") == 0 && arg1[0]) {
        char val_ev[RM_MAX_STR];
        if (arg2[0] == '(') {
            double nv = rm_eval_expr(arg2, &w->skin);
            if (fabs(nv - round(nv)) < 1e-6) snprintf(val_ev, sizeof(val_ev), "%.0f", round(nv));
            else snprintf(val_ev, sizeof(val_ev), "%.4g", nv);
        } else {
            copy_cstr(val_ev, sizeof(val_ev), arg2);
        }
        rm_set_var(&w->skin, arg1, val_ev);
        rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
        g_dirty = 1;
    } else if (strcasecmp(bang, "WriteKeyValue") == 0 && arg1[0] && arg2[0]) {
        char val_ev[RM_MAX_STR];
        if (arg3[0] == '(') {
            double nv = rm_eval_expr(arg3, &w->skin);
            if (fabs(nv - round(nv)) < 1e-6) snprintf(val_ev, sizeof(val_ev), "%.0f", round(nv));
            else snprintf(val_ev, sizeof(val_ev), "%.4g", nv);
        } else {
            copy_cstr(val_ev, sizeof(val_ev), arg3);
        }
        char target[RM_MAX_LONG];
        if (arg4[0]) {
            char norm[RM_MAX_LONG];
            copy_cstr(norm, sizeof(norm), arg4);
            for (char *s = norm; *s; s++) if (*s == '\\') *s = '/';
            if (strstr(norm, "..") != NULL) return;
            rm_resolve_path(w->skin.skin_dir, norm, target, sizeof(target));
            /* Refuse writes outside skin root config directory */
            const char *root = w->skin.root_config_path[0] ? w->skin.root_config_path : w->skin.skin_dir;
            if (strncmp(target, root, strlen(root)) != 0) return;
        } else {
            copy_cstr(target, sizeof(target), w->skin_path);
        }
        if (rm_write_key_value_file(target, arg1, arg2, val_ev) == 0 && strcasecmp(arg1, "Variables") == 0) {
            rm_set_var(&w->skin, arg2, val_ev);
            propagate_var_to_siblings_linux(w, arg2, val_ev);
            rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
            g_dirty = 1;
        }
    } else if (strcasecmp(bang, "SetOption") == 0 && arg1[0] && arg2[0]) {
        RmMeasure *ms = rm_find_measure_mut(&w->skin, arg1);
        if (ms) {
            if (strcasecmp(arg2, "Formula") == 0) {
                copy_cstr(ms->formula, sizeof(ms->formula), arg3);
            } else if (strcasecmp(arg2, "String") == 0) {
                copy_cstr(ms->str_val, sizeof(ms->str_val), arg3);
            }
        }
        RmMeter *mt = rm_find_meter_mut(&w->skin, arg1);
        if (mt) {
            if (strcasecmp(arg2, "Text") == 0) copy_cstr(mt->text, sizeof(mt->text), arg3);
            else if (strcasecmp(arg2, "FontColor") == 0) rm_parse_color(arg3, &mt->font_color);
            else if (strcasecmp(arg2, "SolidColor") == 0) {
                if (rm_parse_color(arg3, &mt->solid_color) == 0) mt->has_solid = 1;
            } else if (strcasecmp(arg2, "Hidden") == 0) mt->hidden = atoi(arg3) != 0;
            else if (strcasecmp(arg2, "Group") == 0) copy_cstr(mt->group, sizeof(mt->group), arg3);
            else if (strcasecmp(arg2, "ImageName") == 0) {
                rm_resolve_path(w->skin.skin_dir, arg3, mt->image_path, sizeof(mt->image_path));
                copy_cstr(mt->image_expr, sizeof(mt->image_expr), arg3);
            } else if (strcasecmp(arg2, "ImageTint") == 0) {
                if (rm_parse_color(arg3, &mt->image_tint) == 0) mt->has_tint = 1;
            } else if (strcasecmp(arg2, "ImageAlpha") == 0) {
                mt->image_alpha = atof(arg3) / 255.0;
            } else if (strcasecmp(arg2, "X") == 0) {
                copy_cstr(mt->x_expr, sizeof(mt->x_expr), arg3);
                mt->has_x = 1;
            } else if (strcasecmp(arg2, "Y") == 0) {
                copy_cstr(mt->y_expr, sizeof(mt->y_expr), arg3);
                mt->has_y = 1;
            } else if (strcasecmp(arg2, "W") == 0) {
                mt->w = rm_eval_expr(arg3, &w->skin);
                mt->has_w = 1;
            } else if (strcasecmp(arg2, "H") == 0) {
                mt->h = rm_eval_expr(arg3, &w->skin);
                mt->has_h = 1;
            } else if (strcasecmp(arg2, "BarColor") == 0) {
                rm_parse_color(arg3, &mt->bar_color);
                mt->has_bar_color = 1;
            } else if (strcasecmp(arg2, "BarOrientation") == 0) {
                mt->bar_vertical = (strcasecmp(arg3, "Vertical") == 0);
            } else if (strcasecmp(arg2, "LineColor") == 0) {
                rm_parse_color(arg3, &mt->line_color);
                rm_parse_color(arg3, &mt->line_colors[0]);
            } else if (strcasecmp(arg2, "Angle") == 0) {
                mt->angle = rm_eval_expr(arg3, &w->skin);
            } else if (strcasecmp(arg2, "StringEffect") == 0) {
                if (strcasecmp(arg3, "Border") == 0) mt->string_effect = 2;
                else if (strcasecmp(arg3, "Shadow") == 0) mt->string_effect = 1;
                else mt->string_effect = 0;
            }
        }
        if (ms || mt) {
            if (!g_in_init_script) rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
            g_dirty = 1;
        }
    } else if (strcasecmp(bang, "SetOptionGroup") == 0 && arg1[0] && arg2[0]) {
        for (int mi = 0; mi < w->skin.num_meters; mi++) {
            RmMeter *mt = &w->skin.meters[mi];
            if (!mt->group[0] || !strcasestr(mt->group, arg1)) continue;
            if (strcasecmp(arg2, "Text") == 0) copy_cstr(mt->text, sizeof(mt->text), arg3);
            else if (strcasecmp(arg2, "FontColor") == 0) rm_parse_color(arg3, &mt->font_color);
            else if (strcasecmp(arg2, "Hidden") == 0) mt->hidden = atoi(arg3) != 0;
            else if (strcasecmp(arg2, "Group") == 0) copy_cstr(mt->group, sizeof(mt->group), arg3);
            else if (strcasecmp(arg2, "X") == 0) { copy_cstr(mt->x_expr, sizeof(mt->x_expr), arg3); mt->has_x = 1; }
            else if (strcasecmp(arg2, "Y") == 0) { copy_cstr(mt->y_expr, sizeof(mt->y_expr), arg3); mt->has_y = 1; }
            else if (strcasecmp(arg2, "W") == 0) { mt->w = rm_eval_expr(arg3, &w->skin); mt->has_w = 1; }
            else if (strcasecmp(arg2, "H") == 0) { mt->h = rm_eval_expr(arg3, &w->skin); mt->has_h = 1; }
            else if (strcasecmp(arg2, "BarColor") == 0) { rm_parse_color(arg3, &mt->bar_color); mt->has_bar_color = 1; }
            else if (strcasecmp(arg2, "BarOrientation") == 0) { mt->bar_vertical = (strcasecmp(arg3, "Vertical") == 0); }
            else if (strcasecmp(arg2, "SolidColor") == 0) {
                if (rm_parse_color(arg3, &mt->solid_color) == 0) mt->has_solid = 1;
            } else if (strcasecmp(arg2, "ImageTint") == 0) {
                if (rm_parse_color(arg3, &mt->image_tint) == 0) mt->has_tint = 1;
            }
        }
        if (!g_in_init_script) rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
        g_dirty = 1;
    } else if (strcasecmp(bang, "CommandMeasure") == 0 && arg1[0]) {
        char mname[128], marg[192] = "";
        if (arg2[0]) {
            copy_cstr(mname, sizeof(mname), arg1);
            copy_cstr(marg, sizeof(marg), arg2);
        } else {
            const char *sp = strchr(arg1, ' ');
            if (sp) {
                size_t ml = (size_t)(sp - arg1);
                if (ml >= sizeof(mname)) ml = sizeof(mname) - 1;
                memcpy(mname, arg1, ml); mname[ml] = '\0';
                while (*sp == ' ') sp++;
                copy_cstr(marg, sizeof(marg), sp);
            } else {
                copy_cstr(mname, sizeof(mname), arg1);
            }
        }
        const RmMeasure *ms = rm_find_measure(&w->skin, mname);
        if (ms && ms->is_input_text) {
            int widx = (int)(w - g_widgets);
            int midx = (int)(ms - w->skin.measures);
            if (widx >= 0 && widx < g_num_widgets && midx >= 0 && midx < w->skin.num_measures) {
                g_input_active = 1;
                g_input_w = widx;
                g_input_ms = midx;
                copy_cstr(g_input_buf, sizeof(g_input_buf), ms->input_default);
                g_dirty = 1;
                g_input_dirty = 1;
            }
        } else if (ms && ms->lua_ctx && marg[0]) {
            rm_lua_call_func((RmLuaCtx *)ms->lua_ctx, marg);
            rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
            run_measure_conditions(w);
            g_dirty = 1; g_input_dirty = 1;
        } else if (strcasecmp(marg, "OpenBin") == 0) {
            recycle_action_linux(0);
        } else if (strcasecmp(marg, "EmptyBin") == 0) {
            recycle_action_linux(1);
        } else if (strncasecmp(marg, "SetPosition", 11) == 0) {
            double pct = atof(marg + 11) / 100.0;
            mpris_action(7, pct);
        } else if (strcasecmp(marg, "PlayPause") == 0) {
            mpris_action(3, 0.0);
        } else if (strcasecmp(marg, "Play") == 0) {
            mpris_action(4, 0.0);
        } else if (strcasecmp(marg, "Pause") == 0) {
            mpris_action(5, 0.0);
        } else if (strcasecmp(marg, "Stop") == 0) {
            mpris_action(6, 0.0);
        } else if (strcasecmp(marg, "Next") == 0) {
            mpris_action(2, 0.0);
        } else if (strcasecmp(marg, "Previous") == 0) {
            mpris_action(1, 0.0);
        }
    } else if (strcasecmp(bang, "DeactivateConfig") == 0) {
        if (g_in_init_script || g_in_preview) return;
        w->enabled = 0;
        w->loaded = 0;
        free_skin_lua(&w->skin);
        save_conf();
        g_dirty = 1; g_input_dirty = 1;
    } else if ((strcasecmp(bang, "ActivateConfig") == 0 || strcasecmp(bang, "ToggleConfig") == 0) && arg1[0] && arg2[0]) {
        char next_ini[RM_MAX_LONG];
        resolve_rm_config_ini(w, arg1, arg2, next_ini, sizeof(next_ini));
        if (next_ini[0]) {
            if (try_run_helper_init_skin(w, next_ini)) return;
            if (g_in_preview || g_in_init_script) return;
            int found = -1;
            for (int i = 0; i < g_num_widgets; i++) {
                if (strcmp(g_widgets[i].skin_path, next_ini) == 0) { found = i; break; }
            }
            int tab_switch = (strcasecmp(w->skin_path, next_ini) != 0 &&
                              strcasestr(w->skin_path, "/Settings/") != NULL &&
                              strcasestr(next_ini, "/Settings/") != NULL);
            if (found >= 0) {
                WidgetInst *tw = &g_widgets[found];
                int new_en = (strcasecmp(bang, "ToggleConfig") == 0) ? (!tw->enabled) : 1;
                if (tab_switch && new_en) { tw->x = w->x; tw->y = w->y; }
                tw->enabled = new_en;
                if (new_en) {
                    tw->fade_start_ms = mono_ms();
                    tw->fade_alpha = 0.0;
                    reload_widget_inst(tw);
                } else {
                    tw->loaded = 0;
                    free_skin_lua(&tw->skin);
                }
            } else if (g_num_widgets < MAX_WIDGETS) {
                WidgetInst *tw = &g_widgets[g_num_widgets++];
                memset(tw, 0, sizeof(*tw));
                static int s_cfg_idx = 0;
                snprintf(tw->id, sizeof(tw->id), "rm_%d_%s", ++s_cfg_idx, w->skin.root_config[0] ? w->skin.root_config : "skin");
                copy_cstr(tw->skin_path, sizeof(tw->skin_path), next_ini);
                tw->enabled = 1;
                tw->x = tab_switch ? w->x : (64 + (s_cfg_idx % 4) * 56);
                tw->y = tab_switch ? w->y : (64 + (s_cfg_idx % 4) * 44);
                copy_cstr(tw->anchor, sizeof(tw->anchor), "top_left");
                tw->opacity_pct = 100;
                tw->scale_pct = tw->scale_x_pct = tw->scale_y_pct = 100;
                tw->fade_start_ms = mono_ms();
                tw->fade_alpha = 0.0;
                reload_widget_inst(tw);
            }
            if (tab_switch) {
                w->enabled = 0;
                w->loaded = 0;
                free_skin_lua(&w->skin);
            }
            save_conf();
            g_dirty = 1; g_input_dirty = 1;
        }
    } else if (strcasecmp(bang, "UpdateMeter") == 0 || strcasecmp(bang, "UpdateMeasure") == 0 ||
               strcasecmp(bang, "Redraw") == 0 || strcasecmp(bang, "Update") == 0) {
        rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
        run_measure_conditions(w);
        g_dirty = 1;
    } else if (strcasecmp(bang, "RefreshApp") == 0) {
        for (int i = 0; i < g_num_widgets; i++) reload_widget_inst(&g_widgets[i]);
    } else if (strcasecmp(bang, "RefreshGroup") == 0 && arg1[0]) {
        for (int i = 0; i < g_num_widgets; i++) {
            if (g_widgets[i].loaded && g_widgets[i].skin.group[0] && strcasestr(g_widgets[i].skin.group, arg1))
                reload_widget_inst(&g_widgets[i]);
        }
    } else if (strcasecmp(bang, "Refresh") == 0) {
        if (arg1[0]) {
            for (int i = 0; i < g_num_widgets; i++) {
                if (g_widgets[i].loaded &&
                    (strcasestr(g_widgets[i].skin.current_config, arg1) || strcasestr(g_widgets[i].id, arg1)))
                    reload_widget_inst(&g_widgets[i]);
            }
        } else {
            reload_widget_inst(w);
        }
    }
}

static void execute_rm_action(WidgetInst *w, const char *action) {
    if (!w || !action || !action[0]) return;
    char buf[RM_MAX_STR];
    rm_expand_measures(&w->skin, action, buf, sizeof(buf));

    // Intercept Windows RainRGB4.exe color-picker addons natively on Linux
    if (strcasestr(buf, "RainRGB")) {
        char var_name[64] = "", file_arg[RM_MAX_LONG] = "";
        const char *vn = strcasestr(buf, "VarName=");
        if (vn) {
            vn += 8;
            size_t i = 0;
            while (vn[i] && vn[i] != '"' && vn[i] != ' ' && vn[i] != ']' && i + 1 < sizeof(var_name)) {
                var_name[i] = vn[i]; i++;
            }
            var_name[i] = '\0';
        }
        const char *fn = strcasestr(buf, "FileName=");
        if (fn) {
            fn += 9;
            size_t i = 0;
            while (fn[i] && fn[i] != '"' && fn[i] != ']' && i + 1 < sizeof(file_arg)) {
                file_arg[i] = fn[i] == '\\' ? '/' : fn[i]; i++;
            }
            file_arg[i] = '\0';
        }
        if (var_name[0] && file_arg[0] && !strstr(file_arg, "..")) {
            char resolved[RM_MAX_LONG];
            rm_resolve_path(w->skin.skin_dir, file_arg, resolved, sizeof(resolved));
            const char *root = w->skin.root_config_path[0] ? w->skin.root_config_path : w->skin.skin_dir;
            if (strncmp(resolved, root, strlen(root)) == 0) {
                /* Cycle through curated minimalist accent palette cleanly without spawning Windows .exe */
                static const char *palette[6] = {
                    "255,255,255", "180,210,255", "255,140,80", "110,235,215", "245,195,120", "255,115,145"
                };
                static int p_idx = 0;
                const char *cur = rm_get_var(&w->skin, var_name);
                for (int k = 0; k < 6; k++) {
                    if (cur && strcmp(cur, palette[k]) == 0) { p_idx = (k + 1) % 6; break; }
                }
                const char *next_col = palette[p_idx];
                p_idx = (p_idx + 1) % 6;
                if (rm_write_key_value_file(resolved, "Variables", var_name, next_col) == 0) {
                    rm_set_var(&w->skin, var_name, next_col);
                    propagate_var_to_siblings_linux(w, var_name, next_col);
                    for (int i = 0; i < g_num_widgets; i++) {
                        if (g_widgets[i].loaded && strcmp(g_widgets[i].skin.root_config_path, w->skin.root_config_path) == 0)
                            reload_widget_inst(&g_widgets[i]);
                    }
                }
            }
        }
        return;
    }

    // Extract safe https:// or http:// URLs (never invokes a shell)
    const char *url = strcasestr(buf, "https://");
    if (!url) url = strcasestr(buf, "http://");
    if (url) {
        char u[RM_MAX_STR];
        size_t n = 0;
        while (url[n] && url[n] != '"' && url[n] != ']' && url[n] != ' ' &&
               url[n] != ';' && url[n] != '|' && url[n] != '&' && n + 1 < sizeof(u)) {
            u[n] = url[n];
            n++;
        }
        u[n] = '\0';
        g_app_info_launch_default_for_uri(u, NULL, NULL);
        return;
    }

    // Handle bare legacy "!Execute [!Rainmeter...]" or bracket-delimited "[!Bang ...]"
    const char *p = buf;
    int ran_bracket = 0;
    while (*p) {
        const char *ob = strchr(p, '[');
        if (!ob) break;
        int depth = 1;
        const char *cb = ob + 1;
        while (*cb && depth > 0) {
            if (*cb == '[') depth++;
            else if (*cb == ']') depth--;
            if (depth > 0) cb++;
        }
        if (depth == 0) {
            char inner[RM_MAX_STR];
            size_t il = (size_t)(cb - (ob + 1));
            if (il >= sizeof(inner)) il = sizeof(inner) - 1;
            memcpy(inner, ob + 1, il);
            inner[il] = '\0';
            char *t = inner;
            while (*t == ' ' || *t == '\t') t++;
            if (t[0] == '!') {
                ran_bracket = 1;
                exec_single_rm_bang(w, t);
            }
            p = cb + 1;
        } else break;
    }
    if (!ran_bracket) {
        const char *bang = strchr(buf, '!');
        if (bang && strncasecmp(bang, "!Execute", 8) != 0)
            exec_single_rm_bang(w, bang);
    }
}

static cairo_surface_t *load_image_surface(const char *path) {
    if (!path || !path[0]) return NULL;
    size_t len = strlen(path);
    if (len >= 4 && strcasecmp(path + len - 4, ".png") == 0) {
        cairo_surface_t *img = cairo_image_surface_create_from_png(path);
        if (cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) return img;
        cairo_surface_destroy(img);
        return NULL;
    }
    // Non-PNG fallback (JPG/WEBP/GIF/BMP) cached via ffmpeg into ~/.cache/purrallax/widget_imgs/
    const char *home = getenv("HOME");
    if (!home || !home[0] || strpbrk(path, "\r\n")) return NULL;
    struct stat st;
    if (stat(path, &st) != 0) return NULL;
    char cdir[RM_MAX_LONG];
    snprintf(cdir, sizeof(cdir), "%s/.cache/purrallax/widget_imgs", home);
    g_mkdir_with_parents(cdir, 0755);
    gchar *hash = g_compute_checksum_for_string(G_CHECKSUM_SHA1, path, -1);
    char cpath[RM_MAX_LONG];
    snprintf(cpath, sizeof(cpath), "%s/%s_%lld.png", cdir, hash ? hash : "img", (long long)st.st_mtime);
    if (hash) g_free(hash);

    if (access(cpath, R_OK) != 0) {
        char *argv[] = {
            "/usr/bin/ffmpeg", "-loglevel", "error", "-y", "-i", (char *)path,
            "-frames:v", "1", cpath, NULL
        };
        gint status = 0;
        g_spawn_sync(NULL, argv, NULL, (GSpawnFlags)(G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                     NULL, NULL, NULL, NULL, &status, NULL);
    }
    cairo_surface_t *img = cairo_image_surface_create_from_png(cpath);
    if (cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) return img;
    cairo_surface_destroy(img);
    return NULL;
}

static void mpris_action(int kind, double seek_frac) {
    if (!g_dbus || !g_mpris_bus[0]) return;
    if (kind == 7) {
        if (g_metrics.media_len_sec <= 0.1) return;
        if (seek_frac < 0.0) seek_frac = 0.0;
        if (seek_frac > 1.0) seek_frac = 1.0;
        double target_sec = seek_frac * g_metrics.media_len_sec;
        gint64 target_us = (gint64)(target_sec * 1000000.0);
        GVariant *r = NULL;
        if (g_mpris_trackid[0]) {
            r = g_dbus_connection_call_sync(
                g_dbus, g_mpris_bus, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
                "SetPosition", g_variant_new("(ox)", g_mpris_trackid, target_us),
                NULL, G_DBUS_CALL_FLAGS_NONE, 150, NULL, NULL);
        }
        if (!r) {
            gint64 cur_us = (gint64)(g_metrics.media_pos_sec * 1000000.0);
            r = g_dbus_connection_call_sync(
                g_dbus, g_mpris_bus, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
                "Seek", g_variant_new("(x)", target_us - cur_us),
                NULL, G_DBUS_CALL_FLAGS_NONE, 150, NULL, NULL);
        }
        if (r) g_variant_unref(r);
        /* Update displayed seekbar immediately without waiting for the next 500ms poll */
        g_metrics.media_pos_sec = target_sec;
        g_metrics.media_progress = seek_frac;
        for (int i = 0; i < g_num_widgets; i++) {
            if (!g_widgets[i].loaded) continue;
            rm_update_skin(&g_widgets[i].skin, &g_metrics, g_win_w, g_win_h);
        }
        g_dirty = 1;
        g_next_mpris_ms = mono_ms() + 180;
        return;
    }
    const char *method = NULL;
    if (kind == 1) method = "Previous";
    else if (kind == 2) method = "Next";
    else if (kind == 3) method = "PlayPause";
    else if (kind == 4) method = "Play";
    else if (kind == 5) method = "Pause";
    else if (kind == 6) method = "Stop";
    if (!method) return;
    GVariant *r = g_dbus_connection_call_sync(
        g_dbus, g_mpris_bus, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
        method, NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 150, NULL, NULL);
    if (r) g_variant_unref(r);
    g_next_mpris_ms = 0;
}

static int parse_shape_args(const char *s, const RmSkin *sk, double *args, int max_args) {
    int n = 0;
    const char *p = s;
    while (*p && n < max_args) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char tok[160];
        int depth = 0;
        size_t len = 0;
        while (*p && len + 1 < sizeof(tok)) {
            if (*p == '(') depth++;
            else if (*p == ')') { if (depth > 0) depth--; }
            else if (*p == ',' && depth == 0) break;
            tok[len++] = *p++;
        }
        tok[len] = '\0';
        args[n++] = rm_eval_expr(tok, sk);
        if (*p == ',') p++;
    }
    return n;
}

static void draw_shape_spec(cairo_t *cr, const RmSkin *sk, const RmMeter *mt, const char *spec, double ox, double oy, double *out_w, double *out_h) {
    if (!spec || !spec[0]) return;
    char buf[RM_MAX_LONG];
    rm_expand_measures(sk, spec, buf, sizeof(buf));

    int is_rect = 0, is_ellipse = 0, is_line = 0, is_arc = 0;
    double vals[6] = {0};
    RmColor fill = { 0, 0, 0, 0 };
    int has_fill = 0;
    int has_grad = 0;
    double grad_angle = 0.0;
    RmColor gcols[6];
    double gpos[6];
    int ngstops = 0;
    RmColor stroke = { 1, 1, 1, 0.2 };
    double stroke_w = 0.0;
    double rot_deg = 0.0;

    char *save = NULL;
    for (char *tok = strtok_r(buf, "|", &save); tok; tok = strtok_r(NULL, "|", &save)) {
        while (*tok == ' ' || *tok == '\t') tok++;
        if (strncasecmp(tok, "Rectangle", 9) == 0) {
            is_rect = (parse_shape_args(tok + 9, sk, vals, 5) >= 4);
        } else if (strncasecmp(tok, "Ellipse", 7) == 0) {
            int n = parse_shape_args(tok + 7, sk, vals, 4);
            if (n == 3) vals[3] = vals[2];
            is_ellipse = (n >= 3);
        } else if (strncasecmp(tok, "Line", 4) == 0) {
            is_line = (parse_shape_args(tok + 4, sk, vals, 4) >= 4);
        } else if (strncasecmp(tok, "Arc", 3) == 0) {
            is_arc = (parse_shape_args(tok + 3, sk, vals, 6) >= 4);
        } else if (strncasecmp(tok, "Fill LinearGradient ", 20) == 0) {
            char gname[64];
            copy_cstr(gname, sizeof(gname), tok + 20);
            size_t gl = strlen(gname);
            while (gl > 0 && (gname[gl - 1] == ' ' || gname[gl - 1] == '\t')) gname[--gl] = '\0';
            const char *gspec = NULL;
            if (mt) {
                for (int gi = 0; gi < mt->num_grads; gi++) {
                    if (strcasecmp(mt->grad_names[gi], gname) == 0) { gspec = mt->grad_specs[gi]; break; }
                }
            }
            if (gspec && gspec[0]) {
                char gb[RM_MAX_STR];
                copy_cstr(gb, sizeof(gb), gspec);
                char *gs = NULL;
                int first = 1;
                for (char *gt = strtok_r(gb, "|", &gs); gt; gt = strtok_r(NULL, "|", &gs)) {
                    while (*gt == ' ' || *gt == '\t') gt++;
                    if (first) {
                        grad_angle = rm_eval_expr(gt, sk) * M_PI / 180.0;
                        has_grad = 1;
                        first = 0;
                    } else if (ngstops < 6) {
                        char *semi = strchr(gt, ';');
                        if (semi) {
                            *semi = '\0';
                            if (rm_parse_color(gt, &gcols[ngstops]) == 0) {
                                gpos[ngstops] = fmin(1.0, fmax(0.0, strtod(semi + 1, NULL)));
                                ngstops++;
                            }
                        }
                    }
                }
            }
        } else if (strncasecmp(tok, "LinearGradient", 14) == 0) {
            has_grad = 1;
            grad_angle = rm_eval_expr(tok + 14, sk) * M_PI / 180.0;
        } else if (strncasecmp(tok, "Fill Color", 10) == 0) {
            if (rm_parse_color(tok + 10, &fill) == 0) has_fill = 1;
        } else if (strncasecmp(tok, "Stroke Color", 12) == 0) {
            rm_parse_color(tok + 12, &stroke);
        } else if (strncasecmp(tok, "StrokeWidth", 11) == 0) {
            stroke_w = rm_eval_expr(tok + 11, sk);
        } else if (strncasecmp(tok, "Rotate", 6) == 0) {
            rot_deg = rm_eval_expr(tok + 6, sk);
        } else if (has_grad && strchr(tok, ';') && ngstops < 6) {
            char cbuf[96];
            copy_cstr(cbuf, sizeof(cbuf), tok);
            char *semi = strchr(cbuf, ';');
            if (semi) {
                *semi = '\0';
                if (rm_parse_color(cbuf, &gcols[ngstops]) == 0) {
                    gpos[ngstops] = fmin(1.0, fmax(0.0, strtod(semi + 1, NULL)));
                    ngstops++;
                }
            }
        }
    }

    cairo_save(cr);
    if (fabs(rot_deg) > 0.01) {
        cairo_translate(cr, ox + vals[0] + vals[2] * 0.5, oy + vals[1] + vals[3] * 0.5);
        cairo_rotate(cr, rot_deg * M_PI / 180.0);
        cairo_translate(cr, -(ox + vals[0] + vals[2] * 0.5), -(oy + vals[1] + vals[3] * 0.5));
    }

    if (is_rect) {
        round_rect(cr, ox + vals[0], oy + vals[1], vals[2], vals[3], vals[4]);
        if (has_grad && ngstops >= 2) {
            double cx = ox + vals[0] + vals[2] * 0.5;
            double cy = oy + vals[1] + vals[3] * 0.5;
            double ca = cos(grad_angle), sa = sin(grad_angle);
            double rad = 0.5 * (fabs(vals[2] * ca) + fabs(vals[3] * sa));
            cairo_pattern_t *pat = cairo_pattern_create_linear(
                cx - ca * rad, cy - sa * rad,
                cx + ca * rad, cy + sa * rad);
            for (int si = 0; si < ngstops; si++) {
                cairo_pattern_add_color_stop_rgba(pat, gpos[si], gcols[si].r, gcols[si].g, gcols[si].b, gcols[si].a);
            }
            cairo_set_source(cr, pat);
            if (stroke_w > 0) cairo_fill_preserve(cr);
            else cairo_fill(cr);
            cairo_pattern_destroy(pat);
        } else if (has_fill) {
            cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, fill.a);
            if (stroke_w > 0) cairo_fill_preserve(cr);
            else cairo_fill(cr);
        }
        if (stroke_w > 0) {
            cairo_set_source_rgba(cr, stroke.r, stroke.g, stroke.b, stroke.a);
            cairo_set_line_width(cr, stroke_w);
            cairo_stroke(cr);
        }
        if (out_w && vals[0] + vals[2] > *out_w) *out_w = vals[0] + vals[2];
        if (out_h && vals[1] + vals[3] > *out_h) *out_h = vals[1] + vals[3];
    } else if (is_ellipse) {
        cairo_save(cr);
        cairo_translate(cr, ox + vals[0], oy + vals[1]);
        cairo_scale(cr, fmax(0.5, vals[2]), fmax(0.5, vals[3]));
        cairo_arc(cr, 0, 0, 1.0, 0, 2.0 * M_PI);
        cairo_restore(cr);
        if (has_fill) {
            cairo_set_source_rgba(cr, fill.r, fill.g, fill.b, fill.a);
            if (stroke_w > 0) cairo_fill_preserve(cr);
            else cairo_fill(cr);
        }
        if (stroke_w > 0) {
            cairo_set_source_rgba(cr, stroke.r, stroke.g, stroke.b, stroke.a);
            cairo_set_line_width(cr, stroke_w);
            cairo_stroke(cr);
        }
        if (out_w && vals[0] + vals[2] > *out_w) *out_w = vals[0] + vals[2];
        if (out_h && vals[1] + vals[3] > *out_h) *out_h = vals[1] + vals[3];
    } else if (is_line) {
        cairo_move_to(cr, ox + vals[0], oy + vals[1]);
        cairo_line_to(cr, ox + vals[2], oy + vals[3]);
        cairo_set_source_rgba(cr, stroke.r, stroke.g, stroke.b, stroke.a);
        cairo_set_line_width(cr, stroke_w > 0 ? stroke_w : 1.0);
        cairo_stroke(cr);
        if (out_w && fmax(vals[0], vals[2]) > *out_w) *out_w = fmax(vals[0], vals[2]);
        if (out_h && fmax(vals[1], vals[3]) > *out_h) *out_h = fmax(vals[1], vals[3]);
    } else if (is_arc) {
        // Arc StartX,StartY,EndX,EndY,RadiusX,RadiusY (simplified smooth quadratic/circle arc)
        double r = fmax(2.0, vals[4] > 0 ? vals[4] : 24.0);
        double cx = ox + (vals[0] + vals[2]) * 0.5;
        double cy = oy + (vals[1] + vals[3]) * 0.5;
        cairo_arc(cr, cx, cy, r, atan2(vals[1] - cy, vals[0] - cx), atan2(vals[3] - cy, vals[2] - cx));
        cairo_set_source_rgba(cr, stroke.r, stroke.g, stroke.b, stroke.a);
        cairo_set_line_width(cr, stroke_w > 0 ? stroke_w : 2.0);
        cairo_stroke(cr);
        if (out_w && cx - ox + r > *out_w) *out_w = cx - ox + r;
        if (out_h && cy - oy + r > *out_h) *out_h = cy - oy + r;
    }
    cairo_restore(cr);
}

static int clamp_scale_pct(int v) {
    if (v < 50) return 50;
    if (v > 400) return 400;
    return v;
}

static void widget_scales(const WidgetInst *w, double *sx, double *sy) {
    int ix = w->scale_x_pct > 0 ? w->scale_x_pct : (w->scale_pct > 0 ? w->scale_pct : 100);
    int iy = w->scale_y_pct > 0 ? w->scale_y_pct : (w->scale_pct > 0 ? w->scale_pct : 100);
    if (sx) *sx = (double)clamp_scale_pct(ix) / 100.0;
    if (sy) *sy = (double)clamp_scale_pct(iy) / 100.0;
}

static void layout_and_draw_skin(cairo_t *cr, WidgetInst *w, int draw) {
    RmSkin *sk = &w->skin;
    double prev_x = 0, prev_y = 0, prev_w = 0, prev_h = 0;
    double max_x = 120.0, max_y = 48.0;
    double bmin_x = 1e9, bmin_y = 1e9, bmax_x = -1e9, bmax_y = -1e9;
    int any_bounds = 0;
    double sc_x = 1.0, sc_y = 1.0;
    widget_scales(w, &sc_x, &sc_y);

    if (draw && sk->bg_mode == 2 && sk->has_solid && sk->canvas_w > 0 && sk->canvas_h > 0) {
        cairo_set_source_rgba(cr, sk->solid_color.r, sk->solid_color.g, sk->solid_color.b, sk->solid_color.a);
        cairo_rectangle(cr, 0, 0, sk->canvas_w, sk->canvas_h);
        cairo_fill(cr);
    }
    if (draw) {
        cairo_save(cr);
        cairo_translate(cr, sk->canvas_off_x, sk->canvas_off_y);
    }

    for (int i = 0; i < sk->num_meters; i++) {
        RmMeter *mt = &sk->meters[i];
        if (mt->hidden) continue;

        double mx = resolve_coord(sk, mt->x_expr, prev_x, prev_w, 0.0);
        double my = resolve_coord(sk, mt->y_expr, prev_y, prev_h, 0.0);
        double mw = mt->w;
        double mh = mt->h;

        switch (mt->kind) {
            case RM_T_SHAPE: {
                double sw = 0, sh = 0;
                double base_sw = 0, base_sh = 0;
                for (int si = 0; si < mt->num_shapes; si++) {
                    if (!mt->shape_specs[si][0]) continue;
                    double this_sw = 0, this_sh = 0;
                    if (draw) {
                        draw_shape_spec(cr, sk, mt, mt->shape_specs[si], mx, my, &this_sw, &this_sh);
                    } else {
                        cairo_save(cr);
                        cairo_push_group(cr);
                        draw_shape_spec(cr, sk, mt, mt->shape_specs[si], mx, my, &this_sw, &this_sh);
                        cairo_pattern_destroy(cairo_pop_group(cr));
                        cairo_restore(cr);
                    }
                    if (si == 0) { base_sw = this_sw; base_sh = this_sh; }
                    if (this_sw > sw) sw = this_sw;
                    if (this_sh > sh) sh = this_sh;
                }
                /* Keep seekbar/progress shape bounds anchored to Shape1 (the track)
                 * so a moving thumb ellipse never shifts/dances the entire widget! */
                if (base_sw > 0 && mt->num_shapes > 1) { sw = base_sw; sh = base_sh; }
                if (sw > mw) mw = sw;
                if (sh > mh) mh = sh;
                break;
            }
            case RM_T_STRING: {
                char text[RM_MAX_LONG];
                format_meter_text(sk, mt, text, sizeof(text));
                PangoLayout *layout = pango_cairo_create_layout(cr);
                char fdesc_buf[160];
                const char *face = mt->inline_face[0] ? mt->inline_face : (mt->font_face[0] ? mt->font_face : "Inter");
                snprintf(fdesc_buf, sizeof(fdesc_buf), "%s %s%s%.1f",
                         face,
                         mt->bold ? "Bold " : "",
                         mt->italic ? "Italic " : "",
                         mt->font_size);
                PangoFontDescription *desc = pango_font_description_from_string(fdesc_buf);
                pango_layout_set_font_description(layout, desc);
                pango_font_description_free(desc);
                pango_layout_set_text(layout, text, -1);
                if (fabs(mt->char_spacing) > 0.05 || mt->underline || mt->has_inline_color ||
                    mt->inline_size > 1.0 || mt->inline_weight > 0) {
                    PangoAttrList *attrs = pango_attr_list_new();
                    if (fabs(mt->char_spacing) > 0.05)
                        pango_attr_list_insert(attrs, pango_attr_letter_spacing_new((int)(mt->char_spacing * PANGO_SCALE)));
                    if (mt->underline)
                        pango_attr_list_insert(attrs, pango_attr_underline_new(PANGO_UNDERLINE_SINGLE));
                    if (mt->has_inline_color)
                        pango_attr_list_insert(attrs, pango_attr_foreground_new(
                            (guint16)(mt->inline_color.r * 65535),
                            (guint16)(mt->inline_color.g * 65535),
                            (guint16)(mt->inline_color.b * 65535)));
                    if (mt->inline_size > 1.0)
                        pango_attr_list_insert(attrs, pango_attr_size_new((int)(mt->inline_size * PANGO_SCALE)));
                    if (mt->inline_weight > 0)
                        pango_attr_list_insert(attrs, pango_attr_weight_new((PangoWeight)mt->inline_weight));
                    pango_layout_set_attributes(layout, attrs);
                    pango_attr_list_unref(attrs);
                }
                if (mt->has_w && mt->w > 0 && mt->clip_string > 0) {
                    pango_layout_set_width(layout, (int)(mt->w * PANGO_SCALE));
                    if (mt->clip_string == 2) {
                        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
                    } else {
                        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                    }
                }
                int tw = 0, th = 0;
                pango_layout_get_pixel_size(layout, &tw, &th);
                double draw_x = mx;
                double draw_y = my;
                if (mt->align == RM_ALIGN_CENTER) draw_x -= tw * 0.5;
                else if (mt->align == RM_ALIGN_RIGHT) draw_x -= tw;
                if (mt->valign == RM_VALIGN_CENTER) draw_y -= th * 0.5;
                else if (mt->valign == RM_VALIGN_BOTTOM) draw_y -= th;
                if (draw) {
                    cairo_save(cr);
                    if (fabs(mt->angle) > 0.001) {
                        cairo_translate(cr, draw_x + tw * 0.5, draw_y + th * 0.5);
                        cairo_rotate(cr, mt->angle);
                        cairo_translate(cr, -(draw_x + tw * 0.5), -(draw_y + th * 0.5));
                    }
                    if (mt->has_solid) {
                        cairo_set_source_rgba(cr, mt->solid_color.r, mt->solid_color.g,
                                              mt->solid_color.b, mt->solid_color.a);
                        round_rect(cr, draw_x - mt->pad_l, draw_y - mt->pad_t,
                                   tw + mt->pad_l + mt->pad_r, th + mt->pad_t + mt->pad_b,
                                   mt->corner_radius);
                        cairo_fill(cr);
                    }
                    if (mt->string_effect == 2) {
                        /* Border: 4-way crisp outline matching Windows D2D 1:1 */
                        RmColor ec = mt->has_font_effect ? mt->font_effect_color : (RmColor){ 0.0, 0.0, 0.0, 0.95 };
                        cairo_set_source_rgba(cr, ec.r, ec.g, ec.b, ec.a);
                        static const double offs[4][2] = { {-1.5,0}, {1.5,0}, {0,-1.5}, {0,1.5} };
                        for (int oi = 0; oi < 4; oi++) {
                            cairo_move_to(cr, draw_x + offs[oi][0], draw_y + offs[oi][1]);
                            pango_cairo_show_layout(cr, layout);
                        }
                    } else if (mt->string_effect == 1) {
                        RmColor ec = mt->has_font_effect ? mt->font_effect_color : (RmColor){ 0.0, 0.0, 0.0, 0.55 };
                        cairo_move_to(cr, draw_x + 2.0, draw_y + 2.0);
                        cairo_set_source_rgba(cr, ec.r, ec.g, ec.b, ec.a);
                        pango_cairo_show_layout(cr, layout);
                    } else if (mt->has_inline_shadow) {
                        cairo_move_to(cr, draw_x + mt->inline_shadow_dx, draw_y + mt->inline_shadow_dy);
                        cairo_set_source_rgba(cr, mt->inline_shadow_color.r, mt->inline_shadow_color.g,
                                              mt->inline_shadow_color.b, mt->inline_shadow_color.a);
                        pango_cairo_show_layout(cr, layout);
                    } else if (mt->has_font_effect) {
                        cairo_move_to(cr, draw_x + 1.0, draw_y + 1.5);
                        cairo_set_source_rgba(cr, mt->font_effect_color.r, mt->font_effect_color.g,
                                              mt->font_effect_color.b, mt->font_effect_color.a);
                        pango_cairo_show_layout(cr, layout);
                    }
                    cairo_move_to(cr, draw_x, draw_y);
                    cairo_set_source_rgba(cr, mt->font_color.r, mt->font_color.g,
                                          mt->font_color.b, mt->font_color.a);
                    pango_cairo_show_layout(cr, layout);
                    cairo_restore(cr);
                }
                g_object_unref(layout);
                mw = fmax(mw, tw);
                mh = fmax(mh, th);
                if (draw_x < bmin_x) bmin_x = draw_x;
                if (draw_y < bmin_y) bmin_y = draw_y;
                if (draw_x + tw > bmax_x) bmax_x = draw_x + tw;
                if (draw_y + th > bmax_y) bmax_y = draw_y + th;
                any_bounds = 1;
                if (draw_x + tw > max_x) max_x = draw_x + tw;
                if (draw_y + th > max_y) max_y = draw_y + th;
                break;
            }
            case RM_T_BAR: {
                double bw = mt->has_w ? mt->w : 180.0;
                double bh = mt->has_h ? mt->h : 8.0;
                double frac = measure_fraction(sk, mt);
                int is_audio = 0;
                if (mt->num_measures > 0) {
                    const RmMeasure *m = rm_find_measure(sk, mt->measure_names[0]);
                    if (m && (m->kind == RM_M_AUDIO ||
                              (m->kind == RM_M_CALC && (strcasestr(m->formula, "MeasureAudio") != NULL ||
                                                        strcasestr(m->name, "Audio") != NULL)))) {
                        is_audio = 1;
                    }
                }
                int inv_vis = is_audio && (skin_var_double(sk, "InvertVisualizer", 0.0) > 0.5);
                int drop_sh = is_audio && (skin_var_double(sk, "EnableDropShadow", 0.0) > 0.5);
                double vis_ang = is_audio ? skin_var_double(sk, "Angle", 0.0) : 0.0;
                if (is_audio) {
                    double sens = skin_var_double(sk, "Sensitivity", 35.0);
                    double mult = skin_var_double(sk, "Multiplier", 40.0);
                    double gain = (sens / 35.0) * (mult / 40.0);
                    if (gain < 0.15) gain = 0.15;
                    if (gain > 3.0) gain = 3.0;
                    frac *= gain;
                    if (frac > 1.0) frac = 1.0;
                }
                if (draw) {
                    cairo_save(cr);
                    double rot = mt->angle + vis_ang;
                    if (fabs(rot) > 0.001) {
                        cairo_translate(cr, mx + bw * 0.5, my + bh * 0.5);
                        cairo_rotate(cr, rot);
                        cairo_translate(cr, -(mx + bw * 0.5), -(my + bh * 0.5));
                    }
                    if (mt->has_solid) {
                        cairo_set_source_rgba(cr, mt->solid_color.r, mt->solid_color.g,
                                              mt->solid_color.b, mt->solid_color.a);
                        round_rect(cr, mx, my, bw, bh, mt->corner_radius);
                        cairo_fill(cr);
                    }
                    int flip = mt->bar_flip ^ (inv_vis ? 1 : 0);
                    if (drop_sh) {
                        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.35);
                        if (mt->bar_vertical) {
                            double fh = bh * frac;
                            double fy = flip ? my : (my + bh - fh);
                            round_rect(cr, mx + 1.5, fy + 2.0, bw, fh, mt->corner_radius);
                        } else {
                            double fw = bw * frac;
                            double fx = flip ? (mx + bw - fw) : mx;
                            round_rect(cr, fx + 1.5, my + 2.0, fw, bh, mt->corner_radius);
                        }
                        cairo_fill(cr);
                    }
                    cairo_set_source_rgba(cr, mt->bar_color.r, mt->bar_color.g,
                                          mt->bar_color.b, mt->bar_color.a);
                    if (mt->bar_vertical) {
                        double fh = bh * frac;
                        double fy = flip ? my : (my + bh - fh);
                        round_rect(cr, mx, fy, bw, fh, mt->corner_radius);
                    } else {
                        double fw = bw * frac;
                        double fx = flip ? (mx + bw - fw) : mx;
                        round_rect(cr, fx, my, fw, bh, mt->corner_radius);
                    }
                    cairo_fill(cr);
                    cairo_restore(cr);
                }
                mw = bw; mh = bh;
                break;
            }
            case RM_T_ROUNDLINE: {
                double rw = mt->has_w ? mt->w : (mt->line_length * 2.0 + mt->line_width);
                double rh = mt->has_h ? mt->h : rw;
                double cx = mx + rw * 0.5;
                double cy = my + rh * 0.5;
                double rad = (mt->line_start + mt->line_length) * 0.5;
                double frac = measure_fraction(sk, mt);
                if (draw) {
                    // Subtle track ring
                    cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
                    cairo_set_line_width(cr, mt->line_width);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_arc(cr, cx, cy, rad, mt->start_angle, mt->start_angle + mt->rotation_angle);
                    cairo_stroke(cr);
                    // Active arc
                    cairo_set_source_rgba(cr, mt->line_color.r, mt->line_color.g,
                                          mt->line_color.b, mt->line_color.a);
                    cairo_arc(cr, cx, cy, rad, mt->start_angle,
                              mt->start_angle + mt->rotation_angle * frac);
                    cairo_stroke(cr);
                }
                mw = rw; mh = rh;
                break;
            }
            case RM_T_HISTOGRAM: {
                double hw = mt->has_w ? mt->w : 200.0;
                double hh = mt->has_h ? mt->h : 32.0;
                if (draw) {
                    if (mt->has_solid) {
                        cairo_set_source_rgba(cr, mt->solid_color.r, mt->solid_color.g,
                                              mt->solid_color.b, mt->solid_color.a);
                        round_rect(cr, mx, my, hw, hh, 4);
                        cairo_fill(cr);
                    }
                    if (mt->hist_count > 1) {
                        double step_x = hw / (double)(RM_HIST_LEN - 1);
                        cairo_new_path(cr);
                        int start = (mt->hist_head - mt->hist_count + RM_HIST_LEN) % RM_HIST_LEN;
                        double x0 = mx + (double)(RM_HIST_LEN - mt->hist_count) * step_x;
                        cairo_move_to(cr, x0, my + hh);
                        for (int k = 0; k < mt->hist_count; k++) {
                            double val = mt->hist[(start + k) % RM_HIST_LEN];
                            double px = x0 + (double)k * step_x;
                            double py = my + hh - val * (hh - 2.0);
                            cairo_line_to(cr, px, py);
                        }
                        cairo_line_to(cr, mx + hw, my + hh);
                        cairo_close_path(cr);
                        cairo_set_source_rgba(cr, mt->primary_color.r, mt->primary_color.g,
                                              mt->primary_color.b, mt->primary_color.a * 0.45);
                        cairo_fill(cr);
                    }
                }
                mw = hw; mh = hh;
                break;
            }
            case RM_T_IMAGE: {
                char resolved[RM_MAX_LONG] = "";
                if (mt->image_expr[0] == '[') {
                    char exp[RM_MAX_LONG];
                    rm_expand_measures(sk, mt->image_expr, exp, sizeof(exp));
                    if (exp[0] && strstr(exp, "..") == NULL)
                        rm_resolve_path(sk->skin_dir, exp, resolved, sizeof(resolved));
                } else {
                    copy_cstr(resolved, sizeof(resolved), mt->image_path);
                }
                if (resolved[0]) {
                    cairo_surface_t *img = load_image_surface(resolved);
                    if (img && cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) {
                        int iw = cairo_image_surface_get_width(img);
                        int ih = cairo_image_surface_get_height(img);
                        double dw = mt->has_w ? mt->w : (double)iw;
                        double dh = mt->has_h ? mt->h : (mt->has_w && iw > 0 ? ((double)ih * (dw / (double)iw)) : (double)ih);
                        if (draw && dw > 0 && dh > 0 && iw > 0 && ih > 0) {
                            cairo_save(cr);
                            cairo_translate(cr, mx + dw * 0.5, my + dh * 0.5);
                            double rot = mt->angle + (mt->image_rotate_deg * M_PI / 180.0);
                            if (fabs(rot) > 0.001) cairo_rotate(cr, rot);
                            double fx = (mt->image_flip & 1) ? -1.0 : 1.0;
                            double fy = (mt->image_flip & 2) ? -1.0 : 1.0;
                            cairo_scale(cr, (dw / (double)iw) * fx, (dh / (double)ih) * fy);
                            cairo_translate(cr, -iw * 0.5, -ih * 0.5);
                            if (mt->has_tint) {
                                cairo_set_source_rgba(cr, mt->image_tint.r, mt->image_tint.g,
                                                      mt->image_tint.b, mt->image_tint.a * mt->image_alpha);
                                cairo_mask_surface(cr, img, 0, 0);
                            } else {
                                cairo_set_source_surface(cr, img, 0, 0);
                                cairo_paint_with_alpha(cr, mt->image_alpha);
                                if (mt->greyscale) {
                                    cairo_set_operator(cr, CAIRO_OPERATOR_HSL_SATURATION);
                                    cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
                                    cairo_rectangle(cr, 0, 0, iw, ih);
                                    cairo_fill(cr);
                                    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
                                }
                            }
                            cairo_restore(cr);
                        }
                        mw = dw; mh = dh;
                    }
                    if (img) cairo_surface_destroy(img);
                }
                break;
            }
            case RM_T_LINE: {
                double lw = mt->has_w ? mt->w : 200.0;
                double lh = mt->has_h ? mt->h : 48.0;
                if (draw && mt->has_solid) {
                    cairo_set_source_rgba(cr, mt->solid_color.r, mt->solid_color.g,
                                          mt->solid_color.b, mt->solid_color.a);
                    round_rect(cr, mx, my, lw, lh, mt->corner_radius);
                    cairo_fill(cr);
                }
                if (draw && mt->hist_count > 1) {
                    double step_x = lw / (double)(RM_HIST_LEN - 1);
                    int start = (mt->hist_head - mt->hist_count + RM_HIST_LEN) % RM_HIST_LEN;
                    double x0 = mx + (double)(RM_HIST_LEN - mt->hist_count) * step_x;
                    for (int m_i = 0; m_i < mt->num_measures && m_i < 4; m_i++) {
                        cairo_new_path(cr);
                        for (int k = 0; k < mt->hist_count; k++) {
                            double val = mt->hist_multi[m_i][(start + k) % RM_HIST_LEN];
                            double px = x0 + (double)k * step_x;
                            double py = my + lh - val * (lh - 2.0) - 1.0;
                            if (k == 0) cairo_move_to(cr, px, py);
                            else cairo_line_to(cr, px, py);
                        }
                        RmColor lc = mt->line_colors[m_i];
                        cairo_set_source_rgba(cr, lc.r, lc.g, lc.b, lc.a);
                        cairo_set_line_width(cr, mt->line_width > 0 ? mt->line_width : 1.75);
                        cairo_stroke(cr);
                    }
                }
                mw = lw; mh = lh;
                break;
            }
            case RM_T_ROTATOR: {
                double rw = mt->has_w ? mt->w : 64.0;
                double rh = mt->has_h ? mt->h : 64.0;
                cairo_surface_t *img = load_image_surface(mt->image_path);
                if (img && cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) {
                    int iw = cairo_image_surface_get_width(img);
                    int ih = cairo_image_surface_get_height(img);
                    double frac = measure_fraction(sk, mt);
                    double ang = mt->rot_start_angle + mt->rot_angle * frac;
                    if (draw && iw > 0 && ih > 0) {
                        cairo_save(cr);
                        cairo_translate(cr, mx + rw * 0.5, my + rh * 0.5);
                        cairo_rotate(cr, ang);
                        cairo_translate(cr, -mt->offset_x, -mt->offset_y);
                        cairo_set_source_surface(cr, img, 0, 0);
                        cairo_paint_with_alpha(cr, mt->image_alpha);
                        cairo_restore(cr);
                    }
                }
                if (img) cairo_surface_destroy(img);
                mw = rw; mh = rh;
                break;
            }
            case RM_T_BUTTON: {
                cairo_surface_t *img = load_image_surface(mt->button_image_path[0] ? mt->button_image_path : mt->image_path);
                if (img && cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) {
                    int iw = cairo_image_surface_get_width(img);
                    int ih = cairo_image_surface_get_height(img);
                    int frame_w = iw / 3;
                    if (frame_w < 1) frame_w = iw;
                    double dw = mt->has_w ? mt->w : (double)frame_w;
                    double dh = mt->has_h ? mt->h : (double)ih;
                    int st = mt->hovered ? 1 : 0;
                    if (draw && frame_w > 0 && ih > 0) {
                        cairo_save(cr);
                        cairo_translate(cr, mx, my);
                        cairo_scale(cr, dw / (double)frame_w, dh / (double)ih);
                        cairo_rectangle(cr, 0, 0, frame_w, ih);
                        cairo_clip(cr);
                        cairo_set_source_surface(cr, img, -st * frame_w, 0);
                        cairo_paint_with_alpha(cr, mt->image_alpha);
                        cairo_restore(cr);
                    }
                    mw = dw; mh = dh;
                }
                if (img) cairo_surface_destroy(img);
                break;
            }
            default:
                break;
        }

        mt->last_x = mx;
        mt->last_y = my;
        mt->last_w = mw;
        mt->last_h = mh;
        if (mw > 0 && mh > 0) {
            double bx0 = (mt->kind == RM_T_SHAPE) ? mx : mx;
            if (mt->kind != RM_T_STRING) {
                if (bx0 < bmin_x) bmin_x = bx0;
                if (my < bmin_y) bmin_y = my;
                if (bx0 + mw > bmax_x) bmax_x = bx0 + mw;
                if (my + mh > bmax_y) bmax_y = my + mh;
                any_bounds = 1;
            }
        }
        if (mt->action_kind > 0 || mt->mouse_over_action[0] || mt->right_mouse_action[0] ||
            mt->left_down_action[0] || mt->left_drag_action[0] ||
            mt->scroll_up_action[0] || mt->scroll_down_action[0] || sk->num_context > 0) {
            double pad = (mt->action_kind == 7) ? 8.0 : 4.0;
            double nhx = w->box_x + (mx + sk->canvas_off_x - pad) * sc_x;
            double nhy = w->box_y + (my + sk->canvas_off_y - pad) * sc_y;
            double nhw = (mw + pad * 2.0) * sc_x;
            double nhh = (mh + pad * 2.0) * sc_y;
            if (fabs(nhx - mt->hit_x) > 1.0 || fabs(nhy - mt->hit_y) > 1.0 ||
                fabs(nhw - mt->hit_w) > 1.0 || fabs(nhh - mt->hit_h) > 1.0) {
                g_input_dirty = 1;
            }
            mt->hit_x = nhx;
            mt->hit_y = nhy;
            mt->hit_w = nhw;
            mt->hit_h = nhh;
        }
        prev_x = mx; prev_y = my; prev_w = mw; prev_h = mh;
        if (mx + mw > max_x) max_x = mx + mw;
        if (my + mh > max_y) max_y = my + mh;
    }

    if (draw) {
        if (sk->conky_lua_script[0] && sk->conky_lua_hook[0]) {
            if (!sk->conky_lua_ctx) {
                sk->conky_lua_ctx = conky_lua_create(sk->conky_lua_script, sk->conky_lua_hook);
            }
            if (sk->conky_lua_ctx) {
                cairo_save(cr);
                conky_lua_draw((ConkyLuaCtx *)sk->conky_lua_ctx, cr, sk->canvas_w, sk->canvas_h, &g_metrics);
                cairo_restore(cr);
            }
        }
        cairo_restore(cr);
    } else {
        if (any_bounds && bmax_x > bmin_x && bmax_y > bmin_y) {
            if (sk->conky_lua_script[0]) {
                bmax_x = fmax(bmax_x, bmin_x + sk->canvas_w);
                bmax_y = fmax(bmax_y, bmin_y + sk->canvas_h);
            }
            sk->canvas_off_x = -bmin_x;
            sk->canvas_off_y = -bmin_y;
            sk->canvas_w = bmax_x - bmin_x;
            sk->canvas_h = bmax_y - bmin_y;
            g_bbox_min_x = bmin_x;
            g_bbox_min_y = bmin_y;
            g_bbox_max_x = bmax_x;
            g_bbox_max_y = bmax_y;
        } else {
            sk->canvas_off_x = 0.0;
            sk->canvas_off_y = 0.0;
            sk->canvas_w = max_x;
            sk->canvas_h = max_y;
            g_bbox_min_x = 0.0;
            g_bbox_min_y = 0.0;
            g_bbox_max_x = max_x;
            g_bbox_max_y = max_y;
        }
    }
}

static void compute_widget_box(WidgetInst *w) {
    double sc_x = 1.0, sc_y = 1.0;
    widget_scales(w, &sc_x, &sc_y);
    double bw = w->skin.canvas_w * sc_x;
    double bh = w->skin.canvas_h * sc_y;
    double bx = (double)w->x;
    double by = (double)w->y;
    if (strcmp(w->anchor, "top_right") == 0) {
        bx = (double)g_win_w - bw - (double)w->x;
    } else if (strcmp(w->anchor, "bottom_left") == 0) {
        by = (double)g_win_h - bh - (double)w->y;
    } else if (strcmp(w->anchor, "bottom_right") == 0) {
        bx = (double)g_win_w - bw - (double)w->x;
        by = (double)g_win_h - bh - (double)w->y;
    } else if (strcmp(w->anchor, "center") == 0) {
        bx = ((double)g_win_w - bw) * 0.5 + (double)w->x;
        by = ((double)g_win_h - bh) * 0.5 + (double)w->y;
    }
    w->box_x = bx;
    w->box_y = by;
    w->box_w = bw;
    w->box_h = bh;
}

static void set_anchor_pos_from_topleft(WidgetInst *w, double tlx, double tly) {
    compute_widget_box(w);
    if (strcmp(w->anchor, "top_right") == 0) {
        w->x = (int)round((double)g_win_w - w->box_w - tlx);
        w->y = (int)round(tly);
    } else if (strcmp(w->anchor, "bottom_left") == 0) {
        w->x = (int)round(tlx);
        w->y = (int)round((double)g_win_h - w->box_h - tly);
    } else if (strcmp(w->anchor, "bottom_right") == 0) {
        w->x = (int)round((double)g_win_w - w->box_w - tlx);
        w->y = (int)round((double)g_win_h - w->box_h - tly);
    } else if (strcmp(w->anchor, "center") == 0) {
        w->x = (int)round(tlx - ((double)g_win_w - w->box_w) * 0.5);
        w->y = (int)round(tly - ((double)g_win_h - w->box_h) * 0.5);
    } else {
        w->x = (int)round(tlx);
        w->y = (int)round(tly);
    }
    compute_widget_box(w);
}

// ---------------------------------------------------------------------------
// Wayland SHM + Surface management
// ---------------------------------------------------------------------------
static void buf_release(void *data, struct wl_buffer *b) {
    (void)b;
    ShmBuf *sb = (ShmBuf *)data;
    sb->busy = 0;
}
static const struct wl_buffer_listener g_buf_l = { .release = buf_release };

static void free_shm(ShmBuf *sb) {
    if (sb->buf) { wl_buffer_destroy(sb->buf); sb->buf = NULL; }
    if (sb->ptr && sb->ptr != MAP_FAILED) { munmap(sb->ptr, sb->size); sb->ptr = NULL; }
    sb->size = 0; sb->w = 0; sb->h = 0; sb->busy = 0;
}

static ShmBuf *acquire_shm(int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    ShmBuf *sb = &g_shm_bufs[g_cur_slot];
    if (sb->busy) {
        sb = &g_shm_bufs[g_cur_slot ^ 1];
        if (sb->busy) return NULL;
        g_cur_slot ^= 1;
    }
    int stride = w * 4;
    size_t sz = (size_t)stride * (size_t)h;
    if (sb->ptr && sb->w == w && sb->h == h && sb->size == sz) return sb;
    free_shm(sb);
    int fd = memfd_create("purrallax-widgets", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)sz) < 0) { close(fd); return NULL; }
    uint8_t *ptr = (uint8_t *)mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) { close(fd); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)sz);
    sb->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_buffer_add_listener(sb->buf, &g_buf_l, sb);
    wl_shm_pool_destroy(pool);
    close(fd);
    sb->ptr = ptr; sb->size = sz; sb->w = w; sb->h = h; sb->busy = 0;
    return sb;
}

static void update_input_region(void) {
    if (!g_comp || !g_surf) return;
    struct wl_region *reg = wl_compositor_create_region(g_comp);
    if (!reg) return;
    char hits_buf[2048];
    size_t hits_len = 0;
    hits_buf[0] = '\0';
    if (!g_paused) {
        if ((g_edit_mode && g_drag_idx >= 0) || g_ctx_open || g_input_active || g_slider_w >= 0) {
            /* Hold full-surface input capture while actively dragging/resizing, sliding,
             * showing context menu, or editing inline InputText. */
            wl_region_add(reg, 0, 0, g_win_w, g_win_h);
        } else if (g_edit_mode) {
            for (int i = 0; i < g_num_widgets; i++) {
                WidgetInst *w = &g_widgets[i];
                if (!w->loaded || w->box_w <= 0 || w->box_h <= 0) continue;
                int32_t rx0 = (int32_t)floor(w->box_x) - 10;
                int32_t ry0 = (int32_t)floor(w->box_y) - 26;
                int32_t rx1 = (int32_t)ceil(w->box_x + w->box_w) + 18;
                int32_t ry1 = (int32_t)ceil(w->box_y + w->box_h) + 18;
                if (rx0 < 0) rx0 = 0;
                if (ry0 < 0) ry0 = 0;
                if (rx1 > g_win_w) rx1 = g_win_w;
                if (ry1 > g_win_h) ry1 = g_win_h;
                if (rx1 > rx0 && ry1 > ry0)
                    wl_region_add(reg, rx0, ry0, rx1 - rx0, ry1 - ry0);
            }
        } else {
            // Normal mode: empty input region everywhere EXCEPT interactive media buttons / seek bars
            // on widgets where the user turned off click-through (click_through == 0).
            for (int i = 0; i < g_num_widgets; i++) {
                WidgetInst *w = &g_widgets[i];
                if (!w->loaded || w->click_through) continue;
                for (int j = 0; j < w->skin.num_meters; j++) {
                    RmMeter *mt = &w->skin.meters[j];
                    if ((mt->action_kind > 0 || mt->left_down_action[0] || mt->left_drag_action[0] ||
                         mt->scroll_up_action[0] || mt->scroll_down_action[0] || mt->right_mouse_action[0] ||
                         w->skin.num_context > 0) && mt->hit_w > 0 && mt->hit_h > 0) {
                        int32_t hx = (int32_t)floor(mt->hit_x);
                        int32_t hy = (int32_t)floor(mt->hit_y);
                        int32_t hw = (int32_t)ceil(mt->hit_w);
                        int32_t hh = (int32_t)ceil(mt->hit_h);
                        wl_region_add(reg, hx, hy, hw, hh);
                        if (hits_len + 48 < sizeof(hits_buf)) {
                            hits_len += (size_t)snprintf(hits_buf + hits_len, sizeof(hits_buf) - hits_len,
                                                         "%d %d %d %d\n", hx, hy, hw, hh);
                        }
                    }
                }
            }
        }
    }
    if (g_hits_path[0] && strcmp(hits_buf, g_last_hits) != 0) {
        copy_cstr(g_last_hits, sizeof(g_last_hits), hits_buf);
        char htmp[320];
        snprintf(htmp, sizeof(htmp), "%s.tmp", g_hits_path);
        FILE *hf = fopen(htmp, "w");
        if (hf) { fputs(hits_buf, hf); fclose(hf); rename(htmp, g_hits_path); }
    }
    wl_surface_set_input_region(g_surf, reg);
    wl_region_destroy(reg);
    g_input_dirty = 0;
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)data; (void)time;
    wl_callback_destroy(cb);
    g_frame_pending = 0;
}
static const struct wl_callback_listener g_frame_l = { .done = frame_done };

static void render_frame(void) {
    if (!g_configured || !g_surf) return;
    if (g_frame_pending && (mono_ms() - g_frame_pending_since_ms) < 250) return;
    g_frame_pending = 0;
    ShmBuf *sb = acquire_shm(g_win_w, g_win_h);
    if (!sb) return;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        sb->ptr, CAIRO_FORMAT_ARGB32, g_win_w, g_win_h, g_win_w * 4);
    cairo_t *cr = cairo_create(cs);

    // Grayscale antialiasing prevents RGB subpixel color fringes on transparent surfaces
    cairo_font_options_t *fopts = cairo_font_options_create();
    cairo_font_options_set_antialias(fopts, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(cr, fopts);
    cairo_font_options_destroy(fopts);

    // Clear transparent
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    int any_fading = 0;
    int64_t frame_now_ms = mono_ms();
    if (!g_paused) {
        for (int i = 0; i < g_num_widgets; i++) {
            WidgetInst *w = &g_widgets[i];
            if (!w->loaded) continue;

            // Update smooth fade-in transition (easeOutCubic over 260ms)
            if (w->fade_start_ms > 0) {
                double t = (double)(frame_now_ms - w->fade_start_ms) / 260.0;
                if (t >= 1.0) {
                    w->fade_start_ms = 0;
                    w->fade_alpha = 1.0;
                } else {
                    if (t < 0.0) t = 0.0;
                    double u = 1.0 - t;
                    w->fade_alpha = 1.0 - u * u * u;
                    any_fading = 1;
                }
            } else if (w->fade_alpha <= 0.0) {
                w->fade_alpha = 1.0;
            }

            // Measure layout first
            layout_and_draw_skin(cr, w, 0);
            compute_widget_box(w);

            double sc_x = 1.0, sc_y = 1.0;
            widget_scales(w, &sc_x, &sc_y);
            double alpha = ((double)w->opacity_pct / 100.0) * w->fade_alpha;
            cairo_save(cr);
            cairo_translate(cr, w->box_x, w->box_y);
            cairo_scale(cr, sc_x, sc_y);
            if (alpha < 0.995) {
                /* Clip tightly to widget bounds so cairo_push_group allocates ~150 KiB instead of 8.3 MiB! */
                cairo_save(cr);
                cairo_rectangle(cr, -16.0, -16.0, w->skin.canvas_w + 32.0, w->skin.canvas_h + 32.0);
                cairo_clip(cr);
                cairo_push_group(cr);
                layout_and_draw_skin(cr, w, 1);
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, alpha);
                cairo_restore(cr);
            } else {
                layout_and_draw_skin(cr, w, 1);
            }
            cairo_restore(cr);

            if (g_edit_mode) {
                int sel = (g_selected_idx == i);
                int act = (g_drag_idx == i);
                cairo_save(cr);

                // 0. Translucent hit-area interior tint (matches Windows Edit Mode 1:1)
                if (sel)
                    cairo_set_source_rgba(cr, 0.32, 0.72, 1.0, act ? 0.18 : 0.13);
                else
                    cairo_set_source_rgba(cr, 0.56, 0.78, 1.0, act ? 0.14 : 0.08);
                round_rect(cr, w->box_x - 3, w->box_y - 3, w->box_w + 6, w->box_h + 6, 10);
                cairo_fill(cr);

                // 1. Solid coral border when selected for DEL; dashed blue otherwise
                if (sel) {
                    cairo_set_dash(cr, NULL, 0, 0);
                    cairo_set_line_width(cr, 2.0);
                    cairo_set_source_rgba(cr, 0.98, 0.42, 0.45, 0.96);
                } else {
                    const double dashes[] = { 5.0, 4.0 };
                    cairo_set_dash(cr, dashes, 2, 0.0);
                    cairo_set_line_width(cr, act ? 2.0 : 1.25);
                    cairo_set_source_rgba(cr, 0.56, 0.78, 1.0, act ? 0.95 : 0.75);
                }
                round_rect(cr, w->box_x - 3, w->box_y - 3, w->box_w + 6, w->box_h + 6, 10);
                cairo_stroke(cr);
                cairo_set_dash(cr, NULL, 0, 0);

                // 2. Unified top label pill: "<Title> · 100%" or "<Title> · 100% · DEL" when selected
                char lbl_buf[200];
                const char *base_lbl = w->skin.meta_name[0] ? w->skin.meta_name : w->id;
                int ix = w->scale_x_pct > 0 ? w->scale_x_pct : w->scale_pct;
                int iy = w->scale_y_pct > 0 ? w->scale_y_pct : w->scale_pct;
                if (ix == iy) {
                    snprintf(lbl_buf, sizeof(lbl_buf), "%s \xC2\xB7 %d%%%s", base_lbl, ix, sel ? " \xC2\xB7 DEL" : "");
                } else {
                    snprintf(lbl_buf, sizeof(lbl_buf), "%s \xC2\xB7 %d%%\xC3\x97%d%%%s", base_lbl, ix, iy, sel ? " \xC2\xB7 DEL" : "");
                }
                cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, 10.5);
                cairo_text_extents_t te;
                cairo_text_extents(cr, lbl_buf, &te);
                double pill_w = fmax(72.0, te.x_advance + 16.0);
                if (sel)
                    cairo_set_source_rgba(cr, 0.24, 0.08, 0.10, 0.94);
                else
                    cairo_set_source_rgba(cr, 0.08, 0.09, 0.12, 0.90);
                round_rect(cr, w->box_x - 2, w->box_y - 23, pill_w, 18, 5);
                cairo_fill(cr);
                cairo_set_source_rgba(cr, 0.92, 0.94, 0.98, 0.95);
                cairo_move_to(cr, w->box_x + 6, w->box_y - 10);
                cairo_show_text(cr, lbl_buf);

                // Right-edge width stretch grip (6x20)
                double rx = w->box_x + w->box_w + 0;
                double ry = w->box_y + w->box_h * 0.5 - 10;
                int r_act = (g_drag_idx == i && g_resize_mode == 2);
                cairo_set_source_rgba(cr, r_act ? 1.0 : 0.56, r_act ? 1.0 : 0.78, 1.0, r_act ? 1.0 : 0.88);
                round_rect(cr, rx, ry, 6, 20, 3);
                cairo_fill(cr);

                // Bottom-edge height stretch grip (20x6)
                double bx_h = w->box_x + w->box_w * 0.5 - 10;
                double by_h = w->box_y + w->box_h + 0;
                int b_act = (g_drag_idx == i && g_resize_mode == 3);
                cairo_set_source_rgba(cr, b_act ? 1.0 : 0.56, b_act ? 1.0 : 0.78, 1.0, b_act ? 1.0 : 0.88);
                round_rect(cr, bx_h, by_h, 20, 6, 3);
                cairo_fill(cr);

                // Bottom-right uniform resize grip handle (12x12)
                double hx = w->box_x + w->box_w - 4;
                double hy = w->box_y + w->box_h - 4;
                int c_act = (g_drag_idx == i && g_resize_mode == 1);
                cairo_set_source_rgba(cr, c_act ? 1.0 : 0.56, c_act ? 1.0 : 0.78, 1.0, 0.96);
                round_rect(cr, hx, hy, 12, 12, 3);
                cairo_fill(cr);
                cairo_restore(cr);
            }
        }
    }

    // Native Cairo right-click context menu overlay
    if (g_ctx_open && g_ctx_w >= 0 && g_ctx_w < g_num_widgets && g_widgets[g_ctx_w].skin.num_context > 0) {
        const RmSkin *cs_sk = &g_widgets[g_ctx_w].skin;
        double mw = 196.0, ih = 28.0, pad = 6.0;
        double mh = pad * 2.0 + (double)cs_sk->num_context * ih;
        double mx = g_ctx_x;
        double my = g_ctx_y;
        if (mx + mw > g_win_w - 8) mx = g_win_w - mw - 8;
        if (my + mh > g_win_h - 8) my = g_win_h - mh - 8;
        if (mx < 8) mx = 8;
        if (my < 8) my = 8;
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0.10, 0.105, 0.125, 0.96);
        round_rect(cr, mx, my, mw, mh, 8);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.14);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 12.0);
        for (int ci = 0; ci < cs_sk->num_context; ci++) {
            if (!cs_sk->context_titles[ci][0]) continue;
            double iy = my + pad + (double)ci * ih;
            if (g_ctx_hover == ci) {
                cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.10);
                round_rect(cr, mx + 4, iy, mw - 8, ih, 5);
                cairo_fill(cr);
            }
            cairo_set_source_rgba(cr, 0.93, 0.94, 0.96, 0.96);
            cairo_move_to(cr, mx + 12, iy + 18);
            cairo_show_text(cr, cs_sk->context_titles[ci]);
        }
        cairo_restore(cr);
    }

    // Native Cairo Plugin=InputText inline prompt overlay
    if (g_input_active && g_input_w >= 0 && g_input_w < g_num_widgets) {
        const WidgetInst *iw = &g_widgets[g_input_w];
        double bx = iw->box_x;
        double by = iw->box_y + iw->box_h + 8;
        double bw = fmax(220.0, iw->box_w);
        double bh = 36.0;
        if (bx + bw > g_win_w - 8) bx = g_win_w - bw - 8;
        if (by + bh > g_win_h - 8) by = iw->box_y - bh - 8;
        if (bx < 8) bx = 8;
        if (by < 8) by = 8;
        cairo_save(cr);
        cairo_set_source_rgba(cr, 0.10, 0.105, 0.125, 0.96);
        round_rect(cr, bx, by, bw, bh, 8);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.56, 0.78, 1.0, 0.75);
        cairo_set_line_width(cr, 1.25);
        cairo_stroke(cr);
        cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 13.0);
        char line[272];
        snprintf(line, sizeof(line), "%s|", g_input_buf);
        cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 0.98);
        cairo_move_to(cr, bx + 12, by + 23);
        cairo_show_text(cr, line);
        cairo_restore(cr);
    }

    cairo_surface_flush(cs);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    if (g_input_dirty) update_input_region();

    struct wl_callback *cb = wl_surface_frame(g_surf);
    wl_callback_add_listener(cb, &g_frame_l, NULL);
    g_frame_pending = 1;
    g_frame_pending_since_ms = mono_ms();

    sb->busy = 1;
    g_cur_slot ^= 1;
    wl_surface_attach(g_surf, sb->buf, 0, 0);
    wl_surface_damage_buffer(g_surf, 0, 0, g_win_w, g_win_h);
    wl_surface_commit(g_surf);
    g_dirty = any_fading ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Wayland listeners
// ---------------------------------------------------------------------------
static void layer_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    (void)d;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    if (w > 0) g_win_w = (int)w;
    if (h > 0) g_win_h = (int)h;
    g_configured = 1;
    g_dirty = 1;
    g_input_dirty = 1;
}
static void layer_closed(void *d, struct zwlr_layer_surface_v1 *ls) { (void)d; (void)ls; g_stop = 1; }
static const struct zwlr_layer_surface_v1_listener g_layer_l = {
    .configure = layer_configure, .closed = layer_closed,
};

static void xdg_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(xs, serial);
    g_configured = 1;
    g_dirty = 1;
    g_input_dirty = 1;
}
static const struct xdg_surface_listener g_xdg_l = { .configure = xdg_configure };

static void top_configure(void *d, struct xdg_toplevel *xt, int32_t w, int32_t h, struct wl_array *st) {
    (void)d; (void)xt; (void)st;
    if (w > 0 && h > 0) {
        g_win_w = w;
        g_win_h = h;
        g_dirty = 1;
        g_input_dirty = 1;
    }
}
static void top_close(void *d, struct xdg_toplevel *xt) { (void)d; (void)xt; g_stop = 1; }
static void top_bounds(void *d, struct xdg_toplevel *xt, int32_t w, int32_t h) { (void)d; (void)xt; (void)w; (void)h; }
static void top_caps(void *d, struct xdg_toplevel *xt, struct wl_array *c) { (void)d; (void)xt; (void)c; }
static const struct xdg_toplevel_listener g_top_l = {
    .configure = top_configure, .close = top_close,
    .configure_bounds = top_bounds, .wm_capabilities = top_caps,
};

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t serial) {
    (void)d;
    xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener g_wm_l = { .ping = wm_ping };

static void set_cursor_shape(const char *const *names, int count) {
    if (!g_ptr || !g_shm || !g_comp || g_ptr_enter_serial == 0) return;
    if (!g_cursor_theme) g_cursor_theme = wl_cursor_theme_load(NULL, 24, g_shm);
    if (!g_cursor_theme) return;
    if (!g_cursor_surf) g_cursor_surf = wl_compositor_create_surface(g_comp);
    if (!g_cursor_surf) return;
    struct wl_cursor *cur = NULL;
    const char *picked = NULL;
    for (int i = 0; i < count; i++) {
        cur = wl_cursor_theme_get_cursor(g_cursor_theme, names[i]);
        if (cur && cur->image_count > 0) { picked = names[i]; break; }
    }
    if (!cur || !picked) return;
    if (g_cur_cursor && strcmp(g_cur_cursor, picked) == 0) return;
    struct wl_cursor_image *img = cur->images[0];
    struct wl_buffer *buf = wl_cursor_image_get_buffer(img);
    if (!buf) return;
    wl_pointer_set_cursor(g_ptr, g_ptr_enter_serial, g_cursor_surf, (int32_t)img->hotspot_x, (int32_t)img->hotspot_y);
    wl_surface_attach(g_cursor_surf, buf, 0, 0);
    wl_surface_damage_buffer(g_cursor_surf, 0, 0, (int32_t)img->width, (int32_t)img->height);
    wl_surface_commit(g_cursor_surf);
    g_cur_cursor = picked;
}

static void update_hover_cursor(void) {
    static const char *CUR_DEF[]   = { "default", "left_ptr" };
    static const char *CUR_PTR[]   = { "pointer", "hand2", "left_ptr" };
    static const char *CUR_MOVE[]  = { "grab", "fleur", "move", "all-scroll", "left_ptr" };
    static const char *CUR_GRAB[]  = { "grabbing", "fleur", "move", "left_ptr" };
    static const char *CUR_EW[]    = { "ew-resize", "e-resize", "right_side", "size_hor", "left_ptr" };
    static const char *CUR_NS[]    = { "ns-resize", "s-resize", "bottom_side", "size_ver", "left_ptr" };
    static const char *CUR_NWSE[]  = { "nwse-resize", "se-resize", "bottom_right_corner", "size_fdiag", "left_ptr" };

    if (g_edit_mode) {
        if (g_drag_idx >= 0) {
            if (g_resize_mode == 1) set_cursor_shape(CUR_NWSE, 5);
            else if (g_resize_mode == 2) set_cursor_shape(CUR_EW, 5);
            else if (g_resize_mode == 3) set_cursor_shape(CUR_NS, 5);
            else set_cursor_shape(CUR_GRAB, 5);
            return;
        }
        for (int i = g_num_widgets - 1; i >= 0; i--) {
            WidgetInst *w = &g_widgets[i];
            if (!w->loaded) continue;
            double hx = w->box_x + w->box_w - 8, hy = w->box_y + w->box_h - 8;
            double rx = w->box_x + w->box_w - 6, ry = w->box_y + w->box_h * 0.5 - 16;
            double bx_h = w->box_x + w->box_w * 0.5 - 16, by_h = w->box_y + w->box_h - 6;
            if (g_ptr_x >= hx && g_ptr_x <= hx + 22 && g_ptr_y >= hy && g_ptr_y <= hy + 22) {
                set_cursor_shape(CUR_NWSE, 5); return;
            }
            if (g_ptr_x >= rx && g_ptr_x <= rx + 18 && g_ptr_y >= ry && g_ptr_y <= ry + 32) {
                set_cursor_shape(CUR_EW, 5); return;
            }
            if (g_ptr_x >= bx_h && g_ptr_x <= bx_h + 32 && g_ptr_y >= by_h && g_ptr_y <= by_h + 18) {
                set_cursor_shape(CUR_NS, 5); return;
            }
            if (g_ptr_x >= w->box_x - 6 && g_ptr_x <= w->box_x + w->box_w + 6 &&
                g_ptr_y >= w->box_y - 24 && g_ptr_y <= w->box_y + w->box_h + 6) {
                set_cursor_shape(CUR_MOVE, 5); return;
            }
        }
        set_cursor_shape(CUR_DEF, 2);
        return;
    }

    for (int i = g_num_widgets - 1; i >= 0; i--) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded || w->click_through) continue;
        for (int j = w->skin.num_meters - 1; j >= 0; j--) {
            RmMeter *mt = &w->skin.meters[j];
            if (mt->hit_w <= 0 || mt->hit_h <= 0) continue;
            if (mt->kind != RM_T_BUTTON && !mt->mouse_action[0] && !mt->mouse_over_action[0]) continue;
            if (g_ptr_x >= mt->hit_x && g_ptr_x <= mt->hit_x + mt->hit_w &&
                g_ptr_y >= mt->hit_y && g_ptr_y <= mt->hit_y + mt->hit_h) {
                set_cursor_shape(CUR_PTR, 3); return;
            }
        }
    }
    set_cursor_shape(CUR_DEF, 2);
}

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)sf;
    g_ptr_enter_serial = s;
    g_cur_cursor = NULL;
    g_ptr_x = wl_fixed_to_double(x);
    g_ptr_y = wl_fixed_to_double(y);
    update_hover_cursor();
}
static void commit_input_region_now(void) {
    if (!g_comp || !g_surf) return;
    update_input_region();
    wl_surface_commit(g_surf);
    if (g_wl) wl_display_flush(g_wl);
}

static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)p; (void)s; (void)sf;
    g_cur_cursor = NULL;
    if (g_drag_idx >= 0) {
        g_drag_idx = -1;
        g_resize_mode = 0;
        save_conf();
        g_dirty = 1;
        g_input_dirty = 1;
    }
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    g_ptr_x = wl_fixed_to_double(x);
    g_ptr_y = wl_fixed_to_double(y);
    update_hover_cursor();
    if (g_edit_mode && g_drag_idx >= 0 && g_drag_idx < g_num_widgets) {
        WidgetInst *w = &g_widgets[g_drag_idx];
        if (g_resize_mode != 0) {
            double base_w = fmax(24.0, w->skin.canvas_w);
            double base_h = fmax(24.0, w->skin.canvas_h);
            double dx = g_ptr_x - g_resize_start_x;
            double dy = g_ptr_y - g_resize_start_y;
            if (g_resize_mode == 2) {
                // Right edge: stretch width only
                int nx_pct = clamp_scale_pct((int)round((double)g_resize_start_sx + (dx / base_w) * 100.0));
                w->scale_x_pct = nx_pct;
            } else if (g_resize_mode == 3) {
                // Bottom edge: stretch height only
                int ny_pct = clamp_scale_pct((int)round((double)g_resize_start_sy + (dy / base_h) * 100.0));
                w->scale_y_pct = ny_pct;
            } else {
                // Bottom-right corner: uniform scale preserving current aspect ratio
                double start_bw = base_w * ((double)g_resize_start_sx / 100.0);
                double start_bh = base_h * ((double)g_resize_start_sy / 100.0);
                double rx = (start_bw + dx) / fmax(1.0, start_bw);
                double ry = (start_bh + dy) / fmax(1.0, start_bh);
                double ratio = (fabs(rx - 1.0) >= fabs(ry - 1.0)) ? rx : ry;
                if (ratio < 0.1) ratio = 0.1;
                double max_r = fmin(400.0 / fmax(1.0, (double)g_resize_start_sx),
                                    400.0 / fmax(1.0, (double)g_resize_start_sy));
                double min_r = fmax(50.0 / fmax(1.0, (double)g_resize_start_sx),
                                    50.0 / fmax(1.0, (double)g_resize_start_sy));
                if (ratio > max_r) ratio = max_r;
                if (ratio < min_r) ratio = min_r;
                w->scale_x_pct = clamp_scale_pct((int)round((double)g_resize_start_sx * ratio));
                w->scale_y_pct = clamp_scale_pct((int)round((double)g_resize_start_sy * ratio));
            }
            w->scale_pct = clamp_scale_pct((w->scale_x_pct + w->scale_y_pct) / 2);
            // Keep top-left screen position pinned regardless of anchor
            set_anchor_pos_from_topleft(w, g_resize_pin_x, g_resize_pin_y);
            g_dirty = 1;
            g_input_dirty = 1;
            return;
        }
        double nx = g_ptr_x - g_drag_off_x;
        double ny = g_ptr_y - g_drag_off_y;
        // Snap to 16px grid unless Alt is held (matches Windows Edit Mode 1:1)
        if (!g_kbd_alt) {
            nx = round(nx / SNAP_GRID) * SNAP_GRID;
            ny = round(ny / SNAP_GRID) * SNAP_GRID;
        }
        set_anchor_pos_from_topleft(w, nx, ny);
        g_dirty = 1;
        g_input_dirty = 1;
    } else if (g_ctx_open && g_ctx_w >= 0 && g_ctx_w < g_num_widgets) {
        const RmSkin *cs_sk = &g_widgets[g_ctx_w].skin;
        double mw = 196.0, ih = 28.0, pad = 6.0;
        double mh = pad * 2.0 + (double)cs_sk->num_context * ih;
        double mx = g_ctx_x, my = g_ctx_y;
        if (mx + mw > g_win_w - 8) mx = g_win_w - mw - 8;
        if (my + mh > g_win_h - 8) my = g_win_h - mh - 8;
        if (mx < 8) mx = 8;
        if (my < 8) my = 8;
        int nh = -1;
        if (g_ptr_x >= mx && g_ptr_x <= mx + mw && g_ptr_y >= my + pad && g_ptr_y <= my + mh - pad)
            nh = (int)((g_ptr_y - (my + pad)) / ih);
        if (nh != g_ctx_hover) { g_ctx_hover = nh; g_dirty = 1; }
    } else if (!g_edit_mode && g_slider_w >= 0 && g_slider_w < g_num_widgets) {
        WidgetInst *w = &g_widgets[g_slider_w];
        if (g_slider_mt >= 0 && g_slider_mt < w->skin.num_meters) {
            RmMeter *mt = &w->skin.meters[g_slider_mt];
            if (mt->left_drag_action[0] && mt->hit_w > 1.0) {
                double rx = g_ptr_x - mt->hit_x;
                double ry = g_ptr_y - mt->hit_y;
                double px = (rx / mt->hit_w) * 100.0;
                double py = (mt->hit_h > 1.0) ? ((ry / mt->hit_h) * 100.0) : 0.0;
                if (px < 0.0) px = 0.0;
                if (px > 100.0) px = 100.0;
                if (py < 0.0) py = 0.0;
                if (py > 100.0) py = 100.0;
                char act[RM_MAX_STR], tmp[RM_MAX_STR];
                copy_cstr(act, sizeof(act), mt->left_drag_action);
                const char *toks[4] = { "$MouseX:%$", "$MouseY:%$", "$MouseX$", "$MouseY$" };
                double vals[4] = { px, py, rx, ry };
                for (int ti = 0; ti < 4; ti++) {
                    char *hit;
                    while ((hit = strcasestr(act, toks[ti])) != NULL) {
                        size_t pre = (size_t)(hit - act);
                        snprintf(tmp, sizeof(tmp), "%.*s%.2f%s", (int)pre, act, vals[ti], hit + strlen(toks[ti]));
                        copy_cstr(act, sizeof(act), tmp);
                    }
                }
                execute_rm_action(w, act);
                g_dirty = 1;
            }
        }
    } else if (!g_edit_mode) {
        // Track hover state for RM_T_BUTTON sprites and MouseOverAction / MouseLeaveAction
        for (int i = 0; i < g_num_widgets; i++) {
            WidgetInst *w = &g_widgets[i];
            if (!w->loaded || w->click_through) continue;
            for (int j = 0; j < w->skin.num_meters; j++) {
                RmMeter *mt = &w->skin.meters[j];
                if (mt->kind != RM_T_BUTTON && !mt->mouse_over_action[0] && !mt->mouse_leave_action[0]) continue;
                int inside = (mt->hit_w > 0 && mt->hit_h > 0 &&
                              g_ptr_x >= mt->hit_x && g_ptr_x <= mt->hit_x + mt->hit_w &&
                              g_ptr_y >= mt->hit_y && g_ptr_y <= mt->hit_y + mt->hit_h);
                if (inside && !mt->hovered) {
                    mt->hovered = 1;
                    if (mt->mouse_over_action[0]) execute_rm_action(w, mt->mouse_over_action);
                    g_dirty = 1;
                } else if (!inside && mt->hovered) {
                    mt->hovered = 0;
                    if (mt->mouse_leave_action[0]) execute_rm_action(w, mt->mouse_leave_action);
                    g_dirty = 1;
                }
            }
        }
    }
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t btn, uint32_t state) {
    (void)d; (void)p; (void)s; (void)t;
    if (btn != BTN_LEFT && btn != BTN_RIGHT) return;

    // Normal mode: context menu, drag sliders, clickable widget buttons / seek bars / bangs / URLs
    if (!g_edit_mode) {
        if (g_ctx_open && g_ctx_w >= 0 && g_ctx_w < g_num_widgets && state == WL_POINTER_BUTTON_STATE_PRESSED) {
            WidgetInst *cw = &g_widgets[g_ctx_w];
            const RmSkin *cs_sk = &cw->skin;
            double mw = 196.0, ih = 28.0, pad = 6.0;
            double mh = pad * 2.0 + (double)cs_sk->num_context * ih;
            double mx = g_ctx_x, my = g_ctx_y;
            if (mx + mw > g_win_w - 8) mx = g_win_w - mw - 8;
            if (my + mh > g_win_h - 8) my = g_win_h - mh - 8;
            if (mx < 8) mx = 8;
            if (my < 8) my = 8;
            int idx = -1;
            if (g_ptr_x >= mx && g_ptr_x <= mx + mw && g_ptr_y >= my + pad && g_ptr_y <= my + mh - pad)
                idx = (int)((g_ptr_y - (my + pad)) / ih);
            g_ctx_open = 0;
            g_ctx_hover = -1;
            g_dirty = 1;
            commit_input_region_now();
            if (idx >= 0 && idx < cs_sk->num_context && cs_sk->context_actions[idx][0])
                execute_rm_action(cw, cs_sk->context_actions[idx]);
            return;
        }
        if (state == WL_POINTER_BUTTON_STATE_RELEASED && g_slider_w >= 0) {
            WidgetInst *sw = &g_widgets[g_slider_w];
            int smt = g_slider_mt;
            g_slider_w = -1;
            g_slider_mt = -1;
            commit_input_region_now();
            if (smt >= 0 && smt < sw->skin.num_meters && sw->skin.meters[smt].mouse_action[0])
                execute_rm_action(sw, sw->skin.meters[smt].mouse_action);
            return;
        }
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
            for (int i = g_num_widgets - 1; i >= 0; i--) {
                WidgetInst *w = &g_widgets[i];
                if (!w->loaded || w->click_through) continue;
                for (int j = w->skin.num_meters - 1; j >= 0; j--) {
                    RmMeter *mt = &w->skin.meters[j];
                    int hit = (g_ptr_x >= mt->hit_x && g_ptr_x <= mt->hit_x + mt->hit_w &&
                               g_ptr_y >= mt->hit_y && g_ptr_y <= mt->hit_y + mt->hit_h);
                    if (!hit) continue;
                    if (btn == BTN_RIGHT) {
                        if (mt->right_mouse_action[0]) {
                            execute_rm_action(w, mt->right_mouse_action);
                            return;
                        }
                        if (w->skin.num_context > 0) {
                            g_ctx_open = 1;
                            g_ctx_w = i;
                            g_ctx_x = g_ptr_x;
                            g_ctx_y = g_ptr_y;
                            g_ctx_hover = -1;
                            g_dirty = 1;
                            commit_input_region_now();
                            return;
                        }
                        continue;
                    }
                    if (btn == BTN_LEFT && mt->left_drag_action[0]) {
                        g_slider_w = i;
                        g_slider_mt = j;
                        if (mt->left_down_action[0]) execute_rm_action(w, mt->left_down_action);
                        commit_input_region_now();
                        return;
                    }
                    if (btn == BTN_LEFT && mt->left_down_action[0] && !mt->mouse_action[0]) {
                        execute_rm_action(w, mt->left_down_action);
                        return;
                    }
                    if (btn == BTN_LEFT && mt->action_kind > 0) {
                        if (mt->action_kind >= 1 && mt->action_kind <= 7) {
                            double frac = 0.0;
                            if (mt->action_kind == 7) {
                                /* Subtract the 8px hitbox padding so 0%/50%/100% map to the exact bar */
                                double sc_x = 1.0, sc_y = 1.0;
                                widget_scales(w, &sc_x, &sc_y);
                                double pad = 8.0 * sc_x;
                                double bw = fmax(1.0, mt->hit_w - pad * 2.0);
                                frac = (g_ptr_x - (mt->hit_x + pad)) / bw;
                            } else if (mt->hit_w > 1.0) {
                                frac = (g_ptr_x - mt->hit_x) / mt->hit_w;
                            }
                            mpris_action(mt->action_kind, frac);
                        } else {
                            execute_rm_action(w, mt->mouse_action);
                        }
                        return;
                    }
                }
            }
        }
        return;
    }
    if (btn != BTN_LEFT) return;

    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        for (int i = g_num_widgets - 1; i >= 0; i--) {
            WidgetInst *w = &g_widgets[i];
            if (!w->loaded) continue;
            // 1. Bottom-right uniform resize handle
            double hx = w->box_x + w->box_w - 8;
            double hy = w->box_y + w->box_h - 8;
            // 2. Right-edge width stretch handle
            double rx = w->box_x + w->box_w - 6;
            double ry = w->box_y + w->box_h * 0.5 - 16;
            // 3. Bottom-edge height stretch handle
            double bx_h = w->box_x + w->box_w * 0.5 - 16;
            double by_h = w->box_y + w->box_h - 6;
            int mode = -1;
            if (g_ptr_x >= hx && g_ptr_x <= hx + 22 && g_ptr_y >= hy && g_ptr_y <= hy + 22) {
                mode = 1;
            } else if (g_ptr_x >= rx && g_ptr_x <= rx + 18 && g_ptr_y >= ry && g_ptr_y <= ry + 32) {
                mode = 2;
            } else if (g_ptr_x >= bx_h && g_ptr_x <= bx_h + 32 && g_ptr_y >= by_h && g_ptr_y <= by_h + 18) {
                mode = 3;
            } else if (g_ptr_x >= w->box_x - 6 && g_ptr_x <= w->box_x + w->box_w + 6 &&
                       g_ptr_y >= w->box_y - 24 && g_ptr_y <= w->box_y + w->box_h + 6) {
                mode = 0;
            }
            if (mode >= 0) {
                g_selected_idx = i;
                g_drag_idx = i;
                g_resize_mode = mode;
                if (mode > 0) {
                    g_resize_start_x = g_ptr_x;
                    g_resize_start_y = g_ptr_y;
                    g_resize_pin_x = w->box_x;
                    g_resize_pin_y = w->box_y;
                    g_resize_start_sx = w->scale_x_pct > 0 ? w->scale_x_pct : w->scale_pct;
                    g_resize_start_sy = w->scale_y_pct > 0 ? w->scale_y_pct : w->scale_pct;
                } else {
                    g_drag_off_x = g_ptr_x - w->box_x;
                    g_drag_off_y = g_ptr_y - w->box_y;
                }
                g_dirty = 1;
                commit_input_region_now();
                update_hover_cursor();
                break;
            }
        }
    } else if (g_drag_idx >= 0) {
        g_drag_idx = -1;
        g_resize_mode = 0;
        save_conf();
        g_dirty = 1;
        commit_input_region_now();
        update_hover_cursor();
    }
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t;
    if (a != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    double dv = wl_fixed_to_double(v);
    if (!g_edit_mode) {
        int up = (dv < 0);
        for (int i = g_num_widgets - 1; i >= 0; i--) {
            WidgetInst *w = &g_widgets[i];
            if (!w->loaded || w->click_through) continue;
            for (int j = w->skin.num_meters - 1; j >= 0; j--) {
                RmMeter *mt = &w->skin.meters[j];
                if (g_ptr_x >= mt->hit_x && g_ptr_x <= mt->hit_x + mt->hit_w &&
                    g_ptr_y >= mt->hit_y && g_ptr_y <= mt->hit_y + mt->hit_h) {
                    const char *act = up ? mt->scroll_up_action : mt->scroll_down_action;
                    if (!act[0]) act = up ? w->skin.scroll_up_action : w->skin.scroll_down_action;
                    if (act[0]) { execute_rm_action(w, act); return; }
                }
            }
            if (g_ptr_x >= w->box_x && g_ptr_x <= w->box_x + w->box_w &&
                g_ptr_y >= w->box_y && g_ptr_y <= w->box_y + w->box_h) {
                const char *act = up ? w->skin.scroll_up_action : w->skin.scroll_down_action;
                if (act[0]) { execute_rm_action(w, act); return; }
            }
        }
        return;
    }
    int step = dv < 0 ? 5 : -5;
    for (int i = g_num_widgets - 1; i >= 0; i--) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        if (g_ptr_x >= w->box_x - 6 && g_ptr_x <= w->box_x + w->box_w + 6 &&
            g_ptr_y >= w->box_y - 24 && g_ptr_y <= w->box_y + w->box_h + 6) {
            double pin_x = w->box_x;
            double pin_y = w->box_y;
            int cur_x = w->scale_x_pct > 0 ? w->scale_x_pct : w->scale_pct;
            int cur_y = w->scale_y_pct > 0 ? w->scale_y_pct : w->scale_pct;
            w->scale_x_pct = clamp_scale_pct(cur_x + step);
            w->scale_y_pct = clamp_scale_pct(cur_y + step);
            w->scale_pct = clamp_scale_pct((w->scale_x_pct + w->scale_y_pct) / 2);
            set_anchor_pos_from_topleft(w, pin_x, pin_y);
            save_conf();
            g_dirty = 1;
            g_input_dirty = 1;
            break;
        }
    }
}
static const struct wl_pointer_listener g_ptr_l = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion,
    .button = ptr_button, .axis = ptr_axis,
};

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)d; (void)k; (void)fmt; (void)sz;
    if (fd >= 0) close(fd);
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) {
    (void)d; (void)k; (void)s; (void)sf; (void)keys;
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)k; (void)s; (void)sf;
}
static char evdev_to_ascii(uint32_t key, int shift) {
    static const char *num_lo = "1234567890-=";
    static const char *num_hi = "!@#$%^&*()_+";
    if (key >= KEY_1 && key <= KEY_EQUAL) return (shift ? num_hi : num_lo)[key - KEY_1];
    static const char *q_lo = "qwertyuiop[]";
    static const char *q_hi = "QWERTYUIOP{}";
    if (key >= KEY_Q && key <= KEY_RIGHTBRACE) return (shift ? q_hi : q_lo)[key - KEY_Q];
    static const char *a_lo = "asdfghjkl;'`";
    static const char *a_hi = "ASDFGHJKL:\"~";
    if (key >= KEY_A && key <= KEY_GRAVE) return (shift ? a_hi : a_lo)[key - KEY_A];
    static const char *z_lo = "zxcvbnm,./";
    static const char *z_hi = "ZXCVBNM<>?";
    if (key >= KEY_Z && key <= KEY_SLASH) return (shift ? z_hi : z_lo)[key - KEY_Z];
    if (key == KEY_SPACE) return ' ';
    if (key == KEY_BACKSLASH) return shift ? '|' : '\\';
    return 0;
}

static void kbd_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)s; (void)t;
    if (key == KEY_LEFTSHIFT || key == KEY_RIGHTSHIFT) {
        g_kbd_shift = (state == WL_KEYBOARD_KEY_STATE_PRESSED);
        return;
    }
    if (key == KEY_LEFTALT || key == KEY_RIGHTALT) {
        g_kbd_alt = (state == WL_KEYBOARD_KEY_STATE_PRESSED);
        return;
    }
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    if (g_input_active) {
        if (key == KEY_ESC) {
            g_input_active = 0; g_dirty = 1; commit_input_region_now();
        } else if (key == KEY_ENTER || key == KEY_KPENTER) {
            int wi = g_input_w, mi = g_input_ms;
            g_input_active = 0; g_dirty = 1; commit_input_region_now();
            if (wi >= 0 && wi < g_num_widgets && mi >= 0 && mi < g_widgets[wi].skin.num_measures) {
                WidgetInst *w = &g_widgets[wi];
                const char *cmd = w->skin.measures[mi].input_command;
                if (cmd[0]) {
                    char act[RM_MAX_STR], tmp[RM_MAX_STR];
                    copy_cstr(act, sizeof(act), cmd);
                    char *hit;
                    while ((hit = strcasestr(act, "$UserInput$")) != NULL) {
                        size_t pre = (size_t)(hit - act);
                        snprintf(tmp, sizeof(tmp), "%.*s%s%s", (int)pre, act, g_input_buf, hit + 11);
                        copy_cstr(act, sizeof(act), tmp);
                    }
                    execute_rm_action(w, act);
                }
            }
        } else if (key == KEY_BACKSPACE) {
            size_t len = strlen(g_input_buf);
            if (len > 0) { g_input_buf[len - 1] = '\0'; g_dirty = 1; }
        } else {
            char ch = evdev_to_ascii(key, g_kbd_shift);
            size_t len = strlen(g_input_buf);
            if (ch && len + 1 < sizeof(g_input_buf)) {
                g_input_buf[len] = ch; g_input_buf[len + 1] = '\0'; g_dirty = 1;
            }
        }
        return;
    }
    if (g_ctx_open && key == KEY_ESC) {
        g_ctx_open = 0; g_ctx_hover = -1; g_dirty = 1; commit_input_region_now();
        return;
    }
    if (!g_edit_mode) return;
    if (key == KEY_DELETE && g_selected_idx >= 0 && g_selected_idx < g_num_widgets) {
        WidgetInst *w = &g_widgets[g_selected_idx];
        w->enabled = 0;
        w->loaded = 0;
        free_skin_lua(&w->skin);
        g_selected_idx = -1;
        g_drag_idx = -1;
        g_resize_mode = 0;
        save_conf();
        sync_audio_collector();
        g_dirty = 1;
        commit_input_region_now();
    } else if (key == KEY_ESC && g_selected_idx >= 0) {
        g_selected_idx = -1;
        g_dirty = 1;
    }
}
static void kbd_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    (void)d; (void)k; (void)s; (void)dep; (void)lat; (void)lock; (void)grp;
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {
    (void)d; (void)k; (void)rate; (void)delay;
}
static const struct wl_keyboard_listener g_kbd_l = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_mods, .repeat_info = kbd_repeat,
};

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_ptr) {
        g_ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_ptr, &g_ptr_l, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_ptr) {
        wl_pointer_destroy(g_ptr);
        g_ptr = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_kbd) {
        g_kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g_kbd, &g_kbd_l, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_kbd) {
        wl_keyboard_destroy(g_kbd);
        g_kbd = NULL;
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener g_seat_l = { .capabilities = seat_caps, .name = seat_name };

static void out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                     int32_t sp, const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)mk; (void)md; (void)tr;
}
static void out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)r;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0) {
        g_win_w = w;
        g_win_h = h;
    }
}
static void out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static const struct wl_output_listener g_out_l = {
    .geometry = out_geom, .mode = out_mode, .done = out_done, .scale = out_scale,
};

static void reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        g_comp = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        g_shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        g_seat = (struct wl_seat *)wl_registry_bind(reg, name, &wl_seat_interface, ver < 4 ? ver : 4);
        wl_seat_add_listener(g_seat, &g_seat_l, NULL);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !g_output) {
        g_output = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, ver < 2 ? ver : 2);
        wl_output_add_listener(g_output, &g_out_l, NULL);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        g_layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(
            reg, name, &zwlr_layer_shell_v1_interface, ver < 2 ? ver : 2);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        g_xdg_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, ver < 2 ? ver : 2);
        xdg_wm_base_add_listener(g_xdg_base, &g_wm_l, NULL);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener g_reg_l = { .global = reg_global, .global_remove = reg_remove };

// ---------------------------------------------------------------------------
// IPC control socket
// ---------------------------------------------------------------------------
static int start_ipc(void) {
    unlink(g_ipc_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(g_ipc_path) >= sizeof(addr.sun_path)) { close(fd); return -1; }
    strcpy(addr.sun_path, g_ipc_path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 4) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void handle_ipc(void) {
    for (;;) {
        int cfd = accept4(g_ipc_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) break;
        char buf[256];
        ssize_t n = read(cfd, buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
            char reply[256] = "ok\n";
            if (strcmp(buf, "reload") == 0) {
                load_conf();
                malloc_trim(0);
            } else if (strcmp(buf, "edit on") == 0 || strcmp(buf, "edit 1") == 0) {
                g_edit_mode = 1;
                g_paused = 0;
                g_drag_idx = -1;
                g_resize_mode = 0;
                g_dirty = 1;
                g_input_dirty = 1;
                save_conf();
            } else if (strcmp(buf, "edit off") == 0 || strcmp(buf, "edit 0") == 0) {
                g_edit_mode = 0;
                g_drag_idx = -1;
                g_selected_idx = -1;
                g_resize_mode = 0;
                g_dirty = 1;
                g_input_dirty = 1;
                save_conf();
            } else if (strcmp(buf, "pause on") == 0 || strcmp(buf, "pause 1") == 0) {
                /* Never hide widgets while Edit Mode is active so handles remain draggable.
                 * Keep SHM buffer allocated so exiting fullscreen resumes in <2ms! */
                if (!g_paused && !g_edit_mode) {
                    g_paused = 1;
                    g_frame_pending = 0;
                    g_dirty = 1;
                    g_input_dirty = 1;
                }
            } else if (strcmp(buf, "pause off") == 0 || strcmp(buf, "pause 0") == 0) {
                if (g_paused) {
                    g_paused = 0;
                    g_frame_pending = 0;
                    g_next_mpris_ms = 0;
                    for (int i = 0; i < g_num_widgets; i++) g_widgets[i].next_update_ms = 0;
                    g_dirty = 1;
                    g_input_dirty = 1;
                    if (g_configured) {
                        tick_metrics(mono_ms());
                        render_frame();
                        wl_display_flush(g_wl);
                    }
                }
            } else if (strcmp(buf, "status") == 0) {
                int loaded = 0;
                for (int i = 0; i < g_num_widgets; i++) if (g_widgets[i].loaded) loaded++;
                snprintf(reply, sizeof(reply),
                         "ok widgets=%d loaded=%d edit=%d paused=%d surface=%s size=%dx%d\n",
                         g_num_widgets, loaded, g_edit_mode, g_paused,
                         g_surface_kind == 1 ? "wlr_layer_shell" : "xdg_toplevel",
                         g_win_w, g_win_h);
            } else if (strcmp(buf, "quit") == 0) {
                g_stop = 1;
            }
            ssize_t wr = write(cfd, reply, strlen(reply));
            (void)wr;
        }
        close(cfd);
    }
}

static void check_mtime_reload(void) {
    /* Never reload widgets.conf mid-drag/resize or we would drop the active edit handle */
    if (g_drag_idx >= 0) return;
    struct stat st;
    if (stat(g_conf_path, &st) == 0 && st.st_mtime != g_conf_mtime) {
        load_conf();
        return;
    }
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        if (stat(w->skin_path, &st) == 0 && st.st_mtime != w->skin.mtime) {
            if (rm_load_skin(w->skin_path, g_win_w, g_win_h, &w->skin) == 0) {
                rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
                w->next_update_ms = 0;
                g_dirty = 1;
                g_input_dirty = 1;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Headless transparent PNG preview mode (--preview <skin.ini> <out.png>)
// ---------------------------------------------------------------------------
static int render_skin_preview(const char *ini_path, const char *out_path) {
    RmMetrics sm;
    memset(&sm, 0, sizeof(sm));
    sm.cpu_total = 38.0;
    sm.num_cores = 4;
    sm.cpu_cores[0] = 44.0;
    sm.cpu_cores[1] = 28.0;
    sm.cpu_cores[2] = 52.0;
    sm.cpu_cores[3] = 26.0;
    sm.ram_used_bytes = 8.4 * 1024.0 * 1024.0 * 1024.0;
    sm.ram_total_bytes = 16.0 * 1024.0 * 1024.0 * 1024.0;
    sm.swap_used_bytes = 0.6 * 1024.0 * 1024.0 * 1024.0;
    sm.swap_total_bytes = 4.0 * 1024.0 * 1024.0 * 1024.0;
    sm.uptime_sec = 3.0 * 3600.0 + 42.0 * 60.0;
    sm.net_in_bps = 12.4 * 1024.0 * 1024.0;
    sm.net_out_bps = 2.1 * 1024.0 * 1024.0;
    sm.battery_pct = 82.0;
    sm.battery_present = 1;
    sm.ac_online = 1;
    sm.has_media = 1;
    copy_cstr(sm.media_title, sizeof(sm.media_title), "Night Drive");
    copy_cstr(sm.media_artist, sizeof(sm.media_artist), "Purrallax Audio");
    copy_cstr(sm.media_album, sizeof(sm.media_album), "Studio");
    copy_cstr(sm.media_status, sizeof(sm.media_status), "Playing");
    sm.media_pos_sec = 124.0;
    sm.media_len_sec = 212.0;
    sm.media_progress = 124.0 / 212.0;
    sm.trash_count = 3;
    sm.trash_bytes = 18.4 * 1024.0 * 1024.0;
    copy_cstr(sm.host_name, sizeof(sm.host_name), "purrallax-linux");
    copy_cstr(sm.user_name, sizeof(sm.user_name), "user");
    copy_cstr(sm.os_version, sizeof(sm.os_version), "Ubuntu Linux");
    copy_cstr(sm.ip_address, sizeof(sm.ip_address), "192.168.1.42");
    sm.audio_rms = 0.62;
    for (int b = 0; b < RM_MAX_AUDIO_BANDS; b++)
        sm.audio_bands[b] = 0.04 + 0.24 * fabs(sin((double)b * 0.28)) * (1.0 - 0.006 * (double)b);
    sm.num_top_cpu = 3;
    copy_cstr(sm.top_cpu[0].name, sizeof(sm.top_cpu[0].name), "firefox");
    sm.top_cpu[0].pid = 1842; sm.top_cpu[0].cpu_pct = 18.4; sm.top_cpu[0].mem_pct = 9.2;
    copy_cstr(sm.top_cpu[1].name, sizeof(sm.top_cpu[1].name), "gnome-shell");
    sm.top_cpu[1].pid = 1104; sm.top_cpu[1].cpu_pct = 9.7; sm.top_cpu[1].mem_pct = 4.1;
    copy_cstr(sm.top_cpu[2].name, sizeof(sm.top_cpu[2].name), "purrallax");
    sm.top_cpu[2].pid = 2409; sm.top_cpu[2].cpu_pct = 2.1; sm.top_cpu[2].mem_pct = 0.6;
    sm.num_top_mem = 3;
    memcpy(sm.top_mem, sm.top_cpu, sizeof(sm.top_cpu));
    g_metrics = sm;

    static WidgetInst w;
    memset(&w, 0, sizeof(w));
    w.enabled = 1;
    w.opacity_pct = 100;
    w.scale_pct = 100;
    w.scale_x_pct = 100;
    w.scale_y_pct = 100;
    copy_cstr(w.anchor, sizeof(w.anchor), "top_left");
    copy_cstr(w.skin_path, sizeof(w.skin_path), ini_path);

    if (rm_load_skin(ini_path, 1920, 1080, &w.skin) != 0) {
        fprintf(stderr, "purrallax-widgets: failed to load skin %s\n", ini_path);
        return 1;
    }
    register_skin_fonts(&w.skin);
    seed_weather_mocks(&w.skin);
    w.loaded = 1;
    g_in_preview = 1;
    rm_update_skin(&w.skin, &sm, 1920, 1080);
    if (w.skin.on_refresh_action[0]) execute_rm_action(&w, w.skin.on_refresh_action);
    run_measure_conditions(&w);
    rm_update_skin(&w.skin, &sm, 1920, 1080);
    g_in_preview = 0;

    // Seed gentle sample wave into any histogram meters so previews look alive
    for (int i = 0; i < w.skin.num_meters; i++) {
        RmMeter *mt = &w.skin.meters[i];
        if (mt->kind == RM_T_HISTOGRAM && mt->hist_count < 2) {
            int n = 28;
            for (int k = 0; k < n; k++) {
                double v = 0.25 + 0.35 * sin((double)k * 0.42) + 0.18 * sin((double)k * 1.1);
                if (v < 0.08) v = 0.08;
                if (v > 0.92) v = 0.92;
                mt->hist[mt->hist_head] = v;
                mt->hist_head = (mt->hist_head + 1) % RM_HIST_LEN;
                if (mt->hist_count < RM_HIST_LEN) mt->hist_count++;
            }
        }
    }

    // Measure tight bounds using a 1x1 recording/scratch surface
    cairo_surface_t *meas = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 4, 4);
    cairo_t *mcr = cairo_create(meas);
    layout_and_draw_skin(mcr, &w, 0);
    cairo_destroy(mcr);
    cairo_surface_destroy(meas);

    double pad = 16.0;
    if (w.skin.conky_lua_script[0]) {
        if (g_bbox_max_x - g_bbox_min_x < w.skin.canvas_w) g_bbox_max_x = g_bbox_min_x + w.skin.canvas_w;
        if (g_bbox_max_y - g_bbox_min_y < w.skin.canvas_h) g_bbox_max_y = g_bbox_min_y + w.skin.canvas_h;
    }
    double raw_w = fmax(64.0, (g_bbox_max_x - g_bbox_min_x) + pad * 2.0);
    double raw_h = fmax(32.0, (g_bbox_max_y - g_bbox_min_y) + pad * 2.0);
    double ox = pad;
    double oy = pad;

    // Fit oversized skins cleanly within 960x640 max preview size
    double fit = 1.0;
    if (raw_w > 960.0) fit = fmin(fit, 960.0 / raw_w);
    if (raw_h > 640.0) fit = fmin(fit, 640.0 / raw_h);
    int out_w = (int)ceil(raw_w * fit);
    int out_h = (int)ceil(raw_h * fit);
    if (out_w < 32) out_w = 32;
    if (out_h < 24) out_h = 24;

    cairo_surface_t *cs = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, out_w, out_h);
    cairo_t *cr = cairo_create(cs);
    cairo_font_options_t *fopts = cairo_font_options_create();
    cairo_font_options_set_antialias(fopts, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(cr, fopts);
    cairo_font_options_destroy(fopts);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_scale(cr, fit, fit);
    cairo_translate(cr, ox, oy);
    layout_and_draw_skin(cr, &w, 1);
    cairo_destroy(cr);

    cairo_status_t st = cairo_surface_write_to_png(cs, out_path);
    cairo_surface_destroy(cs);
    if (st != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "purrallax-widgets: failed to write preview %s (%s)\n",
                out_path, cairo_status_to_string(st));
        return 2;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 4 && strcmp(argv[1], "--preview") == 0) {
        return render_skin_preview(argv[2], argv[3]);
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    resolve_paths();

    // Enforce single running instance so rapid UI toggles never spawn duplicates.
    char lock_path[280];
    snprintf(lock_path, sizeof(lock_path), "%s.lock", g_ipc_path);
    int lock_fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd >= 0 && flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        close(lock_fd);
        return 0;
    }

    g_wl = wl_display_connect(NULL);
    if (!g_wl) {
        fprintf(stderr, "purrallax-widgets: Wayland display unavailable\n");
        return 1;
    }
    struct wl_registry *reg = wl_display_get_registry(g_wl);
    wl_registry_add_listener(reg, &g_reg_l, NULL);
    wl_display_roundtrip(g_wl);
    wl_display_roundtrip(g_wl);
    wl_registry_destroy(reg);

    if (!g_comp || !g_shm || (!g_layer_shell && !g_xdg_base)) {
        fprintf(stderr, "purrallax-widgets: missing required Wayland globals\n");
        wl_display_disconnect(g_wl);
        return 2;
    }

    g_surf = wl_compositor_create_surface(g_comp);
    update_input_region();
    if (g_layer_shell) {
        g_surface_kind = 1;
        g_layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            g_layer_shell, g_surf, g_output,
            ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "purrallax-widgets");
        zwlr_layer_surface_v1_set_anchor(g_layer_surf,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(g_layer_surf, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            g_layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_add_listener(g_layer_surf, &g_layer_l, NULL);
    } else {
        g_surface_kind = 2;
        g_xdg_surf = xdg_wm_base_get_xdg_surface(g_xdg_base, g_surf);
        xdg_surface_add_listener(g_xdg_surf, &g_xdg_l, NULL);
        g_xdg_top = xdg_surface_get_toplevel(g_xdg_surf);
        xdg_toplevel_set_app_id(g_xdg_top, "purrallax-widgets");
        xdg_toplevel_set_title(g_xdg_top, "Purrallax Widgets");
        xdg_toplevel_add_listener(g_xdg_top, &g_top_l, NULL);
    }
    wl_surface_commit(g_surf);
    wl_display_roundtrip(g_wl);

    g_ipc_fd = start_ipc();
    sample_cpu();
    sample_mem_uptime();
    sample_net(mono_ms());
    sample_battery();
    sample_sysinfo();
    load_conf();
    sample_trash();
    update_input_region();

    fprintf(stdout, "ready surface=%s size=%dx%d widgets=%d\n",
            g_surface_kind == 1 ? "wlr_layer_shell" : "xdg_toplevel",
            g_win_w, g_win_h, g_num_widgets);
    fflush(stdout);

    int wl_fd = wl_display_get_fd(g_wl);
    while (!g_stop) {
        int64_t now = mono_ms();
        if (now >= g_next_watch_ms) {
            check_mtime_reload();
            g_next_watch_ms = now + 1000;
        }
        if (!g_paused) tick_metrics(now);
        if (g_dirty && g_configured && !g_frame_pending) render_frame();
        wl_display_flush(g_wl);

        int wait_ms = 250;
        if (g_paused) wait_ms = 1000;
        else if (g_drag_idx >= 0) wait_ms = 16;
        else {
            for (int fi = 0; fi < g_num_widgets; fi++) {
                if (g_widgets[fi].loaded && g_widgets[fi].fade_start_ms > 0) {
                    wait_ms = 16;
                    break;
                }
            }
        }

        struct pollfd pfds[2];
        int nfds = 1;
        pfds[0].fd = wl_fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        if (g_ipc_fd >= 0) {
            pfds[1].fd = g_ipc_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2;
        }

        int pr = poll(pfds, nfds, wait_ms);
        if (pr > 0) {
            if (pfds[0].revents & POLLIN) {
                if (wl_display_dispatch(g_wl) < 0) break;
            } else {
                wl_display_dispatch_pending(g_wl);
            }
            if (nfds == 2 && (pfds[1].revents & POLLIN)) handle_ipc();
        } else {
            wl_display_dispatch_pending(g_wl);
        }
    }

    g_audio_running = 0;
    for (int i = 0; i < g_num_widgets; i++) free_skin_lua(&g_widgets[i].skin);
    if (g_ipc_fd >= 0) { close(g_ipc_fd); unlink(g_ipc_path); }
    if (g_hits_path[0]) unlink(g_hits_path);
    if (lock_fd >= 0) { close(lock_fd); }
    for (int i = 0; i < SHM_SLOTS; i++) free_shm(&g_shm_bufs[i]);
    if (g_dbus) g_object_unref(g_dbus);
    if (g_cursor_surf) wl_surface_destroy(g_cursor_surf);
    if (g_cursor_theme) wl_cursor_theme_destroy(g_cursor_theme);
    if (g_kbd) wl_keyboard_destroy(g_kbd);
    if (g_ptr) wl_pointer_destroy(g_ptr);
    if (g_seat) wl_seat_destroy(g_seat);
    if (g_output) wl_output_destroy(g_output);
    if (g_xdg_top) xdg_toplevel_destroy(g_xdg_top);
    if (g_xdg_surf) xdg_surface_destroy(g_xdg_surf);
    if (g_layer_surf) zwlr_layer_surface_v1_destroy(g_layer_surf);
    if (g_surf) wl_surface_destroy(g_surf);
    if (g_layer_shell) zwlr_layer_shell_v1_destroy(g_layer_shell);
    if (g_xdg_base) xdg_wm_base_destroy(g_xdg_base);
    if (g_shm) wl_shm_destroy(g_shm);
    if (g_comp) wl_compositor_destroy(g_comp);
    wl_display_disconnect(g_wl);
    return 0;
}
