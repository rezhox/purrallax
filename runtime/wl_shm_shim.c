#define _GNU_SOURCE
#include "protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "protocols/xdg-shell-client-protocol.h"
#include "protocols/viewporter-client-protocol.h"

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

// Pure Wayland wl_shm static wallpaper uploader (zero EGL / zero Mesa / zero GPU threads).
// Supports multi-monitor via one shared memfd pool across all target wl_surfaces.

#define MAX_OUTPUTS 8

typedef struct {
    struct wl_output *out;
    int32_t x, y, w, h;
    int has_mode;
    char name[64];
} OutInfo;

typedef struct {
    struct wl_surface *surf;
    struct wp_viewport *viewport;
    struct zwlr_layer_surface_v1 *layer_surf;
    struct xdg_surface *xdg_surf;
    struct xdg_toplevel *xdg_top;
    struct wl_buffer *buf;
    int32_t dst_w, dst_h;
    int configured;
} SurfSlot;

static struct wl_display *g_dpy = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static struct xdg_wm_base *g_xdg_base = NULL;
static struct wp_viewporter *g_viewporter = NULL;

static OutInfo g_outs[MAX_OUTPUTS];
static int g_num_outs = 0;
static SurfSlot g_surfs[MAX_OUTPUTS];
static int g_num_surfs = 0;
static int32_t g_img_w = 0;
static int32_t g_img_h = 0;
static char g_arrange[16] = "duplicate";
static int g_monitor_idx = -1;
static char g_connector[64] = "";

static void read_display_conf(void) {
    strcpy(g_arrange, "duplicate");
    g_monitor_idx = -1;
    const char *env_a = getenv("PURR_ARRANGE");
    if (env_a && *env_a) {
        strncpy(g_arrange, env_a, sizeof(g_arrange) - 1);
        g_arrange[sizeof(g_arrange) - 1] = '\0';
    }
    const char *env_m = getenv("PURR_MONITOR");
    if (env_m && *env_m) g_monitor_idx = atoi(env_m);
    const char *env_c = getenv("PURR_CONNECTOR");
    if (env_c && *env_c) {
        strncpy(g_connector, env_c, sizeof(g_connector) - 1);
        g_connector[sizeof(g_connector) - 1] = '\0';
    } else {
        g_connector[0] = '\0';
    }

    const char *home = getenv("HOME");
    if (!home) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/purrallax/display.conf", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "arrange=", 8) == 0 && !(env_a && *env_a)) {
            strncpy(g_arrange, line + 8, sizeof(g_arrange) - 1);
            g_arrange[sizeof(g_arrange) - 1] = '\0';
        } else if (strncmp(line, "monitor=", 8) == 0 && !(env_m && *env_m)) {
            g_monitor_idx = atoi(line + 8);
        }
    }
    fclose(f);
}

static void on_ping(void *d, struct xdg_wm_base *wm, uint32_t s) { (void)d; xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener g_wm_l = { .ping = on_ping };

static void on_xdg_cfg(void *d, struct xdg_surface *s, uint32_t serial) {
    SurfSlot *slot = (SurfSlot *)d;
    xdg_surface_ack_configure(s, serial);
    if (slot) slot->configured = 1;
}
static const struct xdg_surface_listener g_xdg_l = { .configure = on_xdg_cfg };

static void on_xdg_top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
    SurfSlot *slot = (SurfSlot *)d;
    (void)t; (void)st;
    if (slot && slot->dst_w <= 0 && w > 0 && h > 0) {
        slot->dst_w = w; slot->dst_h = h;
    }
}
static void on_xdg_top_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; }
static const struct xdg_toplevel_listener g_xdg_top_l = {
    .configure = on_xdg_top_cfg,
    .close = on_xdg_top_close,
};

static void on_out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub, const char *make, const char *model, int32_t tr) {
    OutInfo *oi = (OutInfo *)d;
    (void)o; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)tr;
    if (oi) { oi->x = x; oi->y = y; }
}
static void on_out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    OutInfo *oi = (OutInfo *)d;
    (void)o; (void)refresh;
    if (oi && (flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0) {
        oi->w = w; oi->h = h; oi->has_mode = 1;
    }
}
static void on_out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void on_out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static void on_out_name(void *d, struct wl_output *o, const char *name) {
    OutInfo *oi = (OutInfo *)d;
    (void)o;
    if (oi && name) {
        strncpy(oi->name, name, sizeof(oi->name) - 1);
        oi->name[sizeof(oi->name) - 1] = '\0';
    }
}
static void on_out_desc(void *d, struct wl_output *o, const char *desc) {
    (void)d; (void)o; (void)desc;
}
static const struct wl_output_listener g_out_l = {
    .geometry = on_out_geom,
    .mode = on_out_mode,
    .done = on_out_done,
    .scale = on_out_scale,
    .name = on_out_name,
    .description = on_out_desc,
};

static void on_layer_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t s, uint32_t w, uint32_t h) {
    SurfSlot *slot = (SurfSlot *)d;
    zwlr_layer_surface_v1_ack_configure(ls, s);
    if (slot) {
        if (w > 0 && h > 0) { slot->dst_w = (int32_t)w; slot->dst_h = (int32_t)h; }
        slot->configured = 1;
    }
}
static void on_layer_cls(void *d, struct zwlr_layer_surface_v1 *ls) { (void)d; (void)ls; }
static const struct zwlr_layer_surface_v1_listener g_layer_l = { .configure = on_layer_cfg, .closed = on_layer_cls };

static void on_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)d; (void)ver;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        g_comp = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        g_shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        g_layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        g_xdg_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(g_xdg_base, &g_wm_l, NULL);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0 && !g_viewporter) {
        g_viewporter = (struct wp_viewporter *)wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && g_num_outs < MAX_OUTPUTS) {
        OutInfo *oi = &g_outs[g_num_outs++];
        memset(oi, 0, sizeof(*oi));
        uint32_t ov = ver >= 4 ? 4 : (ver < 2 ? ver : 2);
        oi->out = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, ov);
        wl_output_add_listener(oi->out, &g_out_l, oi);
    }
}
static void on_global_rm(void *d, struct wl_registry *reg, uint32_t name) { (void)d; (void)reg; (void)name; }
static const struct wl_registry_listener g_reg_l = { .global = on_global, .global_remove = on_global_rm };

static int skip_ws(FILE *f) {
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '#') { while ((c = fgetc(f)) != EOF && c != '\n') {} }
        else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') { ungetc(c, f); return 0; }
    }
    return -1;
}

static unsigned char *load_p6(const char *path, int *ow, int *oh) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char magic[3] = {0};
    if (fread(magic, 1, 2, f) != 2 || strcmp(magic, "P6") != 0) { fclose(f); return NULL; }
    int w = 0, h = 0, maxv = 0;
    if (skip_ws(f) != 0 || fscanf(f, "%d", &w) != 1 ||
        skip_ws(f) != 0 || fscanf(f, "%d", &h) != 1 ||
        skip_ws(f) != 0 || fscanf(f, "%d", &maxv) != 1 ||
        w <= 0 || h <= 0 || w > 8192 || h > 8192 || maxv != 255) {
        fclose(f); return NULL;
    }
    (void)fgetc(f);
    size_t n = (size_t)w * (size_t)h * 3;
    unsigned char *rgb = (unsigned char *)malloc(n);
    if (!rgb || fread(rgb, 1, n, f) != n) { free(rgb); fclose(f); return NULL; }
    fclose(f);
    *ow = w; *oh = h;
    return rgb;
}

static void destroy_surfaces(void) {
    for (int i = 0; i < g_num_surfs; i++) {
        SurfSlot *s = &g_surfs[i];
        if (s->buf) { wl_buffer_destroy(s->buf); s->buf = NULL; }
        if (s->viewport) { wp_viewport_destroy(s->viewport); s->viewport = NULL; }
        if (s->layer_surf) { zwlr_layer_surface_v1_destroy(s->layer_surf); s->layer_surf = NULL; }
        if (s->xdg_top) { xdg_toplevel_destroy(s->xdg_top); s->xdg_top = NULL; }
        if (s->xdg_surf) { xdg_surface_destroy(s->xdg_surf); s->xdg_surf = NULL; }
        if (s->surf) { wl_surface_destroy(s->surf); s->surf = NULL; }
        s->configured = 0;
    }
    g_num_surfs = 0;
}

void purr_shm_clear(void) {
    destroy_surfaces();
    if (g_layer_shell) { zwlr_layer_shell_v1_destroy(g_layer_shell); g_layer_shell = NULL; }
    if (g_xdg_base) { xdg_wm_base_destroy(g_xdg_base); g_xdg_base = NULL; }
    if (g_viewporter) { wp_viewporter_destroy(g_viewporter); g_viewporter = NULL; }
    for (int i = 0; i < g_num_outs; i++) {
        if (g_outs[i].out) { wl_output_destroy(g_outs[i].out); g_outs[i].out = NULL; }
    }
    g_num_outs = 0;
    if (g_shm) { wl_shm_destroy(g_shm); g_shm = NULL; }
    if (g_comp) { wl_compositor_destroy(g_comp); g_comp = NULL; }
    if (g_dpy) { wl_display_disconnect(g_dpy); g_dpy = NULL; }
    g_img_w = 0; g_img_h = 0;
}

static void create_slot(int slot_idx, struct wl_output *target_out, int32_t dst_w, int32_t dst_h, const char *title) {
    SurfSlot *s = &g_surfs[slot_idx];
    memset(s, 0, sizeof(*s));
    s->dst_w = dst_w;
    s->dst_h = dst_h;
    s->surf = wl_compositor_create_surface(g_comp);
    struct wl_region *empty_reg = wl_compositor_create_region(g_comp);
    if (empty_reg) {
        wl_surface_set_input_region(s->surf, empty_reg);
        wl_region_destroy(empty_reg);
    }
    if (g_viewporter) {
        s->viewport = wp_viewporter_get_viewport(g_viewporter, s->surf);
        if (dst_w > 0 && dst_h > 0) wp_viewport_set_destination(s->viewport, dst_w, dst_h);
    }
    if (g_layer_shell) {
        s->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            g_layer_shell, s->surf, target_out, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "purrallax-static"
        );
        zwlr_layer_surface_v1_set_anchor(s->layer_surf,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(s->layer_surf, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_add_listener(s->layer_surf, &g_layer_l, s);
    } else {
        s->xdg_surf = xdg_wm_base_get_xdg_surface(g_xdg_base, s->surf);
        xdg_surface_add_listener(s->xdg_surf, &g_xdg_l, s);
        s->xdg_top = xdg_surface_get_toplevel(s->xdg_surf);
        xdg_toplevel_set_app_id(s->xdg_top, "purrallax-render");
        xdg_toplevel_set_title(s->xdg_top, title);
        xdg_toplevel_add_listener(s->xdg_top, &g_xdg_top_l, s);
    }
    wl_surface_commit(s->surf);
}

int32_t purr_shm_commit_ppm(const char *ppm_path) {
    const char *hl = getenv("PURR_HEADLESS");
    if (hl && strcmp(hl, "1") == 0) return 0;

    read_display_conf();
    int w = 0, h = 0;
    unsigned char *rgb = load_p6(ppm_path, &w, &h);
    if (!rgb) return -1;

    if (!g_dpy) {
        g_dpy = wl_display_connect(NULL);
        if (!g_dpy) { free(rgb); return -2; }
        struct wl_registry *reg = wl_display_get_registry(g_dpy);
        wl_registry_add_listener(reg, &g_reg_l, NULL);
        wl_display_roundtrip(g_dpy);
        wl_display_roundtrip(g_dpy);
        wl_registry_destroy(reg);
    }
    if (!g_comp || !g_shm || (!g_layer_shell && !g_xdg_base)) {
        free(rgb);
        return -3;
    }

    int stride = w * 4;
    size_t size = (size_t)stride * (size_t)h;
    int fd = memfd_create("purrallax-shm", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0) {
        if (fd >= 0) close(fd);
        free(rgb);
        return -4;
    }
    uint8_t *map = (uint8_t *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        free(rgb);
        return -5;
    }
    for (int i = 0; i < w * h; i++) {
        map[i * 4 + 0] = rgb[i * 3 + 2];
        map[i * 4 + 1] = rgb[i * 3 + 1];
        map[i * 4 + 2] = rgb[i * 3 + 0];
        map[i * 4 + 3] = 0xff;
    }
    free(rgb);
    munmap(map, size);

    // Recreate surfaces cleanly so arrangement/monitor changes take effect immediately.
    destroy_surfaces();
    g_img_w = w; g_img_h = h;

    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    close(fd);

    int target_out_idx = -1;
    if (g_connector[0]) {
        for (int i = 0; i < g_num_outs; i++) {
            if (strcmp(g_outs[i].name, g_connector) == 0) {
                target_out_idx = i;
                break;
            }
        }
        /* Never fall back to Display 1 / all monitors when a pinned connector is absent. */
        if (target_out_idx < 0) {
            wl_shm_pool_destroy(pool);
            return -13;
        }
    }
    if (target_out_idx < 0 && g_monitor_idx >= 0 && g_monitor_idx < g_num_outs) {
        target_out_idx = g_monitor_idx;
    }

    int use_span = (strcmp(g_arrange, "span") == 0 && target_out_idx < 0 && !g_connector[0] && g_num_outs > 1 && !g_layer_shell);
    if (use_span) {
        int32_t minx = g_outs[0].x, miny = g_outs[0].y;
        int32_t maxx = g_outs[0].x + g_outs[0].w, maxy = g_outs[0].y + g_outs[0].h;
        for (int i = 1; i < g_num_outs; i++) {
            if (!g_outs[i].has_mode) continue;
            if (g_outs[i].x < minx) minx = g_outs[i].x;
            if (g_outs[i].y < miny) miny = g_outs[i].y;
            if (g_outs[i].x + g_outs[i].w > maxx) maxx = g_outs[i].x + g_outs[i].w;
            if (g_outs[i].y + g_outs[i].h > maxy) maxy = g_outs[i].y + g_outs[i].h;
        }
        create_slot(0, NULL, maxx - minx, maxy - miny, "Purrallax Static [span]");
        g_num_surfs = 1;
    } else if (target_out_idx >= 0) {
        char title[96];
        OutInfo *oi = &g_outs[target_out_idx];
        if (oi->name[0])
            snprintf(title, sizeof(title), "Purrallax Static [mon:%s]", oi->name);
        else
            snprintf(title, sizeof(title), "Purrallax Static [mon:%d]", target_out_idx);
        create_slot(0, oi->out, oi->has_mode ? oi->w : w, oi->has_mode ? oi->h : h, title);
        g_num_surfs = 1;
    } else if (g_num_outs > 0) {
        for (int i = 0; i < g_num_outs; i++) {
            char title[96];
            OutInfo *oi = &g_outs[i];
            if (oi->name[0])
                snprintf(title, sizeof(title), "Purrallax Static [mon:%s]", oi->name);
            else
                snprintf(title, sizeof(title), "Purrallax Static [mon:%d]", i);
            create_slot(i, oi->out, oi->has_mode ? oi->w : w, oi->has_mode ? oi->h : h, title);
        }
        g_num_surfs = g_num_outs;
    } else {
        create_slot(0, NULL, w, h, "Purrallax Static");
        g_num_surfs = 1;
    }

    for (int r = 0; r < 10; r++) {
        int all_ok = 1;
        for (int i = 0; i < g_num_surfs; i++) {
            if (!g_surfs[i].configured) { all_ok = 0; break; }
        }
        if (all_ok) break;
        wl_display_roundtrip(g_dpy);
    }

    for (int i = 0; i < g_num_surfs; i++) {
        SurfSlot *s = &g_surfs[i];
        s->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
        wl_surface_attach(s->surf, s->buf, 0, 0);
        if (s->viewport && s->dst_w > 0 && s->dst_h > 0) {
            wp_viewport_set_destination(s->viewport, s->dst_w, s->dst_h);
        }
        wl_surface_damage_buffer(s->surf, 0, 0, w, h);
        wl_surface_commit(s->surf);
    }
    wl_shm_pool_destroy(pool);
    wl_display_flush(g_dpy);
    return 0;
}
