/* SPDX-License-Identifier: MIT
 * Native Windows backend for ui/clay/purr_sys.h (zero GLib/libcurl/json-glib/GTK!).
 * Uses built-in Win32 + WinHTTP (TLS 1.2/1.3) + BCrypt SHA-256 + Shell thumbnails +
 * named pipe IPC (\\.\pipe\purrallax-win) + vendored stb_image.h.
 */
#define COBJMACROS
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <time.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_ONLY_GIF
#include "../stb/stb_image.h"

#include "../purr_sys.h"
#include "../../../windows/ipc_proto.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

#define DEFAULT_COMM_URL    "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json"
#define DEFAULT_WIDGETS_URL "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/widgets/index.json"

static void scopy(char *dst, size_t sz, const char *src) {
    if (!dst || sz == 0) return;
    g_strlcpy(dst, src ? src : "", sz);
}

static void u8_to_w(const char *s, wchar_t *w, size_t cap) {
    if (!w || cap == 0) return;
    w[0] = L'\0';
    if (!s || !s[0]) return;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, (int)cap);
}

static void w_to_u8(const wchar_t *w, char *s, size_t cap) {
    if (!s || cap == 0) return;
    s[0] = '\0';
    if (!w || !w[0]) return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, (int)cap, NULL, NULL);
}

static void sanitize_str(const char *in, char *out, size_t sz) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < sz; i++) {
        unsigned char c = (unsigned char)in[i];
        out[j++] = (isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_';
    }
    out[j] = '\0';
}

static void url_enc(const char *in, char *out, size_t sz) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 4 < sz; i++) {
        unsigned char c = (unsigned char)in[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out[j++] = (char)c;
        else if (c == ' ') out[j++] = '+';
        else { out[j++] = '%'; out[j++] = hex[c >> 4]; out[j++] = hex[c & 15]; }
    }
    out[j] = '\0';
}

static void html_unesc(char *s) {
    if (!s) return;
    char *r = s, *w = s;
    while (*r) {
        if (*r == '&') {
            if (!strncmp(r, "&amp;", 5)) { *w++ = '&'; r += 5; continue; }
            if (!strncmp(r, "&quot;", 6)) { *w++ = '"'; r += 6; continue; }
            if (!strncmp(r, "&#39;", 5) || !strncmp(r, "&apos;", 6)) { *w++ = '\''; r += (r[1] == '#' ? 5 : 6); continue; }
            if (!strncmp(r, "&lt;", 4)) { *w++ = '<'; r += 4; continue; }
            if (!strncmp(r, "&gt;", 4)) { *w++ = '>'; r += 4; continue; }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

/* ---------------- Paths & Config (%APPDATA%\Purrallax\purrallax.cfg) ---------------- */
void purr_sys_get_paths(char *config_dir, size_t csz, char *daemon_cwd, size_t dsz, char *bin_dir, size_t bsz) {
    char appdata[MAX_PATH] = "";
    GetEnvironmentVariableA("APPDATA", appdata, sizeof(appdata));
    if (!appdata[0]) scopy(appdata, sizeof(appdata), g_get_home_dir());
    if (config_dir && csz > 0) snprintf(config_dir, csz, "%s\\Purrallax", appdata);

    char self[MAX_PATH] = "";
    GetModuleFileNameA(NULL, self, sizeof(self));
    char *sl = strrchr(self, '\\');
    if (sl) *sl = '\0';
    if (bin_dir && bsz > 0) scopy(bin_dir, bsz, self);
    if (daemon_cwd && dsz > 0) snprintf(daemon_cwd, dsz, "%s\\Purrallax", appdata);
}

static void get_cfg_path_w(wchar_t *out, size_t cap) {
    char cfg_dir[512], p[640];
    purr_sys_get_paths(cfg_dir, sizeof(cfg_dir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cfg_dir, 0755);
    snprintf(p, sizeof(p), "%s\\purrallax.cfg", cfg_dir);
    u8_to_w(p, out, cap);
}

static void ensure_host_running(void) {
    if (FindWindowW(L"PurrallaxWinControl", NULL)) return;
    char bin_dir[MAX_PATH] = "";
    purr_sys_get_paths(NULL, 0, NULL, 0, bin_dir, sizeof(bin_dir));
    char host[MAX_PATH + 32];
    snprintf(host, sizeof(host), "%s\\purrallax-win.exe", bin_dir);
    if (!g_file_test(host, G_FILE_TEST_IS_REGULAR)) return;
    wchar_t whost[MAX_PATH + 32], wcmd[MAX_PATH + 64], wdir[MAX_PATH];
    u8_to_w(host, whost, MAX_PATH + 32);
    u8_to_w(bin_dir, wdir, MAX_PATH);
    _snwprintf_s(wcmd, ARRAYSIZE(wcmd), _TRUNCATE, L"\"%s\" --tray-only", whost);
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = { 0 };
    if (CreateProcessW(NULL, wcmd, NULL, NULL, FALSE, 0, NULL, wdir, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        for (int i = 0; i < 25; i++) {
            if (WaitNamedPipeW(PURR_PIPE_NAME, 60)) break;
            Sleep(40);
        }
    }
}

static bool pipe_call(const char *cmd, char *resp, size_t resp_sz) {
    if (resp && resp_sz > 0) resp[0] = '\0';
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 3; tries++) {
        pipe = CreateFileW(PURR_PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (pipe != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(PURR_PIPE_NAME, 250);
        else break;
    }
    if (pipe == INVALID_HANDLE_VALUE) return false;
    char msg[1200];
    snprintf(msg, sizeof(msg), "%s\n", cmd);
    DWORD wr = 0;
    BOOL ok = WriteFile(pipe, msg, (DWORD)strlen(msg), &wr, NULL);
    if (ok && resp && resp_sz > 1) {
        size_t total = 0;
        char buf[1024]; DWORD rd = 0;
        while (ReadFile(pipe, buf, sizeof(buf) - 1, &rd, NULL) && rd > 0) {
            size_t cp = rd < (resp_sz - 1 - total) ? rd : (resp_sz - 1 - total);
            memcpy(resp + total, buf, cp);
            total += cp;
            resp[total] = '\0';
            if (strstr(resp, "END\n") || strstr(resp, "OK\n")) break;
        }
    }
    CloseHandle(pipe);
    return ok != FALSE;
}

void purr_cfg_init(PurrConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir), "%s\\Videos\\Purrallax", g_get_home_dir());
    g_mkdir_with_parents(cfg->wallpaper_dir, 0755);
    scopy(cfg->author, sizeof(cfg->author), g_get_user_name());
    scopy(cfg->fit, sizeof(cfg->fit), "Fill");
    scopy(cfg->arrangement, sizeof(cfg->arrangement), "Per display");
    cfg->display_idx = -1;
    scopy(cfg->fps_cap, sizeof(cfg->fps_cap), "Auto");
    cfg->pause_fullscreen = cfg->pause_covered = cfg->pause_battery = cfg->static_fallback = true;
    cfg->pause_locked = false;
    cfg->downscale_1080p = true;
    cfg->depth = 45;
    cfg->speed = 30;
    scopy(cfg->community_url, sizeof(cfg->community_url), DEFAULT_COMM_URL);
    cfg->display_assignments = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    cfg->orig_background = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

void purr_cfg_free(PurrConfig *cfg) {
    if (cfg->display_assignments) { g_hash_table_destroy(cfg->display_assignments); cfg->display_assignments = NULL; }
    if (cfg->orig_background) { g_hash_table_destroy(cfg->orig_background); cfg->orig_background = NULL; }
}

static bool is_autostart_win(void) {
    HKEY key = NULL; int on = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        wchar_t val[MAX_PATH * 4]; DWORD sz = sizeof(val), type = 0;
        if (RegQueryValueExW(key, L"Purrallax", NULL, &type, (BYTE *)val, &sz) == ERROR_SUCCESS && type == REG_SZ) on = 1;
        RegCloseKey(key);
    }
    if (on && RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        BYTE st[16] = {0}; DWORD sz = sizeof(st), type = 0;
        if (RegQueryValueExW(key, L"Purrallax", NULL, &type, st, &sz) == ERROR_SUCCESS && sz >= 1 && (st[0] & 0x01)) on = 0;
        RegCloseKey(key);
    }
    return on != 0;
}

void purr_cfg_sync_autostart(bool enabled) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        if (enabled) {
            char bin_dir[MAX_PATH] = "";
            purr_sys_get_paths(NULL, 0, NULL, 0, bin_dir, sizeof(bin_dir));
            wchar_t wdir[MAX_PATH], wcmd[MAX_PATH + 32];
            u8_to_w(bin_dir, wdir, MAX_PATH);
            _snwprintf_s(wcmd, ARRAYSIZE(wcmd), _TRUNCATE, L"\"%s\\purrallax-win.exe\" --tray-only", wdir);
            RegSetValueExW(key, L"Purrallax", 0, REG_SZ, (const BYTE *)wcmd, (DWORD)((wcslen(wcmd) + 1) * sizeof(wchar_t)));
        } else {
            RegDeleteValueW(key, L"Purrallax");
        }
        RegCloseKey(key);
    }
    if (enabled && RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run", 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, L"Purrallax");
        RegCloseKey(key);
    }
}

void purr_cfg_load(PurrConfig *cfg) {
    wchar_t p[640], wv[1024];
    get_cfg_path_w(p, ARRAYSIZE(p));
    GetPrivateProfileStringW(L"Purrallax", L"video", L"", wv, ARRAYSIZE(wv), p);
    w_to_u8(wv, cfg->last_media, sizeof(cfg->last_media));
    if (cfg->last_media[0]) scopy(cfg->last_kind, sizeof(cfg->last_kind), purr_is_video_ext(cfg->last_media) ? "video" : "static");
    GetPrivateProfileStringW(L"Purrallax", L"library", L"", wv, ARRAYSIZE(wv), p);
    if (wv[0]) w_to_u8(wv, cfg->wallpaper_dir, sizeof(cfg->wallpaper_dir));
    g_mkdir_with_parents(cfg->wallpaper_dir, 0755);

    int mode = GetPrivateProfileIntW(L"Purrallax", L"mode", 0, p);
    scopy(cfg->fit, sizeof(cfg->fit), mode == 1 ? "Fit" : (mode == 2 ? "Center" : "Fill"));
    int arr = GetPrivateProfileIntW(L"Purrallax", L"arrangement", 0, p);
    scopy(cfg->arrangement, sizeof(cfg->arrangement), arr == 1 ? "Span" : (arr == 2 ? "Duplicate" : "Per display"));
    cfg->display_idx = GetPrivateProfileIntW(L"Purrallax", L"display_idx", -1, p);
    if (cfg->display_idx >= 0)
        snprintf(cfg->display_connector, sizeof(cfg->display_connector), "Display %d", cfg->display_idx + 1);
    else
        cfg->display_connector[0] = '\0';

    /* Load per-monitor wallpaper assignments (matches Linux config.json display_assignments!) */
    g_hash_table_remove_all(cfg->display_assignments);
    for (int i = 0; i < PURR_MAX_DISPLAYS; i++) {
        wchar_t key[32], aval[1024];
        _snwprintf_s(key, ARRAYSIZE(key), _TRUNCATE, L"Display %d", i + 1);
        aval[0] = L'\0';
        GetPrivateProfileStringW(L"DisplayAssignments", key, L"", aval, ARRAYSIZE(aval), p);
        if (aval[0]) {
            char u8[1024], conn[32];
            w_to_u8(aval, u8, sizeof(u8));
            snprintf(conn, sizeof(conn), "Display %d", i + 1);
            PurrDisplayAssign *a = g_new0(PurrDisplayAssign, 1);
            scopy(a->media, sizeof(a->media), u8);
            scopy(a->kind, sizeof(a->kind), purr_is_video_ext(u8) ? "video" : "static");
            g_hash_table_insert(cfg->display_assignments, g_strdup(conn), a);
        }
    }
    int fps = GetPrivateProfileIntW(L"Purrallax", L"fps", 0, p);
    if (fps <= 0) scopy(cfg->fps_cap, sizeof(cfg->fps_cap), "Auto");
    else snprintf(cfg->fps_cap, sizeof(cfg->fps_cap), "%d", fps);

    cfg->pause_fullscreen = GetPrivateProfileIntW(L"Purrallax", L"pause_fullscreen", 1, p) != 0;
    cfg->pause_covered    = GetPrivateProfileIntW(L"Purrallax", L"pause_covered", 1, p) != 0;
    cfg->pause_battery    = GetPrivateProfileIntW(L"Purrallax", L"pause_battery", 1, p) != 0;
    cfg->pause_locked     = GetPrivateProfileIntW(L"Purrallax", L"pause_locked", 0, p) != 0;
    cfg->static_fallback  = GetPrivateProfileIntW(L"Purrallax", L"static_fallback", 1, p) != 0;
    cfg->downscale_1080p  = GetPrivateProfileIntW(L"Purrallax", L"downscale_1080p", 1, p) != 0;
    cfg->translucent_bars = GetPrivateProfileIntW(L"Purrallax", L"translucent_bars", 0, p) != 0;
    cfg->dynamic_blur     = GetPrivateProfileIntW(L"Purrallax", L"dynamic_blur", 0, p) != 0;
    cfg->depth = GetPrivateProfileIntW(L"Purrallax", L"depth", 45, p);
    cfg->speed = GetPrivateProfileIntW(L"Purrallax", L"speed", 30, p);
    cfg->autostart = is_autostart_win();
}

static void save_ini_int(const wchar_t *p, const wchar_t *k, int v) {
    wchar_t n[16]; _snwprintf_s(n, ARRAYSIZE(n), _TRUNCATE, L"%d", v);
    WritePrivateProfileStringW(L"Purrallax", k, n, p);
}

/* Push ONLY changed fields over IPC so toggling pause/blur/etc. never interrupts playback! */
static bool g_ipc_prev_valid = false;
static int g_prev_mode = -1, g_prev_arr = -1, g_prev_disp = -99, g_prev_fps = -1;
static int g_prev_pf = -1, g_prev_pc = -1, g_prev_pb = -1, g_prev_pl = -1;
static int g_prev_sf = -1, g_prev_ds = -1, g_prev_tb = -1, g_prev_db = -1;
static int g_prev_depth = -1, g_prev_speed = -1;
static char g_prev_lib[1024] = "";

bool purr_cfg_save(const PurrConfig *cfg) {
    wchar_t p[640], wv[1024];
    get_cfg_path_w(p, ARRAYSIZE(p));
    u8_to_w(cfg->last_media, wv, ARRAYSIZE(wv)); WritePrivateProfileStringW(L"Purrallax", L"video", wv, p);
    u8_to_w(cfg->wallpaper_dir, wv, ARRAYSIZE(wv)); WritePrivateProfileStringW(L"Purrallax", L"library", wv, p);
    int mode = !g_ascii_strcasecmp(cfg->fit, "Fit") ? 1 : (!g_ascii_strcasecmp(cfg->fit, "Center") ? 2 : 0);
    int arr  = !g_ascii_strcasecmp(cfg->arrangement, "Span") ? 1 : (!g_ascii_strcasecmp(cfg->arrangement, "Duplicate") ? 2 : 0);
    int fps  = !g_ascii_strcasecmp(cfg->fps_cap, "Auto") ? 0 : atoi(cfg->fps_cap);
    int pf = cfg->pause_fullscreen ? 1 : 0;
    int pc = cfg->pause_covered ? 1 : 0;
    int pb = cfg->pause_battery ? 1 : 0;
    int pl = cfg->pause_locked ? 1 : 0;
    int sf = cfg->static_fallback ? 1 : 0;
    int ds = cfg->downscale_1080p ? 1 : 0;
    int tb = cfg->translucent_bars ? 1 : 0;
    int db = cfg->dynamic_blur ? 1 : 0;
    save_ini_int(p, L"mode", mode);
    save_ini_int(p, L"arrangement", arr);
    save_ini_int(p, L"display_idx", cfg->display_idx);
    /* Persist per-monitor assignments cleanly (remove cleared entries so stale monitors don't stick). */
    for (int i = 0; i < PURR_MAX_DISPLAYS; i++) {
        char conn[32];
        wchar_t key[32];
        snprintf(conn, sizeof(conn), "Display %d", i + 1);
        _snwprintf_s(key, ARRAYSIZE(key), _TRUNCATE, L"Display %d", i + 1);
        const PurrDisplayAssign *a = cfg->display_assignments
            ? (const PurrDisplayAssign *)g_hash_table_lookup(cfg->display_assignments, conn) : NULL;
        if (a && a->media[0]) {
            u8_to_w(a->media, wv, ARRAYSIZE(wv));
            WritePrivateProfileStringW(L"DisplayAssignments", key, wv, p);
        } else {
            WritePrivateProfileStringW(L"DisplayAssignments", key, NULL, p);
        }
    }
    save_ini_int(p, L"fps", fps);
    save_ini_int(p, L"pause_fullscreen", pf);
    save_ini_int(p, L"pause_covered", pc);
    save_ini_int(p, L"pause_battery", pb);
    save_ini_int(p, L"pause_locked", pl);
    save_ini_int(p, L"static_fallback", sf);
    save_ini_int(p, L"downscale_1080p", ds);
    save_ini_int(p, L"translucent_bars", tb);
    save_ini_int(p, L"dynamic_blur", db);
    save_ini_int(p, L"depth", cfg->depth);
    save_ini_int(p, L"speed", cfg->speed);
    /* Push live settings to purrallax-win host over named pipe (diff-only!) */
    if (FindWindowW(L"PurrallaxWinControl", NULL)) {
        char cmd[128];
        if (!g_ipc_prev_valid || mode != g_prev_mode) { snprintf(cmd, sizeof(cmd), "fit %d", mode); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || arr != g_prev_arr) { snprintf(cmd, sizeof(cmd), "arrange %d", arr); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || fps != g_prev_fps) { snprintf(cmd, sizeof(cmd), "fps %d", fps); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || pf != g_prev_pf) { snprintf(cmd, sizeof(cmd), "opt 1 %d", pf); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || pc != g_prev_pc) { snprintf(cmd, sizeof(cmd), "opt 2 %d", pc); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || pb != g_prev_pb) { snprintf(cmd, sizeof(cmd), "opt 3 %d", pb); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || pl != g_prev_pl) { snprintf(cmd, sizeof(cmd), "opt 4 %d", pl); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || sf != g_prev_sf) { snprintf(cmd, sizeof(cmd), "opt 5 %d", sf); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || ds != g_prev_ds) { snprintf(cmd, sizeof(cmd), "opt 6 %d", ds); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || tb != g_prev_tb) { snprintf(cmd, sizeof(cmd), "opt 7 %d", tb); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || db != g_prev_db) { snprintf(cmd, sizeof(cmd), "opt 8 %d", db); pipe_call(cmd, NULL, 0); }
        if (!g_ipc_prev_valid || cfg->depth != g_prev_depth || cfg->speed != g_prev_speed) {
            snprintf(cmd, sizeof(cmd), "parallax %d %d", cfg->depth, cfg->speed); pipe_call(cmd, NULL, 0);
        }
        if (!g_ipc_prev_valid || strcmp(cfg->wallpaper_dir, g_prev_lib) != 0) {
            char lcmd[1100]; snprintf(lcmd, sizeof(lcmd), "library %s", cfg->wallpaper_dir); pipe_call(lcmd, NULL, 0);
        }
        g_ipc_prev_valid = true;
        g_prev_mode = mode; g_prev_arr = arr; g_prev_disp = cfg->display_idx; g_prev_fps = fps;
        g_prev_pf = pf; g_prev_pc = pc; g_prev_pb = pb; g_prev_pl = pl;
        g_prev_sf = sf; g_prev_ds = ds; g_prev_tb = tb; g_prev_db = db;
        g_prev_depth = cfg->depth; g_prev_speed = cfg->speed;
        scopy(g_prev_lib, sizeof(g_prev_lib), cfg->wallpaper_dir);
    }
    return true;
}

void purr_cfg_write_display_conf(const PurrConfig *cfg) { (void)cfg; }
void purr_cfg_write_bars_conf(const PurrConfig *cfg) { (void)cfg; }

/* ---------------- Displays ---------------- */
typedef struct { PurrDisplay *out; int n, max_n; } MonEnumCtx;
static BOOL CALLBACK mon_cb(HMONITOR mon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc; (void)rc;
    MonEnumCtx *c = (MonEnumCtx *)lp;
    if (c->n >= c->max_n) return FALSE;
    MONITORINFO mi; mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        PurrDisplay *d = &c->out[c->n];
        snprintf(d->connector, sizeof(d->connector), "Display %d", c->n + 1);
        d->primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        d->x = mi.rcMonitor.left; d->y = mi.rcMonitor.top;
        d->w = mi.rcMonitor.right - mi.rcMonitor.left;
        d->h = mi.rcMonitor.bottom - mi.rcMonitor.top;
        c->n++;
    }
    return TRUE;
}
int purr_displays_list(PurrDisplay *out, int max_out) {
    /* Ensure physical monitor dimensions even before SDL_Init (e.g. --snapshot and startup scan). */
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    MonEnumCtx c = { out, 0, max_out };
    EnumDisplayMonitors(NULL, NULL, mon_cb, (LPARAM)&c);
    return c.n;
}
int purr_max_monitor_height(void) {
    PurrDisplay ds[PURR_MAX_DISPLAYS];
    int n = purr_displays_list(ds, PURR_MAX_DISPLAYS), best = 0;
    for (int i = 0; i < n; i++) if (ds[i].h > best) best = ds[i].h;
    return best;
}
bool purr_is_kde_session(void) { return false; }
bool purr_is_x11_session(void) { return false; }
void purr_restore_orig_gnome_bg(const PurrConfig *cfg) { (void)cfg; }
void purr_apply_multi_static_bg(PurrConfig *cfg) { (void)cfg; }

/* ---------------- IPC & Daemon Control ---------------- */
bool purr_ipc_send(const char *sock_path, const char *cmd, char *resp, size_t resp_sz) {
    (void)sock_path;
    return pipe_call(cmd, resp, resp_sz);
}
bool purr_ipc_broadcast(const char *cmd, char *last_resp, size_t resp_sz) {
    return pipe_call(cmd, last_resp, resp_sz);
}
int purr_ipc_count_active(void) { return FindWindowW(L"PurrallaxWinControl", NULL) ? 1 : 0; }
bool purr_ipc_is_any_paused(void) {
    char rep[1024];
    if (!pipe_call("state", rep, sizeof(rep))) return false;
    const char *p = strstr(rep, "paused=");
    return p && p[7] == '1';
}
void purr_push_bars_ipc(const PurrConfig *cfg) {
    if (!cfg || !FindWindowW(L"PurrallaxWinControl", NULL)) return;
    char cmd[64];
    int tb = cfg->translucent_bars ? 1 : 0;
    int db = cfg->dynamic_blur ? 1 : 0;
    snprintf(cmd, sizeof(cmd), "opt 7 %d", tb); pipe_call(cmd, NULL, 0);
    snprintf(cmd, sizeof(cmd), "opt 8 %d", db); pipe_call(cmd, NULL, 0);
    g_prev_tb = tb; g_prev_db = db;
}
void purr_daemon_stop_all(bool restore_bg) {
    (void)restore_bg;
    pipe_call("quit", NULL, 0);
}
void purr_spawn_tray(void) { ensure_host_running(); }
void purr_restore_widgets(void) {}
void purr_run_restore(PurrConfig *cfg) { (void)cfg; ensure_host_running(); }

bool purr_apply_item(PurrConfig *cfg, const char *media_path, const char *depth_path,
                     const char *kind, const char *target_conn, char *err, size_t err_sz) {
    (void)depth_path;
    if (!media_path || !media_path[0]) {
        if (err && err_sz) scopy(err, err_sz, "No media selected");
        return false;
    }
    ensure_host_running();
    const char *eff_conn = (target_conn && target_conn[0]) ? target_conn : cfg->display_connector;
    int target_idx = -1;
    if (eff_conn && eff_conn[0]) {
        if (sscanf(eff_conn, "Display %d", &target_idx) == 1 && target_idx >= 1) target_idx -= 1;
        else target_idx = cfg->display_idx;
    }
    char cmd[1280], rep[256] = "";
    if (target_idx >= 0) {
        /* Per-display apply: ONLY updates target monitor; other monitors keep playing! */
        snprintf(cmd, sizeof(cmd), "apply_mon %d %s", target_idx, media_path);
    } else {
        /* All displays (or Span/Duplicate): applies across every monitor! */
        snprintf(cmd, sizeof(cmd), "apply_all %s", media_path);
    }
    if (!pipe_call(cmd, rep, sizeof(rep))) {
        if (err && err_sz) scopy(err, err_sz, "Wallpaper host not reachable");
        return false;
    }
    scopy(cfg->last_media, sizeof(cfg->last_media), media_path);
    scopy(cfg->last_kind, sizeof(cfg->last_kind), kind && kind[0] ? kind : (purr_is_video_ext(media_path) ? "video" : "static"));
    if (cfg->display_assignments) {
        if (target_idx >= 0) {
            char conn[32];
            snprintf(conn, sizeof(conn), "Display %d", target_idx + 1);
            PurrDisplayAssign *a = g_new0(PurrDisplayAssign, 1);
            scopy(a->media, sizeof(a->media), media_path);
            scopy(a->kind, sizeof(a->kind), cfg->last_kind);
            g_hash_table_insert(cfg->display_assignments, g_strdup(conn), a);
        } else {
            /* Match Linux: applying to All displays clears per-display overrides */
            g_hash_table_remove_all(cfg->display_assignments);
        }
    }
    purr_cfg_save(cfg);
    return true;
}

/* ---------------- Library & Thumbnails ---------------- */
static const char *get_ext(const char *p) {
    const char *d = strrchr(p, '.');
    return d ? d : "";
}
bool purr_is_video_ext(const char *path) {
    const char *e = get_ext(path);
    return !g_ascii_strcasecmp(e, ".mp4") || !g_ascii_strcasecmp(e, ".mkv") ||
           !g_ascii_strcasecmp(e, ".webm") || !g_ascii_strcasecmp(e, ".mov") ||
           !g_ascii_strcasecmp(e, ".avi") || !g_ascii_strcasecmp(e, ".m4v");
}
bool purr_is_image_ext(const char *path) {
    const char *e = get_ext(path);
    return !g_ascii_strcasecmp(e, ".png") || !g_ascii_strcasecmp(e, ".jpg") ||
           !g_ascii_strcasecmp(e, ".jpeg") || !g_ascii_strcasecmp(e, ".bmp") ||
           !g_ascii_strcasecmp(e, ".webp") || !g_ascii_strcasecmp(e, ".gif");
}

static void lib_thumb_cache(const char *media, char *out, size_t sz) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s\\Purrallax\\thumbs", g_get_user_cache_dir());
    g_mkdir_with_parents(dir, 0755);
    unsigned h = 2166136261u;
    for (const char *p = media; *p; p++) { h ^= (unsigned char)*p; h *= 16777619u; }
    snprintf(out, sz, "%s\\%08x.bmp", dir, h);
}

static void scan_dir_rec(const char *dir, int depth_rem, GPtrArray *out) {
    if (depth_rem < 0) return;
    char pat[1024];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    wchar_t wpat[1024]; u8_to_w(pat, wpat, 1024);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(wpat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[512]; w_to_u8(fd.cFileName, name, sizeof(name));
        char full[1024]; snprintf(full, sizeof(full), "%s\\%s", dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            scan_dir_rec(full, depth_rem - 1, out);
            continue;
        }
        bool is_v = purr_is_video_ext(full), is_i = purr_is_image_ext(full);
        if (!is_v && !is_i) continue;
        PurrLibItem *it = g_new0(PurrLibItem, 1);
        scopy(it->media, sizeof(it->media), full);
        scopy(it->id, sizeof(it->id), full);
        scopy(it->title, sizeof(it->title), name);
        char *dot = strrchr(it->title, '.');
        if (dot) *dot = '\0';
        char pgm[1040]; snprintf(pgm, sizeof(pgm), "%s", full);
        char *pd = strrchr(pgm, '.');
        if (pd) { strcpy(pd, ".pgm"); if (g_file_test(pgm, G_FILE_TEST_IS_REGULAR)) scopy(it->depth, sizeof(it->depth), pgm); }
        scopy(it->kind, sizeof(it->kind), is_v ? "video" : (it->depth[0] ? "parallax" : "static"));
        if (is_i) scopy(it->thumb, sizeof(it->thumb), full);
        else lib_thumb_cache(full, it->thumb, sizeof(it->thumb));
        g_ptr_array_add(out, it);
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static void lib_order_path(char *out, size_t sz) {
    char cdir[512];
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    snprintf(out, sz, "%s\\library_order.txt", cdir);
}

static void lib_order_load(char (*entries)[1024], int *out_n, int max_n) {
    *out_n = 0;
    char path[640]; lib_order_path(path, sizeof(path));
    wchar_t wp[640]; u8_to_w(path, wp, 640);
    FILE *f = _wfopen(wp, L"rb");
    if (!f) return;
    char line[1200];
    while (*out_n < max_n && fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\r' || line[l - 1] == '\n' || line[l - 1] == ' ' || line[l - 1] == '\t'))
            line[--l] = '\0';
        if (line[0]) scopy(entries[(*out_n)++], 1024, line);
    }
    fclose(f);
}

static char (*g_mru_entries)[1024] = NULL;
static int g_mru_count = 0;

static int mru_rank_of(const char *media) {
    for (int i = 0; i < g_mru_count; i++) {
        if (g_ascii_strcasecmp(g_mru_entries[i], media) == 0) return i;
    }
    return 1000000;
}

static int cmp_lib_mru_win(const void *a, const void *b) {
    const PurrLibItem *ia = *(const PurrLibItem *const *)a;
    const PurrLibItem *ib = *(const PurrLibItem *const *)b;
    int ra = mru_rank_of(ia->media), rb = mru_rank_of(ib->media);
    if (ra != rb) return ra - rb;
    return g_ascii_strcasecmp(ia->title, ib->title);
}

void purr_scan_library(const PurrConfig *cfg, GPtrArray *out_items) {
    g_ptr_array_set_size(out_items, 0);
    scan_dir_rec(cfg->wallpaper_dir, 2, out_items);
    if (out_items->len > 1) {
        char (*entries)[1024] = (char (*)[1024])calloc(500, sizeof(*entries));
        if (entries) {
            int n = 0;
            lib_order_load(entries, &n, 500);
            g_mru_entries = entries;
            g_mru_count = n;
            qsort(out_items->pdata, out_items->len, sizeof(gpointer), cmp_lib_mru_win);
            g_mru_entries = NULL;
            g_mru_count = 0;
            free(entries);
        }
    }
}

void purr_library_promote(const char *media_path) {
    if (!media_path || !media_path[0]) return;
    char (*entries)[1024] = (char (*)[1024])calloc(500, sizeof(*entries));
    if (!entries) return;
    int n = 0;
    lib_order_load(entries, &n, 499);
    int w = 0;
    char (*out)[1024] = (char (*)[1024])calloc(500, sizeof(*out));
    if (!out) { free(entries); return; }
    scopy(out[w++], 1024, media_path);
    for (int i = 0; i < n && w < 500; i++) {
        if (g_ascii_strcasecmp(entries[i], media_path) != 0)
            scopy(out[w++], 1024, entries[i]);
    }
    char path[640], tmp[680], cdir[512];
    purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    lib_order_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%lu", path, (unsigned long)GetCurrentProcessId());
    wchar_t wt[680], wp[640]; u8_to_w(tmp, wt, 680); u8_to_w(path, wp, 640);
    FILE *f = _wfopen(wt, L"wb");
    if (f) {
        for (int i = 0; i < w; i++) fprintf(f, "%s\n", out[i]);
        fclose(f);
        MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING);
    }
    free(out);
    free(entries);
}

static bool write_bmp_32(const char *dst, const uint8_t *bgra, int w, int h, int pitch) {
    wchar_t wd[1024]; u8_to_w(dst, wd, 1024);
    FILE *f = _wfopen(wd, L"wb"); if (!f) return false;
    DWORD row_sz = (DWORD)w * 3, pad = (4 - (row_sz % 4)) % 4, stride = row_sz + pad, img_sz = stride * (DWORD)h;
    BITMAPFILEHEADER bfh = {0}; BITMAPINFOHEADER bih = {0};
    bfh.bfType = 0x4D42; bfh.bfOffBits = sizeof(bfh) + sizeof(bih); bfh.bfSize = bfh.bfOffBits + img_sz;
    bih.biSize = sizeof(bih); bih.biWidth = w; bih.biHeight = h; /* standard bottom-up BMP */
    bih.biPlanes = 1; bih.biBitCount = 24; bih.biCompression = BI_RGB; bih.biSizeImage = img_sz;
    fwrite(&bfh, sizeof(bfh), 1, f); fwrite(&bih, sizeof(bih), 1, f);
    uint8_t *row = (uint8_t *)calloc(1, stride);
    if (row) {
        for (int y = h - 1; y >= 0; y--) {
            const uint8_t *src = bgra + (size_t)y * pitch;
            for (int x = 0; x < w; x++) { row[x*3]=src[x*4]; row[x*3+1]=src[x*4+1]; row[x*3+2]=src[x*4+2]; }
            fwrite(row, 1, stride, f);
        }
        free(row);
    }
    fclose(f);
    return true;
}

bool purr_ensure_video_thumb(const char *media, const char *thumb_path) {
    if (!media || !thumb_path) return false;
    if (g_file_test(thumb_path, G_FILE_TEST_IS_REGULAR)) return true;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t wm[1024]; u8_to_w(media, wm, 1024);
    IShellItemImageFactory *fac = NULL;
    HBITMAP hbmp = NULL;
    bool ok = false;
    if (SUCCEEDED(SHCreateItemFromParsingName(wm, NULL, &IID_IShellItemImageFactory, (void **)&fac)) && fac) {
        SIZE sz = { 480, 300 };
        if (SUCCEEDED(IShellItemImageFactory_GetImage(fac, sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hbmp)) && hbmp) {
            BITMAP bm;
            if (GetObjectW(hbmp, sizeof(bm), &bm) == sizeof(bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                BITMAPINFO bi = {0};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = bm.bmWidth; bi.bmiHeader.biHeight = -bm.bmHeight;
                bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
                uint8_t *px = (uint8_t *)malloc((size_t)bm.bmWidth * bm.bmHeight * 4);
                if (px) {
                    HDC dc = GetDC(NULL);
                    if (GetDIBits(dc, hbmp, 0, (UINT)bm.bmHeight, px, &bi, DIB_RGB_COLORS) > 0)
                        ok = write_bmp_32(thumb_path, px, bm.bmWidth, bm.bmHeight, bm.bmWidth * 4);
                    ReleaseDC(NULL, dc);
                    free(px);
                }
            }
            DeleteObject(hbmp);
        }
        IShellItemImageFactory_Release(fac);
    }
    return ok;
}

unsigned char *purr_img_load_rgba_scaled(const char *path, int max_w, int max_h, int *out_w, int *out_h) {
    if (out_w) *out_w = 0;
    if (out_h) *out_h = 0;
    if (!path || !path[0]) return NULL;
    wchar_t wp[1024]; u8_to_w(path, wp, 1024);
    FILE *f = _wfopen(wp, L"rb");
    if (!f) return NULL;
    int sw = 0, sh = 0, comp = 0;
    unsigned char *src = stbi_load_from_file(f, &sw, &sh, &comp, 4);
    fclose(f);
    if (!src || sw <= 0 || sh <= 0) { if (src) stbi_image_free(src); return NULL; }
    int dw = sw, dh = sh;
    if (max_w > 0 && dw > max_w) { dh = (int)((double)dh * max_w / dw); dw = max_w; }
    if (max_h > 0 && dh > max_h) { dw = (int)((double)dw * max_h / dh); dh = max_h; }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    unsigned char *out = (unsigned char *)malloc((size_t)dw * dh * 4);
    if (!out) { stbi_image_free(src); return NULL; }
    for (int y = 0; y < dh; y++) {
        int sy = (int)((long long)y * sh / dh);
        for (int x = 0; x < dw; x++) {
            int sx = (int)((long long)x * sw / dw);
            const unsigned char *p = src + ((size_t)sy * sw + sx) * 4;
            unsigned char *d = out + ((size_t)y * dw + x) * 4;
            /* Return straight RGBA; load_img_file() in purr_clay_studio.c premultiplies to ARGB32 */
            d[0] = p[0];
            d[1] = p[1];
            d[2] = p[2];
            d[3] = p[3];
        }
    }
    stbi_image_free(src);
    if (out_w) *out_w = dw;
    if (out_h) *out_h = dh;
    return out;
}

/* ---------------- WinHTTP (TLS 1.2/1.3, progress, SHA-256) ---------------- */
static bool sha256_file_hex(const char *path, char hex_out[65]) {
    wchar_t wp[1024]; u8_to_w(path, wp, 1024);
    FILE *f = _wfopen(wp, L"rb"); if (!f) return false;
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_HASH_HANDLE hh = NULL;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
        BCryptCreateHash(alg, &hh, NULL, 0, NULL, 0, 0) == 0) {
        uint8_t buf[16384]; size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
            BCryptHashData(hh, buf, (ULONG)n, 0);
        uint8_t dig[32];
        if (BCryptFinishHash(hh, dig, 32, 0) == 0) {
            static const char hx[] = "0123456789abcdef";
            for (int i = 0; i < 32; i++) { hex_out[i*2]=hx[dig[i]>>4]; hex_out[i*2+1]=hx[dig[i]&15]; }
            hex_out[64] = '\0';
            ok = true;
        }
    }
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    fclose(f);
    return ok;
}

static bool winhttp_fetch(const char *url, GByteArray *mem, FILE *fp,
                          PurrProgressFn pcb, void *pud, long timeout_sec,
                          char *err, size_t err_sz) {
    wchar_t wurl[2048]; u8_to_w(url, wurl, 2048);
    URL_COMPONENTS uc = { sizeof(uc) };
    wchar_t host[256] = {0}, path[1536] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 1536;
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) {
        if (err && err_sz) scopy(err, err_sz, "Invalid URL");
        return false;
    }
    HINTERNET ses = WinHttpOpen(L"Purrallax/0.4", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (!ses) return false;
    DWORD to = (DWORD)(timeout_sec > 0 ? timeout_sec * 1000 : 15000);
    WinHttpSetTimeouts(ses, to, to, to, to);
    DWORD prot = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(ses, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof(prot));
    HINTERNET con = WinHttpConnect(ses, host, uc.nPort, 0);
    HINTERNET req = con ? WinHttpOpenRequest(con, L"GET", path[0] ? path : L"/", NULL,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0) : NULL;
    bool ok = false;
    if (req && WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(req, NULL)) {
        DWORD status = 0, ssz = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &ssz, NULL);
        DWORD clen = 0, csz = sizeof(clen);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, NULL, &clen, &csz, NULL);
        if (status >= 200 && status < 300) {
            double total_dl = 0.0;
            uint8_t buf[32768];
            DWORD avail = 0;
            ok = true;
            for (;;) {
                if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
                DWORD want = avail > sizeof(buf) ? (DWORD)sizeof(buf) : avail;
                DWORD got = 0;
                if (!WinHttpReadData(req, buf, want, &got) || got == 0) break;
                if (mem) g_byte_array_append(mem, buf, got);
                if (fp && fwrite(buf, 1, got, fp) != got) { ok = false; break; }
                total_dl += (double)got;
                if (pcb) pcb(total_dl, (double)clen, pud);
            }
        } else if (err && err_sz) {
            snprintf(err, err_sz, "HTTP %lu", (unsigned long)status);
        }
    } else if (err && err_sz) {
        scopy(err, err_sz, "Network request failed");
    }
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    WinHttpCloseHandle(ses);
    return ok;
}

bool purr_http_get_mem(const char *url, GByteArray *out, long timeout_sec, char *err, size_t err_sz) {
    return winhttp_fetch(url, out, NULL, NULL, NULL, timeout_sec, err, err_sz);
}
bool purr_http_get_file_progress(const char *url, const char *dst, const char *sha256, long timeout_sec,
                                 PurrProgressFn pcb, void *pud, char *err, size_t err_sz) {
    char tmp[1100]; snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    wchar_t wtmp[1100], wdst[1024]; u8_to_w(tmp, wtmp, 1100); u8_to_w(dst, wdst, 1024);
    FILE *f = _wfopen(wtmp, L"wb");
    if (!f) { if (err && err_sz) scopy(err, err_sz, "Cannot write file"); return false; }
    bool ok = winhttp_fetch(url, NULL, f, pcb, pud, timeout_sec, err, err_sz);
    fclose(f);
    if (!ok) { DeleteFileW(wtmp); return false; }
    if (sha256 && sha256[0]) {
        char got[65];
        if (!sha256_file_hex(tmp, got) || g_ascii_strcasecmp(got, sha256) != 0) {
            DeleteFileW(wtmp);
            if (err && err_sz) scopy(err, err_sz, "SHA-256 mismatch");
            return false;
        }
    }
    if (!MoveFileExW(wtmp, wdst, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(wtmp); return false; }
    return true;
}
bool purr_http_get_file(const char *url, const char *dst, const char *sha256, long timeout_sec, char *err, size_t err_sz) {
    return purr_http_get_file_progress(url, dst, sha256, timeout_sec, NULL, NULL, err, err_sz);
}

/* ---------------- Lightweight JSON helper (zero json-glib!) ---------------- */
static bool json_get_str(const char *obj, const char *end, const char *key, char *out, size_t sz) {
    out[0] = '\0';
    char pat[128]; snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = obj;
    while ((p = strstr(p, pat)) != NULL && p < end) {
        const char *q = p + strlen(pat);
        while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
        if (q < end && *q == ':') {
            q++;
            while (q < end && (*q == ' ' || *q == '\t')) q++;
            if (q < end && *q == '"') {
                q++; size_t j = 0;
                while (q < end && *q != '"' && j + 1 < sz) {
                    if (*q == '\\' && q + 1 < end) {
                        q++;
                        if (*q == '/') out[j++] = '/';
                        else if (*q == 'n') out[j++] = '\n';
                        else out[j++] = *q;
                        q++;
                    } else out[j++] = *q++;
                }
                out[j] = '\0';
                return true;
            }
            return false;
        }
        p += strlen(pat);
    }
    return false;
}
static long long json_get_int(const char *obj, const char *end, const char *key, long long fb) {
    char pat[128]; snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(obj, pat);
    if (!p || p >= end) return fb;
    p += strlen(pat);
    while (p < end && (*p == ' ' || *p == ':' || *p == '\t')) p++;
    if (p < end && (isdigit((unsigned char)*p) || *p == '-')) return _atoi64(p);
    return fb;
}
static const char *find_obj_end(const char *start) {
    int d = 0; bool ins = false;
    for (const char *p = start; *p; p++) {
        if (*p == '\\' && ins && p[1]) { p++; continue; }
        if (*p == '"') ins = !ins;
        else if (!ins) {
            if (*p == '{') d++;
            else if (*p == '}') { d--; if (d == 0) return p + 1; }
        }
    }
    return start + strlen(start);
}

static void disc_thumb_path(const char *id, char *out, size_t sz) {
    char dir[512], safe[128];
    snprintf(dir, sizeof(dir), "%s\\Purrallax\\discover", g_get_user_cache_dir());
    g_mkdir_with_parents(dir, 0755);
    sanitize_str(id, safe, sizeof(safe));
    snprintf(out, sz, "%s\\%s.jpg", dir, safe);
}

static void title_to_filename(const char *title, const char *ext, char *out, size_t sz) {
    char clean[160]; size_t j = 0; bool prev_sp = true;
    for (size_t i = 0; title && title[i] && j + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)title[i];
        if (strchr("/\\:*?\"<>|", c) || c < 32 || c == ' ' || c == '_') {
            if (!prev_sp) { clean[j++] = ' '; prev_sp = true; }
            continue;
        }
        clean[j++] = (char)c; prev_sp = false;
    }
    while (j > 0 && (clean[j - 1] == ' ' || clean[j - 1] == '.')) j--;
    clean[j] = '\0';
    if (!clean[0]) scopy(clean, sizeof(clean), "wallpaper");
    snprintf(out, sz, "%s.%s", clean, ext && ext[0] ? ext : "mp4");
}

static void parse_mb_win(const char *html, bool prefer_hd, GPtrArray *out) {
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    const char *p = strstr(html, "class=tmb"); if (!p) p = html;
    while ((p = strstr(p, "<a title=\"")) != NULL) {
        const char *ea = strstr(p, "</a>"); if (!ea) break;
        size_t span = (size_t)(ea - p); if (span > 4096) span = 4096;
        char blk[4097]; memcpy(blk, p, span); blk[span] = '\0';
        p = ea + 4;
        char slug[128] = "", title[160] = "", id[32] = "";
        const char *hp = strstr(blk, "href=/");
        if (hp) {
            hp += 6; size_t j = 0;
            while (hp[j] && !strchr(" >\"'/", hp[j]) && j + 1 < sizeof(slug)) slug[j] = hp[j], j++;
            slug[j] = '\0';
        }
        if (!slug[0]) continue;
        const char *tp = strstr(blk, "title=\"");
        if (tp) {
            tp += 7; const char *te = strchr(tp, '"');
            if (te) {
                size_t tl = MIN((size_t)(te - tp), sizeof(title) - 1);
                memcpy(title, tp, tl); title[tl] = '\0'; html_unesc(title);
                size_t l = strlen(title);
                if (l > 15 && !g_ascii_strcasecmp(title + l - 15, " live wallpaper")) title[l - 15] = '\0';
            }
        }
        if (!title[0]) scopy(title, sizeof(title), slug);
        const char *mp = strstr(blk, "/media/"); if (!mp) continue;
        const char *ip = mp + 7; size_t il = 0;
        while (isdigit((unsigned char)ip[il]) && il + 1 < sizeof(id)) id[il] = ip[il], il++;
        id[il] = '\0';
        if (!id[0] || g_hash_table_contains(seen, id)) continue;
        g_hash_table_insert(seen, g_strdup(id), GINT_TO_POINTER(1));
        char thumb[512] = "";
        const char *sc = blk;
        while ((sc = strstr(sc, "/i/c/")) != NULL) {
            const char *e = sc; while (*e && !strchr(" >\"'", *e)) e++;
            size_t len = (size_t)(e - sc);
            if (len > 4 && len < 400 && !strncmp(e - 4, ".jpg", 4)) {
                snprintf(thumb, sizeof(thumb), "https://motionbgs.com%.*s", (int)len, sc);
                if (strstr(thumb, "546x308")) break;
            }
            sc = e;
        }
        PurrDiscoverItem *it = g_new0(PurrDiscoverItem, 1);
        snprintf(it->id, sizeof(it->id), "mb-%s", id);
        scopy(it->title, sizeof(it->title), title);
        snprintf(it->meta, sizeof(it->meta), "MotionBGs · %s MP4", prefer_hd ? "1080p" : "4K");
        snprintf(it->desc, sizeof(it->desc), "Animated MP4 wallpaper from MotionBGs.\nQuality: %s",
                 prefer_hd ? "1920×1080 (1080p)" : "3840×2160 (4K)");
        snprintf(it->source_page, sizeof(it->source_page), "https://motionbgs.com/%s", slug);
        scopy(it->thumb_url, sizeof(it->thumb_url), thumb);
        disc_thumb_path(it->id, it->thumb_path, sizeof(it->thumb_path));
        snprintf(it->download_url, sizeof(it->download_url), "https://motionbgs.com/dl/%s/%s", prefer_hd ? "hd" : "4k", id);
        snprintf(it->fallback_url, sizeof(it->fallback_url), "https://motionbgs.com/dl/%s/%s", prefer_hd ? "4k" : "hd", id);
        snprintf(it->preview_video_url, sizeof(it->preview_video_url), "https://motionbgs.com/media/%s/%s.960x540.mp4", id, slug);
        title_to_filename(title, "mp4", it->filename, sizeof(it->filename));
        it->is_video = true;
        g_ptr_array_add(out, it);
    }
    g_hash_table_destroy(seen);
}

static void fetch_wh_url(const char *url, GPtrArray *out_items, GHashTable *seen, char *err, size_t err_sz) {
    GByteArray *buf = g_byte_array_new();
    if (purr_http_get_mem(url, buf, 15, err, err_sz) && buf->len > 0) {
        g_byte_array_append(buf, (const guint8 *)"", 1);
        const char *p = strstr((const char *)buf->data, "\"data\"");
        if (p) {
            p = strchr(p, '[');
            while (p && (p = strchr(p, '{')) != NULL) {
                const char *e = find_obj_end(p);
                char id[64], path[512], res[64], cat[32], rat[32], surl[512], thumb[512];
                if (json_get_str(p, e, "id", id, sizeof(id)) &&
                    json_get_str(p, e, "path", path, sizeof(path))) {
                    char full_id[80]; snprintf(full_id, sizeof(full_id), "wh-%s", id);
                    if (seen && g_hash_table_contains(seen, full_id)) { p = e; continue; }
                    if (seen) g_hash_table_insert(seen, g_strdup(full_id), GINT_TO_POINTER(1));
                    json_get_str(p, e, "resolution", res, sizeof(res));
                    json_get_str(p, e, "category", cat, sizeof(cat));
                    json_get_str(p, e, "ratio", rat, sizeof(rat));
                    json_get_str(p, e, "url", surl, sizeof(surl));
                    json_get_str(p, e, "large", thumb, sizeof(thumb));
                    long long fs = json_get_int(p, e, "file_size", 0);
                    long long vw = json_get_int(p, e, "views", 0);
                    long long fv = json_get_int(p, e, "favorites", 0);
                    PurrDiscoverItem *it = g_new0(PurrDiscoverItem, 1);
                    scopy(it->id, sizeof(it->id), full_id);
                    snprintf(it->title, sizeof(it->title), "Wallhaven %s", id);
                    snprintf(it->meta, sizeof(it->meta), "Wallhaven · %s · %s",
                             cat[0] ? cat : "general", res[0] ? res : "Image");
                    snprintf(it->desc, sizeof(it->desc), "%s · %s · %.1f MB\n%lld views · %lld favorites",
                             cat[0] ? cat : "general", res[0] ? res : "Image",
                             (double)fs / (1024.0 * 1024.0), vw, fv);
                    scopy(it->download_url, sizeof(it->download_url), path);
                    scopy(it->source_page, sizeof(it->source_page), surl);
                    scopy(it->thumb_url, sizeof(it->thumb_url), thumb);
                    disc_thumb_path(it->id, it->thumb_path, sizeof(it->thumb_path));
                    const char *ext = g_str_has_suffix(path, ".png") ? "png" : (g_str_has_suffix(path, ".webp") ? "webp" : "jpg");
                    title_to_filename(it->title, ext, it->filename, sizeof(it->filename));
                    g_ptr_array_add(out_items, it);
                }
                p = e;
            }
        }
    }
    g_byte_array_free(buf, TRUE);
}

static bool taste_pick_query_for_page(int page, char *out, size_t sz);

void purr_fetch_discover(const PurrConfig *cfg, int source, const char *query, int page, GPtrArray *out_items, char *err, size_t err_sz) {
    char enc[512] = "", tq[64] = "", url[1024];
    bool has_user_q = (query && query[0] != '\0');
    bool use_taste = (!has_user_q && purr_taste_total_events() >= 2 && taste_pick_query_for_page(page, tq, sizeof(tq)));

    if (source == 0) { /* Wallhaven */
        GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        if (has_user_q) {
            url_enc(query, enc, sizeof(enc));
            snprintf(url, sizeof(url), "https://wallhaven.cc/api/v1/search?q=%s&purity=100&sorting=relevance&page=%d", enc, page);
            fetch_wh_url(url, out_items, seen, err, err_sz);
        } else if (use_taste) {
            /* Blend personalized "For You" tag results first, then fresh toplist for diversity! */
            url_enc(tq, enc, sizeof(enc));
            snprintf(url, sizeof(url), "https://wallhaven.cc/api/v1/search?q=%s&purity=100&sorting=favorites&page=%d", enc, page);
            fetch_wh_url(url, out_items, seen, err, err_sz);
            if (out_items->len < 12) {
                snprintf(url, sizeof(url), "https://wallhaven.cc/api/v1/search?purity=100&sorting=toplist&page=%d", page);
                fetch_wh_url(url, out_items, seen, err, err_sz);
            }
        } else {
            snprintf(url, sizeof(url), "https://wallhaven.cc/api/v1/search?purity=100&sorting=toplist&page=%d", page);
            fetch_wh_url(url, out_items, seen, err, err_sz);
        }
        g_hash_table_destroy(seen);
    } else if (source == 1) { /* MotionBGs */
        GByteArray *buf = g_byte_array_new();
        if (has_user_q) {
            url_enc(query, enc, sizeof(enc));
            snprintf(url, sizeof(url), "https://motionbgs.com/search?q=%s", enc);
        } else if (use_taste) {
            url_enc(tq, enc, sizeof(enc));
            snprintf(url, sizeof(url), "https://motionbgs.com/search?q=%s", enc);
        } else if (page <= 1) {
            scopy(url, sizeof(url), "https://motionbgs.com/4k/");
        } else {
            snprintf(url, sizeof(url), "https://motionbgs.com/4k/%d/", page);
        }
        if (purr_http_get_mem(url, buf, 20, err, err_sz) && buf->len > 0) {
            g_byte_array_append(buf, (const guint8 *)"", 1);
            parse_mb_win((const char *)buf->data, cfg->downscale_1080p, out_items);
        }
        /* If personalized search returned few hits, blend in the trending 4K feed */
        if (use_taste && out_items->len < 8) {
            g_byte_array_free(buf, TRUE);
            buf = g_byte_array_new();
            if (page <= 1) scopy(url, sizeof(url), "https://motionbgs.com/4k/");
            else snprintf(url, sizeof(url), "https://motionbgs.com/4k/%d/", page);
            if (purr_http_get_mem(url, buf, 20, err, err_sz) && buf->len > 0) {
                g_byte_array_append(buf, (const guint8 *)"", 1);
                GPtrArray *extra = g_ptr_array_new_with_free_func(g_free);
                parse_mb_win((const char *)buf->data, cfg->downscale_1080p, extra);
                GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
                for (guint i = 0; i < out_items->len; i++)
                    g_hash_table_insert(seen, g_strdup(((PurrDiscoverItem *)out_items->pdata[i])->id), GINT_TO_POINTER(1));
                for (guint i = 0; i < extra->len; i++) {
                    PurrDiscoverItem *it = (PurrDiscoverItem *)extra->pdata[i];
                    if (!g_hash_table_contains(seen, it->id)) {
                        g_hash_table_insert(seen, g_strdup(it->id), GINT_TO_POINTER(1));
                        g_ptr_array_add(out_items, it);
                        extra->pdata[i] = NULL;
                    }
                }
                g_hash_table_destroy(seen);
                g_ptr_array_free(extra, TRUE);
            }
        }
        g_byte_array_free(buf, TRUE);
    }
}

/* ---------------- Widgets (built-in + user skins + live desktop overlay + Community feed) ---------------- */
extern bool purr_win_widgets_render_preview(const char *ini_path, const char *png_out);

static void get_widgets_cfg_w(wchar_t *out, size_t cap) {
    char cfg_dir[512], p[640];
    purr_sys_get_paths(cfg_dir, sizeof(cfg_dir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cfg_dir, 0755);
    snprintf(p, sizeof(p), "%s\\widgets.cfg", cfg_dir);
    u8_to_w(p, out, cap);
}

static void widget_preview_cache_path(const char *ini_path, char *out, size_t sz) {
    char pdir[512];
    snprintf(pdir, sizeof(pdir), "%s\\Purrallax\\widget_previews", g_get_user_cache_dir());
    g_mkdir_with_parents(pdir, 0755);
    unsigned h = 2166136261u;
    for (const char *p = ini_path; *p; p++) { h ^= (unsigned char)*p; h *= 16777619u; }
    snprintf(out, sz, "%s\\w6_%08x.png", pdir, h);
}

static int count_ini_meters(const char *path) {
    wchar_t wp[1024]; u8_to_w(path, wp, 1024);
    FILE *f = _wfopen(wp, L"rb"); if (!f) return 0;
    char line[512]; int n = 0; bool in_sec = false;
    while (fgets(line, sizeof(line), f)) {
        char *p = line; while (*p == ' ' || *p == '\t') p++;
        if (*p == '[') { in_sec = true; continue; }
        if (in_sec && _strnicmp(p, "Meter=", 6) == 0) { n++; in_sec = false; }
    }
    fclose(f);
    return n;
}

static void add_skin_row(const char *base_root, const char *full_ini, const char *dir_name,
                         const char *default_group, bool is_user, const wchar_t *cfg_w, GPtrArray *out_rows) {
    /* Build stable relative wid (using '/') so strstr(r->wid, cw->id) always matches community widgets */
    const char *rel = full_ini;
    size_t bl = strlen(base_root);
    if (_strnicmp(full_ini, base_root, bl) == 0 && (full_ini[bl] == '\\' || full_ini[bl] == '/'))
        rel = full_ini + bl + 1;
    char rel_slash[512]; size_t j = 0;
    for (size_t i = 0; rel[i] && j + 1 < sizeof(rel_slash); i++)
        rel_slash[j++] = (rel[i] == '\\') ? '/' : rel[i];
    rel_slash[j] = '\0';

    /* Infer pack/group from ...\Skins\<Pack>\... if present (e.g. Mond) */
    char inferred_group[128]; scopy(inferred_group, sizeof(inferred_group), default_group);
    const char *sp = purr_strcasestr(rel_slash, "/Skins/");
    if (sp) {
        sp += 7;
        const char *sl = strchr(sp, '/');
        if (sl && sl > sp) {
            size_t gl = MIN((size_t)(sl - sp), sizeof(inferred_group) - 1);
            memcpy(inferred_group, sp, gl); inferred_group[gl] = '\0';
        }
    }

    PurrWidgetRow *r = g_new0(PurrWidgetRow, 1);
    snprintf(r->wid, sizeof(r->wid), "%s/%s", default_group, rel_slash);
    snprintf(r->skin_path, sizeof(r->skin_path), "%s", full_ini);
    widget_preview_cache_path(r->skin_path, r->preview_path, sizeof(r->preview_path));
    r->meter_count = count_ini_meters(full_ini);

    wchar_t wsec[256], wval[256];
    u8_to_w(r->wid, wsec, ARRAYSIZE(wsec));
    GetPrivateProfileStringW(wsec, L"title", L"", wval, ARRAYSIZE(wval), cfg_w);
    if (wval[0]) w_to_u8(wval, r->title, sizeof(r->title)); else scopy(r->title, sizeof(r->title), dir_name);
    GetPrivateProfileStringW(wsec, L"group", L"", wval, ARRAYSIZE(wval), cfg_w);
    if (wval[0]) w_to_u8(wval, r->group, sizeof(r->group)); else scopy(r->group, sizeof(r->group), inferred_group);
    GetPrivateProfileStringW(wsec, L"author", L"", wval, ARRAYSIZE(wval), cfg_w);
    if (wval[0]) w_to_u8(wval, r->author, sizeof(r->author)); else scopy(r->author, sizeof(r->author), is_user ? "User" : "Purrallax");
    GetPrivateProfileStringW(wsec, L"anchor", L"top_left", wval, ARRAYSIZE(wval), cfg_w);
    w_to_u8(wval, r->anchor, sizeof(r->anchor));
    r->enabled = GetPrivateProfileIntW(wsec, L"enabled", 0, cfg_w) != 0;
    r->x = GetPrivateProfileIntW(wsec, L"x", 28, cfg_w);
    r->y = GetPrivateProfileIntW(wsec, L"y", 28, cfg_w);
    r->opacity_pct = GetPrivateProfileIntW(wsec, L"opacity", 100, cfg_w);
    r->scale_pct = GetPrivateProfileIntW(wsec, L"scale", 100, cfg_w);
    r->scale_x_pct = GetPrivateProfileIntW(wsec, L"scale_x", r->scale_pct, cfg_w);
    r->scale_y_pct = GetPrivateProfileIntW(wsec, L"scale_y", r->scale_pct, cfg_w);
    r->click_through = GetPrivateProfileIntW(wsec, L"click_through", 1, cfg_w) != 0;
    r->pause_fullscreen = GetPrivateProfileIntW(wsec, L"pause_fullscreen", 1, cfg_w) != 0;
    r->refresh_ms = GetPrivateProfileIntW(wsec, L"refresh_ms", 1000, cfg_w);
    r->is_user = is_user;
    g_ptr_array_add(out_rows, r);
}

static bool ini_has_any_meter(const char *path) {
    wchar_t wp[1024]; u8_to_w(path, wp, ARRAYSIZE(wp));
    FILE *f = _wfopen(wp, L"rb");
    if (!f) return false;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    if (n >= 2 && (unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE) {
        size_t wlen = (n - 2) / 2;
        char *u8 = (char *)malloc(wlen * 3 + 4);
        if (u8) {
            int o = WideCharToMultiByte(CP_UTF8, 0, (const wchar_t *)(buf + 2), (int)wlen, u8, (int)(wlen * 3 + 3), NULL, NULL);
            u8[o > 0 ? o : 0] = '\0';
            bool has = (purr_strcasestr(u8, "Meter=") != NULL || purr_strcasestr(u8, "Meter =") != NULL ||
                        purr_strcasestr(u8, "@include") != NULL);
            free(u8);
            return has;
        }
    }
    return (purr_strcasestr(buf, "Meter=") != NULL || purr_strcasestr(buf, "Meter =") != NULL ||
            purr_strcasestr(buf, "@include") != NULL);
}

static bool try_add_rmskin_manager(const char *pack_dir, const wchar_t *cfg_w, GPtrArray *out_rows) {
    char rmskin[1024];
    snprintf(rmskin, sizeof(rmskin), "%s\\RMSKIN.ini", pack_dir);
    wchar_t wrm[1024]; u8_to_w(rmskin, wrm, ARRAYSIZE(wrm));
    if (GetFileAttributesW(wrm) == INVALID_FILE_ATTRIBUTES) return false;
    wchar_t wload[512] = L"", wname[128] = L"", wauthor[96] = L"";
    GetPrivateProfileStringW(L"rmskin", L"Load", L"", wload, ARRAYSIZE(wload), wrm);
    if (!wload[0]) return false;
    GetPrivateProfileStringW(L"rmskin", L"Name", L"", wname, ARRAYSIZE(wname), wrm);
    GetPrivateProfileStringW(L"rmskin", L"Author", L"", wauthor, ARRAYSIZE(wauthor), wrm);
    char load_u8[512]; w_to_u8(wload, load_u8, sizeof(load_u8));
    for (char *p = load_u8; *p; p++) if (*p == '/') *p = '\\';
    char entry[1024];
    snprintf(entry, sizeof(entry), "%s\\Skins\\%s", pack_dir, load_u8);
    if (!g_file_test(entry, G_FILE_TEST_IS_REGULAR)) {
        snprintf(entry, sizeof(entry), "%s\\%s", pack_dir, load_u8);
        if (!g_file_test(entry, G_FILE_TEST_IS_REGULAR)) return false;
    }
    char name_u8[128] = "", author_u8[96] = "";
    w_to_u8(wname, name_u8, sizeof(name_u8));
    w_to_u8(wauthor, author_u8, sizeof(author_u8));
    char *bn = g_path_get_basename(pack_dir);
    char group[96]; scopy(group, sizeof(group), name_u8[0] ? name_u8 : (bn ? bn : "User"));
    g_free(bn);
    guint before = out_rows->len;
    add_skin_row(pack_dir, entry, group, group, true, cfg_w, out_rows);
    if (out_rows->len > before) {
        PurrWidgetRow *r = (PurrWidgetRow *)out_rows->pdata[out_rows->len - 1];
        if (name_u8[0]) scopy(r->title, sizeof(r->title), name_u8);
        if (author_u8[0]) scopy(r->author, sizeof(r->author), author_u8);
        scopy(r->group, sizeof(r->group), "Imported");
    }
    return true;
}

static void scan_skins_dir_rec(const char *base_root, const char *cur_dir, const char *dir_name,
                               const char *default_group, bool is_user, int depth_rem,
                               const wchar_t *cfg_w, GPtrArray *out_rows) {
    if (depth_rem < 0 || !g_file_test(cur_dir, G_FILE_TEST_IS_DIR)) return;
    /* Exact Rainmeter UX: when a pack folder provides RMSKIN.ini with Load=<manager.ini>,
     * show its single manager/entry skin instead of flooding the grid with internal helper .inis! */
    if (is_user && depth_rem < 5 && try_add_rmskin_manager(cur_dir, cfg_w, out_rows)) {
        return;
    }
    char pat[1024]; snprintf(pat, sizeof(pat), "%s\\*", cur_dir);
    wchar_t wpat[1024]; u8_to_w(pat, wpat, 1024);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(wpat, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[256]; w_to_u8(fd.cFileName, name, sizeof(name));
        char full[1024]; snprintf(full, sizeof(full), "%s\\%s", cur_dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!g_ascii_strcasecmp(name, "@Resources") || !g_ascii_strcasecmp(name, "Addons") ||
                !g_ascii_strcasecmp(name, "Layouts") || !g_ascii_strcasecmp(name, "Filler") ||
                !g_ascii_strcasecmp(name, "Extra") || !g_ascii_strcasecmp(name, "Position Help") ||
                !g_ascii_strcasecmp(name, "X,Y Position Help")) continue;
            scan_skins_dir_rec(base_root, full, name, default_group, is_user, depth_rem - 1, cfg_w, out_rows);
        } else if ((g_str_has_suffix(name, ".ini") || g_str_has_suffix(name, ".INI")) &&
                   g_ascii_strcasecmp(name, "RMSKIN.ini") != 0 &&
                   g_ascii_strcasecmp(name, "variables.ini") != 0 &&
                   ini_has_any_meter(full)) {
            add_skin_row(base_root, full, dir_name, default_group, is_user, cfg_w, out_rows);
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static void scan_skins_dir(const char *root, const char *group_name, bool is_user,
                           const wchar_t *cfg_w, GPtrArray *out_rows) {
    scan_skins_dir_rec(root, root, group_name, group_name, is_user, 5, cfg_w, out_rows);
}

void purr_widgets_load(GPtrArray *out_rows, bool *out_edit_mode) {
    wchar_t cfg_w[640]; get_widgets_cfg_w(cfg_w, ARRAYSIZE(cfg_w));
    if (out_edit_mode) *out_edit_mode = GetPrivateProfileIntW(L"__meta", L"edit_mode", 0, cfg_w) != 0;
    g_ptr_array_set_size(out_rows, 0);
    char bin_dir[MAX_PATH] = "", cfg_dir[512] = "";
    purr_sys_get_paths(cfg_dir, sizeof(cfg_dir), NULL, 0, bin_dir, sizeof(bin_dir));
    char root[1024]; snprintf(root, sizeof(root), "%s\\skins\\Purrallax", bin_dir);
    if (!g_file_test(root, G_FILE_TEST_IS_DIR)) snprintf(root, sizeof(root), "widgets\\skins\\Purrallax");
    scan_skins_dir(root, "Purrallax", false, cfg_w, out_rows);
    char uroot[1024]; snprintf(uroot, sizeof(uroot), "%s\\skins\\User", cfg_dir);
    scan_skins_dir(uroot, "User", true, cfg_w, out_rows);
}

void purr_widgets_save(GPtrArray *rows, bool edit_mode) {
    wchar_t cfg_w[640]; get_widgets_cfg_w(cfg_w, ARRAYSIZE(cfg_w));
    WritePrivateProfileStringW(L"__meta", L"edit_mode", edit_mode ? L"1" : L"0", cfg_w);
    if (!rows) return;
    for (guint i = 0; i < rows->len; i++) {
        PurrWidgetRow *r = (PurrWidgetRow *)rows->pdata[i];
        if (!r || !r->wid[0]) continue;
        wchar_t wsec[256], wval[1024];
        u8_to_w(r->wid, wsec, ARRAYSIZE(wsec));
        u8_to_w(r->title, wval, ARRAYSIZE(wval)); WritePrivateProfileStringW(wsec, L"title", wval, cfg_w);
        u8_to_w(r->group, wval, ARRAYSIZE(wval)); WritePrivateProfileStringW(wsec, L"group", wval, cfg_w);
        u8_to_w(r->author, wval, ARRAYSIZE(wval)); WritePrivateProfileStringW(wsec, L"author", wval, cfg_w);
        u8_to_w(r->anchor[0] ? r->anchor : "top_left", wval, ARRAYSIZE(wval)); WritePrivateProfileStringW(wsec, L"anchor", wval, cfg_w);
        u8_to_w(r->skin_path, wval, ARRAYSIZE(wval)); WritePrivateProfileStringW(wsec, L"skin_path", wval, cfg_w);
        wchar_t b[32];
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->enabled ? 1 : 0); WritePrivateProfileStringW(wsec, L"enabled", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->x); WritePrivateProfileStringW(wsec, L"x", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->y); WritePrivateProfileStringW(wsec, L"y", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->opacity_pct); WritePrivateProfileStringW(wsec, L"opacity", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->scale_pct); WritePrivateProfileStringW(wsec, L"scale", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->scale_x_pct); WritePrivateProfileStringW(wsec, L"scale_x", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->scale_y_pct); WritePrivateProfileStringW(wsec, L"scale_y", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->click_through ? 1 : 0); WritePrivateProfileStringW(wsec, L"click_through", b, cfg_w);
        _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", r->refresh_ms); WritePrivateProfileStringW(wsec, L"refresh_ms", b, cfg_w);
    }
}

void purr_widgets_sync_daemon(GPtrArray *rows, bool edit_mode) {
    purr_widgets_save(rows, edit_mode);
    bool any = false;
    if (rows) for (guint i = 0; i < rows->len; i++) if (((PurrWidgetRow *)rows->pdata[i])->enabled) any = true;
    if (any) ensure_host_running();
    pipe_call("widgets_reload", NULL, 0);
}

void purr_widgets_send_edit(bool edit_mode) {
    wchar_t cfg_w[640]; get_widgets_cfg_w(cfg_w, ARRAYSIZE(cfg_w));
    WritePrivateProfileStringW(L"__meta", L"edit_mode", edit_mode ? L"1" : L"0", cfg_w);
    ensure_host_running();
    pipe_call(edit_mode ? "widgets_edit 1" : "widgets_edit 0", NULL, 0);
}

bool purr_widgets_render_preview(const char *ini_path, const char *png_out) {
    return purr_win_widgets_render_preview(ini_path, png_out);
}

bool purr_widgets_import_rmskin(const char *rmskin_path) {
    if (!rmskin_path || !rmskin_path[0]) return false;
    char cfg_dir[512] = "";
    purr_sys_get_paths(cfg_dir, sizeof(cfg_dir), NULL, 0, NULL, 0);
    char *bn = g_path_get_basename(rmskin_path);
    char name[128]; scopy(name, sizeof(name), bn); g_free(bn);
    char *dot = strrchr(name, '.'); if (dot) *dot = '\0';
    char safe[128]; sanitize_str(name, safe, sizeof(safe));
    char dst[1024]; snprintf(dst, sizeof(dst), "%s\\skins\\User\\%s", cfg_dir, safe);
    g_mkdir_with_parents(dst, 0755);
    wchar_t wcmd[2048], wsrc[1024], wdst[1024];
    u8_to_w(rmskin_path, wsrc, 1024); u8_to_w(dst, wdst, 1024);
    _snwprintf_s(wcmd, ARRAYSIZE(wcmd), _TRUNCATE, L"\"C:\\Windows\\System32\\tar.exe\" -xf \"%s\" -C \"%s\"", wsrc, wdst);
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE hn = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    STARTUPINFOW si = { sizeof(si) };
    if (hn != INVALID_HANDLE_VALUE) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = hn; si.hStdOutput = hn; si.hStdError = hn;
    }
    PROCESS_INFORMATION pi = { 0 };
    if (!CreateProcessW(NULL, wcmd, NULL, NULL, hn != INVALID_HANDLE_VALUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        if (hn != INVALID_HANDLE_VALUE) CloseHandle(hn);
        return false;
    }
    if (hn != INVALID_HANDLE_VALUE) CloseHandle(hn);
    DWORD wr = WaitForSingleObject(pi.hProcess, 30000);
    if (wr == WAIT_TIMEOUT) { TerminateProcess(pi.hProcess, 1); }
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return code == 0;
}

void purr_widgets_fetch_comm(GPtrArray *out_items, char *err, size_t err_sz) {
    GByteArray *buf = g_byte_array_new();
    if (purr_http_get_mem(DEFAULT_WIDGETS_URL, buf, 15, err, err_sz) && buf->len > 0) {
        g_byte_array_append(buf, (const guint8 *)"", 1);
        const char *p = strchr((const char *)buf->data, '[');
        char pdir[512];
        snprintf(pdir, sizeof(pdir), "%s\\Purrallax\\widget_previews", g_get_user_cache_dir());
        g_mkdir_with_parents(pdir, 0755);
        while (p && (p = strchr(p, '{')) != NULL) {
            const char *e = find_obj_end(p);
            char id[128] = "", title[128] = "";
            if (json_get_str(p, e, "id", id, sizeof(id)) &&
                (json_get_str(p, e, "name", title, sizeof(title)) || json_get_str(p, e, "title", title, sizeof(title)))) {
                PurrCommWidget *cw = g_new0(PurrCommWidget, 1);
                scopy(cw->id, sizeof(cw->id), id);
                scopy(cw->title, sizeof(cw->title), title);
                json_get_str(p, e, "pack", cw->pack, sizeof(cw->pack));
                json_get_str(p, e, "author", cw->author, sizeof(cw->author));
                json_get_str(p, e, "description", cw->desc, sizeof(cw->desc));
                json_get_str(p, e, "license", cw->license, sizeof(cw->license));
                if (purr_strcasestr(cw->license, "Rainmeter")) scopy(cw->license, sizeof(cw->license), "Rainmeter");
                json_get_str(p, e, "preview_url", cw->preview_url, sizeof(cw->preview_url));
                json_get_str(p, e, "download_url", cw->download_url, sizeof(cw->download_url));
                json_get_str(p, e, "sha256", cw->sha256, sizeof(cw->sha256));
                cw->meter_count = (int)json_get_int(p, e, "meters", 0);
                cw->size_bytes = (long)json_get_int(p, e, "size", 0);
                if (cw->size_bytes == 0) cw->size_bytes = (long)json_get_int(p, e, "size_bytes", 0);
                char safe[128]; sanitize_str(id, safe, sizeof(safe));
                snprintf(cw->preview_path, sizeof(cw->preview_path), "%s\\%s.png", pdir, safe);
                g_ptr_array_add(out_items, cw);
            }
            p = e;
        }
    }
    g_byte_array_free(buf, TRUE);
}

bool purr_widgets_install_comm(const PurrCommWidget *cw, char *err, size_t err_sz) {
    if (!cw || !cw->download_url[0]) {
        if (err && err_sz) scopy(err, err_sz, "Missing widget download URL");
        return false;
    }
    char safe[128]; sanitize_str(cw->id, safe, sizeof(safe));
    char tmp[1024]; snprintf(tmp, sizeof(tmp), "%s\\%s.rmskin", g_getenv("TEMP") ? g_getenv("TEMP") : ".", safe);
    if (!purr_http_get_file(cw->download_url, tmp, cw->sha256, 60, err, err_sz)) return false;
    bool ok = purr_widgets_import_rmskin(tmp);
    DeleteFileA(tmp);
    if (!ok && err && err_sz) scopy(err, err_sz, "Failed to unpack .rmskin archive");
    return ok;
}

static void delete_dir_rec_w(const wchar_t *dir) {
    wchar_t pat[1024];
    _snwprintf_s(pat, ARRAYSIZE(pat), _TRUNCATE, L"%s\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            wchar_t full[1024];
            _snwprintf_s(full, ARRAYSIZE(full), _TRUNCATE, L"%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_dir_rec_w(full);
            else { SetFileAttributesW(full, FILE_ATTRIBUTE_NORMAL); DeleteFileW(full); }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    RemoveDirectoryW(dir);
}

bool purr_widgets_remove(const PurrWidgetRow *row) {
    if (!row || !row->is_user || !row->skin_path[0]) return false;
    char cfg_dir[512] = "", uroot[1024] = "";
    purr_sys_get_paths(cfg_dir, sizeof(cfg_dir), NULL, 0, NULL, 0);
    snprintf(uroot, sizeof(uroot), "%s\\skins\\User", cfg_dir);
    size_t ulen = strlen(uroot);
    if (_strnicmp(row->skin_path, uroot, ulen) != 0) return false;
    const char *rel = row->skin_path + ulen;
    if (*rel == '\\' || *rel == '/') rel++;
    if (!*rel) return false;
    /* Delete the top-level installed pack folder under skins\User\<pack> (never escapes uroot) */
    char target[1024];
    const char *sl = rel;
    while (*sl && *sl != '\\' && *sl != '/') sl++;
    if (*sl) snprintf(target, sizeof(target), "%s\\%.*s", uroot, (int)(sl - rel), rel);
    else snprintf(target, sizeof(target), "%s\\%s", uroot, rel);

    wchar_t wtarget[1024]; u8_to_w(target, wtarget, ARRAYSIZE(wtarget));
    DWORD attr = GetFileAttributesW(wtarget);
    if (attr != INVALID_FILE_ATTRIBUTES) {
        if (attr & FILE_ATTRIBUTE_DIRECTORY) delete_dir_rec_w(wtarget);
        else { SetFileAttributesW(wtarget, FILE_ATTRIBUTE_NORMAL); DeleteFileW(wtarget); }
    }
    /* Remove cached preview and widgets.cfg section */
    if (row->preview_path[0]) {
        wchar_t wp[1024]; u8_to_w(row->preview_path, wp, ARRAYSIZE(wp));
        DeleteFileW(wp);
    }
    wchar_t cfg_w[640], wsec[256];
    get_widgets_cfg_w(cfg_w, ARRAYSIZE(cfg_w));
    u8_to_w(row->wid, wsec, ARRAYSIZE(wsec));
    WritePrivateProfileStringW(wsec, NULL, NULL, cfg_w);
    return true;
}

/* ---------------- Local Evolving Taste Engine (1:1 port of Linux purr_sys.c) ---------------- */
static GHashTable *g_taste_tags = NULL;   /* tag -> double* */
static GHashTable *g_taste_tod[4];        /* morning / afternoon / evening / night */
static double g_taste_src[3] = { 0 };     /* wallhaven / motionbgs / community */
static int g_taste_events = 0;
static gint64 g_taste_last_decay = 0;

static int current_tod_bucket(void) {
    SYSTEMTIME st; GetLocalTime(&st);
    int h = (int)st.wHour;
    if (h >= 5 && h < 12) return 0;   /* morning */
    if (h >= 12 && h < 17) return 1;  /* afternoon */
    if (h >= 17 && h < 21) return 2;  /* evening */
    return 3;                         /* night */
}

static bool is_stop_word(const char *w) {
    static const char *const stops[] = {
        "the", "and", "for", "with", "from", "live", "wallpaper", "wallpapers",
        "wallhaven", "motionbgs", "purrallax", "video", "image", "mp4", "1080p",
        "2160p", "3840x2160", "1920x1080", "hd", "4k", "fps", "general", "logo", NULL
    };
    if (!w || strlen(w) < 3) return true;
    for (int i = 0; stops[i]; i++) if (g_ascii_strcasecmp(w, stops[i]) == 0) return true;
    bool all_digit = true, has_digit = false;
    size_t len = strlen(w);
    for (const char *p = w; *p; p++) {
        if (isdigit((unsigned char)*p)) has_digit = true;
        else all_digit = false;
    }
    if (all_digit) return true;
    /* Ignore Wallhaven random 6-char hash IDs (e.g. jer7jw, k8rgd6, 5y69g8) */
    if (len == 6 && has_digit) return true;
    return false;
}

static void taste_add_tag(GHashTable *ht, const char *tok, double w) {
    if (!ht || !tok || !tok[0]) return;
    double *cur = (double *)g_hash_table_lookup(ht, tok);
    if (!cur) { cur = g_new0(double, 1); g_hash_table_insert(ht, g_strdup(tok), cur); }
    *cur += w;
}

static void taste_path(char *out, size_t sz) {
    char cdir[512]; purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    g_mkdir_with_parents(cdir, 0755);
    snprintf(out, sz, "%s\\taste.json", cdir);
}

static void taste_decay_table(GHashTable *ht, double factor) {
    if (!ht) return;
    for (guint i = 0; i < ht->cap; i++) {
        if (ht->slots[i].state != 1) continue;
        double *val = (double *)ht->slots[i].val;
        *val *= factor;
        if (*val < 0.05) {
            if (ht->key_destroy) ht->key_destroy(ht->slots[i].key);
            if (ht->val_destroy) ht->val_destroy(ht->slots[i].val);
            ht->slots[i].key = NULL;
            ht->slots[i].val = NULL;
            ht->slots[i].state = 2;
            ht->len--;
        }
    }
}

static void taste_write_obj(FILE *f, GHashTable *ht) {
    fputc('{', f);
    bool first = true;
    if (ht) {
        for (guint i = 0; i < ht->cap; i++) {
            if (ht->slots[i].state != 1) continue;
            if (!first) fputc(',', f);
            first = false;
            fprintf(f, "\"%s\":%.4f", (const char *)ht->slots[i].key, *(double *)ht->slots[i].val);
        }
    }
    fputc('}', f);
}

static void taste_parse_obj(const char *s, const char *end, GHashTable *ht) {
    if (!s || !end || !ht) return;
    const char *p = s;
    while (p < end) {
        while (p < end && *p != '"' && *p != '}') p++;
        if (p >= end || *p == '}') break;
        p++;
        const char *ks = p;
        while (p < end && *p != '"') p++;
        if (p >= end) break;
        size_t kl = (size_t)(p - ks);
        p++;
        while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')) p++;
        char *ne = NULL;
        double v = strtod(p, &ne);
        if (kl > 0 && kl < 96 && ne > p) {
            char key[96]; memcpy(key, ks, kl); key[kl] = '\0';
            taste_add_tag(ht, key, v);
        }
        p = (ne > p) ? ne : p + 1;
    }
}

static void taste_save(void) {
    if (!g_taste_tags) return;
    char path[640], tmp[680]; taste_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%lu", path, (unsigned long)GetCurrentProcessId());
    wchar_t wtmp[680], wpath[640]; u8_to_w(tmp, wtmp, ARRAYSIZE(wtmp)); u8_to_w(path, wpath, ARRAYSIZE(wpath));
    FILE *f = _wfopen(wtmp, L"wb");
    if (!f) return;
    fprintf(f, "{\"events\":%d,\"last_decay\":%lld,\"sources\":[%.4f,%.4f,%.4f],\"tags\":",
            g_taste_events, (long long)g_taste_last_decay, g_taste_src[0], g_taste_src[1], g_taste_src[2]);
    taste_write_obj(f, g_taste_tags);
    fputs(",\"tod\":[", f);
    for (int t = 0; t < 4; t++) { if (t > 0) fputc(',', f); taste_write_obj(f, g_taste_tod[t]); }
    fputs("]}", f);
    fclose(f);
    MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING);
}

void purr_taste_init(void) {
    if (g_taste_tags) return;
    g_taste_tags = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    for (int t = 0; t < 4; t++) g_taste_tod[t] = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    char path[640]; taste_path(path, sizeof(path));
    wchar_t wpath[640]; u8_to_w(path, wpath, ARRAYSIZE(wpath));
    FILE *f = _wfopen(wpath, L"rb");
    if (f) {
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz > 2 && sz < 4 * 1024 * 1024) {
            char *buf = (char *)malloc((size_t)sz + 1);
            if (buf) {
                size_t rd = fread(buf, 1, (size_t)sz, f);
                buf[rd] = '\0';
                const char *end = buf + rd;
                g_taste_events = (int)json_get_int(buf, end, "events", 0);
                g_taste_last_decay = (gint64)json_get_int(buf, end, "last_decay", 0);
                const char *sp = strstr(buf, "\"sources\"");
                if (sp && (sp = strchr(sp, '[')) != NULL) {
                    sp++;
                    for (int i = 0; i < 3; i++) {
                        while (*sp == ' ' || *sp == ',') sp++;
                        char *ne = NULL; g_taste_src[i] = strtod(sp, &ne);
                        if (ne > sp) sp = ne; else break;
                    }
                }
                const char *tp = strstr(buf, "\"tags\"");
                if (tp && (tp = strchr(tp, '{')) != NULL) {
                    const char *te = find_obj_end(tp);
                    taste_parse_obj(tp + 1, te, g_taste_tags);
                }
                const char *dp = strstr(buf, "\"tod\"");
                if (dp && (dp = strchr(dp, '[')) != NULL) {
                    dp++;
                    for (int t = 0; t < 4; t++) {
                        dp = strchr(dp, '{'); if (!dp) break;
                        const char *de = find_obj_end(dp);
                        taste_parse_obj(dp + 1, de, g_taste_tod[t]);
                        dp = de;
                    }
                }
                free(buf);
            }
        }
        fclose(f);
    }
    /* Daily exponential decay so recommendations evolve with changing preferences */
    gint64 now = (gint64)time(NULL);
    if (g_taste_last_decay == 0) g_taste_last_decay = now;
    else if (now - g_taste_last_decay > 86400) {
        double days = (double)(now - g_taste_last_decay) / 86400.0;
        double f = pow(0.95, fmin(days, 30.0));
        taste_decay_table(g_taste_tags, f);
        for (int t = 0; t < 4; t++) taste_decay_table(g_taste_tod[t], f);
        for (int i = 0; i < 3; i++) g_taste_src[i] *= f;
        g_taste_last_decay = now;
        taste_save();
    }
}

void purr_taste_free(void) {
    if (!g_taste_tags) return;
    taste_save();
    g_hash_table_destroy(g_taste_tags);
    g_taste_tags = NULL;
    for (int t = 0; t < 4; t++) {
        if (g_taste_tod[t]) { g_hash_table_destroy(g_taste_tod[t]); g_taste_tod[t] = NULL; }
    }
}

void purr_taste_record(const char *text, int source, double weight) {
    if (!g_taste_tags) purr_taste_init();
    if (source >= 0 && source < 3) g_taste_src[source] += weight;
    g_taste_events++;
    int tod = current_tod_bucket();
    if (text && text[0]) {
        char *lo = g_ascii_strdown(text, -1);
        char *p = lo;
        while (*p) {
            while (*p && !isalnum((unsigned char)*p)) p++;
            char *st = p;
            while (*p && isalnum((unsigned char)*p)) p++;
            if (p > st) {
                char saved = *p; *p = '\0';
                if (!is_stop_word(st)) {
                    taste_add_tag(g_taste_tags, st, weight);
                    taste_add_tag(g_taste_tod[tod], st, weight * 1.4);
                }
                *p = saved;
            }
        }
        g_free(lo);
    }
    taste_save();
}

static uint32_t g_taste_rng = 0x9E3779B9u;
static double taste_rand_jitter(void) {
    g_taste_rng ^= (uint32_t)GetTickCount();
    g_taste_rng ^= g_taste_rng << 13;
    g_taste_rng ^= g_taste_rng >> 17;
    g_taste_rng ^= g_taste_rng << 5;
    return ((double)(g_taste_rng & 0xFFFFu) / 65535.0) * 0.35;
}

static double taste_score_item(const PurrDiscoverItem *it, int tod) {
    if (!it || !g_taste_tags) return 0.0;
    double score = 0.0;
    char combined[320];
    snprintf(combined, sizeof(combined), "%s %s", it->title, it->meta);
    char *lo = g_ascii_strdown(combined, -1);
    char *p = lo;
    while (*p) {
        while (*p && !isalnum((unsigned char)*p)) p++;
        char *st = p;
        while (*p && isalnum((unsigned char)*p)) p++;
        if (p > st) {
            char saved = *p; *p = '\0';
            if (!is_stop_word(st)) {
                double *gv = (double *)g_hash_table_lookup(g_taste_tags, st);
                double *tv = (double *)g_hash_table_lookup(g_taste_tod[tod], st);
                if (gv) score += *gv;
                if (tv) score += (*tv) * 1.6;
            }
            *p = saved;
        }
    }
    g_free(lo);
    score += taste_rand_jitter();
    return score;
}

typedef struct { PurrDiscoverItem *it; double score; } ScoredItem;
static int __cdecl cmp_scored_win(const void *a, const void *b) {
    double da = ((const ScoredItem *)a)->score, db = ((const ScoredItem *)b)->score;
    return (db > da) ? 1 : (db < da ? -1 : 0);
}

void purr_taste_rank_discover(GPtrArray *items, int source) {
    (void)source;
    if (!items || items->len < 2 || !g_taste_tags || g_taste_events < 2) return;
    int tod = current_tod_bucket();
    guint n = items->len;
    ScoredItem *arr = g_new(ScoredItem, n);
    for (guint i = 0; i < n; i++) {
        arr[i].it = (PurrDiscoverItem *)items->pdata[i];
        arr[i].score = taste_score_item(arr[i].it, tod);
    }
    qsort(arr, n, sizeof(ScoredItem), cmp_scored_win);
    for (guint i = 0; i < n; i++) items->pdata[i] = arr[i].it;
    g_free(arr);
}

typedef struct { const char *k; double v; } TagRank;
static int __cdecl cmp_tag_rank_desc(const void *a, const void *b) {
    double da = ((const TagRank *)a)->v, db = ((const TagRank *)b)->v;
    return (db > da) ? 1 : (db < da ? -1 : 0);
}

static bool taste_pick_query_for_page(int page, char *out, size_t sz) {
    if (!out || sz == 0 || !g_taste_tags || g_taste_events < 2) return false;
    int tod = current_tod_bucket();
    GHashTable *ht = (g_taste_tod[tod] && g_taste_tod[tod]->len > 0) ? g_taste_tod[tod] : g_taste_tags;
    TagRank top[32]; int n = 0;
    for (guint i = 0; i < ht->cap && n < 32; i++) {
        if (ht->slots[i].state != 1) continue;
        const char *k = (const char *)ht->slots[i].key;
        if (is_stop_word(k)) continue;
        top[n].k = k; top[n].v = *(double *)ht->slots[i].val; n++;
    }
    if (n == 0 && ht != g_taste_tags) {
        ht = g_taste_tags;
        for (guint i = 0; i < ht->cap && n < 32; i++) {
            if (ht->slots[i].state != 1) continue;
            const char *k = (const char *)ht->slots[i].key;
            if (is_stop_word(k)) continue;
            top[n].k = k; top[n].v = *(double *)ht->slots[i].val; n++;
        }
    }
    if (n == 0) return false;
    qsort(top, (size_t)n, sizeof(TagRank), cmp_tag_rank_desc);
    int pool = n < 4 ? n : 4;
    int pick = (page > 0 ? (page - 1) : 0) % pool;
    scopy(out, sz, top[pick].k);
    return true;
}

bool purr_taste_top_query(char *out, size_t sz) {
    if (!out || sz == 0 || !g_taste_tags || g_taste_events < 2) return false;
    return taste_pick_query_for_page(1, out, sz);
}

int purr_taste_total_events(void) { return g_taste_events; }

/* ---------------- Wallpaper + Widget Presets (Windows) ---------------- */
static void win_presets_paths(char *ini_out, size_t isz, char *dir_out, size_t dsz) {
    char cdir[512] = ""; purr_sys_get_paths(cdir, sizeof(cdir), NULL, 0, NULL, 0);
    if (ini_out && isz) snprintf(ini_out, isz, "%s\\presets.ini", cdir);
    if (dir_out && dsz) {
        snprintf(dir_out, dsz, "%s\\presets", cdir);
        wchar_t wd[512]; u8_to_w(dir_out, wd, ARRAYSIZE(wd));
        CreateDirectoryW(wd, NULL);
    }
}

static void win_preset_slug(const char *name, char *out, size_t sz) {
    size_t j = 0;
    for (size_t i = 0; name && name[i] && j + 1 < sz; i++) {
        unsigned char c = (unsigned char)name[i];
        if (isalnum(c)) out[j++] = (char)tolower(c);
        else if ((c == ' ' || c == '-' || c == '_') && j > 0 && out[j - 1] != '_') out[j++] = '_';
    }
    while (j > 0 && out[j - 1] == '_') j--;
    out[j] = '\0';
    if (!out[0]) scopy(out, sz, "preset");
}

void purr_presets_load(GPtrArray *out_presets) {
    g_ptr_array_set_size(out_presets, 0);
    char ip[640], pd[640]; win_presets_paths(ip, sizeof(ip), pd, sizeof(pd));
    wchar_t wi[640]; u8_to_w(ip, wi, ARRAYSIZE(wi));
    wchar_t active_w[96] = L"";
    GetPrivateProfileStringW(L"__meta", L"active", L"", active_w, ARRAYSIZE(active_w), wi);
    char active[96] = ""; w_to_u8(active_w, active, sizeof(active));
    wchar_t secs[4096] = L"";
    DWORD sn = GetPrivateProfileSectionNamesW(secs, ARRAYSIZE(secs), wi);
    if (sn == 0) return;
    for (wchar_t *s = secs; *s; s += wcslen(s) + 1) {
        if (wcscmp(s, L"__meta") == 0) continue;
        PurrPreset *p = g_new0(PurrPreset, 1);
        w_to_u8(s, p->id, sizeof(p->id));
        wchar_t buf[1024] = L"";
        GetPrivateProfileStringW(s, L"name", s, buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->name, sizeof(p->name));
        GetPrivateProfileStringW(s, L"media", L"", buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->media, sizeof(p->media));
        GetPrivateProfileStringW(s, L"depth", L"", buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->depth, sizeof(p->depth));
        GetPrivateProfileStringW(s, L"kind", L"video", buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->kind, sizeof(p->kind));
        GetPrivateProfileStringW(s, L"fit", L"fill", buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->fit, sizeof(p->fit));
        GetPrivateProfileStringW(s, L"arrangement", L"per_display", buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->arrangement, sizeof(p->arrangement));
        GetPrivateProfileStringW(s, L"widgets_file", L"", buf, ARRAYSIZE(buf), wi); w_to_u8(buf, p->widgets_file, sizeof(p->widgets_file));
        p->widget_count = GetPrivateProfileIntW(s, L"widget_count", 0, wi);
        p->is_active = (strcmp(p->id, active) == 0);
        g_ptr_array_add(out_presets, p);
    }
}

bool purr_presets_save_current(const PurrConfig *cfg, GPtrArray *w_rows, const char *name, char *err, size_t err_sz) {
    if (!cfg || !name || !name[0]) { if (err && err_sz) scopy(err, err_sz, "Enter a preset name"); return false; }
    char ip[640], pd[640]; win_presets_paths(ip, sizeof(ip), pd, sizeof(pd));
    char id[96]; win_preset_slug(name, id, sizeof(id));
    char wdst[640]; snprintf(wdst, sizeof(wdst), "%s\\%s.cfg", pd, id);
    wchar_t wsrc[640], wd[640]; get_widgets_cfg_w(wsrc, ARRAYSIZE(wsrc)); u8_to_w(wdst, wd, ARRAYSIZE(wd));
    CopyFileW(wsrc, wd, FALSE);
    int wc = 0;
    if (w_rows) for (guint i = 0; i < w_rows->len; i++) if (((const PurrWidgetRow *)w_rows->pdata[i])->enabled) wc++;
    wchar_t wi[640], ws[96], vb[1024];
    u8_to_w(ip, wi, ARRAYSIZE(wi)); u8_to_w(id, ws, ARRAYSIZE(ws));
    WritePrivateProfileStringW(L"__meta", L"active", ws, wi);
    u8_to_w(name, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"name", vb, wi);
    u8_to_w(cfg->last_media, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"media", vb, wi);
    u8_to_w(cfg->last_depth, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"depth", vb, wi);
    u8_to_w(cfg->last_kind, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"kind", vb, wi);
    u8_to_w(cfg->fit, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"fit", vb, wi);
    u8_to_w(cfg->arrangement, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"arrangement", vb, wi);
    u8_to_w(wdst, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(ws, L"widgets_file", vb, wi);
    _snwprintf_s(vb, ARRAYSIZE(vb), _TRUNCATE, L"%d", wc); WritePrivateProfileStringW(ws, L"widget_count", vb, wi);
    return true;
}

bool purr_presets_apply(PurrConfig *cfg, GPtrArray *w_rows, const PurrPreset *p, char *err, size_t err_sz) {
    if (!cfg || !p) return false;
    char ip[640], pd[640]; win_presets_paths(ip, sizeof(ip), pd, sizeof(pd));
    wchar_t wi[640], ws[96]; u8_to_w(ip, wi, ARRAYSIZE(wi)); u8_to_w(p->id, ws, ARRAYSIZE(ws));
    if (p->widgets_file[0]) {
        wchar_t wsrc[640], wdst[640]; u8_to_w(p->widgets_file, wsrc, ARRAYSIZE(wsrc)); get_widgets_cfg_w(wdst, ARRAYSIZE(wdst));
        CopyFileW(wsrc, wdst, FALSE);
    }
    if (w_rows) { bool em = false; purr_widgets_load(w_rows, &em); purr_widgets_sync_daemon(w_rows, false); }
    bool ok = true;
    if (p->media[0]) ok = purr_apply_item(cfg, p->media, p->depth, p->kind, p->display_connector, err, err_sz);
    WritePrivateProfileStringW(L"__meta", L"active", ws, wi);
    return ok;
}

bool purr_presets_delete(const char *id) {
    if (!id || !id[0]) return false;
    char ip[640], pd[640]; win_presets_paths(ip, sizeof(ip), pd, sizeof(pd));
    wchar_t wi[640], ws[96]; u8_to_w(ip, wi, ARRAYSIZE(wi)); u8_to_w(id, ws, ARRAYSIZE(ws));
    WritePrivateProfileStringW(ws, NULL, NULL, wi);
    return true;
}

bool purr_presets_cycle(PurrConfig *cfg, GPtrArray *w_rows, int dir, char *out_name, size_t out_sz) {
    GPtrArray *list = g_ptr_array_new_with_free_func(g_free);
    purr_presets_load(list);
    if (list->len == 0) { g_ptr_array_free(list, TRUE); return false; }
    int cur = -1;
    for (guint i = 0; i < list->len; i++) if (((PurrPreset *)list->pdata[i])->is_active) { cur = (int)i; break; }
    int n = (int)list->len;
    int next = (cur < 0) ? 0 : (((cur + (dir >= 0 ? 1 : -1)) % n + n) % n);
    PurrPreset *p = (PurrPreset *)list->pdata[next];
    char err[160] = "";
    bool ok = purr_presets_apply(cfg, w_rows, p, err, sizeof(err));
    if (ok && out_name && out_sz) scopy(out_name, out_sz, p->name);
    g_ptr_array_free(list, TRUE);
    return ok;
}

void purr_presets_load_keys(char *prev_out, size_t psz, char *next_out, size_t nsz) {
    char ip[640], pd[640]; win_presets_paths(ip, sizeof(ip), pd, sizeof(pd));
    wchar_t wi[640]; u8_to_w(ip, wi, ARRAYSIZE(wi));
    wchar_t buf[64] = L"";
    GetPrivateProfileStringW(L"__meta", L"key_prev", L"Super+Alt+[", buf, ARRAYSIZE(buf), wi);
    if (prev_out && psz) { w_to_u8(buf, prev_out, psz); if (!prev_out[0]) scopy(prev_out, psz, "Super+Alt+["); }
    GetPrivateProfileStringW(L"__meta", L"key_next", L"Super+Alt+]", buf, ARRAYSIZE(buf), wi);
    if (next_out && nsz) { w_to_u8(buf, next_out, nsz); if (!next_out[0]) scopy(next_out, nsz, "Super+Alt+]"); }
}

void purr_presets_save_keys(const char *prev_bind, const char *next_bind) {
    char ip[640], pd[640]; win_presets_paths(ip, sizeof(ip), pd, sizeof(pd));
    wchar_t wi[640], vb[64]; u8_to_w(ip, wi, ARRAYSIZE(wi));
    if (prev_bind && prev_bind[0]) { u8_to_w(prev_bind, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(L"__meta", L"key_prev", vb, wi); }
    if (next_bind && next_bind[0]) { u8_to_w(next_bind, vb, ARRAYSIZE(vb)); WritePrivateProfileStringW(L"__meta", L"key_next", vb, wi); }
}

bool purr_presets_global_keys_registered(void) { return false; }

uint64_t purr_presets_mtime(void) { return 0; }

bool purr_presets_bind_global_keys(const char *prev_bind, const char *next_bind, char *msg, size_t msg_sz) {
    const char *pb = (prev_bind && prev_bind[0]) ? prev_bind : "Super+Alt+[";
    const char *nb = (next_bind && next_bind[0]) ? next_bind : "Super+Alt+]";
    purr_presets_save_keys(pb, nb);
    if (msg && msg_sz) snprintf(msg, msg_sz, "Saved %s / %s (active inside Studio)", pb, nb);
    return true;
}
