/* SPDX-License-Identifier: MIT
 * Native zero-dependency Windows Desktop Widgets overlay for Purrallax.
 * Parses Rainmeter-compatible .ini skins (MinimalClock, SystemStats, PowerNet,
 * NowPlaying, and user-imported .rmskin/.ini files) and renders crisp per-pixel
 * alpha layered windows (UpdateLayeredWindow + Direct2D + DirectWrite) using
 * built-in Windows system APIs (GetSystemTimes, GlobalMemoryStatusEx,
 * GetDiskFreeSpaceExW, GetIfTable2, GetSystemPowerStatus).
 */
#define UNICODE
#define _UNICODE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite_3.h>
#include <wincodec.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.media.control.h>
#include <windows.storage.h>
#include <windows.system.userprofile.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "runtimeobject.lib")

template <class T>
static inline void SafeRel(T **pp) { if (*pp) { (*pp)->Release(); *pp = nullptr; } }

template <class T>
static inline T clamp_v(T v, T lo, T hi) { return v < lo ? lo : (v > hi ? hi : v); }

static std::wstring u8w(const std::string &s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::string wu8(const wchar_t *w) {
    if (!w || !w[0]) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    return s;
}

static std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ') b--;
    return s.substr(a, b - a);
}

static std::string lower_s(std::string s) {
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static D2D1_COLOR_F parse_rgba(const std::string &val, D2D1_COLOR_F fb) {
    int r = 255, g = 255, b = 255, a = 255;
    int got = sscanf(val.c_str(), "%d,%d,%d,%d", &r, &g, &b, &a);
    if (got >= 3) {
        if (got == 3) a = 255;
        return D2D1::ColorF(
            clamp_v(r, 0, 255) / 255.0f,
            clamp_v(g, 0, 255) / 255.0f,
            clamp_v(b, 0, 255) / 255.0f,
            clamp_v(a, 0, 255) / 255.0f);
    }
    return fb;
}

struct IniSection {
    std::string name;
    std::map<std::string, std::string> kv;
    std::string get(const char *k, const char *fb = "") const {
        auto it = kv.find(lower_s(k));
        return (it != kv.end()) ? it->second : std::string(fb);
    }
};

struct SkinFonts {
    IDWriteFontCollection *collection = nullptr;
    ~SkinFonts() { SafeRel(&collection); }
};

struct ClickZone {
    float x = 0, y = 0, w = 0, h = 0;
    int action = 0; /* 1=prev, 2=playpause, 3=next, 4=play, 5=pause, 6=seek */
};

struct ParsedSkin {
    int update_ms = 1000;
    float w = 260.0f, h = 110.0f;
    float origin_x = 0.0f, origin_y = 0.0f;
    bool has_shape = false;
    bool has_buttons = false;
    bool bounds_computed = false;
    bool uses_net = false;
    bool uses_sys = false;
    bool uses_media = false;
    bool uses_time = false;
    bool uses_sec = false;
    std::string res_dir;
    std::string ini_dir;
    std::shared_ptr<SkinFonts> fonts;
    std::map<std::string, std::string> vars;
    std::vector<IniSection> sections;
    std::map<std::string, std::vector<double>> history;
    std::vector<ClickZone> click_zones;

    std::string subst(std::string s) const {
        for (int pass = 0; pass < 3; pass++) {
            size_t p = 0;
            while ((p = s.find('#', p)) != std::string::npos) {
                size_t q = s.find('#', p + 1);
                if (q == std::string::npos) break;
                std::string k = lower_s(s.substr(p + 1, q - p - 1));
                auto it = vars.find(k);
                if (it != vars.end()) {
                    s.replace(p, q - p + 1, it->second);
                    p += it->second.size();
                } else {
                    p = q + 1;
                }
            }
        }
        return s;
    }
};

/* Tiny safe arithmetic evaluator for Rainmeter expressions like (14*#Scale#), (340*#Scale#) */
struct ExprParser {
    const char *p = nullptr;
    double parse_num() {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '(') { p++; double v = parse_add(); while (*p == ' ' || *p == '\t') p++; if (*p == ')') p++; return v; }
        if (*p == '-') { p++; return -parse_num(); }
        if (*p == '+') { p++; return parse_num(); }
        char *end = nullptr;
        double v = strtod(p, &end);
        if (end == p) return 0.0;
        p = end;
        return v;
    }
    double parse_mul() {
        double v = parse_num();
        for (;;) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '*') { p++; v *= parse_num(); }
            else if (*p == '/') { p++; double d = parse_num(); if (d != 0.0) v /= d; }
            else break;
        }
        return v;
    }
    double parse_add() {
        double v = parse_mul();
        for (;;) {
            while (*p == ' ' || *p == '\t') p++;
            if (*p == '+') { p++; v += parse_mul(); }
            else if (*p == '-') { p++; v -= parse_mul(); }
            else break;
        }
        return v;
    }
};

static double eval_expr(const std::string &s, double fb = 0.0) {
    if (s.empty()) return fb;
    ExprParser ep; ep.p = s.c_str();
    double v = ep.parse_add();
    return std::isfinite(v) ? v : fb;
}

static std::string upper_s(std::string s) {
    for (char &c : s) c = (char)toupper((unsigned char)c);
    return s;
}

static std::string dir_of(const std::string &path) {
    size_t s1 = path.find_last_of('\\'), s2 = path.find_last_of('/');
    size_t p = (s1 == std::string::npos) ? s2 : ((s2 == std::string::npos) ? s1 : std::max(s1, s2));
    return (p == std::string::npos) ? "" : path.substr(0, p);
}

static std::string find_resources_dir(const std::string &ini_path) {
    std::string d = dir_of(ini_path);
    for (int i = 0; i < 4 && !d.empty(); i++) {
        std::string cand = d + "\\@Resources";
        if (GetFileAttributesW(u8w(cand).c_str()) != INVALID_FILE_ATTRIBUTES) return cand + "\\";
        d = dir_of(d);
    }
    return dir_of(ini_path) + "\\";
}

static void load_inc_vars(const std::string &inc_path, std::map<std::string, std::string> &vars) {
    FILE *f = _wfopen(u8w(inc_path).c_str(), L"rb");
    if (!f) return;
    char line[1024];
    bool in_vars = false;
    while (fgets(line, sizeof(line), f)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == ';') continue;
        if (s.front() == '[' && s.back() == ']') {
            in_vars = (lower_s(trim(s.substr(1, s.size() - 2))) == "variables");
            continue;
        }
        if (!in_vars) continue;
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        vars[lower_s(trim(s.substr(0, eq)))] = trim(s.substr(eq + 1));
    }
    fclose(f);
}

static bool load_ini_skin(const char *path, ParsedSkin &out) {
    out = ParsedSkin();
    std::string res_dir = find_resources_dir(path);
    out.res_dir = res_dir;
    out.ini_dir = dir_of(path);
    out.vars["@"] = res_dir;

    FILE *f = _wfopen(u8w(path).c_str(), L"rb");
    if (!f) return false;
    char line[1024];
    IniSection *cur = nullptr;
    while (fgets(line, sizeof(line), f)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == ';') continue;
        if (s.front() == '[' && s.back() == ']') {
            IniSection sec;
            sec.name = trim(s.substr(1, s.size() - 2));
            out.sections.push_back(sec);
            cur = &out.sections.back();
            continue;
        }
        if (!cur) continue;
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string k = lower_s(trim(s.substr(0, eq)));
        std::string v = trim(s.substr(eq + 1));
        cur->kv[k] = v;
        if (lower_s(cur->name) == "variables") {
            if (k.rfind("@include", 0) == 0) {
                std::string ip = out.subst(v);
                load_inc_vars(ip, out.vars);
            } else {
                out.vars[k] = v;
            }
        } else if (lower_s(cur->name) == "rainmeter" && k == "update") {
            out.update_ms = std::max(250, atoi(v.c_str()));
        }
    }
    fclose(f);

    /* Infer skin canvas size from Shape Rectangle or Meter bounds (handles X=r, Y=r, Center align, exprs!) */
    float mw = 160.0f, mh = 60.0f;
    float prev_x = 0.0f, prev_y = 0.0f;
    bool has_shape = false;
    for (const auto &sec : out.sections) {
        std::string meter = lower_s(sec.get("Meter"));
        if (meter.empty()) continue;
        if (atoi(out.subst(sec.get("Hidden", "0")).c_str()) != 0) continue;
        if (meter == "shape") {
            std::string sh = out.subst(sec.get("Shape"));
            size_t rp = lower_s(sh).find("rectangle ");
            if (rp != std::string::npos) {
                float rx = 0, ry = 0, rw = 0, rh = 0, rr = 0;
                if (sscanf(sh.c_str() + rp + 10, "%f,%f,%f,%f,%f", &rx, &ry, &rw, &rh, &rr) >= 4) {
                    mw = std::max(mw, rx + rw);
                    mh = std::max(mh, ry + rh);
                    has_shape = true;
                }
            }
        } else {
            std::string xs = lower_s(trim(out.subst(sec.get("X", "0"))));
            std::string ys = lower_s(trim(out.subst(sec.get("Y", "0"))));
            float x = (xs == "r") ? prev_x : (float)eval_expr(xs, 0.0);
            float y = (ys == "r") ? prev_y : (float)eval_expr(ys, 0.0);
            prev_x = x; prev_y = y;
            float w = (float)eval_expr(out.subst(sec.get("W", "0")), 0.0);
            float h = (float)eval_expr(out.subst(sec.get("H", "0")), 0.0);
            float fsz = (float)eval_expr(out.subst(sec.get("FontSize", "12")), 12.0) * 1.25f;
            if (!has_shape && meter == "string") {
                std::string align = lower_s(sec.get("StringAlign"));
                if (align == "center") mw = std::max(mw, x * 2.0f);
                else mw = std::max(mw, x + std::max(w, 120.0f));
                mh = std::max(mh, y + std::max(h, fsz * 1.8f));
            } else {
                mw = std::max(mw, x + w);
                mh = std::max(mh, y + h);
            }
        }
    }
    out.w = std::max(120.0f, std::min(1000.0f, mw));
    out.h = std::max(44.0f, std::min(700.0f, mh));
    /* Detect which live telemetry sources & interactive buttons this skin actually uses! */
    for (const auto &sec : out.sections) {
        std::string m = lower_s(sec.get("Measure"));
        if (m == "netin" || m == "netout") out.uses_net = true;
        else if (m == "plugin" && lower_s(sec.get("Plugin")) == "nowplaying") out.uses_media = true;
        else if (m == "cpu" || m == "physicalmemory" || m == "freediskspace" || m == "uptime" || m == "battery") out.uses_sys = true;
        else if (m == "time") {
            out.uses_time = true;
            std::string fmt = out.subst(sec.get("Format"));
            if (fmt.find("%S") != std::string::npos || fmt.find("%s") != std::string::npos) out.uses_sec = true;
        }
        std::string act = lower_s(sec.get("LeftMouseUpAction"));
        if (act.find("previous") != std::string::npos || act.find("playpause") != std::string::npos ||
            act.find("next") != std::string::npos || act.find("\"play\"") != std::string::npos ||
            act.find("\"pause\"") != std::string::npos || act.find("setposition") != std::string::npos) {
            out.has_buttons = true;
        }
    }
    return !out.sections.empty();
}

/* ---------------- Live Windows System Telemetry ---------------- */
struct SysMetrics {
    double cpu_pct = 0.0;
    double ram_pct = 0.0;
    double disk_pct = 0.0;
    double uptime_sec = 0.0;
    double bat_pct = 100.0;
    double net_in_bps = 0.0;
    double net_out_bps = 0.0;
    std::string media_title = "No media playing";
    std::string media_artist = "Purrallax Desktop";
    std::string media_album = "";
    int media_state = 0; /* 0=stopped, 1=playing, 2=paused */
    double media_pos_sec = 0.0;
    double media_dur_sec = 0.0;
    double media_pct = 0.0;
    ULONGLONG prev_idle = 0, prev_kern = 0, prev_user = 0;
    ULONG64 prev_in = 0, prev_out = 0;
    ULONGLONG prev_ms = 0;

    ABI::Windows::Media::Control::IGlobalSystemMediaTransportControlsSessionManager *smtc_mgr = nullptr;
    bool smtc_init_tried = false;

    ~SysMetrics() { SafeRel(&smtc_mgr); }

    bool ensure_smtc_mgr() {
        namespace MC = ABI::Windows::Media::Control;
        namespace F  = ABI::Windows::Foundation;
        if (smtc_mgr) return true;
        if (smtc_init_tried) return false;
        smtc_init_tried = true;
        HSTRING hcls = nullptr;
        const wchar_t *cn = L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager";
        if (FAILED(WindowsCreateString(cn, (UINT32)wcslen(cn), &hcls))) return false;
        MC::IGlobalSystemMediaTransportControlsSessionManagerStatics *st = nullptr;
        if (SUCCEEDED(RoGetActivationFactory(hcls, __uuidof(MC::IGlobalSystemMediaTransportControlsSessionManagerStatics), (void **)&st)) && st) {
            F::IAsyncOperation<MC::GlobalSystemMediaTransportControlsSessionManager *> *op = nullptr;
            if (SUCCEEDED(st->RequestAsync(&op)) && op) {
                F::IAsyncInfo *ai = nullptr;
                op->QueryInterface(__uuidof(F::IAsyncInfo), (void **)&ai);
                for (int i = 0; i < 60 && ai; i++) {
                    F::AsyncStatus as = F::AsyncStatus::Started;
                    if (FAILED(ai->get_Status(&as)) || as != F::AsyncStatus::Started) break;
                    Sleep(5);
                }
                op->GetResults(&smtc_mgr);
                if (ai) ai->Release();
                op->Release();
            }
            st->Release();
        }
        WindowsDeleteString(hcls);
        return smtc_mgr != nullptr;
    }

    bool invoke_media_action(int action) {
        namespace MC = ABI::Windows::Media::Control;
        namespace F  = ABI::Windows::Foundation;
        if (!ensure_smtc_mgr()) return false;
        MC::IGlobalSystemMediaTransportControlsSession *ses = nullptr;
        if (FAILED(smtc_mgr->GetCurrentSession(&ses)) || !ses) return false;
        F::IAsyncOperation<bool> *op = nullptr;
        HRESULT hr = E_FAIL;
        switch (action) {
        case 1: hr = ses->TrySkipPreviousAsync(&op); break;
        case 2: hr = ses->TryTogglePlayPauseAsync(&op); break;
        case 3: hr = ses->TrySkipNextAsync(&op); break;
        case 4: hr = ses->TryPlayAsync(&op); break;
        case 5: hr = ses->TryPauseAsync(&op); break;
        default: break;
        }
        if (op) op->Release();
        ses->Release();
        return SUCCEEDED(hr);
    }

    bool invoke_media_seek(double pct) {
        namespace MC = ABI::Windows::Media::Control;
        namespace F  = ABI::Windows::Foundation;
        if (!ensure_smtc_mgr() || media_dur_sec <= 0.1) return false;
        pct = clamp_v(pct, 0.0, 1.0);
        MC::IGlobalSystemMediaTransportControlsSession *ses = nullptr;
        if (FAILED(smtc_mgr->GetCurrentSession(&ses)) || !ses) return false;
        INT64 target_ticks = (INT64)(pct * media_dur_sec * 10000000.0);
        F::IAsyncOperation<bool> *op = nullptr;
        HRESULT hr = ses->TryChangePlaybackPositionAsync(target_ticks, &op);
        if (op) op->Release();
        ses->Release();
        if (SUCCEEDED(hr)) {
            media_pos_sec = pct * media_dur_sec;
            media_pct = pct * 100.0;
            return true;
        }
        return false;
    }

    void sample_media() {
        namespace MC = ABI::Windows::Media::Control;
        namespace F  = ABI::Windows::Foundation;
        media_title = "No media playing";
        media_artist = "Purrallax Desktop";
        media_album.clear();
        media_state = 0;
        media_pos_sec = 0.0; media_dur_sec = 0.0; media_pct = 0.0;

        if (!ensure_smtc_mgr()) {
            smtc_init_tried = false; /* retry next tick if WinRT broker wasn't ready */
            return;
        }
        MC::IGlobalSystemMediaTransportControlsSession *ses = nullptr;
        if (FAILED(smtc_mgr->GetCurrentSession(&ses)) || !ses) return;

        MC::IGlobalSystemMediaTransportControlsSessionPlaybackInfo *pinfo = nullptr;
        if (SUCCEEDED(ses->GetPlaybackInfo(&pinfo)) && pinfo) {
            MC::GlobalSystemMediaTransportControlsSessionPlaybackStatus ps = MC::GlobalSystemMediaTransportControlsSessionPlaybackStatus_Closed;
            if (SUCCEEDED(pinfo->get_PlaybackStatus(&ps))) {
                if (ps == MC::GlobalSystemMediaTransportControlsSessionPlaybackStatus_Playing) media_state = 1;
                else if (ps == MC::GlobalSystemMediaTransportControlsSessionPlaybackStatus_Paused) media_state = 2;
            }
            pinfo->Release();
        }
        MC::IGlobalSystemMediaTransportControlsSessionTimelineProperties *tl = nullptr;
        if (SUCCEEDED(ses->GetTimelineProperties(&tl)) && tl) {
            F::TimeSpan pos = {}, end_t = {};
            F::DateTime last_dt = {};
            if (SUCCEEDED(tl->get_Position(&pos)) && SUCCEEDED(tl->get_EndTime(&end_t))) {
                media_pos_sec = std::max(0.0, (double)pos.Duration / 10000000.0);
                media_dur_sec = std::max(0.0, (double)end_t.Duration / 10000000.0);
                /* CRITICAL: browsers (YouTube/Spotify) only update Position on seek/state change.
                 * Extrapolate live wall-clock elapsed time since LastUpdatedTime while playing! */
                if (media_state == 1 && SUCCEEDED(tl->get_LastUpdatedTime(&last_dt)) && last_dt.UniversalTime > 0) {
                    FILETIME ft = {};
                    GetSystemTimeAsFileTime(&ft);
                    LONGLONG now_ut = (LONGLONG)(((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
                    double elapsed = (double)(now_ut - last_dt.UniversalTime) / 10000000.0;
                    if (elapsed > 0.0 && elapsed < 14400.0) media_pos_sec += elapsed;
                }
                if (media_dur_sec > 0.1) {
                    if (media_pos_sec > media_dur_sec) media_pos_sec = media_dur_sec;
                    media_pct = clamp_v((media_pos_sec / media_dur_sec) * 100.0, 0.0, 100.0);
                }
            }
            tl->Release();
        }
        F::IAsyncOperation<MC::GlobalSystemMediaTransportControlsSessionMediaProperties *> *mop = nullptr;
        if (SUCCEEDED(ses->TryGetMediaPropertiesAsync(&mop)) && mop) {
            F::IAsyncInfo *mai = nullptr;
            mop->QueryInterface(__uuidof(F::IAsyncInfo), (void **)&mai);
            for (int i = 0; i < 40 && mai; i++) {
                F::AsyncStatus as = F::AsyncStatus::Started;
                if (FAILED(mai->get_Status(&as)) || as != F::AsyncStatus::Started) break;
                Sleep(4);
            }
            MC::IGlobalSystemMediaTransportControlsSessionMediaProperties *mp = nullptr;
            if (SUCCEEDED(mop->GetResults(&mp)) && mp) {
                HSTRING ht = nullptr, ha = nullptr, hab = nullptr;
                if (SUCCEEDED(mp->get_Title(&ht)) && ht) {
                    UINT32 l = 0; const wchar_t *ws = WindowsGetStringRawBuffer(ht, &l);
                    if (ws && l > 0) media_title = wu8(ws);
                    WindowsDeleteString(ht);
                }
                if (SUCCEEDED(mp->get_Artist(&ha)) && ha) {
                    UINT32 l = 0; const wchar_t *ws = WindowsGetStringRawBuffer(ha, &l);
                    if (ws && l > 0) media_artist = wu8(ws);
                    WindowsDeleteString(ha);
                }
                if (SUCCEEDED(mp->get_AlbumTitle(&hab)) && hab) {
                    UINT32 l = 0; const wchar_t *ws = WindowsGetStringRawBuffer(hab, &l);
                    if (ws && l > 0) media_album = wu8(ws);
                    WindowsDeleteString(hab);
                }
                mp->Release();
            }
            if (mai) mai->Release();
            mop->Release();
        }
        ses->Release();
    }

    void sample(bool need_sys, bool need_net, bool need_media = false) {
        if (need_sys) {
            FILETIME ft_i, ft_k, ft_u;
            if (GetSystemTimes(&ft_i, &ft_k, &ft_u)) {
                ULONGLONG i = ((ULONGLONG)ft_i.dwHighDateTime << 32) | ft_i.dwLowDateTime;
                ULONGLONG k = ((ULONGLONG)ft_k.dwHighDateTime << 32) | ft_k.dwLowDateTime;
                ULONGLONG u = ((ULONGLONG)ft_u.dwHighDateTime << 32) | ft_u.dwLowDateTime;
                if (prev_kern || prev_user) {
                    ULONGLONG di = i - prev_idle, dt = (k - prev_kern) + (u - prev_user);
                    if (dt > 0) cpu_pct = clamp_v(100.0 * (double)(dt - di) / (double)dt, 0.0, 100.0);
                }
                prev_idle = i; prev_kern = k; prev_user = u;
            }
            MEMORYSTATUSEX ms = { sizeof(ms) };
            if (GlobalMemoryStatusEx(&ms)) ram_pct = (double)ms.dwMemoryLoad;
            ULARGE_INTEGER avail = {}, total = {}, free_b = {};
            if (GetDiskFreeSpaceExW(L"C:\\", &avail, &total, &free_b) && total.QuadPart > 0)
                disk_pct = clamp_v(100.0 * (double)(total.QuadPart - free_b.QuadPart) / (double)total.QuadPart, 0.0, 100.0);
            uptime_sec = (double)GetTickCount64() / 1000.0;
            SYSTEM_POWER_STATUS sps = {};
            if (GetSystemPowerStatus(&sps) && sps.BatteryLifePercent <= 100)
                bat_pct = (double)sps.BatteryLifePercent;
        }
        if (need_net) {
            PMIB_IF_TABLE2 tbl = nullptr;
            ULONGLONG now_ms = GetTickCount64();
            if (GetIfTable2(&tbl) == NO_ERROR && tbl) {
                ULONG64 in_b = 0, out_b = 0;
                for (ULONG i = 0; i < tbl->NumEntries; i++) {
                    const MIB_IF_ROW2 &r = tbl->Table[i];
                    if (r.Type == IF_TYPE_SOFTWARE_LOOPBACK || r.OperStatus != IfOperStatusUp) continue;
                    in_b += r.InOctets; out_b += r.OutOctets;
                }
                FreeMibTable(tbl);
                if (prev_ms > 0 && now_ms > prev_ms) {
                    double dt = (double)(now_ms - prev_ms) / 1000.0;
                    if (in_b >= prev_in) net_in_bps = (double)(in_b - prev_in) / dt;
                    if (out_b >= prev_out) net_out_bps = (double)(out_b - prev_out) / dt;
                }
                prev_in = in_b; prev_out = out_b; prev_ms = now_ms;
            }
        }
        if (need_media) sample_media();
    }
    void sample() { sample(true, true, false); }
};

struct MVal { double num = 0.0; double pct = 0.0; std::string text; };

static std::string fmt_rate(double bps) {
    char b[64];
    if (bps >= 1024.0 * 1024.0) snprintf(b, sizeof(b), "%.1f MB/s", bps / (1024.0 * 1024.0));
    else if (bps >= 1024.0) snprintf(b, sizeof(b), "%.0f KB/s", bps / 1024.0);
    else snprintf(b, sizeof(b), "%.0f B/s", bps);
    return b;
}

static std::string fmt_mmss(double sec) {
    int s = (int)std::max(0.0, sec);
    char b[32]; snprintf(b, sizeof(b), "%d:%02d", s / 60, s % 60);
    return b;
}

static std::string apply_substitute(std::string val, const std::string &sub_spec) {
    if (sub_spec.empty()) return val;
    /* Parses Rainmeter Substitute="from1":"to1","from2":"to2" */
    size_t p = 0;
    while (p < sub_spec.size()) {
        size_t q1 = sub_spec.find('"', p); if (q1 == std::string::npos) break;
        size_t q2 = sub_spec.find('"', q1 + 1); if (q2 == std::string::npos) break;
        size_t col = sub_spec.find(':', q2 + 1); if (col == std::string::npos) break;
        size_t q3 = sub_spec.find('"', col + 1); if (q3 == std::string::npos) break;
        size_t q4 = sub_spec.find('"', q3 + 1); if (q4 == std::string::npos) break;
        std::string from = sub_spec.substr(q1 + 1, q2 - q1 - 1);
        std::string to   = sub_spec.substr(q3 + 1, q4 - q3 - 1);
        if (!from.empty()) {
            size_t fp = 0;
            while ((fp = val.find(from, fp)) != std::string::npos) {
                val.replace(fp, from.size(), to);
                fp += to.size();
            }
        }
        p = q4 + 1;
    }
    return val;
}

static MVal eval_measure(const IniSection &sec, const ParsedSkin &skin, const SysMetrics &sys) {
    MVal v;
    std::string m = lower_s(sec.get("Measure"));
    if (m == "time") {
        std::string fmt = skin.subst(sec.get("Format", "%H:%M"));
        if (fmt.empty()) fmt = "%H:%M";
        time_t t = time(nullptr); struct tm ltm = {}; localtime_s(&ltm, &t);
        char b[128] = "";
        if (strftime(b, sizeof(b), fmt.c_str(), &ltm) == 0) strftime(b, sizeof(b), "%H:%M", &ltm);
        v.text = b;
    } else if (m == "cpu") {
        v.num = sys.cpu_pct; v.pct = sys.cpu_pct / 100.0;
    } else if (m == "physicalmemory") {
        v.num = sys.ram_pct; v.pct = sys.ram_pct / 100.0;
    } else if (m == "freediskspace") {
        v.num = sys.disk_pct; v.pct = sys.disk_pct / 100.0;
    } else if (m == "uptime") {
        int s = (int)sys.uptime_sec, d = s / 86400, h = (s % 86400) / 3600, mn = (s % 3600) / 60;
        char b[64];
        if (d > 0) snprintf(b, sizeof(b), "%dd %dh", d, h);
        else snprintf(b, sizeof(b), "%dh %02dm", h, mn);
        v.text = b; v.num = sys.uptime_sec;
    } else if (m == "battery") {
        v.num = sys.bat_pct; v.pct = sys.bat_pct / 100.0;
    } else if (m == "netin") {
        v.num = sys.net_in_bps; v.pct = std::min(1.0, sys.net_in_bps / (10.0 * 1024.0 * 1024.0));
        v.text = fmt_rate(sys.net_in_bps);
    } else if (m == "netout") {
        v.num = sys.net_out_bps; v.pct = std::min(1.0, sys.net_out_bps / (10.0 * 1024.0 * 1024.0));
        v.text = fmt_rate(sys.net_out_bps);
    } else if (m == "plugin") {
        std::string pt = lower_s(sec.get("PlayerType"));
        if (pt == "title") v.text = sys.media_title;
        else if (pt == "artist") v.text = sys.media_artist;
        else if (pt == "album") v.text = sys.media_album;
        else if (pt == "state" || pt == "status") {
            char b[16]; snprintf(b, sizeof(b), "%d", sys.media_state);
            v.num = (double)sys.media_state; v.text = b;
        } else if (pt == "progress") {
            v.num = sys.media_pct; v.pct = sys.media_pct / 100.0;
        } else if (pt == "position") {
            v.num = sys.media_pos_sec; v.text = fmt_mmss(sys.media_pos_sec);
        } else if (pt == "duration") {
            v.num = sys.media_dur_sec; v.text = fmt_mmss(sys.media_dur_sec);
        }
    }
    std::string sub = skin.subst(sec.get("Substitute"));
    if (!sub.empty() && !v.text.empty()) v.text = apply_substitute(v.text, sub);
    return v;
}

static ID2D1Factory *g_wd2d = nullptr;
static IDWriteFactory *g_wdw = nullptr;
static IDWriteFactory5 *g_wdw5 = nullptr;
static IWICImagingFactory *g_wwic = nullptr;
static INIT_ONCE g_wgfx_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_wgfx_lock;
static CRITICAL_SECTION g_wprev_lock;

static BOOL CALLBACK init_wgfx_locks_cb(PINIT_ONCE, PVOID, PVOID *) {
    InitializeCriticalSection(&g_wgfx_lock);
    InitializeCriticalSection(&g_wprev_lock);
    return TRUE;
}

static void ensure_wgfx(void) {
    InitOnceExecuteOnce(&g_wgfx_once, init_wgfx_locks_cb, nullptr, nullptr);
    EnterCriticalSection(&g_wgfx_lock);
    if (!g_wd2d) D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &g_wd2d);
    if (!g_wdw) {
        if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5), reinterpret_cast<IUnknown **>(&g_wdw5))) && g_wdw5) {
            g_wdw5->QueryInterface(__uuidof(IDWriteFactory), reinterpret_cast<void **>(&g_wdw));
        } else {
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown **>(&g_wdw));
        }
    }
    if (!g_wwic) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void **)&g_wwic);
    }
    LeaveCriticalSection(&g_wgfx_lock);
}

static void add_fonts_from_dir(IDWriteFontSetBuilder1 *builder, const std::string &dir) {
    if (!builder || !g_wdw5 || dir.empty()) return;
    std::wstring pat = u8w(dir + "\\*");
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pat.c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring name = fd.cFileName;
        std::wstring full = u8w(dir + "\\") + name;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            add_fonts_from_dir(builder, wu8(full.c_str()));
            continue;
        }
        size_t dot = name.find_last_of(L'.');
        if (dot == std::wstring::npos) continue;
        std::wstring ext = name.substr(dot);
        if (_wcsicmp(ext.c_str(), L".ttf") != 0 && _wcsicmp(ext.c_str(), L".otf") != 0 && _wcsicmp(ext.c_str(), L".ttc") != 0)
            continue;
        IDWriteFontFile *ff = nullptr;
        if (SUCCEEDED(g_wdw5->CreateFontFileReference(full.c_str(), nullptr, &ff)) && ff) {
            builder->AddFontFile(ff);
            ff->Release();
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
}

static void ensure_skin_fonts(ParsedSkin &skin) {
    if (skin.fonts) return;
    ensure_wgfx();
    auto sf = std::make_shared<SkinFonts>();
    if (g_wdw5) {
        IDWriteFontSetBuilder1 *builder = nullptr;
        if (SUCCEEDED(g_wdw5->CreateFontSetBuilder(&builder)) && builder) {
            if (!skin.res_dir.empty()) add_fonts_from_dir(builder, skin.res_dir + "Fonts");
            if (!skin.ini_dir.empty()) add_fonts_from_dir(builder, skin.ini_dir + "\\Fonts");
            IDWriteFontSet *fset = nullptr;
            if (SUCCEEDED(builder->CreateFontSet(&fset)) && fset) {
                if (fset->GetFontCount() > 0) {
                    IDWriteFontCollection1 *col1 = nullptr;
                    if (SUCCEEDED(g_wdw5->CreateFontCollectionFromFontSet(fset, &col1)) && col1) {
                        col1->QueryInterface(__uuidof(IDWriteFontCollection), reinterpret_cast<void **>(&sf->collection));
                        col1->Release();
                    }
                }
                fset->Release();
            }
            builder->Release();
        }
    }
    skin.fonts = sf;
}

static IDWriteTextFormat *create_skin_text_format(ParsedSkin &skin, const std::string &face, float px_size, bool bold, bool italic) {
    ensure_wgfx();
    ensure_skin_fonts(skin);
    if (!g_wdw) return nullptr;
    DWRITE_FONT_WEIGHT wt = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE st = italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    std::wstring wface = u8w(face.empty() ? "Inter" : face);

    /* 1. Try skin-private @Resources\Fonts collection (Anurati, Quicksand, Aquatico, etc.) */
    if (skin.fonts && skin.fonts->collection && !face.empty()) {
        UINT32 idx = 0; BOOL exists = FALSE;
        if (SUCCEEDED(skin.fonts->collection->FindFamilyName(wface.c_str(), &idx, &exists)) && exists) {
            IDWriteTextFormat *fmt = nullptr;
            if (SUCCEEDED(g_wdw->CreateTextFormat(wface.c_str(), skin.fonts->collection, wt, st,
                                                  DWRITE_FONT_STRETCH_NORMAL, px_size, L"en-us", &fmt)) && fmt)
                return fmt;
        }
    }
    /* 2. Try system installed fonts (matches Inter / Segoe UI / Arial / etc.) */
    IDWriteFontCollection *syscol = nullptr;
    if (SUCCEEDED(g_wdw->GetSystemFontCollection(&syscol, FALSE)) && syscol) {
        UINT32 idx = 0; BOOL exists = FALSE;
        if (SUCCEEDED(syscol->FindFamilyName(wface.c_str(), &idx, &exists)) && exists) {
            IDWriteTextFormat *fmt = nullptr;
            if (SUCCEEDED(g_wdw->CreateTextFormat(wface.c_str(), nullptr, wt, st,
                                                  DWRITE_FONT_STRETCH_NORMAL, px_size, L"en-us", &fmt)) && fmt) {
                syscol->Release();
                return fmt;
            }
        }
        syscol->Release();
    }
    /* 3. Clean fallback: Segoe UI Variable Text -> Segoe UI */
    IDWriteTextFormat *fmt = nullptr;
    if (FAILED(g_wdw->CreateTextFormat(L"Segoe UI Variable Text", nullptr,
                                       bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                       st, DWRITE_FONT_STRETCH_NORMAL, px_size, L"en-us", &fmt)) || !fmt) {
        g_wdw->CreateTextFormat(L"Segoe UI", nullptr,
                                bold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                st, DWRITE_FONT_STRETCH_NORMAL, px_size, L"en-us", &fmt);
    }
    return fmt;
}

struct InlineOpts {
    bool has_char_spacing = false;
    float char_spacing = 0.0f;
    bool underline = false;
    bool has_color = false;
    D2D1_COLOR_F color = { 1, 1, 1, 1 };
    float size_pt = 0.0f;
    int weight = 0;
};

static InlineOpts parse_inline_opts(const IniSection &sec, const ParsedSkin &skin) {
    InlineOpts o;
    for (const auto &kv : sec.kv) {
        if (kv.first.rfind("inlinesetting", 0) != 0) continue;
        std::string val = skin.subst(kv.second);
        std::string lv = lower_s(val);
        size_t bar = val.find('|');
        std::string arg;
        if (bar != std::string::npos) {
            size_t bar2 = val.find('|', bar + 1);
            arg = trim(bar2 != std::string::npos ? val.substr(bar + 1, bar2 - bar - 1) : val.substr(bar + 1));
        }
        if (lv.rfind("characterspacing", 0) == 0 && !arg.empty()) {
            o.has_char_spacing = true;
            o.char_spacing = (float)eval_expr(arg, 0.0);
        } else if (lv.rfind("underline", 0) == 0) {
            o.underline = true;
        } else if (lv.rfind("color", 0) == 0 && !arg.empty()) {
            o.has_color = true;
            o.color = parse_rgba(arg, o.color);
        } else if (lv.rfind("size", 0) == 0 && !arg.empty()) {
            o.size_pt = (float)eval_expr(arg, 0.0);
        } else if (lv.rfind("weight", 0) == 0 && !arg.empty()) {
            o.weight = atoi(arg.c_str());
        }
    }
    return o;
}

static std::string proper_case_s(std::string s) {
    bool cap = true;
    for (char &c : s) {
        if (isalpha((unsigned char)c)) {
            c = cap ? (char)toupper((unsigned char)c) : (char)tolower((unsigned char)c);
            cap = false;
        } else {
            cap = (c == ' ' || c == '-' || c == '_');
        }
    }
    return s;
}

static std::string format_string_meter(const IniSection &sec, const ParsedSkin &skin, const std::map<std::string, MVal> &vals) {
    auto fmt_mval = [&](const std::string &mn) -> std::string {
        std::string k = lower_s(mn);
        if (k.empty() || !vals.count(k)) return "";
        const MVal &mm = vals.at(k);
        if (!mm.text.empty()) return mm.text;
        int dec = atoi(sec.get("NumOfDecimals", "0").c_str());
        char b[64]; snprintf(b, sizeof(b), "%.*f", dec, mm.num);
        return b;
    };
    std::string mname = lower_s(sec.get("MeasureName"));
    std::string txt = skin.subst(sec.get("Text"));
    if (txt.empty() && !mname.empty()) {
        txt = fmt_mval(mname);
    } else if (!txt.empty()) {
        std::string m1 = fmt_mval(mname);
        std::string m2 = fmt_mval(sec.get("MeasureName2"));
        size_t p = 0;
        while ((p = txt.find("%1", p)) != std::string::npos) { txt.replace(p, 2, m1); p += m1.size(); }
        p = 0;
        while ((p = txt.find("%2", p)) != std::string::npos) { txt.replace(p, 2, m2); p += m2.size(); }
    }
    txt = skin.subst(sec.get("Prefix")) + txt + skin.subst(sec.get("Postfix"));
    std::string scase = lower_s(sec.get("StringCase"));
    if (scase == "upper") txt = upper_s(txt);
    else if (scase == "lower") txt = lower_s(txt);
    else if (scase == "proper") txt = proper_case_s(txt);
    return txt;
}

static IDWriteTextLayout *build_meter_layout(ParsedSkin &skin, const IniSection &sec, const std::string &txt,
                                             const InlineOpts &ino, float &out_w, float &out_h) {
    out_w = 0; out_h = 0;
    if (txt.empty()) return nullptr;
    /* Exact Rainmeter / Linux Pango pt -> px conversion (96 / 72 = 1.33333f) */
    float pt_sz = (float)eval_expr(skin.subst(sec.get("FontSize", "12")), 12.0);
    if (ino.size_pt >= 4.0f) pt_sz = ino.size_pt;
    float px_sz = clamp_v(pt_sz * (96.0f / 72.0f), 8.0f, 320.0f);
    std::string style = lower_s(sec.get("StringStyle"));
    bool bold = (style.find("bold") != std::string::npos) || (ino.weight >= 600);
    bool italic = (style.find("italic") != std::string::npos);
    std::string face = skin.subst(sec.get("FontFace"));
    IDWriteTextFormat *fmt = create_skin_text_format(skin, face, px_sz, bold, italic);
    if (!fmt) return nullptr;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    std::wstring wt = u8w(txt);
    IDWriteTextLayout *layout = nullptr;
    float max_w = 2400.0f;
    if (SUCCEEDED(g_wdw->CreateTextLayout(wt.c_str(), (UINT32)wt.size(), fmt, max_w, 800.0f, &layout)) && layout) {
        DWRITE_TEXT_RANGE full = { 0, (UINT32)wt.size() };
        if (ino.underline) layout->SetUnderline(TRUE, full);
        if (ino.weight > 0) layout->SetFontWeight((DWRITE_FONT_WEIGHT)ino.weight, full);
        if (ino.has_char_spacing && fabsf(ino.char_spacing) > 0.05f) {
            IDWriteTextLayout1 *lay1 = nullptr;
            if (SUCCEEDED(layout->QueryInterface(__uuidof(IDWriteTextLayout1), reinterpret_cast<void **>(&lay1))) && lay1) {
                /* Match Rainmeter/Pango CharacterSpacing feel cleanly */
                lay1->SetCharacterSpacing(ino.char_spacing * 0.5f, ino.char_spacing * 0.5f, 0.0f, full);
                lay1->Release();
            }
        }
        DWRITE_TEXT_METRICS tm = {};
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            out_w = tm.widthIncludingTrailingWhitespace;
            out_h = tm.height;
        }
    }
    fmt->Release();
    return layout;
}

static std::string subst_measures(std::string s, const std::map<std::string, MVal> &vals) {
    size_t p = 0;
    while ((p = s.find('[', p)) != std::string::npos) {
        size_t q = s.find(']', p + 1);
        if (q == std::string::npos) break;
        std::string key = lower_s(trim(s.substr(p + 1, q - p - 1)));
        auto it = vals.find(key);
        if (it != vals.end()) {
            std::string rep;
            if (!it->second.text.empty() && (it->second.text.find('.') != std::string::npos || !isdigit((unsigned char)it->second.text[0])))
                rep = it->second.text;
            else {
                char b[48]; snprintf(b, sizeof(b), "%.4f", it->second.num);
                rep = b;
            }
            s.replace(p, q - p + 1, rep);
            p += rep.size();
        } else {
            p = q + 1;
        }
    }
    return s;
}

static float resolve_xy(const std::string &raw, float prev_v, const ParsedSkin &skin, const std::map<std::string, MVal> &vals) {
    std::string s = trim(subst_measures(skin.subst(raw), vals));
    if (s.empty()) return 0.0f;
    std::string ls = lower_s(s);
    if (ls == "r") return prev_v;
    if (ls.back() == 'r' || ls.back() == 'R') {
        std::string expr = trim(s.substr(0, s.size() - 1));
        return prev_v + (float)eval_expr(expr, 0.0);
    }
    return (float)eval_expr(s, 0.0);
}

static D2D1_COLOR_F parse_color_expanded(const std::string &raw, D2D1_COLOR_F fb) {
    /* Supports "255,255,255", "255,255,255,30", and "255,255,255,50" */
    return parse_rgba(trim(raw), fb);
}

static void draw_single_shape(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *br,
                              float off_x, float off_y, const std::string &sh_raw,
                              const ParsedSkin &skin, const std::map<std::string, MVal> &vals,
                              float opacity, bool draw, float &min_x, float &min_y, float &max_x, float &max_y, bool &any) {
    std::string sh = subst_measures(skin.subst(sh_raw), vals);
    std::string lsh = lower_s(sh);
    D2D1_COLOR_F fc = D2D1::ColorF(0.06f, 0.06f, 0.08f, 0.52f);
    bool has_fill = true;
    size_t fp = lsh.find("fill color ");
    if (fp != std::string::npos) fc = parse_color_expanded(sh.substr(fp + 11), fc);
    fc.a *= opacity;

    bool has_stroke = false;
    D2D1_COLOR_F sc = D2D1::ColorF(1, 1, 1, 0.12f);
    float sw = 1.0f;
    size_t swp = lsh.find("strokewidth ");
    if (swp != std::string::npos) sw = (float)eval_expr(sh.substr(swp + 12), 1.0);
    size_t sp = lsh.find("stroke color ");
    if (sp != std::string::npos && sw > 0.01f) { sc = parse_color_expanded(sh.substr(sp + 13), sc); sc.a *= opacity; has_stroke = true; }

    size_t rp = lsh.find("rectangle ");
    if (rp != std::string::npos) {
        std::string args = trim(sh.substr(rp + 10));
        size_t bar = args.find('|'); if (bar != std::string::npos) args = trim(args.substr(0, bar));
        float nums[5] = {0,0,0,0,0}; int ni = 0;
        const char *cp = args.c_str();
        while (ni < 5 && *cp) {
            while (*cp == ' ' || *cp == ',') cp++;
            if (!*cp) break;
            const char *st = cp; int par = 0;
            while (*cp && !(*cp == ',' && par == 0)) { if (*cp == '(') par++; else if (*cp == ')') par--; cp++; }
            nums[ni++] = (float)eval_expr(std::string(st, (size_t)(cp - st)), 0.0);
        }
        if (ni >= 4) {
            float rx = off_x + nums[0], ry = off_y + nums[1], rw = std::max(0.0f, nums[2]), rh = std::max(0.0f, nums[3]), rr = nums[4];
            if (draw && rw > 0.05f && rh > 0.05f) {
                D2D1_ROUNDED_RECT rc = D2D1::RoundedRect(D2D1::RectF(rx, ry, rx + rw, ry + rh), rr, rr);
                if (has_fill && fc.a > 0.004f) { br->SetColor(fc); rt->FillRoundedRectangle(rc, br); }
                if (has_stroke && sc.a > 0.004f) { br->SetColor(sc); rt->DrawRoundedRectangle(rc, br, sw); }
            }
            min_x = std::min(min_x, rx); min_y = std::min(min_y, ry);
            max_x = std::max(max_x, rx + rw); max_y = std::max(max_y, ry + rh);
            any = true;
        }
        return;
    }
    size_t ep = lsh.find("ellipse ");
    if (ep != std::string::npos) {
        std::string args = trim(sh.substr(ep + 8));
        size_t bar = args.find('|'); if (bar != std::string::npos) args = trim(args.substr(0, bar));
        float nums[4] = {0,0,0,0}; int ni = 0;
        const char *cp = args.c_str();
        while (ni < 4 && *cp) {
            while (*cp == ' ' || *cp == ',') cp++;
            if (!*cp) break;
            const char *st = cp; int par = 0;
            while (*cp && !(*cp == ',' && par == 0)) { if (*cp == '(') par++; else if (*cp == ')') par--; cp++; }
            nums[ni++] = (float)eval_expr(std::string(st, (size_t)(cp - st)), 0.0);
        }
        if (ni >= 3) {
            float cx = off_x + nums[0], cy = off_y + nums[1], rx = std::max(0.0f, nums[2]), ry = (ni >= 4) ? std::max(0.0f, nums[3]) : rx;
            if (draw && rx > 0.1f && ry > 0.1f) {
                D2D1_ELLIPSE el = D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry);
                if (has_fill && fc.a > 0.004f) { br->SetColor(fc); rt->FillEllipse(el, br); }
                if (has_stroke && sc.a > 0.004f) { br->SetColor(sc); rt->DrawEllipse(el, br, sw); }
            }
            min_x = std::min(min_x, cx - rx); min_y = std::min(min_y, cy - ry);
            max_x = std::max(max_x, cx + rx); max_y = std::max(max_y, cy + ry);
            any = true;
        }
    }
}

static bool get_image_natural_size(const std::string &ip, float &ow, float &oh) {
    ow = 0; oh = 0;
    if (ip.empty() || !g_wwic) return false;
    IWICBitmapDecoder *dec = nullptr; IWICBitmapFrameDecode *fr = nullptr;
    UINT iw = 0, ih = 0; bool ok = false;
    if (SUCCEEDED(g_wwic->CreateDecoderFromFilename(u8w(ip).c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw > 0 && ih > 0) {
        ow = (float)iw; oh = (float)ih; ok = true;
    }
    SafeRel(&fr); SafeRel(&dec);
    return ok;
}

static std::string resolve_image_path(const IniSection &sec, const ParsedSkin &skin, const std::map<std::string, MVal> &vals) {
    std::string raw = skin.subst(sec.get("ImageName"));
    if (raw.empty()) return "";
    /* Resolve [MeasureName] directly to its substituted string (e.g. Play.png / Pause.png!) */
    if (raw.front() == '[' && raw.back() == ']') {
        std::string k = lower_s(trim(raw.substr(1, raw.size() - 2)));
        auto it = vals.find(k);
        if (it != vals.end() && !it->second.text.empty()) raw = skin.subst(it->second.text);
    } else {
        raw = subst_measures(raw, vals);
    }
    if (raw.empty()) return "";
    if (raw.find(':') == std::string::npos && raw[0] != '\\' && raw[0] != '/')
        raw = skin.res_dir + raw;
    return raw;
}

static void compute_tight_bounds(ParsedSkin &skin, const SysMetrics &sys) {
    std::map<std::string, MVal> vals;
    for (const auto &sec : skin.sections) {
        if (!sec.get("Measure").empty()) vals[lower_s(sec.name)] = eval_measure(sec, skin, sys);
    }
    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
    float prev_x = 0.0f, prev_y = 0.0f;
    bool any = false, is_card = false;
    for (const auto &sec : skin.sections) {
        std::string meter = lower_s(sec.get("Meter"));
        if (meter.empty()) continue;
        if (atoi(skin.subst(sec.get("Hidden", "0")).c_str()) != 0) continue;
        float x = resolve_xy(sec.get("X", "0"), prev_x, skin, vals);
        float y = resolve_xy(sec.get("Y", "0"), prev_y, skin, vals);
        prev_x = x; prev_y = y;
        float w = (float)eval_expr(subst_measures(skin.subst(sec.get("W", "0")), vals), 0.0);
        float h = (float)eval_expr(subst_measures(skin.subst(sec.get("H", "0")), vals), 0.0);
        if (meter == "shape") {
            /* Treat large full-width background card shapes (like MinimalClock/SystemStats) as card skins */
            for (const auto &kv : sec.kv) {
                if (kv.first == "shape" || (kv.first.rfind("shape", 0) == 0 && kv.first.size() > 5 && isdigit((unsigned char)kv.first[5]))) {
                    float smin_x = 1e9f, smin_y = 1e9f, smax_x = -1e9f, smax_y = -1e9f; bool sany = false;
                    draw_single_shape(nullptr, nullptr, x, y, kv.second, skin, vals, 1.0f, false, smin_x, smin_y, smax_x, smax_y, sany);
                    if (sany) {
                        min_x = std::min(min_x, smin_x); min_y = std::min(min_y, smin_y);
                        max_x = std::max(max_x, smax_x); max_y = std::max(max_y, smax_y);
                        any = true;
                        if (kv.first == "shape" && x == 0 && y == 0 && (smax_x - smin_x) >= 180 && (smax_y - smin_y) >= 70)
                            is_card = true;
                    }
                }
            }
            continue;
        }
        if (meter == "image") {
            std::string ip = resolve_image_path(sec, skin, vals);
            float nw = 0, nh = 0;
            if (get_image_natural_size(ip, nw, nh)) {
                if (w > 0 && h <= 0) h = w * (nh / nw);
                else if (h > 0 && w <= 0) w = h * (nw / nh);
                else if (w <= 0 && h <= 0) { w = nw; h = nh; }
            }
            min_x = std::min(min_x, x); min_y = std::min(min_y, y);
            max_x = std::max(max_x, x + w); max_y = std::max(max_y, y + h);
            any = true;
            continue;
        }
        if (meter == "string") {
            std::string txt = format_string_meter(sec, skin, vals);
            InlineOpts ino = parse_inline_opts(sec, skin);
            float tw = 0, th = 0;
            IDWriteTextLayout *lay = build_meter_layout(skin, sec, txt, ino, tw, th);
            SafeRel(&lay);
            if (tw > 0 || th > 0) {
                std::string align = lower_s(sec.get("StringAlign"));
                float dx = x, dy = y;
                if (align.find("center") != std::string::npos) {
                    if (align == "leftcenter") dy -= th * 0.5f;
                    else if (align == "rightcenter") { dx -= tw; dy -= th * 0.5f; }
                    else if (align == "centercenter") { dx -= tw * 0.5f; dy -= th * 0.5f; }
                    else dx -= tw * 0.5f;
                } else if (align.find("right") != std::string::npos) {
                    dx -= tw;
                }
                if (align.find("bottom") != std::string::npos) dy -= th;
                min_x = std::min(min_x, dx); min_y = std::min(min_y, dy);
                max_x = std::max(max_x, dx + tw); max_y = std::max(max_y, dy + th);
                any = true;
            }
        } else {
            min_x = std::min(min_x, x); min_y = std::min(min_y, y);
            max_x = std::max(max_x, x + w); max_y = std::max(max_y, y + h);
            any = true;
        }
    }
    if (any) {
        if (is_card) {
            skin.origin_x = 0.0f;
            skin.origin_y = 0.0f;
            skin.w = clamp_v(max_x, 100.0f, 1000.0f);
            skin.h = clamp_v(max_y, 40.0f, 700.0f);
        } else {
            skin.origin_x = min_x - 8.0f;
            skin.origin_y = min_y - 6.0f;
            skin.w = clamp_v((max_x - min_x) + 16.0f, 100.0f, 1000.0f);
            skin.h = clamp_v((max_y - min_y) + 12.0f, 40.0f, 700.0f);
        }
        skin.has_shape = is_card;
    }
    skin.bounds_computed = true;
}

static int parse_media_click_action(const std::string &raw) {
    std::string a = lower_s(raw);
    if (a.empty()) return 0;
    if (a.find("setposition") != std::string::npos) return 6;
    if (a.find("playpause") != std::string::npos) return 2;
    if (a.find("previous") != std::string::npos) return 1;
    if (a.find("next") != std::string::npos) return 3;
    if (a.find("\"pause\"") != std::string::npos || a.find(" pause") != std::string::npos) return 5;
    if (a.find("\"play\"") != std::string::npos || a.find(" play") != std::string::npos) return 4;
    return 0;
}

static void render_skin_d2d(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *br,
                            ParsedSkin &skin, const SysMetrics &sys, float opacity) {
    if (!skin.bounds_computed) compute_tight_bounds(skin, sys);
    skin.click_zones.clear();
    std::map<std::string, MVal> vals;
    for (const auto &sec : skin.sections) {
        if (!sec.get("Measure").empty()) {
            MVal mv = eval_measure(sec, skin, sys);
            vals[lower_s(sec.name)] = mv;
            auto &hist = skin.history[lower_s(sec.name)];
            hist.push_back(mv.pct);
            if (hist.size() > 64) hist.erase(hist.begin());
        }
    }

    D2D1_MATRIX_3X2_F saved_xf;
    rt->GetTransform(&saved_xf);
    rt->SetTransform(D2D1::Matrix3x2F::Translation(-skin.origin_x, -skin.origin_y) * saved_xf);

    float prev_x = 0.0f, prev_y = 0.0f;
    for (const auto &sec : skin.sections) {
        std::string meter = lower_s(sec.get("Meter"));
        if (meter.empty()) continue;
        if (atoi(skin.subst(sec.get("Hidden", "0")).c_str()) != 0) continue;
        float x = resolve_xy(sec.get("X", "0"), prev_x, skin, vals);
        float y = resolve_xy(sec.get("Y", "0"), prev_y, skin, vals);
        prev_x = x; prev_y = y;
        float w = (float)eval_expr(subst_measures(skin.subst(sec.get("W", "0")), vals), 0.0);
        float h = (float)eval_expr(subst_measures(skin.subst(sec.get("H", "0")), vals), 0.0);
        std::string mname = lower_s(sec.get("MeasureName"));
        MVal mv;
        if (!mname.empty() && vals.count(mname)) mv = vals[mname];

        if (meter == "shape") {
            /* Render Shape, Shape2, Shape3, Shape4... in numeric order! */
            std::vector<std::pair<int, std::string>> shapes;
            for (const auto &kv : sec.kv) {
                if (kv.first == "shape") shapes.push_back({ 1, kv.second });
                else if (kv.first.rfind("shape", 0) == 0 && kv.first.size() > 5 && isdigit((unsigned char)kv.first[5]))
                    shapes.push_back({ atoi(kv.first.c_str() + 5), kv.second });
            }
            std::sort(shapes.begin(), shapes.end(), [](const std::pair<int, std::string> &a, const std::pair<int, std::string> &b){ return a.first < b.first; });
            float d0=0,d1=0,d2=0,d3=0; bool da=false;
            float smin_x=1e9f, smin_y=1e9f, smax_x=-1e9f, smax_y=-1e9f; bool sany=false;
            for (const auto &sp : shapes) {
                draw_single_shape(rt, br, x, y, sp.second, skin, vals, opacity, true, d0, d1, d2, d3, da);
                if (da) { smin_x = std::min(smin_x, d0); smin_y = std::min(smin_y, d1); smax_x = std::max(smax_x, d2); smax_y = std::max(smax_y, d3); sany = true; }
            }
            int sact = parse_media_click_action(sec.get("LeftMouseUpAction"));
            if (sact == 6 && sany && smax_x > smin_x) {
                /* Generous 24px-tall seekbar hitbox so hovering & clicking the thin bar feels effortless! */
                float cy = (smin_y + smax_y) * 0.5f;
                float hh = std::max(12.0f, (smax_y - smin_y) * 0.5f + 6.0f);
                ClickZone cz;
                cz.x = smin_x - skin.origin_x;
                cz.y = (cy - hh) - skin.origin_y;
                cz.w = (smax_x - smin_x);
                cz.h = hh * 2.0f;
                cz.action = 6;
                skin.click_zones.push_back(cz);
            }
        } else if (meter == "bar") {
            D2D1_COLOR_F bg = parse_rgba(skin.subst(sec.get("SolidColor")), D2D1::ColorF(1, 1, 1, 0.14f));
            D2D1_COLOR_F fg = parse_rgba(skin.subst(sec.get("BarColor")), D2D1::ColorF(0.48f, 0.72f, 1.0f, 0.94f));
            float rad = (float)atof(skin.subst(sec.get("CornerRadius", "3")).c_str());
            bg.a *= opacity; fg.a *= opacity;
            br->SetColor(bg);
            rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), rad, rad), br);
            float fw = std::max(0.0f, std::min(w, w * (float)mv.pct));
            if (fw > 0.5f) {
                br->SetColor(fg);
                rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + fw, y + h), rad, rad), br);
            }
        } else if (meter == "roundline") {
            float rad = (float)atof(skin.subst(sec.get("LineLength", "28")).c_str());
            float lw = (float)atof(skin.subst(sec.get("LineWidth", "4")).c_str());
            if (rad <= 0.0f) rad = std::min(w, h) * 0.42f;
            float cx = x + w * 0.5f, cy = y + h * 0.5f;
            D2D1_COLOR_F fg = parse_rgba(skin.subst(sec.get("LineColor")), D2D1::ColorF(0.6f, 0.88f, 0.68f, 0.94f));
            fg.a *= opacity;
            br->SetColor(D2D1::ColorF(1, 1, 1, 0.12f * opacity));
            rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rad, rad), br, lw);
            float sweep = (float)(clamp_v(mv.pct, 0.0, 1.0) * 6.2831853);
            if (sweep > 0.02f && g_wd2d) {
                ID2D1PathGeometry *geo = nullptr;
                if (SUCCEEDED(g_wd2d->CreatePathGeometry(&geo)) && geo) {
                    ID2D1GeometrySink *sink = nullptr;
                    if (SUCCEEDED(geo->Open(&sink)) && sink) {
                        int segs = std::max(2, (int)(sweep * 10.0f));
                        float a0 = -1.5707963f;
                        sink->BeginFigure(D2D1::Point2F(cx + cosf(a0) * rad, cy + sinf(a0) * rad), D2D1_FIGURE_BEGIN_HOLLOW);
                        for (int i = 1; i <= segs; i++) {
                            float a = a0 + sweep * ((float)i / (float)segs);
                            sink->AddLine(D2D1::Point2F(cx + cosf(a) * rad, cy + sinf(a) * rad));
                        }
                        sink->EndFigure(D2D1_FIGURE_END_OPEN);
                        sink->Close(); sink->Release();
                        br->SetColor(fg);
                        rt->DrawGeometry(geo, br, lw);
                    }
                    geo->Release();
                }
            }
        } else if (meter == "histogram") {
            D2D1_COLOR_F bg = parse_rgba(skin.subst(sec.get("SolidColor")), D2D1::ColorF(1, 1, 1, 0.06f));
            D2D1_COLOR_F fg = parse_rgba(skin.subst(sec.get("PrimaryColor")), D2D1::ColorF(0.48f, 0.72f, 1.0f, 0.65f));
            bg.a *= opacity; fg.a *= opacity;
            br->SetColor(bg);
            rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), br);
            auto it = skin.history.find(mname);
            if (it != skin.history.end() && it->second.size() > 1 && w > 2.0f) {
                const auto &hs = it->second;
                float bw = w / 64.0f;
                br->SetColor(fg);
                for (size_t i = 0; i < hs.size(); i++) {
                    float vh = std::max(1.0f, (float)clamp_v(hs[i], 0.0, 1.0) * h);
                    float bx = x + w - (float)(hs.size() - i) * bw;
                    rt->FillRectangle(D2D1::RectF(bx, y + h - vh, bx + std::max(1.0f, bw - 0.5f), y + h), br);
                }
            }
        } else if (meter == "image") {
            std::string ip = resolve_image_path(sec, skin, vals);
            if (!ip.empty() && g_wwic) {
                IWICBitmapDecoder *dec = nullptr;
                IWICBitmapFrameDecode *fr = nullptr;
                IWICFormatConverter *conv = nullptr;
                ID2D1Bitmap *bmp = nullptr;
                std::wstring wip = u8w(ip);
                if (SUCCEEDED(g_wwic->CreateDecoderFromFilename(wip.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
                    SUCCEEDED(dec->GetFrame(0, &fr)) &&
                    SUCCEEDED(g_wwic->CreateFormatConverter(&conv)) &&
                    SUCCEEDED(conv->Initialize(fr, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                    UINT iw_u = 0, ih_u = 0; conv->GetSize(&iw_u, &ih_u);
                    if (iw_u > 0 && ih_u > 0) {
                        std::string tint_s = skin.subst(sec.get("ImageTint"));
                        if (!tint_s.empty()) {
                            /* Apply Rainmeter ImageTint (e.g. orange Play/Next/Previous icons!) */
                            D2D1_COLOR_F tc = parse_rgba(tint_s, D2D1::ColorF(1, 1, 1, 1));
                            std::vector<uint8_t> px((size_t)iw_u * ih_u * 4);
                            if (SUCCEEDED(conv->CopyPixels(nullptr, iw_u * 4, (UINT)px.size(), px.data()))) {
                                for (size_t i = 0; i + 3 < px.size(); i += 4) {
                                    uint8_t a = px[i + 3];
                                    if (!a) continue;
                                    /* Multiply tinted RGB against alpha luminance cleanly */
                                    px[i + 0] = (uint8_t)clamp_v((int)lroundf((px[i + 0] * tc.b)), 0, 255);
                                    px[i + 1] = (uint8_t)clamp_v((int)lroundf((px[i + 1] * tc.g)), 0, 255);
                                    px[i + 2] = (uint8_t)clamp_v((int)lroundf((px[i + 2] * tc.r)), 0, 255);
                                }
                                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                                rt->CreateBitmap(D2D1::SizeU(iw_u, ih_u), px.data(), iw_u * 4, &bp, &bmp);
                            }
                        } else {
                            rt->CreateBitmapFromWicBitmap(conv, nullptr, &bmp);
                        }
                        if (bmp) {
                            float iw = (float)iw_u, ih = (float)ih_u;
                            float dw = w, dh = h;
                            if (dw > 0.5f && dh <= 0.5f) dh = dw * (ih / iw);
                            else if (dh > 0.5f && dw <= 0.5f) dw = dh * (iw / ih);
                            else if (dw <= 0.5f && dh <= 0.5f) { dw = iw; dh = ih; }
                            rt->DrawBitmap(bmp, D2D1::RectF(x, y, x + dw, y + dh), opacity);
                            int cact = parse_media_click_action(sec.get("LeftMouseUpAction"));
                            if (cact > 0) {
                                /* Generous +12px padding around Prev/Play/Next buttons so clicking & hover cursor feel instant! */
                                ClickZone cz;
                                cz.x = x - skin.origin_x - 12.0f;
                                cz.y = y - skin.origin_y - 12.0f;
                                cz.w = dw + 24.0f;
                                cz.h = dh + 24.0f;
                                cz.action = cact;
                                skin.click_zones.push_back(cz);
                            }
                            bmp->Release();
                        }
                    }
                }
                SafeRel(&conv); SafeRel(&fr); SafeRel(&dec);
            }
        } else if (meter == "string") {
            std::string txt = format_string_meter(sec, skin, vals);
            if (txt.empty()) continue;
            InlineOpts ino = parse_inline_opts(sec, skin);
            float tw = 0, th = 0;
            IDWriteTextLayout *lay = build_meter_layout(skin, sec, txt, ino, tw, th);
            if (!lay) continue;
            std::string align = lower_s(sec.get("StringAlign"));
            float dx = x, dy = y;
            if (align.find("center") != std::string::npos) {
                if (align == "leftcenter") dy -= th * 0.5f;
                else if (align == "rightcenter") { dx -= tw; dy -= th * 0.5f; }
                else if (align == "centercenter") { dx -= tw * 0.5f; dy -= th * 0.5f; }
                else dx -= tw * 0.5f;
            } else if (align.find("right") != std::string::npos) {
                dx -= tw;
            }
            if (align.find("bottom") != std::string::npos) dy -= th;

            std::string scs = skin.subst(sec.get("SolidColor"));
            if (!scs.empty()) {
                D2D1_COLOR_F sc = parse_rgba(scs, D2D1::ColorF(0, 0, 0, 0));
                if (sc.a > 0.01f) {
                    sc.a *= opacity;
                    float cr = (float)atof(skin.subst(sec.get("CornerRadius", "0")).c_str());
                    br->SetColor(sc);
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(dx, dy, dx + tw, dy + th), cr, cr), br);
                }
            }
            std::string ecs = skin.subst(sec.get("FontEffectColor"));
            if (!ecs.empty()) {
                D2D1_COLOR_F ec = parse_rgba(ecs, D2D1::ColorF(0, 0, 0, 0.5f));
                ec.a *= opacity;
                br->SetColor(ec);
                rt->DrawTextLayout(D2D1::Point2F(dx + 1.0f, dy + 1.5f), lay, br);
            }
            D2D1_COLOR_F fc = ino.has_color ? ino.color
                : parse_rgba(skin.subst(sec.get("FontColor")), D2D1::ColorF(0.93f, 0.93f, 0.95f, 0.95f));
            fc.a *= opacity;
            br->SetColor(fc);
            rt->DrawTextLayout(D2D1::Point2F(dx, dy), lay, br);
            lay->Release();
        }
    }
    rt->SetTransform(saved_xf);
}

extern "C" bool purr_win_widgets_render_preview(const char *ini_path, const char *png_out) {
    if (!ini_path || !png_out) return false;
    /* Keep COM initialized on this worker thread so the global g_wwic stays valid for all threads. */
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ensure_wgfx();
    /* Serialize all preview renders across asset_pool worker threads so IWICImagingFactory,
     * IDWriteFactory5, and D2D software RTs never race or deadlock on multi-skin .rmskin imports. */
    EnterCriticalSection(&g_wprev_lock);
    ParsedSkin skin;
    if (!load_ini_skin(ini_path, skin)) {
        LeaveCriticalSection(&g_wprev_lock);
        return false;
    }
    /* Use fast deterministic metrics for static card thumbnails (ZERO blocking WinRT SMTC / GetIfTable2!). */
    SysMetrics sys;
    sys.cpu_pct = 24.0;
    sys.ram_pct = 48.0;
    sys.disk_pct = 62.0;
    sys.bat_pct = 86.0;
    sys.uptime_sec = 14820.0;
    sys.net_in_bps = 1850000.0;
    sys.net_out_bps = 420000.0;
    sys.media_title = "Now Playing";
    sys.media_artist = "Purrallax";
    sys.media_state = 1;
    sys.media_pos_sec = 74.0;
    sys.media_dur_sec = 212.0;
    sys.media_pct = 35.0;
    compute_tight_bounds(skin, sys);
    float pad = skin.has_shape ? 4.0f : 12.0f;
    int pw = (int)std::ceil(skin.w + pad * 2.0f), ph = (int)std::ceil(skin.h + pad * 2.0f);
    IWICBitmap *bmp = nullptr;
    ID2D1RenderTarget *rt = nullptr;
    ID2D1SolidColorBrush *br = nullptr;
    bool ok = false;
    if (g_wwic && g_wd2d &&
        SUCCEEDED(g_wwic->CreateBitmap((UINT)pw, (UINT)ph, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp)) && bmp) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (SUCCEEDED(g_wd2d->CreateWicBitmapRenderTarget(bmp, &props, &rt)) && rt) {
            rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &br);
            rt->BeginDraw();
            rt->Clear(D2D1::ColorF(0.08f, 0.08f, 0.095f, 1.0f));
            rt->SetTransform(D2D1::Matrix3x2F::Translation(pad, pad));
            render_skin_d2d(rt, br, skin, sys, 1.0f);
            rt->EndDraw();
            IWICStream *st = nullptr; IWICBitmapEncoder *enc = nullptr; IWICBitmapFrameEncode *fr = nullptr;
            std::wstring wp = u8w(png_out);
            if (SUCCEEDED(g_wwic->CreateStream(&st)) &&
                SUCCEEDED(st->InitializeFromFilename(wp.c_str(), GENERIC_WRITE)) &&
                SUCCEEDED(g_wwic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
                SUCCEEDED(fr->Initialize(nullptr)) &&
                SUCCEEDED(fr->SetSize((UINT)pw, (UINT)ph)) &&
                SUCCEEDED(fr->WriteSource(bmp, nullptr)) &&
                SUCCEEDED(fr->Commit()) &&
                SUCCEEDED(enc->Commit())) {
                ok = true;
            }
            SafeRel(&fr); SafeRel(&enc); SafeRel(&st);
            SafeRel(&br); SafeRel(&rt);
        }
        bmp->Release();
    }
    LeaveCriticalSection(&g_wprev_lock);
    return ok;
}

#ifdef PURR_WIDGETS_HOST
/* ---------------- Live Layered Desktop Widget Host (1:1 Linux Edit Mode parity) ---------------- */
#define EDIT_PAD_L 8
#define EDIT_PAD_T 28
#define EDIT_PAD_R 14
#define EDIT_PAD_B 14

struct WinWidget {
    std::string id, title, skin_path, anchor;
    bool enabled = false, click_through = true;
    int x = 28, y = 28, opacity_pct = 100, sx_pct = 100, sy_pct = 100, refresh_ms = 1000;
    ParsedSkin skin;
    HWND hwnd = nullptr;
    POINT drag_off = {};
    POINT resize_start = {};
    int resize_start_sx = 100, resize_start_sy = 100;
    int drag_mode = -1; /* -1=none, 0=move, 1=corner uniform, 2=right width, 3=bottom height */
    int last_min = -1;
    int last_edit = -1;
    int last_sx = -1, last_sy = -1;
};

static std::vector<WinWidget *> g_ww;
static CRITICAL_SECTION g_ww_lock;
static bool g_ww_lock_init = false;
static HANDLE g_ww_thread = nullptr;
static volatile LONG g_ww_stop = 0;
static volatile LONG g_ww_reload = 0;
static volatile LONG g_ww_edit = 0;
static DWORD g_ww_tid = 0;
static SysMetrics g_ww_sys;

static std::wstring get_widgets_cfg_path(void) {
    wchar_t ad[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"APPDATA", ad, ARRAYSIZE(ad));
    return std::wstring(ad) + L"\\Purrallax\\widgets.cfg";
}

static void save_widget_state(const WinWidget *w) {
    std::wstring cfg = get_widgets_cfg_path();
    std::wstring sec = u8w(w->id);
    wchar_t b[32];
    int avg = clamp_v((w->sx_pct + w->sy_pct) / 2, 40, 300);
    _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", w->x); WritePrivateProfileStringW(sec.c_str(), L"x", b, cfg.c_str());
    _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", w->y); WritePrivateProfileStringW(sec.c_str(), L"y", b, cfg.c_str());
    _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", avg); WritePrivateProfileStringW(sec.c_str(), L"scale", b, cfg.c_str());
    _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", w->sx_pct); WritePrivateProfileStringW(sec.c_str(), L"scale_x", b, cfg.c_str());
    _snwprintf_s(b, ARRAYSIZE(b), _TRUNCATE, L"%d", w->sy_pct); WritePrivateProfileStringW(sec.c_str(), L"scale_y", b, cfg.c_str());
}

static void paint_widget_layered(WinWidget *w);

static int hit_edit_zone(const WinWidget *w, int lx, int ly) {
    float bw = w->skin.w * std::max(0.4f, w->sx_pct / 100.0f);
    float bh = w->skin.h * std::max(0.4f, w->sy_pct / 100.0f);
    float bx = (float)EDIT_PAD_L, by = (float)EDIT_PAD_T;
    /* 1. Bottom-right uniform resize handle */
    float hx = bx + bw - 8.0f, hy = by + bh - 8.0f;
    if (lx >= hx && lx <= hx + 22 && ly >= hy && ly <= hy + 22) return 1;
    /* 2. Right-edge width stretch grip */
    float rx = bx + bw - 6.0f, ry = by + bh * 0.5f - 16.0f;
    if (lx >= rx && lx <= rx + 18 && ly >= ry && ly <= ry + 32) return 2;
    /* 3. Bottom-edge height stretch grip */
    float bxh = bx + bw * 0.5f - 16.0f, byh = by + bh - 6.0f;
    if (lx >= bxh && lx <= bxh + 32 && ly >= byh && ly <= byh + 18) return 3;
    /* 0. Move widget (including top label pill) */
    if (lx >= bx - 6 && lx <= bx + bw + 6 && ly >= by - 26 && ly <= by + bh + 6) return 0;
    return -1;
}

static void compute_pos(const WinWidget *w, int pw, int ph, int &ox, int &oy);
static void set_anchor_from_topleft(WinWidget *w, int tlx, int tly, int bw, int bh) {
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    const std::string &a = w->anchor;
    if (a == "top_right") { w->x = sw - bw - tlx; w->y = tly; }
    else if (a == "top_center") { w->x = tlx - (sw - bw) / 2; w->y = tly; }
    else if (a == "bottom_left") { w->x = tlx; w->y = sh - bh - tly; }
    else if (a == "bottom_right") { w->x = sw - bw - tlx; w->y = sh - bh - tly; }
    else if (a == "bottom_center") { w->x = tlx - (sw - bw) / 2; w->y = sh - bh - tly; }
    else if (a == "center_left") { w->x = tlx; w->y = tly - (sh - bh) / 2; }
    else if (a == "center_right") { w->x = sw - bw - tlx; w->y = tly - (sh - bh) / 2; }
    else if (a == "center") { w->x = tlx - (sw - bw) / 2; w->y = tly - (sh - bh) / 2; }
    else { w->x = tlx; w->y = tly; }
}

static inline int snap16(int v) { return (int)lroundf((float)v / 16.0f) * 16; }

static int hit_click_zone(const WinWidget *w, int lx, int ly, double *out_seek_pct = nullptr) {
    if (!w || g_ww_edit || w->skin.click_zones.empty()) return 0;
    float sx = std::max(0.4f, w->sx_pct / 100.0f);
    float sy = std::max(0.4f, w->sy_pct / 100.0f);
    float fx = (float)lx / sx, fy = (float)ly / sy;
    for (const auto &z : w->skin.click_zones) {
        if (fx >= z.x && fx <= z.x + z.w && fy >= z.y && fy <= z.y + z.h) {
            if (out_seek_pct && z.action == 6 && z.w > 1.0f)
                *out_seek_pct = clamp_v((double)(fx - z.x) / (double)z.w, 0.0, 1.0);
            return z.action;
        }
    }
    return 0;
}

static LRESULT CALLBACK widget_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WinWidget *w = (WinWidget *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        if (w && g_ww_edit) return HTCLIENT;
        if (w && !g_ww_edit && w->skin.has_buttons) {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(hwnd, &pt);
            return hit_click_zone(w, pt.x, pt.y) > 0 ? HTCLIENT : HTTRANSPARENT;
        }
        break;
    case WM_SETCURSOR:
        if (w && g_ww_edit) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            int z = hit_edit_zone(w, pt.x, pt.y);
            LPCWSTR cur = IDC_SIZEALL;
            if (z == 1) cur = IDC_SIZENWSE;
            else if (z == 2) cur = IDC_SIZEWE;
            else if (z == 3) cur = IDC_SIZENS;
            SetCursor(LoadCursorW(nullptr, cur));
            return TRUE;
        }
        if (w && !g_ww_edit && w->skin.has_buttons) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            if (hit_click_zone(w, pt.x, pt.y) > 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
        }
        break;
    case WM_LBUTTONDOWN:
        if (w && g_ww_edit) {
            int z = hit_edit_zone(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (z < 0) z = 0; /* entire edit window drags smoothly */
            SetCapture(hwnd);
            w->drag_mode = z;
            POINT pt; GetCursorPos(&pt);
            if (z == 0) {
                RECT r; GetWindowRect(hwnd, &r);
                w->drag_off.x = pt.x - (r.left + EDIT_PAD_L);
                w->drag_off.y = pt.y - (r.top + EDIT_PAD_T);
            } else {
                w->resize_start = pt;
                w->resize_start_sx = w->sx_pct;
                w->resize_start_sy = w->sy_pct;
            }
            paint_widget_layered(w);
            return 0;
        }
        if (w && !g_ww_edit && hit_click_zone(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)) > 0) {
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
        if (w && !g_ww_edit && w->skin.has_buttons && hit_click_zone(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)) > 0) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return 0;
        }
        if (w && w->drag_mode >= 0) {
            POINT pt; GetCursorPos(&pt);
            int cur_bw = std::max(32, (int)std::ceil(w->skin.w * std::max(0.4f, w->sx_pct / 100.0f)));
            int cur_bh = std::max(24, (int)std::ceil(w->skin.h * std::max(0.4f, w->sy_pct / 100.0f)));
            if (w->drag_mode == 0) {
                /* Live smooth drag (snaps to 16px grid unless Alt held; works on negative multi-mon coords too) */
                int raw_x = pt.x - w->drag_off.x;
                int raw_y = pt.y - w->drag_off.y;
                int nx = (GetKeyState(VK_MENU) & 0x8000) ? raw_x : snap16(raw_x);
                int ny = (GetKeyState(VK_MENU) & 0x8000) ? raw_y : snap16(raw_y);
                set_anchor_from_topleft(w, nx, ny, cur_bw, cur_bh);
                SetWindowPos(hwnd, g_ww_edit ? HWND_TOPMOST : HWND_BOTTOM,
                             nx - EDIT_PAD_L, ny - EDIT_PAD_T, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            } else {
                int pin_x = 0, pin_y = 0;
                compute_pos(w, cur_bw, cur_bh, pin_x, pin_y);
                float dx = (float)(pt.x - w->resize_start.x);
                float dy = (float)(pt.y - w->resize_start.y);
                float sbw = w->skin.w * (w->resize_start_sx / 100.0f);
                float sbh = w->skin.h * (w->resize_start_sy / 100.0f);
                if (w->drag_mode == 2) {
                    w->sx_pct = clamp_v((int)lroundf((sbw + dx) * 100.0f / std::max(1.0f, w->skin.w)), 40, 300);
                } else if (w->drag_mode == 3) {
                    w->sy_pct = clamp_v((int)lroundf((sbh + dy) * 100.0f / std::max(1.0f, w->skin.h)), 40, 300);
                } else {
                    float factor = std::max((sbw + dx) / std::max(1.0f, sbw), (sbh + dy) / std::max(1.0f, sbh));
                    w->sx_pct = clamp_v((int)lroundf(w->resize_start_sx * factor), 40, 300);
                    w->sy_pct = clamp_v((int)lroundf(w->resize_start_sy * factor), 40, 300);
                }
                int new_bw = std::max(32, (int)std::ceil(w->skin.w * std::max(0.4f, w->sx_pct / 100.0f)));
                int new_bh = std::max(24, (int)std::ceil(w->skin.h * std::max(0.4f, w->sy_pct / 100.0f)));
                set_anchor_from_topleft(w, pin_x, pin_y, new_bw, new_bh);
                paint_widget_layered(w);
            }
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (w && w->drag_mode >= 0) {
            ReleaseCapture();
            w->drag_mode = -1;
            save_widget_state(w);
            paint_widget_layered(w);
            return 0;
        }
        if (w && !g_ww_edit) {
            double seek_pct = 0.0;
            int act = hit_click_zone(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &seek_pct);
            if (act == 6) {
                g_ww_sys.invoke_media_seek(seek_pct);
                paint_widget_layered(w);
                return 0;
            } else if (act > 0) {
                g_ww_sys.invoke_media_action(act);
                Sleep(90);
                g_ww_sys.sample_media();
                paint_widget_layered(w);
                return 0;
            }
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (w && w->drag_mode >= 0) {
            w->drag_mode = -1;
            save_widget_state(w);
            paint_widget_layered(w);
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        if (w && g_ww_edit) {
            int cur_bw = std::max(32, (int)std::ceil(w->skin.w * std::max(0.4f, w->sx_pct / 100.0f)));
            int cur_bh = std::max(24, (int)std::ceil(w->skin.h * std::max(0.4f, w->sy_pct / 100.0f)));
            int pin_x = 0, pin_y = 0;
            compute_pos(w, cur_bw, cur_bh, pin_x, pin_y);
            int step = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 5 : -5;
            w->sx_pct = clamp_v(w->sx_pct + step, 40, 300);
            w->sy_pct = clamp_v(w->sy_pct + step, 40, 300);
            int new_bw = std::max(32, (int)std::ceil(w->skin.w * std::max(0.4f, w->sx_pct / 100.0f)));
            int new_bh = std::max(24, (int)std::ceil(w->skin.h * std::max(0.4f, w->sy_pct / 100.0f)));
            set_anchor_from_topleft(w, pin_x, pin_y, new_bw, new_bh);
            save_widget_state(w);
            paint_widget_layered(w);
            return 0;
        }
        break;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void compute_pos(const WinWidget *w, int pw, int ph, int &ox, int &oy) {
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    const std::string &a = w->anchor;
    if (a == "top_right") { ox = sw - pw - w->x; oy = w->y; }
    else if (a == "top_center") { ox = (sw - pw) / 2 + w->x; oy = w->y; }
    else if (a == "bottom_left") { ox = w->x; oy = sh - ph - w->y; }
    else if (a == "bottom_right") { ox = sw - pw - w->x; oy = sh - ph - w->y; }
    else if (a == "bottom_center") { ox = (sw - pw) / 2 + w->x; oy = sh - ph - w->y; }
    else if (a == "center_left") { ox = w->x; oy = (sh - ph) / 2 + w->y; }
    else if (a == "center_right") { ox = sw - pw - w->x; oy = (sh - ph) / 2 + w->y; }
    else if (a == "center") { ox = (sw - pw) / 2 + w->x; oy = (sh - ph) / 2 + w->y; }
    else { ox = w->x; oy = w->y; }
}

static void paint_widget_layered(WinWidget *w) {
    if (!w || !w->hwnd || !w->enabled) return;
    float sx = std::max(0.4f, w->sx_pct / 100.0f);
    float sy = std::max(0.4f, w->sy_pct / 100.0f);
    int bw = std::max(32, (int)std::ceil(w->skin.w * sx));
    int bh = std::max(24, (int)std::ceil(w->skin.h * sy));
    int pad_l = g_ww_edit ? EDIT_PAD_L : 0, pad_t = g_ww_edit ? EDIT_PAD_T : 0;
    int pad_r = g_ww_edit ? EDIT_PAD_R : 0, pad_b = g_ww_edit ? EDIT_PAD_B : 0;
    int pw = bw + pad_l + pad_r;
    int ph = bh + pad_t + pad_b;

    HDC sdc = GetDC(nullptr), mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HBITMAP hbmp = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hbmp && bits) {
        HGDIOBJ old = SelectObject(mdc, hbmp);
        ensure_wgfx();
        ID2D1DCRenderTarget *rt = nullptr;
        ID2D1SolidColorBrush *br = nullptr;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (SUCCEEDED(g_wd2d->CreateDCRenderTarget(&props, &rt)) && rt) {
            RECT rc = { 0, 0, pw, ph };
            if (SUCCEEDED(rt->BindDC(mdc, &rc))) {
                rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &br);
                rt->BeginDraw();
                rt->Clear(D2D1::ColorF(0, 0, 0, 0));
                rt->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation((float)pad_l, (float)pad_t));
                render_skin_d2d(rt, br, w->skin, g_ww_sys, clamp_v(w->opacity_pct, 10, 100) / 100.0f);

                if (g_ww_edit) {
                    /* Exact 1:1 Linux Edit Mode chrome: dashed blue border + top label pill + 3 resize grips! */
                    rt->SetTransform(D2D1::Matrix3x2F::Identity());
                    bool act = (w->drag_mode >= 0);
                    float bx = (float)pad_l, by = (float)pad_t;
                    float fbw = (float)bw, fbh = (float)bh;

                    /* 0. CRITICAL: hit-testable interior tint so UpdateLayeredWindow NEVER passes clicks
                     * through transparent gaps inside text-only widgets like Mond Clock! */
                    br->SetColor(D2D1::ColorF(0.56f, 0.78f, 1.0f, act ? 0.14f : 0.08f));
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx - 3, by - 3, bx + fbw + 3, by + fbh + 3), 10, 10),
                        br);

                    /* 1. Dashed rounded selection border */
                    ID2D1StrokeStyle *dash = nullptr;
                    float dashes[] = { 5.0f, 4.0f };
                    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                        D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
                    g_wd2d->CreateStrokeStyle(&sp, dashes, 2, &dash);
                    br->SetColor(D2D1::ColorF(0.56f, 0.78f, 1.0f, act ? 0.95f : 0.75f));
                    rt->DrawRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx - 3, by - 3, bx + fbw + 3, by + fbh + 3), 10, 10),
                        br, act ? 2.0f : 1.25f, dash);
                    SafeRel(&dash);

                    /* 2. Top label pill: "<Title> · 100%" or "<Title> · 120%×90%" */
                    char lbl[180];
                    const char *base = w->title.empty() ? w->id.c_str() : w->title.c_str();
                    if (w->sx_pct == w->sy_pct) snprintf(lbl, sizeof(lbl), "%s \xC2\xB7 %d%%", base, w->sx_pct);
                    else snprintf(lbl, sizeof(lbl), "%s \xC2\xB7 %d%%\xC3\x97%d%%", base, w->sx_pct, w->sy_pct);
                    std::wstring wlbl = u8w(lbl);
                    float pill_w = std::max(72.0f, (float)wlbl.size() * 6.4f + 16.0f);
                    D2D1_ROUNDED_RECT pr = D2D1::RoundedRect(D2D1::RectF(bx - 2, by - 23, bx - 2 + pill_w, by - 5), 5, 5);
                    br->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.90f));
                    rt->FillRoundedRectangle(pr, br);
                    IDWriteTextFormat *fmt = nullptr;
                    if (g_wdw && SUCCEEDED(g_wdw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                                                   DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                                   10.5f, L"en-us", &fmt)) && fmt) {
                        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                        br->SetColor(D2D1::ColorF(0.92f, 0.94f, 0.98f, 0.95f));
                        rt->DrawText(wlbl.c_str(), (UINT32)wlbl.size(), fmt,
                                     D2D1::RectF(bx + 5, by - 23, bx - 2 + pill_w, by - 5), br);
                        fmt->Release();
                    }

                    /* 3. Right-edge width stretch grip (6x20) */
                    bool r_act = (w->drag_mode == 2);
                    br->SetColor(D2D1::ColorF(r_act ? 1.0f : 0.56f, r_act ? 1.0f : 0.78f, 1.0f, r_act ? 1.0f : 0.88f));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx + fbw, by + fbh * 0.5f - 10, bx + fbw + 6, by + fbh * 0.5f + 10), 3, 3), br);

                    /* 4. Bottom-edge height stretch grip (20x6) */
                    bool b_act = (w->drag_mode == 3);
                    br->SetColor(D2D1::ColorF(b_act ? 1.0f : 0.56f, b_act ? 1.0f : 0.78f, 1.0f, b_act ? 1.0f : 0.88f));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx + fbw * 0.5f - 10, by + fbh, bx + fbw * 0.5f + 10, by + fbh + 6), 3, 3), br);

                    /* 5. Bottom-right uniform resize grip (12x12) */
                    bool c_act = (w->drag_mode == 1);
                    br->SetColor(D2D1::ColorF(c_act ? 1.0f : 0.56f, c_act ? 1.0f : 0.78f, 1.0f, 0.96f));
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx + fbw - 4, by + fbh - 4, bx + fbw + 8, by + fbh + 8), 3, 3), br);
                }
                rt->EndDraw();
                SafeRel(&br);
            }
            SafeRel(&rt);
        }
        int ox = 0, oy = 0;
        compute_pos(w, bw, bh, ox, oy);
        if (g_ww_edit) { ox -= pad_l; oy -= pad_t; }
        POINT dst = { ox, oy }, src = { 0, 0 };
        SIZE sz = { pw, ph };
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(w->hwnd, sdc, &dst, &sz, mdc, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mdc, old);
    }
    if (hbmp) DeleteObject(hbmp);
    DeleteDC(mdc);
    ReleaseDC(nullptr, sdc);
}

static void reload_widgets_from_cfg(void) {
    for (WinWidget *w : g_ww) { if (w->hwnd) DestroyWindow(w->hwnd); delete w; }
    g_ww.clear();
    std::wstring cfg = get_widgets_cfg_path();
    g_ww_edit = GetPrivateProfileIntW(L"__meta", L"edit_mode", 0, cfg.c_str()) ? 1 : 0;
    wchar_t secs[16384] = L"";
    GetPrivateProfileSectionNamesW(secs, ARRAYSIZE(secs), cfg.c_str());
    for (wchar_t *p = secs; *p; p += wcslen(p) + 1) {
        if (!wcscmp(p, L"__meta")) continue;
        wchar_t sp[1024] = L"", anc[64] = L"top_left", ttl[128] = L"";
        GetPrivateProfileStringW(p, L"skin_path", L"", sp, ARRAYSIZE(sp), cfg.c_str());
        int en = GetPrivateProfileIntW(p, L"enabled", 0, cfg.c_str());
        if (!en || !sp[0]) continue;
        WinWidget *w = new WinWidget();
        w->id = wu8(p);
        GetPrivateProfileStringW(p, L"title", L"", ttl, ARRAYSIZE(ttl), cfg.c_str());
        w->title = ttl[0] ? wu8(ttl) : w->id;
        w->skin_path = wu8(sp);
        if (!load_ini_skin(w->skin_path.c_str(), w->skin)) { delete w; continue; }
        g_ww_sys.sample(w->skin.uses_sys, w->skin.uses_net, w->skin.uses_media);
        compute_tight_bounds(w->skin, g_ww_sys);
        w->enabled = true;
        w->x = GetPrivateProfileIntW(p, L"x", 28, cfg.c_str());
        w->y = GetPrivateProfileIntW(p, L"y", 28, cfg.c_str());
        GetPrivateProfileStringW(p, L"anchor", L"top_left", anc, ARRAYSIZE(anc), cfg.c_str());
        w->anchor = wu8(anc);
        w->opacity_pct = GetPrivateProfileIntW(p, L"opacity", 100, cfg.c_str());
        int sc = GetPrivateProfileIntW(p, L"scale", 100, cfg.c_str());
        w->sx_pct = GetPrivateProfileIntW(p, L"scale_x", sc, cfg.c_str());
        w->sy_pct = GetPrivateProfileIntW(p, L"scale_y", sc, cfg.c_str());
        w->click_through = GetPrivateProfileIntW(p, L"click_through", 1, cfg.c_str()) != 0;
        w->refresh_ms = std::max(500, (int)GetPrivateProfileIntW(p, L"refresh_ms", 1000, cfg.c_str()));
        DWORD ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        if (g_ww_edit) ex |= WS_EX_TOPMOST;
        else if (w->click_through && !w->skin.has_buttons) ex |= WS_EX_TRANSPARENT;
        w->hwnd = CreateWindowExW(ex, L"PurrallaxWidgetWnd", L"", WS_POPUP | WS_VISIBLE,
                                  w->x, w->y, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, (LONG_PTR)w);
        SetWindowPos(w->hwnd, g_ww_edit ? HWND_TOPMOST : HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        g_ww.push_back(w);
        paint_widget_layered(w);
    }
}

static DWORD WINAPI widgets_thread_fn(LPVOID) {
    /* CRITICAL: MTA (COINIT_MULTITHREADED) prevents STA Sleep/COM deadlocks on WinRT SMTC
     * so BOTH the live Clock AND Player seekbar tick smoothly every second! */
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    WNDCLASSEXW wc = {}; wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = widget_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PurrallaxWidgetWnd";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    g_ww_sys.sample(false, false);
    reload_widgets_from_cfg();
    ULONGLONG last_tick = GetTickCount64();
    while (!g_ww_stop) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        if (InterlockedExchange(&g_ww_reload, 0)) {
            reload_widgets_from_cfg();
            last_tick = 0;
        }
        bool need_sys = false, need_net = false, need_sec = false, need_media = false;
        for (const WinWidget *w : g_ww) {
            if (w->skin.uses_sys) need_sys = true;
            if (w->skin.uses_net) need_net = true;
            if (w->skin.uses_sec) need_sec = true;
            if (w->skin.uses_media) need_media = true;
        }
        ULONGLONG now = GetTickCount64();
        if (!g_ww.empty() && (last_tick == 0 || now - last_tick >= 950)) {
            last_tick = now;
            if (need_sys || need_net || need_media) g_ww_sys.sample(need_sys, need_net, need_media);
            SYSTEMTIME st; GetLocalTime(&st);
            int cur_min = st.wDay * 1440 + st.wHour * 60 + st.wMinute;
            int edit_now = g_ww_edit ? 1 : 0;
            for (WinWidget *w : g_ww) {
                if (w->drag_mode >= 0) continue;
                bool dirty = (w->skin.uses_sys || w->skin.uses_net || w->skin.uses_sec || w->skin.uses_media ||
                              w->last_min != cur_min || w->last_edit != edit_now ||
                              w->last_sx != w->sx_pct || w->last_sy != w->sy_pct);
                if (dirty) {
                    w->last_min = cur_min; w->last_edit = edit_now;
                    w->last_sx = w->sx_pct; w->last_sy = w->sy_pct;
                    paint_widget_layered(w);
                }
            }
        }
        DWORD wait_ms = g_ww.empty() ? INFINITE : 250;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, wait_ms, QS_ALLINPUT);
    }
    for (WinWidget *w : g_ww) { if (w->hwnd) DestroyWindow(w->hwnd); delete w; }
    g_ww.clear();
    return 0;
}

extern "C" int purr_win_set_lockscreen_wp(const wchar_t *img_path) {
    if (!img_path || !img_path[0]) return 0;
    namespace St = ABI::Windows::Storage;
    namespace UP = ABI::Windows::System::UserProfile;
    namespace F  = ABI::Windows::Foundation;
    int ok = 0;
    HSTRING hsf = nullptr, hls = nullptr, hp = nullptr;
    WindowsCreateString(L"Windows.Storage.StorageFile", (UINT32)wcslen(L"Windows.Storage.StorageFile"), &hsf);
    WindowsCreateString(L"Windows.System.UserProfile.LockScreen", (UINT32)wcslen(L"Windows.System.UserProfile.LockScreen"), &hls);
    WindowsCreateString(img_path, (UINT32)wcslen(img_path), &hp);
    St::IStorageFileStatics *sf_st = nullptr;
    if (SUCCEEDED(RoGetActivationFactory(hsf, __uuidof(St::IStorageFileStatics), (void **)&sf_st)) && sf_st) {
        F::IAsyncOperation<St::StorageFile *> *fop = nullptr;
        if (SUCCEEDED(sf_st->GetFileFromPathAsync(hp, &fop)) && fop) {
            F::IAsyncInfo *ai = nullptr;
            fop->QueryInterface(__uuidof(F::IAsyncInfo), (void **)&ai);
            for (int i = 0; i < 100 && ai; i++) {
                F::AsyncStatus as = F::AsyncStatus::Started;
                if (FAILED(ai->get_Status(&as)) || as != F::AsyncStatus::Started) break;
                Sleep(10);
            }
            St::IStorageFile *file = nullptr;
            if (SUCCEEDED(fop->GetResults(&file)) && file) {
                UP::ILockScreenStatics *ls_st = nullptr;
                if (SUCCEEDED(RoGetActivationFactory(hls, __uuidof(UP::ILockScreenStatics), (void **)&ls_st)) && ls_st) {
                    F::IAsyncAction *act = nullptr;
                    if (SUCCEEDED(ls_st->SetImageFileAsync(file, &act)) && act) {
                        F::IAsyncInfo *aai = nullptr;
                        act->QueryInterface(__uuidof(F::IAsyncInfo), (void **)&aai);
                        for (int i = 0; i < 150 && aai; i++) {
                            F::AsyncStatus as = F::AsyncStatus::Started;
                            if (FAILED(aai->get_Status(&as)) || as != F::AsyncStatus::Started) break;
                            Sleep(10);
                        }
                        if (aai) {
                            F::AsyncStatus st = F::AsyncStatus::Error;
                            if (SUCCEEDED(aai->get_Status(&st)) && st == F::AsyncStatus::Completed) ok = 1;
                            aai->Release();
                        }
                        act->Release();
                    }
                    ls_st->Release();
                }
                file->Release();
            }
            if (ai) ai->Release();
            fop->Release();
        }
        sf_st->Release();
    }
    if (hp) WindowsDeleteString(hp);
    if (hls) WindowsDeleteString(hls);
    if (hsf) WindowsDeleteString(hsf);
    return ok;
}

extern "C" {
void purr_win_widgets_start(void) {
    if (!g_ww_lock_init) { InitializeCriticalSection(&g_ww_lock); g_ww_lock_init = true; }
    if (g_ww_thread) return;
    InterlockedExchange(&g_ww_stop, 0);
    g_ww_thread = CreateThread(nullptr, 0, widgets_thread_fn, nullptr, 0, &g_ww_tid);
}
void purr_win_widgets_reload(void) {
    InterlockedExchange(&g_ww_reload, 1);
    if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
}
int purr_win_widgets_get_edit(void) { return g_ww_edit ? 1 : 0; }
void purr_win_widgets_set_edit(int edit_mode) {
    std::wstring cfg = get_widgets_cfg_path();
    WritePrivateProfileStringW(L"__meta", L"edit_mode", edit_mode ? L"1" : L"0", cfg.c_str());
    InterlockedExchange(&g_ww_edit, edit_mode ? 1 : 0);
    InterlockedExchange(&g_ww_reload, 1);
    if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
}
void purr_win_widgets_stop(void) {
    if (!g_ww_thread) return;
    InterlockedExchange(&g_ww_stop, 1);
    WaitForSingleObject(g_ww_thread, 2000);
    CloseHandle(g_ww_thread);
    g_ww_thread = nullptr;
}
}
#endif /* PURR_WIDGETS_HOST */
