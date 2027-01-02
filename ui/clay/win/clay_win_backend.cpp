/* SPDX-License-Identifier: MIT
 * Native Win32 + Direct2D + DirectWrite + WIC + Media Foundation backend
 * for ui/clay/purr_clay_studio.c (zero SDL3/Cairo/Pango/GLib/ffmpeg DLLs!).
 */
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <d3d11.h>
#include <dwrite.h>
#include <wincodec.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "clay_win_shims.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

template <class T>
static inline void SafeRel(T **pp) { if (*pp) { (*pp)->Release(); *pp = nullptr; } }

/* ---------------- Global D2D / DWrite / WIC factories (thread-safe via mutex) ---------------- */
static CRITICAL_SECTION g_gfx_lock;
static bool g_gfx_init = false;
static ID2D1Factory *g_d2d = nullptr;
static IDWriteFactory *g_dw = nullptr;
static IWICImagingFactory *g_wic = nullptr;

static void ensure_gfx(void) {
    if (!g_gfx_init) {
        InitializeCriticalSection(&g_gfx_lock);
        g_gfx_init = true;
    }
    EnterCriticalSection(&g_gfx_lock);
    if (!g_d2d) D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &g_d2d);
    if (!g_dw) DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&g_dw));
    if (!g_wic) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void **)&g_wic);
    }
    LeaveCriticalSection(&g_gfx_lock);
}

static std::wstring utf8_to_wide(const char *s, int len = -1) {
    if (!s || (len == 0)) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, len, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, len, &w[0], n);
    if (len < 0 && !w.empty() && w.back() == L'\0') w.pop_back();
    return w;
}

static std::string wide_to_utf8(const wchar_t *w) {
    if (!w || !w[0]) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

/* ---------------- Cairo surface (ARGB32 premultiplied backing memory) ---------------- */
struct cairo_surface_s {
    int w = 0, h = 0, stride = 0;
    uint8_t *data = nullptr;
    bool owns_data = false;
    IWICBitmap *wic_bmp = nullptr;
    ID2D1RenderTarget *rt = nullptr;
    ID2D1SolidColorBrush *br = nullptr;
    uint64_t version = 1;
};

struct PathCmd {
    int type; /* 0=move, 1=line, 2=curve, 3=close */
    float x1, y1, x2, y2, x3, y3;
};

struct SavedState {
    D2D1_MATRIX_3X2_F xform;
    int clip_depth;
    D2D1_COLOR_F color;
    float line_w;
    cairo_line_cap_t cap;
    cairo_line_join_t join;
    cairo_surface_t *src_surf;
    float src_x, src_y;
    bool use_src_surf;
};

struct cairo_s {
    cairo_surface_t *surf = nullptr;
    ID2D1RenderTarget *rt = nullptr;
    ID2D1SolidColorBrush *br = nullptr;
    bool drawing = false;
    D2D1_COLOR_F color = { 1, 1, 1, 1 };
    float line_w = 1.0f;
    cairo_line_cap_t cap = CAIRO_LINE_CAP_BUTT;
    cairo_line_join_t join = CAIRO_LINE_JOIN_MITER;
    cairo_surface_t *src_surf = nullptr;
    float src_x = 0.0f, src_y = 0.0f;
    bool use_src_surf = false;
    float cur_x = 0.0f, cur_y = 0.0f;
    bool has_cur = false;
    D2D1_MATRIX_3X2_F xform = D2D1::Matrix3x2F::Identity();
    D2D1_MATRIX_3X2_F path_xform = D2D1::Matrix3x2F::Identity();
    bool has_path_xform = false;
    int clip_depth = 0;
    int layer_depth = 0;
    std::vector<int> clip_kinds; /* 0=axis, 1=layer */
    std::vector<SavedState> stack;
    std::vector<PathCmd> path;
    ID2D1Layer *layers[8] = {};
    /* Cache bitmaps created from source surfaces on this RT */
    std::vector<std::pair<cairo_surface_t *, std::pair<uint64_t, ID2D1Bitmap *>>> bmp_cache;
};

static ID2D1Bitmap *get_rt_bmp(cairo_t *cr, cairo_surface_t *s) {
    if (!cr || !cr->rt || !s || !s->data || s->w <= 0 || s->h <= 0) return nullptr;
    for (auto &kv : cr->bmp_cache) {
        if (kv.first == s && kv.second.first == s->version && kv.second.second)
            return kv.second.second;
    }
    ID2D1Bitmap *bmp = nullptr;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(cr->rt->CreateBitmap(D2D1::SizeU((UINT)s->w, (UINT)s->h), s->data, (UINT)s->stride, &props, &bmp)))
        return nullptr;
    for (auto &kv : cr->bmp_cache) {
        if (kv.first == s) {
            SafeRel(&kv.second.second);
            kv.second.first = s->version;
            kv.second.second = bmp;
            return bmp;
        }
    }
    cr->bmp_cache.push_back({ s, { s->version, bmp } });
    return bmp;
}

static void sync_surface_to_wic(cairo_surface_t *s) {
    if (!s || !s->wic_bmp || !s->data) return;
    IWICBitmapLock *lk = nullptr;
    WICRect r = { 0, 0, s->w, s->h };
    if (SUCCEEDED(s->wic_bmp->Lock(&r, WICBitmapLockWrite, &lk)) && lk) {
        UINT bsz = 0, st = 0; BYTE *ptr = nullptr;
        if (SUCCEEDED(lk->GetStride(&st)) && SUCCEEDED(lk->GetDataPointer(&bsz, &ptr)) && ptr) {
            for (int y = 0; y < s->h; y++)
                memcpy(ptr + (size_t)y * st, s->data + (size_t)y * s->stride, (size_t)s->w * 4);
        }
        lk->Release();
    }
}

static void sync_wic_to_surface(cairo_surface_t *s) {
    if (!s || !s->wic_bmp || !s->data) return;
    IWICBitmapLock *lk = nullptr;
    WICRect r = { 0, 0, s->w, s->h };
    if (SUCCEEDED(s->wic_bmp->Lock(&r, WICBitmapLockRead, &lk)) && lk) {
        UINT bsz = 0, st = 0; BYTE *ptr = nullptr;
        if (SUCCEEDED(lk->GetStride(&st)) && SUCCEEDED(lk->GetDataPointer(&bsz, &ptr)) && ptr) {
            for (int y = 0; y < s->h; y++)
                memcpy(s->data + (size_t)y * s->stride, ptr + (size_t)y * st, (size_t)s->w * 4);
        }
        lk->Release();
    }
    s->version++;
}

extern "C" {

cairo_surface_t *cairo_image_surface_create(cairo_format_t fmt, int w, int h) {
    (void)fmt;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    cairo_surface_t *s = new cairo_surface_t();
    s->w = w; s->h = h; s->stride = w * 4;
    s->data = (uint8_t *)calloc((size_t)h, (size_t)s->stride);
    s->owns_data = true;
    return s;
}

cairo_surface_t *cairo_image_surface_create_for_data(unsigned char *data, cairo_format_t fmt, int w, int h, int stride) {
    (void)fmt;
    cairo_surface_t *s = new cairo_surface_t();
    s->w = w; s->h = h; s->stride = stride;
    s->data = data;
    s->owns_data = false;
    return s;
}

void cairo_surface_destroy(cairo_surface_t *s) {
    if (!s) return;
    SafeRel(&s->br);
    SafeRel(&s->rt);
    SafeRel(&s->wic_bmp);
    if (s->owns_data) free(s->data);
    delete s;
}

unsigned char *cairo_image_surface_get_data(cairo_surface_t *s) { return s ? s->data : nullptr; }
int cairo_image_surface_get_width(cairo_surface_t *s) { return s ? s->w : 0; }
int cairo_image_surface_get_height(cairo_surface_t *s) { return s ? s->h : 0; }
int cairo_image_surface_get_stride(cairo_surface_t *s) { return s ? s->stride : 0; }
void cairo_surface_mark_dirty(cairo_surface_t *s) { if (s) { sync_surface_to_wic(s); s->version++; } }

void cairo_surface_flush(cairo_surface_t *s) {
    if (!s || !s->rt) return;
    s->rt->EndDraw();
    sync_wic_to_surface(s);
    s->rt->BeginDraw();
}

int cairo_surface_write_to_png(cairo_surface_t *s, const char *filename) {
    if (!s || !s->data || !filename) return 1;
    cairo_surface_flush(s);
    ensure_gfx();
    std::wstring wp = utf8_to_wide(filename);
    IWICStream *stream = nullptr;
    IWICBitmapEncoder *enc = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    HRESULT hr = g_wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(wp.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc);
    if (SUCCEEDED(hr)) hr = enc->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = enc->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize((UINT)s->w, (UINT)s->h);
    WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&pf);
    if (SUCCEEDED(hr)) hr = frame->WritePixels((UINT)s->h, (UINT)s->stride, (UINT)(s->stride * s->h), s->data);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = enc->Commit();
    SafeRel(&frame); SafeRel(&enc); SafeRel(&stream);
    return SUCCEEDED(hr) ? 0 : 1;
}

static void ensure_surface_rt(cairo_surface_t *s) {
    if (!s || s->rt) return;
    ensure_gfx();
    EnterCriticalSection(&g_gfx_lock);
    if (!s->wic_bmp) {
        g_wic->CreateBitmap((UINT)s->w, (UINT)s->h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &s->wic_bmp);
        sync_surface_to_wic(s);
    }
    if (s->wic_bmp) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        g_d2d->CreateWicBitmapRenderTarget(s->wic_bmp, &props, &s->rt);
        if (s->rt) {
            s->rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            s->rt->SetTextAntialiasMode(s->w >= 256 ? D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE : D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            s->rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &s->br);
            s->rt->BeginDraw();
            s->rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        }
    }
    LeaveCriticalSection(&g_gfx_lock);
}

cairo_t *cairo_create(cairo_surface_t *target) {
    ensure_surface_rt(target);
    cairo_t *cr = new cairo_t();
    cr->surf = target;
    cr->rt = target ? target->rt : nullptr;
    cr->br = target ? target->br : nullptr;
    cr->drawing = (cr->rt != nullptr);
    return cr;
}

void cairo_destroy(cairo_t *cr) {
    if (!cr) return;
    while (!cr->clip_kinds.empty()) {
        if (cr->clip_kinds.back() == 1) cr->rt->PopLayer();
        else cr->rt->PopAxisAlignedClip();
        cr->clip_kinds.pop_back();
    }
    for (int i = 0; i < 8; i++) SafeRel(&cr->layers[i]);
    for (auto &kv : cr->bmp_cache) SafeRel(&kv.second.second);
    if (cr->surf && cr->rt) {
        cr->rt->EndDraw();
        sync_wic_to_surface(cr->surf);
        cr->rt->BeginDraw();
    }
    delete cr;
}

void cairo_save(cairo_t *cr) {
    if (!cr) return;
    SavedState ss = {};
    ss.xform = cr->xform;
    ss.clip_depth = (int)cr->clip_kinds.size();
    ss.color = cr->color;
    ss.line_w = cr->line_w;
    ss.cap = cr->cap;
    ss.join = cr->join;
    ss.src_surf = cr->src_surf;
    ss.src_x = cr->src_x;
    ss.src_y = cr->src_y;
    ss.use_src_surf = cr->use_src_surf;
    cr->stack.push_back(ss);
}

void cairo_restore(cairo_t *cr) {
    if (!cr || cr->stack.empty()) return;
    SavedState ss = cr->stack.back();
    cr->stack.pop_back();
    while ((int)cr->clip_kinds.size() > ss.clip_depth) {
        int k = cr->clip_kinds.back();
        cr->clip_kinds.pop_back();
        if (cr->rt) {
            if (k == 1) cr->rt->PopLayer();
            else cr->rt->PopAxisAlignedClip();
        }
    }
    cr->xform = ss.xform;
    if (cr->rt) cr->rt->SetTransform(cr->xform);
    cr->color = ss.color;
    cr->line_w = ss.line_w;
    cr->cap = ss.cap;
    cr->join = ss.join;
    cr->src_surf = ss.src_surf;
    cr->src_x = ss.src_x;
    cr->src_y = ss.src_y;
    cr->use_src_surf = ss.use_src_surf;
}

void cairo_translate(cairo_t *cr, double tx, double ty) {
    if (!cr) return;
    cr->xform = D2D1::Matrix3x2F::Translation((float)tx, (float)ty) * cr->xform;
    if (cr->rt) cr->rt->SetTransform(cr->xform);
}

void cairo_scale(cairo_t *cr, double sx, double sy) {
    if (!cr) return;
    cr->xform = D2D1::Matrix3x2F::Scale((float)sx, (float)sy) * cr->xform;
    if (cr->rt) cr->rt->SetTransform(cr->xform);
}

void cairo_set_source_rgba(cairo_t *cr, double r, double g, double b, double a) {
    if (!cr) return;
    cr->color = D2D1::ColorF((float)r, (float)g, (float)b, (float)a);
    cr->use_src_surf = false;
}

void cairo_set_source_surface(cairo_t *cr, cairo_surface_t *s, double x, double y) {
    if (!cr) return;
    cr->src_surf = s;
    cr->src_x = (float)x;
    cr->src_y = (float)y;
    cr->use_src_surf = (s != nullptr);
}

void cairo_set_line_width(cairo_t *cr, double w) { if (cr) cr->line_w = (float)w; }
void cairo_set_line_cap(cairo_t *cr, cairo_line_cap_t cap) { if (cr) cr->cap = cap; }
void cairo_set_line_join(cairo_t *cr, cairo_line_join_t join) { if (cr) cr->join = join; }
void cairo_new_path(cairo_t *cr) { if (cr) { cr->path.clear(); cr->has_cur = false; cr->has_path_xform = false; } }
void cairo_new_sub_path(cairo_t *cr) { if (cr) cr->has_cur = false; }
void cairo_close_path(cairo_t *cr) { if (cr) cr->path.push_back({ 3, 0,0,0,0,0,0 }); }

void cairo_move_to(cairo_t *cr, double x, double y) {
    if (!cr) return;
    if (cr->path.empty()) { cr->path_xform = cr->xform; cr->has_path_xform = true; }
    cr->path.push_back({ 0, (float)x, (float)y, 0,0,0,0 });
    cr->cur_x = (float)x; cr->cur_y = (float)y; cr->has_cur = true;
}

void cairo_line_to(cairo_t *cr, double x, double y) {
    if (!cr) return;
    if (!cr->has_cur) cairo_move_to(cr, x, y);
    else if (fabs((float)x - cr->cur_x) > 1e-4f || fabs((float)y - cr->cur_y) > 1e-4f) {
        cr->path.push_back({ 1, (float)x, (float)y, 0,0,0,0 });
        cr->cur_x = (float)x; cr->cur_y = (float)y;
    }
}

void cairo_curve_to(cairo_t *cr, double x1, double y1, double x2, double y2, double x3, double y3) {
    if (!cr) return;
    cr->path.push_back({ 2, (float)x1, (float)y1, (float)x2, (float)y2, (float)x3, (float)y3 });
    cr->cur_x = (float)x3; cr->cur_y = (float)y3; cr->has_cur = true;
}

void cairo_arc(cairo_t *cr, double cx, double cy, double r, double a1, double a2) {
    if (!cr) return;
    if (r <= 0.0) {
        if (!cr->has_cur) cairo_move_to(cr, cx, cy);
        else cairo_line_to(cr, cx, cy);
        return;
    }
    double sweep = a2 - a1;
    if (sweep <= 0.0) return;
    int segs = std::max(1, (int)ceil(sweep / (M_PI * 0.5)));
    double step = sweep / segs;
    double k = (4.0 / 3.0) * tan(step * 0.25);
    double sx = cx + cos(a1) * r, sy = cy + sin(a1) * r;
    if (!cr->has_cur) cairo_move_to(cr, sx, sy);
    else cairo_line_to(cr, sx, sy);
    for (int i = 0; i < segs; i++) {
        double t0 = a1 + i * step, t1 = t0 + step;
        double c0 = cos(t0), s0 = sin(t0), c1 = cos(t1), s1 = sin(t1);
        double x1 = cx + r * (c0 - k * s0), y1 = cy + r * (s0 + k * c0);
        double x2 = cx + r * (c1 + k * s1), y2 = cy + r * (s1 - k * c1);
        double x3 = cx + r * c1,            y3 = cy + r * s1;
        cairo_curve_to(cr, x1, y1, x2, y2, x3, y3);
    }
}

void cairo_rectangle(cairo_t *cr, double x, double y, double w, double h) {
    if (!cr) return;
    cairo_move_to(cr, x, y);
    cairo_line_to(cr, x + w, y);
    cairo_line_to(cr, x + w, y + h);
    cairo_line_to(cr, x, y + h);
    cairo_close_path(cr);
}

static ID2D1PathGeometry *build_geo(cairo_t *cr, bool fill_open) {
    if (!cr || cr->path.empty() || !g_d2d) return nullptr;
    ID2D1PathGeometry *geo = nullptr;
    if (FAILED(g_d2d->CreatePathGeometry(&geo)) || !geo) return nullptr;
    ID2D1GeometrySink *sink = nullptr;
    if (FAILED(geo->Open(&sink)) || !sink) { geo->Release(); return nullptr; }
    bool open = false;
    int figs = 0;
    for (const auto &c : cr->path) {
        if (c.type == 0) {
            if (open) sink->EndFigure(fill_open ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
            sink->BeginFigure(D2D1::Point2F(c.x1, c.y1), fill_open ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
            open = true;
            figs++;
        } else if (c.type == 1 && open) {
            sink->AddLine(D2D1::Point2F(c.x1, c.y1));
        } else if (c.type == 2 && open) {
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(c.x1, c.y1), D2D1::Point2F(c.x2, c.y2), D2D1::Point2F(c.x3, c.y3)));
        } else if (c.type == 3 && open) {
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
        }
    }
    if (open) sink->EndFigure(fill_open ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
    sink->Close(); sink->Release();
    if (figs == 0) { geo->Release(); return nullptr; }
    return geo;
}

static bool is_simple_rect(cairo_t *cr, D2D1_RECT_F *out) {
    if (cr->path.size() != 5) return false;
    if (cr->path[0].type != 0 || cr->path[1].type != 1 || cr->path[2].type != 1 ||
        cr->path[3].type != 1 || cr->path[4].type != 3) return false;
    float x0 = cr->path[0].x1, y0 = cr->path[0].y1;
    float x1 = cr->path[2].x1, y1 = cr->path[2].y1;
    if (cr->path[1].x1 == x1 && cr->path[1].y1 == y0 &&
        cr->path[3].x1 == x0 && cr->path[3].y1 == y1) {
        *out = D2D1::RectF(std::min(x0, x1), std::min(y0, y1), std::max(x0, x1), std::max(y0, y1));
        return true;
    }
    return false;
}

void cairo_fill(cairo_t *cr) {
    if (!cr || !cr->rt || !cr->br || cr->path.empty()) return;
    D2D1_RECT_F rc;
    cr->br->SetColor(cr->color);
    if (is_simple_rect(cr, &rc)) {
        cr->rt->FillRectangle(rc, cr->br);
    } else {
        ID2D1PathGeometry *geo = build_geo(cr, true);
        if (geo) { cr->rt->FillGeometry(geo, cr->br); geo->Release(); }
    }
    cr->path.clear(); cr->has_cur = false;
}

void cairo_stroke(cairo_t *cr) {
    if (!cr || !cr->rt || !cr->br || cr->path.empty()) return;
    ID2D1PathGeometry *geo = build_geo(cr, false);
    if (geo) {
        ID2D1StrokeStyle *ss = nullptr;
        D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
            cr->cap == CAIRO_LINE_CAP_ROUND ? D2D1_CAP_STYLE_ROUND : D2D1_CAP_STYLE_FLAT,
            cr->cap == CAIRO_LINE_CAP_ROUND ? D2D1_CAP_STYLE_ROUND : D2D1_CAP_STYLE_FLAT,
            cr->cap == CAIRO_LINE_CAP_ROUND ? D2D1_CAP_STYLE_ROUND : D2D1_CAP_STYLE_FLAT,
            cr->join == CAIRO_LINE_JOIN_ROUND ? D2D1_LINE_JOIN_ROUND : D2D1_LINE_JOIN_MITER);
        g_d2d->CreateStrokeStyle(&sp, nullptr, 0, &ss);
        cr->br->SetColor(cr->color);
        if (cr->has_path_xform) cr->rt->SetTransform(cr->path_xform);
        cr->rt->DrawGeometry(geo, cr->br, cr->line_w, ss);
        if (cr->has_path_xform) cr->rt->SetTransform(cr->xform);
        SafeRel(&ss);
        geo->Release();
    }
    cr->path.clear(); cr->has_cur = false; cr->has_path_xform = false;
}

void cairo_clip(cairo_t *cr) {
    if (!cr || !cr->rt || cr->path.empty()) return;
    D2D1_RECT_F rc;
    if (is_simple_rect(cr, &rc)) {
        cr->rt->PushAxisAlignedClip(rc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        cr->clip_kinds.push_back(0);
    } else {
        ID2D1PathGeometry *geo = build_geo(cr, true);
        if (geo) {
            int slot = 0;
            for (int k : cr->clip_kinds) if (k == 1) slot++;
            if (slot < 8) {
                if (!cr->layers[slot]) cr->rt->CreateLayer(&cr->layers[slot]);
                if (cr->layers[slot]) {
                    cr->rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo), cr->layers[slot]);
                    cr->clip_kinds.push_back(1);
                }
            }
            geo->Release();
        }
    }
    cr->path.clear(); cr->has_cur = false;
}

void cairo_paint_with_alpha(cairo_t *cr, double alpha) {
    if (!cr || !cr->rt) return;
    if (cr->use_src_surf && cr->src_surf) {
        ID2D1Bitmap *bmp = get_rt_bmp(cr, cr->src_surf);
        if (bmp) {
            D2D1_RECT_F dst = D2D1::RectF(cr->src_x, cr->src_y,
                                          cr->src_x + (float)cr->src_surf->w,
                                          cr->src_y + (float)cr->src_surf->h);
            cr->rt->DrawBitmap(bmp, dst, (float)alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    } else if (cr->br) {
        D2D1_SIZE_F sz = cr->surf ? D2D1::SizeF((float)cr->surf->w, (float)cr->surf->h) : cr->rt->GetSize();
        D2D1_COLOR_F c = cr->color; c.a *= (float)alpha;
        cr->br->SetColor(c);
        cr->rt->FillRectangle(D2D1::RectF(0, 0, sz.width, sz.height), cr->br);
    }
}

void cairo_paint(cairo_t *cr) { cairo_paint_with_alpha(cr, 1.0); }

/* ---------------- Pango shim (DirectWrite) ---------------- */
struct PangoFontDescription_s {
    float size_pt = 13.0f;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
};

struct PangoLayout_s {
    IDWriteTextFormat *fmt = nullptr;
    float size_pt = 13.0f;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    std::wstring text;
    float max_w = 10000.0f;
};

PangoFontDescription *pango_font_description_from_string(const char *str) {
    PangoFontDescription *d = new PangoFontDescription();
    if (!str) return d;
    if (strstr(str, "Bold") || strstr(str, "700")) d->weight = DWRITE_FONT_WEIGHT_BOLD;
    else if (strstr(str, "SemiBold") || strstr(str, "600")) d->weight = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    else if (strstr(str, "Medium") || strstr(str, "500")) d->weight = DWRITE_FONT_WEIGHT_MEDIUM;
    /* Find trailing numeric size (e.g. "Inter Medium 13" or "Segoe UI 12px") */
    const char *p = str + strlen(str);
    while (p > str && (p[-1] == ' ' || p[-1] == 'p' || p[-1] == 'x')) p--;
    const char *end = p;
    while (p > str && (isdigit((unsigned char)p[-1]) || p[-1] == '.')) p--;
    if (p < end) {
        float v = (float)atof(p);
        if (v >= 6.0f && v <= 96.0f) d->size_pt = v;
    }
    return d;
}

void pango_font_description_free(PangoFontDescription *desc) { delete desc; }

PangoLayout *pango_cairo_create_layout(cairo_t *cr) {
    (void)cr;
    ensure_gfx();
    return new PangoLayout();
}

static const wchar_t *pick_ui_font_family(void) {
    static const wchar_t *s_fam = nullptr;
    if (s_fam) return s_fam;
    s_fam = L"Segoe UI";
    ensure_gfx();
    if (g_dw) {
        IDWriteFontCollection *fc = nullptr;
        if (SUCCEEDED(g_dw->GetSystemFontCollection(&fc, FALSE)) && fc) {
            UINT32 idx = 0; BOOL exists = FALSE;
            if (SUCCEEDED(fc->FindFamilyName(L"Segoe UI Variable Text", &idx, &exists)) && exists)
                s_fam = L"Segoe UI Variable Text";
            fc->Release();
        }
    }
    return s_fam;
}

void pango_layout_set_font_description(PangoLayout *l, const PangoFontDescription *desc) {
    if (!l || !desc) return;
    if (l->fmt && l->size_pt == desc->size_pt && l->weight == desc->weight) return;
    SafeRel(&l->fmt);
    l->size_pt = desc->size_pt;
    l->weight = desc->weight;
    ensure_gfx();
    g_dw->CreateTextFormat(pick_ui_font_family(), nullptr, l->weight, DWRITE_FONT_STYLE_NORMAL,
                           DWRITE_FONT_STRETCH_NORMAL, l->size_pt, L"en-us", &l->fmt);
    if (l->fmt) l->fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

void pango_layout_set_text(PangoLayout *l, const char *text, int len) {
    if (!l) return;
    l->text = utf8_to_wide(text, len);
}

void pango_layout_set_width(PangoLayout *l, int width) {
    if (!l) return;
    if (width < 0) {
        l->max_w = 10000.0f;
        if (l->fmt) l->fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    } else {
        l->max_w = (float)width / 1024.0f; /* PANGO_SCALE */
        if (l->fmt) l->fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
}

void pango_layout_get_pixel_size(PangoLayout *l, int *w, int *h) {
    if (w) *w = 0;
    if (h) *h = 0;
    if (!l || !g_dw) return;
    if (!l->fmt) {
        PangoFontDescription d;
        pango_layout_set_font_description(l, &d);
    }
    if (!l->fmt) return;
    IDWriteTextLayout *tl = nullptr;
    if (SUCCEEDED(g_dw->CreateTextLayout(l->text.c_str(), (UINT32)l->text.size(), l->fmt,
                                         l->max_w, 4000.0f, &tl)) && tl) {
        DWRITE_TEXT_METRICS m = {};
        if (SUCCEEDED(tl->GetMetrics(&m))) {
            if (w) *w = (int)ceilf(m.widthIncludingTrailingWhitespace);
            if (h) *h = (int)ceilf(m.height);
        }
        tl->Release();
    }
}

void pango_cairo_show_layout(cairo_t *cr, PangoLayout *l) {
    if (!cr || !cr->rt || !cr->br || !l || !g_dw || l->text.empty()) return;
    if (!l->fmt) {
        PangoFontDescription d;
        pango_layout_set_font_description(l, &d);
    }
    if (!l->fmt) return;
    cr->br->SetColor(cr->color);
    cr->rt->DrawText(l->text.c_str(), (UINT32)l->text.size(), l->fmt,
                     D2D1::RectF(cr->cur_x, cr->cur_y, cr->cur_x + l->max_w, cr->cur_y + 4000.0f),
                     cr->br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

/* ---------------- SDL3 shim (Win32 borderless window + GPU D2D present) ---------------- */
struct SDL_Window_s {
    HWND hwnd = nullptr;
    int w = 1200, h = 760;
    float dpi = 96.0f;
    SDL_HitTest hit_cb = nullptr;
    void *hit_data = nullptr;
    std::vector<SDL_Event> queue;
    bool quit = false;
};

struct SDL_Renderer_s {
    SDL_Window *win = nullptr;
    ID2D1HwndRenderTarget *rt = nullptr;
    bool begun = false;
};

struct SDL_Texture_s {
    SDL_Renderer *ren = nullptr;
    int w = 0, h = 0;
    ID2D1Bitmap *bmp = nullptr;
    std::vector<uint8_t> staging;
};

static SDL_Window *g_main_win = nullptr;
static SDL_Renderer *g_hw_ren = nullptr;
static PurrWinResizeCb g_resize_cb = nullptr;
static bool g_win_cls_reg = false;

static void push_ev(SDL_Window *win, const SDL_Event &ev) {
    if (win) win->queue.push_back(ev);
}

#define WM_PURR_WIN_STATE (WM_APP + 10)

static LRESULT CALLBACK clay_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SDL_Window *win = (SDL_Window *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_PURR_WIN_STATE:
        if (win) ShowWindow(hwnd, (int)wp);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCCALCSIZE:
        /* True frameless borderless window: ClientRect == exact WindowRect so the right
         * edge never distorts or drifts out of sync with D2D at 125%/150% DPI. */
        if (wp == TRUE) {
            if (IsZoomed(hwnd)) {
                NCCALCSIZE_PARAMS *ncp = (NCCALCSIZE_PARAMS *)lp;
                HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi = { sizeof(mi) };
                if (GetMonitorInfoW(mon, &mi)) ncp->rgrc[0] = mi.rcWork;
            }
            return 0;
        }
        return 0;
    case WM_NCHITTEST:
        if (win) {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            RECT cr; GetClientRect(hwnd, &cr);
            float sc = win->dpi / 96.0f;
            if (!IsZoomed(hwnd)) {
                int bw = (int)ceilf(8.0f * sc);
                bool left   = (pt.x < bw);
                bool right  = (pt.x >= cr.right - bw);
                bool top    = (pt.y < bw);
                bool bottom = (pt.y >= cr.bottom - bw);
                if (top && left)     return HTTOPLEFT;
                if (top && right)    return HTTOPRIGHT;
                if (bottom && left)  return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left)            return HTLEFT;
                if (right)           return HTRIGHT;
                if (top)             return HTTOP;
                if (bottom)          return HTBOTTOM;
            }
            if (win->hit_cb) {
                SDL_Point sp = { (int)(pt.x / sc), (int)(pt.y / sc) };
                SDL_HitTestResult r = win->hit_cb(win, &sp, win->hit_data);
                switch (r) {
                case SDL_HITTEST_DRAGGABLE:          return HTCAPTION;
                case SDL_HITTEST_RESIZE_TOPLEFT:     return HTTOPLEFT;
                case SDL_HITTEST_RESIZE_TOP:         return HTTOP;
                case SDL_HITTEST_RESIZE_TOPRIGHT:    return HTTOPRIGHT;
                case SDL_HITTEST_RESIZE_RIGHT:       return HTRIGHT;
                case SDL_HITTEST_RESIZE_BOTTOMRIGHT: return HTBOTTOMRIGHT;
                case SDL_HITTEST_RESIZE_BOTTOM:      return HTBOTTOM;
                case SDL_HITTEST_RESIZE_BOTTOMLEFT:  return HTBOTTOMLEFT;
                case SDL_HITTEST_RESIZE_LEFT:        return HTLEFT;
                default:                             return HTCLIENT;
                }
            }
        }
        return HTCLIENT;
    case WM_GETMINMAXINFO:
        if (win) {
            MINMAXINFO *mmi = (MINMAXINFO *)lp;
            float sc = win->dpi / 96.0f;
            mmi->ptMinTrackSize.x = (LONG)(900 * sc);
            mmi->ptMinTrackSize.y = (LONG)(560 * sc);
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi = { sizeof(mi) };
            if (GetMonitorInfoW(mon, &mi)) {
                mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
            }
            return 0;
        }
        break;
    case WM_DPICHANGED:
        if (win) {
            win->dpi = (float)HIWORD(wp);
            const RECT *nr = (const RECT *)lp;
            SetWindowPos(hwnd, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (g_resize_cb) {
                RECT cr; GetClientRect(hwnd, &cr);
                float sc = win->dpi / 96.0f;
                int nw = std::max(1, (int)lroundf((float)(cr.right - cr.left) / sc));
                int nh = std::max(1, (int)lroundf((float)(cr.bottom - cr.top) / sc));
                win->w = nw; win->h = nh;
                g_resize_cb(nw, nh);
            }
            return 0;
        }
        break;
    case WM_SIZE:
        if (win && wp == SIZE_MINIMIZED) {
            /* Clear stuck mouse-down/capture state when minimized so restoring never locks scrolling! */
            ReleaseCapture();
            SDL_Event up = {}; up.type = SDL_EVENT_MOUSE_BUTTON_UP;
            up.button.button = SDL_BUTTON_LEFT;
            push_ev(win, up);
            return 0;
        }
        if (win && wp != SIZE_MINIMIZED) {
            UINT pw = std::max(1u, (UINT)LOWORD(lp));
            UINT ph = std::max(1u, (UINT)HIWORD(lp));
            float sc = win->dpi / 96.0f;
            int nw = std::max(1, (int)lroundf((float)pw / sc));
            int nh = std::max(1, (int)lroundf((float)ph / sc));
            win->w = nw; win->h = nh;
            if (g_hw_ren && g_hw_ren->rt && !g_hw_ren->begun) {
                g_hw_ren->rt->Resize(D2D1::SizeU(pw, ph));
                g_hw_ren->rt->SetDpi(win->dpi, win->dpi);
            }
            /* NEVER re-enter render_frame() while D2D/Clay is mid-frame (prevents maximize crash!) */
            static bool s_in_resize_cb = false;
            if (g_resize_cb && !s_in_resize_cb && !(g_hw_ren && g_hw_ren->begun)) {
                s_in_resize_cb = true;
                g_resize_cb(nw, nh);
                s_in_resize_cb = false;
            }
            SDL_Event ev = {};
            ev.type = SDL_EVENT_WINDOW_RESIZED;
            ev.window.data1 = nw; ev.window.data2 = nh;
            push_ev(win, ev);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps);
        if (g_resize_cb && win && !(g_hw_ren && g_hw_ren->begun)) g_resize_cb(win->w, win->h);
        else if (win) { SDL_Event ev = {}; ev.type = SDL_EVENT_WINDOW_EXPOSED; push_ev(win, ev); }
        return 0;
    }
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (win) {
            SDL_Event ev = {}; ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.button = SDL_BUTTON_LEFT;
            push_ev(win, ev);
        }
        return 0;
    case WM_SETFOCUS:
        if (win) {
            SDL_Event up = {}; up.type = SDL_EVENT_MOUSE_BUTTON_UP;
            up.button.button = SDL_BUTTON_LEFT;
            push_ev(win, up);
            SDL_Event ev = {}; ev.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
            push_ev(win, ev);
        }
        return 0;
    case WM_MOUSEMOVE:
        if (win) {
            float sc = win->dpi / 96.0f;
            SDL_Event ev = {}; ev.type = SDL_EVENT_MOUSE_MOTION;
            ev.motion.x = GET_X_LPARAM(lp) / sc;
            ev.motion.y = GET_Y_LPARAM(lp) / sc;
            push_ev(win, ev);
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (win) {
            SetCapture(hwnd);
            float sc = win->dpi / 96.0f;
            SDL_Event ev = {}; ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            ev.button.button = SDL_BUTTON_LEFT;
            ev.button.x = GET_X_LPARAM(lp) / sc;
            ev.button.y = GET_Y_LPARAM(lp) / sc;
            push_ev(win, ev);
        }
        return 0;
    case WM_LBUTTONUP:
        if (win) {
            ReleaseCapture();
            float sc = win->dpi / 96.0f;
            SDL_Event ev = {}; ev.type = SDL_EVENT_MOUSE_BUTTON_UP;
            ev.button.button = SDL_BUTTON_LEFT;
            ev.button.x = GET_X_LPARAM(lp) / sc;
            ev.button.y = GET_Y_LPARAM(lp) / sc;
            push_ev(win, ev);
        }
        return 0;
    case WM_MOUSEWHEEL:
        if (win) {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            float sc = win->dpi / 96.0f;
            SDL_Event mv = {}; mv.type = SDL_EVENT_MOUSE_MOTION;
            mv.motion.x = pt.x / sc; mv.motion.y = pt.y / sc;
            push_ev(win, mv);
            SDL_Event ev = {}; ev.type = SDL_EVENT_MOUSE_WHEEL;
            ev.wheel.y = (float)GET_WHEEL_DELTA_WPARAM(wp) / 120.0f;
            push_ev(win, ev);
        }
        return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (win) {
            int mod = 0;
            if (GetKeyState(VK_CONTROL) & 0x8000) mod |= SDL_KMOD_CTRL;
            if (GetKeyState(VK_MENU) & 0x8000)    mod |= SDL_KMOD_ALT;
            if (GetKeyState(VK_SHIFT) & 0x8000)   mod |= SDL_KMOD_SHIFT;
            if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) mod |= SDL_KMOD_GUI;
            int k = 0;
            if (wp == VK_BACK) k = SDLK_BACKSPACE;
            else if (wp == VK_RETURN) k = SDLK_RETURN;
            else if (wp == VK_DELETE) k = SDLK_DELETE;
            else if (wp == VK_ESCAPE) k = SDLK_ESCAPE;
            else if (wp == VK_TAB) k = SDLK_TAB;
            else if (wp == VK_SPACE) k = SDLK_SPACE;
            else if (wp == VK_LEFT) k = SDLK_LEFT;
            else if (wp == VK_RIGHT) k = SDLK_RIGHT;
            else if (wp == VK_UP) k = SDLK_UP;
            else if (wp == VK_DOWN) k = SDLK_DOWN;
            else if (wp == VK_PRIOR) k = SDLK_PAGEUP;
            else if (wp == VK_NEXT) k = SDLK_PAGEDOWN;
            else if (wp == VK_HOME) k = SDLK_HOME;
            else if (wp == VK_END) k = SDLK_END;
            else if (wp == VK_INSERT) k = SDLK_INSERT;
            else if (wp >= VK_F1 && wp <= VK_F12) k = SDLK_F1 + (int)(wp - VK_F1);
            else if (wp == VK_OEM_4) k = '[';
            else if (wp == VK_OEM_6) k = ']';
            else if (wp == VK_OEM_COMMA) k = ',';
            else if (wp == VK_OEM_PERIOD) k = '.';
            else if (wp == VK_OEM_2) k = '/';
            else if (wp == VK_OEM_5) k = '\\';
            else if (wp == VK_OEM_MINUS) k = '-';
            else if (wp == VK_OEM_PLUS) k = '=';
            else if (wp == VK_OEM_1) k = ';';
            else if (wp == VK_OEM_7) k = '\'';
            else if (wp == VK_OEM_3) k = '`';
            else if (wp >= 'A' && wp <= 'Z') k = (int)(wp - 'A' + 'a');
            else if (wp >= '0' && wp <= '9') k = (int)wp;
            if (k) {
                SDL_Event ev = {}; ev.type = SDL_EVENT_KEY_DOWN;
                ev.key.key = k;
                ev.key.mod = mod;
                push_ev(win, ev);
            }
        }
        return (msg == WM_SYSKEYDOWN) ? DefWindowProcW(hwnd, msg, wp, lp) : 0;
    case WM_CHAR:
        if (win && wp >= 32 && wp < 0x10000) {
            wchar_t ch = (wchar_t)wp;
            SDL_Event ev = {}; ev.type = SDL_EVENT_TEXT_INPUT;
            WideCharToMultiByte(CP_UTF8, 0, &ch, 1, ev.text.text, (int)sizeof(ev.text.text) - 1, nullptr, nullptr);
            push_ev(win, ev);
        }
        return 0;
    case WM_CLOSE:
        if (win) { SDL_Event ev = {}; ev.type = SDL_EVENT_QUIT; push_ev(win, ev); }
        return 0;
    case WM_DESTROY:
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool SDL_Init(int flags) {
    (void)flags;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    ensure_gfx();
    return true;
}

void SDL_Quit(void) {
    MFShutdown();
}

const char *SDL_GetError(void) { return "win32 error"; }
void SDL_SetHint(const char *name, const char *value) { (void)name; (void)value; }
void SDL_SetAppMetadata(const char *name, const char *ver, const char *id) { (void)name; (void)ver; (void)id; }

SDL_Window *SDL_CreateWindow(const char *title, int w, int h, int flags) {
    (void)flags;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!g_win_cls_reg) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = clay_wndproc;
        wc.hInstance = inst;
        wc.lpszClassName = L"PurrallaxClayStudio";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
        wchar_t *sl = wcsrchr(exe, L'\\');
        if (sl) wcscpy_s(sl + 1, (size_t)(ARRAYSIZE(exe) - (sl + 1 - exe)), L"icon.ico");
        wc.hIcon = (HICON)LoadImageW(nullptr, exe, IMAGE_ICON, 32, 32, LR_LOADFROMFILE);
        if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        RegisterClassExW(&wc);
        g_win_cls_reg = true;
    }
    SDL_Window *win = new SDL_Window();
    win->w = w; win->h = h;
    float sc = (float)GetDpiForSystem() / 96.0f;
    win->dpi = (float)GetDpiForSystem();
    std::wstring wt = utf8_to_wide(title);
    win->hwnd = CreateWindowExW(0, L"PurrallaxClayStudio", wt.c_str(),
                                WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU,
                                CW_USEDEFAULT, CW_USEDEFAULT, (int)(w * sc), (int)(h * sc),
                                nullptr, nullptr, inst, nullptr);
    SetWindowLongPtrW(win->hwnd, GWLP_USERDATA, (LONG_PTR)win);
    DWORD dark = 1;
    DWORD corner = DWMWCP_ROUND;
    COLORREF cap = RGB(0x13, 0x13, 0x15), bd = RGB(0x28, 0x28, 0x2e), txt = RGB(0xe5, 0xe1, 0xe4);
    DwmSetWindowAttribute(win->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(win->hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    DwmSetWindowAttribute(win->hwnd, DWMWA_CAPTION_COLOR, &cap, sizeof(cap));
    DwmSetWindowAttribute(win->hwnd, DWMWA_BORDER_COLOR, &bd, sizeof(bd));
    DwmSetWindowAttribute(win->hwnd, DWMWA_TEXT_COLOR, &txt, sizeof(txt));
    MARGINS m = { 1, 1, 1, 1 };
    DwmExtendFrameIntoClientArea(win->hwnd, &m);
    /* Force WM_NCCALCSIZE recalc before first paint */
    RECT mr = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    int ww = (int)(w * sc), wh = (int)(h * sc);
    SetWindowPos(win->hwnd, nullptr, (mr.right - ww) / 2, (mr.bottom - wh) / 2, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    g_main_win = win;
    return win;
}

void SDL_DestroyWindow(SDL_Window *win) {
    if (!win) return;
    if (win->hwnd) DestroyWindow(win->hwnd);
    if (g_main_win == win) g_main_win = nullptr;
    delete win;
}

void SDL_SetWindowHitTest(SDL_Window *win, SDL_HitTest cb, void *data) {
    if (win) { win->hit_cb = cb; win->hit_data = data; }
}
/* Post asynchronously so clicking Minimize/Maximize/Restore inside Clay's render_frame()
 * never triggers synchronous WM_SIZE re-entrancy while D2D/Clay are mid-frame! */
void SDL_MinimizeWindow(SDL_Window *win) { if (win && win->hwnd) PostMessageW(win->hwnd, WM_PURR_WIN_STATE, SW_MINIMIZE, 0); }
void SDL_MaximizeWindow(SDL_Window *win) { if (win && win->hwnd) PostMessageW(win->hwnd, WM_PURR_WIN_STATE, SW_MAXIMIZE, 0); }
void SDL_RestoreWindow(SDL_Window *win)  { if (win && win->hwnd) PostMessageW(win->hwnd, WM_PURR_WIN_STATE, SW_RESTORE, 0); }
uint32_t SDL_GetWindowFlags(SDL_Window *win) {
    return (win && win->hwnd && IsIconic(win->hwnd)) ? SDL_WINDOW_MINIMIZED : 0;
}

SDL_Renderer *SDL_CreateRenderer(SDL_Window *win, const char *name) {
    (void)name;
    if (!win || !win->hwnd) return nullptr;
    ensure_gfx();
    SDL_Renderer *ren = new SDL_Renderer();
    ren->win = win;
    RECT cr; GetClientRect(win->hwnd, &cr);
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        win->dpi, win->dpi);
    D2D1_HWND_RENDER_TARGET_PROPERTIES hprops = D2D1::HwndRenderTargetProperties(
        win->hwnd, D2D1::SizeU((UINT)std::max(1L, cr.right - cr.left), (UINT)std::max(1L, cr.bottom - cr.top)),
        D2D1_PRESENT_OPTIONS_NONE);
    g_d2d->CreateHwndRenderTarget(&props, &hprops, &ren->rt);
    if (ren->rt) {
        ren->rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        ren->rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    }
    g_hw_ren = ren;
    return ren;
}

void SDL_DestroyRenderer(SDL_Renderer *ren) {
    if (!ren) return;
    if (g_hw_ren == ren) g_hw_ren = nullptr;
    if (ren->begun && ren->rt) ren->rt->EndDraw();
    SafeRel(&ren->rt);
    delete ren;
}

void purr_win_set_resize_cb(PurrWinResizeCb cb) { g_resize_cb = cb; }

cairo_t *purr_win_create_hw_cairo(SDL_Renderer *ren) {
    if (!ren || !ren->rt) return nullptr;
    cairo_t *cr = new cairo_t();
    cr->surf = nullptr;
    cr->rt = ren->rt;
    ren->rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &cr->br);
    return cr;
}

void purr_win_hw_begin(SDL_Renderer *ren, cairo_t *cr) {
    if (!ren || !ren->rt || !cr) return;
    RECT cr_rc; GetClientRect(ren->win->hwnd, &cr_rc);
    D2D1_SIZE_U sz = D2D1::SizeU((UINT)std::max(1L, cr_rc.right - cr_rc.left),
                                 (UINT)std::max(1L, cr_rc.bottom - cr_rc.top));
    D2D1_SIZE_U cur = ren->rt->GetPixelSize();
    if (sz.width != cur.width || sz.height != cur.height) ren->rt->Resize(sz);
    ren->rt->SetDpi(ren->win->dpi, ren->win->dpi);
    ren->rt->SetTransform(D2D1::Matrix3x2F::Identity());
    ren->rt->BeginDraw();
    ren->begun = true;
    cr->xform = D2D1::Matrix3x2F::Identity();
    cr->path.clear();
    cr->stack.clear();
    cr->clip_kinds.clear();
    cr->has_cur = false;
    cr->has_path_xform = false;
    cr->use_src_surf = false;
}

void purr_win_hw_end(SDL_Renderer *ren, cairo_t *cr) {
    if (!ren || !ren->rt || !ren->begun) return;
    if (cr) {
        while (!cr->clip_kinds.empty()) {
            if (cr->clip_kinds.back() == 1) ren->rt->PopLayer();
            else ren->rt->PopAxisAlignedClip();
            cr->clip_kinds.pop_back();
        }
    }
    ren->rt->SetTransform(D2D1::Matrix3x2F::Identity());
    HRESULT hr = ren->rt->EndDraw();
    ren->begun = false;
    if (hr == D2DERR_RECREATE_TARGET && cr) {
        for (auto &kv : cr->bmp_cache) SafeRel(&kv.second.second);
        cr->bmp_cache.clear();
    }
}

void purr_win_render_preview_rounded(SDL_Renderer *ren, SDL_Texture *tex, const SDL_FRect *dst, float radius) {
    if (!ren || !ren->rt || !tex || !tex->bmp || !dst || !g_d2d) return;
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        D2D1::RectF(dst->x, dst->y, dst->x + dst->w, dst->y + dst->h), radius, radius);
    ID2D1RoundedRectangleGeometry *geo = nullptr;
    ID2D1Layer *layer = nullptr;
    ren->rt->SetTransform(D2D1::Matrix3x2F::Identity());
    if (SUCCEEDED(g_d2d->CreateRoundedRectangleGeometry(rr, &geo)) && geo &&
        SUCCEEDED(ren->rt->CreateLayer(&layer)) && layer) {
        ren->rt->PushLayer(D2D1::LayerParameters(rr.rect, geo), layer);
        ren->rt->DrawBitmap(tex->bmp, rr.rect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        ren->rt->PopLayer();
    } else {
        ren->rt->DrawBitmap(tex->bmp, rr.rect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    SafeRel(&layer);
    SafeRel(&geo);
}

const char *SDL_GetRendererName(SDL_Renderer *ren) { (void)ren; return "direct2d"; }

SDL_Texture *SDL_CreateTexture(SDL_Renderer *ren, int fmt, int access, int w, int h) {
    (void)fmt; (void)access;
    if (!ren || !ren->rt) return nullptr;
    SDL_Texture *t = new SDL_Texture();
    t->ren = ren; t->w = std::max(1, w); t->h = std::max(1, h);
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ren->rt->CreateBitmap(D2D1::SizeU((UINT)t->w, (UINT)t->h), nullptr, (UINT)(t->w * 4), &props, &t->bmp);
    return t;
}

void SDL_DestroyTexture(SDL_Texture *tex) {
    if (!tex) return;
    SafeRel(&tex->bmp);
    delete tex;
}

void SDL_SetTextureBlendMode(SDL_Texture *tex, int mode) { (void)tex; (void)mode; }

void SDL_UpdateTexture(SDL_Texture *tex, const void *rect, const void *pixels, int pitch) {
    (void)rect;
    if (!tex || !tex->bmp || !pixels) return;
    D2D1_RECT_U r = D2D1::RectU(0, 0, (UINT)tex->w, (UINT)tex->h);
    tex->bmp->CopyFromMemory(&r, pixels, (UINT)pitch);
}

void SDL_RenderTexture(SDL_Renderer *ren, SDL_Texture *tex, const SDL_FRect *src, const SDL_FRect *dst) {
    (void)src;
    if (!ren || !ren->rt || !tex || !tex->bmp) return;
    if (!ren->begun) {
        RECT cr; GetClientRect(ren->win->hwnd, &cr);
        D2D1_SIZE_U sz = D2D1::SizeU((UINT)std::max(1L, cr.right - cr.left), (UINT)std::max(1L, cr.bottom - cr.top));
        D2D1_SIZE_U cur = ren->rt->GetPixelSize();
        if (sz.width != cur.width || sz.height != cur.height) ren->rt->Resize(sz);
        ren->rt->SetDpi(ren->win->dpi, ren->win->dpi);
        ren->rt->BeginDraw();
        ren->begun = true;
    }
    D2D1_RECT_F dr = dst ? D2D1::RectF(dst->x, dst->y, dst->x + dst->w, dst->y + dst->h)
                         : D2D1::RectF(0, 0, (float)ren->win->w, (float)ren->win->h);
    ren->rt->DrawBitmap(tex->bmp, dr, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void SDL_RenderPresent(SDL_Renderer *ren) {
    if (!ren || !ren->rt || !ren->begun) return;
    ren->rt->EndDraw();
    ren->begun = false;
}

static void pump_win_msgs(void) {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

int SDL_PollEvent(SDL_Event *ev) {
    pump_win_msgs();
    if (!g_main_win || g_main_win->queue.empty()) return 0;
    if (ev) *ev = g_main_win->queue.front();
    g_main_win->queue.erase(g_main_win->queue.begin());
    return 1;
}

int SDL_WaitEventTimeout(SDL_Event *ev, int timeout_ms) {
    if (SDL_PollEvent(ev)) return 1;
    MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)std::max(1, timeout_ms), QS_ALLINPUT);
    return SDL_PollEvent(ev);
}

uint64_t SDL_GetTicksNS(void) {
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (uint64_t)(((double)c.QuadPart * 1e9) / (double)freq.QuadPart);
}

void SDL_Delay(uint32_t ms) { Sleep(ms); }
void SDL_StartTextInput(SDL_Window *win) { (void)win; }
void SDL_StopTextInput(SDL_Window *win) { (void)win; }

bool SDL_OpenURL(const char *url) {
    if (!url || !url[0]) return false;
    std::wstring wu = utf8_to_wide(url);
    return (INT_PTR)ShellExecuteW(nullptr, L"open", wu.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32;
}

static volatile LONG g_file_dlg_open = 0;

struct WinDialogReq {
    SDL_DialogFileCallback cb;
    void *ud;
    HWND owner;
    bool folder_mode;
    std::string default_loc;
};

static DWORD WINAPI win_file_dlg_thread(LPVOID arg) {
    WinDialogReq *req = (WinDialogReq *)arg;
    /* CRITICAL: IFileOpenDialog::Show() MUST run on an STA thread and NEVER synchronously
     * inside render_frame()/build_ui() while D2D BeginDraw() is active (which caused an
     * immediate spinning cursor and "Not Responding" hang on Windows 11!). */
    HRESULT co_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::string picked;
    IFileOpenDialog *dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IFileOpenDialog, (void **)&dlg)) && dlg) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
            opts |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
            if (req->folder_mode) opts |= FOS_PICKFOLDERS;
            else opts |= FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
            dlg->SetOptions(opts);
        }
        if (!req->default_loc.empty()) {
            std::wstring wdir = utf8_to_wide(req->default_loc.c_str());
            IShellItem *dir_item = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(wdir.c_str(), nullptr, IID_IShellItem, (void **)&dir_item)) && dir_item) {
                dlg->SetFolder(dir_item);
                dir_item->Release();
            }
        }
        HWND owner = (req->owner && IsWindow(req->owner)) ? req->owner : nullptr;
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem *item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    picked = wide_to_utf8(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    if (req->cb && !picked.empty()) {
        const char *list[2] = { picked.c_str(), nullptr };
        req->cb(req->ud, list, 0);
    }
    if (req->owner && IsWindow(req->owner)) {
        PostMessageW(req->owner, WM_NULL, 0, 0);
    }
    if (SUCCEEDED(co_hr)) CoUninitialize();
    InterlockedExchange(&g_file_dlg_open, 0);
    delete req;
    return 0;
}

static void launch_win_file_dlg(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                                const char *default_loc, bool folder_mode) {
    if (!cb) return;
    if (InterlockedCompareExchange(&g_file_dlg_open, 1, 0) != 0) return;
    WinDialogReq *req = new WinDialogReq();
    req->cb = cb;
    req->ud = ud;
    req->owner = win ? win->hwnd : nullptr;
    req->folder_mode = folder_mode;
    if (default_loc && default_loc[0]) req->default_loc = default_loc;
    HANDLE t = CreateThread(nullptr, 0, win_file_dlg_thread, req, 0, nullptr);
    if (t) CloseHandle(t);
    else {
        InterlockedExchange(&g_file_dlg_open, 0);
        delete req;
    }
}

void SDL_ShowOpenFileDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                            const SDL_DialogFileFilter *filters, int nfilters,
                            const char *default_loc, bool allow_many) {
    (void)filters; (void)nfilters; (void)allow_many;
    launch_win_file_dlg(cb, ud, win, default_loc, false);
}

void SDL_ShowOpenFolderDialog(SDL_DialogFileCallback cb, void *ud, SDL_Window *win,
                              const char *default_loc, bool allow_many) {
    (void)allow_many;
    launch_win_file_dlg(cb, ud, win, default_loc, true);
}

/* ---------------- Media Foundation streaming preview (local OR https MP4!) ---------------- */
/* Bilinear NV12 -> BGRA cover-crop scaler (BT.709 limited-range, zero per-frame heap alloc!) */
struct PreviewLut {
    UINT vis_w = 0, vis_h = 0, ox = 0, oy = 0, dw = 0, dh = 0;
    double sw = 0, sh = 0, sx0 = 0, sy0 = 0;
    UINT max_x = 0, max_y = 0, max_ux = 0, max_uy = 0;
    std::vector<UINT> ix0, ix1, wx, iux0, iux1, wux;
};

static void nv12_to_bgra_cover_win(const uint8_t *d, UINT len, UINT h, UINT off_x, UINT off_y,
                                   UINT vis_w, UINT vis_h, UINT stride, uint8_t *dst, int dw, int dh,
                                   PreviewLut &lut) {
    if (!stride || !h || !vis_w || !vis_h || dw <= 0 || dh <= 0) return;
    UINT plane_h = h;
    size_t row32 = (size_t)stride + (size_t)stride / 2;
    if (row32 > 0) {
        size_t eff_h = (size_t)len / row32;
        if (eff_h >= (size_t)h && (eff_h & 1u) == 0 && eff_h * row32 == (size_t)len)
            plane_h = (UINT)eff_h;
    }
    if ((size_t)len < (size_t)stride * plane_h + (size_t)stride * (plane_h / 2)) return;
    const uint8_t *yp = d;
    const uint8_t *uvp = d + (size_t)stride * plane_h;
    UINT uv_h = plane_h / 2;
    if (lut.vis_w != vis_w || lut.vis_h != vis_h || lut.ox != off_x || lut.oy != off_y ||
        lut.dw != (UINT)dw || lut.dh != (UINT)dh) {
        lut.vis_w = vis_w; lut.vis_h = vis_h; lut.ox = off_x; lut.oy = off_y;
        lut.dw = (UINT)dw; lut.dh = (UINT)dh;
        double sc = (double)dw / (double)vis_w;
        if ((double)dh / (double)vis_h > sc) sc = (double)dh / (double)vis_h;
        lut.sw = (double)dw / sc; lut.sh = (double)dh / sc;
        if (lut.sw > (double)vis_w) lut.sw = (double)vis_w;
        if (lut.sh > (double)vis_h) lut.sh = (double)vis_h;
        lut.sx0 = (double)off_x + ((double)vis_w - lut.sw) * 0.5;
        lut.sy0 = (double)off_y + ((double)vis_h - lut.sh) * 0.5;
        lut.max_x = std::min(off_x + vis_w, stride) - 1;
        lut.max_y = std::min(off_y + vis_h, h) - 1;
        UINT mux = std::min((off_x + vis_w) / 2, stride / 2);
        lut.max_ux = mux > 0 ? mux - 1 : 0;
        UINT muy = std::min((off_y + vis_h) / 2, uv_h);
        lut.max_uy = muy > 0 ? muy - 1 : 0;
        lut.ix0.resize(dw); lut.ix1.resize(dw); lut.wx.resize(dw);
        lut.iux0.resize(dw); lut.iux1.resize(dw); lut.wux.resize(dw);
        for (int x = 0; x < dw; x++) {
            double fx = lut.sx0 + ((double)x + 0.5) * lut.sw / (double)dw - 0.5;
            if (fx < (double)off_x) fx = (double)off_x;
            if (fx > (double)lut.max_x) fx = (double)lut.max_x;
            UINT a = (UINT)fx;
            lut.ix0[x] = a; lut.ix1[x] = std::min(a + 1, lut.max_x);
            lut.wx[x] = (UINT)((fx - (double)a) * 256.0 + 0.5);
            double ufx = fx * 0.5;
            if (ufx > (double)lut.max_ux) ufx = (double)lut.max_ux;
            UINT ua = (UINT)ufx;
            lut.iux0[x] = ua; lut.iux1[x] = std::min(ua + 1, lut.max_ux);
            lut.wux[x] = (UINT)((ufx - (double)ua) * 256.0 + 0.5);
        }
    }
    for (int y = 0; y < dh; y++) {
        double fy = lut.sy0 + ((double)y + 0.5) * lut.sh / (double)dh - 0.5;
        if (fy < (double)off_y) fy = (double)off_y;
        if (fy > (double)lut.max_y) fy = (double)lut.max_y;
        UINT iy0 = (UINT)fy, iy1 = std::min(iy0 + 1, lut.max_y);
        UINT wy = (UINT)((fy - (double)iy0) * 256.0 + 0.5), wyi = 256 - wy;
        const uint8_t *yr0 = yp + (size_t)iy0 * stride;
        const uint8_t *yr1 = yp + (size_t)iy1 * stride;

        double ufy = fy * 0.5;
        if (ufy > (double)lut.max_uy) ufy = (double)lut.max_uy;
        UINT iuy0 = (UINT)ufy, iuy1 = std::min(iuy0 + 1, lut.max_uy);
        UINT wuy = (UINT)((ufy - (double)iuy0) * 256.0 + 0.5), wuyi = 256 - wuy;
        const uint8_t *uvr0 = uvp + (size_t)iuy0 * stride;
        const uint8_t *uvr1 = uvp + (size_t)iuy1 * stride;

        uint8_t *dr = dst + (size_t)y * dw * 4;
        for (int x = 0; x < dw; x++) {
            UINT a = lut.ix0[x], b = lut.ix1[x], tx = lut.wx[x], txi = 256 - tx;
            UINT y0 = (yr0[a] * txi + yr0[b] * tx + 128) >> 8;
            UINT y1 = (yr1[a] * txi + yr1[b] * tx + 128) >> 8;
            int Y = (int)((y0 * wyi + y1 * wy + 128) >> 8) - 16;
            if (Y < 0) Y = 0;

            UINT ua = lut.iux0[x] * 2, ub = lut.iux1[x] * 2, utx = lut.wux[x], utxi = 256 - utx;
            UINT u0 = (uvr0[ua] * utxi + uvr0[ub] * utx + 128) >> 8;
            UINT u1 = (uvr1[ua] * utxi + uvr1[ub] * utx + 128) >> 8;
            int U = (int)((u0 * wuyi + u1 * wuy + 128) >> 8) - 128;

            UINT v0 = (uvr0[ua + 1] * utxi + uvr0[ub + 1] * utx + 128) >> 8;
            UINT v1 = (uvr1[ua + 1] * utxi + uvr1[ub + 1] * utx + 128) >> 8;
            int V = (int)((v0 * wuyi + v1 * wuy + 128) >> 8) - 128;

            int C = Y * 298;
            int r = (C + 459 * V + 128) >> 8;
            int g = (C - 55 * U - 136 * V + 128) >> 8;
            int bl = (C + 541 * U + 128) >> 8;
            dr[x * 4 + 0] = (uint8_t)(bl < 0 ? 0 : (bl > 255 ? 255 : bl));
            dr[x * 4 + 1] = (uint8_t)(g < 0 ? 0 : (g > 255 ? 255 : g));
            dr[x * 4 + 2] = (uint8_t)(r < 0 ? 0 : (r > 255 ? 255 : r));
            dr[x * 4 + 3] = 255;
        }
    }
}

bool purr_win_prev_stream(const char *src, int dw, int dh,
                          volatile LONG *cur_gen, int my_gen,
                          uint8_t *out_bgra, void (*on_frame)(void *ud), void *ud) {
    if (!src || !src[0] || !out_bgra) return false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    std::wstring wsrc = utf8_to_wide(src);

    /* Attach D3D11 DXVA device manager so QuickSync/NVDEC/VCN decodes video on GPU (~1% CPU instead of 100%!) */
    ID3D11Device *d3d_dev = nullptr;
    ID3D11DeviceContext *d3d_ctx = nullptr;
    IMFDXGIDeviceManager *dxgi_mgr = nullptr;
    UINT reset_tok = 0;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                    D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                    nullptr, 0, D3D11_SDK_VERSION, &d3d_dev, &fl, &d3d_ctx))) {
        ID3D10Multithread *mt = nullptr;
        if (SUCCEEDED(d3d_dev->QueryInterface(IID_PPV_ARGS(&mt))) && mt) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&reset_tok, &dxgi_mgr)) && dxgi_mgr) {
            dxgi_mgr->ResetDevice(d3d_dev, reset_tok);
        }
    }

    IMFAttributes *attrs = nullptr;
    IMFSourceReader *r = nullptr;
    ID3D11Texture2D *stage_tex = nullptr;
    UINT stage_w = 0, stage_h = 0;
    bool got_any = false;
    PreviewLut lut;

    if (SUCCEEDED(MFCreateAttributes(&attrs, 4))) {
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (dxgi_mgr) attrs->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, dxgi_mgr);
        if (SUCCEEDED(MFCreateSourceReaderFromURL(wsrc.c_str(), attrs, &r)) && r) {
            r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
            r->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
            IMFMediaType *req = nullptr;
            if (SUCCEEDED(MFCreateMediaType(&req))) {
                req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                req->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                HRESULT hr = r->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, req);
                req->Release();
                UINT w = 0, h = 0, ox = 0, oy = 0, vw = 0, vh = 0, stride = 0;
                if (SUCCEEDED(hr)) {
                    IMFMediaType *cur = nullptr;
                    if (SUCCEEDED(r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
                        UINT64 sz = 0;
                        if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_SIZE, &sz))) {
                            w = (UINT)(sz >> 32); h = (UINT)(sz & 0xffffffffu); vw = w; vh = h;
                        }
                        MFVideoArea area = {}; UINT32 bsz = 0;
                        if (SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof(area), &bsz)) &&
                            bsz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                            ox = (UINT)std::max(0, (int)area.OffsetX.value);
                            oy = (UINT)std::max(0, (int)area.OffsetY.value);
                            vw = (UINT)area.Area.cx; vh = (UINT)area.Area.cy;
                        }
                        UINT32 st = 0;
                        if (FAILED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) st = w;
                        stride = (UINT)abs((int)st);
                        if (stride < w) stride = w;
                        cur->Release();
                    }
                }
                if (w > 0 && h > 0) {
                    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
                    double qfreq = (double)fq.QuadPart, base_ts = -1.0, base_qpc = 0.0, last_push = -1.0;
                    while (*cur_gen == my_gen) {
                        DWORD si = 0, flg = 0; LONGLONG ts = 0; IMFSample *s = nullptr;
                        HRESULT rh = r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &flg, &ts, &s);
                        if (FAILED(rh) || (flg & MF_SOURCE_READERF_ERROR)) { if (s) s->Release(); break; }
                        if (flg & MF_SOURCE_READERF_ENDOFSTREAM) {
                            if (s) s->Release();
                            PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = 0;
                            r->SetCurrentPosition(GUID_NULL, pos);
                            PropVariantClear(&pos);
                            base_ts = -1.0; last_push = -1.0;
                            Sleep(24);
                            continue;
                        }
                        if (!s) continue;
                        LARGE_INTEGER q; QueryPerformanceCounter(&q);
                        double now = (double)q.QuadPart / qfreq;
                        if (ts >= 0) {
                            double t = (double)ts / 10000000.0;
                            if (base_ts < 0.0) { base_ts = t; base_qpc = now; }
                            double wait_ms = (base_qpc + (t - base_ts) - now) * 1000.0;
                            if (wait_ms > 2.0 && wait_ms < 400.0) Sleep((DWORD)wait_ms);
                            QueryPerformanceCounter(&q);
                            now = (double)q.QuadPart / qfreq;
                        }
                        if (*cur_gen != my_gen) { s->Release(); break; }
                        /* Pace preview to ~15 fps — silky smooth for inspector card at minimal CPU */
                        if (last_push >= 0.0 && (now - last_push) < (1.0 / 15.0)) { s->Release(); continue; }

                        bool decoded_hw = false;
                        IMFMediaBuffer *raw_buf = nullptr;
                        if (d3d_dev && d3d_ctx && SUCCEEDED(s->GetBufferByIndex(0, &raw_buf)) && raw_buf) {
                            IMFDXGIBuffer *dxgi_buf = nullptr;
                            if (SUCCEEDED(raw_buf->QueryInterface(IID_PPV_ARGS(&dxgi_buf))) && dxgi_buf) {
                                ID3D11Texture2D *src_tex = nullptr; UINT sub_idx = 0;
                                if (SUCCEEDED(dxgi_buf->GetResource(IID_PPV_ARGS(&src_tex))) && src_tex) {
                                    dxgi_buf->GetSubresourceIndex(&sub_idx);
                                    D3D11_TEXTURE2D_DESC td = {}; src_tex->GetDesc(&td);
                                    if (!stage_tex || stage_w != td.Width || stage_h != td.Height) {
                                        SafeRel(&stage_tex);
                                        D3D11_TEXTURE2D_DESC sd = td;
                                        sd.ArraySize = 1; sd.MipLevels = 1;
                                        sd.BindFlags = 0; sd.MiscFlags = 0;
                                        sd.Usage = D3D11_USAGE_STAGING;
                                        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                                        if (SUCCEEDED(d3d_dev->CreateTexture2D(&sd, nullptr, &stage_tex))) {
                                            stage_w = td.Width; stage_h = td.Height;
                                        }
                                    }
                                    if (stage_tex) {
                                        d3d_ctx->CopySubresourceRegion(stage_tex, 0, 0, 0, 0, src_tex, sub_idx, nullptr);
                                        D3D11_MAPPED_SUBRESOURCE map = {};
                                        if (SUCCEEDED(d3d_ctx->Map(stage_tex, 0, D3D11_MAP_READ, 0, &map)) && map.pData) {
                                            nv12_to_bgra_cover_win((const uint8_t *)map.pData,
                                                                   map.RowPitch * stage_h + map.RowPitch * (stage_h / 2),
                                                                   stage_h, ox, oy, vw, vh, map.RowPitch,
                                                                   out_bgra, dw, dh, lut);
                                            d3d_ctx->Unmap(stage_tex, 0);
                                            decoded_hw = true;
                                            if (*cur_gen == my_gen) {
                                                last_push = now; got_any = true;
                                                if (on_frame) on_frame(ud);
                                            }
                                        }
                                    }
                                    src_tex->Release();
                                }
                                dxgi_buf->Release();
                            }
                            raw_buf->Release();
                        }
                        if (!decoded_hw) {
                            IMFMediaBuffer *buf = nullptr;
                            if (SUCCEEDED(s->ConvertToContiguousBuffer(&buf)) && buf) {
                                uint8_t *d = nullptr; DWORD mx = 0, cl = 0;
                                if (SUCCEEDED(buf->Lock(&d, &mx, &cl)) && d) {
                                    nv12_to_bgra_cover_win(d, cl, h, ox, oy, vw, vh, stride, out_bgra, dw, dh, lut);
                                    buf->Unlock();
                                    if (*cur_gen == my_gen) {
                                        last_push = now; got_any = true;
                                        if (on_frame) on_frame(ud);
                                    }
                                }
                                buf->Release();
                            }
                        }
                        s->Release();
                    }
                }
            }
            r->Release();
        }
        attrs->Release();
    }
    SafeRel(&stage_tex);
    SafeRel(&dxgi_mgr);
    SafeRel(&d3d_ctx);
    SafeRel(&d3d_dev);
    return got_any;
}

} /* extern "C" */
