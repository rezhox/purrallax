// Purrallax Windows Studio — Direct2D / DirectWrite / WIC UI
// Matches ui/linux/purrallax_ui.py 1:1 in layout, palette, vector icons,
// rounded anti-aliased geometry, DPI scaling, animated brand mark, and
// zero-flicker GPU rendering (no child D3D11 HWND fighting GDI).
//
// All UI/GPU resources are released when the Studio window is closed so the
// background wallpaper host stays as light as possible.

#ifdef _WIN32
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <urlmon.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <vector>
#include <string>
#include <algorithm>
#include "studio_d2d.h"
#include "studio_preview.h"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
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

static inline D2D1_COLOR_F hex(uint32_t rgb, float a = 1.0f) {
    return D2D1::ColorF(((rgb >> 16) & 0xff) / 255.0f,
                        ((rgb >> 8) & 0xff) / 255.0f,
                        (rgb & 0xff) / 255.0f, a);
}

// Exact palette from ui/linux/purrallax_ui.py
static const uint32_t C_CANVAS     = 0x131315;
static const uint32_t C_SIDEBAR    = 0x1b1b1d;
static const uint32_t C_FRAME      = 0x201f21;
static const uint32_t C_BORDER     = 0x2a2a2c;
static const uint32_t C_BORDER_SEC = 0x353437;
static const uint32_t C_BORDER_MON = 0x444749;
static const uint32_t C_BORDER_HI  = 0x5d5e60;
static const uint32_t C_ACTIVE     = 0x2a2a2c;
static const uint32_t C_HOVER_NAV  = 0x242427;
static const uint32_t C_TEXT       = 0xe5e1e4;
static const uint32_t C_TEXT_SEC   = 0xc4c7c9;
static const uint32_t C_TEXT_MUTED = 0x8e9193;
static const uint32_t C_TEXT_DARK  = 0x2f3132;
static const uint32_t C_WHITE      = 0xffffff;
static const uint32_t C_WHITE_HOV  = 0xe2e2e3;
static const uint32_t C_UPVOTE     = 0xb4b7ba;

static const UINT WM_STUDIO_ASYNC = WM_APP + 41;
static const UINT_PTR TIMER_SPLASH = 1;
static const UINT_PTR TIMER_ANIM   = 2;
static const UINT_PTR TIMER_TOAST  = 3;
static const int ID_SEARCH_EDIT = 900;

static const int PREVIEW_W = 260;
static const int PREVIEW_H = 152;
static const int SIDEBAR_W = 216;
static const int INSP_W    = 300;
static const int CARD_W    = 196;
static const int CARD_H    = 122;

static const char *DEFAULT_FEED_URL =
    "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json";

template <class T>
static inline T clamp_v(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

template <class T>
static void SafeRelease(T **pp) {
    if (*pp) { (*pp)->Release(); *pp = nullptr; }
}

// ------------------------------------------------------------------ SHA-256
typedef struct { uint32_t h[8]; uint64_t bits; uint8_t buf[64]; size_t n; } Sha256;
static const uint32_t SHA_K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};
static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256_block(Sha256 *s, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i*4]<<24)|((uint32_t)p[i*4+1]<<16)|((uint32_t)p[i*4+2]<<8)|p[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i-15],7)^rotr32(w[i-15],18)^(w[i-15]>>3);
        uint32_t s1 = rotr32(w[i-2],17)^rotr32(w[i-2],19)^(w[i-2]>>10);
        w[i] = w[i-16]+s0+w[i-7]+s1;
    }
    a=s->h[0]; b=s->h[1]; c=s->h[2]; d=s->h[3]; e=s->h[4]; f=s->h[5]; g=s->h[6]; h=s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
        uint32_t ch = (e&f)^(~e&g);
        uint32_t t1 = h+S1+ch+SHA_K[i]+w[i];
        uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
        uint32_t maj = (a&b)^(a&c)^(b&c);
        uint32_t t2 = S0+maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    s->h[0]+=a; s->h[1]+=b; s->h[2]+=c; s->h[3]+=d;
    s->h[4]+=e; s->h[5]+=f; s->h[6]+=g; s->h[7]+=h;
}
static void sha256_init(Sha256 *s) {
    s->h[0]=0x6a09e667u; s->h[1]=0xbb67ae85u; s->h[2]=0x3c6ef372u; s->h[3]=0xa54ff53au;
    s->h[4]=0x510e527fu; s->h[5]=0x9b05688cu; s->h[6]=0x1f83d9abu; s->h[7]=0x5be0cd19u;
    s->bits = 0; s->n = 0;
}
static void sha256_update(Sha256 *s, const uint8_t *data, size_t len) {
    s->bits += (uint64_t)len * 8;
    while (len > 0) {
        size_t take = 64 - s->n; if (take > len) take = len;
        memcpy(s->buf + s->n, data, take);
        s->n += take; data += take; len -= take;
        if (s->n == 64) { sha256_block(s, s->buf); s->n = 0; }
    }
}
static void sha256_hex(Sha256 *s, char out[65]) {
    uint64_t bits = s->bits;
    uint8_t pad = 0x80, zero = 0;
    sha256_update(s, &pad, 1);
    while (s->n != 56) sha256_update(s, &zero, 1);
    for (int i = 0; i < 8; i++) s->buf[s->n++] = (uint8_t)(bits >> (56 - i * 8));
    sha256_block(s, s->buf);
    static const char *hx = "0123456789abcdef";
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++) out[i*8+j] = hx[(s->h[i]>>(28-j*4))&0xf];
    out[64] = 0;
}
static bool sha256_file(const wchar_t *path, char out[65]) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return false;
    Sha256 s; sha256_init(&s);
    uint8_t buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) sha256_update(&s, buf, n);
    fclose(f);
    sha256_hex(&s, out);
    return true;
}

static unsigned fnv1a(const char *s) {
    unsigned h = 2166136261u;
    for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
    return h;
}

static void cache_dir(wchar_t *out, size_t cap) {
    wchar_t base[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, ARRAYSIZE(base)))
        purr_host_get_exe_dir(base, ARRAYSIZE(base));
    wchar_t parent[MAX_PATH];
    _snwprintf_s(parent, ARRAYSIZE(parent), _TRUNCATE, L"%s\\Purrallax", base);
    CreateDirectoryW(parent, nullptr);
    _snwprintf_s(out, cap, _TRUNCATE, L"%s\\thumbs", parent);
    CreateDirectoryW(out, nullptr);
}

static void lib_thumb_cache(const wchar_t *media, wchar_t *out, size_t cap) {
    WIN32_FILE_ATTRIBUTE_DATA fad;
    ULONGLONG sz = 0, mt = 0;
    if (GetFileAttributesExW(media, GetFileExInfoStandard, &fad)) {
        sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        mt = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
    }
    unsigned h = 2166136261u;
    for (const wchar_t *p = media; *p; p++) { h ^= (unsigned)*p; h *= 16777619u; }
    h ^= (unsigned)(sz ^ (sz >> 32)); h *= 16777619u;
    h ^= (unsigned)(mt ^ (mt >> 32)); h *= 16777619u;
    wchar_t dir[MAX_PATH]; cache_dir(dir, ARRAYSIZE(dir));
    _snwprintf_s(out, cap, _TRUNCATE, L"%s\\lib_%08x.bmp", dir, h);
}

// ------------------------------------------------------------------ JSON helpers
static void sp_ws(const char **p) {
    while (**p==' '||**p=='\t'||**p=='\r'||**p=='\n') (*p)++;
}
static bool jp_str(const char **p, char *out, int outsz) {
    const char *s = *p;
    if (*s != '"') return false;
    s++; int n = 0;
    while (*s && *s != '"') {
        char c = *s++;
        if (c == '\\' && *s) {
            char e = *s++;
            if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else if (e == 'r') c = '\r';
            else if (e == 'u') { for (int k=0;k<4&&*s;k++) s++; c = '?'; }
            else c = e;
        }
        if (out && n < outsz - 1) out[n++] = c;
    }
    if (out && outsz > 0) out[n] = 0;
    if (*s == '"') s++;
    *p = s;
    return true;
}
static void jp_skip(const char **p) {
    sp_ws(p); const char *s = *p;
    if (*s == '"') { jp_str(p, nullptr, 0); return; }
    if (*s == '{' || *s == '[') {
        int depth = 0;
        while (*s) {
            if (*s == '"') { jp_str(&s, nullptr, 0); *p = s; continue; }
            if (*s == '{' || *s == '[') depth++;
            else if (*s == '}' || *s == ']') { if (--depth == 0) { s++; break; } }
            s++;
        }
        *p = s; return;
    }
    while (*s && *s != ',' && *s != '}' && *s != ']') s++;
    *p = s;
}
static bool jp_num(const char **p, int *out) {
    sp_ws(p); char *endp = nullptr;
    long v = strtol(*p, &endp, 10);
    if (endp == *p) { *out = 0; return false; }
    *out = (int)v; *p = endp; return true;
}

// ------------------------------------------------------------------ Data types
enum HotAction {
    HOT_NONE = 0, HOT_NAV, HOT_ADD, HOT_ITEM, HOT_APPLY, HOT_PAUSE, HOT_REMOVE,
    HOT_FIT, HOT_DISPLAY, HOT_SLIDER_DEPTH, HOT_SLIDER_SPEED,
    HOT_COMM_KIND, HOT_COMM_COMPAT, HOT_UPLOAD, HOT_UPVOTE, HOT_DOWNLOAD,
    HOT_ARRANGE, HOT_FPS, HOT_TOGGLE, HOT_FOLDER
};

struct HotRect {
    D2D1_RECT_F r;
    HotAction action;
    int a;
};

struct LibItem {
    std::wstring title;
    std::wstring media;
    int kind = 0; // 0 static, 1 parallax, 2 video
    int thumb_state = 0; // 0 idle, 1 loading, 2 ready, 3 fail
    ID2D1Bitmap *bmp = nullptr;
};

struct CommItem {
    std::string id, title, author, kind, aspect;
    int width = 0, height = 0, fps = 0, upvotes = 0;
    std::string media_filename, media_url, media_sha256;
    std::string depth_filename, depth_url, depth_sha256;
    std::string thumb_url;
    int upvoted = 0;
    int dl_pct = -1; // -1 idle, 0..100 downloading
    int thumb_state = 0; // 0 idle, 1 loading, 2 ready, 3 fail
    ID2D1Bitmap *bmp = nullptr;
};

struct LibThumbRes {
    std::wstring path;
    std::vector<uint8_t> bgra;
    UINT w = 0, h = 0;
};

struct CommThumbRes {
    std::string url;
    std::vector<uint8_t> bgra;
    UINT w = 0, h = 0;
};

// ------------------------------------------------------------------ State
static HINSTANCE g_inst = nullptr;
static HWND g_hwnd = nullptr;
static HWND g_search = nullptr;
static HBRUSH g_search_brush = nullptr;
static HFONT g_search_font = nullptr;
static float g_dpi = 96.0f;

static ID2D1Factory *g_d2d = nullptr;
static ID2D1HwndRenderTarget *g_rt = nullptr;
static ID2D1SolidColorBrush *g_br = nullptr;
static IDWriteFactory *g_dw = nullptr;
static IDWriteTextFormat *g_f_title = nullptr;   // 20 Medium
static IDWriteTextFormat *g_f_brand = nullptr;   // 16 Medium
static IDWriteTextFormat *g_f_body = nullptr;    // 13 Normal
static IDWriteTextFormat *g_f_body_m = nullptr;  // 13 Medium
static IDWriteTextFormat *g_f_small = nullptr;   // 12 Normal
static IDWriteTextFormat *g_f_small_m = nullptr; // 12 Medium
static IDWriteTextFormat *g_f_sub = nullptr;     // 11 Normal

static ID2D1Bitmap *g_live_bmp = nullptr;
static std::vector<uint8_t> g_live_buf;
static bool g_live_has_frame = false;
static LONG g_live_frame_gen = -1;
static bool g_minimized = false;

static int g_page = 0; // 0 library, 1 community, 2 settings
static int g_selected = 0;
static float g_scroll_lib = 0, g_scroll_comm = 0, g_scroll_set = 0;
static float g_max_scroll_lib = 0, g_max_scroll_comm = 0, g_max_scroll_set = 0;
static std::vector<LibItem> g_lib;
static std::vector<CommItem> g_comm;
static int g_comm_state = 0; // 0 idle, 1 loading, 2 loaded, 3 err
static int g_comm_kind = 0;  // 0 all, 1 video, 2 static
static int g_comm_compat = 1;
static std::string g_comm_query;
static int g_comm_dl_busy = 0;

static std::vector<HotRect> g_hots;
static D2D1_POINT_2F g_mouse = { -1, -1 };
static int g_last_hot_idx = -1;
static bool g_mouse_in = false;
static bool g_tracking = false;
static int g_drag_slider = 0; // 0 none, 1 depth, 2 speed

static float g_anim_phase = 0.0f;
static float g_splash_alpha = 1.0f;
static ULONGLONG g_splash_start = 0;
static bool g_splash_active = true;

static std::wstring g_toast;
static ULONGLONG g_toast_until = 0;

// ------------------------------------------------------------------ WIC image decode
static bool decode_file_bgra(const wchar_t *path, std::vector<uint8_t> &out, UINT &ow, UINT &oh, UINT max_w = 640) {
    out.clear(); ow = oh = 0;
    IWICImagingFactory *fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IWICImagingFactory, (void **)&fac)) || !fac) return false;
    IWICBitmapDecoder *dec = nullptr;
    IWICBitmapFrameDecode *frame = nullptr;
    IWICFormatConverter *conv = nullptr;
    IWICBitmapScaler *scaler = nullptr;
    HRESULT hr = fac->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                                WICDecodeMetadataCacheOnLoad, &dec);
    if (SUCCEEDED(hr)) hr = dec->GetFrame(0, &frame);
    UINT sw = 0, sh = 0;
    if (SUCCEEDED(hr)) hr = frame->GetSize(&sw, &sh);
    IWICBitmapSource *src = frame;
    if (SUCCEEDED(hr) && sw > 0 && sh > 0 && max_w > 0 && sw > max_w) {
        UINT nw = max_w;
        UINT nh = std::max(1u, (UINT)((double)sh * max_w / sw));
        if (SUCCEEDED(fac->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame, nw, nh, WICBitmapInterpolationModeFant))) {
            src = scaler; sw = nw; sh = nh;
        }
    }
    if (SUCCEEDED(hr)) hr = fac->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr)) {
        hr = conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA,
                              WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    }
    if (SUCCEEDED(hr) && sw > 0 && sh > 0) {
        out.resize((size_t)sw * sh * 4);
        hr = conv->CopyPixels(nullptr, sw * 4, (UINT)out.size(), out.data());
        if (SUCCEEDED(hr)) { ow = sw; oh = sh; }
    }
    SafeRelease(&conv); SafeRelease(&scaler); SafeRelease(&frame); SafeRelease(&dec); SafeRelease(&fac);
    return !out.empty();
}

static bool extract_hbitmap_bgra(HBITMAP hbmp, std::vector<uint8_t> &out, UINT &ow, UINT &oh) {
    out.clear(); ow = oh = 0;
    if (!hbmp) return false;
    BITMAP bm;
    if (GetObjectW(hbmp, sizeof(bm), &bm) != sizeof(bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0)
        return false;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    out.resize((size_t)bm.bmWidth * bm.bmHeight * 4);
    HDC dc = GetDC(nullptr);
    int rows = GetDIBits(dc, hbmp, 0, (UINT)bm.bmHeight, out.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (rows <= 0) { out.clear(); return false; }
    for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
    ow = (UINT)bm.bmWidth; oh = (UINT)bm.bmHeight;
    return true;
}

static ID2D1Bitmap *make_d2d_bmp(const uint8_t *bgra, UINT w, UINT h) {
    if (!g_rt || !bgra || w == 0 || h == 0) return nullptr;
    ID2D1Bitmap *bmp = nullptr;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    g_rt->CreateBitmap(D2D1::SizeU(w, h), bgra, w * 4, &props, &bmp);
    return bmp;
}

// ------------------------------------------------------------------ D2D lifecycle
static void clear_reel() {
    g_live_has_frame = false;
    g_live_frame_gen = -1;
}

static void sync_preview_target() {
    if (g_page != 0 || g_minimized || g_selected < 0 || g_selected >= (int)g_lib.size()) {
        studio_preview_set_target(nullptr);
        clear_reel();
        return;
    }
    const LibItem &sel = g_lib[g_selected];
    if (sel.kind != 2) {
        studio_preview_set_target(nullptr);
        clear_reel();
        return;
    }
    studio_preview_set_target(sel.media.c_str());
    if (g_live_frame_gen != studio_preview_gen()) clear_reel();
}

static void release_item_bitmaps() {
    studio_preview_set_target(nullptr);
    clear_reel();
    for (auto &it : g_lib) { SafeRelease(&it.bmp); if (it.thumb_state == 2) it.thumb_state = 0; }
    for (auto &it : g_comm) { SafeRelease(&it.bmp); if (it.thumb_state == 2) it.thumb_state = 0; }
    SafeRelease(&g_live_bmp);
}

static void release_rt() {
    release_item_bitmaps();
    SafeRelease(&g_br);
    SafeRelease(&g_rt);
}

static void release_all_d2d() {
    release_rt();
    SafeRelease(&g_f_title); SafeRelease(&g_f_brand); SafeRelease(&g_f_body);
    SafeRelease(&g_f_body_m); SafeRelease(&g_f_small); SafeRelease(&g_f_small_m);
    SafeRelease(&g_f_sub);
    SafeRelease(&g_dw);
    SafeRelease(&g_d2d);
}

static bool ensure_factories() {
    if (!g_d2d) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d))) return false;
    }
    if (!g_dw) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown **>(&g_dw)))) return false;
        auto mk = [&](float sz, DWRITE_FONT_WEIGHT wt, IDWriteTextFormat **out) {
            g_dw->CreateTextFormat(L"Segoe UI", nullptr, wt, DWRITE_FONT_STYLE_NORMAL,
                                   DWRITE_FONT_STRETCH_NORMAL, sz, L"en-us", out);
            if (*out) {
                (*out)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                DWRITE_TRIMMING trim = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
                IDWriteInlineObject *ell = nullptr;
                g_dw->CreateEllipsisTrimmingSign(*out, &ell);
                (*out)->SetTrimming(&trim, ell);
                SafeRelease(&ell);
            }
        };
        mk(20.0f, DWRITE_FONT_WEIGHT_MEDIUM, &g_f_title);
        mk(16.0f, DWRITE_FONT_WEIGHT_MEDIUM, &g_f_brand);
        mk(13.0f, DWRITE_FONT_WEIGHT_NORMAL, &g_f_body);
        mk(13.0f, DWRITE_FONT_WEIGHT_MEDIUM, &g_f_body_m);
        mk(12.0f, DWRITE_FONT_WEIGHT_NORMAL, &g_f_small);
        mk(12.0f, DWRITE_FONT_WEIGHT_MEDIUM, &g_f_small_m);
        mk(11.0f, DWRITE_FONT_WEIGHT_NORMAL, &g_f_sub);
    }
    return true;
}

static bool ensure_rt() {
    if (g_rt) return true;
    if (!g_hwnd || !ensure_factories()) return false;
    RECT rc; GetClientRect(g_hwnd, &rc);
    UINT w = std::max(1L, rc.right - rc.left);
    UINT h = std::max(1L, rc.bottom - rc.top);
    D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        g_dpi, g_dpi);
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(
        g_hwnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_NONE);
    if (FAILED(g_d2d->CreateHwndRenderTarget(&rtp, &hp, &g_rt))) return false;
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    g_rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    g_rt->CreateSolidColorBrush(hex(C_TEXT), &g_br);
    return true;
}

// ------------------------------------------------------------------ Drawing helpers
static inline bool hit(D2D1_RECT_F r) {
    return g_mouse_in && g_mouse.x >= r.left && g_mouse.x <= r.right &&
           g_mouse.y >= r.top && g_mouse.y <= r.bottom;
}
static inline void add_hot(D2D1_RECT_F r, HotAction act, int a = 0) {
    g_hots.push_back({ r, act, a });
}
static void fill_rect(D2D1_RECT_F r, uint32_t c, float a = 1.0f) {
    g_br->SetColor(hex(c, a)); g_rt->FillRectangle(r, g_br);
}
static void fill_round(D2D1_RECT_F r, float rad, uint32_t c, float a = 1.0f) {
    g_br->SetColor(hex(c, a));
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), g_br);
}
static void stroke_round(D2D1_RECT_F r, float rad, uint32_t c, float w = 1.0f, float a = 1.0f) {
    D2D1_RECT_F ir = D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f);
    g_br->SetColor(hex(c, a));
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(ir, rad, rad), g_br, w);
}
static void draw_line(float x1, float y1, float x2, float y2, uint32_t c, float w = 1.0f) {
    g_br->SetColor(hex(c));
    g_rt->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), g_br, w);
}
static void draw_text(IDWriteTextFormat *f, D2D1_RECT_F r, const wchar_t *s, uint32_t c,
                      DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                      DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_NO_WRAP) {
    if (!f || !s) return;
    f->SetTextAlignment(align);
    f->SetWordWrapping(wrap);
    g_br->SetColor(hex(c));
    g_rt->DrawTextW(s, (UINT32)wcslen(s), f, r, g_br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void draw_cover_rounded(ID2D1Bitmap *bmp, D2D1_RECT_F dst, float rad) {
    if (!bmp || !g_rt) return;
    D2D1_SIZE_F sz = bmp->GetSize();
    if (sz.width <= 0 || sz.height <= 0) return;
    float dw = dst.right - dst.left, dh = dst.bottom - dst.top;
    if (dw <= 0 || dh <= 0) return;
    float scale = std::max(dw / sz.width, dh / sz.height);
    float cw = std::min(sz.width, dw / scale);
    float ch = std::min(sz.height, dh / scale);
    float sx = (sz.width - cw) * 0.5f;
    float sy = (sz.height - ch) * 0.5f;
    D2D1_RECT_F src = D2D1::RectF(sx, sy, sx + cw, sy + ch);

    ID2D1RoundedRectangleGeometry *geo = nullptr;
    g_d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(dst, rad, rad), &geo);
    if (geo) {
        g_rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo), nullptr);
        g_rt->DrawBitmap(bmp, dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
        g_rt->PopLayer();
        geo->Release();
    } else {
        g_rt->DrawBitmap(bmp, dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
    }
}

// Exact geometric cat silhouette from assets/icon.svg (188x212 in 512x512 box)
static void draw_cat_plane(float ox, float oy, float s, float dx, float dy, uint32_t c, float a) {
    ID2D1PathGeometry *pg = nullptr;
    if (FAILED(g_d2d->CreatePathGeometry(&pg))) return;
    ID2D1GeometrySink *sk = nullptr;
    if (SUCCEEDED(pg->Open(&sk))) {
        auto pt = [&](float x, float y) { return D2D1::Point2F(dx + (ox + x) * s, dy + (oy + y) * s); };
        sk->BeginFigure(pt(0, 30), D2D1_FIGURE_BEGIN_FILLED);
        sk->AddBezier(D2D1::BezierSegment(pt(0, 11), pt(10, 3), pt(24, 12)));
        sk->AddLine(pt(58, 34));
        sk->AddBezier(D2D1::BezierSegment(pt(76, 31), pt(112, 31), pt(130, 34)));
        sk->AddLine(pt(164, 12));
        sk->AddBezier(D2D1::BezierSegment(pt(178, 3), pt(188, 11), pt(188, 30)));
        sk->AddLine(pt(188, 158));
        sk->AddBezier(D2D1::BezierSegment(pt(188, 194), pt(166, 212), pt(134, 212)));
        sk->AddLine(pt(54, 212));
        sk->AddBezier(D2D1::BezierSegment(pt(22, 212), pt(0, 194), pt(0, 158)));
        sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        sk->Close();
        sk->Release();
    }
    g_br->SetColor(hex(c, a));
    g_rt->FillGeometry(pg, g_br);
    pg->Release();
}

static void draw_brand_logo(float cx, float cy, float size, float phase, float alpha = 1.0f) {
    float s = size / 512.0f;
    float dx = cx - size * 0.5f, dy = cy - size * 0.5f;
    float w1 = sinf(phase) * 14.0f;
    float w2 = sinf(phase - 0.85f) * 14.0f;
    float w3 = sinf(phase - 1.70f) * 14.0f;
    draw_cat_plane(186, 130 + w3, s, dx, dy, 0x3d3d45, 0.92f * alpha);
    draw_cat_plane(162, 150 + w2, s, dx, dy, 0x757582, 0.96f * alpha);
    draw_cat_plane(138, 170 + w1, s, dx, dy, 0xf5f5f7, 1.0f * alpha);
}

// Vector icons matching ICONS in ui/linux/purrallax_ui.py (24x24 viewBox)
static void draw_icon(int which, float x, float y, float sz, uint32_t color) {
    float s = sz / 24.0f;
    g_br->SetColor(hex(color));
    auto P = [&](float px, float py) { return D2D1::Point2F(x + px * s, y + py * s); };
    if (which == 0) { // library
        g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x+4*s, y+3*s, x+20*s, y+21*s), 2*s, 2*s), g_br, 1.5f);
        g_rt->FillEllipse(D2D1::Ellipse(P(9, 9), 1.5f*s, 1.5f*s), g_br);
        g_rt->DrawLine(P(20, 15), P(15.5f, 10.5f), g_br, 1.5f);
        g_rt->DrawLine(P(15.5f, 10.5f), P(7, 19), g_br, 1.5f);
    } else if (which == 1) { // community (globe)
        g_rt->DrawEllipse(D2D1::Ellipse(P(12, 12), 9*s, 9*s), g_br, 1.5f);
        g_rt->DrawLine(P(3, 12), P(21, 12), g_br, 1.4f);
        g_rt->DrawEllipse(D2D1::Ellipse(P(12, 12), 4.2f*s, 9*s), g_br, 1.4f);
    } else if (which == 2) { // settings (8-tooth gear)
        g_rt->DrawEllipse(D2D1::Ellipse(P(12, 12), 3.1f*s, 3.1f*s), g_br, 1.5f);
        g_rt->DrawEllipse(D2D1::Ellipse(P(12, 12), 6.8f*s, 6.8f*s), g_br, 1.5f);
        for (int i = 0; i < 8; i++) {
            float ang = i * 3.14159265f / 4.0f;
            float ca = cosf(ang), sa = sinf(ang);
            g_rt->DrawLine(P(12 + ca * 6.8f, 12 + sa * 6.8f),
                           P(12 + ca * 9.5f, 12 + sa * 9.5f), g_br, 1.9f);
        }
    } else if (which == 3) { // plus
        g_rt->DrawLine(P(12, 5), P(12, 19), g_br, 1.7f);
        g_rt->DrawLine(P(5, 12), P(19, 12), g_br, 1.7f);
    } else if (which == 4) { // search
        g_rt->DrawEllipse(D2D1::Ellipse(P(11, 11), 6.5f*s, 6.5f*s), g_br, 1.5f);
        g_rt->DrawLine(P(16, 16), P(20, 20), g_br, 1.6f);
    }
}

static void show_toast(const std::wstring &msg) {
    g_toast = msg;
    g_toast_until = GetTickCount64() + 2400;
    if (g_hwnd) {
        SetTimer(g_hwnd, TIMER_TOAST, 200, nullptr);
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}

// ------------------------------------------------------------------ Library scan + async thumbs
static bool is_vid_ext(const wchar_t *p) {
    static const wchar_t *exts[] = { L".mp4", L".mkv", L".webm", L".avi", L".mov", L".m4v", L".wmv", L".flv" };
    const wchar_t *e = PathFindExtensionW(p); if (!e) return false;
    for (auto x : exts) if (_wcsicmp(e, x) == 0) return true;
    return false;
}
static bool is_img_ext(const wchar_t *p) {
    static const wchar_t *exts[] = { L".png", L".jpg", L".jpeg", L".bmp", L".webp", L".gif", L".tif", L".tiff" };
    const wchar_t *e = PathFindExtensionW(p); if (!e) return false;
    for (auto x : exts) if (_wcsicmp(e, x) == 0) return true;
    return false;
}
static void scan_dir(const wchar_t *dir, std::vector<std::wstring> &paths, int depth) {
    if (depth > 4 || paths.size() >= 500) return;
    wchar_t pat[MAX_PATH * 4];
    _snwprintf_s(pat, ARRAYSIZE(pat), _TRUNCATE, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wchar_t full[MAX_PATH * 4];
        _snwprintf_s(full, ARRAYSIZE(full), _TRUNCATE, L"%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) scan_dir(full, paths, depth + 1);
        } else if (is_vid_ext(full) || is_img_ext(full)) {
            paths.emplace_back(full);
        }
    } while (FindNextFileW(h, &fd) && paths.size() < 500);
    FindClose(h);
}

static void refresh_library() {
    PurrStudioConfig cfg; purr_host_get_config(&cfg);
    std::vector<std::wstring> paths;
    if (cfg.active_media && cfg.active_media[0] && PathFileExistsW(cfg.active_media))
        paths.emplace_back(cfg.active_media);
    if (cfg.library_dir && cfg.library_dir[0] && PathFileExistsW(cfg.library_dir))
        scan_dir(cfg.library_dir, paths, 0);
    std::sort(paths.begin(), paths.end(), [](const std::wstring &a, const std::wstring &b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0;
    });
    paths.erase(std::unique(paths.begin(), paths.end(), [](const std::wstring &a, const std::wstring &b) {
        return _wcsicmp(a.c_str(), b.c_str()) == 0;
    }), paths.end());

    std::wstring sel_path = (g_selected >= 0 && g_selected < (int)g_lib.size()) ? g_lib[g_selected].media : L"";
    std::vector<LibItem> next;
    next.reserve(paths.size());
    int new_sel = -1;
    for (auto &p : paths) {
        LibItem it;
        it.media = p;
        wchar_t base[MAX_PATH]; wcsncpy_s(base, PathFindFileNameW(p.c_str()), _TRUNCATE);
        PathRemoveExtensionW(base);
        it.title = base;
        if (is_vid_ext(p.c_str())) it.kind = 2;
        else {
            wchar_t pgm[MAX_PATH * 4]; wcscpy_s(pgm, p.c_str());
            PathRemoveExtensionW(pgm); wcscat_s(pgm, L".pgm");
            it.kind = PathFileExistsW(pgm) ? 1 : 0;
        }
        for (auto &old : g_lib) {
            if (_wcsicmp(old.media.c_str(), p.c_str()) == 0) {
                it.bmp = old.bmp; old.bmp = nullptr;
                it.thumb_state = old.thumb_state;
                break;
            }
        }
        if (!sel_path.empty() && _wcsicmp(sel_path.c_str(), p.c_str()) == 0) new_sel = (int)next.size();
        next.push_back(std::move(it));
    }
    for (auto &old : g_lib) SafeRelease(&old.bmp);
    g_lib.swap(next);
    g_selected = (new_sel >= 0) ? new_sel : (g_lib.empty() ? -1 : 0);
}

struct LibJob { std::wstring path; int kind; };
static DWORD WINAPI lib_thumb_thread(LPVOID arg) {
    LibJob *job = (LibJob *)arg;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    LibThumbRes *res = new LibThumbRes();
    res->path = job->path;
    if (job->kind == 2) {
        wchar_t cache[MAX_PATH]; lib_thumb_cache(job->path.c_str(), cache, ARRAYSIZE(cache));
        if (!PathFileExistsW(cache) || !decode_file_bgra(cache, res->bgra, res->w, res->h, 480)) {
            HBITMAP hb = purr_host_make_video_thumb(job->path.c_str());
            if (hb) { extract_hbitmap_bgra(hb, res->bgra, res->w, res->h); DeleteObject(hb); }
        }
    } else {
        decode_file_bgra(job->path.c_str(), res->bgra, res->w, res->h, 480);
    }
    CoUninitialize();
    delete job;
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_STUDIO_ASYNC, 4, (LPARAM)res)) delete res;
    return 0;
}

static void queue_lib_thumb(int idx) {
    if (idx < 0 || idx >= (int)g_lib.size()) return;
    LibItem &it = g_lib[idx];
    if (it.bmp || it.thumb_state != 0) return;
    it.thumb_state = 1;
    LibJob *job = new LibJob{ it.media, it.kind };
    HANDLE t = CreateThread(nullptr, 0, lib_thumb_thread, job, 0, nullptr);
    if (t) CloseHandle(t); else { delete job; it.thumb_state = 3; }
}

// ------------------------------------------------------------------ Community feed
static void upvoted_load() {
    wchar_t cfg_path[MAX_PATH]; purr_host_get_cfg_path(cfg_path, ARRAYSIZE(cfg_path));
    wchar_t wup[2048] = {};
    GetPrivateProfileStringW(L"Purrallax", L"upvoted", L"", wup, ARRAYSIZE(wup), cfg_path);
    char csv[2048] = {};
    WideCharToMultiByte(CP_UTF8, 0, wup, -1, csv, sizeof(csv), nullptr, nullptr);
    char *save = nullptr;
    for (char *tok = strtok_s(csv, ",", &save); tok; tok = strtok_s(nullptr, ",", &save)) {
        for (auto &it : g_comm) if (_stricmp(it.id.c_str(), tok) == 0) it.upvoted = 1;
    }
}
static void upvoted_save() {
    std::string csv;
    for (auto &it : g_comm) {
        if (!it.upvoted) continue;
        if (!csv.empty()) csv += ',';
        csv += it.id;
    }
    wchar_t cfg_path[MAX_PATH]; purr_host_get_cfg_path(cfg_path, ARRAYSIZE(cfg_path));
    wchar_t wup[2048] = {};
    MultiByteToWideChar(CP_UTF8, 0, csv.c_str(), -1, wup, ARRAYSIZE(wup));
    WritePrivateProfileStringW(L"Purrallax", L"upvoted", wup, cfg_path);
}

static void parse_feed(const char *json, std::vector<CommItem> &out) {
    out.clear();
    const char *p = strstr(json, "\"wallpapers\""); if (!p) return;
    p = strchr(p, '['); if (!p) return;
    p++; sp_ws(&p);
    while (*p && *p != ']') {
        if (*p == ',') { p++; sp_ws(&p); continue; }
        if (*p != '{') break;
        p++; sp_ws(&p);
        CommItem it; it.aspect = "landscape"; it.author = "anon"; it.kind = "static";
        while (*p && *p != '}') {
            if (*p == ',') { p++; sp_ws(&p); continue; }
            char key[64], val[1024];
            if (!jp_str(&p, key, sizeof(key))) break;
            sp_ws(&p); if (*p != ':') break; p++; sp_ws(&p);
            if (!strcmp(key, "width")) { int v; if (jp_num(&p, &v)) it.width = v; else jp_skip(&p); }
            else if (!strcmp(key, "height")) { int v; if (jp_num(&p, &v)) it.height = v; else jp_skip(&p); }
            else if (!strcmp(key, "fps")) { int v; if (jp_num(&p, &v)) it.fps = v; else jp_skip(&p); }
            else if (!strcmp(key, "upvotes")) { int v; if (jp_num(&p, &v)) it.upvotes = v; else jp_skip(&p); }
            else if (*p == '"' && jp_str(&p, val, sizeof(val))) {
                if (!strcmp(key, "id")) it.id = val;
                else if (!strcmp(key, "title")) it.title = val;
                else if (!strcmp(key, "author")) it.author = val;
                else if (!strcmp(key, "kind")) it.kind = val;
                else if (!strcmp(key, "aspect")) it.aspect = val;
                else if (!strcmp(key, "media_filename")) it.media_filename = val;
                else if (!strcmp(key, "media_url")) it.media_url = val;
                else if (!strcmp(key, "media_sha256")) it.media_sha256 = val;
                else if (!strcmp(key, "depth_filename")) it.depth_filename = val;
                else if (!strcmp(key, "depth_url")) it.depth_url = val;
                else if (!strcmp(key, "depth_sha256")) it.depth_sha256 = val;
                else if (!strcmp(key, "thumb_url")) it.thumb_url = val;
            } else jp_skip(&p);
            sp_ws(&p);
        }
        if (*p == '}') p++;
        if (!it.id.empty()) out.push_back(std::move(it));
        sp_ws(&p);
    }
}

static DWORD WINAPI comm_fetch_thread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t tdir[MAX_PATH], tmp[MAX_PATH], url[1024];
    GetTempPathW(ARRAYSIZE(tdir), tdir);
    _snwprintf_s(tmp, ARRAYSIZE(tmp), _TRUNCATE, L"%spurrallax_feed_%lu.json", tdir, GetCurrentProcessId());
    DeleteFileW(tmp);
    MultiByteToWideChar(CP_UTF8, 0, DEFAULT_FEED_URL, -1, url, ARRAYSIZE(url));
    auto *items = new std::vector<CommItem>();
    bool ok = false;
    if (SUCCEEDED(URLDownloadToFileW(nullptr, url, tmp, 0, nullptr))) {
        FILE *f = _wfopen(tmp, L"rb");
        if (f) {
            fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
            if (sz > 0 && sz < 16 * 1024 * 1024) {
                std::string json(sz, '\0');
                if (fread(&json[0], 1, (size_t)sz, f) == (size_t)sz) {
                    parse_feed(json.c_str(), *items);
                    ok = true;
                }
            }
            fclose(f);
        }
    }
    DeleteFileW(tmp);
    CoUninitialize();
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_STUDIO_ASYNC, ok ? 1 : 10, (LPARAM)items))
        delete items;
    return 0;
}

static DWORD WINAPI comm_thumb_thread(LPVOID arg) {
    std::string *url = (std::string *)arg;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    wchar_t dir[MAX_PATH], file[MAX_PATH], full[MAX_PATH], wurl[1024];
    cache_dir(dir, ARRAYSIZE(dir));
    _snwprintf_s(file, ARRAYSIZE(file), _TRUNCATE, L"c_%08x.img", fnv1a(url->c_str()));
    _snwprintf_s(full, ARRAYSIZE(full), _TRUNCATE, L"%s\\%s", dir, file);
    if (!PathFileExistsW(full)) {
        MultiByteToWideChar(CP_UTF8, 0, url->c_str(), -1, wurl, ARRAYSIZE(wurl));
        URLDownloadToFileW(nullptr, wurl, full, 0, nullptr);
    }
    auto *res = new CommThumbRes();
    res->url = *url;
    if (PathFileExistsW(full)) decode_file_bgra(full, res->bgra, res->w, res->h, 480);
    CoUninitialize();
    delete url;
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_STUDIO_ASYNC, 2, (LPARAM)res)) delete res;
    return 0;
}

static bool comm_is_downloaded(const CommItem &it) {
    if (it.media_filename.empty()) return false;
    PurrStudioConfig cfg; purr_host_get_config(&cfg);
    if (!cfg.library_dir || !cfg.library_dir[0]) return false;
    wchar_t fn[300]; MultiByteToWideChar(CP_UTF8, 0, it.media_filename.c_str(), -1, fn, ARRAYSIZE(fn));
    wchar_t p1[MAX_PATH * 4], p2[MAX_PATH * 4];
    _snwprintf_s(p1, ARRAYSIZE(p1), _TRUNCATE, L"%s\\community\\%s", cfg.library_dir, fn);
    _snwprintf_s(p2, ARRAYSIZE(p2), _TRUNCATE, L"%s\\%s", cfg.library_dir, fn);
    return PathFileExistsW(p1) || PathFileExistsW(p2);
}

/* COM progress callback for live download percentage inside Download button. */
class DlProgress : public IBindStatusCallback {
    LONG refs_ = 1;
    int idx_;
    int last_pct_ = -1;
    ULONGLONG last_ms_ = 0;
public:
    explicit DlProgress(int idx) : idx_(idx) {}
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override {
        if (riid == IID_IUnknown || riid == IID_IBindStatusCallback) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&refs_); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&refs_);
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP OnStartBinding(DWORD, IBinding *) override { return S_OK; }
    STDMETHODIMP GetPriority(LONG *) override { return E_NOTIMPL; }
    STDMETHODIMP OnLowResource(DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP OnProgress(ULONG cur, ULONG max_v, ULONG, LPCWSTR) override {
        if (max_v == 0) return S_OK;
        int pct = (int)((unsigned long long)cur * 100ULL / (unsigned long long)max_v);
        if (pct > 100) pct = 100;
        ULONGLONG now = GetTickCount64();
        if (pct != last_pct_ && (pct == 100 || pct - last_pct_ >= 2 || now - last_ms_ >= 80)) {
            last_pct_ = pct; last_ms_ = now;
            if (g_hwnd) PostMessageW(g_hwnd, WM_STUDIO_ASYNC, 6, MAKELPARAM(idx_, pct));
        }
        return S_OK;
    }
    STDMETHODIMP OnStopBinding(HRESULT, LPCWSTR) override { return S_OK; }
    STDMETHODIMP GetBindInfo(DWORD *, BINDINFO *) override { return E_NOTIMPL; }
    STDMETHODIMP OnDataAvailable(DWORD, DWORD, FORMATETC *, STGMEDIUM *) override { return S_OK; }
    STDMETHODIMP OnObjectAvailable(REFIID, IUnknown *) override { return S_OK; }
};

static DWORD WINAPI comm_dl_thread(LPVOID arg) {
    int idx = (int)(INT_PTR)arg;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::wstring msg = L"Download failed";
    bool ok = false;
    if (idx >= 0 && idx < (int)g_comm.size()) {
        const CommItem &it = g_comm[idx];
        PurrStudioConfig cfg; purr_host_get_config(&cfg);
        wchar_t destdir[MAX_PATH * 2], tdir[MAX_PATH];
        GetTempPathW(ARRAYSIZE(tdir), tdir);
        CreateDirectoryW(cfg.library_dir, nullptr);
        _snwprintf_s(destdir, ARRAYSIZE(destdir), _TRUNCATE, L"%s\\community", cfg.library_dir);
        CreateDirectoryW(destdir, nullptr);
        wchar_t dl[MAX_PATH * 2], wurl[1200], mname[300], final[MAX_PATH * 2];
        _snwprintf_s(dl, ARRAYSIZE(dl), _TRUNCATE, L"%spurrallax_dl_%lu", tdir, GetCurrentThreadId());
        MultiByteToWideChar(CP_UTF8, 0, it.media_url.c_str(), -1, wurl, ARRAYSIZE(wurl));
        MultiByteToWideChar(CP_UTF8, 0, it.media_filename.empty() ? "wallpaper.mp4" : it.media_filename.c_str(),
                            -1, mname, ARRAYSIZE(mname));
        _snwprintf_s(final, ARRAYSIZE(final), _TRUNCATE, L"%s\\%s", destdir, mname);
        DeleteFileW(dl);
        DlProgress *cb = new DlProgress(idx);
        HRESULT dhr = URLDownloadToFileW(nullptr, wurl, dl, 0, cb);
        cb->Release();
        if (SUCCEEDED(dhr)) {
            char hex[65];
            if (!it.media_sha256.empty() && (!sha256_file(dl, hex) || _stricmp(hex, it.media_sha256.c_str()) != 0)) {
                DeleteFileW(dl); msg = L"Download failed: SHA-256 mismatch";
            } else if (MoveFileExW(dl, final, MOVEFILE_REPLACE_EXISTING)) {
                ok = true;
                if (!it.depth_url.empty() && !it.depth_filename.empty()) {
                    wchar_t durl[1200], dname[300], ddl[MAX_PATH * 2], dfin[MAX_PATH * 2];
                    MultiByteToWideChar(CP_UTF8, 0, it.depth_url.c_str(), -1, durl, ARRAYSIZE(durl));
                    MultiByteToWideChar(CP_UTF8, 0, it.depth_filename.c_str(), -1, dname, ARRAYSIZE(dname));
                    _snwprintf_s(ddl, ARRAYSIZE(ddl), _TRUNCATE, L"%spurrallax_d_%lu", tdir, GetCurrentThreadId());
                    _snwprintf_s(dfin, ARRAYSIZE(dfin), _TRUNCATE, L"%s\\%s", destdir, dname);
                    if (SUCCEEDED(URLDownloadToFileW(nullptr, durl, ddl, 0, nullptr))) {
                        char dh[65];
                        if (it.depth_sha256.empty() || (sha256_file(ddl, dh) && _stricmp(dh, it.depth_sha256.c_str()) == 0))
                            MoveFileExW(ddl, dfin, MOVEFILE_REPLACE_EXISTING);
                        else DeleteFileW(ddl);
                    }
                }
                wchar_t wt[200];
                MultiByteToWideChar(CP_UTF8, 0, it.title.empty() ? it.id.c_str() : it.title.c_str(), -1, wt, ARRAYSIZE(wt));
                msg = std::wstring(L"Downloaded ") + wt;
            }
        }
    }
    CoUninitialize();
    auto *res = new std::wstring(msg);
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_STUDIO_ASYNC, ok ? 3 : 11, (LPARAM)res)) delete res;
    return 0;
}

static void queue_comm_thumbs() {
    int n = 0;
    for (auto &it : g_comm) {
        if (n >= 8) break;
        if (it.thumb_state == 0 && !it.thumb_url.empty()) {
            it.thumb_state = 1;
            auto *u = new std::string(it.thumb_url);
            HANDLE t = CreateThread(nullptr, 0, comm_thumb_thread, u, 0, nullptr);
            if (t) CloseHandle(t); else { delete u; it.thumb_state = 3; }
            n++;
        }
    }
}

// ------------------------------------------------------------------ Widgets
static void draw_seg(D2D1_RECT_F r, const wchar_t **opts, int n, int active, HotAction act) {
    fill_round(r, 6, C_CANVAS);
    stroke_round(r, 6, C_BORDER);
    float w = (r.right - r.left - 4) / n;
    for (int i = 0; i < n; i++) {
        D2D1_RECT_F sr = D2D1::RectF(r.left + 2 + i * w, r.top + 2, r.left + 2 + (i + 1) * w, r.bottom - 2);
        if (i == active) fill_round(sr, 4, C_ACTIVE);
        else if (hit(sr)) fill_round(sr, 4, C_HOVER_NAV);
        draw_text(g_f_small_m, sr, opts[i], i == active ? C_WHITE : (hit(sr) ? C_TEXT : C_TEXT_MUTED),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        add_hot(sr, act, i);
    }
}

static void draw_switch(D2D1_RECT_F r, int on) {
    fill_round(r, 10, on ? C_TEXT : C_BORDER_SEC);
    float kx = on ? (r.right - 17.0f) : (r.left + 3.0f);
    D2D1_RECT_F knob = D2D1::RectF(kx, r.top + 3.0f, kx + 14.0f, r.top + 17.0f);
    fill_round(knob, 7, on ? C_CANVAS : C_WHITE);
}

static void draw_slider(float x, float y, float w, int val, const wchar_t *label, HotAction act) {
    wchar_t pct[16]; swprintf_s(pct, L"%d%%", val);
    draw_text(g_f_small, D2D1::RectF(x, y, x + w - 40, y + 16), label, C_TEXT_MUTED);
    draw_text(g_f_small, D2D1::RectF(x + w - 40, y, x + w, y + 16), pct, C_TEXT_MUTED,
              DWRITE_TEXT_ALIGNMENT_TRAILING);
    float ty = y + 26;
    fill_round(D2D1::RectF(x, ty - 1, x + w, ty + 1), 1, C_BORDER_MON);
    float fx = x + w * (clamp_v(val, 0, 100) / 100.0f);
    fill_round(D2D1::RectF(x, ty - 1, fx, ty + 1), 1, C_TEXT);
    D2D1_RECT_F hitr = D2D1::RectF(x, ty - 10, x + w, ty + 10);
    float rad = hit(hitr) ? 6.8f : 6.0f;
    g_br->SetColor(hex(C_WHITE));
    g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fx, ty), rad, rad), g_br);
    g_br->SetColor(hex(C_TEXT_DARK));
    g_rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(fx, ty), rad, rad), g_br, 1.0f);
    add_hot(hitr, act, 0);
}

// ------------------------------------------------------------------ Pages
static void draw_sidebar(float H) {
    fill_rect(D2D1::RectF(0, 0, SIDEBAR_W, H), C_SIDEBAR);
    draw_line(SIDEBAR_W - 0.5f, 0, SIDEBAR_W - 0.5f, H, C_BORDER);

    draw_brand_logo(16 + 15, 20 + 16, 30, 0.0f);
    draw_text(g_f_brand, D2D1::RectF(56, 17, 204, 37), L"Purrallax", C_TEXT);
    draw_text(g_f_sub, D2D1::RectF(56, 36, 204, 51), L"Wallpaper Studio", C_TEXT_MUTED);

    static const wchar_t *labels[3] = { L"Library", L"Community", L"Settings" };
    float ny = 76;
    for (int i = 0; i < 3; i++) {
        D2D1_RECT_F nr = D2D1::RectF(12, ny, SIDEBAR_W - 12, ny + 34);
        bool active = (g_page == i), hv = hit(nr);
        if (active) fill_round(nr, 6, C_ACTIVE);
        else if (hv) fill_round(nr, 6, C_HOVER_NAV);
        uint32_t tc = active ? C_WHITE : (hv ? C_TEXT : C_TEXT_MUTED);
        draw_icon(i, 22, ny + 9, 16, tc);
        draw_text(active ? g_f_body_m : g_f_body, D2D1::RectF(48, ny, SIDEBAR_W - 18, ny + 34), labels[i], tc);
        add_hot(nr, HOT_NAV, i);
        ny += 38;
    }

    D2D1_RECT_F add = D2D1::RectF(12, H - 14 - 34, SIDEBAR_W - 12, H - 14);
    bool ah = hit(add);
    if (ah) fill_round(add, 6, C_ACTIVE);
    stroke_round(add, 6, ah ? C_BORDER_MON : C_BORDER_SEC);
    draw_icon(3, (add.left + add.right) * 0.5f - 28, add.top + 9.5f, 15, ah ? C_WHITE : C_TEXT_SEC);
    draw_text(g_f_body_m, D2D1::RectF(add.left + 12, add.top, add.right, add.bottom), L"Add",
              ah ? C_WHITE : C_TEXT_SEC, DWRITE_TEXT_ALIGNMENT_CENTER);
    add_hot(add, HOT_ADD, 0);
}

static bool sel_is_active(const PurrStudioConfig &cfg) {
    if (g_selected < 0 || g_selected >= (int)g_lib.size() || !cfg.active_media) return false;
    return _wcsicmp(g_lib[g_selected].media.c_str(), cfg.active_media) == 0;
}

static void draw_library(float W, float H, const PurrStudioConfig &cfg) {
    float cx0 = SIDEBAR_W + 28;
    float cx1 = std::max(cx0 + 220.0f, W - INSP_W - 28);

    draw_text(g_f_title, D2D1::RectF(cx0, 18, cx1 - 80, 48), L"Library", C_TEXT);
    wchar_t cnt[64]; swprintf_s(cnt, L"%d item%s", (int)g_lib.size(), g_lib.size() == 1 ? L"" : L"s");
    draw_text(g_f_small, D2D1::RectF(cx1 - 80, 18, cx1, 48), cnt, C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_TRAILING);

    float gy = 66;
    g_rt->PushAxisAlignedClip(D2D1::RectF(cx0 - 4, gy - 4, cx1 + 4, H), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (g_lib.empty()) {
        draw_text(g_f_small, D2D1::RectF(cx0, gy, cx1, gy + 24),
                  L"No wallpapers yet. Click Add or browse Community.", C_TEXT_MUTED);
        g_max_scroll_lib = 0;
    } else {
        float avail = cx1 - cx0;
        float gap = 16.0f;
        int cols = (avail < 480.0f) ? 2 : (avail <= 860.0f ? 3 : 4);
        float cw = (avail - (cols - 1) * gap) / cols;
        float ch = cw / 1.6f;
        int rows = ((int)g_lib.size() + cols - 1) / cols;
        float row_h = ch + 8 + 36 + 18;
        g_max_scroll_lib = std::max(0.0f, rows * row_h - (H - gy - 16));
        g_scroll_lib = clamp_v(g_scroll_lib, 0.0f, g_max_scroll_lib);
        for (int i = 0; i < (int)g_lib.size(); i++) {
            int col = i % cols, row = i / cols;
            float x = cx0 + col * (cw + gap);
            float y = gy + row * row_h - g_scroll_lib;
            if (y > H || y + row_h < gy) continue;
            D2D1_RECT_F fr = D2D1::RectF(x, y, x + cw, y + ch);
            fill_round(fr, 8, C_FRAME);
            queue_lib_thumb(i);
            const LibItem &it = g_lib[i];
            const wchar_t *kl = it.kind == 2 ? L"Video" : (it.kind == 1 ? L"Parallax" : L"Static");
            if (it.bmp) draw_cover_rounded(it.bmp, fr, 8);
            else draw_text(g_f_small, fr, kl, C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
            uint32_t bc = (i == g_selected) ? C_TEXT : (hit(fr) ? C_BORDER_HI : C_BORDER);
            stroke_round(fr, 8, bc, 1.0f);
            draw_text(g_f_body_m, D2D1::RectF(x, y + ch + 8, x + cw, y + ch + 26), it.title.c_str(), C_TEXT);
            draw_text(g_f_small, D2D1::RectF(x, y + ch + 26, x + cw, y + ch + 44), kl, C_TEXT_MUTED);
            add_hot(fr, HOT_ITEM, i);
        }
    }
    g_rt->PopAxisAlignedClip();

    // Locked 300 DIP right inspector
    float ix = W - INSP_W;
    fill_rect(D2D1::RectF(ix, 0, W, H), C_SIDEBAR);
    draw_line(ix + 0.5f, 0, ix + 0.5f, H, C_BORDER);
    float inx = ix + 20, iny = 18;
    D2D1_RECT_F pf = D2D1::RectF(inx, iny, inx + PREVIEW_W, iny + PREVIEW_H);
    fill_round(pf, 8, C_FRAME);

    LibItem *sel = (g_selected >= 0 && g_selected < (int)g_lib.size()) ? &g_lib[g_selected] : nullptr;
    sync_preview_target();
    if (sel && sel->kind == 2 && g_live_bmp && g_live_has_frame && g_live_frame_gen == studio_preview_gen()) {
        /* Single unified streaming preview for ALL videos (applied or unapplied)! */
        draw_cover_rounded(g_live_bmp, pf, 8);
    } else if (sel) {
        queue_lib_thumb(g_selected);
        if (sel->bmp) draw_cover_rounded(sel->bmp, pf, 8);
        else draw_text(g_f_small, pf, sel->kind == 2 ? L"Video" : (sel->kind == 1 ? L"Parallax" : L"Static"),
                       C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    stroke_round(pf, 8, C_BORDER);

    float ty = iny + PREVIEW_H + 16;
    draw_text(g_f_brand, D2D1::RectF(inx, ty, inx + PREVIEW_W - (sel ? 66 : 0), ty + 22),
              sel ? sel->title.c_str() : L"Select a wallpaper", C_TEXT);
    if (sel) {
        D2D1_RECT_F rm = D2D1::RectF(inx + PREVIEW_W - 60, ty, inx + PREVIEW_W, ty + 22);
        bool rh = hit(rm);
        if (rh) fill_round(rm, 5, 0x3b2326);
        stroke_round(rm, 5, rh ? 0xb45c63 : C_BORDER_SEC);
        draw_text(g_f_small, rm, L"Remove", rh ? 0xffa6ab : C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
        add_hot(rm, HOT_REMOVE, g_selected);
    }
    ty += 22;
    if (sel) {
        const wchar_t *kl = sel->kind == 2 ? L"Video" : (sel->kind == 1 ? L"Parallax" : L"Static");
        draw_text(g_f_small, D2D1::RectF(inx, ty, inx + PREVIEW_W, ty + 18), kl, C_TEXT_MUTED);
    }
    ty += 34;

    if (sel && sel->kind == 1) {
        draw_slider(inx, ty, PREVIEW_W, cfg.depth_pct, L"Depth", HOT_SLIDER_DEPTH);
        ty += 46;
        draw_slider(inx, ty, PREVIEW_W, cfg.speed_pct, L"Speed", HOT_SLIDER_SPEED);
        ty += 46;
    } else {
        draw_text(g_f_small, D2D1::RectF(inx, ty, inx + PREVIEW_W, ty + 34),
                  L"Depth and Speed apply to Parallax wallpapers.", C_TEXT_MUTED,
                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_WORD_WRAPPING_WRAP);
        ty += 46;
    }

    draw_text(g_f_small, D2D1::RectF(inx, ty, inx + PREVIEW_W, ty + 16), L"Fit", C_TEXT_MUTED);
    ty += 24;
    static const wchar_t *fit_opts[3] = { L"Fill", L"Fit", L"Center" };
    draw_seg(D2D1::RectF(inx, ty, inx + PREVIEW_W, ty + 32), fit_opts, 3,
             clamp_v(cfg.fit_mode, 0, 2), HOT_FIT);
    ty += 48;

    draw_text(g_f_small, D2D1::RectF(inx, ty, inx + PREVIEW_W, ty + 16), L"Display", C_TEXT_MUTED);
    ty += 24;
    D2D1_RECT_F dr = D2D1::RectF(inx, ty, inx + PREVIEW_W, ty + 32);
    fill_round(dr, 6, C_CANVAS);
    stroke_round(dr, 6, hit(dr) ? C_BORDER_HI : C_BORDER);
    wchar_t dtxt[96] = L"All displays";
    if (cfg.display_idx >= 0) swprintf_s(dtxt, L"Display %d", cfg.display_idx + 1);
    draw_text(g_f_small, D2D1::RectF(dr.left + 12, dr.top, dr.right - 28, dr.bottom), dtxt, C_TEXT);
    draw_line(dr.right - 20, dr.top + 14, dr.right - 16, dr.top + 18, C_TEXT_MUTED, 1.4f);
    draw_line(dr.right - 16, dr.top + 18, dr.right - 12, dr.top + 14, C_TEXT_MUTED, 1.4f);
    add_hot(dr, HOT_DISPLAY, 0);

    float by = H - 20 - 34;
    D2D1_RECT_F pb = D2D1::RectF(inx, by, inx + 86, by + 34);
    fill_round(pb, 6, hit(pb) ? C_ACTIVE : C_FRAME);
    stroke_round(pb, 6, hit(pb) ? C_BORDER_MON : C_BORDER_SEC);
    draw_text(g_f_small_m, pb, cfg.paused ? L"Resume" : L"Pause", C_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
    add_hot(pb, HOT_PAUSE, 0);

    D2D1_RECT_F ab = D2D1::RectF(inx + 94, by, inx + PREVIEW_W, by + 34);
    fill_round(ab, 6, hit(ab) ? C_WHITE_HOV : C_WHITE);
    draw_text(g_f_body_m, ab, L"Apply", C_TEXT_DARK, DWRITE_TEXT_ALIGNMENT_CENTER);
    add_hot(ab, HOT_APPLY, 0);
}

static bool comm_matches(const CommItem &it) {
    if (g_comm_kind == 1 && _stricmp(it.kind.c_str(), "video") != 0) return false;
    if (g_comm_kind == 2 && _stricmp(it.kind.c_str(), "static") != 0) return false;
    if (!g_comm_query.empty()) {
        std::string hay = it.title + " " + it.author;
        std::string q = g_comm_query;
        std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
        std::transform(q.begin(), q.end(), q.begin(), ::tolower);
        if (hay.find(q) == std::string::npos) return false;
    }
    if (g_comm_compat) {
        PurrMonitorInfo mons[8]; int n = 0; purr_host_get_monitors(mons, 8, &n);
        double ratio = (n > 0 && mons[0].height > 0) ? (double)mons[0].width / mons[0].height : 1.78;
        const char *dev = ratio >= 1.15 ? "landscape" : (ratio <= 0.87 ? "portrait" : "square");
        if (it.aspect != "square" && strcmp(dev, "square") != 0 && it.aspect != dev) return false;
    }
    return true;
}

static void draw_community(float W, float H) {
    float x0 = SIDEBAR_W + 28, x1 = W - 28, hy = 18;
    draw_text(g_f_title, D2D1::RectF(x0, hy, x0 + 180, hy + 30), L"Community", C_TEXT);

    D2D1_RECT_F up = D2D1::RectF(x1 - 76, hy, x1, hy + 30);
    fill_round(up, 6, hit(up) ? C_WHITE_HOV : C_WHITE);
    draw_text(g_f_body_m, up, L"Upload", C_TEXT_DARK, DWRITE_TEXT_ALIGNMENT_CENTER);
    add_hot(up, HOT_UPLOAD, 0);

    D2D1_RECT_F compat = D2D1::RectF(up.left - 10 - 156, hy, up.left - 10, hy + 30);
    static const wchar_t *copt[2] = { L"Compatible", L"All sizes" };
    draw_seg(compat, copt, 2, g_comm_compat ? 0 : 1, HOT_COMM_COMPAT);

    D2D1_RECT_F kind = D2D1::RectF(compat.left - 8 - 138, hy, compat.left - 8, hy + 30);
    static const wchar_t *kopt[3] = { L"All", L"Video", L"Static" };
    draw_seg(kind, kopt, 3, g_comm_kind, HOT_COMM_KIND);

    D2D1_RECT_F srch = D2D1::RectF(kind.left - 10 - 190, hy, kind.left - 10, hy + 30);
    fill_round(srch, 6, C_SIDEBAR);
    stroke_round(srch, 6, (GetFocus() == g_search) ? C_BORDER_HI : C_BORDER);
    draw_icon(4, srch.left + 9, srch.top + 8, 14, C_TEXT_MUTED);
    if (g_search) {
        float sc = g_dpi / 96.0f;
        SetWindowPos(g_search, HWND_TOP,
                     (int)((srch.left + 28) * sc), (int)((srch.top + 7) * sc),
                     (int)((srch.right - srch.left - 34) * sc), (int)(17 * sc),
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    float gy = hy + 48;
    if (g_comm_state == 0 || g_comm_state == 1) {
        draw_brand_logo((x0 + x1) * 0.5f, (gy + H) * 0.5f - 18, 54, g_anim_phase);
        draw_text(g_f_small, D2D1::RectF(x0, (gy + H) * 0.5f + 22, x1, (gy + H) * 0.5f + 42),
                  L"Loading wallpapers…", C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }
    if (g_comm_state == 3) {
        draw_text(g_f_small, D2D1::RectF(x0, gy + 12, x1, gy + 36),
                  L"Community feed unreachable", C_TEXT_MUTED);
        return;
    }
    queue_comm_thumbs();

    std::vector<int> vis;
    for (int i = 0; i < (int)g_comm.size(); i++) if (comm_matches(g_comm[i])) vis.push_back(i);
    std::sort(vis.begin(), vis.end(), [](int a, int b) {
        return (g_comm[b].upvotes + g_comm[b].upvoted) < (g_comm[a].upvotes + g_comm[a].upvoted);
    });
    if (vis.empty()) {
        draw_text(g_f_small, D2D1::RectF(x0, gy + 12, x1, gy + 36),
                  g_comm.empty() ? L"No approved community wallpapers yet." : L"No wallpapers match this display orientation.",
                  C_TEXT_MUTED);
        g_max_scroll_comm = 0;
        return;
    }

    g_rt->PushAxisAlignedClip(D2D1::RectF(x0 - 4, gy - 4, x1 + 4, H), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float avail = x1 - x0;
    int cols = (avail >= 700) ? 3 : 2;
    float gap = 18.0f, cw = (avail - (cols - 1) * gap) / cols;
    float th = cw / 1.6f, row_h = th + 10 + 40 + 22;
    int rows = ((int)vis.size() + cols - 1) / cols;
    g_max_scroll_comm = std::max(0.0f, rows * row_h - (H - gy - 12));
    g_scroll_comm = clamp_v(g_scroll_comm, 0.0f, g_max_scroll_comm);

    for (int k = 0; k < (int)vis.size(); k++) {
        int idx = vis[k];
        const CommItem &it = g_comm[idx];
        int col = k % cols, row = k / cols;
        float x = x0 + col * (cw + gap), y = gy + row * row_h - g_scroll_comm;
        if (y > H || y + row_h < gy) continue;
        D2D1_RECT_F fr = D2D1::RectF(x, y, x + cw, y + th);
        fill_round(fr, 8, C_FRAME);
        if (it.bmp) draw_cover_rounded(it.bmp, fr, 8);
        else {
            wchar_t wk[32]; MultiByteToWideChar(CP_UTF8, 0, it.kind.c_str(), -1, wk, ARRAYSIZE(wk));
            if (wk[0]) wk[0] = towupper(wk[0]);
            draw_text(g_f_small, fr, wk, C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        stroke_round(fr, 8, hit(fr) ? C_BORDER_HI : C_BORDER);

        float ry = y + th + 10;
        wchar_t wt[200]; MultiByteToWideChar(CP_UTF8, 0, it.title.empty() ? "Untitled" : it.title.c_str(), -1, wt, ARRAYSIZE(wt));
        draw_text(g_f_body_m, D2D1::RectF(x, ry, x + cw - 150, ry + 19), wt, C_TEXT);
        char res[64] = "";
        int dim = std::max(it.width, it.height);
        const char *rt = dim >= 3800 ? "4K" : (dim >= 2500 ? "1440p" : (dim >= 1900 ? "1080p" : ""));
        if (rt[0] && it.fps > 0 && it.kind == "video") _snprintf_s(res, _TRUNCATE, " · %s · %d fps", rt, it.fps);
        else if (rt[0]) _snprintf_s(res, _TRUNCATE, " · %s", rt);
        char info[240];
        _snprintf_s(info, _TRUNCATE, "@%s · %c%s%s", it.author.c_str(),
                    it.kind.empty() ? 'S' : toupper((unsigned char)it.kind[0]),
                    it.kind.size() > 1 ? it.kind.c_str() + 1 : "", res);
        wchar_t wi[240]; MultiByteToWideChar(CP_UTF8, 0, info, -1, wi, ARRAYSIZE(wi));
        draw_text(g_f_small, D2D1::RectF(x, ry + 19, x + cw - 150, ry + 37), wi, C_TEXT_MUTED);

        wchar_t votes[32]; swprintf_s(votes, L"▲ %d", it.upvotes + it.upvoted);
        D2D1_RECT_F ub = D2D1::RectF(x + cw - 144, ry + 5, x + cw - 90, ry + 33);
        if (it.upvoted) fill_round(ub, 6, C_ACTIVE);
        stroke_round(ub, 6, it.upvoted ? C_TEXT : (hit(ub) ? C_BORDER_HI : C_BORDER));
        draw_text(g_f_small_m, ub, votes, it.upvoted ? C_WHITE : (hit(ub) ? C_WHITE : C_UPVOTE),
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        add_hot(ub, HOT_UPVOTE, idx);

        D2D1_RECT_F db = D2D1::RectF(x + cw - 86, ry + 5, x + cw, ry + 33);
        bool is_dl = comm_is_downloaded(it);
        if (it.dl_pct >= 0) {
            fill_round(db, 6, C_CANVAS);
            float frac = clamp_v(it.dl_pct / 100.0f, 0.0f, 1.0f);
            if (frac > 0.01f) {
                D2D1_RECT_F prog = D2D1::RectF(db.left + 1, db.top + 1, db.left + 1 + (db.right - db.left - 2) * frac, db.bottom - 1);
                fill_round(prog, 5, 0x3f434a);
            }
            stroke_round(db, 6, C_BORDER_HI);
            wchar_t ptxt[16]; swprintf_s(ptxt, L"%d%%", it.dl_pct);
            draw_text(g_f_small_m, db, ptxt, C_WHITE, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else if (is_dl) {
            fill_round(db, 6, C_CANVAS);
            stroke_round(db, 6, C_BORDER);
            draw_text(g_f_small_m, db, L"Downloaded", C_TEXT_MUTED, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            fill_round(db, 6, hit(db) ? C_ACTIVE : C_FRAME);
            stroke_round(db, 6, hit(db) ? C_BORDER_MON : C_BORDER_SEC);
            draw_text(g_f_small_m, db, L"Download", C_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
            add_hot(db, HOT_DOWNLOAD, idx);
        }
    }
    g_rt->PopAxisAlignedClip();
}

static void draw_settings(float W, float H, const PurrStudioConfig &cfg) {
    float avail = W - SIDEBAR_W;
    float col_w = std::min(640.0f, avail - 56.0f);
    float x0 = SIDEBAR_W + (avail - col_w) * 0.5f, x1 = x0 + col_w;

    g_rt->PushAxisAlignedClip(D2D1::RectF(SIDEBAR_W, 0, W, H), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float y = 14 - g_scroll_set;
    draw_text(g_f_title, D2D1::RectF(x0, y, x1, y + 26), L"Settings", C_TEXT);
    y += 40;

    // Displays card
    draw_text(g_f_body_m, D2D1::RectF(x0, y, x1, y + 18), L"Displays", C_TEXT_SEC); y += 24;
    float d_top = y, diag_h = 128;
    D2D1_RECT_F dcard = D2D1::RectF(x0, d_top, x1, d_top + diag_h + 44);
    fill_round(dcard, 8, C_SIDEBAR);
    PurrMonitorInfo mons[8]; int mn = 0; purr_host_get_monitors(mons, 8, &mn);
    float tw = 0;
    for (int i = 0; i < std::max(1, mn); i++) tw += (i == 0 ? 140.0f : 112.0f) + (i ? 22.0f : 0);
    float mx = x0 + (col_w - tw) * 0.5f;
    for (int i = 0; i < std::max(1, mn) && i < 4; i++) {
        float mw = (i == 0 ? 140.0f : 112.0f), mh = (i == 0 ? 80.0f : 64.0f);
        D2D1_RECT_F mr = D2D1::RectF(mx, y + 16 + (80 - mh), mx + mw, y + 16 + 80);
        fill_round(mr, 6, C_FRAME);
        stroke_round(mr, 6, C_BORDER_MON);
        wchar_t num[8]; swprintf_s(num, L"%d", i + 1);
        draw_text(g_f_small_m, mr, num, C_TEXT_SEC, DWRITE_TEXT_ALIGNMENT_CENTER);
        wchar_t lbl[64];
        if (i < mn) swprintf_s(lbl, L"Display %d — %d×%d", i + 1, mons[i].width, mons[i].height);
        else swprintf_s(lbl, L"Display 1");
        draw_text(g_f_small, D2D1::RectF(mx - 20, y + 102, mx + mw + 20, y + 120), lbl, C_TEXT_MUTED,
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        mx += mw + 22;
    }
    y += diag_h;
    draw_line(x0 + 1, y, x1 - 1, y, C_BORDER);
    draw_text(g_f_body, D2D1::RectF(x0 + 16, y, x1 - 310, y + 44), L"Arrangement mode", C_TEXT);
    static const wchar_t *aopt[3] = { L"Per display", L"Span", L"Duplicate" };
    draw_seg(D2D1::RectF(x1 - 16 - 290, y + 8, x1 - 16, y + 36), aopt, 3,
             clamp_v(cfg.arrangement_idx, 0, 2), HOT_ARRANGE);
    stroke_round(dcard, 8, C_BORDER);
    y += 44 + 18;

    /* Playback card (7 toggles + Frame rate cap) */
    draw_text(g_f_body_m, D2D1::RectF(x0, y, x1, y + 18), L"Playback", C_TEXT_SEC); y += 22;
    float p_top = y;
    D2D1_RECT_F pcard = D2D1::RectF(x0, p_top, x1, p_top + 8 * 40.0f);
    fill_round(pcard, 8, C_SIDEBAR);
    static const wchar_t *tlbl[7] = {
        L"Start on login", L"Pause when fullscreen", L"Pause when covered",
        L"Pause on battery saver", L"Pause when locked", L"Keep static wallpaper underneath",
        L"Optimize 4K video for 1080p (saves RAM)"
    };
    int tvals[7] = { cfg.autostart, cfg.pause_fullscreen, cfg.pause_covered,
                     cfg.pause_battery, cfg.pause_locked, cfg.static_fallback,
                     cfg.downscale_1080p };
    for (int i = 0; i < 7; i++) {
        D2D1_RECT_F row = D2D1::RectF(x0, y, x1, y + 40);
        draw_text(g_f_body, D2D1::RectF(x0 + 16, y, x1 - 68, y + 40), tlbl[i], C_TEXT);
        draw_switch(D2D1::RectF(x1 - 52, y + 10, x1 - 16, y + 30), tvals[i]);
        add_hot(row, HOT_TOGGLE, i);
        y += 40;
        draw_line(x0 + 1, y, x1 - 1, y, C_BORDER);
    }
    draw_text(g_f_body, D2D1::RectF(x0 + 16, y, x1 - 220, y + 40), L"Frame rate cap", C_TEXT);
    static const wchar_t *fopt[4] = { L"24", L"30", L"60", L"Auto" };
    int fsel = cfg.cap_fps == 24 ? 0 : (cfg.cap_fps == 30 ? 1 : (cfg.cap_fps == 60 ? 2 : 3));
    draw_seg(D2D1::RectF(x1 - 16 - 196, y + 6, x1 - 16, y + 34), fopt, 4, fsel, HOT_FPS);
    stroke_round(pcard, 8, C_BORDER);
    y += 40 + 16;

    // Appearance card (taskbar translucency & dynamic blur)
    draw_text(g_f_body_m, D2D1::RectF(x0, y, x1, y + 18), L"Appearance", C_TEXT_SEC); y += 22;
    float ap_top = y;
    D2D1_RECT_F apcard = D2D1::RectF(x0, ap_top, x1, ap_top + 2 * 40.0f);
    fill_round(apcard, 8, C_SIDEBAR);
    static const wchar_t *aplbl[2] = {
        L"Translucent taskbar", L"Dynamic bar blur"
    };
    int apvals[2] = { cfg.translucent_bars, cfg.dynamic_blur };
    for (int i = 0; i < 2; i++) {
        D2D1_RECT_F row = D2D1::RectF(x0, y, x1, y + 40);
        draw_text(g_f_body, D2D1::RectF(x0 + 16, y, x1 - 68, y + 40), aplbl[i], C_TEXT);
        draw_switch(D2D1::RectF(x1 - 52, y + 10, x1 - 16, y + 30), apvals[i]);
        add_hot(row, HOT_TOGGLE, 7 + i);
        y += 40;
        if (i == 0) draw_line(x0 + 1, y, x1 - 1, y, C_BORDER);
    }
    stroke_round(apcard, 8, C_BORDER);
    y += 16;

    // Storage card
    draw_text(g_f_body_m, D2D1::RectF(x0, y, x1, y + 18), L"Storage", C_TEXT_SEC); y += 24;
    D2D1_RECT_F scard = D2D1::RectF(x0, y, x1, y + 58);
    fill_round(scard, 8, C_SIDEBAR);
    draw_text(g_f_body, D2D1::RectF(x0 + 16, y + 9, x1 - 110, y + 29), L"Wallpaper folder", C_TEXT);
    draw_text(g_f_small, D2D1::RectF(x0 + 16, y + 29, x1 - 110, y + 47), cfg.library_dir, C_TEXT_MUTED);
    D2D1_RECT_F chb = D2D1::RectF(x1 - 102, y + 14, x1 - 16, y + 44);
    fill_round(chb, 6, hit(chb) ? C_ACTIVE : C_FRAME);
    stroke_round(chb, 6, hit(chb) ? C_BORDER_MON : C_BORDER_SEC);
    draw_text(g_f_small_m, chb, L"Change", C_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
    add_hot(chb, HOT_FOLDER, 0);
    stroke_round(scard, 8, C_BORDER);
    y += 58 + 32;

    g_max_scroll_set = std::max(0.0f, (y + g_scroll_set) - H);
    g_scroll_set = clamp_v(g_scroll_set, 0.0f, g_max_scroll_set);
    g_rt->PopAxisAlignedClip();
}

static void render() {
    if (!ensure_rt()) return;
    D2D1_SIZE_F sz = g_rt->GetSize();
    float W = sz.width, H = sz.height;
    PurrStudioConfig cfg; purr_host_get_config(&cfg);
    g_hots.clear();

    g_rt->BeginDraw();
    g_rt->Clear(hex(C_CANVAS));
    draw_sidebar(H);
    if (g_page == 0) draw_library(W, H, cfg);
    else if (g_page == 1) draw_community(W, H);
    else draw_settings(W, H, cfg);

    // Toast pill
    if (!g_toast.empty() && GetTickCount64() < g_toast_until) {
        float tw = std::min(W - 80.0f, std::max(160.0f, g_toast.size() * 7.8f + 36.0f));
        D2D1_RECT_F tr = D2D1::RectF((W - tw) * 0.5f, H - 58, (W + tw) * 0.5f, H - 22);
        fill_round(tr, 8, 0x2a2a2c, 0.96f);
        stroke_round(tr, 8, 0x444749);
        draw_text(g_f_body_m, tr, g_toast.c_str(), C_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // Brief animated cat-logo launch splash (fades out cleanly)
    if (g_splash_active && g_splash_alpha > 0.01f) {
        fill_rect(D2D1::RectF(0, 0, W, H), C_CANVAS, g_splash_alpha);
        draw_brand_logo(W * 0.5f, H * 0.5f - 16, 72, g_anim_phase, g_splash_alpha);
        draw_text(g_f_brand, D2D1::RectF(0, H * 0.5f + 30, W, H * 0.5f + 54), L"Purrallax", C_TEXT,
                  DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (g_rt->EndDraw() == D2DERR_RECREATE_TARGET) release_rt();
}

// ------------------------------------------------------------------ Actions
static void show_display_menu() {
    PurrStudioConfig cfg; purr_host_get_config(&cfg);
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (cfg.display_idx < 0 ? MF_CHECKED : 0), 1, L"All displays");
    PurrMonitorInfo mons[8]; int n = 0; purr_host_get_monitors(mons, 8, &n);
    for (int i = 0; i < n; i++) {
        wchar_t t[64]; swprintf_s(t, L"Display %d — %d×%d", i + 1, mons[i].width, mons[i].height);
        AppendMenuW(m, MF_STRING | (cfg.display_idx == i ? MF_CHECKED : 0), i + 2, t);
    }
    POINT pt; GetCursorPos(&pt);
    int sel = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
    if (sel >= 1) {
        purr_host_set_display(sel - 2);
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}

static void switch_page(int p) {
    g_page = p;
    /* Stop streaming preview decoder immediately whenever user leaves Library! */
    sync_preview_target();
    if (g_search) ShowWindow(g_search, p == 1 ? SW_SHOW : SW_HIDE);
    if (p == 1 && g_comm_state == 0) {
        g_comm_state = 1;
        SetTimer(g_hwnd, TIMER_ANIM, 16, nullptr);
        HANDLE t = CreateThread(nullptr, 0, comm_fetch_thread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    }
    if (p == 0) refresh_library();
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void apply_slider_at(int which, float mx) {
    PurrStudioConfig cfg; purr_host_get_config(&cfg);
    if (!g_rt) return;
    float W = g_rt->GetSize().width;
    float sx = W - INSP_W + 20;
    int pct = clamp_v((int)lroundf((mx - sx) * 100.0f / PREVIEW_W), 0, 100);
    if (which == 1) purr_host_set_parallax_params(pct, cfg.speed_pct);
    else purr_host_set_parallax_params(cfg.depth_pct, pct);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void handle_click(const HotRect &h) {
    switch (h.action) {
    case HOT_NAV: switch_page(h.a); break;
    case HOT_ADD: purr_host_add_wallpaper(); refresh_library(); InvalidateRect(g_hwnd, nullptr, FALSE); break;
    case HOT_ITEM: g_selected = h.a; InvalidateRect(g_hwnd, nullptr, FALSE); break;
    case HOT_APPLY:
        if (g_selected >= 0 && g_selected < (int)g_lib.size()) {
            if (purr_host_apply_media(g_lib[g_selected].media.c_str()) == 0)
                show_toast(L"Applied " + g_lib[g_selected].title);
            else show_toast(L"Could not open wallpaper");
        }
        break;
    case HOT_PAUSE: purr_host_toggle_pause(); InvalidateRect(g_hwnd, nullptr, FALSE); break;
    case HOT_REMOVE:
        if (h.a >= 0 && h.a < (int)g_lib.size()) {
            std::wstring title = g_lib[h.a].title;
            std::wstring msg = L"Remove \"" + title + L"\" from your library?\nThis deletes the file from disk.";
            if (MessageBoxW(g_hwnd, msg.c_str(), L"Remove wallpaper", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                std::wstring path = g_lib[h.a].media;
                studio_preview_set_target(nullptr);
                clear_reel();
                if (purr_host_remove_media(path.c_str()) == 0) {
                    refresh_library();
                    show_toast(L"Removed " + title);
                } else show_toast(L"Could not remove file");
                InvalidateRect(g_hwnd, nullptr, FALSE);
            }
        }
        break;
    case HOT_FIT:
        purr_host_set_fit(h.a);
        show_toast(h.a == 0 ? L"Fit: Fill" : (h.a == 1 ? L"Fit: Fit" : L"Fit: Center"));
        break;
    case HOT_DISPLAY: show_display_menu(); break;
    case HOT_SLIDER_DEPTH: g_drag_slider = 1; SetCapture(g_hwnd); apply_slider_at(1, g_mouse.x); break;
    case HOT_SLIDER_SPEED: g_drag_slider = 2; SetCapture(g_hwnd); apply_slider_at(2, g_mouse.x); break;
    case HOT_COMM_KIND: g_comm_kind = h.a; g_scroll_comm = 0; InvalidateRect(g_hwnd, nullptr, FALSE); break;
    case HOT_COMM_COMPAT: g_comm_compat = (h.a == 0); g_scroll_comm = 0; InvalidateRect(g_hwnd, nullptr, FALSE); break;
    case HOT_UPLOAD:
        ShellExecuteW(g_hwnd, L"open",
                      L"https://github.com/rezhox/purrallax-wallpapers/issues/new?template=submit-wallpaper.yml",
                      nullptr, nullptr, SW_SHOWNORMAL);
        show_toast(L"Opened GitHub submission form");
        break;
    case HOT_UPVOTE:
        if (h.a >= 0 && h.a < (int)g_comm.size()) {
            g_comm[h.a].upvoted = !g_comm[h.a].upvoted;
            upvoted_save();
            InvalidateRect(g_hwnd, nullptr, FALSE);
        }
        break;
    case HOT_DOWNLOAD:
        if (h.a >= 0 && h.a < (int)g_comm.size() && !comm_is_downloaded(g_comm[h.a])) {
            if (g_comm_dl_busy) { show_toast(L"Download already in progress"); break; }
            g_comm_dl_busy = 1;
            g_comm[h.a].dl_pct = 0;
            InvalidateRect(g_hwnd, nullptr, FALSE);
            { HANDLE t = CreateThread(nullptr, 0, comm_dl_thread, (LPVOID)(INT_PTR)h.a, 0, nullptr); if (t) CloseHandle(t); }
        }
        break;
    case HOT_ARRANGE:
        purr_host_set_arrangement(h.a);
        show_toast(h.a == 0 ? L"Arrangement: Per display" : (h.a == 1 ? L"Arrangement: Span" : L"Arrangement: Duplicate"));
        break;
    case HOT_FPS: {
        static const int fps[4] = { 24, 30, 60, 0 };
        purr_host_set_fps(fps[clamp_v(h.a, 0, 3)]);
        InvalidateRect(g_hwnd, nullptr, FALSE);
        break;
    }
    case HOT_TOGGLE: {
        PurrStudioConfig cfg; purr_host_get_config(&cfg);
        int cur[9] = { cfg.autostart, cfg.pause_fullscreen, cfg.pause_covered,
                       cfg.pause_battery, cfg.pause_locked, cfg.static_fallback,
                       cfg.downscale_1080p, cfg.translucent_bars, cfg.dynamic_blur };
        if (h.a >= 0 && h.a < 9) purr_host_set_toggle(h.a, !cur[h.a]);
        InvalidateRect(g_hwnd, nullptr, FALSE);
        break;
    }
    case HOT_FOLDER:
        purr_host_change_library_folder(g_hwnd);
        refresh_library();
        InvalidateRect(g_hwnd, nullptr, FALSE);
        break;
    default: break;
    }
}

static LRESULT CALLBACK studio_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_dpi = (float)GetDpiForWindow(hwnd);
        if (g_dpi < 96.0f) g_dpi = 96.0f;
        if (!g_search_brush) g_search_brush = CreateSolidBrush(RGB(0x1b, 0x1b, 0x1d));
        g_search_font = CreateFontW(-MulDiv(12, (int)g_dpi, 96), 0, 0, 0, FW_NORMAL,
                                    0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        g_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
                                   0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)ID_SEARCH_EDIT, g_inst, nullptr);
        if (g_search) {
            SendMessageW(g_search, WM_SETFONT, (WPARAM)g_search_font, TRUE);
            SendMessageW(g_search, 0x1501 /*EM_SETCUEBANNER*/, 0, (LPARAM)L"Search wallpapers");
            ShowWindow(g_search, SW_HIDE);
        }
        DragAcceptFiles(hwnd, TRUE);
        g_splash_start = GetTickCount64();
        g_splash_active = true;
        g_splash_alpha = 1.0f;
        SetTimer(hwnd, TIMER_SPLASH, 16, nullptr);
        studio_preview_init(hwnd);
        return 0;

    case WM_DPICHANGED: {
        g_dpi = (float)HIWORD(wp);
        if (g_rt) g_rt->SetDpi(g_dpi, g_dpi);
        const RECT *nr = (const RECT *)lp;
        SetWindowPos(hwnd, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps; BeginPaint(hwnd, &ps);
        render();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SIZE:
        if (g_rt) g_rt->Resize(D2D1::SizeU(std::max(1, (int)LOWORD(lp)), std::max(1, (int)HIWORD(lp))));
        g_minimized = (wp == SIZE_MINIMIZED);
        sync_preview_target();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)lp;
        float sc = g_dpi / 96.0f;
        mmi->ptMinTrackSize.x = (LONG)(900 * sc);
        mmi->ptMinTrackSize.y = (LONG)(560 * sc);
        return 0;
    }

    case WM_MOUSEMOVE: {
        float sc = g_dpi / 96.0f;
        g_mouse = D2D1::Point2F(GET_X_LPARAM(lp) / sc, GET_Y_LPARAM(lp) / sc);
        g_mouse_in = true;
        if (!g_tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme); g_tracking = true;
        }
        if (g_drag_slider) {
            apply_slider_at(g_drag_slider, g_mouse.x);
        } else {
            /* Only repaint when hover target actually changes — eliminates massive
               unnecessary full-window repaints & preview stutter while moving mouse! */
            int hi = -1;
            for (int i = (int)g_hots.size() - 1; i >= 0; i--) {
                if (hit(g_hots[i].r)) { hi = i; break; }
            }
            if (hi != g_last_hot_idx) {
                g_last_hot_idx = hi;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_mouse_in = false; g_tracking = false; g_mouse = D2D1::Point2F(-1, -1);
        if (g_last_hot_idx != -1) {
            g_last_hot_idx = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            bool hand = false;
            for (auto &h : g_hots) if (hit(h.r)) { hand = true; break; }
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN: {
        float sc = g_dpi / 96.0f;
        g_mouse = D2D1::Point2F(GET_X_LPARAM(lp) / sc, GET_Y_LPARAM(lp) / sc);
        g_mouse_in = true;
        for (int i = (int)g_hots.size() - 1; i >= 0; i--) {
            if (hit(g_hots[i].r)) { handle_click(g_hots[i]); break; }
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_drag_slider) { g_drag_slider = 0; ReleaseCapture(); }
        return 0;

    case WM_MOUSEWHEEL: {
        float step = -(float)GET_WHEEL_DELTA_WPARAM(wp) * 0.45f;
        if (g_page == 0) g_scroll_lib = clamp_v(g_scroll_lib + step, 0.0f, g_max_scroll_lib);
        else if (g_page == 1) g_scroll_comm = clamp_v(g_scroll_comm + step, 0.0f, g_max_scroll_comm);
        else g_scroll_set = clamp_v(g_scroll_set + step, 0.0f, g_max_scroll_set);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, RGB(0x1b, 0x1b, 0x1d));
        SetTextColor(dc, RGB(0xe5, 0xe1, 0xe4));
        return (LRESULT)g_search_brush;
    }

    case WM_COMMAND:
        if (LOWORD(wp) == ID_SEARCH_EDIT && HIWORD(wp) == EN_CHANGE && g_search) {
            wchar_t wq[128] = {}; GetWindowTextW(g_search, wq, ARRAYSIZE(wq));
            char utf8[256] = {};
            WideCharToMultiByte(CP_UTF8, 0, wq, -1, utf8, sizeof(utf8), nullptr, nullptr);
            g_comm_query = utf8; g_scroll_comm = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_PURR_PREVIEW_FRAME: {
        LONG gen = (LONG)wp;
        if (g_page == 0 && !g_minimized && ensure_rt()) {
            if (g_live_buf.size() != (size_t)PREVIEW_W * PREVIEW_H * 4)
                g_live_buf.resize((size_t)PREVIEW_W * PREVIEW_H * 4);
            if (studio_preview_take_frame(gen, g_live_buf.data(), PREVIEW_W, PREVIEW_H)) {
                if (!g_live_bmp) g_live_bmp = make_d2d_bmp(g_live_buf.data(), PREVIEW_W, PREVIEW_H);
                else {
                    D2D1_RECT_U r = D2D1::RectU(0, 0, PREVIEW_W, PREVIEW_H);
                    g_live_bmp->CopyFromMemory(&r, g_live_buf.data(), PREVIEW_W * 4);
                }
                g_live_frame_gen = gen;
                g_live_has_frame = (g_live_bmp != nullptr);
                float W = g_rt->GetSize().width, sc = g_dpi / 96.0f;
                RECT inv = {
                    (LONG)((W - INSP_W + 18) * sc), (LONG)(16 * sc),
                    (LONG)((W - 18) * sc), (LONG)((18 + PREVIEW_H + 4) * sc)
                };
                InvalidateRect(hwnd, &inv, FALSE);
            }
        }
        return 0;
    }

    case WM_TIMER:
        if (wp == TIMER_SPLASH) {
            g_anim_phase += 0.14f;
            ULONGLONG dt = GetTickCount64() - g_splash_start;
            if (dt > 240) {
                g_splash_alpha = std::max(0.0f, 1.0f - (float)(dt - 240) / 220.0f);
                if (g_splash_alpha <= 0.0f) {
                    g_splash_active = false;
                    KillTimer(hwnd, TIMER_SPLASH);
                }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (wp == TIMER_ANIM) {
            g_anim_phase += 0.14f;
            if (g_comm_state != 1) KillTimer(hwnd, TIMER_ANIM);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (wp == TIMER_TOAST) {
            if (GetTickCount64() >= g_toast_until) {
                KillTimer(hwnd, TIMER_TOAST); g_toast.clear();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_STUDIO_ASYNC:
        if (wp == 1 || wp == 10) {
            auto *items = (std::vector<CommItem> *)lp;
            for (auto &old : g_comm) SafeRelease(&old.bmp);
            g_comm.clear();
            if (wp == 1 && items) { g_comm.swap(*items); upvoted_load(); g_comm_state = 2; }
            else g_comm_state = 3;
            delete items;
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (wp == 2) {
            auto *res = (CommThumbRes *)lp;
            if (res) {
                for (auto &it : g_comm) {
                    if (it.thumb_url == res->url) {
                        if (!res->bgra.empty() && ensure_rt()) {
                            SafeRelease(&it.bmp);
                            it.bmp = make_d2d_bmp(res->bgra.data(), res->w, res->h);
                            it.thumb_state = it.bmp ? 2 : 3;
                        } else it.thumb_state = 3;
                        break;
                    }
                }
                delete res;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (wp == 3 || wp == 11) {
            g_comm_dl_busy = 0;
            for (auto &it : g_comm) it.dl_pct = -1;
            auto *msg = (std::wstring *)lp;
            if (msg) { show_toast(*msg); delete msg; }
            if (wp == 3) { refresh_library(); }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (wp == 6) {
            int idx = LOWORD(lp), pct = HIWORD(lp);
            if (idx >= 0 && idx < (int)g_comm.size()) {
                g_comm[idx].dl_pct = pct;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (wp == 4) {
            auto *res = (LibThumbRes *)lp;
            if (res) {
                for (auto &it : g_lib) {
                    if (_wcsicmp(it.media.c_str(), res->path.c_str()) == 0) {
                        if (!res->bgra.empty() && ensure_rt()) {
                            SafeRelease(&it.bmp);
                            it.bmp = make_d2d_bmp(res->bgra.data(), res->w, res->h);
                            it.thumb_state = it.bmp ? 2 : 3;
                        } else it.thumb_state = 3;
                        break;
                    }
                }
                delete res;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_DROPFILES: {
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW((HDROP)wp, 0, path, ARRAYSIZE(path)) > 0) {
            if (purr_host_apply_media(path) == 0) {
                refresh_library();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        DragFinish((HDROP)wp);
        return 0;
    }

    case WM_CLOSE:
        studio_preview_shutdown();
        KillTimer(hwnd, TIMER_SPLASH);
        KillTimer(hwnd, TIMER_ANIM);
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        release_all_d2d();
        g_live_buf.clear();
        g_live_buf.shrink_to_fit();
        if (g_search_font) { DeleteObject(g_search_font); g_search_font = nullptr; }
        if (g_search_brush) { DeleteObject(g_search_brush); g_search_brush = nullptr; }
        g_hwnd = nullptr; g_search = nullptr;
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

extern "C" {

void studio_d2d_register(HINSTANCE inst) {
    g_inst = inst;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = studio_wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = L"PurrallaxStudioD2D";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wchar_t dir[MAX_PATH], ico[MAX_PATH];
    purr_host_get_exe_dir(dir, ARRAYSIZE(dir));
    _snwprintf_s(ico, ARRAYSIZE(ico), _TRUNCATE, L"%s\\icon.ico", dir);
    wc.hIcon = (HICON)LoadImageW(nullptr, ico, IMAGE_ICON, 32, 32, LR_LOADFROMFILE);
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);
}

void studio_d2d_show(int show) {
    if (!show) {
        if (g_hwnd) SendMessageW(g_hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (!g_hwnd) {
        float sc = (float)GetDpiForSystem() / 96.0f;
        HWND h = CreateWindowExW(0, L"PurrallaxStudioD2D", L"Purrallax",
                                 WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                 (int)(1200 * sc), (int)(760 * sc),
                                 nullptr, nullptr, g_inst, nullptr);
        if (!h) return;
        DWORD dark = 1;
        COLORREF cap = RGB(0x13, 0x13, 0x15), txt = RGB(0xe5, 0xe1, 0xe4);
        DwmSetWindowAttribute(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DwmSetWindowAttribute(h, DWMWA_CAPTION_COLOR, &cap, sizeof(cap));
        DwmSetWindowAttribute(h, DWMWA_BORDER_COLOR, &cap, sizeof(cap));
        DwmSetWindowAttribute(h, DWMWA_TEXT_COLOR, &txt, sizeof(txt));
    }
    refresh_library();
    ShowWindow(g_hwnd, SW_SHOW);
    if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void studio_d2d_sync(void) {
    if (g_hwnd && IsWindowVisible(g_hwnd)) {
        refresh_library();
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}

void studio_d2d_destroy(void) {
    if (g_hwnd) DestroyWindow(g_hwnd);
    for (auto &it : g_lib) SafeRelease(&it.bmp);
    for (auto &it : g_comm) SafeRelease(&it.bmp);
    g_lib.clear();
    g_comm.clear();
    release_all_d2d();
}

HWND studio_d2d_hwnd(void) { return g_hwnd; }
int  studio_d2d_is_visible(void) { return g_hwnd && IsWindowVisible(g_hwnd); }

} // extern "C"
#endif
