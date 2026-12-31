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

#include <cairo/cairo.h>
#include <gio/gio.h>
#include <glib.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <fcntl.h>
#include <poll.h>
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
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "../video_dmabuf/protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "../video_dmabuf/protocols/xdg-shell-client-protocol.h"

#define MAX_WIDGETS 32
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
static int g_resize_mode = 0;
static double g_drag_off_x = 0, g_drag_off_y = 0;
static double g_resize_start_x = 0, g_resize_start_y = 0;
static double g_resize_pin_x = 0, g_resize_pin_y = 0;
static int g_resize_start_sx = 100, g_resize_start_sy = 100;
static double g_bbox_min_x = 0, g_bbox_min_y = 0, g_bbox_max_x = 0, g_bbox_max_y = 0;
static char g_mpris_bus[192] = "";
static char g_mpris_obj_path[192] = "";

// System metrics sampling state
static RmMetrics g_metrics;
static uint64_t g_prev_cpu_total[65];
static uint64_t g_prev_cpu_idle[65];
static uint64_t g_prev_rx = 0, g_prev_tx = 0;
static int64_t g_prev_net_ms = 0;
static int64_t g_next_metrics_ms = 0;
static int64_t g_next_mpris_ms = 0;
static int64_t g_next_watch_ms = 0;
static GDBusConnection *g_dbus = NULL;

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
    if (xdg_rt && xdg_rt[0])
        snprintf(g_ipc_path, sizeof(g_ipc_path), "%s/purrallax-widgets.sock", xdg_rt);
    else
        snprintf(g_ipc_path, sizeof(g_ipc_path), "/tmp/purrallax-widgets-%ld.sock", (long)getuid());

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
        memset(w, 0, sizeof(*w));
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
            rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
            w->next_update_ms = 0;
        }
    }
    fclose(fp);
    g_num_widgets = count;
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

    GVariant *names_ret = g_dbus_connection_call_sync(
        g_dbus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "ListNames", NULL, G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 120, NULL, NULL);
    if (!names_ret) return;

    GVariantIter *iter = NULL;
    g_variant_get(names_ret, "(as)", &iter);
    const char *name = NULL;
    char chosen[192] = "";
    while (g_variant_iter_loop(iter, "&s", &name)) {
        if (strncmp(name, "org.mpris.MediaPlayer2.", 23) == 0) {
            copy_cstr(chosen, sizeof(chosen), name);
            break;
        }
    }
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
        g_next_mpris_ms = now_ms + 1000;
    }
    for (int i = 0; i < g_num_widgets; i++) {
        WidgetInst *w = &g_widgets[i];
        if (!w->loaded) continue;
        int iv = w->refresh_override_ms > 0 ? w->refresh_override_ms : w->skin.update_ms;
        if (iv < 100) iv = 100;
        if (now_ms >= w->next_update_ms) {
            rm_update_skin(&w->skin, &g_metrics, g_win_w, g_win_h);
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
            char rep[RM_MAX_STR];
            if (mt->percentual && m->max_val > m->min_val) {
                double pct = ((m->num_val - m->min_val) / (m->max_val - m->min_val)) * 100.0;
                snprintf(rep, sizeof(rep), "%.*f", mt->num_decimals, pct);
            } else if (mt->autoscale) {
                rm_format_bytes(m->num_val, mt->num_decimals, rep, sizeof(rep));
            } else {
                copy_cstr(rep, sizeof(rep), m->text_val);
            }
            char tok[4] = { '%', (char)('1' + mi), '\0' };
            char *pos = strstr(base, tok);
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

static double resolve_coord(const char *expr, double prev_start, double prev_size, double fallback) {
    if (!expr || !expr[0]) return fallback;
    size_t len = strlen(expr);
    char last = expr[len - 1];
    if (last == 'r' || last == 'R') {
        char num[48];
        copy_cstr(num, sizeof(num), expr);
        num[len - 1] = '\0';
        double off = rm_eval_expr(num, NULL);
        return (last == 'r') ? (prev_start + off) : (prev_start + prev_size + off);
    }
    return rm_eval_expr(expr, NULL);
}

static double measure_fraction(const RmSkin *skin, const RmMeter *mt) {
    if (mt->num_measures <= 0) return 0.0;
    const RmMeasure *m = rm_find_measure(skin, mt->measure_names[0]);
    if (!m) return 0.0;
    double range = m->max_val - m->min_val;
    if (range <= 1e-9) return 0.0;
    double f = (m->num_val - m->min_val) / range;
    if (f < 0.0) f = 0.0;
    if (f > 1.0) f = 1.0;
    return f;
}

static void mpris_action(int kind, double seek_frac) {
    if (!g_dbus || !g_mpris_bus[0]) return;
    if (kind == 7) {
        if (g_metrics.media_len_sec <= 0.1) return;
        if (seek_frac < 0.0) seek_frac = 0.0;
        if (seek_frac > 1.0) seek_frac = 1.0;
        gint64 target_us = (gint64)(seek_frac * g_metrics.media_len_sec * 1000000.0);
        gint64 cur_us = (gint64)(g_metrics.media_pos_sec * 1000000.0);
        gint64 delta = target_us - cur_us;
        GVariant *r = g_dbus_connection_call_sync(
            g_dbus, g_mpris_bus, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
            "Seek", g_variant_new("(x)", delta), NULL, G_DBUS_CALL_FLAGS_NONE, 150, NULL, NULL);
        if (r) g_variant_unref(r);
        g_next_mpris_ms = 0;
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

static void draw_shape_spec(cairo_t *cr, const RmSkin *sk, const char *spec, double ox, double oy, double *out_w, double *out_h) {
    if (!spec || !spec[0]) return;
    char buf[RM_MAX_LONG];
    rm_expand_measures(sk, spec, buf, sizeof(buf));

    int is_rect = 0, is_ellipse = 0, is_line = 0;
    double vals[5] = {0};
    RmColor fill = { 0, 0, 0, 0 };
    int has_fill = 0;
    RmColor stroke = { 1, 1, 1, 0.2 };
    double stroke_w = 0.0;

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
        } else if (strncasecmp(tok, "Fill Color", 10) == 0) {
            if (rm_parse_color(tok + 10, &fill) == 0) has_fill = 1;
        } else if (strncasecmp(tok, "Stroke Color", 12) == 0) {
            rm_parse_color(tok + 12, &stroke);
        } else if (strncasecmp(tok, "StrokeWidth", 11) == 0) {
            stroke_w = rm_eval_expr(tok + 11, sk);
        }
    }

    if (is_rect) {
        round_rect(cr, ox + vals[0], oy + vals[1], vals[2], vals[3], vals[4]);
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
    }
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

    for (int i = 0; i < sk->num_meters; i++) {
        RmMeter *mt = &sk->meters[i];
        if (mt->hidden) continue;

        double mx = resolve_coord(mt->x_expr, prev_x, prev_w, 0.0);
        double my = resolve_coord(mt->y_expr, prev_y, prev_h, 0.0);
        double mw = mt->w;
        double mh = mt->h;

        switch (mt->kind) {
            case RM_T_SHAPE: {
                double sw = 0, sh = 0;
                for (int si = 0; si < mt->num_shapes; si++) {
                    if (!mt->shape_specs[si][0]) continue;
                    if (draw) {
                        draw_shape_spec(cr, sk, mt->shape_specs[si], mx, my, &sw, &sh);
                    } else {
                        cairo_save(cr);
                        cairo_push_group(cr);
                        draw_shape_spec(cr, sk, mt->shape_specs[si], mx, my, &sw, &sh);
                        cairo_pattern_destroy(cairo_pop_group(cr));
                        cairo_restore(cr);
                    }
                }
                if (sw > mw) mw = sw;
                if (sh > mh) mh = sh;
                break;
            }
            case RM_T_STRING: {
                char text[RM_MAX_LONG];
                format_meter_text(sk, mt, text, sizeof(text));
                PangoLayout *layout = pango_cairo_create_layout(cr);
                char fdesc_buf[160];
                snprintf(fdesc_buf, sizeof(fdesc_buf), "%s %s%s%.1f",
                         mt->font_face[0] ? mt->font_face : "Inter",
                         mt->bold ? "Bold " : "",
                         mt->italic ? "Italic " : "",
                         mt->font_size);
                PangoFontDescription *desc = pango_font_description_from_string(fdesc_buf);
                pango_layout_set_font_description(layout, desc);
                pango_font_description_free(desc);
                pango_layout_set_text(layout, text, -1);
                if (fabs(mt->char_spacing) > 0.05) {
                    PangoAttrList *attrs = pango_attr_list_new();
                    pango_attr_list_insert(attrs, pango_attr_letter_spacing_new((int)(mt->char_spacing * PANGO_SCALE)));
                    pango_layout_set_attributes(layout, attrs);
                    pango_attr_list_unref(attrs);
                }
                if (mt->has_w && mt->w > 0 && mt->clip_string) {
                    pango_layout_set_width(layout, (int)(mt->w * PANGO_SCALE));
                    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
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
                    if (mt->has_solid) {
                        cairo_set_source_rgba(cr, mt->solid_color.r, mt->solid_color.g,
                                              mt->solid_color.b, mt->solid_color.a);
                        round_rect(cr, draw_x - mt->pad_l, draw_y - mt->pad_t,
                                   tw + mt->pad_l + mt->pad_r, th + mt->pad_t + mt->pad_b,
                                   mt->corner_radius);
                        cairo_fill(cr);
                    }
                    cairo_move_to(cr, draw_x, draw_y);
                    cairo_set_source_rgba(cr, mt->font_color.r, mt->font_color.g,
                                          mt->font_color.b, mt->font_color.a);
                    pango_cairo_show_layout(cr, layout);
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
                if (draw) {
                    if (mt->has_solid) {
                        cairo_set_source_rgba(cr, mt->solid_color.r, mt->solid_color.g,
                                              mt->solid_color.b, mt->solid_color.a);
                        round_rect(cr, mx, my, bw, bh, mt->corner_radius);
                        cairo_fill(cr);
                    }
                    cairo_set_source_rgba(cr, mt->bar_color.r, mt->bar_color.g,
                                          mt->bar_color.b, mt->bar_color.a);
                    if (mt->bar_vertical) {
                        double fh = bh * frac;
                        double fy = mt->bar_flip ? my : (my + bh - fh);
                        round_rect(cr, mx, fy, bw, fh, mt->corner_radius);
                    } else {
                        double fw = bw * frac;
                        double fx = mt->bar_flip ? (mx + bw - fw) : mx;
                        round_rect(cr, fx, my, fw, bh, mt->corner_radius);
                    }
                    cairo_fill(cr);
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
                    cairo_surface_t *img = cairo_image_surface_create_from_png(resolved);
                    if (cairo_surface_status(img) == CAIRO_STATUS_SUCCESS) {
                        int iw = cairo_image_surface_get_width(img);
                        int ih = cairo_image_surface_get_height(img);
                        double dw = mt->has_w ? mt->w : (double)iw;
                        double dh = mt->has_h ? mt->h : (mt->has_w && iw > 0 ? ((double)ih * (dw / (double)iw)) : (double)ih);
                        if (draw && dw > 0 && dh > 0 && iw > 0 && ih > 0) {
                            cairo_save(cr);
                            cairo_translate(cr, mx, my);
                            cairo_scale(cr, dw / (double)iw, dh / (double)ih);
                            if (mt->has_tint) {
                                cairo_set_source_rgba(cr, mt->image_tint.r, mt->image_tint.g,
                                                      mt->image_tint.b, mt->image_tint.a * mt->image_alpha);
                                cairo_mask_surface(cr, img, 0, 0);
                            } else {
                                cairo_set_source_surface(cr, img, 0, 0);
                                cairo_paint_with_alpha(cr, mt->image_alpha);
                            }
                            cairo_restore(cr);
                        }
                        mw = dw; mh = dh;
                    }
                    cairo_surface_destroy(img);
                }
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
        if (mt->action_kind > 0) {
            double pad = (mt->action_kind == 7) ? 8.0 : 4.0;
            mt->hit_x = w->box_x + (mx - pad) * sc_x;
            mt->hit_y = w->box_y + (my - pad) * sc_y;
            mt->hit_w = (mw + pad * 2.0) * sc_x;
            mt->hit_h = (mh + pad * 2.0) * sc_y;
        }
        prev_x = mx; prev_y = my; prev_w = mw; prev_h = mh;
        if (mx + mw > max_x) max_x = mx + mw;
        if (my + mh > max_y) max_y = my + mh;
    }

    if (!draw) {
        sk->canvas_w = max_x;
        sk->canvas_h = max_y;
        if (any_bounds && bmax_x > bmin_x && bmax_y > bmin_y) {
            g_bbox_min_x = bmin_x;
            g_bbox_min_y = bmin_y;
            g_bbox_max_x = bmax_x;
            g_bbox_max_y = bmax_y;
        } else {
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
    if (!g_paused) {
        if (g_edit_mode) {
            for (int i = 0; i < g_num_widgets; i++) {
                WidgetInst *w = &g_widgets[i];
                if (!w->loaded) continue;
                wl_region_add(reg, (int32_t)floor(w->box_x) - 10, (int32_t)floor(w->box_y) - 26,
                              (int32_t)ceil(w->box_w) + 28, (int32_t)ceil(w->box_h) + 44);
            }
        } else {
            // Normal mode: empty input region everywhere EXCEPT interactive media buttons / seek bars
            // on widgets where the user turned off click-through (click_through == 0).
            for (int i = 0; i < g_num_widgets; i++) {
                WidgetInst *w = &g_widgets[i];
                if (!w->loaded || w->click_through) continue;
                for (int j = 0; j < w->skin.num_meters; j++) {
                    RmMeter *mt = &w->skin.meters[j];
                    if (mt->action_kind > 0 && mt->hit_w > 0 && mt->hit_h > 0) {
                        wl_region_add(reg, (int32_t)floor(mt->hit_x), (int32_t)floor(mt->hit_y),
                                      (int32_t)ceil(mt->hit_w), (int32_t)ceil(mt->hit_h));
                    }
                }
            }
        }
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

    if (!g_paused) {
        for (int i = 0; i < g_num_widgets; i++) {
            WidgetInst *w = &g_widgets[i];
            if (!w->loaded) continue;

            // Measure layout first
            layout_and_draw_skin(cr, w, 0);
            compute_widget_box(w);

            double sc_x = 1.0, sc_y = 1.0;
            widget_scales(w, &sc_x, &sc_y);
            double alpha = (double)w->opacity_pct / 100.0;
            cairo_save(cr);
            cairo_translate(cr, w->box_x, w->box_y);
            cairo_scale(cr, sc_x, sc_y);
            if (alpha < 0.995) {
                cairo_push_group(cr);
                layout_and_draw_skin(cr, w, 1);
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, alpha);
            } else {
                layout_and_draw_skin(cr, w, 1);
            }
            cairo_restore(cr);

            if (g_edit_mode) {
                const double dashes[] = { 5.0, 4.0 };
                cairo_save(cr);
                cairo_set_dash(cr, dashes, 2, 0.0);
                cairo_set_line_width(cr, (g_drag_idx == i) ? 2.0 : 1.25);
                cairo_set_source_rgba(cr, 0.56, 0.78, 1.0, (g_drag_idx == i) ? 0.95 : 0.75);
                round_rect(cr, w->box_x - 3, w->box_y - 3, w->box_w + 6, w->box_h + 6, 10);
                cairo_stroke(cr);
                cairo_set_dash(cr, NULL, 0, 0);
                // Small drag label pill (shows W%xH% when stretched)
                char lbl_buf[180];
                const char *base_lbl = w->skin.meta_name[0] ? w->skin.meta_name : w->id;
                int ix = w->scale_x_pct > 0 ? w->scale_x_pct : w->scale_pct;
                int iy = w->scale_y_pct > 0 ? w->scale_y_pct : w->scale_pct;
                if (ix == iy) {
                    snprintf(lbl_buf, sizeof(lbl_buf), "%s · %d%%", base_lbl, ix);
                } else {
                    snprintf(lbl_buf, sizeof(lbl_buf), "%s · %d%%×%d%%", base_lbl, ix, iy);
                }
                cairo_set_source_rgba(cr, 0.08, 0.09, 0.12, 0.88);
                round_rect(cr, w->box_x - 2, w->box_y - 22, strlen(lbl_buf) * 6.5 + 14, 18, 5);
                cairo_fill(cr);
                cairo_set_source_rgba(cr, 0.92, 0.94, 0.98, 0.95);
                cairo_select_font_face(cr, "Inter", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, 10.5);
                cairo_move_to(cr, w->box_x + 5, w->box_y - 9);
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
    g_dirty = 0;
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

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)s; (void)sf;
    g_ptr_x = wl_fixed_to_double(x);
    g_ptr_y = wl_fixed_to_double(y);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)p; (void)s; (void)sf;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    g_ptr_x = wl_fixed_to_double(x);
    g_ptr_y = wl_fixed_to_double(y);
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
        // Snap to 16px grid
        nx = round(nx / SNAP_GRID) * SNAP_GRID;
        ny = round(ny / SNAP_GRID) * SNAP_GRID;
        set_anchor_pos_from_topleft(w, nx, ny);
        g_dirty = 1;
        g_input_dirty = 1;
    }
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t btn, uint32_t state) {
    (void)d; (void)p; (void)s; (void)t;
    if (btn != BTN_LEFT) return;

    // Normal mode: dispatch clickable widget buttons / progress seek bars (MPRIS)
    if (!g_edit_mode) {
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
            for (int i = g_num_widgets - 1; i >= 0; i--) {
                WidgetInst *w = &g_widgets[i];
                if (!w->loaded || w->click_through) continue;
                for (int j = w->skin.num_meters - 1; j >= 0; j--) {
                    RmMeter *mt = &w->skin.meters[j];
                    if (mt->action_kind > 0 &&
                        g_ptr_x >= mt->hit_x && g_ptr_x <= mt->hit_x + mt->hit_w &&
                        g_ptr_y >= mt->hit_y && g_ptr_y <= mt->hit_y + mt->hit_h) {
                        double frac = (mt->hit_w > 1.0) ? ((g_ptr_x - mt->hit_x) / mt->hit_w) : 0.0;
                        mpris_action(mt->action_kind, frac);
                        return;
                    }
                }
            }
        }
        return;
    }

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
                break;
            }
        }
    } else if (g_drag_idx >= 0) {
        g_drag_idx = -1;
        g_resize_mode = 0;
        save_conf();
        g_dirty = 1;
        g_input_dirty = 1;
    }
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t;
    if (!g_edit_mode || a != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    double dv = wl_fixed_to_double(v);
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

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_ptr) {
        g_ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_ptr, &g_ptr_l, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_ptr) {
        wl_pointer_destroy(g_ptr);
        g_ptr = NULL;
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
            } else if (strcmp(buf, "edit on") == 0 || strcmp(buf, "edit 1") == 0) {
                g_edit_mode = 1;
                g_dirty = 1;
                g_input_dirty = 1;
                save_conf();
            } else if (strcmp(buf, "edit off") == 0 || strcmp(buf, "edit 0") == 0) {
                g_edit_mode = 0;
                g_drag_idx = -1;
                g_dirty = 1;
                g_input_dirty = 1;
                save_conf();
            } else if (strcmp(buf, "pause on") == 0 || strcmp(buf, "pause 1") == 0) {
                if (!g_paused) { g_paused = 1; g_dirty = 1; g_input_dirty = 1; }
            } else if (strcmp(buf, "pause off") == 0 || strcmp(buf, "pause 0") == 0) {
                if (g_paused) { g_paused = 0; g_dirty = 1; g_input_dirty = 1; }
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

    WidgetInst w;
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
    rm_update_skin(&w.skin, &sm, 1920, 1080);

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
    double raw_w = fmax(64.0, (g_bbox_max_x - g_bbox_min_x) + pad * 2.0);
    double raw_h = fmax(32.0, (g_bbox_max_y - g_bbox_min_y) + pad * 2.0);
    double ox = pad - g_bbox_min_x;
    double oy = pad - g_bbox_min_y;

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
    load_conf();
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

    if (g_ipc_fd >= 0) { close(g_ipc_fd); unlink(g_ipc_path); }
    if (lock_fd >= 0) { close(lock_fd); }
    for (int i = 0; i < SHM_SLOTS; i++) free_shm(&g_shm_bufs[i]);
    if (g_dbus) g_object_unref(g_dbus);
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
