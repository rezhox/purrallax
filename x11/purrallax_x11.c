/*
 * Purrallax X11 Desktop Wallpaper Host (purrallax-x11)
 *
 * Lightweight fallback backend for X11-only Linux desktops (Linux Mint/Cinnamon,
 * XFCE, MATE, KDE X11, i3, Openbox, bspwm, Awesome, Ubuntu X11).
 *
 * Uses pure Xlib + XRandR + FFmpeg (libavformat/libavcodec/libswscale) — zero
 * Mesa/EGL/LLVM/GTK runtime overhead. Attaches behind desktop icons using
 * _NET_WM_WINDOW_TYPE_DESKTOP + _NET_WM_STATE_BELOW + XLowerWindow().
 *
 * Usage:
 *   purrallax-x11 <media-path> [--fit fill|fit|center] [--fps N]
 *                 [--display IDX] [--arrange duplicate|span|per]
 *
 * Signals:
 *   SIGTERM / SIGINT : clean shutdown
 *   SIGUSR1          : toggle pause/resume
 */

#define _POSIX_C_SOURCE 200809L

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswscale/swscale.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define MAX_MONITORS 8

typedef struct {
    int x, y, w, h;
} MonRect;

typedef struct {
    Window win;
    GC gc;
    int x, y, w, h;
    uint8_t *fb;
    XImage *img;
} TargetWin;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_paused = 0;

static void on_term(int sig) {
    (void)sig;
    g_stop = 1;
}

static void on_usr1(int sig) {
    (void)sig;
    g_paused = !g_paused;
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void sleep_ms(double ms) {
    if (ms <= 0.0) return;
    if (ms > 1000.0) ms = 1000.0;
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000.0);
    ts.tv_nsec = (long)((ms - (double)ts.tv_sec * 1000.0) * 1e6);
    nanosleep(&ts, NULL);
}

static int is_image_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return 0;
    static const char *exts[] = { ".png", ".jpg", ".jpeg", ".bmp", ".webp", ".ppm", ".tif", ".tiff" };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        if (strcasecmp(dot, exts[i]) == 0) return 1;
    }
    return 0;
}

static void set_desktop_atoms(Display *dpy, Window win) {
    Atom wm_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    Atom wm_desk = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
    XChangeProperty(dpy, win, wm_type, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)&wm_desk, 1);

    Atom wm_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    Atom states[4] = {
        XInternAtom(dpy, "_NET_WM_STATE_BELOW", False),
        XInternAtom(dpy, "_NET_WM_STATE_STICKY", False),
        XInternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", False),
        XInternAtom(dpy, "_NET_WM_STATE_SKIP_PAGER", False),
    };
    XChangeProperty(dpy, win, wm_state, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)states, 4);

    Atom wm_desktop = XInternAtom(dpy, "_NET_WM_DESKTOP", False);
    unsigned long all_ws = 0xFFFFFFFFUL;
    XChangeProperty(dpy, win, wm_desktop, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&all_ws, 1);

    /* Ensure the window never steals keyboard focus. */
    XWMHints hints;
    memset(&hints, 0, sizeof(hints));
    hints.flags = InputHint;
    hints.input = False;
    XSetWMHints(dpy, win, &hints);
}

static int query_monitors(Display *dpy, Window root, MonRect *out, int max_n) {
    int n = 0;
    int ev = 0, err = 0;
    if (XRRQueryExtension(dpy, &ev, &err)) {
        XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
        if (res) {
            for (int i = 0; i < res->ncrtc && n < max_n; i++) {
                XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
                if (ci && ci->mode != None && ci->width > 0 && ci->height > 0) {
                    out[n].x = ci->x;
                    out[n].y = ci->y;
                    out[n].w = (int)ci->width;
                    out[n].h = (int)ci->height;
                    n++;
                }
                if (ci) XRRFreeCrtcInfo(ci);
            }
            XRRFreeScreenResources(res);
        }
    }
    if (n == 0) {
        int scr = DefaultScreen(dpy);
        out[0].x = 0;
        out[0].y = 0;
        out[0].w = DisplayWidth(dpy, scr);
        out[0].h = DisplayHeight(dpy, scr);
        n = 1;
    }
    return n;
}

static int create_target_win(Display *dpy, int scr, Window root,
                             int x, int y, int w, int h, TargetWin *tw) {
    memset(tw, 0, sizeof(*tw));
    tw->x = x; tw->y = y; tw->w = w; tw->h = h;

    Visual *vis = DefaultVisual(dpy, scr);
    int depth = DefaultDepth(dpy, scr);
    XSetWindowAttributes attrs;
    memset(&attrs, 0, sizeof(attrs));
    attrs.background_pixel = BlackPixel(dpy, scr);
    attrs.border_pixel = 0;
    attrs.backing_store = NotUseful;
    attrs.event_mask = ExposureMask | StructureNotifyMask;

    tw->win = XCreateWindow(dpy, root, x, y, (unsigned)w, (unsigned)h, 0,
                            depth, InputOutput, vis,
                            CWBackPixel | CWBorderPixel | CWBackingStore | CWEventMask,
                            &attrs);
    if (!tw->win) return -1;

    set_desktop_atoms(dpy, tw->win);
    XStoreName(dpy, tw->win, "Purrallax Wallpaper");
    tw->gc = XCreateGC(dpy, tw->win, 0, NULL);

    tw->fb = (uint8_t *)calloc((size_t)w * (size_t)h, 4);
    if (!tw->fb) {
        XFreeGC(dpy, tw->gc);
        XDestroyWindow(dpy, tw->win);
        memset(tw, 0, sizeof(*tw));
        return -2;
    }
    tw->img = XCreateImage(dpy, vis, (unsigned)depth, ZPixmap, 0,
                           (char *)tw->fb, (unsigned)w, (unsigned)h, 32, w * 4);
    if (!tw->img) {
        free(tw->fb);
        XFreeGC(dpy, tw->gc);
        XDestroyWindow(dpy, tw->win);
        memset(tw, 0, sizeof(*tw));
        return -3;
    }
    /* Prevent XDestroyImage from double-freeing tw->fb if we manage it explicitly. */
    return 0;
}

static void destroy_target_win(Display *dpy, TargetWin *tw) {
    if (tw->img) {
        tw->img->data = NULL;
        XDestroyImage(tw->img);
        tw->img = NULL;
    }
    if (tw->fb) { free(tw->fb); tw->fb = NULL; }
    if (tw->gc) { XFreeGC(dpy, tw->gc); tw->gc = NULL; }
    if (tw->win) { XDestroyWindow(dpy, tw->win); tw->win = 0; }
}

static void render_frame_to_win(Display *dpy, TargetWin *tw, AVFrame *frame,
                                int fit_mode, struct SwsContext **psws,
                                int *psws_key) {
    int sw = frame->width, sh = frame->height;
    if (sw <= 0 || sh <= 0 || tw->w <= 0 || tw->h <= 0) return;

    int dw = tw->w, dh = tw->h, ox = 0, oy = 0;
    double sar = (double)sw / (double)sh;
    double dar = (double)tw->w / (double)tw->h;

    if (fit_mode == 0) {
        /* Fill (cover, preserving aspect ratio — zero distortion) */
        if (sar > dar) {
            dh = tw->h;
            dw = (int)((double)tw->h * sar + 0.5);
        } else {
            dw = tw->w;
            dh = (int)((double)tw->w / sar + 0.5);
        }
        ox = (tw->w - dw) / 2;
        oy = (tw->h - dh) / 2;
    } else if (fit_mode == 1) {
        /* Fit (contain, letterbox with black) */
        if (sar > dar) {
            dw = tw->w;
            dh = (int)((double)tw->w / sar + 0.5);
        } else {
            dh = tw->h;
            dw = (int)((double)tw->h * sar + 0.5);
        }
        ox = (tw->w - dw) / 2;
        oy = (tw->h - dh) / 2;
    } else {
        /* Center (native pixel size) */
        dw = sw;
        dh = sh;
        ox = (tw->w - dw) / 2;
        oy = (tw->h - dh) / 2;
    }
    if (dw < 2) dw = 2;
    if (dh < 2) dh = 2;

    int key = (sw << 16) ^ (sh << 8) ^ (dw << 4) ^ dh ^ (frame->format << 20);
    if (!*psws || *psws_key != key) {
        if (*psws) sws_freeContext(*psws);
        *psws = sws_getContext(sw, sh, (enum AVPixelFormat)frame->format,
                               dw, dh, AV_PIX_FMT_BGRA, SWS_BILINEAR,
                               NULL, NULL, NULL);
        *psws_key = key;
    }
    if (!*psws) return;

    /* Scale into exact destination rect (or temporary crop buffer when covering). */
    if (ox == 0 && oy == 0 && dw == tw->w && dh == tw->h) {
        uint8_t *dst_planes[1] = { tw->fb };
        int dst_stride[1] = { tw->w * 4 };
        sws_scale(*psws, (const uint8_t *const *)frame->data, frame->linesize,
                  0, sh, dst_planes, dst_stride);
    } else {
        uint8_t *tmp = (uint8_t *)malloc((size_t)dw * (size_t)dh * 4);
        if (!tmp) return;
        uint8_t *dst_planes[1] = { tmp };
        int dst_stride[1] = { dw * 4 };
        sws_scale(*psws, (const uint8_t *const *)frame->data, frame->linesize,
                  0, sh, dst_planes, dst_stride);
        if (fit_mode != 0) memset(tw->fb, 0, (size_t)tw->w * (size_t)tw->h * 4);

        int y_start = oy < 0 ? 0 : oy;
        int y_end = (oy + dh) > tw->h ? tw->h : (oy + dh);
        int x_start = ox < 0 ? 0 : ox;
        int x_end = (ox + dw) > tw->w ? tw->w : (ox + dw);
        int copy_w = x_end - x_start;
        if (copy_w > 0) {
            for (int y = y_start; y < y_end; y++) {
                int sy = y - oy;
                int sx = x_start - ox;
                memcpy(tw->fb + ((size_t)y * tw->w + x_start) * 4,
                       tmp + ((size_t)sy * dw + sx) * 4,
                       (size_t)copy_w * 4);
            }
        }
        free(tmp);
    }

    XPutImage(dpy, tw->win, tw->gc, tw->img, 0, 0, 0, 0, (unsigned)tw->w, (unsigned)tw->h);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <media> [--fit fill|fit|center] [--fps N] [--display IDX] [--arrange duplicate|span|per]\n", argv[0]);
        return 2;
    }
    const char *path = argv[1];
    int fit_mode = 0;       /* 0=fill, 1=fit, 2=center */
    int cap_fps = 60;
    int display_idx = -1;
    int span = 0;

    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--fit") && i + 1 < argc) {
            i++;
            if (!strcasecmp(argv[i], "fit")) fit_mode = 1;
            else if (!strcasecmp(argv[i], "center")) fit_mode = 2;
            else fit_mode = 0;
        } else if (!strcmp(argv[i], "--fps") && i + 1 < argc) {
            cap_fps = atoi(argv[++i]);
            if (cap_fps < 0 || cap_fps > 240) cap_fps = 60;
        } else if (!strcmp(argv[i], "--display") && i + 1 < argc) {
            display_idx = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--arrange") && i + 1 < argc) {
            span = (strcasecmp(argv[++i], "span") == 0);
        }
    }

    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGUSR1, on_usr1);

    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "purrallax-x11: cannot open X11 display\n");
        return 1;
    }
    int scr = DefaultScreen(dpy);
    Window root = RootWindow(dpy, scr);

    MonRect mons[MAX_MONITORS];
    int n_mons = query_monitors(dpy, root, mons, MAX_MONITORS);

    TargetWin wins[MAX_MONITORS];
    int n_wins = 0;
    if (span && display_idx < 0 && n_mons > 1) {
        int vx0 = mons[0].x, vy0 = mons[0].y;
        int vx1 = mons[0].x + mons[0].w, vy1 = mons[0].y + mons[0].h;
        for (int i = 1; i < n_mons; i++) {
            if (mons[i].x < vx0) vx0 = mons[i].x;
            if (mons[i].y < vy0) vy0 = mons[i].y;
            if (mons[i].x + mons[i].w > vx1) vx1 = mons[i].x + mons[i].w;
            if (mons[i].y + mons[i].h > vy1) vy1 = mons[i].y + mons[i].h;
        }
        if (create_target_win(dpy, scr, root, vx0, vy0, vx1 - vx0, vy1 - vy0, &wins[0]) == 0)
            n_wins = 1;
    } else {
        for (int i = 0; i < n_mons && n_wins < MAX_MONITORS; i++) {
            if (display_idx >= 0 && i != display_idx) continue;
            if (create_target_win(dpy, scr, root, mons[i].x, mons[i].y, mons[i].w, mons[i].h, &wins[n_wins]) == 0)
                n_wins++;
        }
    }
    if (n_wins == 0) {
        fprintf(stderr, "purrallax-x11: failed to create desktop windows\n");
        XCloseDisplay(dpy);
        return 1;
    }

    /* Open media (video OR static image) with FFmpeg. */
    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, path, NULL, NULL) < 0 ||
        avformat_find_stream_info(fmt, NULL) < 0) {
        fprintf(stderr, "purrallax-x11: cannot open media %s\n", path);
        for (int i = 0; i < n_wins; i++) destroy_target_win(dpy, &wins[i]);
        XCloseDisplay(dpy);
        return 1;
    }
    int vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vidx < 0) {
        fprintf(stderr, "purrallax-x11: no video/image stream in %s\n", path);
        avformat_close_input(&fmt);
        for (int i = 0; i < n_wins; i++) destroy_target_win(dpy, &wins[i]);
        XCloseDisplay(dpy);
        return 1;
    }
    AVStream *st = fmt->streams[vidx];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    AVCodecContext *dec = codec ? avcodec_alloc_context3(codec) : NULL;
    if (!dec || avcodec_parameters_to_context(dec, st->codecpar) < 0 ||
        avcodec_open2(dec, codec, NULL) < 0) {
        fprintf(stderr, "purrallax-x11: failed to open decoder\n");
        if (dec) avcodec_free_context(&dec);
        avformat_close_input(&fmt);
        for (int i = 0; i < n_wins; i++) destroy_target_win(dpy, &wins[i]);
        XCloseDisplay(dpy);
        return 1;
    }

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    struct SwsContext *sws[MAX_MONITORS] = {0};
    int sws_key[MAX_MONITORS] = {0};
    int is_img = is_image_path(path);
    int mapped = 0;

    double tb = av_q2d(st->time_base);
    double base_pts = -1.0, base_wall = 0.0, last_render = -1.0;
    double interval = (cap_fps > 0) ? (1.0 / (double)cap_fps) : (1.0 / 60.0);

    while (!g_stop) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == Expose && mapped) {
                for (int i = 0; i < n_wins; i++) {
                    if (ev.xexpose.window == wins[i].win) {
                        XPutImage(dpy, wins[i].win, wins[i].gc, wins[i].img,
                                  ev.xexpose.x, ev.xexpose.y,
                                  ev.xexpose.x, ev.xexpose.y,
                                  (unsigned)ev.xexpose.width, (unsigned)ev.xexpose.height);
                    }
                }
            }
        }

        if (is_img && mapped) {
            sleep_ms(200.0);
            continue;
        }
        if (g_paused && mapped) {
            sleep_ms(120.0);
            base_pts = -1.0;
            last_render = -1.0;
            continue;
        }

        int rr = av_read_frame(fmt, pkt);
        if (rr < 0) {
            if (is_img) { sleep_ms(200.0); continue; }
            av_seek_frame(fmt, vidx, 0, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(dec);
            base_pts = -1.0;
            last_render = -1.0;
            continue;
        }
        if (pkt->stream_index != vidx) {
            av_packet_unref(pkt);
            continue;
        }
        if (avcodec_send_packet(dec, pkt) == 0) {
            while (!g_stop && avcodec_receive_frame(dec, frame) == 0) {
                double now = now_sec();
                double rel = now - base_wall;
                if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                    double pts = (double)frame->best_effort_timestamp * tb;
                    if (base_pts < 0.0 || pts < base_pts - 0.5) {
                        base_pts = pts;
                        base_wall = now;
                    }
                    rel = pts - base_pts;
                }
                /* Drop excess render passes before sleeping to keep 1.0x speed. */
                if (mapped && last_render >= 0.0 && (rel - last_render) < interval * 0.92) {
                    continue;
                }
                if (!is_img && mapped && rel > (now - base_wall)) {
                    sleep_ms((rel - (now - base_wall)) * 1000.0);
                }
                for (int i = 0; i < n_wins; i++) {
                    render_frame_to_win(dpy, &wins[i], frame, fit_mode, &sws[i], &sws_key[i]);
                }
                if (!mapped) {
                    /* Map & lower behind desktop icons, then flush painted pixels immediately. */
                    for (int i = 0; i < n_wins; i++) {
                        XMapWindow(dpy, wins[i].win);
                        XLowerWindow(dpy, wins[i].win);
                        XPutImage(dpy, wins[i].win, wins[i].gc, wins[i].img,
                                  0, 0, 0, 0, (unsigned)wins[i].w, (unsigned)wins[i].h);
                    }
                    mapped = 1;
                }
                XFlush(dpy);
                last_render = rel;
                if (is_img) break;
            }
        }
        av_packet_unref(pkt);
    }

    for (int i = 0; i < MAX_MONITORS; i++) if (sws[i]) sws_freeContext(sws[i]);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    for (int i = 0; i < n_wins; i++) destroy_target_win(dpy, &wins[i]);
    XCloseDisplay(dpy);
    return 0;
}
