#define _GNU_SOURCE
#include "protocols/linux-dmabuf-v1-client-protocol.h"
#include "protocols/viewporter-client-protocol.h"
#include "protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "protocols/xdg-shell-client-protocol.h"

#include <dirent.h>
#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
#include <libavutil/pixfmt.h>
#include <libdrm/drm_fourcc.h>
#include <libswscale/swscale.h>
#include <malloc.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drmcommon.h>
#include <wayland-client.h>

// Wayland video renderer: prefers zero-EGL VA-API (auto-probing /dev/dri/renderD*)
// -> DRM PRIME 2 DMA-BUF (NV12), and falls back cleanly to multi-threaded FFmpeg
// software decode + SWS_BICUBIC -> wl_shm (XRGB8888) when VA-API is unavailable.

#define RING_SIZE 3
#define MAX_OUTPUTS 8

typedef struct {
    struct wl_output *out;
    uint32_t reg_name;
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
    int32_t dst_w, dst_h;
    int has_dst;
    int configured;
    int frame_cb_pending;
} TargetSurf;

typedef struct {
    struct wl_buffer *wl_bufs[MAX_OUTPUTS];
    int num_bufs;
    AVFrame *frame;
    int fds[MAX_OUTPUTS][4];
    int num_fds[MAX_OUTPUTS];
    int released[MAX_OUTPUTS];
    int in_use;
} BufferSlot;

typedef struct {
    BufferSlot *slot;
    int target_idx;
} BufRef;

static struct wl_display *g_wl = NULL;
static struct wl_registry *g_reg = NULL;
static struct wl_compositor *g_comp = NULL;
static struct zwp_linux_dmabuf_v1 *g_dmabuf = NULL;
static struct wl_shm *g_shm = NULL;
static struct wp_viewporter *g_viewporter = NULL;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static struct xdg_wm_base *g_xdg_base = NULL;

static int g_use_shm = 0;
static struct SwsContext *g_sws = NULL;
static int g_sws_w = 0, g_sws_h = 0, g_sws_fmt = -1;
static int g_shm_fd = -1;
static uint8_t *g_shm_ptr = NULL;
static size_t g_shm_size = 0;
static struct wl_shm_pool *g_shm_pool = NULL;
static struct wl_buffer *g_shm_buf = NULL;

static OutInfo g_outs[MAX_OUTPUTS];
static int g_num_outs = 0;
static TargetSurf g_targets[MAX_OUTPUTS];
static int g_num_targets = 0;
static char g_arrange[16] = "duplicate";
static int g_monitor_idx = -1;
static char g_connector[64] = "";

static AVFormatContext *g_fmt = NULL;
static AVCodecContext *g_dec = NULL;
static AVBufferRef *g_hw_dev = NULL;
static AVPacket *g_pkt = NULL;
static AVFrame *g_tmp_frame = NULL;
static AVFrame *g_last_frame = NULL;
static int g_stream_idx = -1;
static enum AVPixelFormat g_hw_pix_fmt = AV_PIX_FMT_NONE;

static BufferSlot g_ring[RING_SIZE];
static BufRef g_refs[RING_SIZE][MAX_OUTPUTS];
static int g_surface_kind = 0; // 1=layer_shell, 2=xdg_toplevel
static uint64_t g_frames = 0;
static int g_nv12_seen = 0;
static int32_t g_live_fps = 0;
static int32_t g_cap_fps = 0; // 0 = uncapped native source FPS
static double g_src_fps = 30.0;
static double g_time_base = 1.0 / 30.0;
static double g_base_pts_sec = -1.0;
static int64_t g_base_mono_ns = 0;
static int64_t g_last_present_ns = 0;
static int64_t g_last_pts_us = -1;
static int64_t g_seek_target_us = -1;
static int64_t g_next_due_ns = 0;
static int g_paused = 0;
static char g_video_path[1024] = "";
static volatile sig_atomic_t g_stop = 0;

// Optional headless memfd + SCM_RIGHTS frame-feed mode (used by KDE Plasma 6 QML bridge
// so Blood purrallax-video handles all decoding while keeping desktop icons visible).
#define FEED_MAGIC 0x50555252u
#define FEED_MSG_INIT 1u
#define FEED_MSG_FRAME 2u
#define FEED_MSG_DMABUF 3u

typedef struct {
    uint32_t magic;
    uint32_t kind;
    uint32_t w;
    uint32_t h;
    uint32_t stride; // row bytes for INIT; slot (0/1) for FRAME; fourcc for DMABUF
    uint32_t seq;
    uint32_t num_objs;
    uint32_t num_planes;
    uint32_t offsets[4];
    uint32_t pitches[4];
    uint32_t obj_idx[4];
    uint32_t mod_lo[4];
    uint32_t mod_hi[4];
} FeedPacket;

static int g_feed_mode = 0;
static char g_feed_sock[256] = "";
static int g_feed_fd = -1;
static int g_feed_shm_fd = -1;
static uint8_t *g_feed_shm_ptr = NULL;
static size_t g_feed_shm_size = 0;
static int g_feed_w = 0;
static int g_feed_h = 0;
static int g_feed_stride = 0;
static int g_feed_slot = 0;
static uint32_t g_feed_seq = 0;
static int g_feed_sent_init = 0;
static AVFrame *g_feed_sw_frame = NULL;

static void feed_close_conn(void) {
    if (g_feed_fd >= 0) {
        close(g_feed_fd);
        g_feed_fd = -1;
    }
    g_feed_sent_init = 0;
}

static void feed_free_shm(void) {
    if (g_feed_shm_ptr && g_feed_shm_ptr != MAP_FAILED) {
        munmap(g_feed_shm_ptr, g_feed_shm_size);
        g_feed_shm_ptr = NULL;
    }
    g_feed_shm_size = 0;
    if (g_feed_shm_fd >= 0) {
        close(g_feed_shm_fd);
        g_feed_shm_fd = -1;
    }
    g_feed_w = 0;
    g_feed_h = 0;
    g_feed_stride = 0;
    g_feed_sent_init = 0;
}

static int feed_send_pkt_fds(const FeedPacket *pkt, const int *fds, int nfds) {
    if (g_feed_fd < 0) return -1;
    struct iovec iov = { .iov_base = (void *)pkt, .iov_len = sizeof(*pkt) };
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    char cbuf[CMSG_SPACE(sizeof(int) * 4)];
    if (fds && nfds > 0) {
        if (nfds > 4) nfds = 4;
        memset(cbuf, 0, sizeof(cbuf));
        msg.msg_control = cbuf;
        msg.msg_controllen = CMSG_SPACE((size_t)nfds * sizeof(int));
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN((size_t)nfds * sizeof(int));
        memcpy(CMSG_DATA(cm), fds, (size_t)nfds * sizeof(int));
    }
    ssize_t n = sendmsg(g_feed_fd, &msg, MSG_NOSIGNAL);
    if (n != (ssize_t)sizeof(*pkt)) {
        feed_close_conn();
        return -1;
    }
    return 0;
}

static int feed_send_pkt(const FeedPacket *pkt, int fd_to_send) {
    if (fd_to_send >= 0) return feed_send_pkt_fds(pkt, &fd_to_send, 1);
    return feed_send_pkt_fds(pkt, NULL, 0);
}

static int feed_ensure_conn(void) {
    if (g_feed_fd >= 0) return 0;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(g_feed_sock) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    strcpy(addr.sun_path, g_feed_sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    g_feed_fd = fd;
    g_feed_sent_init = 0;
    return 0;
}

static int feed_ensure_shm(int w, int h) {
    int stride = w * 4;
    size_t need = (size_t)stride * (size_t)h * 2u;
    if (g_feed_shm_fd >= 0 && g_feed_w == w && g_feed_h == h && g_feed_shm_size == need)
        return 0;
    feed_free_shm();
    g_feed_shm_fd = memfd_create("purrallax-kde-shm", MFD_CLOEXEC);
    if (g_feed_shm_fd < 0) return -1;
    if (ftruncate(g_feed_shm_fd, (off_t)need) < 0) { feed_free_shm(); return -1; }
    g_feed_shm_ptr = (uint8_t *)mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, g_feed_shm_fd, 0);
    if (g_feed_shm_ptr == MAP_FAILED) { g_feed_shm_ptr = NULL; feed_free_shm(); return -1; }
    g_feed_shm_size = need;
    g_feed_w = w;
    g_feed_h = h;
    g_feed_stride = stride;
    return 0;
}

static void resolve_runtime_file(const char *name, char *out, size_t cap) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] != '\0') {
        snprintf(out, cap, "%s/%s", xdg, name);
    } else {
        snprintf(out, cap, "/tmp/%s-%ld", name, (long)getuid());
    }
}

static void resolve_per_output_file(const char *stem, const char *ext, char *out, size_t cap) {
    char name[160];
    if (g_connector[0]) {
        snprintf(name, sizeof(name), "%s-%s%s", stem, g_connector, ext);
    } else if (g_monitor_idx >= 0) {
        snprintf(name, sizeof(name), "%s-m%d%s", stem, g_monitor_idx, ext);
    } else {
        snprintf(name, sizeof(name), "%s%s", stem, ext);
    }
    resolve_runtime_file(name, out, cap);
}

static void load_resume_state(const char *video_path) {
    g_seek_target_us = -1;
    char path[512];
    resolve_per_output_file("purrallax-resume", ".state", path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line1[64], line2[1024];
    if (fgets(line1, sizeof(line1), f) && fgets(line2, sizeof(line2), f)) {
        line2[strcspn(line2, "\r\n")] = '\0';
        long long pts_us = atoll(line1);
        if (pts_us > 0 && strcmp(line2, video_path) == 0) {
            g_seek_target_us = (int64_t)pts_us;
        }
    }
    fclose(f);
}

static void save_paused_ppm(void) {
    if (!g_last_frame) return;
    AVFrame *src = g_last_frame;
    AVFrame *sw = NULL;
    if (src->format == AV_PIX_FMT_VAAPI) {
        sw = av_frame_alloc();
        if (!sw) return;
        if (av_hwframe_transfer_data(sw, src, 0) < 0) {
            av_frame_free(&sw);
            return;
        }
        src = sw;
    }
    int fw = src->width, fh = src->height;
    if (fw <= 0 || fh <= 0) {
        if (sw) av_frame_free(&sw);
        return;
    }
    int dw = fw, dh = fh;
    if (dw > 1920) {
        dh = (int)(((double)fh * 1920.0) / (double)fw);
        dw = 1920;
        if (dh < 2) dh = 2;
    }
    struct SwsContext *ctx = sws_getContext(fw, fh, (enum AVPixelFormat)src->format,
                                            dw, dh, AV_PIX_FMT_RGB24, SWS_BILINEAR, NULL, NULL, NULL);
    if (!ctx) {
        if (sw) av_frame_free(&sw);
        return;
    }
    size_t row = (size_t)dw * 3;
    uint8_t *rgb = (uint8_t *)malloc(row * (size_t)dh);
    if (rgb) {
        uint8_t *dst_d[4] = { rgb, NULL, NULL, NULL };
        int dst_l[4] = { (int)row, 0, 0, 0 };
        sws_scale(ctx, (const uint8_t *const *)src->data, src->linesize, 0, fh, dst_d, dst_l);
        char out[512], tmp[560];
        resolve_per_output_file("purrallax-paused", ".ppm", out, sizeof(out));
        snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", out, (long)getpid());
        FILE *f = fopen(tmp, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", dw, dh);
            (void)fwrite(rgb, 1, row * (size_t)dh, f);
            fclose(f);
            rename(tmp, out);
        }
        free(rgb);
    }
    sws_freeContext(ctx);
    if (sw) av_frame_free(&sw);
    malloc_trim(0);
}

static void save_resume_state(void) {
    if (g_video_path[0] == '\0' || g_last_pts_us < 0) return;
    char out[512], tmp[560];
    resolve_per_output_file("purrallax-resume", ".state", out, sizeof(out));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", out, (long)getpid());
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "%lld\n%s\n", (long long)g_last_pts_us, g_video_path);
        fclose(f);
        rename(tmp, out);
    }
    save_paused_ppm();
}

static double frame_pts_sec(const AVFrame *fr) {
    if (!fr) return -1.0;
    int64_t ts = fr->best_effort_timestamp;
    if (ts == AV_NOPTS_VALUE) ts = fr->pts;
    if (ts == AV_NOPTS_VALUE) return -1.0;
    return (double)ts * g_time_base;
}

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
        g_monitor_idx = -1;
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
        } else if (strncmp(line, "monitor=", 8) == 0 && !g_connector[0] && !(env_m && *env_m)) {
            g_monitor_idx = atoi(line + 8);
        }
    }
    fclose(f);
}

static int64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int64_t frame_interval_ns(void) {
    double cap = (g_live_fps >= 1 && g_live_fps <= 240)
        ? (double)g_live_fps
        : ((g_cap_fps >= 1 && g_cap_fps <= 240) ? (double)g_cap_fps : 0.0);
    double src = (g_src_fps >= 1.0 && g_src_fps <= 240.0) ? g_src_fps : 30.0;
    double eff = (cap > 0.0 && cap < src) ? cap : src;
    return (int64_t)(1000000000.0 / eff);
}

static void on_sig(int s) { (void)s; g_stop = 1; }

static void on_ping(void *d, struct xdg_wm_base *wm, uint32_t s) { (void)d; xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener g_wm_l = { .ping = on_ping };

static void on_xdg_cfg(void *d, struct xdg_surface *s, uint32_t serial) {
    TargetSurf *t = (TargetSurf *)d;
    xdg_surface_ack_configure(s, serial);
    if (t) t->configured = 1;
}
static const struct xdg_surface_listener g_xdg_l = { .configure = on_xdg_cfg };

static void apply_viewport(TargetSurf *t) {
    if (t->viewport && t->dst_w > 0 && t->dst_h > 0) {
        wp_viewport_set_destination(t->viewport, t->dst_w, t->dst_h);
    }
}

static void on_out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t tr) {
    OutInfo *oi = (OutInfo *)d;
    (void)o; (void)pw; (void)ph; (void)sp; (void)mk; (void)md; (void)tr;
    if (oi) { oi->x = x; oi->y = y; }
}
static void on_out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t r) {
    OutInfo *oi = (OutInfo *)d;
    (void)o; (void)r;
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

static void on_top_cfg(void *d, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *st) {
    TargetSurf *t = (TargetSurf *)d;
    (void)top; (void)st;
    if (t && !t->has_dst && w > 0 && h > 0) {
        t->dst_w = w;
        t->dst_h = h;
        apply_viewport(t);
    }
}
static void on_top_cls(void *d, struct xdg_toplevel *top) { (void)d; (void)top; g_stop = 1; }
static const struct xdg_toplevel_listener g_top_l = { .configure = on_top_cfg, .close = on_top_cls };

static void on_layer_cfg(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t s, uint32_t w, uint32_t h) {
    TargetSurf *t = (TargetSurf *)d;
    if (t && w > 0 && h > 0) {
        t->dst_w = (int32_t)w;
        t->dst_h = (int32_t)h;
        apply_viewport(t);
    }
    zwlr_layer_surface_v1_ack_configure(ls, s);
    if (t) t->configured = 1;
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
        else g_nv12_seen = 1;
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        g_shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        g_layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        g_xdg_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(g_xdg_base, &g_wm_l, NULL);
    } else if (strcmp(iface, wp_viewporter_interface.name) == 0) {
        g_viewporter = (struct wp_viewporter *)wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && g_num_outs < MAX_OUTPUTS) {
        OutInfo *oi = &g_outs[g_num_outs++];
        memset(oi, 0, sizeof(*oi));
        oi->reg_name = name;
        uint32_t ov = ver >= 4 ? 4 : (ver < 2 ? ver : 2);
        oi->out = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, ov);
        wl_output_add_listener(oi->out, &g_out_l, oi);
    }
}
static void on_global_rm(void *d, struct wl_registry *reg, uint32_t name) {
    (void)d; (void)reg;
    for (int i = 0; i < g_num_outs; i++) {
        if (g_outs[i].reg_name == name) {
            if (g_connector[0] && strcmp(g_outs[i].name, g_connector) == 0) {
                /* Pinned monitor was unplugged: exit cleanly instead of falling back onto Display 1. */
                g_stop = 1;
            }
            break;
        }
    }
}
static const struct wl_registry_listener g_reg_l = { .global = on_global, .global_remove = on_global_rm };

static void release_slot(BufferSlot *slot) {
    for (int t = 0; t < slot->num_bufs; t++) {
        if (slot->wl_bufs[t]) { wl_buffer_destroy(slot->wl_bufs[t]); slot->wl_bufs[t] = NULL; }
        for (int i = 0; i < slot->num_fds[t]; i++) {
            if (slot->fds[t][i] >= 0) { close(slot->fds[t][i]); slot->fds[t][i] = -1; }
        }
        slot->num_fds[t] = 0;
        slot->released[t] = 0;
    }
    slot->num_bufs = 0;
    if (slot->frame) av_frame_unref(slot->frame);
    slot->in_use = 0;
}

static void on_buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    BufRef *ref = (BufRef *)data;
    BufferSlot *slot = ref->slot;
    int ti = ref->target_idx;
    if (slot->wl_bufs[ti]) { wl_buffer_destroy(slot->wl_bufs[ti]); slot->wl_bufs[ti] = NULL; }
    for (int i = 0; i < slot->num_fds[ti]; i++) {
        if (slot->fds[ti][i] >= 0) { close(slot->fds[ti][i]); slot->fds[ti][i] = -1; }
    }
    slot->num_fds[ti] = 0;
    slot->released[ti] = 1;
    int all_done = 1;
    for (int i = 0; i < slot->num_bufs; i++) {
        if (!slot->released[i]) { all_done = 0; break; }
    }
    if (all_done) {
        slot->num_bufs = 0;
        if (slot->frame) av_frame_unref(slot->frame);
        slot->in_use = 0;
    }
}
static const struct wl_buffer_listener g_buf_l = { .release = on_buf_release };

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    TargetSurf *t = (TargetSurf *)data;
    (void)time;
    wl_callback_destroy(cb);
    if (t) t->frame_cb_pending = 0;
}
static const struct wl_callback_listener g_frame_l = { .done = on_frame_done };

static enum AVPixelFormat get_vaapi_fmt(AVCodecContext *ctx, const enum AVPixelFormat *fmts) {
    (void)ctx;
    for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
        if (*p == g_hw_pix_fmt) return *p;
    }
    return AV_PIX_FMT_NONE;
}

static void create_target(int idx, struct wl_output *target_out, int32_t dst_w, int32_t dst_h, int has_dst, const char *title) {
    TargetSurf *t = &g_targets[idx];
    memset(t, 0, sizeof(*t));
    t->dst_w = dst_w > 0 ? dst_w : 1920;
    t->dst_h = dst_h > 0 ? dst_h : 1080;
    t->has_dst = has_dst;
    t->surf = wl_compositor_create_surface(g_comp);
    struct wl_region *empty_reg = wl_compositor_create_region(g_comp);
    if (empty_reg) {
        wl_surface_set_input_region(t->surf, empty_reg);
        wl_region_destroy(empty_reg);
    }
    if (g_viewporter) {
        t->viewport = wp_viewporter_get_viewport(g_viewporter, t->surf);
        apply_viewport(t);
    }
    if (g_layer_shell) {
        g_surface_kind = 1;
        t->layer_surf = zwlr_layer_shell_v1_get_layer_surface(
            g_layer_shell, t->surf, target_out, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "purrallax-dmabuf"
        );
        zwlr_layer_surface_v1_set_anchor(t->layer_surf,
            ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_exclusive_zone(t->layer_surf, -1);
        zwlr_layer_surface_v1_set_keyboard_interactivity(t->layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        zwlr_layer_surface_v1_add_listener(t->layer_surf, &g_layer_l, t);
    } else {
        g_surface_kind = 2;
        t->xdg_surf = xdg_wm_base_get_xdg_surface(g_xdg_base, t->surf);
        xdg_surface_add_listener(t->xdg_surf, &g_xdg_l, t);
        t->xdg_top = xdg_surface_get_toplevel(t->xdg_surf);
        xdg_toplevel_set_app_id(t->xdg_top, "purrallax-render");
        xdg_toplevel_set_title(t->xdg_top, title);
        xdg_toplevel_add_listener(t->xdg_top, &g_top_l, t);
    }
    wl_surface_commit(t->surf);
}

static int try_open_vaapi(const AVCodec *codec, AVStream *st) {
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
    if (!found_va) return -1;
    if (!g_feed_mode && (!g_dmabuf || !g_nv12_seen)) return -1;

    // Auto-probe /dev/dri/renderD* (with PURR_DRM_DEVICE override)
    const char *env_dev = getenv("PURR_DRM_DEVICE");
    if (env_dev && *env_dev) {
        if (av_hwdevice_ctx_create(&g_hw_dev, AV_HWDEVICE_TYPE_VAAPI, env_dev, NULL, 0) < 0) return -1;
    } else {
        int opened = 0;
        for (int n = 128; n < 144; n++) {
            char dev[64];
            snprintf(dev, sizeof(dev), "/dev/dri/renderD%d", n);
            if (access(dev, R_OK | W_OK) != 0) continue;
            if (av_hwdevice_ctx_create(&g_hw_dev, AV_HWDEVICE_TYPE_VAAPI, dev, NULL, 0) == 0) {
                opened = 1;
                break;
            }
        }
        if (!opened) return -1;
    }

    g_dec = avcodec_alloc_context3(codec);
    if (!g_dec) { av_buffer_unref(&g_hw_dev); return -1; }
    if (avcodec_parameters_to_context(g_dec, st->codecpar) < 0) {
        avcodec_free_context(&g_dec);
        av_buffer_unref(&g_hw_dev);
        return -1;
    }
    g_dec->thread_count = 1;
    g_dec->hw_device_ctx = av_buffer_ref(g_hw_dev);
    g_dec->get_format = get_vaapi_fmt;
    if (avcodec_open2(g_dec, codec, NULL) < 0) {
        avcodec_free_context(&g_dec);
        av_buffer_unref(&g_hw_dev);
        return -1;
    }
    return 0;
}

static int open_sw_decoder(const AVCodec *codec, AVStream *st) {
    if (!g_feed_mode && !g_shm) return -1;
    g_dec = avcodec_alloc_context3(codec);
    if (!g_dec) return -1;
    if (avcodec_parameters_to_context(g_dec, st->codecpar) < 0) {
        avcodec_free_context(&g_dec);
        return -1;
    }
    // Auto multi-threaded full-quality decode for software fallback
    g_dec->thread_count = 0;
    if (avcodec_open2(g_dec, codec, NULL) < 0) {
        avcodec_free_context(&g_dec);
        return -1;
    }
    g_use_shm = 1;
    return 0;
}

static int ensure_shm_buffer(int w, int h) {
    size_t stride = (size_t)w * 4;
    size_t need = stride * (size_t)h;
    if (g_shm_buf && g_shm_size == need) return 0;
    if (g_shm_buf) { wl_buffer_destroy(g_shm_buf); g_shm_buf = NULL; }
    if (g_shm_pool) { wl_shm_pool_destroy(g_shm_pool); g_shm_pool = NULL; }
    if (g_shm_ptr && g_shm_ptr != MAP_FAILED) { munmap(g_shm_ptr, g_shm_size); g_shm_ptr = NULL; }
    if (g_shm_fd >= 0) { close(g_shm_fd); g_shm_fd = -1; }
    g_shm_fd = memfd_create("purrallax-vid-shm", MFD_CLOEXEC);
    if (g_shm_fd < 0) return -1;
    if (ftruncate(g_shm_fd, (off_t)need) < 0) { close(g_shm_fd); g_shm_fd = -1; return -1; }
    g_shm_ptr = (uint8_t *)mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, g_shm_fd, 0);
    if (g_shm_ptr == MAP_FAILED) { g_shm_ptr = NULL; close(g_shm_fd); g_shm_fd = -1; return -1; }
    g_shm_size = need;
    g_shm_pool = wl_shm_create_pool(g_shm, g_shm_fd, (int32_t)need);
    g_shm_buf = wl_shm_pool_create_buffer(g_shm_pool, 0, w, h, (int32_t)stride, WL_SHM_FORMAT_XRGB8888);
    return g_shm_buf ? 0 : -1;
}

int32_t purr_dmabuf_init(const char *video_path) {
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    read_display_conf();
    memset(g_ring, 0, sizeof(g_ring));
    for (int i = 0; i < RING_SIZE; i++) {
        for (int t = 0; t < MAX_OUTPUTS; t++) {
            for (int j = 0; j < 4; j++) g_ring[i].fds[t][j] = -1;
            g_refs[i][t].slot = &g_ring[i];
            g_refs[i][t].target_idx = t;
        }
    }

    const char *env_feed = getenv("PURR_FRAME_SOCK");
    struct wl_registry *reg = NULL;
    if (env_feed && env_feed[0] != '\0') {
        g_feed_mode = 1;
        strncpy(g_feed_sock, env_feed, sizeof(g_feed_sock) - 1);
        g_feed_sock[sizeof(g_feed_sock) - 1] = '\0';
        g_surface_kind = 3;
    } else {
        g_feed_mode = 0;
        g_wl = wl_display_connect(NULL);
        if (!g_wl) return -1;
        reg = wl_display_get_registry(g_wl);
        wl_registry_add_listener(reg, &g_reg_l, NULL);
        wl_display_roundtrip(g_wl);
        wl_display_roundtrip(g_wl);

        if (!g_comp || (!g_dmabuf && !g_shm) || (!g_layer_shell && !g_xdg_base)) {
            wl_registry_destroy(reg);
            return -2;
        }
    }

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
    g_time_base = (st->time_base.num > 0 && st->time_base.den > 0)
        ? av_q2d(st->time_base)
        : (1.0 / g_src_fps);
    g_base_pts_sec = -1.0;
    g_base_mono_ns = 0;
    g_last_present_ns = 0;
    g_last_pts_us = -1;
    g_next_due_ns = 0;
    g_paused = 0;
    strncpy(g_video_path, video_path, sizeof(g_video_path) - 1);
    g_video_path[sizeof(g_video_path) - 1] = '\0';
    load_resume_state(g_video_path);

    g_use_shm = 0;
    if (try_open_vaapi(codec, st) != 0) {
        if (open_sw_decoder(codec, st) != 0) return -10;
    }

    if (g_seek_target_us > 0 && g_time_base > 0.0) {
        int64_t target_tb = (int64_t)(((double)g_seek_target_us / 1000000.0) / g_time_base);
        av_seek_frame(g_fmt, g_stream_idx, target_tb, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(g_dec);
    }

    g_pkt = av_packet_alloc();
    g_tmp_frame = av_frame_alloc();
    g_last_frame = av_frame_alloc();
    if (g_feed_mode) g_feed_sw_frame = av_frame_alloc();
    if (!g_pkt || !g_tmp_frame || !g_last_frame) return -12;
    for (int i = 0; i < RING_SIZE; i++) {
        g_ring[i].frame = av_frame_alloc();
        if (!g_ring[i].frame) return -12;
    }
    malloc_trim(0);

    if (g_feed_mode) {
        (void)feed_ensure_conn();
        return g_surface_kind;
    }

    int target_out_idx = -1;
    if (g_connector[0]) {
        for (int attempt = 0; attempt < 20; attempt++) {
            for (int i = 0; i < g_num_outs; i++) {
                if (strcmp(g_outs[i].name, g_connector) == 0) {
                    target_out_idx = i;
                    break;
                }
            }
            if (target_out_idx >= 0 || g_stop) break;
            if (attempt < 19) {
                usleep(200000);
                wl_display_roundtrip(g_wl);
                wl_display_roundtrip(g_wl);
            }
        }
        // Never hijack monitor 0 (eDP-1) when a pinned connector is absent.
        if (target_out_idx < 0) {
            if (reg) { wl_registry_destroy(reg); reg = NULL; }
            return -13;
        }
    } else if (g_monitor_idx >= 0 && g_monitor_idx < g_num_outs) {
        target_out_idx = g_monitor_idx;
    }
    /* Keep registry alive so on_global_rm fires if a pinned monitor is unplugged. */
    g_reg = reg;
    reg = NULL;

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
        create_target(0, NULL, maxx - minx, maxy - miny, 1, "Purrallax Wallpaper Engine [span]");
        g_num_targets = 1;
    } else if (target_out_idx >= 0) {
        char title[96];
        OutInfo *oi = &g_outs[target_out_idx];
        if (oi->name[0])
            snprintf(title, sizeof(title), "Purrallax Wallpaper Engine [mon:%s]", oi->name);
        else
            snprintf(title, sizeof(title), "Purrallax Wallpaper Engine [mon:%d]", target_out_idx);
        create_target(0, oi->out, oi->w, oi->h, oi->has_mode, title);
        g_num_targets = 1;
    } else if (g_num_outs > 0) {
        for (int i = 0; i < g_num_outs; i++) {
            char title[96];
            OutInfo *oi = &g_outs[i];
            if (oi->name[0])
                snprintf(title, sizeof(title), "Purrallax Wallpaper Engine [mon:%s]", oi->name);
            else
                snprintf(title, sizeof(title), "Purrallax Wallpaper Engine [mon:%d]", i);
            create_target(i, oi->out, oi->w, oi->h, oi->has_mode, title);
        }
        g_num_targets = g_num_outs;
    } else {
        create_target(0, NULL, 1920, 1080, 0, "Purrallax Wallpaper Engine");
        g_num_targets = 1;
    }

    for (int r = 0; r < 10; r++) {
        int all_cfg = 1;
        for (int i = 0; i < g_num_targets; i++) {
            if (!g_targets[i].configured) { all_cfg = 0; break; }
        }
        if (all_cfg) break;
        wl_display_roundtrip(g_wl);
    }
    return g_surface_kind;
}

static int any_frame_pending(void) {
    for (int i = 0; i < g_num_targets; i++) {
        if (g_targets[i].frame_cb_pending) return 1;
    }
    return 0;
}

static BufferSlot *find_free_slot(void) {
    for (int i = 0; i < RING_SIZE; i++) {
        if (!g_ring[i].in_use) return &g_ring[i];
    }
    return NULL;
}

int32_t purr_dmabuf_present_next(void) {
    if (g_stop) return -2;
    if (g_wl) wl_display_dispatch_pending(g_wl);
    if (g_paused) return 0;
    if (!g_feed_mode && any_frame_pending()) return 0;

    int64_t now = mono_ns();
    if (g_next_due_ns > 0 && now < g_next_due_ns) return 0;

    // After overview / app-drawer / workspace switch / compositor stall, rebase the
    // PTS clock so playback resumes smoothly at 1.0x instead of fast-forwarding.
    if (g_last_present_ns > 0 && (now - g_last_present_ns) > 250000000LL) {
        g_base_pts_sec = -1.0;
        g_base_mono_ns = now;
        g_next_due_ns = now;
    }

    BufferSlot *slot = NULL;
    if (!g_feed_mode) {
        slot = find_free_slot();
        if (!slot) {
            wl_display_dispatch(g_wl);
            slot = find_free_slot();
            if (!slot) return 0;
        }
    }

    int got = 0;
    int wrapped = 0;
    int max_iters = (g_seek_target_us > 0) ? 1024 : 256;
    int skips = 0;
    double target_pts_sec = -1.0;
    if (g_seek_target_us <= 0 && g_base_pts_sec >= 0.0) {
        double elapsed = (double)(now - g_base_mono_ns) / 1000000000.0;
        if (elapsed > 0.0) target_pts_sec = g_base_pts_sec + elapsed;
    }
    for (int tries = 0; tries < max_iters; tries++) {
        int r = avcodec_receive_frame(g_dec, g_tmp_frame);
        if (r == 0) {
            double pts = frame_pts_sec(g_tmp_frame);
            // Resume from exact paused frame: drop frames before g_seek_target_us.
            if (g_seek_target_us > 0 && pts >= 0.0) {
                int64_t pts_us = (int64_t)(pts * 1000000.0);
                if (pts_us + 2000 < g_seek_target_us && !wrapped && skips < 320) {
                    av_frame_unref(g_tmp_frame);
                    skips++;
                    continue;
                }
                g_seek_target_us = -1;
                g_base_pts_sec = pts;
                g_base_mono_ns = now;
            } else if (pts >= 0.0 && target_pts_sec >= 0.0) {
                // Keep exact 1.0x speed under any FPS cap; rebase on large stalls (>0.35s)
                // so returning from overview/app-drawer never fast-forwards the video.
                if (pts < g_base_pts_sec - 0.5 || pts > target_pts_sec + 1.5 || (target_pts_sec - pts) > 0.35) {
                    g_base_pts_sec = pts;
                    g_base_mono_ns = now;
                    target_pts_sec = pts;
                } else if (pts + 0.004 < target_pts_sec && skips < 16) {
                    av_frame_unref(g_tmp_frame);
                    skips++;
                    continue;
                }
            } else if (pts >= 0.0 && g_base_pts_sec < 0.0) {
                g_base_pts_sec = pts;
                g_base_mono_ns = now;
            }
            if (pts >= 0.0) g_last_pts_us = (int64_t)(pts * 1000000.0);
            got = 1;
            break;
        }
        if (r == AVERROR_EOF) {
            av_seek_frame(g_fmt, g_stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(g_dec);
            g_base_pts_sec = -1.0;
            g_seek_target_us = -1;
            target_pts_sec = -1.0;
            wrapped = 1;
            continue;
        }
        if (av_read_frame(g_fmt, g_pkt) < 0) {
            av_seek_frame(g_fmt, g_stream_idx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(g_dec);
            g_base_pts_sec = -1.0;
            g_seek_target_us = -1;
            target_pts_sec = -1.0;
            wrapped = 1;
            continue;
        }
        if (g_pkt->stream_index == g_stream_idx) {
            avcodec_send_packet(g_dec, g_pkt);
        }
        av_packet_unref(g_pkt);
    }
    if (!got) return -3;
    if (g_last_frame) {
        av_frame_unref(g_last_frame);
        (void)av_frame_ref(g_last_frame, g_tmp_frame);
    }

    if (g_feed_mode) {
        // Primary zero-copy path: export VA-API surface directly as DRM PRIME 2 NV12 DMA-BUF.
        // Zero av_hwframe_transfer_data, zero sws_scale, zero memfd, zero CPU pixel copy!
        if (g_tmp_frame->format == AV_PIX_FMT_VAAPI && g_hw_dev && feed_ensure_conn() == 0) {
            AVHWDeviceContext *hwctx = (AVHWDeviceContext *)g_hw_dev->data;
            AVVAAPIDeviceContext *vactx = (AVVAAPIDeviceContext *)hwctx->hwctx;
            VASurfaceID sid = (VASurfaceID)(uintptr_t)g_tmp_frame->data[3];
            VADRMPRIMESurfaceDescriptor desc;
            memset(&desc, 0, sizeof(desc));
            VAStatus vs = vaExportSurfaceHandle(
                vactx->display, sid,
                VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_COMPOSED_LAYERS,
                &desc
            );
            if (vs == VA_STATUS_SUCCESS && desc.num_layers >= 1 && desc.layers[0].num_planes >= 2) {
                FeedPacket dp;
                memset(&dp, 0, sizeof(dp));
                dp.magic = FEED_MAGIC;
                dp.kind = FEED_MSG_DMABUF;
                dp.w = (uint32_t)g_tmp_frame->width;
                dp.h = (uint32_t)g_tmp_frame->height;
                dp.stride = DRM_FORMAT_NV12;
                dp.seq = ++g_feed_seq;
                int nobj = (int)(desc.num_objects < 4 ? desc.num_objects : 4);
                int npl = (int)(desc.layers[0].num_planes < 4 ? desc.layers[0].num_planes : 4);
                dp.num_objs = (uint32_t)nobj;
                dp.num_planes = (uint32_t)npl;
                int fds[4] = {-1, -1, -1, -1};
                for (int o = 0; o < nobj; o++) fds[o] = desc.objects[o].fd;
                for (int p = 0; p < npl; p++) {
                    uint32_t oi = desc.layers[0].object_index[p];
                    uint64_t mod = (oi < desc.num_objects) ? desc.objects[oi].drm_format_modifier : 0;
                    dp.offsets[p] = desc.layers[0].offset[p];
                    dp.pitches[p] = desc.layers[0].pitch[p];
                    dp.obj_idx[p] = oi;
                    dp.mod_lo[p] = (uint32_t)(mod & 0xffffffffu);
                    dp.mod_hi[p] = (uint32_t)(mod >> 32);
                }
                int rc = feed_send_pkt_fds(&dp, fds, nobj);
                for (uint32_t i = 0; i < desc.num_objects && i < 4; i++) {
                    if (desc.objects[i].fd >= 0) close(desc.objects[i].fd);
                }
                if (rc == 0) {
                    av_frame_unref(g_tmp_frame);
                    g_frames++;
                    int64_t iv = frame_interval_ns();
                    int64_t after = mono_ns();
                    g_last_present_ns = after;
                    if (g_next_due_ns == 0 || (after - g_next_due_ns) > (iv * 2)) g_next_due_ns = after + iv;
                    else g_next_due_ns += iv;
                    return 0;
                }
            } else {
                for (uint32_t i = 0; i < desc.num_objects && i < 4; i++) {
                    if (desc.objects[i].fd >= 0) close(desc.objects[i].fd);
                }
            }
        }
        // Fallback: memfd BGRA software path (used when VA-API is unavailable).
        AVFrame *src = g_tmp_frame;
        if (src->format == AV_PIX_FMT_VAAPI) {
            if (!g_feed_sw_frame) g_feed_sw_frame = av_frame_alloc();
            av_frame_unref(g_feed_sw_frame);
            if (av_hwframe_transfer_data(g_feed_sw_frame, src, 0) < 0) {
                av_frame_unref(g_tmp_frame);
                return 0;
            }
            src = g_feed_sw_frame;
        }
        int sw = src->width, sh = src->height;
        int dw = sw, dh = sh;
        if (dw > 1920) {
            dh = (int)(((double)sh * 1920.0) / (double)sw);
            dw = 1920;
            if (dh < 2) dh = 2;
        }
        if (dw > 0 && dh > 0 && feed_ensure_shm(dw, dh) == 0) {
            if (!g_sws || g_sws_w != sw || g_sws_h != sh || g_sws_fmt != src->format) {
                if (g_sws) sws_freeContext(g_sws);
                g_sws = sws_getContext(sw, sh, (enum AVPixelFormat)src->format,
                                       dw, dh, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, NULL, NULL, NULL);
                g_sws_w = sw; g_sws_h = sh; g_sws_fmt = src->format;
            }
            if (g_sws) {
                int sidx = g_feed_slot & 1;
                size_t slot_bytes = (size_t)g_feed_stride * (size_t)dh;
                uint8_t *dst_ptr = g_feed_shm_ptr + (size_t)sidx * slot_bytes;
                uint8_t *dst_data[4] = { dst_ptr, NULL, NULL, NULL };
                int dst_lines[4] = { g_feed_stride, 0, 0, 0 };
                sws_scale(g_sws, (const uint8_t *const *)src->data, src->linesize,
                          0, sh, dst_data, dst_lines);
                if (feed_ensure_conn() == 0) {
                    if (!g_feed_sent_init) {
                        FeedPacket init = { .magic = FEED_MAGIC, .kind = FEED_MSG_INIT, .w = (uint32_t)dw, .h = (uint32_t)dh, .stride = (uint32_t)g_feed_stride, .seq = 0 };
                        if (feed_send_pkt(&init, g_feed_shm_fd) == 0)
                            g_feed_sent_init = 1;
                    }
                    if (g_feed_sent_init) {
                        g_feed_seq++;
                        FeedPacket fp = { .magic = FEED_MAGIC, .kind = FEED_MSG_FRAME, .w = (uint32_t)dw, .h = (uint32_t)dh, .stride = (uint32_t)sidx, .seq = g_feed_seq };
                        (void)feed_send_pkt(&fp, -1);
                        g_feed_slot = sidx ^ 1;
                    }
                }
            }
        }
        av_frame_unref(g_tmp_frame);
        g_frames++;
        int64_t iv = frame_interval_ns();
        int64_t after = mono_ns();
        g_last_present_ns = after;
        if (g_next_due_ns == 0 || (after - g_next_due_ns) > (iv * 2)) g_next_due_ns = after + iv;
        else g_next_due_ns += iv;
        return 0;
    }

    if (g_use_shm) {
        int fw = g_tmp_frame->width;
        int fh = g_tmp_frame->height;
        if (fw <= 0 || fh <= 0 || ensure_shm_buffer(fw, fh) != 0) {
            av_frame_unref(g_tmp_frame);
            return -4;
        }
        if (!g_sws || g_sws_w != fw || g_sws_h != fh || g_sws_fmt != g_tmp_frame->format) {
            if (g_sws) sws_freeContext(g_sws);
            g_sws = sws_getContext(fw, fh, (enum AVPixelFormat)g_tmp_frame->format,
                                   fw, fh, AV_PIX_FMT_BGRA, SWS_BICUBIC, NULL, NULL, NULL);
            g_sws_w = fw; g_sws_h = fh; g_sws_fmt = g_tmp_frame->format;
        }
        if (!g_sws) { av_frame_unref(g_tmp_frame); return -4; }
        uint8_t *dst_data[4] = { g_shm_ptr, NULL, NULL, NULL };
        int dst_lines[4] = { fw * 4, 0, 0, 0 };
        sws_scale(g_sws, (const uint8_t *const *)g_tmp_frame->data, g_tmp_frame->linesize,
                  0, fh, dst_data, dst_lines);
        av_frame_unref(g_tmp_frame);

        for (int ti = 0; ti < g_num_targets; ti++) {
            TargetSurf *t = &g_targets[ti];
            wl_surface_attach(t->surf, g_shm_buf, 0, 0);
            apply_viewport(t);
            wl_surface_damage_buffer(t->surf, 0, 0, fw, fh);
            if (!t->frame_cb_pending) {
                struct wl_callback *cb = wl_surface_frame(t->surf);
                wl_callback_add_listener(cb, &g_frame_l, t);
                t->frame_cb_pending = 1;
            }
            wl_surface_commit(t->surf);
        }
        wl_display_flush(g_wl);
        g_frames++;

        int64_t iv = frame_interval_ns();
        int64_t after = mono_ns();
        g_last_present_ns = after;
        if (g_next_due_ns == 0 || (after - g_next_due_ns) > (iv * 2)) g_next_due_ns = after + iv;
        else g_next_due_ns += iv;
        return 0;
    }

    if (g_tmp_frame->format != AV_PIX_FMT_VAAPI) return -3;

    AVHWDeviceContext *hwctx = (AVHWDeviceContext *)g_hw_dev->data;
    AVVAAPIDeviceContext *vactx = (AVVAAPIDeviceContext *)hwctx->hwctx;
    VASurfaceID sid = (VASurfaceID)(uintptr_t)g_tmp_frame->data[3];

    VADRMPRIMESurfaceDescriptor desc;
    memset(&desc, 0, sizeof(desc));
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

    int fw = g_tmp_frame->width;
    int fh = g_tmp_frame->height;
    uint32_t num_planes = desc.layers[0].num_planes;
    int created = 0;

    for (int ti = 0; ti < g_num_targets; ti++) {
        struct zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(g_dmabuf);
        int nobj = (int)(desc.num_objects < 4 ? desc.num_objects : 4);
        int use_fds[4] = {-1, -1, -1, -1};
        for (int o = 0; o < nobj; o++) {
            use_fds[o] = (ti == 0) ? desc.objects[o].fd : dup(desc.objects[o].fd);
        }
        for (uint32_t p = 0; p < num_planes; p++) {
            uint32_t obj = desc.layers[0].object_index[p];
            uint64_t mod = desc.objects[obj].drm_format_modifier;
            zwp_linux_buffer_params_v1_add(
                params,
                use_fds[obj],
                p,
                desc.layers[0].offset[p],
                desc.layers[0].pitch[p],
                (uint32_t)(mod >> 32),
                (uint32_t)(mod & 0xffffffffu)
            );
        }
        struct wl_buffer *wb = zwp_linux_buffer_params_v1_create_immed(
            params, fw, fh, DRM_FORMAT_NV12, 0
        );
        zwp_linux_buffer_params_v1_destroy(params);
        if (!wb) {
            for (int o = 0; o < nobj; o++) {
                if (use_fds[o] >= 0) close(use_fds[o]);
            }
            continue;
        }
        slot->wl_bufs[ti] = wb;
        slot->num_fds[ti] = nobj;
        slot->released[ti] = 0;
        for (int o = 0; o < nobj; o++) slot->fds[ti][o] = use_fds[o];
        wl_buffer_add_listener(wb, &g_buf_l, &g_refs[slot - g_ring][ti]);
        created++;
    }

    if (created == 0) {
        av_frame_unref(g_tmp_frame);
        return -5;
    }

    slot->num_bufs = g_num_targets;
    av_frame_unref(slot->frame);
    av_frame_move_ref(slot->frame, g_tmp_frame);
    slot->in_use = 1;

    for (int ti = 0; ti < g_num_targets; ti++) {
        if (!slot->wl_bufs[ti]) { slot->released[ti] = 1; continue; }
        TargetSurf *t = &g_targets[ti];
        wl_surface_attach(t->surf, slot->wl_bufs[ti], 0, 0);
        apply_viewport(t);
        wl_surface_damage_buffer(t->surf, 0, 0, fw, fh);
        if (!t->frame_cb_pending) {
            struct wl_callback *cb = wl_surface_frame(t->surf);
            wl_callback_add_listener(cb, &g_frame_l, t);
            t->frame_cb_pending = 1;
        }
        wl_surface_commit(t->surf);
    }
    wl_display_flush(g_wl);
    g_frames++;

    int64_t iv = frame_interval_ns();
    int64_t after = mono_ns();
    g_last_present_ns = after;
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
    if (g_paused) {
        // Block at 0% CPU while paused in-place (still wakes for Wayland pings & stdin).
        wait_ms = -1;
    } else if (any_frame_pending()) {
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
    int nfds = 1;
    pfds[0].fd = STDIN_FILENO;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    if (g_wl) {
        pfds[1].fd = wl_display_get_fd(g_wl);
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        nfds = 2;
    }

    int pr = poll(pfds, nfds, wait_ms);
    if (g_stop) return -2;
    if (pr <= 0) return 0;
    if (nfds == 2 && (pfds[1].revents & POLLIN)) wl_display_dispatch(g_wl);
    if (pfds[0].revents & POLLHUP) return -2;
    if (pfds[0].revents & POLLIN) {
        char buf[256];
        ssize_t n = read(STDIN_FILENO, buf, sizeof(buf) - 1);
        if (n <= 0) return -2;
        buf[n] = '\0';
        char *save = NULL;
        for (char *line = strtok_r(buf, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
            if (strncmp(line, "quit", 4) == 0) return -2;
            if (strcmp(line, "pause on") == 0 || strcmp(line, "pause 1") == 0 || strcmp(line, "pause") == 0) {
                if (!g_paused) {
                    g_paused = 1;
                    save_resume_state();
                }
            } else if (strcmp(line, "pause off") == 0 || strcmp(line, "pause 0") == 0 || strcmp(line, "resume") == 0) {
                if (g_paused) {
                    g_paused = 0;
                    g_base_pts_sec = -1.0;
                    g_last_present_ns = 0;
                    g_next_due_ns = mono_ns();
                }
            } else if (strncmp(line, "fps ", 4) == 0) {
                int f = atoi(line + 4);
                if (f == 0) {
                    g_live_fps = 0;
                    g_cap_fps = 0;
                    g_base_pts_sec = -1.0;
                    g_last_present_ns = 0;
                    g_next_due_ns = mono_ns();
                } else if (f >= 15 && f <= 240) {
                    g_live_fps = f;
                    g_cap_fps = f;
                    g_base_pts_sec = -1.0;
                    g_last_present_ns = 0;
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
    save_resume_state();
    feed_close_conn();
    feed_free_shm();
    if (g_feed_sw_frame) av_frame_free(&g_feed_sw_frame);
    if (g_last_frame) av_frame_free(&g_last_frame);
    for (int i = 0; i < RING_SIZE; i++) {
        release_slot(&g_ring[i]);
        if (g_ring[i].frame) av_frame_free(&g_ring[i].frame);
    }
    if (g_tmp_frame) av_frame_free(&g_tmp_frame);
    if (g_pkt) av_packet_free(&g_pkt);
    if (g_dec) avcodec_free_context(&g_dec);
    if (g_hw_dev) av_buffer_unref(&g_hw_dev);
    if (g_fmt) avformat_close_input(&g_fmt);
    for (int i = 0; i < g_num_targets; i++) {
        TargetSurf *t = &g_targets[i];
        if (t->layer_surf) zwlr_layer_surface_v1_destroy(t->layer_surf);
        if (t->xdg_top) xdg_toplevel_destroy(t->xdg_top);
        if (t->xdg_surf) xdg_surface_destroy(t->xdg_surf);
        if (t->viewport) wp_viewport_destroy(t->viewport);
        if (t->surf) wl_surface_destroy(t->surf);
    }
    g_num_targets = 0;
    if (g_viewporter) { wp_viewporter_destroy(g_viewporter); g_viewporter = NULL; }
    for (int i = 0; i < g_num_outs; i++) {
        if (g_outs[i].out) { wl_output_destroy(g_outs[i].out); g_outs[i].out = NULL; }
    }
    g_num_outs = 0;
    if (g_layer_shell) { zwlr_layer_shell_v1_destroy(g_layer_shell); g_layer_shell = NULL; }
    if (g_xdg_base) { xdg_wm_base_destroy(g_xdg_base); g_xdg_base = NULL; }
    if (g_sws) { sws_freeContext(g_sws); g_sws = NULL; }
    if (g_shm_buf) { wl_buffer_destroy(g_shm_buf); g_shm_buf = NULL; }
    if (g_shm_pool) { wl_shm_pool_destroy(g_shm_pool); g_shm_pool = NULL; }
    if (g_shm_ptr && g_shm_ptr != MAP_FAILED) { munmap(g_shm_ptr, g_shm_size); g_shm_ptr = NULL; }
    if (g_shm_fd >= 0) { close(g_shm_fd); g_shm_fd = -1; }
    if (g_dmabuf) { zwp_linux_dmabuf_v1_destroy(g_dmabuf); g_dmabuf = NULL; }
    if (g_shm) { wl_shm_destroy(g_shm); g_shm = NULL; }
    if (g_comp) { wl_compositor_destroy(g_comp); g_comp = NULL; }
    if (g_reg) { wl_registry_destroy(g_reg); g_reg = NULL; }
    if (g_wl) { wl_display_disconnect(g_wl); g_wl = NULL; }
}
