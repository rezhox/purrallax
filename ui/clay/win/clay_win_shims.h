/* SPDX-License-Identifier: MIT
 * Minimal SDL3 + Cairo + Pango + curl C ABI shim for running ui/clay/purr_clay_studio.c
 * natively on Windows using Win32 + Direct2D + DirectWrite + WinHTTP (zero external DLLs!).
 */
#ifndef PURR_CLAY_WIN_SHIMS_H
#define PURR_CLAY_WIN_SHIMS_H

#include "glib_mini.h"
#include <math.h>
#include <stdint.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SDLCALL
#define SDLCALL
#endif

/* ---------------- curl no-ops (WinHTTP needs no global init) ---------------- */
#define CURL_GLOBAL_ALL 0
#define CURL_GLOBAL_DEFAULT 0
static inline int curl_global_init(long flags) { (void)flags; return 0; }
static inline void curl_global_cleanup(void) {}

/* ---------------- Cairo shim (backed by Direct2D + RGBA8 offscreen buffers) ---------------- */
typedef enum {
    CAIRO_FORMAT_ARGB32 = 0
} cairo_format_t;

typedef enum {
    CAIRO_LINE_CAP_BUTT = 0,
    CAIRO_LINE_CAP_ROUND = 1
} cairo_line_cap_t;

typedef enum {
    CAIRO_LINE_JOIN_MITER = 0,
    CAIRO_LINE_JOIN_ROUND = 1
} cairo_line_join_t;

typedef struct cairo_surface_s cairo_surface_t;
typedef struct cairo_s cairo_t;

cairo_surface_t *cairo_image_surface_create(cairo_format_t fmt, int w, int h);
cairo_surface_t *cairo_image_surface_create_for_data(unsigned char *data, cairo_format_t fmt, int w, int h, int stride);
void cairo_surface_destroy(cairo_surface_t *s);
unsigned char *cairo_image_surface_get_data(cairo_surface_t *s);
int cairo_image_surface_get_width(cairo_surface_t *s);
int cairo_image_surface_get_height(cairo_surface_t *s);
int cairo_image_surface_get_stride(cairo_surface_t *s);
void cairo_surface_flush(cairo_surface_t *s);
void cairo_surface_mark_dirty(cairo_surface_t *s);
int cairo_surface_write_to_png(cairo_surface_t *s, const char *filename);

cairo_t *cairo_create(cairo_surface_t *target);
void cairo_destroy(cairo_t *cr);
void cairo_save(cairo_t *cr);
void cairo_restore(cairo_t *cr);
void cairo_translate(cairo_t *cr, double tx, double ty);
void cairo_scale(cairo_t *cr, double sx, double sy);
void cairo_set_source_rgba(cairo_t *cr, double r, double g, double b, double a);
void cairo_set_source_surface(cairo_t *cr, cairo_surface_t *s, double x, double y);
void cairo_set_line_width(cairo_t *cr, double w);
void cairo_set_line_cap(cairo_t *cr, cairo_line_cap_t cap);
void cairo_set_line_join(cairo_t *cr, cairo_line_join_t join);
void cairo_new_path(cairo_t *cr);
void cairo_new_sub_path(cairo_t *cr);
void cairo_close_path(cairo_t *cr);
void cairo_move_to(cairo_t *cr, double x, double y);
void cairo_line_to(cairo_t *cr, double x, double y);
void cairo_curve_to(cairo_t *cr, double x1, double y1, double x2, double y2, double x3, double y3);
void cairo_arc(cairo_t *cr, double cx, double cy, double r, double a1, double a2);
void cairo_rectangle(cairo_t *cr, double x, double y, double w, double h);
void cairo_fill(cairo_t *cr);
void cairo_stroke(cairo_t *cr);
void cairo_clip(cairo_t *cr);
void cairo_paint(cairo_t *cr);
void cairo_paint_with_alpha(cairo_t *cr, double alpha);

/* ---------------- Pango shim (backed by DirectWrite) ---------------- */
typedef struct PangoFontDescription_s PangoFontDescription;
typedef struct PangoLayout_s PangoLayout;

PangoFontDescription *pango_font_description_from_string(const char *str);
void pango_font_description_free(PangoFontDescription *desc);
PangoLayout *pango_cairo_create_layout(cairo_t *cr);
void pango_layout_set_font_description(PangoLayout *l, const PangoFontDescription *desc);
void pango_layout_set_text(PangoLayout *l, const char *text, int len);
void pango_layout_set_width(PangoLayout *l, int width);
void pango_layout_get_pixel_size(PangoLayout *l, int *w, int *h);
void pango_cairo_show_layout(cairo_t *cr, PangoLayout *l);

/* ---------------- SDL3 shim (backed by Win32 + Direct2D HWND) ---------------- */
typedef struct SDL_Window_s SDL_Window;
typedef struct SDL_Renderer_s SDL_Renderer;
typedef struct SDL_Texture_s SDL_Texture;

typedef struct { int x, y; } SDL_Point;
typedef struct { float x, y, w, h; } SDL_FRect;

typedef enum {
    SDL_HITTEST_NORMAL = 0,
    SDL_HITTEST_DRAGGABLE,
    SDL_HITTEST_RESIZE_TOPLEFT,
    SDL_HITTEST_RESIZE_TOP,
    SDL_HITTEST_RESIZE_TOPRIGHT,
    SDL_HITTEST_RESIZE_RIGHT,
    SDL_HITTEST_RESIZE_BOTTOMRIGHT,
    SDL_HITTEST_RESIZE_BOTTOM,
    SDL_HITTEST_RESIZE_BOTTOMLEFT,
    SDL_HITTEST_RESIZE_LEFT
} SDL_HitTestResult;

typedef SDL_HitTestResult (SDLCALL *SDL_HitTest)(SDL_Window *win, const SDL_Point *area, void *data);
typedef void (SDLCALL *SDL_DialogFileCallback)(void *userdata, const char *const *filelist, int filter);
typedef struct { const char *name; const char *pattern; } SDL_DialogFileFilter;

#define SDL_INIT_VIDEO 1
#define SDL_HINT_APP_ID "SDL_APP_ID"
#define SDL_HINT_RENDER_VSYNC "SDL_RENDER_VSYNC"
#define SDL_WINDOW_BORDERLESS 1
#define SDL_WINDOW_RESIZABLE  2
#define SDL_WINDOW_MINIMIZED  4
#define SDL_PIXELFORMAT_ARGB8888 1
#define SDL_TEXTUREACCESS_STREAMING 1
#define SDL_BLENDMODE_BLEND 1
#define SDL_BUTTON_LEFT 1

#define SDLK_BACKSPACE 8
#define SDLK_TAB       9
#define SDLK_RETURN    13
#define SDLK_KP_ENTER  13
#define SDLK_ESCAPE    27
#define SDLK_SPACE     32
#define SDLK_DELETE    127
#define SDLK_CAPSLOCK  0x40000039
#define SDLK_F1        0x4000003a
#define SDLK_F2        0x4000003b
#define SDLK_F3        0x4000003c
#define SDLK_F4        0x4000003d
#define SDLK_F5        0x4000003e
#define SDLK_F6        0x4000003f
#define SDLK_F7        0x40000040
#define SDLK_F8        0x40000041
#define SDLK_F9        0x40000042
#define SDLK_F10       0x40000043
#define SDLK_F11       0x40000044
#define SDLK_F12       0x40000045
#define SDLK_INSERT    0x40000049
#define SDLK_HOME      0x4000004a
#define SDLK_PAGEUP    0x4000004b
#define SDLK_END       0x4000004d
#define SDLK_PAGEDOWN  0x4000004e
#define SDLK_RIGHT     0x4000004f
#define SDLK_LEFT      0x40000050
#define SDLK_DOWN      0x40000051
#define SDLK_UP        0x40000052
#define SDLK_LCTRL     0x400000e0
#define SDLK_LSHIFT    0x400000e1
#define SDLK_LALT      0x400000e2
#define SDLK_LGUI      0x400000e3
#define SDLK_RCTRL     0x400000e4
#define SDLK_RSHIFT    0x400000e5
#define SDLK_RALT      0x400000e6
#define SDLK_RGUI      0x400000e7
#define SDL_KMOD_CTRL  0x00c0
#define SDL_KMOD_ALT   0x0300
#define SDL_KMOD_SHIFT 0x0003
#define SDL_KMOD_GUI   0x0c00

enum {
    SDL_EVENT_QUIT = 1,
    SDL_EVENT_WINDOW_EXPOSED,
    SDL_EVENT_WINDOW_FOCUS_GAINED,
    SDL_EVENT_WINDOW_RESIZED,
    SDL_EVENT_MOUSE_MOTION,
    SDL_EVENT_MOUSE_BUTTON_DOWN,
    SDL_EVENT_MOUSE_BUTTON_UP,
    SDL_EVENT_MOUSE_WHEEL,
    SDL_EVENT_TEXT_INPUT,
    SDL_EVENT_KEY_DOWN
};

typedef struct {
    int type;
    struct { int data1, data2; } window;
    struct { float x, y; } motion;
    struct { int button; float x, y; } button;
    struct { float y; } wheel;
    struct { char text[64]; } text;
    struct { int key; int mod; } key;
} SDL_Event;

bool SDL_Init(int flags);
void SDL_Quit(void);
const char *SDL_GetError(void);
void SDL_SetHint(const char *name, const char *value);
void SDL_SetAppMetadata(const char *name, const char *ver, const char *id);
SDL_Window *SDL_CreateWindow(const char *title, int w, int h, int flags);
void SDL_DestroyWindow(SDL_Window *win);
void SDL_SetWindowHitTest(SDL_Window *win, SDL_HitTest cb, void *data);
void SDL_MinimizeWindow(SDL_Window *win);
void SDL_MaximizeWindow(SDL_Window *win);
void SDL_RestoreWindow(SDL_Window *win);
uint32_t SDL_GetWindowFlags(SDL_Window *win);
SDL_Renderer *SDL_CreateRenderer(SDL_Window *win, const char *name);
void SDL_DestroyRenderer(SDL_Renderer *ren);
const char *SDL_GetRendererName(SDL_Renderer *ren);
SDL_Texture *SDL_CreateTexture(SDL_Renderer *ren, int fmt, int access, int w, int h);
void SDL_DestroyTexture(SDL_Texture *tex);
void SDL_SetTextureBlendMode(SDL_Texture *tex, int mode);
void SDL_UpdateTexture(SDL_Texture *tex, const void *rect, const void *pixels, int pitch);
void SDL_RenderTexture(SDL_Renderer *ren, SDL_Texture *tex, const SDL_FRect *src, const SDL_FRect *dst);
void SDL_RenderPresent(SDL_Renderer *ren);
int SDL_PollEvent(SDL_Event *ev);
int SDL_WaitEventTimeout(SDL_Event *ev, int timeout_ms);
uint64_t SDL_GetTicksNS(void);
void SDL_Delay(uint32_t ms);
void SDL_StartTextInput(SDL_Window *win);
void SDL_StopTextInput(SDL_Window *win);
bool SDL_OpenURL(const char *url);
void SDL_ShowOpenFileDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                            const SDL_DialogFileFilter *filters, int nfilters,
                            const char *default_loc, bool allow_many);
void SDL_ShowOpenFolderDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                              const char *default_loc, bool allow_many);

/* Windows-only live preview helper (Media Foundation NV12 -> BGRA with 16-aligned fix) */
bool purr_win_prev_stream(const char *src, int w, int h,
                          volatile LONG *cur_gen, int my_gen,
                          uint8_t *out_bgra, void (*on_frame)(void *ud), void *ud);

/* Mark a cairo_surface_t as the main window Direct2D render target (internal) */
void purr_win_attach_window_surface(SDL_Window *win, cairo_surface_t *surf);

/* Native GPU Direct2D rendering + live modal resize repaint + rounded preview blit */
typedef void (*PurrWinResizeCb)(int w, int h);
void purr_win_set_resize_cb(PurrWinResizeCb cb);
cairo_t *purr_win_create_hw_cairo(SDL_Renderer *ren);
void purr_win_hw_begin(SDL_Renderer *ren, cairo_t *cr);
void purr_win_hw_end(SDL_Renderer *ren, cairo_t *cr);
void purr_win_render_preview_rounded(SDL_Renderer *ren, SDL_Texture *tex, const SDL_FRect *dst, float radius);

#ifdef __cplusplus
}
#endif
#endif /* PURR_CLAY_WIN_SHIMS_H */
