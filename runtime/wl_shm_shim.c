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
static struct wl_display *g_dpy = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static struct xdg_wm_base *g_xdg_base = NULL;
static struct wp_viewporter *g_viewporter = NULL;
static struct wp_viewport *g_viewport = NULL;
static struct wl_output *g_output = NULL;
static struct wl_surface *g_surf = NULL;
static struct zwlr_layer_surface_v1 *g_layer_surf = NULL;
static struct xdg_surface *g_xdg_surf = NULL;
static struct xdg_toplevel *g_xdg_top = NULL;
static struct wl_buffer *g_buf = NULL;
static int g_configured = 0;
static int32_t g_out_w = 0;
static int32_t g_out_h = 0;
static int32_t g_dst_w = 0;
static int32_t g_dst_h = 0;
static int32_t g_img_w = 0;
static int32_t g_img_h = 0;

static void on_ping(void *d, struct xdg_wm_base *wm, uint32_t s) { (void)d; xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener g_wm_l = { .ping = on_ping };

static void on_xdg_cfg(void *d, struct xdg_surface *s, uint32_t serial) {
    (void)d; xdg_surface_ack_configure(s, serial); g_configured = 1;
}
static const struct xdg_surface_listener g_xdg_l = { .configure = on_xdg_cfg };

static void on_xdg_top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
    (void)d; (void)t; (void)st;
    if (!g_out_w && w > 0 && h > 0) {
        g_dst_w = w; g_dst_h = h;
    }
}
static void on_xdg_top_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; }
static const struct xdg_toplevel_listener g_xdg_top_l = {
    .configure = on_xdg_top_cfg,
    .close = on_xdg_top_close,
};

static void on_out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub, const char *make, const char *model, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)tr;
}
static void on_out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)d; (void)o; (void)refresh;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0 && !g_out_w) {
        g_out_w = w; g_out_h = h;
    }
}
static void on_out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void on_out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static const struct wl_output_listener g_out_l = {
    .geometry = on_out_geom,
    .mode = on_out_mode,
    .done = on_out_done,
    .scale = on_out_scale,
};

static void apply_viewport(void) {
    if (g_viewport) {
        int32_t w = g_out_w > 0 ? g_out_w : (g_dst_w > 0 ? g_dst_w : g_img_w);
        int32_t h = g_out_h > 0 ? g_out_h : (g_dst_h > 0 ? g_dst_h : g_img_h);
        if (w > 0 && h > 0) wp_viewport_set_destination(g_viewport, w, h);
    }
}

static void on_layer_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t s, uint32_t w, uint32_t h) {
    (void)d; (void)w; (void)h; zwlr_layer_surface_v1_ack_configure(ls, s); g_configured = 1;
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
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !g_output) {
        g_output = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, 2);
        wl_output_add_listener(g_output, &g_out_l, NULL);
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

void purr_shm_clear(void) {
    if (g_buf) { wl_buffer_destroy(g_buf); g_buf = NULL; }
    if (g_viewport) { wp_viewport_destroy(g_viewport); g_viewport = NULL; }
    if (g_layer_surf) { zwlr_layer_surface_v1_destroy(g_layer_surf); g_layer_surf = NULL; }
    if (g_xdg_top) { xdg_toplevel_destroy(g_xdg_top); g_xdg_top = NULL; }
    if (g_xdg_surf) { xdg_surface_destroy(g_xdg_surf); g_xdg_surf = NULL; }
    if (g_surf) { wl_surface_destroy(g_surf); g_surf = NULL; }
    if (g_layer_shell) { zwlr_layer_shell_v1_destroy(g_layer_shell); g_layer_shell = NULL; }
    if (g_xdg_base) { xdg_wm_base_destroy(g_xdg_base); g_xdg_base = NULL; }
    if (g_viewporter) { wp_viewporter_destroy(g_viewporter); g_viewporter = NULL; }
    if (g_output) { wl_output_destroy(g_output); g_output = NULL; }
    if (g_shm) { wl_shm_destroy(g_shm); g_shm = NULL; }
    if (g_comp) { wl_compositor_destroy(g_comp); g_comp = NULL; }
    if (g_dpy) { wl_display_disconnect(g_dpy); g_dpy = NULL; }
    g_configured = 0;
    g_out_w = 0; g_out_h = 0; g_dst_w = 0; g_dst_h = 0; g_img_w = 0; g_img_h = 0;
}

int32_t purr_shm_commit_ppm(const char *ppm_path) {
    const char *hl = getenv("PURR_HEADLESS");
    if (hl && strcmp(hl, "1") == 0) return 0; // skip window creation in headless CI/bench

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
        map[i * 4 + 0] = rgb[i * 3 + 2]; // B
        map[i * 4 + 1] = rgb[i * 3 + 1]; // G
        map[i * 4 + 2] = rgb[i * 3 + 0]; // R
        map[i * 4 + 3] = 0xff;           // X
    }
    free(rgb);
    munmap(map, size);

    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    struct wl_buffer *new_buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);

    g_img_w = w; g_img_h = h;
    if (!g_surf) {
        g_surf = wl_compositor_create_surface(g_comp);
        struct wl_region *empty_reg = wl_compositor_create_region(g_comp);
        if (empty_reg) {
            wl_surface_set_input_region(g_surf, empty_reg);
            wl_region_destroy(empty_reg);
        }
        if (g_viewporter) {
            g_viewport = wp_viewporter_get_viewport(g_viewporter, g_surf);
            apply_viewport();
        }
        if (g_layer_shell) {
            g_layer_surf = zwlr_layer_shell_v1_get_layer_surface(
                g_layer_shell, g_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "purrallax-static"
            );
            zwlr_layer_surface_v1_set_anchor(g_layer_surf,
                ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
            zwlr_layer_surface_v1_set_exclusive_zone(g_layer_surf, -1);
            zwlr_layer_surface_v1_set_keyboard_interactivity(g_layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
            zwlr_layer_surface_v1_add_listener(g_layer_surf, &g_layer_l, NULL);
        } else {
            g_xdg_surf = xdg_wm_base_get_xdg_surface(g_xdg_base, g_surf);
            xdg_surface_add_listener(g_xdg_surf, &g_xdg_l, NULL);
            g_xdg_top = xdg_surface_get_toplevel(g_xdg_surf);
            xdg_toplevel_set_app_id(g_xdg_top, "purrallax-render");
            xdg_toplevel_set_title(g_xdg_top, "Purrallax Wallpaper Engine");
            xdg_toplevel_add_listener(g_xdg_top, &g_xdg_top_l, NULL);
        }
        wl_surface_commit(g_surf);
        for (int i = 0; i < 10 && !g_configured; i++) wl_display_roundtrip(g_dpy);
    }

    if (g_buf) wl_buffer_destroy(g_buf);
    g_buf = new_buf;
    wl_surface_attach(g_surf, g_buf, 0, 0);
    apply_viewport();
    wl_surface_damage_buffer(g_surf, 0, 0, w, h);
    wl_surface_commit(g_surf);
    wl_display_flush(g_dpy);
    return 0;
}
