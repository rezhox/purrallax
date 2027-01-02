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
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <shellapi.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <netioapi.h>

#include "rainmeter_ini.h"
#include "rm_lua.h"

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
    int action = 0; /* 1=prev, 2=playpause, 3=next, 4=play, 5=pause, 6=seek, 7=bang */
    std::string meter_name;
    std::string raw_action;
    std::string down_action;
    std::string up_action;
    std::string drag_action;
    std::string scroll_up;
    std::string scroll_down;
};

struct HoverZone {
    float x = 0, y = 0, w = 0, h = 0;
    std::string id;
    std::string over_action;
    std::string leave_action;
};

struct ContextMenuItem {
    std::string title;
    std::string action;
};

struct MeterRect { float x = 0, y = 0, w = 0, h = 0; };
struct MVal { double num = 0.0; double pct = 0.0; std::string text; };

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
    bool uses_audio = false;
    bool uses_time = false;
    bool uses_sec = false;
    std::string res_dir;
    std::string ini_dir;
    std::string skin_scroll_up;
    std::string skin_scroll_down;
    std::string on_refresh_action;
    std::shared_ptr<SkinFonts> fonts;
    std::map<std::string, std::string> vars;
    std::vector<IniSection> sections;
    std::map<std::string, std::vector<double>> history;
    std::vector<ClickZone> click_zones;
    std::vector<HoverZone> hover_zones;
    std::vector<ContextMenuItem> context_items;
    std::map<std::string, bool> disabled_measures;
    std::map<std::string, MeterRect> last_rects;
    std::map<std::string, MVal> last_vals;

    std::string subst(std::string s) const {
        for (int pass = 0; pass < 4; pass++) {
            bool changed = false;
            /* Resolve [#VarName] bracket variable refs (e.g. Mond Clock's ([#Scale]+0.01)) */
            size_t bp = 0;
            while ((bp = s.find("[#", bp)) != std::string::npos) {
                size_t bq = s.find(']', bp + 2);
                if (bq == std::string::npos) break;
                std::string k = lower_s(s.substr(bp + 2, bq - bp - 2));
                auto it = vars.find(k);
                if (it != vars.end()) {
                    s.replace(bp, bq - bp + 1, it->second);
                    bp += it->second.size();
                    changed = true;
                } else {
                    bp = bq + 1;
                }
            }
            size_t sp = 0;
            while ((sp = s.find("#*", sp)) != std::string::npos) {
                size_t sq = s.find("*#", sp + 2);
                if (sq == std::string::npos) break;
                std::string k = lower_s(s.substr(sp + 2, sq - sp - 2));
                auto it = vars.find(k);
                if (it != vars.end()) {
                    s.replace(sp, sq - sp + 2, it->second);
                    sp += it->second.size();
                    changed = true;
                } else {
                    sp = sq + 2;
                }
            }
            size_t p = 0;
            while ((p = s.find('#', p)) != std::string::npos) {
                size_t q = s.find('#', p + 1);
                if (q == std::string::npos) break;
                std::string k = lower_s(s.substr(p + 1, q - p - 1));
                auto it = vars.find(k);
                if (it != vars.end()) {
                    s.replace(p, q - p + 1, it->second);
                    p += it->second.size();
                    changed = true;
                } else {
                    p = q + 1;
                }
            }
            if (!changed) break;
        }
        return s;
    }
};

/* Arithmetic + comparison + ternary + Rainmeter math function evaluator:
 * (14*#Scale#), (#ShowProgressBar# = 1), (Round((Clamp(0.5, 0, 1)*2), 2)) */
struct ExprParser {
    const char *p = nullptr;
    void skip_ws() { while (*p == ' ' || *p == '\t') p++; }
    double parse_func(const std::string &fn) {
        skip_ws();
        if (*p != '(') return 0.0;
        p++;
        double a[4] = { 0, 0, 0, 0 };
        int n = 0;
        skip_ws();
        if (*p != ')') {
            while (n < 4) {
                a[n++] = parse_ternary();
                skip_ws();
                if (*p == ',') { p++; continue; }
                break;
            }
        }
        skip_ws();
        if (*p == ')') p++;
        if (fn == "clamp") {
            double lo = (n >= 2) ? a[1] : 0.0, hi = (n >= 3) ? a[2] : 1.0;
            return a[0] < lo ? lo : (a[0] > hi ? hi : a[0]);
        }
        if (fn == "round") {
            int dec = (n >= 2) ? clamp_v((int)a[1], 0, 8) : 0;
            double mul = pow(10.0, (double)dec);
            return floor(a[0] * mul + (a[0] >= 0.0 ? 0.5 : -0.5)) / mul;
        }
        if (fn == "floor") return floor(a[0]);
        if (fn == "ceil")  return ceil(a[0]);
        if (fn == "trunc" || fn == "int") return trunc(a[0]);
        if (fn == "abs")   return fabs(a[0]);
        if (fn == "sqrt")  return a[0] >= 0.0 ? sqrt(a[0]) : 0.0;
        if (fn == "pow")   return (n >= 2) ? pow(a[0], a[1]) : a[0];
        if (fn == "min")   return (n >= 2) ? std::min(a[0], a[1]) : a[0];
        if (fn == "max")   return (n >= 2) ? std::max(a[0], a[1]) : a[0];
        if (fn == "mod")   return (n >= 2 && a[1] != 0.0) ? fmod(a[0], a[1]) : 0.0;
        if (fn == "sin")   return sin(a[0]);
        if (fn == "cos")   return cos(a[0]);
        if (fn == "tan")   return tan(a[0]);
        return (n >= 1) ? a[0] : 0.0;
    }
    double parse_num() {
        skip_ws();
        if (*p == '(') { p++; double v = parse_ternary(); skip_ws(); if (*p == ')') p++; return v; }
        if (*p == '-') { p++; return -parse_num(); }
        if (*p == '+') { p++; return parse_num(); }
        if (*p == '!') { p++; return parse_num() == 0.0 ? 1.0 : 0.0; }
        if (isalpha((unsigned char)*p)) {
            const char *st = p;
            while (isalnum((unsigned char)*p) || *p == '_') p++;
            std::string fn = lower_s(std::string(st, (size_t)(p - st)));
            skip_ws();
            if (*p == '(') return parse_func(fn);
            if (fn == "pi") return 3.141592653589793;
            return 0.0;
        }
        char *end = nullptr;
        double v = strtod(p, &end);
        if (end == p) return 0.0;
        p = end;
        return v;
    }
    double parse_mul() {
        double v = parse_num();
        for (;;) {
            skip_ws();
            if (*p == '*') { p++; v *= parse_num(); }
            else if (*p == '/') { p++; double d = parse_num(); if (d != 0.0) v /= d; }
            else if (*p == '%') { p++; double d = parse_num(); if (d != 0.0) v = fmod(v, d); }
            else break;
        }
        return v;
    }
    double parse_add() {
        double v = parse_mul();
        for (;;) {
            skip_ws();
            if (*p == '+') { p++; v += parse_mul(); }
            else if (*p == '-') { p++; v -= parse_mul(); }
            else break;
        }
        return v;
    }
    double parse_cmp() {
        double v = parse_add();
        for (;;) {
            skip_ws();
            if (p[0] == '>' && p[1] == '=') { p += 2; v = (v >= parse_add()) ? 1.0 : 0.0; }
            else if (p[0] == '<' && p[1] == '=') { p += 2; v = (v <= parse_add()) ? 1.0 : 0.0; }
            else if ((p[0] == '<' && p[1] == '>') || (p[0] == '!' && p[1] == '=')) { p += 2; v = (v != parse_add()) ? 1.0 : 0.0; }
            else if (p[0] == '=' && p[1] == '=') { p += 2; v = (v == parse_add()) ? 1.0 : 0.0; }
            else if (p[0] == '>') { p++; v = (v > parse_add()) ? 1.0 : 0.0; }
            else if (p[0] == '<') { p++; v = (v < parse_add()) ? 1.0 : 0.0; }
            else if (p[0] == '=') { p++; v = (v == parse_add()) ? 1.0 : 0.0; }
            else break;
        }
        return v;
    }
    double parse_logic() {
        double v = parse_cmp();
        for (;;) {
            skip_ws();
            if (p[0] == '&' && p[1] == '&') { p += 2; double r = parse_cmp(); v = (v != 0.0 && r != 0.0) ? 1.0 : 0.0; }
            else if (p[0] == '|' && p[1] == '|') { p += 2; double r = parse_cmp(); v = (v != 0.0 || r != 0.0) ? 1.0 : 0.0; }
            else break;
        }
        return v;
    }
    double parse_ternary() {
        double c = parse_logic();
        skip_ws();
        if (*p == '?') {
            p++;
            double t = parse_ternary();
            skip_ws();
            double f = 0.0;
            if (*p == ':') { p++; f = parse_ternary(); }
            return (c != 0.0) ? t : f;
        }
        return c;
    }
};

static double eval_expr(const std::string &s, double fb = 0.0) {
    if (s.empty()) return fb;
    ExprParser ep; ep.p = s.c_str();
    double v = ep.parse_ternary();
    return std::isfinite(v) ? v : fb;
}

static std::string strip_outer_quotes(const std::string &s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        return s.substr(1, s.size() - 2);
    return s;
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

/* Read any Rainmeter .ini/.inc file (UTF-8, UTF-8 BOM, UTF-16LE, or ANSI) into UTF-8 lines. */
static bool read_ini_lines_utf8(const std::string &path, std::vector<std::string> &lines) {
    FILE *f = _wfopen(u8w(path).c_str(), L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 4 * 1024 * 1024) { fclose(f); return sz == 0; }
    std::vector<unsigned char> raw((size_t)sz);
    size_t rd = fread(raw.data(), 1, (size_t)sz, f);
    fclose(f);
    std::string text;
    if (rd >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        int wlen = (int)((rd - 2) / 2);
        const wchar_t *ws = reinterpret_cast<const wchar_t *>(raw.data() + 2);
        int n = WideCharToMultiByte(CP_UTF8, 0, ws, wlen, nullptr, 0, nullptr, nullptr);
        if (n > 0) {
            text.resize((size_t)n);
            WideCharToMultiByte(CP_UTF8, 0, ws, wlen, &text[0], n, nullptr, nullptr);
        }
    } else if (rd >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        text.assign(reinterpret_cast<const char *>(raw.data() + 3), rd - 3);
    } else {
        text.assign(reinterpret_cast<const char *>(raw.data()), rd);
    }
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string ln = text.substr(pos, nl - pos);
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
        pos = nl + 1;
    }
    return true;
}

static IniSection *find_or_add_section(ParsedSkin &out, const std::string &name) {
    std::string ln = lower_s(name);
    for (auto &s : out.sections) {
        if (lower_s(s.name) == ln) return &s;
    }
    IniSection sec;
    sec.name = name;
    out.sections.push_back(sec);
    return &out.sections.back();
}

static void parse_ini_file_recursive(const std::string &path, ParsedSkin &out,
                                     std::vector<std::string> &visited, int depth) {
    if (depth > 6 || path.empty()) return;
    std::string lp = lower_s(path);
    for (const auto &v : visited) if (v == lp) return;
    visited.push_back(lp);

    std::vector<std::string> lines;
    if (!read_ini_lines_utf8(path, lines)) return;

    IniSection *cur = nullptr;
    std::string cur_name;
    for (const auto &raw_ln : lines) {
        std::string s = trim(raw_ln);
        if (s.empty() || s[0] == ';') continue;
        if (s.front() == '[' && s.back() == ']') {
            cur_name = trim(s.substr(1, s.size() - 2));
            cur = find_or_add_section(out, cur_name);
            continue;
        }
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string k = lower_s(trim(s.substr(0, eq)));
        std::string v = trim(s.substr(eq + 1));
        if (k.rfind("@include", 0) == 0) {
            /* Expand IN-PLACE so Z-order matches Rainmeter exactly (e.g. MeterSettingsMenu.inc
             * background panel draws BEHIND subsequent settings controls!). */
            std::string ip = out.subst(v);
            if (!ip.empty()) {
                for (char &c : ip) if (c == '/') c = '\\';
                if (ip.find(':') == std::string::npos && ip[0] != '\\') {
                    ip = dir_of(path) + "\\" + ip;
                }
                parse_ini_file_recursive(ip, out, visited, depth + 1);
                cur = cur_name.empty() ? nullptr : find_or_add_section(out, cur_name);
            }
            continue;
        }
        if (!cur) continue;
        cur->kv[k] = v;
        std::string cn = lower_s(cur->name);
        if (cn == "variables") {
            out.vars[k] = v;
        } else if (cn == "rainmeter" && k == "update") {
            out.update_ms = std::max(250, atoi(v.c_str()));
        }
    }
}

static void apply_meter_styles(ParsedSkin &out) {
    /* Merge MeterStyle=StyleA | StyleB keys into each meter (meter's own keys win!). */
    for (auto &sec : out.sections) {
        std::string ms = out.subst(sec.get("MeterStyle"));
        if (ms.empty()) continue;
        size_t pos = 0;
        while (pos < ms.size()) {
            size_t bar = ms.find('|', pos);
            std::string sname = lower_s(trim(bar == std::string::npos ? ms.substr(pos) : ms.substr(pos, bar - pos)));
            pos = (bar == std::string::npos) ? ms.size() : bar + 1;
            if (sname.empty()) continue;
            for (const auto &cand : out.sections) {
                if (lower_s(cand.name) != sname) continue;
                for (const auto &kv : cand.kv) {
                    if (sec.kv.find(kv.first) == sec.kv.end())
                        sec.kv[kv.first] = kv.second;
                }
                break;
            }
        }
    }
}

static bool load_ini_skin(const char *path, ParsedSkin &out) {
    out = ParsedSkin();
    std::string res_dir = find_resources_dir(path);
    out.res_dir = res_dir;
    out.ini_dir = dir_of(path);
    out.vars["@"] = res_dir;
    out.vars["crlf"] = "\n";
    out.vars["currentpath"] = out.ini_dir + "\\";
    std::string root_cfg_path = (res_dir.size() > 11 && lower_s(res_dir.substr(res_dir.size() - 11)) == "@resources\\")
        ? res_dir.substr(0, res_dir.size() - 11) : (out.ini_dir + "\\");
    out.vars["rootconfigpath"] = root_cfg_path;
    {
        std::string rp = root_cfg_path;
        while (!rp.empty() && (rp.back() == '\\' || rp.back() == '/')) rp.pop_back();
        size_t sl = rp.find_last_of("\\/");
        out.vars["rootconfig"] = (sl != std::string::npos) ? rp.substr(sl + 1) : rp;
    }
    char swb[32], shb[32];
    snprintf(swb, sizeof(swb), "%d", GetSystemMetrics(SM_CXSCREEN));
    snprintf(shb, sizeof(shb), "%d", GetSystemMetrics(SM_CYSCREEN));
    out.vars["screenareawidth"] = swb;
    out.vars["screenareaheight"] = shb;
    out.vars["workareawidth"] = swb;
    out.vars["workareaheight"] = shb;

    /* Set common Rainmeter fallback variables BEFORE expanding @include paths */
    if (!out.vars.count("mpmode")) out.vars["mpmode"] = "NowPlaying";

    std::vector<std::string> visited;
    parse_ini_file_recursive(path, out, visited, 0);
    apply_meter_styles(out);

    /* Infer initial canvas size (compute_tight_bounds will refine with exact font/image metrics!) */
    out.w = 260.0f;
    out.h = 110.0f;

    /* Detect which live telemetry sources & interactive buttons this skin actually uses! */
    for (const auto &sec : out.sections) {
        std::string m = lower_s(sec.get("Measure"));
        std::string pl = lower_s(sec.get("Plugin"));
        if (m == "netin" || m == "netout") out.uses_net = true;
        else if (m == "nowplaying" || (m == "plugin" && (pl == "nowplaying" || pl == "webnowplaying" || pl == "spotifyplugin" || pl == "gpmdpplugin"))) out.uses_media = true;
        else if (m == "plugin" && pl == "audiolevel") out.uses_audio = true;
        else if (m == "cpu" || m == "physicalmemory" || m == "freediskspace" || m == "uptime" || m == "battery") out.uses_sys = true;
        else if (m == "time") {
            out.uses_time = true;
            std::string fmt = out.subst(sec.get("Format"));
            if (fmt.find("%S") != std::string::npos || fmt.find("%s") != std::string::npos) out.uses_sec = true;
        }
        std::string act = lower_s(sec.get("LeftMouseUpAction"));
        std::string act_dn = lower_s(sec.get("LeftMouseDownAction"));
        std::string act_ov = lower_s(sec.get("MouseOverAction"));
        std::string act_lv = lower_s(sec.get("MouseLeaveAction"));
        std::string act_su = lower_s(sec.get("MouseScrollUpAction"));
        std::string act_sd = lower_s(sec.get("MouseScrollDownAction"));
        if (!act.empty() || !act_dn.empty() || !act_ov.empty() || !act_lv.empty() || !act_su.empty() || !act_sd.empty()) {
            out.has_buttons = true;
        }
        if (m == "plugin" || !m.empty()) {
            std::string dis = trim(out.subst(sec.get("Disabled", "0")));
            if (!dis.empty() && dis != "0") out.disabled_measures[lower_s(sec.name)] = true;
        }
        if (lower_s(sec.name) == "rainmeter") {
            out.on_refresh_action = sec.get("OnRefreshAction");
            out.skin_scroll_up = sec.get("MouseScrollUpAction");
            out.skin_scroll_down = sec.get("MouseScrollDownAction");
            if (!out.skin_scroll_up.empty() || !out.skin_scroll_down.empty()) out.has_buttons = true;
            for (int ci = 1; ci <= 8; ci++) {
                std::string tk = (ci == 1) ? "ContextTitle" : ("ContextTitle" + std::to_string(ci));
                std::string ak = (ci == 1) ? "ContextAction" : ("ContextAction" + std::to_string(ci));
                std::string tv = trim(strip_outer_quotes(out.subst(sec.get(tk.c_str()))));
                std::string av = trim(sec.get(ak.c_str()));
                if (!tv.empty() && !av.empty()) out.context_items.push_back({ tv, av });
            }
        }
        if (lower_s(sec.get("Measure")) == "script") {
            out.uses_sys = true;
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

/* (MVal defined above ParsedSkin) */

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
        if (from.empty()) {
            if (val.empty()) return to;
        } else {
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
    } else if (m == "plugin" || m == "nowplaying") {
        std::string pl = lower_s(sec.get("Plugin"));
        std::string pt = lower_s(sec.get("PlayerType"));
        std::string ty = lower_s(sec.get("Type"));
        if (pl == "audiolevel" && ty == "devicename") {
            v.text = "Default Output Device";
        } else {
            std::string key = !pt.empty() ? pt : ty;
            if (key == "title" || key == "trackname") v.text = sys.media_title;
            else if (key == "artist" || key == "artistname") v.text = sys.media_artist;
            else if (key == "album" || key == "albumname") v.text = sys.media_album;
            else if (key == "state" || key == "status" || key == "playing") {
                char b[16]; snprintf(b, sizeof(b), "%d", sys.media_state);
                v.num = (double)sys.media_state; v.text = b;
            } else if (key == "progress") {
                v.num = sys.media_pct; v.pct = sys.media_pct / 100.0;
            } else if (key == "position") {
                v.num = sys.media_pos_sec; v.text = fmt_mmss(sys.media_pos_sec);
            } else if (key == "duration" || key == "length") {
                v.num = sys.media_dur_sec; v.text = fmt_mmss(sys.media_dur_sec);
            }
        }
    } else if (m == "string") {
        v.text = strip_outer_quotes(skin.subst(sec.get("String")));
    } else if (m == "calc") {
        std::string fm = skin.subst(sec.get("Formula"));
        if (!fm.empty()) v.num = eval_expr(fm, 0.0);
        std::string mn_s = skin.subst(sec.get("MinValue"));
        std::string mx_s = skin.subst(sec.get("MaxValue"));
        double mn_v = mn_s.empty() ? 0.0 : eval_expr(mn_s, 0.0);
        double mx_v = mx_s.empty() ? 100.0 : eval_expr(mx_s, 100.0);
        if (mx_v > mn_v) v.pct = clamp_v((v.num - mn_v) / (mx_v - mn_v), 0.0, 1.0);
        else v.pct = clamp_v(v.num / 100.0, 0.0, 1.0);
    }
    std::string sub = skin.subst(sec.get("Substitute"));
    if (!sub.empty()) v.text = apply_substitute(v.text, sub);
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
    std::string text_case;
    std::string face;
    bool has_shadow = false;
    float shadow_dx = 0.0f, shadow_dy = 0.0f;
    D2D1_COLOR_F shadow_color = { 0, 0, 0, 0.45f };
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
        } else if (lv.rfind("case", 0) == 0 && !arg.empty()) {
            o.text_case = lower_s(arg);
        } else if (lv.rfind("face", 0) == 0 && !arg.empty()) {
            o.face = arg;
        } else if (lv.rfind("shadow", 0) == 0 && bar != std::string::npos) {
            /* Format: Shadow | dx | dy | blur | r,g,b,a */
            std::vector<std::string> parts;
            size_t pos = bar + 1;
            while (pos <= val.size()) {
                size_t nb = val.find('|', pos);
                parts.push_back(trim(nb == std::string::npos ? val.substr(pos) : val.substr(pos, nb - pos)));
                if (nb == std::string::npos) break;
                pos = nb + 1;
            }
            if (parts.size() >= 2) {
                o.has_shadow = true;
                o.shadow_dx = (float)eval_expr(parts[0], 2.0);
                o.shadow_dy = (float)eval_expr(parts[1], 2.0);
                if (parts.size() >= 4) o.shadow_color = parse_rgba(parts[3], o.shadow_color);
            }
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
    std::string txt = strip_outer_quotes(skin.subst(sec.get("Text")));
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
    txt = strip_outer_quotes(skin.subst(sec.get("Prefix"))) + txt + strip_outer_quotes(skin.subst(sec.get("Postfix")));
    std::string scase = lower_s(sec.get("StringCase"));
    InlineOpts ino = parse_inline_opts(sec, skin);
    if (scase.empty() && !ino.text_case.empty()) scase = ino.text_case;
    if (scase == "upper") txt = upper_s(txt);
    else if (scase == "lower") txt = lower_s(txt);
    else if (scase == "proper") txt = proper_case_s(txt);
    /* Decode common Rainmeter Unicode escapes like [\x00B0] -> degree symbol */
    size_t bp = 0;
    while ((bp = txt.find("[\\x00B0]", bp)) != std::string::npos) {
        txt.replace(bp, 8, "\xC2\xB0"); bp += 2;
    }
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
    if (face.empty() && !ino.face.empty()) face = ino.face;
    IDWriteTextFormat *fmt = create_skin_text_format(skin, face, px_sz, bold, italic);
    if (!fmt) return nullptr;

    float box_w = (float)eval_expr(skin.subst(sec.get("W", "0")), 0.0);
    float box_h = (float)eval_expr(skin.subst(sec.get("H", "0")), 0.0);
    float clip_w = (float)eval_expr(skin.subst(sec.get("ClipStringW", "0")), 0.0);
    int clip = atoi(skin.subst(sec.get("ClipString", "0")).c_str());
    float max_w = 2400.0f;
    float max_h = 800.0f;
    if (clip == 2 && (box_w > 4.0f || clip_w > 4.0f)) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        max_w = box_w > 4.0f ? box_w : clip_w;
        if (box_h > 4.0f) max_h = box_h;
    } else if (clip == 1 && (box_w > 4.0f || clip_w > 4.0f)) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        max_w = box_w > 4.0f ? box_w : clip_w;
        DWRITE_TRIMMING tr = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        IDWriteInlineObject *ell = nullptr;
        g_wdw->CreateEllipsisTrimmingSign(fmt, &ell);
        fmt->SetTrimming(&tr, ell);
        if (ell) ell->Release();
    } else {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    std::wstring wt = u8w(txt);
    IDWriteTextLayout *layout = nullptr;
    if (SUCCEEDED(g_wdw->CreateTextLayout(wt.c_str(), (UINT32)wt.size(), fmt, max_w, max_h, &layout)) && layout) {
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

/* (MeterRect defined above ParsedSkin) */

static std::string subst_measures(std::string s, const std::map<std::string, MVal> &vals,
                                  const std::map<std::string, MeterRect> *rects = nullptr) {
    size_t p = 0;
    while ((p = s.find('[', p)) != std::string::npos) {
        size_t q = s.find(']', p + 1);
        if (q == std::string::npos) break;
        std::string key = lower_s(trim(s.substr(p + 1, q - p - 1)));
        size_t col = key.find(':');
        if (col != std::string::npos) {
            std::string mname = trim(key.substr(0, col));
            std::string prop = trim(key.substr(col + 1));
            if (prop == "%") {
                auto vit = vals.find(mname);
                if (vit != vals.end()) {
                    char b[48]; snprintf(b, sizeof(b), "%.4f", vit->second.pct * 100.0);
                    s.replace(p, q - p + 1, b);
                    p += strlen(b);
                    continue;
                }
            } else if (rects) {
                auto rit = rects->find(mname);
                if (rit != rects->end()) {
                    float rv = 0.0f;
                    if (prop == "x") rv = rit->second.x;
                    else if (prop == "y") rv = rit->second.y;
                    else if (prop == "w") rv = rit->second.w;
                    else if (prop == "h") rv = rit->second.h;
                    else if (prop == "xw") rv = rit->second.x + rit->second.w;
                    else if (prop == "yh") rv = rit->second.y + rit->second.h;
                    char b[48]; snprintf(b, sizeof(b), "%.2f", rv);
                    s.replace(p, q - p + 1, b);
                    p += strlen(b);
                    continue;
                }
            }
        }
        auto it = vals.find(key);
        if (it != vals.end()) {
            std::string rep;
            if (!it->second.text.empty()) {
                rep = it->second.text;
            } else {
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

static bool meter_is_hidden(const IniSection &sec, const ParsedSkin &skin,
                            const std::map<std::string, MVal> &vals) {
    std::string raw = trim(subst_measures(skin.subst(sec.get("Hidden", "0")), vals));
    if (raw.empty()) return false;
    return eval_expr(raw, 0.0) != 0.0;
}

static float resolve_xy(const std::string &raw, float prev_v, float prev_sz,
                        const ParsedSkin &skin, const std::map<std::string, MVal> &vals,
                        const std::map<std::string, MeterRect> *rects = nullptr) {
    std::string s = trim(subst_measures(skin.subst(raw), vals, rects));
    if (s.empty()) return 0.0f;
    /* Exact Rainmeter semantics:
     *   lowercase 'r' -> relative to previous meter TOP-LEFT (prev_v)
     *   UPPERCASE 'R' -> relative to previous meter RIGHT/BOTTOM edge (prev_v + prev_sz) */
    char back = s.back();
    if (back == 'r' || back == 'R') {
        float base = (back == 'R') ? (prev_v + prev_sz) : prev_v;
        std::string expr = trim(s.substr(0, s.size() - 1));
        return base + (expr.empty() ? 0.0f : (float)eval_expr(expr, 0.0));
    }
    return (float)eval_expr(s, 0.0);
}

static D2D1_COLOR_F parse_color_expanded(const std::string &raw, D2D1_COLOR_F fb) {
    /* Supports "255,255,255", "255,255,255,30", and "255,255,255,50" */
    return parse_rgba(trim(raw), fb);
}

static ID2D1LinearGradientBrush *create_shape_linear_grad(ID2D1RenderTarget *rt,
                                                          const std::string &spec,
                                                          const D2D1_RECT_F &rect,
                                                          float opacity) {
    if (!rt || spec.empty()) return nullptr;
    /* Format: "angle | r,g,b,a ; stop | r,g,b,a ; stop ..." */
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos < spec.size()) {
        size_t bar = spec.find('|', pos);
        parts.push_back(trim(bar == std::string::npos ? spec.substr(pos) : spec.substr(pos, bar - pos)));
        if (bar == std::string::npos) break;
        pos = bar + 1;
    }
    if (parts.size() < 3) return nullptr;
    float angle_deg = (float)eval_expr(parts[0], 90.0);
    std::vector<D2D1_GRADIENT_STOP> stops;
    for (size_t i = 1; i < parts.size(); i++) {
        size_t semi = parts[i].find(';');
        if (semi == std::string::npos) continue;
        D2D1_COLOR_F c = parse_rgba(trim(parts[i].substr(0, semi)), D2D1::ColorF(0.2f, 0.25f, 0.3f, 1.0f));
        c.a *= opacity;
        float st = clamp_v((float)eval_expr(trim(parts[i].substr(semi + 1)), 0.0), 0.0f, 1.0f);
        stops.push_back(D2D1::GradientStop(st, c));
    }
    if (stops.size() < 2) return nullptr;
    ID2D1GradientStopCollection *col = nullptr;
    if (FAILED(rt->CreateGradientStopCollection(stops.data(), (UINT32)stops.size(), &col)) || !col) return nullptr;
    float cx = (rect.left + rect.right) * 0.5f, cy = (rect.top + rect.bottom) * 0.5f;
    float hw = (rect.right - rect.left) * 0.5f, hh = (rect.bottom - rect.top) * 0.5f;
    float rad = angle_deg * 3.14159265f / 180.0f;
    float dx = cosf(rad), dy = sinf(rad);
    float len = fabsf(dx) * hw + fabsf(dy) * hh;
    ID2D1LinearGradientBrush *lg = nullptr;
    rt->CreateLinearGradientBrush(
        D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx - dx * len, cy - dy * len),
                                            D2D1::Point2F(cx + dx * len, cy + dy * len)),
        col, &lg);
    col->Release();
    return lg;
}

static void draw_single_shape(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *br,
                              float off_x, float off_y, const std::string &sh_raw,
                              const IniSection *sec,
                              const ParsedSkin &skin, const std::map<std::string, MVal> &vals,
                              float opacity, bool draw, float &min_x, float &min_y, float &max_x, float &max_y, bool &any) {
    std::string sh = subst_measures(skin.subst(sh_raw), vals);
    std::string lsh = lower_s(sh);
    /* Rainmeter default shape fill is opaque white (255,255,255,255), NOT dark gray! */
    D2D1_COLOR_F fc = D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f);
    bool has_fill = true;
    std::string grad_spec;
    size_t gp = lsh.find("fill lineargradient ");
    if (gp != std::string::npos && sec) {
        std::string gname = trim(sh.substr(gp + 20));
        size_t bar = gname.find('|'); if (bar != std::string::npos) gname = trim(gname.substr(0, bar));
        grad_spec = skin.subst(sec->get(gname.c_str()));
    }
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
                D2D1_RECT_F rcf = D2D1::RectF(rx, ry, rx + rw, ry + rh);
                D2D1_ROUNDED_RECT rc = D2D1::RoundedRect(rcf, rr, rr);
                if (!grad_spec.empty()) {
                    ID2D1LinearGradientBrush *lg = create_shape_linear_grad(rt, grad_spec, rcf, opacity);
                    if (lg) { rt->FillRoundedRectangle(rc, lg); lg->Release(); }
                    else if (has_fill && fc.a > 0.004f) { br->SetColor(fc); rt->FillRoundedRectangle(rc, br); }
                } else if (has_fill && fc.a > 0.004f) { br->SetColor(fc); rt->FillRoundedRectangle(rc, br); }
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
    std::map<std::string, MeterRect> rects;
    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
    float prev_x = 0.0f, prev_y = 0.0f, prev_w = 0.0f, prev_h = 0.0f;
    bool any = false, is_card = false;
    int audio_bar_idx = 0;
    int shadow_bar_idx = 0;
    float bar_w_var = (float)eval_expr(skin.subst(skin.vars.count("barwidth") ? skin.vars["barwidth"] : "0"), 0.0);
    float bar_h_var = (float)eval_expr(skin.subst(skin.vars.count("barheight") ? skin.vars["barheight"] : "0"), 0.0);
    float bar_gap_var = (float)eval_expr(skin.subst(skin.vars.count("bargap") ? skin.vars["bargap"] : "0"), 0.0);
    int bar_cnt_i = clamp_v((int)eval_expr(skin.subst(skin.vars.count("barcount") ? skin.vars["barcount"] : "63"), 63.0), 1, 100);
    float scale_vis = (float)eval_expr(skin.subst(skin.vars.count("scalevisualizer") ? skin.vars["scalevisualizer"] : "1"), 1.0);
    if (scale_vis <= 0.05f) scale_vis = 1.0f;
    bool drop_shadow = skin.vars.count("enabledropshadow") && eval_expr(skin.subst(skin.vars["enabledropshadow"]), 0.0) > 0.5;
    if (skin.uses_audio && bar_w_var > 0.5f && bar_h_var > 0.5f) {
        float dyn_sw = (bar_w_var + bar_gap_var) * (float)bar_cnt_i * scale_vis - bar_gap_var * scale_vis;
        if (dyn_sw > 10.0f) {
            char swb[32]; snprintf(swb, sizeof(swb), "%.1f", dyn_sw);
            skin.vars["skinwidth"] = swb;
        }
    }

    for (const auto &sec : skin.sections) {
        std::string meter = lower_s(sec.get("Meter"));
        if (meter.empty()) continue;
        bool hidden = meter_is_hidden(sec, skin, vals);
        std::string sec_l = lower_s(sec.name);
        float x = resolve_xy(sec.get("X", "0"), prev_x, prev_w, skin, vals, &rects);
        float y = resolve_xy(sec.get("Y", "0"), prev_y, prev_h, skin, vals, &rects);
        float w = (float)eval_expr(subst_measures(skin.subst(sec.get("W", "0")), vals, &rects), 0.0);
        float h = (float)eval_expr(subst_measures(skin.subst(sec.get("H", "0")), vals, &rects), 0.0);
        if (hidden) {
            /* Hidden meters still anchor subsequent relative X=r/R, Y=r/R meters in Rainmeter! */
            prev_x = x; prev_y = y; prev_w = w; prev_h = h;
            rects[sec_l] = { x, y, w, h };
            continue;
        }
        if (meter == "bar" && w <= 0.5f && h <= 0.5f && bar_w_var > 0.5f && bar_h_var > 0.5f) {
            bool is_shadow = (sec_l.find("shadow") != std::string::npos);
            int idx_now = is_shadow ? shadow_bar_idx : audio_bar_idx;
            if (idx_now >= bar_cnt_i) continue;
            if (is_shadow && !drop_shadow) continue;
            w = bar_w_var * scale_vis;
            h = bar_h_var * scale_vis;
            x = (float)idx_now * (w + bar_gap_var * scale_vis) + (is_shadow ? 4.0f * scale_vis : 0.0f);
            y = is_shadow ? 4.0f * scale_vis : 0.0f;
            if (is_shadow) shadow_bar_idx++;
            else audio_bar_idx++;
        } else if (sec_l == "meterprogressbar") {
            float dyn_sw = (bar_w_var + bar_gap_var) * (float)bar_cnt_i * scale_vis - bar_gap_var * scale_vis;
            x = 0.0f;
            y = bar_h_var * scale_vis + 8.0f * scale_vis;
            w = std::max(w, dyn_sw + 4.0f * scale_vis);
            h = std::max(4.0f, 8.0f * scale_vis);
        }
        float rw = w, rh = h, rx = x, ry = y;
        if (meter == "shape") {
            float smin_x = 1e9f, smin_y = 1e9f, smax_x = -1e9f, smax_y = -1e9f; bool sany = false;
            for (const auto &kv : sec.kv) {
                if (kv.first == "shape" || (kv.first.rfind("shape", 0) == 0 && kv.first.size() > 5 && isdigit((unsigned char)kv.first[5]))) {
                    float t0=1e9f, t1=1e9f, t2=-1e9f, t3=-1e9f; bool ta=false;
                    draw_single_shape(nullptr, nullptr, x, y, kv.second, &sec, skin, vals, 1.0f, false, t0, t1, t2, t3, ta);
                    if (ta) {
                        smin_x = std::min(smin_x, t0); smin_y = std::min(smin_y, t1);
                        smax_x = std::max(smax_x, t2); smax_y = std::max(smax_y, t3);
                        sany = true;
                        if (kv.first == "shape" && x == 0 && y == 0 && (t2 - t0) >= 180 && (t3 - t1) >= 70)
                            is_card = true;
                    }
                }
            }
            if (sany) {
                rx = smin_x; ry = smin_y; rw = smax_x - smin_x; rh = smax_y - smin_y;
                min_x = std::min(min_x, smin_x); min_y = std::min(min_y, smin_y);
                max_x = std::max(max_x, smax_x); max_y = std::max(max_y, smax_y);
                any = true;
            }
        } else if (meter == "image") {
            {
                std::string ov = sec.get("MouseOverAction"), lv = sec.get("MouseLeaveAction");
                if ((!ov.empty() || !lv.empty()) && w > 0.5f && h > 0.5f) {
                    HoverZone hz;
                    hz.x = x - skin.origin_x;
                    hz.y = y - skin.origin_y;
                    hz.w = w; hz.h = h;
                    hz.id = sec_l;
                    hz.over_action = ov;
                    hz.leave_action = lv;
                    skin.hover_zones.push_back(hz);
                }
            }
            std::string ip = resolve_image_path(sec, skin, vals);
            float nw = 0, nh = 0;
            if (!ip.empty() && get_image_natural_size(ip, nw, nh)) {
                if (w > 0 && h <= 0) h = w * (nh / nw);
                else if (h > 0 && w <= 0) w = h * (nw / nh);
                else if (w <= 0 && h <= 0) { w = nw; h = nh; }
            }
            rw = w; rh = h;
            if (w > 0 || h > 0) {
                min_x = std::min(min_x, x); min_y = std::min(min_y, y);
                max_x = std::max(max_x, x + w); max_y = std::max(max_y, y + h);
                any = true;
            }
        } else if (meter == "string") {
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
                rx = dx; ry = dy; rw = (w > 4.0f) ? w : tw; rh = (h > 4.0f) ? h : th;
                min_x = std::min(min_x, dx); min_y = std::min(min_y, dy);
                max_x = std::max(max_x, dx + tw); max_y = std::max(max_y, dy + th);
                any = true;
            }
        } else {
            rw = w; rh = h;
            if (w > 0 || h > 0) {
                min_x = std::min(min_x, x); min_y = std::min(min_y, y);
                max_x = std::max(max_x, x + w); max_y = std::max(max_y, y + h);
                any = true;
            }
        }
        /* Rainmeter EXACT relative-anchor semantics:
         * r/R reference the previous meter's DECLARED anchor (x, y) BEFORE StringAlign shift!
         * That keeps center-aligned stacks (like Mond Clock FRIDAY / Date / - Time -) dead-center! */
        prev_x = x; prev_y = y; prev_w = rw; prev_h = rh;
        rects[sec_l] = { rx, ry, rw, rh };
    }
    if (any) {
        if (is_card) {
            skin.origin_x = 0.0f;
            skin.origin_y = 0.0f;
            skin.w = clamp_v(max_x, 100.0f, 1920.0f);
            skin.h = clamp_v(max_y, 40.0f, 1080.0f);
        } else {
            skin.origin_x = min_x - 10.0f;
            skin.origin_y = min_y - 6.0f;
            skin.w = clamp_v((max_x - min_x) + 28.0f, 100.0f, 1920.0f);
            skin.h = clamp_v((max_y - min_y) + 14.0f, 40.0f, 1080.0f);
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

/* ---------------- Real-time WASAPI Loopback Audio FFT (0% CPU when unused!) ---------------- */
static volatile LONG g_wasapi_running = 0;
static volatile LONG g_wasapi_stop = 0;
static HANDLE g_wasapi_thread = nullptr;
static float g_wasapi_bands[64] = { 0 };
static float g_wasapi_rms = 0.0f;
static bool g_audio_preview_mode = false;

static void fft_radix2(float *re, float *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
    }
    for (int len = 2; len <= n; len <<= 1) {
        float ang = -6.28318530718f / (float)len;
        float wlen_r = cosf(ang), wlen_i = sinf(ang);
        for (int i = 0; i < n; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (int j = 0; j < len / 2; j++) {
                float ur = re[i + j], ui = im[i + j];
                float vr = re[i + j + len / 2] * wr - im[i + j + len / 2] * wi;
                float vi = re[i + j + len / 2] * wi + im[i + j + len / 2] * wr;
                re[i + j] = ur + vr; im[i + j] = ui + vi;
                re[i + j + len / 2] = ur - vr; im[i + j + len / 2] = ui - vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
}

static DWORD WINAPI wasapi_loopback_thread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const int FFT_N = 1024;
    std::vector<float> ring(FFT_N, 0.0f);
    std::vector<float> re(FFT_N, 0.0f), im(FFT_N, 0.0f), hann(FFT_N, 0.0f);
    for (int i = 0; i < FFT_N; i++) hann[i] = 0.5f * (1.0f - cosf(6.28318530718f * (float)i / (float)(FFT_N - 1)));
    int ring_pos = 0;

    IMMDeviceEnumerator *en = nullptr;
    IMMDevice *dev = nullptr;
    IAudioClient *ac = nullptr;
    IAudioCaptureClient *cap = nullptr;
    WAVEFORMATEX *fmt = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) && en &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&ac)) && ac &&
        SUCCEEDED(ac->GetMixFormat(&fmt)) && fmt &&
        SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 500000, 0, fmt, nullptr)) &&
        SUCCEEDED(ac->GetService(IID_PPV_ARGS(&cap))) && cap &&
        SUCCEEDED(ac->Start())) {
        bool is_float = false;
        if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) is_float = true;
        else if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
            const WAVEFORMATEXTENSIBLE *ex = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(fmt);
            static const GUID kSubFloat = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
            is_float = (memcmp(&ex->SubFormat, &kSubFloat, sizeof(GUID)) == 0);
        }
        int ch = std::max(1, (int)fmt->nChannels);
        int sr = std::max(8000, (int)fmt->nSamplesPerSec);
        int bps = std::max(1, (int)fmt->wBitsPerSample / 8);

        while (!g_wasapi_stop) {
            UINT32 pkt = 0;
            if (FAILED(cap->GetNextPacketSize(&pkt))) break;
            bool got = false;
            while (pkt > 0 && !g_wasapi_stop) {
                BYTE *data = nullptr; UINT32 frames = 0; DWORD flg = 0;
                if (FAILED(cap->GetBuffer(&data, &frames, &flg, nullptr, nullptr))) break;
                got = true;
                for (UINT32 f = 0; f < frames; f++) {
                    float mono = 0.0f;
                    if (!(flg & AUDCLNT_BUFFERFLAGS_SILENT) && data) {
                        for (int c = 0; c < ch; c++) {
                            const BYTE *sp = data + ((size_t)f * ch + c) * bps;
                            if (is_float && bps == 4) mono += *reinterpret_cast<const float *>(sp);
                            else if (bps == 2) mono += (float)(*reinterpret_cast<const int16_t *>(sp)) / 32768.0f;
                        }
                        mono /= (float)ch;
                    }
                    ring[ring_pos] = mono;
                    ring_pos = (ring_pos + 1) & (FFT_N - 1);
                }
                cap->ReleaseBuffer(frames);
                if (FAILED(cap->GetNextPacketSize(&pkt))) break;
            }
            if (!got) {
                for (int b = 0; b < 64; b++) g_wasapi_bands[b] *= 0.86f;
                g_wasapi_rms *= 0.85f;
                Sleep(16);
                continue;
            }
            float sum_sq = 0.0f;
            for (int i = 0; i < FFT_N; i++) {
                float s = ring[(ring_pos + i) & (FFT_N - 1)];
                sum_sq += s * s;
                re[i] = s * hann[i];
                im[i] = 0.0f;
            }
            g_wasapi_rms = sqrtf(sum_sq / (float)FFT_N);
            fft_radix2(re.data(), im.data(), FFT_N);
            float fmin = 35.0f, fmax = std::min(16000.0f, (float)sr * 0.45f);
            float log_ratio = logf(fmax / fmin);
            for (int b = 0; b < 64; b++) {
                float f0 = fmin * expf(log_ratio * ((float)b / 64.0f));
                float f1 = fmin * expf(log_ratio * ((float)(b + 1) / 64.0f));
                int k0 = clamp_v((int)floorf(f0 * FFT_N / (float)sr), 1, FFT_N / 2 - 1);
                int k1 = clamp_v((int)ceilf(f1 * FFT_N / (float)sr), k0, FFT_N / 2 - 1);
                float mag = 0.0f;
                for (int k = k0; k <= k1; k++) {
                    float m = sqrtf(re[k] * re[k] + im[k] * im[k]);
                    if (m > mag) mag = m;
                }
                /* Per-band dB scale tuned to match Monstercat Visualizer sensitivity=35 */
                float norm = (mag / (float)(FFT_N * 0.12f));
                float boost = 0.65f + ((float)b / 64.0f) * 1.6f;
                float val = clamp_v(log10f(1.0f + norm * boost * 14.0f) * 0.92f, 0.0f, 1.0f);
                /* Fast attack, silky decay */
                if (val > g_wasapi_bands[b]) g_wasapi_bands[b] = g_wasapi_bands[b] * 0.25f + val * 0.75f;
                else g_wasapi_bands[b] = g_wasapi_bands[b] * 0.78f + val * 0.22f;
            }
            Sleep(16);
        }
        ac->Stop();
    }
    if (fmt) CoTaskMemFree(fmt);
    SafeRel(&cap); SafeRel(&ac); SafeRel(&dev); SafeRel(&en);
    InterlockedExchange(&g_wasapi_running, 0);
    CoUninitialize();
    return 0;
}

static void sync_wasapi_loopback(bool need_audio) {
    if (need_audio && !g_wasapi_thread) {
        InterlockedExchange(&g_wasapi_stop, 0);
        InterlockedExchange(&g_wasapi_running, 1);
        g_wasapi_thread = CreateThread(nullptr, 0, wasapi_loopback_thread, nullptr, 0, nullptr);
    } else if (!need_audio && g_wasapi_thread) {
        InterlockedExchange(&g_wasapi_stop, 1);
        WaitForSingleObject(g_wasapi_thread, 800);
        CloseHandle(g_wasapi_thread);
        g_wasapi_thread = nullptr;
        memset(g_wasapi_bands, 0, sizeof(g_wasapi_bands));
        g_wasapi_rms = 0.0f;
    }
}

static void render_skin_d2d(ID2D1RenderTarget *rt, ID2D1SolidColorBrush *br,
                            ParsedSkin &skin, const SysMetrics &sys, float opacity) {
    if (!skin.bounds_computed) compute_tight_bounds(skin, sys);
    skin.click_zones.clear();
    skin.hover_zones.clear();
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

    std::map<std::string, MeterRect> rects;
    float prev_x = 0.0f, prev_y = 0.0f, prev_w = 0.0f, prev_h = 0.0f;
    int audio_bar_idx = 0;
    int shadow_bar_idx = 0;
    float bar_w_var = (float)eval_expr(skin.subst(skin.vars.count("barwidth") ? skin.vars["barwidth"] : "0"), 0.0);
    float bar_h_var = (float)eval_expr(skin.subst(skin.vars.count("barheight") ? skin.vars["barheight"] : "0"), 0.0);
    float bar_gap_var = (float)eval_expr(skin.subst(skin.vars.count("bargap") ? skin.vars["bargap"] : "0"), 0.0);
    int bar_cnt_i = clamp_v((int)eval_expr(skin.subst(skin.vars.count("barcount") ? skin.vars["barcount"] : "63"), 63.0), 1, 100);
    float bar_cnt_var = (float)bar_cnt_i;
    float scale_vis = (float)eval_expr(skin.subst(skin.vars.count("scalevisualizer") ? skin.vars["scalevisualizer"] : "1"), 1.0);
    if (scale_vis <= 0.05f) scale_vis = 1.0f;
    bool invert_vis = skin.vars.count("invertvisualizer") && eval_expr(skin.subst(skin.vars["invertvisualizer"]), 0.0) > 0.5;
    bool drop_shadow = skin.vars.count("enabledropshadow") && eval_expr(skin.subst(skin.vars["enabledropshadow"]), 0.0) > 0.5;
    float sens_var = (float)eval_expr(skin.subst(skin.vars.count("sensitivity") ? skin.vars["sensitivity"] : "35"), 35.0);
    float mult_var = (float)eval_expr(skin.subst(skin.vars.count("multiplier") ? skin.vars["multiplier"] : "40"), 40.0);
    float vis_gain = clamp_v((sens_var / 35.0f) * (mult_var / 40.0f), 0.15f, 3.0f);
    float vis_angle = skin.vars.count("angle") ? (float)eval_expr(skin.subst(skin.vars["angle"]), 0.0) : 0.0f;
    if (skin.uses_audio && bar_w_var > 0.5f && bar_h_var > 0.5f) {
        float dyn_sw = (bar_w_var + bar_gap_var) * (float)bar_cnt_i * scale_vis - bar_gap_var * scale_vis;
        if (dyn_sw > 10.0f) {
            char swb[32]; snprintf(swb, sizeof(swb), "%.1f", dyn_sw);
            skin.vars["skinwidth"] = swb;
        }
        if (fabsf(vis_angle) > 0.5f) {
            float cx = dyn_sw * 0.5f, cy = (bar_h_var * scale_vis) * 0.5f;
            rt->SetTransform(D2D1::Matrix3x2F::Rotation(vis_angle, D2D1::Point2F(cx, cy)) *
                             D2D1::Matrix3x2F::Translation(-skin.origin_x, -skin.origin_y) * saved_xf);
        }
    }

    for (const auto &sec : skin.sections) {
        std::string meter = lower_s(sec.get("Meter"));
        if (meter.empty()) continue;
        bool hidden = meter_is_hidden(sec, skin, vals);
        std::string sec_l = lower_s(sec.name);
        float x = resolve_xy(sec.get("X", "0"), prev_x, prev_w, skin, vals, &rects);
        float y = resolve_xy(sec.get("Y", "0"), prev_y, prev_h, skin, vals, &rects);
        float w = (float)eval_expr(subst_measures(skin.subst(sec.get("W", "0")), vals, &rects), 0.0);
        float h = (float)eval_expr(subst_measures(skin.subst(sec.get("H", "0")), vals, &rects), 0.0);
        if (hidden) {
            prev_x = x; prev_y = y; prev_w = w; prev_h = h;
            rects[sec_l] = { x, y, w, h };
            continue;
        }
        float rx = x, ry = y, rw = w, rh = h;
        std::string mname = lower_s(sec.get("MeasureName"));
        MVal mv;
        if (!mname.empty() && vals.count(mname)) mv = vals[mname];
        bool is_auto_audio_bar = false;
        if (meter == "bar" && w <= 0.5f && h <= 0.5f && bar_w_var > 0.5f && bar_h_var > 0.5f) {
            bool is_shadow = (sec_l.find("shadow") != std::string::npos);
            int idx_now = is_shadow ? shadow_bar_idx : audio_bar_idx;
            if (idx_now >= bar_cnt_i) continue;
            if (is_shadow && !drop_shadow) continue;
            w = bar_w_var * scale_vis;
            h = bar_h_var * scale_vis;
            x = (float)idx_now * (w + bar_gap_var * scale_vis) + (is_shadow ? 4.0f * scale_vis : 0.0f);
            y = is_shadow ? 4.0f * scale_vis : 0.0f;
            rx = x; ry = y; rw = w; rh = h;
            is_auto_audio_bar = true;
            int raw_bi = invert_vis ? (bar_cnt_i - 1 - idx_now) : idx_now;
            if (!g_audio_preview_mode) {
                int bi = clamp_v(bar_cnt_i > 1 ? (raw_bi * 63) / (bar_cnt_i - 1) : 0, 0, 63);
                float min_b = (float)eval_expr(skin.subst(skin.vars.count("minbarvalue") ? skin.vars["minbarvalue"] : "0.015"), 0.015);
                mv.pct = clamp_v((double)(g_wasapi_bands[bi] * vis_gain), (double)min_b, 1.0);
            } else {
                float t = (bar_cnt_var > 1.0f) ? ((float)raw_bi / (bar_cnt_var - 1.0f)) : 0.5f;
                mv.pct = clamp_v((0.18 + 0.68 * sinf(t * 3.14159f) * (0.55f + 0.45f * sinf(t * 17.0f + 0.6f) * sinf(t * 17.0f + 0.6f))) * vis_gain, 0.06, 0.98);
            }
            if (is_shadow) shadow_bar_idx++;
            else audio_bar_idx++;
        } else if (sec_l == "meterprogressbar") {
            /* Keep progress bar cleanly below visualizer bars even when BarHeight or ScaleVisualizer changes! */
            float dyn_sw = (bar_w_var + bar_gap_var) * (float)bar_cnt_i * scale_vis - bar_gap_var * scale_vis;
            x = 0.0f;
            y = bar_h_var * scale_vis + 8.0f * scale_vis;
            w = std::max(w, dyn_sw + 4.0f * scale_vis);
            h = std::max(4.0f, 8.0f * scale_vis);
            rx = x; ry = y; rw = w; rh = h;
            if (g_audio_preview_mode && mv.pct <= 0.001) mv.pct = 0.42;
        }

        if (meter == "shape") {
            /* Render Shape, Shape2, Shape3, Shape4... in numeric order! */
            std::vector<std::pair<int, std::string>> shapes;
            for (const auto &kv : sec.kv) {
                if (kv.first == "shape") shapes.push_back({ 1, kv.second });
                else if (kv.first.rfind("shape", 0) == 0 && kv.first.size() > 5 && isdigit((unsigned char)kv.first[5]))
                    shapes.push_back({ atoi(kv.first.c_str() + 5), kv.second });
            }
            std::sort(shapes.begin(), shapes.end(), [](const std::pair<int, std::string> &a, const std::pair<int, std::string> &b){ return a.first < b.first; });
            float smin_x=1e9f, smin_y=1e9f, smax_x=-1e9f, smax_y=-1e9f; bool sany=false;
            for (const auto &sp : shapes) {
                float d0=1e9f, d1=1e9f, d2=-1e9f, d3=-1e9f; bool da=false;
                draw_single_shape(rt, br, x, y, sp.second, &sec, skin, vals, opacity, true, d0, d1, d2, d3, da);
                if (da) { smin_x = std::min(smin_x, d0); smin_y = std::min(smin_y, d1); smax_x = std::max(smax_x, d2); smax_y = std::max(smax_y, d3); sany = true; }
            }
            if (sany) { rx = smin_x; ry = smin_y; rw = smax_x - smin_x; rh = smax_y - smin_y; }
            std::string raw_dn = sec.get("LeftMouseDownAction");
            std::string raw_up = sec.get("LeftMouseUpAction");
            std::string raw_dr = sec.get("LeftMouseDragAction");
            std::string raw_su = sec.get("MouseScrollUpAction");
            std::string raw_sd = sec.get("MouseScrollDownAction");
            std::string raw_act = !raw_up.empty() ? raw_up : raw_dn;
            int sact = parse_media_click_action(raw_act);
            if ((!raw_act.empty() || !raw_dr.empty() || !raw_su.empty() || !raw_sd.empty()) && sany && smax_x > smin_x) {
                ClickZone cz;
                cz.meter_name = sec_l;
                if (sact == 6 || (smax_y - smin_y) < 18.0f) {
                    /* Generous 24px-tall seekbar / slider hitbox! */
                    float cy = (smin_y + smax_y) * 0.5f;
                    float hh = std::max(12.0f, (smax_y - smin_y) * 0.5f + 6.0f);
                    cz.x = smin_x - skin.origin_x;
                    cz.y = (cy - hh) - skin.origin_y;
                    cz.w = (smax_x - smin_x);
                    cz.h = hh * 2.0f;
                    cz.action = (sact == 6) ? 6 : 7;
                } else {
                    cz.x = smin_x - skin.origin_x;
                    cz.y = smin_y - skin.origin_y;
                    cz.w = smax_x - smin_x;
                    cz.h = smax_y - smin_y;
                    cz.action = (sact > 0) ? sact : 7;
                }
                cz.raw_action = raw_act;
                cz.down_action = raw_dn;
                cz.up_action = raw_up;
                cz.drag_action = raw_dr;
                cz.scroll_up = raw_su;
                cz.scroll_down = raw_sd;
                skin.click_zones.push_back(cz);
            }
            {
                std::string ov = sec.get("MouseOverAction"), lv = sec.get("MouseLeaveAction");
                if ((!ov.empty() || !lv.empty()) && sany && smax_x > smin_x) {
                    float cy = (smin_y + smax_y) * 0.5f;
                    float hh = std::max(12.0f, (smax_y - smin_y) * 0.5f + 6.0f);
                    HoverZone hz;
                    hz.x = smin_x - skin.origin_x;
                    hz.y = ((smax_y - smin_y) < 18.0f ? (cy - hh) : smin_y) - skin.origin_y;
                    hz.w = smax_x - smin_x;
                    hz.h = (smax_y - smin_y) < 18.0f ? hh * 2.0f : (smax_y - smin_y);
                    hz.id = sec_l;
                    hz.over_action = ov;
                    hz.leave_action = lv;
                    skin.hover_zones.push_back(hz);
                }
            }
        } else if (meter == "bar") {
            std::string ori = lower_s(sec.get("BarOrientation"));
            bool vertical = (ori == "vertical") || is_auto_audio_bar;
            D2D1_COLOR_F bg = parse_rgba(skin.subst(sec.get("SolidColor")), is_auto_audio_bar ? D2D1::ColorF(0, 0, 0, 0) : D2D1::ColorF(1, 1, 1, 0.14f));
            D2D1_COLOR_F fg = parse_rgba(skin.subst(sec.get("BarColor")), D2D1::ColorF(0.48f, 0.72f, 1.0f, 0.94f));
            float rad = (float)atof(skin.subst(sec.get("CornerRadius", vertical ? "0" : "3")).c_str());
            bg.a *= opacity; fg.a *= opacity;
            if (bg.a > 0.004f && w > 0.5f && h > 0.5f) {
                br->SetColor(bg);
                rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), rad, rad), br);
            }
            if (vertical) {
                float fh = std::max(0.0f, std::min(h, h * (float)mv.pct));
                if (fh > 0.5f && w > 0.5f) {
                    br->SetColor(fg);
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y + h - fh, x + w, y + h), rad, rad), br);
                }
            } else {
                float fw = std::max(0.0f, std::min(w, w * (float)mv.pct));
                if (fw > 0.5f && h > 0.5f) {
                    br->SetColor(fg);
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + fw, y + h), rad, rad), br);
                }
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
            std::string raw_img_act = !sec.get("LeftMouseUpAction").empty()
                                    ? sec.get("LeftMouseUpAction") : sec.get("LeftMouseDownAction");
            std::string scs = skin.subst(sec.get("SolidColor"));
            if (!scs.empty() && w > 0.5f && h > 0.5f) {
                D2D1_COLOR_F sc = parse_rgba(scs, D2D1::ColorF(0, 0, 0, 0));
                if (sc.a > 0.004f) {
                    sc.a *= opacity;
                    br->SetColor(sc);
                    rt->FillRectangle(D2D1::RectF(x, y, x + w, y + h), br);
                }
                if (!raw_img_act.empty() && sec.get("ImageName").empty()) {
                    int cact = parse_media_click_action(raw_img_act);
                    ClickZone cz;
                    cz.meter_name = sec_l;
                    cz.x = x - skin.origin_x;
                    cz.y = y - skin.origin_y;
                    cz.w = w; cz.h = h;
                    cz.action = (cact > 0) ? cact : 7;
                    cz.raw_action = raw_img_act;
                    cz.down_action = sec.get("LeftMouseDownAction");
                    cz.up_action = sec.get("LeftMouseUpAction");
                    skin.click_zones.push_back(cz);
                }
            }
            {
                std::string ov = sec.get("MouseOverAction"), lv = sec.get("MouseLeaveAction");
                if ((!ov.empty() || !lv.empty()) && w > 0.5f && h > 0.5f) {
                    HoverZone hz;
                    hz.x = x - skin.origin_x;
                    hz.y = y - skin.origin_y;
                    hz.w = w; hz.h = h;
                    hz.id = sec_l;
                    hz.over_action = ov;
                    hz.leave_action = lv;
                    skin.hover_zones.push_back(hz);
                }
            }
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
                            rw = dw; rh = dh;
                            std::string raw_ia = !sec.get("LeftMouseUpAction").empty()
                                               ? sec.get("LeftMouseUpAction") : sec.get("LeftMouseDownAction");
                            int cact = parse_media_click_action(raw_ia);
                            if (!raw_ia.empty()) {
                                /* Generous +12px padding around buttons so clicking & hover cursor feel instant! */
                                ClickZone cz;
                                cz.meter_name = sec_l;
                                cz.x = x - skin.origin_x - 12.0f;
                                cz.y = y - skin.origin_y - 12.0f;
                                cz.w = dw + 24.0f;
                                cz.h = dh + 24.0f;
                                cz.action = (cact > 0) ? cact : 7;
                                cz.raw_action = raw_ia;
                                cz.down_action = sec.get("LeftMouseDownAction");
                                cz.up_action = sec.get("LeftMouseUpAction");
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

            float pad_l = 0, pad_t = 0, pad_r = 0, pad_b = 0;
            {
                std::string pd = skin.subst(sec.get("Padding"));
                if (!pd.empty()) sscanf(pd.c_str(), "%f,%f,%f,%f", &pad_l, &pad_t, &pad_r, &pad_b);
            }
            float bx = dx, by = dy, bw_s = tw + pad_l + pad_r, bh_s = th + pad_t + pad_b;
            std::string scs = skin.subst(sec.get("SolidColor"));
            if (!scs.empty()) {
                D2D1_COLOR_F sc = parse_rgba(scs, D2D1::ColorF(0, 0, 0, 0));
                if (sc.a > 0.01f) {
                    sc.a *= opacity;
                    float cr = (float)atof(skin.subst(sec.get("CornerRadius", "0")).c_str());
                    br->SetColor(sc);
                    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, by, bx + bw_s, by + bh_s), cr, cr), br);
                }
            }
            std::string seff = lower_s(skin.subst(sec.get("StringEffect")));
            if (seff == "border") {
                D2D1_COLOR_F ec = parse_rgba(skin.subst(sec.get("FontEffectColor")), D2D1::ColorF(0, 0, 0, 0.95f));
                ec.a *= opacity;
                br->SetColor(ec);
                static const float kOff[4][2] = { {-1.5f,0}, {1.5f,0}, {0,-1.5f}, {0,1.5f} };
                for (int oi = 0; oi < 4; oi++)
                    rt->DrawTextLayout(D2D1::Point2F(dx + pad_l + kOff[oi][0], dy + pad_t + kOff[oi][1]), lay, br);
            } else if (seff == "shadow") {
                D2D1_COLOR_F ec = parse_rgba(skin.subst(sec.get("FontEffectColor")), D2D1::ColorF(0, 0, 0, 0.55f));
                ec.a *= opacity;
                br->SetColor(ec);
                rt->DrawTextLayout(D2D1::Point2F(dx + pad_l + 2.0f, dy + pad_t + 2.0f), lay, br);
            } else if (ino.has_shadow) {
                D2D1_COLOR_F ec = ino.shadow_color;
                ec.a *= opacity;
                br->SetColor(ec);
                rt->DrawTextLayout(D2D1::Point2F(dx + pad_l + ino.shadow_dx, dy + pad_t + ino.shadow_dy), lay, br);
            } else {
                std::string ecs = skin.subst(sec.get("FontEffectColor"));
                if (!ecs.empty()) {
                    D2D1_COLOR_F ec = parse_rgba(ecs, D2D1::ColorF(0, 0, 0, 0.5f));
                    ec.a *= opacity;
                    br->SetColor(ec);
                    rt->DrawTextLayout(D2D1::Point2F(dx + pad_l + 1.0f, dy + pad_t + 1.5f), lay, br);
                }
            }
            D2D1_COLOR_F fc = ino.has_color ? ino.color
                : parse_rgba(skin.subst(sec.get("FontColor")), D2D1::ColorF(0.93f, 0.93f, 0.95f, 0.95f));
            fc.a *= opacity;
            br->SetColor(fc);
            rt->DrawTextLayout(D2D1::Point2F(dx + pad_l, dy + pad_t), lay, br);
            lay->Release();
            rx = bx; ry = by; rw = (w > 4.0f) ? w : bw_s; rh = (h > 4.0f) ? h : bh_s;
            std::string raw_sa = !sec.get("LeftMouseUpAction").empty()
                               ? sec.get("LeftMouseUpAction") : sec.get("LeftMouseDownAction");
            if (!raw_sa.empty()) {
                int cact = parse_media_click_action(raw_sa);
                ClickZone cz;
                cz.meter_name = sec_l;
                cz.x = rx - skin.origin_x - 4.0f;
                cz.y = ry - skin.origin_y - 2.0f;
                cz.w = rw + 8.0f;
                cz.h = rh + 4.0f;
                cz.action = (cact > 0) ? cact : 7;
                cz.raw_action = raw_sa;
                cz.down_action = sec.get("LeftMouseDownAction");
                cz.up_action = sec.get("LeftMouseUpAction");
                skin.click_zones.push_back(cz);
            }
            {
                std::string ov = sec.get("MouseOverAction"), lv = sec.get("MouseLeaveAction");
                if (!ov.empty() || !lv.empty()) {
                    HoverZone hz;
                    hz.x = rx - skin.origin_x - 4.0f;
                    hz.y = ry - skin.origin_y - 2.0f;
                    hz.w = rw + 8.0f;
                    hz.h = rh + 4.0f;
                    hz.id = sec_l;
                    hz.over_action = ov;
                    hz.leave_action = lv;
                    skin.hover_zones.push_back(hz);
                }
            }
        }
        /* Rainmeter EXACT relative-anchor semantics: keep declared (x, y) before StringAlign! */
        prev_x = x; prev_y = y; prev_w = rw; prev_h = rh;
        rects[sec_l] = { rx, ry, rw, rh };
    }
    skin.last_rects = rects;
    skin.last_vals = vals;
    rt->SetTransform(saved_xf);
}

static void apply_static_preview_bangs(ParsedSkin &skin, const std::string &raw_act,
                                       const std::map<std::string, MVal> &vals) {
    if (raw_act.empty()) return;
    std::string act = trim(subst_measures(skin.subst(raw_act), vals));
    size_t p = 0;
    while (p < act.size()) {
        size_t ob = act.find('[', p); if (ob == std::string::npos) break;
        int depth = 1; size_t cb = ob + 1;
        while (cb < act.size() && depth > 0) { if (act[cb] == '[') depth++; else if (act[cb] == ']') depth--; cb++; }
        if (depth != 0) break;
        std::string inner = trim(act.substr(ob + 1, (cb - 1) - (ob + 1)));
        p = cb;
        if (inner.empty() || inner[0] != '!') continue;
        std::vector<std::string> a;
        for (size_t i = 0; i < inner.size(); ) {
            while (i < inner.size() && (inner[i] == ' ' || inner[i] == '\t')) i++;
            if (i >= inner.size()) break;
            if (inner[i] == '"') { i++; size_t st = i; while (i < inner.size() && inner[i] != '"') i++; a.push_back(inner.substr(st, i - st)); if (i < inner.size()) i++; }
            else { size_t st = i; while (i < inner.size() && inner[i] != ' ' && inner[i] != '\t') i++; a.push_back(inner.substr(st, i - st)); }
        }
        if (a.empty()) continue;
        std::string op = lower_s(a[0]);
        if (op == "!showmeter" && a.size() >= 2) {
            for (auto &s : skin.sections) if (_stricmp(s.name.c_str(), a[1].c_str()) == 0) s.kv["hidden"] = "0";
        } else if (op == "!hidemeter" && a.size() >= 2) {
            for (auto &s : skin.sections) if (_stricmp(s.name.c_str(), a[1].c_str()) == 0) s.kv["hidden"] = "1";
        } else if (op == "!setoption" && a.size() >= 4) {
            std::string k = lower_s(a[2]);
            for (auto &s : skin.sections) if (_stricmp(s.name.c_str(), a[1].c_str()) == 0) s.kv[k] = a[3];
        } else if (op == "!setvariable" && a.size() >= 3) {
            if (!(a[2].size() >= 2 && a[2].front() == '[' && a[2].back() == ']'))
                skin.vars[lower_s(a[1])] = a[2];
        }
    }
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
    /* Apply OnRefreshAction + initial measure IfCondition/IfEqual/IfBelow states so previews match live 1:1! */
    std::map<std::string, MVal> pvals;
    for (const auto &sec : skin.sections)
        if (!sec.get("Measure").empty()) pvals[lower_s(sec.name)] = eval_measure(sec, skin, sys);
    if (!skin.on_refresh_action.empty()) apply_static_preview_bangs(skin, skin.on_refresh_action, pvals);
    for (const auto &sec : skin.sections) {
        if (sec.get("Measure").empty()) continue;
        std::string sn_l = lower_s(sec.name);
        if (skin.disabled_measures.count(sn_l) && skin.disabled_measures[sn_l]) continue;
        for (int ci = 1; ci <= 8; ci++) {
            std::string ck = (ci == 1) ? "IfCondition" : ("IfCondition" + std::to_string(ci));
            std::string cond = sec.get(ck.c_str());
            if (cond.empty()) continue;
            bool truth = eval_expr(subst_measures(skin.subst(cond), pvals), 0.0) != 0.0;
            std::string tk = (ci == 1) ? "IfTrueAction" : ("IfTrueAction" + std::to_string(ci));
            std::string fk = (ci == 1) ? "IfFalseAction" : ("IfFalseAction" + std::to_string(ci));
            std::string act = truth ? sec.get(tk.c_str()) : sec.get(fk.c_str());
            if (!act.empty()) apply_static_preview_bangs(skin, act, pvals);
        }
        std::string eq_s = sec.get("IfEqualValue");
        if (!eq_s.empty() && fabs(pvals[sn_l].num - eval_expr(skin.subst(eq_s), 0.0)) < 1e-6)
            apply_static_preview_bangs(skin, sec.get("IfEqualAction"), pvals);
        std::string bl_s = sec.get("IfBelowValue");
        if (!bl_s.empty() && pvals[sn_l].num < eval_expr(skin.subst(bl_s), 0.0))
            apply_static_preview_bangs(skin, sec.get("IfBelowAction"), pvals);
    }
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
            g_audio_preview_mode = true;
            render_skin_d2d(rt, br, skin, sys, 1.0f);
            g_audio_preview_mode = false;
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

static SysMetrics g_ww_sys;
struct WinWidget {
    std::string id, title, skin_path, anchor;
    bool enabled = false, click_through = true;
    int x = 28, y = 28, opacity_pct = 100, sx_pct = 100, sy_pct = 100, refresh_ms = 1000;
    ParsedSkin skin;
    RmSkin *rm_skin = nullptr; /* Shared C11 Rainmeter + sandboxed Lua 5.4.7 script host */
    bool has_lua_script = false;
    HWND hwnd = nullptr;
    POINT drag_off = {};
    POINT resize_start = {};
    int resize_start_sx = 100, resize_start_sy = 100;
    int drag_mode = -1; /* -1=none, 0=move, 1=corner uniform, 2=right width, 3=bottom height */
    bool tracking_leave = false;
    std::map<std::string, std::string> active_hovers;
    std::string active_mouse_measure;
    std::string active_drag_action;
    std::string active_drag_up_action;
    bool mouse_captured_slider = false;
    float mouse_x = 0.0f, mouse_y = 0.0f;
    bool cond_running = false;
    int last_min = -1;
    int last_edit = -1;
    int last_sx = -1, last_sy = -1;
};

static std::string subst_mouse_and_meters(WinWidget *w, std::string s) {
    if (!w) return s;
    s = w->skin.subst(s);
    char mx_b[32], my_b[32], mxp_b[32], myp_b[32];
    snprintf(mx_b, sizeof(mx_b), "%.2f", w->mouse_x);
    snprintf(my_b, sizeof(my_b), "%.2f", w->mouse_y);
    float pw = std::max(1.0f, w->skin.w), ph = std::max(1.0f, w->skin.h);
    snprintf(mxp_b, sizeof(mxp_b), "%.2f", clamp_v(w->mouse_x / pw * 100.0f, 0.0f, 100.0f));
    snprintf(myp_b, sizeof(myp_b), "%.2f", clamp_v(w->mouse_y / ph * 100.0f, 0.0f, 100.0f));
    auto rep_all = [&](const char *tok, const char *val) {
        size_t p = 0, tl = strlen(tok), vl = strlen(val);
        while ((p = s.find(tok, p)) != std::string::npos) { s.replace(p, tl, val); p += vl; }
    };
    rep_all("$MouseX:%$", mxp_b); rep_all("$mousex:%$", mxp_b);
    rep_all("$MouseY:%$", myp_b); rep_all("$mousey:%$", myp_b);
    rep_all("$MouseX$", mx_b);    rep_all("$mousex$", mx_b);
    rep_all("$MouseY$", my_b);    rep_all("$mousey$", my_b);
    s = subst_measures(s, w->skin.last_vals, &w->skin.last_rects);
    return s;
}

static std::string eval_bang_value(WinWidget *w, const std::string &raw) {
    std::string s = trim(subst_mouse_and_meters(w, raw));
    if (s.size() >= 2 && s.front() == '(' && s.back() == ')') {
        double v = eval_expr(s, 0.0);
        char b[64];
        if (fabs(v - floor(v + 0.5)) < 1e-6) snprintf(b, sizeof(b), "%.0f", v);
        else {
            snprintf(b, sizeof(b), "%.4f", v);
            size_t len = strlen(b);
            while (len > 0 && b[len - 1] == '0') b[--len] = '\0';
            if (len > 0 && b[len - 1] == '.') b[--len] = '\0';
        }
        return b;
    }
    return s;
}

static void refresh_skin_vals(WinWidget *w) {
    if (!w) return;
    w->skin.last_vals.clear();
    for (const auto &sec : w->skin.sections) {
        if (!sec.get("Measure").empty())
            w->skin.last_vals[lower_s(sec.name)] = eval_measure(sec, w->skin, g_ww_sys);
    }
}

static void exec_rm_bang_chain(WinWidget *w, const std::string &raw_action);
static void run_measure_conditions(WinWidget *w, const std::string &only_name = "", bool allow_activate = false);

static void show_inline_input_box(WinWidget *w, const IniSection &sec) {
    if (!w || !w->hwnd) return;
    std::string cmd1 = sec.get("Command1");
    if (cmd1.empty()) return;
    float sx = std::max(0.4f, w->sx_pct / 100.0f);
    float sy = std::max(0.4f, w->sy_pct / 100.0f);
    int ix = (int)lroundf(((float)eval_expr(subst_mouse_and_meters(w, sec.get("X", "0")), 0.0) - w->skin.origin_x) * sx);
    int iy = (int)lroundf(((float)eval_expr(subst_mouse_and_meters(w, sec.get("Y", "0")), 0.0) - w->skin.origin_y) * sy);
    int iw = std::max(48, (int)lroundf((float)eval_expr(subst_mouse_and_meters(w, sec.get("W", "64")), 64.0) * sx));
    int ih = std::max(22, (int)lroundf((float)eval_expr(subst_mouse_and_meters(w, sec.get("H", "22")), 22.0) * sy));
    std::string defv = w->skin.subst(sec.get("DefaultValue"));
    HWND edit = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"EDIT", u8w(defv).c_str(),
                                WS_POPUP | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_RIGHT,
                                0, 0, iw, ih, w->hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!edit) return;
    RECT wr = {}; GetWindowRect(w->hwnd, &wr);
    SetWindowPos(edit, HWND_TOPMOST, wr.left + ix, wr.top + iy, iw, ih, SWP_SHOWWINDOW);
    SetForegroundWindow(edit); SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    HFONT hf = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    if (hf) SendMessageW(edit, WM_SETFONT, (WPARAM)hf, TRUE);
    bool commit = false;
    MSG m;
    while (IsWindow(edit)) {
        if (!GetMessageW(&m, nullptr, 0, 0)) break;
        if (m.hwnd == edit && m.message == WM_KEYDOWN) {
            if (m.wParam == VK_RETURN) { commit = true; break; }
            if (m.wParam == VK_ESCAPE) { commit = false; break; }
        }
        if (m.hwnd == edit && m.message == WM_KILLFOCUS) { commit = false; break; }
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    if (commit) {
        wchar_t buf[256] = L"";
        GetWindowTextW(edit, buf, ARRAYSIZE(buf));
        std::string uval = wu8(buf);
        size_t p = 0;
        while ((p = cmd1.find("$UserInput$", p)) != std::string::npos) { cmd1.replace(p, 11, uval); p += uval.size(); }
        exec_rm_bang_chain(w, cmd1);
    }
    if (IsWindow(edit)) DestroyWindow(edit);
    if (hf) DeleteObject(hf);
}

static void exec_rm_bang_chain(WinWidget *w, const std::string &raw_action);
static void on_rm_lua_bang(void *ud, const char *bang_cmd) {
    WinWidget *w = (WinWidget *)ud;
    if (w && bang_cmd && bang_cmd[0]) exec_rm_bang_chain(w, bang_cmd);
}
static void destroy_widget_lua(WinWidget *w) {
    if (!w || !w->rm_skin) return;
    for (int i = 0; i < w->rm_skin->num_measures; i++) {
        if (w->rm_skin->measures[i].lua_ctx) {
            rm_lua_destroy((RmLuaCtx *)w->rm_skin->measures[i].lua_ctx);
            w->rm_skin->measures[i].lua_ctx = nullptr;
        }
    }
    free(w->rm_skin);
    w->rm_skin = nullptr;
    w->has_lua_script = false;
}
static void fill_rm_metrics_from_win(const SysMetrics &sys, RmMetrics &m) {
    memset(&m, 0, sizeof(m));
    m.cpu_total = sys.cpu_pct;
    MEMORYSTATUSEX ms = { sizeof(ms) };
    if (GlobalMemoryStatusEx(&ms)) {
        m.ram_total_bytes = (double)ms.ullTotalPhys;
        m.ram_used_bytes = (double)(ms.ullTotalPhys - ms.ullAvailPhys);
        m.swap_total_bytes = (double)ms.ullTotalPageFile;
        m.swap_used_bytes = (double)(ms.ullTotalPageFile - ms.ullAvailPageFile);
    }
    m.uptime_sec = sys.uptime_sec;
    m.net_in_bps = sys.net_in_bps;
    m.net_out_bps = sys.net_out_bps;
    m.battery_present = 1;
    m.battery_pct = sys.bat_pct;
    SYSTEM_POWER_STATUS sps = {};
    if (GetSystemPowerStatus(&sps)) {
        m.ac_online = (sps.ACLineStatus == 1) ? 1 : 0;
        if (sps.BatteryFlag == 128) m.battery_present = 0;
    }
    m.has_media = (sys.media_state > 0 || !sys.media_title.empty()) ? 1 : 0;
    strncpy(m.media_title, sys.media_title.c_str(), sizeof(m.media_title) - 1);
    strncpy(m.media_artist, sys.media_artist.c_str(), sizeof(m.media_artist) - 1);
    strncpy(m.media_album, sys.media_album.c_str(), sizeof(m.media_album) - 1);
    strncpy(m.media_status, sys.media_state == 1 ? "Playing" : (sys.media_state == 2 ? "Paused" : "Stopped"), sizeof(m.media_status) - 1);
    m.media_pos_sec = sys.media_pos_sec;
    m.media_len_sec = sys.media_dur_sec;
    m.media_progress = clamp_v(sys.media_pct / 100.0, 0.0, 1.0);
    m.audio_active = g_wasapi_running ? 1 : 0;
    m.audio_rms = (double)g_wasapi_rms;
    for (int i = 0; i < 64; i++) m.audio_bands[i] = (double)g_wasapi_bands[i];
}
static void init_widget_rm_and_lua(WinWidget *w) {
    if (!w) return;
    destroy_widget_lua(w);
    w->rm_skin = (RmSkin *)calloc(1, sizeof(RmSkin));
    if (!w->rm_skin) return;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (rm_load_skin(w->skin_path.c_str(), sw, sh, w->rm_skin) != 0) {
        free(w->rm_skin); w->rm_skin = nullptr; return;
    }
    for (int i = 0; i < w->rm_skin->num_measures; i++) {
        RmMeasure *ms = &w->rm_skin->measures[i];
        if (ms->kind == RM_M_SCRIPT && ms->script_path[0]) {
            RmLuaCtx *ctx = rm_lua_create(ms->script_path, w->rm_skin, on_rm_lua_bang, w);
            if (ctx) { ms->lua_ctx = ctx; rm_lua_call_init(ctx); w->has_lua_script = true; }
        }
    }
}
static void sync_widget_rm_and_lua(WinWidget *w) {
    if (!w || !w->rm_skin) return;
    RmMetrics rm;
    fill_rm_metrics_from_win(g_ww_sys, rm);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    rm_update_skin(w->rm_skin, &rm, sw, sh);
    if (!w->has_lua_script) return;
    for (int i = 0; i < w->rm_skin->num_measures; i++) {
        RmMeasure *ms = &w->rm_skin->measures[i];
        if (ms->kind == RM_M_SCRIPT && ms->lua_ctx) {
            double nv = 0.0; char sv[RM_MAX_STR] = "";
            if (rm_lua_call_update((RmLuaCtx *)ms->lua_ctx, &nv, sv, sizeof(sv))) {
                ms->num_val = nv;
                strncpy(ms->text_val, sv, sizeof(ms->text_val) - 1);
                ms->text_val[sizeof(ms->text_val) - 1] = '\0';
            }
        }
    }
    for (int i = 0; i < w->rm_skin->num_meters; i++) {
        const RmMeter *rmt = &w->rm_skin->meters[i];
        for (auto &sec : w->skin.sections) {
            if (_stricmp(sec.name.c_str(), rmt->name) != 0) continue;
            sec.kv["hidden"] = rmt->hidden ? "1" : "0";
            if (rmt->kind == RM_T_STRING && rmt->text[0]) sec.kv["text"] = rmt->text;
            break;
        }
    }
}
static std::vector<std::string> tokenize_bang_args(const std::string &cmd) {
    std::vector<std::string> out;
    size_t i = 0, n = cmd.size();
    while (i < n) {
        while (i < n && (cmd[i] == ' ' || cmd[i] == '\t')) i++;
        if (i >= n) break;
        if (cmd[i] == '"') {
            i++; std::string tok;
            while (i < n && cmd[i] != '"') tok.push_back(cmd[i++]);
            if (i < n && cmd[i] == '"') i++;
            out.push_back(tok);
        } else {
            size_t st = i;
            while (i < n && cmd[i] != ' ' && cmd[i] != '\t') i++;
            out.push_back(cmd.substr(st, i - st));
        }
    }
    return out;
}
static void exec_single_rm_bang(WinWidget *w, const std::string &raw_cmd);
static void paint_widget_layered(WinWidget *w);
static std::wstring get_widgets_cfg_path(void);
static volatile LONG g_ww_reload = 0;
static DWORD g_ww_tid = 0;
static std::vector<WinWidget *> g_ww;
static WinWidget *g_ww_selected = nullptr;
static volatile LONG g_ww_edit = 0;
static void exec_rm_bang_chain_ex(WinWidget *w, const std::string &raw_action, bool skip_activate) {
    if (!w || raw_action.empty()) return;
    std::string act = trim(subst_mouse_and_meters(w, raw_action));
    if (act.empty()) return;
    if (lower_s(act).rfind("http://", 0) == 0 || lower_s(act).rfind("https://", 0) == 0) {
        ShellExecuteW(nullptr, L"open", u8w(act).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    size_t p = 0; bool ran_any = false;
    while (p < act.size()) {
        size_t ob = act.find('[', p);
        if (ob == std::string::npos) break;
        int depth = 1; size_t cb = ob + 1;
        while (cb < act.size() && depth > 0) {
            if (act[cb] == '[') depth++; else if (act[cb] == ']') depth--; cb++;
        }
        if (depth == 0) {
            std::string inner = trim(act.substr(ob + 1, (cb - 1) - (ob + 1)));
            if (!inner.empty() && inner[0] == '!') {
                std::string li = lower_s(inner);
                if (skip_activate && (li.rfind("!activateconfig", 0) == 0 || li.rfind("!deactivateconfig", 0) == 0)) {
                    p = cb; continue;
                }
                exec_single_rm_bang(w, inner);
                ran_any = true;
            }
            p = cb;
        } else break;
    }
    if (ran_any) {
        refresh_skin_vals(w);
        if (!g_ww_reload && !w->cond_running) {
            w->skin.bounds_computed = false;
            paint_widget_layered(w);
        }
    }
}
static void exec_rm_bang_chain(WinWidget *w, const std::string &raw_action) {
    exec_rm_bang_chain_ex(w, raw_action, false);
}
static void run_measure_conditions(WinWidget *w, const std::string &only_name, bool allow_activate) {
    if (!w || w->cond_running) return;
    w->cond_running = true;
    refresh_skin_vals(w);
    std::string only_l = lower_s(only_name);
    for (const auto &sec : w->skin.sections) {
        if (sec.get("Measure").empty()) continue;
        std::string sn_l = lower_s(sec.name);
        if (!only_l.empty() && sn_l != only_l) continue;
        if (w->skin.disabled_measures.count(sn_l) && w->skin.disabled_measures[sn_l]) continue;
        const MVal &mv = w->skin.last_vals[sn_l];
        /* IfCondition / IfCondition2..8 */
        for (int ci = 1; ci <= 8; ci++) {
            std::string ck = (ci == 1) ? "IfCondition" : ("IfCondition" + std::to_string(ci));
            std::string cond = sec.get(ck.c_str());
            if (cond.empty()) continue;
            std::string ev_c = subst_mouse_and_meters(w, cond);
            bool truth = eval_expr(ev_c, 0.0) != 0.0;
            std::string tk = (ci == 1) ? "IfTrueAction" : ("IfTrueAction" + std::to_string(ci));
            std::string fk = (ci == 1) ? "IfFalseAction" : ("IfFalseAction" + std::to_string(ci));
            std::string act = truth ? sec.get(tk.c_str()) : sec.get(fk.c_str());
            if (!act.empty()) exec_rm_bang_chain_ex(w, act, !allow_activate);
        }
        /* IfEqualValue / IfAboveValue / IfBelowValue */
        std::string eq_s = sec.get("IfEqualValue");
        if (!eq_s.empty()) {
            double eq_v = eval_expr(subst_mouse_and_meters(w, eq_s), 0.0);
            if (fabs(mv.num - eq_v) < 1e-6 && !sec.get("IfEqualAction").empty())
                exec_rm_bang_chain_ex(w, sec.get("IfEqualAction"), !allow_activate);
        }
        std::string ab_s = sec.get("IfAboveValue");
        if (!ab_s.empty()) {
            double ab_v = eval_expr(subst_mouse_and_meters(w, ab_s), 0.0);
            if (mv.num > ab_v && !sec.get("IfAboveAction").empty())
                exec_rm_bang_chain_ex(w, sec.get("IfAboveAction"), !allow_activate);
        }
        std::string bl_s = sec.get("IfBelowValue");
        if (!bl_s.empty()) {
            double bl_v = eval_expr(subst_mouse_and_meters(w, bl_s), 0.0);
            if (mv.num < bl_v && !sec.get("IfBelowAction").empty())
                exec_rm_bang_chain_ex(w, sec.get("IfBelowAction"), !allow_activate);
        }
    }
    w->cond_running = false;
}
static void propagate_var_to_siblings(WinWidget *w, const std::string &target_ini,
                                      const std::string &key, const std::string &val);
static void exec_single_rm_bang(WinWidget *w, const std::string &raw_cmd) {
    auto args = tokenize_bang_args(raw_cmd);
    if (args.empty()) return;
    std::string op = lower_s(args[0]);
    if (op.rfind("!rainmeter", 0) == 0 && op.size() > 10)
        op = "!" + op.substr(10);
    if (op == "!pluginbang") op = "!commandmeasure";
    if (op == "!setvariable" && args.size() >= 3) {
        std::string ev = eval_bang_value(w, args[2]);
        if (!(ev.size() >= 2 && ev.front() == '[' && ev.back() == ']')) {
            w->skin.vars[lower_s(args[1])] = ev;
            if (w->rm_skin) rm_set_var(w->rm_skin, args[1].c_str(), ev.c_str());
        }
    } else if (op == "!writekeyvalue" && args.size() >= 4) {
        std::string ev = eval_bang_value(w, args[3]);
        std::string target = (args.size() >= 5) ? w->skin.subst(args[4]) : w->skin_path;
        for (char &c : target) if (c == '/') c = '\\';
        if (target.find("..") != std::string::npos) return;
        if (target.find(':') == std::string::npos && !target.empty() && target[0] != '\\')
            target = w->skin.ini_dir + "\\" + target;
        WritePrivateProfileStringW(u8w(args[1]).c_str(), u8w(args[2]).c_str(),
                                   u8w(ev).c_str(), u8w(target).c_str());
        if (lower_s(args[1]) == "variables") {
            w->skin.vars[lower_s(args[2])] = ev;
            if (w->rm_skin) rm_set_var(w->rm_skin, args[2].c_str(), ev.c_str());
            propagate_var_to_siblings(w, target, args[2], ev);
        }
    } else if (op == "!enablemeasure" && args.size() >= 2) {
        std::string ml = lower_s(args[1]);
        w->skin.disabled_measures[ml] = false;
        for (const auto &sec : w->skin.sections) {
            if (lower_s(sec.name) == ml && lower_s(sec.get("Plugin")) == "mouse") {
                w->active_mouse_measure = ml;
                break;
            }
        }
    } else if (op == "!disablemeasure" && args.size() >= 2) {
        std::string ml = lower_s(args[1]);
        w->skin.disabled_measures[ml] = true;
        if (w->active_mouse_measure == ml) w->active_mouse_measure.clear();
    } else if (op == "!togglemeasure" && args.size() >= 2) {
        std::string ml = lower_s(args[1]);
        w->skin.disabled_measures[ml] = !w->skin.disabled_measures[ml];
    } else if ((op == "!disablemeasuregroup" || op == "!enablemeasuregroup") && args.size() >= 2) {
        bool dis = (op == "!disablemeasuregroup");
        std::string grp = lower_s(args[1]);
        for (const auto &sec : w->skin.sections) {
            if (!sec.get("Measure").empty() && lower_s(sec.get("Group")).find(grp) != std::string::npos) {
                std::string ml = lower_s(sec.name);
                w->skin.disabled_measures[ml] = dis;
                if (dis && w->active_mouse_measure == ml) w->active_mouse_measure.clear();
            }
        }
    } else if (op == "!updatemeasure" && args.size() >= 2) {
        run_measure_conditions(w, args[1], false);
    } else if (op == "!update" || op == "!updatemeter" || op == "!redraw") {
        refresh_skin_vals(w);
    } else if (op == "!showmeter" && args.size() >= 2) {
        for (auto &sec : w->skin.sections) if (_stricmp(sec.name.c_str(), args[1].c_str()) == 0) sec.kv["hidden"] = "0";
        if (w->rm_skin) rm_set_meter_hidden(w->rm_skin, args[1].c_str(), 0);
    } else if (op == "!hidemeter" && args.size() >= 2) {
        for (auto &sec : w->skin.sections) if (_stricmp(sec.name.c_str(), args[1].c_str()) == 0) sec.kv["hidden"] = "1";
        if (w->rm_skin) rm_set_meter_hidden(w->rm_skin, args[1].c_str(), 1);
    } else if (op == "!togglemeter" && args.size() >= 2) {
        for (auto &sec : w->skin.sections)
            if (_stricmp(sec.name.c_str(), args[1].c_str()) == 0)
                sec.kv["hidden"] = (eval_expr(sec.get("Hidden", "0"), 0.0) != 0.0) ? "0" : "1";
        if (w->rm_skin) rm_set_meter_hidden(w->rm_skin, args[1].c_str(), -1);
    } else if ((op == "!showmetergroup" || op == "!hidemetergroup" || op == "!togglemetergroup") && args.size() >= 2) {
        int hmode = (op == "!showmetergroup") ? 0 : ((op == "!hidemetergroup") ? 1 : -1);
        std::string grp = lower_s(args[1]);
        for (auto &sec : w->skin.sections) {
            if (lower_s(sec.get("Group")).find(grp) != std::string::npos) {
                if (hmode < 0) sec.kv["hidden"] = (eval_expr(sec.get("Hidden", "0"), 0.0) != 0.0) ? "0" : "1";
                else sec.kv["hidden"] = hmode ? "1" : "0";
            }
        }
        if (w->rm_skin) rm_set_group_hidden(w->rm_skin, args[1].c_str(), hmode);
    } else if (op == "!setoption" && args.size() >= 4) {
        std::string ok = lower_s(args[2]);
        for (auto &sec : w->skin.sections)
            if (_stricmp(sec.name.c_str(), args[1].c_str()) == 0) sec.kv[ok] = args[3];
    } else if (op == "!setoptiongroup" && args.size() >= 4) {
        std::string grp = lower_s(args[1]), ok = lower_s(args[2]);
        for (auto &sec : w->skin.sections)
            if (lower_s(sec.get("Group")).find(grp) != std::string::npos) sec.kv[ok] = args[3];
    } else if (op == "!commandmeasure" && args.size() >= 2) {
        std::string mname = args[1], marg;
        if (args.size() >= 3) {
            marg = args[2];
        } else {
            size_t sp = args[1].find(' ');
            if (sp != std::string::npos) {
                mname = trim(args[1].substr(0, sp));
                marg = trim(args[1].substr(sp + 1));
            }
        }
        /* Handle Plugin=InputText inline prompt */
        for (const auto &sec : w->skin.sections) {
            if (_stricmp(sec.name.c_str(), mname.c_str()) == 0 &&
                lower_s(sec.get("Plugin")) == "inputtext") {
                show_inline_input_box(w, sec);
                return;
            }
        }
        if (w->rm_skin && !marg.empty()) {
            const RmMeasure *ms = rm_find_measure(w->rm_skin, mname.c_str());
            if (ms && ms->kind == RM_M_SCRIPT && ms->lua_ctx) {
                rm_lua_call_func((RmLuaCtx *)ms->lua_ctx, marg.c_str());
                return;
            }
        }
        std::string mc = lower_s(marg);
        if (mc == "openbin") {
            ShellExecuteW(nullptr, L"open", L"shell:RecycleBinFolder", nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
        if (mc == "emptybin") {
            SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
            return;
        }
        int ma = parse_media_click_action(marg.empty() ? mname : marg);
        if (ma >= 1 && ma <= 5) { g_ww_sys.invoke_media_action(ma); Sleep(60); g_ww_sys.sample_media(); }
    } else if (op == "!deactivateconfig") {
        std::wstring cfg = get_widgets_cfg_path();
        WritePrivateProfileStringW(u8w(w->id).c_str(), L"enabled", L"0", cfg.c_str());
        InterlockedExchange(&g_ww_reload, 1);
        if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
    } else if ((op == "!activateconfig" || op == "!toggleconfig") && args.size() >= 3) {
        /* Resolve target .ini path against #ROOTCONFIGPATH# (exact 1:1 Rainmeter behavior!) */
        std::string root = w->skin.vars.count("rootconfigpath") ? w->skin.vars["rootconfigpath"] : (w->skin.ini_dir + "\\");
        while (!root.empty() && (root.back() == '\\' || root.back() == '/')) root.pop_back();
        std::string cfg_rel = w->skin.subst(args[1]);
        for (char &c : cfg_rel) if (c == '/') c = '\\';
        while (!cfg_rel.empty() && cfg_rel.front() == '\\') cfg_rel.erase(cfg_rel.begin());
        std::string root_name = w->skin.vars.count("rootconfig") ? w->skin.vars["rootconfig"] : "";
        std::string sub;
        if (!root_name.empty() && lower_s(cfg_rel) == lower_s(root_name)) {
            sub.clear();
        } else if (!root_name.empty() && lower_s(cfg_rel).rfind(lower_s(root_name) + "\\", 0) == 0) {
            sub = cfg_rel.substr(root_name.size() + 1);
        } else {
            size_t sl = cfg_rel.find('\\');
            sub = (sl != std::string::npos) ? cfg_rel.substr(sl + 1) : cfg_rel;
        }
        std::string next_ini = root + (sub.empty() ? "" : ("\\" + sub)) + "\\" + w->skin.subst(args[2]);
        for (char &c : next_ini) if (c == '/') c = '\\';
        if (GetFileAttributesW(u8w(next_ini).c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::wstring cfg = get_widgets_cfg_path();
            /* Switching between Settings\*.ini tabs replaces the current tab cleanly in place! */
            std::string cur_l = lower_s(w->skin_path), nxt_l = lower_s(next_ini);
            bool tab_switch = (cur_l != nxt_l && cur_l.find("\\settings\\") != std::string::npos &&
                               nxt_l.find("\\settings\\") != std::string::npos &&
                               cur_l.find("\\misc\\") == std::string::npos);
            /* Find existing section matching next_ini (preserves user's saved position/scale!) */
            wchar_t secs[16384] = L"";
            GetPrivateProfileSectionNamesW(secs, ARRAYSIZE(secs), cfg.c_str());
            std::wstring match_sec;
            for (wchar_t *p = secs; *p; p += wcslen(p) + 1) {
                if (!wcscmp(p, L"__meta")) continue;
                wchar_t sp[1024] = L"";
                GetPrivateProfileStringW(p, L"skin_path", L"", sp, ARRAYSIZE(sp), cfg.c_str());
                if (sp[0] && _wcsicmp(sp, u8w(next_ini).c_str()) == 0) {
                    match_sec = p;
                    break;
                }
            }
            if (match_sec.empty()) {
                /* Create a clean dedicated section so multi-skin Set-up opens ALL skins simultaneously! */
                std::string sec_id = "Active/" + (root_name.empty() ? "Skin" : root_name) + "/" +
                                     (sub.empty() ? "" : (sub + "/")) + args[2];
                for (char &c : sec_id) if (c == '\\') c = '/';
                match_sec = u8w(sec_id);
                static int s_spawn_idx = 0;
                int sx_pos = tab_switch ? w->x : (60 + (s_spawn_idx % 4) * 56);
                int sy_pos = tab_switch ? w->y : (60 + (s_spawn_idx % 4) * 44);
                if (!tab_switch) s_spawn_idx++;
                wchar_t xb[32], yb[32];
                _snwprintf_s(xb, ARRAYSIZE(xb), _TRUNCATE, L"%d", sx_pos);
                _snwprintf_s(yb, ARRAYSIZE(yb), _TRUNCATE, L"%d", sy_pos);
                WritePrivateProfileStringW(match_sec.c_str(), L"skin_path", u8w(next_ini).c_str(), cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"title", u8w(args[2]).c_str(), cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"group", u8w(root_name.empty() ? "User" : root_name).c_str(), cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"anchor", L"top_left", cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"x", xb, cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"y", yb, cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"opacity", L"100", cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"scale", L"100", cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"scale_x", L"100", cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"scale_y", L"100", cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"click_through", L"1", cfg.c_str());
            } else if (tab_switch) {
                wchar_t xb[32], yb[32];
                _snwprintf_s(xb, ARRAYSIZE(xb), _TRUNCATE, L"%d", w->x);
                _snwprintf_s(yb, ARRAYSIZE(yb), _TRUNCATE, L"%d", w->y);
                WritePrivateProfileStringW(match_sec.c_str(), L"x", xb, cfg.c_str());
                WritePrivateProfileStringW(match_sec.c_str(), L"y", yb, cfg.c_str());
            }
            if (tab_switch) {
                WritePrivateProfileStringW(u8w(w->id).c_str(), L"enabled", L"0", cfg.c_str());
            }
            int new_en = 1;
            if (op == "!toggleconfig") {
                new_en = GetPrivateProfileIntW(match_sec.c_str(), L"enabled", 0, cfg.c_str()) ? 0 : 1;
            }
            WritePrivateProfileStringW(match_sec.c_str(), L"enabled", new_en ? L"1" : L"0", cfg.c_str());
            InterlockedExchange(&g_ww_reload, 1);
            if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
        }
    } else if (op == "!refresh" || op == "!refreshgroup") {
        /* Zero-flicker in-place refresh: repaint matching skins without destroying/recreating HWNDs! */
        std::string grp = (op == "!refreshgroup" && args.size() >= 2) ? lower_s(args[1]) : "";
        bool did_inplace = false;
        if (!grp.empty()) {
            for (WinWidget *sib : g_ww) {
                if (!sib) continue;
                bool match = false;
                for (const auto &sec : sib->skin.sections) {
                    if (lower_s(sec.name) == "rainmeter" &&
                        lower_s(sec.get("Group")).find(grp) != std::string::npos) {
                        match = true; break;
                    }
                }
                if (match) {
                    sib->skin.bounds_computed = false;
                    run_measure_conditions(sib, "", false);
                    paint_widget_layered(sib);
                    did_inplace = true;
                }
            }
        }
        if (!did_inplace && op == "!refresh") {
            w->skin.bounds_computed = false;
            run_measure_conditions(w, "", false);
            paint_widget_layered(w);
        }
    }
}

static CRITICAL_SECTION g_ww_lock;
static bool g_ww_lock_init = false;
static HANDLE g_ww_thread = nullptr;
static volatile LONG g_ww_stop = 0;

static void delete_selected_widget(void) {
    if (!g_ww_selected) return;
    std::wstring cfg = get_widgets_cfg_path();
    WritePrivateProfileStringW(u8w(g_ww_selected->id).c_str(), L"enabled", L"0", cfg.c_str());
    g_ww_selected = nullptr;
    InterlockedExchange(&g_ww_reload, 1);
    if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
}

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

static void propagate_var_to_siblings(WinWidget *w, const std::string &target_ini,
                                      const std::string &key, const std::string &val) {
    if (!w) return;
    std::string kl = lower_s(key);
    std::string res_l = lower_s(w->skin.res_dir);
    std::string tgt_l = lower_s(target_ini);
    for (WinWidget *sib : g_ww) {
        if (!sib || sib == w) continue;
        if (lower_s(sib->skin.res_dir) == res_l || (!tgt_l.empty() && lower_s(sib->skin_path) == tgt_l)) {
            sib->skin.vars[kl] = val;
            if (sib->rm_skin) rm_set_var(sib->rm_skin, key.c_str(), val.c_str());
            sib->skin.bounds_computed = false;
            run_measure_conditions(sib, "", false);
            paint_widget_layered(sib);
        }
    }
}

static int hit_click_zone_ex(const WinWidget *w, int lx, int ly, double *out_seek_pct,
                             std::string *out_raw_action, ClickZone *out_cz = nullptr) {
    if (!w || g_ww_edit || w->skin.click_zones.empty()) return 0;
    float sx = std::max(0.4f, w->sx_pct / 100.0f);
    float sy = std::max(0.4f, w->sy_pct / 100.0f);
    float fx = (float)lx / sx, fy = (float)ly / sy;
    for (int i = (int)w->skin.click_zones.size() - 1; i >= 0; i--) {
        const auto &z = w->skin.click_zones[i];
        if (fx >= z.x && fx <= z.x + z.w && fy >= z.y && fy <= z.y + z.h) {
            if (out_seek_pct && z.action == 6 && z.w > 1.0f)
                *out_seek_pct = clamp_v((double)(fx - z.x) / (double)z.w, 0.0, 1.0);
            if (out_raw_action) *out_raw_action = z.raw_action;
            if (out_cz) *out_cz = z;
            return z.action;
        }
    }
    return 0;
}

static int hit_click_zone(const WinWidget *w, int lx, int ly, double *out_seek_pct = nullptr,
                          std::string *out_raw_action = nullptr) {
    return hit_click_zone_ex(w, lx, ly, out_seek_pct, out_raw_action, nullptr);
}

static bool hit_any_hover_zone(const WinWidget *w, int lx, int ly) {
    if (!w || g_ww_edit || w->skin.hover_zones.empty()) return false;
    float sx = std::max(0.4f, w->sx_pct / 100.0f);
    float sy = std::max(0.4f, w->sy_pct / 100.0f);
    float fx = (float)lx / sx, fy = (float)ly / sy;
    for (const auto &hz : w->skin.hover_zones) {
        if (fx >= hz.x && fx <= hz.x + hz.w && fy >= hz.y && fy <= hz.y + hz.h) return true;
    }
    return false;
}

static void update_widget_hover(WinWidget *w, int lx, int ly) {
    if (!w || g_ww_edit) return;
    float sx = std::max(0.4f, w->sx_pct / 100.0f);
    float sy = std::max(0.4f, w->sy_pct / 100.0f);
    float fx = (float)lx / sx, fy = (float)ly / sy;
    std::map<std::string, std::pair<std::string, std::string>> now_in;
    for (const auto &hz : w->skin.hover_zones) {
        if (fx >= hz.x && fx <= hz.x + hz.w && fy >= hz.y && fy <= hz.y + hz.h)
            now_in[hz.id] = { hz.over_action, hz.leave_action };
    }
    std::vector<std::string> to_run;
    for (auto it = w->active_hovers.begin(); it != w->active_hovers.end(); ) {
        if (now_in.find(it->first) == now_in.end()) {
            if (!it->second.empty()) to_run.push_back(it->second);
            it = w->active_hovers.erase(it);
        } else ++it;
    }
    for (const auto &kv : now_in) {
        if (w->active_hovers.find(kv.first) == w->active_hovers.end()) {
            w->active_hovers[kv.first] = kv.second.second;
            if (!kv.second.first.empty()) to_run.push_back(kv.second.first);
        }
    }
    for (const auto &act : to_run) exec_rm_bang_chain(w, act);
}

static void show_widget_context_menu(WinWidget *w, HWND hwnd) {
    if (!w) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const UINT CMD_CTX_BASE = 100;
    const UINT CMD_EDIT = 200;
    const UINT CMD_REMOVE = 201;
    for (size_t i = 0; i < w->skin.context_items.size(); i++) {
        AppendMenuW(menu, MF_STRING, CMD_CTX_BASE + (UINT)i, u8w(w->skin.context_items[i].title).c_str());
    }
    if (!w->skin.context_items.empty()) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g_ww_edit ? MF_CHECKED : 0), CMD_EDIT, L"Edit widgets (drag / resize / DEL)");
    AppendMenuW(menu, MF_STRING, CMD_REMOVE, L"Remove widget from desktop");
    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd >= CMD_CTX_BASE && cmd < CMD_CTX_BASE + w->skin.context_items.size()) {
        std::string act = trim(w->skin.subst(w->skin.context_items[cmd - CMD_CTX_BASE].action));
        if (act.size() >= 2 && act.front() == '[' && act.back() == ']' && act[1] == '"') {
            std::string path = strip_outer_quotes(act.substr(1, act.size() - 2));
            ShellExecuteW(nullptr, L"open", u8w(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            exec_rm_bang_chain(w, act);
        }
    } else if (cmd == CMD_EDIT) {
        std::wstring cfg = get_widgets_cfg_path();
        int next_e = g_ww_edit ? 0 : 1;
        WritePrivateProfileStringW(L"__meta", L"edit_mode", next_e ? L"1" : L"0", cfg.c_str());
        InterlockedExchange(&g_ww_edit, next_e);
        InterlockedExchange(&g_ww_reload, 1);
        if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
    } else if (cmd == CMD_REMOVE) {
        std::wstring cfg = get_widgets_cfg_path();
        WritePrivateProfileStringW(u8w(w->id).c_str(), L"enabled", L"0", cfg.c_str());
        if (g_ww_selected == w) g_ww_selected = nullptr;
        InterlockedExchange(&g_ww_reload, 1);
        if (g_ww_tid) PostThreadMessageW(g_ww_tid, WM_NULL, 0, 0);
    }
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
            return (hit_click_zone(w, pt.x, pt.y) > 0 || hit_any_hover_zone(w, pt.x, pt.y))
                ? HTCLIENT : HTTRANSPARENT;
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
    case WM_KEYDOWN:
        if (w && g_ww_edit && wp == VK_DELETE && g_ww_selected) {
            delete_selected_widget();
            return 0;
        }
        break;
    case WM_RBUTTONUP:
        if (w && (g_ww_edit || w->skin.has_buttons)) {
            show_widget_context_menu(w, hwnd);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
        if (w && g_ww_edit) {
            WinWidget *prev_sel = g_ww_selected;
            g_ww_selected = w;
            if (prev_sel && prev_sel != w) paint_widget_layered(prev_sel);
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
        if (w && !g_ww_edit) {
            float sx = std::max(0.4f, w->sx_pct / 100.0f);
            float sy = std::max(0.4f, w->sy_pct / 100.0f);
            w->mouse_x = GET_X_LPARAM(lp) / sx + w->skin.origin_x;
            w->mouse_y = GET_Y_LPARAM(lp) / sy + w->skin.origin_y;
            ClickZone cz;
            int act = hit_click_zone_ex(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), nullptr, nullptr, &cz);
            if (act > 0) {
                if (!cz.down_action.empty()) exec_rm_bang_chain(w, cz.down_action);
                if (!w->active_mouse_measure.empty()) {
                    for (const auto &sec : w->skin.sections) {
                        if (lower_s(sec.name) == w->active_mouse_measure) {
                            w->mouse_captured_slider = true;
                            w->active_drag_action = sec.get("LeftMouseDragAction");
                            w->active_drag_up_action = sec.get("LeftMouseUpAction");
                            SetCapture(hwnd);
                            if (!sec.get("LeftMouseDownAction").empty())
                                exec_rm_bang_chain(w, sec.get("LeftMouseDownAction"));
                            break;
                        }
                    }
                } else if (!cz.drag_action.empty()) {
                    w->mouse_captured_slider = true;
                    w->active_drag_action = cz.drag_action;
                    w->active_drag_up_action = cz.up_action;
                    SetCapture(hwnd);
                }
                return 0;
            }
        }
        break;
    case WM_MOUSEMOVE:
        if (w && !g_ww_edit && w->mouse_captured_slider) {
            float sx = std::max(0.4f, w->sx_pct / 100.0f);
            float sy = std::max(0.4f, w->sy_pct / 100.0f);
            w->mouse_x = GET_X_LPARAM(lp) / sx + w->skin.origin_x;
            w->mouse_y = GET_Y_LPARAM(lp) / sy + w->skin.origin_y;
            if (!w->active_drag_action.empty()) exec_rm_bang_chain(w, w->active_drag_action);
            return 0;
        }
        if (w && !g_ww_edit && w->skin.has_buttons) {
            if (!w->tracking_leave) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                w->tracking_leave = true;
            }
            int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
            float sx = std::max(0.4f, w->sx_pct / 100.0f);
            float sy = std::max(0.4f, w->sy_pct / 100.0f);
            w->mouse_x = mx / sx + w->skin.origin_x;
            w->mouse_y = my / sy + w->skin.origin_y;
            if (!w->skin.hover_zones.empty()) update_widget_hover(w, mx, my);
            if (hit_click_zone(w, mx, my) > 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return 0;
            }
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
    case WM_MOUSELEAVE:
        if (w) {
            w->tracking_leave = false;
            if (!w->active_hovers.empty()) {
                std::vector<std::string> leave_acts;
                for (const auto &kv : w->active_hovers)
                    if (!kv.second.empty()) leave_acts.push_back(kv.second);
                w->active_hovers.clear();
                for (const auto &act : leave_acts) exec_rm_bang_chain(w, act);
            }
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (w && w->mouse_captured_slider) {
            ReleaseCapture();
            w->mouse_captured_slider = false;
            std::string up = w->active_drag_up_action;
            w->active_drag_action.clear();
            w->active_drag_up_action.clear();
            w->active_mouse_measure.clear();
            if (!up.empty()) exec_rm_bang_chain(w, up);
            return 0;
        }
        if (w && w->drag_mode >= 0) {
            ReleaseCapture();
            w->drag_mode = -1;
            save_widget_state(w);
            paint_widget_layered(w);
            return 0;
        }
        if (w && !g_ww_edit) {
            double seek_pct = 0.0;
            ClickZone cz;
            int act = hit_click_zone_ex(w, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), &seek_pct, nullptr, &cz);
            if (act == 6) {
                g_ww_sys.invoke_media_seek(seek_pct);
                paint_widget_layered(w);
                return 0;
            } else if (act >= 1 && act <= 5) {
                g_ww_sys.invoke_media_action(act);
                Sleep(90);
                g_ww_sys.sample_media();
                paint_widget_layered(w);
                return 0;
            } else if (act == 7 && !cz.up_action.empty()) {
                exec_rm_bang_chain(w, cz.up_action);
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
        if (w && !g_ww_edit && w->skin.has_buttons) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            ClickZone cz;
            bool up_dir = GET_WHEEL_DELTA_WPARAM(wp) > 0;
            int act = hit_click_zone_ex(w, pt.x, pt.y, nullptr, nullptr, &cz);
            std::string sa = (act > 0) ? (up_dir ? cz.scroll_up : cz.scroll_down) : "";
            if (sa.empty()) sa = up_dir ? w->skin.skin_scroll_up : w->skin.skin_scroll_down;
            if (!sa.empty()) {
                exec_rm_bang_chain(w, sa);
                return 0;
            }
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
                    bool sel = (w == g_ww_selected);
                    bool act = (w->drag_mode >= 0);
                    float bx = (float)pad_l, by = (float)pad_t;
                    float fbw = (float)bw, fbh = (float)bh;

                    /* 0. CRITICAL: hit-testable interior tint so UpdateLayeredWindow NEVER passes clicks
                     * through transparent gaps inside text-only widgets like Mond Clock! */
                    br->SetColor(sel ? D2D1::ColorF(0.32f, 0.72f, 1.0f, act ? 0.18f : 0.13f)
                                     : D2D1::ColorF(0.56f, 0.78f, 1.0f, act ? 0.14f : 0.08f));
                    rt->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx - 3, by - 3, bx + fbw + 3, by + fbh + 3), 10, 10),
                        br);

                    /* 1. Dashed rounded selection border (brighter & solid-ish when selected for DEL) */
                    ID2D1StrokeStyle *dash = nullptr;
                    float dashes[] = { 5.0f, 4.0f };
                    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                        D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT,
                        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_CUSTOM, 0.0f);
                    g_wd2d->CreateStrokeStyle(&sp, dashes, 2, &dash);
                    br->SetColor(sel ? D2D1::ColorF(0.98f, 0.42f, 0.45f, 0.96f)
                                     : D2D1::ColorF(0.56f, 0.78f, 1.0f, act ? 0.95f : 0.75f));
                    rt->DrawRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(bx - 3, by - 3, bx + fbw + 3, by + fbh + 3), 10, 10),
                        br, (act || sel) ? 2.0f : 1.25f, sel ? nullptr : dash);
                    SafeRel(&dash);

                    /* 2. Top label pill: "<Title> · 100%" or "<Title> · 100% · DEL" when selected */
                    char lbl[200];
                    const char *base = w->title.empty() ? w->id.c_str() : w->title.c_str();
                    if (w->sx_pct == w->sy_pct) snprintf(lbl, sizeof(lbl), "%s \xC2\xB7 %d%%%s", base, w->sx_pct, sel ? " \xC2\xB7 DEL" : "");
                    else snprintf(lbl, sizeof(lbl), "%s \xC2\xB7 %d%%\xC3\x97%d%%%s", base, w->sx_pct, w->sy_pct, sel ? " \xC2\xB7 DEL" : "");
                    std::wstring wlbl = u8w(lbl);
                    float pill_w = std::max(72.0f, (float)wlbl.size() * 6.4f + 16.0f);
                    D2D1_ROUNDED_RECT pr = D2D1::RoundedRect(D2D1::RectF(bx - 2, by - 23, bx - 2 + pill_w, by - 5), 5, 5);
                    br->SetColor(sel ? D2D1::ColorF(0.24f, 0.08f, 0.10f, 0.94f) : D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.90f));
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
    g_ww_selected = nullptr;
    for (WinWidget *w : g_ww) { destroy_widget_lua(w); if (w->hwnd) DestroyWindow(w->hwnd); delete w; }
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
        init_widget_rm_and_lua(w);
        sync_widget_rm_and_lua(w);
        if (!w->skin.on_refresh_action.empty())
            exec_rm_bang_chain_ex(w, w->skin.on_refresh_action, true);
        run_measure_conditions(w, "", false);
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
    ULONGLONG last_audio_paint = 0;
    bool prev_del_down = false;
    while (!g_ww_stop) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        bool del_now = (g_ww_edit && g_ww_selected && (GetAsyncKeyState(VK_DELETE) & 0x8000) != 0);
        if (del_now && !prev_del_down) delete_selected_widget();
        prev_del_down = del_now;
        if (InterlockedExchange(&g_ww_reload, 0)) {
            reload_widgets_from_cfg();
            last_tick = 0;
        }
        if (!g_ww_edit) {
            POINT cur_pt = {};
            bool have_pt = false;
            for (WinWidget *w : g_ww) {
                if (w->active_hovers.empty() || w->drag_mode >= 0 || !w->hwnd) continue;
                if (!have_pt) { GetCursorPos(&cur_pt); have_pt = true; }
                RECT wr = {};
                if (!GetWindowRect(w->hwnd, &wr) || !PtInRect(&wr, cur_pt)) {
                    w->tracking_leave = false;
                    std::vector<std::string> leave_acts;
                    for (const auto &kv : w->active_hovers)
                        if (!kv.second.empty()) leave_acts.push_back(kv.second);
                    w->active_hovers.clear();
                    for (const auto &act : leave_acts) exec_rm_bang_chain(w, act);
                }
            }
        }
        bool need_sys = false, need_net = false, need_sec = false, need_media = false, need_audio = false;
        bool need_hover_poll = false;
        for (const WinWidget *w : g_ww) {
            if (w->skin.uses_sys) need_sys = true;
            if (w->skin.uses_net) need_net = true;
            if (w->skin.uses_sec) need_sec = true;
            if (w->skin.uses_media) need_media = true;
            if (w->skin.uses_audio) need_audio = true;
            if (!w->active_hovers.empty()) need_hover_poll = true;
        }
        sync_wasapi_loopback(need_audio);
        ULONGLONG now = GetTickCount64();
        if (need_audio && now - last_audio_paint >= 32) {
            last_audio_paint = now;
            for (WinWidget *w : g_ww) {
                if (w->drag_mode < 0 && w->skin.uses_audio) paint_widget_layered(w);
            }
        }
        if (!g_ww.empty() && (last_tick == 0 || now - last_tick >= 950)) {
            last_tick = now;
            if (need_sys || need_net || need_media) g_ww_sys.sample(need_sys, need_net, need_media);
            SYSTEMTIME st; GetLocalTime(&st);
            int cur_min = st.wDay * 1440 + st.wHour * 60 + st.wMinute;
            int edit_now = g_ww_edit ? 1 : 0;
            for (WinWidget *w : g_ww) {
                if (w->drag_mode >= 0) continue;
                if (w->has_lua_script) sync_widget_rm_and_lua(w);
                bool dirty = (w->has_lua_script || w->skin.uses_sys || w->skin.uses_net || w->skin.uses_sec || w->skin.uses_media ||
                              w->last_min != cur_min || w->last_edit != edit_now ||
                              w->last_sx != w->sx_pct || w->last_sy != w->sy_pct);
                if (dirty) {
                    w->last_min = cur_min; w->last_edit = edit_now;
                    w->last_sx = w->sx_pct; w->last_sy = w->sy_pct;
                    paint_widget_layered(w);
                }
            }
        }
        DWORD wait_ms = g_ww.empty() ? INFINITE : ((g_ww_edit || need_hover_poll) ? 50 : (need_audio ? 28 : 250));
        MsgWaitForMultipleObjects(0, nullptr, FALSE, wait_ms, QS_ALLINPUT);
    }
    sync_wasapi_loopback(false);
    for (WinWidget *w : g_ww) { destroy_widget_lua(w); if (w->hwnd) DestroyWindow(w->hwnd); delete w; }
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
