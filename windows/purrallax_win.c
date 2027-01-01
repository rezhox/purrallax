// Purrallax Windows ultra-light headless wallpaper host (purrallax-win.exe).
// - Zero UI libraries (no D2D, no DirectWrite, no GDI UI, no HTTP, no d3dcompiler)
// - Precompiled HLSL bytecode (vs_bc.h, ps_rgb_bc.h, ps_nv12_bc.h)
// - Pure Blood core state machine (purrallax_core.dll)
// - Win11 24H2/25H2 raised-desktop Progman hosting + Win10 WorkerW fallback
// - Native NV12 zero-copy hardware decode + DXGI_SWAP_EFFECT_FLIP_DISCARD
// - Named-pipe IPC (\\.\pipe\purrallax-win) + optional shared-memory preview
//   for the standalone purrallax-studio.exe process (exits to 0 MB when closed).

#ifdef _WIN32
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <wtsapi32.h>
#include <d3d10_1.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_3.h>
#include <codecapi.h>
#include <strmif.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "../include/purrallax_core.h"
#include "ipc_proto.h"

extern void purr_win_widgets_start(void);
extern void purr_win_widgets_reload(void);
extern void purr_win_widgets_set_edit(int edit_mode);
extern void purr_win_widgets_stop(void);
extern int purr_win_set_lockscreen_wp(const wchar_t *img_path);
#include "vs_bc.h"
#include "ps_rgb_bc.h"
#include "ps_nv12_bc.h"

#define PURR_MAX_MONITORS 16
#define PURR_TRAY_MSG (WM_USER + 1)
#define PURR_TRAY_ID 1
#define PURR_MENU_STUDIO 100
#define PURR_MENU_PAUSE  101
#define PURR_MENU_EDIT   102
#define PURR_MENU_QUIT   103
#define PURR_TIMER_BAR   77
#define PURR_TIMER_BAR2  78

extern int purr_win_widgets_get_edit(void);
#define PURR_CFG_SECTION L"Purrallax"
#define WM_PURR_IPC_ACTION (WM_APP + 2)

enum {
    PURR_CMD_STUDIO = 1,
    PURR_CMD_SELECT,
    PURR_CMD_PAUSE,
    PURR_CMD_RESUME,
    PURR_CMD_TOGGLE,
    PURR_CMD_RELOAD,
    PURR_CMD_QUIT
};

typedef struct { float x, y, u, v; } PurrVertex;

typedef struct {
    int active;
    wchar_t path[MAX_PATH * 4];
    wchar_t active_path[MAX_PATH * 4];
    int is_image;
    int has_frame;

    ID3D11Texture2D *upload;
    ID3D11ShaderResourceView *srv;
    ID3D11ShaderResourceView *srv_y;
    ID3D11ShaderResourceView *srv_uv;
    ID3D11Texture2D *direct_tex;
    ID3D11ShaderResourceView *direct_y;
    ID3D11ShaderResourceView *direct_uv;
    UINT direct_sub;
    DXGI_FORMAT tex_fmt;
    UINT tex_w, tex_h;
    int is_nv12;

    IMFSourceReader *reader;
    UINT vid_w, vid_h;
    LONG stride;
    int flip_v;
    double src_fps;
    LONGLONG resume_ts;
    LONGLONG skip_until_ts;
    int skip_count;
    ULONGLONG hold_start_ms;
    int reader_suspended;

    double qpc_start;
    double base_ts;
    double last_present;
    int was_hold;
    int ref_count;
} PurrSource;

typedef struct {
    HWND hwnd;
    IDXGISwapChain *swap;
    ID3D11RenderTargetView *rtv;
    RECT rc_screen;
    RECT rc_work;
    int covered;
    int fullscreen;
    int is_primary;
    int shown;
    int mon_idx;
    int source_idx;        /* index into g_sources[], or -1 if static-native/empty */
    int is_static_native;  /* 1 if showing native Windows IDesktopWallpaper on this monitor */
    wchar_t assigned_path[MAX_PATH * 4];
} PurrSurface;

static HINSTANCE g_inst = NULL;
static HWND g_ctrl = NULL;
static HWND g_desktop = NULL;
static HWND g_defview = NULL;
static int g_raised_desktop = 0;
static PurrSurface g_mons[PURR_MAX_MONITORS];
static PurrSource g_sources[PURR_MAX_MONITORS];
static int g_mon_count = 0;
static int g_enum_mon_idx = 0;

static ID3D11Device *g_dev = NULL;
static ID3D11DeviceContext *g_ctx = NULL;
static int g_d3d_sleeping = 0;

/* Tiny preview target + named shared memory (active ONLY when Studio asks). */
static ID3D11Texture2D *g_prev_tex = NULL;
static ID3D11RenderTargetView *g_prev_rtv = NULL;
static ID3D11Texture2D *g_prev_stage = NULL;
static HANDLE g_shm_handle = NULL;
static PurrPreviewShm *g_shm = NULL;
static volatile LONG g_preview_active = 0;
static ULONGLONG g_last_prev_ms = 0;

static ID3D11VertexShader *g_vs = NULL;
static ID3D11PixelShader *g_ps = NULL;
static ID3D11PixelShader *g_ps_nv12 = NULL;
static ID3D11Buffer *g_vb = NULL;
static ID3D11InputLayout *g_layout = NULL;
static ID3D11Buffer *g_cb = NULL;
static ID3D11SamplerState *g_samp_clamp = NULL;
static ID3D11SamplerState *g_samp_border = NULL;

static IMFDXGIDeviceManager *g_mf_dxgi = NULL;
static UINT g_mf_reset_token = 0;

static wchar_t g_video[MAX_PATH * 4] = {0};
static wchar_t g_mon_assignments[PURR_MAX_MONITORS][MAX_PATH * 4];
static wchar_t g_cfg_path[MAX_PATH] = {0};
static wchar_t g_exe_dir[MAX_PATH] = {0};
static wchar_t g_icon_path[MAX_PATH] = {0};
static wchar_t g_library[MAX_PATH * 4] = {0};
static wchar_t g_orig_wallpaper[MAX_PATH * 4] = {0};
static NOTIFYICONDATAW g_nid;
static UINT g_tray_recreate_msg = 0;
static UINT WM_PURR_CMD = 0;
static int g_tray_added = 0;
static int g_console = 0;
static volatile LONG g_paused = 0;
static volatile LONG g_stop = 0;
static volatile LONG g_reattach = 0;
static int g_rebuilding = 0;
static int g_tray_only = 0;
static int g_cap_fps = 0; /* 0 = uncapped native FPS */
static int g_mode = 0;            /* 0 cover, 1 contain, 2 center */
static int g_display_idx = -1;
static int g_arrangement_idx = 0; /* 0 per display, 1 span, 2 duplicate */
static int g_pause_fullscreen = 1;
static int g_pause_battery = 1;
static int g_pause_locked = 0;
static int g_pause_covered = 1;
static int g_static_fallback = 1;
static int g_downscale_1080p = 0;
static int g_translucent_bars = 0;
static int g_dynamic_blur = 0;
static int g_last_bar_mode = 0;
static int g_depth_pct = 45;
static volatile LONG g_ds_busy = 0;
static volatile LONG g_ds_ready = 0;
static wchar_t g_ds_ready_src[MAX_PATH * 4] = {0};
static wchar_t g_ds_ready_out[MAX_PATH * 4] = {0};
static int g_speed_pct = 30;
static int g_locked = 0;
static HANDLE g_mutex = NULL;
static HANDLE g_ipc_thread = NULL;
static HANDLE g_ipc_stop_evt = NULL;
static CRITICAL_SECTION g_cmd_lock;
static unsigned long g_present_calls = 0;
static purrallax_core_abi_PurrEngineC g_core = {0};

static double g_qpc_freq = 0.0;
static void reset_source_pacing(PurrSource *src) {
    if (!src) return;
    LARGE_INTEGER qpc; QueryPerformanceCounter(&qpc);
    src->qpc_start = (double)qpc.QuadPart;
    src->base_ts = -1.0;
    src->last_present = -1.0;
}

/* Pending IPC apply command (marshalled safely onto main thread). */
static wchar_t g_pending_apply[MAX_PATH * 4] = {0};
static int g_pending_apply_mon = -1; /* -1 = all displays, >=0 = specific display */
static volatile LONG g_pending_apply_flag = 0;
static volatile LONG g_pending_reload = 0;
static volatile LONG g_pending_fit = 0;

/* ------------------------------------------------------------------ logging */
static void purr_log(const wchar_t *fmt, ...) {
    if (!g_console) return;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h == INVALID_HANDLE_VALUE || !h) return;
    wchar_t buf[1024];
    va_list ap; va_start(ap, fmt);
    int n = _vsnwprintf_s(buf, ARRAYSIZE(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    char utf8[2048];
    int len = WideCharToMultiByte(CP_UTF8, 0, buf, n, utf8, ARRAYSIZE(utf8), NULL, NULL);
    if (len > 0) { DWORD w = 0; WriteFile(h, utf8, (DWORD)len, &w, NULL); }
}

/* ------------------------------------------------------------------ config */
static void default_library_path(void) {
    wchar_t videos[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_MYVIDEO, NULL, SHGFP_TYPE_CURRENT, videos)) && videos[0])
        _snwprintf_s(g_library, ARRAYSIZE(g_library), _TRUNCATE, L"%s\\Purrallax", videos);
    else
        wcscpy_s(g_library, ARRAYSIZE(g_library), g_exe_dir);
}

static void init_paths(void) {
    DWORD n = GetModuleFileNameW(NULL, g_exe_dir, ARRAYSIZE(g_exe_dir));
    if (n > 0 && n < ARRAYSIZE(g_exe_dir)) {
        PathRemoveFileSpecW(g_exe_dir);
        _snwprintf_s(g_icon_path, ARRAYSIZE(g_icon_path), _TRUNCATE, L"%s\\icon.ico", g_exe_dir);
    }
    wchar_t appdata[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, SHGFP_TYPE_CURRENT, appdata))) {
        _snwprintf_s(g_cfg_path, ARRAYSIZE(g_cfg_path), _TRUNCATE, L"%s\\Purrallax", appdata);
        CreateDirectoryW(g_cfg_path, NULL);
        wcscat_s(g_cfg_path, ARRAYSIZE(g_cfg_path), L"\\purrallax.cfg");
    } else {
        _snwprintf_s(g_cfg_path, ARRAYSIZE(g_cfg_path), _TRUNCATE, L"%s\\purrallax.cfg", g_exe_dir);
    }
    default_library_path();
}

static void load_config(void) {
    GetPrivateProfileStringW(PURR_CFG_SECTION, L"video", L"", g_video, ARRAYSIZE(g_video), g_cfg_path);
    GetPrivateProfileStringW(PURR_CFG_SECTION, L"library", g_library, g_library, ARRAYSIZE(g_library), g_cfg_path);
    GetPrivateProfileStringW(PURR_CFG_SECTION, L"orig_wallpaper", L"", g_orig_wallpaper, ARRAYSIZE(g_orig_wallpaper), g_cfg_path);
    g_cap_fps = GetPrivateProfileIntW(PURR_CFG_SECTION, L"fps", 0, g_cfg_path);
    if (g_cap_fps < 0 || g_cap_fps > 240) g_cap_fps = 0;
    g_mode = GetPrivateProfileIntW(PURR_CFG_SECTION, L"mode", 0, g_cfg_path);
    if (g_mode < 0 || g_mode > 2) g_mode = 0;
    g_display_idx = GetPrivateProfileIntW(PURR_CFG_SECTION, L"display_idx", -1, g_cfg_path);
    if (g_display_idx < -1 || g_display_idx >= PURR_MAX_MONITORS) g_display_idx = -1;
    g_arrangement_idx = GetPrivateProfileIntW(PURR_CFG_SECTION, L"arrangement", 0, g_cfg_path);
    if (g_arrangement_idx < 0 || g_arrangement_idx > 2) g_arrangement_idx = 0;
    g_paused = GetPrivateProfileIntW(PURR_CFG_SECTION, L"paused", 0, g_cfg_path) ? 1 : 0;
    g_pause_fullscreen = GetPrivateProfileIntW(PURR_CFG_SECTION, L"pause_fullscreen", 1, g_cfg_path) ? 1 : 0;
    g_pause_battery = GetPrivateProfileIntW(PURR_CFG_SECTION, L"pause_battery", 1, g_cfg_path) ? 1 : 0;
    g_pause_locked = GetPrivateProfileIntW(PURR_CFG_SECTION, L"pause_locked", 0, g_cfg_path) ? 1 : 0;
    g_pause_covered = GetPrivateProfileIntW(PURR_CFG_SECTION, L"pause_covered", 1, g_cfg_path) ? 1 : 0;
    g_static_fallback = GetPrivateProfileIntW(PURR_CFG_SECTION, L"static_fallback", 1, g_cfg_path) ? 1 : 0;
    g_downscale_1080p = GetPrivateProfileIntW(PURR_CFG_SECTION, L"downscale_1080p", 0, g_cfg_path) ? 1 : 0;
    g_translucent_bars = GetPrivateProfileIntW(PURR_CFG_SECTION, L"translucent_bars", 0, g_cfg_path) ? 1 : 0;
    g_dynamic_blur = GetPrivateProfileIntW(PURR_CFG_SECTION, L"dynamic_blur", 0, g_cfg_path) ? 1 : 0;
    g_depth_pct = GetPrivateProfileIntW(PURR_CFG_SECTION, L"depth", 45, g_cfg_path);
    g_speed_pct = GetPrivateProfileIntW(PURR_CFG_SECTION, L"speed", 30, g_cfg_path);
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        wchar_t key[32];
        _snwprintf_s(key, ARRAYSIZE(key), _TRUNCATE, L"Display %d", i + 1);
        g_mon_assignments[i][0] = L'\0';
        GetPrivateProfileStringW(L"DisplayAssignments", key, L"", g_mon_assignments[i], ARRAYSIZE(g_mon_assignments[i]), g_cfg_path);
    }
}

static void save_int(const wchar_t *key, int v) {
    wchar_t num[16]; _snwprintf_s(num, ARRAYSIZE(num), _TRUNCATE, L"%d", v);
    WritePrivateProfileStringW(PURR_CFG_SECTION, key, num, g_cfg_path);
}

static void save_mon_assignments(void) {
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        wchar_t key[32];
        _snwprintf_s(key, ARRAYSIZE(key), _TRUNCATE, L"Display %d", i + 1);
        WritePrivateProfileStringW(L"DisplayAssignments", key,
                                   g_mon_assignments[i][0] ? g_mon_assignments[i] : NULL, g_cfg_path);
    }
}

static void save_config(void) {
    WritePrivateProfileStringW(PURR_CFG_SECTION, L"video", g_video, g_cfg_path);
    WritePrivateProfileStringW(PURR_CFG_SECTION, L"library", g_library, g_cfg_path);
    if (g_orig_wallpaper[0]) WritePrivateProfileStringW(PURR_CFG_SECTION, L"orig_wallpaper", g_orig_wallpaper, g_cfg_path);
    save_int(L"fps", g_cap_fps);
    save_int(L"mode", g_mode);
    save_int(L"display_idx", g_display_idx);
    save_int(L"arrangement", g_arrangement_idx);
    save_int(L"paused", g_paused ? 1 : 0);
    save_int(L"pause_fullscreen", g_pause_fullscreen);
    save_int(L"pause_covered", g_pause_covered);
    save_int(L"pause_battery", g_pause_battery);
    save_int(L"pause_locked", g_pause_locked);
    save_int(L"static_fallback", g_static_fallback);
    save_int(L"downscale_1080p", g_downscale_1080p);
    save_int(L"translucent_bars", g_translucent_bars);
    save_int(L"dynamic_blur", g_dynamic_blur);
    save_int(L"depth", g_depth_pct);
    save_int(L"speed", g_speed_pct);
    save_mon_assignments();
}

static int get_auto_fps(void) {
    DEVMODEW dm; ZeroMemory(&dm, sizeof(dm)); dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm) &&
        dm.dmDisplayFrequency >= 24 && dm.dmDisplayFrequency <= 240)
        return (int)dm.dmDisplayFrequency;
    return 60;
}

static int is_autostart_enabled(void) {
    HKEY key = NULL; int on = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        wchar_t val[MAX_PATH * 4]; DWORD sz = sizeof(val), type = 0;
        if (RegQueryValueExW(key, L"Purrallax", NULL, &type, (BYTE *)val, &sz) == ERROR_SUCCESS && type == REG_SZ) on = 1;
        RegCloseKey(key);
    }
    if (on && RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        BYTE st[16] = {0}; DWORD sz = sizeof(st), type = 0;
        if (RegQueryValueExW(key, L"Purrallax", NULL, &type, st, &sz) == ERROR_SUCCESS && sz >= 1 && (st[0] & 0x01))
            on = 0; /* Disabled via Task Manager -> Startup apps */
        RegCloseKey(key);
    }
    return on;
}

static void set_autostart_enabled(int on) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        if (on) {
            wchar_t exe[MAX_PATH], cmd[MAX_PATH + 32];
            GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
            _snwprintf_s(cmd, ARRAYSIZE(cmd), _TRUNCATE, L"\"%s\" --tray-only", exe);
            RegSetValueExW(key, L"Purrallax", 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
        } else RegDeleteValueW(key, L"Purrallax");
        RegCloseKey(key);
    }
    if (on && RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        /* Clear any disabled StartupApproved flag so Windows actually runs it on login. */
        RegDeleteValueW(key, L"Purrallax");
        RegCloseKey(key);
    }
}

/* ------------------------------------------------------------------ launch Studio */
static void launch_studio(void) {
    HWND existing = FindWindowW(L"PurrallaxStudioD2D", NULL);
    if (existing) {
        ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return;
    }
    wchar_t studio[MAX_PATH];
    _snwprintf_s(studio, ARRAYSIZE(studio), _TRUNCATE, L"%s\\purrallax-studio.exe", g_exe_dir);
    if (!PathFileExistsW(studio)) {
        purr_log(L"purrallax-win: missing %s\n", studio);
        return;
    }
    STARTUPINFOW si = {0}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {0};
    if (CreateProcessW(studio, NULL, NULL, NULL, FALSE, 0, NULL, g_exe_dir, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        purr_log(L"purrallax-win: launched studio\n");
    }
}

/* ------------------------------------------------------------------ tray */
static void update_tray_tip(void) {
    if (!g_tray_added) return;
    const wchar_t *name = g_video[0] ? PathFindFileNameW(g_video) : L"No wallpaper selected";
    _snwprintf_s(g_nid.szTip, ARRAYSIZE(g_nid.szTip), _TRUNCATE,
                 L"Purrallax - %s%s", name, g_paused ? L" (paused)" : L"");
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}
static void add_tray_icon(int balloon) {
    if (g_tray_added || !g_ctrl) return;
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid); g_nid.hWnd = g_ctrl; g_nid.uID = PURR_TRAY_ID;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = PURR_TRAY_MSG;
    g_nid.hIcon = (HICON)LoadImageW(NULL, g_icon_path, IMAGE_ICON, 16, 16, LR_LOADFROMFILE | LR_SHARED);
    if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    update_tray_tip();
    if (balloon) {
        g_nid.uFlags |= NIF_INFO;
        wcscpy_s(g_nid.szInfoTitle, ARRAYSIZE(g_nid.szInfoTitle), L"Purrallax");
        wcscpy_s(g_nid.szInfo, ARRAYSIZE(g_nid.szInfo), L"Click the tray icon to open Wallpaper Studio.");
        g_nid.dwInfoFlags = NIIF_INFO;
    }
    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) {
        g_tray_added = 1; g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        purr_log(L"purrallax-win: tray icon installed\n");
    }
}
static void remove_tray_icon(void) {
    if (!g_tray_added) return;
    g_nid.uFlags = 0; Shell_NotifyIconW(NIM_DELETE, &g_nid); g_tray_added = 0;
}

/* ------------------------------------------------------------------ preview shm */
static void close_preview_shm(void) {
    if (g_shm) { UnmapViewOfFile(g_shm); g_shm = NULL; }
    if (g_shm_handle) { CloseHandle(g_shm_handle); g_shm_handle = NULL; }
}
static int ensure_preview_shm(void) {
    if (g_shm) return 0;
    g_shm_handle = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
                                      (DWORD)sizeof(PurrPreviewShm), PURR_PREVIEW_SHM);
    if (!g_shm_handle) return -1;
    g_shm = (PurrPreviewShm *)MapViewOfFile(g_shm_handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(PurrPreviewShm));
    if (!g_shm) { CloseHandle(g_shm_handle); g_shm_handle = NULL; return -2; }
    ZeroMemory(g_shm, sizeof(PurrPreviewShm));
    return 0;
}

/* ------------------------------------------------------------------ D3D11 */
static void release_preview_rt(void) {
    if (g_prev_stage) { ID3D11Texture2D_Release(g_prev_stage); g_prev_stage = NULL; }
    if (g_prev_rtv) { ID3D11RenderTargetView_Release(g_prev_rtv); g_prev_rtv = NULL; }
    if (g_prev_tex) { ID3D11Texture2D_Release(g_prev_tex); g_prev_tex = NULL; }
    close_preview_shm();
}
static int ensure_preview_rt(void) {
    if (g_prev_tex && g_prev_rtv && g_prev_stage && g_shm) return 0;
    if (!g_dev) return -1;
    if (ensure_preview_shm() != 0) return -1;
    if (!g_prev_tex) {
        D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
        td.Width = PURR_PREV_W; td.Height = PURR_PREV_H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_prev_tex))) return -1;
        if (FAILED(ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)g_prev_tex, NULL, &g_prev_rtv))) { release_preview_rt(); return -2; }
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &g_prev_stage))) { release_preview_rt(); return -3; }
    }
    return 0;
}

static void release_source_direct_srv(PurrSource *src) {
    if (!src) return;
    if (src->direct_uv) { ID3D11ShaderResourceView_Release(src->direct_uv); src->direct_uv = NULL; }
    if (src->direct_y) { ID3D11ShaderResourceView_Release(src->direct_y); src->direct_y = NULL; }
    if (src->direct_tex) { ID3D11Texture2D_Release(src->direct_tex); src->direct_tex = NULL; }
    src->direct_sub = 0;
}

static void release_source_tex(PurrSource *src) {
    if (!src) return;
    release_source_direct_srv(src);
    if (src->srv_uv) { ID3D11ShaderResourceView_Release(src->srv_uv); src->srv_uv = NULL; }
    if (src->srv_y) { ID3D11ShaderResourceView_Release(src->srv_y); src->srv_y = NULL; }
    if (src->srv) { ID3D11ShaderResourceView_Release(src->srv); src->srv = NULL; }
    if (src->upload) { ID3D11Texture2D_Release(src->upload); src->upload = NULL; }
    src->tex_fmt = DXGI_FORMAT_UNKNOWN; src->tex_w = src->tex_h = 0; src->is_nv12 = 0; src->has_frame = 0;
}
static void release_all_sources_d3d(void) {
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        release_source_tex(&g_sources[i]);
    }
}
static void release_surface(PurrSurface *s) {
    if (s->rtv) { ID3D11RenderTargetView_Release(s->rtv); s->rtv = NULL; }
    if (s->swap) { IDXGISwapChain_Release(s->swap); s->swap = NULL; }
    if (s->hwnd) { DestroyWindow(s->hwnd); s->hwnd = NULL; }
    s->shown = 0;
}
static void destroy_monitors(void) {
    for (int i = 0; i < g_mon_count; i++) release_surface(&g_mons[i]);
    g_mon_count = 0; g_desktop = NULL;
}
static void release_mf_dxgi(void) {
    if (g_mf_dxgi) { IMFDXGIDeviceManager_Release(g_mf_dxgi); g_mf_dxgi = NULL; }
}
static void release_d3d(void) {
    /* CRITICAL: guard destroy_monitors() with g_rebuilding so WM_DESTROY never
     * schedules a spurious g_reattach storm! */
    int prev_reb = g_rebuilding;
    g_rebuilding = 1;
    destroy_monitors();
    g_rebuilding = prev_reb;
    release_preview_rt();
    release_all_sources_d3d();
    release_mf_dxgi();
    if (g_samp_clamp) { ID3D11SamplerState_Release(g_samp_clamp); g_samp_clamp = NULL; }
    if (g_samp_border) { ID3D11SamplerState_Release(g_samp_border); g_samp_border = NULL; }
    if (g_cb) { ID3D11Buffer_Release(g_cb); g_cb = NULL; }
    if (g_layout) { ID3D11InputLayout_Release(g_layout); g_layout = NULL; }
    if (g_vb) { ID3D11Buffer_Release(g_vb); g_vb = NULL; }
    if (g_vs) { ID3D11VertexShader_Release(g_vs); g_vs = NULL; }
    if (g_ps_nv12) { ID3D11PixelShader_Release(g_ps_nv12); g_ps_nv12 = NULL; }
    if (g_ps) { ID3D11PixelShader_Release(g_ps); g_ps = NULL; }
    if (g_ctx) { ID3D11DeviceContext_Release(g_ctx); g_ctx = NULL; }
    if (g_dev) { ID3D11Device_Release(g_dev); g_dev = NULL; }
}

static int init_d3d(void) {
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL out_level;
    UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, levels, 3, D3D11_SDK_VERSION, &g_dev, &out_level, &g_ctx);
    if (FAILED(hr)) hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, levels, 3, D3D11_SDK_VERSION, &g_dev, &out_level, &g_ctx);
    if (FAILED(hr)) hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, levels, 3, D3D11_SDK_VERSION, &g_dev, &out_level, &g_ctx);
    if (FAILED(hr)) return -1;

    /* Limit queued GPU frames to 1 to reduce VRAM/shared RAM and latency. */
    IDXGIDevice1 *dxgi1 = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice1, (void **)&dxgi1)) && dxgi1) {
        IDXGIDevice1_SetMaximumFrameLatency(dxgi1, 1);
        IDXGIDevice1_Release(dxgi1);
    }

    /* Load precompiled HLSL bytecode — d3dcompiler_47.dll is NEVER loaded! */
    if (FAILED(ID3D11Device_CreateVertexShader(g_dev, g_vs_bc, sizeof(g_vs_bc), NULL, &g_vs)) ||
        FAILED(ID3D11Device_CreatePixelShader(g_dev, g_ps_rgb_bc, sizeof(g_ps_rgb_bc), NULL, &g_ps)) ||
        FAILED(ID3D11Device_CreatePixelShader(g_dev, g_ps_nv12_bc, sizeof(g_ps_nv12_bc), NULL, &g_ps_nv12))) {
        release_d3d(); return -2;
    }
    D3D11_INPUT_ELEMENT_DESC elems[2] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    if (FAILED(ID3D11Device_CreateInputLayout(g_dev, elems, 2, g_vs_bc, sizeof(g_vs_bc), &g_layout))) { release_d3d(); return -2; }

    PurrVertex verts[4] = { { -1.f, 1.f, 0.f, 0.f }, { 1.f, 1.f, 1.f, 0.f }, { -1.f, -1.f, 0.f, 1.f }, { 1.f, -1.f, 1.f, 1.f } };
    D3D11_BUFFER_DESC bd; ZeroMemory(&bd, sizeof(bd));
    bd.Usage = D3D11_USAGE_DEFAULT; bd.ByteWidth = sizeof(verts); bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA sd; ZeroMemory(&sd, sizeof(sd)); sd.pSysMem = verts;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, &sd, &g_vb))) { release_d3d(); return -3; }

    ZeroMemory(&bd, sizeof(bd));
    bd.Usage = D3D11_USAGE_DYNAMIC; bd.ByteWidth = 16; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, NULL, &g_cb))) { release_d3d(); return -3; }

    D3D11_SAMPLER_DESC smp; ZeroMemory(&smp, sizeof(smp));
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.MaxAnisotropy = 1; smp.ComparisonFunc = D3D11_COMPARISON_NEVER; smp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(ID3D11Device_CreateSamplerState(g_dev, &smp, &g_samp_clamp))) { release_d3d(); return -4; }
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_BORDER; smp.BorderColor[3] = 1.f;
    if (FAILED(ID3D11Device_CreateSamplerState(g_dev, &smp, &g_samp_border))) { release_d3d(); return -4; }
    g_d3d_sleeping = 0;
    return 0;
}

static int init_mf_dxgi(void) {
    if (g_mf_dxgi) return 0;
    if (!g_dev) return -1;
    if (FAILED(MFCreateDXGIDeviceManager(&g_mf_reset_token, &g_mf_dxgi))) return -1;
    if (FAILED(IMFDXGIDeviceManager_ResetDevice(g_mf_dxgi, (IUnknown *)g_dev, g_mf_reset_token))) {
        release_mf_dxgi(); return -1;
    }
    ID3D10Multithread *mt = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D10Multithread, (void **)&mt)) && mt) {
        ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
        ID3D10Multithread_Release(mt);
    }
    return 0;
}

static int create_swapchain(PurrSurface *s) {
    RECT cr; GetClientRect(s->hwnd, &cr);
    UINT w = (UINT)(cr.right - cr.left), h = (UINT)(cr.bottom - cr.top);
    if (!w || !h) return 0;
    IDXGIFactory *fac = NULL;
    if (FAILED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&fac))) return -1;
    DXGI_SWAP_CHAIN_DESC sd; ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2; sd.BufferDesc.Width = w; sd.BufferDesc.Height = h;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = s->hwnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)g_dev, &sd, &s->swap);
    if (FAILED(hr)) {
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)g_dev, &sd, &s->swap);
    }
    IDXGIFactory_Release(fac);
    if (FAILED(hr)) {
        purr_log(L"purrallax-win: CreateSwapChain failed hr=0x%08lX\n", (unsigned long)hr);
        return -2;
    }
    ID3D11Texture2D *back = NULL;
    hr = IDXGISwapChain_GetBuffer(s->swap, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)back, NULL, &s->rtv);
        ID3D11Texture2D_Release(back);
    }
    if (FAILED(hr)) { IDXGISwapChain_Release(s->swap); s->swap = NULL; return -3; }
    return 0;
}

static int resize_swapchain(PurrSurface *s) {
    RECT cr; GetClientRect(s->hwnd, &cr);
    UINT w = (UINT)(cr.right - cr.left), h = (UINT)(cr.bottom - cr.top);
    if (!w || !h) return 0;
    if (!s->swap) return create_swapchain(s);
    if (s->rtv) { ID3D11RenderTargetView_Release(s->rtv); s->rtv = NULL; }
    if (FAILED(IDXGISwapChain_ResizeBuffers(s->swap, 2, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0))) return -1;
    ID3D11Texture2D *back = NULL;
    HRESULT hr = IDXGISwapChain_GetBuffer(s->swap, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)back, NULL, &s->rtv);
        ID3D11Texture2D_Release(back);
    }
    return SUCCEEDED(hr) ? 0 : -1;
}

static int ensure_source_tex_fmt(PurrSource *src, UINT w, UINT h, DXGI_FORMAT fmt) {
    if (!src) return -1;
    if (fmt == DXGI_FORMAT_NV12) { w &= ~1u; h &= ~1u; }
    if (!w || !h || !g_dev) return -1;
    if (src->upload && src->tex_w == w && src->tex_h == h && src->tex_fmt == fmt) return 0;
    release_source_tex(src);
    D3D11_TEXTURE2D_DESC td; ZeroMemory(&td, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = fmt; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &td, NULL, &src->upload))) return -1;
    if (fmt == DXGI_FORMAT_NV12) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sd; ZeroMemory(&sd, sizeof(sd));
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        sd.Texture2DArray.MipLevels = 1;
        sd.Texture2DArray.FirstArraySlice = 0;
        sd.Texture2DArray.ArraySize = 1;
        sd.Format = DXGI_FORMAT_R8_UNORM;
        HRESULT hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)src->upload, &sd, &src->srv_y);
        if (SUCCEEDED(hr)) {
            sd.Format = DXGI_FORMAT_R8G8_UNORM;
            hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)src->upload, &sd, &src->srv_uv);
        }
        if (FAILED(hr)) { release_source_tex(src); return -2; }
        src->is_nv12 = 1;
    } else {
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)src->upload, NULL, &src->srv))) { release_source_tex(src); return -2; }
        src->is_nv12 = 0;
    }
    src->tex_w = w; src->tex_h = h; src->tex_fmt = fmt;
    return 0;
}

static int bind_source_direct_nv12(PurrSource *src, ID3D11Texture2D *tex, UINT sub, UINT bw, UINT bh) {
    if (!src || !g_dev || !tex) return -1;
    if (src->direct_tex == tex && src->direct_sub == sub && src->direct_y && src->direct_uv) {
        src->tex_w = bw; src->tex_h = bh; src->tex_fmt = DXGI_FORMAT_NV12; src->is_nv12 = 1;
        return 0;
    }
    release_source_direct_srv(src);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd; ZeroMemory(&sd, sizeof(sd));
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    sd.Texture2DArray.MipLevels = 1;
    sd.Texture2DArray.FirstArraySlice = sub;
    sd.Texture2DArray.ArraySize = 1;
    sd.Format = DXGI_FORMAT_R8_UNORM;
    HRESULT hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, &sd, &src->direct_y);
    if (SUCCEEDED(hr)) {
        sd.Format = DXGI_FORMAT_R8G8_UNORM;
        hr = ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)tex, &sd, &src->direct_uv);
    }
    if (FAILED(hr)) { release_source_direct_srv(src); return -2; }
    ID3D11Texture2D_AddRef(tex);
    src->direct_tex = tex; src->direct_sub = sub;
    src->tex_w = bw; src->tex_h = bh; src->tex_fmt = DXGI_FORMAT_NV12; src->is_nv12 = 1;
    return 0;
}

static void draw_quad_to_rtv(PurrSource *src, ID3D11RenderTargetView *rtv, float mw, float mh, int fit,
                             int use_span, RECT span_virt, RECT mon_virt) {
    if (!src || !g_ctx || !rtv || mw <= 0 || mh <= 0) return;
    ID3D11ShaderResourceView *ry = src->direct_y ? src->direct_y : src->srv_y;
    ID3D11ShaderResourceView *ruv = src->direct_uv ? src->direct_uv : src->srv_uv;
    if (src->is_nv12 ? (!ry || !ruv || !g_ps_nv12) : (!src->srv || !g_ps)) return;
    UINT stride = sizeof(PurrVertex), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout);
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &g_vb, &stride, &offset);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(g_ctx, g_vs, NULL, 0);
    if (src->is_nv12) {
        ID3D11ShaderResourceView *srvs[2] = { ry, ruv };
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps_nv12, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 2, srvs);
    } else {
        ID3D11ShaderResourceView *srvs[2] = { src->srv, NULL };
        ID3D11DeviceContext_PSSetShader(g_ctx, g_ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 2, srvs);
    }
    ID3D11SamplerState *samp = (fit == 1 || fit == 2) ? g_samp_border : g_samp_clamp;
    ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &samp);

    float sx = 1.f, sy = 1.f, ox = 0.f, oy = 0.f;
    float tw = (float)(src->vid_w ? src->vid_w : src->tex_w), th = (float)(src->vid_h ? src->vid_h : src->tex_h);
    float vw = use_span ? (float)(span_virt.right - span_virt.left) : mw;
    float vh = use_span ? (float)(span_virt.bottom - span_virt.top) : mh;
    if (tw > 0 && th > 0 && vw > 0 && vh > 0) {
        float var = tw / th, mar = vw / vh;
        if (fit == 0) { if (var > mar) { sx = mar / var; ox = (1.f - sx) * 0.5f; } else { sy = var / mar; oy = (1.f - sy) * 0.5f; } }
        else if (fit == 1) { if (var > mar) { sy = var / mar; oy = (1.f - sy) * 0.5f; } else { sx = mar / var; ox = (1.f - sx) * 0.5f; } }
        else { sx = vw / tw; sy = vh / th; ox = (1.f - sx) * 0.5f; oy = (1.f - sy) * 0.5f; }
    }
    if (src->tex_w > 0 && src->tex_h > 0 && src->vid_w > 0 && src->vid_h > 0 && (src->vid_w < src->tex_w || src->vid_h < src->tex_h)) {
        float cx = (float)src->vid_w / (float)src->tex_w, cy = (float)src->vid_h / (float)src->tex_h;
        sx *= cx; ox *= cx; sy *= cy; oy *= cy;
    }
    if (use_span && vw > 0 && vh > 0) {
        float mx0 = (float)(mon_virt.left - span_virt.left) / vw, my0 = (float)(mon_virt.top - span_virt.top) / vh;
        float mx1 = (float)(mon_virt.right - span_virt.left) / vw, my1 = (float)(mon_virt.bottom - span_virt.top) / vh;
        ox += sx * mx0; oy += sy * my0; sx *= (mx1 - mx0); sy *= (my1 - my0);
    }
    if (src->flip_v) { sy = -sy; oy = 1.f - oy; }
    float params[4] = { sx, sy, ox, oy };
    D3D11_MAPPED_SUBRESOURCE cb;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &cb))) {
        memcpy(cb.pData, params, sizeof(params));
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_cb, 0);
    }
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 0, 1, &g_cb);
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &rtv, NULL);
    D3D11_VIEWPORT vp = { 0.f, 0.f, mw, mh, 0.f, 1.f };
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_Draw(g_ctx, 4, 0);
}

static void update_preview_shm(PurrSource *src) {
    if (!src || !g_preview_active || !src->has_frame || !g_ctx) return;
    ULONGLONG now = GetTickCount64();
    if (now - g_last_prev_ms < 32) return; /* smooth ~30 fps preview */
    g_last_prev_ms = now;
    if (ensure_preview_rt() != 0) return;
    RECT zero = {0};
    draw_quad_to_rtv(src, g_prev_rtv, (float)PURR_PREV_W, (float)PURR_PREV_H, 0, 0, zero, zero);
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)g_prev_stage, (ID3D11Resource *)g_prev_tex);
    D3D11_MAPPED_SUBRESOURCE map;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_prev_stage, 0, D3D11_MAP_READ, 0, &map))) {
        LONG s = g_shm->seq;
        if (s & 1) s++;
        InterlockedExchange(&g_shm->seq, s + 1);
        MemoryBarrier();
        for (int y = 0; y < PURR_PREV_H; y++) {
            memcpy(g_shm->bgra + (size_t)y * PURR_PREV_W * 4,
                   (const uint8_t *)map.pData + (size_t)y * map.RowPitch,
                   (size_t)PURR_PREV_W * 4);
        }
        ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_prev_stage, 0);
        g_shm->w = PURR_PREV_W; g_shm->h = PURR_PREV_H; g_shm->active = 1;
        MemoryBarrier();
        InterlockedExchange(&g_shm->seq, s + 2);
    }
}

static int has_any_d3d_monitor(void) {
    for (int i = 0; i < g_mon_count; i++)
        if (!g_mons[i].is_static_native && g_mons[i].source_idx >= 0) return 1;
    return 0;
}

static int all_d3d_sources_images(void) {
    int saw = 0;
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        if (!g_sources[i].active) continue;
        saw = 1;
        if (!g_sources[i].is_image) return 0;
    }
    return saw;
}

static int any_source_has_frame(void) {
    for (int i = 0; i < PURR_MAX_MONITORS; i++)
        if (g_sources[i].active && g_sources[i].has_frame) return 1;
    return 0;
}

static void get_virt_rect(RECT *out) {
    out->left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    out->top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    out->right = out->left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    out->bottom = out->top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
}

static void present_source(int src_idx) {
    if (!g_ctx || src_idx < 0 || src_idx >= PURR_MAX_MONITORS) return;
    PurrSource *src = &g_sources[src_idx];
    if (!src->active || !src->has_frame) return;
    RECT virt; get_virt_rect(&virt);
    int use_span = (g_arrangement_idx == 1 && g_mon_count > 1 && src->ref_count > 1);
    int did_vsync = 0;
    for (int i = 0; i < g_mon_count; i++) {
        PurrSurface *s = &g_mons[i];
        if (s->is_static_native || s->source_idx != src_idx) continue;
        if (s->shown && !g_preview_active &&
            ((g_pause_covered && s->covered) || (g_pause_fullscreen && s->fullscreen)))
            continue;
        if (!s->rtv || !s->swap || !IsWindow(s->hwnd)) continue;
        RECT cr; GetClientRect(s->hwnd, &cr);
        draw_quad_to_rtv(src, s->rtv, (float)(cr.right - cr.left), (float)(cr.bottom - cr.top),
                         g_mode, use_span, virt, s->rc_screen);
        IDXGISwapChain_Present(s->swap, did_vsync ? 0 : 1, 0);
        did_vsync = 1;
        if (!s->shown) { ShowWindow(s->hwnd, SW_SHOWNA); s->shown = 1; }
        g_present_calls++;
    }
    if (g_preview_active) {
        int pref = (g_display_idx >= 0 && g_display_idx < g_mon_count && g_mons[g_display_idx].source_idx >= 0)
                   ? g_mons[g_display_idx].source_idx : src_idx;
        if (pref == src_idx) update_preview_shm(src);
    } else if (g_prev_tex) {
        release_preview_rt();
    }
}

static void present_current(void) {
    for (int i = 0; i < PURR_MAX_MONITORS; i++)
        if (g_sources[i].active && g_sources[i].has_frame) present_source(i);
}

/* Returns 1 if the frame should be rendered & presented, 0 to skip (keeps 1.0x speed). */
static int pace_source_frame(PurrSource *src, LONGLONG ts, int allow_sleep) {
    LARGE_INTEGER qpc; QueryPerformanceCounter(&qpc);
    double now = ((double)qpc.QuadPart - src->qpc_start) / g_qpc_freq;
    double rel = now;
    if (ts >= 0) {
        double t = (double)ts / 10000000.0;
        if (src->base_ts < 0.0 || t < src->base_ts - 0.5) {
            src->base_ts = t; src->qpc_start = (double)qpc.QuadPart; now = 0.0;
        }
        rel = t - src->base_ts;
    }
    int eff_fps = (g_cap_fps <= 0) ? get_auto_fps() : g_cap_fps;
    double interval = 1.0 / (double)(eff_fps > 0 ? eff_fps : 60);
    if (src->has_frame && src->last_present >= 0.0 && (rel - src->last_present) < interval * 0.92)
        return 0;
    if (allow_sleep && rel > now) {
        double wait = (rel - now) * 1000.0;
        if (wait > 1.0 && wait < 1000.0) Sleep((DWORD)wait);
        QueryPerformanceCounter(&qpc);
        now = ((double)qpc.QuadPart - src->qpc_start) / g_qpc_freq;
    }
    src->last_present = rel > now ? rel : now;
    return 1;
}

/* ------------------------------------------------------------------ MF */
static void trim_ws_proc(void) {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static void cleanup_old_v2_cache(void) {
    wchar_t base[MAX_PATH] = {0}, pat[MAX_PATH + 64];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, ARRAYSIZE(base))) return;
    _snwprintf_s(pat, ARRAYSIZE(pat), _TRUNCATE, L"%s\\Purrallax\\cache\\1080p_v2_*.mp4", base);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            wchar_t full[MAX_PATH + 64];
            _snwprintf_s(full, ARRAYSIZE(full), _TRUNCATE, L"%s\\Purrallax\\cache\\%s", base, fd.cFileName);
            DeleteFileW(full);
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
}

static void suspend_source_decoder(PurrSource *src) {
    if (!src || !src->active || src->is_image) return;
    int did = 0;
    if (src->direct_tex && g_ctx && src->tex_w > 0 && src->tex_h > 0 && src->tex_fmt == DXGI_FORMAT_NV12) {
        /* AddRef direct_tex BEFORE ensure_source_tex_fmt(): when src->upload does not exist yet
         * (zero-copy direct-SRV mode), ensure_source_tex_fmt() calls release_source_tex() which
         * destroys and NULLs src->direct_tex and clears src->has_frame! */
        ID3D11Texture2D *dtex = src->direct_tex;
        UINT dsub = src->direct_sub;
        UINT tw = src->tex_w, th = src->tex_h;
        int had_frame = src->has_frame;
        ID3D11Texture2D_AddRef(dtex);
        if (ensure_source_tex_fmt(src, tw, th, DXGI_FORMAT_NV12) == 0) {
            D3D11_BOX box = { 0, 0, 0, tw, th, 1 };
            ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)src->upload, 0, 0, 0, 0,
                                                      (ID3D11Resource *)dtex, dsub, &box);
            src->has_frame = had_frame;
        }
        ID3D11Texture2D_Release(dtex);
        release_source_direct_srv(src);
        did = 1;
    } else if (src->direct_tex) {
        release_source_direct_srv(src);
        did = 1;
    }
    if (src->reader) { IMFSourceReader_Release(src->reader); src->reader = NULL; src->reader_suspended = 1; did = 1; }
    if (did) {
        purr_log(L"purrallax-win: suspended source decoder %s (ts=%.2fs)\n", src->path, (double)src->resume_ts / 10000000.0);
    }
}

static void suspend_all_decoders_and_trim(void) {
    for (int i = 0; i < PURR_MAX_MONITORS; i++) suspend_source_decoder(&g_sources[i]);
    if (g_mf_dxgi) release_mf_dxgi();
    if (g_prev_tex) release_preview_rt();
    if (g_ctx) { ID3D11DeviceContext_ClearState(g_ctx); ID3D11DeviceContext_Flush(g_ctx); }
    if (g_dev) {
        IDXGIDevice3 *d3 = NULL;
        if (SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice3, (void **)&d3)) && d3) {
            IDXGIDevice3_Trim(d3);
            IDXGIDevice3_Release(d3);
        }
    }
    trim_ws_proc();
}

static void close_source(PurrSource *src) {
    if (!src) return;
    if (src->reader) { IMFSourceReader_Release(src->reader); src->reader = NULL; }
    release_source_tex(src);
    ZeroMemory(src, sizeof(*src));
}

static void close_all_sources(void) {
    for (int i = 0; i < PURR_MAX_MONITORS; i++) close_source(&g_sources[i]);
}

static void query_media_type(IMFSourceReader *reader, UINT *out_w, UINT *out_h, LONG *out_stride, double *out_fps) {
    IMFMediaType *cur = NULL; *out_w = *out_h = 0; *out_stride = 0; *out_fps = 30.0;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
        UINT64 sz = 0, fr = 0; INT32 st = 0;
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur, &MF_MT_FRAME_SIZE, &sz))) {
            *out_w = (UINT32)(sz >> 32); *out_h = (UINT32)(sz & 0xffffffffu);
        }
        MFVideoArea area; ZeroMemory(&area, sizeof(area)); UINT32 bsz = 0;
        if (SUCCEEDED(IMFMediaType_GetBlob(cur, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof(area), &bsz)) &&
            bsz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
            *out_w = (UINT)area.Area.cx; *out_h = (UINT)area.Area.cy;
        }
        if (SUCCEEDED(IMFMediaType_GetUINT64(cur, &MF_MT_FRAME_RATE, &fr))) {
            UINT32 num = (UINT32)(fr >> 32), den = (UINT32)(fr & 0xffffffffu);
            if (den > 0 && num > 0) *out_fps = (double)num / (double)den;
        }
        if (FAILED(IMFMediaType_GetUINT32(cur, &MF_MT_DEFAULT_STRIDE, (UINT32 *)&st))) st = (INT32)(*out_w * 4);
        *out_stride = st;
        IMFMediaType_Release(cur);
    }
}

static IMFSourceReader *open_video_reader(const wchar_t *path, PurrSource *src) {
    static const GUID *rgb_subtypes[] = { &MFVideoFormat_RGB32, &MFVideoFormat_ARGB32 };
    init_mf_dxgi();
    for (int attempt = 0; attempt < 4; attempt++) {
        IMFAttributes *attrs = NULL; IMFSourceReader *reader = NULL;
        if (FAILED(MFCreateAttributes(&attrs, 6))) return NULL;
        if (attempt == 0 && g_mf_dxgi) {
            IMFAttributes_SetUnknown(attrs, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)g_mf_dxgi);
            IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            IMFAttributes_SetUINT32(attrs, &MF_LOW_LATENCY, TRUE);
        } else if (attempt == 1 && g_mf_dxgi) {
            IMFAttributes_SetUnknown(attrs, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)g_mf_dxgi);
            IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
            IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        } else if (attempt == 2) {
            IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
            IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        } else {
            IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
        HRESULT hr = MFCreateSourceReaderFromURL(path, attrs, &reader);
        IMFAttributes_Release(attrs);
        if (FAILED(hr)) continue;

        if (attempt == 0 && g_mf_dxgi) {
            IMFMediaType *req = NULL;
            if (SUCCEEDED(MFCreateMediaType(&req))) {
                IMFMediaType_SetGUID(req, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
                IMFMediaType_SetGUID(req, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
                hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, req);
                IMFMediaType_Release(req);
                if (SUCCEEDED(hr)) {
                    LONG stride = 0; UINT w = 0, h = 0; double fps = 30.0;
                    query_media_type(reader, &w, &h, &stride, &fps);
                    if (w > 0 && h > 0) {
                        src->vid_w = w; src->vid_h = h; src->stride = stride; src->src_fps = fps; src->flip_v = 0;
                        purr_log(L"purrallax-win: decode gpu-nv12 %ux%u fps=%.2f (%s)\n", w, h, fps, path);
                        return reader;
                    }
                }
            }
            IMFSourceReader_Release(reader); continue;
        }
        for (size_t i = 0; i < ARRAYSIZE(rgb_subtypes); i++) {
            IMFMediaType *req = NULL;
            if (FAILED(MFCreateMediaType(&req))) break;
            IMFMediaType_SetGUID(req, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
            IMFMediaType_SetGUID(req, &MF_MT_SUBTYPE, rgb_subtypes[i]);
            hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, req);
            IMFMediaType_Release(req);
            if (SUCCEEDED(hr)) {
                LONG stride = 0; UINT w = 0, h = 0; double fps = 30.0;
                query_media_type(reader, &w, &h, &stride, &fps);
                DXGI_FORMAT fmt = (i == 0 && attempt == 1) ? DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
                if (w > 0 && h > 0 && ensure_source_tex_fmt(src, w, h, fmt) == 0) {
                    src->vid_w = w; src->vid_h = h; src->stride = stride; src->src_fps = fps; src->flip_v = (stride < 0) ? 1 : 0;
                    return reader;
                }
            }
        }
        IMFSourceReader_Release(reader);
    }
    return NULL;
}

/* ------------------------------------------------------------------ images */
static int is_image_ext(const wchar_t *path) {
    static const wchar_t *exts[] = { L".png", L".jpg", L".jpeg", L".bmp", L".webp", L".gif", L".tif", L".tiff" };
    const wchar_t *ext = PathFindExtensionW(path); if (!ext) return 0;
    for (size_t i = 0; i < ARRAYSIZE(exts); i++) if (_wcsicmp(ext, exts[i]) == 0) return 1;
    return 0;
}

static int decode_image_bgra(const wchar_t *path, BYTE **out, UINT *out_w, UINT *out_h) {
    *out = NULL; *out_w = *out_h = 0;
    IWICImagingFactory *fac = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&fac)) || !fac) return -1;
    IWICBitmapDecoder *dec = NULL; IWICBitmapFrameDecode *frame = NULL; IWICFormatConverter *conv = NULL;
    HRESULT hr = IWICImagingFactory_CreateDecoderFromFilename(fac, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec);
    if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(dec, 0, &frame);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateFormatConverter(fac, &conv);
    if (SUCCEEDED(hr)) hr = IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    UINT w = 0, h = 0;
    if (SUCCEEDED(hr)) hr = IWICBitmapSource_GetSize((IWICBitmapSource *)conv, &w, &h);
    BYTE *buf = NULL;
    if (SUCCEEDED(hr) && w > 0 && h > 0) {
        buf = (BYTE *)malloc((size_t)w * h * 4);
        if (!buf) hr = E_OUTOFMEMORY;
        else hr = IWICBitmapSource_CopyPixels((IWICBitmapSource *)conv, NULL, w * 4, w * h * 4, buf);
    }
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    if (dec) IWICBitmapDecoder_Release(dec);
    IWICImagingFactory_Release(fac);
    if (FAILED(hr) || !buf) { free(buf); return -1; }
    *out = buf; *out_w = w; *out_h = h; return 0;
}

static void save_orig_wallpaper_once(void) {
    if (g_orig_wallpaper[0]) return;
    wchar_t cur[MAX_PATH * 4] = {0};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(cur), cur, 0) && cur[0]) {
        wcscpy_s(g_orig_wallpaper, ARRAYSIZE(g_orig_wallpaper), cur);
        save_config();
    }
}
static void restore_static_fallback(void) {
    if (g_orig_wallpaper[0])
        SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, g_orig_wallpaper, SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE);
}

/* ------------------------------------------------------------------ taskbar chrome */
typedef enum {
    PURR_ACCENT_DISABLED = 0,
    PURR_ACCENT_ENABLE_GRADIENT = 1,
    PURR_ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    PURR_ACCENT_ENABLE_BLURBEHIND = 3,
    PURR_ACCENT_ENABLE_ACRYLICBLURBEHIND = 4
} PurrAccentState;

typedef struct {
    PurrAccentState AccentState;
    DWORD AccentFlags;
    DWORD GradientColor; /* AABBGGRR */
    DWORD AnimationId;
} PurrAccentPolicy;

typedef struct {
    int Attribute; /* 19 = WCA_ACCENT_POLICY */
    PVOID Data;
    ULONG SizeOfData;
} PurrWinCompAttrData;

typedef BOOL (WINAPI *PFN_SetWindowCompositionAttribute)(HWND, PurrWinCompAttrData *);
static PFN_SetWindowCompositionAttribute g_set_wca = NULL;
static int g_set_wca_probed = 0;

static void apply_taskbar_accent_hwnd(HWND tray, int mode) {
    if (!tray || !IsWindow(tray)) return;
    if (!g_set_wca_probed) {
        g_set_wca_probed = 1;
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        if (u32) g_set_wca = (PFN_SetWindowCompositionAttribute)GetProcAddress(u32, "SetWindowCompositionAttribute");
    }
    if (!g_set_wca) return;

    PurrAccentPolicy pol;
    ZeroMemory(&pol, sizeof(pol));
    PurrWinCompAttrData data = { 19 /* WCA_ACCENT_POLICY */, &pol, (ULONG)sizeof(pol) };

    if (mode == 2) {
        /* Silky-smooth Blur-my-Shell frosted glass via DWM BLURBEHIND paired with
         * purrallax_tap.dll clearing Explorer's XAML BackgroundFill/Stroke!
         * Zero black boxes, zero Win11 Acrylic unfocus drops, works on ALL monitors! */
        pol.AccentState = PURR_ACCENT_ENABLE_BLURBEHIND;
        pol.AccentFlags = 0;
        pol.GradientColor = 0x1416161Bu;
        g_set_wca(tray, &data);
    } else if (mode == 1) {
        /* Crystal-clear translucent glass (prevents Win11 solid-black ACCENT_DISABLED flash!) */
        pol.AccentState = PURR_ACCENT_ENABLE_TRANSPARENTGRADIENT;
        pol.AccentFlags = 0;
        pol.GradientColor = 0x01000000u;
        g_set_wca(tray, &data);
    } else {
        pol.AccentState = PURR_ACCENT_DISABLED;
        g_set_wca(tray, &data);
    }
}

static HWINEVENTHOOK g_shell_hook = NULL;
static HWINEVENTHOOK g_hide_hook = NULL;
static HWINEVENTHOOK g_switch_hook = NULL;

static int is_shell_flyout_window(HWND hwnd) {
    wchar_t cls[96];
    if (!hwnd || !GetClassNameW(hwnd, cls, ARRAYSIZE(cls))) return 0;
    return (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd")) ? 1 : 0;
}

static int is_shell_panel_process(HWND hwnd) {
    if (!hwnd) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return 0;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return 0;
    wchar_t exe[MAX_PATH]; DWORD sz = ARRAYSIZE(exe);
    int match = 0;
    if (QueryFullProcessImageNameW(proc, 0, exe, &sz)) {
        const wchar_t *name = PathFindFileNameW(exe);
        if (!_wcsicmp(name, L"ShellExperienceHost.exe") ||
            !_wcsicmp(name, L"StartMenuExperienceHost.exe") ||
            !_wcsicmp(name, L"SearchHost.exe") ||
            !_wcsicmp(name, L"SearchApp.exe"))
            match = 1;
    }
    CloseHandle(proc);
    return match;
}

static BOOL CALLBACK enum_tray_cb(HWND hwnd, LPARAM lp);
static void reapply_taskbars_only(int mode) {
    EnumWindows(enum_tray_cb, (LPARAM)mode);
}

typedef int (*PFN_purr_tap_attach)(int);
typedef void (*PFN_purr_tap_set_mode)(int);
typedef void (*PFN_purr_tap_detach)(void);
typedef int (*PFN_purr_tap_is_attached)(void);
static HMODULE g_tap_mod = NULL;
static PFN_purr_tap_attach g_tap_attach = NULL;
static PFN_purr_tap_set_mode g_tap_set_mode = NULL;
static PFN_purr_tap_detach g_tap_detach = NULL;
static PFN_purr_tap_is_attached g_tap_is_attached = NULL;
static int g_tap_active = 0;

static void reapply_bars_soon(int mode) {
    if (mode <= 0) return;
    reapply_taskbars_only(mode);
    if (g_ctrl) {
        SetTimer(g_ctrl, PURR_TIMER_BAR, 160, NULL);
        SetTimer(g_ctrl, PURR_TIMER_BAR2, 420, NULL);
    }
}

static void CALLBACK shell_show_hook_cb(HWINEVENTHOOK hook, DWORD evt, HWND hwnd,
                                        LONG idObj, LONG idChild, DWORD th, DWORD ts) {
    (void)hook; (void)th; (void)ts;
    if (!g_translucent_bars && !g_dynamic_blur) return;
    if (idObj != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    int mode = purr_core_bar_accent_mode(g_translucent_bars, g_dynamic_blur);
    if (mode <= 0) return;
    /* EVERY foreground switch, Alt+Tab, or minimize/maximize can cause Explorer to reset
     * Shell_TrayWnd's WCA_ACCENT_POLICY — re-enforce immediately with zero polling! */
    if (evt == EVENT_SYSTEM_FOREGROUND || evt == EVENT_SYSTEM_SWITCHEND ||
        evt == EVENT_SYSTEM_MINIMIZESTART || evt == EVENT_SYSTEM_MINIMIZEEND) {
        reapply_bars_soon(mode);
        return;
    }
    if (evt == EVENT_OBJECT_SHOW || evt == EVENT_OBJECT_HIDE) {
        wchar_t cls[96] = L"";
        GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
        if (is_shell_flyout_window(hwnd) || is_shell_panel_process(hwnd) ||
            !wcscmp(cls, L"ControlCenterWindow") ||
            !wcscmp(cls, L"XamlExplorerHostIslandWindow") ||
            !wcscmp(cls, L"Windows.UI.Core.CoreWindow") ||
            !wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland")) {
            reapply_bars_soon(mode);
        }
    }
}

static void sync_shell_event_hook(int enable) {
    if (enable) {
        if (!g_shell_hook) {
            g_shell_hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE, NULL,
                                           shell_show_hook_cb, 0, 0,
                                           WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        }
        if (!g_hide_hook) {
            g_hide_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL,
                                          shell_show_hook_cb, 0, 0,
                                          WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        }
        if (!g_switch_hook) {
            g_switch_hook = SetWinEventHook(EVENT_SYSTEM_SWITCHEND, EVENT_SYSTEM_MINIMIZEEND, NULL,
                                            shell_show_hook_cb, 0, 0,
                                            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        }
    } else {
        if (g_shell_hook) { UnhookWinEvent(g_shell_hook); g_shell_hook = NULL; }
        if (g_hide_hook) { UnhookWinEvent(g_hide_hook); g_hide_hook = NULL; }
        if (g_switch_hook) { UnhookWinEvent(g_switch_hook); g_switch_hook = NULL; }
    }
}

static BOOL CALLBACK enum_tray_cb(HWND hwnd, LPARAM lp) {
    int mode = (int)lp;
    if (is_shell_flyout_window(hwnd)) {
        apply_taskbar_accent_hwnd(hwnd, mode);
    }
    return TRUE;
}

static void sync_win11_tap(int mode, int is_shutdown) {
    if (mode > 0 && !g_tap_mod) {
        wchar_t dll[MAX_PATH] = L"";
        GetModuleFileNameW(NULL, dll, ARRAYSIZE(dll));
        wchar_t *sl = wcsrchr(dll, L'\\');
        if (sl) wcscpy_s(sl + 1, (size_t)(ARRAYSIZE(dll) - (sl + 1 - dll)), L"purrallax_tap.dll");
        g_tap_mod = LoadLibraryW(dll);
        if (g_tap_mod) {
            g_tap_attach = (PFN_purr_tap_attach)GetProcAddress(g_tap_mod, "purr_tap_attach");
            g_tap_set_mode = (PFN_purr_tap_set_mode)GetProcAddress(g_tap_mod, "purr_tap_set_mode");
            g_tap_detach = (PFN_purr_tap_detach)GetProcAddress(g_tap_mod, "purr_tap_detach");
            g_tap_is_attached = (PFN_purr_tap_is_attached)GetProcAddress(g_tap_mod, "purr_tap_is_attached");
        }
    }
    if (!g_tap_mod) return;
    if (is_shutdown) {
        if (g_tap_active && g_tap_detach) g_tap_detach();
        g_tap_active = 0;
        return;
    }
    if (mode > 0) {
        if (!g_tap_active && g_tap_attach) { g_tap_attach(mode); g_tap_active = 1; }
        else if (g_tap_set_mode) g_tap_set_mode(mode);
    } else if (g_tap_active && g_tap_set_mode) {
        g_tap_set_mode(0);
    }
}

static void apply_taskbar_appearance(int force_disable) {
    int mode = force_disable ? 0 : purr_core_bar_accent_mode(g_translucent_bars, g_dynamic_blur);
    sync_win11_tap(mode, force_disable);
    /* Verified live on Win11 25H2 (both monitors!):
     * - Mode 1 (Clear): purrallax_tap.dll clears XAML + WCA=2 (TRANSPARENTGRADIENT 0x01000000)
     *   -> crystal-clear on BOTH monitors with zero black bar when toggling Blur <-> Clear!
     * - Mode 2 (Blur): purrallax_tap.dll clears XAML + WCA=3 (ACCENT_ENABLE_BLURBEHIND 0x1416161B)
     *   -> silky-smooth Gaussian blur on BOTH monitors, survives Control Center & Alt+Tab! */
    int use_wca = (mode > 0);
    sync_shell_event_hook(use_wca);
    if (use_wca) {
        EnumWindows(enum_tray_cb, (LPARAM)mode);
    } else if (g_last_bar_mode > 0 || force_disable) {
        EnumWindows(enum_tray_cb, 0);
    }
    g_last_bar_mode = mode;
}

static volatile LONG g_pending_bars = 0;

/* ------------------------------------------------------------------ occlusion */
typedef struct { RECT mon; RECT work; int covered; int fullscreen; } CoverCtx;
static int is_ignorable_window(HWND h) {
    if (!h || !IsWindowVisible(h) || IsIconic(h)) return 1;
    /* Ignore tool windows and click-through transparent overlays (tray flyouts, tooltips,
     * Screen-capture / gaming / PowerToys helpers) so right-clicking ANY tray icon never pauses! */
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) || (ex & WS_EX_TRANSPARENT)) return 1;
    wchar_t cls[96]; if (!GetClassNameW(h, cls, ARRAYSIZE(cls))) return 1;
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") ||
        !wcscmp(cls, L"Shell_SecondaryTrayWnd") || !wcscmp(cls, L"PurrallaxWinHost") ||
        !wcscmp(cls, L"PurrallaxStudioD2D") || !wcscmp(cls, L"PurrallaxClayStudio") ||
        !wcscmp(cls, L"PurrallaxWidgetWnd") || !wcscmp(cls, L"PurrallaxWinControl") ||
        !wcscmp(cls, L"#32768") || !wcscmp(cls, L"NotifyIconOverflowWindow") ||
        !wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") ||
        !wcscmp(cls, L"XamlExplorerHostIslandWindow") ||
        !wcscmp(cls, L"ControlCenterWindow") ||
        !wcscmp(cls, L"Windows.UI.Core.CoreWindow") ||
        !wcscmp(cls, L"MultitaskingViewFrame") ||
        !wcscmp(cls, L"TaskListThumbnailWnd") ||
        !wcscmp(cls, L"Tooltips_class32") ||
        !wcscmp(cls, L"ThumbnailDeviceHelperWnd")) return 1;
    /* Skip zero-alpha layered windows (invisible message/helper overlays spanning the screen) */
    if (ex & WS_EX_LAYERED) {
        BYTE alpha = 255; DWORD lflags = 0;
        if (GetLayeredWindowAttributes(h, NULL, &alpha, &lflags) && (lflags & LWA_ALPHA) && alpha < 20)
            return 1;
    }
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return 1;
    return 0;
}

static int rect_covers_mon(const RECT *r, const RECT *mon) {
    return (r->left <= mon->left + 6 && r->top <= mon->top + 6 &&
            r->right >= mon->right - 6 && r->bottom >= mon->bottom - 6);
}

static int window_covers_mon(HWND h, const RECT *mon) {
    RECT r = {0}, wr = {0};
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && rect_covers_mon(&r, mon))
        return 1;
    if (GetWindowRect(h, &wr) && rect_covers_mon(&wr, mon))
        return 1;
    return 0;
}

static BOOL CALLBACK cover_window_cb(HWND h, LPARAM lp) {
    CoverCtx *ctx = (CoverCtx *)lp;
    if (ctx->covered && ctx->fullscreen) return FALSE;
    if (is_ignorable_window(h)) return TRUE;
    if (window_covers_mon(h, &ctx->mon)) {
        ctx->covered = 1;
        ctx->fullscreen = 1;
        return FALSE;
    }
    if (IsZoomed(h) && window_covers_mon(h, &ctx->work)) {
        ctx->covered = 1;
    }
    return TRUE;
}

/* Single-pass check: updates per-monitor `covered` (maximized) AND `fullscreen` flags
   independently on EACH monitor (browsers, YouTube, games, D3D exclusive, UWP apps)! */
static int update_occlusion_and_fs(int *out_fs) {
    if (out_fs) *out_fs = 0;
    if (g_mon_count == 0) return 0;

    for (int i = 0; i < g_mon_count; i++) {
        CoverCtx ctx = { g_mons[i].rc_screen, g_mons[i].rc_work, 0, 0 };
        EnumWindows(cover_window_cb, (LPARAM)&ctx);
        g_mons[i].covered = ctx.covered;
        g_mons[i].fullscreen = ctx.fullscreen;
    }
    HWND fg = GetForegroundWindow();
    if (fg) fg = GetAncestor(fg, GA_ROOT);
    if (fg && !is_ignorable_window(fg)) {
        for (int i = 0; i < g_mon_count; i++) {
            if (window_covers_mon(fg, &g_mons[i].rc_screen)) {
                g_mons[i].covered = 1;
                g_mons[i].fullscreen = 1;
            } else if (IsZoomed(fg) && window_covers_mon(fg, &g_mons[i].rc_work)) {
                g_mons[i].covered = 1;
            }
        }
    }
    if (fg && !is_ignorable_window(fg)) {
        QUERY_USER_NOTIFICATION_STATE st = QUNS_ACCEPTS_NOTIFICATIONS;
        if (SUCCEEDED(SHQueryUserNotificationState(&st)) &&
            (st == QUNS_RUNNING_D3D_FULL_SCREEN || st == QUNS_PRESENTATION_MODE)) {
            HMONITOR fm = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
            MONITORINFO fmi; fmi.cbSize = sizeof(fmi);
            if (fm && GetMonitorInfoW(fm, &fmi)) {
                for (int i = 0; i < g_mon_count; i++) {
                    if (g_mons[i].rc_screen.left == fmi.rcMonitor.left &&
                        g_mons[i].rc_screen.top == fmi.rcMonitor.top) {
                        g_mons[i].fullscreen = 1;
                        g_mons[i].covered = 1;
                    }
                }
            }
        }
    }
    int all_cov = 1, all_fs = 1;
    for (int i = 0; i < g_mon_count; i++) {
        if (!g_mons[i].covered) all_cov = 0;
        if (!g_mons[i].fullscreen) all_fs = 0;
    }
    if (out_fs) *out_fs = all_fs;
    return g_pause_covered ? all_cov : 0;
}

static int on_battery_power(void) {
    SYSTEM_POWER_STATUS ps;
    /* Toggle label is "Pause on battery saver": pause when Windows Battery Saver
       is active (SystemStatusFlag == 1), NOT merely whenever a laptop is unplugged
       at normal charge (which made applying wallpapers appear completely broken). */
    return (GetSystemPowerStatus(&ps) && ps.SystemStatusFlag == 1) ? 1 : 0;
}
static int is_auto_paused(void) {
    if (g_paused) return 1;
    if (g_pause_battery && on_battery_power()) return 1;
    if (g_pause_locked && g_locked) return 1;
    return 0;
}

/* ------------------------------------------------------------------ desktop host */
static BOOL CALLBACK enum_workerw_cb(HWND hwnd, LPARAM lp) {
    HWND *out = (HWND *)lp; wchar_t cls[64];
    if (!GetClassNameW(hwnd, cls, ARRAYSIZE(cls)) || wcscmp(cls, L"WorkerW") != 0) return TRUE;
    if (FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL)) {
        HWND next = FindWindowExW(NULL, hwnd, L"WorkerW", NULL);
        if (next) *out = next;
    }
    return TRUE;
}
static HWND find_desktop_host(void) {
    HWND progman = FindWindowW(L"Progman", NULL);
    if (!progman) return NULL;
    DWORD_PTR res = 0;
    SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 1000, &res);
    HWND defview = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
    HWND child_worker = FindWindowExW(progman, NULL, L"WorkerW", NULL);
    if (defview && child_worker) { g_raised_desktop = 1; g_defview = defview; return progman; }
    g_raised_desktop = 0; g_defview = NULL;
    HWND workerw = NULL; EnumWindows(enum_workerw_cb, (LPARAM)&workerw);
    if (workerw && IsWindow(workerw)) return workerw;
    if (child_worker && IsWindowVisible(child_worker)) return child_worker;
    return progman;
}

static int set_video(const wchar_t *path, int persist);
static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); return 0; }
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_SIZE:
        for (int i = 0; i < g_mon_count; i++)
            if (g_mons[i].hwnd == hwnd && g_mons[i].swap) resize_swapchain(&g_mons[i]);
        if (any_source_has_frame()) present_current();
        return 0;
    case WM_DISPLAYCHANGE: InterlockedExchange(&g_reattach, 1); return 0;
    case WM_DROPFILES: {
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW((HDROP)wp, 0, path, ARRAYSIZE(path)) > 0) set_video(path, 1);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_DESTROY: if (!g_stop && !g_rebuilding) InterlockedExchange(&g_reattach, 1); return 0;
    default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static BOOL CALLBACK enum_monitors_cb(HMONITOR mon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc; (void)rc; (void)lp;
    int this_idx = g_enum_mon_idx++;
    if (g_mon_count >= PURR_MAX_MONITORS) return TRUE;
    /* Keep ALL monitors alive simultaneously so Per-display mode matches Linux 1:1! */
    MONITORINFO mi; mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return TRUE;
    RECT r = mi.rcMonitor;
    RECT screen_rc = r;
    MapWindowPoints(NULL, g_desktop, (POINT *)&r, 2);
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return TRUE;
    DWORD ex_style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT;
    HWND hwnd = CreateWindowExW(ex_style, L"PurrallaxWinHost", L"Purrallax",
                                WS_CHILD | WS_CLIPSIBLINGS, r.left, r.top, w, h, g_desktop, NULL, g_inst, NULL);
    if (!hwnd) return TRUE;
    if (g_raised_desktop && g_defview)
        SetWindowPos(hwnd, g_defview, r.left, r.top, w, h, SWP_NOACTIVATE);
    else if (g_desktop == FindWindowW(L"Progman", NULL))
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    PurrSurface *m = &g_mons[g_mon_count]; ZeroMemory(m, sizeof(*m));
    m->hwnd = hwnd; m->rc_screen = screen_rc; m->rc_work = mi.rcWork;
    m->is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) ? 1 : 0;
    m->mon_idx = this_idx;
    m->source_idx = -1;
    if (g_mon_assignments[this_idx][0])
        wcscpy_s(m->assigned_path, ARRAYSIZE(m->assigned_path), g_mon_assignments[this_idx]);
    if (create_swapchain(m) != 0) {
        g_rebuilding = 1; release_surface(m); g_rebuilding = 0;
        return TRUE;
    }
    g_mon_count++;
    return TRUE;
}

static int create_desktop_windows(void) {
    g_desktop = find_desktop_host();
    if (!g_desktop) return -1;
    g_mon_count = 0; g_enum_mon_idx = 0;
    EnumDisplayMonitors(NULL, NULL, enum_monitors_cb, 0);
    wchar_t cls[64] = {0}; GetClassNameW(g_desktop, cls, ARRAYSIZE(cls));
    purr_log(L"purrallax-win: desktop=%p class=%s raised=%d monitors=%d\n", g_desktop, cls, g_raised_desktop, g_mon_count);
    return g_mon_count > 0 ? 0 : -2;
}

static int wake_d3d_if_sleeping(void) {
    if (!g_d3d_sleeping && g_dev) return 0;
    if (init_d3d() != 0 || create_desktop_windows() != 0) return -1;
    purr_log(L"purrallax-win: woke D3D11 device\n");
    return 0;
}

/* ------------------------------------------------------------------ media */
static int g_max_mon_h_acc = 0;
static BOOL CALLBACK mon_max_h_cb(HMONITOR mon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc; (void)rc; (void)lp;
    MONITORINFO mi; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        int h = mi.rcMonitor.bottom - mi.rcMonitor.top;
        if (h > g_max_mon_h_acc) g_max_mon_h_acc = h;
    }
    return TRUE;
}
static int get_max_mon_height(void) {
    g_max_mon_h_acc = 0;
    EnumDisplayMonitors(NULL, NULL, mon_max_h_cb, 0);
    return g_max_mon_h_acc;
}

static void cache_1080p_path(const wchar_t *src, wchar_t *out, size_t cap) {
    WIN32_FILE_ATTRIBUTE_DATA fad; ULONGLONG sz = 0, mt = 0;
    if (GetFileAttributesExW(src, GetFileExInfoStandard, &fad)) {
        sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        mt = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
    }
    unsigned h = 2166136261u;
    for (const wchar_t *p = src; *p; p++) { h ^= (unsigned)*p; h *= 16777619u; }
    h ^= (unsigned)(sz ^ (sz >> 32)); h *= 16777619u;
    h ^= (unsigned)(mt ^ (mt >> 32)); h *= 16777619u;
    wchar_t base[MAX_PATH] = {0}, dir[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, ARRAYSIZE(base))) wcscpy_s(base, ARRAYSIZE(base), g_exe_dir);
    _snwprintf_s(dir, ARRAYSIZE(dir), _TRUNCATE, L"%s\\Purrallax", base); CreateDirectoryW(dir, NULL);
    _snwprintf_s(dir, ARRAYSIZE(dir), _TRUNCATE, L"%s\\Purrallax\\cache", base); CreateDirectoryW(dir, NULL);
    _snwprintf_s(out, cap, _TRUNCATE, L"%s\\1080p_v3_%08x.mp4", dir, h);
}

typedef struct { wchar_t src[MAX_PATH * 4]; wchar_t dst[MAX_PATH * 4]; } TranscodeJob;

static DWORD WINAPI transcode_1080p_thread(LPVOID arg) {
    TranscodeJob *job = (TranscodeJob *)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    wchar_t tmp[MAX_PATH * 4];
    _snwprintf_s(tmp, ARRAYSIZE(tmp), _TRUNCATE, L"%s.tmp.mp4", job->dst);
    DeleteFileW(tmp);
    int ok = 0;

    /* Use a dedicated D3D11 device manager so the 1080p transcode runs on the
       GPU (Intel QuickSync / NVENC / AMF) instead of spinning up a ~900 MB
       software 4K HEVC decoder in RAM! */
    ID3D11Device *tdev = NULL; ID3D11DeviceContext *tctx = NULL;
    IMFDXGIDeviceManager *tmgr = NULL; UINT ttok = 0;
    D3D_FEATURE_LEVEL fl;
    if (SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                    D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                    NULL, 0, D3D11_SDK_VERSION, &tdev, &fl, &tctx)) && tdev) {
        ID3D10Multithread *mt = NULL;
        if (SUCCEEDED(ID3D11Device_QueryInterface(tdev, &IID_ID3D10Multithread, (void **)&mt)) && mt) {
            ID3D10Multithread_SetMultithreadProtected(mt, TRUE);
            ID3D10Multithread_Release(mt);
        }
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&ttok, &tmgr)) && tmgr) {
            if (FAILED(IMFDXGIDeviceManager_ResetDevice(tmgr, (IUnknown *)tdev, ttok))) {
                IMFDXGIDeviceManager_Release(tmgr); tmgr = NULL;
            }
        }
    }

    IMFAttributes *rattrs = NULL; IMFSourceReader *reader = NULL;
    IMFAttributes *wattrs = NULL; IMFSinkWriter *writer = NULL;
    HRESULT hr = E_FAIL;
    if (SUCCEEDED(MFCreateAttributes(&rattrs, 4))) {
        if (tmgr) IMFAttributes_SetUnknown(rattrs, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)tmgr);
        IMFAttributes_SetUINT32(rattrs, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        IMFAttributes_SetUINT32(rattrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        if (SUCCEEDED(MFCreateSourceReaderFromURL(job->src, rattrs, &reader)) && reader) {
            IMFMediaType *orig = NULL;
            UINT sw = 0, sh = 0, fnum = 30, fden = 1;
            if (SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &orig)) && orig) {
                UINT64 sz = 0, fr = 0;
                if (SUCCEEDED(IMFMediaType_GetUINT64(orig, &MF_MT_FRAME_SIZE, &sz))) {
                    sw = (UINT)(sz >> 32); sh = (UINT)(sz & 0xffffffffu);
                }
                /* Use visible display aperture so 4K HEVC (3840x2176 coded) scales
                   to exact 1920x1080 instead of 1906x1080! */
                MFVideoArea area; ZeroMemory(&area, sizeof(area)); UINT32 bsz = 0;
                if (SUCCEEDED(IMFMediaType_GetBlob(orig, &MF_MT_MINIMUM_DISPLAY_APERTURE,
                                                   (UINT8 *)&area, sizeof(area), &bsz)) &&
                    bsz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                    sw = (UINT)area.Area.cx; sh = (UINT)area.Area.cy;
                }
                if (SUCCEEDED(IMFMediaType_GetUINT64(orig, &MF_MT_FRAME_RATE, &fr)) && (UINT)(fr & 0xffffffffu) > 0) {
                    fnum = (UINT)(fr >> 32); fden = (UINT)(fr & 0xffffffffu);
                }
                IMFMediaType_Release(orig);
            }
            if (sw > 2000 && sh > 0) {
                UINT dw = 1920;
                UINT dh = (UINT)(((double)sh * 1920.0 / (double)sw) + 0.5);
                dh = (dh + 1u) & ~1u;
                if (dh > 1080) { dh = 1080; dw = ((UINT)(((double)sw * 1080.0 / (double)sh) + 0.5) + 1u) & ~1u; }
                IMFMediaType *in_t = NULL, *out_t = NULL;
                if (SUCCEEDED(MFCreateMediaType(&in_t)) && SUCCEEDED(MFCreateMediaType(&out_t))) {
                    IMFMediaType_SetGUID(in_t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
                    IMFMediaType_SetGUID(in_t, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
                    IMFMediaType_SetUINT64(in_t, &MF_MT_FRAME_SIZE, ((UINT64)dw << 32) | dh);
                    IMFMediaType_SetUINT64(in_t, &MF_MT_FRAME_RATE, ((UINT64)fnum << 32) | fden);
                    IMFMediaType_SetUINT32(in_t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                    hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, in_t);
                    if (SUCCEEDED(hr)) {
                        IMFMediaType_SetGUID(out_t, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
                        IMFMediaType_SetGUID(out_t, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
                        /* High-quality low-DPB 1080p: High Profile @ 20 Mbps, 0 B-frames, 1 ref frame
                           so the decoder keeps only 2-3 surfaces instead of ~15 (massive RAM/VRAM win
                           with zero visible quality loss on all Intel/AMD/NVIDIA GPUs!). */
                        IMFMediaType_SetUINT32(out_t, &MF_MT_MPEG2_PROFILE, 100 /* eAVEncH264VProfile_High */);
                        IMFMediaType_SetUINT32(out_t, &MF_MT_AVG_BITRATE, 20000000);
                        IMFMediaType_SetUINT64(out_t, &MF_MT_FRAME_SIZE, ((UINT64)dw << 32) | dh);
                        IMFMediaType_SetUINT64(out_t, &MF_MT_FRAME_RATE, ((UINT64)fnum << 32) | fden);
                        IMFMediaType_SetUINT32(out_t, &MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
                        MFCreateAttributes(&wattrs, 3);
                        if (wattrs) {
                            if (tmgr) IMFAttributes_SetUnknown(wattrs, &MF_SINK_WRITER_D3D_MANAGER, (IUnknown *)tmgr);
                            IMFAttributes_SetUINT32(wattrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
                        }
                        DWORD out_idx = 0;
                        hr = MFCreateSinkWriterFromURL(tmp, NULL, wattrs, &writer);
                        if (SUCCEEDED(hr) && writer) hr = IMFSinkWriter_AddStream(writer, out_t, &out_idx);
                        if (SUCCEEDED(hr)) hr = IMFSinkWriter_SetInputMediaType(writer, out_idx, in_t, NULL);
                        if (SUCCEEDED(hr)) {
                            ICodecAPI *capi = NULL;
                            static const GUID kIID_ICodecAPI = { 0x901db4c7, 0x31ce, 0x41a2, { 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda } };
                            if (SUCCEEDED(IMFSinkWriter_GetServiceForStream(writer, out_idx, &GUID_NULL, &kIID_ICodecAPI, (void **)&capi)) && capi) {
                                /* CODECAPI_AVEncCommonRateControlMode / CODECAPI_AVEncCommonQuality */
                                static const GUID kRateMode = { 0x1c0608e9, 0x370c, 0x4710, { 0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23 } };
                                static const GUID kQuality  = { 0xfcbf57a3, 0x7ea5, 0x4b0c, { 0x96, 0x44, 0x69, 0xb4, 0x0c, 0x39, 0xc3, 0x91 } };
                                static const GUID kBFrames  = { 0x8d390aac, 0xdc5c, 0x4200, { 0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2 } };
                                static const GUID kMaxRefs  = { 0x964829ed, 0x94f9, 0x43b4, { 0xb7, 0x4d, 0xef, 0x40, 0x94, 0x4b, 0x69, 0xa0 } };
                                VARIANT v; ZeroMemory(&v, sizeof(v));
                                v.vt = VT_UI4; v.ulVal = 3 /* eAVEncCommonRateControlMode_Quality */;
                                ICodecAPI_SetValue(capi, &kRateMode, &v);
                                v.ulVal = 85; /* crisp high-quality VBR */
                                ICodecAPI_SetValue(capi, &kQuality, &v);
                                v.ulVal = 0;  /* 0 B-frames -> minimal DPB pool */
                                ICodecAPI_SetValue(capi, &kBFrames, &v);
                                v.ulVal = 1;  /* 1 reference frame -> minimal DPB pool */
                                ICodecAPI_SetValue(capi, &kMaxRefs, &v);
                                ICodecAPI_Release(capi);
                            }
                            hr = IMFSinkWriter_BeginWriting(writer);
                        }
                        if (SUCCEEDED(hr)) {
                            int frames = 0;
                            for (;;) {
                                DWORD si = 0, fl2 = 0; LONGLONG ts = 0; IMFSample *s = NULL;
                                hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl2, &ts, &s);
                                if (FAILED(hr) || (fl2 & MF_SOURCE_READERF_ENDOFSTREAM)) {
                                    if (s) IMFSample_Release(s);
                                    break;
                                }
                                if (s) {
                                    IMFSinkWriter_WriteSample(writer, out_idx, s);
                                    IMFSample_Release(s);
                                    frames++;
                                }
                                if (g_stop) break;
                            }
                            if (!g_stop && frames > 1 && SUCCEEDED(IMFSinkWriter_Finalize(writer))) ok = 1;
                            purr_log(L"purrallax-win: transcode 1080p %ux%u frames=%d ok=%d\n", dw, dh, frames, ok);
                        } else {
                            purr_log(L"purrallax-win: transcode 1080p sink init hr=0x%08lx\n", (unsigned long)hr);
                        }
                    } else {
                        purr_log(L"purrallax-win: transcode 1080p reader scale hr=0x%08lx\n", (unsigned long)hr);
                    }
                    IMFMediaType_Release(in_t);
                    IMFMediaType_Release(out_t);
                }
            }
            if (writer) IMFSinkWriter_Release(writer);
            if (wattrs) IMFAttributes_Release(wattrs);
            IMFSourceReader_Release(reader);
        }
        IMFAttributes_Release(rattrs);
    }
    if (tmgr) IMFDXGIDeviceManager_Release(tmgr);
    if (tctx) ID3D11DeviceContext_Release(tctx);
    if (tdev) ID3D11Device_Release(tdev);

    if (ok && MoveFileExW(tmp, job->dst, MOVEFILE_REPLACE_EXISTING)) {
        EnterCriticalSection(&g_cmd_lock);
        wcscpy_s(g_ds_ready_src, ARRAYSIZE(g_ds_ready_src), job->src);
        wcscpy_s(g_ds_ready_out, ARRAYSIZE(g_ds_ready_out), job->dst);
        InterlockedExchange(&g_ds_ready, 1);
        LeaveCriticalSection(&g_cmd_lock);
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        purr_log(L"purrallax-win: cached 1080p copy %s\n", job->dst);
    } else {
        DeleteFileW(tmp);
    }
    InterlockedExchange(&g_ds_busy, 0);
    free(job);
    CoUninitialize();
    return 0;
}

static const wchar_t *resolve_play_path(const wchar_t *src, wchar_t *buf, size_t cap) {
    if (!g_downscale_1080p || is_image_ext(src)) return src;
    if (get_max_mon_height() > 1200) return src;
    cache_1080p_path(src, buf, cap);
    if (PathFileExistsW(buf)) {
        purr_log(L"purrallax-win: using cached 1080p %s\n", buf);
        return buf;
    }
    if (InterlockedCompareExchange(&g_ds_busy, 1, 0) == 0) {
        TranscodeJob *job = (TranscodeJob *)calloc(1, sizeof(TranscodeJob));
        if (job) {
            wcscpy_s(job->src, ARRAYSIZE(job->src), src);
            wcscpy_s(job->dst, ARRAYSIZE(job->dst), buf);
            HANDLE t = CreateThread(NULL, 0, transcode_1080p_thread, job, 0, NULL);
            if (t) CloseHandle(t);
            else { free(job); InterlockedExchange(&g_ds_busy, 0); }
        } else InterlockedExchange(&g_ds_busy, 0);
    }
    return src;
}

static int rects_match(const RECT *a, const RECT *b) {
    return a->left == b->left && a->top == b->top && a->right == b->right && a->bottom == b->bottom;
}

static int apply_static_desktop_wp(const wchar_t *path, const RECT *mon_rect, int fit_mode, int arrange_mode) {
    /* Try Windows 10/11 IDesktopWallpaper (exact per-monitor RECT match + Fit/Fill/Center/Span!) */
    IDesktopWallpaper *dw = NULL;
    int ok = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_DesktopWallpaper, NULL, CLSCTX_LOCAL_SERVER,
                                   &IID_IDesktopWallpaper, (void **)&dw)) && dw) {
        DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
        if (arrange_mode == 1) pos = DWPOS_SPAN;
        else if (fit_mode == 1) pos = DWPOS_FIT;
        else if (fit_mode == 2) pos = DWPOS_CENTER;
        IDesktopWallpaper_SetPosition(dw, pos);

        if (mon_rect) {
            UINT cnt = 0;
            if (SUCCEEDED(IDesktopWallpaper_GetMonitorDevicePathCount(dw, &cnt))) {
                for (UINT i = 0; i < cnt && !ok; i++) {
                    LPWSTR id = NULL;
                    if (SUCCEEDED(IDesktopWallpaper_GetMonitorDevicePathAt(dw, i, &id)) && id) {
                        RECT rc = {0};
                        if (SUCCEEDED(IDesktopWallpaper_GetMonitorRECT(dw, id, &rc)) && rects_match(&rc, mon_rect)) {
                            if (SUCCEEDED(IDesktopWallpaper_SetWallpaper(dw, id, path))) ok = 1;
                        }
                        CoTaskMemFree(id);
                    }
                }
            }
        } else {
            if (SUCCEEDED(IDesktopWallpaper_SetWallpaper(dw, NULL, path))) ok = 1;
        }
        IDesktopWallpaper_Release(dw);
    }
    if (!ok && !mon_rect) {
        HKEY k = NULL;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            const wchar_t *style = (arrange_mode == 1) ? L"22" : (fit_mode == 1 ? L"6" : (fit_mode == 2 ? L"0" : L"10"));
            RegSetValueExW(k, L"WallpaperStyle", 0, REG_SZ, (const BYTE *)style, (DWORD)((wcslen(style) + 1) * sizeof(wchar_t)));
            RegSetValueExW(k, L"TileWallpaper", 0, REG_SZ, (const BYTE *)L"0", 4);
            RegCloseKey(k);
        }
        if (SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)path, SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE))
            ok = 1;
    }
    return ok;
}

static void recompute_source_refs(void) {
    for (int s = 0; s < PURR_MAX_MONITORS; s++) g_sources[s].ref_count = 0;
    for (int m = 0; m < g_mon_count; m++) {
        int si = g_mons[m].source_idx;
        if (!g_mons[m].is_static_native && si >= 0 && si < PURR_MAX_MONITORS)
            g_sources[si].ref_count++;
    }
    for (int s = 0; s < PURR_MAX_MONITORS; s++) {
        if (g_sources[s].active && g_sources[s].ref_count == 0)
            close_source(&g_sources[s]);
    }
}

static int find_or_create_source(const wchar_t *path) {
    /* Deduplicate identical wallpapers across monitors (1 decoder, 1 texture, minimal RAM!) */
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        if (g_sources[i].active && _wcsicmp(g_sources[i].path, path) == 0)
            return i;
    }
    int slot = -1;
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        if (!g_sources[i].active) { slot = i; break; }
    }
    if (slot < 0) return -1;
    PurrSource *src = &g_sources[slot];
    ZeroMemory(src, sizeof(*src));
    wcscpy_s(src->path, ARRAYSIZE(src->path), path);

    if (is_image_ext(path)) {
        BYTE *pixels = NULL; UINT w = 0, h = 0;
        if (decode_image_bgra(path, &pixels, &w, &h) != 0) return -1;
        if (ensure_source_tex_fmt(src, w, h, DXGI_FORMAT_B8G8R8A8_UNORM) != 0) { free(pixels); return -1; }
        src->vid_w = w; src->vid_h = h; src->flip_v = 0; src->is_image = 1;
        ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)src->upload, 0, NULL, pixels, w * 4, 0);
        src->has_frame = 1;
        wcscpy_s(src->active_path, ARRAYSIZE(src->active_path), path);
        src->active = 1;
        free(pixels);
        return slot;
    }

    wchar_t cached[MAX_PATH * 4];
    const wchar_t *play_path = resolve_play_path(path, cached, ARRAYSIZE(cached));
    IMFSourceReader *r = open_video_reader(play_path, src);
    if (!r || !src->vid_w || !src->vid_h) {
        if (r) IMFSourceReader_Release(r);
        if (play_path != path) {
            r = open_video_reader(path, src);
            play_path = path;
        }
        if (!r || !src->vid_w || !src->vid_h) {
            if (r) IMFSourceReader_Release(r);
            release_source_tex(src);
            purr_log(L"purrallax-win: failed to open %s\n", path);
            return -1;
        }
    }
    src->reader = r; src->reader_suspended = 0; src->resume_ts = 0; src->has_frame = 0;
    src->is_image = 0;
    wcscpy_s(src->active_path, ARRAYSIZE(src->active_path), play_path);
    reset_source_pacing(src);
    src->active = 1;
    return slot;
}

static int is_native_static_wp(const wchar_t *path) {
    if (!g_static_fallback || !is_image_ext(path)) return 0;
    const wchar_t *ext = PathFindExtensionW(path);
    return ext && (!_wcsicmp(ext, L".jpg") || !_wcsicmp(ext, L".jpeg") ||
                   !_wcsicmp(ext, L".png") || !_wcsicmp(ext, L".bmp"));
}

static void poster_cache_path(const wchar_t *src, wchar_t *out, size_t cap) {
    WIN32_FILE_ATTRIBUTE_DATA fad; ULONGLONG sz = 0, mt = 0;
    if (GetFileAttributesExW(src, GetFileExInfoStandard, &fad)) {
        sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        mt = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
    }
    unsigned h = 2166136261u;
    for (const wchar_t *p = src; *p; p++) { h ^= (unsigned)*p; h *= 16777619u; }
    h ^= (unsigned)(sz ^ (sz >> 32)); h *= 16777619u;
    h ^= (unsigned)(mt ^ (mt >> 32)); h *= 16777619u;
    wchar_t base[MAX_PATH] = {0}, dir[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, ARRAYSIZE(base))) wcscpy_s(base, ARRAYSIZE(base), g_exe_dir);
    _snwprintf_s(dir, ARRAYSIZE(dir), _TRUNCATE, L"%s\\Purrallax", base); CreateDirectoryW(dir, NULL);
    _snwprintf_s(dir, ARRAYSIZE(dir), _TRUNCATE, L"%s\\Purrallax\\posters", base); CreateDirectoryW(dir, NULL);
    _snwprintf_s(out, cap, _TRUNCATE, L"%s\\poster_%08x.jpg", dir, h);
}

static int extract_video_frame0_jpeg(const wchar_t *video_path, const wchar_t *jpeg_out) {
    IMFAttributes *attrs = NULL; IMFSourceReader *reader = NULL;
    if (FAILED(MFCreateAttributes(&attrs, 2))) return 0;
    IMFAttributes_SetUINT32(attrs, &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    IMFAttributes_SetUINT32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    HRESULT hr = MFCreateSourceReaderFromURL(video_path, attrs, &reader);
    IMFAttributes_Release(attrs);
    if (FAILED(hr) || !reader) return 0;

    int ok = 0;
    IMFMediaType *req = NULL;
    if (SUCCEEDED(MFCreateMediaType(&req)) && req) {
        IMFMediaType_SetGUID(req, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
        IMFMediaType_SetGUID(req, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
        hr = IMFSourceReader_SetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, req);
        IMFMediaType_Release(req);
    }
    if (SUCCEEDED(hr)) {
        UINT w = 0, h = 0; LONG stride = 0;
        IMFMediaType *cur = NULL;
        if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur)) && cur) {
            UINT64 sz = 0; INT32 st = 0;
            if (SUCCEEDED(IMFMediaType_GetUINT64(cur, &MF_MT_FRAME_SIZE, &sz))) {
                w = (UINT)(sz >> 32); h = (UINT)(sz & 0xffffffffu);
            }
            MFVideoArea area; ZeroMemory(&area, sizeof(area)); UINT32 bsz = 0;
            if (SUCCEEDED(IMFMediaType_GetBlob(cur, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof(area), &bsz)) &&
                bsz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
                w = (UINT)area.Area.cx; h = (UINT)area.Area.cy;
            }
            if (FAILED(IMFMediaType_GetUINT32(cur, &MF_MT_DEFAULT_STRIDE, (UINT32 *)&st))) st = (INT32)(w * 4);
            stride = st;
            IMFMediaType_Release(cur);
        }
        /* Seek slightly past 0 (0.5s) if possible so fade-in-from-black intros still produce a crisp poster! */
        PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = 5000000LL;
        IMFSourceReader_SetCurrentPosition(reader, &GUID_NULL, &pos);
        PropVariantClear(&pos);

        DWORD si = 0, fl = 0; LONGLONG ts = 0; IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl, &ts, &sample);
        if ((FAILED(hr) || !sample) && !(fl & MF_SOURCE_READERF_ENDOFSTREAM)) {
            if (sample) { IMFSample_Release(sample); sample = NULL; }
            PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = 0;
            IMFSourceReader_SetCurrentPosition(reader, &GUID_NULL, &pos);
            PropVariantClear(&pos);
            hr = IMFSourceReader_ReadSample(reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &si, &fl, &ts, &sample);
        }
        if (SUCCEEDED(hr) && sample && w > 0 && h > 0) {
            IMFMediaBuffer *buf = NULL;
            if (SUCCEEDED(IMFSample_ConvertToContiguousBuffer(sample, &buf)) && buf) {
                BYTE *data = NULL; DWORD max_l = 0, cur_l = 0;
                if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &data, &max_l, &cur_l)) && data) {
                    UINT abs_st = (UINT)(stride < 0 ? -stride : (stride ? stride : (LONG)(w * 4)));
                    if (abs_st >= w * 4 && cur_l >= abs_st * h) {
                        BYTE *rgb_top = (BYTE *)malloc((size_t)w * h * 4);
                        if (rgb_top) {
                            for (UINT y = 0; y < h; y++) {
                                UINT sy = (stride < 0) ? (h - 1 - y) : y;
                                const BYTE *sr = data + (size_t)sy * abs_st;
                                BYTE *dr = rgb_top + (size_t)y * w * 4;
                                memcpy(dr, sr, (size_t)w * 4);
                                for (UINT x = 0; x < w; x++) dr[x * 4 + 3] = 255;
                            }
                            IWICImagingFactory *fac = NULL;
                            if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                                           &IID_IWICImagingFactory, (void **)&fac)) && fac) {
                                IWICStream *stream = NULL; IWICBitmapEncoder *enc = NULL; IWICBitmapFrameEncode *frame = NULL;
                                hr = IWICImagingFactory_CreateStream(fac, &stream);
                                if (SUCCEEDED(hr)) hr = IWICStream_InitializeFromFilename(stream, jpeg_out, GENERIC_WRITE);
                                if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateEncoder(fac, &GUID_ContainerFormatJpeg, NULL, &enc);
                                if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Initialize(enc, (IStream *)stream, WICBitmapEncoderNoCache);
                                if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_CreateNewFrame(enc, &frame, NULL);
                                if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Initialize(frame, NULL);
                                if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_SetSize(frame, w, h);
                                WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
                                if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_SetPixelFormat(frame, &pf);
                                if (SUCCEEDED(hr)) {
                                    BYTE *bgr24 = (BYTE *)malloc((size_t)w * h * 3);
                                    if (bgr24) {
                                        for (UINT y = 0; y < h; y++) {
                                            const BYTE *sr = rgb_top + (size_t)y * w * 4;
                                            BYTE *dr = bgr24 + (size_t)y * w * 3;
                                            for (UINT x = 0; x < w; x++) {
                                                dr[x * 3 + 0] = sr[x * 4 + 0];
                                                dr[x * 3 + 1] = sr[x * 4 + 1];
                                                dr[x * 3 + 2] = sr[x * 4 + 2];
                                            }
                                        }
                                        hr = IWICBitmapFrameEncode_WritePixels(frame, h, w * 3, w * h * 3, bgr24);
                                        free(bgr24);
                                    } else hr = E_OUTOFMEMORY;
                                }
                                if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Commit(frame);
                                if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Commit(enc);
                                if (SUCCEEDED(hr)) ok = 1;
                                if (frame) IWICBitmapFrameEncode_Release(frame);
                                if (enc) IWICBitmapEncoder_Release(enc);
                                if (stream) IWICStream_Release(stream);
                                IWICImagingFactory_Release(fac);
                            }
                            free(rgb_top);
                        }
                    }
                    IMFMediaBuffer_Unlock(buf);
                }
                IMFMediaBuffer_Release(buf);
            }
        }
        if (sample) IMFSample_Release(sample);
    }
    IMFSourceReader_Release(reader);
    return ok;
}

typedef struct {
    wchar_t video[MAX_PATH * 4];
    wchar_t poster[MAX_PATH * 4];
    int has_mon;
    RECT mon_rect;
    int fit_mode;
    int arrange_mode;
} PosterJob;

static DWORD WINAPI poster_worker_thread(LPVOID arg) {
    PosterJob *job = (PosterJob *)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (!PathFileExistsW(job->poster)) {
        wchar_t tmp[MAX_PATH * 4];
        _snwprintf_s(tmp, ARRAYSIZE(tmp), _TRUNCATE, L"%s.tmp.jpg", job->poster);
        DeleteFileW(tmp);
        if (extract_video_frame0_jpeg(job->video, tmp))
            MoveFileExW(tmp, job->poster, MOVEFILE_REPLACE_EXISTING);
        else
            DeleteFileW(tmp);
    }
    if (g_static_fallback && PathFileExistsW(job->poster)) {
        apply_static_desktop_wp(job->poster, job->has_mon ? &job->mon_rect : NULL, job->fit_mode, job->arrange_mode);
        purr_win_set_lockscreen_wp(job->poster);
        purr_log(L"purrallax-win: synced static + lockscreen poster %s\n", job->poster);
    }
    CoUninitialize();
    free(job);
    return 0;
}

static void schedule_video_poster_static_wp(const wchar_t *video_path, const RECT *mon_rect) {
    if (!g_static_fallback || !video_path || !video_path[0] || is_image_ext(video_path)) return;
    /* Remember user's original static wallpaper BEFORE overwriting it with a poster! */
    save_orig_wallpaper_once();
    PosterJob *job = (PosterJob *)calloc(1, sizeof(PosterJob));
    if (!job) return;
    wcscpy_s(job->video, ARRAYSIZE(job->video), video_path);
    poster_cache_path(video_path, job->poster, ARRAYSIZE(job->poster));
    job->has_mon = mon_rect ? 1 : 0;
    if (mon_rect) job->mon_rect = *mon_rect;
    job->fit_mode = g_mode;
    job->arrange_mode = mon_rect ? 0 : g_arrangement_idx;
    /* Always execute IDesktopWallpaper (Explorer COM RPC) + WinRT LockScreen off-thread
     * so the wallpaper main loop never blocks or freezes! */
    HANDLE t = CreateThread(NULL, 0, poster_worker_thread, job, 0, NULL);
    if (t) CloseHandle(t);
    else free(job);
}

static int apply_monitor_path(int mon_idx, const wchar_t *path, int persist) {
    if (mon_idx < 0 || mon_idx >= g_mon_count || !path || !path[0]) return -1;
    PurrSurface *m = &g_mons[mon_idx];

    if (is_native_static_wp(path)) {
        save_orig_wallpaper_once();
        if (apply_static_desktop_wp(path, &m->rc_screen, g_mode, 0)) {
            if (m->hwnd) { ShowWindow(m->hwnd, SW_HIDE); m->shown = 0; }
            m->source_idx = -1;
            m->is_static_native = 1;
            wcscpy_s(m->assigned_path, ARRAYSIZE(m->assigned_path), path);
            wcscpy_s(g_mon_assignments[mon_idx], ARRAYSIZE(g_mon_assignments[mon_idx]), path);
            if (!g_video[0]) wcscpy_s(g_video, ARRAYSIZE(g_video), path);
            recompute_source_refs();
            if (!has_any_d3d_monitor()) {
                release_d3d();
                g_d3d_sleeping = 1;
            }
            if (persist) save_config();
            update_tray_tip();
            purr_log(L"purrallax-win: mon %d native static %s\n", mon_idx, path);
            return 0;
        }
    }

    if (wake_d3d_if_sleeping() != 0) return -1;
    if (mon_idx >= g_mon_count) return -1;
    /* If D3D11 just woke up, keep other monitors' native static wallpapers intact! */
    for (int i = 0; i < g_mon_count; i++) {
        if (i != mon_idx && g_mon_assignments[i][0] && is_native_static_wp(g_mon_assignments[i]))
            g_mons[i].is_static_native = 1;
    }
    m = &g_mons[mon_idx];
    int si = find_or_create_source(path);
    if (si < 0) return -1;
    m->is_static_native = 0;
    m->source_idx = si;
    m->shown = 0; /* force SW_SHOWNA after first presented frame of the new source */
    wcscpy_s(m->assigned_path, ARRAYSIZE(m->assigned_path), path);
    wcscpy_s(g_mon_assignments[mon_idx], ARRAYSIZE(g_mon_assignments[mon_idx]), path);
    if (!g_video[0]) wcscpy_s(g_video, ARRAYSIZE(g_video), path);
    recompute_source_refs();
    InterlockedExchange(&g_paused, 0);
    if (persist) save_config();
    update_tray_tip();
    if (g_sources[si].has_frame) present_source(si);
    schedule_video_poster_static_wp(path, &m->rc_screen);
    purr_core_engine_step(&g_core, 0, g_sources[si].is_image ? 0 : 1);
    purr_log(L"purrallax-win: mon %d -> source %d (%s)\n", mon_idx, si, path);
    return 0;
}

static int apply_all_monitors_path(const wchar_t *path, int persist) {
    if (!path || !path[0]) return -1;
    wcscpy_s(g_video, ARRAYSIZE(g_video), path);
    /* Clear per-display overrides when applying globally (matches Linux 1:1!) */
    for (int i = 0; i < PURR_MAX_MONITORS; i++) {
        g_mon_assignments[i][0] = L'\0';
        if (i < g_mon_count) g_mons[i].assigned_path[0] = L'\0';
    }
    InterlockedExchange(&g_paused, 0);

    if (is_native_static_wp(path)) {
        save_orig_wallpaper_once();
        if (apply_static_desktop_wp(path, NULL, g_mode, g_arrangement_idx)) {
            purr_win_set_lockscreen_wp(path);
            close_all_sources();
            release_d3d();
            g_d3d_sleeping = 1;
            for (int i = 0; i < g_mon_count; i++) {
                g_mons[i].source_idx = -1;
                g_mons[i].is_static_native = 1;
                g_mons[i].shown = 0;
            }
            if (persist) save_config();
            update_tray_tip();
            purr_core_engine_step(&g_core, 0, 0);
            purr_log(L"purrallax-win: all monitors native static (D3D11 released) %s\n", path);
            return 0;
        }
    }

    if (wake_d3d_if_sleeping() != 0) return -1;
    int si = find_or_create_source(path);
    if (si < 0) return -1;
    for (int i = 0; i < g_mon_count; i++) {
        g_mons[i].is_static_native = 0;
        g_mons[i].source_idx = si;
        g_mons[i].shown = 0;
    }
    recompute_source_refs();
    if (persist) save_config();
    update_tray_tip();
    if (g_sources[si].has_frame) present_source(si);
    schedule_video_poster_static_wp(path, NULL);
    purr_core_engine_step(&g_core, 0, g_sources[si].is_image ? 0 : 1);
    purr_log(L"purrallax-win: all monitors -> shared source %d (%s)\n", si, path);
    return 0;
}

static void restore_all_assignments(void) {
    int any_assign = 0;
    if (g_arrangement_idx == 0) {
        for (int i = 0; i < g_mon_count; i++)
            if (g_mon_assignments[i][0] && PathFileExistsW(g_mon_assignments[i])) any_assign = 1;
    }
    if (any_assign) {
        for (int i = 0; i < g_mon_count; i++) {
            const wchar_t *p = (g_mon_assignments[i][0] && PathFileExistsW(g_mon_assignments[i]))
                               ? g_mon_assignments[i] : g_video;
            if (p && p[0] && PathFileExistsW(p)) apply_monitor_path(i, p, 0);
        }
    } else if (g_video[0] && PathFileExistsW(g_video)) {
        apply_all_monitors_path(g_video, 0);
    }
}

static int set_video(const wchar_t *path, int persist) {
    return apply_all_monitors_path(path, persist);
}

static void cmd_select_video(void) {
    wchar_t file[MAX_PATH * 4] = {0};
    OPENFILENAMEW ofn = {0}; ofn.lStructSize = sizeof(ofn); ofn.hwndOwner = g_ctrl;
    ofn.lpstrFile = file; ofn.nMaxFile = ARRAYSIZE(file);
    ofn.lpstrFilter = L"Wallpapers (*.mp4;*.mkv;*.webm;*.avi;*.mov;*.m4v;*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif)\0"
                      L"*.mp4;*.mkv;*.webm;*.avi;*.mov;*.m4v;*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif\0All files (*.*)\0*.*\0";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    ofn.lpstrTitle = L"Choose Purrallax wallpaper";
    if (GetOpenFileNameW(&ofn)) set_video(file, 1);
}

static void cmd_toggle_pause(int force_state) {
    LONG np = (force_state < 0) ? !g_paused : (force_state ? 1 : 0);
    InterlockedExchange(&g_paused, np);
    save_config(); update_tray_tip();
    purr_log(L"purrallax-win: %s\n", np ? L"paused" : L"resumed");
}

/* ------------------------------------------------------------------ Named-pipe IPC */
typedef struct { int n; RECT rc[PURR_MAX_MONITORS]; int prim[PURR_MAX_MONITORS]; } MonList;
static BOOL CALLBACK mon_list_cb(HMONITOR m, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc; (void)rc; MonList *l = (MonList *)lp;
    if (l->n >= PURR_MAX_MONITORS) return TRUE;
    MONITORINFO mi; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(m, &mi)) {
        l->rc[l->n] = mi.rcMonitor;
        l->prim[l->n] = (mi.dwFlags & MONITORINFOF_PRIMARY) ? 1 : 0;
        l->n++;
    }
    return TRUE;
}

static void pipe_write_str(HANDLE pipe, const char *s) {
    DWORD w = 0; WriteFile(pipe, s, (DWORD)strlen(s), &w, NULL);
}

static void handle_pipe_cmd(HANDLE pipe, char *line) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n')) line[--len] = 0;

    if (!strcmp(line, "state")) {
        char vid_u8[MAX_PATH * 4] = {0}, lib_u8[MAX_PATH * 4] = {0}, buf[8192];
        EnterCriticalSection(&g_cmd_lock);
        WideCharToMultiByte(CP_UTF8, 0, g_video, -1, vid_u8, sizeof(vid_u8), NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, g_library, -1, lib_u8, sizeof(lib_u8), NULL, NULL);
        _snprintf_s(buf, sizeof(buf), _TRUNCATE,
            "video=%s\nlibrary=%s\npaused=%ld\nfit=%d\ndisplay=%d\narrange=%d\nfps=%d\n"
            "autostart=%d\npause_fs=%d\npause_cov=%d\npause_bat=%d\npause_lock=%d\n"
            "static_fb=%d\ndownscale_1080p=%d\ntranslucent_bars=%d\ndynamic_blur=%d\n"
            "depth=%d\nspeed=%d\n",
            vid_u8, lib_u8, g_paused, g_mode, g_display_idx, g_arrangement_idx, g_cap_fps,
            is_autostart_enabled(), g_pause_fullscreen, g_pause_covered, g_pause_battery,
            g_pause_locked, g_static_fallback, g_downscale_1080p, g_translucent_bars,
            g_dynamic_blur, g_depth_pct, g_speed_pct);
        LeaveCriticalSection(&g_cmd_lock);
        pipe_write_str(pipe, buf);
        for (int i = 0; i < g_mon_count; i++) {
            char mpath[MAX_PATH * 4] = {0}, mline[MAX_PATH * 4 + 32];
            WideCharToMultiByte(CP_UTF8, 0, g_mon_assignments[i], -1, mpath, sizeof(mpath), NULL, NULL);
            _snprintf_s(mline, sizeof(mline), _TRUNCATE, "mon_%d=%s\n", i, mpath);
            pipe_write_str(pipe, mline);
        }
        pipe_write_str(pipe, "END\n");
    } else if (!strcmp(line, "monitors")) {
        MonList ml = {0}; EnumDisplayMonitors(NULL, NULL, mon_list_cb, (LPARAM)&ml);
        char buf[1024];
        for (int i = 0; i < ml.n; i++) {
            _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d %d %d\n",
                        ml.rc[i].right - ml.rc[i].left, ml.rc[i].bottom - ml.rc[i].top, ml.prim[i]);
            pipe_write_str(pipe, buf);
        }
        pipe_write_str(pipe, "END\n");
    } else if (!strncmp(line, "apply_mon ", 10)) {
        int midx = -1;
        char *sp = strchr(line + 10, ' ');
        if (sp) {
            midx = atoi(line + 10);
            EnterCriticalSection(&g_cmd_lock);
            g_pending_apply_mon = (midx >= 0 && midx < PURR_MAX_MONITORS) ? midx : -1;
            MultiByteToWideChar(CP_UTF8, 0, sp + 1, -1, g_pending_apply, ARRAYSIZE(g_pending_apply));
            InterlockedExchange(&g_pending_apply_flag, 1);
            LeaveCriticalSection(&g_cmd_lock);
            if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
            pipe_write_str(pipe, "OK\n");
        } else {
            pipe_write_str(pipe, "ERR\n");
        }
    } else if (!strncmp(line, "apply_all ", 10)) {
        EnterCriticalSection(&g_cmd_lock);
        g_pending_apply_mon = -1;
        MultiByteToWideChar(CP_UTF8, 0, line + 10, -1, g_pending_apply, ARRAYSIZE(g_pending_apply));
        InterlockedExchange(&g_pending_apply_flag, 1);
        LeaveCriticalSection(&g_cmd_lock);
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "apply ", 6)) {
        EnterCriticalSection(&g_cmd_lock);
        g_pending_apply_mon = -1;
        MultiByteToWideChar(CP_UTF8, 0, line + 6, -1, g_pending_apply, ARRAYSIZE(g_pending_apply));
        InterlockedExchange(&g_pending_apply_flag, 1);
        LeaveCriticalSection(&g_cmd_lock);
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strcmp(line, "pause")) {
        cmd_toggle_pause(1); if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strcmp(line, "resume")) {
        cmd_toggle_pause(0); if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strcmp(line, "toggle")) {
        cmd_toggle_pause(-1); if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strcmp(line, "reload")) {
        InterlockedExchange(&g_pending_reload, 1);
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strcmp(line, "quit")) {
        InterlockedExchange(&g_stop, 1);
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "fit ", 4)) {
        int m = atoi(line + 4); if (m < 0 || m > 2) m = 0;
        if (m != g_mode) { g_mode = m; save_config(); InterlockedExchange(&g_pending_fit, 1); }
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "display ", 8)) {
        int d = atoi(line + 8);
        if (d != g_display_idx) { g_display_idx = d; save_config(); }
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "arrange ", 8)) {
        int a = atoi(line + 8); if (a < 0 || a > 2) a = 0;
        if (a != g_arrangement_idx) {
            g_arrangement_idx = a; save_config();
            InterlockedExchange(&g_pending_reload, 1);
        }
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "fps ", 4)) {
        g_cap_fps = atoi(line + 4); save_config();
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "opt ", 4)) {
        int which = 0, val = 0;
        if (sscanf_s(line + 4, "%d %d", &which, &val) == 2) {
            int nv = val ? 1 : 0;
            switch (which) {
            case 0: set_autostart_enabled(val); break;
            case 1: g_pause_fullscreen = nv; break;
            case 2: g_pause_covered = nv; break;
            case 3: g_pause_battery = nv; break;
            case 4: g_pause_locked = nv; break;
            case 5:
                if (nv != g_static_fallback) {
                    g_static_fallback = nv;
                    if (!nv) restore_static_fallback();
                    InterlockedExchange(&g_pending_reload, 1);
                }
                break;
            case 6:
                if (nv != g_downscale_1080p) {
                    g_downscale_1080p = nv;
                    InterlockedExchange(&g_pending_reload, 1);
                }
                break;
            case 7:
                g_translucent_bars = nv;
                InterlockedExchange(&g_pending_bars, 1);
                break;
            case 8:
                g_dynamic_blur = nv;
                InterlockedExchange(&g_pending_bars, 1);
                break;
            default: break;
            }
            save_config();
            if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        }
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "parallax ", 9)) {
        int d = 45, s = 30;
        if (sscanf_s(line + 9, "%d %d", &d, &s) == 2) { g_depth_pct = d; g_speed_pct = s; save_config(); }
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "library ", 8)) {
        EnterCriticalSection(&g_cmd_lock);
        MultiByteToWideChar(CP_UTF8, 0, line + 8, -1, g_library, ARRAYSIZE(g_library));
        save_config();
        LeaveCriticalSection(&g_cmd_lock);
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "preview ", 8)) {
        InterlockedExchange(&g_preview_active, atoi(line + 8) ? 1 : 0);
        if (g_ctrl) PostMessageW(g_ctrl, WM_PURR_IPC_ACTION, 0, 0);
        pipe_write_str(pipe, "OK\n");
    } else if (!strcmp(line, "widgets_reload")) {
        purr_win_widgets_reload();
        pipe_write_str(pipe, "OK\n");
    } else if (!strncmp(line, "widgets_edit ", 13)) {
        purr_win_widgets_set_edit(atoi(line + 13) ? 1 : 0);
        pipe_write_str(pipe, "OK\n");
    } else {
        pipe_write_str(pipe, "ERR\n");
    }
}

static DWORD WINAPI ipc_server_thread(LPVOID arg) {
    (void)arg;
    while (!g_stop) {
        OVERLAPPED ov = {0};
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        HANDLE pipe = CreateNamedPipeW(
            PURR_PIPE_NAME, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            4, 16384, 4096, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) { if (ov.hEvent) CloseHandle(ov.hEvent); Sleep(200); continue; }
        BOOL conn = ConnectNamedPipe(pipe, &ov);
        if (!conn && GetLastError() == ERROR_IO_PENDING) {
            HANDLE waits[2] = { g_ipc_stop_evt, ov.hEvent };
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (wr == WAIT_OBJECT_0) {
                CancelIoEx(pipe, &ov); CloseHandle(pipe); CloseHandle(ov.hEvent); break;
            }
        }
        CloseHandle(ov.hEvent);
        char buf[4096]; DWORD read = 0;
        if (ReadFile(pipe, buf, sizeof(buf) - 1, &read, NULL) && read > 0) {
            buf[read] = 0;
            handle_pipe_cmd(pipe, buf);
            FlushFileBuffers(pipe);
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    return 0;
}

/* ------------------------------------------------------------------ control / CLI */
static void do_command(UINT cmd) {
    switch (cmd) {
    case PURR_CMD_STUDIO: launch_studio(); break;
    case PURR_CMD_SELECT: cmd_select_video(); break;
    case PURR_CMD_PAUSE:  cmd_toggle_pause(1); break;
    case PURR_CMD_RESUME: cmd_toggle_pause(0); break;
    case PURR_CMD_TOGGLE: cmd_toggle_pause(-1); break;
    case PURR_CMD_RELOAD: InterlockedExchange(&g_pending_reload, 1); break;
    case PURR_CMD_QUIT:   InterlockedExchange(&g_stop, 1); PostQuitMessage(0); break;
    default: break;
    }
}

static LRESULT CALLBACK ctrl_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (WM_PURR_CMD && msg == WM_PURR_CMD) { do_command((UINT)wp); return 0; }
    if (g_tray_recreate_msg && msg == g_tray_recreate_msg) {
        g_tray_added = 0; add_tray_icon(0);
        /* Explorer restarted: allow TAP to re-attach cleanly to the new Explorer PID! */
        g_tap_active = 0;
        if (g_translucent_bars || g_dynamic_blur) InterlockedExchange(&g_pending_bars, 1);
        return 0;
    }
    switch (msg) {
    case WM_PURR_IPC_ACTION: return 0;
    case WM_TIMER:
        if (wp == PURR_TIMER_BAR || wp == PURR_TIMER_BAR2) {
            KillTimer(hwnd, wp);
            if (g_translucent_bars || g_dynamic_blur) {
                int mode = purr_core_bar_accent_mode(g_translucent_bars, g_dynamic_blur);
                if (mode > 0) reapply_taskbars_only(mode);
            }
        }
        return 0;
    case PURR_TRAY_MSG:
        switch (LOWORD(lp)) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK: launch_studio(); return 0;
        case WM_RBUTTONUP: {
            /* Exact 1:1 match to Linux tray/purrallax_tray.c + native Win10/11 dark menu theme */
            int edit_on = purr_win_widgets_get_edit();
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, PURR_MENU_STUDIO, L"Open Purrallax Studio");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, PURR_MENU_PAUSE, g_paused ? L"Resume Wallpaper" : L"Pause Wallpaper");
            AppendMenuW(menu, MF_STRING | (edit_on ? MF_CHECKED : 0), PURR_MENU_EDIT, L"Edit Widgets Mode");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, PURR_MENU_QUIT, L"Stop & Quit Purrallax");
            POINT pt; GetCursorPos(&pt); SetForegroundWindow(hwnd);
            UINT id = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd, NULL);
            PostMessageW(hwnd, WM_NULL, 0, 0); DestroyMenu(menu);
            if (id == PURR_MENU_STUDIO) launch_studio();
            else if (id == PURR_MENU_PAUSE) cmd_toggle_pause(-1);
            else if (id == PURR_MENU_EDIT) purr_win_widgets_set_edit(edit_on ? 0 : 1);
            else if (id == PURR_MENU_QUIT) { InterlockedExchange(&g_stop, 1); PostQuitMessage(0); }
            return 0;
        }
        default: break;
        }
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (LOWORD(wp) == WTS_SESSION_LOCK) g_locked = 1;
        else if (LOWORD(wp) == WTS_SESSION_UNLOCK) g_locked = 0;
        return 0;
    case WM_DISPLAYCHANGE: InterlockedExchange(&g_reattach, 1); return 0;
    case WM_CLOSE: case WM_DESTROY: InterlockedExchange(&g_stop, 1); remove_tray_icon(); PostQuitMessage(0); return 0;
    default: return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void register_classes(void) {
    WNDCLASSEXW wc = {0}; wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = host_wndproc; wc.hInstance = g_inst;
    wc.lpszClassName = L"PurrallaxWinHost"; wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    RegisterClassExW(&wc);
    wc.lpfnWndProc = ctrl_wndproc; wc.lpszClassName = L"PurrallaxWinControl";
    RegisterClassExW(&wc);
}

static int parse_cmd_or_forward(int argc, wchar_t **argv) {
    UINT cmd = 0;
    if (argc >= 2) {
        if (!wcscmp(argv[1], L"--studio") || !wcscmp(argv[1], L"--gui")) cmd = PURR_CMD_STUDIO;
        else if (!wcscmp(argv[1], L"--select")) cmd = PURR_CMD_SELECT;
        else if (!wcscmp(argv[1], L"--pause")) cmd = PURR_CMD_PAUSE;
        else if (!wcscmp(argv[1], L"--resume")) cmd = PURR_CMD_RESUME;
        else if (!wcscmp(argv[1], L"--toggle")) cmd = PURR_CMD_TOGGLE;
        else if (!wcscmp(argv[1], L"--reload")) cmd = PURR_CMD_RELOAD;
        else if (!wcscmp(argv[1], L"--quit")) cmd = PURR_CMD_QUIT;
        else if (!wcscmp(argv[1], L"--status")) {
            HWND r = FindWindowW(L"PurrallaxWinControl", NULL);
            purr_log(L"purrallax-win: %s\n", r ? L"running" : L"not running");
            return 1;
        }
    }
    if (cmd) {
        HWND r = FindWindowW(L"PurrallaxWinControl", NULL);
        if (r) { PostMessageW(r, WM_PURR_CMD, (WPARAM)cmd, 0); return 1; }
        if (cmd != PURR_CMD_SELECT && cmd != PURR_CMD_STUDIO) return 1;
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show) {
    (void)prev; (void)cmdline; (void)show;
    /* CRITICAL for multi-monitor mixed-DPI (e.g. 125% laptop + 100% external): use exact physical pixels! */
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_inst = inst;
    InitializeCriticalSection(&g_cmd_lock);
    init_paths(); load_config();
    WM_PURR_CMD = RegisterWindowMessageW(L"PurrallaxWinCommand");
    g_tray_recreate_msg = RegisterWindowMessageW(L"TaskbarCreated");

    int argc = 0; wchar_t **raw = CommandLineToArgvW(GetCommandLineW(), &argc);
    wchar_t *args[16]; int argn = 0, select_on_start = 0;
    for (int i = 1; i < argc; i++) {
        if (!wcscmp(raw[i], L"--console") || !wcscmp(raw[i], L"-v")) { AttachConsole(ATTACH_PARENT_PROCESS); g_console = 1; continue; }
        if (!wcscmp(raw[i], L"--tray-only") || !wcscmp(raw[i], L"--no-gui")) { g_tray_only = 1; continue; }
        if (!wcscmp(raw[i], L"--status")) { AttachConsole(ATTACH_PARENT_PROCESS); g_console = 1; }
        if (!wcscmp(raw[i], L"--select")) select_on_start = 1;
        if (argn < 15) args[++argn] = raw[i];
    }
    args[0] = argc > 0 ? raw[0] : L"purrallax-win.exe";
    if (parse_cmd_or_forward(argn + 1, args)) { if (raw) LocalFree(raw); return 0; }

    g_mutex = CreateMutexW(NULL, TRUE, L"Local\\PurrallaxWinHost");
    if (g_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND r = FindWindowW(L"PurrallaxWinControl", NULL);
        if (r) PostMessageW(r, WM_PURR_CMD, (WPARAM)PURR_CMD_STUDIO, 0);
        if (raw) LocalFree(raw); return 0;
    }

    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) SetProcessDPIAware();
    /* Enable native Windows 10/11 dark mode for tray popup menu (matches Linux monochrome dark tray) */
    {
        HMODULE uxt = LoadLibraryW(L"uxtheme.dll");
        if (uxt) {
            typedef int (WINAPI *PFN_SetPreferredAppMode)(int);
            typedef void (WINAPI *PFN_FlushMenuThemes)(void);
            PFN_SetPreferredAppMode pMode = (PFN_SetPreferredAppMode)GetProcAddress(uxt, MAKEINTRESOURCEA(135));
            PFN_FlushMenuThemes pFlush = (PFN_FlushMenuThemes)GetProcAddress(uxt, MAKEINTRESOURCEA(136));
            if (pMode) pMode(2 /* ForceDark */);
            if (pFlush) pFlush();
        }
    }
    register_classes();

    g_ctrl = CreateWindowExW(0, L"PurrallaxWinControl", L"Purrallax", 0, 0, 0, 0, 0, NULL, NULL, g_inst, NULL);
    if (!g_ctrl) { if (raw) LocalFree(raw); return 1; }
    WTSRegisterSessionNotification(g_ctrl, NOTIFY_FOR_THIS_SESSION);
    add_tray_icon(1);

    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED))) { remove_tray_icon(); if (raw) LocalFree(raw); return 2; }
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) { CoUninitialize(); remove_tray_icon(); if (raw) LocalFree(raw); return 3; }

    g_ipc_stop_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_ipc_thread = CreateThread(NULL, 0, ipc_server_thread, NULL, 0, NULL);
    purr_win_widgets_start();

    blood_thread_enter();
    purr_core_engine_init(&g_core);
    if (g_translucent_bars || g_dynamic_blur) apply_taskbar_appearance(0);

    /* At Windows login, Explorer/Progman/WorkerW or DXGI may not be ready yet.
       Retry cleanly instead of silently exiting! */
    int ready = 0;
    int max_tries = g_tray_only ? 30 : 4;
    for (int try_i = 0; try_i < max_tries && !g_stop; try_i++) {
        if (!g_dev && init_d3d() != 0) {
            MSG m; while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) g_stop = 1; TranslateMessage(&m); DispatchMessageW(&m); }
            Sleep(500);
            continue;
        }
        if (create_desktop_windows() == 0) { ready = 1; break; }
        MSG m; while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) g_stop = 1; TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(500);
    }
    if (!ready) goto cleanup;

    if (argn >= 1 && select_on_start) cmd_select_video();
    else if (argn >= 1) {
        g_cap_fps = (argn >= 2) ? _wtoi(args[2]) : g_cap_fps;
        if (g_cap_fps < 0 || g_cap_fps > 240) g_cap_fps = 60;
        set_video(args[1], 0);
    } else {
        restore_all_assignments();
    }
    cleanup_old_v2_cache();
    trim_ws_proc();
    if (raw) { LocalFree(raw); raw = NULL; }

    if (!g_tray_only) launch_studio();

    LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
    g_qpc_freq = (double)freq.QuadPart;

    int was_fs = 0, was_bat = on_battery_power(), was_lock = g_locked, was_cov = 0, was_global_hold = 0, global_trimmed = 0;
    int fs = 0, bat = was_bat, cov = 0;
    ULONGLONG last_poll_ms = 0, hold_since_ms = 0;
    const ULONGLONG PURR_SUSPEND_GRACE_MS = 3000;
    MSG msg;

    while (!g_stop) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) InterlockedExchange(&g_stop, 1);
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (g_stop) break;

        /* Handle IPC-marshalled commands on main thread */
        if (InterlockedExchange(&g_pending_apply_flag, 0)) {
            wchar_t path[MAX_PATH * 4];
            int midx = -1;
            EnterCriticalSection(&g_cmd_lock);
            wcscpy_s(path, ARRAYSIZE(path), g_pending_apply);
            midx = g_pending_apply_mon;
            LeaveCriticalSection(&g_cmd_lock);
            if (midx >= 0 && g_arrangement_idx == 0) apply_monitor_path(midx, path, 1);
            else apply_all_monitors_path(path, 1);
            last_poll_ms = 0;
        }
        if (InterlockedExchange(&g_ds_ready, 0)) {
            wchar_t rs[MAX_PATH * 4], ro[MAX_PATH * 4];
            EnterCriticalSection(&g_cmd_lock);
            wcscpy_s(rs, ARRAYSIZE(rs), g_ds_ready_src);
            wcscpy_s(ro, ARRAYSIZE(ro), g_ds_ready_out);
            LeaveCriticalSection(&g_cmd_lock);
            if (g_downscale_1080p && PathFileExistsW(ro)) {
                for (int si = 0; si < PURR_MAX_MONITORS; si++) {
                    PurrSource *src = &g_sources[si];
                    if (!src->active || src->is_image || _wcsicmp(src->path, rs) != 0) continue;
                    if (src->reader) { IMFSourceReader_Release(src->reader); src->reader = NULL; }
                    IMFSourceReader *r = open_video_reader(ro, src);
                    if (r) {
                        src->reader = r; src->reader_suspended = 0; src->resume_ts = 0; src->has_frame = 0;
                        reset_source_pacing(src);
                        wcscpy_s(src->active_path, ARRAYSIZE(src->active_path), ro);
                        purr_log(L"purrallax-win: source %d switched to 1080p cache %s\n", si, ro);
                    }
                }
            }
        }
        if (InterlockedExchange(&g_pending_reload, 0)) {
            close_all_sources();
            restore_all_assignments();
        }
        if (InterlockedExchange(&g_reattach, 0)) {
            g_rebuilding = 1; destroy_monitors(); if (g_dev) create_desktop_windows(); g_rebuilding = 0;
            purr_core_engine_step(&g_core, 7, (uint64_t)g_mon_count);
            if (any_source_has_frame() && !g_d3d_sleeping) {
                /* Rebind monitors to existing active sources without disturbing playback! */
                restore_all_assignments();
                present_current();
            } else if (!g_d3d_sleeping) {
                restore_all_assignments();
            }
            if (g_translucent_bars || g_dynamic_blur) apply_taskbar_appearance(0);
            last_poll_ms = 0;
        }
        if (InterlockedExchange(&g_pending_fit, 0)) {
            if (any_source_has_frame() && !g_d3d_sleeping) present_current();
            for (int i = 0; i < g_mon_count; i++) {
                if (g_mons[i].is_static_native && g_mons[i].assigned_path[0])
                    apply_static_desktop_wp(g_mons[i].assigned_path, &g_mons[i].rc_screen, g_mode, 0);
            }
            if (!has_any_d3d_monitor() && g_video[0] && is_native_static_wp(g_video))
                apply_static_desktop_wp(g_video, NULL, g_mode, g_arrangement_idx);
        }
        if (InterlockedExchange(&g_pending_bars, 0)) {
            apply_taskbar_appearance(0);
        }

        /* Re-attach TAP cleanly only if Explorer restarted (new Shell_TrayWnd HWND). */
        ULONGLONG now_ms = GetTickCount64();
        static HWND last_tray_hwnd = NULL;
        if (g_translucent_bars || g_dynamic_blur) {
            HWND cur_tray = FindWindowW(L"Shell_TrayWnd", NULL);
            if (cur_tray && cur_tray != last_tray_hwnd) {
                last_tray_hwnd = cur_tray;
                apply_taskbar_appearance(0);
            }
        } else {
            last_tray_hwnd = NULL;
        }
        if (now_ms - last_poll_ms >= 500) {
            last_poll_ms = now_ms;
            cov = update_occlusion_and_fs(&fs);
            bat = on_battery_power();
        }

        int actions = 0;
        if (fs != was_fs) { actions |= purr_core_engine_step(&g_core, 3, (uint64_t)fs); was_fs = fs; }
        if (bat != was_bat) { actions |= purr_core_engine_step(&g_core, 6, (uint64_t)bat); was_bat = bat; }
        if (g_locked != was_lock) { actions |= purr_core_engine_step(&g_core, 5, (uint64_t)g_locked); was_lock = g_locked; }
        if (cov != was_cov) { actions |= purr_core_engine_step(&g_core, 4, (uint64_t)cov); was_cov = cov; }

        int global_pause = is_auto_paused();
        int has_d3d = has_any_d3d_monitor();
        int all_imgs = all_d3d_sources_images();

        /* Compute per-source visibility: a source pauses ONLY when ALL monitors displaying it are covered/fs! */
        int active_video_sources = 0;
        int any_src_playing = 0;
        int any_src_pending_first = 0;
        for (int si = 0; si < PURR_MAX_MONITORS; si++) {
            PurrSource *src = &g_sources[si];
            if (!src->active || src->is_image) continue;
            active_video_sources++;
            int vis = 0;
            for (int mi = 0; mi < g_mon_count; mi++) {
                PurrSurface *m = &g_mons[mi];
                if (m->is_static_native || m->source_idx != si) continue;
                int m_hold = global_pause || (g_pause_fullscreen && m->fullscreen) || (g_pause_covered && m->covered);
                if (!m_hold || g_preview_active) vis = 1;
            }
            if (!src->has_frame && src->reader) { vis = 1; any_src_pending_first = 1; }
            if (vis) any_src_playing = 1;
        }

        if (!has_d3d || all_imgs || (active_video_sources > 0 && !any_src_playing && !any_src_pending_first)) {
            if (!was_global_hold) {
                if (any_source_has_frame() && !g_d3d_sleeping) present_current();
                hold_since_ms = now_ms;
                was_global_hold = 1;
                global_trimmed = 0;
            }
            /* Keep hardware decoder alive for a short 3s grace period so quick Alt+Tab or brief
             * fullscreen/tray toggles resume instantaneously on the exact next frame with ZERO
             * seek, keyframe jump, or stutter. Long pauses still drop WS to ~15 MB! */
            if (!all_imgs && has_d3d && !global_trimmed && (now_ms - hold_since_ms >= PURR_SUSPEND_GRACE_MS)) {
                suspend_all_decoders_and_trim();
                global_trimmed = 1;
            }
            MsgWaitForMultipleObjects(0, NULL, FALSE, g_d3d_sleeping ? 1000 : (global_trimmed ? 500 : 250), QS_ALLINPUT);
            continue;
        }

        if (was_global_hold) {
            was_global_hold = 0;
            global_trimmed = 0;
            if (g_d3d_sleeping) { wake_d3d_if_sleeping(); restore_all_assignments(); }
        }

        /* Decode & present each active video source independently (1 shared source = 0 overhead!) */
        int allow_sleep = (active_video_sources == 1);
        int did_work = 0;
        for (int si = 0; si < PURR_MAX_MONITORS; si++) {
            PurrSource *src = &g_sources[si];
            if (!src->active || src->is_image) continue;

            int vis = 0;
            for (int mi = 0; mi < g_mon_count; mi++) {
                PurrSurface *m = &g_mons[mi];
                if (m->is_static_native || m->source_idx != si) continue;
                int m_hold = global_pause || (g_pause_fullscreen && m->fullscreen) || (g_pause_covered && m->covered);
                if (!m_hold || g_preview_active) vis = 1;
            }
            if (!src->has_frame && src->reader) vis = 1;

            if (!vis) {
                if (!src->was_hold) {
                    if (src->has_frame) present_source(si);
                    src->was_hold = 1;
                    src->hold_start_ms = now_ms;
                }
                if (src->reader && (now_ms - src->hold_start_ms >= PURR_SUSPEND_GRACE_MS)) {
                    suspend_source_decoder(src);
                }
                continue;
            }
            if (src->was_hold) {
                src->was_hold = 0;
                src->hold_start_ms = 0;
                /* If reader stayed open across the brief grace window, reset pacing so the very
                 * next sequential frame plays immediately at 1.0x speed with zero jump. */
                if (src->reader && src->skip_until_ts == 0) {
                    reset_source_pacing(src);
                }
            }
            if (!src->reader && src->path[0]) {
                const wchar_t *rp = src->active_path[0] ? src->active_path : src->path;
                IMFSourceReader *r = open_video_reader(rp, src);
                if (r) {
                    src->reader = r; src->reader_suspended = 0;
                    if (src->resume_ts > 0) {
                        /* SetCurrentPosition lands on the preceding keyframe (often 2-8s earlier).
                         * Keep showing the frozen paused frame in src->upload while silently
                         * decoding forward until ts catches up to skip_until_ts! */
                        src->skip_until_ts = src->resume_ts;
                        src->skip_count = 0;
                        PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = src->resume_ts;
                        IMFSourceReader_SetCurrentPosition(src->reader, &GUID_NULL, &pos);
                        PropVariantClear(&pos);
                    } else {
                        src->skip_until_ts = 0;
                        src->skip_count = 0;
                        reset_source_pacing(src);
                    }
                    purr_log(L"purrallax-win: resumed source %d (ts=%.2fs)\n", si, (double)src->resume_ts / 10000000.0);
                }
            }
            if (!src->reader) continue;

            if (!allow_sleep && src->skip_until_ts == 0) {
                /* Multi-video mode: non-blocking check if it's time for this source's next frame */
                LARGE_INTEGER qpc; QueryPerformanceCounter(&qpc);
                double now = ((double)qpc.QuadPart - src->qpc_start) / g_qpc_freq;
                double fps = src->src_fps > 1.0 ? src->src_fps : 30.0;
                if (g_cap_fps > 0 && (double)g_cap_fps < fps) fps = (double)g_cap_fps;
                if (src->has_frame && src->last_present >= 0.0 && (now - src->last_present) < (0.85 / fps))
                    continue;
            }

            did_work = 1;
            int batch = (src->skip_until_ts > 0) ? 8 : 1;
            for (int bi = 0; bi < batch && src->reader; bi++) {
                DWORD sidx = 0, flags = 0; LONGLONG ts = 0; IMFSample *sample = NULL;
                HRESULT hr = IMFSourceReader_ReadSample(src->reader, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &sidx, &flags, &ts, &sample);
                if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                    PROPVARIANT pos; PropVariantInit(&pos); pos.vt = VT_I8; pos.hVal.QuadPart = 0;
                    IMFSourceReader_SetCurrentPosition(src->reader, &GUID_NULL, &pos); PropVariantClear(&pos);
                    if (sample) IMFSample_Release(sample);
                    src->resume_ts = 0; src->skip_until_ts = 0; src->skip_count = 0;
                    reset_source_pacing(src);
                    break;
                }
                if (FAILED(hr)) {
                    if (sample) IMFSample_Release(sample);
                    purr_log(L"purrallax-win: ReadSample transient hr=0x%08lX on src %d, reopening\n", (unsigned long)hr, si);
                    IMFSourceReader_Release(src->reader);
                    src->reader = NULL;
                    src->reader_suspended = 1;
                    src->skip_until_ts = 0; src->skip_count = 0;
                    Sleep(40);
                    break;
                }
                if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
                    if (src->skip_until_ts == 0) release_source_tex(src);
                    query_media_type(src->reader, &src->vid_w, &src->vid_h, &src->stride, &src->src_fps);
                    src->flip_v = (src->stride < 0) ? 1 : 0;
                    if (src->skip_until_ts == 0) reset_source_pacing(src);
                }
                if (!sample) continue;
                if (src->skip_until_ts > 0) {
                    if (ts >= 0 && ts < src->skip_until_ts - 150000LL && src->skip_count < 300) {
                        src->skip_count++;
                        IMFSample_Release(sample);
                        continue;
                    }
                    /* Caught up to exact paused frame! */
                    src->skip_until_ts = 0;
                    src->skip_count = 0;
                    reset_source_pacing(src);
                }
                if (ts >= 0) src->resume_ts = ts;
                IMFMediaBuffer *buf = NULL;
                if (SUCCEEDED(IMFSample_GetBufferByIndex(sample, 0, &buf)) && buf) {
                    int presented = 0;
                    IMFDXGIBuffer *db = NULL;
                    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &IID_IMFDXGIBuffer, (void **)&db)) && db) {
                        ID3D11Texture2D *tex = NULL; UINT sub = 0;
                        if (SUCCEEDED(IMFDXGIBuffer_GetResource(db, &IID_ID3D11Texture2D, (void **)&tex)) && tex &&
                            SUCCEEDED(IMFDXGIBuffer_GetSubresourceIndex(db, &sub))) {
                            D3D11_TEXTURE2D_DESC td; ID3D11Texture2D_GetDesc(tex, &td);
                            UINT bw = td.Width, bh = td.Height;
                            if (td.Format == DXGI_FORMAT_NV12) { bw &= ~1u; bh &= ~1u; }
                            if (!pace_source_frame(src, ts, allow_sleep)) {
                                presented = 1;
                            } else if (td.Format == DXGI_FORMAT_NV12 &&
                                       (td.BindFlags & D3D11_BIND_SHADER_RESOURCE) &&
                                       bind_source_direct_nv12(src, tex, sub, bw, bh) == 0) {
                                int first = !src->has_frame; src->has_frame = 1;
                                if (first) purr_log(L"purrallax-win: src %d first direct-srv %ux%u\n", si, bw, bh);
                                present_source(si);
                                presented = 1;
                            } else if (ensure_source_tex_fmt(src, bw, bh, td.Format) == 0) {
                                release_source_direct_srv(src);
                                D3D11_BOX box = { 0, 0, 0, bw, bh, 1 };
                                ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)src->upload, 0, 0, 0, 0, (ID3D11Resource *)tex, sub, &box);
                                int first = !src->has_frame; src->has_frame = 1;
                                if (first) purr_log(L"purrallax-win: src %d first gpu frame %ux%u\n", si, bw, bh);
                                present_source(si);
                                presented = 1;
                            }
                        }
                        if (tex) ID3D11Texture2D_Release(tex);
                        IMFDXGIBuffer_Release(db);
                    }
                    if (!presented) {
                        BYTE *data = NULL; DWORD mx = 0, cl = 0;
                        if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &data, &mx, &cl)) && data) {
                            LONG st = src->stride ? src->stride : (LONG)(src->vid_w * 4);
                            UINT pitch = (UINT)(st < 0 ? -st : st);
                            if (src->vid_w && src->vid_h && pitch >= src->vid_w * 4 && cl >= pitch * src->vid_h) {
                                if (pace_source_frame(src, ts, allow_sleep) && ensure_source_tex_fmt(src, src->vid_w, src->vid_h, DXGI_FORMAT_B8G8R8A8_UNORM) == 0) {
                                    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)src->upload, 0, NULL, data, pitch, 0);
                                    src->has_frame = 1;
                                    present_source(si);
                                }
                            }
                            IMFMediaBuffer_Unlock(buf);
                        }
                    }
                    IMFMediaBuffer_Release(buf);
                }
                IMFSample_Release(sample);
                break;
            }
        }
        if (!allow_sleep && !did_work) {
            MsgWaitForMultipleObjects(0, NULL, FALSE, 4, QS_ALLINPUT);
        }
    }

cleanup:
    purr_win_widgets_stop();
    if (raw) LocalFree(raw);
    InterlockedExchange(&g_stop, 1);
    if (g_ipc_stop_evt) SetEvent(g_ipc_stop_evt);
    if (g_ipc_thread) { WaitForSingleObject(g_ipc_thread, 1500); CloseHandle(g_ipc_thread); }
    if (g_ipc_stop_evt) CloseHandle(g_ipc_stop_evt);
    close_all_sources();
    release_d3d();
    apply_taskbar_appearance(1);
    WTSUnRegisterSessionNotification(g_ctrl);
    blood_thread_leave();
    MFShutdown();
    CoUninitialize();
    remove_tray_icon();
    if (g_ctrl) DestroyWindow(g_ctrl);
    if (g_mutex) { ReleaseMutex(g_mutex); CloseHandle(g_mutex); }
    DeleteCriticalSection(&g_cmd_lock);
    return 0;
}
#endif
