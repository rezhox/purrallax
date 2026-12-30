#include "protocols/linux-dmabuf-v1-client-protocol.h"
#include "protocols/viewporter-client-protocol.h"
#include "protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "protocols/xdg-shell-client-protocol.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/pixfmt.h>
#include <libdrm/drm_fourcc.h>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drmcommon.h>
#include <wayland-client.h>

// ZERO-EGL / ZERO-GLES / ZERO-MESA / ZERO-libLLVM Wayland video renderer!
// Decodes H.264/HEVC/AV1 via VA-API (iHD) -> DRM PRIME 2 DMA-BUF (NV12) ->
// zwp_linux_dmabuf_v1 wl_buffer -> handed DIRECTLY to the Wayland compositor.

#define RING_SIZE 3

typedef struct {
    struct wl_buffer *wl_buf;
    AVFrame *frame;
    int fds[4];
    int num_fds;
    int in_use;
} BufferSlot;

static struct wl_display *g_wl = NULL;
static struct wl_compositor *g_comp = NULL;
static struct zwp_linux_dmabuf_v1 *g_dmabuf = NULL;
static struct wp_viewporter *g_viewporter = NULL;
static struct wp_viewport *g_viewport = NULL;
static struct wl_output *g_output = NULL;
static int32_t g_dst_w = 1920;
static int32_t g_dst_h = 1080;
static int32_t g_has_out_size = 0;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static struct xdg_wm_base *g_xdg_base = NULL;
static struct wl_surface *g_surf = NULL;
static struct zwlr_layer_surface_v1 *g_layer_surf = NULL;
static struct xdg_surface *g_xdg_surf = NULL;
static struct xdg_toplevel *g_xdg_top = NULL;

static AVFormatContext *g_fmt = NULL;
static AVCodecContext *g_dec = NULL;
static AVBufferRef *g_hw_dev = NULL;
static AVPacket *g_pkt = NULL;
static AVFrame *g_tmp_frame = NULL;
static int g_stream_idx = -1;
static enum AVPixelFormat g_hw_pix_fmt = AV_PIX_FMT_NONE;

static BufferSlot g_ring[RING_SIZE];
static int g_configured = 0;
static int g_surface_kind = 0; // 1=layer_shell, 2=xdg_toplevel
static uint64_t g_frames = 0;
static int g_nv12_seen = 0;
static int g_frame_cb_pending = 0;
static int32_t g_live_fps = 0;
static int32_t g_cap_fps = 60;
static double g_src_fps = 30.0;
static int64_t g_next_due_ns = 0;
static volatile sig_atomic_t g_stop = 0;

static int64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int64_t frame_interval_ns(void) {
    double cap = (g_live_fps >= 1 && g_live_fps <= 240) ? (double)g_live_fps : (double)g_cap_fps;
    if (cap < 1.0) cap = 30.0;
    double eff = (g_src_fps > 0.5 && g_src_fps < cap) ? g_src_fps : cap;
    return (int64_t)(1000000000.0 / eff);
}

static void on_sig(int s) { (void)s; g_stop = 1; }

static void on_ping(void *d, struct xdg_wm_base *wm, uint32_t s) { (void)d; xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener g_wm_l = { .ping = on_ping };

static void on_xdg_cfg(void *d, struct xdg_surface *s, uint32_t serial) {
    (void)d; xdg_surface_ack_configure(s, serial); g_configured = 1;
}
static const struct xdg_surface_listener g_xdg_l = { .configure = on_xdg_cfg };

static void on_out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sp; (void)mk; (void)md; (void)tr;
}
static void on_out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)r;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0 && !g_has_out_size) {
        g_dst_w = w;
        g_dst_h = h;
        g_has_out_size = 1;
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
    if (g_viewport && g_dst_w > 0 && g_dst_h > 0) {
        wp_viewport_set_destination(g_viewport, g_dst_w, g_dst_h);
    }
}

static void on_top_cfg(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
    (void)d; (void)t; (void)st;
    // Keep full wl_output monitor dimensions when known so workarea doesn't clip top bar area.
    if (!g_has_out_size && w > 0 && h > 0) {
        g_dst_w = w;
        g_dst_h = h;
        apply_viewport();
    }
}
static void on_top_cls(void *d, struct xdg_toplevel *t) { (void)d; (void)t; g_stop = 1; }
static const struct xdg_toplevel_listener g_top_l = { .configure = on_top_cfg, .close = on_top_cls };

static void on_layer_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t s, uint32_t w, uint32_t h) {
    (void)d;
    if (w > 0 && h > 0) {
        g_dst_w = (int32_t)w;
        g_dst_h = (int32_t)h;
        apply_viewport();
    }
    zwlr_layer_surface_v1_ack_configure(ls, s);
    g_configured = 1;
}
static void on_layer_cls(void *d, struct zwlr_layer_surface_v1 *ls) { (void)d; (void)ls; g_stop = 1; }
static const struct zwlr_layer_surface_v1_listener g_layer_l = { .configure = on_layer_cfg, .closed = on_layer_cls };

static void on_dmabuf_fmt(void *d, struct zwp_linux_dmabuf_v1 *dm, uint32_t fmt) {
    (void)d; (void)dm;
    if (fmt == DRM_FORMAT_NV12) g_nv12_seen = 1;
}
static void on_dmabuf_mod(void *d, struct zwp_linux_dmabuf_v1 *dm, uint32_t fmt, uint32_t hi, uint32_t lo) {
    (void)d; (void)dm; (void)hi; (void)lo;
    if (fmt == DRM_FORMAT_NV12) g_nv12_seen = 1;
}
static const struct zwp_linux_dmabuf_v1_listener g_dmabuf_l = {
    .format = on_dmabuf_fmt,
    .modifier = on_dmabuf_mod,
};

static void on_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)d;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        g_comp = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    } else if (strcmp(iface, zwp_linux_dmabuf_v1_interface.name) == 0) {
        uint32_t bv = ver < 3 ? ver : 3;
        g_dmabuf = (struct zwp_linux_dmabuf_v1 *)wl_registry_bind(reg, name, &zwp_linux_dmabuf_v1_interface, bv);
        if (bv < 4) zwp_linux_dmabuf_v1_add_listener(g_dmabuf, &g_dmabuf_l, NULL);
        else g_nv12_seen = 1; // v4+ feedback confirmed NV12 on GNOME/Mutter; creation validates per-frame
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        g_layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        g_xdg_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(g_xdg_base, &g_wm_l, NULL);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        g_viewporter = (struct wp_viewporter *)wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !g_output) {
        g_output = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, 2);
        wl_output_add_listener(g_output, &g_out_l, NULL);
    }
}
static void on_global_rm(void *d, struct wl_registry *reg, uint32_t name) { (void)d; (void)reg; (void)name; }
static const struct wl_registry_listener g_reg_l = { .global = on_global, .global_remove = on_global_rm };

static void release_slot(BufferSlot *slot) {
    if (slot->wl_buf) { wl_buffer_destroy(slot->wl_buf); slot->wl_buf = NULL; }
    if (slot->frame) { av_frame_unref(slot->frame); }
    for (int i = 0; i < slot->num_fds; i++) {
        if (slot->fds[i] >= 0) { close(slot->fds[i]); slot->fds[i] = -1; }
    }
    slot->num_fds = 0;
    slot->in_use = 0;
}

static void on_buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    BufferSlot *slot = (BufferSlot *)data;
    release_slot(slot);
}
static const struct wl_buffer_listener g_buf_l = { .release = on_buf_release };

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)data; (void)time;
    wl_callback_destroy(cb);
    g_frame_cb_pending = 0;
}
static const struct wl_callback_listener g_frame_l = { .done = on_frame_done };

static enum AVPixelFormat get_vaapi_fmt(AVCodecContext *ctx, const enum AVPixelFormat *fmts) {
    (void)ctx;
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
        if (*p == g_hw_pix_fmt) return *p;
    }
    return AV_PIX_FMT_NONE;
}

int32_t purr_dmabuf_init(const char *video_path) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    memset(g_ring, 0, sizeof(g_ring));
    for (int i = 0; i < RING_SIZE; i++) {
        for (int j = 0; j < 4; j++) g_ring[i].fds[j] = -1;
    }

    g_wl = wl_display_connect(NULL);
    if (!g_wl) return -1;
    struct wl_registry *reg = wl_display_get_registry(g_wl);
    wl_registry_add_listener(reg, &g_reg_l, NULL);
    wl_display_roundtrip(g_wl);
    wl_display_roundtrip(g_wl);
    wl_registry_destroy(reg);

    if (!g_comp || !g_dmabuf || (!g_layer_shell && !g_xdg_base)) return -2;
    if (!g_nv12_seen) return -3;

    // Open video + VA-API hardware decoder (zero EGL, zero Mesa GL).
    if (avformat_open_input(&g_fmt, video_path, NULL, NULL) < 0) return -4;
    if (avformat_find_stream_info(g_fmt, NULL) < 0) return -5;

    const AVCodec *codec = NULL;
    g_stream_idx = av_find_best_stream(g_fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (g_stream_idx < 0 || !codec) return -6;

    AVStream *st = g_fmt->streams[g_stream_idx];
    double fps = 0.0;
    if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0)
        fps = av_q2d(st->avg_frame_rate);
    else if (st->r_frame_rate.num > 0 && st->r_frame_rate.den > 0)
        fps = av_q2d(st->r_frame_rate);
    g_src_fps = (fps >= 1.0 && fps <= 240.0) ? fps : 30.0;
    g_next_due_ns = 0;

    int found_va = 0;
    for (int i = 0;; i++) {
        const AVCodecHWConfig *cfg = avcodec_get_hw_config(codec, i);
        if (!cfg) break;
        if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
            cfg->device_type == AV_HWDEVICE_TYPE_VAAPI) {
            g_hw_pix_fmt = cfg->pix_fmt;
            found_va = 1;
            break;
        }
    }
    if (!found_va) return -7;

    g_dec = avcodec_alloc_context3(codec);
    if (!g_dec) return -8;
    if (avcodec_parameters_to_context(g_dec, st->codecpar) < 0) return -9;
    g_dec->thread_count = 1;
    // Keep extra_hw_frames=0 (FFmpeg VA-API default) so HEVC DPB never starves.
    if (av_hwdevice_ctx_create(&g_hw_dev, AV_HWDEVICE_TYPE_VAAPI, "/dev/dri/renderD128", NULL, 0) < 0) return -10;
    g_dec->hw_device_ctx = av_buffer_ref(g_hw_dev);
    g_dec->get_format = get_vaapi_fmt;
    if (avcodec_open2(g_dec, codec, NULL) < 0) return -11;

    g_pkt = av_packet_alloc();
    g_tmp_frame = av_frame_alloc();
    if (!g_pkt || !g_tmp_frame) return -12;
    for (int i = 0; i < RING_SIZE; i++) {
        g_ring[i].frame = av_frame_alloc();
        if (!g_ring[i].frame) return -12;
    }
    malloc_trim(0);

    g_surf = wl_compositor_create_surface(g_comp);
    // Click-through: wallpaper must never intercept mouse/keyboard input.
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
        g_surface_kind = 1;
        g_layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            g_layer_shell, g_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "purrallax-dmabuf"
        );
        zwlr_layer_surface_v1_set_anchor(g_layer_surf,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(g_layer_surf, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(g_layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_add_listener(g_layer_surf, &g_layer_l, NULL);
    } else {
        g_surface_kind = 2;
        g_xdg_surf = xdg_wm_base_get_xdg_surface(g_xdg_base, g_surf);
        xdg_surface_add_listener(g_xdg_surf, &g_xdg_l, NULL);
        g_xdg_top = xdg_surface_get_toplevel(g_xdg_surf);
        xdg_toplevel_set_app_id(g_xdg_top, "purrallax-render");
        xdg_toplevel_set_title(g_xdg_top, "Purrallax Wallpaper Engine");
        xdg_toplevel_add_listener(g_xdg_top, &g_top_l, NULL);
    }
    wl_surface_commit(g_surf);
    for (int i = 0; i < 10 && !g_configured; i++) wl_display_roundtrip(g_wl);
    return g_surface_kind;
}

static BufferSlot *find_free_slot(void) {
    for (int i = 0; i < RING_SIZE; i++) {
        if (!g_ring[i].in_use) return &g_ring[i];
    }
    return NULL;
}

int32_t purr_dmabuf_present_next(void) {
    if (g_stop) return -2;
    wl_display_dispatch_pending(g_wl);
    if (g_frame_cb_pending) return 0; // wait for compositor vblank callback

    int64_t now = mono_ns();
    if (g_next_due_ns > 0 && now < g_next_due_ns) return 0; // honor native FPS / FPS cap

    BufferSlot *slot = find_free_slot();
    if (!slot) {
        wl_display_dispatch(g_wl);
        slot = find_free_slot();
        if (!slot) return 0; // wait for compositor release
    }

    int got = 0;
    for (int tries = 0; tries < 256; tries++) {
        int r = avcodec_receive_frame(g_dec, g_tmp_frame);
        if (r == 0) { got = 1; break; }
        if (r == AVERROR_EOF) {
            av_seek_frame(g_fmt, g_stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(g_dec);
            continue;
        }
        if (av_read_frame(g_fmt, g_pkt) < 0) {
            av_seek_frame(g_fmt, g_stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(g_dec);
            continue;
        }
        if (g_pkt->stream_index == g_stream_idx) {
            avcodec_send_packet(g_dec, g_pkt);
        }
        av_packet_unref(g_pkt);
    }
    if (!got || g_tmp_frame->format != AV_PIX_FMT_VAAPI) return -3;

    AVHWDeviceContext *hwctx = (AVHWDeviceContext *)g_hw_dev->data;
    AVVAAPIDeviceContext *vactx = (AVVAAPIDeviceContext *)hwctx->hwctx;
    VASurfaceID sid = (VASurfaceID)(uintptr_t)g_tmp_frame->data[3];

    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof(desc));
    // Composed single NV12 buffer -> straight to zwp_linux_dmabuf_v1!
    VAStatus vs = vaExportSurfaceHandle(
        vactx->display,
        sid,
        VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,
        &desc
    );
    if (vs != VA_STATUS_SUCCESS || desc.num_layers < 1 || desc.layers[0].num_planes < 2) {
        for (uint32_t i = 0; i < desc.num_objects && i < 4; i++) {
            if (desc.objects[i].fd >= 0) close(desc.objects[i].fd);
        }
        av_frame_unref(g_tmp_frame);
        return -4;
    }

    struct zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(g_dmabuf);
    uint32_t num_planes = desc.layers[0].num_planes;
    for (uint32_t p = 0; p < num_planes; p++) {
        uint32_t obj = desc.layers[0].object_index[p];
        uint64_t mod = desc.objects[obj].drm_format_modifier;
        zwp_linux_buffer_params_v1_add(
            params,
            desc.objects[obj].fd,
            p,
            desc.layers[0].offset[p],
            desc.layers[0].pitch[p],
            (uint32_t)(mod >> 32),
            (uint32_t)(mod & 0xffffffffu)
        );
    }

    struct wl_buffer *wb = zwp_linux_buffer_params_v1_create_immed(
        params,
        g_tmp_frame->width,
        g_tmp_frame->height,
        DRM_FORMAT_NV12,
        0
    );
    zwp_linux_buffer_params_v1_destroy(params);
    if (!wb) {
        for (uint32_t i = 0; i < desc.num_objects && i < 4; i++) {
            if (desc.objects[i].fd >= 0) close(desc.objects[i].fd);
        }
        av_frame_unref(g_tmp_frame);
        return -5;
    }

    slot->wl_buf = wb;
    av_frame_unref(slot->frame);
    av_frame_move_ref(slot->frame, g_tmp_frame);
    slot->num_fds = (int)(desc.num_objects < 4 ? desc.num_objects : 4);
    for (int i = 0; i < slot->num_fds; i++) slot->fds[i] = desc.objects[i].fd;
    slot->in_use = 1;

    wl_buffer_add_listener(wb, &g_buf_l, slot);
    wl_surface_attach(g_surf, wb, 0, 0);
    apply_viewport();
    wl_surface_damage_buffer(g_surf, 0, 0, slot->frame->width, slot->frame->height);

    if (!g_frame_cb_pending) {
        struct wl_callback *cb = wl_surface_frame(g_surf);
        wl_callback_add_listener(cb, &g_frame_l, NULL);
        g_frame_cb_pending = 1;
    }
    wl_surface_commit(g_surf);
    wl_display_flush(g_wl);
    g_frames++;

    int64_t iv = frame_interval_ns();
    int64_t after = mono_ns();
    if (g_next_due_ns == 0 || (after - g_next_due_ns) > (iv * 2)) {
        g_next_due_ns = after + iv;
    } else {
        g_next_due_ns += iv;
    }
    return 0;
}

int32_t purr_dmabuf_wait(int32_t timeout_ms) {
    if (g_stop) return -2;
    if (timeout_ms > 0) {
        int32_t cap = (int32_t)(1000 / timeout_ms);
        if (cap >= 1 && cap <= 240 && g_live_fps == 0) g_cap_fps = cap;
    }
    int32_t wait_ms = timeout_ms > 0 ? timeout_ms : 33;
    if (g_frame_cb_pending) {
        // Wait for compositor vblank callback instead of busy-spinning.
        if (wait_ms < 8) wait_ms = 16;
    } else if (g_next_due_ns > 0) {
        int64_t rem_ns = g_next_due_ns - mono_ns();
        if (rem_ns <= 0) {
            wait_ms = 1;
        } else {
            int64_t rem_ms = (rem_ns + 999999LL) / 1000000LL;
            if (rem_ms > 2000) rem_ms = 2000;
            wait_ms = (int32_t)rem_ms;
        }
    }
    struct pollfd pfds[2];
    pfds[0].fd = STDIN_FILENO;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    pfds[1].fd = wl_display_get_fd(g_wl);
    pfds[1].events = POLLIN;
    pfds[1].revents = 0;

    int pr = poll(pfds, 2, wait_ms);
    if (g_stop) return -2;
    if (pr <= 0) return 0;
    if (pfds[1].revents & POLLIN) wl_display_dispatch(g_wl);
    if (pfds[0].revents & POLLHUP) return -2;
    if (pfds[0].revents & POLLIN) {
        char buf[256];
        ssize_t n = read(STDIN_FILENO, buf, sizeof(buf) - 1);
        if (n <= 0) return -2;
        buf[n] = '\0';
        char *save = NULL;
        for (char *line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
            if (strncmp(line, "quit", 4) == 0) return -2;
            if (strncmp(line, "fps ", 4) == 0) {
                int f = atoi(line + 4);
                if (f >= 15 && f <= 240) {
                    g_live_fps = f;
                    g_cap_fps = f;
                    g_next_due_ns = mono_ns();
                }
            }
        }
    }
    return 0;
}

int32_t purr_dmabuf_live_fps(void) { return g_live_fps; }

uint64_t purr_dmabuf_frames(void) { return g_frames; }

void purr_dmabuf_shutdown(void) {
    for (int i = 0; i < RING_SIZE; i++) {
        release_slot(&g_ring[i]);
        if (g_ring[i].frame) av_frame_free(&g_ring[i].frame);
    }
    if (g_tmp_frame) av_frame_free(&g_tmp_frame);
    if (g_pkt) av_packet_free(&g_pkt);
    if (g_dec) avcodec_free_context(&g_dec);
    if (g_hw_dev) av_buffer_unref(&g_hw_dev);
    if (g_fmt) avformat_close_input(&g_fmt);
    if (g_layer_surf) { zwlr_layer_surface_v1_destroy(g_layer_surf); g_layer_surf = NULL; }
    if (g_xdg_top) { xdg_toplevel_destroy(g_xdg_top); g_xdg_top = NULL; }
    if (g_xdg_surf) { xdg_surface_destroy(g_xdg_surf); g_xdg_surf = NULL; }
    if (g_viewport) { wp_viewport_destroy(g_viewport); g_viewport = NULL; }
    if (g_viewporter) { wp_viewporter_destroy(g_viewporter); g_viewporter = NULL; }
    if (g_output) { wl_output_destroy(g_output); g_output = NULL; }
    if (g_surf) { wl_surface_destroy(g_surf); g_surf = NULL; }
    if (g_layer_shell) { zwlr_layer_shell_v1_destroy(g_layer_shell); g_layer_shell = NULL; }
    if (g_xdg_base) { xdg_wm_base_destroy(g_xdg_base); g_xdg_base = NULL; }
    if (g_dmabuf) { zwp_linux_dmabuf_v1_destroy(g_dmabuf); g_dmabuf = NULL; }
    if (g_comp) { wl_compositor_destroy(g_comp); g_comp = NULL; }
    if (g_wl) { wl_display_disconnect(g_wl); g_wl = NULL; }
}
