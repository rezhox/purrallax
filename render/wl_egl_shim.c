#include "protocols/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "protocols/xdg-shell-client-protocol.h"
#include "vaapi_decode.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>

static struct wl_display *g_wl = NULL;
static struct wl_compositor *g_compositor = NULL;
static struct wl_seat *g_seat = NULL;
static struct wl_pointer *g_pointer = NULL;
static struct wl_output *g_output = NULL;
static int32_t g_out_w = 0;
static int32_t g_out_h = 0;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static struct xdg_wm_base *g_xdg_wm_base = NULL;
static struct wl_surface *g_wl_surf = NULL;
static struct zwlr_layer_surface_v1 *g_layer_surf = NULL;
static struct xdg_surface *g_xdg_surf = NULL;
static struct xdg_toplevel *g_xdg_top = NULL;
static struct wl_egl_window *g_egl_win = NULL;

static EGLDisplay g_egl = EGL_NO_DISPLAY;
static EGLContext g_ctx = EGL_NO_CONTEXT;
static EGLSurface g_surf = EGL_NO_SURFACE;

static GLuint g_prog_parallax = 0;
static GLuint g_prog_video = 0;
static GLuint g_vao = 0;
static GLuint g_tex_color = 0;
static GLuint g_tex_depth = 0;
static GLuint g_tex_y = 0;
static GLuint g_tex_u = 0;
static GLuint g_tex_uv = 0;

static GLint g_loc_ptr = -1;
static GLint g_loc_strength = -1;
static GLint g_loc_fit = -1;
static GLint g_loc_src_ar = -1;
static GLint g_loc_dst_ar = -1;
static GLint g_loc_is_nv12 = -1;
static float g_src_ar = 16.0f / 9.0f;
static int32_t g_w = 1280;
static int32_t g_h = 720;
static int32_t g_mode = 0;        // 0=parallax, 1=video
static int32_t g_surface_kind = 0; // 0=pbuffer, 1=wlr_layer_shell, 2=xdg_toplevel
static int32_t g_decode_tier = -1; // -1=n/a, 0=hw_dmabuf, 1=sw_yuv
static int32_t g_configured = 0;
static int32_t g_ptr_dirty = 0;
static double g_ptr_x = 0.0;
static double g_ptr_y = 0.0;
static uint64_t g_frames = 0;
static PurrVideo *g_video = NULL;
static volatile sig_atomic_t g_stop = 0;

static const char *VERT_SRC =
    "#version 300 es\n"
    "out vec2 vUv;\n"
    "void main() {\n"
    "    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    vUv = vec2(p.x, 1.0 - p.y);\n"
    "    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";

static const char *FRAG_PARALLAX =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uColor;\n"
    "uniform sampler2D uDepth;\n"
    "uniform vec2 uPointer;\n"
    "uniform float uStrength;\n"
    "uniform int uFit;\n"
    "uniform float uSrcAr;\n"
    "uniform float uDstAr;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    vec2 uv = vUv;\n"
    "    if (uFit == 0) {\n"
    "        if (uDstAr > uSrcAr) { float sy = uSrcAr / uDstAr; uv.y = (uv.y - 0.5) * sy + 0.5; }\n"
    "        else { float sx = uDstAr / uSrcAr; uv.x = (uv.x - 0.5) * sx + 0.5; }\n"
    "    } else if (uFit == 1) {\n"
    "        if (uDstAr > uSrcAr) { float sx = uDstAr / uSrcAr; uv.x = (uv.x - 0.5) * sx + 0.5; }\n"
    "        else { float sy = uSrcAr / uDstAr; uv.y = (uv.y - 0.5) * sy + 0.5; }\n"
    "        if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) { fragColor = vec4(0.0, 0.0, 0.0, 1.0); return; }\n"
    "    }\n"
    "    float d = texture(uDepth, clamp(uv, vec2(0.001), vec2(0.999))).r;\n"
    "    vec2 offset = uPointer * (d - 0.5) * uStrength;\n"
    "    vec2 puv = clamp(uv - offset, vec2(0.001), vec2(0.999));\n"
    "    fragColor = texture(uColor, puv);\n"
    "}\n";

static const char *FRAG_VIDEO =
    "#version 300 es\n"
    "precision mediump float;\n"
    "in vec2 vUv;\n"
    "uniform sampler2D uY;\n"
    "uniform sampler2D uU;\n"
    "uniform sampler2D uUV;\n"
    "uniform int uIsNv12;\n"
    "out vec4 fragColor;\n"
    "void main() {\n"
    "    float y = texture(uY, vUv).r;\n"
    "    vec2 uv = (uIsNv12 == 1) ? texture(uUV, vUv).rg : vec2(texture(uU, vUv).r, texture(uUV, vUv).r);\n"
    "    float u = uv.x - 0.5;\n"
    "    float v = uv.y - 0.5;\n"
    "    float r = y + 1.5748 * v;\n"
    "    float g = y - 0.1873 * u - 0.4681 * v;\n"
    "    float b = y + 1.8556 * u;\n"
    "    fragColor = vec4(clamp(vec3(r, g, b), 0.0, 1.0), 1.0);\n"
    "}\n";

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static void on_xdg_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener g_xdg_wm_listener = { .ping = on_xdg_ping };

static void on_xdg_surf_cfg(void *data, struct xdg_surface *s, uint32_t serial) {
    (void)data;
    xdg_surface_ack_configure(s, serial);
    g_configured = 1;
}
static const struct xdg_surface_listener g_xdg_surf_listener = { .configure = on_xdg_surf_cfg };

static void on_xdg_top_cfg(void *data, struct xdg_toplevel *top, int32_t w, int32_t h, struct wl_array *states) {
    (void)data; (void)top; (void)states;
    // On GNOME keep full monitor dimensions (from wl_output) so the wallpaper
    // also covers the top bar work area; fall back to configure size if unknown.
    if (w > 0 && h > 0 && (g_out_w <= 0 || g_out_h <= 0)) {
        g_w = w; g_h = h;
        if (g_egl_win) wl_egl_window_resize(g_egl_win, g_w, g_h, 0, 0);
    }
}
static void on_xdg_top_close(void *data, struct xdg_toplevel *top) {
    (void)data; (void)top;
    g_stop = 1;
}
static const struct xdg_toplevel_listener g_xdg_top_listener = {
    .configure = on_xdg_top_cfg,
    .close = on_xdg_top_close,
};

static void on_layer_cfg(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
    (void)data;
    if (w > 0 && h > 0) {
        g_w = (int32_t)w; g_h = (int32_t)h;
        if (g_egl_win) wl_egl_window_resize(g_egl_win, g_w, g_h, 0, 0);
    }
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    g_configured = 1;
}
static void on_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data; (void)ls;
    g_stop = 1;
}
static const struct zwlr_layer_surface_v1_listener g_layer_listener = {
    .configure = on_layer_cfg,
    .closed = on_layer_closed,
};

static void on_ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *ws, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)s; (void)ws; (void)x; (void)y;
}
static void on_ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *ws) {
    (void)d; (void)p; (void)s; (void)ws;
}
static void on_ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t fx, wl_fixed_t fy) {
    (void)d; (void)p; (void)t;
    double x = wl_fixed_to_double(fx);
    double y = wl_fixed_to_double(fy);
    g_ptr_x = (g_w > 0) ? ((x / (double)g_w) * 2.0 - 1.0) : 0.0;
    g_ptr_y = (g_h > 0) ? ((y / (double)g_h) * 2.0 - 1.0) : 0.0;
    g_ptr_dirty = 1;
}
static void on_ptr_btn(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
    (void)d; (void)p; (void)s; (void)t; (void)b; (void)st;
}
static void on_ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t; (void)a; (void)v;
}
static const struct wl_pointer_listener g_ptr_listener = {
    .enter = on_ptr_enter,
    .leave = on_ptr_leave,
    .motion = on_ptr_motion,
    .button = on_ptr_btn,
    .axis = on_ptr_axis,
};

static void on_seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_pointer) {
        g_pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_pointer, &g_ptr_listener, NULL);
    }
}
static void on_seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static void on_out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sub, const char *make, const char *model, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)make; (void)model; (void)tr;
}
static void on_out_mode(void *d, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    (void)d; (void)o; (void)refresh;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0 && g_out_w <= 0) {
        g_out_w = w; g_out_h = h;
    }
}
static void on_out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void on_out_scale(void *d, struct wl_output *o, int32_t f) { (void)d; (void)o; (void)f; }
static const struct wl_output_listener g_out_listener = {
    .geometry = on_out_geom,
    .mode = on_out_mode,
    .done = on_out_done,
    .scale = on_out_scale,
};
static const struct wl_seat_listener g_seat_listener = {
    .capabilities = on_seat_caps,
    .name = on_seat_name,
};

static void on_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)data; (void)ver;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        g_compositor = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        g_layer_shell = (struct zwlr_layer_shell_v1 *)wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        g_xdg_wm_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(g_xdg_wm_base, &g_xdg_wm_listener, NULL);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        g_seat = (struct wl_seat *)wl_registry_bind(reg, name, &wl_seat_interface, 1);
        wl_seat_add_listener(g_seat, &g_seat_listener, NULL);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !g_output) {
        g_output = (struct wl_output *)wl_registry_bind(reg, name, &wl_output_interface, 2);
        wl_output_add_listener(g_output, &g_out_listener, NULL);
    }
}
static void on_global_rm(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}
static const struct wl_registry_listener g_reg_listener = {
    .global = on_global,
    .global_remove = on_global_rm,
};

static GLuint compile_shader(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static GLuint link_program(const char *frag_src) {
    GLuint vs = compile_shader(GL_VERTEX_SHADER, VERT_SRC);
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, frag_src);
    if (!vs || !fs) return 0;
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static int skip_ws(FILE *f) {
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (c == '#') {
            while ((c = fgetc(f)) != EOF && c != '\n') {}
        } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            ungetc(c, f);
            return 0;
        }
    }
    return -1;
}

static unsigned char *load_pnm(const char *path, int ch, int *ow, int *oh) {
    if (!path || path[0] == '\0') return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char magic[3] = {0};
    if (fread(magic, 1, 2, f) != 2) { fclose(f); return NULL; }
    if ((ch == 3 && strcmp(magic, "P6") != 0) || (ch == 1 && strcmp(magic, "P5") != 0)) {
        fclose(f); return NULL;
    }
    int w = 0, h = 0, maxv = 0;
    if (skip_ws(f) != 0 || fscanf(f, "%d", &w) != 1 ||
        skip_ws(f) != 0 || fscanf(f, "%d", &h) != 1 ||
        skip_ws(f) != 0 || fscanf(f, "%d", &maxv) != 1 ||
        w <= 0 || h <= 0 || w > 8192 || h > 8192 || maxv != 255) {
        fclose(f); return NULL;
    }
    (void)fgetc(f);
    size_t n = (size_t)w * (size_t)h * (size_t)ch;
    unsigned char *buf = (unsigned char *)malloc(n);
    if (!buf || fread(buf, 1, n, f) != n) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *ow = w; *oh = h;
    return buf;
}

static GLuint make_tex(void) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

static void upload_parallax_textures(const char *color_path, const char *depth_path) {
    int cw = 64, ch = 64;
    unsigned char *cb = load_pnm(color_path, 3, &cw, &ch);
    if (!cb) {
        cw = 64; ch = 64;
        cb = (unsigned char *)malloc((size_t)cw * (size_t)ch * 3);
        for (int y = 0; y < ch; y++) {
            for (int x = 0; x < cw; x++) {
                size_t i = ((size_t)y * (size_t)cw + (size_t)x) * 3;
                cb[i + 0] = (unsigned char)(x * 4);
                cb[i + 1] = (unsigned char)(y * 3 + 40);
                cb[i + 2] = (unsigned char)(180 - x);
            }
        }
    }
    g_tex_color = make_tex();
    g_src_ar = (ch > 0) ? ((float)cw / (float)ch) : (16.0f / 9.0f);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, cw, ch, 0, GL_RGB, GL_UNSIGNED_BYTE, cb);
    free(cb);

    int dw = 64, dh = 64;
    unsigned char *db = load_pnm(depth_path, 1, &dw, &dh);
    if (!db) {
        dw = 64; dh = 64;
        db = (unsigned char *)malloc((size_t)dw * (size_t)dh);
        for (int y = 0; y < dh; y++) {
            for (int x = 0; x < dw; x++) {
                int dx = x - 32, dy = y - 32;
                int v = 255 - (dx * dx + dy * dy) / 6;
                db[(size_t)y * (size_t)dw + (size_t)x] = (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
        }
    }
    g_tex_depth = make_tex();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, dw, dh, 0, GL_RED, GL_UNSIGNED_BYTE, db);
    free(db);
}

int32_t purr_gpu_init(const char *mode_str, const char *media_path, const char *depth_path, int32_t w, int32_t h) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    int headless = 0;
    if (mode_str && strstr(mode_str, "headless") != NULL) headless = 1;
    if (mode_str && strncmp(mode_str, "video", 5) == 0) g_mode = 1; else g_mode = 0;
    g_w = w > 0 ? w : 1280;
    g_h = h > 0 ? h : 720;

    g_wl = wl_display_connect(NULL);
    if (!headless && g_wl) {
        struct wl_registry *reg = wl_display_get_registry(g_wl);
        wl_registry_add_listener(reg, &g_reg_listener, NULL);
        wl_display_roundtrip(g_wl);
        wl_display_roundtrip(g_wl);
        wl_registry_destroy(reg);
    }

    g_egl = g_wl ? eglGetDisplay((EGLNativeDisplayType)g_wl) : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_egl == EGL_NO_DISPLAY) return -1;
    EGLint maj = 0, min = 0;
    if (!eglInitialize(g_egl, &maj, &min)) return -2;

    int want_win = (!headless && g_wl && g_compositor && (g_layer_shell || g_xdg_wm_base));
    if (want_win && !g_layer_shell && g_xdg_wm_base && g_out_w > 0 && g_out_h > 0) {
        g_w = g_out_w;
        g_h = g_out_h;
    }
    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, want_win ? EGL_WINDOW_BIT : EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg;
    EGLint ncfg = 0;
    if (!eglChooseConfig(g_egl, cfg_attr, &cfg, 1, &ncfg) || ncfg == 0) return -3;

    if (want_win) {
        g_wl_surf = wl_compositor_create_surface(g_compositor);
        struct wl_region *empty_reg = wl_compositor_create_region(g_compositor);
        if (empty_reg) {
            wl_surface_set_input_region(g_wl_surf, empty_reg);
            wl_region_destroy(empty_reg);
        }
        if (g_layer_shell) {
            g_surface_kind = 1;
            g_layer_surf = zwlr_layer_shell_v1_get_layer_surface(
                g_layer_shell, g_wl_surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "purrallax"
            );
            zwlr_layer_surface_v1_set_anchor(g_layer_surf,
                ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
            zwlr_layer_surface_v1_set_exclusive_zone(g_layer_surf, -1);
            zwlr_layer_surface_v1_set_keyboard_interactivity(g_layer_surf, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
            zwlr_layer_surface_v1_add_listener(g_layer_surf, &g_layer_listener, NULL);
        } else {
            g_surface_kind = 2;
            g_xdg_surf = xdg_wm_base_get_xdg_surface(g_xdg_wm_base, g_wl_surf);
            xdg_surface_add_listener(g_xdg_surf, &g_xdg_surf_listener, NULL);
            g_xdg_top = xdg_surface_get_toplevel(g_xdg_surf);
            xdg_toplevel_set_app_id(g_xdg_top, "purrallax-render");
            xdg_toplevel_set_title(g_xdg_top, "Purrallax Wallpaper Engine");
            xdg_toplevel_add_listener(g_xdg_top, &g_xdg_top_listener, NULL);
        }
        wl_surface_commit(g_wl_surf);
        for (int i = 0; i < 10 && !g_configured; i++) {
            wl_display_roundtrip(g_wl);
        }
        g_egl_win = wl_egl_window_create(g_wl_surf, g_w, g_h);
        g_surf = eglCreateWindowSurface(g_egl, cfg, (EGLNativeWindowType)g_egl_win, NULL);
    } else {
        g_surface_kind = 0;
        const EGLint pb_attr[] = { EGL_WIDTH, g_w, EGL_HEIGHT, g_h, EGL_NONE };
        g_surf = eglCreatePbufferSurface(g_egl, cfg, pb_attr);
    }
    if (g_surf == EGL_NO_SURFACE) return -4;

    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    if (!eglBindAPI(EGL_OPENGL_ES_API)) return -5;
    g_ctx = eglCreateContext(g_egl, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (g_ctx == EGL_NO_CONTEXT) return -6;
    if (!eglMakeCurrent(g_egl, g_surf, g_surf, g_ctx)) return -7;
    if (want_win) eglSwapInterval(g_egl, 1);

    glGenVertexArrays(1, &g_vao);
    if (g_mode == 1) {
        g_prog_video = link_program(FRAG_VIDEO);
        if (!g_prog_video) return -8;
        glUseProgram(g_prog_video);
        glUniform1i(glGetUniformLocation(g_prog_video, "uY"), 0);
        glUniform1i(glGetUniformLocation(g_prog_video, "uU"), 1);
        glUniform1i(glGetUniformLocation(g_prog_video, "uUV"), 2);
        g_loc_is_nv12 = glGetUniformLocation(g_prog_video, "uIsNv12");
        g_tex_y = make_tex();
        g_tex_u = make_tex();
        g_tex_uv = make_tex();

        int vw = 0, vh = 0; double fps = 30.0;
        g_video = purr_video_open(media_path, 1, g_egl, &g_decode_tier, &vw, &vh, &fps);
        if (!g_video) {
            // Try software decode explicitly before reporting fatal error.
            g_video = purr_video_open(media_path, 0, g_egl, &g_decode_tier, &vw, &vh, &fps);
        }
        if (!g_video) return -10;
    } else {
        g_prog_parallax = link_program(FRAG_PARALLAX);
        if (!g_prog_parallax) return -8;
        glUseProgram(g_prog_parallax);
        glUniform1i(glGetUniformLocation(g_prog_parallax, "uColor"), 0);
        glUniform1i(glGetUniformLocation(g_prog_parallax, "uDepth"), 1);
        g_loc_ptr = glGetUniformLocation(g_prog_parallax, "uPointer");
        g_loc_strength = glGetUniformLocation(g_prog_parallax, "uStrength");
        g_loc_fit = glGetUniformLocation(g_prog_parallax, "uFit");
        g_loc_src_ar = glGetUniformLocation(g_prog_parallax, "uSrcAr");
        g_loc_dst_ar = glGetUniformLocation(g_prog_parallax, "uDstAr");
        upload_parallax_textures(media_path, depth_path);
    }

    glViewport(0, 0, g_w, g_h);
    return (maj * 100) + min;
}

int32_t purr_gpu_draw_parallax(double ptr_x, double ptr_y, double strength, int32_t fit_mode) {
    if (g_stop) return -2;
    glViewport(0, 0, g_w, g_h);
    glUseProgram(g_prog_parallax);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_tex_color);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, g_tex_depth);
    glUniform2f(g_loc_ptr, (float)ptr_x, (float)ptr_y);
    glUniform1f(g_loc_strength, (float)strength);
    glUniform1i(g_loc_fit, fit_mode);
    glUniform1f(g_loc_src_ar, g_src_ar);
    glUniform1f(g_loc_dst_ar, g_h > 0 ? ((float)g_w / (float)g_h) : (16.0f / 9.0f));
    glBindVertexArray(g_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (g_surface_kind != 0) eglSwapBuffers(g_egl, g_surf); else glFinish();
    g_frames++;
    return glGetError() == GL_NO_ERROR ? 0 : -1;
}

int32_t purr_gpu_draw_video(void) {
    if (g_stop) return -2;
    if (!g_video) return -1;
    int is_nv12 = 1;
    int rc = purr_video_next_frame(g_video, g_egl, g_tex_y, g_tex_u, g_tex_uv, &is_nv12);
    if (rc != 0) return rc;

    glViewport(0, 0, g_w, g_h);
    glUseProgram(g_prog_video);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_tex_y);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, g_tex_u);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, g_tex_uv);
    glUniform1i(g_loc_is_nv12, is_nv12);
    glBindVertexArray(g_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    if (g_surface_kind != 0) eglSwapBuffers(g_egl, g_surf); else glFinish();
    g_frames++;
    return glGetError() == GL_NO_ERROR ? 0 : -1;
}

int32_t purr_gpu_poll_cmd(uint8_t *buf, uint64_t cap, int32_t timeout_ms) {
    if (g_stop) return -2;
    if (g_wl) {
        wl_display_dispatch_pending(g_wl);
        wl_display_flush(g_wl);
    }

    struct pollfd pfds[2];
    nfds_t nfds = 1;
    pfds[0].fd = STDIN_FILENO;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;
    if (g_wl && g_surface_kind != 0) {
        pfds[1].fd = wl_display_get_fd(g_wl);
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        nfds = 2;
    }

    int pr = poll(pfds, nfds, timeout_ms);
    if (g_stop) return -2;
    if (pr == 0) return 0;
    if (pr < 0) return 0;

    if (nfds == 2 && (pfds[1].revents & POLLIN)) {
        wl_display_dispatch(g_wl);
        if (g_ptr_dirty) {
            g_ptr_dirty = 0;
            int n = snprintf((char *)buf, (size_t)cap, "ptr %.4f %.4f\n", g_ptr_x, g_ptr_y);
            return n > 0 ? n : 0;
        }
    }
    if (pfds[0].revents & POLLHUP) return -2;
    if (pfds[0].revents & POLLIN) {
        ssize_t n = read(STDIN_FILENO, buf, (size_t)(cap > 0 ? cap - 1 : 0));
        if (n <= 0) return -2;
        buf[n] = '\0';
        return (int32_t)n;
    }
    return 0;
}

int32_t purr_gpu_surface_kind(void) { return g_surface_kind; }
int32_t purr_gpu_decode_tier(void) { return g_decode_tier; }
uint64_t purr_gpu_frames(void) { return g_frames; }

void purr_gpu_shutdown(void) {
    if (g_video) { purr_video_close(g_video, g_egl); g_video = NULL; }
    if (g_tex_color) { glDeleteTextures(1, &g_tex_color); g_tex_color = 0; }
    if (g_tex_depth) { glDeleteTextures(1, &g_tex_depth); g_tex_depth = 0; }
    if (g_tex_y) { glDeleteTextures(1, &g_tex_y); g_tex_y = 0; }
    if (g_tex_u) { glDeleteTextures(1, &g_tex_u); g_tex_u = 0; }
    if (g_tex_uv) { glDeleteTextures(1, &g_tex_uv); g_tex_uv = 0; }
    if (g_vao) { glDeleteVertexArrays(1, &g_vao); g_vao = 0; }
    if (g_prog_parallax) { glDeleteProgram(g_prog_parallax); g_prog_parallax = 0; }
    if (g_prog_video) { glDeleteProgram(g_prog_video); g_prog_video = 0; }
    if (g_egl != EGL_NO_DISPLAY) {
        eglMakeCurrent(g_egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g_ctx != EGL_NO_CONTEXT) eglDestroyContext(g_egl, g_ctx);
        if (g_surf != EGL_NO_SURFACE) eglDestroySurface(g_egl, g_surf);
        eglTerminate(g_egl);
        g_egl = EGL_NO_DISPLAY;
    }
    if (g_egl_win) { wl_egl_window_destroy(g_egl_win); g_egl_win = NULL; }
    if (g_layer_surf) { zwlr_layer_surface_v1_destroy(g_layer_surf); g_layer_surf = NULL; }
    if (g_xdg_top) { xdg_toplevel_destroy(g_xdg_top); g_xdg_top = NULL; }
    if (g_xdg_surf) { xdg_surface_destroy(g_xdg_surf); g_xdg_surf = NULL; }
    if (g_wl_surf) { wl_surface_destroy(g_wl_surf); g_wl_surf = NULL; }
    if (g_pointer) { wl_pointer_destroy(g_pointer); g_pointer = NULL; }
    if (g_seat) { wl_seat_destroy(g_seat); g_seat = NULL; }
    if (g_output) { wl_output_destroy(g_output); g_output = NULL; }
    if (g_layer_shell) { zwlr_layer_shell_v1_destroy(g_layer_shell); g_layer_shell = NULL; }
    if (g_xdg_wm_base) { xdg_wm_base_destroy(g_xdg_wm_base); g_xdg_wm_base = NULL; }
    if (g_compositor) { wl_compositor_destroy(g_compositor); g_compositor = NULL; }
    if (g_wl) { wl_display_disconnect(g_wl); g_wl = NULL; }
}
