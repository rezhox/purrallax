// Single-thread streaming video preview for Purrallax Studio.
// One path for ALL videos (applied or unapplied):
// - Zero shared memory, zero timers, zero 24-frame burst extraction
// - Hardware NV12 decode -> 260x152 BGRA with exact timestamp pacing (max 30 fps)
// - Instant cancellation when clicking another card, 0% CPU when idle/hidden

#ifdef _WIN32
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <string>
#include <vector>
#include <stdint.h>
#include "studio_preview.h"

static CRITICAL_SECTION g_lock;
static bool g_inited = false;
static HWND g_notify = nullptr;
static HANDLE g_evt = nullptr;
static HANDLE g_thread = nullptr;
static volatile LONG g_stop = 0;
static volatile LONG g_gen = 0;
static std::wstring g_target;

static uint8_t g_buf[PURR_STUDIO_PREV_W * PURR_STUDIO_PREV_H * 4];
static LONG g_buf_gen = -1;
static bool g_buf_dirty = false;

static void close_reader(IMFSourceReader **pr) {
    if (*pr) { (*pr)->Release(); *pr = nullptr; }
}

static IMFSourceReader *open_preview_reader(const wchar_t *path, UINT *ow, UINT *oh, UINT *off_x, UINT *off_y, UINT *vis_w, UINT *vis_h, UINT *ostride) {
    *ow = *oh = *off_x = *off_y = *vis_w = *vis_h = *ostride = 0;
    IMFAttributes *attrs = nullptr;
    IMFSourceReader *r = nullptr;
    if (FAILED(MFCreateAttributes(&attrs, 3))) return nullptr;
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    HRESULT hr = MFCreateSourceReaderFromURL(path, attrs, &r);
    attrs->Release();
    if (FAILED(hr) || !r) return nullptr;

    IMFMediaType *req = nullptr;
    if (FAILED(MFCreateMediaType(&req))) { r->Release(); return nullptr; }
    req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    req->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    hr = r->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, req);
    req->Release();
    if (FAILED(hr)) { r->Release(); return nullptr; }

    IMFMediaType *cur = nullptr;
    if (SUCCEEDED(r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
        UINT64 sz = 0;
        if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_SIZE, &sz))) {
            *ow = (UINT)(sz >> 32); *oh = (UINT)(sz & 0xffffffffu);
            *vis_w = *ow; *vis_h = *oh;
        }
        MFVideoArea area = {}; UINT32 bsz = 0;
        if (SUCCEEDED(cur->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof(area), &bsz)) &&
            bsz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
            *off_x = (UINT)std::max(0, (int)area.OffsetX.value);
            *off_y = (UINT)std::max(0, (int)area.OffsetY.value);
            *vis_w = (UINT)area.Area.cx; *vis_h = (UINT)area.Area.cy;
        }
        if (*off_x + *vis_w > *ow) *vis_w = (*ow > *off_x) ? (*ow - *off_x) : *ow;
        if (*off_y + *vis_h > *oh) *vis_h = (*oh > *off_y) ? (*oh - *off_y) : *oh;
        UINT32 st = 0;
        if (FAILED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) st = *ow;
        *ostride = (UINT)abs((int)st);
        if (*ostride < *ow) *ostride = *ow;
        cur->Release();
    }
    if (*ow == 0 || *oh == 0 || *vis_w == 0 || *vis_h == 0) { r->Release(); return nullptr; }
    return r;
}

static void nv12_to_bgra_cover(const uint8_t *d, UINT len, UINT h, UINT off_x, UINT off_y, UINT vis_w, UINT vis_h, UINT stride,
                               uint8_t *dst, int dw, int dh) {
    if (stride == 0 || h == 0 || vis_w == 0 || vis_h == 0) return;
    /* Some H.264 decoders (e.g. 1920x1080 -> 1920x1088) align the NV12 luma plane
       height to 16 pixels and leave zeroed padding rows before the UV plane.
       Derive the real plane height from the locked buffer length so UV reads never
       land in those zeroed rows (which show up as a bright green top line!). */
    UINT plane_h = h;
    size_t row_bytes_3_2 = (size_t)stride + (size_t)stride / 2;
    if (row_bytes_3_2 > 0) {
        size_t eff_h = (size_t)len / row_bytes_3_2;
        if (eff_h >= (size_t)h && (eff_h & 1u) == 0 && eff_h * row_bytes_3_2 == (size_t)len)
            plane_h = (UINT)eff_h;
    }
    if ((size_t)len < (size_t)stride * plane_h + (size_t)stride * (plane_h / 2)) return;
    const uint8_t *yp = d;
    const uint8_t *uvp = d + (size_t)stride * plane_h;
    double sc = (double)dw / (double)vis_w;
    if ((double)dh / (double)vis_h > sc) sc = (double)dh / (double)vis_h;
    int sw = (int)(dw / sc), sh = (int)(dh / sc);
    if (sw > (int)vis_w) sw = (int)vis_w;
    if (sh > (int)vis_h) sh = (int)vis_h;
    int sx0 = (int)off_x + ((int)vis_w - sw) / 2;
    int sy0 = (int)off_y + ((int)vis_h - sh) / 2;

    for (int y = 0; y < dh; y++) {
        UINT sy = (UINT)(sy0 + ((long long)y * sh) / dh);
        if (sy >= off_y + vis_h) sy = off_y + vis_h - 1;
        if (sy >= h) sy = h - 1;
        const uint8_t *yr = yp + (size_t)sy * stride;
        const uint8_t *uvr = uvp + (size_t)(sy / 2) * stride;
        uint8_t *dr = dst + (size_t)y * dw * 4;
        for (int x = 0; x < dw; x++) {
            UINT sx = (UINT)(sx0 + ((long long)x * sw) / dw);
            if (sx >= off_x + vis_w) sx = off_x + vis_w - 1;
            if (sx >= stride) sx = stride - 1;
            int Y = (int)yr[sx] - 16; if (Y < 0) Y = 0;
            int U = (int)uvr[sx & ~1u] - 128;
            int V = (int)uvr[(sx & ~1u) + 1] - 128;
            int C = Y * 298;
            int r = (C + 459 * V + 128) >> 8;
            int g = (C - 55 * U - 136 * V + 128) >> 8;
            int b = (C + 541 * U + 128) >> 8;
            dr[x * 4 + 0] = (uint8_t)(b < 0 ? 0 : (b > 255 ? 255 : b));
            dr[x * 4 + 1] = (uint8_t)(g < 0 ? 0 : (g > 255 ? 255 : g));
            dr[x * 4 + 2] = (uint8_t)(r < 0 ? 0 : (r > 255 ? 255 : r));
            dr[x * 4 + 3] = 255;
        }
    }
}

static DWORD WINAPI preview_thread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);

    LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
    double qpc_freq = (double)freq.QuadPart;

    IMFSourceReader *reader = nullptr;
    LONG open_gen = -1;
    UINT w = 0, h = 0, ox = 0, oy = 0, vw = 0, vh = 0, stride = 0;
    double base_ts = -1.0, base_qpc = 0.0, last_push = -1.0;
    uint8_t local[PURR_STUDIO_PREV_W * PURR_STUDIO_PREV_H * 4];

    while (!g_stop) {
        std::wstring path;
        LONG cur_gen;
        EnterCriticalSection(&g_lock);
        path = g_target;
        cur_gen = g_gen;
        LeaveCriticalSection(&g_lock);

        if (path.empty()) {
            close_reader(&reader);
            open_gen = -1;
            WaitForSingleObject(g_evt, INFINITE);
            continue;
        }
        if (cur_gen != open_gen) {
            close_reader(&reader);
            open_gen = cur_gen;
            reader = open_preview_reader(path.c_str(), &w, &h, &ox, &oy, &vw, &vh, &stride);
            base_ts = -1.0; last_push = -1.0;
            if (!reader) {
                /* Wait until target changes — don't spin on an unreadable file. */
                WaitForSingleObject(g_evt, INFINITE);
                continue;
            }
        }

        DWORD si = 0, fl = 0; LONGLONG ts = 0; IMFSample *s = nullptr;
        HRESULT hr = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl, &ts, &s);
        if (FAILED(hr) || (fl & MF_SOURCE_READERF_ERROR)) {
            if (s) s->Release();
            close_reader(&reader);
            WaitForSingleObject(g_evt, INFINITE);
            continue;
        }
        if (fl & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (s) s->Release();
            PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = 0;
            reader->SetCurrentPosition(GUID_NULL, pos);
            PropVariantClear(&pos);
            base_ts = -1.0; last_push = -1.0;
            Sleep(16);
            continue;
        }
        if (!s) continue;

        /* Cancel immediately if user clicked another wallpaper while decoding. */
        if (g_stop || g_gen != open_gen) { s->Release(); continue; }

        /* Cap preview decode/push to 30 fps max and pace by video timestamps. */
        LARGE_INTEGER q; QueryPerformanceCounter(&q);
        double now = (double)q.QuadPart / qpc_freq;
        if (ts >= 0) {
            double t = (double)ts / 10000000.0;
            if (base_ts < 0.0) { base_ts = t; base_qpc = now; }
            double target_time = base_qpc + (t - base_ts);
            if (target_time > now) {
                double ms = (target_time - now) * 1000.0;
                if (ms > 1.0 && ms < 500.0) {
                    if (WaitForSingleObject(g_evt, (DWORD)ms) == WAIT_OBJECT_0) {
                        s->Release(); continue;
                    }
                }
            }
            QueryPerformanceCounter(&q);
            now = (double)q.QuadPart / qpc_freq;
        }
        if (last_push >= 0.0 && (now - last_push) < (1.0 / 30.0)) {
            s->Release(); continue;
        }

        IMFMediaBuffer *buf = nullptr;
        if (SUCCEEDED(s->ConvertToContiguousBuffer(&buf)) && buf) {
            uint8_t *d = nullptr; DWORD mx = 0, cl = 0;
            if (SUCCEEDED(buf->Lock(&d, &mx, &cl)) && d) {
                nv12_to_bgra_cover(d, cl, h, ox, oy, vw, vh, stride, local, PURR_STUDIO_PREV_W, PURR_STUDIO_PREV_H);
                buf->Unlock();
                if (!g_stop && g_gen == open_gen) {
                    EnterCriticalSection(&g_lock);
                    memcpy(g_buf, local, sizeof(local));
                    g_buf_gen = open_gen;
                    g_buf_dirty = true;
                    LeaveCriticalSection(&g_lock);
                    last_push = now;
                    if (g_notify) PostMessageW(g_notify, WM_PURR_PREVIEW_FRAME, (WPARAM)open_gen, 0);
                }
            }
            buf->Release();
        }
        s->Release();
    }

    close_reader(&reader);
    MFShutdown();
    CoUninitialize();
    return 0;
}

void studio_preview_init(HWND notify_hwnd) {
    if (g_inited) { g_notify = notify_hwnd; return; }
    InitializeCriticalSection(&g_lock);
    g_notify = notify_hwnd;
    g_stop = 0;
    g_evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_thread = CreateThread(nullptr, 0, preview_thread, nullptr, 0, nullptr);
    g_inited = true;
}

void studio_preview_shutdown(void) {
    if (!g_inited) return;
    InterlockedExchange(&g_stop, 1);
    if (g_evt) SetEvent(g_evt);
    if (g_thread) { WaitForSingleObject(g_thread, 2000); CloseHandle(g_thread); g_thread = nullptr; }
    if (g_evt) { CloseHandle(g_evt); g_evt = nullptr; }
    EnterCriticalSection(&g_lock);
    g_target.clear();
    g_buf_dirty = false;
    LeaveCriticalSection(&g_lock);
    DeleteCriticalSection(&g_lock);
    g_inited = false;
}

void studio_preview_set_target(const wchar_t *video_path_or_null) {
    if (!g_inited) return;
    std::wstring next = (video_path_or_null && video_path_or_null[0]) ? video_path_or_null : L"";
    EnterCriticalSection(&g_lock);
    if (_wcsicmp(g_target.c_str(), next.c_str()) == 0) { LeaveCriticalSection(&g_lock); return; }
    g_target = next;
    InterlockedIncrement(&g_gen);
    g_buf_dirty = false;
    g_buf_gen = -1;
    LeaveCriticalSection(&g_lock);
    if (g_evt) SetEvent(g_evt);
}

bool studio_preview_take_frame(LONG expected_gen, uint8_t *dst_bgra, int w, int h) {
    if (!g_inited || !dst_bgra || w != PURR_STUDIO_PREV_W || h != PURR_STUDIO_PREV_H) return false;
    bool ok = false;
    EnterCriticalSection(&g_lock);
    if (g_buf_dirty && g_buf_gen == expected_gen && expected_gen == g_gen) {
        memcpy(dst_bgra, g_buf, sizeof(g_buf));
        g_buf_dirty = false;
        ok = true;
    }
    LeaveCriticalSection(&g_lock);
    return ok;
}

LONG studio_preview_gen(void) { return g_gen; }
#endif
