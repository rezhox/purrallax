// Standalone Purrallax Studio process (purrallax-studio.exe).
// Uses Windows built-in Direct2D / DirectWrite / WIC — zero Mesa/LLVM/GTK/WebView2.
// Talks to the headless host (purrallax-win.exe) over \\.\pipe\purrallax-win and
// exits completely on close (exact 0 MB UI RAM).

#ifdef _WIN32
#define COBJMACROS
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <commdlg.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>
#include "ipc_proto.h"
#include "studio_d2d.h"

static wchar_t g_exe_dir[MAX_PATH] = {};
static wchar_t g_cfg_path[MAX_PATH] = {};
static wchar_t g_active_media[MAX_PATH * 4] = {};
static wchar_t g_library_dir[MAX_PATH * 4] = {};
static int g_paused = 0, g_fit = 0, g_display = -1, g_arrange = 0, g_fps = 0;
static int g_autostart = 0, g_pfs = 1, g_pcov = 1, g_pbat = 1, g_plock = 0, g_sfb = 1, g_ds1080 = 0;
static int g_trans_bars = 0, g_dyn_blur = 0;
static int g_depth = 45, g_speed = 30;
static int g_preview_sent = -1;
static ULONGLONG g_last_sync_ms = 0;

static HANDLE g_shm_h = nullptr;
static PurrPreviewShm *g_shm = nullptr;
static LONG g_last_seq = -1;

static std::string to_utf8(const wchar_t *ws) {
    if (!ws || !ws[0]) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string out(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, &out[0], n, nullptr, nullptr);
    return out;
}

static bool pipe_call(const std::string &cmd, std::string *reply = nullptr) {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 3; tries++) {
        pipe = CreateFileW(PURR_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(PURR_PIPE_NAME, 250);
        else break;
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    std::string msg = cmd + "\n";
    BOOL ok = WriteFile(pipe, msg.data(), (DWORD)msg.size(), &written, nullptr);
    if (ok && reply) {
        reply->clear();
        char buf[4096]; DWORD rd = 0;
        while (ReadFile(pipe, buf, sizeof(buf) - 1, &rd, nullptr) && rd > 0) {
            buf[rd] = 0;
            *reply += buf;
            if (reply->find("END\n") != std::string::npos || reply->find("OK\n") != std::string::npos) break;
        }
    }
    CloseHandle(pipe);
    return ok != FALSE;
}

static void sync_state_from_host(bool force = false) {
    ULONGLONG now = GetTickCount64();
    if (!force && (now - g_last_sync_ms) < 400) return;
    g_last_sync_ms = now;
    std::string rep;
    if (!pipe_call("state", &rep)) return;
    size_t pos = 0;
    while (pos < rep.size()) {
        size_t nl = rep.find('\n', pos);
        std::string line = (nl == std::string::npos) ? rep.substr(pos) : rep.substr(pos, nl - pos);
        pos = (nl == std::string::npos) ? rep.size() : nl + 1;
        if (line == "END") break;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "video") MultiByteToWideChar(CP_UTF8, 0, v.c_str(), -1, g_active_media, ARRAYSIZE(g_active_media));
        else if (k == "library") MultiByteToWideChar(CP_UTF8, 0, v.c_str(), -1, g_library_dir, ARRAYSIZE(g_library_dir));
        else if (k == "paused") g_paused = atoi(v.c_str());
        else if (k == "fit") g_fit = atoi(v.c_str());
        else if (k == "display") g_display = atoi(v.c_str());
        else if (k == "arrange") g_arrange = atoi(v.c_str());
        else if (k == "fps") g_fps = atoi(v.c_str());
        else if (k == "autostart") g_autostart = atoi(v.c_str());
        else if (k == "pause_fs") g_pfs = atoi(v.c_str());
        else if (k == "pause_cov") g_pcov = atoi(v.c_str());
        else if (k == "pause_bat") g_pbat = atoi(v.c_str());
        else if (k == "pause_lock") g_plock = atoi(v.c_str());
        else if (k == "static_fb") g_sfb = atoi(v.c_str());
        else if (k == "downscale_1080p") g_ds1080 = atoi(v.c_str());
        else if (k == "translucent_bars") g_trans_bars = atoi(v.c_str());
        else if (k == "dynamic_blur") g_dyn_blur = atoi(v.c_str());
        else if (k == "depth") g_depth = atoi(v.c_str());
        else if (k == "speed") g_speed = atoi(v.c_str());
    }
}

static void ensure_host_running() {
    if (FindWindowW(L"PurrallaxWinControl", nullptr)) return;
    wchar_t host[MAX_PATH];
    _snwprintf_s(host, ARRAYSIZE(host), _TRUNCATE, L"%s\\purrallax-win.exe", g_exe_dir);
    if (!PathFileExistsW(host)) return;
    wchar_t cmd[MAX_PATH + 32];
    _snwprintf_s(cmd, ARRAYSIZE(cmd), _TRUNCATE, L"\"%s\" --tray-only", host);
    STARTUPINFOW si = {}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, g_exe_dir, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        for (int i = 0; i < 25; i++) {
            if (WaitNamedPipeW(PURR_PIPE_NAME, 60)) break;
            Sleep(40);
        }
    }
}

/* ------------------------------------------------------------------ Thumbnails */
static int write_bmp_bgra(const wchar_t *path, const BYTE *bgra, UINT w, UINT h, UINT pitch) {
    FILE *f = _wfopen(path, L"wb"); if (!f) return -1;
    DWORD row_sz = w * 3, pad = (4 - (row_sz % 4)) % 4, stride = row_sz + pad, img_sz = stride * h;
    BITMAPFILEHEADER bfh = {}; BITMAPINFOHEADER bih = {};
    bfh.bfType = 0x4D42; bfh.bfOffBits = sizeof(bfh) + sizeof(bih); bfh.bfSize = bfh.bfOffBits + img_sz;
    bih.biSize = sizeof(bih); bih.biWidth = (LONG)w; bih.biHeight = -(LONG)h;
    bih.biPlanes = 1; bih.biBitCount = 24; bih.biCompression = BI_RGB; bih.biSizeImage = img_sz;
    fwrite(&bfh, sizeof(bfh), 1, f); fwrite(&bih, sizeof(bih), 1, f);
    std::vector<BYTE> row(stride, 0);
    for (UINT y = 0; y < h; y++) {
        const BYTE *src = bgra + (size_t)y * pitch;
        for (UINT x = 0; x < w; x++) { row[x*3]=src[x*4]; row[x*3+1]=src[x*4+1]; row[x*3+2]=src[x*4+2]; }
        fwrite(row.data(), 1, stride, f);
    }
    fclose(f); return 0;
}

static HBITMAP cover_dib(const BYTE *px, UINT w, UINT h, UINT pitch) {
    const int TW = 480, TH = 300;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = TW; bi.bmiHeader.biHeight = -TH;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr; HDC dc = GetDC(nullptr);
    HBITMAP dst = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!dst || !bits) { if (dst) DeleteObject(dst); return nullptr; }
    double scale = (double)TW / w; if ((double)TH / h > scale) scale = (double)TH / h;
    int sw = (int)(TW / scale), sh = (int)(TH / scale);
    if (sw > (int)w) sw = (int)w; if (sh > (int)h) sh = (int)h;
    int sx0 = ((int)w - sw) / 2, sy0 = ((int)h - sh) / 2;
    BYTE *out = (BYTE *)bits;
    for (int y = 0; y < TH; y++) {
        UINT sy = (UINT)(sy0 + ((long long)y * sh) / TH); if (sy >= h) sy = h - 1;
        const BYTE *sr = px + (size_t)sy * pitch;
        BYTE *dr = out + (size_t)y * TW * 4;
        for (int x = 0; x < TW; x++) {
            UINT sx = (UINT)(sx0 + ((long long)x * sw) / TW); if (sx >= w) sx = w - 1;
            dr[x*4]=sr[sx*4]; dr[x*4+1]=sr[sx*4+1]; dr[x*4+2]=sr[sx*4+2]; dr[x*4+3]=255;
        }
    }
    return dst;
}

static void save_thumb_cache(HBITMAP bmp, const wchar_t *media) {
    DIBSECTION ds;
    if (!bmp || GetObjectW(bmp, sizeof(ds), &ds) != sizeof(ds) || !ds.dsBm.bmBits) return;
    UINT w = (UINT)ds.dsBmih.biWidth; int hh = ds.dsBmih.biHeight; UINT h = (UINT)(hh < 0 ? -hh : hh);
    if (!w || !h || ds.dsBmih.biBitCount != 32) return;
    WIN32_FILE_ATTRIBUTE_DATA fad; ULONGLONG sz = 0, mt = 0;
    if (GetFileAttributesExW(media, GetFileExInfoStandard, &fad)) {
        sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        mt = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
    }
    unsigned hash = 2166136261u;
    for (const wchar_t *p = media; *p; p++) { hash ^= (unsigned)*p; hash *= 16777619u; }
    hash ^= (unsigned)(sz ^ (sz >> 32)); hash *= 16777619u;
    hash ^= (unsigned)(mt ^ (mt >> 32)); hash *= 16777619u;
    wchar_t base[MAX_PATH] = {}, dir[MAX_PATH], path[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, ARRAYSIZE(base))) wcscpy_s(base, g_exe_dir);
    _snwprintf_s(dir, ARRAYSIZE(dir), _TRUNCATE, L"%s\\Purrallax", base); CreateDirectoryW(dir, nullptr);
    _snwprintf_s(dir, ARRAYSIZE(dir), _TRUNCATE, L"%s\\Purrallax\\thumbs", base); CreateDirectoryW(dir, nullptr);
    _snwprintf_s(path, ARRAYSIZE(path), _TRUNCATE, L"%s\\lib_%08x.bmp", dir, hash);
    write_bmp_bgra(path, (const BYTE *)ds.dsBm.bmBits, w, h, w * 4);
}

/* ------------------------------------------------------------------ Host API impl */
extern "C" {

void purr_host_get_config(PurrStudioConfig *out) {
    /* Return cached state immediately — ZERO synchronous named-pipe RPC inside
       render() or TIMER_LIVE (that was causing periodic UI & preview stutters!). */
    out->active_media = g_active_media;
    out->library_dir = g_library_dir;
    out->paused = g_paused;
    out->fit_mode = g_fit;
    out->display_idx = g_display;
    out->arrangement_idx = g_arrange;
    out->cap_fps = g_fps;
    out->autostart = g_autostart;
    out->pause_fullscreen = g_pfs;
    out->pause_covered = g_pcov;
    out->pause_battery = g_pbat;
    out->pause_locked = g_plock;
    out->static_fallback = g_sfb;
    out->downscale_1080p = g_ds1080;
    out->translucent_bars = g_trans_bars;
    out->dynamic_blur = g_dyn_blur;
    out->depth_pct = g_depth;
    out->speed_pct = g_speed;
}

void purr_host_get_monitors(PurrMonitorInfo *out, int max_n, int *out_n) {
    *out_n = 0;
    std::string rep;
    if (pipe_call("monitors", &rep)) {
        size_t pos = 0;
        while (pos < rep.size() && *out_n < max_n) {
            size_t nl = rep.find('\n', pos);
            std::string line = (nl == std::string::npos) ? rep.substr(pos) : rep.substr(pos, nl - pos);
            pos = (nl == std::string::npos) ? rep.size() : nl + 1;
            if (line == "END") break;
            int w = 0, h = 0, p = 0;
            if (sscanf_s(line.c_str(), "%d %d %d", &w, &h, &p) == 3) {
                out[*out_n].width = w; out[*out_n].height = h; out[*out_n].primary = p;
                (*out_n)++;
            }
        }
    }
}

void purr_host_get_exe_dir(wchar_t *out, int cap) { wcsncpy_s(out, cap, g_exe_dir, _TRUNCATE); }
void purr_host_get_cfg_path(wchar_t *out, int cap) { wcsncpy_s(out, cap, g_cfg_path, _TRUNCATE); }

int purr_host_apply_media(const wchar_t *path) {
    ensure_host_running();
    bool ok = pipe_call("apply " + to_utf8(path));
    if (ok) { Sleep(80); sync_state_from_host(true); }
    return ok ? 0 : -1;
}
void purr_host_toggle_pause(void) { pipe_call("toggle"); g_paused = !g_paused; sync_state_from_host(true); }
void purr_host_set_fit(int m) { g_fit = m; pipe_call("fit " + std::to_string(m)); }
void purr_host_set_display(int idx) { g_display = idx; pipe_call("display " + std::to_string(idx)); }
void purr_host_set_arrangement(int idx) { g_arrange = idx; pipe_call("arrange " + std::to_string(idx)); }
void purr_host_set_fps(int fps) { g_fps = fps; pipe_call("fps " + std::to_string(fps)); }
void purr_host_set_parallax_params(int d, int s) {
    g_depth = d; g_speed = s;
    pipe_call("parallax " + std::to_string(d) + " " + std::to_string(s));
}
void purr_host_set_toggle(int which, int val) {
    pipe_call("opt " + std::to_string(which) + " " + std::to_string(val ? 1 : 0));
    sync_state_from_host(true);
}

void purr_host_add_wallpaper(void) {
    wchar_t file[MAX_PATH * 4] = {};
    OPENFILENAMEW ofn = {}; ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = studio_d2d_hwnd();
    ofn.lpstrFile = file; ofn.nMaxFile = ARRAYSIZE(file);
    ofn.lpstrFilter = L"Wallpapers (*.mp4;*.mkv;*.webm;*.avi;*.mov;*.m4v;*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif)\0"
                      L"*.mp4;*.mkv;*.webm;*.avi;*.mov;*.m4v;*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif\0All files (*.*)\0*.*\0";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    ofn.lpstrTitle = L"Add wallpaper";
    if (!GetOpenFileNameW(&ofn)) return;
    CreateDirectoryW(g_library_dir, nullptr);
    wchar_t dest[MAX_PATH * 4];
    _snwprintf_s(dest, ARRAYSIZE(dest), _TRUNCATE, L"%s\\%s", g_library_dir, PathFindFileNameW(file));
    if (_wcsicmp(file, dest) != 0 && CopyFileW(file, dest, FALSE)) purr_host_apply_media(dest);
    else purr_host_apply_media(file);
}

void purr_host_change_library_folder(HWND owner) {
    IFileOpenDialog *dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IFileOpenDialog, (void **)&dlg)) && dlg) {
        DWORD opts = 0; dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dlg->SetTitle(L"Select wallpaper folder");
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem *item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR p = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                    wcscpy_s(g_library_dir, p);
                    pipe_call("library " + to_utf8(p));
                    CoTaskMemFree(p);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
}

void purr_host_set_preview_active(int active) {
    (void)active; /* Studio now decodes its own unified streaming preview thread. */
}

int purr_host_copy_live_preview(uint8_t *dst, int dst_w, int dst_h, int *out_w, int *out_h) {
    *out_w = *out_h = 0;
    if (!dst || dst_w != PURR_PREV_W || dst_h != PURR_PREV_H) return 0;
    if (!g_shm) {
        g_shm_h = OpenFileMappingW(FILE_MAP_READ, FALSE, PURR_PREVIEW_SHM);
        if (!g_shm_h) return 0;
        g_shm = (PurrPreviewShm *)MapViewOfFile(g_shm_h, FILE_MAP_READ, 0, 0, sizeof(PurrPreviewShm));
        if (!g_shm) { CloseHandle(g_shm_h); g_shm_h = nullptr; return 0; }
    }
    if (!g_shm->active || g_shm->w != PURR_PREV_W || g_shm->h != PURR_PREV_H) return 0;
    /* Lock-free even/odd seqlock read (zero tearing!). */
    for (int tries = 0; tries < 3; tries++) {
        LONG s1 = g_shm->seq;
        if ((s1 & 1) || s1 == g_last_seq) return 0;
        MemoryBarrier();
        memcpy(dst, g_shm->bgra, (size_t)PURR_PREV_W * PURR_PREV_H * 4);
        MemoryBarrier();
        LONG s2 = g_shm->seq;
        if (s1 == s2) {
            g_last_seq = s2;
            *out_w = PURR_PREV_W; *out_h = PURR_PREV_H;
            return 1;
        }
    }
    return 0;
}

int purr_host_extract_video_reel(const wchar_t *path, uint8_t *out_frames, int max_frames, int tw, int th) {
    if (!path || !out_frames || max_frames <= 0 || tw <= 0 || th <= 0) return 0;
    int got = 0;
    IMFAttributes *attrs = nullptr; IMFSourceReader *reader = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 2))) {
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        if (SUCCEEDED(MFCreateSourceReaderFromURL(path, attrs, &reader)) && reader) {
            IMFMediaType *req = nullptr;
            if (SUCCEEDED(MFCreateMediaType(&req))) {
                req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                req->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                if (SUCCEEDED(reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, req))) {
                    IMFMediaType *cur = nullptr; UINT w = 0, h = 0; UINT32 st = 0;
                    if (SUCCEEDED(reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
                        UINT64 sz = 0;
                        if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_SIZE, &sz))) { w = (UINT)(sz >> 32); h = (UINT)(sz & 0xffffffffu); }
                        if (FAILED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) st = w;
                        cur->Release();
                    }
                    if (w && h) {
                        UINT stride = (UINT)abs((int)st); if (stride < w) stride = w;
                        double sc = (double)tw / w; if ((double)th / h > sc) sc = (double)th / h;
                        int sw = (int)(tw / sc), sh = (int)(th / sc);
                        if (sw > (int)w) sw = (int)w; if (sh > (int)h) sh = (int)h;
                        int sx0 = ((int)w - sw) / 2, sy0 = ((int)h - sh) / 2;
                        LONGLONG last_ts = -10000000LL;
                        const LONGLONG step_ts = 1250000LL; /* 8 fps */
                        for (int reads = 0; reads < max_frames * 8 && got < max_frames; reads++) {
                            DWORD si = 0, fl = 0; LONGLONG ts = 0; IMFSample *s = nullptr;
                            if (FAILED(reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl, &ts, &s))) break;
                            if (fl & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) s->Release(); break; }
                            if (!s) continue;
                            if (ts - last_ts >= step_ts || got == 0) {
                                IMFMediaBuffer *buf = nullptr;
                                if (SUCCEEDED(s->ConvertToContiguousBuffer(&buf)) && buf) {
                                    BYTE *d = nullptr; DWORD mx = 0, cl = 0;
                                    if (SUCCEEDED(buf->Lock(&d, &mx, &cl)) && d && (size_t)cl >= (size_t)stride * h + (size_t)stride * (h / 2)) {
                                        const BYTE *yp = d, *uvp = d + (size_t)stride * h;
                                        BYTE *dst = out_frames + (size_t)got * tw * th * 4;
                                        for (int y = 0; y < th; y++) {
                                            UINT sy = (UINT)(sy0 + ((long long)y * sh) / th); if (sy >= h) sy = h - 1;
                                            const BYTE *yr = yp + (size_t)sy * stride, *uvr = uvp + (size_t)(sy / 2) * stride;
                                            BYTE *dr = dst + (size_t)y * tw * 4;
                                            for (int x = 0; x < tw; x++) {
                                                UINT sx = (UINT)(sx0 + ((long long)x * sw) / tw); if (sx >= w) sx = w - 1;
                                                int Y = (int)yr[sx] - 16; if (Y < 0) Y = 0;
                                                int U = (int)uvr[sx & ~1u] - 128, V = (int)uvr[(sx & ~1u) + 1] - 128;
                                                int C = Y * 298;
                                                int r = (C + 459 * V + 128) >> 8, g = (C - 55 * U - 136 * V + 128) >> 8, b = (C + 541 * U + 128) >> 8;
                                                dr[x*4] = (BYTE)(b<0?0:(b>255?255:b)); dr[x*4+1] = (BYTE)(g<0?0:(g>255?255:g));
                                                dr[x*4+2] = (BYTE)(r<0?0:(r>255?255:r)); dr[x*4+3] = 255;
                                            }
                                        }
                                        got++; last_ts = ts;
                                        buf->Unlock();
                                    }
                                    buf->Release();
                                }
                            }
                            s->Release();
                        }
                    }
                }
                req->Release();
            }
            reader->Release();
        }
        attrs->Release();
    }
    return got;
}

int purr_host_remove_media(const wchar_t *path) {
    if (!path || !path[0]) return -1;
    sync_state_from_host(true);
    if (_wcsicmp(path, g_active_media) == 0) {
        pipe_call("pause");
        Sleep(120);
        pipe_call("reload");
        Sleep(60);
    }
    BOOL ok = DeleteFileW(path);
    /* Also delete companion .pgm depth file if present. */
    wchar_t pgm[MAX_PATH * 4]; wcscpy_s(pgm, path);
    PathRemoveExtensionW(pgm); wcscat_s(pgm, L".pgm");
    if (PathFileExistsW(pgm)) DeleteFileW(pgm);
    return ok ? 0 : -1;
}

HBITMAP purr_host_make_video_thumb(const wchar_t *path) {
    IShellItemImageFactory *fac = nullptr;
    HBITMAP out = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(path, nullptr, IID_IShellItemImageFactory, (void **)&fac)) && fac) {
        SIZE sz = { 480, 300 }; HBITMAP hbmp = nullptr;
        if (SUCCEEDED(fac->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hbmp)) && hbmp) {
            BITMAP bm;
            if (GetObjectW(hbmp, sizeof(bm), &bm) == sizeof(bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                BITMAPINFO bi = {}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = bm.bmWidth; bi.bmiHeader.biHeight = -bm.bmHeight;
                bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
                std::vector<BYTE> px((size_t)bm.bmWidth * bm.bmHeight * 4);
                HDC dc = GetDC(nullptr);
                if (GetDIBits(dc, hbmp, 0, (UINT)bm.bmHeight, px.data(), &bi, DIB_RGB_COLORS) > 0)
                    out = cover_dib(px.data(), (UINT)bm.bmWidth, (UINT)bm.bmHeight, (UINT)bm.bmWidth * 4);
                ReleaseDC(nullptr, dc);
            }
            DeleteObject(hbmp);
        }
        fac->Release();
    }
    if (out) { save_thumb_cache(out, path); return out; }

    /* Fallback: decode single NV12 frame locally inside Studio (MF initialized once in wWinMain). */
    {
        IMFAttributes *attrs = nullptr; IMFSourceReader *reader = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&attrs, 2))) {
            attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            if (SUCCEEDED(MFCreateSourceReaderFromURL(path, attrs, &reader)) && reader) {
                IMFMediaType *req = nullptr;
                if (SUCCEEDED(MFCreateMediaType(&req))) {
                    req->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                    req->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                    if (SUCCEEDED(reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, req))) {
                        IMFMediaType *cur = nullptr; UINT w = 0, h = 0; UINT32 st = 0;
                        if (SUCCEEDED(reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
                            UINT64 sz = 0;
                            if (SUCCEEDED(cur->GetUINT64(MF_MT_FRAME_SIZE, &sz))) { w = (UINT)(sz >> 32); h = (UINT)(sz & 0xffffffffu); }
                            if (FAILED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) st = w;
                            cur->Release();
                        }
                        if (w && h) {
                            UINT stride = (UINT)abs((int)st); if (stride < w) stride = w;
                            for (int t = 0; t < 8 && !out; t++) {
                                DWORD si = 0, fl = 0; LONGLONG ts = 0; IMFSample *s = nullptr;
                                if (FAILED(reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl, &ts, &s))) break;
                                if (fl & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) s->Release(); break; }
                                if (!s) continue;
                                IMFMediaBuffer *buf = nullptr;
                                if (SUCCEEDED(s->ConvertToContiguousBuffer(&buf)) && buf) {
                                    BYTE *d = nullptr; DWORD mx = 0, cl = 0;
                                    if (SUCCEEDED(buf->Lock(&d, &mx, &cl)) && d && (size_t)cl >= (size_t)stride * h + (size_t)stride * (h / 2)) {
                                        std::vector<BYTE> rgb((size_t)480 * 300 * 4);
                                        const BYTE *yp = d, *uvp = d + (size_t)stride * h;
                                        double sc = (double)480 / w; if ((double)300 / h > sc) sc = (double)300 / h;
                                        int sw = (int)(480 / sc), sh = (int)(300 / sc);
                                        if (sw > (int)w) sw = (int)w; if (sh > (int)h) sh = (int)h;
                                        int sx0 = ((int)w - sw) / 2, sy0 = ((int)h - sh) / 2;
                                        for (int y = 0; y < 300; y++) {
                                            UINT sy = (UINT)(sy0 + ((long long)y * sh) / 300); if (sy >= h) sy = h - 1;
                                            const BYTE *yr = yp + (size_t)sy * stride, *uvr = uvp + (size_t)(sy / 2) * stride;
                                            BYTE *dr = rgb.data() + (size_t)y * 480 * 4;
                                            for (int x = 0; x < 480; x++) {
                                                UINT sx = (UINT)(sx0 + ((long long)x * sw) / 480); if (sx >= w) sx = w - 1;
                                                int Y = (int)yr[sx] - 16; if (Y < 0) Y = 0;
                                                int U = (int)uvr[sx & ~1u] - 128, V = (int)uvr[(sx & ~1u) + 1] - 128;
                                                int C = Y * 298;
                                                int r = (C + 459 * V + 128) >> 8, g = (C - 55 * U - 136 * V + 128) >> 8, b = (C + 541 * U + 128) >> 8;
                                                dr[x*4] = (BYTE)(b<0?0:(b>255?255:b)); dr[x*4+1] = (BYTE)(g<0?0:(g>255?255:g));
                                                dr[x*4+2] = (BYTE)(r<0?0:(r>255?255:r)); dr[x*4+3] = 255;
                                            }
                                        }
                                        out = cover_dib(rgb.data(), 480, 300, 480 * 4);
                                        buf->Unlock();
                                    }
                                    buf->Release();
                                }
                                s->Release();
                            }
                        }
                    }
                    req->Release();
                }
                reader->Release();
            }
            attrs->Release();
        }
    }
    if (out) save_thumb_cache(out, path);
    return out;
}

} // extern "C"

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    HANDLE mtx = CreateMutexW(nullptr, TRUE, L"Local\\PurrallaxStudioD2D");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND ex = FindWindowW(L"PurrallaxStudioD2D", nullptr);
        if (ex) { ShowWindow(ex, SW_RESTORE); SetForegroundWindow(ex); }
        CloseHandle(mtx);
        return 0;
    }

    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);

    GetModuleFileNameW(nullptr, g_exe_dir, ARRAYSIZE(g_exe_dir));
    PathRemoveFileSpecW(g_exe_dir);
    wchar_t appdata[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, appdata))) {
        _snwprintf_s(g_cfg_path, ARRAYSIZE(g_cfg_path), _TRUNCATE, L"%s\\Purrallax\\purrallax.cfg", appdata);
    }

    ensure_host_running();
    sync_state_from_host(true);

    studio_d2d_register(inst);
    studio_d2d_show(1);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_shm) UnmapViewOfFile(g_shm);
    if (g_shm_h) CloseHandle(g_shm_h);
    MFShutdown();
    CoUninitialize();
    if (mtx) { ReleaseMutex(mtx); CloseHandle(mtx); }
    return 0;
}
#endif
