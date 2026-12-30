// Purrallax Windows WorkerW live wallpaper host (Win32 + D3D11 + Media Foundation).
// Build on Windows x64:
//   blood build purrallax_core_abi --release --target windows-x64 --emit cdylib --emit-header include\purrallax_core.h -o purrallax_core.dll
//   cl /O2 /W3 windows\purrallax_win.c purrallax_core.lib d3d11.lib dxgi.lib mfplat.lib mfreadwrite.lib mfuuid.lib ole32.lib shell32.lib user32.lib /Fe:purrallax-win.exe

#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "../include/purrallax_core.h"

static volatile LONG g_stop = 0;
static ID3D11Device *g_dev = NULL;
static ID3D11DeviceContext *g_ctx = NULL;
static IDXGISwapChain *g_swap = NULL;
static ID3D11Texture2D *g_back = NULL;
static ID3D11Texture2D *g_upload = NULL;
static UINT g_vid_w = 0;
static UINT g_vid_h = 0;
static UINT g_win_w = 0;
static UINT g_win_h = 0;

static BOOL CALLBACK enum_workerw_cb(HWND hwnd, LPARAM lparam) {
    HWND shell = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
    if (shell != NULL) {
        HWND *out = (HWND *)lparam;
        *out = FindWindowExW(NULL, hwnd, L"WorkerW", NULL);
    }
    return TRUE;
}

static HWND find_desktop_host(void) {
    HWND progman = FindWindowW(L"Progman", NULL);
    if (!progman) return NULL;
    DWORD_PTR result = 0;
    SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 1000, &result);
    HWND workerw = NULL;
    EnumWindows(enum_workerw_cb, (LPARAM)&workerw);
    return workerw ? workerw : progman;
}

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        InterlockedExchange(&g_stop, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int is_fullscreen_active(void) {
    QUERY_USER_NOTIFICATION_STATE st = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&st))) {
        if (st == QUNS_RUNNING_D3D_FULL_SCREEN || st == QUNS_BUSY || st == QUNS_PRESENTATION_MODE) {
            return 1;
        }
    }
    return 0;
}

static void release_d3d(void) {
    if (g_upload) { ID3D11Texture2D_Release(g_upload); g_upload = NULL; }
    if (g_back) { ID3D11Texture2D_Release(g_back); g_back = NULL; }
    if (g_swap) { IDXGISwapChain_Release(g_swap); g_swap = NULL; }
    if (g_ctx) { ID3D11DeviceContext_Release(g_ctx); g_ctx = NULL; }
    if (g_dev) { ID3D11Device_Release(g_dev); g_dev = NULL; }
}

static int init_d3d(HWND hwnd, UINT win_w, UINT win_h) {
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = win_w;
    sd.BufferDesc.Height = win_h;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    D3D_FEATURE_LEVEL out_level;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
        levels, 2, D3D11_SDK_VERSION,
        &sd, &g_swap, &g_dev, &out_level, &g_ctx
    );
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            NULL, D3D_DRIVER_TYPE_WARP, NULL, 0,
            levels, 2, D3D11_SDK_VERSION,
            &sd, &g_swap, &g_dev, &out_level, &g_ctx
        );
    }
    if (FAILED(hr)) return -1;

    hr = IDXGISwapChain_GetBuffer(g_swap, 0, &IID_ID3D11Texture2D, (void **)&g_back);
    if (FAILED(hr)) {
        release_d3d();
        return -2;
    }
    g_win_w = win_w;
    g_win_h = win_h;
    return 0;
}

static int ensure_upload_tex(UINT w, UINT h) {
    if (g_upload && g_vid_w == w && g_vid_h == h) return 0;
    if (g_upload) { ID3D11Texture2D_Release(g_upload); g_upload = NULL; }
    D3D11_TEXTURE2D_DESC td;
    ZeroMemory(&td, sizeof(td));
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_upload))) return -1;
    g_vid_w = w;
    g_vid_h = h;
    return 0;
}

static void present_rgb32_frame(const BYTE *pixels, UINT w, UINT h, UINT stride) {
    if (!g_ctx || !g_back || !g_swap || w == 0 || h == 0) return;
    if (ensure_upload_tex(w, h) != 0) return;

    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)g_upload, 0, NULL, pixels, stride, 0);
    if (w == g_win_w && h == g_win_h) {
        ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_back, (ID3D11Resource *)g_upload);
    } else {
        D3D11_BOX box;
        box.left = 0;
        box.top = 0;
        box.front = 0;
        box.right = (w < g_win_w) ? w : g_win_w;
        box.bottom = (h < g_win_h) ? h : g_win_h;
        box.back = 1;
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_back, 0, 0, 0, 0, (ID3D11Resource *)g_upload, 0, &box);
    }
    IDXGISwapChain_Present(g_swap, 1, 0);
}

static IMFSourceReader *open_video_reader(const wchar_t *path, UINT *out_w, UINT *out_h, double *out_fps) {
    IMFAttributes *attrs = NULL;
    IMFSourceReader *reader = NULL;
    IMFMediaType *req = NULL;
    IMFMediaType *cur = NULL;
    UINT32 w = 0, h = 0, num = 0, den = 0;

    if (FAILED(MFCreateAttributes(&attrs, 2))) return NULL;
    IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);

    if (FAILED(MFCreateSourceReaderFromURL(path, attrs, &reader))) {
        IMFAttributes_Release(attrs);
        return NULL;
    }
    IMFAttributes_Release(attrs);

    if (FAILED(MFCreateMediaType(&req))) {
        IMFSourceReader_Release(reader);
        return NULL;
    }
    IMFMediaType_SetGUID(req, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    IMFMediaType_SetGUID(req, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    if (FAILED(IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, req))) {
        IMFMediaType_Release(req);
        IMFSourceReader_Release(reader);
        return NULL;
    }
    IMFMediaType_Release(req);

    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur))) {
        UINT64 sz = 0, fr = 0;
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur, &MF_MT_FRAME_SIZE, &sz))) {
            w = (UINT32)(sz >> 32);
            h = (UINT32)(sz & 0xffffffffu);
        }
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur, &MF_MT_FRAME_RATE, &fr))) {
            num = (UINT32)(fr >> 32);
            den = (UINT32)(fr & 0xffffffffu);
        }
        IMFMediaType_Release(cur);
    }
    *out_w = (UINT)w;
    *out_h = (UINT)h;
    *out_fps = (den > 0 && num > 0) ? ((double)num / (double)den) : 30.0;
    return reader;
}

static BOOL WINAPI ctrl_handler(DWORD ctrl) {
    (void)ctrl;
    InterlockedExchange(&g_stop, 1);
    return TRUE;
}

int wmain(int argc, wchar_t **argv) {
    SetConsoleCtrlHandler(ctrl_handler, TRUE);
    blood_thread_enter();

    purrallax_core_abi_PurrEngineC st = {0};
    purr_core_engine_init(&st);

    HWND workerw = find_desktop_host();
    if (argc < 2) {
        printf("purrallax-win: host=%p worker=%d\n", workerw, st.worker);
        printf("usage: purrallax-win.exe <video.mp4> [max_fps]\n");
        blood_thread_leave();
        return workerw ? 0 : 1;
    }

    int cap_fps = (argc >= 3) ? _wtoi(argv[2]) : 60;
    if (cap_fps < 1 || cap_fps > 240) cap_fps = 60;

    if (!workerw) {
        fprintf(stderr, "purrallax-win: WorkerW desktop host unavailable\n");
        blood_thread_leave();
        return 2;
    }

    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) {
        blood_thread_leave();
        return 3;
    }
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
        CoUninitialize();
        blood_thread_leave();
        return 4;
    }

    int mon_w = GetSystemMetrics(SM_CXSCREEN);
    int mon_h = GetSystemMetrics(SM_CYSCREEN);
    if (mon_w <= 0) mon_w = 1920;
    if (mon_h <= 0) mon_h = 1080;

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = host_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"PurrallaxWinHost";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
        wc.lpszClassName,
        L"Purrallax",
        WS_CHILD | WS_VISIBLE,
        0, 0, mon_w, mon_h,
        workerw, NULL, wc.hInstance, NULL
    );
    if (!hwnd || init_d3d(hwnd, (UINT)mon_w, (UINT)mon_h) != 0) {
        if (hwnd) DestroyWindow(hwnd);
        MFShutdown();
        CoUninitialize();
        blood_thread_leave();
        return 5;
    }

    UINT vw = 0, vh = 0;
    double src_fps = 30.0;
    IMFSourceReader *reader = open_video_reader(argv[1], &vw, &vh, &src_fps);
    if (!reader || vw == 0 || vh == 0) {
        fprintf(stderr, "purrallax-win: failed to open video\n");
        if (reader) IMFSourceReader_Release(reader);
        release_d3d();
        DestroyWindow(hwnd);
        MFShutdown();
        CoUninitialize();
        blood_thread_leave();
        return 6;
    }

    double eff_fps = (src_fps < (double)cap_fps) ? src_fps : (double)cap_fps;
    if (eff_fps < 1.0) eff_fps = 1.0;
    DWORD frame_ms = (DWORD)(1000.0 / eff_fps);
    if (frame_ms == 0) frame_ms = 1;

    MSG msg;
    int was_fs = 0;
    while (!InterlockedCompareExchange(&g_stop, 0, 0)) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) InterlockedExchange(&g_stop, 1);
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (InterlockedCompareExchange(&g_stop, 0, 0)) break;

        int fs = is_fullscreen_active();
        if (fs != was_fs) {
            purr_core_engine_step(&st, 3 /* fullscreen */, (uint64_t)fs);
            was_fs = fs;
        }
        if (fs) {
            Sleep(250);
            continue;
        }

        DWORD stream_idx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(
            reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
            0, &stream_idx, &flags, &ts, &sample
        );
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            PROPVARIANT pos;
            PropVariantInit(&pos);
            pos.vt = VT_I8;
            pos.hVal.QuadPart = 0;
            IMFSourceReader_SetCurrentPosition(reader, &GUID_NULL, &pos);
            PropVariantClear(&pos);
            if (sample) IMFSample_Release(sample);
            continue;
        }

        if (sample) {
            IMFMediaBuffer *buf = NULL;
            if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf)) && buf) {
                BYTE *data = NULL;
                DWORD max_len = 0, cur_len = 0;
                if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &data, &max_len, &cur_len)) && data && cur_len >= (DWORD)(vw * vh * 4)) {
                    present_rgb32_frame(data, vw, vh, vw * 4);
                    IMFMediaBuffer_Unlock(buf);
                }
                IMFMediaBuffer_Release(buf);
            }
            IMFSample_Release(sample);
        }
        Sleep(frame_ms);
    }

    IMFSourceReader_Release(reader);
    release_d3d();
    DestroyWindow(hwnd);
    MFShutdown();
    CoUninitialize();
    blood_thread_leave();
    return 0;
}
#endif
